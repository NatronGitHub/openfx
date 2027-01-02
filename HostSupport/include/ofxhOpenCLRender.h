#ifndef OFXH_OPENCL_RENDER_H
#define OFXH_OPENCL_RENDER_H

// Copyright OpenFX and contributors to the OpenFX project.
// SPDX-License-Identifier: BSD-3-Clause

/** @file ofxhOpenCLRender.h

  OpenCL renders of HostSupport effect instances (ofxGPURender.h, OFX 1.5), on the devices and
  queues of ofxhOpenCLDevice.h. Part of openfx::HostSupportOpenCL.

  - chooseRenderMode(): the CPU, OpenCL Buffers or OpenCL Images, from
    kOfxImageEffectPropOpenCLRenderSupported (Buffers), kOfxImageEffectPropOpenCLSupported
    (Images) and kOfxImageEffectPropCPURenderSupported, and the CPU retry after a failed render;
  - RenderSession: the render actions of one render (Begin/Render/EndSequenceRender) with
    kOfxImageEffectPropOpenCLEnabled 1 and kOfxImageEffectPropOpenCLCommandQueue (an
    ImageEffect::GPURenderScope), and the images the host's ClipInstance::getImage() returns
    meanwhile: the CPU images it would return, copied to OpenCL buffers ("When rendering using
    OpenCL Buffers, the cl_mem of the buffers are retrieved using kOfxImagePropData") or images
    ("When rendering using OpenCL Images, the cl_mem of the images are retrieved using
    kOfxImageEffectPropOpenCLImage"); the output is copied back to the host's output image.

  The images have the bounds, depth and components of the CPU images, with no conversion. The
  rows are bottom up, as in CPU memory: this library's rule for all its devices (CUDA, Metal,
  OpenCL, buffers and images; kOfxImagePropRowBytes is positive). Buffers are packed
  (kOfxImagePropRowBytes is the width times the pixel size); OpenCL Images are 2D images of
  channel order CL_RGBA, of channel type
  CL_UNORM_INT8, CL_UNORM_INT16, CL_HALF_FLOAT or CL_FLOAT (byte, short, half, float). The OpenCL 1.1
  minimum list of image formats (5.3.2.1) has CL_RGBA with these four types, and CL_BGRA with
  CL_UNORM_INT8 only: CL_RGBA is the one channel order in OFX's RGBA order for every depth. OFX
  doesn't say how other components map to OpenCL
  Images, so chooseRenderMode() uses Images only when the clips are RGBA (Buffers or the CPU
  otherwise); the session also refuses another image (it fails, and the host may render on the
  CPU).

  The buffers and Images come from the Device's pool (Hooks::bufferPoolBytes): an idle one of the
  same size (and, for an Image, format) left by an earlier render, else a new one. The session keeps
  each one until it ends, then waits for its queue (clFinish) and gives them back (after keepOutput(),
  without a wait, to the Queue, for its next render): an image that the
  plug-in releases (clipReleaseImage) keeps its device memory until then, so a session's peak device
  memory is that of all the images it fetched, as with CUDA and Metal. An input's bounds are copied
  whole; the output is cleared, all of its bounds, to 0 (clEnqueueFillBuffer, clEnqueueFillImage:
  transparent black), or a float output to Hooks::floatOutputClearBits, not copied from the host,
  since the plug-in writes its render window, so that no pixel of an earlier render (of any effect)
  that a reused one holds is read back. Where the device can't clear it, the clear's pattern is
  uploaded to it instead, from a host buffer of the Device (freed by trimBufferPool() and with the
  Device), never the host's output pixels: before OpenCL 1.2, or when the library doesn't export the
  fills. Each fill is enqueued with an output event: Apple's OpenCL ignores the pattern of a
  clEnqueueFillBuffer enqueued without one. The uploads and the clear don't block
  (clEnqueueWriteBufferRect, clEnqueueWriteImage, clEnqueueWriteBuffer, the fills): the queue is in
  order, so the plug-in's commands on it come after them, and the host memory they read (the inputs'
  images, a reference; the pattern) is kept until readOutput()'s clFinish, the session's one wait,
  after which it checks their events (a failed upload fails the render) and reads the output back
  (clEnqueueReadBufferRect, clEnqueueReadImage, blocking). If that wait fails, or never happens (the
  session's end waits too), the host memory that a write may still read is kept until a later wait
  for the queue works, and leaked if the Queue's last one fails. The
  copies read or write the host image's rows in place, with its row bytes as the host row pitch
  (padded rows included), except for a host image with negative row bytes (top-down rows), and for
  an OpenCL Image whose host rows don't all start at a multiple of the pixel size (OpenCL requires
  that alignment of an Image copy's host data: OpenCL 3.0 API specification, Appendix C, Alignment
  of Application Data Types), which go through a packed copy of their rows.

  A host's render with OpenCL, one queue per render:

    // (hostBuffers and hostImages false once !device.usable())
    const RenderMode mode = chooseRenderMode(effect, hostBuffers, hostImages);
    if (mode == RenderMode::Buffers || mode == RenderMode::Images) {
      Queue queue(device);
      RenderSession session(effect, queue, mode);
      session.setOutput(*outputClip, *outputImage, renderWindow);  // the host's output image, before the actions
      // the host's ClipInstance::getImage() override returns session.getImage(clip, image) during:
      st = effect.renderAction(...);
      if (st == kOfxStatOK) session.readOutput();
      if (cpuRetryAllowed(effect, session, st)) ... render again on the CPU (after the session)
    }

  Several renders on one Queue can keep their images on the device between them: keepOutput()
  instead of readOutput() (ofxhGPUImage.h). Such a session ends without a wait.
*/

