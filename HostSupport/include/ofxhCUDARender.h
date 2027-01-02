#ifndef OFXH_CUDA_RENDER_H
#define OFXH_CUDA_RENDER_H

// Copyright OpenFX and contributors to the OpenFX project.
// SPDX-License-Identifier: BSD-3-Clause

/** @file ofxhCUDARender.h

  CUDA renders of HostSupport effect instances (ofxGPURender.h, OFX 1.5), on the devices and
  streams of ofxhCUDADevice.h. Part of openfx::HostSupportCUDA.

  - chooseRenderMode(): the CPU or CUDA, from kOfxImageEffectPropCudaRenderSupported and
    kOfxImageEffectPropCPURenderSupported, and the CPU retry after a failed render;
  - RenderSession: the render actions of one render (Begin/Render/EndSequenceRender) with
    kOfxImageEffectPropCudaEnabled 1, and kOfxImageEffectPropCudaStream if the plug-in and the
    host both support CUDA streams (an ImageEffect::GPURenderScope), with the device's primary
    context current on the thread; and the images the host's ClipInstance::getImage() returns
    meanwhile: the CPU images it would return, copied to device memory ("1 indicates that the
    kOfxImagePropData of each image of each clip is a CUDA memory pointer",
    kOfxImageEffectPropCudaEnabled), and for the output, cleared device memory; the output's
    render window is copied back to the host's output image.

  The device images have the bounds, depth and components of the CPU images, with no conversion,
  packed (kOfxImagePropRowBytes is the width times the pixel size). With a stream (in the actions'
  kOfxImageEffectPropCudaStream), and if the device has the stream-ordered allocator
  (Device::streamOrderedMemory()), the memory is allocated and freed on the stream
  (cuMemAllocFromPoolAsync from the Device's memory pool, or cuMemAllocAsync without one;
  cuMemFreeAsync), so that the end of a session waits for no other stream of the device, and the
  pool keeps the memory for the next renders (Hooks::bufferPoolBytes); else, and without a stream,
  cuMemAlloc and cuMemFree, which may wait for every stream of the device. An input's bounds are
  copied whole; the output is cleared, all of its bounds, to 0 (cuMemsetD8Async: transparent black),
  or a float output to Hooks::floatOutputClearBits if not 0 (cuMemsetD32Async; without these in the
  driver, the pattern is uploaded from a host buffer of the Device, freed by trimBufferPool() and
  with the Device), never the host's output pixels, since the plug-in writes its
  render window, so that no pixel of an earlier render (of any effect) that a reused allocation
  holds is read back. The rows
  are bottom up, as in CPU memory: this library's rule for all its devices (CUDA, Metal, OpenCL;
  kOfxImagePropRowBytes is positive). The copies are on the session's stream, after the plug-in's
  work there (or on the legacy default stream without one; cuMemcpy2DAsync). With the plug-in's
  stream, the uploads and the clear are not waited for: the plug-in's work on the stream comes
  after them, and readOutput()'s copy back, waited for (cuStreamSynchronize), is the session's one
  wait; the host images of the uploads are kept (a reference) until then. If that wait fails, a copy
  may still read them: they stay kept until the Stream's next wait, and are leaked, not released,
  if its last one fails. Without the plug-in's stream, each copy is waited for. Each one reads or
  writes the host image's rows in place (any positive kOfxImagePropRowBytes, padded rows included),
  except for a host image with negative row bytes (top-down rows), which goes through a packed copy
  of its rows.

  A host's render with CUDA, one stream per render:

    if (chooseRenderMode(effect, hostCUDA) == RenderMode::CUDA) {
      Stream stream(device);
      RenderSession session(effect, stream);
      session.setOutput(*outputClip, *outputImage, renderWindow);  // the host's output image, before the actions
      // the host's ClipInstance::getImage() override returns session.getImage(clip, image) during:
      st = effect.renderAction(...);
      if (st == kOfxStatOK) session.readOutput();
      if (cpuRetryAllowed(effect, session, st)) ... render again on the CPU (after the session)
    }

  The output can stay on the device for the next effect instead (ofxhGPUImage.h): keepOutput()
  instead of readOutput(), if canKeepOutput(), and the next render on the same Stream.
*/

