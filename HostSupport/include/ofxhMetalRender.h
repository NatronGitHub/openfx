#ifndef OFXH_METAL_RENDER_H
#define OFXH_METAL_RENDER_H

// Copyright OpenFX and contributors to the OpenFX project.
// SPDX-License-Identifier: BSD-3-Clause

/** @file ofxhMetalRender.h

  Metal renders of HostSupport effect instances (ofxGPURender.h, OFX 1.5), on the devices and
  queues of ofxhMetalDevice.h. Part of openfx::HostSupportMetal.

  - chooseRenderMode(): the CPU, Metal buffers or Metal textures, from
    kOfxImageEffectPropMetalRenderSupported (buffers), kOfxImageEffectPropMetalTextureSupported
    (textures) and kOfxImageEffectPropCPURenderSupported, and the CPU retry after a failed render;
  - RenderSession: the render actions of one render (Begin/Render/EndSequenceRender) with
    kOfxImageEffectPropMetalEnabled 1 (buffers) or kOfxImageEffectPropMetalTextureEnabled 1
    (textures), and kOfxImageEffectPropMetalCommandQueue (an ImageEffect::GPURenderScope), and the
    images the host's ClipInstance::getImage() returns meanwhile: the CPU images it would return,
    copied to Metal buffers ("1 indicates that the kOfxImagePropData of each image of each clip is a
    Metal id<MTLBuffer>", kOfxImageEffectPropMetalEnabled) or textures ("1 indicates that
    ::kOfxImagePropData of each image of each clip is a Metal id<MTLTexture>",
    kOfxImageEffectPropMetalTextureEnabled), and for the output, a buffer or texture cleared;
    the output's render window is copied back to the host's output image.

  The buffers have the bounds, depth and components of the CPU images, with no conversion, packed
  (kOfxImagePropRowBytes is the width times the pixel size), in shared storage
  (MTLResourceStorageModeShared). A buffer's length includes 4 to 7 bytes of padding after the
  pixels (packedRow x height): a plug-in sizes its work from the image's bounds and row bytes, not
  from [buffer length]. The rows are bottom up, as in CPU memory: this library's rule for all
  its devices (CUDA, Metal, OpenCL; kOfxImagePropRowBytes is positive).

  The textures are 2D, of the CPU image's bounds, "for RGBA images ::kOfxBitDepthByte is
  MTLPixelFormatRGBA8Unorm, ::kOfxBitDepthShort is MTLPixelFormatRGBA16Unorm, ::kOfxBitDepthHalf is
  MTLPixelFormatRGBA16Float and ::kOfxBitDepthFloat is MTLPixelFormatRGBA32Float; alpha-only images
  use the single-channel R formats" (R8Unorm, R16Unorm, R16Float, R32Float); "a host MUST NOT pass
  ::kOfxImageComponentRGB images as textures", so chooseRenderMode() picks textures only when the
  output and the connected inputs are RGBA or Alpha. Texel (i, j) is the pixel (x1 + i, y1 + j) of
  the bounds: "their origin is the bottom left with y increasing upwards", so a plug-in "does not
  need to flip". Sources are MTLTextureUsageShaderRead, the output ShaderRead and ShaderWrite
  ("Source textures MUST be readable from shaders; the output texture MUST be writable from
  shaders"); kOfxImagePropRowBytes is 0 ("has no meaning for a texture and is 0"). They are
  private (GPU-only): the pixels go through shared staging buffers and blits on the queue.

  The buffers and textures come from the Device's pool (Hooks::bufferPoolBytes): an idle one of the
  same length (a texture: size, pixel format and usage) left by an earlier render, else a new one.
  The session gives them back when it ends, after its wait for the work on them, or after
  keepOutput(), without a wait, to the Queue, for its next render ("The plug-in MUST
  NOT release them and MUST NOT assume that the same textures are passed in the next render. The
  host MUST keep them alive until the work the plug-in enqueued on the command queue has
  completed"). An input's bounds are copied whole (a buffer's by the CPU, a texture's by a blit);
  the output is cleared, all of its bounds, to 0 (transparent black), or a float output to
  Hooks::floatOutputClearBits (a buffer by the CPU, a texture by an empty render pass that clears
  it, so the output texture is also a render target; its clear colour may quiet a signalling NaN),
  not copied from the host, since the plug-in writes its render window, so that no pixel of an
  earlier render (of any effect) that a reused one holds is read back. (A buffer that earlier work
  on the queue may still use is cleared by a compute kernel on the queue instead.) The textures' blits and
  clears are committed and not waited for: the plug-in's commands on the queue that use the same
  buffers and textures run after them (Metal's hazard tracking, see ofxhMetalQueueWork.h), and
  readOutput() waits for them, then for the plug-in's work, then copies back.

  A host's render with Metal, one queue per render:

    const RenderMode mode = chooseRenderMode(effect, hostBuffers, hostTextures);
    if (mode == RenderMode::Buffers || mode == RenderMode::Textures) {
      Queue queue(device);
      RenderSession session(effect, queue, mode);
      session.setOutput(*outputClip, *outputImage, renderWindow);  // the host's output image, before the actions
      // the host's ClipInstance::getImage() override returns session.getImage(clip, image) during:
      st = effect.renderAction(...);
      if (st == kOfxStatOK) session.readOutput();
      if (cpuRetryAllowed(effect, session, st)) ... render again on the CPU (after the session)
    }

  Several renders on one Queue can keep their images on the device between them: keepOutput()
  instead of readOutput() (ofxhGPUImage.h). Such a session ends without a wait. The order of their
  work relies on Metal's hazard tracking, so on command buffers that the plug-in commits to this
  queue, for resources that it doesn't ask Metal to leave untracked. There a plug-in must not read or
  write a buffer's contents on the CPU, as it can when its images come from the host: the GPU may not
  have written the input yet, nor cleared the output. For a render nested in another
  one, see Queue (ofxhMetalDevice.h).
*/

