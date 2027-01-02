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
#include "ofxhMetalQueueWork.h"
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

      using namespace Detail;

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
      /// nil if it can't be made. From the device's staging pool (taken by pooled, which gives it
      /// back after the wait for the blits that use it): an idle staging buffer of that length, else
      /// a new one. Measured on an M5 Pro, a copy of 3840x576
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
          id<MTLBuffer> made = allocate([&] { return [device newBufferWithLength:key.bytes options:MTLResourceStorageModeShared]; }, true);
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

      /// What the session uses until it ends: every buffer and texture that it gave the plug-in, which
      /// releases its images (clipReleaseImage) while its command buffers may still use them (one made
      /// with commandBufferWithUnretainedReferences doesn't keep them alive, and for textures "The
      /// host MUST keep them alive until the work the plug-in enqueued on the command queue has
      /// completed"); and the GPUImages: the inputs given from one, and the output kept. Any thread
      /// may add one
      struct RenderSession::Used {
        std::mutex mutex;
        std::vector<id<MTLResource>> resources;
        std::vector<ImageEffect::GPUImagePtr> images;
      };

      /// The output of a session, kept on the device (RenderSession::keepOutput()): a buffer or a
      /// texture that the work of a Queue writes. The Queue may end before it: the work is then done
      class KeptImage : public ImageEffect::GPUImage {
      public:
        KeptImage(std::shared_ptr<QueueWork> work, const GPU::PixelLayout &l, const GPU::PoolKey &key, id<MTLResource> resource,
                  bool textures)
          : ImageEffect::GPUImage(textures ? API::MetalTexture : API::MetalBuffer, &work->device(), l.bounds, l.depth,
                                  l.componentsName, textures ? 0 : static_cast<int>(l.packedRow()), key.bytes)
          , _work(std::move(work)), _key(key), _resource(resource)
        {
        }
        ~KeptImage() override
        {
          // (on any thread: Metal may autorelease as it frees the resource)
          @autoreleasepool {
            void *const resource = (__bridge void *)_resource;
            _resource = nil;  // (the image still owns the pool's reference)
            try {
              _work->free(_key, resource);
            } catch (...) {
              // (out of host memory: leaked; C.36)
            }
          }
        }
        bool available() const override { return !_work->unfinished(); }
        QueueWork &work() const { return *_work; }
        id<MTLResource> resource() const { return _resource; }

      private:
        const std::shared_ptr<QueueWork> _work;
        const GPU::PoolKey _key;
        id<MTLResource> _resource;
      };

      /// an image of the session: one of its Metal buffers or textures, which the session keeps
      /// until it ends (RenderSession::Used)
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
        id<MTLResource> _resource;  ///< an id<MTLBuffer> or id<MTLTexture> (strong; Used has it too)
      };

      RenderSession::RenderSession(ImageEffect::Instance &effect, Queue &queue, RenderMode mode)
        : _queue(queue)
        , _work(queue._work)
        , _mode(mode)
        , _ok(sessionAllowed(effect, queue, mode))
        , _scope(effect, !_ok ? ImageEffect::GPURenderScope::API::CPU
                              : mode == RenderMode::Textures ? ImageEffect::GPURenderScope::API::MetalTextures
                                                             : ImageEffect::GPURenderScope::API::Metal,
                 queue.native())
        , _used(new Used)
        , _pooled(std::make_unique<GPU::SessionResources>(*queue.device()._pool))
        , _staging(std::make_unique<GPU::SessionResources>(*queue.device()._stagingPool))
        , _images(new GPU::SessionImages("Metal", [&queue](LogLevel level, const std::string &message) {
            queue.device().log(level, message);
          }))
        , _errorsBefore(_work->openSession(_ok))
      {
      }

      RenderSession::~RenderSession()
      {
        // the plug-in's work on the resources first, unless the output is kept; then _images deletes
        // the images not released; then the resources go back to the pools, or stay idle for the next
        // session on the queue (also if the wait failed: until a later one works)
        @autoreleasepool {
          // (again: a wait since they were given, a nested session's, may have come before some of the
          // plug-in's work on them)
          for (id<MTLResource> r : _used->resources) {
            _work->use(r);
          }
          _work->closeSession(_ok);
          bool done = false;
          try {
            if (_ok && !_kept) {
              const GPU::QueueWork::Result result = _work->wait(false);
              done = result.done;
              if (!result.error.empty()) {
                _images->log(LogLevel::Error, "waiting for the render's command buffers: " + result.error);
              }
            }
          } catch (...) {
            // (out of memory, or the host's logger threw; C.36)
          }
          // the images the plug-in didn't release, and the session's references, in the autorelease
          // pool: a Metal object's dealloc may autorelease (its device), and the thread may have none
          _images.reset();
          for (GPU::SessionResources *resources : { _pooled.get(), _staging.get() }) {
            if (done) {
              resources->end(GPU::SessionResources::Ending::Keep);
              continue;
            }
            for (const auto &r : resources->handAll()) {
              try {
                _work->free(r.first, r.second);
              } catch (...) {
                // (out of host memory: leaked; C.36)
              }
            }
          }
          _used.reset();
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

      RenderSession::Handle *RenderSession::copy(ImageEffect::ClipInstance &clip, ImageEffect::Image &image,
                                                 const OfxRectI &rect, bool output)
      {
        if (!_ok) {
          _images->fail("no Metal render in this session (see its constructor)");
          return nullptr;
        }
        if (!output && image.gpuImage() && image.gpuImage()->available() && usable(*image.gpuImage(), image)) {
          return borrow(clip, image, image.gpuImage());
        }
        // (all of the upload: the device memory, and the copy with its staging, or the output's
        // clear; the blits committed, not waited for)
        auto timer = _images->timer(&ImageEffect::GPUTransferTimes::upload);
        const GPU::PixelLayout l(image);
        const bool textures = _mode == RenderMode::Textures;
        if (!_images->copyable(l, textures ? "a Metal texture" : "a Metal buffer", /*needsData=*/!output)) {
          return nullptr;
        }
        // an input: rect's pixels; the output: all of it cleared to 0 (transparent black), or a
        // float one to Hooks::floatOutputClearBits (bits), not the host's pixels, which the
        // plug-in overwrites: it renders "the region that should be written to"
        // (kOfxImageEffectPropRenderWindow), and nothing gives it the output's pixels before.
        const std::uint32_t bits = output ? GPU::outputClearBits(l, _queue.device().hooks().floatOutputClearBits) : 0;
        // A buffer that earlier work on the queue may still use isn't given to an upload, which the
        // CPU writes
        Handle *handle = make(clip, image, output, /*fromQueue=*/output || textures, [&](void *made, bool inUse, bool &noMemory) {
          if (textures) {
            return output ? clearTexture(made, bits) : uploadTexture(made, image, rect, noMemory);
          }
          id<MTLBuffer> buffer = (__bridge id<MTLBuffer>)made;
          char *pixels = static_cast<char *>(buffer.contents);
          std::string why;
          if (!output) {
            // the pixels of rect, in the buffer of the bounds
            GPU::copyRect(l, GPU::intersect(rect, l.bounds), pixels, l.packedRow(), l.bounds.x1, l.bounds.y1, /*toRows=*/true);
          } else if (!inUse) {
            // by the CPU as an input's copy is: shared storage, written before the plug-in's
            // commands, with no GPU command a CPU write by the plug-in could race
            GPU::fillPattern(pixels, l.packedRow() * static_cast<size_t>(l.height()), bits);
          } else {
            // (the padding too: the pixels may end inside an item)
            const std::uint32_t count = static_cast<std::uint32_t>(buffer.length / 4);
            id<MTLCommandBuffer> cb = QueueWork::dispatch(_queue.device(), (__bridge id<MTLCommandQueue>)_queue.native(),
                                               "fill", count, 1, why, ^(id<MTLComputeCommandEncoder> enc) {
              [enc setBuffer:buffer offset:0 atIndex:0];
              [enc setBytes:&bits length:sizeof bits atIndex:1];
              [enc setBytes:&count length:sizeof count atIndex:2];
            });
            if (cb) {
              _work->commit(cb);
            }
          }
          return why;
        });
        if (handle && !output) {
          _images->count(&ImageEffect::GPUTransferCounts::uploads);
        }
        return handle;
      }

      std::string RenderSession::clearTexture(void *to, std::uint32_t bits)
      {
        // Metal has no texture fill: an empty render pass whose load action clears it
        // ("MTLLoadActionClear: The GPU writes a value to every pixel in the attachment at the
        // start of the render pass", MTLLoadAction), with no memory of its own. Its clear colour
        // is a double: a quiet NaN keeps its payload through it, a signalling NaN comes back
        // quieted (black-box probes on Apple silicon; Hooks::floatOutputClearBits).
        // The pass is on the queue, committed, not waited for: the plug-in's commands
        // on the queue that read or write the texture run after it (hazard tracking: see QueueWork)
        float value = 0.f;
        std::memcpy(&value, &bits, sizeof value);
        MTLRenderPassDescriptor *pass = [MTLRenderPassDescriptor renderPassDescriptor];
        pass.colorAttachments[0].texture = (__bridge id<MTLTexture>)to;
        pass.colorAttachments[0].loadAction = MTLLoadActionClear;
        pass.colorAttachments[0].clearColor = MTLClearColorMake(value, value, value, value);
        pass.colorAttachments[0].storeAction = MTLStoreActionStore;
        id<MTLCommandBuffer> cb = [(__bridge id<MTLCommandQueue>)_queue.native() commandBuffer];
        id<MTLRenderCommandEncoder> clear = cb ? [cb renderCommandEncoderWithDescriptor:pass] : nil;
        if (!clear) {
          return "clearing it: no render command encoder";
        }
        cb.label = @"OFX HostSupport clear";
        [clear endEncoding];
        _work->commit(cb);
        return std::string();
      }

      std::string RenderSession::uploadTexture(void *to, ImageEffect::Image &image, const OfxRectI &rect, bool &noMemory)
      {
        const GPU::PixelLayout l(image);
        const OfxRectI r = GPU::intersect(rect, l.bounds);
        if (r.x2 <= r.x1 || r.y2 <= r.y1) {
          return std::string();
        }
        id<MTLBuffer> staging = stagingBuffer((__bridge id<MTLDevice>)_queue.device().nativeDevice(), *_staging, l, r, /*toGPU=*/true);
        noMemory = !staging;
        // (the staging buffer stays with the session, then with the queue until its next wait)
        id<MTLCommandBuffer> cb = staging ? [(__bridge id<MTLCommandQueue>)_queue.native() commandBuffer] : nil;
        id<MTLBlitCommandEncoder> blit = cb ? [cb blitCommandEncoder] : nil;
        if (!blit) {
          return staging ? "uploading it: no blit command buffer" : "uploading it: no staging buffer";
        }
        cb.label = @"OFX HostSupport upload";
        const MTLRegion region = textureRegion(l, r);
        const NSUInteger rowBytes = region.size.width * static_cast<NSUInteger>(l.pixelBytes);
        [blit copyFromBuffer:staging sourceOffset:0 sourceBytesPerRow:rowBytes
             sourceBytesPerImage:rowBytes * region.size.height sourceSize:region.size toTexture:(__bridge id<MTLTexture>)to
                destinationSlice:0 destinationLevel:0 destinationOrigin:region.origin];
        [blit endEncoding];
        _work->commit(cb);
        return std::string();
      }

      RenderSession::Handle *RenderSession::make(ImageEffect::ClipInstance &clip, const ImageEffect::Image &image, bool output,
                                                 bool fromQueue, const Init &init)
      {
        const GPU::PixelLayout l(image);
        const bool textures = _mode == RenderMode::Textures;
        const int w = l.width(), h = l.height();
        const std::string what = std::string(textures ? "a Metal texture" : "a Metal buffer") + " of " + std::to_string(w) + "x" +
          std::to_string(h) + " " + l.componentsName + " " + l.depth;
        @autoreleasepool {
          id<MTLDevice> device = (__bridge id<MTLDevice>)_queue.device().nativeDevice();
          GPU::PoolKey key;
          std::function<id<MTLResource>()> create;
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
            // render target, for its clear (clearTexture())
            desc.usage = output ? (MTLTextureUsageShaderRead | MTLTextureUsageShaderWrite | MTLTextureUsageRenderTarget)
                                : MTLTextureUsageShaderRead;
            // GPU-only: the pixels go through shared staging buffers (reused, stagingBuffer()) and
            // blits, on every Mac
            desc.storageMode = MTLStorageModePrivate;
            key.bytes = l.packedRow() * static_cast<size_t>(h);
            key.kind = kTextureKind;
            key.width = w;
            key.height = h;
            key.format = static_cast<unsigned long long>(format);
            key.usage = static_cast<unsigned long long>(desc.usage);
            create = [device, desc] { return (id<MTLResource>)[device newTextureWithDescriptor:desc]; };
          } else {
            // the pixels, then kPadding bytes for the queue's wait, at a multiple of 4
            key.bytes = (l.packedRow() * static_cast<size_t>(h) + 3) / 4 * 4 + kPadding;
            // shared storage: the CPU copies to and from it, and it needs no synchronization on any Mac
            create = [device, &key] { return (id<MTLResource>)[device newBufferWithLength:key.bytes options:MTLResourceStorageModeShared]; };
          }
          // (first one that earlier work on this queue used: the commands on it come after that work)
          void *idle = fromQueue ? _work->takeIdle(key) : nullptr;
          if (idle) {
            _pooled->adopt(key, idle);
          }
          id<MTLResource> made = (__bridge id<MTLResource>)(idle ? idle : _pooled->take(key, [&]() -> void * {
            id<MTLResource> r = allocate(create);
            r.label = @"OFX HostSupport image";
            return r ? (__bridge_retained void *)r : nullptr;
          }));
          if (!made) {
            // (the queue's idle memory can't be released before a wait, which may never end here: the
            // plug-in may hold an enqueued command buffer)
            _images->fail(what + ": it can't be made (" + std::to_string(key.bytes) + " bytes)", GPU::SessionImages::Failure::OutOfMemory);
            return nullptr;
          }
          bool noMemory = false;
          const std::string why = init((__bridge void *)made, idle != nullptr, noMemory);
          if (!why.empty()) {
            _images->fail(what + ": " + why, noMemory ? GPU::SessionImages::Failure::OutOfMemory : GPU::SessionImages::Failure::Other);
            return nullptr;
          }
          use((__bridge void *)made);
          // "::kOfxImagePropRowBytes has no meaning for a texture and is 0"
          return new Handle(*this, clip, image, made, textures ? 0 : static_cast<int>(l.packedRow()));
        }
      }

      void RenderSession::use(void *memory)
      {
        id<MTLResource> resource = (__bridge id<MTLResource>)memory;
        _work->use(resource);
        std::lock_guard<std::mutex> lock(_used->mutex);
        _used->resources.push_back(resource);
      }

      /// r is inside b
      static bool inside(const OfxRectI &r, const OfxRectI &b)
      {
        return r.x1 >= b.x1 && r.y1 >= b.y1 && r.x2 <= b.x2 && r.y2 <= b.y2;
      }

      /// A command buffer on a queue, to commit, that copies the pixels of part, inside fromBounds, from
      /// a resource of fromBounds to one of part's bounds (buffers or textures, of the same format);
      /// nil if it can't be made, with the reason in why
      static id<MTLCommandBuffer> copyPart(Queue &on, id<MTLResource> from, const OfxRectI &fromBounds, id<MTLResource> to,
                                           const OfxRectI &part, int pixelBytes, std::string &why)
      {
        id<MTLCommandQueue> queue = (__bridge id<MTLCommandQueue>)on.native();
        const NSUInteger x = static_cast<NSUInteger>(part.x1 - fromBounds.x1), y = static_cast<NSUInteger>(part.y1 - fromBounds.y1);
        const NSUInteger w = static_cast<NSUInteger>(part.x2 - part.x1), h = static_cast<NSUInteger>(part.y2 - part.y1);
        if ([from conformsToProtocol:@protocol(MTLTexture)]) {
          id<MTLCommandBuffer> cb = [queue commandBuffer];
          id<MTLBlitCommandEncoder> blit = cb ? [cb blitCommandEncoder] : nil;
          if (!blit) {
            why = "copying it: no blit command buffer";
            return nil;
          }
          cb.label = @"OFX HostSupport copy";
          [blit copyFromTexture:(id<MTLTexture>)from sourceSlice:0 sourceLevel:0 sourceOrigin:MTLOriginMake(x, y, 0)
                     sourceSize:MTLSizeMake(w, h, 1) toTexture:(id<MTLTexture>)to destinationSlice:0 destinationLevel:0
              destinationOrigin:MTLOriginMake(0, 0, 0)];
          [blit endEncoding];
          return cb;
        }
        // (the kernel's struct Part)
        struct {
          std::uint64_t offset, fromRow, toRow;
          std::uint32_t pixelBytes, width, height;
        } p;
        p.pixelBytes = static_cast<std::uint32_t>(pixelBytes);
        p.fromRow = static_cast<std::uint64_t>(fromBounds.x2 - fromBounds.x1) * p.pixelBytes;
        p.toRow = static_cast<std::uint64_t>(w) * p.pixelBytes;
        p.offset = y * p.fromRow + x * p.pixelBytes;
        p.width = static_cast<std::uint32_t>(w);
        p.height = static_cast<std::uint32_t>(h);
        return QueueWork::dispatch(on.device(), queue, "copyPart", w, h, why, ^(id<MTLComputeCommandEncoder> enc) {
          [enc setBuffer:(id<MTLBuffer>)from offset:0 atIndex:0];
          [enc setBuffer:(id<MTLBuffer>)to offset:0 atIndex:1];
          [enc setBytes:&p length:sizeof p atIndex:2];
        });
      }

      RenderSession::Handle *RenderSession::borrow(ImageEffect::ClipInstance &clip, ImageEffect::Image &image,
                                                   const ImageEffect::GPUImagePtr &from)
      {
        const auto &kept = dynamic_cast<const KeptImage &>(*from);
        QueueWork &work = kept.work();
        const bool sameQueue = &work == _work.get();
        if (!sameQueue && work.pending()) {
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
        const OfxRectI b = image.getBounds(), &k = kept.bounds();
        Handle *handle = nullptr;
        if (sameQueue && b.x1 == k.x1 && b.y1 == k.y1 && b.x2 == k.x2 && b.y2 == k.y2) {
          {
            // (the host may drop it, and a nested session use its memory again, before the plug-in
            // enqueues the work that reads it)
            std::lock_guard<std::mutex> lock(_used->mutex);
            _used->images.push_back(from);
          }
          @autoreleasepool {
            use((__bridge void *)kept.resource());
            handle = new Handle(*this, clip, image, kept.resource(), kept.rowBytes());
          }
        } else {
          // A copy made on the device. Of a part: an id<MTLBuffer> has no offset for the plug-in to start
          // at, nor a texture. Of an image of another queue: Metal tracks the hazards of a queue's
          // commands, and the plug-in's that read the image and those of the other queue that write its
          // memory next would be on two. So it is made on a queue of its own and waited for, and
          // not in memory that the work of this session's queue may still use
          auto timer = _images->timer(&ImageEffect::GPUTransferTimes::upload);
          handle = make(clip, image, /*output=*/false, /*fromQueue=*/sameQueue, [&](void *memory, bool, bool &) {
            id<MTLResource> made = (__bridge id<MTLResource>)memory;
            std::string why;
            if (sameQueue) {
              id<MTLCommandBuffer> cb = copyPart(_queue, kept.resource(), k, made, b, GPU::PixelLayout(image).pixelBytes, why);
              if (cb) {
                _work->commit(cb);
              }
              return why;
            }
            Queue own(_queue.device());
            id<MTLCommandBuffer> cb = own.native() ? copyPart(own, kept.resource(), k, made, b, GPU::PixelLayout(image).pixelBytes, why) : nil;
            if (cb) {
              why = work.readElsewhere(cb);
            }
            return own.native() ? why : own.error();
          });
          if (!handle) {
            return nullptr;
          }
          _images->count(&ImageEffect::GPUTransferCounts::copies);
        }
        _images->count(&ImageEffect::GPUTransferCounts::reused);
        return handle;
      }

      bool RenderSession::usable(const ImageEffect::GPUImage &from, const ImageEffect::Image &image) const
      {
        const OfxRectI b = image.getBounds();
        return from.api() == (_mode == RenderMode::Textures ? ImageEffect::GPUImage::API::MetalTexture : ImageEffect::GPUImage::API::MetalBuffer) &&
          from.device() == &_queue.device() && from.depth() == image.getStringProperty(kOfxImageEffectPropPixelDepth) &&
          from.components() == image.getStringProperty(kOfxImageEffectPropComponents) && b.x2 > b.x1 && b.y2 > b.y1 &&
          inside(b, from.bounds());
      }

      ImageEffect::Image *RenderSession::setOutput(ImageEffect::ClipInstance &clip, ImageEffect::Image &image,
                                                   const OfxRectI &renderWindow)
      {
        _kept = false;
        return _images->setOutput(clip, image, renderWindow, [this](ImageEffect::ClipInstance &c, ImageEffect::Image &i,
                                                                    const OfxRectI &r) { return copy(c, i, r, true); });
      }

      /// A command buffer on queue, to commit, that copies the pixels of r from texture, of bounds,
      /// to staging, in packed rows; nil if it can't be made
      static id<MTLCommandBuffer> readTexture(id<MTLCommandQueue> queue, id<MTLTexture> texture, const OfxRectI &bounds,
                                              const OfxRectI &r, int pixelBytes, id<MTLBuffer> staging)
      {
        const NSUInteger w = static_cast<NSUInteger>(r.x2 - r.x1), h = static_cast<NSUInteger>(r.y2 - r.y1);
        const NSUInteger rowBytes = w * static_cast<NSUInteger>(pixelBytes);
        id<MTLCommandBuffer> cb = staging ? [queue commandBuffer] : nil;
        id<MTLBlitCommandEncoder> blit = cb ? [cb blitCommandEncoder] : nil;
        cb.label = @"OFX HostSupport readback";
        [blit copyFromTexture:texture sourceSlice:0 sourceLevel:0
                 sourceOrigin:MTLOriginMake(static_cast<NSUInteger>(r.x1 - bounds.x1), static_cast<NSUInteger>(r.y1 - bounds.y1), 0)
                   sourceSize:MTLSizeMake(w, h, 1) toBuffer:staging destinationOffset:0
       destinationBytesPerRow:rowBytes destinationBytesPerImage:rowBytes * h];
        [blit endEncoding];
        return blit ? cb : nil;
      }

      /// the pixels of r from a buffer of bounds to l's CPU pixels: the GPU doesn't write them any more
      static void readBuffer(id<MTLBuffer> buffer, const OfxRectI &bounds, const GPU::PixelLayout &l, const OfxRectI &r)
      {
        GPU::copyRect(l, r, static_cast<char *>(buffer.contents),
                      static_cast<size_t>(bounds.x2 - bounds.x1) * static_cast<size_t>(l.pixelBytes), bounds.x1, bounds.y1,
                      /*toRows=*/false);
      }

      bool RenderSession::readOutput()
      {
        auto timer = _images->timer(&ImageEffect::GPUTransferTimes::readback);
        if (!_images->hasOutput()) {
          return false;
        }
        @autoreleasepool {
          id<MTLResource> output = static_cast<Handle *>(_images->output())->resource();
          const GPU::PixelLayout l(*_images->outputImage());
          if (!l.data) {
            _images->fail("an output image without pixel data");
            return false;
          }
          // the render window only: the plug-in renders "the window (in PixelCoordinates) to render"
          // (kOfxImageEffectPropRenderWindow), and the host's other pixels stay as they are
          const OfxRectI bounds = _images->output()->getBounds();
          const OfxRectI r = GPU::intersect(_images->renderWindow(), l.bounds);
          const bool staged = _mode == RenderMode::Textures && r.x2 > r.x1 && r.y2 > r.y1;
          id<MTLBuffer> staging = nil;
          if (staged) {
            staging = stagingBuffer((__bridge id<MTLDevice>)_queue.device().nativeDevice(), *_staging, l, r, /*toGPU=*/false);
            id<MTLCommandBuffer> cb = readTexture((__bridge id<MTLCommandQueue>)_queue.native(), (id<MTLTexture>)output, bounds, r,
                                                  l.pixelBytes, staging);
            if (!cb) {
              _images->fail(staging ? "reading a Metal texture back: no blit command buffer"
                                    : "reading a Metal texture back: no staging buffer",
                            staging ? GPU::SessionImages::Failure::Other : GPU::SessionImages::Failure::OutOfMemory);
              return false;
            }
            _work->commit(cb);
          }
          // (an error that a session nested in this one found before is this render's too)
          const std::string earlier = _work->errorSince(_errorsBefore);
          // for the uploads (a failed one fails the render), the plug-in's commands, that copy, and the
          // renders before on the queue
          std::string why = _work->wait(true).why;
          if (why.empty()) {
            why = earlier;
          }
          if (!why.empty()) {
            _images->fail("the render's command buffers, or earlier ones on its queue: " + why);
            return false;
          }
          if (staged) {
            GPU::copyRect(l, r, static_cast<char *>(staging.contents),
                          static_cast<size_t>(r.x2 - r.x1) * static_cast<size_t>(l.pixelBytes), r.x1, r.y1, /*toRows=*/false);
          } else if (_mode == RenderMode::Buffers) {
            readBuffer((id<MTLBuffer>)output, bounds, l, r);
          }
          _images->count(&ImageEffect::GPUTransferCounts::readbacks);
          return true;
        }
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
        // (nothing to start: a command buffer runs once committed)
        @autoreleasepool {
          id<MTLResource> output = static_cast<Handle *>(_images->output())->resource();
          try {
            std::lock_guard<std::mutex> lock(_used->mutex);
            // (the plug-in may not have released its output: the session keeps the image too)
            _used->images.reserve(_used->images.size() + 1);
            void *resource = (__bridge void *)output;
            ImageEffect::GPUImagePtr kept = std::make_shared<KeptImage>(_work, GPU::PixelLayout(*_images->output()),
                                                                        _pooled->keyOf(resource), output, _mode == RenderMode::Textures);
            _pooled->hand(resource);
            _used->images.push_back(kept);
            _work->imageKept(true);
            _kept = true;
            _images->count(&ImageEffect::GPUTransferCounts::kept);
            return kept;
          } catch (const std::bad_alloc &) {
            _images->fail("out of host memory when the output was kept", GPU::SessionImages::Failure::OutOfMemory);
          }
          return nullptr;
        }
      }

      ImageEffect::Image *RenderSession::getImage(ImageEffect::ClipInstance &clip, ImageEffect::Image *image)
      {
        return _images->getImage(clip, image, [this](ImageEffect::ClipInstance &c, ImageEffect::Image &i,
                                                     const OfxRectI &r) { return copy(c, i, r, false); });
      }

      ImageEffect::GPUWaitResult readBack(const ImageEffect::GPUImage &image, ImageEffect::Image &to, const OfxRectI &r,
                                          std::string *error)
      {
        std::string why;
        ImageEffect::GPUWaitResult result = ImageEffect::GPUWaitResult::Failed;
        const auto *kept = dynamic_cast<const KeptImage *>(&image);
        const GPU::PixelLayout l(to);
        if (!kept || !kept->available()) {
          why = "the image isn't available on a Metal device";
        } else if (!l.data || l.depth != image.depth() || l.componentsName != image.components() ||
                   !inside(r, l.bounds) || !inside(r, image.bounds())) {
          why = "no such pixels to read back, or no memory for them";
        } else if (kept->work().inSession()) {
          why = "a render session is open on the image's queue";
          result = ImageEffect::GPUWaitResult::Refused;
        } else {
          why = kept->work().wait(true).why;
          if (why.empty() && r.x2 > r.x1 && r.y2 > r.y1) {
            @autoreleasepool {
              if (image.api() == ImageEffect::GPUImage::API::MetalBuffer) {
                readBuffer((id<MTLBuffer>)kept->resource(), image.bounds(), l, r);
              } else {
                // (on a queue of its own: the image's may have ended, and its work is done)
                Queue queue(kept->work().device());
                GPU::SessionResources staging(kept->work().stagingPool());
                id<MTLBuffer> rows = stagingBuffer((__bridge id<MTLDevice>)queue.device().nativeDevice(), staging, l, r, /*toGPU=*/false);
                id<MTLCommandBuffer> cb = queue.native() ? readTexture((__bridge id<MTLCommandQueue>)queue.native(),
                                                                       (id<MTLTexture>)kept->resource(), image.bounds(), r,
                                                                       l.pixelBytes, rows) : nil;
                if (cb) {
                  why = kept->work().readElsewhere(cb);
                } else {
                  why = queue.native() ? "no staging buffer or blit command buffer" : queue.error();
                }
                if (why.empty()) {
                  GPU::copyRect(l, r, static_cast<char *>(rows.contents),
                                static_cast<size_t>(r.x2 - r.x1) * static_cast<size_t>(l.pixelBytes), r.x1, r.y1, /*toRows=*/false);
                }
                staging.end(GPU::SessionResources::Ending::Keep);
              }
            }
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

    } // Metal
  } // Host
} // OFX
