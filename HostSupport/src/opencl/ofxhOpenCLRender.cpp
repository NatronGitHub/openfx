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
#include <cstring>
#include <memory>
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
        const std::string why = !queue.native() ? std::string("no command queue") : GPU::sessionRefusal(effect, prop, plugin);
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
      {
      }

      RenderSession::~RenderSession()
      {
        // the images the plug-in didn't release, and the output; then the buffers and Images go back
        // to the pool once the commands that may use them are done (released instead if that
        // fails: OpenCL keeps a released object alive while its commands run)
        _images.reset();
        bool finished = false;
        try {
          finished = _resources->all().empty() || _queue.finish();
        } catch (...) {
          // (Hooks::driverCall threw: released, not kept; C.36)
        }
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

      int RenderSession::transfer(void *memory, const ImageEffect::Image &image, const OfxRectI &rect, bool write)
      {
        cl_mem mem = static_cast<cl_mem>(memory);
        const PixelLayout l(image);
        // (the host image's own rows, unless they are top down: then a packed copy of them; for
        // an OpenCL Image, also unless every row starts at a multiple of the pixel size: its host
        // data "must follow the same alignment rules" as image data, "aligned to the granularity of
        // the data representing a single pixel", OpenCL 3.0 API specification, Appendix C,
        // Alignment of Application Data Types. With 12 bytes of padding on 8- or 16-byte pixels,
        // Apple's OpenCL indeed gives wrong pixels back.)
        GPU::HostRows host(l, rect, write, /*pixelAligned=*/_mode == RenderMode::Images);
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
        // (blocking: the host rows are read or written only during the call)
        device.driverCall([&] {
          if (_mode == RenderMode::Images) {
            const size_t origin[3] = { static_cast<size_t>(r.x1 - l.bounds.x1), static_cast<size_t>(r.y1 - l.bounds.y1), 0 };
            const size_t region[3] = { static_cast<size_t>(w), static_cast<size_t>(h), 1 };
            err = write ? cl.EnqueueWriteImage(q, mem, kCLTrue, origin, region, pitch, 0, rows, 0, nullptr, nullptr)
                        : cl.EnqueueReadImage(q, mem, kCLTrue, origin, region, pitch, 0, rows, 0, nullptr, nullptr);
          } else {
            // the device buffer is packed: (width * pixel bytes) per row
            const size_t bufferRow = l.packedRow();
            const size_t bufferOrigin[3] = { static_cast<size_t>(r.x1 - l.bounds.x1) * static_cast<size_t>(l.pixelBytes),
                                             static_cast<size_t>(r.y1 - l.bounds.y1), 0 };
            const size_t hostOrigin[3] = { 0, 0, 0 };
            const size_t region[3] = { host.rowSize, static_cast<size_t>(h), 1 };
            err = write ? cl.EnqueueWriteBufferRect(q, mem, kCLTrue, bufferOrigin, hostOrigin, region, bufferRow, 0, pitch, 0,
                                                    rows, 0, nullptr, nullptr)
                        : cl.EnqueueReadBufferRect(q, mem, kCLTrue, bufferOrigin, hostOrigin, region, bufferRow, 0, pitch, 0,
                                                   rows, 0, nullptr, nullptr);
          }
        });
        if (err == kCLSuccess && !write) {
          host.unstage(l);
        }
        return err;
      }

      RenderSession::Handle *RenderSession::copy(ImageEffect::ClipInstance &clip, const ImageEffect::Image &image,
                                                 const OfxRectI &rect)
      {
        if (!_ok) {
          _images->fail("no OpenCL render in this session (see its constructor)");
          return nullptr;
        }
        // (all of the upload: the device memory, and the copy with its staging and its wait, if any)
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
        cl_mem mem = static_cast<cl_mem>(_resources->take(key, make));
        if (mem) {
          err = transfer(mem, image, rect, /*write=*/true);
          // OpenCL may allocate the memory at its first use: if that fails while the pool holds
          // idle memory, that is given back and the buffer made again, once
          if ((err == kCLMemObjectAllocationFailure || err == kCLOutOfResources) && _resources->clearPool() > 0) {
            _resources->discard(mem);
            mem = static_cast<cl_mem>(_resources->take(key, make));
            if (mem) {
              err = transfer(mem, image, rect, /*write=*/true);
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
        return _images->setOutput(clip, image, renderWindow, [this](ImageEffect::ClipInstance &c, const ImageEffect::Image &i,
                                                                    const OfxRectI &r) { return copy(c, i, r); });
      }

      bool RenderSession::readOutput()
      {
        auto timer = _images->timer(&ImageEffect::GPUTransferTimes::readback);
        if (!_images->hasOutput()) {
          return false;
        }
        if (!_queue.finish()) {
          _images->fail("the render's commands failed (clFinish)");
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
        return _images->getImage(clip, image, [this](ImageEffect::ClipInstance &c, const ImageEffect::Image &i,
                                                     const OfxRectI &r) { return copy(c, i, r); });
      }

    } // OpenCL
  } // Host
} // OFX