#include "ofxhClip.h"
#include "ofxhImageEffect.h"
#include "ofxhOpenCLDevice.h"

#include <functional>
#include <memory>
#include <string>

namespace OFX {
  namespace Host {
    namespace GPU {  // (internal: src/gpu/ofxhGPUImages.h, ofxhGPUPool.h)
      class SessionImages;
      class SessionResources;
    }

    namespace OpenCL {

      /// how to render an instance
      enum class RenderMode {
        CPU,      ///< kOfxImageEffectPropOpenCLEnabled 0
        Buffers,  ///< kOfxImageEffectPropOpenCLEnabled 1, images in OpenCL buffers
        Images,   ///< kOfxImageEffectPropOpenCLEnabled 1, images in OpenCL Images
        None      ///< the plug-in can't render on the CPU, and can't use the host's OpenCL
      };

      /// The mode of the next render of effect, for a host that can pass its images now as OpenCL
      /// buffers (hostBuffers: it has a Device that is usable(), and its
      /// kOfxImageEffectPropOpenCLRenderSupported is "true") and Images (hostImages: likewise with
      /// kOfxImageEffectPropOpenCLSupported, and the device's DeviceInfo::imageSupport). Buffers or
      /// Images if the plug-in can too (its property is "true"; for Buffers, a stray "needed",
      /// which the property doesn't have, is "true" too, with a warning: "A host treats a plug-in's
      /// "needed" as "true"", ofxGPURender.h), Images only if the output and the connected inputs
      /// are RGBA (the clips' components: the session's OpenCL Images are CL_RGBA); if both, Images
      /// if preferImages ("If both host and plug-in support both, it is up to the host which it
      /// uses"); else the CPU if ImageEffect::canRenderOnCPU() (its
      /// kOfxImageEffectPropCPURenderSupported isn't "false", and its OpenGL isn't "needed"); else
      /// None.
      /// After a failed OpenCL render, the CPU retry is cpuRetryAllowed().
      /// Reads the instance properties, which the plug-in may change in kOfxActionInstanceChanged.
      RenderMode chooseRenderMode(const ImageEffect::Instance &effect, bool hostBuffers, bool hostImages,
                                  bool preferImages = false);

      class RenderSession;

      /// The command queue (a cl_command_queue) of the innermost OpenCL render of the calling
      /// thread (an ImageEffect::GPURenderScope of API OpenCL, e.g. a RenderSession's), nullptr if
      /// none: the queue a host's compileOpenCLProgram() passes to Device::compileProgram(), since
      /// OfxOpenCLProgramSuiteV1::compileProgram doesn't say which context to build for. On the
      /// threads of the host's multi-thread suite, the host passes the scope on (GPURenderScope).
      void *currentQueue();

      /// After an OpenCL action of session that returned st: whether OpenCL failed: the session
      /// failed (RenderSession::failed()), or ImageEffect::gpuRenderFailed(st), the rule of the
      /// OpenGL retry too. "If a call using OpenCL rendering fails, the host may re-attempt using
      /// CPU buffers instead, but this is not required" (ofxGPURender.h). (Each GPU component has a
      /// gpuFailed(): see ofxhOpenGLRender.h.)
      bool gpuFailed(const RenderSession &session, OfxStatus st);

      /// After an OpenCL action of effect in session that returned st: the host may render it again
      /// on the CPU. OpenCL failed (gpuFailed()), and ImageEffect::canRenderOnCPU(effect)
      bool cpuRetryAllowed(const ImageEffect::Instance &effect, const RenderSession &session, OfxStatus st);

