// Copyright OpenFX and contributors to the OpenFX project.
// SPDX-License-Identifier: BSD-3-Clause

// ofxhMetalQueueWork.h: the work on a Queue.

#include "ofxhMetalQueueWork.h"

#include <vector>

#if !__has_feature(objc_arc)
#error "ofxhMetalQueueWork.mm needs ARC (-fobjc-arc)"
#endif

namespace OFX {
  namespace Host {
    namespace Metal {
      namespace Detail {

        TestHooks gTestHooks;

        void commitOwn(id<MTLCommandBuffer> cb)
        {
          if (gTestHooks.committed) {
            gTestHooks.committed(cb.label.UTF8String);
          }
          if (!gTestHooks.fails || !gTestHooks.fails(cb.label.UTF8String)) {
            [cb commit];
          }
        }

        std::string completed(id<MTLCommandBuffer> cb)
        {
          if (gTestHooks.waiting) {
            gTestHooks.waiting((__bridge void *)cb.commandQueue);
          }
          if (gTestHooks.fails && gTestHooks.fails(cb.label.UTF8String)) {
            return std::string(cb.label.UTF8String) + ": a test's failure";
          }
          [cb waitUntilCompleted];
          if (gTestHooks.completed) {
            gTestHooks.completed(cb.label.UTF8String);
          }
          if (cb.status == MTLCommandBufferStatusCompleted) {
            return std::string();
          }
          return std::string(cb.label ? cb.label.UTF8String : "a command buffer") + ": " +
            (cb.error ? cb.error.localizedDescription.UTF8String : "the command buffer failed");
        }

        QueueWork::QueueWork(Device &device, void *queue)
          : _device(device), _queue((__bridge id<MTLCommandQueue>)queue)
          , _used([[NSMutableSet alloc] init]), _committed([[NSMutableArray alloc] init])
        {
        }

        QueueWork::~QueueWork()
        {
          @autoreleasepool {
            _used = nil;
            _committed = nil;
          }
        }

        void QueueWork::end(bool waited)
        {
          const std::vector<Idle> idle = endWork(waited);
          @autoreleasepool {
            std::lock_guard<std::mutex> lock(_mutex);
            _queue = nil;
          }
          if (waited) {
            for (const Idle &i : idle) {
              giveIdle(i.first, i.second);
            }
          }
          // (else leaked: see free())
        }

        void QueueWork::leak() noexcept
        {
          try {
            end(false);
          } catch (...) {
            // (the host's logger threw, after the leak; C.36)
          }
        }

        void QueueWork::use(id<MTLResource> resource)
        {
          @autoreleasepool {
            std::lock_guard<std::mutex> lock(_mutex);
            [_used addObject:resource];
          }
        }

        void QueueWork::commit(id<MTLCommandBuffer> cb)
        {
          @autoreleasepool {
            commitOwn(cb);
            std::lock_guard<std::mutex> lock(_mutex);
            [_committed addObject:cb];
          }
        }

        id<MTLCommandBuffer> QueueWork::dispatch(Device &device, id<MTLCommandQueue> queue, const char *function, NSUInteger width,
                                                   NSUInteger height, std::string &why, void (^encode)(id<MTLComputeCommandEncoder>))
        {
          id<MTLComputePipelineState> p = (__bridge id<MTLComputePipelineState>)device.pipeline(function, why);
          if (!p) {
            return nil;
          }
          id<MTLCommandBuffer> cb = [queue commandBuffer];
          id<MTLComputeCommandEncoder> enc = cb ? [cb computeCommandEncoder] : nil;
          if (!enc) {
            why = "no compute command buffer";
            return nil;
          }
          cb.label = [NSString stringWithFormat:@"OFX HostSupport %s", function];
          [enc setComputePipelineState:p];
          encode(enc);
          const NSUInteger w = p.threadExecutionWidth;
          [enc dispatchThreadgroups:MTLSizeMake((width + w - 1) / w, height, 1) threadsPerThreadgroup:MTLSizeMake(w, 1, 1)];
          [enc endEncoding];
          return cb;
        }

        std::string QueueWork::readElsewhere(id<MTLCommandBuffer> cb)
        {
          std::lock_guard<std::mutex> one(_waitMutex);
          commitOwn(cb);
          return completed(cb);
        }

