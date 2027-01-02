// Copyright OpenFX and contributors to the OpenFX project.
// SPDX-License-Identifier: BSD-3-Clause

// ofxhCUDAStreamWork.h: the work queued on a Stream.

#include "ofxhCUDAStreamWork.h"

#include <cstdint>

namespace OFX {
  namespace Host {
    namespace CUDA {
      namespace Detail {

        /// memory of cuMemAlloc as an idle resource of the stream
        static GPU::PoolKey keyOf(std::size_t bytes)
        {
          GPU::PoolKey key;
          key.bytes = bytes;
          return key;
        }
        static void *resourceOf(CUdeviceptr data) { return reinterpret_cast<void *>(static_cast<std::uintptr_t>(data)); }
        static Memory memoryOf(const GPU::PoolKey &key, void *resource)
        {
          Memory memory;
          memory.data = static_cast<CUdeviceptr>(reinterpret_cast<std::uintptr_t>(resource));
          memory.bytes = key.bytes;
          return memory;
        }

        void StreamWork::begin(CUstream stream)
        {
          std::lock_guard<std::mutex> lock(_streamMutex);
          _stream = stream;
        }

        CUstream StreamWork::stream() const
        {
          std::lock_guard<std::mutex> lock(_streamMutex);
          return _stream;
        }

        void StreamWork::end(bool waited)
        {
          const std::vector<Idle> idle = endWork(waited);
          // (after endWork(): freeNow() finds the stream, or whether its work is done)
          begin(nullptr);
          for (const Idle &i : idle) {
            freeNow(memoryOf(i.first, i.second));
          }
        }

        void StreamWork::leak() noexcept
        {
          try {
            endWork(false);
          } catch (...) {
            // (the host's logger threw, after the leak; C.36)
          }
          begin(nullptr);
        }

        void StreamWork::log(LogLevel level, const std::string &message) const
        {
          _device.log(level, "CUDA: " + message);
        }

        bool StreamWork::waitForDevice(std::string &error)
        {
          CUstream s = stream();
          if (!s) {
            return true;
          }
          const CUresult err = _device.withContext([&] { return _device.cu().StreamSynchronize(s); });
          if (!_device.checkError(err)) {
            error = "cuStreamSynchronize: " + errorName(err);
            return false;
          }
          return true;
        }

        bool StreamWork::check(CUresult err, const char *call)
        {
          if (_device.checkError(err)) {
            return true;
          }
          if (err != kCudaErrorOutOfMemory) {
            failed(std::string(call) + ": " + errorName(err));
          }
          return false;
        }

        CUresult StreamWork::allocate(std::size_t bytes, bool ordered, Memory &memory)
        {
          if (!ordered) {
            if (void *idle = takeIdle(keyOf(bytes))) {
              memory = memoryOf(keyOf(bytes), idle);
              return kCudaSuccess;
            }
          }
          // (with the stream-ordered allocator: from the device's pool, which keeps the memory of the
          // renders before, if it has one; Hooks::bufferPoolBytes)
          const auto pool = static_cast<CUmemoryPool>(_device.memoryPool());
          CUstream s = stream();
          CUdeviceptr data = 0;
          const CUresult err = _device.withContext([&] {
            return !ordered ? _device.cu().MemAlloc(&data, bytes)
                   : pool   ? _device.cu().MemAllocFromPoolAsync(&data, bytes, pool, s)
                            : _device.cu().MemAllocAsync(&data, bytes, s);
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
          if (!memory.ordered && !waited && keepIdle(keyOf(memory.bytes), resourceOf(memory.data))) {
            return;
          }
          freeNow(memory);
        }

        void StreamWork::giveIdle(const GPU::PoolKey &key, void *resource)
        {
          freeNow(memoryOf(key, resource));
        }

        void StreamWork::freeNow(const Memory &memory)
        {
          bool leaked = false;
          // (a sticky error may show only here, e.g. without a stream: the device becomes unusable)
          _device.checkError(_device.withContext([&] {
            if (memory.ordered) {
              // (locked: ~Stream on another thread gives the stream back after end(). The call
              // waits for nothing)
              std::lock_guard<std::mutex> lock(_streamMutex);
              if (_stream) {
                return _device.cu().MemFreeAsync(memory.data, _stream);
              }
              // "This API will not perform any implict synchronization when the pointer was
              // allocated with cuMemAllocAsync", so the accesses must be complete (cuMemFree): they
              // are if the stream's last wait succeeded
              if (unfinished()) {
                leaked = true;
                return kCudaSuccess;
              }
            }
            return _device.cu().MemFree(memory.data);
          }));
          if (leaked) {
            log(LogLevel::Warning, "the last wait for the stream failed: the memory of an image kept on it, which its work "
                "may still use, is leaked, not freed: " + std::to_string(memory.bytes) + " bytes");
          }
        }

      } // Detail
    } // CUDA
  } // Host
} // OFX
