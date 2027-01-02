// Copyright OpenFX and contributors to the OpenFX project.
// SPDX-License-Identifier: BSD-3-Clause

// The backend-independent part of ofxhOpenGLContext.h: Context, CurrentContext, ContextPool,
// createContext() and listRenderers().

#include "ofxhOpenGLContext.h"
#include "ofxhOpenGLFunctions.h"
#include "ofxhOpenGLGPUImage.h"

#include <algorithm>
#include <cctype>
#include <cstdio>
#include <cstring>

namespace OFX {
  namespace Host {
    namespace OpenGL {

      static const struct { Backend backend; const char *name; } kBackendNames[] = {
        { Backend::EGLSurfaceless, "egl-surfaceless" },
        { Backend::EGLDevice, "egl-device" },
        { Backend::CGL, "cgl" },
        { Backend::WGL, "wgl" },
        { Backend::GLX, "glx" },
      };

      const char *backendName(Backend backend)
      {
        for (const auto &b : kBackendNames) {
          if (b.backend == backend) {
            return b.name;
          }
        }
        return "unknown";
      }

      bool backendFromName(const std::string &name, Backend &backend)
      {
        for (const auto &b : kBackendNames) {
          if (name == b.name) {
            backend = b.backend;
            return true;
          }
        }
        return false;
      }

      std::vector<Backend> defaultBackends()
      {
#if defined(__APPLE__)
        return { Backend::CGL };
#elif defined(_WIN32)
        return { Backend::WGL };
#else
        // the EGL devices first: one may be a GPU that surfaceless EGL (Mesa's render node) doesn't
        // have, e.g. NVIDIA's. GLX last: for X11 without GLVND, where libEGL may be missing or
        // have no driver; it needs $DISPLAY, which a Wayland session may not have
        return { Backend::EGLDevice, Backend::EGLSurfaceless, Backend::GLX };
#endif
      }

      std::vector<int> Detail::defaultRendererOrder(const std::vector<bool> &software)
      {
        std::vector<int> order;
        for (bool pass : { false, true }) {
          for (size_t i = 0; i < software.size(); ++i) {
            if (software[i] == pass) {
              order.push_back(static_cast<int>(i));
            }
          }
        }
        return order;
      }

      bool Detail::eglDeviceSkipped(const char *extensions, const char *alwaysSoftware)
      {
        // LIBGL_ALWAYS_SOFTWARE as Mesa (25.2) reads it: debug_get_bool_option(), which is true for
        // "1", "y", "yes", "t" and "true" (letters in any case), and false for anything else
        bool software = false;
        if (alwaysSoftware) {
          std::string value(alwaysSoftware);
          std::transform(value.begin(), value.end(), value.begin(),
                         [](unsigned char ch) { return static_cast<char>(std::tolower(ch)); });
          software = value == "1" || value == "y" || value == "yes" || value == "t" || value == "true";
        }
        // (NVIDIA's EGL library ignores the variable; EGL_NV_device_cuda is the only extension
        // that marks its devices, which list EGL_EXT_device_drm like Mesa's)
        return software && hasExtension(extensions, "EGL_EXT_device_drm") &&
               !hasExtension(extensions, "EGL_NV_device_cuda");
      }

      ////////////////////////////////////////////////////////////////////////////////
      // Context

      Context::Context(const Hooks &hooks)
        : _hooks(hooks)
        , _gl(new Detail::GLFunctions)
        , _texturePool(new Detail::TexturePool(hooks.bufferPoolBytes))
        , _images(std::make_shared<Detail::ContextImages>())
      {
        _images->context = this;
      }

      GPUBufferPoolStats Context::texturePoolStats() const { return _texturePool->stats; }

      Context::~Context()
      {
        // (its images may live on: their textures are gone with the context)
        std::lock_guard<std::mutex> lock(_images->mutex);
        _images->context = nullptr;
      }

      ProcAddress Context::getProcAddress(const char *name) const
      {
        if (_hooks.getProcAddress) {
          return _hooks.getProcAddress(name);
        }
        return backendProcAddress(name);
      }

      void Context::driverCall(const std::function<void()> &call) const
      {
        GPU::driverCall(_hooks.driverCall, call);
      }

      // The state of a context and of the threads (CurrentContext):
      // - free: _depth == 0; any thread may claim it (waiting while it isn't free);
      // - held by a thread (_owner): _depth > 0 (its scopes), current on it, tHeld of that thread;
      // - reserved by a thread: _depth > 0 and _suspended > 0 (suspend(), inside a render action
      //   around a fetch), current nowhere; only _owner may make it current (a nested render),
      //   until resume() and the end of the render.
      // A thread holds at most one context (tHeld), and may reserve several, innermost last:
      // tReserved is the innermost, each suspend() keeps the previous one and resume() restores
      // it. A thread that holds or reserves a context waits for no context (no deadlock among
      // contexts).

