#ifndef OFXH_OPENGL_CONTEXT_H
#define OFXH_OPENGL_CONTEXT_H

// Copyright OpenFX and contributors to the OpenFX project.
// SPDX-License-Identifier: BSD-3-Clause

/** @file ofxhOpenGLContext.h

  Offscreen OpenGL contexts for the OpenGL render suite (OfxImageEffectOpenGLRenderSuiteV1,
  ofxGPURender.h): backends chosen at run time, the renderers they offer, a context pool and a
  scope that makes a context current on the calling thread.

  Part of the optional library openfx::HostSupportOpenGL (CMake option OFX_HOSTSUPPORT_OPENGL);
  ofxhOpenGLTexture.h and ofxhOpenGLRender.h build on it. No OpenGL, EGL, GLX or CGL header is
  needed: EGL, GLX (libGL) and libX11 are loaded at run time, CGL is a system framework, WGL is
  opengl32.dll (linked).
  The state hangs off the objects the host creates, except: the context each thread holds and
  reserves (thread_local, see CurrentContext); with GLX, libX11's functions (loaded once, never
  unloaded), the mutex of the library's Xlib calls that touch Xlib's global state, and the X error
  handler it sets while it creates or destroys a context (see GLX below); with WGL, the window
  class of the hidden windows (registered once) and each thread's hidden windows.

  Backends (Backend):
  - EGLSurfaceless: EGL_MESA_platform_surfaceless (Mesa, Linux without a window system; the
    GPU of the default render node, or llvmpipe);
  - EGLDevice: EGL_EXT_platform_device (one renderer per EGL device, e.g. NVIDIA without X11).
    Its default renderer (-1) tries the hardware devices (without EGL_MESA_device_software) in
    turn, then the software ones, up to the first that gives a context (OpenCL::createDevice()
    likewise prefers a GPU); a software DRM device that older Mesa doesn't flag (kms_swrast) is
    tried with the hardware ones, and refused by acceptSoftware once made. An explicit id is that
    device only;
  - CGL: macOS;
  - WGL: Windows (the driver's renderer, or a GPU chosen with WGL_NV_gpu_affinity or, in 64-bit
    builds, WGL_AMD_gpu_association). A context is made current on a hidden window of the
    calling thread (one per thread and pixel format, destroyed when the thread ends), so it
    may be used on any thread, whichever thread created it; on a GPU, on its affinity DC, or as
    an associated context.
  - GLX: X11 (GLX 1.3, libGL with or without GLVND), on an X connection of the context's own
    ($DISPLAY) and a 1x1 pbuffer: for X11 without GLVND or without an EGL driver. libX11 is
    loaded at run time; the library serializes its own Xlib calls that touch Xlib's global state
    (opening and closing connections, and the X error handler it sets while it creates or
    destroys a context, so that an X error makes that attempt fail instead of exiting). A host
    that uses Xlib from several threads with libX11 older than 1.8 (e.g. EL9's 1.7) calls
    XInitThreads() first, before any other Xlib call; libX11 1.8 does it by default.
  defaultBackends(): CGL; WGL; on Linux and BSD, EGLDevice, EGLSurfaceless, then GLX (the devices
  first: a GPU of their own, which surfaceless EGL may not have, e.g. NVIDIA's; GLX last). None of
  them needs a window system: the contexts render to textures and share nothing with the host's
  windows, so under Wayland (no $DISPLAY) the context comes from an EGL device or surfaceless EGL
  (no EGL_KHR_platform_wayland, no wl_display), and GLX, which needs an X server (e.g. Xwayland),
  fails. A new backend
  implements the Context interface (make current, done current, getProcAddress, its native
  context), a renderer listing, and a case in the backend dispatch (Detail::createBackendContext()
  and Detail::rendererIds(): a switch on Backend on Linux and BSD, one backend each on macOS and
  Windows).

  The contexts have the compatibility (macOS: legacy) profile, as OFX OpenGL plug-ins may use
  the fixed-function pipeline, and no default framebuffer (WGL: a 1x1 one, unused): rendering
  goes to textures (ofxhOpenGLTexture.h).

  Typical use, one context per render tree:

    OFX::Host::OpenGL::Hooks hooks;          // logger, loader, FP-exception masking (optional)
    OFX::Host::OpenGL::ContextPool pool([hooks] { return OFX::Host::OpenGL::createContext(hooks); }, 2);
    ...
    OFX::Host::OpenGL::ContextPool::Lease lease(pool, renderTreeKey);   // may wait
    if (lease.context()) {
      OFX::Host::OpenGL::CurrentContext current(*lease.context());     // current on this thread
      if (current.ok()) { ... render (ofxhOpenGLRender.h) ... }
    }
*/

