#ifndef OFXH_CUDA_STREAM_WORK_H
#define OFXH_CUDA_STREAM_WORK_H

// Copyright OpenFX and contributors to the OpenFX project.
// SPDX-License-Identifier: BSD-3-Clause

// Internal to openfx::HostSupportCUDA, not installed: the work queued on a Stream, which its
// RenderSessions and the images that they kept on the device share. It lives as long as the last of
// them, so after the Stream if an image does.

#include "ofxhCUDADevice.h"
#include "ofxhCUDAFunctions.h"
#include "../gpu/ofxhGPUImages.h"

#include <cstddef>
#include <cstdint>
#include <mutex>
#include <string>
#include <utility>
#include <vector>

namespace OFX {
  namespace Host {
    namespace CUDA {
      namespace Detail {

        /// device memory of a session or of a GPUImage
        struct Memory {
          CUdeviceptr data = 0;
          std::size_t bytes = 0;
          bool ordered = false;  ///< from the stream-ordered allocator (cuMemAllocAsync), else cuMemAlloc
        };

        /// What a Stream knows of its work: what the device still uses, whether all of it was waited
        /// for, and the first error that nobody was told of. Thread-safe; the driver's waits run
        /// without its lock.
        class StreamWork {
        public:
          explicit StreamWork(Device &device) : _device(device) {}
          StreamWork(const StreamWork &) = delete;
          StreamWork &operator=(const StreamWork &) = delete;

          Device &device() const { return _device; }
          GPU::HostStaging &staging() const { return *_device._staging; }
          CUstream stream() const;  ///< null before begin() and after end()
          /// the host memory of the uploads, and the images of other streams that the work reads
          GPU::PendingCopies &pendingCopies() { return _copies; }

          /// Stream::open(): the work goes on stream
          void begin(CUstream stream);
          /// ~Stream, after its last wait, which succeeded if waited: the stream is given back. The
          /// images left are freed without it, or leaked if the work may still use their memory
          void end(bool waited);
          /// the same when the wait or end() threw: nothing is freed nor released
          void leak() noexcept;

          /// A RenderSession starts or ends; queues: its plug-in's work goes on the stream.
          /// openSession() returns the number of errors found so far, for errorSince()
          std::uint64_t openSession(bool queues);
          void closeSession(bool queues);
          bool inSession() const;
          /// The last error that wait() or check() found after the first count ones, also one told to
          /// the host since: a session nested in another one's may find the error of the outer one's
          /// work. Empty if none
          std::string errorSince(std::uint64_t count) const;
          /// The stream ended and its last wait failed: the work may still run, now or later
          bool unfinished() const;
          /// Some work of a closed session, or the work that writes an image kept by any session, may
          /// not have been waited for. (Not the other work of an open session: only its end counts it)
          bool pending() const;

          struct Result {
            CUresult error = kCudaSuccess;  ///< of this wait
            std::string why;  ///< the first error of the work, this wait's or an earlier one's; empty if none
          };
          /// Waits for the work queued so far (cuStreamSynchronize; nothing without a stream), then
          /// releases what it used. An error stays recorded if an image was kept on the stream
          /// (imageKept()) since the last wait whose result was reported: that image may be wrong.
          /// report: this is such a wait, which forgets the error. Two at once: the driver may give
          /// the error to one of them only, and it isn't lost. Throws what Hooks::driverCall does.
          Result wait(bool report);
          /// the error recorded, empty if none
          std::string error() const;
          /// A call that queued work returned err: if it may be an error of earlier work ("this
          /// function may also return error codes from previous, asynchronous launches"), records it
          /// as wait() does. Checks the device too (Device::usable()); err is CUDA_SUCCESS
          bool check(CUresult err, const char *call);
          /// RenderSession::keepOutput(); queues: the work that writes the image is on the stream
          void imageKept(bool queues);

          /// device memory for a session whose work goes on the stream if ordered (the stream-ordered
          /// allocator, on the stream); else cuMemAlloc, or idle memory that earlier work on the
          /// stream used
          CUresult allocate(std::size_t bytes, bool ordered, Memory &memory);
          /// Gives memory back, on any thread. Ordered: cuMemFreeAsync, after the work on the stream.
          /// Else, if waited (its work is done, or nothing knows), cuMemFree, which may wait for the
          /// device's streams; or it stays idle, for the next session on the stream, until wait().
          /// Ordered memory that outlives the stream is leaked if the stream's last wait failed
          void free(const Memory &memory, bool waited);

        private:
          void freeNow(const Memory &memory);
          void abandonCopies();

          Device &_device;
          GPU::PendingCopies _copies;
          mutable std::mutex _mutex;
          CUstream _stream = nullptr;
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
          std::vector<Memory> _idle;  ///< (not ordered)
        };

      } // Detail
    } // CUDA
  } // Host
} // OFX

#endif // OFXH_CUDA_STREAM_WORK_H
