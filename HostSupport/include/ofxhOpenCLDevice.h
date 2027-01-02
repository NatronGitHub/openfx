#ifndef OFXH_OPENCL_DEVICE_H
#define OFXH_OPENCL_DEVICE_H

// Copyright OpenFX and contributors to the OpenFX project.
// SPDX-License-Identifier: BSD-3-Clause

/** @file ofxhOpenCLDevice.h

  OpenCL devices and command queues for OpenCL renders (ofxGPURender.h, OFX 1.5: "OpenCL
  Acceleration of Rendering"): the devices of the OpenCL platforms, a context on one of them, and
  the in-order command queues that renders borrow from it.

  Part of the optional library openfx::HostSupportOpenCL (CMake option OFX_HOSTSUPPORT_OPENCL);
  ofxhOpenCLRender.h builds on it. No OpenCL header or library is needed to build it: the OpenCL
  ICD loader (libOpenCL.so.1, OpenCL.dll; the OpenCL framework on macOS) is loaded at run time,
  unless the host gives its own loader (Hooks::getProcAddress). No global state: everything hangs
  off the objects the host creates.

  Typical use:

    OFX::Host::OpenCL::Hooks hooks;                                   // logger, loader (optional)
    std::unique_ptr<OFX::Host::OpenCL::Device> device = OFX::Host::OpenCL::createDevice(hooks);
    ...
    OFX::Host::OpenCL::Queue queue(*device);   // one per render, given back at the end of the scope
    ... render (ofxhOpenCLRender.h) ...

  The OpenCL program suite (OfxOpenCLProgramSuiteV1, "an optional suite the host can provide for
  building OpenCL programs for the plug-in", ofxGPURender.h) is Device::compileProgram(): a host
  that provides it returns true from ImageEffect::Host::supportsOpenCLProgramSuite(), and its
  compileOpenCLProgram() calls device->compileProgram(OpenCL::currentQueue(), ...)
  (ofxhOpenCLRender.h).
*/

#include "ofxCore.h"
#include "ofxhGPUImage.h"
#include "ofxhUtilities.h"

#include <atomic>
#include <cstddef>
#include <cstdint>
#include <functional>
#include <map>
#include <memory>
#include <mutex>
#include <string>
#include <vector>

namespace OFX {
  namespace Host {
    namespace GPU { class BufferPool; class HostFill; class HostStaging; } // (internal: src/gpu/ofxhGPUPool.h)

    namespace OpenCL {


