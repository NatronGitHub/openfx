// Copyright OpenFX and contributors to the OpenFX project.
// SPDX-License-Identifier: BSD-3-Clause

// The EGL backends of ofxhOpenGLContext.h (Linux and BSD): EGL_MESA_platform_surfaceless and
// EGL_EXT_platform_device. libEGL is loaded at run time, so the library needs neither EGL headers
// nor libEGL to build, and runs without them (then these backends fail and the next one is tried).
// GLX is ofxhOpenGLGLX.cpp, the macOS backend ofxhOpenGLCGL.cpp, the Windows one ofxhOpenGLWGL.cpp.

#include "ofxhOpenGLContext.h"
#include "ofxhOpenGLFunctions.h"

#if !defined(__APPLE__) && !defined(_WIN32)

#include <cstdlib>
#include <dlfcn.h>

namespace OFX {
  namespace Host {
    namespace OpenGL {
      namespace Detail {

        // the EGL 1.4 types, enums and functions used here (EGL/egl.h, EGL/eglext.h)
        typedef void *EGLDisplay;
        typedef void *EGLConfig;
        typedef void *EGLContext;
        typedef void *EGLDeviceEXT;
        typedef int EGLint;
        typedef unsigned int EGLBoolean;
        typedef unsigned int EGLenum;
        static const EGLint kEGLNone = 0x3038;
        static const EGLint kEGLSurfaceType = 0x3033;
        static const EGLint kEGLRenderableType = 0x3040;
        static const EGLint kEGLOpenGLBit = 0x0008;
        static const EGLint kEGLExtensions = 0x3055;
        static const EGLenum kEGLOpenGLAPI = 0x30A2;
        static const EGLenum kEGLOpenVGAPI = 0x30A1;
        static const EGLenum kEGLPlatformDeviceEXT = 0x313F;
        static const EGLenum kEGLPlatformSurfacelessMESA = 0x31DD;
        static const EGLint kEGLTrackReferencesKHR = 0x3352;
        static const EGLint kEGLDraw = 0x3059;
        static const EGLint kEGLRead = 0x305A;

        /// libEGL and its functions; the library stays loaded while an EGLLibrary refers to it
        struct EGLLibrary {
          std::shared_ptr<void> handle;
          ProcAddress (*GetProcAddress)(const char *) = nullptr;
          const char *(*QueryString)(EGLDisplay, EGLint) = nullptr;
          EGLint (*GetError)() = nullptr;
          EGLBoolean (*Initialize)(EGLDisplay, EGLint *, EGLint *) = nullptr;
          EGLBoolean (*Terminate)(EGLDisplay) = nullptr;
          EGLBoolean (*BindAPI)(EGLenum) = nullptr;
          EGLBoolean (*ChooseConfig)(EGLDisplay, const EGLint *, EGLConfig *, EGLint, EGLint *) = nullptr;
          EGLContext (*CreateContext)(EGLDisplay, EGLConfig, EGLContext, const EGLint *) = nullptr;
          EGLBoolean (*DestroyContext)(EGLDisplay, EGLContext) = nullptr;
          EGLBoolean (*MakeCurrent)(EGLDisplay, void *, void *, EGLContext) = nullptr;
          EGLContext (*GetCurrentContext)() = nullptr;
          EGLDisplay (*GetCurrentDisplay)() = nullptr;
          void *(*GetCurrentSurface)(EGLint) = nullptr;
          EGLenum (*QueryAPI)() = nullptr;
          EGLBoolean (*ReleaseThread)() = nullptr;
          // extensions (EGL_EXT_platform_base, EGL_EXT_device_enumeration, EGL_EXT_device_query)
          EGLDisplay (*GetPlatformDisplayEXT)(EGLenum, void *, const EGLint *) = nullptr;
          EGLBoolean (*QueryDevicesEXT)(EGLint, EGLDeviceEXT *, EGLint *) = nullptr;
          const char *(*QueryDeviceStringEXT)(EGLDeviceEXT, EGLint) = nullptr;
          std::string clientExtensions;

