#ifndef OFXH_METAL_QUEUE_WORK_H
#define OFXH_METAL_QUEUE_WORK_H

// Copyright OpenFX and contributors to the OpenFX project.
// SPDX-License-Identifier: BSD-3-Clause

// Internal to openfx::HostSupportMetal, not installed: the work on a Queue
// (../gpu/ofxhGPUQueueWork.h), with the buffers and textures that it uses. Objective-C++ with ARC.

#import <Metal/Metal.h>

#include "ofxhMetalDevice.h"
#include "../gpu/ofxhGPUQueueWork.h"

#include <mutex>
#include <string>

namespace OFX {
  namespace Host {
    namespace Metal {
      namespace Detail {

        /// the GPU::PoolKey kinds of the Device's pools: textures (1; buffers 0), and the shared
        /// staging buffers of the textures' copies (their own pool), whose bytes are their length
        constexpr int kTextureKind = 1, kStagingKind = 2;

        /// the bytes after the pixels of each image's buffer, which a wait writes
        constexpr NSUInteger kPadding = 4;

        /// For metalRenderChecks: what HostSupport does with Metal, and failures that Metal can't be
        /// made to have; any may be null, as they all are in a host. Called on any thread
        struct TestHooks {
          bool (*noMemory)(bool staging) = nullptr;         ///< this allocation fails
          bool (*fails)(const char *label) = nullptr;       ///< this command buffer isn't run, and failed
          void (*committed)(const char *label) = nullptr;   ///< a command buffer was committed
          void (*waiting)(void *queue) = nullptr;           ///< a wait for one of queue starts
          void (*completed)(const char *label) = nullptr;   ///< and ended
        };
        extern TestHooks gTestHooks;

        /// commits cb, one of HostSupport's own
        void commitOwn(id<MTLCommandBuffer> cb);
        /// "" or why cb, of commitOwn(), failed, once it completed (this waits for it)
        std::string completed(id<MTLCommandBuffer> cb);
        /// what make returns, a new buffer or texture; nil if there is no memory for it
        template <typename Make> auto allocate(const Make &make, bool staging = false) -> decltype(make())
        {
          return gTestHooks.noMemory && gTestHooks.noMemory(staging) ? nil : make();
        }

        /// The work of a Queue: the command buffers of HostSupport, and the plug-ins', which it doesn't
        /// know. Its idle resources are buffers and textures of the Device's pools, where they go
        /// back after a wait: until then only GPU commands on the queue may write them.
        ///
        /// Metal can't wait for a queue, and the completion of a command buffer isn't documented to
        /// imply that of the earlier ones: commit() only says "The GPU starts the command buffer after
        /// it starts any command buffers that are ahead of it in the same command queue". What Apple
        /// documents is hazard tracking: "Metal automatically delays write operations until previous
        /// read operations finish, and prevents subsequent commands from running until write
        /// operations complete", for the resources made with it (the default), "when you submit
        /// commands that use those resources to an MTLCommandQueue" (MTLHazardTrackingMode). So a wait
        /// commits a blit that reads and writes each buffer and texture used since the last one, and
        /// waits for that: it runs after the plug-ins' work on them. The order of the nodes of a chain
        /// relies on the same tracking. Both need the plug-in's work on this queue ("The plug-in SHOULD
        /// ensure that its render action enqueues any asynchronous Metal operations onto the supplied
        /// queue", kOfxImageEffectPropMetalCommandQueue). Apple doesn't state explicitly that it holds
        /// from one command buffer to the next: metalRenderChecks checks it, with slow kernels.
        class QueueWork : public GPU::QueueWork {
        public:
          QueueWork(Device &device, void *queue);
          ~QueueWork() override;  ///< (any thread: what a last wait that failed left)

          Device &device() const { return _device; }
          GPU::BufferPool &stagingPool() const { return *_device._stagingPool; }

          /// ~Queue, after its last wait, which succeeded if waited
          void end(bool waited);
          /// the same when the wait threw: nothing is released
          void leak() noexcept;

          /// The work enqueued from now on may use resource: kept, and waited for, by the next wait
          void use(id<MTLResource> resource);
          /// commits cb, one of HostSupport's own, without waiting: the next wait checks that it worked
          void commit(id<MTLCommandBuffer> cb);
          /// Commits cb, which is on another queue and reads a resource of this one, whose work is done,
          /// and waits for it: "" or why it failed. No wait of this queue writes the resource meanwhile:
          /// nothing orders the commands of two queues
          std::string readElsewhere(id<MTLCommandBuffer> cb);
          /// A command buffer on queue, to commit, with a dispatch of a kernel of device
          /// (Device::pipeline()) over width x height items, whose arguments encode sets; nil if it
          /// can't be made, with the reason in why. It keeps the resources it uses alive
          static id<MTLCommandBuffer> dispatch(Device &device, id<MTLCommandQueue> queue, const char *function,
                                               NSUInteger width, NSUInteger height, std::string &why,
                                               void (^encode)(id<MTLComputeCommandEncoder>));

          /// Gives back a buffer or a texture that earlier work on the queue may use, on any thread:
          /// idle for the next session on the queue, or, after its end, to the Device's pool, or
          /// leaked if the last wait failed (a command buffer with unretained references doesn't keep
          /// it alive)
          void free(const GPU::PoolKey &key, void *resource);

        private:
          bool waitForDevice(std::string &error) override;
          void giveIdle(const GPU::PoolKey &key, void *resource) override;
          void log(LogLevel level, const std::string &message) const override;

          Device &_device;
          /// held for a whole wait: one that finds nothing left to wait for, because another one took
          /// it, returns after that one
          std::mutex _waitMutex;
          std::mutex _mutex;  ///< of the members below
          id<MTLCommandQueue> _queue;  ///< nil once it ended
          NSMutableSet<id<MTLResource>> *_used;
          NSMutableArray<id<MTLCommandBuffer>> *_committed;
        };

      } // Detail
    } // Metal
  } // Host
} // OFX

#endif // OFXH_METAL_QUEUE_WORK_H