#include "ofxhClip.h"
#include "ofxhImageEffect.h"
#include "ofxhMetalDevice.h"

#include <cstdint>
#include <functional>
#include <memory>
#include <string>

namespace OFX {
  namespace Host {
    namespace GPU {  // (internal: src/gpu/ofxhGPUImages.h, ofxhGPUPool.h)
      class SessionImages;
      class SessionResources;
    }

    namespace Metal {

      /// how to render an instance
      enum class RenderMode {
        CPU,       ///< kOfxImageEffectPropMetalEnabled and kOfxImageEffectPropMetalTextureEnabled 0
        Buffers,   ///< kOfxImageEffectPropMetalEnabled 1, images in Metal buffers
        Textures,  ///< kOfxImageEffectPropMetalTextureEnabled 1, images in Metal textures
        None       ///< the plug-in can't render on the CPU, and can't use the host's Metal
      };

      /// The mode of the next render of effect, for a host that can pass its images now as Metal
      /// buffers (hostBuffers: it has a Device, and its kOfxImageEffectPropMetalRenderSupported is
      /// "true") and textures (hostTextures: likewise with kOfxImageEffectPropMetalTextureSupported).
      /// Buffers if the plug-in can too (its kOfxImageEffectPropMetalRenderSupported is "true"; a
      /// stray "needed", which the property doesn't have, is "true" too, with a warning: "A host
      /// treats a plug-in's "needed" as "true"", ofxGPURender.h);
      /// Textures if its
      /// kOfxImageEffectPropMetalTextureSupported is "true" and the output and the connected inputs
      /// are RGBA or Alpha ("a host MUST NOT pass ::kOfxImageComponentRGB images as textures"); if
      /// both, Textures if preferTextures ("both: the host chooses one of the two per action");
      /// else the CPU if ImageEffect::canRenderOnCPU() (its kOfxImageEffectPropCPURenderSupported
      /// isn't "false", and its OpenGL isn't "needed"); else None.
      /// After a failed Metal render, the CPU retry is cpuRetryAllowed().
      /// Reads the instance properties, which the plug-in may change in kOfxActionInstanceChanged.
      RenderMode chooseRenderMode(const ImageEffect::Instance &effect, bool hostBuffers, bool hostTextures,
                                  bool preferTextures = false);

      class RenderSession;

      /// After a Metal action of session that returned st: whether Metal failed: the session
      /// failed (RenderSession::failed()), or ImageEffect::gpuRenderFailed(st), the rule of the
      /// OpenGL and OpenCL retries too. (Each GPU component has a gpuFailed(): see
      /// ofxhOpenGLRender.h.)
      bool gpuFailed(const RenderSession &session, OfxStatus st);

      /// After a Metal action of effect in session that returned st: the host may render it again
      /// on the CPU. Metal failed (gpuFailed()), and ImageEffect::canRenderOnCPU(effect)
      bool cpuRetryAllowed(const ImageEffect::Instance &effect, const RenderSession &session, OfxStatus st);