      /// Services the host gives the devices; all optional
      struct Hooks {
        /// receives the messages, with their level (OFX::Host::LogLevel, ofxhUtilities.h, as the
        /// OpenGL component's; default: dropped). May be called from the
        /// plug-in's threads (clipGetImage).
        std::function<void(LogLevel level, const std::string &message)> log;
        /// runs call, a call into the OpenCL driver. Drivers may raise floating-point exceptions:
        /// a host that unmasks them masks them here (default: calls it). It runs with no lock of
        /// this library held, on the thread that makes the call, which for the end of a GPUImage is
        /// any thread that drops the last reference: a host that releases a lock here (Python's GIL)
        /// must hold it there. It should not throw: the destructors (of Device, Queue and the
        /// images) catch what it throws, and then leak the OpenCL object.
        std::function<void(const std::function<void()> &call)> driverCall;
        /// the OpenCL API function name (e.g. "clGetPlatformIDs") from the host's own OpenCL
        /// library, nullptr if not found (default: from the ICD loader, libOpenCL.so.1 or
        /// libOpenCL.so; OpenCL.dll, from System32 only, against DLL planting;
        /// /System/Library/Frameworks/OpenCL.framework). A host that bundles its own OpenCL.dll, or
        /// relies on one in PATH, gives it here.
        std::function<void *(const char *name)> getProcAddress;
        /// Device::compileProgram(): the options of clBuildProgram. "The host can add flags (such
        /// as -cl-denorms-are-zero) to the build call" (OfxOpenCLProgramSuiteV1, ofxGPURender.h).
        /// Default: none.
        std::string buildOptions;
        /// Device::compileProgram(): a directory where the program binaries are kept between runs,
        /// as a UTF-8 path (one file per program, NAME.clbin). Default: empty, the binaries are kept
        /// in memory only, for the lifetime of the Device.
        /// It must exist and be private to the user, and so must every directory above it: a binary
        /// may carry native code (CPU devices, e.g. PoCL), so whoever can write there, or can swap a
        /// directory above it, can run code in the host. Use a per-user cache directory
        /// (~/Library/Caches/..., ~/.cache/..., %LOCALAPPDATA%\...), never a path in a shared
        /// directory such as /tmp. On POSIX, a directory that is a symbolic link, isn't owned by the
        /// effective user, or is writable by its group or others, isn't used (a Warning, then the
        /// memory cache only); the files are opened without following symbolic links, a file not
        /// owned by the user is ignored, and new ones are created with mode 0600. These checks
        /// can't see the directories above it (hence the rule). On Windows nothing is checked: the
        /// host chooses a private directory.
        /// The host owns it: nothing here evicts files, and every new source, option set or driver
        /// adds one. A host's "clear caches" deletes the *.clbin files, and the *.clbin.tmp.PID.N
        /// files a write interrupted by a crash leaves (no Device needs them: a miss only costs a
        /// build), and destroys the Devices to drop their memory caches.
        std::string programCacheDirectory;
        /// false: createDevice() refuses the devices that aren't GPUs (DeviceInfo::gpu false: CPU,
        /// accelerator or custom devices, e.g. PoCL's or Intel's CPU runtime): by default it takes
        /// the first GPU device, and without one there is no device; a device asked for that isn't
        /// a GPU is an error. For a GUI host's choice of GPU rendering. Default true: headless
        /// hosts and CI render on CPU devices. listDevices() lists them anyway (gpu false).
        /// Without a device the host doesn't set kOfxImageEffectPropOpenCLRenderSupported and
        /// kOfxImageEffectPropOpenCLSupported to "true": a plug-in with a CPU path renders on the
        /// CPU; one that needs OpenCL (kOfxImageEffectPropCPURenderSupported "false") fails
        /// kOfxActionDescribe with kOfxStatErrMissingHostFeature
        /// ("Effects that cannot run without OpenCL support should examine this in
        /// kOfxActionDescribe action and return a kOfxStatErrMissingHostFeature status flag if it
        /// is not set to "true"", ofxGPURender.h). createDevice() decides once per call and nothing
        /// is cached, so a host creates its device once, at startup. (Metal and CUDA devices are
        /// GPUs: their components have no such option.)
        bool acceptSoftware = true;
        /// The bytes of device memory that the Device keeps in its idle buffers and OpenCL Images
        /// between renders (Device::bufferPoolStats()): a RenderSession takes an idle one of the
        /// size (and, for an Image, the format) it needs, else makes one, and gives them back when
        /// it ends, after its clFinish. Beyond this bound, or beyond 64 idle ones, the oldest idle
        /// ones are released. The idle memory stays held until trimBufferPool() or the Device's
        /// destruction, except that a render whose buffer can't be made releases it and tries once
        /// more. Default 512 MiB; 0 keeps none (each render makes its own, as without a pool). The
        /// idle host buffers of the copies that can't read or write the host image in place
        /// (top-down rows; rows of an OpenCL Image that aren't pixel-aligned), which the next copies
        /// reuse (Device::stagingPoolStats()), have a bound of their own of this size: a device may
        /// keep this many bytes of device memory and as many of host memory.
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