          bool hasClientExtension(const char *name) const { return hasExtension(clientExtensions.c_str(), name); }

          bool load(std::string &error)
          {
            // never unloaded (RTLD_NODELETE): drivers (GLVND vendor libraries, llvmpipe threads)
            // don't survive an unload, and a display without EGL_KHR_display_reference stays
            // initialized
            void *h = dlopen("libEGL.so.1", RTLD_NOW | RTLD_LOCAL | RTLD_NODELETE);
            if (!h) {
              h = dlopen("libEGL.so", RTLD_NOW | RTLD_LOCAL | RTLD_NODELETE);
            }
            if (!h) {
              error = "libEGL not found";
              return false;
            }
            handle.reset(h, [](void *p) { dlclose(p); });
#define OFXH_EGL(f) f = reinterpret_cast<decltype(f)>(dlsym(h, "egl" #f)); if (!f) { error = "egl" #f " not found"; return false; }
            OFXH_EGL(GetProcAddress)
            OFXH_EGL(QueryString)
            OFXH_EGL(GetError)
            OFXH_EGL(Initialize)
            OFXH_EGL(Terminate)
            OFXH_EGL(BindAPI)
            OFXH_EGL(ChooseConfig)
            OFXH_EGL(CreateContext)
            OFXH_EGL(DestroyContext)
            OFXH_EGL(MakeCurrent)
            OFXH_EGL(GetCurrentContext)
            OFXH_EGL(GetCurrentDisplay)
            OFXH_EGL(GetCurrentSurface)
            OFXH_EGL(QueryAPI)
            OFXH_EGL(ReleaseThread)
#undef OFXH_EGL
            // the client extensions (EGL_EXT_client_extensions); NULL without it
            const char *ext = QueryString(nullptr, kEGLExtensions);
            clientExtensions = ext ? ext : "";
            if (!hasClientExtension("EGL_EXT_platform_base")) {
              error = "EGL_EXT_platform_base not supported";
              return false;
            }
            GetPlatformDisplayEXT = reinterpret_cast<decltype(GetPlatformDisplayEXT)>(GetProcAddress("eglGetPlatformDisplayEXT"));
            // "a non-NULL return value does not guarantee that an extension function is actually
            // supported" (eglGetProcAddress, EGL 1.5): only with their extensions
            const bool deviceBase = hasClientExtension("EGL_EXT_device_base");
            if (deviceBase || hasClientExtension("EGL_EXT_device_enumeration")) {
              QueryDevicesEXT = reinterpret_cast<decltype(QueryDevicesEXT)>(GetProcAddress("eglQueryDevicesEXT"));
            }
            if (deviceBase || hasClientExtension("EGL_EXT_device_query")) {
              QueryDeviceStringEXT = reinterpret_cast<decltype(QueryDeviceStringEXT)>(GetProcAddress("eglQueryDeviceStringEXT"));
            }
            if (!GetPlatformDisplayEXT) {
              error = "eglGetPlatformDisplayEXT not found";
              return false;
            }
            return true;
          }

          /// the EGL devices (EGL_EXT_device_enumeration)
          std::vector<EGLDeviceEXT> devices() const
          {
            EGLint n = 0;
            if (!QueryDevicesEXT || !hasClientExtension("EGL_EXT_platform_device") ||
                !QueryDevicesEXT(0, nullptr, &n) || n <= 0) {
              return {};
            }
            std::vector<EGLDeviceEXT> d(n);
            if (!QueryDevicesEXT(n, d.data(), &n)) {
              return {};
            }
            d.resize(n);
            return d;
          }

          /// device is Mesa's software device (llvmpipe): EGL_MESA_device_software
          bool softwareDevice(EGLDeviceEXT device) const
          {
            const char *ext = QueryDeviceStringEXT ? QueryDeviceStringEXT(device, kEGLExtensions) : nullptr;
            return hasExtension(ext, "EGL_MESA_device_software");
          }