      /// The render actions of one OpenCL render of effect on queue, sent by the thread that
      /// creates the session while it lives (an ImageEffect::GPURenderScope), and its images.
      /// An automatic object: destroy it on its thread, before the queue, and before the CPU images
      /// it copied to or from.
      ///
      /// The host finds the session of a render itself: its ClipInstance::getImage() override may
      /// run on the plug-in's threads (the multi-thread suite), where the GPURenderScope of the
      /// render's thread isn't seen, so the host keeps the session with its own per-render state.
      class RenderSession {
      public:
        /// mode: Buffers or Images (chooseRenderMode()). The session is ok() only if the plug-in
        /// and the host descriptor (ImageEffect::gImageEffectHost) both support it: "If a plug-in
        /// and host have both set kOfxImageEffectPropOpenCLRenderSupported="true" or have both set
        /// kOfxImageEffectPropOpenCLSupported="true" then the host MAY set this property"
        /// (kOfxImageEffectPropOpenCLEnabled; for Buffers, the plug-in's stray "needed" counts as "true").
        /// Otherwise (another mode, no queue, a device that is no longer usable(), a property that
        /// doesn't allow it, which is logged)
        /// the actions get kOfxImageEffectPropOpenCLEnabled 0 and no queue, and nothing is copied.
        RenderSession(ImageEffect::Instance &effect, Queue &queue, RenderMode mode);
        /// waits for the queue (clFinish), deletes the images the plug-in didn't release, then gives
        /// the session's buffers and Images back to the device's pool (released instead if the
        /// wait failed). After keepOutput(), it doesn't wait: the memory stays with the Queue, whose
        /// next sessions use it again, until the Queue's next wait
        ~RenderSession();
        RenderSession(const RenderSession &) = delete;
        RenderSession &operator=(const RenderSession &) = delete;

        bool ok() const { return _ok; }
        RenderMode mode() const { return _mode; }
        Queue &queue() const { return _queue; }

        /// Sets the output of a render, before its actions: an OpenCL buffer or image of image's
        /// bounds, in the session's mode, that getImage() returns for clip, cleared to 0
        /// (transparent black), or a float one to Hooks::floatOutputClearBits (before OpenCL 1.2,
        /// or without the fills in the library, the pattern is uploaded to it instead: see the
        /// file's doc), and readOutput()
        /// copies only renderWindow back to image: the plug-in renders "the window (in
        /// PixelCoordinates) to render" (kOfxImageEffectPropRenderWindow), so a pixel there that it
        /// doesn't write comes back cleared, and the host's other pixels stay as they are (another
        /// render may be writing them). image must outlive the session. Another call, between
        /// renders, replaces it (a render of another frame). nullptr if it fails (then failed()).
        ImageEffect::Image *setOutput(ImageEffect::ClipInstance &clip, ImageEffect::Image &image,
                                      const OfxRectI &renderWindow);
        /// waits for the queue (clFinish: the uploads and the plug-in's commands), checks that the
        /// uploads succeeded, and copies the output to the host's output image; false if that
        /// fails (then failed())
        bool readOutput();
        /// The output can be kept: the render window is all of its image's bounds, nothing failed(),
        /// and it isn't kept yet. No GPU work
        bool canKeepOutput() const;
        /// Instead of readOutput(), at the same point: the output stays on the device, without
        /// waiting for the queue (clFlush starts its commands). An error of an upload or a copy shows
        /// at a later wait: Queue::wait(). nullptr only on an error, and then the session failed():
        /// also one that a session nested in this one found on the queue, which may be this
        /// render's. Once per setOutput()
        ImageEffect::GPUImagePtr keepOutput();

        /// ClipInstance::getImage() during the session: for the output clip, the output
        /// (setOutput(); image is ignored); for an input clip, image (what the host returns for a
        /// CPU render; the caller releases its own reference) copied to a buffer or image of the
        /// pool. Each CPU image passed to getImage() is kept until the next wait for the queue
        /// (readOutput(), the session's end, or after keepOutput() a later one's or Queue::wait()),
        /// and released there, on the thread that waits, which may differ from the thread that
        /// called getImage(). Each result is a new reference, for clipReleaseImage. nullptr if image is nullptr, and
        /// if the copy fails (then failed(): an OpenCL error, an empty image, components that
        /// can't be an OpenCL Image).
        /// An image that has an available() gpuImage() (ofxhGPUImage.h) of this device and of the
        /// session's mode (Buffers or Images), and of its depth and components, isn't uploaded: the
        /// plug-in gets that cl_mem, or for a part of it (image's bounds) a copy made on the device.
        /// Otherwise its host pixels are copied; without any, the session fails. Nothing converts
        /// the kept pixels, nor a buffer to an Image: give host pixels for that. If the gpuImage()
        /// was kept on another Queue, this waits for that one, as with a CUDA Stream
        /// (ofxhCUDARender.h, RenderSession::getImage()): refused() if it has an open session, and
        /// an error found stays until the host is told. Thread-safe while the output doesn't change (clipGetImage on
        /// the plug-in's threads during the actions); setOutput() and readOutput() aren't.
        ImageEffect::Image *getImage(ImageEffect::ClipInstance &clip, ImageEffect::Image *image);