#include "ofxhClip.h"
#include "ofxhCUDADevice.h"
#include "ofxhGPUImage.h"
#include "ofxhImageEffect.h"

#include <cstdint>
#include <memory>

namespace OFX {
  namespace Host {
    namespace GPU { class SessionImages; } // (internal: src/gpu/ofxhGPUImages.h)

    namespace CUDA {

      /// how to render an instance
      enum class RenderMode {
        CPU,   ///< kOfxImageEffectPropCudaEnabled 0
        CUDA,  ///< kOfxImageEffectPropCudaEnabled 1, images in CUDA device memory
        None   ///< the plug-in can't render on the CPU, and can't use the host's CUDA
      };

      /// The mode of the next render of effect, for a host that can pass its images now in CUDA
      /// memory (hostCUDA: it has a Device that is usable(), and its
      /// kOfxImageEffectPropCudaRenderSupported is "true"): CUDA if the plug-in can too (its
      /// kOfxImageEffectPropCudaRenderSupported is "true"; a stray "needed", which the property
      /// doesn't have, is "true" too, with a warning: "A host treats a plug-in's "needed" as
      /// "true"", ofxGPURender.h); else the CPU if ImageEffect::canRenderOnCPU() (its
      /// kOfxImageEffectPropCPURenderSupported isn't "false", and its OpenGL isn't "needed");
      /// else None.
      /// After a failed CUDA render, the CPU retry is cpuRetryAllowed().
      /// Reads the instance properties, which the plug-in may change in kOfxActionInstanceChanged.
      RenderMode chooseRenderMode(const ImageEffect::Instance &effect, bool hostCUDA);

      class RenderSession;

      /// After a CUDA action of session that returned st: whether CUDA failed: the session failed
      /// (RenderSession::failed()), or ImageEffect::gpuRenderFailed(st), the rule of the other
      /// GPU retries too. (Each GPU component has a gpuFailed(): see ofxhOpenGLRender.h.)
      bool gpuFailed(const RenderSession &session, OfxStatus st);

      /// After a CUDA action of effect in session that returned st: the host may render it again
      /// on the CPU. CUDA failed (gpuFailed()), and ImageEffect::canRenderOnCPU(effect)
      bool cpuRetryAllowed(const ImageEffect::Instance &effect, const RenderSession &session, OfxStatus st);

      /// The render actions of one CUDA render of effect on stream's device, sent by the thread that
      /// creates the session while it lives (an ImageEffect::GPURenderScope, and a ContextScope),
      /// and its images. An automatic object: destroy it on its thread, before the stream, and
      /// before the CPU images it copied to or from (after keepOutput(), its inputs' images are used
      /// until the stream's next wait: it holds a reference to each, and nobody writes their pixels).
      ///
      /// The host finds the session of a render itself: its ClipInstance::getImage() override may
      /// run on the plug-in's threads (the multi-thread suite), where the GPURenderScope of the
      /// render's thread isn't seen, so the host keeps the session with its own per-render state.
      /// The primary context is current on the session's thread only. A host that runs the
      /// multi-thread suite's functions on threads of its own opens a ContextScope on each of them
      /// meanwhile (see ContextScope): the plug-in isn't told the host's device, and on a thread
      /// with no current context the CUDA runtime uses device 0.
      class RenderSession {
      public:
        /// The session is ok() only if the plug-in and the host descriptor
        /// (ImageEffect::gImageEffectHost) both support CUDA: "If a plug-in and host have both set
        /// kOfxImageEffectPropCudaRenderSupported="true" then the host MAY set this property"
        /// (kOfxImageEffectPropCudaEnabled; the plug-in's stray "needed" counts as "true"), the device is
        /// usable() (no sticky error), and its primary context could be made current (pushed by the
        /// session, popped when it ends: current during the actions on this thread); then, if
        /// ImageEffect::cudaStreamsSupported(effect)
        /// (the host descriptor and the plug-in support CUDA streams), it opens stream
        /// (Stream::open()) and passes it, and isn't ok() if that fails. Otherwise (which is logged) the
        /// actions get kOfxImageEffectPropCudaEnabled 0 and no stream, and nothing is copied.
        /// A plug-in without streams: its work isn't ordered after the stream's, so if some of that
        /// wasn't waited for (an input kept on it, keepOutput()), the session waits for it first,
        /// and if it failed, isn't ok() and failed().
        RenderSession(ImageEffect::Instance &effect, Stream &stream);
        /// Waits for the stream (if any), whether readOutput() ran or not, then frees the device
        /// memory (on the stream, if it was allocated there), and deletes the images the plug-in
        /// didn't release. A plug-in releases its images (clipReleaseImage) while its work on the
        /// stream may still use them: the session keeps every allocation until then.
        /// After keepOutput(), it doesn't wait: the memory goes back to the
        /// stream (freed after its work, or reused by its next session), and what the uploads read
        /// stays kept until the stream's next wait (Stream::wait(), readOutput(), readBack()...).
        ~RenderSession();
        RenderSession(const RenderSession &) = delete;
        RenderSession &operator=(const RenderSession &) = delete;