          /// device is skipped (eglDeviceSkipped()): checked before its display is initialized.
          /// Under LIBGL_ALWAYS_SOFTWARE, Mesa before 26.0.2 initializes a hardware device's display
          /// as a software screen with the image loader, which has no software loader, and
          /// dereferences that null loader in drisw_init_screen() (src/egl/drivers/dri2/
          /// platform_device.c, device_probe_device(); src/gallium/frontends/dri/drisw.c). Since
          /// 26.0.2 (Mesa commit c9b29866), Mesa sets a hardware device up on its software path
          /// under the variable instead of crashing: no renderer is lost, the software device
          /// (EGL_MESA_device_software) is the one Mesa means to use.
          bool skipped(EGLDeviceEXT device) const
          {
            const char *ext = QueryDeviceStringEXT ? QueryDeviceStringEXT(device, kEGLExtensions) : nullptr;
            return eglDeviceSkipped(ext, std::getenv("LIBGL_ALWAYS_SOFTWARE"));
          }
        };

        class EGLBackendContext : public Context {
        public:
          EGLBackendContext(const Hooks &hooks, const EGLLibrary &egl)
            : Context(hooks), _egl(egl) {}

          ~EGLBackendContext() override
          {
            driverCall([&] {
              if (_context) {
                _egl.DestroyContext(_display, _context);
              }
              // with EGL_KHR_display_reference, each context has its own reference on the display;
              // without it the display is shared by the whole process: leave it initialized
              if (_display && _tracked) {
                _egl.Terminate(_display);
              }
              releaseThread();
            });
          }

          /// a context on backend: on EGLDevice, on the device of index device (an index of
          /// EGLLibrary::devices()); info().id is rendererId
          bool create(Backend backend, int device, int rendererId, std::string &error)
          {
            void *native = nullptr;
            EGLenum platform = kEGLPlatformSurfacelessMESA;
            bool software = false;
            if (backend == Backend::EGLSurfaceless) {
              if (!_egl.hasClientExtension("EGL_MESA_platform_surfaceless")) {
                error = "EGL_MESA_platform_surfaceless not supported";
                return false;
              }
            } else {
              const std::vector<EGLDeviceEXT> devices = _egl.devices();
              if (device < 0 || static_cast<size_t>(device) >= devices.size()) {
                error = devices.empty() ? "no EGL device (EGL_EXT_platform_device)"
                                        : "no EGL device " + std::to_string(device);
                return false;
              }
              native = devices[device];
              platform = kEGLPlatformDeviceEXT;
              if (_egl.skipped(native)) {
                error = "Mesa can't use EGL device " + std::to_string(device) +
                        ", a hardware device, while LIBGL_ALWAYS_SOFTWARE is true: skipped";
                return false;
              }
              software = _egl.softwareDevice(native);
            }
            bool ok = false;
            driverCall([&] { ok = createOn(platform, native, error); });
            if (!ok) {
              return false;
            }
            // the thread's current context (the host's, or one it holds), restored after
            std::function<void()> restore;
            bool current = false;
            driverCall([&] {
              restore = saveCurrentImpl();
              current = makeCurrentImpl();
            });
            if (current) {
              ok = initialize(backend, rendererId, software, &error);
            } else {
              error = "eglMakeCurrent failed";
              ok = false;
            }
            driverCall(restore);
            return ok;
          }

          void *nativeContext() const override { return _context; }

        protected:
          bool makeCurrentImpl() override
          {
            // the client API is per thread (eglBindAPI): desktop OpenGL on this one too
            return _egl.BindAPI(kEGLOpenGLAPI) && _egl.MakeCurrent(_display, nullptr, nullptr, _context) != 0;
          }
          void doneCurrentImpl() override { _egl.MakeCurrent(_display, nullptr, nullptr, nullptr); }
          std::function<void()> saveCurrentImpl() override
          {
            // (and the thread's client API, which makeCurrentImpl() sets)
            const EGLenum api = _egl.QueryAPI();
            const EGLContext previous = _egl.GetCurrentContext();
            const EGLDisplay previousDisplay = _egl.GetCurrentDisplay();
            void *const draw = _egl.GetCurrentSurface(kEGLDraw);
            void *const read = _egl.GetCurrentSurface(kEGLRead);
            return [this, api, previous, previousDisplay, draw, read] {
              if (previous) {
                _egl.BindAPI(api);
                _egl.MakeCurrent(previousDisplay, draw, read, previous);
              } else {
                doneCurrentImpl();
                _egl.BindAPI(api);
              }
            };
          }

