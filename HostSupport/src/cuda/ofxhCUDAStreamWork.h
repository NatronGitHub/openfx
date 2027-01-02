#ifndef OFXH_CUDA_STREAM_WORK_H
#define OFXH_CUDA_STREAM_WORK_H

// Copyright OpenFX and contributors to the OpenFX project.
// SPDX-License-Identifier: BSD-3-Clause

// Internal to openfx::HostSupportCUDA, not installed: the work queued on a Stream
// (../gpu/ofxhGPUQueueWork.h), and the device memory that it uses.

#include "ofxhCUDADevice.h"
#include "ofxhCUDAFunctions.h"
#include "../gpu/ofxhGPUQueueWork.h"

#include <cstddef>
#include <mutex>
#include <string>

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

        /// The work of a Stream. Its idle resources are memory of cuMemAlloc
        class StreamWork : public GPU::QueueWork {
        public:
          explicit StreamWork(Device &device) : _device(device) {}

          Device &device() const { return _device; }
          GPU::HostStaging &staging() const { return *_device._staging; }
          CUstream stream() const;  ///< null before begin() and after end()

          /// Stream::open(): the work goes on stream
          void begin(CUstream stream);
          /// ~Stream, after its last wait, which succeeded if waited: the stream is given back. The
          /// images left are freed without it, or leaked if the work may still use their memory
          void end(bool waited);
          /// the same when the wait or end() threw: nothing is freed nor released
          void leak() noexcept;

          /// A call that queued work returned err: if it may be an error of earlier work ("this
          /// function may also return error codes from previous, asynchronous launches"), records it
          /// (failed()). Checks the device too (Device::usable()); err is CUDA_SUCCESS
          bool check(CUresult err, const char *call);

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
          /// cuStreamSynchronize; nothing without a stream
          bool waitForDevice(std::string &error) override;
          void giveIdle(const GPU::PoolKey &key, void *resource) override;
          void log(LogLevel level, const std::string &message) const override;
          void freeNow(const Memory &memory);

          Device &_device;
          mutable std::mutex _streamMutex;
          CUstream _stream = nullptr;
        };

      } // Detail
    } // CUDA
  } // Host
} // OFX

#endif // OFXH_CUDA_STREAM_WORK_H
