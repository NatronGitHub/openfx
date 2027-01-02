#ifndef OFXH_GPU_QUEUE_WORK_H
#define OFXH_GPU_QUEUE_WORK_H

// Copyright OpenFX and contributors to the OpenFX project.
// SPDX-License-Identifier: BSD-3-Clause

// Internal to HostSupport's GPU components (openfx::HostSupportCUDA, openfx::HostSupportOpenCL,
// openfx::HostSupportMetal), not installed: the work on a queue of a device (a CUDA Stream, an OpenCL
// or Metal Queue), which its
// RenderSessions and the images that they kept on the device share. It lives as long as the last of
// them, so after the queue if an image does.

#include "ofxhGPUImages.h"
#include "ofxhGPUPool.h"

#include <algorithm>
#include <cstddef>
#include <cstdint>
#include <iterator>
#include <mutex>
#include <string>
#include <utility>
#include <vector>

namespace OFX {
  namespace Host {
    namespace GPU {

      /// What a queue knows of its work: what the device still uses, whether all of it was waited
      /// for, and the first error that nobody was told of. The queue is in order: its later work
      /// comes after. Thread-safe; the driver's waits run without its lock.
      class QueueWork {
      public:
        QueueWork() = default;
        virtual ~QueueWork() = default;
        QueueWork(const QueueWork &) = delete;
        QueueWork &operator=(const QueueWork &) = delete;

        /// the host memory of the uploads, and the images of other queues that the work reads
        PendingCopies &pendingCopies() { return _copies; }

        /// A RenderSession starts or ends; queues: its plug-in's work goes on the queue.
        /// openSession() returns the number of errors found so far, for errorSince()
        std::uint64_t openSession(bool queues)
        {
          std::lock_guard<std::mutex> lock(_mutex);
          ++_sessions;
          _queued += queues ? 1 : 0;
          return _errors;
        }
        void closeSession(bool queues)
        {
          std::lock_guard<std::mutex> lock(_mutex);
          --_sessions;
          _queued += queues ? 1 : 0;
        }
        bool inSession() const
        {
          std::lock_guard<std::mutex> lock(_mutex);
          return _sessions > 0;
        }
        /// RenderSession::keepOutput(); queues: the work that writes the image is on the queue
        void imageKept(bool queues)
        {
          std::lock_guard<std::mutex> lock(_mutex);
          ++_kept;
          _queued += queues ? 1 : 0;
        }
        /// Some work of a closed session, or the work that writes an image kept by any session, may
        /// not have been waited for. (Not the other work of an open session: only its end counts it)
        bool pending() const
        {
          std::lock_guard<std::mutex> lock(_mutex);
          return _waited < _queued;
        }

        struct Result {
          bool done = false;  ///< the work so far is done: nothing uses its memory any more
          std::string error;  ///< of this wait, also if done (a command failed); empty if none
          std::string why;    ///< the first error of the work, this wait's or an earlier one's; empty if none
        };
        /// Waits for the work queued so far (waitForDevice()), then releases what it used. An error
        /// stays recorded if an image was kept on the queue (imageKept()) since the last wait whose
        /// result was reported: that image may be wrong. report: this is such a wait, which forgets
        /// the error. Two at once: the driver may give the error to one of them only, and it isn't
        /// lost. Throws what waitForDevice() does
        Result wait(bool report);
        /// records an error of the work that a call other than a wait found, as wait() does
        void failed(const std::string &why)
        {
          std::lock_guard<std::mutex> lock(_mutex);
          record(why, _kept);
        }
        /// the error recorded, empty if none
        std::string error() const
        {
          std::lock_guard<std::mutex> lock(_mutex);
          return _error;
        }
        /// The last error found after the first count ones, also one told to the host since: a
        /// session nested in another one's may find the error of the outer one's work. Empty if none
        std::string errorSince(std::uint64_t count) const
        {
          std::lock_guard<std::mutex> lock(_mutex);
          return _errors > count ? _lastError : std::string();
        }
        /// The queue ended and its last wait failed: the work may still run, now or later
        bool unfinished() const
        {
          std::lock_guard<std::mutex> lock(_mutex);
          return _unfinished;
        }