          ProcAddress backendProcAddress(const char *name) const override
          {
            // eglGetProcAddress also returns the core functions with
            // EGL_KHR_client_get_all_proc_addresses (EGL 1.5, Mesa); else libOpenGL (GLVND) or libGL
            ProcAddress p = _egl.GetProcAddress(name);
            if (p) {
              return p;
            }
            for (const char *lib : { "libOpenGL.so.0", "libGL.so.1" }) {
              if (void *h = dlopen(lib, RTLD_NOW | RTLD_LOCAL | RTLD_NOLOAD)) {
                p = reinterpret_cast<ProcAddress>(dlsym(h, name));
                dlclose(h);
                if (p) {
                  return p;
                }
              }
            }
            return nullptr;
          }

        private:
          /// eglReleaseThread() (EGL 1.5 section 3.12) on the calling thread, unless an EGL context
          /// (OpenGL, OpenGL ES or OpenVG) is current there, which it would release too. A non-EGL
          /// context (GLX) is invisible here and left alone: "only per-thread state is affected"
          /// (section 3.12), and libglvnd drops only an EGL current context. It frees the thread's EGL
          /// state before the thread ends, instead of a thread-exit destructor that may overlap
          /// libglvnd's own destructor at exit, which frees every thread's state. Once per context:
          /// the thread's next EGL call allocates that state again. The bound API goes back to its
          /// initial value; a host binds its own before its EGL calls (section 3.7).
          void releaseThread()
          {
            // under the bound API first (before 2013, EGL 1.4 drivers see an OpenGL ES context only
            // with OpenGL ES bound: EGL 1.5 section 3.7, footnote 17), then OpenGL, then OpenVG
            if (_egl.GetCurrentContext()) {
              return;
            }
            const EGLenum api = _egl.QueryAPI();
            bool current = false;
            for (EGLenum a : { kEGLOpenGLAPI, kEGLOpenVGAPI }) {
              // (where OpenVG isn't supported, eglBindAPI fails: on libglvnd, with an
              // EGL_BAD_PARAMETER error that a host's EGL_KHR_debug callback receives)
              // (the bound API was checked above: skipped here)
              if (a != api && _egl.BindAPI(a) && _egl.GetCurrentContext()) {
                current = true;
                break;
              }
            }
            if (current) {
              _egl.BindAPI(api);
            } else {
              _egl.ReleaseThread();
            }
          }

          bool createOn(EGLenum platform, void *native, std::string &error)
          {
            const EGLint track[] = { kEGLTrackReferencesKHR, 1, kEGLNone };
            _tracked = _egl.hasClientExtension("EGL_KHR_display_reference");
            _display = _egl.GetPlatformDisplayEXT(platform, native, _tracked ? track : nullptr);
            if (!_display || !_egl.Initialize(_display, nullptr, nullptr)) {
              error = "eglInitialize failed (EGL error " + std::to_string(_egl.GetError()) + ")";
              _display = nullptr;
              return false;
            }
            const char *ext = _egl.QueryString(_display, kEGLExtensions);
            if (!hasExtension(ext, "EGL_KHR_surfaceless_context")) {
              error = "EGL_KHR_surfaceless_context not supported";
              return false;
            }
            // desktop OpenGL; a surface type of 0: any config, as there is no surface
            const EGLint attribs[] = { kEGLRenderableType, kEGLOpenGLBit, kEGLSurfaceType, 0, kEGLNone };
            EGLConfig config = nullptr;
            EGLint n = 0;
            if (!_egl.BindAPI(kEGLOpenGLAPI) || !_egl.ChooseConfig(_display, attribs, &config, 1, &n) || n < 1) {
              error = "no desktop OpenGL EGL config";
              return false;
            }
            // no version or profile attribute: the compatibility profile of the highest version
            _context = _egl.CreateContext(_display, config, nullptr, nullptr);
            if (!_context) {
              error = "eglCreateContext failed (EGL error " + std::to_string(_egl.GetError()) + ")";
              return false;
            }
            return true;
          }

