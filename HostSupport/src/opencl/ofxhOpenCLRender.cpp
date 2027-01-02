// Copyright OpenFX and contributors to the OpenFX project.
// SPDX-License-Identifier: BSD-3-Clause

// ofxhOpenCLRender.h: the render mode, and the images of an OpenCL render.

#include "ofxhOpenCLRender.h"
#include "ofxhOpenCLFunctions.h"
#include "ofxhOpenCLQueueWork.h"
#include "../gpu/ofxhGPUImages.h"
#include "../gpu/ofxhGPUPool.h"

#include "ofxGPURender.h"

#include <algorithm>
#include <cstddef>
#include <cstdint>
#include <cstdio>
#include <cstring>
#include <memory>
#include <mutex>
#include <new>
#include <string>
#include <utility>
#include <vector>

namespace OFX {
  namespace Host {
    namespace OpenCL {

      using namespace Detail;
      using GPU::PixelLayout;
      using GPU::componentCount;

      /// the plug-in supports OpenCL Buffers: kOfxImageEffectPropOpenCLRenderSupported "true" - "the
      /// host or plug-in can support OpenCL Buffers render" (ofxGPURender.h), or a stray "needed":
      /// "A host treats a plug-in's "needed" as "true"" (GPU::pluginSupports(), with a warning)
      static bool pluginBuffers(const ImageEffect::Instance &effect)
      {
        return GPU::pluginSupports(effect, kOfxImageEffectPropOpenCLRenderSupported);
      }

      /// the plug-in supports OpenCL Images: kOfxImageEffectPropOpenCLSupported "true"
      static bool pluginImages(const ImageEffect::Instance &effect)
      {
        return effect.getProps().getStringProperty(kOfxImageEffectPropOpenCLSupported) == "true";
      }

      RenderMode chooseRenderMode(const ImageEffect::Instance &effect, bool hostBuffers, bool hostImages, bool preferImages)
      {
        const bool buffers = hostBuffers && pluginBuffers(effect);
        // (the output and the connected inputs RGBA: the session's OpenCL Images are CL_RGBA)
        const bool images = hostImages && pluginImages(effect) && GPU::connectedClipsAre(effect, { kOfxImageComponentRGBA });
        if (buffers || images) {
          return images && (preferImages || !buffers) ? RenderMode::Images : RenderMode::Buffers;
        }
        return ImageEffect::canRenderOnCPU(effect) ? RenderMode::CPU : RenderMode::None;
      }

      void *currentQueue()
      {
        const ImageEffect::GPURenderScope *scope = ImageEffect::GPURenderScope::current();
        return scope && scope->api() == ImageEffect::GPURenderScope::API::OpenCL ? scope->queue() : nullptr;
      }

      bool gpuFailed(const RenderSession &session, OfxStatus st)
      {
        return session.failed() || ImageEffect::gpuRenderFailed(st);
      }

      bool cpuRetryAllowed(const ImageEffect::Instance &effect, const RenderSession &session, OfxStatus st)
      {
        return gpuFailed(session, st) && ImageEffect::canRenderOnCPU(effect);
      }

      /// kOfxImageEffectPropOpenCLEnabled may be 1: "If a plug-in and host have both set
      /// kOfxImageEffectPropOpenCLRenderSupported="true" or have both set
      /// kOfxImageEffectPropOpenCLSupported="true" then the host MAY set this property"; with a
      /// queue. Logs why not.
      static bool sessionAllowed(const ImageEffect::Instance &effect, const Queue &queue, RenderMode mode)
      {
        if (mode != RenderMode::Buffers && mode != RenderMode::Images) {
          return false; // (a CPU render: nothing to say)
        }
        const bool buffers = mode == RenderMode::Buffers;
        const char *prop = buffers ? kOfxImageEffectPropOpenCLRenderSupported : kOfxImageEffectPropOpenCLSupported;
        const bool plugin = buffers ? pluginBuffers(effect) : pluginImages(effect);
        const std::string why = !queue.device().usable() ? std::string("the device is unusable after a failed command")
                                : !queue.native() ? std::string("no command queue")
                                                  : GPU::sessionRefusal(effect, prop, plugin);
        if (!why.empty()) {
          queue.device().log(LogLevel::Error, std::string("OpenCL: no OpenCL ") + (buffers ? "Buffers" : "Images") +
                             " render (kOfxImageEffectPropOpenCLEnabled 0): " + why);
        }
        return why.empty();
      }