        /// Keeps resource, of key, that earlier work on the queue may use, for the next session on
        /// the queue, whose work comes after; it goes to giveIdle() after the next wait. false if
        /// the queue ended: not kept
        bool keepIdle(const PoolKey &key, void *resource)
        {
          std::lock_guard<std::mutex> lock(_mutex);
          if (_ended) {
            return false;
          }
          _idle.emplace_back(key, resource);
          return true;
        }
        /// all of them, for a caller that is short of memory
        std::vector<std::pair<PoolKey, void *>> takeAllIdle()
        {
          std::vector<std::pair<PoolKey, void *>> idle;
          std::lock_guard<std::mutex> lock(_mutex);
          idle.swap(_idle);
          return idle;
        }
        /// such a resource, the last one kept; null if there is none
        void *takeIdle(const PoolKey &key)
        {
          std::lock_guard<std::mutex> lock(_mutex);
          const auto i = std::find_if(_idle.rbegin(), _idle.rend(), [&](const Idle &r) { return r.first == key; });
          if (i == _idle.rend()) {
            return nullptr;
          }
          void *resource = i->second;
          _idle.erase(std::next(i).base());
          return resource;
        }

      protected:
        typedef std::pair<PoolKey, void *> Idle;

        /// The queue ends, after its last wait, which succeeded if waited: the idle resources left
        /// are returned. What the work may still read is leaked if that wait failed
        std::vector<Idle> endWork(bool waited)
        {
          std::vector<Idle> idle;
          {
            std::lock_guard<std::mutex> lock(_mutex);
            _ended = true;
            _unfinished = !waited;
            idle.swap(_idle);
          }
          _copies.take().abandon([this](LogLevel level, const std::string &message) { log(level, message); });
          return idle;
        }

        /// Waits for all the work on the queue: whether it is done, and its error, if any. May throw
        /// what the host's hooks do
        virtual bool waitForDevice(std::string &error) = 0;
        /// takes back a resource that no work uses any more
        virtual void giveIdle(const PoolKey &key, void *resource) = 0;
        virtual void log(LogLevel level, const std::string &message) const = 0;

      private:
        /// an error found, with _mutex held; kept: the images kept before the work that failed
        void record(const std::string &why, std::uint64_t kept)
        {
          ++_errors;
          _lastError = why;
          if (_error.empty() && kept > _reported) {
            _error = why;
          }
        }

        PendingCopies _copies;
        mutable std::mutex _mutex;
        bool _ended = false;
        bool _unfinished = false;  ///< unfinished()
        int _sessions = 0;
        int _waiting = 0;  ///< the calls of wait() in progress
        /// the work queued and waited for: a count of the sessions' starts and ends, since work is
        /// queued between them, and of the images kept, since a wait may come before the end
        std::uint64_t _queued = 0, _waited = 0;
        /// the images kept, and those among them whose work's result was reported
        std::uint64_t _kept = 0, _reported = 0;
        std::string _error;
        std::uint64_t _errors = 0;  ///< all those found, and the last one
        std::string _lastError;
        std::vector<Idle> _idle;
      };

      inline QueueWork::Result QueueWork::wait(bool report)
      {
        /// counts this call in _waiting, also when something throws
        struct Waiting {
          explicit Waiting(QueueWork &w) : work(w)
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
          QueueWork &work;
          bool counted = true;
        } waiting(*this);
        std::uint64_t queued = 0, kept = 0;
        std::vector<Idle> idle;
        {
          std::lock_guard<std::mutex> lock(_mutex);
          queued = _queued;
          kept = _kept;
          idle.swap(_idle);
        }
        PendingCopies::Kept copies = _copies.take();
        // (also when waitForDevice() throws: nothing was waited for)
        const auto putBack = [&] {
          _copies.putBack(std::move(copies));
          std::lock_guard<std::mutex> lock(_mutex);
          _idle.insert(_idle.end(), idle.begin(), idle.end());
        };
        Result result;
        try {
          result.done = waitForDevice(result.error);
        } catch (...) {
          putBack();
          throw;
        }
        if (result.done) {
          copies.release();
          for (const Idle &r : idle) {
            giveIdle(r.first, r.second);
          }
        } else {
          putBack();
        }
        std::lock_guard<std::mutex> lock(_mutex);
        --_waiting;
        waiting.counted = false;
        if (result.done) {
          _waited = std::max(_waited, queued);
        }
        if (!result.error.empty()) {
          record(result.error, kept);
        }
        result.why = !_error.empty() ? _error : result.error;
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

    } // GPU
  } // Host
} // OFX

#endif // OFXH_GPU_QUEUE_WORK_H
