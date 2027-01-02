// Copyright OpenFX and contributors to the OpenFX project.
// SPDX-License-Identifier: BSD-3-Clause

// ofxhOpenCLRender.h: the render mode, and the images of an OpenCL render.

#include "ofxhOpenCLRender.h"
#include "ofxhOpenCLFunctions.h"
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
#include <string>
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

      /// The events of the non-blocking writes and fills (transfer(), copy()): clFinish doesn't
      /// report a command that failed, its event does ("CL_EVENT_COMMAND_EXECUTION_STATUS ... Error
      /// code given by a negative integer value", clGetEventInfo). Any thread may add one (inputs
      /// fetched from the multi-thread suite).
      struct RenderSession::Events {
        std::mutex mutex;
        std::vector<cl_event> events;
      };

      RenderSession::RenderSession(ImageEffect::Instance &effect, Queue &queue, RenderMode mode)
        : _queue(queue)
        , _mode(mode)
        , _ok(sessionAllowed(effect, queue, mode))
        , _scope(effect, _ok ? ImageEffect::GPURenderScope::API::OpenCL : ImageEffect::GPURenderScope::API::CPU,
                 queue.native())
        , _resources(std::make_unique<GPU::SessionResources>(*queue.device()._pool))
        , _images(new GPU::SessionImages("OpenCL", [&queue](LogLevel level, const std::string &message) {
            queue.device().log(level, message);
          }))
        , _events(std::make_unique<Events>())
      {
      }

      std::string RenderSession::checkEvents()
      {
        std::vector<cl_event> events;
        {
          std::lock_guard<std::mutex> lock(_events->mutex);
          events.swap(_events->events);
        }
        const Device &device = _queue.device();
        const CLFunctions &cl = device.cl();
        std::string failure;
        device.driverCall([&] {
          for (cl_event e : events) {
            cl_int status = kCLSuccess;
            const cl_int err = cl.GetEventInfo(e, kCLEventCommandExecutionStatus, sizeof status, &status, nullptr);
            if (failure.empty() && (err != kCLSuccess || status < 0)) {
              failure = err != kCLSuccess ? "clGetEventInfo: " + errorName(err) : errorName(status);
            }
            cl.ReleaseEvent(e);
          }
        });
        return failure;
      }

      RenderSession::~RenderSession()
      {
        // the commands that may use the buffers and Images first (the uploads not waited for
        // included, whose host memory goes then); then the images the plug-in didn't release, and
        // the output; then the buffers and Images go back to the pool (released instead if the wait
        // failed: OpenCL keeps a released object alive while its commands run)
        bool finished = false;
        try {
          finished = _resources->all().empty() || _queue.finish();
          if (finished) {
            const std::string failure = checkEvents();
            if (!failure.empty()) {
              _images->log(LogLevel::Error, "an upload failed: " + failure);
            }
          }
        } catch (...) {
          // (Hooks::driverCall or the host's logger threw: released, not kept; C.36)
        }
        try {
          // the host memory of the uploads: released after the wait; leaked if it failed or threw,
          // since a write may still read it (SessionImages::abandonPending()). (Their events are
          // leaked then too: releasing one would need the driver that just failed.)
          if (!finished) {
            _images->abandonPending();
          }
        } catch (...) {
          // (the host's logger threw)
        }
        _images.reset();
        _resources->end(finished ? GPU::SessionResources::Ending::Keep : GPU::SessionResources::Ending::Release);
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

      int RenderSession::transfer(void *memory, ImageEffect::Image &image, const OfxRectI &rect, bool write)
      {
        cl_mem mem = static_cast<cl_mem>(memory);
        const PixelLayout l(image);
        // (the host image's own rows, unless they are top down: then a packed copy of them, in a
        // staging buffer of the device that later copies reuse; for
        // an OpenCL Image, also unless every row starts at a multiple of the pixel size: its host
        // data "must follow the same alignment rules" as image data, "aligned to the granularity of
        // the data representing a single pixel", OpenCL 3.0 API specification, Appendix C,
        // Alignment of Application Data Types. With 12 bytes of padding on 8- or 16-byte pixels,
        // Apple's OpenCL indeed gives wrong pixels back.)
        GPU::HostRows host(l, rect, write, *_queue.device()._staging, /*pixelAligned=*/_mode == RenderMode::Images);
        if (host.empty()) {
          return kCLSuccess;
        }
        const OfxRectI &r = host.r;
        const int w = host.width(), h = host.height();
        const size_t pitch = host.pitch();
        char *rows = host.data();
        const Device &device = _queue.device();
        const CLFunctions &cl = device.cl();
        cl_command_queue q = static_cast<cl_command_queue>(_queue.native());
        cl_int err = kCLSuccess;
        // A write (an input's) doesn't block: the queue is in order (made without
        // CL_QUEUE_OUT_OF_ORDER_EXEC_MODE_ENABLE), so the plug-in's commands on it come after it
        // ("The plug-in SHOULD ensure that its render action enqueues any asynchronous OpenCL
        // operations onto the supplied queue", kOfxImageEffectPropOpenCLCommandQueue), and the host
        // rows are kept until the session's next wait (keepUntilFence()): "The memory pointed to by
        // ptr cannot be reused by the application after the call returns" (clEnqueueWriteBuffer).
        // A read blocks: the host reads the pixels next.
        const cl_bool blocking = write ? kCLFalse : kCLTrue;
        cl_event event = nullptr;
        cl_event *done = write ? &event : nullptr;
        device.driverCall([&] {
          if (_mode == RenderMode::Images) {
            const size_t origin[3] = { static_cast<size_t>(r.x1 - l.bounds.x1), static_cast<size_t>(r.y1 - l.bounds.y1), 0 };
            const size_t region[3] = { static_cast<size_t>(w), static_cast<size_t>(h), 1 };
            err = write ? cl.EnqueueWriteImage(q, mem, blocking, origin, region, pitch, 0, rows, 0, nullptr, done)
                        : cl.EnqueueReadImage(q, mem, blocking, origin, region, pitch, 0, rows, 0, nullptr, nullptr);
          } else {
            // the device buffer is packed: (width * pixel bytes) per row
            const size_t bufferRow = l.packedRow();
            const size_t bufferOrigin[3] = { static_cast<size_t>(r.x1 - l.bounds.x1) * static_cast<size_t>(l.pixelBytes),
                                             static_cast<size_t>(r.y1 - l.bounds.y1), 0 };
            const size_t hostOrigin[3] = { 0, 0, 0 };
            const size_t region[3] = { host.rowSize, static_cast<size_t>(h), 1 };
            err = write ? cl.EnqueueWriteBufferRect(q, mem, blocking, bufferOrigin, hostOrigin, region, bufferRow, 0, pitch, 0,
                                                    rows, 0, nullptr, done)
                        : cl.EnqueueReadBufferRect(q, mem, blocking, bufferOrigin, hostOrigin, region, bufferRow, 0, pitch, 0,
                                                   rows, 0, nullptr, nullptr);
          }
        });
        if (err == kCLSuccess) {
          if (write) {
            {
              std::lock_guard<std::mutex> lock(_events->mutex);
              _events->events.push_back(event);
            }
            _images->keepUntilFence(image, host.takeStaging());
          } else {
            host.unstage(l);
          }
        }
        return err;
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
        if (!_images->copyable(l, "an OpenCL buffer or image")) {
          return nullptr;
        }
        const bool images = _mode == RenderMode::Images;
        if (images && l.components != 4) {
          // OFX doesn't say which OpenCL Image format other components have
          _images->fail("an image of components " + l.componentsName + " can't be an OpenCL Image (RGBA only)");
          return nullptr;
        }
        const size_t packed = l.packedRow();
        const Device &device = _queue.device();
        const CLFunctions &cl = device.cl();
        cl_context context = static_cast<cl_context>(device.nativeContext());
        cl_int err = kCLSuccess;
        GPU::PoolKey key;
        key.bytes = packed * static_cast<size_t>(h);
        if (images) {
          key.kind = 1;
          key.width = w;
          key.height = h;
          key.format = channelType(l.depth);
        }
        const auto make = [&]() -> void * {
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
        // the output: its pixels cleared (all of its bounds), not the host's, which the plug-in
        // overwrites: it renders "the region that should be written to"
        // (kOfxImageEffectPropRenderWindow), and nothing gives it the output's pixels before. To 0
        // (transparent black), or float components to Hooks::floatOutputClearBits (bits). Enqueued,
        // as an input's write is (transfer()). Where the device can't clear it (canFill()), the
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
              while (key.bytes % patternSize != 0) {
                patternSize /= 2;
              }
              e = cl.EnqueueFillBuffer(q, m, pattern, patternSize, 0, key.bytes, 0, nullptr, &event);
            }
          });
          if (e == kCLSuccess) {
            std::lock_guard<std::mutex> lock(_events->mutex);
            _events->events.push_back(event);
          }
          return e;
        };
        const auto upload = [&](cl_mem m) {
          std::shared_ptr<const char> f = _queue.device()._fills->get(key.bytes, bits);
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
              e = cl.EnqueueWriteBuffer(q, m, kCLFalse, 0, key.bytes, f.get(), 0, nullptr, &event);
            }
          });
          if (e == kCLSuccess) {
            {
              std::lock_guard<std::mutex> lock(_events->mutex);
              _events->events.push_back(event);
            }
            _images->keepUntilFence(std::move(f));
          }
          return e;
        };
        const auto init = [&](cl_mem m) {
          return !output ? transfer(m, image, rect, /*write=*/true) : clear ? fill(m) : upload(m);
        };
        cl_mem mem = static_cast<cl_mem>(_resources->take(key, make));
        if (mem) {
          err = init(mem);
          // OpenCL may allocate the memory at its first use: if that fails while the pool holds
          // idle memory, that is given back and the buffer made again, once. This catches the
          // failures that the enqueue call reports. A driver that reports one only when the
          // non-blocking write or fill runs gives it in the command's event: readOutput() then
          // fails the render after its wait (checkEvents()), with no retry here, since the
          // plug-in's commands already ran after it; the host may render on the CPU instead
          if ((err == kCLMemObjectAllocationFailure || err == kCLOutOfResources) && _resources->clearPool() > 0) {
            _resources->discard(mem);
            mem = static_cast<cl_mem>(_resources->take(key, make));
            if (mem) {
              err = init(mem);
            }
          }
        }
        if (!mem || err != kCLSuccess) {
          _images->fail(std::string(images ? "an OpenCL Image of " : "an OpenCL buffer of ") + std::to_string(w) + "x" +
               std::to_string(h) + " " + l.componentsName + " " + l.depth + ": " + errorName(err));
          return nullptr;
        }
        // "OpenCL Images do not have the concept of row bytes": 0 for them
        return new Handle(*this, clip, image, mem, images ? 0 : static_cast<int>(packed));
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
        // the session's one wait: for the uploads and the plug-in's commands
        if (!_queue.finish()) {
          _images->fail("the render's commands failed (clFinish)");
          return false;
        }
        // (the uploads are done: their host memory can go; a failed one fails the render)
        _images->fenced();
        const std::string failure = checkEvents();
        if (!failure.empty()) {
          _images->fail("an upload failed: " + failure);
          return false;
        }
        ImageEffect::Image &outputImage = *_images->outputImage();
        if (!outputImage.getPointerProperty(kOfxImagePropData)) {
          _images->fail("an output image without pixel data");
          return false;
        }
        // the render window only: the plug-in renders "the window (in PixelCoordinates) to render"
        // (kOfxImageEffectPropRenderWindow), and the host's other pixels stay as they are
        const cl_int err = transfer(static_cast<Handle *>(_images->output())->mem(), outputImage, _images->renderWindow(),
                                    /*write=*/false);
        if (err != kCLSuccess) {
          _images->fail("reading the output back: " + errorName(err));
          return false;
        }
        return true;
      }

      ImageEffect::Image *RenderSession::getImage(ImageEffect::ClipInstance &clip, ImageEffect::Image *image)
      {
        return _images->getImage(clip, image, [this](ImageEffect::ClipInstance &c, ImageEffect::Image &i,
                                                     const OfxRectI &r) { return copy(c, i, r, false); });
      }

    } // OpenCL
  } // Host
} // OFX
