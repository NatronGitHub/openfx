#ifndef OFXH_GPU_POOL_H
#define OFXH_GPU_POOL_H

// Copyright OpenFX and contributors to the OpenFX project.
// SPDX-License-Identifier: BSD-3-Clause

// Internal to HostSupport's GPU components (openfx::HostSupportOpenCL, openfx::HostSupportMetal),
// not installed: the device buffers and images that a Device keeps between its renders.
// - PoolKey: what a buffer or an image is made for (its bytes, or its size and format);
// - BufferPool: the idle buffers and images of a device, given out to its RenderSessions and taken
//   back when they end, within a bound on the bytes kept (Hooks::bufferPoolBytes) and on their
//   number;
// - HostFill and HostStaging: the host buffers of a device's copies (the clear patterns of the
//   outputs that the device can't clear; the staging copies of rows that can't be copied in place).
// (CUDA keeps its memory in the driver's stream-ordered pool instead: ofxhCUDADevice.h.)

#include "ofxhGPUSupport.h"
#include "ofxhUtilities.h"

#include <algorithm>
#include <cstddef>
#include <cstdint>
#include <cstdlib>
#include <cstring>
#include <deque>
#include <functional>
#include <memory>
#include <mutex>
#include <new>
#include <tuple>
#include <utility>
#include <vector>

namespace OFX {
  namespace Host {
    namespace GPU {

      /// What a pooled resource is made for: a resource of the same key can replace it. bytes is
      /// what it holds on the device (for the bound); a buffer has only bytes, an image or a texture
      /// also its kind (the API's: buffers 0), size, format and usage.
      struct PoolKey {
        std::size_t bytes = 0;
        int kind = 0;
        int width = 0, height = 0;
        unsigned long long format = 0, usage = 0;
      };

      inline bool operator==(const PoolKey &a, const PoolKey &b) noexcept
      {
        return std::tie(a.bytes, a.kind, a.width, a.height, a.format, a.usage) ==
          std::tie(b.bytes, b.kind, b.width, b.height, b.format, b.usage);
      }

      /// Host buffers of a repeated 32-bit pattern that a device's sessions share, for the output's
      /// upload where the device can't clear it (OpenCL before 1.2 or without clEnqueueFill*, a
      /// CUDA driver without cuMemsetD8Async or cuMemsetD32Async): one per pattern (0, and the
      /// device's Hooks::floatOutputClearBits), each the pattern's bytes in memory order, repeated
      /// (fillPattern()).
      /// get() gives one of at least n bytes, made or grown on demand. A copy that may still read it
      /// after its call returns keeps the result (a shared_ptr) until the session's wait, so a
      /// larger one may replace it meanwhile, and clear() (the device's trimBufferPool()) or the
      /// device's end frees it once no copy holds it. Nothing writes them once made. Thread-safe.
      class HostFill {
      public:
        /// nullptr if it can't be allocated
        std::shared_ptr<const char> get(std::size_t n, std::uint32_t pattern)
        {
          std::lock_guard<std::mutex> lock(_mutex);
          auto it = std::find_if(_fills.begin(), _fills.end(), [pattern](const Fill &f) { return f.pattern == pattern; });
          if (it == _fills.end() || it->bytes < n) {
            // (calloc for 0: the zeros of a fresh allocation)
            char *p = static_cast<char *>(std::calloc(n ? n : 1, 1));
            if (!p) {
              return nullptr;
            }
            if (pattern != 0) {
              GPU::fillPattern(p, n, pattern);
            }
            std::shared_ptr<const char> buffer(p, [](const char *q) { std::free(const_cast<char *>(q)); });
            if (it == _fills.end()) {
              _fills.push_back({ pattern, n, std::move(buffer) });
              return _fills.back().buffer;
            }
            it->bytes = n;
            it->buffer = std::move(buffer);
          }
          return it->buffer;
        }
        void clear()
        {
          std::vector<Fill> old;
          std::lock_guard<std::mutex> lock(_mutex);
          old.swap(_fills);
        }

      private:
        struct Fill {
          std::uint32_t pattern;
          std::size_t bytes;
          std::shared_ptr<const char> buffer;
        };
        std::mutex _mutex;
        std::vector<Fill> _fills;
      };