#include "ofxCore.h"
#include "ofxhUtilities.h"

#include <condition_variable>
#include <cstdint>
#include <functional>
#include <list>
#include <memory>
#include <mutex>
#include <string>
#include <thread>
#include <vector>

namespace OFX {
  namespace Host {
    namespace ImageEffect {
      class GPUImage;
    }
    namespace OpenGL {

/// The calling convention of the OpenGL functions (APIENTRY)
#ifdef _WIN32
#define OFXH_GLAPIENTRY __stdcall
#else
#define OFXH_GLAPIENTRY
#endif

      /// an OpenGL (or EGL/CGL) function, as returned by a loader
      typedef void (OFXH_GLAPIENTRY *ProcAddress)();

      /// Offscreen context backends (see the file documentation)
      enum class Backend { EGLSurfaceless, EGLDevice, CGL, WGL, GLX };

      /// "egl-surfaceless", "egl-device", "cgl", "wgl", "glx"
      const char *backendName(Backend backend);
      /// the backend called name (backendName()); false if none
      bool backendFromName(const std::string &name, Backend &backend);
      /// the backends of this build and platform, in the default preference order
      /// (Linux and BSD: EGLDevice, EGLSurfaceless, GLX; macOS: CGL; Windows: WGL)
      std::vector<Backend> defaultBackends();


      /// Services the host gives the contexts; all optional
      struct Hooks {
        /// receives the messages, with their level (OFX::Host::LogLevel, ofxhUtilities.h; default: dropped)
        std::function<void(LogLevel level, const std::string &message)> log;
        /// runs call, a call into the context API or the OpenGL driver. Drivers may raise
        /// floating-point exceptions: a host that unmasks them masks them here (default: calls it).
        /// It runs with no lock of this library held, but may run while the thread holds a
        /// context: it must not make another context current.
        std::function<void(const std::function<void()> &call)> driverCall;
        /// the OpenGL function loader, e.g. the host's own (default: the backend's,
        /// eglGetProcAddress then libOpenGL/libGL; the OpenGL framework; wglGetProcAddress, for
        /// the current context, then opengl32.dll). nullptr if not found. The library calls it
        /// inside driverCall, when a context starts: a loader that takes a lock that the host's
        /// driverCall also holds deadlocks unless the lock is recursive.
        std::function<ProcAddress(const char *name)> getProcAddress;
        /// false: createContext() refuses the software renderers (RendererInfo::software, e.g.
        /// Mesa's llvmpipe and softpipe, the Apple Software Renderer), and goes on with the next
        /// backend; with none left there is no context. For a GUI host's choice of GPU
        /// rendering. Default true: headless hosts and CI render with software OpenGL.
        /// listRenderers() lists them anyway, flagged software.
        /// Without a context the host doesn't set kOfxImageEffectPropOpenGLRenderSupported to
        /// "true": a plug-in with a CPU path renders on the CPU; one that needs OpenGL fails
        /// kOfxActionDescribe with kOfxStatErrMissingHostFeature ("Effects that cannot run without
        /// OpenGL support should examine this in kOfxActionDescribe action and return a
        /// kOfxStatErrMissingHostFeature status flag if it is not set to "true"", ofxGPURender.h).
        /// An EGL device flagged software is refused before its context is made; the others once
        /// made. Nothing is cached: without a hardware renderer, each createContext() (each
        /// ContextPool::acquire() that creates one) makes and refuses the software contexts again,
        /// with a warning each time. A host decides once, at startup (e.g. createContext() or
        /// listRenderers()), whether it has OpenGL, and doesn't retry per render.
        bool acceptSoftware = true;
        /// The bits that the float (32-bit) components of a render's float output hold before the
        /// plug-in renders (RenderSession::setOutput()'s texture; as a float: std::memcpy()), so
        /// that the pixels it leaves unwritten can be told apart: a test host gives a quiet NaN
        /// (e.g. 0x7fc00000), and those pixels read back with these bits. Quiet NaNs, their payload
        /// included, and ordinary values are the ones known to keep their bits through glClearColor:
        /// a signalling NaN may come back quieted, a denormal flushed to 0. Outputs of the other
        /// depths (byte, short, half) start at 0 whatever this is, and so does a float output whose
        /// texture isn't float (a plug-in's kOfxOpenGLPropPixelDepth without float). Default 0:
        /// transparent black.
        std::uint32_t floatOutputClearBits = 0;
        /// The bytes of idle textures that each context keeps for later renders: a Texture
        /// (ofxhOpenGLTexture.h; a RenderSession's input and output textures) gives its texture
        /// back when it is destroyed, and the next one of the same size and depth on the context
        /// takes it instead of allocating one, after its sampling state is put back as a new
        /// texture's (see Texture). The bound is per context: a pool of N contexts may keep N
        /// times it. The oldest are deleted beyond the bound, the others by
        /// Context::trimTexturePool() and ContextPool::trimTexturePools() (flushResources()), and
        /// with the context (ContextPool::releaseIdle()). 0 keeps none.
        unsigned long long bufferPoolBytes = 512ull << 20;
      };