      /// the context the thread holds (CurrentContext): a thread holds at most one
      static thread_local Context *tHeld = nullptr;
      /// the innermost context a render of this thread reserves while it is suspended
      static thread_local Context *tReserved = nullptr;

      bool Context::isCurrent() const
      {
        return tHeld == this;
      }

      Context *heldContext()
      {
        return tHeld;
      }

      Context *reservedContext()
      {
        return tReserved;
      }

      bool Context::claimedByAnotherThread() const
      {
        std::lock_guard<std::mutex> lock(_mutex);
        return _depth > 0 && _owner != std::this_thread::get_id();
      }

      int Context::attachments() const
      {
        std::lock_guard<std::mutex> lock(_mutex);
        return _attachments;
      }

      bool Context::unclaimed() const
      {
        std::lock_guard<std::mutex> lock(_mutex);
        return _depth == 0 && _suspended == 0;
      }

      bool Context::unused() const
      {
        std::lock_guard<std::mutex> lock(_mutex);
        return _depth == 0 && _suspended == 0 && _attachments == 0 && liveImages() == 0;
      }

      void Context::attachmentChanged(int delta)
      {
        std::lock_guard<std::mutex> lock(_mutex);
        _attachments += delta;
      }

      static std::string glString(const Detail::GLFunctions &gl, Detail::GLenum name)
      {
        const Detail::GLubyte *s = gl.GetString(name);
        return s ? std::string(reinterpret_cast<const char *>(s)) : std::string();
      }

      bool Context::initialize(Backend backend, int rendererId, bool software, std::string *error)
      {
        _info.backend = backend;
        _info.id = rendererId;
        std::string missing;
        bool loaded = false;
        // getProcAddress() and glGetString() are driver calls: the backends call initialize()
        // outside Hooks::driverCall
        driverCall([&] {
          loaded = Detail::loadGLFunctions(*this, *_gl, &missing);
          if (!loaded) {
            return;
          }
          _info.vendor = glString(*_gl, Detail::kGLVendor);
          _info.renderer = glString(*_gl, Detail::kGLRenderer);
          _info.version = glString(*_gl, Detail::kGLVersion);
          _gl->GetIntegerv(Detail::kGLMaxTextureSize, &_info.maxTextureSize);
          _info.shadingLanguageVersion = glString(*_gl, Detail::kGLShadingLanguageVersion);
          // Mesa's and Apple's software rasterizers, and Windows' (WARP: WSL's and Hyper-V's
          // guests without a GPU), by name: for the backends that can't ask (EGL surfaceless; GLX
          // without GLX_MESA_query_renderer)
          static const char *const kSoftware[] = { "llvmpipe", "softpipe", "Software",
                                                   "Microsoft Basic Render Driver" };
          _info.software = software;
          for (const char *s : kSoftware) {
            _info.software = _info.software || _info.renderer.find(s) != std::string::npos;
          }
          // the dedicated video memory, in KiB, where the driver has GL_NVX_gpu_memory_info; not
          // with a software rasterizer, which has none: Mesa's llvmpipe and softpipe have the
          // extension but leave the value unset (util_sw_query_memory_info() fills only the
          // staging memory of the pipe_memory_info that get.c doesn't initialize), and return the
          // stack's garbage. Sources (Mesa 25.2.8):
          // https://gitlab.freedesktop.org/mesa/mesa/-/blob/mesa-25.2.8/src/mesa/main/get.c
          // https://gitlab.freedesktop.org/mesa/mesa/-/blob/mesa-25.2.8/src/gallium/auxiliary/util/u_helpers.c
          const std::string extensions = glString(*_gl, Detail::kGLExtensions);
          if (!_info.software && Detail::hasExtension(extensions.c_str(), "GL_NVX_gpu_memory_info")) {
            Detail::GLint kib = 0;
            _gl->GetIntegerv(Detail::kGLGPUMemoryInfoDedicatedVidmemNVX, &kib);
            // (the software test is by name too: a value that isn't positive is never valid, and
            // 0 is already "unknown")
            if (kib > 0) {
              _info.videoMemoryBytes = std::int64_t(1024) * kib;
            }
          }
          // (a query the driver doesn't have, e.g. the GLSL version of OpenGL 1.x: not an error)
          Detail::clearGLErrors(*_gl);
        });
        if (!loaded) {
          if (error) {
            *error = std::string("OpenGL function not found: ") + missing;
          }
          return false;
        }
        return true;
      }

