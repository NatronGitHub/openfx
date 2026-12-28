// Copyright OpenFX and contributors to the OpenFX project.
// SPDX-License-Identifier: BSD-3-Clause

// ofxhMetalRender.h: the render mode, and the images of a Metal render. Objective-C++ with ARC:
// the session holds every id<MTLBuffer> and id<MTLTexture> it took as a strong reference until it
// ends; the device's pool holds the idle ones as retained void * (__bridge_retained), which the
// session takes over while it uses them. Every Objective-C call runs in an @autoreleasepool: some
// autorelease (e.g. MTLBuffer.contents, its buffer), and a host's render thread may have no pool,
// which would keep them alive until it ends.

#import <Metal/Metal.h>

#include "ofxhMetalRender.h"
#include "../gpu/ofxhGPUImages.h"
#include "../gpu/ofxhGPUPool.h"

#include "ofxGPURender.h"

#include <cstdint>
#include <cstring>
#include <mutex>
#include <string>
#include <vector>

#if !__has_feature(objc_arc)
#error "ofxhMetalRender.mm needs ARC (-fobjc-arc)"
#endif

namespace OFX {
  namespace Host {
    namespace Metal {

      /// the plug-in supports Metal buffers: kOfxImageEffectPropMetalRenderSupported "true" - "the
      /// host or plug-in can support Metal render" (ofxGPURender.h), or a stray "needed": "A host
      /// treats a plug-in's "needed" as "true"" (GPU::pluginSupports(), with a warning)
      static bool pluginBuffers(const ImageEffect::Instance &effect)
      {
        return GPU::pluginSupports(effect, kOfxImageEffectPropMetalRenderSupported);
      }

      /// the plug-in supports Metal textures: kOfxImageEffectPropMetalTextureSupported "true" - "the
      /// host or plug-in can support Metal texture render" (ofxGPURender.h; values "false", "true")
      static bool pluginTextures(const ImageEffect::Instance &effect)
      {
        return effect.getProps().getStringProperty(kOfxImageEffectPropMetalTextureSupported) == "true";
      }

