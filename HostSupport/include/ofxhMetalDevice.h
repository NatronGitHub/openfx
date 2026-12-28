#ifndef OFXH_METAL_DEVICE_H
#define OFXH_METAL_DEVICE_H

// Copyright OpenFX and contributors to the OpenFX project.
// SPDX-License-Identifier: BSD-3-Clause

/** @file ofxhMetalDevice.h

  Metal devices and command queues for Metal renders (ofxGPURender.h, OFX 1.5: "Apple Metal
  Rendering"): the Metal devices of the Mac, one of them, and the command queues that renders
  borrow from it.

  Part of the optional library openfx::HostSupportMetal (CMake option OFX_HOSTSUPPORT_METAL, macOS
  only); ofxhMetalRender.h builds on it. A plain C++ header: the Metal objects are given as void *
  (id<MTLDevice>, id<MTLCommandQueue>), which the library owns; the Objective-C++ is in the
  library. No global state: everything hangs off the objects the host creates.

  Typical use:

    OFX::Host::Metal::Hooks hooks;                                    // logger (optional)
    std::unique_ptr<OFX::Host::Metal::Device> device = OFX::Host::Metal::createDevice(hooks);
    ...
    OFX::Host::Metal::Queue queue(*device);   // one per render, given back at the end of the scope
    ... render (ofxhMetalRender.h) ...
*/

#include "ofxhUtilities.h"

#include <cstdint>
#include <functional>
#include <memory>
#include <string>
#include <vector>

namespace OFX {
  namespace Host {
    namespace GPU { class BufferPool; } // (internal: src/gpu/ofxhGPUPool.h)

    namespace Metal {

      /// Services the host gives the devices; all optional
      struct Hooks {
        /// receives the messages, with their level (OFX::Host::LogLevel, ofxhUtilities.h, as the
        /// OpenGL and OpenCL components'; default: dropped). May be called from the plug-in's
        /// threads (clipGetImage).
        std::function<void(LogLevel level, const std::string &message)> log;
        /// The bytes that the Device keeps in its idle buffers and textures between renders
        /// (Device::bufferPoolStats()): a RenderSession takes an idle one of the length (a texture:
        /// of the size, pixel format and usage) it needs, else makes one, and gives them back when
        /// it ends, after its wait for the work on them. Beyond this bound, or beyond 64 idle ones,
        /// the oldest idle ones are released. The idle memory stays held until trimBufferPool() or
        /// the Device's destruction, except that a render whose buffer or texture can't be made
        /// releases it and tries once more. Default 512 MiB; 0 keeps none (each render makes its
        /// own, as without a pool). The shared staging buffers of the texture renders' copies
        /// (Device::stagingPoolStats()) have a bound of their own of this size: a device may keep
        /// twice this many bytes idle, in system memory on Apple silicon.
        unsigned long long bufferPoolBytes = 512ull << 20;
        /// The bits that the float (32-bit) components of a render's output hold before the plug-in
        /// renders (as a float: std::memcpy()), so that the pixels it leaves unwritten can be told
        /// apart: a test host gives a quiet NaN (e.g. 0x7fc00000), and those pixels read back with
        /// these bits. Quiet NaNs, their payload included, and ordinary values are the ones known to
        /// keep their bits through a device's fill or clear colour: a signalling NaN may come back
        /// quieted, a denormal flushed to 0. Outputs of the other depths (byte, short, half) start
        /// at 0 whatever this is. Default 0: transparent black.
        std::uint32_t floatOutputClearBits = 0;
      };

      /// A Metal device
      struct DeviceInfo {
        int index = -1;              ///< its index in MTLCopyAllDevices()
        std::string name;            ///< MTLDevice.name
        unsigned long long registryID = 0;  ///< MTLDevice.registryID
        bool systemDefault = false;  ///< it is MTLCreateSystemDefaultDevice()
        bool unifiedMemory = false;  ///< MTLDevice.hasUnifiedMemory
        unsigned long long recommendedMaxWorkingSetSize = 0; ///< bytes
        unsigned long long maxBufferLength = 0;              ///< bytes
      };

      /// The Metal devices (MTLCopyAllDevices()). Empty if there is none (then *error, if not
      /// null, says why).
      std::vector<DeviceInfo> listDevices(const Hooks &hooks, std::string *error = nullptr);

      class Queue;

      /// An Objective-C autorelease pool for the lifetime of the scope (objc_autoreleasePoolPush()
      /// and objc_autoreleasePoolPop(), the ARC runtime's), for the host's C++ render threads: the
      /// plug-in's Metal calls (e.g. [queue commandBuffer]) autorelease objects on the calling
      /// thread, which a thread without a pool keeps until it ends. Create one around each Metal
      /// render action (with its RenderSession), on the thread that sends it; pools nest, and each
      /// is destroyed on its thread, innermost first.
      class AutoreleasePool {
      public:
        AutoreleasePool();
        ~AutoreleasePool();
        AutoreleasePool(const AutoreleasePool &) = delete;
        AutoreleasePool &operator=(const AutoreleasePool &) = delete;
      private:
        void *_pool;
      };