        bool ok() const { return _ok; }
        Stream &stream() const { return _stream; }

        /// Sets the output of a render, before its actions: device memory of image's bounds that
        /// getImage() returns for clip, cleared to 0 (transparent black), or a float one to
        /// Hooks::floatOutputClearBits (without cuMemsetD8Async or cuMemsetD32Async in the driver
        /// functions, the pattern is uploaded to it instead), and
        /// readOutput() copies only renderWindow back to image: the plug-in renders "the window (in
        /// PixelCoordinates) to render" (kOfxImageEffectPropRenderWindow), so a pixel there that it
        /// doesn't write comes back cleared, and the host's other pixels stay as they are (another
        /// render may be writing them). image must outlive the session. Another call,
        /// between renders, replaces it (a render of another frame). nullptr if it fails (then
        /// failed()). image's kOfxImagePropData may be null, for an output to keep (keepOutput()):
        /// readOutput() then fails.
        ImageEffect::Image *setOutput(ImageEffect::ClipInstance &clip, ImageEffect::Image &image,
                                      const OfxRectI &renderWindow);
        /// copies the output's render window to the host's output image, on the stream after the
        /// plug-in's work, if the actions had one, since then "the plug-in SHOULD NOT wait for final
        /// asynchronous operations to complete before returning from the render action"
        /// (kOfxImageEffectPropCudaStream); without one, "the plug-in SHOULD ensure that any
        /// asynchronous operations it enqueues have completed before returning". It waits for that
        /// copy, and so for the uploads and the plug-in's work, and the work of the renders before on
        /// the stream. false if any of that fails (then failed()), as Stream::wait().
        bool readOutput();
        /// The output can be kept: the render window is all of its image's bounds, nothing failed(),
        /// and it isn't kept yet. No GPU work
        bool canKeepOutput() const;
        /// Instead of readOutput(), at the same point: the output stays on the device, without
        /// waiting for the stream. An error of the work that writes it shows at a later wait:
        /// Stream::wait(). nullptr only on an error, and then the session failed(): also one that a
        /// session nested in this one found on the stream, which may be this render's. Once per
        /// setOutput()
        ImageEffect::GPUImagePtr keepOutput();

        /// ClipInstance::getImage() during the session: for the output clip, the output
        /// (setOutput(); image is ignored); for an input clip, image (what the host returns for a
        /// CPU render; the caller releases its own reference) copied to new device memory. With the
        /// plug-in's stream, each CPU image passed to getImage() is kept until the next wait for the
        /// stream (readOutput(), the session's end, or after keepOutput() a later one's or
        /// Stream::wait()), and released there, on the thread that waits, which may differ from the
        /// thread that called getImage(). Each result is a new reference, for clipReleaseImage.
        /// nullptr if image is nullptr, and if the copy fails (then failed(): a CUDA error, an empty
        /// image, an unknown depth or components).
        /// An image that has an available() gpuImage() (ofxhGPUImage.h) of this device, and of its
        /// depth and components, isn't copied: the plug-in gets that memory, or the part of it in
        /// image's bounds. Otherwise its host pixels are copied; without any, the session fails.
        /// So for another depth or other components the host gives host pixels: nothing converts
        /// the kept ones.
        /// If the gpuImage() was kept on another Stream whose work wasn't waited for, this waits
        /// for it, and the image isn't released before this session's stream is waited for. That
        /// Stream must have no open session: then nothing is waited for, and the session fails
        /// (refused()). The session also fails if a wait found an error of the work on the image's
        /// Stream that the host wasn't told yet: for every image of that Stream, not only the first
        /// one read, until Stream::wait(), readOutput() or readBack() tells it.
        /// Several threads may call this at once, also when each has to wait for the same other
        /// Stream (each wait is counted). If the driver gives an error of that Stream's work to one
        /// of them only, the other may get its image all the same: that Stream's wait() still tells
        /// the error. Thread-safe while the output doesn't change (clipGetImage on the plug-in's
        /// threads during the actions); setOutput() and readOutput() aren't.
        ImageEffect::Image *getImage(ImageEffect::ClipInstance &clip, ImageEffect::Image *image);