      RenderMode chooseRenderMode(const ImageEffect::Instance &effect, bool hostBuffers, bool hostTextures,
                                  bool preferTextures)
      {
        const bool buffers = hostBuffers && pluginBuffers(effect);
        // (the output and the connected inputs can be textures: RGBA or Alpha, as "a host MUST NOT
        // pass ::kOfxImageComponentRGB images as textures")
        const bool textures = hostTextures && pluginTextures(effect) &&
          GPU::connectedClipsAre(effect, { kOfxImageComponentRGBA, kOfxImageComponentAlpha });
        if (buffers || textures) {
          // "both: the host chooses one of the two per action"
          return textures && (preferTextures || !buffers) ? RenderMode::Textures : RenderMode::Buffers;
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

      /// the mode's Enabled property may be 1: "If a plug-in and host have both set
      /// kOfxImageEffectPropMetalRenderSupported="true" then the host MAY set this property"
      /// (buffers); "only for a path that both host and plug-in declared as supported" (textures);
      /// with a queue. Logs why not.
      static bool sessionAllowed(const ImageEffect::Instance &effect, const Queue &queue, RenderMode mode)
      {
        if (mode != RenderMode::Buffers && mode != RenderMode::Textures) {
          return false; // (a CPU render: nothing to say)
        }
        const bool buffers = mode == RenderMode::Buffers;
        const char *prop = buffers ? kOfxImageEffectPropMetalRenderSupported : kOfxImageEffectPropMetalTextureSupported;
        const bool plugin = buffers ? pluginBuffers(effect) : pluginTextures(effect);
        const std::string why = !queue.native() ? std::string("no command queue") : GPU::sessionRefusal(effect, prop, plugin);
        if (!why.empty()) {
          queue.device().log(LogLevel::Error, std::string("Metal: no Metal ") + (buffers ? "buffer" : "texture") +
                             " render (" + (buffers ? kOfxImageEffectPropMetalEnabled : kOfxImageEffectPropMetalTextureEnabled) +
                             " 0): " + why);
        }
        return why.empty();
      }

      /// The texture format of an image: "for RGBA images ::kOfxBitDepthByte is
      /// MTLPixelFormatRGBA8Unorm, ::kOfxBitDepthShort is MTLPixelFormatRGBA16Unorm,
      /// ::kOfxBitDepthHalf is MTLPixelFormatRGBA16Float and ::kOfxBitDepthFloat is
      /// MTLPixelFormatRGBA32Float; alpha-only images use the single-channel R formats"; Invalid for
      /// others (RGB: "a host MUST NOT pass ::kOfxImageComponentRGB images as textures")
      static MTLPixelFormat textureFormat(const GPU::PixelLayout &l)
      {
        const bool rgba = l.components == 4, alpha = l.components == 1;
        if (!rgba && !alpha) {
          return MTLPixelFormatInvalid;
        }
        if (l.depth == kOfxBitDepthByte) {
          return rgba ? MTLPixelFormatRGBA8Unorm : MTLPixelFormatR8Unorm;
        }
        if (l.depth == kOfxBitDepthShort) {
          return rgba ? MTLPixelFormatRGBA16Unorm : MTLPixelFormatR16Unorm;
        }
        if (l.depth == kOfxBitDepthHalf) {
          return rgba ? MTLPixelFormatRGBA16Float : MTLPixelFormatR16Float;
        }
        if (l.depth == kOfxBitDepthFloat) {
          return rgba ? MTLPixelFormatRGBA32Float : MTLPixelFormatR32Float;
        }
        return MTLPixelFormatInvalid;
      }

      /// the largest 2D texture of the Macs' GPUs (Apple's Metal feature set tables: 16384 x 16384 for
      /// the Apple and Mac families); a larger image isn't a texture (the render then fails, and the
      /// host may render on the CPU), rather than an error of Metal's validation
      static const int kMaxTextureSize = 16384;

      /// the bytes after the pixels of each buffer of the session, which waitForWork() writes
      static const NSUInteger kPadding = 4;
      /// the largest texel (RGBA32Float), the scratch row of waitForWork()'s texture copies
      static const NSUInteger kTexelBytes = 16;
      /// the GPU::PoolKey kinds of the device's pools: textures (1; buffers 0), and the shared
      /// staging buffers of the textures' copies (their own pool), whose bytes are their length
      static const int kTextureKind = 1, kStagingKind = 2;

      /// Waits for the work committed to queue before this call that reads or writes buffers (of
      /// the session, each with kPadding bytes after its pixels) or textures: commits a blit that
      /// reads the first 4 bytes of each buffer and writes its padding, and reads texel (0, 0) of
      /// each texture and, if writeTextures, writes that value back to it (the session's
      /// destructor), and copies readback's region of its texture to its staging buffer
      /// (readOutput()), then waits until it completes. "" or why it failed; *committed (if not
      /// null): the blit was committed and waited for (else nothing waited, e.g. out of memory: the
      /// resources may still be in use).
      ///
      /// The host doesn't know the plug-in's last command buffer, and the completion of a later
      /// command buffer isn't documented to imply that of the earlier ones: commit() only says "The
      /// GPU starts the command buffer after it starts any command buffers that are ahead of it in
      /// the same command queue". What Apple documents is hazard tracking: "Metal tracks hazards for
      /// MTLBuffer and MTLTexture instances when you create them with default"
      /// (MTLHazardTrackingModeTracked), and will "Prevent subsequent commands from running until
      /// write operations finish" and "Delay write operations until all previous read operations
      /// finish". So the blit's reads wait for the plug-in's writes to the resources, and its writes
      /// for the plug-in's reads. Apple states this per command, not explicitly across command
      /// buffers; and it needs the plug-in's work on this queue ("The plug-in SHOULD ensure that
      /// its render action enqueues any asynchronous Metal operations onto the supplied queue",
      /// kOfxImageEffectPropMetalCommandQueue). A command buffer of the plug-in that failed goes
      /// unseen: only this one's status is known (see ofxhMetalDevice.h).
      struct Readback {
        id<MTLTexture> texture;
        MTLRegion region;
        id<MTLBuffer> staging;  ///< packed rows of the region
        NSUInteger rowBytes;
      };
      static std::string waitForWork(id<MTLCommandQueue> queue, const std::vector<id<MTLBuffer>> &buffers,
                                     const std::vector<id<MTLTexture>> &textures, bool writeTextures,
                                     const Readback *readback = nullptr, bool *committed = nullptr)
      {
        std::string why;
        if (committed) {
          *committed = false;
        }
        @autoreleasepool {
          // one scratch slot per resource: Apple doesn't document that the blits of an encoder run in order
          const NSUInteger slots = buffers.size() + textures.size();
          id<MTLBuffer> scratch = [queue.device newBufferWithLength:kTexelBytes * (slots ? slots : 1)
                                                            options:MTLResourceStorageModeShared];
          // (unretained references: the caller keeps the resources, and scratch lives until the wait)
          id<MTLCommandBuffer> cb = [queue commandBufferWithUnretainedReferences];
          id<MTLBlitCommandEncoder> blit = cb ? [cb blitCommandEncoder] : nil;
          if (!scratch || !blit) {
            return "no blit command buffer";
          }
          cb.label = @"OFX HostSupport wait";
          NSUInteger slot = 0;
          for (id<MTLBuffer> b : buffers) {
            // (macOS: offsets and sizes multiple of 4, as the buffers' lengths are)
            [blit copyFromBuffer:b sourceOffset:0 toBuffer:scratch destinationOffset:kTexelBytes * slot++ size:4];
            [blit fillBuffer:b range:NSMakeRange(b.length - kPadding, kPadding) value:0];
          }
          const MTLOrigin origin = MTLOriginMake(0, 0, 0);
          const MTLSize texel = MTLSizeMake(1, 1, 1);
          for (id<MTLTexture> t : textures) {
            const NSUInteger offset = kTexelBytes * slot++;
            [blit copyFromTexture:t sourceSlice:0 sourceLevel:0 sourceOrigin:origin sourceSize:texel toBuffer:scratch
                destinationOffset:offset destinationBytesPerRow:kTexelBytes destinationBytesPerImage:kTexelBytes];
            if (writeTextures) {
              // (the value just read: the texture is unchanged)
              [blit copyFromBuffer:scratch sourceOffset:offset sourceBytesPerRow:kTexelBytes sourceBytesPerImage:kTexelBytes
                        sourceSize:texel toTexture:t destinationSlice:0 destinationLevel:0 destinationOrigin:origin];
            }
          }
          if (readback) {
            [blit copyFromTexture:readback->texture sourceSlice:0 sourceLevel:0 sourceOrigin:readback->region.origin
                       sourceSize:readback->region.size toBuffer:readback->staging destinationOffset:0
           destinationBytesPerRow:readback->rowBytes
         destinationBytesPerImage:readback->rowBytes * readback->region.size.height];
          }
          [blit endEncoding];
          [cb commit];
          [cb waitUntilCompleted];
          if (committed) {
            *committed = true;
          }
          if (cb.status != MTLCommandBufferStatusCompleted) {
            why = cb.error ? cb.error.localizedDescription.UTF8String : "the command buffer failed";
          }
        }
        return why;
      }

      /// The window r (within l's bounds) of a texture of l's bounds: texel (i, j) is the pixel
      /// (x1 + i, y1 + j) ("their origin is the bottom left with y increasing upwards"), so the
      /// texture's rows go in the CPU image's order, bottom up, and its region of r is at (r.x1 - x1,
      /// r.y1 - y1)
      static MTLRegion textureRegion(const GPU::PixelLayout &l, const OfxRectI &r)
      {
        return MTLRegionMake2D(static_cast<NSUInteger>(r.x1 - l.bounds.x1), static_cast<NSUInteger>(r.y1 - l.bounds.y1),
                               static_cast<NSUInteger>(r.x2 - r.x1), static_cast<NSUInteger>(r.y2 - r.y1));
      }

      /// a shared buffer for the packed rows of r (within l's bounds), from l's CPU pixels if toGPU;
      /// nil if it can't be made. From the device's staging pool (taken by pooled, the session's,
      /// which gives it back when the session ends, after its wait for the blits that use it): an
      /// idle staging buffer of that length, else a new one. Measured on an M5 Pro, a copy of 3840x576
      /// RGBA32Float through a new buffer took 2.9 ms to upload and 5.6 to read back, and 0.7 and
      /// 1.7 ms through a reused one; a shared texture written with replaceRegion and read with
      /// getBytes, which needs no blit, took 2.2 and 7.3 ms.
      static id<MTLBuffer> stagingBuffer(id<MTLDevice> device, GPU::SessionResources &pooled, const GPU::PixelLayout &l,
                                         const OfxRectI &r, bool toGPU)
      {
        const size_t rowSize = static_cast<size_t>(r.x2 - r.x1) * static_cast<size_t>(l.pixelBytes);
        GPU::PoolKey key;
        key.bytes = rowSize * static_cast<size_t>(r.y2 - r.y1);
        key.kind = kStagingKind;
        id<MTLBuffer> staging = (__bridge id<MTLBuffer>)pooled.take(key, [&]() -> void * {
          id<MTLBuffer> made = [device newBufferWithLength:key.bytes options:MTLResourceStorageModeShared];
          made.label = @"OFX HostSupport staging";
          return made ? (__bridge_retained void *)made : nullptr;
        });
        if (staging && toGPU) {
          GPU::copyRect(l, r, static_cast<char *>(staging.contents), rowSize, r.x1, r.y1, /*toRows=*/true);
        }
        return staging;
      }

      ////////////////////////////////////////////////////////////////////////////////
      // RenderSession

      /// every buffer and texture the session made (strong): a plug-in releases its images
      /// (clipReleaseImage) while its command buffers may still use them, one made with
      /// commandBufferWithUnretainedReferences doesn't keep them alive, and for textures "The host
      /// MUST keep them alive until the work the plug-in enqueued on the command queue has completed"
      struct RenderSession::Resources {
        std::mutex mutex;
        std::vector<id<MTLBuffer>> buffers;
        std::vector<id<MTLTexture>> textures;
        /// the command buffers of the uploads and the output's clear, committed and not waited for
        /// (waitForCopies()): the plug-in's commands on the queue that use their resources run
        /// after them (hazard tracking, see waitForWork())
        std::vector<id<MTLCommandBuffer>> copies;
      };

      /// Waits for the command buffers of resources' copies committed so far: "" or why one failed
      static std::string waitForCopies(std::mutex &mutex, std::vector<id<MTLCommandBuffer>> &copies)
      {
        std::vector<id<MTLCommandBuffer>> pending;
        {
          std::lock_guard<std::mutex> lock(mutex);
          pending.swap(copies);
        }
        std::string why;
        @autoreleasepool {
          for (id<MTLCommandBuffer> cb : pending) {
            [cb waitUntilCompleted];
            if (cb.status != MTLCommandBufferStatusCompleted && why.empty()) {
              why = std::string(cb.label.UTF8String) + ": " +
                (cb.error ? cb.error.localizedDescription.UTF8String : "the command buffer failed");
            }
          }
        }
        return why;
      }

      /// an image of the session: one of its Metal buffers or textures, which the session keeps
      /// until it ends (RenderSession::Resources)
      class RenderSession::Handle : public GPU::SessionImage {
      public:
        Handle(RenderSession &session, ImageEffect::ClipInstance &clip, const ImageEffect::Image &image,
               id<MTLResource> resource, int rowBytes)
          : GPU::SessionImage(*session._images, clip, image, (__bridge void *)resource, rowBytes)
          , _resource(resource)
        {
        }

        id<MTLResource> resource() const { return _resource; }

      private:
        id<MTLResource> _resource;  ///< an id<MTLBuffer> or id<MTLTexture> (strong; Resources has it too)
      };

      RenderSession::RenderSession(ImageEffect::Instance &effect, Queue &queue, RenderMode mode)
        : _queue(queue)
        , _mode(mode)
        , _ok(sessionAllowed(effect, queue, mode))
        , _scope(effect, !_ok ? ImageEffect::GPURenderScope::API::CPU
                              : mode == RenderMode::Textures ? ImageEffect::GPURenderScope::API::MetalTextures
                                                             : ImageEffect::GPURenderScope::API::Metal,
                 queue.native())
        , _resources(new Resources)
        , _pooled(std::make_unique<GPU::SessionResources>(*queue.device()._pool))
        , _staging(std::make_unique<GPU::SessionResources>(*queue.device()._stagingPool))
        , _images(new GPU::SessionImages("Metal", [&queue](LogLevel level, const std::string &message) {
            queue.device().log(level, message);
          }))
      {
      }

      RenderSession::~RenderSession()
      {
        // the plug-in's work on the resources first, whatever happened (readOutput() may not have
        // run); then _images deletes the images not released, and the resources go back to the pool
        // (released if the wait failed), then _resources goes
        @autoreleasepool {
          GPU::SessionResources::Ending ending = GPU::SessionResources::Ending::Keep;
          std::vector<id<MTLBuffer>> buffers;
          std::vector<id<MTLTexture>> textures;
          {
            std::lock_guard<std::mutex> lock(_resources->mutex);
            buffers = _resources->buffers;
            textures = _resources->textures;
          }
          // (the copies' own command buffers, which keep what they use: a failure only logged)
          const std::string copies = waitForCopies(_resources->mutex, _resources->copies);
          if (!copies.empty()) {
            try {
              _images->log(LogLevel::Error, "the copies to the render's buffers or textures: " + copies);
            } catch (...) {
              // (the host's logger threw: dropped, in a destructor; C.36)
            }
          }
          if (!buffers.empty() || !textures.empty()) {
            bool committed = false;
            const std::string why = waitForWork((__bridge id<MTLCommandQueue>)_queue.native(), buffers, textures,
                                                /*writeTextures=*/true, nullptr, &committed);
            if (!committed) {
              // nothing waited: the plug-in's work may still use them, so they are leaked rather
              // than released under it
              new Resources{ {}, buffers, textures, {} }; // (never deleted)
            }
            ending = !committed ? GPU::SessionResources::Ending::Leak
                                : why.empty() ? GPU::SessionResources::Ending::Keep
                                              : GPU::SessionResources::Ending::Release;
            if (!why.empty()) {
              try {
                _images->log(LogLevel::Error, "waiting for the render's command buffers: " + why +
                             (committed ? std::string()
                                        : " (its " + std::to_string(buffers.size() + textures.size()) +
                                          " buffer(s) and texture(s) are leaked)"));
              } catch (...) {
                // (the host's logger threw: dropped, in a destructor; C.36)
              }
            }
          }
          // then the images the plug-in didn't release, and the session's references, in the pool:
          // a Metal object's dealloc may autorelease (its device), and the thread may have no pool
          _images.reset();
          // back to the pool once no image refers to them any more (and the staging buffers, which
          // only the waited-for blits used)
          _pooled->end(ending);
          _staging->end(ending);
          std::lock_guard<std::mutex> lock(_resources->mutex);
          _resources->buffers.clear();
          _resources->textures.clear();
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

      /// commits cb, a command buffer of the session's copies, without waiting: waitForCopies() does
      static void commitCopy(id<MTLCommandBuffer> cb, std::mutex &mutex, std::vector<id<MTLCommandBuffer>> &copies)
      {
        [cb commit];
        std::lock_guard<std::mutex> lock(mutex);
        copies.push_back(cb);
      }

      RenderSession::Handle *RenderSession::copy(ImageEffect::ClipInstance &clip, ImageEffect::Image &image,
                                                 const OfxRectI &rect, bool output)
      {
        if (!_ok) {
          _images->fail("no Metal render in this session (see its constructor)");
          return nullptr;
        }
        // (all of the upload: the device memory, and the copy with its staging, or the output's
        // clear; the blits committed, not waited for)
        auto timer = _images->timer(&ImageEffect::GPUTransferTimes::upload);
        const GPU::PixelLayout l(image);
        const bool textures = _mode == RenderMode::Textures;
        if (!_images->copyable(l, textures ? "a Metal texture" : "a Metal buffer")) {
          return nullptr;
        }
        const int w = l.width(), h = l.height();
        @autoreleasepool {
          id<MTLDevice> device = (__bridge id<MTLDevice>)_queue.device().nativeDevice();
          if (textures) {
            const MTLPixelFormat format = textureFormat(l);
            if (format == MTLPixelFormatInvalid) {
              // "a host MUST NOT pass ::kOfxImageComponentRGB images as textures"
              _images->fail("an image of components " + l.componentsName + " can't be a Metal texture (RGBA or Alpha only)");
              return nullptr;
            }
            if (w > kMaxTextureSize || h > kMaxTextureSize) {
              _images->fail("an image of " + std::to_string(w) + "x" + std::to_string(h) + " can't be a Metal texture (" +
                            std::to_string(kMaxTextureSize) + " at most)");
              return nullptr;
            }
            MTLTextureDescriptor *desc = [MTLTextureDescriptor texture2DDescriptorWithPixelFormat:format
                                                                                            width:static_cast<NSUInteger>(w)
                                                                                           height:static_cast<NSUInteger>(h)
                                                                                        mipmapped:NO];
            // "Source textures MUST be readable from shaders; the output texture MUST be writable
            // from shaders" (and readable: a plug-in may read what it wrote); the output is also a
            // render target, for its clear (below)
            desc.usage = output ? (MTLTextureUsageShaderRead | MTLTextureUsageShaderWrite | MTLTextureUsageRenderTarget)
                                : MTLTextureUsageShaderRead;
            // GPU-only: the pixels go through shared staging buffers (reused, stagingBuffer()) and
            // blits, on every Mac
            desc.storageMode = MTLStorageModePrivate;
            GPU::PoolKey key;
            key.bytes = l.packedRow() * static_cast<size_t>(h);
            key.kind = kTextureKind;
            key.width = w;
            key.height = h;
            key.format = static_cast<unsigned long long>(format);
            key.usage = static_cast<unsigned long long>(desc.usage);
            id<MTLTexture> texture = (__bridge id<MTLTexture>)_pooled->take(key, [&]() -> void * {
              id<MTLTexture> made = [device newTextureWithDescriptor:desc];
              made.label = @"OFX HostSupport image";
              return made ? (__bridge_retained void *)made : nullptr;
            });
            if (!texture) {
              _images->fail("a Metal texture of " + std::to_string(w) + "x" + std::to_string(h) + " " + l.componentsName +
                            " " + l.depth + ": newTextureWithDescriptor failed");
              return nullptr;
            }
            {
              std::lock_guard<std::mutex> lock(_resources->mutex);
              _resources->textures.push_back(texture);
            }
            // an input: rect's pixels; the output: all of it cleared to 0 (transparent black), or a
            // float one to Hooks::floatOutputClearBits (bits), not the host's pixels, which the
            // plug-in overwrites: it renders "the region that should be written to"
            // (kOfxImageEffectPropRenderWindow), and nothing gives it the output's pixels before.
            // Metal has no texture fill: an empty render pass whose load action clears it
            // ("MTLLoadActionClear: The GPU writes a value to every pixel in the attachment at the
            // start of the render pass", MTLLoadAction), with no memory of its own. Its clear colour
            // is a double: a quiet NaN keeps its payload through it, a signalling NaN comes back
            // quieted (black-box probes on Apple silicon; Hooks::floatOutputClearBits).
            // The pass is on the queue, committed, not waited for: the plug-in's commands
            // on the queue that read or write the texture run after it (hazard tracking: see
            // waitForWork()); readOutput() and the session's end wait for it (waitForCopies()).
            id<MTLCommandQueue> queue = (__bridge id<MTLCommandQueue>)_queue.native();
            if (output) {
              const std::uint32_t bits = GPU::outputClearBits(l, _queue.device().hooks().floatOutputClearBits);
              float value = 0.f;
              std::memcpy(&value, &bits, sizeof value);
              MTLRenderPassDescriptor *pass = [MTLRenderPassDescriptor renderPassDescriptor];
              pass.colorAttachments[0].texture = texture;
              pass.colorAttachments[0].loadAction = MTLLoadActionClear;
              pass.colorAttachments[0].clearColor = MTLClearColorMake(value, value, value, value);
              pass.colorAttachments[0].storeAction = MTLStoreActionStore;
              id<MTLCommandBuffer> cb = [queue commandBuffer];
              id<MTLRenderCommandEncoder> clear = cb ? [cb renderCommandEncoderWithDescriptor:pass] : nil;
              if (!clear) {
                _images->fail("clearing a Metal texture: no render command encoder");
                return nullptr;
              }
              cb.label = @"OFX HostSupport clear";
              [clear endEncoding];
              commitCopy(cb, _resources->mutex, _resources->copies);
              return new Handle(*this, clip, image, texture, 0);
            }
            const OfxRectI r = GPU::intersect(rect, l.bounds);
            if (r.x2 > r.x1) {
              id<MTLBuffer> staging = stagingBuffer(device, *_staging, l, r, /*toGPU=*/true);
              // (retained references: the command buffer keeps the staging buffer until it completes;
              // the session keeps it until its end, the pool after it)
              id<MTLCommandBuffer> cb = staging ? [queue commandBuffer] : nil;
              id<MTLBlitCommandEncoder> blit = cb ? [cb blitCommandEncoder] : nil;
              if (!blit) {
                _images->fail("uploading a Metal texture: no blit command buffer");
                return nullptr;
              }
              cb.label = @"OFX HostSupport upload";
              const MTLRegion region = textureRegion(l, r);
              const NSUInteger rowBytes = region.size.width * static_cast<NSUInteger>(l.pixelBytes);
              [blit copyFromBuffer:staging sourceOffset:0 sourceBytesPerRow:rowBytes
                   sourceBytesPerImage:rowBytes * region.size.height sourceSize:region.size toTexture:texture
                      destinationSlice:0 destinationLevel:0 destinationOrigin:region.origin];
              [blit endEncoding];
              commitCopy(cb, _resources->mutex, _resources->copies);
            }
            // "::kOfxImagePropRowBytes has no meaning for a texture and is 0"
            return new Handle(*this, clip, image, texture, 0);
          }
          // the pixels, then kPadding bytes for waitForWork(), at a multiple of 4
          const size_t pixels = l.packedRow() * static_cast<size_t>(h);
          const size_t length = (pixels + 3) / 4 * 4 + kPadding;
          // shared storage: the CPU copies to and from it, and it needs no synchronization on any Mac
          GPU::PoolKey key;
          key.bytes = length;
          id<MTLBuffer> buffer = (__bridge id<MTLBuffer>)_pooled->take(key, [&]() -> void * {
            id<MTLBuffer> made = [device newBufferWithLength:length options:MTLResourceStorageModeShared];
            made.label = @"OFX HostSupport image";
            return made ? (__bridge_retained void *)made : nullptr;
          });
          if (!buffer) {
            _images->fail("a Metal buffer of " + std::to_string(w) + "x" + std::to_string(h) + " " + l.componentsName +
                          " " + l.depth + " (" + std::to_string(length) + " bytes): newBufferWithLength failed");
            return nullptr;
          }
          {
            std::lock_guard<std::mutex> lock(_resources->mutex);
            _resources->buffers.push_back(buffer);
          }
          if (!output) {
            // the pixels of rect, in the buffer of the bounds
            GPU::copyRect(l, GPU::intersect(rect, l.bounds), static_cast<char *>(buffer.contents), l.packedRow(),
                          l.bounds.x1, l.bounds.y1, /*toRows=*/true);
          } else {
            // the output: its pixels cleared to 0 (transparent black), or a float one's to
            // Hooks::floatOutputClearBits, not the host's (see the textures above), by the CPU as an
            // input's copy is: shared storage, written before the plug-in's commands, with no GPU
            // command a CPU write by the plug-in could race
            GPU::fillPattern(static_cast<char *>(buffer.contents), pixels,
                             GPU::outputClearBits(l, _queue.device().hooks().floatOutputClearBits));
          }
          return new Handle(*this, clip, image, buffer, static_cast<int>(l.packedRow()));
        }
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
        // the copies' command buffers first (their status: a failed upload fails the render)
        const std::string copies = waitForCopies(_resources->mutex, _resources->copies);
        if (!copies.empty()) {
          _images->fail("the copies to the render's buffers or textures: " + copies);
          return false;
        }
        @autoreleasepool {
          id<MTLResource> output = static_cast<Handle *>(_images->output())->resource();
          const bool textures = _mode == RenderMode::Textures;
          id<MTLBuffer> buffer = textures ? nil : (id<MTLBuffer>)output;
          id<MTLTexture> texture = textures ? (id<MTLTexture>)output : nil;
          const GPU::PixelLayout l(*_images->outputImage());
          if (!l.data) {
            _images->fail("an output image without pixel data");
            return false;
          }
          // the render window only: the plug-in renders "the window (in PixelCoordinates) to render"
          // (kOfxImageEffectPropRenderWindow), and the host's other pixels stay as they are
          const OfxRectI r = GPU::intersect(_images->renderWindow(), l.bounds);
          Readback readback = { texture, MTLRegion(), nil, 0 };
          if (textures && r.x2 > r.x1) {
            readback.region = textureRegion(l, r);
            readback.rowBytes = readback.region.size.width * static_cast<NSUInteger>(l.pixelBytes);
            readback.staging = stagingBuffer((__bridge id<MTLDevice>)_queue.device().nativeDevice(), *_staging, l, r,
                                             /*toGPU=*/false);
            if (!readback.staging) {
              _images->fail("reading a Metal texture back: no staging buffer");
              return false;
            }
          }
          const std::string why = waitForWork((__bridge id<MTLCommandQueue>)_queue.native(),
                                              textures ? std::vector<id<MTLBuffer>>() : std::vector<id<MTLBuffer>>{ buffer },
                                              textures ? std::vector<id<MTLTexture>>{ texture } : std::vector<id<MTLTexture>>(),
                                              /*writeTextures=*/false, readback.staging ? &readback : nullptr);
          if (!why.empty()) {
            _images->fail("waiting for the render's command buffers: " + why);
            return false;
          }
          if (textures) {
            if (readback.staging) {
              GPU::copyRect(l, r, static_cast<char *>(readback.staging.contents), readback.rowBytes, r.x1, r.y1,
                            /*toRows=*/false);
            }
          } else {
            GPU::copyRect(l, GPU::intersect(_images->renderWindow(), l.bounds), static_cast<char *>(buffer.contents),
                          l.packedRow(), l.bounds.x1, l.bounds.y1, /*toRows=*/false);
          }
          return true;
        }
      }

      ImageEffect::Image *RenderSession::getImage(ImageEffect::ClipInstance &clip, ImageEffect::Image *image)
      {
        return _images->getImage(clip, image, [this](ImageEffect::ClipInstance &c, ImageEffect::Image &i,
                                                     const OfxRectI &r) { return copy(c, i, r, false); });
      }

    } // Metal
  } // Host
} // OFX