        /// an image couldn't be copied to or from OpenCL: drop this output, or render it again
        /// on the CPU (cpuRetryAllowed())
        bool failed() const;
        /// Why failed() is true (the first reason), for the host's log; empty if it isn't
        std::string failure() const;
        /// The first failure is memory that the session couldn't get (or CL_OUT_OF_RESOURCES when it
        /// asked for some), not the failure of some work: the host may free its GPUImages and wait
        /// for the queue (after this session), and render once more
        bool outOfMemory() const;
        /// The session failed only because getImage() was given an image whose Queue has an open
        /// session. It says nothing about OpenCL or the device: give the image in host memory, or
        /// render it again
        bool refused() const;
        /// the images not released (clipReleaseImage) yet, the output included (a diagnostic)
        int liveImages() const;
        /// the time this session's copies took so far (ImageEffect::GPUTransferTimes): its
        /// uploads (setOutput(), getImage()) and readOutput(). Thread-safe.
        ImageEffect::GPUTransferTimes transferTimes() const;
        /// what it did with its images so far. Thread-safe.
        ImageEffect::GPUTransferCounts transferCounts() const;

      private:
        class Handle;
        friend class Handle;
        /// a buffer or image of image's bounds (from the device's pool), with rect's pixels copied
        /// to it; output: for setOutput(), cleared instead
        Handle *copy(ImageEffect::ClipInstance &clip, ImageEffect::Image &image, const OfxRectI &rect, bool output);
        /// an input whose pixels are in from, on this device: its cl_mem, or a copy of a part
        Handle *borrow(ImageEffect::ClipInstance &clip, ImageEffect::Image &image,
                       const ImageEffect::GPUImagePtr &from);
        /// a buffer or image of image's bounds, whose first command init enqueues (a cl_int status)
        Handle *make(ImageEffect::ClipInstance &clip, const ImageEffect::Image &image,
                     const std::function<int(void *mem)> &init);
        /// copies the pixels of rect (within image's bounds) to mem, an OpenCL buffer or image of
        /// image's bounds (it doesn't block, see the file's doc); a cl_int status
        int upload(void *mem, ImageEffect::Image &image, const OfxRectI &rect);
        /// copies the pixels of part, inside fromBounds, from a kept image to one of part's bounds,
        /// on the device; a cl_int status
        int copyPart(void *from, const OfxRectI &fromBounds, void *to, const OfxRectI &part, int pixelBytes);

        Queue &_queue;
        const std::shared_ptr<Detail::QueueWork> _work;  ///< _queue's
        RenderMode _mode;
        bool _ok;
        ImageEffect::GPURenderScope _scope;
        /// the buffers and Images, from the device's pool
        std::unique_ptr<GPU::SessionResources> _resources;
        std::unique_ptr<GPU::SessionImages> _images;  ///< the images, the output, failed()
        struct Kept;
        std::unique_ptr<Kept> _keptImages;  ///< the GPUImages it uses, until it ends
        const unsigned long long _errorsBefore;  ///< the errors found on the queue before this session
        bool _kept = false;  ///< the output is kept (keepOutput()), since the last setOutput()
      };

      /// Outside any session: copies the pixels of r (in image's bounds and to's) from image, kept
      /// by an OpenCL session, to to's host memory, after the work of image's Queue, and waits for
      /// it, as Queue::wait(), which see for the result: not Done, with the reason in *error if not
      /// null, and then to's pixels of r are undefined. image stays available(), also to other
      /// threads. The Queue may have ended before the call, but must not end during it
      ImageEffect::GPUWaitResult readBack(const ImageEffect::GPUImage &image, ImageEffect::Image &to, const OfxRectI &r,
                                          std::string *error = nullptr);

    } // OpenCL
  } // Host
} // OFX

#endif // OFXH_OPENCL_RENDER_H