          EGLLibrary _egl;
          EGLDisplay _display = nullptr;
          EGLContext _context = nullptr;
          bool _tracked = false;
        };

        static bool loadEGL(const Hooks &hooks, EGLLibrary &egl, std::string &error)
        {
          bool ok = false;
          GPU::driverCall(hooks.driverCall, [&] { ok = egl.load(error); });
          return ok;
        }

        std::vector<int> eglRendererIds(const Hooks &hooks, Backend backend)
        {
          if (backend == Backend::EGLSurfaceless) {
            return { -1 };
          }
          std::vector<int> ids;
          EGLLibrary egl;
          std::string error;
          if (backend == Backend::EGLDevice && loadEGL(hooks, egl, error)) {
            for (int i = 0; i < static_cast<int>(egl.devices().size()); ++i) {
              ids.push_back(i);
            }
          }
          return ids;
        }

        std::unique_ptr<Context> eglCreateContext(const Hooks &hooks, Backend backend, int rendererId,
                                                  bool acceptSoftware, std::string &error)
        {
          EGLLibrary egl;
          if (!loadEGL(hooks, egl, error)) {
            return nullptr;
          }
          static const char *const kRefused = "a software renderer (EGL_MESA_device_software), refused "
                                              "(Hooks::acceptSoftware false)";
          if (backend == Backend::EGLSurfaceless || rendererId >= 0) {
            // (an explicit device: that one only; a flagged software one is refused before its
            // display and context are made)
            if (backend == Backend::EGLDevice && !acceptSoftware) {
              const std::vector<EGLDeviceEXT> devices = egl.devices();
              if (static_cast<size_t>(rendererId) < devices.size() && egl.softwareDevice(devices[rendererId])) {
                error = kRefused;
                return nullptr;
              }
            }
            std::unique_ptr<EGLBackendContext> context(new EGLBackendContext(hooks, egl));
            if (!context->create(backend, rendererId, rendererId, error)) {
              return nullptr;
            }
            return context;
          }
          // EGLDevice's default: the hardware devices in turn, then the software ones (GLVND lists
          // the devices of each vendor library in turn, Mesa's llvmpipe among them), up to the first
          // that gives a context; without acceptSoftware, no software one
          std::vector<bool> software;
          for (EGLDeviceEXT device : egl.devices()) {
            software.push_back(egl.softwareDevice(device));
          }
          if (software.empty()) {
            error = "no EGL device (EGL_EXT_platform_device)";
            return nullptr;
          }
          std::string errors;
          std::vector<std::string> skipped; // the devices before the one that gives a context, and why
          for (int device : defaultRendererOrder(software)) {
            std::string why;
            if (software[device] && !acceptSoftware) {
              why = kRefused;
            } else {
              std::unique_ptr<EGLBackendContext> context(new EGLBackendContext(hooks, egl));
              if (context->create(backend, device, device, why)) {
                if (acceptSoftware || !context->info().software) {
                  if (hooks.log) {
                    // (on success only: on failure, createContext() logs them all in its warning)
                    for (const std::string &s : skipped) {
                      hooks.log(LogLevel::Debug, "OpenGL: egl-device: default renderer: " + s);
                    }
                  }
                  return context;
                }
                why = context->info().renderer + " is a software renderer, refused (Hooks::acceptSoftware false)";
              }
            }
            skipped.push_back("device " + std::to_string(device) + ": " + why);
            errors += (errors.empty() ? "" : "; ") + skipped.back();
          }
          error = errors;
          return nullptr;
        }

      } // Detail
    } // OpenGL
  } // Host
} // OFX

#endif