      /// Pageable host buffers that a device's sessions reuse for the staging copies of their
      /// transfers (HostRows: the rows of an image that the device copy can't read or write in
      /// place), so that such a copy doesn't allocate a new buffer each time. get(n) gives a buffer
      /// of at least n bytes: the smallest idle one that is large enough and at most 2n bytes (the
      /// sizes vary with each image's render window and components: a small copy doesn't hold a
      /// large buffer that the next large copy would have to make again), else a new one (not
      /// initialized; aligned as operator new aligns, to __STDCPP_DEFAULT_NEW_ALIGNMENT__). It goes
      /// back to the idle ones when the last copy of the shared_ptr goes, which may be after the
      /// HostStaging itself: the idle buffers then go with it. The idle buffers are bounded by
      /// maxBytes and kMaxIdle, the oldest released first (a buffer larger than maxBytes is freed
      /// at once: with 0, nothing is kept). clear() frees the idle ones (the device's
      /// trimBufferPool()); the buffers in use stay valid. Thread-safe.
      class HostStaging {
      public:
        /// the most idle buffers kept, whatever their bytes
        static constexpr std::size_t kMaxIdle = 8;

        explicit HostStaging(unsigned long long maxBytes) : _state(std::make_shared<State>(maxBytes)) {}
        HostStaging(const HostStaging &) = delete;
        HostStaging &operator=(const HostStaging &) = delete;

        /// throws std::bad_alloc if a new buffer can't be allocated
        std::shared_ptr<char> get(std::size_t n)
        {
          n = n ? n : 1;
          std::unique_ptr<char[]> buffer;
          std::size_t size = n;
          {
            std::lock_guard<std::mutex> lock(_state->mutex);
            // (of the smallest ones, the one given back last: its memory is the likeliest to be warm)
            auto best = _state->idle.rend();
            for (auto it = _state->idle.rbegin(); it != _state->idle.rend(); ++it) {
              if (it->first >= n && it->first - n <= n && (best == _state->idle.rend() || it->first < best->first)) {
                best = it;
              }
            }
            if (best != _state->idle.rend()) {
              size = best->first;
              buffer = std::move(best->second);
              _state->idle.erase(std::next(best).base());
              _state->stats.idleBytes -= static_cast<long long>(size);
              --_state->stats.idle;
              ++_state->stats.reuses;
            }
          }
          if (!buffer) {
            buffer.reset(new char[n]); // (default-initialized: not zeroed)
            std::lock_guard<std::mutex> lock(_state->mutex);
            ++_state->stats.allocations;
          }
          // (if the shared_ptr can't be made, it calls the deleter, which takes the buffer back)
          std::shared_ptr<State> state = _state;
          return std::shared_ptr<char>(buffer.release(), [state, size](char *q) { state->giveBack(q, size); });
        }
        void clear()
        {
          std::deque<std::pair<std::size_t, std::unique_ptr<char[]>>> idle;
          std::lock_guard<std::mutex> lock(_state->mutex);
          idle.swap(_state->idle);
          _state->stats.idle = 0;
          _state->stats.idleBytes = 0;
        }
        /// what get() did so far (a diagnostic, for tests): the buffers made and the idle ones given
        /// again, and the idle ones now
        GPUBufferPoolStats stats() const
        {
          std::lock_guard<std::mutex> lock(_state->mutex);
          return _state->stats;
        }

      private:
        struct State {
          explicit State(unsigned long long m) : maxBytes(m) {}
          /// the deleter of get()'s buffers: kept idle within the bounds, else freed
          void giveBack(char *p, std::size_t size) noexcept
          {
            std::unique_ptr<char[]> buffer(p);
            std::deque<std::pair<std::size_t, std::unique_ptr<char[]>>> released;
            std::lock_guard<std::mutex> lock(mutex);
            if (size > maxBytes) {
              return;
            }
            try {
              idle.emplace_back(size, std::move(buffer));
            } catch (const std::bad_alloc &) {
              return; // (freed instead)
            }
            stats.idleBytes += static_cast<long long>(size);
            ++stats.idle;
            // (the oldest first)
            while (static_cast<unsigned long long>(stats.idleBytes) > maxBytes || idle.size() > kMaxIdle) {
              stats.idleBytes -= static_cast<long long>(idle.front().first);
              --stats.idle;
              released.push_back(std::move(idle.front()));
              idle.pop_front();
            }
          }
          const unsigned long long maxBytes;
          std::mutex mutex;
          std::deque<std::pair<std::size_t, std::unique_ptr<char[]>>> idle;  ///< the oldest first
          GPUBufferPoolStats stats;
        };
        std::shared_ptr<State> _state;
      };

