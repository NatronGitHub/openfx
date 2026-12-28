// Copyright OpenFX and contributors to the OpenFX project.
// SPDX-License-Identifier: BSD-3-Clause

// ofxhCUDARender.h: the render mode, and the images of a CUDA render.

#include "ofxhCUDARender.h"
#include "ofxhCUDAFunctions.h"
#include "../gpu/ofxhGPUImages.h"
#include "../gpu/ofxhGPUPool.h"

#include "ofxGPURender.h"

#include <cstdint>
#include <mutex>
#include <string>
#include <vector>

namespace OFX {
  namespace Host {
    namespace CUDA {

      using namespace Detail;
      using GPU::PixelLayout;

      RenderMode chooseRenderMode(const ImageEffect::Instance &effect, bool hostCUDA)
      {
        if (hostCUDA && GPU::pluginSupports(effect, kOfxImageEffectPropCudaRenderSupported)) {
          return RenderMode::CUDA;
        }
        return ImageEffect::canRenderOnCPU(effect) ? RenderMode::CPU : RenderMode::None;
      }

      bool gpuFailed(const RenderSession &session, OfxStatus st)
      {
        return session.failed() || ImageEffect::gpuRenderFailed(st);
      }

      bool cpuRetryAllowed(const ImageEffect::Instance &effect, const RenderSession &session, OfxStatus st)
      {
        return gpuFailed(session, st) && ImageEffect::canRenderOnCPU(effect);
      }

      /// kOfxImageEffectPropCudaEnabled may be 1: "If a plug-in and host have both set
      /// kOfxImageEffectPropCudaRenderSupported="true" then the host MAY set this property"; with
      /// the context current, and a stream if both support streams (opened here: "This property
      /// will only be set if the host and plug-in both support CUDA streams",
      /// kOfxImageEffectPropCudaStream). Logs why not.
      static bool sessionAllowed(const ImageEffect::Instance &effect, Stream &stream, const ContextScope &context)
      {
        const char *prop = kOfxImageEffectPropCudaRenderSupported;
        std::string why = GPU::sessionRefusal(effect, prop, GPU::pluginSupports(effect, prop));
        if (why.empty()) {
          if (!stream.device().usable()) {
            why = "the device's context is unusable after a sticky error";
          } else if (!context.ok()) {
            why = "the device's context: " + context.error();
          } else if (ImageEffect::cudaStreamsSupported(effect) && !stream.open()) {
            why = "no stream: " + stream.error();
          }
        }
        if (!why.empty()) {
          stream.device().log(LogLevel::Error, "CUDA: no CUDA render (kOfxImageEffectPropCudaEnabled 0): " + why);
        }
        return why.empty();
      }

      ////////////////////////////////////////////////////////////////////////////////
      // RenderSession

      /// every allocation the session made: a plug-in releases its images (clipReleaseImage) while
      /// its work on the stream may still use them
      struct RenderSession::Allocations {
        std::mutex mutex;
        std::vector<CUdeviceptr> all;
      };

      /// an image of the session: some of its device memory, which the session keeps until it ends
      /// (RenderSession::Allocations)
      class RenderSession::Handle : public GPU::SessionImage {
      public:
        Handle(RenderSession &session, ImageEffect::ClipInstance &clip, const ImageEffect::Image &image,
               CUdeviceptr memory, int rowBytes)
          : GPU::SessionImage(*session._images, clip, image, reinterpret_cast<void *>(static_cast<uintptr_t>(memory)),
                              rowBytes)
          , _memory(memory)
        {
        }

        CUdeviceptr memory() const { return _memory; }

      private:
        CUdeviceptr _memory;
      };

      RenderSession::RenderSession(ImageEffect::Instance &effect, Stream &stream)
        : _stream(stream)
        , _context(stream.device())
        , _ok(sessionAllowed(effect, stream, _context))
        , _scope(effect, _ok ? ImageEffect::GPURenderScope::API::CUDA : ImageEffect::GPURenderScope::API::CPU,
                 _ok ? stream.native() : nullptr)
        // (only if the plug-in gets the stream: one without streams may have used any stream; and a
        // Stream that another session opened, for a frame, has a stream it doesn't get)
        , _pluginStream(_ok && stream.native() && ImageEffect::cudaStreamsSupported(effect))
        , _streamOrdered(_pluginStream && stream.device().streamOrderedMemory())
        , _allocations(new Allocations)
        , _images(new GPU::SessionImages("CUDA", [&stream](LogLevel level, const std::string &message) {
            stream.device().log(level, message);
          }))
      {
      }