      ////////////////////////////////////////////////////////////////////////////////
      // CurrentContext

      // the backend's make-current and done-current through the host's hook; they never throw
      // (also used in destructors): a throwing hook is a failed make-current
      bool CurrentContext::makeCurrent()
      {
        bool ok = false;
        try {
          _context.driverCall([&] { ok = _context.makeCurrentImpl(); });
        } catch (...) {
          ok = false;
        }
        _context._images->lost = !ok; // (GPUImage::available())
        return ok;
      }

      void CurrentContext::doneCurrent()
      {
        try {
          _context.driverCall([&] { _context.doneCurrentImpl(); });
        } catch (...) {
        }
      }

      CurrentContext::CurrentContext(Context &context)
        : CurrentContext(context, /*waitIfReserved=*/true)
      {
      }

      CurrentContext::CurrentContext(Context &context, bool waitIfReserved)
        : _context(context)
      {
        if (tHeld == &context) {
          // nested in a scope of this thread
          std::lock_guard<std::mutex> lock(context._mutex);
          ++context._depth;
          _held = true;
        } else if (tHeld) {
          // the thread holds another context: refused
        } else if (reservedHere()) {
          // a render of this thread suspended it (getImage()): a render nested on this thread
          // uses it, the thread being serial
          if (makeCurrent()) {
            {
              std::lock_guard<std::mutex> lock(context._mutex);
              ++context._depth;
            }
            tHeld = &context;
            _held = _overSuspended = true;
            context.trimIfAsked();
          }
        } else {
          // a thread that reserves a context waits for no other one (no deadlock among contexts)
          _held = claim(1, /*wait=*/tReserved == nullptr, waitIfReserved);
        }
        _ok = _held;
      }

      CurrentContext::CurrentContext(Context &context, NoWait)
        : _context(context)
      {
        // (a thread that holds or reserves a context makes no other one current here)
        if (!tHeld && !tReserved) {
          _held = claim(1, /*wait=*/false);
        }
        _ok = _held;
      }

      bool CurrentContext::reservedHere() const
      {
        std::lock_guard<std::mutex> lock(_context._mutex);
        return _context._suspended > 0 && _context._owner == std::this_thread::get_id();
      }

      bool CurrentContext::claim(int depth, bool wait, bool waitIfReserved)
      {
        // claimed (depth > 0) before making it current, so that no other thread makes it current
        // in between; the driver is called without the lock (CP.22)
        {
          std::unique_lock<std::mutex> lock(_context._mutex);
          if (!wait && _context._depth != 0) {
            return false;
          }
          // !waitIfReserved: gives up once a suspended render of another thread reserves it
          // (_depth stays > 0 until that render ends); suspend() notifies
          const auto reserved = [&] { return !waitIfReserved && _context._suspended > 0; };
          _context._released.wait(lock, [&] { return _context._depth == 0 || reserved(); });
          if (_context._depth != 0) {
            return false;
          }
          _context._depth = depth;
          _context._owner = std::this_thread::get_id();
        }
        if (!makeCurrent()) {
          std::lock_guard<std::mutex> lock(_context._mutex);
          _context._depth = 0; // no claim left behind
          _context._released.notify_all();
          return false;
        }
        tHeld = &_context;
        _context.trimIfAsked(); // (without the lock: driver calls)
        return true;
      }

      CurrentContext::~CurrentContext()
      {
        // (never throws: makeCurrent() and doneCurrent() catch a throwing Hooks::driverCall)
        if (_suspendedHere) {
          resume();
        }
        if (!_held && _released > 1) {
          reacquire(); // the enclosing scopes hold it
        }
        if (!_held) {
          return;
        }
        if (tHeld != &_context) {
          // the hold was lost (a failed reacquire() or resume() of a nested scope): if an
          // enclosing render of this thread still reserves the context, give back this scope's
          // increment; else _depth isn't ours
          std::lock_guard<std::mutex> lock(_context._mutex);
          if (_context._suspended > 0 && _context._owner == std::this_thread::get_id()) {
            --_context._depth;
          }
          return;
        }
        {
          std::lock_guard<std::mutex> lock(_context._mutex);
          if (_context._depth > 1 && !_overSuspended) {
            --_context._depth;
            return;
          }
          if (_overSuspended) {
            --_context._depth; // back to the suspended render's reservation
          }
        }
        doneCurrent();
        tHeld = nullptr;
        if (_overSuspended) {
          return;
        }
        std::lock_guard<std::mutex> lock(_context._mutex);
        _context._depth = 0;
        _context._released.notify_all();
      }