      /// The idle device resources (an API's handles: cl_mem, a retained id<MTLResource>) of one
      /// device, for its RenderSessions: take() gives an idle one of a key, or makes one; give()
      /// takes one back once the work on it is done, and releases the oldest idle ones while they
      /// hold more than maxBytes or number more than maxIdle (a resource larger than maxBytes is
      /// released at once: with 0, nothing is kept). clear() releases them all, as the destructor
      /// does. Thread-safe; release and make run with no lock held (the GPU components' rule for
      /// driver calls), and a release that throws (Hooks::driverCall) leaks only its resource.
      class BufferPool {
      public:
        using Release = std::function<void(void *resource)>;
        /// the most idle resources kept, whatever their bytes: each is a driver object, and its
        /// device footprint is larger than its bytes
        static constexpr std::size_t kMaxIdle = 64;

        BufferPool(unsigned long long maxBytes, Release release, std::size_t maxIdle = kMaxIdle)
          : _maxBytes(maxBytes)
          , _maxIdle(maxIdle)
          , _release(std::move(release))
        {
        }
        ~BufferPool() { clear(); }
        BufferPool(const BufferPool &) = delete;
        BufferPool &operator=(const BufferPool &) = delete;

        /// an idle resource of key (the one given back last), else make()'s; if make() fails while
        /// resources of other keys are idle, they are released and make() is called once more (the
        /// pool doesn't make a render fail that would work without it); nullptr if that fails too
        void *take(const PoolKey &key, const std::function<void *()> &make)
        {
          {
            std::lock_guard<std::mutex> lock(_mutex);
            for (auto it = _idle.rbegin(); it != _idle.rend(); ++it) {
              if (it->first == key) {
                void *r = it->second;
                _stats.idleBytes -= static_cast<long long>(key.bytes);
                --_stats.idle;
                ++_stats.reuses;
                _idle.erase(std::next(it).base());
                return r;
              }
            }
          }
          void *r = make();
          if (!r && clear() > 0) {
            r = make();
          }
          if (r) {
            std::lock_guard<std::mutex> lock(_mutex);
            ++_stats.allocations;
          }
          return r;
        }

        /// takes back resource, of key, which no work uses any more
        void give(const PoolKey &key, void *resource)
        {
          bool kept = false;
          std::vector<void *> released;
          {
            std::lock_guard<std::mutex> lock(_mutex);
            try {
              _idle.emplace_back(key, resource);
              kept = true;
              _stats.idleBytes += static_cast<long long>(key.bytes);
              ++_stats.idle;
              // (the oldest first: the sizes of the renders before)
              while (!_idle.empty() &&
                     (static_cast<unsigned long long>(_stats.idleBytes) > _maxBytes || _idle.size() > _maxIdle)) {
                released.push_back(_idle.front().second);
                _stats.idleBytes -= static_cast<long long>(_idle.front().first.bytes);
                --_stats.idle;
                _idle.pop_front();
              }
            } catch (const std::bad_alloc &) {
              // (not kept, or the bound is left over until the next give(); nothing is lost)
            }
          }
          if (!kept) {
            releaseQuietly(resource);
          }
          for (void *r : released) {
            releaseQuietly(r);
          }
        }

        /// releases the idle resources; how many there were
        std::size_t clear()
        {
          std::deque<std::pair<PoolKey, void *>> idle;
          {
            std::lock_guard<std::mutex> lock(_mutex);
            idle.swap(_idle);
            _stats.idle = 0;
            _stats.idleBytes = 0;
          }
          for (const auto &i : idle) {
            releaseQuietly(i.second);
          }
          return idle.size();
        }

        GPUBufferPoolStats stats() const
        {
          std::lock_guard<std::mutex> lock(_mutex);
          return _stats;
        }

        /// releases resource without keeping it (the work on it failed)
        void release(void *resource) { _release(resource); }
        /// release(), and a release that throws (Hooks::driverCall) leaks that resource only
        void releaseQuietly(void *resource) noexcept
        {
          try {
            _release(resource);
          } catch (...) {
            // (Hooks::driverCall threw: that one is leaked; C.36, this runs in destructors)
          }
        }