      /// the OpenCL Image channel type of depth (channel order CL_RGBA)
      static cl_uint channelType(const std::string &depth)
      {
        if (depth == kOfxBitDepthByte) {
          return kCLUnormInt8;
        }
        if (depth == kOfxBitDepthShort) {
          return kCLUnormInt16;
        }
        return depth == kOfxBitDepthHalf ? kCLHalfFloat : kCLFloat;
      }

      /// the output of a session in this mode can be cleared on device (clEnqueueFillBuffer,
      /// clEnqueueFillImage): OpenCL 1.2 or later (CL_DEVICE_VERSION
      /// "OpenCL<space><major_version.minor_version><space><vendor-specific information>"), and the
      /// library exports them (an OpenCL 1.1 driver behind a newer ICD loader has no entry for
      /// them). Otherwise the clear's pattern is uploaded instead. Every fill is enqueued with an
      /// output event (setOutput()): Apple's OpenCL ignores the pattern of a clEnqueueFillBuffer
      /// enqueued without one (event NULL), and the buffer then reads back as other bytes or as
      /// zeros whatever the pattern; with an event, even one released at once and never waited for,
      /// it is filled right. Confirmed by black-box probes on an M-series Mac (macOS 27, OpenCL
      /// 1.2), and reported by ILGPU, whose open pull request fixes it the same way
      /// (https://github.com/m4rs-mt/ILGPU/pull/1790).
      static bool canFill(const Device &device, bool images)
      {
        int major = 0, minor = 0;
        return (images ? device.cl().EnqueueFillImage != nullptr : device.cl().EnqueueFillBuffer != nullptr) &&
          std::sscanf(device.info().version.c_str(), "OpenCL %d.%d", &major, &minor) == 2 &&
          (major > 1 || (major == 1 && minor >= 2));
      }

      ////////////////////////////////////////////////////////////////////////////////
      // RenderSession

      /// The output of a session, kept on the device (RenderSession::keepOutput()): a buffer or an
      /// Image that the work of a Queue writes. The Queue may end before it: the work is then done
      class KeptImage : public ImageEffect::GPUImage {
      public:
        KeptImage(std::shared_ptr<QueueWork> work, const PixelLayout &l, const GPU::PoolKey &key, cl_mem mem, bool images)
          : ImageEffect::GPUImage(images ? API::OpenCLImage : API::OpenCLBuffer, &work->device(), l.bounds, l.depth,
                                  l.componentsName, images ? 0 : static_cast<int>(l.packedRow()), key.bytes)
          , _work(std::move(work)), _key(key), _mem(mem)
        {
        }
        ~KeptImage() override
        {
          try {
            _work->free(_key, _mem);
          } catch (...) {
            // (out of host memory: leaked; C.36)
          }
        }
        bool available() const override { return _work->device().usable() && !_work->unfinished(); }
        QueueWork &work() const { return *_work; }
        cl_mem mem() const { return _mem; }

      private:
        const std::shared_ptr<QueueWork> _work;
        const GPU::PoolKey _key;
        const cl_mem _mem;
      };

      /// the GPUImages that the session uses, until it ends: the inputs given from one, and the output
      /// kept. Any thread may add one
      struct RenderSession::Kept {
        std::mutex mutex;
        std::vector<ImageEffect::GPUImagePtr> images;
      };