      void CurrentContext::suspend()
      {
        if (!_held || tHeld != &_context || _suspendedHere) {
          return;
        }
        doneCurrent();
        tHeld = nullptr;
        std::lock_guard<std::mutex> lock(_context._mutex);
        ++_context._suspended;
        _previousReserved = tReserved;
        tReserved = &_context;
        _suspendedHere = true;
        _context._released.notify_all(); // (the claims that don't wait for a reserved context)
      }

      bool CurrentContext::resume()
      {
        if (!_suspendedHere) {
          return ok();
        }
        _suspendedHere = false;
        const bool current = makeCurrent();
        std::lock_guard<std::mutex> lock(_context._mutex);
        --_context._suspended;
        tReserved = _previousReserved; // the enclosing renders' reservations
        if (!current) {
          // the hold is lost (the enclosing scopes see a lost hold): this scope's increment is
          // given back if an enclosing render still reserves the context, else the reservation
          // ends
          if (_context._suspended > 0) {
            --_context._depth;
          } else {
            _context._depth = 0;
            _context._released.notify_all();
          }
          _held = false;
          _ok = false;
          return false;
        }
        tHeld = &_context;
        return true;
      }

      void CurrentContext::release()
      {
        if (!_held) {
          return;
        }
        if (tHeld != &_context) {
          _held = false; // the hold was lost: _depth isn't ours
          _ok = false;
          return;
        }
        int depth = 0;
        {
          std::lock_guard<std::mutex> lock(_context._mutex);
          if (_context._suspended > 0) {
            return; // reserved by a suspended render of this thread: can't be released
          }
          depth = _context._depth; // (still claimed until it is released)
        }
        doneCurrent();
        tHeld = nullptr;
        {
          std::lock_guard<std::mutex> lock(_context._mutex);
          _context._depth = 0;
          _context._released.notify_all();
        }
        _held = false;
        _ok = false;
        _released = depth;
      }

      bool CurrentContext::reacquire()
      {
        if (_held) {
          return ok();
        }
        if (_released == 0 || tHeld) {
          return false; // not released, or the thread holds another context
        }
        _held = claim(_released, /*wait=*/tReserved == nullptr);
        if (_held) {
          _released = 0;
        }
        _ok = _held;
        return _held;
      }

      ////////////////////////////////////////////////////////////////////////////////
      // createContext(), listRenderers()

      std::unique_ptr<Context> createContext(const Hooks &hooks, const std::vector<Backend> &backends,
                                             int rendererId, std::string *error)
      {
        std::string errors;
        for (Backend backend : backends) {
          std::string why;
          std::unique_ptr<Context> context =
            Detail::createBackendContext(hooks, backend, rendererId, hooks.acceptSoftware, why);
          if (context && context->info().software && !hooks.acceptSoftware) {
            why = context->info().renderer + " is a software renderer, refused (Hooks::acceptSoftware false)";
            context.reset();
          }
          if (context) {
            if (hooks.log) {
              const RendererInfo &info = context->info();
              hooks.log(LogLevel::Info, std::string("OpenGL: ") + backendName(backend) + ": " + info.renderer + " (" +
                        info.vendor + ", " + info.version + ")");
            }
            return context;
          }
          const std::string message = std::string("OpenGL: ") + backendName(backend) + ": " + why;
          if (hooks.log) {
            hooks.log(LogLevel::Warning, message);
          }
          errors += (errors.empty() ? "" : "; ") + message;
        }
        if (error) {
          *error = backends.empty() ? std::string("OpenGL: no context backend in this build") : errors;
        }
        return nullptr;
      }

      std::vector<RendererInfo> listRenderers(const Hooks &hooks, const std::vector<Backend> &backends)
      {
        std::vector<RendererInfo> renderers;
        for (Backend backend : backends) {
          for (int id : Detail::rendererIds(hooks, backend)) {
            std::string why;
            // (all of them, the software ones too, whatever hooks.acceptSoftware)
            std::unique_ptr<Context> context = Detail::createBackendContext(hooks, backend, id, true, why);
            if (context) {
              renderers.push_back(context->info());
            } else if (hooks.log) {
              hooks.log(LogLevel::Debug, std::string("OpenGL: ") + backendName(backend) + " renderer " + std::to_string(id) + ": " + why);
            }
          }
        }
        return renderers;
      }