      /// A renderer (a GPU or a software rasterizer) a backend can create contexts on
      struct RendererInfo {
        Backend backend = Backend::EGLSurfaceless;
        /// which renderer of the backend, for createContext(): the EGL device index, the CGL
        /// renderer ID, the WGL GPU (NVIDIA's GPU index, AMD's GPU ID; then listRenderers()
        /// lists the GPUs only); -1: the default (the only one of EGLSurfaceless, GLX, and WGL
        /// without a GPU choice; EGLDevice's first device that works, hardware ones first), which
        /// createContext() accepts on every backend. Stable while the system's GPUs and drivers
        /// don't change. A context's Context::info().id is the renderer it is on, an id of
        /// listRenderers(), also when the default (-1) was asked for: on EGLDevice, the device the
        /// default chose; on CGL, the listed renderer of kCGLCPCurrentRendererID (-1 if none
        /// matches); on EGLSurfaceless and GLX, -1 (their only one). WGL's default stays -1:
        /// which GPU the driver's default context runs on can't be told (WGL_NV_gpu_affinity
        /// queries affinity DCs only; WGL_AMD_gpu_association's wglGetContextGPUIDAMD isn't used,
        /// unverified for a context of wglCreateContext), so with a GPU choice it isn't one of the
        /// listed GPUs; without one, -1 is the listed renderer.
        int id = -1;
        std::string vendor, renderer, version;  ///< GL_VENDOR, GL_RENDERER, GL_VERSION
        /// no hardware acceleration: CGL's kCGLPFAAccelerated, WGL's generic pixel format, an EGL
        /// device's EGL_MESA_device_software, GLX's GLX_RENDERER_ACCELERATED_MESA
        /// (GLX_MESA_query_renderer), and on every backend the renderer's name (llvmpipe,
        /// softpipe, Apple Software Renderer, Microsoft Basic Render Driver)
        bool software = false;
        int maxTextureSize = 0;                 ///< GL_MAX_TEXTURE_SIZE
        /// GL_SHADING_LANGUAGE_VERSION (OpenGL 2.0), "" if none
        std::string shadingLanguageVersion;
        /// the renderer's dedicated video memory, 0 if the driver doesn't say:
        /// GL_GPU_MEMORY_INFO_DEDICATED_VIDMEM_NVX (GL_NVX_gpu_memory_info, best effort: kept only if
        /// positive, not asked of a software rasterizer, see Context::initialize()), CGL's
        /// kCGLRPVideoMemoryMegabytes, GLX_RENDERER_VIDEO_MEMORY_MESA (GLX_MESA_query_renderer:
        /// Mesa's drivers, e.g. Intel and AMD on Linux), WGL_GPU_RAM_AMD (WGL_AMD_gpu_association).
        /// A software renderer on GLX (llvmpipe) still has Mesa's GLX_RENDERER_VIDEO_MEMORY_MESA
        /// value, which is system memory, while on EGL, which has no such query, it has 0
        std::int64_t videoMemoryBytes = 0;
      };

      class RenderSession;
      class Texture;

      namespace Detail {
        struct ContextImages;
        struct GLFunctions;
        struct TexturePool;
        /// the order in which a default renderer tries the renderers whose software flags are
        /// software: the hardware ones, then the software ones, each in list order (EGLDevice's
        /// default device). Public for the tests only.
        std::vector<int> defaultRendererOrder(const std::vector<bool> &software);
        /// whether EGLDevice skips an EGL device, from its extension string (may be null) and the
        /// value of LIBGL_ALWAYS_SOFTWARE (null when unset): a hardware DRM device
        /// (EGL_EXT_device_drm) of another EGL library than NVIDIA's (no EGL_NV_device_cuda),
        /// while LIBGL_ALWAYS_SOFTWARE is true as Mesa reads it ("1", or y, yes, t, true in any
        /// case): Mesa's eglInitialize crashes on such a device before Mesa 26.0.2. Public for the
        /// tests only.
        bool eglDeviceSkipped(const char *extensions, const char *alwaysSoftware);
      }