      /// an image of the session: one of its buffers or OpenCL Images, which the session keeps until
      /// it ends (GPU::SessionResources)
      class RenderSession::Handle : public GPU::SessionImage {
      public:
        Handle(RenderSession &session, ImageEffect::ClipInstance &clip, const ImageEffect::Image &image, cl_mem mem,
               int rowBytes)
          : GPU::SessionImage(*session._images, clip, image, mem, rowBytes)
          , _mem(mem)
        {
          if (session._mode == RenderMode::Images) {
            // "when OpenCL Images are being used (kOfxImageEffectPropOpenCLSupported) the clip image
            // property kOfxImageEffectPropOpenCLImage will be set and non-null"; kOfxImagePropData,
            // "a cl_mem, if the Render action arguments includes kOfxImageEffectPropOpenCLEnabled=1",
            // is the same cl_mem
            setPointerProperty(kOfxImageEffectPropOpenCLImage, _mem);
          }
        }

        cl_mem mem() const { return _mem; }

      private:
        cl_mem _mem;
      };

      RenderSession::RenderSession(ImageEffect::Instance &effect, Queue &queue, RenderMode mode)
        : _queue(queue)
        , _work(queue._work)
        , _mode(mode)
        , _ok(sessionAllowed(effect, queue, mode))
        , _scope(effect, _ok ? ImageEffect::GPURenderScope::API::OpenCL : ImageEffect::GPURenderScope::API::CPU,
                 queue.native())
        , _resources(std::make_unique<GPU::SessionResources>(*queue.device()._pool))
        , _images(new GPU::SessionImages("OpenCL", [&queue](LogLevel level, const std::string &message) {
            queue.device().log(level, message);
          }))
        , _keptImages(std::make_unique<Kept>())
        , _errorsBefore(_work->openSession(_ok))
      {
      }