        /// an image couldn't be copied to or from CUDA, or the stream failed: drop this output, or
        /// render it again on the CPU (cpuRetryAllowed())
        bool failed() const;
        /// Why failed() is true (the first reason), for the host's log; empty if it isn't
        std::string failure() const;
        /// The first failure is device memory (or host memory for an upload) that the session
        /// couldn't get, not the failure of some work: the host may free its GPUImages and wait for
        /// the stream (after this session), and render once more
        bool outOfMemory() const;
        /// The session failed only because getImage() was given an image whose Stream has an open
        /// session. It says nothing about CUDA or the device: give the image in host memory, or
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
        /// new device memory of image's bounds, with its pixels copied to it; output: for
        /// setOutput(), cleared instead
        Handle *copy(ImageEffect::ClipInstance &clip, ImageEffect::Image &image, bool output);
        /// an input whose pixels are in from, on this device: its memory, no copy
        Handle *borrow(ImageEffect::ClipInstance &clip, ImageEffect::Image &image,
                       const ImageEffect::GPUImagePtr &from);
        /// copies the pixels of image to memory, device memory of its bounds (not waited for on the
        /// plug-in's stream, see the file's doc); a CUresult
        int upload(unsigned long long memory, ImageEffect::Image &image);
        /// uploads the 32-bit pattern bits, repeated, to memory, device memory of image's bounds
        /// (the output without cuMemsetD8Async or cuMemsetD32Async), as an upload is (upload());
        /// a CUresult
        int uploadFill(unsigned long long memory, const ImageEffect::Image &image, std::uint32_t bits);

        Stream &_stream;
        const std::shared_ptr<Detail::StreamWork> _work;  ///< _stream's
        ContextScope _context;
        bool _waitedFirst = false;    ///< for the work before it (a plug-in without streams)
        std::string _earlierFailure;  ///< of that work
        unsigned long long _errorsBefore = 0;  ///< the errors found on the stream before this session
        bool _ok;
        ImageEffect::GPURenderScope _scope;
        /// the plug-in gets the stream (kOfxImageEffectPropCudaStream): its work there is ordered
        /// after the uploads, which aren't waited for
        const bool _pluginStream;
        /// the plug-in gets the stream, and the device has Device::streamOrderedMemory(): the
        /// session's memory is allocated and freed on the stream (cuMemAllocAsync, cuMemFreeAsync),
        /// so that freeing waits for no other stream; else cuMemAlloc and cuMemFree
        const bool _streamOrdered;
        struct Allocations;
        std::unique_ptr<Allocations> _allocations;    ///< the memory the session uses, until it ends
        bool _kept = false;  ///< the output is kept (keepOutput()), since the last setOutput()
        std::unique_ptr<GPU::SessionImages> _images;  ///< the images, the output, failed()
      };

      /// Outside any session: copies the pixels of r (in image's bounds and to's) from image, kept
      /// by a CUDA session, to to's host memory, after the work of image's Stream, and waits for
      /// it, as Stream::wait(), which see for the result: not Done, with the reason in *error if not
      /// null, and then to's pixels of r are undefined. image stays available(), also to other
      /// threads. The Stream may have ended before the call, but must not end during it
      ImageEffect::GPUWaitResult readBack(const ImageEffect::GPUImage &image, ImageEffect::Image &to, const OfxRectI &r,
                                          std::string *error = nullptr);

    } // CUDA
  } // Host
} // OFX

#endif // OFXH_CUDA_RENDER_H