      ////////////////////////////////////////////////////////////////////////////////
      // ContextPool

      ContextPool::ContextPool(Factory factory, int maxContexts)
        : _factory(std::move(factory))
        , _max(std::max(1, maxContexts))
      {
      }

      ContextPool::~ContextPool() = default;

      Context *ContextPool::acquire(Key key, const std::function<bool()> &abort)
      {
        if (heldContext() || reservedContext()) {
          return tryAcquire(key); // a thread that holds or reserves a context waits for none
        }
        std::unique_lock<std::mutex> lock(_mutex);
        bool factoryFailed = false; // by this call: don't retry it in a loop
        for (;;) {
          // the context key holds, else the idle one it held last, else an idle one without live
          // images, else a new one, else an idle one
          bool creating = false; // key's context is being created by another thread
          for (Slot &slot : _slots) {
            if (slot.holds > 0 && slot.key == key) {
              if (slot.context) {
                ++slot.holds;
                return slot.context.get();
              }
              creating = true;
            }
          }
          Slot *const idle = idleSlot(key);
          const bool canCreate = !factoryFailed && static_cast<int>(_slots.size()) < _max;
          // (an idle context with live images is lent rather than calling again a factory that failed)
          const bool lendIdle = idle && (preferred(*idle, key) || !canCreate || _factoryFailed);
          // (lent: fewer than the maximum, which setMaxContexts() may have lowered below size())
          if (!creating && lendIdle && inUse() < _max) {
            return lend(*idle, key);
          }
          if (!creating && canCreate) {
            if (Context *context = create(lock, key)) {
              return context;
            }
            factoryFailed = true;
            continue;
          }
          if (factoryFailed && _slots.empty()) {
            return nullptr; // no context can be created
          }
          if (abort && abort()) {
            return nullptr;
          }
          _changed.wait(lock);
          if (abort && abort()) {
            return nullptr;
          }
        }
      }

      Context *ContextPool::create(std::unique_lock<std::mutex> &lock, Key key)
      {
        // create it without the lock: creating a context may be slow. Reserve the slot.
        const auto slot = _slots.emplace(_slots.end());
        slot->key = key;
        slot->holds = 1;
        lock.unlock();
        std::unique_ptr<Context> context;
        try {
          context = _factory();
        } catch (...) {
        }
        lock.lock();
        _factoryFailed = !context;
        _changed.notify_all(); // the waiters for key's context, or for a free slot
        if (context) {
          slot->context = std::move(context);
          return slot->context.get();
        }
        _slots.erase(slot);
        return nullptr;
      }

      Context *ContextPool::tryAcquire(Key key)
      {
        std::unique_lock<std::mutex> lock(_mutex);
        for (Slot &slot : _slots) {
          if (slot.holds > 0 && slot.key == key) {
            // key's context, unless a thread holds or reserves it (or it is being created)
            if (!slot.context || slot.context->claimedByAnotherThread()) {
              return nullptr;
            }
            ++slot.holds;
            return slot.context.get();
          }
        }
        if (inUse() >= _max) {
          return nullptr;
        }
        Slot *idle = idleSlot(key);
        if (!(idle && (preferred(*idle, key) || _factoryFailed)) && static_cast<int>(_slots.size()) < _max) {
          if (Context *context = create(lock, key)) {
            return context;
          }
          // (the pool may have changed while the factory ran without the lock)
          if (inUse() >= _max) {
            return nullptr;
          }
          idle = idleSlot(key);
        }
        if (!idle) {
          return nullptr;
        }
        return lend(*idle, key);
      }

      Context *ContextPool::lend(Slot &slot, Key key)
      {
        for (Slot &other : _slots) {
          if (&other != &slot && other.holds == 0 && other.key == key) {
            other.key = nullptr; // (slot is the one that key held last, from now on)
          }
        }
        slot.key = key;
        ++slot.holds;
        return slot.context.get();
      }

      ContextPool::Slot *ContextPool::idleSlot(Key key)
      {
        Slot *best = nullptr;
        int fewest = 0;
        for (Slot &slot : _slots) {
          if (slot.holds > 0 || !slot.context) {
            continue;
          }
          if (slot.key == key) {
            return &slot;
          }
          const int images = slot.context->liveImages();
          if (!best || images < fewest) {
            best = &slot;
            fewest = images;
          }
        }
        return best;
      }

      bool ContextPool::preferred(const Slot &idle, Key key)
      {
        return idle.key == key || idle.context->liveImages() == 0;
      }