      RenderSession::~RenderSession()
      {
        // the plug-in's work on the stream first, whatever happened (readOutput() may not have
        // run); then the memory is freed (_images then deletes the images not released)
        std::vector<CUdeviceptr> all;
        {
          std::lock_guard<std::mutex> lock(_allocations->mutex);
          all.swap(_allocations->all);
        }
        bool waited = false;
        try {
          // (also after an aborted render: CUDA can't cancel the work enqueued)
          waited = _stream.synchronize();
          if (!waited) {
            _images->log(LogLevel::Error, "waiting for the render's stream (cuStreamSynchronize) before freeing its memory");
          }
        } catch (...) {
          // (Hooks::driverCall or the host's logger threw: nothing was waited for)
        }
        // the uploads not read back are done: their host memory can go. Not if the wait failed or
        // threw: a copy on the stream may still read it (a failed cuStreamSynchronize may report
        // an error of an earlier operation, and a hook that threw waited for nothing), so it is
        // leaked (SessionImages::abandonPending())
        try {
          if (waited) {
            _images->fenced();
          } else {
            _images->abandonPending();
          }
          const Device &device = _stream.device();
          // (a sticky error may show only here, e.g. without a stream: the device becomes unusable)
          CUstream stream = static_cast<CUstream>(_stream.native());
          device.withContext([&] {
            for (CUdeviceptr p : all) {
              device.checkError(_streamOrdered ? device.cu().MemFreeAsync(p, stream) : device.cu().MemFree(p));
            }
            return kCudaSuccess;
          });
        } catch (...) {
          // (Hooks::driverCall or the host's logger threw: the memory is leaked; C.36)
        }
      }

      bool RenderSession::failed() const
      {
        return _images->failed();
      }

      int RenderSession::liveImages() const
      {
        return _images->liveImages();
      }

      ImageEffect::GPUTransferTimes RenderSession::transferTimes() const
      {
        return _images->transferTimes();
      }

      int RenderSession::uploadFill(unsigned long long memory, const ImageEffect::Image &image, std::uint32_t bits)
      {
        // the output without the memset: the pattern from the device's fill host buffer (never the
        // host's output image: the host's, which it may write before readOutput()), on the stream
        // and, as an input's upload, not waited for with the plug-in's stream: that buffer is kept
        // until the session's wait
        const PixelLayout l(image);
        const size_t bytes = l.packedRow() * static_cast<size_t>(l.height());
        std::shared_ptr<const char> fill = _stream.device()._fills->get(bytes, bits);
        if (!fill) {
          return kCudaErrorOutOfMemory;
        }
        CUDA_MEMCPY2D params = {};
        params.srcMemoryType = kCuMemoryTypeHost;
        params.srcHost = fill.get();
        params.srcPitch = l.packedRow();
        params.dstMemoryType = kCuMemoryTypeDevice;
        params.dstDevice = memory;
        params.dstPitch = l.packedRow();
        params.WidthInBytes = l.packedRow();
        params.Height = static_cast<size_t>(l.height());
        const Device &device = _stream.device();
        CUstream stream = static_cast<CUstream>(_stream.native());
        CUresult err = device.withContext([&] {
          const CUresult e = device.cu().Memcpy2DAsync(&params, stream);
          return e != kCudaSuccess || _pluginStream ? e : device.cu().StreamSynchronize(stream);
        });
        device.checkError(err);
        if (err == kCudaSuccess && _pluginStream) {
          _images->keepUntilFence(std::move(fill));
        }
        return err;
      }