      /// The render actions of one Metal render of effect on queue, sent by the thread that
      /// creates the session while it lives (an ImageEffect::GPURenderScope), and its images.
      /// An automatic object: destroy it on its thread, before the queue, and before the CPU images
      /// it copied to or from.
      ///
      /// The host finds the session of a render itself: its ClipInstance::getImage() override may
      /// run on the plug-in's threads (the multi-thread suite), where the GPURenderScope of the
      /// render's thread isn't seen, so the host keeps the session with its own per-render state.
      class RenderSession {
      public:
        /// mode: Buffers or Textures (chooseRenderMode()). The session is ok() only if the plug-in
        /// and the host descriptor (ImageEffect::gImageEffectHost) both support it: "If a plug-in and
        /// host have both set kOfxImageEffectPropMetalRenderSupported="true" then the host MAY set
        /// this property" (kOfxImageEffectPropMetalEnabled; the plug-in's stray "needed" counts as "true"),
        /// and "only for a path that both host and plug-in declared as supported" (textures).
        /// Otherwise (another mode, no queue, a property that doesn't allow it, which is logged) the
        /// actions get kOfxImageEffectPropMetalEnabled and kOfxImageEffectPropMetalTextureEnabled 0
        /// and no queue, and nothing is copied.
        RenderSession(ImageEffect::Instance &effect, Queue &queue, RenderMode mode);
        /// Waits for the plug-in's work on every buffer and texture of the session (a blit on the
        /// queue that reads and writes each, which hazard tracking runs after it), whether
        /// readOutput() ran or not, then gives them back to the device's pool, and deletes the images
        /// the plug-in didn't release. After keepOutput(), or if the wait failed, they stay with the
        /// Queue, whose next sessions use them again, until the Queue's next wait. A plug-in releases
        /// its images (clipReleaseImage) while its command buffers may still use them, and for textures
        /// "The host MUST keep them alive until the work the plug-in enqueued on the command queue has
        /// completed": the session keeps them until then.
        ~RenderSession();
        RenderSession(const RenderSession &) = delete;
        RenderSession &operator=(const RenderSession &) = delete;

        bool ok() const { return _ok; }
        RenderMode mode() const { return _mode; }
        Queue &queue() const { return _queue; }

        /// Sets the output of a render, before its actions: a Metal buffer or texture of image's
        /// bounds that getImage() returns for clip, cleared to 0 (transparent black), or a float
        /// one to Hooks::floatOutputClearBits, and
        /// readOutput() copies only renderWindow back to image: the plug-in renders "the window (in
        /// PixelCoordinates) to render" (kOfxImageEffectPropRenderWindow), so a pixel there that it
        /// doesn't write comes back cleared, and the host's other pixels stay as they are (another
        /// render may be writing them). image must outlive the session. Another call, between
        /// renders, replaces it (a render of another frame). nullptr if it fails (then failed()).
        ImageEffect::Image *setOutput(ImageEffect::ClipInstance &clip, ImageEffect::Image &image,
                                      const OfxRectI &renderWindow);
        /// waits for the session's copies (their command buffers), then for the plug-in's writes to
        /// the output buffer, since "The plug-in SHOULD NOT wait for final asynchronous operations
        /// to complete before returning from the render action"
        /// (kOfxImageEffectPropMetalCommandQueue): a blit on the queue that reads the buffer, which
        /// Metal's hazard tracking runs after them (see ofxhMetalQueueWork.h); then copies the output's
        /// render window to the host's output image. false if that fails (then failed()).
        bool readOutput();
        /// The output can be kept: the render window is all of its image's bounds, nothing failed(),
        /// and it isn't kept yet. No GPU work
        bool canKeepOutput() const;
        /// Instead of readOutput(), at the same point: the output stays on the device, without
        /// waiting for the plug-in's command buffers. An error of an upload or a copy shows
        /// at a later wait: Queue::wait(). nullptr only on an error, and then the session failed():
        /// also one that another session's wait found on the queue meanwhile, which may be this
        /// render's. Once per setOutput()
        ImageEffect::GPUImagePtr keepOutput();