      /// A Metal device, and the command queues it lends to renders (Queue). It must outlive every
      /// Queue and every RenderSession on it, and every image of its renders (the sessions use its
      /// pool of buffers and textures).
      class Device {
      public:
        ~Device();
        Device(const Device &) = delete;
        Device &operator=(const Device &) = delete;

        const DeviceInfo &info() const { return _info; }
        const Hooks &hooks() const { return _hooks; }
        /// the id<MTLDevice> (owned by the Device)
        void *nativeDevice() const;
        /// sends message to Hooks::log, if any
        void log(LogLevel level, const std::string &message) const;
        /// the command queues created so far (in use or idle)
        int queueCount() const;
        /// what the pool of idle buffers and textures did so far (Hooks::bufferPoolBytes; a
        /// diagnostic, for tests)
        GPUBufferPoolStats bufferPoolStats() const;
        /// the same for the shared staging buffers through which the texture renders copy their
        /// pixels to and from the textures (one per copy, reused across renders, within a bound of
        /// their own, of Hooks::bufferPoolBytes)
        GPUBufferPoolStats stagingPoolStats() const;
        /// releases the idle buffers, textures and staging buffers (e.g. when the host is short of
        /// memory); those of the renders in progress are kept again when they end. Thread-safe.
        void trimBufferPool();

      private:
        struct Impl;  ///< (the Objective-C++ state, ofxhMetalDevice.mm)
        friend class Queue;
        friend class RenderSession;  ///< (the pool)
        friend struct DeviceFactory;
        Device(const Hooks &hooks, const DeviceInfo &info, std::unique_ptr<Impl> impl);
        /// an idle queue, else a new one; the caller owns it (+1), nullptr if none could be made
        void *takeQueue(std::string &error);
        /// takes back queue, from takeQueue(), as idle
        void giveBack(void *queue);

        Hooks _hooks;
        DeviceInfo _info;
        std::unique_ptr<Impl> _impl;
        /// the idle buffers and textures (Hooks::bufferPoolBytes), each a retained id<MTLResource>
        std::unique_ptr<GPU::BufferPool> _pool;
        /// the idle staging buffers of the textures' copies, likewise
        std::unique_ptr<GPU::BufferPool> _stagingPool;
      };

      /// The device of DeviceInfo::index index, or by default (-1) the system default device
      /// (MTLCreateSystemDefaultDevice()), else the first device. nullptr if none: then *error (if
      /// not null) says why, and the message went to hooks.log (LogLevel::Info if there is no Metal
      /// device, else Error).
      std::unique_ptr<Device> createDevice(const Hooks &hooks, int index = -1, std::string *error = nullptr);

      /// The device of DeviceInfo::registryID registryID, looked up in MTLCopyAllDevices() (the
      /// identity to save in a host's preferences: the index changes when a removable GPU comes or
      /// goes). nullptr if none, as createDevice().
      std::unique_ptr<Device> createDeviceWithRegistryID(const Hooks &hooks, unsigned long long registryID,
                                                         std::string *error = nullptr);

      /// A command queue of device for the lifetime of the scope: an idle one, else a new one (there
      /// is no maximum, so taking one never waits), given back on exit. It doesn't wait for the
      /// commands committed to it: the RenderSession waits for the plug-in's work on its buffers
      /// (ofxhMetalRender.h). Use it on one render at a time.
      ///
      /// A command buffer of the plug-in that fails (MTLCommandBufferStatusError) goes undetected:
      /// the host only sees its own command buffers' status, and Metal has no queue-wide error (as
      /// OpenCL's clFinish has). The render then reads back what the output buffer holds, and there
      /// is no CPU retry, unless the plug-in returns kOfxStatGPURenderFailed itself.
      class Queue {
      public:
        explicit Queue(Device &device);
        ~Queue();
        Queue(const Queue &) = delete;
        Queue &operator=(const Queue &) = delete;

        /// the id<MTLCommandQueue>, nullptr if it couldn't be created (then error() says why)
        void *native() const { return _queue; }
        const std::string &error() const { return _error; }
        Device &device() const { return _device; }

      private:
        Device &_device;
        std::string _error;  ///< (before _queue: the constructor fills it)
        void *_queue;        ///< (+1, from Device::takeQueue())
      };

    } // Metal
  } // Host
} // OFX

#endif // OFXH_METAL_DEVICE_H