      /// An OpenCL device of a platform
      struct DeviceInfo {
        int platform = -1;  ///< the index of its platform (clGetPlatformIDs)
        int device = -1;    ///< its index in the platform (clGetDeviceIDs, CL_DEVICE_TYPE_ALL)
        std::string platformName, platformVersion;      ///< CL_PLATFORM_NAME, CL_PLATFORM_VERSION
        std::string name, vendor, version, driverVersion; ///< CL_DEVICE_NAME, _VENDOR, _VERSION, CL_DRIVER_VERSION
        bool gpu = false;            ///< CL_DEVICE_TYPE_GPU
        bool imageSupport = false;   ///< CL_DEVICE_IMAGE_SUPPORT: OpenCL Images can be used
        unsigned long long globalMemSize = 0; ///< CL_DEVICE_GLOBAL_MEM_SIZE, bytes
        unsigned long long maxAllocSize = 0;  ///< CL_DEVICE_MAX_MEM_ALLOC_SIZE, bytes
      };

      /// The devices of all the platforms, those that aren't GPUs too (DeviceInfo::gpu false),
      /// whatever hooks.acceptSoftware. Empty if there is no OpenCL (then *error, if not null, says
      /// why).
      std::vector<DeviceInfo> listDevices(const Hooks &hooks, std::string *error = nullptr);

      namespace Detail {
        struct CLFunctions;
        class QueueWork;
        /// what chooseDevice() chose
        struct DeviceChoice {
          std::size_t index;  ///< in the device list; its size if none (then why says why)
          bool refused;       ///< none because the device(s) asked for aren't GPUs (!acceptSoftware)
          std::string why;
        };
        /// the device of devices (listDevices()) that createDevice(hooks, platform, device) takes,
        /// with hooks.acceptSoftware acceptSoftware. Public for the tests only.
        DeviceChoice chooseDevice(const std::vector<DeviceInfo> &devices, int platform, int device,
                                  bool acceptSoftware);
      }

      class Queue;

      /// An OpenCL context on one device, and the command queues it lends to renders (Queue).
      /// It must outlive every Queue and every RenderSession on it, and every image of its renders
      /// (the sessions use its pool of buffers).
      ///
      /// A faulty kernel of a plug-in (e.g. a write far outside its buffer) can break OpenCL for the
      /// whole process: every later command fails, on new queues and contexts too (seen with
      /// NVIDIA's driver). OpenCL has no error code of its own for it, and CL_OUT_OF_RESOURCES can
      /// also be a passing shortage of memory, so after a failed clFinish (Queue::wait()) the
      /// Device frees its pool, writes a few bytes on a new queue and waits for them. If that fails
      /// too, other than by a failed allocation, it is no longer usable() (logged once): its sessions
      /// refuse OpenCL, and a host that passes usable() to chooseRenderMode() renders on the CPU
      /// instead of failing again. A new Device starts as usable(), but NVIDIA's driver stays broken
      /// until the process ends.
      class Device {
      public:
        ~Device();
        Device(const Device &) = delete;
        Device &operator=(const Device &) = delete;

        const DeviceInfo &info() const { return _info; }
        const Hooks &hooks() const { return _hooks; }
        /// the cl_context, the cl_device_id
        void *nativeContext() const { return _context; }
        void *nativeDevice() const { return _device; }
        /// the OpenCL functions HostSupport uses
        const Detail::CLFunctions &cl() const { return *_cl; }
        /// runs call through Hooks::driverCall
        void driverCall(const std::function<void()> &call) const;
        /// sends message to Hooks::log, if any
        void log(LogLevel level, const std::string &message) const;
        /// the command queues created so far (in use or idle)
        int queueCount() const;
        /// OpenCL still worked on this device after the last failed clFinish, if any (see the class
        /// doc); once false, it stays false
        bool usable() const { return _usable; }