      RenderSession::~RenderSession()
      {
        // the commands that may use the buffers and Images first, unless the output is kept; then
        // the images the plug-in didn't release, and the output; then the buffers and Images go back
        // to the pool (released instead if the wait failed: OpenCL keeps a released object alive
        // while its commands run), or stay idle for the next session on the queue
        // The images of other queues that the work reads stay held until this queue's next wait:
        // their own queue may use the memory again once the last reference goes. (Only from here:
        // during the session, which holds them, the wait of a session nested in it would release
        // them before the plug-in enqueues the commands that read them)
        bool held = true;
        try {
          for (const ImageEffect::GPUImagePtr &i : _keptImages->images) {
            if (&dynamic_cast<const KeptImage &>(*i).work() != _work.get()) {
              _work->pendingCopies().keep(i);
            }
          }
        } catch (const std::bad_alloc &) {
          held = false;  // (waits for the work instead)
        }
        _work->closeSession(_ok);
        const bool wait = !_kept || !held;
        bool done = false;
        try {
          if (wait && _ok) {
            // (if it fails, what the uploads read stays kept, for the queue's next wait)
            const GPU::QueueWork::Result result = _work->wait(false);
            done = result.done;
            if (!result.error.empty()) {
              _images->log(LogLevel::Error, "waiting for the render's queue: " + result.error);
            }
          }
        } catch (...) {
          // (Hooks::driverCall or the host's logger threw: released, not kept; C.36)
        }
        _images.reset();
        if (wait) {
          _resources->end(done ? GPU::SessionResources::Ending::Keep : GPU::SessionResources::Ending::Release);
          return;
        }
        for (const auto &r : _resources->handAll()) {
          try {
            _work->free(r.first, r.second);
          } catch (...) {
            // (out of host memory: leaked; C.36)
          }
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

      /// Enqueues a copy of the pixels of rect (within image's bounds) between image's host memory
      /// and mem, a buffer (packed, as all of this library's) or an Image (images) of bounds.
      /// write: to the device, non-blocking, with its event in *event; what it reads is in host.
      static cl_int enqueueRows(const Device &device, cl_command_queue q, cl_mem mem, const OfxRectI &bounds, bool images,
                                const PixelLayout &l, const GPU::HostRows &host, cl_event *event)
      {
        const CLFunctions &cl = device.cl();
        const OfxRectI &r = host.r;
        const size_t w = static_cast<size_t>(host.width()), h = static_cast<size_t>(host.height());
        const size_t x = static_cast<size_t>(r.x1 - bounds.x1), y = static_cast<size_t>(r.y1 - bounds.y1);
        const bool write = event != nullptr;
        cl_int err = kCLSuccess;
        device.driverCall([&] {
          if (images) {
            const size_t origin[3] = { x, y, 0 };
            const size_t region[3] = { w, h, 1 };
            err = write ? cl.EnqueueWriteImage(q, mem, kCLFalse, origin, region, host.pitch(), 0, host.data(), 0, nullptr, event)
                        : cl.EnqueueReadImage(q, mem, kCLTrue, origin, region, host.pitch(), 0, host.data(), 0, nullptr, nullptr);
          } else {
            const size_t pixel = static_cast<size_t>(l.pixelBytes);
            const size_t bufferRow = static_cast<size_t>(bounds.x2 - bounds.x1) * pixel;
            const size_t bufferOrigin[3] = { x * pixel, y, 0 };
            const size_t hostOrigin[3] = { 0, 0, 0 };
            const size_t region[3] = { host.rowSize, h, 1 };
            err = write ? cl.EnqueueWriteBufferRect(q, mem, kCLFalse, bufferOrigin, hostOrigin, region, bufferRow, 0,
                                                    host.pitch(), 0, host.data(), 0, nullptr, event)
                        : cl.EnqueueReadBufferRect(q, mem, kCLTrue, bufferOrigin, hostOrigin, region, bufferRow, 0,
                                                   host.pitch(), 0, host.data(), 0, nullptr, nullptr);
          }
        });
        return err;
      }

      // (The host image's own rows, unless they are top down: then a packed copy of them, in a
      // staging buffer of the device that later copies reuse; for an OpenCL Image, also unless every
      // row starts at a multiple of the pixel size: its host data "must follow the same alignment
      // rules" as image data, "aligned to the granularity of the data representing a single pixel",
      // OpenCL 3.0 API specification, Appendix C, Alignment of Application Data Types. With 12 bytes
      // of padding on 8- or 16-byte pixels, Apple's OpenCL indeed gives wrong pixels back.)

      int RenderSession::upload(void *mem, ImageEffect::Image &image, const OfxRectI &rect)
      {
        const PixelLayout l(image);
        const bool images = _mode == RenderMode::Images;
        GPU::HostRows host(l, rect, /*toDevice=*/true, *_queue.device()._staging, /*pixelAligned=*/images);
        if (host.empty()) {
          return kCLSuccess;
        }
        // It doesn't block: the queue is in order (made without
        // CL_QUEUE_OUT_OF_ORDER_EXEC_MODE_ENABLE), so the plug-in's commands on it come after it
        // ("The plug-in SHOULD ensure that its render action enqueues any asynchronous OpenCL
        // operations onto the supplied queue", kOfxImageEffectPropOpenCLCommandQueue), and the host
        // rows are kept until the queue's next wait (PendingCopies): "The memory pointed to by ptr
        // cannot be reused by the application after the call returns" (clEnqueueWriteBuffer).
        cl_event event = nullptr;
        const cl_int err = enqueueRows(_queue.device(), static_cast<cl_command_queue>(_queue.native()),
                                       static_cast<cl_mem>(mem), l.bounds, images, l, host, &event);
        if (err == kCLSuccess) {
          _work->pendingCopies().keep(image, host.takeStaging());
          _work->addEvent(event);
        }
        return err;
      }

      /// Copies the pixels of rect from mem, a buffer or an Image (images) of bounds, to to's host
      /// memory, on q, and waits for it (a blocking read): a cl_int status
      static cl_int readRows(const Device &device, GPU::HostStaging &staging, void *queue, cl_mem mem, const OfxRectI &bounds,
                             bool images, ImageEffect::Image &to, const OfxRectI &rect)
      {
        const PixelLayout l(to);
        GPU::HostRows host(l, rect, /*toDevice=*/false, staging, /*pixelAligned=*/images);
        if (host.empty()) {
          return kCLSuccess;
        }
        const cl_int err = enqueueRows(device, static_cast<cl_command_queue>(queue), mem, bounds, images, l, host, nullptr);
        if (err == kCLSuccess) {
          host.unstage(l);
        }
        return err;
      }

      /// a shortage of device or host memory, as far as OpenCL's codes say (CL_OUT_OF_RESOURCES may
      /// be another failure of the device)
      static GPU::SessionImages::Failure failureOf(cl_int err)
      {
        return err == kCLMemObjectAllocationFailure || err == kCLOutOfResources || err == kCLOutOfHostMemory
          ? GPU::SessionImages::Failure::OutOfMemory : GPU::SessionImages::Failure::Other;
      }

      RenderSession::Handle *RenderSession::copy(ImageEffect::ClipInstance &clip, ImageEffect::Image &image,
                                                 const OfxRectI &rect, bool output)
      {
        if (!_ok) {
          _images->fail("no OpenCL render in this session (see its constructor)");
          return nullptr;
        }
        // (all of the upload: the device memory, and the copy or the clear with its staging,
        // enqueued, not waited for)
        auto timer = _images->timer(&ImageEffect::GPUTransferTimes::upload);
        const PixelLayout l(image);
        const int w = l.width(), h = l.height();
        if (!_images->copyable(l, "an OpenCL buffer or image", /*needsData=*/!output)) {
          return nullptr;
        }
        const bool images = _mode == RenderMode::Images;
        const size_t packed = l.packedRow(), bytes = packed * static_cast<size_t>(h);
        const Device &device = _queue.device();
        const CLFunctions &cl = device.cl();
        // the output: its pixels cleared (all of its bounds), not the host's, which the plug-in
        // overwrites: it renders "the region that should be written to"
        // (kOfxImageEffectPropRenderWindow), and nothing gives it the output's pixels before. To 0
        // (transparent black), or float components to Hooks::floatOutputClearBits (bits). Enqueued,
        // as an input's write is (upload()). Where the device can't clear it (canFill()), the
        // pattern is uploaded instead, from the device's fill host buffer (GPU::HostFill), never the
        // host's output image (the host's, which it may write before readOutput()), and not waited
        // for either: that buffer is kept until the session's wait.
        const bool clear = output && canFill(device, images);
        const std::uint32_t bits = GPU::outputClearBits(l, device.hooks().floatOutputClearBits);
        const auto fill = [&](cl_mem m) {
          cl_int e = kCLSuccess;
          // (never without an output event: Apple's OpenCL ignores the pattern of a clEnqueueFillBuffer
          // enqueued without one; see canFill())
          cl_event event = nullptr;
          cl_command_queue q = static_cast<cl_command_queue>(_queue.native());
          device.driverCall([&] {
            if (images) {
              // ("the fill color is a four component RGBA floating-point color value if the image
              // channel data type is not an unnormalized signed or unsigned integer type": for
              // CL_FLOAT, the bits as they are, a NaN's payload included, on the drivers tried:
              // Apple's, NVIDIA's)
              float colour[4];
              for (float &c : colour) {
                std::memcpy(&c, &bits, sizeof c);
              }
              const size_t origin[3] = { 0, 0, 0 };
              const size_t region[3] = { static_cast<size_t>(w), static_cast<size_t>(h), 1 };
              e = cl.EnqueueFillImage(q, m, colour, origin, region, 0, nullptr, &event);
            } else {
              // (pattern_size "must be one of {1, 2, 4, 8, 16, 32, 64, 128}", and size "must be a
              // multiple of pattern_size": the largest such size up to 8 that divides it; a float
              // image's size is a multiple of 4)
              unsigned char pattern[8];
              GPU::fillPattern(reinterpret_cast<char *>(pattern), sizeof pattern, bits);
              size_t patternSize = sizeof pattern;
              while (bytes % patternSize != 0) {
                patternSize /= 2;
              }
              e = cl.EnqueueFillBuffer(q, m, pattern, patternSize, 0, bytes, 0, nullptr, &event);
            }
          });
          if (e == kCLSuccess) {
            _work->addEvent(event);
          }
          return e;
        };
        const auto uploadFill = [&](cl_mem m) {
          std::shared_ptr<const char> f = _queue.device()._fills->get(bytes, bits);
          if (!f) {
            return kCLOutOfHostMemory;
          }
          cl_int e = kCLSuccess;
          cl_event event = nullptr;
          cl_command_queue q = static_cast<cl_command_queue>(_queue.native());
          device.driverCall([&] {
            if (images) {
              const size_t origin[3] = { 0, 0, 0 };
              const size_t region[3] = { static_cast<size_t>(w), static_cast<size_t>(h), 1 };
              e = cl.EnqueueWriteImage(q, m, kCLFalse, origin, region, packed, 0, f.get(), 0, nullptr, &event);
            } else {
              e = cl.EnqueueWriteBuffer(q, m, kCLFalse, 0, bytes, f.get(), 0, nullptr, &event);
            }
          });
          if (e == kCLSuccess) {
            _work->pendingCopies().keep(std::move(f));
            _work->addEvent(event);
          }
          return e;
        };
        Handle *handle = make(clip, image, [&](void *mem) {
          cl_mem m = static_cast<cl_mem>(mem);
          return !output ? upload(m, image, rect) : clear ? fill(m) : uploadFill(m);
        });
        if (handle && !output) {
          _images->count(&ImageEffect::GPUTransferCounts::uploads);
        }
        return handle;
      }

      RenderSession::Handle *RenderSession::make(ImageEffect::ClipInstance &clip, const ImageEffect::Image &image,
                                                 const std::function<int(void *mem)> &init)
      {
        const PixelLayout l(image);
        const int w = l.width(), h = l.height();
        const bool images = _mode == RenderMode::Images;
        if (images && l.components != 4) {
          // OFX doesn't say which OpenCL Image format other components have
          _images->fail("an image of components " + l.componentsName + " can't be an OpenCL Image (RGBA only)");
          return nullptr;
        }
        const Device &device = _queue.device();
        const CLFunctions &cl = device.cl();
        cl_context context = static_cast<cl_context>(device.nativeContext());
        cl_int err = kCLSuccess;
        GPU::PoolKey key;
        key.bytes = l.packedRow() * static_cast<size_t>(h);
        if (images) {
          key.kind = 1;
          key.width = w;
          key.height = h;
          key.format = channelType(l.depth);
        }
        const auto create = [&]() -> void * {
          cl_mem made = nullptr;
          device.driverCall([&] {
            if (images) {
              const cl_image_format format = { kCLRGBA, channelType(l.depth) };
              made = cl.CreateImage2D(context, kCLMemReadWrite, &format, static_cast<size_t>(w), static_cast<size_t>(h), 0,
                                      nullptr, &err);
            } else {
              made = cl.CreateBuffer(context, kCLMemReadWrite, key.bytes, nullptr, &err);
            }
          });
          return made;
        };
        // (first one that earlier work on this queue used: the commands on it come after that work)
        const auto take = [&]() -> cl_mem {
          void *idle = _work->takeIdle(key);
          if (idle) {
            _resources->adopt(key, idle);
            return static_cast<cl_mem>(idle);
          }
          void *taken = _resources->take(key, create);
          if (!taken && _work->clearIdle() > 0) {
            taken = _resources->take(key, create);
          }
          return static_cast<cl_mem>(taken);
        };
        cl_mem mem = take();
        if (mem) {
          err = init(mem);
          // OpenCL may allocate the memory at its first use: if that fails while the pool holds
          // idle memory, that is given back and the buffer made again, once. This catches the
          // failures that the enqueue call reports. A driver that reports one only when the
          // non-blocking write or fill runs gives it in the command's event: readOutput() then
          // fails the render after its wait (QueueWork::waitForDevice()), with no retry here, since the
          // plug-in's commands already ran after it; the host may render on the CPU instead
          if ((err == kCLMemObjectAllocationFailure || err == kCLOutOfResources) &&
              _resources->clearPool() + _work->clearIdle() > 0) {
            _resources->discard(mem);
            mem = take();
            if (mem) {
              err = init(mem);
            }
          }
        }
        if (!mem || err != kCLSuccess) {
          _images->fail(std::string(images ? "an OpenCL Image of " : "an OpenCL buffer of ") + std::to_string(w) + "x" +
               std::to_string(h) + " " + l.componentsName + " " + l.depth + ": " + errorName(err), failureOf(err));
          return nullptr;
        }
        // "OpenCL Images do not have the concept of row bytes": 0 for them
        return new Handle(*this, clip, image, mem, images ? 0 : static_cast<int>(l.packedRow()));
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
        QueueWork &work = kept.work();
        if (&work != _work.get() && work.pending()) {
          if (work.inSession()) {
            _images->fail("clip " + clip.getName() + ": its image is on a queue that another render session uses",
                          GPU::SessionImages::Failure::Refused);
            return nullptr;
          }
          _images->count(&ImageEffect::GPUTransferCounts::waits);
          const std::string why = work.wait(false).why;
          if (!why.empty()) {
            _images->fail("clip " + clip.getName() + ": the render of its image, or another on its queue: " + why);
            return nullptr;
          }
        }
        const std::string error = work.error();
        if (!error.empty()) {
          _images->fail("clip " + clip.getName() + ": the render of its image, or another on its queue: " + error);
          return nullptr;
        }
        {
          // (the plug-in may release it, and the host drop it, before the work that reads it is done;
          // ~RenderSession holds on to another queue's)
          std::lock_guard<std::mutex> lock(_keptImages->mutex);
          _keptImages->images.push_back(from);
        }
        const OfxRectI b = image.getBounds(), &k = kept.bounds();
        Handle *handle = nullptr;
        if (b.x1 == k.x1 && b.y1 == k.y1 && b.x2 == k.x2 && b.y2 == k.y2) {
          handle = new Handle(*this, clip, image, kept.mem(), kept.rowBytes());
        } else {
          // a part: a cl_mem has no offset for the plug-in to start at, so a copy made on the device
          auto timer = _images->timer(&ImageEffect::GPUTransferTimes::upload);
          handle = make(clip, image, [&](void *mem) { return copyPart(kept.mem(), k, mem, b, PixelLayout(image).pixelBytes); });
          if (!handle) {
            return nullptr;
          }
          _images->count(&ImageEffect::GPUTransferCounts::copies);
        }
        _images->count(&ImageEffect::GPUTransferCounts::reused);
        return handle;
      }

      int RenderSession::copyPart(void *from, const OfxRectI &fromBounds, void *to, const OfxRectI &part, int pixelBytes)
      {
        const Device &device = _queue.device();
        const CLFunctions &cl = device.cl();
        cl_command_queue q = static_cast<cl_command_queue>(_queue.native());
        cl_mem src = static_cast<cl_mem>(from), dst = static_cast<cl_mem>(to);
        const size_t x = static_cast<size_t>(part.x1 - fromBounds.x1), y = static_cast<size_t>(part.y1 - fromBounds.y1);
        const size_t w = static_cast<size_t>(part.x2 - part.x1), h = static_cast<size_t>(part.y2 - part.y1);
        const size_t zero[3] = { 0, 0, 0 };
        cl_int err = kCLSuccess;
        cl_event event = nullptr;
        device.driverCall([&] {
          if (_mode == RenderMode::Images) {
            const size_t origin[3] = { x, y, 0 };
            const size_t region[3] = { w, h, 1 };
            err = cl.EnqueueCopyImage(q, src, dst, origin, zero, region, 0, nullptr, &event);
          } else {
            const size_t pixel = static_cast<size_t>(pixelBytes);
            const size_t origin[3] = { x * pixel, y, 0 };
            const size_t region[3] = { w * pixel, h, 1 };
            const size_t fromRow = static_cast<size_t>(fromBounds.x2 - fromBounds.x1) * pixel;
            err = cl.EnqueueCopyBufferRect(q, src, dst, origin, zero, region, fromRow, 0, w * pixel, 0, 0, nullptr, &event);
          }
        });
        if (err == kCLSuccess) {
          _work->addEvent(event);
        }
        return err;
      }

      ImageEffect::Image *RenderSession::setOutput(ImageEffect::ClipInstance &clip, ImageEffect::Image &image,
                                                   const OfxRectI &renderWindow)
      {
        _kept = false;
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
        // (an error that a session nested in this one found before is this render's too)
        const std::string earlier = _work->errorSince(_errorsBefore);
        // the session's one wait: for the uploads and the plug-in's commands, and the renders before
        // on the queue
        std::string why = _work->wait(true).why;
        if (why.empty()) {
          why = earlier;
        }
        if (!why.empty()) {
          _images->fail("the render's commands, or earlier ones on its queue: " + why);
          return false;
        }
        // the render window only: the plug-in renders "the window (in PixelCoordinates) to render"
        // (kOfxImageEffectPropRenderWindow), and the host's other pixels stay as they are
        const cl_int err = readRows(_queue.device(), *_queue.device()._staging, _queue.native(),
                                    static_cast<Handle *>(_images->output())->mem(), _images->output()->getBounds(),
                                    _mode == RenderMode::Images, outputImage, _images->renderWindow());
        if (err != kCLSuccess) {
          _images->fail("reading the output back: " + errorName(err));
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
          _images->fail("the output isn't kept, after an error of the work on its queue: " + earlier);
          return nullptr;
        }
        // (nothing waits for the queue: "Issues all previously queued OpenCL commands in a
        // command-queue to the device", clFlush, so that they start before the next render)
        const Device &device = _queue.device();
        cl_int err = kCLSuccess;
        device.driverCall([&] { err = device.cl().Flush(static_cast<cl_command_queue>(_queue.native())); });
        if (err != kCLSuccess) {
          // (it asks for no device memory: CL_OUT_OF_RESOURCES is then the failure of some work)
          _images->fail("clFlush: " + errorName(err));
          return nullptr;
        }
        cl_mem mem = static_cast<Handle *>(_images->output())->mem();
        try {
          std::lock_guard<std::mutex> lock(_keptImages->mutex);
          // (the plug-in may not have released its output: the session keeps the image too)
          _keptImages->images.reserve(_keptImages->images.size() + 1);
          ImageEffect::GPUImagePtr kept =
            std::make_shared<KeptImage>(_work, PixelLayout(*_images->output()), _resources->keyOf(mem), mem, _mode == RenderMode::Images);
          _resources->hand(mem);
          _keptImages->images.push_back(kept);
          _work->imageKept(true);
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
                                                     const OfxRectI &r) -> Handle * {
          const ImageEffect::GPUImagePtr &from = i.gpuImage();
          const auto api = _mode == RenderMode::Images ? ImageEffect::GPUImage::API::OpenCLImage
                                                       : ImageEffect::GPUImage::API::OpenCLBuffer;
          if (_ok && from && from->api() == api && from->device() == &_queue.device() && from->available() &&
              inside(r, from->bounds()) && from->depth() == i.getStringProperty(kOfxImageEffectPropPixelDepth) &&
              from->components() == i.getStringProperty(kOfxImageEffectPropComponents)) {
            return borrow(c, i, from);
          }
          return copy(c, i, r, false);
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
          why = "the image isn't available on an OpenCL device";
        } else if (!l.data || l.depth != image.depth() || l.componentsName != image.components() ||
                   !inside(r, l.bounds) || !inside(r, image.bounds())) {
          why = "no such pixels to read back, or no memory for them";
        } else if (kept->work().inSession()) {
          why = "a render session is open on the image's queue";
          result = ImageEffect::GPUWaitResult::Refused;
        } else {
          why = kept->work().wait(true).why;
          if (why.empty()) {
            // (on a queue of its own: the image's may have ended, and its work is done)
            Queue queue(kept->work().device());
            const cl_int err = !queue.native() ? kCLSuccess
                                               : readRows(queue.device(), kept->work().staging(), queue.native(), kept->mem(),
                                                          image.bounds(), image.api() == ImageEffect::GPUImage::API::OpenCLImage,
                                                          to, r);
            why = !queue.native() ? queue.error() : err != kCLSuccess ? "reading the image back: " + errorName(err) : "";
          }
          if (why.empty()) {
            result = ImageEffect::GPUWaitResult::Done;
          }
        }
        if (error) {
          *error = why;
        }
        return result;
      }

    } // OpenCL
  } // Host
} // OFX