      int RenderSession::transfer(unsigned long long memory, ImageEffect::Image &image, const OfxRectI &rect,
                                  bool toDevice)
      {
        const PixelLayout l(image);
        // (the host image's own rows, unless they are top down: then a packed copy of them, in a
        // staging buffer of the device that later copies reuse)
        GPU::HostRows host(l, rect, toDevice, *_stream.device()._staging);
        if (host.empty()) {
          return kCudaSuccess;
        }
        const OfxRectI &r = host.r;
        // the device memory is packed: (width * pixel bytes) per row
        CUDA_MEMCPY2D params = {};
        const size_t x = static_cast<size_t>(r.x1 - l.bounds.x1) * static_cast<size_t>(l.pixelBytes);
        const size_t y = static_cast<size_t>(r.y1 - l.bounds.y1);
        if (toDevice) {
          params.srcMemoryType = kCuMemoryTypeHost;
          params.srcHost = host.data();
          params.srcPitch = host.pitch();
          params.dstMemoryType = kCuMemoryTypeDevice;
          params.dstDevice = memory;
          params.dstXInBytes = x;
          params.dstY = y;
          params.dstPitch = l.packedRow();
        } else {
          params.srcMemoryType = kCuMemoryTypeDevice;
          params.srcDevice = memory;
          params.srcXInBytes = x;
          params.srcY = y;
          params.srcPitch = l.packedRow();
          params.dstMemoryType = kCuMemoryTypeHost;
          params.dstHost = host.data();
          params.dstPitch = host.pitch();
        }
        params.WidthInBytes = host.rowSize;
        params.Height = static_cast<size_t>(host.height());
        // On the session's stream (after the plug-in's work there), or the legacy default stream
        // without one. An upload to the plug-in's stream isn't waited for: the plug-in's work
        // there comes after it ("the plug-in SHOULD ensure that its render action enqueues any
        // asynchronous CUDA operations onto the supplied queue", kOfxImageEffectPropCudaStream),
        // and the host rows (the caller's image, or the staging copy) are kept until the session's
        // next wait (keepUntilFence(): from pinned memory the copy is "fully asynchronous"; from
        // pageable memory the driver has staged the rows when the call returns). Without that
        // stream, the plug-in's work isn't ordered after the copy, so it is waited for. A readback
        // is waited for: the host reads the pixels next.
        const bool wait = !toDevice || !_pluginStream;
        const Device &device = _stream.device();
        CUstream stream = static_cast<CUstream>(_stream.native());
        CUresult err = device.withContext([&] {
          const CUresult e = device.cu().Memcpy2DAsync(&params, stream);
          return e != kCudaSuccess || !wait ? e : device.cu().StreamSynchronize(stream);
        });
        device.checkError(err);
        if (err == kCudaSuccess) {
          if (!wait) {
            _images->keepUntilFence(image, host.takeStaging());
          } else if (!toDevice) {
            host.unstage(l);
          }
        }
        return err;
      }