        /// OfxOpenCLProgramSuiteV1::compileProgram for a render on queue (a cl_command_queue of
        /// this device, or nullptr if the caller isn't in an OpenCL render): builds
        /// pszProgramSource with Hooks::buildOptions for this device, and stores the new
        /// cl_program, which the plug-in owns (clReleaseProgram), in *(cl_program *)pResult.
        /// The program binaries are cached, in memory and in Hooks::programCacheDirectory, keyed
        /// on the source, the build options and the platform, device and driver names and
        /// versions: "if the source of the program or the OpenCL environment changes, the host
        /// must recompile so some mechanism such as hashing must be used" (ofxGPURender.h). Files
        /// the source #includes aren't in the key: a plug-in that changes them changes its source
        /// too (or doesn't use the suite). A cached binary is built with clCreateProgramWithBinary
        /// (and the source if that fails); a cache file is checked whole (key, size and checksum of
        /// the binary) before its binary reaches the driver. The checksum (FNV-1a) guards against
        /// torn or damaged files, not against someone who can write to the directory: that is why
        /// it must be private (Hooks::programCacheDirectory).
        /// Returns kOfxStatOK; kOfxStatFailed if the build fails (its log goes to Hooks::log), or
        /// if queue is nullptr or of another context (the program is built for "the OpenCL context
        /// [...] found from the command queue using clGetCommandQueueInfo with CL_QUEUE_CONTEXT");
        /// but kOfxStatReplyDefault, with no program, if queue is nullptr and fOptional is non-zero
        /// ("if non-zero, host may skip compiling on this call"). *pResult is NULL unless kOfxStatOK.
        /// (queue nullptr: no OpenCL render on the calling thread, so no context the plug-in could
        /// use the program with; the spec defines no return codes for this suite.)
        OfxStatus compileProgram(void *queue, const char *pszProgramSource, int fOptional, void *pResult);

        /// what compileProgram() did so far (a diagnostic, for tests)
        struct ProgramCacheStats {
          int builds = 0;      ///< built from the source
          int memoryHits = 0;  ///< built from a binary kept in memory
          int fileHits = 0;    ///< built from a binary of Hooks::programCacheDirectory
        };
        ProgramCacheStats programCacheStats() const;

        /// what the pool of idle buffers and Images did so far (Hooks::bufferPoolBytes; a
        /// diagnostic, for tests)
        GPUBufferPoolStats bufferPoolStats() const;
        /// the same for the host buffers that the copies stage the rows through that they can't
        /// read or write in place (top-down rows; rows of an OpenCL Image that aren't pixel-aligned),
        /// reused across copies within Hooks::bufferPoolBytes (a diagnostic, for tests)
        GPUBufferPoolStats stagingPoolStats() const;
        /// releases the idle buffers and Images (e.g. when the host is short of device memory);
        /// those of the renders in progress are kept again when they end. Also frees the zero host
        /// buffer of the outputs that can't be cleared on the device, once no queued copy reads it,
        /// and the idle staging host buffers of the copies. Not the memory that renders which kept
        /// their output (RenderSession::keepOutput()) left to their Queue: it isn't in the pool, nor
        /// counted in Hooks::bufferPoolBytes, before that Queue's next wait (Queue::wait()). Thread-safe.
        void trimBufferPool();

      private:
        friend class Queue;
        friend class RenderSession;  ///< (the pool)
        friend class Detail::QueueWork;
        friend std::unique_ptr<Device> createDevice(const Hooks &, int, int, std::string *);
        Device(const Hooks &hooks, std::shared_ptr<const Detail::CLFunctions> cl, const DeviceInfo &info,
               void *device, void *context);
        void *takeQueue(std::string &error);
        void giveBack(void *queue);
        /// releases a queue that failed
        void discard(void *queue);
        /// after a failed clFinish: the device is no longer usable() if a small write on a new queue
        /// fails too, except for a possible shortage of memory or resources. Without _mutex held.
        void checkUsable();