      private:
        const unsigned long long _maxBytes;
        const std::size_t _maxIdle;
        const Release _release;
        mutable std::mutex _mutex;
        std::deque<std::pair<PoolKey, void *>> _idle;  ///< the oldest first
        GPUBufferPoolStats _stats;
      };

      /// The resources a RenderSession took from its device's pool, given back when it ends: a
      /// plug-in releases its images (clipReleaseImage) while its work on the device may still use
      /// them, so they go back only after the session's wait for that work. Thread-safe.
      class SessionResources {
      public:
        /// what end() does with the resources
        enum class Ending {
          Keep,     ///< the wait for the session's work worked: back to the pool
          /// it failed (the device may be broken): released (OpenCL keeps an object in use alive)
          Release,
          Leak      ///< nothing waited, and releasing one in use isn't safe (Metal): neither
        };
        explicit SessionResources(BufferPool &pool) : _pool(pool) {}
        /// (the session calls end() itself: this releases what it didn't)
        ~SessionResources() { end(Ending::Release); }
        SessionResources(const SessionResources &) = delete;
        SessionResources &operator=(const SessionResources &) = delete;

        /// pool.take(), kept by the session
        void *take(const PoolKey &key, const std::function<void *()> &make)
        {
          void *r = _pool.take(key, make);
          if (r) {
            adopt(key, r);
          }
          return r;
        }
        /// keeps resource, of key, that the session got elsewhere (QueueWork::takeIdle())
        void adopt(const PoolKey &key, void *resource)
        {
          try {
            std::lock_guard<std::mutex> lock(_mutex);
            _taken.emplace_back(key, resource);
          } catch (...) {
            _pool.releaseQuietly(resource);  // (a release that throws doesn't replace this exception)
            throw;
          }
        }
        /// the key of resource, one of the session's
        PoolKey keyOf(const void *resource) const
        {
          std::lock_guard<std::mutex> lock(_mutex);
          const auto i = std::find_if(_taken.begin(), _taken.end(), [&](const Taken &t) { return t.second == resource; });
          return i == _taken.end() ? PoolKey() : i->first;
        }
        /// the session no longer has resource, whose caller does (its output is kept:
        /// RenderSession::keepOutput())
        void hand(const void *resource)
        {
          std::lock_guard<std::mutex> lock(_mutex);
          const auto i = std::find_if(_taken.begin(), _taken.end(), [&](const Taken &t) { return t.second == resource; });
          if (i != _taken.end()) {
            _taken.erase(i);
          }
        }
        /// the same for all of them
        std::vector<std::pair<PoolKey, void *>> handAll()
        {
          std::vector<std::pair<PoolKey, void *>> taken;
          std::lock_guard<std::mutex> lock(_mutex);
          taken.swap(_taken);
          return taken;
        }
        /// releases resource, which take() gave, at once (a first copy to it failed): not kept
        void discard(void *resource)
        {
          hand(resource);
          _pool.release(resource);
        }
        /// releases the device's idle resources (BufferPool::clear()); how many there were
        std::size_t clearPool() { return _pool.clear(); }
        /// the resources taken so far
        std::vector<void *> all() const
        {
          std::lock_guard<std::mutex> lock(_mutex);
          std::vector<void *> v;
          for (const auto &t : _taken) {
            v.push_back(t.second);
          }
          return v;
        }
        /// after the wait for the session's work (see Ending)
        void end(Ending ending)
        {
          std::vector<std::pair<PoolKey, void *>> taken;
          {
            std::lock_guard<std::mutex> lock(_mutex);
            taken.swap(_taken);
          }
          if (ending == Ending::Leak) {
            return;
          }
          for (const auto &t : taken) {
            try {
              if (ending == Ending::Keep) {
                _pool.give(t.first, t.second);
              } else {
                _pool.release(t.second);
              }
            } catch (...) {
              // (Hooks::driverCall threw: that one is leaked; C.36, end() runs in destructors)
            }
          }
        }

      private:
        typedef std::pair<PoolKey, void *> Taken;
        BufferPool &_pool;
        mutable std::mutex _mutex;
        std::vector<std::pair<PoolKey, void *>> _taken;
      };

    } // GPU
  } // Host
} // OFX

#endif // OFXH_GPU_POOL_H