      std::size_t ContextPool::pendingDeletionBytes() const
      {
        std::lock_guard<std::mutex> lock(_mutex);
        std::size_t bytes = 0;
        for (const Slot &slot : _slots) {
          bytes += slot.context ? slot.context->pendingDeletionBytes() : 0;
        }
        return bytes;
      }

      Context *ContextPool::acquireContext(Key key, const Context &context, const std::function<bool()> &abort)
      {
        if (heldContext() || reservedContext()) {
          return tryAcquireContext(key, context); // (as acquire())
        }
        std::unique_lock<std::mutex> lock(_mutex);
        for (;;) {
          Slot *wanted = nullptr;
          for (Slot &slot : _slots) {
            if (slot.context.get() == &context) {
              wanted = &slot;
            } else if (slot.holds > 0 && slot.key == key) {
              return nullptr; // key holds another one
            }
          }
          if (!wanted) {
            return nullptr;
          }
          if (wanted->holds > 0 ? wanted->key == key : inUse() < _max) {
            return lend(*wanted, key);
          }
          if (abort && abort()) {
            return nullptr;
          }
          _changed.wait(lock);
          if (abort && abort()) {
            return nullptr;
          }
        }
      }

      Context *ContextPool::tryAcquireContext(Key key, const Context &context)
      {
        std::lock_guard<std::mutex> lock(_mutex);
        Slot *wanted = nullptr;
        for (Slot &slot : _slots) {
          if (slot.context.get() == &context) {
            wanted = &slot;
          } else if (slot.holds > 0 && slot.key == key) {
            return nullptr;
          }
        }
        if (!wanted || (wanted->holds > 0 ? wanted->key != key || wanted->context->claimedByAnotherThread() : inUse() >= _max)) {
          return nullptr;
        }
        return lend(*wanted, key);
      }

      int ContextPool::inUse() const
      {
        int n = 0;
        for (const Slot &slot : _slots) {
          n += slot.holds > 0 ? 1 : 0;
        }
        return n;
      }

      void ContextPool::release(Key key)
      {
        std::lock_guard<std::mutex> lock(_mutex);
        for (Slot &slot : _slots) {
          if (slot.holds > 0 && slot.key == key) {
            if (--slot.holds == 0) {
              _changed.notify_all();
            }
            return;
          }
        }
      }

      void ContextPool::setMaxContexts(int maxContexts)
      {
        std::lock_guard<std::mutex> lock(_mutex);
        _max = std::max(1, maxContexts);
        _changed.notify_all(); // (the waiters may now create a context)
      }

      int ContextPool::maxContexts() const
      {
        std::lock_guard<std::mutex> lock(_mutex);
        return _max;
      }

      void ContextPool::wake()
      {
        std::lock_guard<std::mutex> lock(_mutex);
        _changed.notify_all();
      }

      int ContextPool::releaseIdle()
      {
        std::vector<std::unique_ptr<Context>> released;
        {
          std::lock_guard<std::mutex> lock(_mutex);
          for (auto slot = _slots.begin(); slot != _slots.end();) {
            if (slot->holds == 0 && slot->context && slot->context->unused()) {
              released.push_back(std::move(slot->context));
              slot = _slots.erase(slot);
            } else {
              ++slot;
            }
          }
          _changed.notify_all(); // (the waiters may now create a context)
        }
        // destroyed without the lock (a backend call); no thread holds them
        const int n = static_cast<int>(released.size());
        released.clear();
        return n;
      }

      bool ContextPool::trimTexturePools()
      {
        Context *held = heldContext();
        bool holdsOne = false;
        {
          std::lock_guard<std::mutex> lock(_mutex);
          for (const Slot &slot : _slots) {
            if (!slot.context) {
              continue; // (being created)
            }
            if (slot.context.get() == held) {
              holdsOne = true;
            } else {
              slot.context->trimTexturePool(); // (not current here: when it is next current)
            }
          }
        }
        // (the held one without the lock: driver calls; this thread holds it, so it stays)
        return holdsOne && held->trimTexturePool();
      }