        Hooks _hooks;
        std::shared_ptr<const Detail::CLFunctions> _cl;
        DeviceInfo _info;
        void *_device;
        void *_context;
        mutable std::mutex _mutex;
        std::vector<void *> _idle;  ///< idle queues
        int _queues = 0;            ///< queues created
        std::atomic<bool> _usable{ true };
        /// compileProgram(): the program binaries by key (the environment, options and source)
        std::map<std::string, std::vector<unsigned char>> _binaries;
        ProgramCacheStats _programStats;
        /// Hooks::programCacheDirectory if it is private to the user, else "" (see there)
        std::string _cacheDirectory;
        /// the idle buffers and Images (Hooks::bufferPoolBytes)
        std::unique_ptr<GPU::BufferPool> _pool;
        /// the fill host buffers of the outputs that OpenCL can't fill (freed by trimBufferPool())
        std::unique_ptr<GPU::HostFill> _fills;
        /// the staging host buffers of the copies of rows that can't be copied in place (a bound
        /// of their own, of Hooks::bufferPoolBytes; the idle ones freed by trimBufferPool())
        std::unique_ptr<GPU::HostStaging> _staging;
      };

      /// A context on the device device of the platform platform (DeviceInfo::platform and
      /// DeviceInfo::device), or by default (-1, -1) on the first GPU device, else the first device
      /// (none if !hooks.acceptSoftware). A device that isn't a GPU is refused unless
      /// hooks.acceptSoftware. nullptr if none: then *error (if not null) says why, and the message
      /// went to hooks.log (LogLevel::Info if there is no OpenCL or no device, Warning if the
      /// devices that aren't GPUs were refused, else Error).
      std::unique_ptr<Device> createDevice(const Hooks &hooks, int platform = -1, int device = -1,
                                           std::string *error = nullptr);

      /// A command queue of device for the lifetime of the scope: an idle one, else a new one. It is
      /// in order and doesn't profile: "Assume an in-order command queue. Do not assume a profiling
      /// command queue" (ofxGPURender.h). On exit, waits for its commands (clFinish) and gives it
      /// back; if that fails, the queue is released instead, so that no render gets a broken one.
      /// OpenCL can't cancel enqueued commands: after an aborted render, which returns from its
      /// action, the destructor still waits for the kernels the plug-in enqueued.
      ///
      /// A host may keep one Queue for a whole frame (the render of a tree of nodes) and give it to
      /// the RenderSession of each node, one after the other or nested (a node's clipGetImage
      /// renders its input): the work of the nodes is then in order. Such a frame's renders can keep
      /// their outputs on the device (RenderSession::keepOutput()), and nothing waits for the queue
      /// between them: wait() does, and tells the errors of all their work. These images may outlive
      /// the Queue: their work is then done. If its last wait failed, they aren't available() any
      /// more. An error that no wait() told the host is logged when the Queue ends.
      ///
      /// A Queue is used by one thread at a time, except wait().
      class Queue {
      public:
        explicit Queue(Device &device);
        ~Queue();
        Queue(const Queue &) = delete;
        Queue &operator=(const Queue &) = delete;

        /// the cl_command_queue, nullptr if it couldn't be created (then error() says why)
        void *native() const { return _queue; }
        const std::string &error() const { return _error; }
        Device &device() const { return _device; }
        /// Waits for the queue's commands (clFinish), and releases what they used: the host images
        /// uploaded, the images of other Queues that they read. Failed if the wait fails (which is
        /// logged, and may make the device unusable()), or if an earlier one did, in a session or in
        /// the getImage() of another Queue's, since an image was kept on this queue
        /// (RenderSession::keepOutput()) and nobody told the host: the first error is in *error (if
        /// not null), and then it is forgotten. The images kept on the queue since the last result
        /// that the host got may all be wrong: render them again. Failed too without a queue
        /// (error()). Refused while a RenderSession is open on the queue. Any thread, also two at
        /// once (one of them gets the error). clFinish says nothing of a kernel of the plug-in that
        /// failed when it ran, unless the driver does.
        ImageEffect::GPUWaitResult wait(std::string *error = nullptr);

      private:
        Device &_device;
        friend class RenderSession;
        std::string _error;  ///< (before _queue: the constructor fills it)
        void *_queue;
        std::shared_ptr<Detail::QueueWork> _work;  ///< (shared with the GPUImages kept on it)
      };

    } // OpenCL
  } // Host
} // OFX

#endif // OFXH_OPENCL_DEVICE_H
