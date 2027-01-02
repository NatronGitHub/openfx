// Copyright OpenFX and contributors to the OpenFX project.
// SPDX-License-Identifier: BSD-3-Clause

// ofxhCUDAStreamWork.h: the work queued on a Stream.

#include "ofxhCUDAStreamWork.h"

#include <algorithm>

namespace OFX {
  namespace Host {
    namespace CUDA {
      namespace Detail {

        void StreamWork::begin(CUstream stream)
        {
          std::lock_guard<std::mutex> lock(_mutex);
          _stream = stream;
        }

        CUstream StreamWork::stream() const
        {
          std::lock_guard<std::mutex> lock(_mutex);
          return _stream;
        }

        void StreamWork::end(bool waited)
        {
          std::vector<Memory> idle;
          {
            std::lock_guard<std::mutex> lock(_mutex);
            _stream = nullptr;
            _ended = true;
            _unfinished = !waited;
            idle.swap(_idle);
          }
          // (if the last wait failed: a copy may still read them)
          abandonCopies();
          for (const Memory &m : idle) {
            freeNow(m);
          }
        }

        void StreamWork::abandonCopies()
        {
          _copies.take().abandon([this](LogLevel level, const std::string &message) {
            _device.log(level, "CUDA: " + message);
          });
        }

        void StreamWork::leak() noexcept
        {
          try {
            {
              std::lock_guard<std::mutex> lock(_mutex);
              _stream = nullptr;
              _ended = true;
              _unfinished = true;
              _idle.clear();
            }
            abandonCopies();
          } catch (...) {
            // (the host's logger threw, after the leak; C.36)
          }
        }

        std::uint64_t StreamWork::openSession(bool queues)
        {
          std::lock_guard<std::mutex> lock(_mutex);
          ++_sessions;
          _queued += queues ? 1 : 0;
          return _errors;
        }

        void StreamWork::closeSession(bool queues)
        {
          std::lock_guard<std::mutex> lock(_mutex);
          --_sessions;
          _queued += queues ? 1 : 0;
        }

        bool StreamWork::inSession() const
        {
          std::lock_guard<std::mutex> lock(_mutex);
          return _sessions > 0;
        }

        std::string StreamWork::errorSince(std::uint64_t count) const
        {
          std::lock_guard<std::mutex> lock(_mutex);
          return _errors > count ? _lastError : std::string();
        }

        bool StreamWork::unfinished() const
        {
          std::lock_guard<std::mutex> lock(_mutex);
          return _unfinished;
        }

        bool StreamWork::pending() const
        {
          std::lock_guard<std::mutex> lock(_mutex);
          return _waited < _queued;
        }

        StreamWork::Result StreamWork::wait(bool report)
        {
          /// counts this call in _waiting, also when something throws
          struct Waiting {
            explicit Waiting(StreamWork &w) : work(w)
            {
              std::lock_guard<std::mutex> lock(work._mutex);
              ++work._waiting;
            }
            ~Waiting()
            {
              if (!counted) {
                return;
              }
              std::lock_guard<std::mutex> lock(work._mutex);
              --work._waiting;
            }
            Waiting(const Waiting &) = delete;
            Waiting &operator=(const Waiting &) = delete;
            StreamWork &work;
            bool counted = true;
          } waiting(*this);
          CUstream stream = nullptr;
          std::uint64_t queued = 0, kept = 0;
          std::vector<Memory> idle;
          {
            std::lock_guard<std::mutex> lock(_mutex);
            stream = _stream;
            queued = _queued;
            kept = _kept;
            idle.swap(_idle);
          }
          GPU::PendingCopies::Kept copies = _copies.take();
          // (also when Hooks::driverCall throws: nothing was waited for)
          const auto putBack = [&] {
            _copies.putBack(std::move(copies));
            std::lock_guard<std::mutex> lock(_mutex);
            _idle.insert(_idle.end(), idle.begin(), idle.end());
          };
          Result result;
          if (stream) {
            try {
              result.error = _device.withContext([&] { return _device.cu().StreamSynchronize(stream); });
            } catch (...) {
              putBack();
              throw;
            }
            _device.checkError(result.error);
          }
          if (result.error == kCudaSuccess) {
            copies.release();
            for (const Memory &m : idle) {
              freeNow(m);
            }
          } else {
            putBack();
            result.why = "cuStreamSynchronize: " + errorName(result.error);
          }
          std::lock_guard<std::mutex> lock(_mutex);
          --_waiting;
          waiting.counted = false;
          if (result.error == kCudaSuccess) {
            _waited = std::max(_waited, queued);
          } else {
            ++_errors;
            _lastError = result.why;
            if (_error.empty() && kept > _reported) {
              _error = result.why;
            }
          }
          if (!_error.empty()) {
            result.why = _error;
          }
          if (report) {
            _error.clear();
            // (no error, but another wait is in progress: it may have got one, not recorded yet,
            // that the driver didn't give this one)
            if (!result.why.empty() || _waiting == 0) {
              _reported = std::max(_reported, kept);
            }
          }
          return result;
        }