      bool ContextPool::trimUnclaimedTexturePools()
      {
        if (heldContext() || reservedContext()) {
          return trimTexturePools(); // (a thread holds at most one context)
        }
        // One context at a time, so that the renders can acquire the others meanwhile: one that
        // is lent to no render and that no thread holds or reserves, attached to instances or
        // not, is lent to this call, under a key of its own that acquire() and tryAcquire() pass
        // over, and given back after its trim; the others are asked to delete their textures
        // when they are next current. An instance attached to it stays attached: the idle
        // textures are the pool's, and no GL object of the plug-in is touched. A thread that
        // claims it meanwhile (a Detached, outside a lease) waits for the trim's claim to end.
        // Each context is visited once.
        static const char kTrimKey = 0;
        std::vector<const Context *> visited;
        bool deleted = false;
        for (;;) {
          Slot *slot = nullptr;
          Key key = nullptr; // the key it had (the last render's), given back after
          {
            std::lock_guard<std::mutex> lock(_mutex);
            for (Slot &s : _slots) {
              if (!s.context ||
                  std::find(visited.begin(), visited.end(), s.context.get()) != visited.end()) {
                continue; // (being created, or visited)
              }
              if (s.holds == 0 && s.context->unclaimed()) {
                slot = slot ? slot : &s; // (the others at the next turns)
              } else {
                visited.push_back(s.context.get()); // (may throw: nothing lent yet)
                s.context->trimTexturePool(); // (not current here: when it is next current)
              }
            }
            if (!slot) {
              break;
            }
            visited.push_back(slot->context.get()); // (before it is lent: may throw)
            key = slot->key;
            slot->key = &kTrimKey;
            slot->holds = 1;
          }
          // current on this thread without the pool's lock (driver calls); the slot stays put
          // while it is lent (releaseIdle() erases only the slots lent to none, and keeps the
          // contexts instances are attached to)
          deleted = trimLent(*slot, key) || deleted;
        }
        return deleted;
      }

      bool ContextPool::trimLent(Slot &slot, Key key)
      {
        Context &context = *slot.context;
        // gives the slot back, also on an exception
        struct GiveBack {
          ContextPool &pool;
          Slot &slot;
          Key key;
          ~GiveBack()
          {
            std::lock_guard<std::mutex> lock(pool._mutex);
            slot.key = key;
            slot.holds = 0;
            pool._changed.notify_all();
          }
        } giveBack{ *this, slot, key };
        std::function<void()> restore;
        try {
          context.driverCall([&] { restore = context.saveCurrentImpl(); });
        } catch (...) {
          // (a throwing Hooks::driverCall: nothing to restore, and the context isn't made current:
          // the host's context would be lost)
          context.trimTexturePool();
          return false;
        }
        // makes the saved context current again, also on an exception (never throws)
        struct Restore {
          Context &context;
          std::function<void()> &restore;
          ~Restore()
          {
            try {
              if (restore) {
                context.driverCall(restore);
              }
            } catch (...) {
              try {
                if (context.hooks().log) {
                  context.hooks().log(LogLevel::Warning,
                                      "OpenGL: ContextPool::trimUnclaimedTexturePools(): the context that "
                                      "was current on the thread before couldn't be made current again");
                }
              } catch (...) {
              }
            }
          }
        } restoreAtEnd{ context, restore };
        // (the claim deletes them itself if a trimTexturePool() asked: asked again if it fails)
        context._texturePool->trimAsked = false;
        const bool images = context._images->any;  // (the claim deletes their textures)
        CurrentContext current(context, CurrentContext::NoWait());
        if (!current.ok()) {
          context.trimTexturePool(); // (when it is next current)
          return false;
        }
        // (current, restoreAtEnd and giveBack are destroyed in reverse order: the context is
        // released from the thread, the saved context is current again, then the context is
        // given back to the pool)
        return context.trimNow() || (images && !context._images->any);
      }

      OfxStatus flushResources(ContextPool &pool)
      {
        // (the plug-in's context, current on its thread, now; the pool's others when next
        // current; the held one also if it isn't the pool's)
        Context *held = heldContext();
        bool trimmed = pool.trimTexturePools();
        if (held && held->trimTexturePool()) {
          trimmed = true;
        }
        return pool.releaseIdle() > 0 || trimmed ? kOfxStatOK : kOfxStatReplyDefault;
      }

      int ContextPool::size() const
      {
        std::lock_guard<std::mutex> lock(_mutex);
        int n = 0;
        for (const Slot &slot : _slots) {
          n += slot.context ? 1 : 0;
        }
        return n;
      }

      ////////////////////////////////////////////////////////////////////////////////
      // the OpenGL functions

      namespace Detail {
        template <typename F>
        static bool load(const Context &context, F &f, const char *name, const char *alternative = nullptr)
        {
          ProcAddress p = context.getProcAddress(name);
          if (!p && alternative) {
            p = context.getProcAddress(alternative);
          }
          f = reinterpret_cast<F>(p);
          return p != nullptr;
        }