      /// An offscreen OpenGL context. Use it through CurrentContext, on one thread at a time;
      /// destroy it when it isn't current. On EGL, destroying it also releases the calling thread's
      /// EGL state (eglReleaseThread) unless an EGL context is current there: the thread's error and
      /// bound rendering API are reset, and EGL's per-thread state is freed until the thread's next
      /// EGL call. A non-EGL (GLX) context current on the thread is left alone. The other threads
      /// that used it keep their EGL state until they end.
      class Context {
      public:
        virtual ~Context();
        Context(const Context &) = delete;
        Context &operator=(const Context &) = delete;

        /// the renderer, backend and GL strings of this context
        const RendererInfo &info() const { return _info; }
        /// an OpenGL function (Hooks::getProcAddress, else the backend's); nullptr if not found.
        /// WGL: call it with this context current (wglGetProcAddress); with none current, only the
        /// OpenGL 1.1 functions are found (opengl32.dll).
        ProcAddress getProcAddress(const char *name) const;
        /// the host's hooks (Hooks::driverCall wraps the driver calls of ofxhOpenGLTexture.h)
        const Hooks &hooks() const { return _hooks; }
        /// runs call through Hooks::driverCall
        void driverCall(const std::function<void()> &call) const;
        /// the OpenGL functions HostSupport uses (loaded when the context is created)
        const Detail::GLFunctions &gl() const { return *_gl; }
        /// the context is current on the calling thread (held by a CurrentContext of this thread)
        bool isCurrent() const;
        /// the backend's context: an EGLContext, a CGLContextObj, an HGLRC
        virtual void *nativeContext() const = 0;
        /// the instances attached to it (kOfxActionOpenGLContextAttached without Detached yet,
        /// see Attachment in ofxhOpenGLRender.h)
        int attachments() const;
        /// its images that stay on the GPU between two renders (ofxhGPUImage.h) and still have
        /// their texture. ContextPool::releaseIdle() keeps a context that has some. Thread-safe
        int liveImages() const;
        /// the bytes of the textures of the images destroyed while the context wasn't current,
        /// which are deleted when it is next current (ContextPool::trimUnclaimedTexturePools()
        /// does it) or destroyed: for a host's budget of GPU memory. Thread-safe
        std::size_t pendingDeletionBytes() const;
        /// what its pool of idle textures did so far (Hooks::bufferPoolBytes; a diagnostic, for
        /// tests); read it on the thread that holds the context, or while none does
        GPUBufferPoolStats texturePoolStats() const;
        /// Deletes its idle textures now if the context is current on the calling thread, and
        /// returns true if there were any. Otherwise it touches no context (OpenGL deletes a name
        /// in the context current on the calling thread, which may be another one) and returns
        /// false: the textures are deleted the next time a thread makes the context current, or
        /// makes or destroys a Texture on it. Thread-safe. The textures of the GPUImages destroyed
        /// while the context wasn't current go with them, asked or not.
        bool trimTexturePool();

      protected:
        explicit Context(const Hooks &hooks);
        /// backend: make the context current on (respectively release it from) this thread
        virtual bool makeCurrentImpl() = 0;
        virtual void doneCurrentImpl() = 0;
        /// backend: its own loader
        virtual ProcAddress backendProcAddress(const char *name) const = 0;
        /// backend: the context current on the calling thread, whoever made it current (the
        /// host, or none), as a function that makes it current again (with none, releases this
        /// context from the thread). createContext() and
        /// ContextPool::trimUnclaimedTexturePools() call both through Hooks::driverCall.
        virtual std::function<void()> saveCurrentImpl() = 0;
        /// backend: called once current, fills _info's GL strings and loads the functions
        bool initialize(Backend backend, int rendererId, bool software, std::string *error);
        /// backend: info() as it fills it, after initialize(), with what the backend knows and
        /// OpenGL doesn't say (e.g. CGL's video memory); info() itself is const
        RendererInfo &backendInfo() { return _info; }