        /// ClipInstance::getImage() during the session: for the output clip, the output
        /// (setOutput(); image is ignored); for an input clip, image (what the host returns for a
        /// CPU render, not consumed: the caller releases it) copied to a buffer or texture of the
        /// pool. Each result is a new reference, for clipReleaseImage. nullptr if image is nullptr,
        /// and if the copy fails (then failed(): a Metal error, an empty image, an unknown depth or
        /// components, RGB as a texture).
        /// An image that has an available() gpuImage() (ofxhGPUImage.h) of this Device and of the
        /// session's mode (Buffers or Textures), and of its depth and components, isn't uploaded: the
        /// plug-in gets that buffer or texture, or for a part of it (image's bounds) a copy made on
        /// the device. Otherwise its host pixels are copied; without any, the session fails. Nothing
        /// converts the kept pixels, nor a buffer to a texture: give host pixels for that. If the
        /// gpuImage() was kept on another Queue, this waits for that one (refused() if it has an open
        /// session; an error found stays until the host is told), then for a copy made on the device,
        /// since Metal doesn't document the hazard tracking between queues.
        /// Thread-safe while the output doesn't change (clipGetImage on the plug-in's threads
        /// during the actions); setOutput() and readOutput() aren't.
        ImageEffect::Image *getImage(ImageEffect::ClipInstance &clip, ImageEffect::Image *image);

        /// an image couldn't be copied to or from Metal: drop this output, or render it again on
        /// the CPU (cpuRetryAllowed())
        bool failed() const;
        /// Why failed() is true (the first reason), for the host's log; empty if it isn't
        std::string failure() const;
        /// The first failure is memory that the session couldn't get, not the failure of some work:
        /// the host may free its GPUImages and wait for the queue (after this session), and render
        /// once more
        bool outOfMemory() const;
        /// The session failed only because getImage() was given an image whose Queue has an open
        /// session. It says nothing about Metal or the device: give the image in host memory, or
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
        /// starts the contents of memory, a buffer or texture (id<MTLResource>) that make() took;
        /// inUse: earlier work on the queue may still use it. "" or why it failed; noMemory: for lack of memory
        using Init = std::function<std::string(void *memory, bool inUse, bool &noMemory)>;
        /// a buffer or texture (in the session's mode, from the device's pool) of image's bounds,
        /// with rect's pixels copied to it; output: for setOutput() (a texture the plug-in writes),
        /// cleared instead
        Handle *copy(ImageEffect::ClipInstance &clip, ImageEffect::Image &image, const OfxRectI &rect, bool output);
        /// an input whose pixels are in from, on this device: its buffer or texture, or a copy of a part
        Handle *borrow(ImageEffect::ClipInstance &clip, ImageEffect::Image &image, const ImageEffect::GPUImagePtr &from);
        /// a buffer or texture of image's bounds, with the contents init gives it; fromQueue: it may be
        /// one that earlier work on the queue still uses
        Handle *make(ImageEffect::ClipInstance &clip, const ImageEffect::Image &image, bool output, bool fromQueue,
                     const Init &init);
        /// clears a texture, of the output: "" or why it failed
        std::string clearTexture(void *texture, std::uint32_t bits);
        /// copies the pixels of rect to a texture of image's bounds: "" or why it failed
        std::string uploadTexture(void *texture, ImageEffect::Image &image, const OfxRectI &rect, bool &noMemory);
        /// the plug-in may use memory (id<MTLResource>) until the session ends
        void use(void *memory);
        /// from can be image's pixels in this session
        bool usable(const ImageEffect::GPUImage &from, const ImageEffect::Image &image) const;

        Queue &_queue;
        const std::shared_ptr<Detail::QueueWork> _work;  ///< _queue's
        RenderMode _mode;
        bool _ok;
        ImageEffect::GPURenderScope _scope;
        struct Used;                       ///< (Objective-C++: ofxhMetalRender.mm)
        std::unique_ptr<Used> _used;       ///< the buffers, textures and GPUImages it uses, until it ends
        /// the buffers and textures, from the device's pool, to give back
        std::unique_ptr<GPU::SessionResources> _pooled;
        /// the shared staging buffers of the textures' copies, from the device's staging pool
        std::unique_ptr<GPU::SessionResources> _staging;
        std::unique_ptr<GPU::SessionImages> _images;  ///< the images, the output, failed()
        const unsigned long long _errorsBefore;  ///< the errors found on the queue before this session
        bool _kept = false;  ///< the output is kept (keepOutput()), since the last setOutput()
      };

      /// Outside any session: copies the pixels of r (in image's bounds and to's) from image, kept
      /// by a Metal session, to to's host memory, after the work of image's Queue, and waits for
      /// it, as Queue::wait(), which see for the result: not Done, with the reason in *error if not
      /// null, and then to's pixels of r are undefined. image stays available(), also to other
      /// threads. The Queue may have ended before the call, but must not end during it
      ImageEffect::GPUWaitResult readBack(const ImageEffect::GPUImage &image, ImageEffect::Image &to, const OfxRectI &r,
                                          std::string *error = nullptr);

    } // Metal
  } // Host
} // OFX

#endif // OFXH_METAL_RENDER_H