        bool loadGLFunctions(const Context &context, GLFunctions &gl, std::string *missing)
        {
#define OFXH_LOAD(f, ...) \
          if (!load(context, gl.f, "gl" #f, ##__VA_ARGS__)) { if (missing) *missing = "gl" #f; return false; }
          OFXH_LOAD(GetString)
          OFXH_LOAD(GetIntegerv)
          OFXH_LOAD(GetFloatv)
          OFXH_LOAD(GetBooleanv)
          OFXH_LOAD(IsEnabled)
          OFXH_LOAD(Enable)
          OFXH_LOAD(Disable)
          OFXH_LOAD(ColorMask)
          OFXH_LOAD(GetError)
          OFXH_LOAD(GenTextures)
          OFXH_LOAD(DeleteTextures)
          OFXH_LOAD(BindTexture)
          OFXH_LOAD(IsTexture)
          OFXH_LOAD(TexImage2D)
          OFXH_LOAD(TexSubImage2D)
          OFXH_LOAD(CopyTexSubImage2D)
          OFXH_LOAD(TexParameteri)
          OFXH_LOAD(TexParameterfv)
          OFXH_LOAD(GetTexLevelParameteriv)
          OFXH_LOAD(PixelStorei)
          OFXH_LOAD(ReadPixels)
          OFXH_LOAD(Viewport)
          OFXH_LOAD(ClearColor)
          OFXH_LOAD(Clear)
          OFXH_LOAD(Finish)
          OFXH_LOAD(Flush)
          OFXH_LOAD(GenFramebuffers, "glGenFramebuffersEXT")
          OFXH_LOAD(DeleteFramebuffers, "glDeleteFramebuffersEXT")
          OFXH_LOAD(BindFramebuffer, "glBindFramebufferEXT")
          OFXH_LOAD(FramebufferTexture2D, "glFramebufferTexture2DEXT")
          OFXH_LOAD(CheckFramebufferStatus, "glCheckFramebufferStatusEXT")
          OFXH_LOAD(GetFramebufferAttachmentParameteriv, "glGetFramebufferAttachmentParameterivEXT")
#undef OFXH_LOAD
          load(context, gl.ActiveTexture, "glActiveTexture", "glActiveTextureARB");
          // the pixel buffer bindings (GL_PIXEL_*_BUFFER_BINDING): OpenGL 2.1 or
          // GL_ARB_pixel_buffer_object (glBindBuffer alone is OpenGL 1.5, without them)
          const GLubyte *version = gl.GetString(kGLVersion);
          const GLubyte *extensions = gl.GetString(kGLExtensions);
          int major = 0, minor = 0;
          if (version) {
            std::sscanf(reinterpret_cast<const char *>(version), "%d.%d", &major, &minor);
          }
          const char *e = reinterpret_cast<const char *>(extensions);
          if (major > 2 || (major == 2 && minor >= 1) || hasExtension(e, "GL_ARB_pixel_buffer_object") ||
              hasExtension(e, "GL_EXT_pixel_buffer_object")) {
            load(context, gl.BindBuffer, "glBindBuffer", "glBindBufferARB");
          }
          return true;
        }
      } // Detail

    } // OpenGL
  } // Host
} // OFX

#if !defined(__APPLE__) && !defined(_WIN32)
// Linux and BSD: the backend dispatch, between the EGL backends (ofxhOpenGLEGL.cpp) and GLX
// (ofxhOpenGLGLX.cpp)
namespace OFX {
  namespace Host {
    namespace OpenGL {
      namespace Detail {
        std::vector<int> rendererIds(const Hooks &hooks, Backend backend)
        {
          switch (backend) {
            case Backend::EGLSurfaceless:
            case Backend::EGLDevice:
              return eglRendererIds(hooks, backend);
            case Backend::GLX:
              return { -1 };
            default:
              return {};
          }
        }

        std::unique_ptr<Context> createBackendContext(const Hooks &hooks, Backend backend, int rendererId,
                                                      bool acceptSoftware, std::string &error)
        {
          if (rendererId != -1 && backend != Backend::EGLDevice) {
            // (EGLSurfaceless and GLX have one renderer: the default)
            error = "no renderer " + std::to_string(rendererId) + " (only the default, -1)";
            return nullptr;
          }
          switch (backend) {
            case Backend::EGLSurfaceless:
            case Backend::EGLDevice:
              return eglCreateContext(hooks, backend, rendererId, acceptSoftware, error);
            case Backend::GLX:
              return glxCreateContext(hooks, error);
            default:
              error = "not available on this platform";
              return nullptr;
          }
        }
      } // Detail
    } // OpenGL
  } // Host
} // OFX
#endif