      RenderSession::Handle *RenderSession::copy(ImageEffect::ClipInstance &clip, ImageEffect::Image &image,
                                                 const OfxRectI &rect, bool output)
      {
        if (!_ok) {
          _images->fail("no CUDA render in this session (see its constructor)");
          return nullptr;
        }
        // (all of the upload: the device memory, and the copy or the clear, with its staging and
        // its wait, if any; enqueued only, on the plug-in's stream)
        auto timer = _images->timer(&ImageEffect::GPUTransferTimes::upload);
        const PixelLayout l(image);
        if (!_images->copyable(l, "copied to CUDA memory")) {
          return nullptr;
        }
        const int w = l.width(), h = l.height();
        const size_t bytes = l.packedRow() * static_cast<size_t>(h);
        const Device &device = _stream.device();
        const std::string what = std::to_string(w) + "x" + std::to_string(h) + " " + l.componentsName + " " + l.depth;
        CUdeviceptr memory = 0;
        // (ordered before the copy on the stream: the plug-in's work there comes after both)
        // (with the stream-ordered allocator: from the device's pool, which keeps the memory of the
        // renders before, if it has one; Hooks::bufferPoolBytes)
        CUstream stream = static_cast<CUstream>(_stream.native());
        CUmemoryPool pool = static_cast<CUmemoryPool>(device.memoryPool());
        CUresult err = device.withContext([&] {
          return !_streamOrdered ? device.cu().MemAlloc(&memory, bytes)
                 : pool          ? device.cu().MemAllocFromPoolAsync(&memory, bytes, pool, stream)
                                 : device.cu().MemAllocAsync(&memory, bytes, stream);
        });
        device.checkError(err);
        if (err != kCudaSuccess) {
          _images->fail(std::string(!_streamOrdered ? "cuMemAlloc" : pool ? "cuMemAllocFromPoolAsync" : "cuMemAllocAsync") + " of " +
                        std::to_string(bytes) + " bytes (" + what + "): " + errorName(err));
          return nullptr;
        }
        {
          std::lock_guard<std::mutex> lock(_allocations->mutex);
          _allocations->all.push_back(memory);
        }
        // the output: cleared on the device, to 0 (transparent black), or float components to
        // Hooks::floatOutputClearBits (bits, 4-byte elements: the memory is packed, and a float
        // image's bytes are a multiple of 4), not the host's pixels, which the plug-in overwrites:
        // it renders "the region that should be written to" (kOfxImageEffectPropRenderWindow), and
        // nothing gives it the output's pixels before. Waited for as an upload is (transfer()).
        const std::uint32_t bits = output ? GPU::outputClearBits(l, device.hooks().floatOutputClearBits) : 0;
        const bool memset = output && (bits == 0 ? device.cu().MemsetD8Async != nullptr : device.cu().MemsetD32Async != nullptr);
        if (memset) {
          err = device.withContext([&] {
            const CUresult e = bits == 0 ? device.cu().MemsetD8Async(memory, 0, bytes, stream)
                                         : device.cu().MemsetD32Async(memory, bits, bytes / 4, stream);
            return e != kCudaSuccess || _pluginStream ? e : device.cu().StreamSynchronize(stream);
          });
          device.checkError(err);
          if (err != kCudaSuccess) {
            _images->fail("clearing " + what + " of CUDA memory (" + (bits == 0 ? "cuMemsetD8Async" : "cuMemsetD32Async") +
                          "): " + errorName(err));
            return nullptr;
          }
        } else {
          err = output ? uploadFill(memory, image, bits) : transfer(memory, image, rect, /*toDevice=*/true);
          if (err != kCudaSuccess) {
            _images->fail("copying " + what + " to CUDA memory (cuMemcpy2DAsync): " + errorName(err));
            return nullptr;
          }
        }
        return new Handle(*this, clip, image, memory, static_cast<int>(l.packedRow()));
      }

      ImageEffect::Image *RenderSession::setOutput(ImageEffect::ClipInstance &clip, ImageEffect::Image &image,
                                                   const OfxRectI &renderWindow)
      {
        return _images->setOutput(clip, image, renderWindow, [this](ImageEffect::ClipInstance &c, ImageEffect::Image &i,
                                                                    const OfxRectI &r) { return copy(c, i, r, true); });
      }

      bool RenderSession::readOutput()
      {
        auto timer = _images->timer(&ImageEffect::GPUTransferTimes::readback);
        if (!_images->hasOutput()) {
          return false;
        }
        ImageEffect::Image &outputImage = *_images->outputImage();
        if (!outputImage.getPointerProperty(kOfxImagePropData)) {
          _images->fail("an output image without pixel data");
          return false;
        }
        // the render window only: the plug-in renders "the window (in PixelCoordinates) to render"
        // (kOfxImageEffectPropRenderWindow), and the host's other pixels stay as they are. On the
        // stream after the uploads and the plug-in's work ("the plug-in SHOULD NOT wait for final
        // asynchronous operations to complete before returning from the render action",
        // kOfxImageEffectPropCudaStream), and waited for: the session's one wait for all of them
        // (without a stream, "the plug-in SHOULD ensure that any asynchronous operations it
        // enqueues have completed before returning"). transfer() checks the error: Device::usable().
        const CUresult err = transfer(static_cast<Handle *>(_images->output())->memory(), outputImage,
                                      _images->renderWindow(), /*toDevice=*/false);
        if (err != kCudaSuccess) {
          // (the uploads' host memory stays kept: the session's end waits again, and releases or
          // leaks it)
          _images->fail("reading the output back, after the render's work on its stream (cuMemcpy2DAsync, "
                        "cuStreamSynchronize): " + errorName(err));
          return false;
        }
        // (the uploads are done: their host memory can go)
        _images->fenced();
        return true;
      }

      ImageEffect::Image *RenderSession::getImage(ImageEffect::ClipInstance &clip, ImageEffect::Image *image)
      {
        return _images->getImage(clip, image, [this](ImageEffect::ClipInstance &c, ImageEffect::Image &i,
                                                     const OfxRectI &r) { return copy(c, i, r, false); });
      }

    } // CUDA
  } // Host
} // OFX
