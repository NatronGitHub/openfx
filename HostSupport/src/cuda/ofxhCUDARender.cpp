// Copyright OpenFX and contributors to the OpenFX project.
// SPDX-License-Identifier: BSD-3-Clause

// ofxhCUDARender.h: the render mode, and the images of a CUDA render.

#include "ofxhCUDARender.h"
#include "ofxhCUDAFunctions.h"
#include "ofxhCUDAStreamWork.h"
#include "../gpu/ofxhGPUImages.h"
#include "../gpu/ofxhGPUPool.h"

#include "ofxGPURender.h"

#include <algorithm>
#include <cstdint>
#include <memory>
#include <mutex>
#include <new>
#include <string>
#include <utility>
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
      /// kOfxImageEffectPropCudaStream). Logs why not. Without that stream, the plug-in's work isn't
      /// ordered after the work of stream, where its inputs may have been rendered: waits for it
      /// (waited), and if that fails, earlierFailure says why instead of the log
      static bool sessionAllowed(const ImageEffect::Instance &effect, Stream &stream, StreamWork &work,
                                 const ContextScope &context, bool &waited, std::string &earlierFailure)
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
          } else if (!ImageEffect::cudaStreamsSupported(effect) && work.pending()) {
            waited = true;
            const StreamWork::Result result = work.wait(false);
            if (result.error != kCudaSuccess) {
              earlierFailure = "the renders before this one, on its stream: " + result.why;
              return false;
            }
          }
        }
        if (!why.empty()) {
          stream.device().log(LogLevel::Error, "CUDA: no CUDA render (kOfxImageEffectPropCudaEnabled 0): " + why);
        }
        return why.empty();
      }

      ////////////////////////////////////////////////////////////////////////////////
      // RenderSession

      /// The output of a session, kept on the device (RenderSession::keepOutput()): memory that the
      /// work of a Stream writes. The Stream may end before it: the work is then done.
      class KeptImage : public ImageEffect::GPUImage {
      public:
        KeptImage(std::shared_ptr<StreamWork> work, const PixelLayout &l, const Memory &memory)
          : ImageEffect::GPUImage(API::CUDA, &work->device(), l.bounds, l.depth, l.componentsName,
                                  static_cast<int>(l.packedRow()), memory.bytes)
          , _work(std::move(work)), _memory(memory)
        {
        }
        ~KeptImage() override
        {
          try {
            _work->free(_memory, false);
          } catch (...) {
            // (Hooks::driverCall or the host's logger threw: the memory is leaked; C.36)
          }
        }
        bool available() const override { return _work->device().usable() && !_work->unfinished(); }
        StreamWork &work() const { return *_work; }
        CUdeviceptr memory() const { return _memory.data; }

      private:
        const std::shared_ptr<StreamWork> _work;
        const Memory _memory;
      };

      /// What the session uses: a plug-in releases its images (clipReleaseImage) while its work on
      /// the stream may still use them
      struct RenderSession::Allocations {
        std::mutex mutex;
        std::vector<Memory> all;                       ///< its own
        std::vector<ImageEffect::GPUImagePtr> images;  ///< the inputs given from one, and the output kept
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
        , _work(stream._work)
        , _context(stream.device())
        , _ok(sessionAllowed(effect, stream, *_work, _context, _waitedFirst, _earlierFailure))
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
        if (_waitedFirst) {
          _images->count(&ImageEffect::GPUTransferCounts::waits);
        }
        if (!_earlierFailure.empty()) {
          _images->fail(_earlierFailure);
        }
        _errorsBefore = _work->openSession(_pluginStream);
      }

      RenderSession::~RenderSession()
      {
        // the plug-in's work on the stream first, whatever happened (readOutput() may not have
        // run), unless the output is kept; then the memory is freed (_images then deletes the
        // images not released)
        std::vector<Memory> all;
        {
          std::lock_guard<std::mutex> lock(_allocations->mutex);
          all.swap(_allocations->all);
        }
        // The images of other streams that the work reads stay held until this stream's next wait:
        // their own stream may use the memory again once the last reference goes. (Only from here:
        // during the session, which holds them, the wait of a session nested in it would release
        // them before the plug-in queues the work that reads them)
        bool held = true;
        try {
          for (const ImageEffect::GPUImagePtr &i : _allocations->images) {
            if (&dynamic_cast<const KeptImage &>(*i).work() != _work.get()) {
              _work->pendingCopies().keep(i);
            }
          }
        } catch (const std::bad_alloc &) {
          held = false;  // (waits for the work instead)
        }
        _work->closeSession(_pluginStream);
        const bool wait = !_kept || !held;
        try {
          if (wait) {
            // (also after an aborted render: CUDA can't cancel the work enqueued. If it fails, what
            // the uploads read stays kept, for the stream's next wait)
            const StreamWork::Result result = _work->wait(false);
            if (result.error != kCudaSuccess) {
              _images->log(LogLevel::Error, "waiting for the render's stream (cuStreamSynchronize) before freeing its "
                           "memory: " + errorName(result.error));
            }
          }
        } catch (...) {
          // (Hooks::driverCall or the host's logger threw: nothing was waited for)
        }
        try {
          for (const Memory &m : all) {
            _work->free(m, wait);
          }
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

      std::string RenderSession::failure() const
      {
        return _images->failure();
      }

      bool RenderSession::outOfMemory() const
      {
        return _images->outOfMemory();
      }

      bool RenderSession::refused() const
      {
        return _images->refused();
      }

      ImageEffect::GPUTransferCounts RenderSession::transferCounts() const
      {
        return _images->transferCounts();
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
        if (_work->check(err, "cuMemcpy2DAsync") && _pluginStream) {
          _work->pendingCopies().keep(std::move(fill));
        }
        return err;
      }

      /// The copy of host's rows, of an image of layout l, to or from memory, device memory of
      /// bounds whose rows are pitch bytes apart
      static CUDA_MEMCPY2D copyParams(const PixelLayout &l, const GPU::HostRows &host, CUdeviceptr memory,
                                      const OfxRectI &bounds, size_t pitch, bool toDevice)
      {
        CUDA_MEMCPY2D params = {};
        const size_t x = static_cast<size_t>(host.r.x1 - bounds.x1) * static_cast<size_t>(l.pixelBytes);
        const size_t y = static_cast<size_t>(host.r.y1 - bounds.y1);
        if (toDevice) {
          params.srcMemoryType = kCuMemoryTypeHost;
          params.srcHost = host.data();
          params.srcPitch = host.pitch();
          params.dstMemoryType = kCuMemoryTypeDevice;
          params.dstDevice = memory;
          params.dstXInBytes = x;
          params.dstY = y;
          params.dstPitch = pitch;
        } else {
          params.srcMemoryType = kCuMemoryTypeDevice;
          params.srcDevice = memory;
          params.srcXInBytes = x;
          params.srcY = y;
          params.srcPitch = pitch;
          params.dstMemoryType = kCuMemoryTypeHost;
          params.dstHost = host.data();
          params.dstPitch = host.pitch();
        }
        params.WidthInBytes = host.rowSize;
        params.Height = static_cast<size_t>(host.height());
        return params;
      }

      int RenderSession::upload(unsigned long long memory, ImageEffect::Image &image)
      {
        const PixelLayout l(image);
        // (the host image's own rows, unless they are top down: then a packed copy of them, in a
        // staging buffer of the device that later copies reuse)
        GPU::HostRows host(l, l.bounds, /*toDevice=*/true, *_stream.device()._staging);
        if (host.empty()) {
          return kCudaSuccess;
        }
        // the device memory is packed: (width * pixel bytes) per row
        const CUDA_MEMCPY2D params = copyParams(l, host, memory, l.bounds, l.packedRow(), /*toDevice=*/true);
        // On the session's stream, or the legacy default stream without one. An upload to the
        // plug-in's stream isn't waited for: the plug-in's work
        // there comes after it ("the plug-in SHOULD ensure that its render action enqueues any
        // asynchronous CUDA operations onto the supplied queue", kOfxImageEffectPropCudaStream),
        // and the host rows (the caller's image, or the staging copy) are kept until the stream's
        // next wait (PendingCopies: from pinned memory the copy is "fully asynchronous"; from
        // pageable memory the driver has staged the rows when the call returns). Without that
        // stream, the plug-in's work isn't ordered after the copy, so it is waited for.
        const Device &device = _stream.device();
        CUstream stream = static_cast<CUstream>(_stream.native());
        CUresult err = device.withContext([&] {
          const CUresult e = device.cu().Memcpy2DAsync(&params, stream);
          return e != kCudaSuccess || _pluginStream ? e : device.cu().StreamSynchronize(stream);
        });
        if (_work->check(err, "cuMemcpy2DAsync") && _pluginStream) {
          _work->pendingCopies().keep(image, host.takeStaging());
        }
        return err;
      }

      /// Copies the pixels of r (in bounds) from memory, whose rows are pitch bytes apart, to to's, on
      /// work's stream after its work (without one: the legacy default stream), and waits for all of
      /// it: the first error, empty if none (StreamWork::wait(), reported).
      static std::string readRows(StreamWork &work, CUdeviceptr memory, const OfxRectI &bounds, size_t pitch,
                                  ImageEffect::Image &to, const OfxRectI &r)
      {
        const PixelLayout l(to);
        GPU::HostRows host(l, r, /*toDevice=*/false, work.staging());
        CUstream stream = work.stream();
        CUresult err = kCudaSuccess;
        if (!host.empty()) {
          const CUDA_MEMCPY2D params = copyParams(l, host, memory, bounds, pitch, /*toDevice=*/false);
          const Device &device = work.device();
          err = device.withContext([&] {
            const CUresult e = device.cu().Memcpy2DAsync(&params, stream);
            // (StreamWork waits for its own stream only)
            return e != kCudaSuccess || stream ? e : device.cu().StreamSynchronize(stream);
          });
          work.check(err, "cuMemcpy2DAsync");
        }
        // (also after an error: the work before may have another, and the first one counts)
        const StreamWork::Result result = work.wait(true);
        if (result.why.empty() && err == kCudaSuccess) {
          host.unstage(l);
        }
        return !result.why.empty() || err == kCudaSuccess ? result.why : "cuMemcpy2DAsync: " + errorName(err);
      }

      static GPU::SessionImages::Failure failureOf(CUresult err)
      {
        return err == kCudaErrorOutOfMemory ? GPU::SessionImages::Failure::OutOfMemory : GPU::SessionImages::Failure::Other;
      }

      RenderSession::Handle *RenderSession::copy(ImageEffect::ClipInstance &clip, ImageEffect::Image &image,
                                                 bool output)
      {
        if (!_ok) {
          _images->fail("no CUDA render in this session (see its constructor)");
          return nullptr;
        }
        // (all of the upload: the device memory, and the copy or the clear, with its staging and
        // its wait, if any; enqueued only, on the plug-in's stream)
        auto timer = _images->timer(&ImageEffect::GPUTransferTimes::upload);
        const PixelLayout l(image);
        if (!_images->copyable(l, "copied to CUDA memory", /*needsData=*/!output)) {
          return nullptr;
        }
        const int w = l.width(), h = l.height();
        const size_t bytes = l.packedRow() * static_cast<size_t>(h);
        const Device &device = _stream.device();
        const std::string what = std::to_string(w) + "x" + std::to_string(h) + " " + l.componentsName + " " + l.depth;
        // (ordered before the copy on the stream: the plug-in's work there comes after both)
        Memory allocated;
        CUresult err = _work->allocate(bytes, _streamOrdered, allocated);
        if (!_work->check(err, "allocating device memory")) {
          const char *call = !_streamOrdered        ? "cuMemAlloc"
                             : device.memoryPool() ? "cuMemAllocFromPoolAsync"
                                                   : "cuMemAllocAsync";
          _images->fail(std::string(call) + " of " + std::to_string(bytes) + " bytes (" + what + "): " + errorName(err),
                        failureOf(err));
          return nullptr;
        }
        const CUdeviceptr memory = allocated.data;
        CUstream stream = static_cast<CUstream>(_stream.native());
        {
          std::lock_guard<std::mutex> lock(_allocations->mutex);
          _allocations->all.push_back(allocated);
        }
        // the output: cleared on the device, to 0 (transparent black), or float components to
        // Hooks::floatOutputClearBits (bits, 4-byte elements: the memory is packed, and a float
        // image's bytes are a multiple of 4), not the host's pixels, which the plug-in overwrites:
        // it renders "the region that should be written to" (kOfxImageEffectPropRenderWindow), and
        // nothing gives it the output's pixels before. Waited for as an upload is (upload()).
        const std::uint32_t bits = output ? GPU::outputClearBits(l, device.hooks().floatOutputClearBits) : 0;
        const bool memset = output && (bits == 0 ? device.cu().MemsetD8Async != nullptr : device.cu().MemsetD32Async != nullptr);
        if (memset) {
          err = device.withContext([&] {
            const CUresult e = bits == 0 ? device.cu().MemsetD8Async(memory, 0, bytes, stream)
                                         : device.cu().MemsetD32Async(memory, bits, bytes / 4, stream);
            return e != kCudaSuccess || _pluginStream ? e : device.cu().StreamSynchronize(stream);
          });
          if (!_work->check(err, bits == 0 ? "cuMemsetD8Async" : "cuMemsetD32Async")) {
            _images->fail("clearing " + what + " of CUDA memory (" + (bits == 0 ? "cuMemsetD8Async" : "cuMemsetD32Async") +
                          "): " + errorName(err), failureOf(err));
            return nullptr;
          }
        } else {
          err = output ? uploadFill(memory, image, bits) : upload(memory, image);
          if (err != kCudaSuccess) {
            _images->fail("copying " + what + " to CUDA memory (cuMemcpy2DAsync): " + errorName(err), failureOf(err));
            return nullptr;
          }
          if (!output) {
            _images->count(&ImageEffect::GPUTransferCounts::uploads);
          }
        }
        return new Handle(*this, clip, image, memory, static_cast<int>(l.packedRow()));
      }

      /// r is inside b
      static bool inside(const OfxRectI &r, const OfxRectI &b)
      {
        return r.x1 >= b.x1 && r.y1 >= b.y1 && r.x2 <= b.x2 && r.y2 <= b.y2;
      }

      RenderSession::Handle *RenderSession::borrow(ImageEffect::ClipInstance &clip, ImageEffect::Image &image,
                                                   const ImageEffect::GPUImagePtr &from)
      {
        const auto &kept = dynamic_cast<const KeptImage &>(*from);
        StreamWork &work = kept.work();
        const bool otherStream = &work != _work.get();
        // (the plug-in's work comes after this stream's, if it gets the stream)
        if ((otherStream || !_pluginStream) && work.pending()) {
          if (otherStream && work.inSession()) {
            _images->fail("clip " + clip.getName() + ": its image is on a stream that another render session uses",
                          GPU::SessionImages::Failure::Refused);
            return nullptr;
          }
          _images->count(&ImageEffect::GPUTransferCounts::waits);
          const std::string why = work.wait(false).why;
          if (!why.empty()) {
            _images->fail("clip " + clip.getName() + ": the render of its image, or another on its stream: " + why);
            return nullptr;
          }
        }
        const std::string error = work.error();
        if (!error.empty()) {
          _images->fail("clip " + clip.getName() + ": the render of its image, or another on its stream: " + error);
          return nullptr;
        }
        {
          // (the plug-in may release it, and the host drop it, before the work that reads it is done;
          // ~RenderSession holds on to another stream's)
          std::lock_guard<std::mutex> lock(_allocations->mutex);
          _allocations->images.push_back(from);
        }
        const OfxRectI b = image.getBounds(), &k = kept.bounds();
        const PixelLayout l(image);
        const auto rows = static_cast<CUdeviceptr>(b.y1 - k.y1), columns = static_cast<CUdeviceptr>(b.x1 - k.x1);
        const CUdeviceptr first = kept.memory() + rows * static_cast<CUdeviceptr>(kept.rowBytes()) +
          columns * static_cast<CUdeviceptr>(l.pixelBytes);
        _images->count(&ImageEffect::GPUTransferCounts::reused);
        return new Handle(*this, clip, image, first, kept.rowBytes());
      }

      ImageEffect::Image *RenderSession::setOutput(ImageEffect::ClipInstance &clip, ImageEffect::Image &image,
                                                   const OfxRectI &renderWindow)
      {
        _kept = false;
        return _images->setOutput(clip, image, renderWindow,
                                  [this](ImageEffect::ClipInstance &c, ImageEffect::Image &i, const OfxRectI &) {
                                    return copy(c, i, true);
                                  });
      }

      bool RenderSession::readOutput()
      {
        auto timer = _images->timer(&ImageEffect::GPUTransferTimes::readback);
        if (!_images->hasOutput()) {
          return false;
        }
        ImageEffect::Image &outputImage = *_images->outputImage();
        const PixelLayout l(outputImage);
        if (!l.data) {
          _images->fail("an output image without pixel data");
          return false;
        }
        // the render window only: the plug-in renders "the window (in PixelCoordinates) to render"
        // (kOfxImageEffectPropRenderWindow), and the host's other pixels stay as they are. On the
        // stream after the uploads and the plug-in's work ("the plug-in SHOULD NOT wait for final
        // asynchronous operations to complete before returning from the render action",
        // kOfxImageEffectPropCudaStream), and waited for: the session's one wait for all of them
        // (without a stream, "the plug-in SHOULD ensure that any asynchronous operations it
        // enqueues have completed before returning").
        // (an error that a session nested in this one found before is this render's too)
        const std::string earlier = _work->errorSince(_errorsBefore);
        std::string why =
          readRows(*_work, static_cast<Handle *>(_images->output())->memory(), l.bounds, l.packedRow(), outputImage,
                   _images->renderWindow());
        if (why.empty()) {
          why = earlier;
        }
        if (!why.empty()) {
          // (what the uploads read stays kept: the session's end waits again)
          _images->fail("reading the output back, after the render's work on its stream: " + why);
          return false;
        }
        _images->count(&ImageEffect::GPUTransferCounts::readbacks);
        return true;
      }

      bool RenderSession::canKeepOutput() const
      {
        return _ok && !_kept && _images->output() && !_images->failed() &&
          inside(_images->output()->getBounds(), _images->renderWindow());
      }

      ImageEffect::GPUImagePtr RenderSession::keepOutput()
      {
        if (!canKeepOutput()) {
          _images->fail("the output can't be kept (see canKeepOutput())");
          return nullptr;
        }
        // (a session nested in this one may have waited for some of its work)
        const std::string earlier = _work->errorSince(_errorsBefore);
        if (!earlier.empty()) {
          _images->fail("the output isn't kept, after an error of the work on its stream: " + earlier);
          return nullptr;
        }
        const CUdeviceptr data = static_cast<Handle *>(_images->output())->memory();
        try {
          std::lock_guard<std::mutex> lock(_allocations->mutex);
          std::vector<Memory> &all = _allocations->all;
          const auto memory = std::find_if(all.begin(), all.end(), [data](const Memory &m) { return m.data == data; });
          // (the plug-in may not have released its output: the session keeps the image too)
          _allocations->images.reserve(_allocations->images.size() + 1);
          ImageEffect::GPUImagePtr kept = std::make_shared<KeptImage>(_work, PixelLayout(*_images->output()), *memory);
          _allocations->images.push_back(kept);
          all.erase(memory);
          _work->imageKept(_pluginStream);
          _kept = true;
          _images->count(&ImageEffect::GPUTransferCounts::kept);
          return kept;
        } catch (const std::bad_alloc &) {
          _images->fail("out of host memory when the output was kept", GPU::SessionImages::Failure::OutOfMemory);
        }
        return nullptr;
      }

      ImageEffect::Image *RenderSession::getImage(ImageEffect::ClipInstance &clip, ImageEffect::Image *image)
      {
        return _images->getImage(clip, image, [this](ImageEffect::ClipInstance &c, ImageEffect::Image &i,
                                                     const OfxRectI &bounds) -> Handle * {
          const ImageEffect::GPUImagePtr &from = i.gpuImage();
          if (_ok && from && from->api() == ImageEffect::GPUImage::API::CUDA && from->device() == &_stream.device() &&
              from->available() && inside(bounds, from->bounds()) &&
              from->depth() == i.getStringProperty(kOfxImageEffectPropPixelDepth) &&
              from->components() == i.getStringProperty(kOfxImageEffectPropComponents)) {
            return borrow(c, i, from);
          }
          return copy(c, i, false);
        });
      }

      ImageEffect::GPUWaitResult readBack(const ImageEffect::GPUImage &image, ImageEffect::Image &to, const OfxRectI &r,
                                          std::string *error)
      {
        std::string why;
        ImageEffect::GPUWaitResult result = ImageEffect::GPUWaitResult::Failed;
        const auto *kept = dynamic_cast<const KeptImage *>(&image);
        const PixelLayout l(to);
        if (!kept || !kept->available()) {
          why = "the image isn't available on a CUDA device";
        } else if (!l.data || l.depth != image.depth() || l.componentsName != image.components() ||
                   !inside(r, l.bounds) || !inside(r, image.bounds())) {
          why = "no such pixels to read back, or no memory for them";
        } else if (kept->work().inSession()) {
          why = "a render session is open on the image's stream";
          result = ImageEffect::GPUWaitResult::Refused;
        } else {
          why = readRows(kept->work(), kept->memory(), image.bounds(), static_cast<size_t>(image.rowBytes()), to, r);
          if (why.empty()) {
            result = ImageEffect::GPUWaitResult::Done;
          }
        }
        if (error) {
          *error = why;
        }
        return result;
      }

    } // CUDA
  } // Host
} // OFX