      private:
        friend class CurrentContext;
        friend class ContextPool;
        friend class Attachment;
        friend class RenderSession;
        friend class Texture;
        /// claimed (held, or reserved by a suspended render) by a thread other than the caller
        bool claimedByAnotherThread() const;
        /// no thread holds or reserves it (current nowhere): trimUnclaimedTexturePools() may
        /// make it current, whether instances are attached to it or not
        bool unclaimed() const;
        /// unclaimed(), and no instance is attached to it, nor has it live images: it can be
        /// destroyed
        bool unused() const;
        /// Attachment: an instance was attached (+1) or detached (-1)
        void attachmentChanged(int delta);
        /// with the context current: deletes the idle textures if trimTexturePool() asked for it
        /// while the context wasn't current
        void trimIfAsked() const noexcept;
        /// with the context current: deletes the idle textures; true if there were any
        bool trimNow() const noexcept;
        /// with the context current: deletes the textures of the GPUImages destroyed while it
        /// wasn't; true if there were any
        bool deleteImages() const noexcept;
        Hooks _hooks;
        RendererInfo _info;
        std::unique_ptr<Detail::GLFunctions> _gl;
        std::unique_ptr<Detail::TexturePool> _texturePool;   ///< (Hooks::bufferPoolBytes)
        std::shared_ptr<Detail::ContextImages> _images;      ///< its GPUImages, which may outlive it
        mutable std::mutex _mutex;
        std::condition_variable _released;
        /// the CurrentContext scopes of the thread that holds it (0: free). The holder keeps it
        /// at 1 or more while it makes the context current or releases it, so that no other
        /// thread makes it current in between.
        int _depth = 0;
        /// suspended renders of the holding thread (CurrentContext::suspend()): while > 0, the
        /// context is reserved to that thread but current nowhere
        int _suspended = 0;
        std::thread::id _owner;   ///< the thread that claimed it last
        int _attachments = 0;     ///< attachments()
      };

      /// the context the calling thread holds (through a CurrentContext), nullptr if none
      Context *heldContext();
      /// the innermost context a render of the calling thread reserves while suspended
      /// (CurrentContext::suspend()), nullptr if none. For a render nested in getImage() on this
      /// thread: it opens its CurrentContext on reservedContext() instead of asking the pool.
      Context *reservedContext();

      /// the context of an OpenGL image that stays on the GPU between two renders; nullptr if
      /// it isn't available(), or of another API
      Context *contextOf(const ImageEffect::GPUImage &image);

      /// A new context: the first backend of backends that succeeds, on its renderer rendererId
      /// (RendererInfo::id of that backend; -1: its default). A software renderer is refused, as
      /// a failed backend, unless hooks.acceptSoftware. nullptr if none: then *error (if
      /// not null) says why, and the messages went to hooks.log. The context that was current on
      /// the calling thread (the host's, or one held by a CurrentContext) is current again after.
      std::unique_ptr<Context> createContext(const Hooks &hooks,
                                             const std::vector<Backend> &backends = defaultBackends(),
                                             int rendererId = -1,
                                             std::string *error = nullptr);

      /// The renderers of the given backends (a context is created on each to read its strings),
      /// the software ones too (RendererInfo::software), whatever hooks.acceptSoftware
      std::vector<RendererInfo> listRenderers(const Hooks &hooks,
                                              const std::vector<Backend> &backends = defaultBackends());

      /// Makes a context current on the calling thread for the lifetime of the scope, waiting
      /// while another thread holds or reserves it; on exit, releases it from the thread. Scopes
      /// on the same context nest on a thread. A thread holds at most one context: a scope on
      /// another context while the thread holds one fails (ok() false, the held one stays
      /// current). While a render of the thread is suspended (suspend()), a scope on its context
      /// makes it current for a render nested on the thread, and a scope on another context
      /// doesn't wait: it fails if another thread holds that context.
      /// A thread that holds or reserves a context never waits for another one; the rule that the
      /// other waits follow (the host's, and an Attachment's for an instance) is
      /// ContextPool::acquire()'s lock order (the lock order idea of CP.21, for contexts). A thread
      /// must not end while it holds or reserves a context: its scopes end before the thread (on
      /// WGL, the context would be left current on the hidden window of an ended thread).
      class CurrentContext {
      public:
        explicit CurrentContext(Context &context);
        ~CurrentContext();
        CurrentContext(const CurrentContext &) = delete;
        CurrentContext &operator=(const CurrentContext &) = delete;

        /// the context is current on this thread through this scope (false if the thread holds
        /// another context, if the backend failed to make it current, while it is released, and
        /// for the enclosing scopes while a nested one is released)
        bool ok() const { return _ok && _context.isCurrent(); }
        Context &context() const { return _context; }
        /// Between render actions (Attachment switching contexts): frees the context to other
        /// threads. Suspends the thread's hold on the context, with the enclosing scopes on it: the
        /// context is no longer current on this thread, and another thread (or a new scope of this
        /// thread) may make it current. Call it on the innermost scope of the thread only.
        /// reacquire() makes it current again for all of them (waiting while another thread holds
        /// it); the destructor does it too if an enclosing scope needs it. If it fails, the hold is
        /// lost: no scope of the thread is ok(), and their destructors leave the context alone.
        /// (not while a render of the thread is suspended: then it does nothing)
        void release();
        bool reacquire();

