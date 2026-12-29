// Copyright OpenFX and contributors to the OpenFX project.
// SPDX-License-Identifier: BSD-3-Clause

// The CGL backend of ofxhOpenGLContext.h (macOS). The EGL backends are in ofxhOpenGLEGL.cpp, the
// WGL backend in ofxhOpenGLWGL.cpp.

#include "ofxhOpenGLContext.h"
#include "ofxhOpenGLFunctions.h"

#if defined(__APPLE__)

#ifndef GL_SILENCE_DEPRECATION
#define GL_SILENCE_DEPRECATION // OpenGL is deprecated on macOS, but still there
#endif
#include <OpenGL/OpenGL.h>
#include <dlfcn.h>

#include <cstdint>

namespace OFX {
  namespace Host {
    namespace OpenGL {
      namespace Detail {

        class CGLBackendContext : public Context {
        public:
          explicit CGLBackendContext(const Hooks &hooks)
            : Context(hooks)
            , _framework(dlopen("/System/Library/Frameworks/OpenGL.framework/OpenGL", RTLD_NOW | RTLD_LOCAL)) {}

          ~CGLBackendContext() override
          {
            driverCall([&] {
              if (_context) {
                CGLDestroyContext(_context);
              }
            });
            if (_framework) {
              dlclose(_framework);
            }
          }

          bool create(int rendererId, std::string &error)
          {
            bool software = false;
            CGLError err = kCGLNoError;
            driverCall([&] {
              // the legacy profile (OpenGL 2.1 and extensions): OFX plug-ins may use the
              // fixed-function pipeline, which the core profiles don't have
              CGLPixelFormatAttribute attribs[] = {
                kCGLPFAOpenGLProfile, (CGLPixelFormatAttribute)kCGLOGLPVersion_Legacy,
                kCGLPFAAllowOfflineRenderers,
                kCGLPFARendererID, (CGLPixelFormatAttribute)rendererId,
                (CGLPixelFormatAttribute)0
              };
              if (rendererId < 0) {
                attribs[3] = (CGLPixelFormatAttribute)0; // the default renderer
              }
              CGLPixelFormatObj pix = nullptr;
              GLint npix = 0;
              err = CGLChoosePixelFormat(attribs, &pix, &npix);
              if (err != kCGLNoError || !pix) {
                err = err != kCGLNoError ? err : kCGLBadPixelFormat;
                return;
              }
              GLint accelerated = 1;
              CGLDescribePixelFormat(pix, 0, kCGLPFAAccelerated, &accelerated);
              software = !accelerated;
              err = CGLCreateContext(pix, nullptr, &_context);
              CGLReleasePixelFormat(pix);
            });
            if (err != kCGLNoError || !_context) {
              error = std::string("CGL: ") + CGLErrorString(err);
              return false;
            }
            // the thread's current context (the host's, or one it holds), restored after
            std::function<void()> restore;
            bool current = false;
            driverCall([&] {
              restore = saveCurrentImpl();
              current = makeCurrentImpl();
            });
            bool ok = false;
            if (current) {
              // the renderer the context is on, as listed (CGLQueryRendererInfo): for the default
              // (-1), its id
              int listedId = -1;
              std::int64_t bytes = 0;
              driverCall([&] { listedRenderer(listedId, bytes); });
              ok = initialize(Backend::CGL, rendererId < 0 ? listedId : rendererId, software, &error);
              if (ok) {
                backendInfo().videoMemoryBytes = bytes;
              }
            } else {
              error = "CGLSetCurrentContext failed";
            }
            driverCall(restore);
            return ok;
          }

          void *nativeContext() const override { return _context; }

          /// the listed renderer (CGLQueryRendererInfo) of the context's current renderer
          /// (kCGLCPCurrentRendererID): its kCGLRPRendererID in id (-1 if none matches) and its
          /// video memory in bytes (kCGLRPVideoMemoryMegabytes, 0 if unknown)
          void listedRenderer(int &id, std::int64_t &bytes) const
          {
            id = -1;
            bytes = 0;
            GLint current = 0, n = 0;
            if (CGLGetParameter(_context, kCGLCPCurrentRendererID, &current) != kCGLNoError) {
              return;
            }
            CGLRendererInfoObj info = nullptr;
            if (CGLQueryRendererInfo(0xFFFFFFFF, &info, &n) != kCGLNoError || !info) {
              return;
            }
            for (GLint i = 0; i < n; ++i) {
              GLint rid = 0, mb = 0;
              if (CGLDescribeRenderer(info, i, kCGLRPRendererID, &rid) == kCGLNoError &&
                  (rid & kCGLRendererIDMatchingMask) == (current & kCGLRendererIDMatchingMask)) {
                id = rid;
                if (CGLDescribeRenderer(info, i, kCGLRPVideoMemoryMegabytes, &mb) == kCGLNoError) {
                  bytes = std::int64_t(1024) * 1024 * mb;
                }
                break;
              }
            }
            CGLDestroyRendererInfo(info);
          }

        protected:
          bool makeCurrentImpl() override { return CGLSetCurrentContext(_context) == kCGLNoError; }
          void doneCurrentImpl() override { CGLSetCurrentContext(nullptr); }
          std::function<void()> saveCurrentImpl() override
          {
            CGLContextObj previous = CGLGetCurrentContext();
            return [previous] { CGLSetCurrentContext(previous); };
          }

          ProcAddress backendProcAddress(const char *name) const override
          {
            return _framework ? reinterpret_cast<ProcAddress>(dlsym(_framework, name)) : nullptr;
          }

        private:
          void *_framework;
          CGLContextObj _context = nullptr;
        };

        std::vector<int> rendererIds(const Hooks &hooks, Backend backend)
        {
          std::vector<int> ids;
          if (backend != Backend::CGL) {
            return ids;
          }
          auto query = [&] {
            CGLRendererInfoObj info = nullptr;
            GLint n = 0;
            if (CGLQueryRendererInfo(0xFFFFFFFF, &info, &n) != kCGLNoError || !info) {
              return;
            }
            for (GLint i = 0; i < n; ++i) {
              GLint id = 0;
              if (CGLDescribeRenderer(info, i, kCGLRPRendererID, &id) == kCGLNoError) {
                ids.push_back(id);
              }
            }
            CGLDestroyRendererInfo(info);
          };
          GPU::driverCall(hooks.driverCall, query);
          return ids;
        }

        std::unique_ptr<Context> createBackendContext(const Hooks &hooks, Backend backend, int rendererId,
                                                      bool /*acceptSoftware: createContext() refuses once made*/,
                                                      std::string &error)
        {
          if (backend != Backend::CGL) {
            error = "not available on this platform";
            return nullptr;
          }
          std::unique_ptr<CGLBackendContext> context(new CGLBackendContext(hooks));
          if (!context->create(rendererId, error)) {
            return nullptr;
          }
          return context;
        }

      } // Detail
    } // OpenGL
  } // Host
} // OFX

#endif