        void QueueWork::free(const GPU::PoolKey &key, void *resource)
        {
          if (!keepIdle(key, resource) && !unfinished()) {
            giveIdle(key, resource);
          }
        }

        void QueueWork::giveIdle(const GPU::PoolKey &key, void *resource)
        {
          (key.kind == kStagingKind ? _device._stagingPool : _device._pool)->give(key, resource);
        }

        void QueueWork::log(LogLevel level, const std::string &message) const
        {
          _device.log(level, "Metal: " + message);
        }

        /// Commits, on queue, a blit that reads the first bytes of each buffer of used and writes its
        /// padding, and reads texel (0, 0) of each texture and writes that value back to it, then waits
        /// until it completes (see QueueWork): "" or why it failed
        static std::string waitForResources(id<MTLCommandQueue> queue, NSSet<id<MTLResource>> *used)
        {
          // the largest texel (RGBA32Float)
          const NSUInteger kTexelBytes = 16;
          // (a slot for each resource: no blit waits for another one's)
          id<MTLBuffer> scratch = [queue.device newBufferWithLength:kTexelBytes * used.count options:MTLResourceStorageModeShared];
          // (unretained references: the caller keeps the resources, and scratch lives until the wait; else
          // Metal may release scratch last, on its own thread, without an autorelease pool)
          id<MTLCommandBuffer> cb = scratch ? [queue commandBufferWithUnretainedReferences] : nil;
          id<MTLBlitCommandEncoder> blit = cb ? [cb blitCommandEncoder] : nil;
          if (!blit) {
            return "no blit command buffer";
          }
          cb.label = @"OFX HostSupport wait";
          const MTLOrigin origin = MTLOriginMake(0, 0, 0);
          const MTLSize texel = MTLSizeMake(1, 1, 1);
          NSUInteger offset = 0;
          for (id<MTLResource> r in used) {
            if ([r conformsToProtocol:@protocol(MTLTexture)]) {
              id<MTLTexture> t = (id<MTLTexture>)r;
              [blit copyFromTexture:t sourceSlice:0 sourceLevel:0 sourceOrigin:origin sourceSize:texel toBuffer:scratch
                  destinationOffset:offset destinationBytesPerRow:kTexelBytes destinationBytesPerImage:kTexelBytes];
              // (the value just read: the texture is unchanged)
              [blit copyFromBuffer:scratch sourceOffset:offset sourceBytesPerRow:kTexelBytes sourceBytesPerImage:kTexelBytes
                        sourceSize:texel toTexture:t destinationSlice:0 destinationLevel:0 destinationOrigin:origin];
            } else {
              // (macOS: offsets and sizes multiple of 4, as the buffers' lengths are)
              id<MTLBuffer> b = (id<MTLBuffer>)r;
              [blit copyFromBuffer:b sourceOffset:0 toBuffer:scratch destinationOffset:offset size:4];
              [blit fillBuffer:b range:NSMakeRange(b.length - kPadding, kPadding) value:0];
            }
            offset += kTexelBytes;
          }
          [blit endEncoding];
          commitOwn(cb);
          return completed(cb);
        }

        bool QueueWork::waitForDevice(std::string &error)
        {
          std::lock_guard<std::mutex> one(_waitMutex);
          @autoreleasepool {
            id<MTLCommandQueue> queue = nil;
            NSMutableSet<id<MTLResource>> *used = nil;
            NSMutableArray<id<MTLCommandBuffer>> *committed = nil;
            {
              std::lock_guard<std::mutex> lock(_mutex);
              queue = _queue;
              used = _used;
              committed = _committed;
              _used = [[NSMutableSet alloc] init];
              _committed = [[NSMutableArray alloc] init];
            }
            if (!queue) {
              return true;
            }
            if (used.count > 0) {
              const std::string why = waitForResources(queue, used);
              if (!why.empty()) {
                // (the plug-ins' work may still use them)
                std::lock_guard<std::mutex> lock(_mutex);
                [_used unionSet:used];
                [committed addObjectsFromArray:_committed];
                _committed = committed;
                error = why;
                return false;
              }
            }
            for (id<MTLCommandBuffer> cb in committed) {
              const std::string why = completed(cb);
              if (error.empty()) {
                error = why;
              }
            }
            return true;
          }
        }

      } // Detail
    } // Metal
  } // Host
} // OFX