        /// Inside a render action (around a fetch): keeps the context reserved. Suspends a render
        /// on this scope (the innermost one of the thread) while it waits for
        /// something else (RenderSession::loadTexture() around ClipInstance::getImage()): the
        /// context is current nowhere, so the thread holds none while it waits, but it stays
        /// reserved to this render: no other thread may make it current until resume() and the
        /// end of the render. A render nested on this thread may use it (a new scope on it).
        void suspend();
        /// Makes the context current again after suspend(). false: the hold is lost (the
        /// backend failed), as after a failed reacquire()
        bool resume();

      private:
        friend class Attachment;
        friend class ContextPool;
        /// Attachment's scope on the context an instance leaves (Detached): as the public
        /// constructor, but if !waitIfReserved, it doesn't wait for a context that a suspended
        /// render of another thread reserves (ok() false at once, or as soon as it is reserved):
        /// that render may be waiting for the caller (a fetch's tile renders)
        CurrentContext(Context &context, bool waitIfReserved);
        /// ContextPool::trimUnclaimedTexturePools()'s scope: as the public constructor, but
        /// never waits (ok() false if another thread holds or reserves the context)
        struct NoWait {};
        CurrentContext(Context &context, NoWait);
        bool claim(int depth, bool wait, bool waitIfReserved = true);
        bool reservedHere() const;
        bool makeCurrent();
        void doneCurrent();
        Context &_context;
        bool _ok = false;
        bool _held = false;
        int _released = 0;          ///< after release(): the depth to restore
        bool _suspendedHere = false; ///< suspend() without resume() yet
        Context *_previousReserved = nullptr; ///< reservedContext() before suspend()
        bool _overSuspended = false; ///< a nested render's scope on a context its thread reserves
      };

      /// A pool of contexts lent to renders: one context per render key (a render tree, chosen
      /// by the host), at most maxContexts contexts. Destroy it after the attachments
      /// (ofxhOpenGLRender.h) and once no context is acquired.
      class ContextPool {
      public:
        typedef std::function<std::unique_ptr<Context>()> Factory;
        typedef const void *Key;

        /// factory creates a context (e.g. calls createContext()), nullptr if it can't
        ContextPool(Factory factory, int maxContexts);
        ~ContextPool();
        ContextPool(const ContextPool &) = delete;
        ContextPool &operator=(const ContextPool &) = delete;