        std::string StreamWork::error() const
        {
          std::lock_guard<std::mutex> lock(_mutex);
          return _error;
        }

        bool StreamWork::check(CUresult err, const char *call)
        {
          if (_device.checkError(err)) {
            return true;
          }
          if (err != kCudaErrorOutOfMemory) {
            const std::string why = std::string(call) + ": " + errorName(err);
            std::lock_guard<std::mutex> lock(_mutex);
            ++_errors;
            _lastError = why;
            if (_error.empty() && _kept > _reported) {
              _error = why;
            }
          }
          return false;
        }

        void StreamWork::imageKept(bool queues)
        {
          std::lock_guard<std::mutex> lock(_mutex);
          ++_kept;
          _queued += queues ? 1 : 0;
        }

        CUresult StreamWork::allocate(std::size_t bytes, bool ordered, Memory &memory)
        {
          CUstream stream = nullptr;
          {
            std::lock_guard<std::mutex> lock(_mutex);
            stream = _stream;
            if (!ordered) {
              const auto i = std::find_if(_idle.begin(), _idle.end(), [&](const Memory &m) { return m.bytes == bytes; });
              if (i != _idle.end()) {
                memory = *i;
                _idle.erase(i);
                return kCudaSuccess;
              }
            }
          }
          // (with the stream-ordered allocator: from the device's pool, which keeps the memory of the
          // renders before, if it has one; Hooks::bufferPoolBytes)
          const auto pool = static_cast<CUmemoryPool>(_device.memoryPool());
          CUdeviceptr data = 0;
          const CUresult err = _device.withContext([&] {
            return !ordered ? _device.cu().MemAlloc(&data, bytes)
                   : pool   ? _device.cu().MemAllocFromPoolAsync(&data, bytes, pool, stream)
                            : _device.cu().MemAllocAsync(&data, bytes, stream);
          });
          if (err == kCudaSuccess) {
            memory.data = data;
            memory.bytes = bytes;
            memory.ordered = ordered;
          }
          return err;
        }

        void StreamWork::free(const Memory &memory, bool waited)
        {
          if (!memory.ordered && !waited) {
            std::lock_guard<std::mutex> lock(_mutex);
            if (!_ended) {
              _idle.push_back(memory);
              return;
            }
          }
          freeNow(memory);
        }

        void StreamWork::freeNow(const Memory &memory)
        {
          bool leaked = false;
          // (a sticky error may show only here, e.g. without a stream: the device becomes unusable)
          _device.checkError(_device.withContext([&] {
            if (memory.ordered) {
              // (locked: ~Stream on another thread gives the stream back after end(). The call
              // waits for nothing)
              std::lock_guard<std::mutex> lock(_mutex);
              if (_stream) {
                return _device.cu().MemFreeAsync(memory.data, _stream);
              }
              // "This API will not perform any implict synchronization when the pointer was
              // allocated with cuMemAllocAsync", so the accesses must be complete (cuMemFree): they
              // are if the stream's last wait succeeded
              if (_unfinished) {
                leaked = true;
                return kCudaSuccess;
              }
            }
            return _device.cu().MemFree(memory.data);
          }));
          if (leaked) {
            _device.log(LogLevel::Warning, "CUDA: the last wait for the stream failed: the memory of an image kept on it, "
                        "which its work may still use, is leaked, not freed: " + std::to_string(memory.bytes) + " bytes");
          }
        }

      } // Detail
    } // CUDA
  } // Host
} // OFX