        /// A key per render tree; keep its Lease for the whole render, including the
        /// ClipInstance::getImage() calls of its render actions. The context of render key: the
        /// one key holds already (waiting if it is still being
        /// created), else the idle one that key held last, else an idle one without live images
        /// (Context::liveImages()), else a new one if there are fewer than maxContexts, else the
        /// idle one with the fewest live images, else waits until one is released or abort()
        /// returns true (checked whenever the waiter is woken, see wake()). nullptr if aborted,
        /// or if no context exists and the factory fails; then nothing is held. Each non-null
        /// result needs a release(key). After a failed factory call, a later
        /// acquire() calls it again only when no context is idle.
        /// Called from a thread that holds or reserves a context, it waits for nothing: it is
        /// tryAcquire(). Don't call it on behalf of a render in progress on another thread (a
        /// fetch's tile renders): it may wait forever for the context that render reserves (such a
        /// thread can't tell, reservedContext() being per thread); use tryAcquire().
        ///
        /// Lock order (the one statement of the rule; the other OpenGL comments refer to it).
        /// Contexts can't deadlock among themselves: a thread that holds or reserves a
        /// context never waits for another context. This needs one rule from the host as well. A
        /// thread that holds or reserves a context must not wait for anything that may itself
        /// wait for a context, whether it is inside a render action, inside a getImage() fetch, or
        /// in Attached or Detached. That rules out waiting for host locks, for pixels rendered on
        /// another thread, and for another render or attachment switch of the same instance. While
        /// an attachment switches contexts, the thread holds its pool lease and the instance, so
        /// the instance's other renders and switches wait, but it holds no context. One exception:
        /// a fetch may wait for renders on other threads that run inside a FetchRenderScope
        /// (ofxhOpenGLRender.h), take their context with tryAcquire(), and wait for nothing that
        /// may wait for the fetching render: no host lock the fetching thread holds, and no pixels
        /// or locks of unmarked renders, which may wait for the reserved context. The fetching
        /// thread holds no other context while it waits for them: a context it takes inside the
        /// fetch is released (or suspended, by a render of its own that fetches) before it waits.
        /// Their RenderSession doesn't wait for the fetching render: it fails instead where it
        /// would (see RenderSession()). The other renders, and Attachment::detach(), may wait for
        /// the fetching render's reserved context, so a fetch must not wait for them.
        Context *acquire(Key key, const std::function<bool()> &abort = {});
        /// Like acquire(), but never waits: for a render on another thread on behalf of a render
        /// in progress (the tiles of an input that a fetch renders on demand), which must not
        /// wait for the context that render reserves. With a key of its own, it gets an idle or
        /// a new context (up to the maximum); nullptr instead of waiting, then the host renders
        /// on the CPU if the plug-in can (chooseRenderMode()), else fails that render. Such a
        /// render runs inside a FetchRenderScope (ofxhOpenGLRender.h), so that its RenderSession
        /// doesn't wait for the context that render reserves either. (A host may also use
        /// tryAcquire() for other renders, e.g. to prefer a free context: they are not marked.)
        Context *tryAcquire(Key key);
        /// acquire(key), but context or nothing, for a render that reads an image which is on
        /// context only (contextOf()): waits for it, whatever other context is idle. nullptr if
        /// aborted, if context isn't the pool's (any more), or if key holds another one (after the
        /// wait, the image may be gone: check contextOf() again). Called from a thread that holds or
        /// reserves a context, it waits for nothing, as acquire(): so the lock order is the same.
        Context *acquireContext(Key key, const Context &context, const std::function<bool()> &abort = {});
        /// tryAcquire(key), but context or nothing
        Context *tryAcquireContext(Key key, const Context &context);
        /// gives back a context acquired for key
        void release(Key key);
        /// wakes the waiting acquire() calls, e.g. after setting the flag their abort() reads
        void wake();
        /// the number of contexts created
        int size() const;
        /// The maximum number of contexts, which a host may change at run time (e.g. a setting).
        /// More: the waiting acquire() calls may lend or create contexts. Fewer: at most this many
        /// are lent at once (acquire() waits, tryAcquire() gives nullptr, until releases bring
        /// the count below it), and none is created; the contexts made already stay allocated
        /// (instances may be attached to them) until the pool is destroyed.
        void setMaxContexts(int maxContexts);
        int maxContexts() const;
        /// the sum of Context::pendingDeletionBytes() over its contexts. Thread-safe
        std::size_t pendingDeletionBytes() const;
        /// Destroys the idle contexts that no instance is attached to (Context::attachments()) and
        /// no thread holds, and that have no live images (Context::liveImages()), with the GPU
        /// memory they hold: OfxImageEffectOpenGLRenderSuiteV1's
        /// flushResources, "When a plug-in fails to allocate GPU resources, it can call this
        /// function to request the host to flush its GPU resources if it holds any"
        /// (ofxGPURender.h). The contexts lent, and those instances are attached to, stay. Returns
        /// the number destroyed; acquire() creates new ones as needed. A context is checked under
        /// the pool's lock and destroyed after it: while releaseIdle() runs, no thread may claim a
        /// pool context outside a lease (a CurrentContext without acquire(), other than through
        /// Attachment, whose contexts stay). An Attachment destroyed without sending Detached on a
        /// context no longer counts there.
        int releaseIdle();
        /// Context::trimTexturePool() on each of its contexts: the idle textures of the context
        /// the calling thread holds are deleted now, those of the others when they are next
        /// current (their threads may be rendering: no other context is made current here).
        /// Returns true if it deleted some now.
        bool trimTexturePools();
        /// Deletes now the idle textures of each context of the pool that no render is lent
        /// (acquire()) and no thread holds or reserves, one context at a time, also when
        /// instances are attached to it (Attachment: in a host such as Natron, an instance stays
        /// attached to its last context until it is deleted): it lends the context to itself, so
        /// that no other thread can acquire or claim it meanwhile, makes it current on the
        /// calling thread, deletes its textures, makes the context that was current before
        /// current again (also on an exception), and gives the context back with the key it had.
        /// The idle textures are the pool's, given back by the host's Texture objects, unbound
        /// from the texture units and attached to no framebuffer bound then (see Texture): no
        /// object the plug-in created is deleted and no binding is changed, and the instances stay
        /// attached. A reference the plug-in still keeps to such a texture (an image unit, a
        /// framebuffer of its own that wasn't bound) was already invalid: "all operations on
        /// textureHandle will be invalid" after clipFreeTexture (ofxGPURender.h). A context being
        /// trimmed counts as lent: an acquire() meanwhile may wait for it briefly or create
        /// another context, and a tryAcquire() may get none; a thread that
        /// makes it current outside a lease (Attachment::detach() sending Detached) waits until
        /// the trim releases it; the pool's other contexts stay available. It asks the pool's
        /// other contexts (lent, held or reserved) to delete theirs when they are next current,
        /// as trimTexturePools() does. For a host's trims outside the renders (clearing its
        /// caches, memory pressure, after it turns OpenGL off or drops a GPU), which run on
        /// threads that hold no context: trimTexturePools() alone would leave up to
        /// Hooks::bufferPoolBytes per context until each one is next current. Called on a thread
        /// that holds or reserves a context (a render), it is trimTexturePools(): a thread holds
        /// at most one context.
        /// The context it saves and restores is the one of the pool's own API (CGL, EGL, GLX or
        /// WGL; on Linux, EGL or GLX) that was current on the thread, or none. On Linux, a thread
        /// where a context of another API is current (a GLX context of the GUI toolkit while the
        /// pool's contexts are EGL, for example) must not call it: call it from a thread with no
        /// current context. Otherwise, under libglvnd, making the pool's context current fails
        /// (EGL_BAD_ACCESS) and it only asks the context to delete its textures later; without
        /// libglvnd, the other API's context may be replaced and is not made current again.
        /// No pool lock is held while a context is current. Returns true if it deleted some
        /// now. Any thread; flushResources() doesn't call it (see there).
        bool trimUnclaimedTexturePools();

        /// acquire() and release() as a scope (release() only if acquire() gave a context)
        class Lease {
        public:
          Lease(ContextPool &pool, Key key, const std::function<bool()> &abort = {})
            : _pool(pool), _key(key), _context(pool.acquire(key, abort)) {}
          /// acquireContext()
          Lease(ContextPool &pool, Key key, const Context &context, const std::function<bool()> &abort = {})
            : _pool(pool), _key(key), _context(pool.acquireContext(key, context, abort)) {}
          ~Lease() { if (_context) _pool.release(_key); }
          Lease(const Lease &) = delete;
          Lease &operator=(const Lease &) = delete;
          Context *context() const { return _context; }
        private:
          ContextPool &_pool;
          Key _key;
          Context *_context;
        };

      private:
        /// a new context for key in a new slot, created without the lock; nullptr if the
        /// factory fails
        Context *create(std::unique_lock<std::mutex> &lock, Key key);
        int inUse() const; ///< the slots lent (holds > 0); with _mutex held
        /// the idle slot to lend to key: the one it held last, else the one whose context has the
        /// fewest live images; nullptr if none. With _mutex held
        struct Slot;
        Slot *idleSlot(Key key);
        /// lends slot, idle or key's, to key. With _mutex held
        Context *lend(Slot &slot, Key key);
        /// idle is to be lent to key rather than a new context: key's last one, or one without live
        /// images (an image keeps its context for the render that reads it)
        static bool preferred(const Slot &idle, Key key);
        struct Slot {
          std::unique_ptr<Context> context; ///< nullptr while the factory creates it
          Key key = nullptr;    ///< the render holding it, or the last one if idle
          int holds = 0;        ///< acquire() calls not released yet
        };
        /// trimUnclaimedTexturePools(): slot's context, lent to the call, made current on the
        /// calling thread, its idle textures deleted, the previous context current again, and the
        /// slot given back with key; true if it deleted some
        bool trimLent(Slot &slot, Key key);
        Factory _factory;
        int _max;
        bool _factoryFailed = false;  ///< its last call
        mutable std::mutex _mutex;
        std::condition_variable _changed;
        std::list<Slot> _slots;   ///< (a list: a slot stays put while its context is created)
      };

      /// flushResources (OfxImageEffectOpenGLRenderSuiteV1) for a host whose contexts are pool's: a
      /// host's ImageEffect::Host::flushOpenGLResources() returns flushResources(pool), which
      /// deletes the idle textures of the context the calling thread holds (the plug-in's) and
      /// asks the pool's other contexts to delete theirs when they are next current
      /// (ContextPool::trimTexturePools()), releases pool's idle contexts
      /// (ContextPool::releaseIdle()) and returns "kOfxStatOK - the host has actually released
      /// some resources" if it deleted or destroyed one now, else "kOfxStatReplyDefault - nothing
      /// the host could do.." (ofxGPURender.h). It doesn't call
      /// ContextPool::trimUnclaimedTexturePools(): the plug-in calls flushResources inside a render
      /// action, on a thread that holds its context, where it would only be trimTexturePools().
      OfxStatus flushResources(ContextPool &pool);

    } // OpenGL
  } // Host
} // OFX

#endif // OFXH_OPENGL_CONTEXT_H
