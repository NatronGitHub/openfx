// Copyright OpenFX and contributors to the OpenFX project.
// SPDX-License-Identifier: BSD-3-Clause

////////////////////////////////////////////////////////////////////////////////
/// openglRenderChecks: checks of openfx::HostSupportOpenGL (ofxhOpenGLContext.h,
/// ofxhOpenGLTexture.h, ofxhOpenGLRender.h), on hostDemo's host classes:
/// - without OpenGL: the backend names, the context pool (one key on two threads, a failing
///   factory) and CurrentContext (nesting, release(), one context per thread), on fake contexts;
/// - with an OpenGL context: the renderer list, the context restored by createContext(), a context
///   made current after the thread that created it ended (WGL: a new window), the calling
///   thread's EGL state released when an EGL context is destroyed and none is current, texture
///   upload and readback (all depths, RGBA, RGB and Alpha, padded and negative rowBytes, partial
///   rectangles), Alpha and RGB textures sampled as (0, 0, 0, a) and (r, g, b, 1), clear and render
///   target (RGB too), clear(floatBits) (a float texture holds the bits of a quiet NaN, its
///   payload included);
/// - with Examples/OpenGL (com.genarts:OpenGLSamplePlugin, from OFX_PLUGIN_PATH): OpenGL renders
///   in RenderSession compared with the input (RGBA and Alpha; the output in a depth of the
///   plug-in's kOfxOpenGLPropPixelDepth), kOfxActionOpenGLContextAttached and Detached (their
///   pairing, and the context really current when they are sent, also on two threads crosswise
///   and in a nested scope), one render action at a time per context (a fetch rendering on
///   another thread gets another context or none, and a render with the same key waits; a tile
///   render of the fetch (FetchRenderScope) that would switch an instance away from the reserved
///   context, or wait for an unmarked detach, fails instead of waiting; an unrelated render waits,
///   and marked renders wait for each other's switches, for first attaches and for the
///   Attached of an unmarked switch), the texture lifetime of clipFreeTexture, the cleanup of textures the plug-in didn't free, and
///   chooseRenderMode(); kOfxStatGLOutOfMemory and clipLoadTexture's kOfxStatErrMemory (the CPU
///   retry; also for an input larger than GL_MAX_TEXTURE_SIZE), clipLoadTexture with each explicit format and a region (and the formats it refuses),
///   the transform attached to an input image on its texture,
///   kOfxImageEffectPropOpenGLRenderSupported switched in kOfxActionInstanceChanged, and
///   flushResources (ContextPool::releaseIdle(), the suite's C boundary), and
///   ContextPool::trimUnclaimedTexturePools() on the contexts instances are attached to (also on
///   fake contexts);
/// - the outputs that stay on the GPU for the next render (ofxhGPUImage.h): RenderSession::keepOutput(),
///   what the next render gets (the texture or a copy, its pixels, no upload), readBack(), what can't
///   be kept, an image destroyed on any thread, with its context current there or not, lost or
///   destroyed, and the contexts that the pool lends then (acquireContext(), on fake contexts too);
///   and two renders of Examples/OpenGL in a chain;
/// - the renderer selection: a context on each renderer of listRenderers(), by its id;
///   defaultBackends()' order, EGLDevice's default device and the EGL devices it skips (checked
///   without OpenGL too), and Hooks::acceptSoftware false (no context on a software renderer).
/// Without an OpenGL context or the plug-in, those checks are skipped, unless OFXH_REQUIRE=1 (CI).
/// OFXH_OPENGL_BACKENDS: the backends to try, by name, comma-separated (default: defaultBackends()),
/// e.g. "glx" under an X server.
/// All these checks are functional (#362, part 1 of #361; #365, #368, #369, #370, #378, #527). The
/// checks and the pixel comparison are those of gpuRenderChecks.h.
/// Exits with 1 if a check fails.

#include <algorithm>
#include <atomic>
#include <chrono>
#include <cmath>
#include <cstddef>
#include <cstdint>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <functional>
#include <future>
#include <list>
#include <map>
#include <memory>
#include <mutex>
#include <optional>
#include <stdexcept>
#include <string>
#include <thread>
#include <vector>

#include "ofxCore.h"
#include "ofxImageEffect.h"
#include "ofxGPURender.h"
#include "ofxOpenGLRender.h"

#include "ofxhImageEffect.h"
#include "ofxhImageEffectAPI.h"
#include "ofxhOpenGLContext.h"
#include "ofxhOpenGLRender.h"
#include "ofxhOpenGLTexture.h"
#include "ofxhPluginCache.h"
#include "ofxhUtilities.h"
#include "hostDemoEffectInstance.h"
#include "hostDemoClipInstance.h"
#include "hostDemoHostDescriptor.h"
#include "gpuRenderChecks.h"
#ifdef OFX_EXTENSIONS_NUKE
#include "nuke/fnOfxExtensions.h"
#endif
#if defined(__APPLE__)
#include <OpenGL/OpenGL.h>
#elif defined(_WIN32)
#ifndef NOMINMAX
#define NOMINMAX
#endif
#ifndef WIN32_LEAN_AND_MEAN
#define WIN32_LEAN_AND_MEAN // without it, rpcndr.h defines small
#endif
#include <windows.h>
#else
#include <dlfcn.h>
#endif

using namespace OFX::Host;
namespace GL = OFX::Host::OpenGL;

using GPUChecks::check;
using GPUChecks::skip;

namespace {

  ////////////////////////////////////////////////////////////////////////////////
  // without OpenGL

  /// a context that is always made current, with no OpenGL
  class FakeContext : public GL::Context {
  public:
    std::atomic<int> made{ 0 }, done{ 0 }; ///< makeCurrentImpl() and doneCurrentImpl() calls
    std::atomic<int> saved{ 0 }, restored{ 0 }; ///< saveCurrentImpl() calls, and their restorers'
    std::atomic<bool> throwOnSave{ false };     ///< saveCurrentImpl() throws
    std::atomic<bool> fail{ false };       ///< makeCurrentImpl() fails on failThread
    std::thread::id failThread;
    std::function<void()> onMakeCurrent; ///< called by makeCurrentImpl() (set it while no thread uses it)
    FakeContext() : GL::Context(GL::Hooks()) {}
    void *nativeContext() const override { return nullptr; }
  protected:
    bool makeCurrentImpl() override
    {
      if (fail && std::this_thread::get_id() == failThread) {
        return false;
      }
      ++made;
      if (onMakeCurrent) {
        onMakeCurrent();
      }
      return true;
    }
    void doneCurrentImpl() override { ++done; }
    std::function<void()> saveCurrentImpl() override
    {
      if (throwOnSave) {
        throw std::runtime_error("saveCurrentImpl");
      }
      ++saved;
      return [this] { ++restored; };
    }
    GL::ProcAddress backendProcAddress(const char *) const override { return nullptr; }
  };

  /// ContextPool::trimUnclaimedTexturePools(), on fake contexts: from a thread that holds no
  /// context, each context lent to no render is made current on it and the saved context restored
  /// after (also when the save throws: then the context isn't made current); a context lent to a
  /// render is not made current; a context being trimmed can't be acquired by another thread, the
  /// others can (one at a time); each context is given back with its key; on a thread that holds
  /// a context, no other one is made current
  void checkTrimUnclaimed()
  {
    GL::ContextPool pool([] { return std::unique_ptr<GL::Context>(new FakeContext); }, 2);
    int a = 0, b = 0, x = 0;
    FakeContext *fa = static_cast<FakeContext *>(pool.acquire(&a));
    FakeContext *fb = static_cast<FakeContext *>(pool.acquire(&b));
    if (!fa || !fb) {
      check("trimUnclaimedTexturePools(): two fake contexts", false);
      return;
    }
    // another thread's tryAcquire() while the context is current on the trimming thread; a
    // context it gets is released at once
    const auto tryAcquireElsewhere = [&] {
      GL::Context *got = std::async(std::launch::async, [&] { return pool.tryAcquire(&x); }).get();
      if (got) {
        pool.release(&x);
      }
      return got;
    };
    pool.release(&a);
    const int madeA = fa->made, madeB = fb->made;
    GL::Context *gotDuringTrim = fa;
    fa->onMakeCurrent = [&] { gotDuringTrim = tryAcquireElsewhere(); };
    bool trimmed = true;
    std::thread([&] { trimmed = pool.trimUnclaimedTexturePools(); }).join();
    fa->onMakeCurrent = nullptr;
    check("trimUnclaimedTexturePools() from a thread without a context: the idle context made current once, the "
          "saved context restored; the one lent to b untouched; nothing to delete: false",
          !trimmed && fa->made == madeA + 1 && fa->saved == 1 && fa->restored == 1 && fb->made == madeB &&
            fb->saved == 0 && GL::heldContext() == nullptr);
    check("... while the idle context is current on the trimming thread, another thread's tryAcquire() can't get "
          "it (the other one is lent to b, the maximum is 2)", gotDuringTrim == nullptr);
    check("... and the idle context is back in the pool: acquire(a) gets it", pool.acquire(&a) == fa);
    pool.release(&a);
    pool.release(&b);

    // both idle: each one given back with its key (b's first, which the first idle slot would
    // not be)
    std::thread([&] { pool.trimUnclaimedTexturePools(); }).join();
    GL::Context *afterB = pool.acquire(&b);
    GL::Context *afterA = pool.acquire(&a);
    check("trimUnclaimedTexturePools(): each context given back with its key: acquire(b) gets b's, acquire(a) "
          "a's", afterB == fb && afterA == fa);
    pool.release(&a);
    pool.release(&b);

    // both idle: one at a time, so the other one can be acquired while the first is trimmed
    GL::Context *gotDuringA = nullptr, *gotDuringB = nullptr;
    fa->onMakeCurrent = [&] { gotDuringA = tryAcquireElsewhere(); };
    fb->onMakeCurrent = [&] { gotDuringB = tryAcquireElsewhere(); };
    std::thread([&] { pool.trimUnclaimedTexturePools(); }).join();
    fa->onMakeCurrent = nullptr;
    fb->onMakeCurrent = nullptr;
    check("trimUnclaimedTexturePools(): one context at a time: while one is trimmed, another thread's tryAcquire() "
          "gets the other one", gotDuringA == fb && gotDuringB == fa);

    fa->throwOnSave = true;
    fb->throwOnSave = true;
    const int madeA2 = fa->made;
    std::thread([&] { pool.trimUnclaimedTexturePools(); }).join();
    check("trimUnclaimedTexturePools(): a saveCurrentImpl() that throws: the context isn't made current, and the "
          "pool's contexts can still be acquired",
          fa->made == madeA2 && pool.acquire(&a) == fa && pool.acquire(&b) == fb);
    fa->throwOnSave = false;
    fb->throwOnSave = false;
    pool.release(&b);
    {
      GL::CurrentContext current(*fa);
      const int madeB2 = fb->made, savedB2 = fb->saved;
      check("trimUnclaimedTexturePools() on a thread that holds a context: no other context made current",
            current.ok() && !pool.trimUnclaimedTexturePools() && fb->made == madeB2 && fb->saved == savedB2 &&
              GL::heldContext() == fa);
    }
    pool.release(&a);
  }

  /// backendName() and backendFromName() (#362): every backend's name reads back, an unknown name
  /// is refused
  void checkBackendNames()
  {
    for (GL::Backend b : { GL::Backend::EGLSurfaceless, GL::Backend::EGLDevice, GL::Backend::CGL, GL::Backend::WGL,
                           GL::Backend::GLX }) {
      GL::Backend parsed = GL::Backend::CGL;
      check(std::string("backendFromName(backendName(") + GL::backendName(b) + "))",
            GL::backendFromName(GL::backendName(b), parsed) && parsed == b);
    }
    GL::Backend parsed;
    check("backendFromName(\"vulkan\") = false", !GL::backendFromName("vulkan", parsed));
  }

  /// defaultBackends(), in its order: on Linux and BSD the EGL devices first, then surfaceless EGL,
  /// then GLX, which needs an X server (Wayland without $DISPLAY: EGL); CGL on macOS, WGL on
  /// Windows. Checked on every platform, with or without OpenGL.
  void checkDefaultBackends()
  {
#if defined(__APPLE__)
    const std::vector<GL::Backend> expected = { GL::Backend::CGL };
#elif defined(_WIN32)
    const std::vector<GL::Backend> expected = { GL::Backend::WGL };
#else
    const std::vector<GL::Backend> expected = { GL::Backend::EGLDevice, GL::Backend::EGLSurfaceless, GL::Backend::GLX };
#endif
    check("defaultBackends(): the platform's backends, in the default order", GL::defaultBackends() == expected);
  }

  /// Detail::defaultRendererOrder(), the order in which EGLDevice's default (-1) tries the devices
  /// (EGL compiles only on Linux and BSD; the order is checked everywhere): the hardware ones, then
  /// the software ones, each in list order.
  void checkDefaultRendererOrder()
  {
    static const struct { std::vector<bool> software; std::vector<int> expected; } kCases[] = {
      { {}, {} },
      { { true }, { 0 } },
      { { false }, { 0 } },
      { { true, false }, { 1, 0 } },                    // Mesa's llvmpipe listed first: the GPU first
      { { false, true }, { 0, 1 } },
      { { false, false, true }, { 0, 1, 2 } },          // a GPU that fails: the next GPU, then llvmpipe
      { { true, false, true, false }, { 1, 3, 0, 2 } }
    };
    for (const auto &c : kCases) {
      std::string flags, order;
      for (bool software : c.software) {
        flags += software ? "s" : "h";
      }
      for (int i : c.expected) {
        order += (order.empty() ? "" : ", ") + std::to_string(i);
      }
      check("defaultRendererOrder(\"" + flags + "\") = {" + order + "}",
            GL::Detail::defaultRendererOrder(c.software) == c.expected);
    }
  }

  /// Detail::eglDeviceSkipped(), the EGL devices that EGLDevice skips before their display is
  /// initialized: another library's hardware DRM device while LIBGL_ALWAYS_SOFTWARE is true as
  /// Mesa reads it (Mesa's eglInitialize crashes on them); checked everywhere, as
  /// defaultRendererOrder()
  void checkEglDeviceSkipped()
  {
    static const char *const kMesaDRM = "EGL_EXT_device_drm EGL_EXT_device_drm_render_node "
                                        "EGL_EXT_device_query_name EGL_EXT_device_persistent_id";
    static const char *const kNVIDIA = "EGL_NV_device_cuda EGL_EXT_device_drm EGL_EXT_device_drm_render_node";
    static const char *const kSoftware = "EGL_MESA_device_software EGL_EXT_device_drm_render_node";
    static const struct { const char *extensions; const char *alwaysSoftware; bool skipped; } kCases[] = {
      { kMesaDRM, "1", true },        // Mesa's hardware device under LIBGL_ALWAYS_SOFTWARE: skipped
      { kMesaDRM, "true", true },
      { kMesaDRM, "TRUE", true },
      { kMesaDRM, "yes", true },
      { kMesaDRM, "y", true },
      { kMesaDRM, "t", true },
      { kMesaDRM, nullptr, false },   // unset
      { kMesaDRM, "", false },
      { kMesaDRM, "0", false },
      { kMesaDRM, "false", false },
      { kMesaDRM, "no", false },
      { kMesaDRM, "2", false },       // not a boolean for Mesa: its default, false
      { kNVIDIA, "1", false },        // NVIDIA's device ignores the variable
      { kNVIDIA, nullptr, false },
      { kSoftware, "1", false },      // llvmpipe
      { kSoftware, nullptr, false },
      { nullptr, "1", false }         // no extension string
    };
    for (const auto &c : kCases) {
      check(std::string("eglDeviceSkipped(\"") + (c.extensions ? c.extensions : "(null)") + "\", " +
              (c.alwaysSoftware ? "\"" + std::string(c.alwaysSoftware) + "\"" : "unset") + ") = " +
              (c.skipped ? "true" : "false"),
            GL::Detail::eglDeviceSkipped(c.extensions, c.alwaysSoftware) == c.skipped);
    }
  }

  /// the backends of the context checks: OFXH_OPENGL_BACKENDS, else defaultBackends()
  std::vector<GL::Backend> gBackends = GL::defaultBackends();

  bool parseBackends()
  {
    const char *env = std::getenv("OFXH_OPENGL_BACKENDS");
    if (!env || !*env) {
      return true;
    }
    std::vector<GL::Backend> backends;
    std::string list(env);
    for (size_t start = 0; start <= list.size();) {
      const size_t end = std::min(list.find(',', start), list.size());
      GL::Backend b;
      if (!GL::backendFromName(list.substr(start, end - start), b)) {
        std::printf("OFXH_OPENGL_BACKENDS: unknown backend \"%s\"\n", list.substr(start, end - start).c_str());
        return false;
      }
      backends.push_back(b);
      start = end + 1;
    }
    gBackends = backends;
    return true;
  }

  /// GL::ContextPool (#362, #368), on fake contexts: one context per render key, at most the
  /// maximum (a third key waits), abort and wake(), the context a key held last, a failing
  /// factory, one key on two threads during the creation, a transient factory failure
  void checkPool()
  {
    std::atomic<int> created(0);
    GL::ContextPool pool([&] { ++created; return std::unique_ptr<GL::Context>(new FakeContext); }, 2);
    int a = 0, b = 0, c = 0;
    GL::Context *ca = pool.acquire(&a);
    check("acquire(a): a context", ca != nullptr && created == 1);
    check("acquire(a) again: the same context (one context per render key)", pool.acquire(&a) == ca && created == 1);
    GL::Context *cb = pool.acquire(&b);
    check("acquire(b): another context", cb != nullptr && cb != ca && created == 2);

    // a third key waits: the maximum is 2
    std::atomic<bool> done(false);
    GL::Context *cc = nullptr;
    std::thread t([&] { cc = pool.acquire(&c); done = true; });
    std::this_thread::sleep_for(std::chrono::milliseconds(100));
    check("acquire(c) waits while both contexts are held", !done);
    pool.release(&a);
    std::this_thread::sleep_for(std::chrono::milliseconds(100));
    check("acquire(c) still waits: a holds its context twice", !done);
    pool.release(&a);
    t.join();
    check("acquire(c) gets a's context once a released it", done && cc == ca && created == 2 && pool.size() == 2);

    // abort: woken by wake(), the waiter checks its predicate
    std::atomic<bool> stop(false);
    GL::Context *aborted = ca;
    done = false;
    int d = 0;
    std::thread t2([&] { aborted = pool.acquire(&d, [&] { return stop.load(); }); done = true; });
    std::this_thread::sleep_for(std::chrono::milliseconds(100));
    check("acquire(d, abort) waits", !done);
    stop = true;
    pool.wake();
    t2.join();
    check("acquire(d, abort): nullptr once abort() is true and wake() is called", done && aborted == nullptr);

    // an idle context goes back to the key that held it last
    pool.release(&b);
    pool.release(&c);
    check("acquire(b) after both are idle: b's last context", pool.acquire(&b) == cb);
    pool.release(&b);

    GL::ContextPool failing([] { return std::unique_ptr<GL::Context>(); }, 2);
    check("acquire() with a failing factory and no context: nullptr", failing.acquire(&a) == nullptr);

    // one key on two threads while its context is created (tile threads of one render tree)
    {
      std::atomic<int> n(0);
      GL::ContextPool slow([&] {
        ++n;
        std::this_thread::sleep_for(std::chrono::milliseconds(200));
        return std::unique_ptr<GL::Context>(new FakeContext);
      }, 1);
      GL::Context *first = nullptr, *second = nullptr;
      std::thread t1([&] { first = slow.acquire(&a); });
      // (t1 is in the factory: t2 comes during the creation; at most 5 s, if acquire() doesn't
      // call the factory, which the next check reports)
      const auto until = std::chrono::steady_clock::now() + std::chrono::seconds(5);
      while (n.load() == 0 && std::chrono::steady_clock::now() < until) {
        std::this_thread::sleep_for(std::chrono::milliseconds(1));
      }
      check("one key on two threads during creation: the factory runs (within 5 s)", n.load() > 0);
      std::thread t2([&] { second = slow.acquire(&a); });
      t1.join();
      t2.join();
      check("one key on two threads during creation: the same context for both", first && first == second && n == 1);
      slow.release(&a);
      slow.release(&a);
      check("... and released twice, it is idle for another key", slow.acquire(&b) == first);
      slow.release(&b);
    }

    // a factory failure doesn't lower the maximum for good
    {
      std::atomic<int> calls(0);
      GL::ContextPool flaky([&] {
        return ++calls == 1 ? std::unique_ptr<GL::Context>() : std::unique_ptr<GL::Context>(new FakeContext);
      }, 2);
      check("a transient factory failure: nullptr", flaky.acquire(&a) == nullptr);
      GL::Context *f1 = flaky.acquire(&a), *f2 = flaky.acquire(&b);
      check("... then the factory is called again, up to the maximum", f1 && f2 && f1 != f2 && flaky.size() == 2);
      flaky.release(&a);
      flaky.release(&b);
    }
  }

  /// GL::CurrentContext (#362), on fake contexts: nesting on a thread, another thread waits until
  /// the context is released, release() and reacquire() of a nested scope, heldContext(), and a
  /// scope on a second context while the thread holds one is refused
  void checkCurrentContext()
  {
    FakeContext context;
    check("not current before a CurrentContext", !context.isCurrent());
    std::atomic<bool> released(false), otherWasCurrent(false), otherSawRelease(false);
    std::thread other;
    {
      GL::CurrentContext current(context);
      check("CurrentContext: ok and current", current.ok() && context.isCurrent());
      {
        GL::CurrentContext nested(context);
        check("nested CurrentContext on the same thread: ok", nested.ok() && context.isCurrent());
      }
      check("still current after the nested scope", context.isCurrent());
      other = std::thread([&] {
        check("not current on another thread", !context.isCurrent());
        GL::CurrentContext there(context); // waits for the main thread
        otherSawRelease = released.load();
        otherWasCurrent = there.ok() && context.isCurrent();
      });
      std::this_thread::sleep_for(std::chrono::milliseconds(100));
      released = true;
    }
    other.join();
    check("CurrentContext on another thread waits until the context is released", otherSawRelease && otherWasCurrent);
    check("not current after the scope", !context.isCurrent());

    // release() of a nested scope suspends the whole hold, reacquire() restores it
    {
      GL::CurrentContext outer(context);
      const int made = context.made, done = context.done;
      {
        GL::CurrentContext inner(context);
        inner.release();
        check("release() of a nested scope: not current, released by the backend",
              !context.isCurrent() && !inner.ok() && context.done == done + 1);
        bool tookIt = false;
        std::thread t([&] { GL::CurrentContext there(context); tookIt = there.ok(); });
        t.join();
        check("... another thread can then make it current", tookIt);
        check("reacquire(): current again", inner.reacquire() && inner.ok() && context.isCurrent());
      }
      check("the enclosing scope still holds it after the nested one", context.isCurrent() && context.made == made + 2);
      // and a suspended nested scope that ends gives the context back to the enclosing one
      {
        GL::CurrentContext inner(context);
        inner.release();
      }
      check("a nested scope that ends released: current again for the enclosing scope", context.isCurrent());
      FakeContext second;
      GL::CurrentContext refused(second);
      check("heldContext(): the context of the enclosing scope", GL::heldContext() == &context);
      check("a scope on a second context while the thread holds one: refused", !refused.ok() && !second.isCurrent() &&
            context.isCurrent() && second.made == 0);
    }
  }

  /// suspend(): the context is current nowhere but reserved to the render; a render nested on
  /// the thread uses it; another thread waits until the render ends; a scope of this thread on
  /// another context doesn't wait for it
  /// #362 (part 1 of #361).
  void checkSuspend()
  {
    FakeContext context, busyElsewhere;
    std::atomic<bool> otherGot(false), busyHeld(false), stop(false);
    std::thread holder([&] {
      GL::CurrentContext held(busyElsewhere);
      busyHeld = true;
      while (!stop) {
        std::this_thread::sleep_for(std::chrono::milliseconds(10));
      }
    });
    while (!busyHeld) {
      std::this_thread::sleep_for(std::chrono::milliseconds(10));
    }
    std::thread other;
    {
      GL::CurrentContext render(context);
      render.suspend();
      check("suspend(): current nowhere, reserved by this thread", !context.isCurrent() && GL::reservedContext() == &context &&
            GL::heldContext() == nullptr);
      other = std::thread([&] { GL::CurrentContext there(context); otherGot = there.ok(); });
      {
        GL::CurrentContext nested(context);
        check("a render nested on the thread uses the reserved context", nested.ok() && context.isCurrent());
      }
      check("after the nested render: current nowhere again, still reserved", !context.isCurrent() && GL::reservedContext() == &context);
      {
        GL::CurrentContext second(busyElsewhere);
        check("a scope on another context, held by another thread, fails at once while this thread reserves one", !second.ok());
      }
      std::this_thread::sleep_for(std::chrono::milliseconds(100));
      check("another thread waits while the render is suspended", !otherGot);
      check("resume(): current again", render.resume() && render.ok() && GL::reservedContext() == nullptr);
    }
    other.join();
    check("... and the other thread gets it once the render ends", otherGot);
    stop = true;
    holder.join();

    // nested reservations: c1 suspended, a nested render on c2 suspends and resumes c2, then a
    // scope on c1 again (it would wait for its own thread's reservation if c2's resume() forgot
    // c1's); and the pool's acquire() from a thread that reserves a context doesn't wait
    std::atomic<bool> finished(false);
    std::thread watchdog([&] {
      for (int i = 0; i < 200 && !finished; ++i) {
        std::this_thread::sleep_for(std::chrono::milliseconds(50));
      }
      if (!finished) {
        check("nested reservations on two contexts: no deadlock (10 s)", false);
        std::fflush(stdout);
        std::_Exit(1);
      }
    });
    {
      FakeContext c1, c2;
      GL::ContextPool pool([] { return std::unique_ptr<GL::Context>(new FakeContext); }, 1);
      int k1 = 0, k2 = 0;
      GL::ContextPool::Lease lease(pool, &k1); // the pool's only context
      GL::CurrentContext r1(c1);
      r1.suspend();
      {
        GL::CurrentContext r2(c2);
        check("a nested render on another, free context while c1 is reserved", r2.ok());
        r2.suspend();
        check("... its suspend(): c2 is the innermost reservation", GL::reservedContext() == &c2);
        check("... its resume(): c1 is reserved again", r2.resume() && GL::reservedContext() == &c1);
      }
      {
        GL::CurrentContext again(c1);
        check("a scope on c1 after the nested c2 render: uses this thread's reservation", again.ok() && c1.isCurrent());
      }
      check("ContextPool::acquire() from a thread that reserves a context: nullptr at once (no context free)",
            pool.acquire(&k2) == nullptr);
      check("resume() of c1", r1.resume() && r1.ok() && GL::reservedContext() == nullptr);
    }
    // a nested render's resume() fails while the outer render still reserves the context: the
    // nested scopes' claims are given back, so the context is free once the outer render ends.
    // Natron's case: the nested render's own scope suspends; deeper: a scope nested in it does.
    for (int deeper = 0; deeper < 2; ++deeper) {
      FakeContext c1;
      c1.failThread = std::this_thread::get_id();
      const std::string what = deeper ? " (a scope nested in the nested render suspends)" : "";
      {
        GL::CurrentContext outer(c1);
        outer.suspend();
        {
          GL::CurrentContext nested(c1); // on the reserved context
          auto failResume = [&](GL::CurrentContext &suspending) { // (the innermost scope)
            suspending.suspend();
            c1.fail = true;
            check("a nested render's failed resume()" + what, !suspending.resume());
            c1.fail = false;
          };
          if (deeper) {
            GL::CurrentContext inner(c1);
            failResume(inner);
          } else {
            failResume(nested);
          }
        }
        check("... then the outer render resumes" + what, outer.resume() && outer.ok());
      }
      std::atomic<bool> got(false);
      std::thread t([&] { GL::CurrentContext there(c1); got = there.ok(); });
      t.join();
      check("... and once it ends, another thread gets the context" + what, got);
    }
    // lost twice (the nested render's resume() fails, then the outer one's), and lost then
    // thrown (as loadTexture() around a throwing getImage(): resume() fails, the exception goes
    // on): the context is free once the outer render ends
    for (int thrown = 0; thrown < 2; ++thrown) {
      FakeContext c1;
      c1.failThread = std::this_thread::get_id();
      const std::string what = thrown ? "lost, then thrown" : "lost twice";
      bool outerResumed = true, caught = !thrown;
      {
        GL::CurrentContext outer(c1);
        outer.suspend();
        {
          GL::CurrentContext nested(c1);
          nested.suspend();
          c1.fail = true;
          if (thrown) {
            try {
              try {
                throw std::runtime_error("getImage");
              } catch (...) {
                nested.resume(); // fails
                throw;
              }
            } catch (const std::runtime_error &) {
              caught = true;
            }
          } else {
            nested.resume(); // fails
          }
        }
        if (!thrown) {
          outerResumed = outer.resume(); // fails too (c1.fail)
        }
        c1.fail = false;
        if (thrown) {
          outerResumed = outer.resume();
        }
      }
      std::atomic<bool> got(false);
      std::thread t([&] { GL::CurrentContext there(c1); got = there.ok(); });
      t.join();
      check(what + ": " + (thrown ? "the exception goes on, the outer render resumes," : "both resume() fail,") +
            " and another thread then gets the context", (thrown ? outerResumed : !outerResumed) && caught && got);
    }
    finished = true;
    watchdog.join();
  }

  /// A reacquire() that fails (e.g. a lost context) loses the thread's hold: the enclosing scope
  /// isn't ok() any more, and its end must leave alone the context another thread holds then.
  /// #362.
  void checkLostHold()
  {
    FakeContext context;
    context.failThread = std::this_thread::get_id();
    std::atomic<int> stage(0);
    std::atomic<bool> thirdGot(false);
    std::thread second;
    {
      GL::CurrentContext outer(context);
      {
        GL::CurrentContext inner(context);
        inner.release();
        context.fail = true;
        check("a failing reacquire(): false", !inner.reacquire() && !inner.ok());
      } // (its destructor's reacquire() fails too)
      check("... the enclosing scope isn't ok() any more", !outer.ok() && !context.isCurrent() && GL::heldContext() == nullptr);
      second = std::thread([&] {
        GL::CurrentContext held(context);
        stage = 1;
        while (stage < 2) {
          std::this_thread::sleep_for(std::chrono::milliseconds(10));
        }
      });
      while (stage < 1) {
        std::this_thread::sleep_for(std::chrono::milliseconds(10));
      }
    } // the enclosing scope ends while the second thread holds the context
    std::thread third([&] { GL::CurrentContext there(context); thirdGot = there.ok(); });
    std::this_thread::sleep_for(std::chrono::milliseconds(100));
    check("... and its end leaves the other thread's hold alone: a third thread waits", !thirdGot);
    stage = 2;
    second.join();
    third.join();
    check("... until the second thread releases it", thirdGot);
  }

  ////////////////////////////////////////////////////////////////////////////////
  // with an OpenGL context: textures

  typedef unsigned char GLboolean_;
  typedef GLboolean_ (OFXH_GLAPIENTRY *IsTextureFn)(unsigned int);
  typedef void (OFXH_GLAPIENTRY *ClearColorFn)(float, float, float, float);
  typedef void (OFXH_GLAPIENTRY *ClearFn)(unsigned int);
  typedef void (OFXH_GLAPIENTRY *EnumFn)(unsigned int);
  typedef void (OFXH_GLAPIENTRY *BindTextureFn)(unsigned int, unsigned int);
  typedef void (OFXH_GLAPIENTRY *TexEnviFn)(unsigned int, unsigned int, int);
  typedef void (OFXH_GLAPIENTRY *VoidFn)();
  typedef void (OFXH_GLAPIENTRY *Float2Fn)(float, float);
  typedef void (OFXH_GLAPIENTRY *ViewportFn)(int, int, int, int);

  /// the native context current on this thread (nullptr if none)
  void *currentNativeContext()
  {
#if defined(__APPLE__)
    return CGLGetCurrentContext();
#elif !defined(_WIN32)
    // (EGL or GLX, whichever the backend loaded: RTLD_NOLOAD)
    typedef void *(*GetCurrentContextFn)();
    const auto load = [](const char *library, const char *name) {
      void *h = dlopen(library, RTLD_NOW | RTLD_NOLOAD);
      return h ? reinterpret_cast<GetCurrentContextFn>(dlsym(h, name)) : nullptr;
    };
    void *current = nullptr;
    if (GetCurrentContextFn egl = load("libEGL.so.1", "eglGetCurrentContext")) {
      current = egl();
    }
    if (!current) {
      if (GetCurrentContextFn glx = load("libGL.so.1", "glXGetCurrentContext")) {
        current = glx();
      }
    }
    return current;
#else
    return wglGetCurrentContext();
#endif
  }

  /// createContext() loads the OpenGL functions through the host's Hooks::driverCall: the
  /// host's getProcAddress (forwarding to loader's) runs inside its driverCall, which never nests
  /// ("Drivers may raise floating-point exceptions: a host that unmasks them masks them here",
  /// ofxhOpenGLContext.h).
  /// #395.
  void checkLoaderInsideDriverCall(const GL::Context &loader)
  {
    int depth = 0, calls = 0, outside = 0, nested = 0;
    GL::Hooks h;
    h.driverCall = [&](const std::function<void()> &call) {
      nested += depth > 0;
      ++depth;
      call();
      --depth;
    };
    h.getProcAddress = [&](const char *name) {
      ++calls;
      outside += depth == 0;
      return loader.getProcAddress(name);
    };
    const std::unique_ptr<GL::Context> c = GL::createContext(h, { loader.info().backend }, loader.info().id);
    check("createContext(): the host's getProcAddress runs inside its driverCall (" + std::to_string(calls) +
            " calls, " + std::to_string(outside) + " outside), which doesn't nest (" + std::to_string(nested) + ")",
          c && calls > 0 && outside == 0 && nested == 0);
  }

  /// listRenderers(): each renderer is selectable by its id, createContext(backends, id); an
  /// unknown id gives no context
  /// #369.
  void checkRendererSelection(const GL::Hooks &hooks, const std::vector<GL::RendererInfo> &renderers)
  {
    for (const GL::RendererInfo &r : renderers) {
      std::unique_ptr<GL::Context> c = GL::createContext(hooks, { r.backend }, r.id);
      check(std::string("createContext(") + GL::backendName(r.backend) + ", renderer " + std::to_string(r.id) +
              "): that renderer (" + r.renderer + ")",
            c && c->info().backend == r.backend && c->info().id == r.id && c->info().renderer == r.renderer);
    }
    if (!renderers.empty()) {
      std::string error;
      check("createContext() on an unknown renderer id: none, with an error",
            GL::createContext(hooks, { renderers.front().backend }, 1 << 30, &error) == nullptr && !error.empty());
    }
  }

  /// GLX without an X server (a Wayland session without Xwayland, or a headless machine): an explicit
  /// createContext({ GLX }) without $DISPLAY gives no context, with "no X display" (the default
  /// backends then use EGL). Linux and BSD, run only when DISPLAY is unset (not under xvfb-run).
  void checkGLXWithoutDisplay()
  {
#if !defined(__APPLE__) && !defined(_WIN32)
    const char *display = std::getenv("DISPLAY");
    if (display && *display) {
      std::printf("  (DISPLAY is set: the GLX check without an X display doesn't apply)\n");
      return;
    }
    std::string error;
    // (or libGL or libX11 "not found": then GLX can't run at all)
    const bool none = GL::createContext(GL::Hooks(), { GL::Backend::GLX }, -1, &error) == nullptr;
    check("createContext({ GLX }) without DISPLAY: none, \"no X display\" (" + error + ")",
          none && (error.find("no X display") != std::string::npos || error.find("not found") != std::string::npos));
#endif
  }

  /// Hooks::acceptSoftware false (a GUI host's choice of GPU rendering): createContext() on each
  /// listed renderer gives a context iff it isn't software, else none with an error and a warning
  /// through hooks.log; a flagged software EGL device is refused before its context is made. On the
  /// default backends, the context is an EGL device's if one is listed (the order); each backend's
  /// default context reports its listed id (EGL device and CGL: the one chosen, >= 0); the default
  /// EGL device is a hardware one if one is listed (Detail::defaultRendererOrder(); meaningful on a
  /// machine with an NVIDIA EGL device and Mesa's llvmpipe). A ContextPool on such a factory lends
  /// a context iff createContext() gives one (else nullptr: the host renders on the CPU);
  /// listRenderers() still lists the software renderers, flagged. Deterministic for a machine's
  /// renderers: on a machine without a GPU (CI's llvmpipe), every refusal case runs and the pool
  /// lends nothing.
  void checkSoftwareRefused(const std::vector<GL::RendererInfo> &renderers)
  {
    int warnings = 0;
    GL::Hooks refusing;
    refusing.acceptSoftware = false;
    refusing.log = [&](OFX::Host::LogLevel level, const std::string &message) {
      warnings += level == OFX::Host::LogLevel::Warning && message.find("software renderer") != std::string::npos;
    };
    for (const GL::RendererInfo &r : renderers) {
      const std::string name =
        std::string(GL::backendName(r.backend)) + " " + std::to_string(r.id) + " (" + r.renderer + ")";
      std::string error;
      const int before = warnings;
      std::unique_ptr<GL::Context> c = GL::createContext(refusing, { r.backend }, r.id, &error);
      if (r.software) {
        check("acceptSoftware false: no context on the software renderer " + name + ", an error and a warning",
              !c && error.find("software renderer") != std::string::npos && warnings == before + 1);
      } else {
        check("acceptSoftware false: a context on the hardware renderer " + name, c && !c->info().software);
      }
    }
    // an EGL device flagged software (EGL_MESA_device_software: Mesa's llvmpipe, as on CI) is refused
    // before its context is made: no OpenGL function is loaded (Hooks::getProcAddress)
    for (const GL::RendererInfo &r : renderers) {
      if (r.backend != GL::Backend::EGLDevice || !r.software) {
        continue;
      }
      int loads = 0;
      GL::Hooks counting;
      counting.acceptSoftware = false;
      counting.getProcAddress = [&](const char *) -> GL::ProcAddress { ++loads; return nullptr; };
      std::string error;
      const bool none = GL::createContext(counting, { r.backend }, r.id, &error) == nullptr;
      const bool flagged = error.find("EGL_MESA_device_software") != std::string::npos;
      check("acceptSoftware false: the software EGL device " + std::to_string(r.id) +
              (flagged ? ", flagged, refused before its context (no function loaded)"
                       : ", not flagged: refused"),
            none && (!flagged || loads == 0));
    }
    // EGLDevice first in defaultBackends(), and its default device a hardware one if any (CI's
    // runners list Mesa's llvmpipe device only; with an NVIDIA device and llvmpipe, NVIDIA's)
    const auto eglDevice = [&](bool hardware) {
      return std::any_of(renderers.begin(), renderers.end(), [&](const GL::RendererInfo &r) {
        return r.backend == GL::Backend::EGLDevice && (!hardware || !r.software);
      });
    };
    if (gBackends == GL::defaultBackends() && eglDevice(false)) {
      std::unique_ptr<GL::Context> c = GL::createContext(GL::Hooks(), gBackends);
      check("createContext() on the default backends: an EGL device first",
            c && c->info().backend == GL::Backend::EGLDevice);
    }
    // the default context of each backend reports the renderer it is on, a listed id (WGL with a
    // GPU choice: -1, its default can't be told; Windows CI's Mesa has none, -1 is then listed)
    for (GL::Backend b : gBackends) {
      std::vector<int> ids;
      for (const GL::RendererInfo &r : renderers) {
        if (r.backend == b) {
          ids.push_back(r.id);
        }
      }
      if (ids.empty()) {
        continue; // (no renderer on b here)
      }
      std::unique_ptr<GL::Context> c = GL::createContext(GL::Hooks(), { b });
      const int id = c ? c->info().id : -2;
      const bool listed = std::find(ids.begin(), ids.end(), id) != ids.end();
      check(std::string("the default context of ") + GL::backendName(b) + ": info().id " + std::to_string(id) +
              ", a listed id",
            c && (listed || (b == GL::Backend::WGL && id == -1)) &&
              (b != GL::Backend::EGLDevice && b != GL::Backend::CGL ? true : id >= 0));
    }
    if (eglDevice(true)) {
      std::unique_ptr<GL::Context> c = GL::createContext(GL::Hooks(), { GL::Backend::EGLDevice });
      check("the default EGL device is a hardware one when there is one", c && !c->info().software);
      c = GL::createContext(refusing, { GL::Backend::EGLDevice });
      check("acceptSoftware false: a context on the default EGL device, a hardware one", c && !c->info().software);
    }
    const bool any = GL::createContext(refusing, gBackends) != nullptr;
    GL::ContextPool pool([refusing] { return GL::createContext(refusing, gBackends); }, 1);
    {
      GL::ContextPool::Lease lease(pool, &pool);
      check(std::string("acceptSoftware false: a pool lends a context iff createContext() makes one (") +
              (any ? "yes" : "no") + ")",
            (lease.context() != nullptr) == any && (!lease.context() || !lease.context()->info().software));
    }
    const std::vector<GL::RendererInfo> listed = GL::listRenderers(refusing, gBackends);
    bool same = listed.size() == renderers.size();
    for (size_t i = 0; same && i < listed.size(); ++i) {
      same = listed[i].backend == renderers[i].backend && listed[i].id == renderers[i].id &&
             listed[i].software == renderers[i].software;
    }
    check("acceptSoftware false: listRenderers() still lists the software renderers, flagged", same);
  }

  /// The thread that created a context ends (#365; WGL: Windows destroys the creator's window,
  /// and the context gets a window on the thread that makes it current), in two cases:
  /// - before any other thread made the context current: it is then current on this thread;
  /// - while another thread has the context current: that thread still renders with it, and the
  ///   context is then made current again on a third thread.
  /// #365.
  void checkCreatorThreadEnds(const GL::Hooks &hooks)
  {
    {
      std::unique_ptr<GL::Context> orphan;
      std::thread([&] { orphan = GL::createContext(hooks, gBackends); }).join();
      check("a context created on a thread that ended", orphan != nullptr);
      if (orphan) {
        typedef const unsigned char *(OFXH_GLAPIENTRY *GetStringFn)(unsigned int);
        GL::CurrentContext current(*orphan);
        const GetStringFn getString = reinterpret_cast<GetStringFn>(orphan->getProcAddress("glGetString"));
        check("that context: current on another thread", current.ok() && currentNativeContext() == orphan->nativeContext() &&
              getString && getString(0x1F02 /* GL_VERSION */) != nullptr);
      }
    }
    typedef unsigned int (OFXH_GLAPIENTRY *GetErrorFn)();
    typedef void (OFXH_GLAPIENTRY *ClearColorFn)(float, float, float, float);
    // renders with the context current on this thread: a clear of a texture as the render
    // target, read back (the same on every backend; no window's default framebuffer)
    auto renders = [](GL::Context &context) {
      const auto getError = reinterpret_cast<GetErrorFn>(context.getProcAddress("glGetError"));
      const auto clearColor = reinterpret_cast<ClearColorFn>(context.getProcAddress("glClearColor"));
      typedef void (OFXH_GLAPIENTRY *ClearFn)(unsigned int);
      const auto clear = reinterpret_cast<ClearFn>(context.getProcAddress("glClear"));
      if (!getError || !clearColor || !clear) {
        return false;
      }
      try {
        const OfxRectI one = { 0, 0, 1, 1 };
        GL::Texture texture(context, one, GL::PixelDepth::Byte, GL::Components::RGBA);
        texture.bindAsRenderTarget();
        clearColor(1.f, 0.f, 0.f, 1.f);
        clear(0x4000 /* GL_COLOR_BUFFER_BIT */);
        unsigned char pixel[4] = { 0, 0, 0, 0 };
        GL::ImageRect rect;
        rect.data = pixel;
        rect.bounds = one;
        rect.rowBytes = 4;
        rect.depth = GL::PixelDepth::Byte;
        rect.components = GL::Components::RGBA;
        texture.readback(rect);
        return getError() == 0 && pixel[0] == 255 && pixel[1] == 0 && pixel[3] == 255;
      } catch (const std::exception &) {
        return false;
      }
    };
    std::unique_ptr<GL::Context> context;
    std::promise<void> created, held;
    std::future<void> createdFuture = created.get_future(), heldFuture = held.get_future();
    std::thread creator([&] {
      context = GL::createContext(hooks, gBackends);
      created.set_value();
      heldFuture.wait();
    });
    createdFuture.wait();
    bool currentBefore = false, rendersAfter = false;
    std::thread holder([&] {
      if (!context) {
        held.set_value();
        return;
      }
      GL::CurrentContext current(*context);
      currentBefore = current.ok() && currentNativeContext() == context->nativeContext();
      held.set_value();
      creator.join(); // the creator ends while this thread has the context current
      rendersAfter = current.ok() && currentNativeContext() == context->nativeContext() && renders(*context);
    });
    holder.join();
    if (creator.joinable()) {
      creator.join();
    }
    check("the creator thread ends while another thread has the context current: a context", context != nullptr);
    if (!context) {
      return;
    }
    check("... current on the other thread", currentBefore);
    check("... which still renders with it after the creator ended", rendersAfter);
    GL::CurrentContext again(*context);
    check("... and the context is made current again on a third thread, and renders", again.ok() &&
          currentNativeContext() == context->nativeContext() && renders(*context));
  }

  /// EGL: destroying a context releases the calling thread's EGL state (eglReleaseThread, EGL 1.5
  /// section 3.12), unless an EGL context is current there. On a new thread, whose bound rendering
  /// API is the initial one (EGL_OPENGL_ES_API, or EGL_NONE without OpenGL ES; EGL 1.5 section 3.7):
  /// - a context destroyed while the thread holds another one, with EGL_OPENGL_API bound (as
  ///   CurrentContext leaves it), then another with EGL_OPENGL_ES_API bound (where OpenGL ES is
  ///   supported): the held one stays current, and the bound API stays;
  /// - once the last context is destroyed: the API is the initial one again ("The current
  ///   rendering API is reset to its value at thread initialization", eglReleaseThread), the
  ///   visible part of the released state and the part that proves the release (no context is
  ///   current with or without it);
  /// - the thread then makes a new context current, and renders with it (its state is allocated
  ///   again).
  /// Linux and BSD, on an EGL backend; skipped if libEGL.so.1 isn't the loaded libEGL.
  void checkEGLThreadRelease(const GL::Hooks &hooks, const GL::Context &model)
  {
#if !defined(__APPLE__) && !defined(_WIN32)
    if (model.info().backend != GL::Backend::EGLDevice && model.info().backend != GL::Backend::EGLSurfaceless) {
      std::printf("  (not an EGL context: the EGL thread-release check doesn't apply)\n");
      return;
    }
    typedef unsigned int (*QueryAPIFn)();
    typedef unsigned int (*BindAPIFn)(unsigned int);
    void *h = dlopen("libEGL.so.1", RTLD_NOW | RTLD_NOLOAD);
    const QueryAPIFn queryAPI = h ? reinterpret_cast<QueryAPIFn>(dlsym(h, "eglQueryAPI")) : nullptr;
    const BindAPIFn bindAPI = h ? reinterpret_cast<BindAPIFn>(dlsym(h, "eglBindAPI")) : nullptr;
    if (!queryAPI || !bindAPI) {
      // (the backend's libEGL.so fallback)
      std::printf("  (libEGL.so.1 isn't the loaded libEGL: the EGL thread-release check doesn't apply)\n");
      return;
    }
    const unsigned int kOpenGLAPI = 0x30A2, kOpenGLESAPI = 0x30A0;
    const std::vector<GL::Backend> backend = { model.info().backend };
    const int id = model.info().id;
    std::thread([&] {
      const unsigned int initial = queryAPI();
      std::unique_ptr<GL::Context> kept = GL::createContext(hooks, backend, id);
      std::unique_ptr<GL::Context> destroyedGL = GL::createContext(hooks, backend, id);
      std::unique_ptr<GL::Context> destroyedES = GL::createContext(hooks, backend, id);
      check("EGL thread release: three contexts", kept && destroyedGL && destroyedES);
      if (!kept || !destroyedGL || !destroyedES) {
        return;
      }
      {
        GL::CurrentContext current(*kept);
        // EGL_OPENGL_API bound, as CurrentContext leaves it
        destroyedGL.reset();
        check("a context destroyed while the thread holds another, OpenGL bound: that one stays current, "
                "and OpenGL bound",
              current.ok() && currentNativeContext() == kept->nativeContext() && queryAPI() == kOpenGLAPI);
        // (OpenGL ES bound while an OpenGL context is current: EGL 1.5 section 3.7, footnote 17)
        if (bindAPI(kOpenGLESAPI)) {
          destroyedES.reset();
          check("a context destroyed while the thread holds another, OpenGL ES bound: that one stays "
                  "current, and OpenGL ES bound",
                current.ok() && currentNativeContext() == kept->nativeContext() && queryAPI() == kOpenGLESAPI);
          bindAPI(kOpenGLAPI); // (so that the reset to the initial API shows)
        } else {
          std::printf("  (no OpenGL ES in this libEGL: the OpenGL ES part of the EGL thread-release check "
                      "doesn't apply)\n");
          destroyedES.reset();
        }
      }
      check("EGL_OPENGL_API bound before the last context is destroyed", queryAPI() == kOpenGLAPI);
      kept.reset();
      check("the last context destroyed, none current: the thread's EGL state released (the initial "
              "API again; no context current)",
            currentNativeContext() == nullptr && initial != kOpenGLAPI && queryAPI() == initial);
      std::unique_ptr<GL::Context> after = GL::createContext(hooks, backend, id);
      bool rendered = false;
      if (after) {
        typedef void (OFXH_GLAPIENTRY *ClearFn)(unsigned int);
        typedef unsigned int (OFXH_GLAPIENTRY *GetErrorFn)();
        GL::CurrentContext current(*after);
        const auto clear = reinterpret_cast<ClearFn>(after->getProcAddress("glClear"));
        const auto getError = reinterpret_cast<GetErrorFn>(after->getProcAddress("glGetError"));
        if (current.ok() && clear && getError && currentNativeContext() == after->nativeContext()) {
          const OfxRectI one = { 0, 0, 1, 1 };
          GL::Texture texture(*after, one, GL::PixelDepth::Byte, GL::Components::RGBA);
          texture.bindAsRenderTarget();
          clear(0x4000 /* GL_COLOR_BUFFER_BIT */);
          rendered = getError() == 0;
        }
      }
      check("after the release: a new context, current on the thread, renders", rendered);
    }).join();
#else
    (void)hooks;
    (void)model;
#endif
  }

  /// an image rectangle with its own memory; rowBytes: the pixel size times the width plus pad
  /// pixels, negative if flipped (rows top-down in memory)
  struct TestImage {
    std::vector<unsigned char> memory;
    GL::ImageRect rect;
    TestImage(const OfxRectI &bounds, GL::PixelDepth depth, GL::Components comps, int pad, bool flipped)
    {
      const int ps = GL::bytesPerPixel(depth, comps);
      const int stride = (bounds.x2 - bounds.x1 + pad) * ps;
      const int h = bounds.y2 - bounds.y1;
      memory.assign(static_cast<size_t>(stride) * h, 0xCD);
      rect.bounds = bounds;
      rect.depth = depth;
      rect.components = comps;
      rect.rowBytes = flipped ? -stride : stride;
      rect.data = flipped ? memory.data() + static_cast<size_t>(stride) * (h - 1) : memory.data();
    }
    unsigned char *pixel(int x, int y) const
    {
      return static_cast<unsigned char *>(rect.data) + static_cast<ptrdiff_t>(y - rect.bounds.y1) * rect.rowBytes +
        static_cast<ptrdiff_t>(x - rect.bounds.x1) * GL::bytesPerPixel(rect.depth, rect.components);
    }
    int nComps() const { return GL::componentCount(rect.components); }
    /// component c of (x, y) as a float (byte /255, short /65535)
    float get(int x, int y, int c) const
    {
      const unsigned char *p = pixel(x, y);
      switch (rect.depth) {
      case GL::PixelDepth::Byte: return p[c] / 255.f;
      case GL::PixelDepth::Short: { unsigned short v; std::memcpy(&v, p + 2 * c, 2); return v / 65535.f; }
      case GL::PixelDepth::Float: { float v; std::memcpy(&v, p + 4 * c, 4); return v; }
      default: return NAN;
      }
    }
    /// the value fill() gives (x, y, c): k/255 with k < 256
    static float pattern(int x, int y, int c) { return ((x * 7 + y * 13 + c * 31) & 255) / 255.f; }
    void fill()
    {
      for (int y = rect.bounds.y1; y < rect.bounds.y2; ++y) {
        for (int x = rect.bounds.x1; x < rect.bounds.x2; ++x) {
          unsigned char *p = pixel(x, y);
          for (int c = 0; c < nComps(); ++c) {
            const int k = (x * 7 + y * 13 + c * 31) & 255;
            if (rect.depth == GL::PixelDepth::Byte) {
              p[c] = static_cast<unsigned char>(k);
            } else if (rect.depth == GL::PixelDepth::Short) {
              const unsigned short v = static_cast<unsigned short>(k * 257);
              std::memcpy(p + 2 * c, &v, 2);
            } else {
              const float v = k / 255.f;
              std::memcpy(p + 4 * c, &v, 4);
            }
          }
        }
      }
    }
  };

  const char *depthName(GL::PixelDepth d) { return GL::pixelDepthToOfx(d); }

  /// GL::Texture (#362): upload and readback at every depth and components,
  /// padded and negative rowBytes, partial rectangles; Alpha sampled as (0, 0, 0, a); the render
  /// target; ~Texture deletes it
  void checkTextures(GL::Context &context)
  {
    const IsTextureFn isTexture = reinterpret_cast<IsTextureFn>(context.getProcAddress("glIsTexture"));
    check("glIsTexture", isTexture != nullptr);
    const OfxRectI bounds = { -3, 5, 13, 12 };
    // the CPU depths of HostSupport images (half textures from float images)
    const GL::PixelDepth cpuDepths[] = { GL::PixelDepth::Byte, GL::PixelDepth::Short, GL::PixelDepth::Float, GL::PixelDepth::Float };
    const GL::PixelDepth texDepths[] = { GL::PixelDepth::Byte, GL::PixelDepth::Short, GL::PixelDepth::Float, GL::PixelDepth::Half };
    for (int i = 0; i < 4; ++i) {
      for (GL::Components comps : { GL::Components::RGBA, GL::Components::RGB, GL::Components::Alpha }) {
        for (bool flipped : { false, true }) {
          const std::string what = std::string(depthName(texDepths[i])) + " texture from " + depthName(cpuDepths[i]) + " " +
            GL::componentsToOfx(comps) + (flipped ? ", negative rowBytes" : ", padded rowBytes");
          try {
            TestImage src(bounds, cpuDepths[i], comps, 3, flipped);
            src.fill();
            GL::Texture texture(context, bounds, texDepths[i], comps);
            texture.upload(src.rect);
            TestImage dst(bounds, cpuDepths[i], comps, 1, !flipped);
            texture.readback(dst.rect);
            // exact, but for the rounding of k/255 to half floats
            const float tolerance = texDepths[i] == GL::PixelDepth::Half ? 1e-3f : 1e-6f;
            bool same = true;
            for (int y = bounds.y1; y < bounds.y2 && same; ++y) {
              for (int x = bounds.x1; x < bounds.x2 && same; ++x) {
                for (int c = 0; c < src.nComps(); ++c) {
                  same = same && std::fabs(dst.get(x, y, c) - TestImage::pattern(x, y, c)) <= tolerance;
                }
              }
            }
            check(what + ": upload then readback gives the image", same);
            check(what + ": rowBytes of the texture", texture.rowBytes() == 16 * GL::bytesPerPixel(texDepths[i], comps));
          } catch (const std::exception &e) {
            check(what + ": " + e.what(), false);
          }
        }
      }
    }

    // an Alpha texture samples as (0, 0, 0, a), an RGB one as (r, g, b, 1): drawn with GL_REPLACE
    // into an RGBA target
    for (GL::Components comps : { GL::Components::Alpha, GL::Components::RGB }) {
      const bool alphaOnly = comps == GL::Components::Alpha;
      try {
        const OfxRectI small = { 0, 0, 4, 4 };
        TestImage image(small, GL::PixelDepth::Float, comps, 0, false);
        image.fill();
        GL::Texture texture(context, small, GL::PixelDepth::Float, comps);
        texture.upload(image.rect);
        GL::Texture target(context, small, GL::PixelDepth::Float, GL::Components::RGBA);
        target.clear();
        target.bindAsRenderTarget();
        auto f = [&](const char *name) { return context.getProcAddress(name); };
        reinterpret_cast<ViewportFn>(f("glViewport"))(0, 0, 4, 4);
        reinterpret_cast<EnumFn>(f("glEnable"))(0x0DE1); // GL_TEXTURE_2D
        reinterpret_cast<BindTextureFn>(f("glBindTexture"))(0x0DE1, texture.index());
        reinterpret_cast<TexEnviFn>(f("glTexEnvi"))(0x2300, 0x2200, 0x1E01); // GL_TEXTURE_ENV_MODE GL_REPLACE
        const Float2Fn texCoord = reinterpret_cast<Float2Fn>(f("glTexCoord2f"));
        const Float2Fn vertex = reinterpret_cast<Float2Fn>(f("glVertex2f"));
        reinterpret_cast<EnumFn>(f("glBegin"))(0x0007); // GL_QUADS, with the default (identity) matrices
        texCoord(0.f, 0.f); vertex(-1.f, -1.f);
        texCoord(1.f, 0.f); vertex(1.f, -1.f);
        texCoord(1.f, 1.f); vertex(1.f, 1.f);
        texCoord(0.f, 1.f); vertex(-1.f, 1.f);
        reinterpret_cast<VoidFn>(f("glEnd"))();
        reinterpret_cast<BindTextureFn>(f("glBindTexture"))(0x0DE1, 0);
        reinterpret_cast<EnumFn>(f("glDisable"))(0x0DE1);
        TestImage drawn(small, GL::PixelDepth::Float, GL::Components::RGBA, 0, false);
        target.readback(drawn.rect);
        bool ok = true;
        for (int y = 0; y < 4; ++y) {
          for (int x = 0; x < 4; ++x) {
            for (int c = 0; c < 4; ++c) {
              const float expected = alphaOnly ? (c < 3 ? 0.f : TestImage::pattern(x, y, 0))
                                               : (c < 3 ? TestImage::pattern(x, y, c) : 1.f);
              ok = ok && std::fabs(drawn.get(x, y, c) - expected) <= 1e-6f;
            }
          }
        }
        check(alphaOnly ? "an Alpha texture samples as (0, 0, 0, alpha)" : "an RGB texture samples as (r, g, b, 1)", ok);
      } catch (const std::exception &e) {
        check(std::string(alphaOnly ? "Alpha" : "RGB") + " sampling: " + e.what(), false);
      }
    }

    // an RGB texture as the render target: r, g and b are read back
    try {
      const OfxRectI small = { 0, 0, 4, 4 };
      GL::Texture rgb(context, small, GL::PixelDepth::Byte, GL::Components::RGB);
      rgb.bindAsRenderTarget();
      reinterpret_cast<ClearColorFn>(context.getProcAddress("glClearColor"))(0.2f, 0.4f, 0.6f, 0.f);
      reinterpret_cast<ClearFn>(context.getProcAddress("glClear"))(0x4000);
      TestImage back(small, GL::PixelDepth::Byte, GL::Components::RGB, 0, false);
      rgb.readback(back.rect);
      check("an RGB render target: r, g and b read back",
            back.pixel(1, 2)[0] == 51 && back.pixel(1, 2)[1] == 102 && back.pixel(1, 2)[2] == 153);
    } catch (const std::exception &e) {
      check(std::string("RGB render target: ") + e.what(), false);
    }

    // partial rectangles, clear, render target, deletion
    try {
      unsigned int index = 0;
      {
        GL::Texture texture(context, bounds, GL::PixelDepth::Float, GL::Components::RGBA);
        index = texture.index();
        check("texture target GL_TEXTURE_2D, index valid", texture.target() == 0x0DE1 && isTexture && isTexture(index));
        texture.clear();
        TestImage part({ 0, 0, 20, 8 }, GL::PixelDepth::Float, GL::Components::RGBA, 0, false);
        part.fill();
        texture.upload(part.rect); // only (0..13, 5..8) is inside
        TestImage all(bounds, GL::PixelDepth::Float, GL::Components::RGBA, 0, false);
        texture.readback(all.rect);
        bool ok = true;
        for (int y = bounds.y1; y < bounds.y2; ++y) {
          for (int x = bounds.x1; x < bounds.x2; ++x) {
            const bool inside = x >= 0 && y < 8;
            ok = ok && all.get(x, y, 0) == (inside ? TestImage::pattern(x, y, 0) : 0.f) && all.get(x, y, 3) == (inside ? TestImage::pattern(x, y, 3) : 0.f);
          }
        }
        check("upload of a partly overlapping image: the overlap only (clear() gave 0 elsewhere)", ok);
        TestImage outside({ 10, 0, 20, 7 }, GL::PixelDepth::Float, GL::Components::RGBA, 0, false);
        texture.readback(outside.rect);
        const unsigned char untouched[4] = { 0xCD, 0xCD, 0xCD, 0xCD };
        check("readback to a partly overlapping image: the overlap only",
              outside.get(11, 6, 0) == TestImage::pattern(11, 6, 0) && std::memcmp(outside.pixel(15, 0), untouched, 4) == 0);

        const ClearColorFn clearColor = reinterpret_cast<ClearColorFn>(context.getProcAddress("glClearColor"));
        const ClearFn clear = reinterpret_cast<ClearFn>(context.getProcAddress("glClear"));
        texture.bindAsRenderTarget();
        clearColor(0.25f, 0.5f, 0.75f, 1.f);
        clear(0x4000);
        texture.readback(all.rect);
        check("render target: glClear draws into the texture",
              all.get(0, 7, 0) == 0.25f && all.get(0, 7, 1) == 0.5f && all.get(0, 7, 2) == 0.75f && all.get(0, 7, 3) == 1.f);
      }
      // (checkTexturePool(): the context keeps it for the next Texture, or deletes it)
      check("~Texture gives the OpenGL texture back to the context (Hooks::bufferPoolBytes)",
            isTexture && isTexture(index) && context.texturePoolStats().idle >= 1);
    } catch (const std::exception &e) {
      check(std::string("textures: ") + e.what(), false);
    }
  }

  typedef void (OFXH_GLAPIENTRY *TexParameteriFn)(unsigned int, unsigned int, int);
  typedef void (OFXH_GLAPIENTRY *TexParameterfvFn)(unsigned int, unsigned int, const float *);
  typedef void (OFXH_GLAPIENTRY *GetTexParameterivFn)(unsigned int, unsigned int, int *);
  typedef void (OFXH_GLAPIENTRY *GetTexParameterfvFn)(unsigned int, unsigned int, float *);
  typedef void (OFXH_GLAPIENTRY *GetIntegervFn)(unsigned int, int *);
  typedef void (OFXH_GLAPIENTRY *TexImage2DFn)(unsigned int, int, int, int, int, int, unsigned int, unsigned int,
                                               const void *);
  typedef void (OFXH_GLAPIENTRY *GenFramebuffersFn)(int, unsigned int *);
  typedef void (OFXH_GLAPIENTRY *BindFramebufferFn)(unsigned int, unsigned int);
  typedef void (OFXH_GLAPIENTRY *FramebufferTexture2DFn)(unsigned int, unsigned int, unsigned int, unsigned int, int);

  /// Hooks::bufferPoolBytes: a destroyed Texture gives its texture back to the context, and the next
  /// Texture of the same size and depth gets it, with a new texture's sampling state whatever the
  /// plug-in set (filters, wrap modes, swizzle, levels, LOD, border colour), unbound from the texture
  /// units as glDeleteTextures leaves it, and its own pixels once uploaded; one that the plug-in
  /// re-specified, gave mipmap levels or left attached to a bound framebuffer is deleted; the oldest
  /// are deleted beyond the bound; trimTexturePool() and flushResources() delete the idle ones; a
  /// pool of 0 bytes keeps none
  void checkTexturePool(const GL::Hooks &hooks)
  {
    std::unique_ptr<GL::Context> context = GL::createContext(hooks, gBackends);
    if (!context) {
      check("texture pool: a context", false);
      return;
    }
    auto f = [&](const char *name) { return context->getProcAddress(name); };
    const IsTextureFn isTexture = reinterpret_cast<IsTextureFn>(f("glIsTexture"));
    const BindTextureFn bindTexture = reinterpret_cast<BindTextureFn>(f("glBindTexture"));
    const TexParameteriFn texParameteri = reinterpret_cast<TexParameteriFn>(f("glTexParameteri"));
    const TexParameterfvFn texParameterfv = reinterpret_cast<TexParameterfvFn>(f("glTexParameterfv"));
    const GetTexParameterivFn getTexParameteriv = reinterpret_cast<GetTexParameterivFn>(f("glGetTexParameteriv"));
    const GetTexParameterfvFn getTexParameterfv = reinterpret_cast<GetTexParameterfvFn>(f("glGetTexParameterfv"));
    const GetIntegervFn getIntegerv = reinterpret_cast<GetIntegervFn>(f("glGetIntegerv"));
    const TexImage2DFn texImage2D = reinterpret_cast<TexImage2DFn>(f("glTexImage2D"));
    const EnumFn activeTexture = reinterpret_cast<EnumFn>(f("glActiveTexture"));
    const GenFramebuffersFn genFramebuffers = reinterpret_cast<GenFramebuffersFn>(f("glGenFramebuffers"));
    const BindFramebufferFn bindFramebuffer = reinterpret_cast<BindFramebufferFn>(f("glBindFramebuffer"));
    const FramebufferTexture2DFn framebufferTexture2D =
      reinterpret_cast<FramebufferTexture2DFn>(f("glFramebufferTexture2D"));
    if (!isTexture || !bindTexture || !texParameteri || !texParameterfv || !getTexParameteriv || !getTexParameterfv ||
        !getIntegerv || !texImage2D || !activeTexture || !genFramebuffers || !bindFramebuffer || !framebufferTexture2D) {
      check("texture pool: the OpenGL functions of the checks", false);
      return;
    }
    const unsigned int kTex2D = 0x0DE1;
    const OfxRectI bounds = { 2, 3, 34, 27 }; // (32x24)
    const OfxRectI other = { 0, 0, 20, 10 };
    try {
      GL::CurrentContext current(*context);
      check("texture pool: the context current", current.ok());
      const GPUBufferPoolStats s0 = context->texturePoolStats();
      unsigned int name = 0;
      {
        GL::Texture t(*context, bounds, GL::PixelDepth::Float, GL::Components::RGBA);
        name = t.index();
        // what a plug-in may change on an input texture, with it left bound on unit 3 and on the
        // active unit (0)
        bindTexture(kTex2D, name);
        texParameteri(kTex2D, 0x2801, 0x2601);        // GL_TEXTURE_MIN_FILTER GL_LINEAR
        texParameteri(kTex2D, 0x2800, 0x2601);        // GL_TEXTURE_MAG_FILTER GL_LINEAR
        texParameteri(kTex2D, 0x2802, 0x2901);        // GL_TEXTURE_WRAP_S GL_REPEAT
        texParameteri(kTex2D, 0x2803, 0x8370);        // GL_TEXTURE_WRAP_T GL_MIRRORED_REPEAT
        texParameteri(kTex2D, 0x813D, 0);             // GL_TEXTURE_MAX_LEVEL
        texParameteri(kTex2D, 0x813A, 2);             // GL_TEXTURE_MIN_LOD
        const float red[4] = { 1.f, 0.f, 0.f, 1.f };
        texParameterfv(kTex2D, 0x1004, red);          // GL_TEXTURE_BORDER_COLOR
        texParameteri(kTex2D, 0x8E42, 0x1906);        // GL_TEXTURE_SWIZZLE_R GL_ALPHA (OpenGL 3.3)
        activeTexture(0x84C0 + 3);                    // GL_TEXTURE3
        bindTexture(kTex2D, name);
        activeTexture(0x84C0);
      }
      const GPUBufferPoolStats s1 = context->texturePoolStats();
      check("texture pool: ~Texture keeps its texture idle", isTexture(name) && s1.idle == s0.idle + 1 &&
            s1.idleBytes == s0.idleBytes + 32 * 24 * 16 && s1.allocations == s0.allocations + 1);
      int bound0 = -1, bound3 = -1, active = 0;
      getIntegerv(0x8069, &bound0);                   // GL_TEXTURE_BINDING_2D
      activeTexture(0x84C0 + 3);
      getIntegerv(0x8069, &bound3);
      activeTexture(0x84C0);
      getIntegerv(0x84E0, &active);                   // GL_ACTIVE_TEXTURE
      check("texture pool: an idle texture is bound to no texture unit (as glDeleteTextures leaves it), the active "
            "unit unchanged",
            bound0 == 0 && bound3 == 0 && active == 0x84C0);
      {
        GL::Texture t(*context, bounds, GL::PixelDepth::Float, GL::Components::RGBA);
        const GPUBufferPoolStats s2 = context->texturePoolStats();
        check("texture pool: the next Texture of the same size and depth gets it",
              t.index() == name && s2.reuses == s1.reuses + 1 && s2.idle == s0.idle && s2.allocations == s1.allocations);
        bindTexture(kTex2D, name);
        int minFilter = 0, magFilter = 0, wrapS = 0, wrapT = 0, maxLevel = 0, swizzleR = 0x1903;
        float minLod = 0.f, border[4] = { -1.f, -1.f, -1.f, -1.f };
        getTexParameteriv(kTex2D, 0x2801, &minFilter);
        getTexParameteriv(kTex2D, 0x2800, &magFilter);
        getTexParameteriv(kTex2D, 0x2802, &wrapS);
        getTexParameteriv(kTex2D, 0x2803, &wrapT);
        getTexParameteriv(kTex2D, 0x813D, &maxLevel);
        getTexParameterfv(kTex2D, 0x813A, &minLod);
        getTexParameterfv(kTex2D, 0x1004, border);
        getTexParameteriv(kTex2D, 0x8E42, &swizzleR); // (unchanged where OpenGL has no swizzle)
        bindTexture(kTex2D, 0);
        check("texture pool: the reused texture has a new one's sampling state (GL_NEAREST, GL_CLAMP_TO_EDGE, the "
              "default levels, LOD, border colour and swizzle)",
              minFilter == 0x2600 && magFilter == 0x2600 && wrapS == 0x812F && wrapT == 0x812F && maxLevel == 1000 &&
              minLod == -1000.f && border[0] == 0.f && border[3] == 0.f && swizzleR == 0x1903);
        TestImage image(bounds, GL::PixelDepth::Float, GL::Components::RGBA, 0, false);
        image.fill();
        t.upload(image.rect);
        TestImage back(bounds, GL::PixelDepth::Float, GL::Components::RGBA, 0, false);
        t.readback(back.rect);
        check("texture pool: the reused texture has its own pixels once uploaded",
              back.get(5, 7, 1) == TestImage::pattern(5, 7, 1) && back.get(33, 26, 3) == TestImage::pattern(33, 26, 3));
      }
      // given back again (idle); another size or depth makes its own
      {
        GL::Texture t(*context, bounds, GL::PixelDepth::Half, GL::Components::RGBA);
        GL::Texture u(*context, other, GL::PixelDepth::Float, GL::Components::RGBA);
        check("texture pool: another depth or size makes its own", t.index() != name && u.index() != name);
      }
      context->trimTexturePool();
      check("texture pool: trimTexturePool() deletes the idle textures",
            context->texturePoolStats().idle == 0 && context->texturePoolStats().idleBytes == 0 && !isTexture(name));

      // what is deleted instead: re-specified, with mipmap levels, attached to a bound framebuffer
      const char *const cases[] = { "re-specified at another size", "with a mipmap level", "attached to a bound framebuffer" };
      for (int i = 0; i < 3; ++i) {
        unsigned int fb = 0;
        {
          GL::Texture t(*context, bounds, GL::PixelDepth::Float, GL::Components::RGBA);
          name = t.index();
          bindTexture(kTex2D, name);
          if (i == 0) {
            texImage2D(kTex2D, 0, 0x8814, 8, 8, 0, 0x1908, 0x1406, nullptr); // GL_RGBA32F, GL_RGBA, GL_FLOAT
          } else if (i == 1) {
            texImage2D(kTex2D, 1, 0x8814, 16, 12, 0, 0x1908, 0x1406, nullptr);
          } else {
            genFramebuffers(1, &fb);
            bindFramebuffer(0x8D40, fb);
            framebufferTexture2D(0x8D40, 0x8CE0, kTex2D, name, 0); // GL_FRAMEBUFFER GL_COLOR_ATTACHMENT0
          }
          bindTexture(kTex2D, 0);
        }
        check(std::string("texture pool: a texture ") + cases[i] + " is deleted, not kept",
              !isTexture(name) && context->texturePoolStats().idle == 0);
        if (fb) {
          bindFramebuffer(0x8D40, 0);
          reinterpret_cast<void(OFXH_GLAPIENTRY *)(int, const unsigned int *)>(f("glDeleteFramebuffers"))(1, &fb);
        }
      }
    } catch (const std::exception &e) {
      check(std::string("texture pool: ") + e.what(), false);
    }

    // the bound: the oldest deleted beyond it; none kept with 0; flushResources()
    for (unsigned long long maxBytes : { 0ull, 2ull * 32 * 24 * 16 }) {
      GL::Hooks h = hooks;
      h.bufferPoolBytes = maxBytes;
      std::unique_ptr<GL::Context> bounded = GL::createContext(h, gBackends);
      if (!bounded) {
        check("texture pool: a context with a bound", false);
        continue;
      }
      GL::CurrentContext held(*bounded);
      check("texture pool: the context with a bound current", held.ok());
      try {
        std::vector<unsigned int> names;
        {
          std::vector<std::unique_ptr<GL::Texture>> textures;
          for (int i = 0; i < 3; ++i) {
            textures.emplace_back(new GL::Texture(*bounded, bounds, GL::PixelDepth::Float, GL::Components::RGBA));
            names.push_back(textures.back()->index());
          }
          for (std::unique_ptr<GL::Texture> &t : textures) {
            t.reset(); // (in order: the first is the oldest given back)
          }
        }
        const GPUBufferPoolStats s = bounded->texturePoolStats();
        if (maxBytes == 0) {
          check("texture pool: Hooks::bufferPoolBytes 0 keeps none", s.idle == 0 && !isTexture(names[0]) &&
                !isTexture(names[2]));
        } else {
          check("texture pool: beyond Hooks::bufferPoolBytes, the oldest is deleted",
                s.idle == 2 && s.idleBytes == static_cast<long long>(maxBytes) && !isTexture(names[0]) &&
                isTexture(names[1]) && isTexture(names[2]));
          GL::ContextPool none([] { return std::unique_ptr<GL::Context>(); }, 1);
          check("texture pool: flushResources() deletes the idle textures of the context the thread holds",
                GL::flushResources(none) == kOfxStatOK && bounded->texturePoolStats().idle == 0 && !isTexture(names[1]));
          check("texture pool: flushResources() with nothing to delete: kOfxStatReplyDefault",
                GL::flushResources(none) == kOfxStatReplyDefault);
        }
      } catch (const std::exception &e) {
        check(std::string("texture pool, bounded: ") + e.what(), false);
      }
    }

    // a context that isn't current: trimTexturePool() touches no context (OpenGL would delete the
    // names in the current one, whose textures may have the same names), and its idle textures go
    // when it is next current; flushResources() on a pool of two contexts: the held one's now, the
    // other's when it is next current
    try {
      GL::ContextPool pool([hooks] { return GL::createContext(hooks, gBackends); }, 2);
      int k1 = 0, k2 = 0;
      GL::ContextPool::Lease l1(pool, &k1), l2(pool, &k2);
      GL::Context *const c[2] = { l1.context(), l2.context() };
      if (!c[0] || !c[1] || c[0] == c[1]) {
        check("texture pool: two contexts of a pool", false);
      } else {
        unsigned int names[2] = { 0, 0 };
        const auto makeIdle = [&](int i) {
          GL::Texture t(*c[i], bounds, GL::PixelDepth::Float, GL::Components::RGBA);
          names[i] = t.index();
        };
        for (int i = 0; i < 2; ++i) {
          GL::CurrentContext current(*c[i]);
          makeIdle(i);
        }
        check("texture pool: trimTexturePool() with no context current: false, nothing deleted yet",
              !c[0]->trimTexturePool() && c[0]->texturePoolStats().idle == 1);
        {
          GL::CurrentContext current(*c[1]);
          check("texture pool: trimTexturePool() of a context while another is current: false, and the current one's "
                "textures untouched",
                current.ok() && !c[0]->trimTexturePool() && isTexture(names[1]) && c[1]->texturePoolStats().idle == 1);
        }
        {
          GL::CurrentContext current(*c[0]);
          check("texture pool: ... its idle textures deleted when it is next current",
                current.ok() && c[0]->texturePoolStats().idle == 0 && !isTexture(names[0]));
          makeIdle(0);
          check("texture pool: flushResources() deletes the idle textures of the context the thread holds: kOfxStatOK",
                GL::flushResources(pool) == kOfxStatOK && c[0]->texturePoolStats().idle == 0 && !isTexture(names[0]));
        }
        check("texture pool: ... and the pool's other contexts keep theirs until they are next current",
              c[1]->texturePoolStats().idle == 1);
        {
          GL::CurrentContext current(*c[1]);
          check("texture pool: ... then deleted", current.ok() && c[1]->texturePoolStats().idle == 0 && !isTexture(names[1]));
        }
      }
    } catch (const std::exception &e) {
      check(std::string("texture pool, two contexts: ") + e.what(), false);
    }

    // ContextPool::trimUnclaimedTexturePools() from a thread that holds no context: the idle
    // textures of the contexts lent to no render deleted now, on that thread, and its current
    // context current again after (none; on macOS also a context of the host's); a context lent
    // to a render keeps its textures until it is next current
    try {
      GL::ContextPool pool([hooks] { return GL::createContext(hooks, gBackends); }, 2);
      int k1 = 0, k2 = 0;
      GL::Context *c[2] = { nullptr, nullptr };
      unsigned int names[2] = { 0, 0 };
      {
        GL::ContextPool::Lease l1(pool, &k1), l2(pool, &k2);
        c[0] = l1.context();
        c[1] = l2.context();
        for (int i = 0; i < 2 && c[0] && c[1] && c[0] != c[1]; ++i) {
          GL::CurrentContext current(*c[i]);
          GL::Texture t(*c[i], bounds, GL::PixelDepth::Float, GL::Components::RGBA);
          names[i] = t.index();
        }
      }
      if (!c[0] || !c[1] || c[0] == c[1] || !names[0] || !names[1]) {
        check("trimUnclaimedTexturePools(): two contexts of a pool with an idle texture each", false);
      } else {
        GL::ContextPool::Lease lent(pool, &k2); // (c[1], the one k2 held last: lent to a render)
        bool trimmed = false;
        void *before = nullptr, *after = nullptr, *hostNative = nullptr;
        std::unique_ptr<GL::Context> host;
#if defined(__APPLE__)
        host = GL::createContext(hooks, gBackends);
        hostNative = host ? host->nativeContext() : nullptr;
#endif
        std::thread([&] {
#if defined(__APPLE__)
          CGLSetCurrentContext(static_cast<CGLContextObj>(hostNative));
#endif
          before = currentNativeContext();
          trimmed = pool.trimUnclaimedTexturePools();
          after = currentNativeContext();
#if defined(__APPLE__)
          CGLSetCurrentContext(nullptr);
#endif
        }).join();
        check("trimUnclaimedTexturePools() from a thread without a context of the pool: true, the idle textures of the "
              "context lent to no render deleted",
              lent.context() == c[1] && trimmed && c[0]->texturePoolStats().idle == 0);
        check("... and the thread's current context current again after (" +
                std::string(hostNative ? "the host's" : "none") + ")",
              before == hostNative && after == hostNative);
        check("... and the context lent to a render keeps its texture", c[1]->texturePoolStats().idle == 1);
        {
          GL::CurrentContext current(*c[0]);
          check("... the deleted texture is gone from its context", current.ok() && !isTexture(names[0]));
        }
        {
          GL::CurrentContext current(*c[1]);
          check("... the lent one's deleted when it is next current",
                current.ok() && c[1]->texturePoolStats().idle == 0 && !isTexture(names[1]));
        }
      }
    } catch (const std::exception &e) {
      check(std::string("texture pool, trimUnclaimedTexturePools(): ") + e.what(), false);
    }

    // a Hooks::driverCall that throws after the call: trimTexturePool() and ~Texture don't throw
    {
      bool throwAfter = false, throwBefore = false;
      GL::Hooks h = hooks;
      h.driverCall = [&throwAfter, &throwBefore](const std::function<void()> &call) {
        if (throwBefore) {
          throw std::runtime_error("the host's hook refuses the call");
        }
        call();
        if (throwAfter) {
          throw std::runtime_error("the host's hook throws");
        }
      };
      std::unique_ptr<GL::Context> throwing = GL::createContext(h, gBackends);
      if (!throwing) {
        check("texture pool: a context with a throwing hook", false);
      } else {
        GL::CurrentContext current(*throwing);
        unsigned int name = 0;
        bool trimmed = false, destroyed = false, refused = false;
        try {
          { GL::Texture t(*throwing, bounds, GL::PixelDepth::Float, GL::Components::RGBA); name = t.index(); }
          GL::ContextPool none([] { return std::unique_ptr<GL::Context>(); }, 1);
          throwBefore = true;
          const bool trimmedRefused = throwing->trimTexturePool();
          const OfxStatus flushed = GL::flushResources(none);
          throwBefore = false;
          refused = !trimmedRefused && flushed == kOfxStatReplyDefault && isTexture(name) &&
                    throwing->texturePoolStats().idle == 1;
          throwAfter = true;
          trimmed = throwing->trimTexturePool();
          throwAfter = false;
          trimmed = trimmed && !isTexture(name) && throwing->texturePoolStats().idle == 0;
          {
            GL::Texture t(*throwing, bounds, GL::PixelDepth::Float, GL::Components::RGBA);
            throwAfter = true; // (in its destructor)
          }
          destroyed = true;
        } catch (const std::exception &) {
        }
        throwAfter = false;
        check("texture pool: a Hooks::driverCall that throws before the call: trimTexturePool() false, flushResources() "
              "kOfxStatReplyDefault, the idle texture kept",
              refused);
        check("texture pool: a throwing Hooks::driverCall: trimTexturePool() returns, its list emptied, the texture deleted",
              current.ok() && trimmed);
        check("texture pool: a throwing Hooks::driverCall: no exception out of ~Texture, which gave the texture back "
              "before the hook threw",
              destroyed && throwing->texturePoolStats().idle == 1);
      }
    }
  }

  /// Texture::clear(floatBits): a float texture holds exactly those bits in every component (quiet
  /// NaNs, whose payload glClearColor keeps); byte, short and half textures hold 0 whatever the bits
  void checkTextureClears(GL::Context &context)
  {
    const OfxRectI bounds = { -3, 0, 13, 9 };
    const GL::PixelDepth depths[] = { GL::PixelDepth::Byte, GL::PixelDepth::Short, GL::PixelDepth::Half, GL::PixelDepth::Float };
    const GL::Components comps[] = { GL::Components::RGBA, GL::Components::Alpha };
    for (const std::uint32_t bits : { 0U, 0x7fc00000U, 0x7fc0cdcdU }) {
      for (const GL::PixelDepth depth : depths) {
        for (const GL::Components c : comps) {
          const std::string what = "clear(" + GPUChecks::hexBits(bits) + ") of a " + depthName(depth) + " " + GL::componentsToOfx(c) + " texture";
          try {
            GL::Texture texture(context, bounds, depth, c);
            texture.clear(bits);
            TestImage back(bounds, depth, c, 0, false);
            texture.readback(back.rect);
            const std::uint32_t expected = depth == GL::PixelDepth::Float ? bits : 0;
            const std::vector<char> cleared = GPUChecks::clearedPixels(depthName(depth), back.memory.size(), bits);
            check(what + ": every component reads back " + GPUChecks::hexBits(expected),
                  std::memcmp(back.memory.data(), cleared.data(), cleared.size()) == 0);
          } catch (const std::exception &e) {
            check(what + ": " + e.what(), false);
          }
        }
      }
    }
  }

  ////////////////////////////////////////////////////////////////////////////////
  // with Examples/OpenGL: renders

  GL::Context *gContexts[3] = { nullptr, nullptr, nullptr };

  /// the name of the test context current on this thread, from the driver (not from the
  /// library's own bookkeeping)
  std::string currentContextName()
  {
    void *current = currentNativeContext();
    for (int i = 0; i < 3; ++i) {
      if (current && gContexts[i] && gContexts[i]->nativeContext() == current) {
        return "c" + std::to_string(i + 1);
      }
    }
    return "none";
  }

  class GLTestInstance;

  /// A RenderSession of another instance (attachment) on a thread of its own, during an input
  /// fetch of an OpenGL render (Fetch::Workers). marked: a tile render of the fetch (in a
  /// GL::FetchRenderScope, with tryAcquire() and a key of its own), which the fetch waits for;
  /// else an unrelated render (another render tree: acquire() with a key of its own), which the
  /// fetch doesn't wait for. Started in loadTexture() before the fetch reserves the context if
  /// beforeFetch, else in the fetch; started means its switch released its own context
  /// (startWorker()). The other fields are read after its thread ends.
  struct Worker {
    GL::ContextPool *pool = nullptr;
    GL::Attachment *attachment = nullptr;
    bool marked = true;
    bool beforeFetch = false;
    std::thread thread;
    std::atomic<int> driverCalls{ 0 }; ///< its Hooks::driverCall calls (countDriverCall())
    std::atomic<bool> done{ false };
    bool waitingAtFetchEnd = false;    ///< not done yet when the fetch returned
    GL::Context *context = nullptr;    ///< the context it got
    OfxStatus status = kOfxStatOK;     ///< of its RenderSession
    bool currentAgain = false;         ///< its context current again after the RenderSession
  };

  /// hostDemo's clip, with loadTexture() from the RenderSession of its instance
  class GLTestClip : public MyHost::MyClipInstance {
  public:
    GLTestClip(GLTestInstance *effect, ImageEffect::ClipDescriptor *desc);
    ImageEffect::Texture *loadTexture(OfxTime time, const char *format, const OfxRectD *optionalBounds) override;
    ImageEffect::Image *getImage(OfxTime time, const OfxRectD *optionalBounds) override;
  private:
    GLTestInstance *_glEffect;
  };

  /// hostDemo's instance: records the OpenGL context actions, with the context then current
  class GLTestInstance : public MyHost::MyEffectInstance {
  public:
    std::vector<std::string> actions;
    GL::RenderSession *session = nullptr;
    std::vector<unsigned int> inputTextures; ///< the textures loaded for input clips
    std::string outputTextureDepth;          ///< the depth of the output texture handle
    /// What the next input fetch does on another thread (a host rendering an input's tiles on a
    /// thread pool) with fetchPool: TryOwnKey, tryAcquire() with a key of its own (fetchContext:
    /// what it got, fetchRendered: it was current there); SameKey, acquire() with fetchKey and
    /// a CurrentContext, in a thread that fetchThread runs on (sameKeyDuringRender: it got the
    /// context while the render action was in progress); Workers, the renders of workers
    /// (Worker)
    enum class Fetch { None, TryOwnKey, SameKey, Workers } fetch = Fetch::None;
    GL::ContextPool *fetchPool = nullptr;
    GL::ContextPool::Key fetchKey = nullptr;
    GL::Context *fetchContext = nullptr;
    bool fetchRendered = false;
    std::thread fetchThread;
    std::atomic<bool> inRender{ false }, sameKeyDuringRender{ false }, sameKeyGot{ false };
    std::vector<Worker *> workers;
    /// Attached returns kNatronOfxImageEffectPropOpenGLContextData (1, 2... in order), as a
    /// plug-in that renders on several contexts at once; the actions then record the data
    /// ("attached:c1:1", "detached:c1:1")
    bool returnContextData = false;
    std::mutex actionsMutex; ///< (renders on several threads)
    int contextDataCount = 0;
    /// Attached waits while blockAttached, with inAttached set (a slow Attached on another thread);
    /// Detached the same with blockDetached and inDetached
    std::atomic<bool> blockAttached{ false }, inAttached{ false };
    std::atomic<bool> blockDetached{ false }, inDetached{ false };
    /// not kOfxStatOK: what the render action returns after the plug-in's (a plug-in that ran out
    /// of GPU memory, kOfxStatGLOutOfMemory)
    OfxStatus forceRenderStatus = kOfxStatOK;
    /// the input textures fail with std::bad_alloc (OpenGL out of memory in clipLoadTexture)
    bool inputOutOfMemory = false;
    /// not empty: kOfxActionInstanceChanged sets kOfxImageEffectPropOpenGLRenderSupported to it on
    /// the instance through the property suite, as a plug-in switching OpenGL on or off ("V1.4:
    /// It is now expected from host reporting v1.4 that the plug-in can during instance change
    /// switch from true to false and false to true.", ofxGPURender.h)
    std::string switchOpenGLTo;
    OfxStatus switchStatus = kOfxStatFailed; ///< of that propSetString
    std::atomic<int> inputFetches{ 0 }; ///< the getImage() calls of the input clips
    /// what an input's getImage() returns during a session, instead of hostDemo's image
    std::function<ImageEffect::Image *()> inputImage;

    GLTestInstance(ImageEffect::ImageEffectPlugin *plugin, ImageEffect::Descriptor &desc, const std::string &context)
      : MyHost::MyEffectInstance(plugin, desc, context) {}

    ImageEffect::ClipInstance *newClipInstance(ImageEffect::Instance *, ImageEffect::ClipDescriptor *descriptor, int) override
    {
      return new GLTestClip(this, descriptor);
    }

    OfxStatus mainEntry(const char *action, const void *handle, Property::Set *inArgs, Property::Set *outArgs) override
    {
      if (std::strcmp(action, kOfxImageEffectActionRender) == 0) {
        inRender = true;
        const OfxStatus st = MyHost::MyEffectInstance::mainEntry(action, handle, inArgs, outArgs);
        inRender = false;
        return forceRenderStatus != kOfxStatOK && st == kOfxStatOK ? forceRenderStatus : st;
      }
      if (std::strcmp(action, kOfxActionInstanceChanged) == 0 && !switchOpenGLTo.empty()) {
        const OfxPropertySuiteV1 *ps =
          static_cast<const OfxPropertySuiteV1 *>(ImageEffect::gImageEffectHost->fetchSuite(kOfxPropertySuite, 1));
        OfxPropertySetHandle h = nullptr;
        const OfxImageEffectSuiteV1 *es =
          static_cast<const OfxImageEffectSuiteV1 *>(ImageEffect::gImageEffectHost->fetchSuite(kOfxImageEffectSuite, 1));
        if (ps && es && es->getPropertySet(getHandle(), &h) == kOfxStatOK) {
          switchStatus = ps->propSetString(h, kOfxImageEffectPropOpenGLRenderSupported, 0, switchOpenGLTo.c_str());
        }
      }
      if (std::strcmp(action, kOfxActionOpenGLContextAttached) == 0) {
        inAttached = true;
        while (blockAttached) {
          std::this_thread::sleep_for(std::chrono::milliseconds(10));
        }
        inAttached = false;
        const OfxStatus st = MyHost::MyEffectInstance::mainEntry(action, handle, inArgs, outArgs);
        std::lock_guard<std::mutex> lock(actionsMutex);
        std::string data;
#ifdef OFX_EXTENSIONS_NATRON
        if (returnContextData && outArgs) {
          const int k = ++contextDataCount;
          outArgs->setPointerProperty(kNatronOfxImageEffectPropOpenGLContextData,
                                      reinterpret_cast<void *>(static_cast<intptr_t>(k)));
          data = ":" + std::to_string(k);
        }
#endif
        actions.push_back("attached:" + currentContextName() + data);
        return st;
      }
      if (std::strcmp(action, kOfxActionOpenGLContextDetached) == 0) {
        inDetached = true;
        while (blockDetached) {
          std::this_thread::sleep_for(std::chrono::milliseconds(10));
        }
        inDetached = false;
        std::lock_guard<std::mutex> lock(actionsMutex);
        std::string data;
#ifdef OFX_EXTENSIONS_NATRON
        // (the data Attached returned on this context, if any)
        if (const intptr_t k = inArgs ? reinterpret_cast<intptr_t>(inArgs->getPointerProperty(kNatronOfxImageEffectPropOpenGLContextData)) : 0) {
          data = ":" + std::to_string(k);
        }
#endif
        actions.push_back("detached:" + currentContextName() + data);
      }
      return MyHost::MyEffectInstance::mainEntry(action, handle, inArgs, outArgs);
    }
  };

  GLTestClip::GLTestClip(GLTestInstance *effect, ImageEffect::ClipDescriptor *desc)
    : MyHost::MyClipInstance(effect, desc), _glEffect(effect) {}

  /// the Worker of the thread
  thread_local Worker *tWorker = nullptr;

  /// a Hooks::driverCall that counts the calls of each Worker's thread
  void countDriverCall(const std::function<void()> &call)
  {
    if (tWorker) {
      ++tWorker->driverCalls;
    }
    call();
  }

  void runWorker(Worker &w)
  {
    tWorker = &w;
    std::optional<GL::FetchRenderScope> marked;
    if (w.marked) {
      marked.emplace();
    }
    int ownKey = 0;
    w.context = w.marked ? w.pool->tryAcquire(&ownKey) : w.pool->acquire(&ownKey);
    if (w.context) {
      {
        GL::CurrentContext current(*w.context);
        {
          GL::RenderSession session(*w.attachment, current);
          w.status = session.status();
        }
        // (the switch released it, and made it current again)
        w.currentAgain = current.ok() && w.context->isCurrent() && currentNativeContext() == w.context->nativeContext();
      }
      w.pool->release(&ownKey);
    }
    tWorker = nullptr;
    w.done = true;
  }

  /// waits (10 ms steps, at most ms) until done()
  bool waitUntil(const std::function<bool()> &done, int ms)
  {
    for (int i = 0; i < ms / 10 && !done(); ++i) {
      std::this_thread::sleep_for(std::chrono::milliseconds(10));
    }
    return done();
  }

  /// starts w, and waits until its first two driver calls (its own context made current, then
  /// released for the switch, detachLocked()) or its end: it then claims the old context or
  /// waits for another thread's switch (pool contexts are created before, so no driver call
  /// comes from a new context)
  void startWorker(Worker &w)
  {
    w.thread = std::thread(runWorker, std::ref(w));
    waitUntil([&w] { return w.driverCalls >= 2 || w.done; }, 10000);
  }

  ImageEffect::Texture *GLTestClip::loadTexture(OfxTime time, const char *format, const OfxRectD *optionalBounds)
  {
    if (!_glEffect->session) {
      return nullptr;
    }
    if (_glEffect->inputOutOfMemory && !isOutput()) {
      throw std::bad_alloc(); // (RenderSession::loadTexture()'s, when OpenGL is out of memory)
    }
    if (!isOutput() && _glEffect->fetch == GLTestInstance::Fetch::Workers) {
      // these start while this thread holds the context, before the fetch reserves it
      for (Worker *w : _glEffect->workers) {
        if (w->beforeFetch && !w->thread.joinable()) {
          startWorker(*w);
        }
      }
    }
    ImageEffect::Texture *t = _glEffect->session->loadTexture(*this, time, format, optionalBounds);
    if (t && !isOutput()) {
      _glEffect->inputTextures.push_back(static_cast<unsigned int>(t->getIntProperty(kOfxImageEffectPropOpenGLTextureIndex)));
    } else if (t) {
      _glEffect->outputTextureDepth = t->getStringProperty(kOfxImageEffectPropPixelDepth);
    }
    return t;
  }

  ImageEffect::Image *GLTestClip::getImage(OfxTime time, const OfxRectD *optionalBounds)
  {
    GLTestInstance &e = *_glEffect;
    if (!isOutput()) {
      ++e.inputFetches;
    }
    const GLTestInstance::Fetch fetch = isOutput() ? GLTestInstance::Fetch::None : e.fetch;
    if (fetch == GLTestInstance::Fetch::TryOwnKey) {
      e.fetch = GLTestInstance::Fetch::None; // once
      std::atomic<bool> done(false);
      std::thread t([&] {
        int ownKey = 0;
        e.fetchContext = e.fetchPool->tryAcquire(&ownKey);
        if (e.fetchContext) {
          GL::CurrentContext current(*e.fetchContext);
          e.fetchRendered = current.ok() && currentNativeContext() == e.fetchContext->nativeContext();
          e.fetchPool->release(&ownKey);
        }
        done = true;
      });
      if (!waitUntil([&done] { return done.load(); }, 10000)) {
        check("a fetch that renders on another thread during an OpenGL render: no deadlock (10 s)", false);
        std::fflush(stdout);
        std::_Exit(1);
      }
      t.join();
    } else if (fetch == GLTestInstance::Fetch::Workers) {
      e.fetch = GLTestInstance::Fetch::None;
      for (Worker *w : e.workers) {
        if (!w->beforeFetch) {
          startWorker(*w);
        }
      }
      // the fetch waits for its tile renders, the context reserved (not for the others)
      for (Worker *w : e.workers) {
        if (w->marked && !waitUntil([w] { return w->done.load(); }, 10000)) {
          check("a fetch's tile renders on other threads: no deadlock (10 s)", false);
          std::fflush(stdout);
          std::_Exit(1);
        }
      }
      for (Worker *w : e.workers) {
        w->waitingAtFetchEnd = !w->done;
      }
    } else if (fetch == GLTestInstance::Fetch::SameKey) {
      e.fetch = GLTestInstance::Fetch::None;
      // not waited for here: it must wait for the end of the render action
      e.fetchThread = std::thread([&e] {
        GL::Context *context = e.fetchPool->acquire(e.fetchKey);
        if (context) {
          GL::CurrentContext current(*context);
          e.sameKeyDuringRender = e.inRender.load();
          e.sameKeyGot = current.ok();
          e.fetchPool->release(e.fetchKey);
        }
      });
    }
    if (!isOutput() && e.session && e.inputImage) {
      return e.inputImage();
    }
    return MyHost::MyClipInstance::getImage(time, optionalBounds);
  }

  class GLTestHost : public MyHost::Host {
  public:
    /// flushResources: GL::flushResources(*pool) if set (else hostDemo's kOfxStatReplyDefault)
    GL::ContextPool *pool = nullptr;
    /// flushOpenGLResources() throws (the suite must not let it reach the plug-in)
    bool throwOnFlush = false;

    ImageEffect::Instance *newInstance(void *, ImageEffect::ImageEffectPlugin *plugin, ImageEffect::Descriptor &desc,
                                       const std::string &context) override
    {
      return new GLTestInstance(plugin, desc, context);
    }
    OfxStatus flushOpenGLResources() const override
    {
      if (throwOnFlush) {
        throw std::runtime_error("flushOpenGLResources");
      }
      return pool ? GL::flushResources(*pool) : MyHost::Host::flushOpenGLResources();
    }
  };

  struct RenderResult {
    OfxStatus status = kOfxStatFailed;
    int liveTextures = -1;              ///< after the render action
    bool outputTextureKept = false;     ///< after the plug-in freed its handle
    bool inputTexturesDeleted = false;  ///< by clipFreeTexture
    /// the context's texture pool just before the session ended
    GPUBufferPoolStats poolBeforeEnd;
    float maxError = INFINITY;          ///< vs the expected image
    float inputRange = 0.f;             ///< max - min of the input's red in the window
    std::string mismatch;               ///< the first pixel component off by more than 1e-3, and the renderer
    bool glFailed = false;              ///< GL::gpuFailed()
    bool cpuRetry = false;              ///< GL::cpuRetryAllowed()
  };

  /// the max error of r, and where the render differs first (none if it doesn't)
  std::string describeError(const RenderResult &r)
  {
    return "max error " + std::to_string(r.maxError) + (r.mismatch.empty() ? std::string() : "; " + r.mismatch);
  }

  /// an OpenGL render of window at time 0 on context, of the input (a hostDemo input spec),
  /// compared with what Examples/OpenGL draws (scale and source_scale 1): the input, with a red
  /// rectangle from (10, 10). duringSession runs after the render action, in its session.
  RenderResult glRender(GLTestInstance &instance, GL::Attachment &attachment, GL::Context &context,
                        const OfxRectI &window, const std::string &input, bool leakInputTexture = false,
                        const std::function<void(GL::RenderSession &, MyHost::MyClipInstance &)> &duringSession = {})
  {
    RenderResult result;
    const IsTextureFn isTexture = reinterpret_cast<IsTextureFn>(context.getProcAddress("glIsTexture"));
    GL::CurrentContext current(context);
    GL::RenderSession session(attachment, current);
    result.status = session.status();
    if (!session.ok()) {
      return result;
    }
    const OfxPointD scale = { 1., 1. };
    const double par = instance.getProjectPixelAspectRatio(); // canonical x = pixel x * PAR
    const OfxRectD canonical = { window.x1 * par, double(window.y1), window.x2 * par, double(window.y2) };
    std::map<ImageEffect::ClipInstance *, OfxRectD> rois;
    instance.getRegionOfInterestAction(0., scale,
#ifdef OFX_EXTENSIONS_NUKE
                                       0,
#endif
                                       canonical, rois);
    instance.setRenderState(scale, window, rois);
    MyHost::MyClipInstance *output = dynamic_cast<MyHost::MyClipInstance *>(instance.getClip(kOfxImageEffectOutputClipName));
    MyHost::MyClipInstance *source = dynamic_cast<MyHost::MyClipInstance *>(instance.getClip(kOfxImageEffectSimpleSourceClipName));
    MyHost::InputSpec spec;
    std::string error;
    MyHost::parseInputSpec(input, spec, error);
    source->setInput(spec);
    instance.getClipPreferences(); // (the input's components may have changed)
    output->releaseOutputImage();
    ImageEffect::Image *outputImage = output->getImage(0., nullptr);
    session.setOutput(*outputImage, window);
    instance.session = &session;
    instance.inputTextures.clear();
#ifdef OFX_EXTENSIONS_NUKE
    std::list<std::string> planes(1, kFnOfxImagePlaneColour);
#endif
    result.status = instance.renderAction(0., kOfxImageFieldNone, window, scale, false, false,
                                          true, // openGLRender
#ifdef OFX_EXTENSIONS_NATRON
                                          session.contextData(),
#endif
                                          false
#if defined(OFX_EXTENSIONS_VEGAS) || defined(OFX_EXTENSIONS_NUKE)
                                          , 0
#endif
#ifdef OFX_EXTENSIONS_VEGAS
                                          , 1
#endif
#ifdef OFX_EXTENSIONS_NUKE
                                          , planes
#endif
                                          );
    result.glFailed = GL::gpuFailed(session, result.status);
    result.cpuRetry = GL::cpuRetryAllowed(instance, session, result.status);
    result.liveTextures = session.liveTextures();
    result.outputTextureKept = session.output() && isTexture(session.output()->index());
    result.inputTexturesDeleted = !instance.inputTextures.empty();
    for (unsigned int t : instance.inputTextures) {
      result.inputTexturesDeleted = result.inputTexturesDeleted && !isTexture(t);
    }
    if (leakInputTexture) {
      // a plug-in that doesn't call clipFreeTexture: the session deletes the texture
      ImageEffect::Texture *leaked = session.loadTexture(*source, 0., nullptr, nullptr);
      instance.inputTextures.assign(1, leaked ? static_cast<unsigned int>(leaked->getIntProperty(kOfxImageEffectPropOpenGLTextureIndex)) : 0u);
      result.liveTextures = session.liveTextures();
    }
    if (duringSession) {
      // (still in the session, the render action done: as a plug-in's calls during it)
      duringSession(session, *source);
    }
    instance.session = nullptr;
    if (result.status == kOfxStatOK && session.output()) { // (none: duringSession kept it)
      session.readOutput();
      ImageEffect::Image *input = source->getImage(0., &canonical);
      MyHost::MyImage *in = dynamic_cast<MyHost::MyImage *>(input);
      MyHost::MyImage *out = dynamic_cast<MyHost::MyImage *>(outputImage);
      // compared only where the input has pixels over the whole window: an input smaller than the
      // window (the one wider than GL_MAX_TEXTURE_SIZE is 1 pixel high) leaves maxError at INFINITY,
      // and its pixels aren't read out of its bounds (it crashed in the Windows CI of PR #473)
      const OfxRectI b = in ? in->getBounds() : OfxRectI{ 0, 0, 0, 0 };
      if (in && out && b.x1 <= window.x1 && b.y1 <= window.y1 && b.x2 >= window.x2 && b.y2 >= window.y2) {
        result.maxError = 0.f;
        float lo = INFINITY, hi = -INFINITY;
        for (int y = window.y1; y < window.y2; ++y) {
          for (int x = window.x1; x < window.x2; ++x) {
            const bool red = x - window.x1 >= 10 && y - window.y1 >= 10 && x - window.x1 < 200 && y - window.y1 < 100;
            const int n = out->getNComponents(); // 4, or 1 (Alpha: the red rectangle's alpha is 1)
            for (int c = 0; c < n; ++c) {
              const float expected = red ? (n == 1 || c == 0 || c == 3 ? 1.f : 0.f) : in->getComponentFloat(x, y, c);
              const float got = out->getComponentFloat(x, y, c);
              GPUChecks::addError(result.maxError, got, expected);
              if (result.mismatch.empty() && !(std::fabs(got - expected) <= 1e-3f)) {
                result.mismatch = "first at (" + std::to_string(x) + ", " + std::to_string(y) + ") component " +
                                  std::to_string(c) + ": expected " + std::to_string(expected) + ", got " +
                                  std::to_string(got) + ", on " + context.info().renderer;
              }
            }
            lo = std::min(lo, in->getComponentFloat(x, y, 0));
            hi = std::max(hi, in->getComponentFloat(x, y, 0));
          }
        }
        result.inputRange = hi - lo;
      }
      if (input) {
        input->releaseReference();
      }
    }
    instance.clearRenderState();
    outputImage->releaseReference();
    result.poolBeforeEnd = context.texturePoolStats();
    return result;
  }

  /// readOutput() copies the render window back, and leaves the host's other pixels: a pixel outside the
  /// window, changed after setOutput(), keeps its new value (the output image is the clip's, over window;
  /// the session's render window is smaller); inside the window, the cleared texture: 0, or for a
  /// float output image floatBits, the context's Hooks::floatOutputClearBits (a byte or short
  /// output's texture, float or not, starts at 0)
  /// #370.
  void checkReadbackWindow(GLTestInstance &instance, GL::Attachment &attachment, GL::Context &context,
                           std::uint32_t floatBits = 0)
  {
    const OfxPointD scale = { 1., 1. };
    const OfxRectI window = { 0, 0, 64, 48 }, inner = { 8, 8, 32, 24 };
    std::map<ImageEffect::ClipInstance *, OfxRectD> rois;
    instance.setRenderState(scale, window, rois);
    MyHost::MyClipInstance *output = dynamic_cast<MyHost::MyClipInstance *>(instance.getClip(kOfxImageEffectOutputClipName));
    output->releaseOutputImage();
    ImageEffect::Image *image = output->getImage(0., nullptr);
    MyHost::MyImage *out = dynamic_cast<MyHost::MyImage *>(image);
    {
      GL::CurrentContext current(context);
      GL::RenderSession session(attachment, current);
      if (session.ok() && out) {
        GL::Texture &texture = session.setOutput(*image, inner);
        const bool isFloat = out->getBytesPerComponent() == 4;
        bool textureCleared = true; // (the texture itself, read as float: 0 for a byte or short output)
        if (!isFloat) {
          TestImage t(texture.bounds(), GL::PixelDepth::Float, texture.components(), 0, false);
          texture.readback(t.rect);
          const std::vector<char> zeros(t.memory.size(), 0);
          textureCleared = std::memcmp(t.memory.data(), zeros.data(), zeros.size()) == 0;
        }
        const size_t pixel = static_cast<size_t>(out->getNComponents() * out->getBytesPerComponent());
        unsigned char *outside = const_cast<unsigned char *>(out->getPixelData(40, 30));
        std::vector<unsigned char> marker(pixel, 0x5A);
        std::memcpy(outside, marker.data(), pixel); // (after setOutput())
        session.readOutput();
        const bool kept = std::memcmp(out->getPixelData(40, 30), marker.data(), pixel) == 0;
        // inside: the cleared texture (transparent black, or floatBits)
        bool cleared = textureCleared;
        for (int c = 0; c < out->getNComponents(); ++c) {
          const float v = out->getComponentFloat(10, 10, c);
          std::uint32_t bits;
          std::memcpy(&bits, &v, sizeof bits);
          cleared = cleared && (isFloat ? bits == floatBits : v == 0.f);
        }
        check("readOutput() with a render window smaller than the output image: a pixel outside it, changed after "
              "setOutput(), keeps its value, and the window is read back, cleared to " +
                (isFloat ? GPUChecks::hexBits(floatBits) : std::string("0")) + " (" +
                image->getStringProperty(kOfxImageEffectPropPixelDepth) + ")",
              kept && cleared);
      } else {
        check("a RenderSession and an output image for the readback window check", false);
      }
    }
    image->releaseReference();
    instance.clearRenderState();
  }

  /// a RenderSession of the instance on context (no render): ok()
  bool attachOn(GL::Attachment &attachment, GL::Context &context)
  {
    GL::CurrentContext current(context);
    GL::RenderSession session(attachment, current);
    return session.ok();
  }

  /// Two threads swap two instances between c1 and c2 at the same time (each holds the context
  /// the other's instance is attached to), and an instance switches context in a scope nested in
  /// another scope of the thread (a host rendering an input in getImage()). Detached and Attached
  /// must run with the right context really current, without deadlock.
  /// #362.
  void checkCrosswiseAndNested(ImageEffect::ImageEffectPlugin *plugin, GLTestInstance &x, GL::Context &c1, GL::Context &c2)
  {
    GLTestInstance *y = dynamic_cast<GLTestInstance *>(plugin->createInstance(kOfxImageEffectContextFilter, NULL));
    check("a second instance", y != nullptr && y->createInstanceAction() != kOfxStatFailed);
    if (!y) {
      return;
    }
    {
      GL::Attachment ax(x), ay(*y);
      x.actions.clear();
      check("x attached to c1, y to c2", attachOn(ax, c1) && attachOn(ay, c2));
      std::atomic<int> done(0);
      bool sx = false, sy = false;
      std::thread t1([&] { sx = attachOn(ax, c2); ++done; });
      std::thread t2([&] { sy = attachOn(ay, c1); ++done; });
      for (int i = 0; i < 400 && done < 2; ++i) {
        std::this_thread::sleep_for(std::chrono::milliseconds(50));
      }
      if (done < 2) {
        check("two threads swapping instances between two contexts: no deadlock (20 s)", false);
        std::fflush(stdout);
        std::_Exit(1);
      }
      t1.join();
      t2.join();
      check("crosswise: x Detached with c1 current, Attached with c2 current",
            sx && x.actions == std::vector<std::string>({ "attached:c1", "detached:c1", "attached:c2" }));
      check("crosswise: y Detached with c2 current, Attached with c1 current",
            sy && y->actions == std::vector<std::string>({ "attached:c2", "detached:c2", "attached:c1" }));

      // nested: x is attached to c2; this thread holds c1 in two scopes
      {
        GL::CurrentContext outer(c1);
        {
          GL::CurrentContext inner(c1);
          GL::RenderSession session(ax, inner);
          check("nested scope: x Detached with c2 current, then Attached with c1 current",
                session.ok() && x.actions.size() == 5 && x.actions[3] == "detached:c2" && x.actions[4] == "attached:c1");
          check("nested scope: c1 current again in the session (driver and bookkeeping)",
                currentNativeContext() == c1.nativeContext() && c1.isCurrent());
        }
        check("nested scope: c1 still current for the enclosing scope", currentNativeContext() == c1.nativeContext() && c1.isCurrent());
      }
    }
    y->destroyInstanceAction();
    delete y;
  }

  /// OFX 1.5.1, one context at a time: a render on c2 while one on c1 is in progress waits for it
  /// (without holding c2), then Detached on c1 and Attached on c2: "A host cannot call
  /// kOfxActionOpenGLContextAttached on the same instance without an intervening
  /// kOfxActionOpenGLContextDetached"
  /// #369.
  void checkSwitchWaits(GLTestInstance &instance, GL::Context &c1, GL::Context &c2)
  {
    instance.actions.clear();
    GL::Attachment attachment(instance);
    std::atomic<int> stage(0);
    std::thread t1([&] {
      GL::CurrentContext current(c1);
      GL::RenderSession session(attachment, current);
      stage = session.ok() ? 1 : -1;
      while (stage == 1) {
        std::this_thread::sleep_for(std::chrono::milliseconds(10));
      }
    });
    while (stage == 0) {
      std::this_thread::sleep_for(std::chrono::milliseconds(10));
    }
    std::atomic<bool> done(false);
    bool ok2 = false;
    std::thread t2([&] {
      GL::CurrentContext current(c2);
      GL::RenderSession session(attachment, current);
      ok2 = session.ok();
      done = true;
    });
    std::this_thread::sleep_for(std::chrono::milliseconds(300));
    const bool waited = !done && instance.actions == std::vector<std::string>({ "attached:c1" });
    stage = 2;
    t1.join();
    t2.join();
    check("one context at a time: a render on c2 waits for the one in progress on c1", waited);
    check("one context at a time: then Detached on c1 and Attached on c2",
          ok2 && instance.actions == std::vector<std::string>({ "attached:c1", "detached:c1", "attached:c2" }));
    check("one context at a time: detach() sends Detached on c2", attachment.detach() == kOfxStatOK && instance.actions.back() == "detached:c2");
    instance.actions.clear();
  }

  /// A plug-in that returns kNatronOfxImageEffectPropOpenGLContextData from Attached is attached to
  /// several contexts at once ("This permits running several parallel renders on different OpenGL
  /// contexts", ofxNatron.h): a render on c2 doesn't wait for one on c1, there is no Detached in
  /// between, each session gets its context's data, and detach() sends Detached on each context
  /// with it current and its data. (Natron builds; without the extension, OFX 1.5.1's one context
  /// at a time is checked by checkCrosswiseAndNested().)
  /// #368 (a Natron extension).
  void checkConcurrentAttachment(GLTestInstance &instance, GL::Context &c1, GL::Context &c2)
  {
#ifdef OFX_EXTENSIONS_NATRON
    instance.returnContextData = true;
    instance.actions.clear();
    {
      GL::Attachment attachment(instance);
      std::atomic<int> stage(0);
      bool ok1 = false, ok2 = false;
      void *d1 = nullptr, *d2 = nullptr;
      std::thread t1([&] {
        GL::CurrentContext current(c1);
        GL::RenderSession session(attachment, current);
        ok1 = session.ok();
        d1 = session.contextData();
        stage = 1;
        while (stage < 2) {
          std::this_thread::sleep_for(std::chrono::milliseconds(10));
        }
      });
      while (stage < 1) {
        std::this_thread::sleep_for(std::chrono::milliseconds(10));
      }
      std::atomic<bool> done(false);
      std::thread t2([&] {
        GL::CurrentContext current(c2);
        GL::RenderSession session(attachment, current);
        ok2 = session.ok();
        d2 = session.contextData();
        done = true;
      });
      for (int i = 0; i < 100 && !done; ++i) {
        std::this_thread::sleep_for(std::chrono::milliseconds(50));
      }
      check("with context data: a render on c2 runs while one on c1 is in progress (5 s)", done.load());
      stage = 2;
      t1.join();
      t2.join();
      check("with context data: attached to c1 and c2, no Detached in between, each session gets its data",
            ok1 && ok2 && attachment.contexts() == 2 && d1 && d2 && d1 != d2 &&
            instance.actions == std::vector<std::string>({ "attached:c1:1", "attached:c2:2" }));
      check("with context data: detach() sends Detached on each context, current, with its data",
            attachment.detach() == kOfxStatOK && attachment.contexts() == 0 && instance.actions.size() == 4 &&
            instance.actions[2] == "detached:c2:2" && instance.actions[3] == "detached:c1:1");
    }
    // a render on c1 joins while another thread's Attached on c2 runs (a concurrent attach),
    // without waiting for it: a nested render, which can't wait, would fail
    {
      GL::Attachment attachment(instance);
      void *d1 = nullptr;
      {
        GL::CurrentContext current(c1);
        GL::RenderSession session(attachment, current);
        d1 = session.contextData();
      }
      instance.blockAttached = true;
      std::thread t2([&] {
        GL::CurrentContext current(c2);
        GL::RenderSession session(attachment, current);
      });
      for (int i = 0; i < 500 && !instance.inAttached; ++i) {
        std::this_thread::sleep_for(std::chrono::milliseconds(10));
      }
      std::atomic<bool> done(false);
      bool joined = false;
      std::thread t1([&] {
        GL::CurrentContext current(c1);
        GL::RenderSession session(attachment, current);
        joined = session.ok() && d1 && session.contextData() == d1;
        done = true;
      });
      for (int i = 0; i < 100 && !done; ++i) {
        std::this_thread::sleep_for(std::chrono::milliseconds(50));
      }
      check("with context data: a render on c1 joins while Attached runs on c2 on another thread (5 s)",
            instance.inAttached.load() && done.load() && joined);
      instance.blockAttached = false;
      t1.join();
      t2.join();
      check("with context data: then attached to c1 and c2", attachment.contexts() == 2 && attachment.detach() == kOfxStatOK);
    }
    // mixed: data on c1, NULL on c2. The plug-in is then "supposed to follow the OpenFX spec, and
    // will have to be detached/attached when switching the render context" (ofxNatron.h), and "A
    // host cannot call kOfxActionOpenGLContextAttached on the same instance without an
    // intervening kOfxActionOpenGLContextDetached" (OFX 1.5.1): the next render detaches it from
    // every other context; on c1 or c2 it stays attached there (no Detached and Attached again)
    std::unique_ptr<GL::Context> c3 = GL::createContext(GL::Hooks(), gBackends);
    check("a third context", c3 != nullptr);
    if (c3) {
      gContexts[2] = c3.get();
      struct Case {
        GL::Context *context;
        const char *name;
        std::vector<std::string> then; ///< the actions after attached:c1:k, attached:c2 ("k": c1's data)
        std::string detached;          ///< then sent by detach()
      };
      const Case cases[] = {
        { c3.get(), "c3", { "detached:c2", "detached:c1:k", "attached:c3" }, "detached:c3" },
        { &c1, "c1", { "detached:c2" }, "detached:c1:k" },
        { &c2, "c2", { "detached:c1:k" }, "detached:c2" },
      };
      for (const Case &c : cases) {
        instance.returnContextData = true;
        instance.actions.clear();
        GL::Attachment attachment(instance);
        bool ok = true;
        {
          GL::CurrentContext current(c1);
          GL::RenderSession session(attachment, current);
          ok = ok && session.ok();
        }
        const std::string k = std::to_string(instance.contextDataCount);
        instance.returnContextData = false;
        {
          GL::CurrentContext current(c2);
          GL::RenderSession session(attachment, current);
          ok = ok && session.ok();
        }
        check(std::string("mixed: data on c1, then NULL on c2 attaches c2 too (then ") + c.name + ")",
              ok && attachment.contexts() == 2);
        void *data = nullptr;
        {
          GL::CurrentContext current(*c.context);
          GL::RenderSession session(attachment, current);
          ok = ok && session.ok();
          data = session.contextData();
        }
        std::vector<std::string> expected = { "attached:c1:" + k, "attached:c2" };
        for (std::string a : c.then) {
          if (a.back() == 'k') {
            a.replace(a.size() - 1, 1, k);
          }
          expected.push_back(a);
        }
        std::string last = c.detached;
        if (last.back() == 'k') {
          last.replace(last.size() - 1, 1, k);
        }
        const bool withData = c.context == &c1;
        check(std::string("mixed: a render on ") + c.name + " leaves it attached to " + c.name + " only: " +
                (c.context == c3.get() ? "Detached on c2 and c1, then Attached on c3"
                                       : withData ? "Detached on c2, nothing on c1 (its data kept)"
                                                  : "Detached on c1, nothing on c2"),
              ok && attachment.contexts() == 1 && attachment.context() == c.context && instance.actions == expected &&
                (withData ? data != nullptr : data == nullptr));
        check(std::string("mixed: then detach() sends Detached on ") + c.name,
              attachment.detach() == kOfxStatOK && instance.actions.size() == expected.size() + 1 && instance.actions.back() == last);
      }
      gContexts[2] = nullptr;
    }
    instance.returnContextData = false;
    instance.actions.clear();
#else
    (void)instance;
    (void)c1;
    (void)c2;
#endif
  }

  /// One render action at a time per context: during the plug-in's fetch, a render on another
  /// thread gets another context (tryAcquire(), up to the maximum) or none (then the CPU), never
  /// the reserved one, and never waits; a render with the same key waits for the end of the
  /// render action.
  /// #362.
  void checkExclusiveContext(GLTestInstance &instance)
  {
    GL::Hooks hooks;
    const OfxRectI window = { 0, 0, 64, 48 };
    int key = 0;
    {
      GL::ContextPool pool([hooks] { return GL::createContext(hooks, gBackends); }, 2);
      GL::ContextPool::Lease lease(pool, &key);
      check("a pool context", lease.context() != nullptr);
      if (!lease.context()) {
        return;
      }
      GL::Attachment attachment(instance);
      instance.fetch = GLTestInstance::Fetch::TryOwnKey;
      instance.fetchPool = &pool;
      instance.fetchContext = nullptr;
      instance.fetchRendered = false;
      RenderResult r = glRender(instance, attachment, *lease.context(), window, "checker:5");
      check("a fetch rendering on another thread: another context (tryAcquire), current there, and the render is right (" +
            describeError(r) + ")", instance.fetchContext && instance.fetchContext != lease.context() &&
            instance.fetchRendered && r.status == kOfxStatOK && r.maxError <= 1e-3f);

      instance.fetch = GLTestInstance::Fetch::SameKey;
      instance.fetchKey = &key;
      instance.sameKeyDuringRender = true;
      instance.sameKeyGot = false;
      r = glRender(instance, attachment, *lease.context(), window, "checker:5");
      if (instance.fetchThread.joinable()) {
        instance.fetchThread.join();
      }
      check("a render with the same key on another thread waits for the end of the render action (" + describeError(r) + ")",
            instance.sameKeyGot && !instance.sameKeyDuringRender && r.status == kOfxStatOK && r.maxError <= 1e-3f);
    }
    {
      GL::ContextPool pool([hooks] { return GL::createContext(hooks, gBackends); }, 1);
      GL::ContextPool::Lease lease(pool, &key);
      if (!lease.context()) {
        return;
      }
      GL::Attachment attachment(instance);
      instance.fetch = GLTestInstance::Fetch::TryOwnKey;
      instance.fetchPool = &pool;
      instance.fetchContext = lease.context();
      RenderResult r = glRender(instance, attachment, *lease.context(), window, "checker:5");
      check("a fetch rendering on another thread with no context left: tryAcquire() gives none (the CPU), at once (" +
            describeError(r) + ")",
            instance.fetchContext == nullptr && r.status == kOfxStatOK && r.maxError <= 1e-3f);
    }
  }

  /// Renders on other threads during a fetch of an OpenGL render on context b, of an instance y
  /// attached to b (an earlier render of that input attached it there). The fetch keeps b
  /// reserved until its tile renders are done.
  /// - A tile render of the fetch (GL::FetchRenderScope), its switch started in the fetch, or
  ///   before the fetch reserved b: its RenderSession fails at once instead of waiting for b. y
  ///   stays attached to b, OpenGL isn't refused for it (Attachment::failed()), the tile render's
  ///   context is current again, and the fetching render is right.
  /// - An unrelated render on another thread (another render tree, not marked): it waits for b
  ///   until the fetching render ends, then switches y (Detached, then Attached), as before.
  /// - Both: the unrelated render's switch of y waits for b, and the fetch's tile render of y
  ///   fails at once instead of waiting for that switch; then the unrelated render switches y.
  /// Each without its part of the fix deadlocks (the 10 s watchdog of the fetch's tile renders;
  /// the unmarked workers and the joins have none: ctest's timeout).
  /// #527.
  void checkSwitchFromReserved(ImageEffect::ImageEffectPlugin *plugin, GLTestInstance &x)
  {
    GLTestInstance *y = dynamic_cast<GLTestInstance *>(plugin->createInstance(kOfxImageEffectContextFilter, NULL));
    check("an instance for the renders on other threads", y != nullptr && y->createInstanceAction() != kOfxStatFailed);
    if (!y) {
      return;
    }
    GL::Hooks hooks;
    hooks.driverCall = countDriverCall;
    const OfxRectI window = { 0, 0, 64, 48 };
    int key = 0, k2 = 0, k3 = 0;
    {
      GL::ContextPool pool([hooks] { return GL::createContext(hooks, gBackends); }, 3);
      GL::ContextPool::Lease lease(pool, &key);
      GL::Context *const b = lease.context();
      // the other two contexts, made now (no driver call of a worker for a new context)
      const bool three = b && pool.tryAcquire(&k2) && pool.tryAcquire(&k3);
      pool.release(&k2);
      pool.release(&k3);
      check("a pool of 3 contexts", three && pool.size() == 3);
      GL::Attachment ax(x), ay(*y); // (before the pool's end)
      const auto isDetached = [](const std::string &a) { return a.compare(0, 9, "detached:") == 0; };
      const auto isAttached = [](const std::string &a) { return a.compare(0, 9, "attached:") == 0; };
      // y attached to b, then a render of x on b whose fetch runs workers
      const auto run = [&](const std::vector<Worker *> &workers, const std::string &what) {
        check("y attached to the fetching render's context" + what, attachOn(ay, *b) && ay.context() == b);
        y->actions.clear();
        for (Worker *w : workers) {
          w->pool = &pool;
          w->attachment = &ay;
        }
        x.workers = workers;
        x.fetch = GLTestInstance::Fetch::Workers;
        const RenderResult r = glRender(x, ax, *b, window, "checker:5");
        for (Worker *w : workers) {
          if (w->thread.joinable()) {
            w->thread.join();
          }
        }
        x.workers.clear();
        x.fetch = GLTestInstance::Fetch::None;
        check("... the fetching render is right" + what + " (" + describeError(r) + ")",
              r.status == kOfxStatOK && r.maxError <= 1e-3f);
      };
      // a tile render that failed at once: y still on b, no Detached
      const auto failedFast = [&](const Worker &w) {
        return w.done && w.context && w.context != b && w.status == kOfxStatFailed && w.currentAgain &&
          ay.context() == b && ay.contexts() == 1 && !ay.failed() &&
          std::none_of(y->actions.begin(), y->actions.end(), isDetached);
      };
      // an unrelated render that waited for the fetching render, then switched y
      const auto waitedThenSwitched = [&](const Worker &w) {
        const bool attached = w.status == kOfxStatOK || w.status == kOfxStatReplyDefault; // (RenderSession::ok())
        return w.waitingAtFetchEnd && w.context && attached && ay.context() == w.context &&
          !ay.failed() && y->actions.size() >= 2 && isDetached(y->actions[y->actions.size() - 2]) &&
          isAttached(y->actions.back());
      };
      for (const bool beforeFetch : { false, true }) {
        if (!three) {
          break;
        }
        const std::string what = beforeFetch ? " (its switch started before the fetch)" : "";
        Worker tile;
        tile.beforeFetch = beforeFetch;
        run({ &tile }, what);
        check("a fetch's tile render of an instance attached to the reserved context: another context, its "
              "RenderSession fails at once (kOfxStatFailed), still attached there, OpenGL not refused, its "
              "context current again" + what,
              failedFast(tile));
      }
      if (three) {
        Worker other;
        other.marked = false;
        run({ &other }, " (an unrelated render)");
        check("an unrelated render on another thread (not marked) of an instance attached to the reserved "
              "context: it waits for the fetching render, then Detached and Attached on its context",
              waitedThenSwitched(other));
      }
      if (three) {
        Worker other, tile;
        other.marked = false;
        other.beforeFetch = true;
        run({ &other, &tile }, " (an unrelated switch, then a tile render)");
        check("an unrelated render's switch waits for the reserved context, and the fetch's tile render of the same "
              "instance fails at once instead of waiting for that switch",
              tile.done && tile.context && tile.status == kOfxStatFailed && tile.currentAgain);
        check("... then the unrelated render switches the instance", waitedThenSwitched(other));
      }
    }
    y->destroyInstanceAction();
    delete y;
  }

  /// Marked renders (GL::FetchRenderScope) of one instance y on several threads, outside a fetch,
  /// wait for each other's switches and for the phases of an unmarked switch that wait for no
  /// reserved context, as unmarked renders do, and all succeed:
  /// - y not attached, an unmarked render of it held in its first Attached: a marked render of y
  ///   on another thread waits, then switches y;
  /// - y attached to a free context (held by no thread), a marked render of it held in its
  ///   Detached there: another marked render waits, then switches y;
  /// - y attached to a free context, an unmarked render switching it away, held in its Attached
  ///   after its Detached there (its detach phase is over): a marked render waits, then
  ///   switches y;
  /// - y not attached, three marked renders: the first held in its first Attached, the other two
  ///   wait; all three succeed (the first attach by several tile threads).
  /// A waiting worker released its own context (its second driver call); one that fails gives up
  /// before that.
  /// #527.
  void checkMarkedRendersWait(ImageEffect::ImageEffectPlugin *plugin)
  {
    GLTestInstance *y = dynamic_cast<GLTestInstance *>(plugin->createInstance(kOfxImageEffectContextFilter, NULL));
    check("an instance for the marked renders", y != nullptr && y->createInstanceAction() != kOfxStatFailed);
    if (!y) {
      return;
    }
    GL::Hooks hooks;
    hooks.driverCall = countDriverCall;
    {
      GL::ContextPool pool([hooks] { return GL::createContext(hooks, gBackends); }, 4);
      int keys[4] = { 0, 0, 0, 0 };
      bool four = true;
      for (int &k : keys) {
        four = four && pool.tryAcquire(&k) != nullptr; // (made now: no driver call of a worker for a new context)
      }
      for (int &k : keys) {
        pool.release(&k);
      }
      check("a pool of 4 contexts", four && pool.size() == 4);
      GL::Attachment ay(*y);
      const auto ok = [](const Worker &w) {
        return w.done && w.context && (w.status == kOfxStatOK || w.status == kOfxStatReplyDefault) && w.currentAgain;
      };
      const auto prepare = [&](Worker &w, bool marked) {
        w.pool = &pool;
        w.attachment = &ay;
        w.marked = marked;
      };
      // the first worker, held in Attached or Detached (gate), then the others, which must wait
      const auto run = [&](Worker &first, std::atomic<bool> &gate, std::atomic<bool> &inGate,
                           const std::vector<Worker *> &others) {
        gate = true;
        first.thread = std::thread(runWorker, std::ref(first));
        const bool held = waitUntil([&] { return inGate.load(); }, 10000);
        bool waited = held;
        for (Worker *w : others) {
          startWorker(*w);
          waited = waited && !w->done; // (gave up its context, and waits)
        }
        gate = false;
        first.thread.join();
        for (Worker *w : others) {
          w->thread.join();
        }
        return waited;
      };
      if (four) {
        Worker unmarked, tile;
        prepare(unmarked, false);
        prepare(tile, true);
        const bool waited = run(unmarked, y->blockAttached, y->inAttached, { &tile });
        check("a marked render waits for an unmarked first Attached of its instance on another thread, then "
              "switches it",
              waited && ok(unmarked) && ok(tile) && ay.context() == tile.context && !ay.failed());
      }
      if (four) {
        // y attached to a free context that this thread's lease keeps from the workers
        int key = 0;
        GL::ContextPool::Lease lease(pool, &key);
        check("the instance attached to a free context", lease.context() && attachOn(ay, *lease.context()));
        Worker first, second;
        prepare(first, true);
        prepare(second, true);
        const bool waited = run(first, y->blockDetached, y->inDetached, { &second });
        check("a marked render waits for another marked switch of its instance (held in its Detached), then "
              "switches it",
              waited && ok(first) && ok(second) && ay.context() == second.context && !ay.failed());
      }
      if (four) {
        // an unmarked switch away from that free context, held in its Attached after its Detached:
        // its detach phase is over, so a marked render waits
        int key = 0;
        GL::ContextPool::Lease lease(pool, &key);
        check("the instance attached to a free context again", lease.context() && attachOn(ay, *lease.context()));
        Worker unmarked, tile;
        prepare(unmarked, false);
        prepare(tile, true);
        const bool waited = run(unmarked, y->blockAttached, y->inAttached, { &tile });
        check("a marked render waits for an unmarked switch of its instance held in its Attached (after its "
              "Detached), then switches it",
              waited && ok(unmarked) && ok(tile) && ay.context() == tile.context && !ay.failed());
      }
      if (four) {
        ay.detach();
        Worker tiles[3];
        for (Worker &w : tiles) {
          prepare(w, true);
        }
        const bool waited = run(tiles[0], y->blockAttached, y->inAttached, { &tiles[1], &tiles[2] });
        check("the first attach of an instance by three marked renders on three threads: the others wait for the "
              "first Attached, and all three succeed",
              waited && ok(tiles[0]) && ok(tiles[1]) && ok(tiles[2]) && ay.contexts() == 1 && !ay.failed());
      }
    }
    y->destroyInstanceAction();
    delete y;
  }

  /// setMaxContexts() lowered from 4 to 1, also below the number of contexts in use: the four
  /// contexts stay allocated, those lent stay with their renders, and no other is lent until
  /// fewer than the maximum are in use (tryAcquire() gives none, acquire() waits); raising it
  /// wakes a waiting acquire()
  /// #368.
  void checkPoolLowered()
  {
    GL::Hooks hooks;
    GL::ContextPool pool([hooks] { return GL::createContext(hooks, gBackends); }, 4);
    int keys[5] = { 0, 0, 0, 0, 0 };
    std::unique_ptr<GL::ContextPool::Lease> leases[4];
    for (int i = 0; i < 4; ++i) {
      leases[i].reset(new GL::ContextPool::Lease(pool, &keys[i]));
    }
    check("a pool of 4: 4 contexts lent", pool.size() == 4 && leases[3]->context() != nullptr);
    leases[3].reset();
    pool.setMaxContexts(1); // (3 in use)
    check("setMaxContexts(1) with 3 in use: maxContexts() is 1, the 4 contexts stay",
          pool.maxContexts() == 1 && pool.size() == 4);
    GL::Context *const held = leases[0]->context();
    check("setMaxContexts(1) with 3 in use: a render holding one keeps it, no idle one is lent",
          pool.tryAcquire(&keys[0]) == held && pool.tryAcquire(&keys[4]) == nullptr);
    pool.release(&keys[0]); // (the tryAcquire() above)
    leases[1].reset();
    check("setMaxContexts(1) with 2 in use: still none lent", pool.tryAcquire(&keys[4]) == nullptr);
    leases[2].reset();
    {
      std::atomic<bool> got(false);
      std::thread waiter([&] {
        GL::ContextPool::Lease other(pool, &keys[4]);
        got = other.context() != nullptr;
      });
      std::this_thread::sleep_for(std::chrono::milliseconds(200));
      check("setMaxContexts(1) with 1 in use: tryAcquire() gives none, acquire() waits",
            pool.tryAcquire(&keys[3]) == nullptr && !got.load());
      leases[0].reset();
      waiter.join();
      check("setMaxContexts(1): acquire() gets one after the release", got.load());
    }
    {
      GL::ContextPool::Lease first(pool, &keys[0]);
      std::atomic<bool> got(false);
      std::thread waiter([&] {
        GL::ContextPool::Lease other(pool, &keys[1]);
        got = other.context() != nullptr && other.context() != first.context();
      });
      std::this_thread::sleep_for(std::chrono::milliseconds(200));
      const bool waited = !got.load();
      pool.setMaxContexts(2);
      waiter.join();
      check("setMaxContexts(2): a waiting acquire() gets a second context", waited && got.load() && pool.size() == 4);
    }
  }

  /// flushResources: ContextPool::releaseIdle() destroys the idle contexts that no instance is
  /// attached to; the suite's flushResources returns kOfxStatOK if the host released something,
  /// else kOfxStatReplyDefault (also without a host, and when the host throws)
  /// #387.
  void checkFlushResources(GLTestHost &host, GLTestInstance &instance)
  {
    const OfxImageEffectOpenGLRenderSuiteV1 *suite =
      static_cast<const OfxImageEffectOpenGLRenderSuiteV1 *>(host.fetchSuite(kOfxOpenGLRenderSuite, 1));
    check("the OpenGL render suite", suite && suite->flushResources);
    if (!suite || !suite->flushResources) {
      return;
    }
    check("flushResources, hostDemo's host (one context in use): kOfxStatReplyDefault",
          suite->flushResources() == kOfxStatReplyDefault);
    GL::Hooks hooks;
    GL::ContextPool pool([hooks] { return GL::createContext(hooks, gBackends); }, 2);
    host.pool = &pool;
    int keys[2] = { 0, 0 };
    {
      GL::ContextPool::Lease a(pool, &keys[0]);
      {
        GL::ContextPool::Lease b(pool, &keys[1]);
        check("a pool of 2: 2 contexts", a.context() && b.context() && pool.size() == 2);
      }
      // one idle, one lent: "When a plug-in fails to allocate GPU resources, it can call this
      // function to request the host to flush its GPU resources if it holds any"
      check("flushResources with an idle context: kOfxStatOK, \"the host has actually released some resources\"",
            suite->flushResources() == kOfxStatOK && pool.size() == 1 && a.context() != nullptr);
      check("flushResources again (the other context is lent): kOfxStatReplyDefault, \"nothing the host could do..\"",
            suite->flushResources() == kOfxStatReplyDefault && pool.size() == 1);
      {
        GL::ContextPool::Lease b(pool, &keys[1]);
        check("acquire() after a flush: a new context", b.context() && pool.size() == 2);
      }
    }
    // a context an instance is attached to stays (Detached must be sent on it first)
    {
      GL::Attachment attachment(instance);
      GL::Context *attached = nullptr;
      {
        GL::ContextPool::Lease lease(pool, &keys[0]);
        GL::CurrentContext current(*lease.context());
        GL::RenderSession session(attachment, current);
        attached = session.ok() ? lease.context() : nullptr;
      }
      check("an instance attached to a pool context", attached && attached->attachments() == 1);
      const int kept = pool.releaseIdle();
      check("releaseIdle(): the context the instance is attached to stays, the other one goes",
            kept == 1 && pool.size() == 1);
      attachment.detach();
      check("after Detached: no attachment, released", attached && attached->attachments() == 0 &&
            suite->flushResources() == kOfxStatOK && pool.size() == 0);
    }
    host.pool = nullptr;
    // the C boundary: no host, a host that throws
    ImageEffect::Host *const saved = ImageEffect::gImageEffectHost;
    ImageEffect::gImageEffectHost = nullptr;
    check("flushResources without a host: kOfxStatReplyDefault", suite->flushResources() == kOfxStatReplyDefault);
    ImageEffect::gImageEffectHost = saved;
    host.throwOnFlush = true;
    check("flushResources when the host throws: kOfxStatReplyDefault, no exception to the plug-in",
          suite->flushResources() == kOfxStatReplyDefault);
    host.throwOnFlush = false;
  }

  /// a thread's flag, set by another thread, waited for at most deadline: true if it was set
  bool waitFor(const std::atomic<bool> &flag, std::chrono::milliseconds deadline = std::chrono::milliseconds(2000))
  {
    const auto end = std::chrono::steady_clock::now() + deadline;
    while (!flag && std::chrono::steady_clock::now() < end) {
      std::this_thread::sleep_for(std::chrono::milliseconds(5));
    }
    return flag;
  }

  typedef void (OFXH_GLAPIENTRY *GenNamesFn)(int, unsigned int *);
  typedef void (OFXH_GLAPIENTRY *DeleteNamesFn)(int, const unsigned int *);

  /// ContextPool::trimUnclaimedTexturePools() on the contexts instances are attached to (a host
  /// such as Natron keeps an instance attached to its last context until it deletes it): one that
  /// no render is lent and no thread holds or reserves is made current on the trimming thread and
  /// its idle textures deleted, the thread's previous context current again, the instance still
  /// attached (no Detached), the plug-in's bindings left as they were; one that a render is lent,
  /// or that another thread holds or reserves, is only asked to delete them when it is next
  /// current; while one is trimmed, an acquire() of it and a detach() of its instance wait until
  /// the trim gives it back, and releaseIdle() keeps it. On fake contexts (which contexts the
  /// trim makes current, what waits for it) and on a pool of real ones (the textures, the
  /// bindings, the previous context).
  void checkTrimAttached(GLTestInstance &instance)
  {
    {
      GL::ContextPool pool([] { return std::unique_ptr<GL::Context>(new FakeContext); }, 1);
      GL::Attachment attachment(instance); // (destroyed before the pool)
      int a = 0, b = 0;
      FakeContext *fa = nullptr;
      {
        GL::ContextPool::Lease lease(pool, &a);
        fa = static_cast<FakeContext *>(lease.context());
        if (fa) {
          GL::CurrentContext current(*fa);
          GL::RenderSession session(attachment, current); // (no GL call: Attached only)
        }
      }
      if (!fa || fa->attachments() != 1 || attachment.context() != fa) {
        check("trimUnclaimedTexturePools(), attached: an instance attached to a fake context of a pool", false);
        return;
      }
      const std::size_t actions = instance.actions.size();
      int made = fa->made, saved = fa->saved, restored = fa->restored;
      bool trimmed = true;
      std::thread([&] { trimmed = pool.trimUnclaimedTexturePools(); }).join();
      check("trimUnclaimedTexturePools(), attached fake context lent to no render, held by no thread: made current "
            "once on the trimming thread, the saved context restored, the instance still attached, no Detached",
            !trimmed && fa->made == made + 1 && fa->saved == saved + 1 && fa->restored == restored + 1 &&
              fa->attachments() == 1 && attachment.context() == fa && instance.actions.size() == actions);

      {
        GL::ContextPool::Lease lease(pool, &b); // (the idle one: lent to a render)
        made = fa->made;
        std::thread([&] { pool.trimUnclaimedTexturePools(); }).join();
        check("... lent to a render: not made current", lease.context() == fa && fa->made == made);
      }
      for (const bool reserve : { false, true }) {
        // another thread holds it (current there), or reserves it (a suspended render)
        std::atomic<bool> holding{ false }, stop{ false }, done{ false };
        std::thread holder([&] {
          GL::CurrentContext there(*fa);
          if (reserve) {
            there.suspend();
          }
          holding = true;
          waitFor(stop, std::chrono::milliseconds(10000));
          if (reserve) {
            there.resume();
          }
        });
        waitFor(holding);
        made = fa->made;
        std::thread trimmer([&] {
          pool.trimUnclaimedTexturePools();
          done = true;
        });
        const bool returned = waitFor(done);
        const int madeDuring = fa->made;
        stop = true;
        holder.join();
        trimmer.join();
        check(std::string("... ") + (reserve ? "reserved by a suspended render" : "current") +
                " on another thread: the trim doesn't wait for it, and doesn't make it current",
              holding && returned && madeDuring == made && fa->made == made + (reserve ? 1 : 0));
      }

      // while it is trimmed: a detach() of the instance (Detached, with the context current) and
      // an acquire() (the pool's only context) wait until the trim gives it back; releaseIdle()
      // keeps it
      std::atomic<bool> armed{ true }, trimming{ false }, detached{ false }, acquired{ false };
      bool detachedDuring = true, acquiredDuring = true;
      int releasedDuring = -1, sizeDuring = 0;
      int doneAtTrim = -1, doneAtDetach = -1; // (fa->done: the trim released the context in between)
      GL::Context *got = nullptr;
      std::thread detacher, acquirer;
      fa->onMakeCurrent = [&] {
        if (!armed.exchange(false)) {
          if (doneAtDetach < 0) {
            doneAtDetach = fa->done; // (the detacher's own make-current, for Detached)
          }
          return;
        }
        trimming = true;
        doneAtTrim = fa->done;
        detacher = std::thread([&] {
          attachment.detach();
          detached = true;
        });
        acquirer = std::thread([&] {
          GL::ContextPool::Lease lease(pool, &b);
          got = lease.context();
          acquired = true;
        });
        std::this_thread::sleep_for(std::chrono::milliseconds(200));
        releasedDuring = pool.releaseIdle();
        sizeDuring = pool.size();
        detachedDuring = detached;
        acquiredDuring = acquired;
      };
      std::thread([&] { pool.trimUnclaimedTexturePools(); }).join();
      const bool wasTrimmed = trimming;
      if (detacher.joinable()) {
        detacher.join();
      }
      if (acquirer.joinable()) {
        acquirer.join();
      }
      fa->onMakeCurrent = nullptr;
      check("... while it is trimmed: a detach() of its instance and an acquire() of it wait, releaseIdle() keeps it",
            wasTrimmed && !detachedDuring && !acquiredDuring && releasedDuring == 0 && sizeDuring == 1);
      check("... after the trim: Detached sent once, with the context current on the detaching thread only after the "
            "trim released it; the instance detached, the acquire() gets the context",
            detached && acquired && got == fa && doneAtTrim >= 0 && doneAtDetach > doneAtTrim && fa->attachments() == 0 && attachment.context() == nullptr &&
              instance.actions.size() == actions + 1 && instance.actions.back().compare(0, 9, "detached:") == 0);
    }

    // a pool of a real context
    GL::Hooks hooks;
    GL::ContextPool pool([hooks] { return GL::createContext(hooks, gBackends); }, 1);
    GL::Attachment attachment(instance); // (destroyed before the pool)
    int k = 0;
    GL::Context *c = nullptr;
    const OfxRectI bounds = { 0, 0, 32, 24 };
    const unsigned int kTex2D = 0x0DE1, kTextureBinding2D = 0x8069, kFramebuffer = 0x8D40,
                       kFramebufferBinding = 0x8CA6;
    IsTextureFn isTexture = nullptr;
    BindTextureFn bindTexture = nullptr;
    GetIntegervFn getIntegerv = nullptr;
    GenNamesFn genTextures = nullptr, genFramebuffers = nullptr;
    BindFramebufferFn bindFramebuffer = nullptr;
    DeleteNamesFn deleteTextures = nullptr, deleteFramebuffers = nullptr;
    unsigned int idle = 0, own = 0, fbo = 0;
    bool attached = false;
    try {
      {
        GL::ContextPool::Lease lease(pool, &k);
        c = lease.context();
        if (c) {
          GL::CurrentContext current(*c);
          // (with the context current: WGL)
          auto f = [&](const char *name) { return c->getProcAddress(name); };
          isTexture = reinterpret_cast<IsTextureFn>(f("glIsTexture"));
          bindTexture = reinterpret_cast<BindTextureFn>(f("glBindTexture"));
          getIntegerv = reinterpret_cast<GetIntegervFn>(f("glGetIntegerv"));
          genTextures = reinterpret_cast<GenNamesFn>(f("glGenTextures"));
          genFramebuffers = reinterpret_cast<GenNamesFn>(f("glGenFramebuffers"));
          bindFramebuffer = reinterpret_cast<BindFramebufferFn>(f("glBindFramebuffer"));
          deleteTextures = reinterpret_cast<DeleteNamesFn>(f("glDeleteTextures"));
          deleteFramebuffers = reinterpret_cast<DeleteNamesFn>(f("glDeleteFramebuffers"));
          if (current.ok() && isTexture && bindTexture && getIntegerv && genTextures && genFramebuffers &&
              bindFramebuffer && deleteTextures && deleteFramebuffers) {
            {
              GL::RenderSession session(attachment, current);
              attached = session.ok();
            }
            {
              GL::Texture t(*c, bounds, GL::PixelDepth::Float, GL::Components::RGBA);
              idle = t.index(); // (given back: idle)
            }
            // what a plug-in may leave on its context between actions: a texture and a
            // framebuffer of its own, bound
            genTextures(1, &own);
            bindTexture(kTex2D, own);
            genFramebuffers(1, &fbo);
            bindFramebuffer(kFramebuffer, fbo);
          }
        }
      }
      if (!c || !attached || !own || !fbo || c->attachments() != 1 || c->texturePoolStats().idle != 1) {
        check("trimUnclaimedTexturePools(), attached: an instance attached to a pool context with an idle texture",
              false);
        return;
      }
      bool trimmed = false;
      void *before = nullptr, *after = nullptr, *hostNative = nullptr;
      std::unique_ptr<GL::Context> host;
#if defined(__APPLE__)
      host = GL::createContext(hooks, gBackends);
      hostNative = host ? host->nativeContext() : nullptr;
#endif
      std::thread([&] {
#if defined(__APPLE__)
        CGLSetCurrentContext(static_cast<CGLContextObj>(hostNative));
#endif
        before = currentNativeContext();
        trimmed = pool.trimUnclaimedTexturePools();
        after = currentNativeContext();
#if defined(__APPLE__)
        CGLSetCurrentContext(nullptr);
#endif
      }).join();
      check("trimUnclaimedTexturePools(), a context an instance is attached to, lent to no render: true, its idle "
            "texture deleted, the instance still attached",
            trimmed && c->texturePoolStats().idle == 0 && c->attachments() == 1 && attachment.context() == c);
      check("... and the thread's current context current again after (" +
              std::string(hostNative ? "the host's" : "none") + ")",
            before == hostNative && after == hostNative);
      {
        GL::CurrentContext current(*c);
        int texture = 0, framebuffer = 0;
        getIntegerv(kTextureBinding2D, &texture);
        getIntegerv(kFramebufferBinding, &framebuffer);
        check("... the texture is gone from the context, and the plug-in's texture and framebuffer still bound",
              current.ok() && !isTexture(idle) && isTexture(own) && texture == static_cast<int>(own) &&
                framebuffer == static_cast<int>(fbo));
      }
      {
        GL::ContextPool::Lease lease(pool, &k); // (lent to a render, current nowhere)
        {
          GL::CurrentContext current(*c);
          GL::Texture t(*c, bounds, GL::PixelDepth::Float, GL::Components::RGBA);
        }
        std::thread([&] { trimmed = pool.trimUnclaimedTexturePools(); }).join();
        check("... lent to a render: false, its idle texture kept", lease.context() == c && !trimmed &&
              c->texturePoolStats().idle == 1);
      }
      {
        GL::CurrentContext current(*c);
        check("... and deleted when it is next current", current.ok() && c->texturePoolStats().idle == 0);
        bindFramebuffer(kFramebuffer, 0);
        bindTexture(kTex2D, 0);
        deleteFramebuffers(1, &fbo);
        deleteTextures(1, &own);
      }
      attachment.detach();
    } catch (const std::exception &e) {
      check(std::string("trimUnclaimedTexturePools(), attached: ") + e.what(), false);
    }
  }

  /// the OpenGL statuses a plug-in may return: kOfxStatGLOutOfMemory from the render, and
  /// clipLoadTexture's kOfxStatErrMemory; an explicit clipLoadTexture format and a region; and the
  /// plug-in's switch of kOfxImageEffectPropOpenGLRenderSupported in kOfxActionInstanceChanged
  /// #387.
  void checkStatusesAndFormats(MyHost::Host &host, GLTestInstance &instance, GL::Attachment &attachment, GL::Context &context)
  {
    const OfxRectI window = { 0, 0, 64, 48 };
    Property::Set &props = instance.getProps();
    // the CPU retry (#387): "If a plug-in returns kOfxStatGLOutOfMemory, the host may choose to
    // free resources on the GPU and retry the OpenGL render, rather than immediately falling back
    // to CPU rendering"
    instance.forceRenderStatus = kOfxStatGLOutOfMemory;
    RenderResult r = glRender(instance, attachment, context, window, "checker:5");
    check("a render that returns kOfxStatGLOutOfMemory: OpenGL failed, the CPU retry allowed (\"true\")",
          r.status == kOfxStatGLOutOfMemory && r.glFailed && r.cpuRetry);
    props.setStringProperty(kOfxImageEffectPropOpenGLRenderSupported, "needed");
    r = glRender(instance, attachment, context, window, "checker:5");
    check("the same with \"needed\": no CPU retry", r.status == kOfxStatGLOutOfMemory && r.glFailed && !r.cpuRetry);
    props.setStringProperty(kOfxImageEffectPropOpenGLRenderSupported, "true");
    instance.forceRenderStatus = kOfxStatOK;
    // clipLoadTexture: "kOfxStatErrMemory - not enough OpenGL memory was available for the effect
    // to load the texture. The plug-in should abort the GL render and return kOfxStatErrMemory,
    // after which the host can decide to retry the operation with CPU based processing."
    instance.inputOutOfMemory = true;
    r = glRender(instance, attachment, context, window, "checker:5");
    instance.inputOutOfMemory = false;
    check("an input texture out of memory: clipLoadTexture's kOfxStatErrMemory returned by the plug-in, OpenGL "
          "failed, the CPU retry allowed", r.status == kOfxStatErrMemory && r.glFailed && r.cpuRetry && r.liveTextures == 0);

    // "When a specific format is requested, the host ensures it gives the requested format";
    // "If the region parameter is set to non-NULL, then it will be clipped to the clip's Region of
    // Definition for the given time. The returned image will be at least as big as this region."
    const OfxImageEffectOpenGLRenderSuiteV1 *suite =
      static_cast<const OfxImageEffectOpenGLRenderSuiteV1 *>(host.fetchSuite(kOfxOpenGLRenderSuite, 1));
    const OfxPropertySuiteV1 *ps = static_cast<const OfxPropertySuiteV1 *>(host.fetchSuite(kOfxPropertySuite, 1));

    // an input wider than the context's GL_MAX_TEXTURE_SIZE: not enough OpenGL memory too,
    // kOfxStatErrMemory, not kOfxStatFailed, which is for an image that "does not exist in the
    // clip at the indicated time and/or region" (clipLoadTexture; #430): a load of the whole
    // input (an explicit region: the render action's own loads get the render window's images)
    const int maxSize = context.info().maxTextureSize;
    if (maxSize > 0) {
      const double par = instance.getProjectPixelAspectRatio(); // ("rod:" and the region are canonical)
      const double width = std::ceil((maxSize + 1) * par) + 1.;
      const std::string wide = "rod:0,0," + std::to_string(static_cast<long>(width)) + ",1";
      const OfxRectD whole = { 0., 0., width, 1. };
      OfxStatus loadStatus = kOfxStatOK;
      bool noTexture = false, inputFailed = false, cpuRetry = false;
      r = glRender(instance, attachment, context, window, wide, false,
                   [&](GL::RenderSession &session, MyHost::MyClipInstance &source) {
        OfxPropertySetHandle tex = reinterpret_cast<OfxPropertySetHandle>(&source); // (must be set to NULL)
        loadStatus = suite->clipLoadTexture(source.getHandle(), 0., nullptr, &whole, &tex);
        noTexture = tex == nullptr;
        inputFailed = session.inputFailed();
        cpuRetry = GL::cpuRetryAllowed(instance, session, loadStatus);
      });
      check("an input texture larger than GL_MAX_TEXTURE_SIZE: clipLoadTexture's kOfxStatErrMemory, no texture, "
            "an input failure, the CPU retry allowed",
            r.status == kOfxStatOK && loadStatus == kOfxStatErrMemory && noTexture && inputFailed && cpuRetry);

      // the output: a render window wider than the limit, in setOutput(): std::bad_alloc (the host's
      // CPU retry), whose what() says why (Texture::TooLarge), as the hosts print it
      const OfxPointD one = { 1., 1. };
      const OfxRectI wideWindow = { 0, 0, maxSize + 2, 1 };
      std::map<ImageEffect::ClipInstance *, OfxRectD> rois;
      instance.setRenderState(one, wideWindow, rois);
      MyHost::MyClipInstance *output = dynamic_cast<MyHost::MyClipInstance *>(instance.getClip(kOfxImageEffectOutputClipName));
      output->releaseOutputImage();
      ImageEffect::Image *outputImage = output->getImage(0., nullptr);
      std::string what;
      bool badAlloc = false;
      if (outputImage) {
        GL::CurrentContext current(context);
        GL::RenderSession session(attachment, current);
        try {
          session.setOutput(*outputImage, wideWindow);
        } catch (const std::bad_alloc &e) {
          badAlloc = true;
          what = e.what();
        } catch (const std::exception &e) {
          what = e.what();
        }
        outputImage->releaseReference();
      }
      instance.clearRenderState();
      check("an output render window larger than GL_MAX_TEXTURE_SIZE: setOutput() throws std::bad_alloc, whose what() "
            "is \"OpenGL: no texture of size WxH (GL_MAX_TEXTURE_SIZE n)\" (got \"" + what + "\")",
            badAlloc && what == "OpenGL: no texture of size " + std::to_string(maxSize + 2) + "x1 (GL_MAX_TEXTURE_SIZE " +
                                std::to_string(maxSize) + ")");
    }

    std::vector<std::pair<std::string, bool>> results;
    const OfxRectD region = { 8., 4., 24., 20. };
    r = glRender(instance, attachment, context, window, "checker:5", false,
                 [&](GL::RenderSession &session, MyHost::MyClipInstance &source) {
      for (const char *depth : { kOfxBitDepthByte, kOfxBitDepthShort, kOfxBitDepthHalf, kOfxBitDepthFloat }) {
        OfxPropertySetHandle tex = nullptr;
        const OfxStatus st = suite->clipLoadTexture(source.getHandle(), 0., depth, &region, &tex);
        bool ok = st == kOfxStatOK && tex;
        std::string got = "status " + std::to_string(st);
        if (ok) {
          const char *d = nullptr;
          int b[4] = { 0, 0, 0, 0 };
          ps->propGetString(tex, kOfxImageEffectPropPixelDepth, 0, &d);
          ps->propGetIntN(tex, kOfxImagePropBounds, 4, b);
          got = std::string(d ? d : "no depth") + ", bounds (" + std::to_string(b[0]) + ", " + std::to_string(b[1]) + ", " +
            std::to_string(b[2]) + ", " + std::to_string(b[3]) + ")";
          // the region in pixels (render scale 1, the project's PAR)
          const OfxPointD one = { 1., 1. };
          const OfxRectI p = MyHost::canonicalToPixelEnclosing(region, one, instance.getProjectPixelAspectRatio());
          ok = d && std::string(d) == depth && b[0] <= p.x1 && b[1] <= p.y1 && b[2] >= p.x2 && b[3] >= p.y2;
          suite->clipFreeTexture(tex);
        }
        results.emplace_back(std::string("clipLoadTexture(format ") + depth + ", a region): a texture of that depth, at "
                             "least the region in pixels (" + got + ")", ok);
      }
      results.emplace_back("those textures: no input failure", !session.inputFailed());
      for (const char *bad : { kOfxBitDepthNone, "OfxBitDepthWord", "" }) {
        OfxPropertySetHandle tex = reinterpret_cast<OfxPropertySetHandle>(&source); // (not NULL: must be set)
        const int fetches = instance.inputFetches;
        const OfxStatus st = suite->clipLoadTexture(source.getHandle(), 0., bad, nullptr, &tex);
        results.emplace_back(std::string("clipLoadTexture(format \"") + bad + "\", not a texture depth): kOfxStatFailed, "
                             "no texture, the input not fetched, the render's input failed (no silent fallback)",
                             st == kOfxStatFailed && tex == nullptr && session.inputFailed() &&
                             instance.inputFetches == fetches);
      }
    });
    check("the render of the format checks", r.status == kOfxStatOK);
    for (const auto &c : results) {
      check(c.first, c.second);
    }

    // kOfxImageEffectPropOpenGLRenderSupported, "plug-in instance change (read/write)": the
    // plug-in switches it in kOfxActionInstanceChanged, the next render follows
    const std::string descriptorValue = instance.getDescriptor().getProps().getStringProperty(kOfxImageEffectPropOpenGLRenderSupported);
    const OfxPointD scale = { 1., 1. };
    for (const char *value : { "false", "true" }) {
      instance.switchOpenGLTo = value;
      instance.switchStatus = kOfxStatFailed;
      instance.beginInstanceChangedAction(kOfxChangeUserEdited);
      instance.paramInstanceChangedAction("scale", kOfxChangeUserEdited, 0., scale);
      instance.endInstanceChangedAction(kOfxChangeUserEdited);
      const bool on = std::string(value) == "true";
      check(std::string("kOfxActionInstanceChanged sets kOfxImageEffectPropOpenGLRenderSupported \"") + value +
            "\" on the instance: the next render is " + (on ? "OpenGL" : "on the CPU") + ", the descriptor's unchanged",
            instance.switchStatus == kOfxStatOK &&
            GL::chooseRenderMode(instance, true) == (on ? GL::RenderMode::OpenGL : GL::RenderMode::CPU) &&
            instance.getDescriptor().getProps().getStringProperty(kOfxImageEffectPropOpenGLRenderSupported) == descriptorValue);
    }
    instance.switchOpenGLTo.clear();
    r = glRender(instance, attachment, context, window, "checker:5");
    check("an OpenGL render after the switch back (" + describeError(r) + ")", r.status == kOfxStatOK && r.maxError <= 1e-3f);
  }

  ////////////////////////////////////////////////////////////////////////////////
  // GPU images between renders (ofxhGPUImage.h)

  typedef void (OFXH_GLAPIENTRY *GetTexImageFn)(unsigned int, int, unsigned int, unsigned int, void *);
  typedef void (OFXH_GLAPIENTRY *ScissorFn)(int, int, int, int);
  typedef ImageEffect::GPUImageUse Use;

  /// an image of a clip, with its own pixels or (hostMemory false) a null kOfxImagePropData
  class ClipImage : public ImageEffect::Image {
  public:
    TestImage pixels;
    ClipImage(ImageEffect::ClipInstance &clip, const OfxRectI &bounds, GL::PixelDepth depth, GL::Components comps, bool hostMemory)
      : ImageEffect::Image(clip, 1., 1., nullptr, bounds, bounds, 0, kOfxImageFieldNone, std::string())
      , pixels(bounds, depth, comps, 0, false)
    {
      setStringProperty(kOfxImageEffectPropPixelDepth, GL::pixelDepthToOfx(depth));
      setStringProperty(kOfxImageEffectPropComponents, GL::componentsToOfx(comps));
      if (hostMemory) {
        setPointerProperty(kOfxImagePropData, pixels.rect.data);
        setIntProperty(kOfxImagePropRowBytes, pixels.rect.rowBytes);
      }
    }
  };

  /// float pixels with negative values and values above 1
  void fillWide(const TestImage &image)
  {
    for (int y = image.rect.bounds.y1; y < image.rect.bounds.y2; ++y) {
      for (int x = image.rect.bounds.x1; x < image.rect.bounds.x2; ++x) {
        for (int c = 0; c < image.nComps(); ++c) {
          const float v = TestImage::pattern(x, y, c) * 8.f - 2.f;
          std::memcpy(image.pixel(x, y) + 4 * c, &v, 4);
        }
      }
    }
  }

  /// the renders of an instance around GPUImages, without its render action: what is checked is the
  /// RenderSession's
  struct ChainBench {
    GLTestInstance &instance;
    GL::Attachment attachment;
    MyHost::MyClipInstance &source, &output;
    explicit ChainBench(GLTestInstance &i)
      : instance(i), attachment(i)
      , source(dynamic_cast<MyHost::MyClipInstance &>(*i.getClip(kOfxImageEffectSimpleSourceClipName)))
      , output(dynamic_cast<MyHost::MyClipInstance &>(*i.getClip(kOfxImageEffectOutputClipName))) {}

    /// "renders" from, and keeps the output; *name: its OpenGL texture
    ImageEffect::GPUImagePtr keep(GL::CurrentContext &current, const TestImage &from, unsigned int *name = nullptr)
    {
      ClipImage *image = new ClipImage(output, from.rect.bounds, from.rect.depth, from.rect.components, false);
      ImageEffect::GPUImagePtr kept;
      {
        GL::RenderSession session(attachment, current);
        if (session.ok()) {
          session.setOutput(*image, from.rect.bounds).upload(from.rect);
          if (name) {
            *name = session.output()->index();
          }
          kept = session.canKeepOutput() ? session.keepOutput() : nullptr;
          check("keepOutput(): an image, no readback, the session has no output any more" +
                  (session.failure().empty() ? std::string() : " (" + session.failure() + ")"),
                kept && !session.output() && !session.inputFailed() && session.transferCounts().kept == 1 &&
                  session.transferCounts().readbacks == 0);
        }
      }
      image->releaseReference();
      return kept;
    }

    /// what the plug-in of the next render gets for an input
    struct Loaded {
      bool texture = false;
      unsigned int name = 0;
      std::vector<float> rgba;
      int magFilter = 0, wrapS = 0;
      bool deleted = false; ///< by clipFreeTexture
      bool bindingsKept = false; ///< the plug-in's texture and framebuffer still bound after clipLoadTexture
      bool failed = false, outOfMemory = false, badAlloc = false;
      std::string failure;
      ImageEffect::GPUTransferCounts counts;
      bool from(int uploads, int reused, int copies) const
      {
        return texture && !failed && bindingsKept && counts.uploads == uploads && counts.reused == reused && counts.copies == copies;
      }
    };

    /// clipLoadTexture, then clipFreeTexture, of an image of these bounds which is in kept
    /// (host: also, or only if kept is null, in host memory)
    Loaded load(GL::CurrentContext &current, const ImageEffect::GPUImagePtr &kept, Use use, const OfxRectI &bounds,
                const TestImage *host = nullptr, const char *format = nullptr,
                GL::Components comps = GL::Components::RGBA)
    {
      Loaded l;
      GL::Context &context = current.context();
      GL::RenderSession session(attachment, current);
      if (!session.ok()) {
        return l;
      }
      instance.inputImage = [&]() -> ImageEffect::Image * {
        ClipImage *image = new ClipImage(source, bounds, GL::PixelDepth::Float, comps, host != nullptr);
        if (host) {
          image->pixels.memory = host->memory; // (the same size: the data pointer stays)
        }
        image->setGPUImage(kept, use);
        return image;
      };
      instance.session = &session;
      // what a plug-in has bound when it loads an input
      auto gl = [&](const char *name) { return context.getProcAddress(name); };
      const GetIntegervFn getIntegerv = reinterpret_cast<GetIntegervFn>(gl("glGetIntegerv"));
      const BindTextureFn bindTexture = reinterpret_cast<BindTextureFn>(gl("glBindTexture"));
      const BindFramebufferFn bindFramebuffer = reinterpret_cast<BindFramebufferFn>(gl("glBindFramebuffer"));
      unsigned int own = 0, fbo = 0;
      reinterpret_cast<GenNamesFn>(gl("glGenTextures"))(1, &own);
      reinterpret_cast<GenNamesFn>(gl("glGenFramebuffers"))(1, &fbo);
      bindTexture(0x0DE1, own);
      bindFramebuffer(0x8D40 /* GL_FRAMEBUFFER */, fbo);
      const auto checkBindings = [&] {
        int texture = 0, framebuffer = 0;
        getIntegerv(0x8069 /* GL_TEXTURE_BINDING_2D */, &texture);
        getIntegerv(0x8CA6 /* GL_FRAMEBUFFER_BINDING */, &framebuffer);
        l.bindingsKept = texture == static_cast<int>(own) && framebuffer == static_cast<int>(fbo);
      };
      try {
        ImageEffect::Texture *const t = session.loadTexture(source, 0., format, nullptr);
        checkBindings();
        if (t) {
          const auto &f = gl;
          l.texture = true;
          l.name = static_cast<unsigned int>(t->getIntProperty(kOfxImageEffectPropOpenGLTextureIndex));
          const OfxRectI b = t->getBounds();
          l.rgba.assign(static_cast<size_t>(b.x2 - b.x1) * (b.y2 - b.y1) * 4, NAN);
          reinterpret_cast<BindTextureFn>(f("glBindTexture"))(0x0DE1, l.name);
          reinterpret_cast<GetTexImageFn>(f("glGetTexImage"))(0x0DE1, 0, 0x1908 /* GL_RGBA */, 0x1406 /* GL_FLOAT */, l.rgba.data());
          const GetTexParameterivFn get = reinterpret_cast<GetTexParameterivFn>(f("glGetTexParameteriv"));
          get(0x0DE1, 0x2800 /* GL_TEXTURE_MAG_FILTER */, &l.magFilter);
          get(0x0DE1, 0x2802 /* GL_TEXTURE_WRAP_S */, &l.wrapS);
          reinterpret_cast<BindTextureFn>(f("glBindTexture"))(0x0DE1, 0);
          t->releaseReference(); // (clipFreeTexture)
          l.deleted = !reinterpret_cast<IsTextureFn>(f("glIsTexture"))(l.name);
        }
      } catch (const std::bad_alloc &) {
        l.badAlloc = true;
      }
      bindTexture(0x0DE1, 0);
      bindFramebuffer(0x8D40, 0);
      reinterpret_cast<DeleteNamesFn>(gl("glDeleteTextures"))(1, &own);
      reinterpret_cast<DeleteNamesFn>(gl("glDeleteFramebuffers"))(1, &fbo);
      instance.session = nullptr;
      instance.inputImage = nullptr;
      l.failed = session.inputFailed();
      l.failure = session.failure();
      l.outOfMemory = session.outOfMemory();
      l.counts = session.transferCounts();
      return l;
    }
  };

  /// rgba, of bounds, has the pixels of from (float, RGBA); clamped: to [0, 1], within a byte
  bool samePixels(const std::vector<float> &rgba, const OfxRectI &bounds, const TestImage &from, bool clamped = false)
  {
    size_t i = 0;
    for (int y = bounds.y1; y < bounds.y2; ++y) {
      for (int x = bounds.x1; x < bounds.x2; ++x) {
        for (int c = 0; c < 4; ++c, ++i) {
          const float v = from.get(x, y, c);
          if (i >= rgba.size() || (clamped ? !(std::fabs(rgba[i] - std::min(1.f, std::max(0.f, v))) <= 0.0021f) : rgba[i] != v)) {
            return false;
          }
        }
      }
    }
    return i == rgba.size();
  }

  /// ContextPool::acquireContext() and tryAcquireContext(), on fake contexts: they give that
  /// context or nothing, and wait only on a thread that holds no context
  void checkAcquireContext()
  {
    GL::ContextPool pool([] { return std::unique_ptr<GL::Context>(new FakeContext); }, 2);
    int a = 0, b = 0, c = 0;
    GL::Context *const ca = pool.acquire(&a), *const cb = pool.acquire(&b);
    check("acquireContext() of the context that the key holds: held twice", pool.acquireContext(&a, *ca) == ca);
    pool.release(&a);
    check("acquireContext() and tryAcquireContext() for a key that holds another context: nullptr",
          pool.acquireContext(&a, *cb) == nullptr && pool.tryAcquireContext(&a, *cb) == nullptr);
    FakeContext stranger;
    check("... of a context that isn't the pool's: nullptr",
          pool.acquireContext(&c, stranger) == nullptr && pool.tryAcquireContext(&c, stranger) == nullptr);
    check("tryAcquireContext() of a context lent to another key: nullptr", pool.tryAcquireContext(&c, *ca) == nullptr);
    {
      std::atomic<bool> done(false);
      GL::Context *got = nullptr;
      std::thread t([&] { got = pool.acquireContext(&c, *ca); done = true; });
      std::this_thread::sleep_for(std::chrono::milliseconds(100));
      const bool waits = !done;
      pool.release(&b);
      std::this_thread::sleep_for(std::chrono::milliseconds(100));
      check("acquireContext() of a context lent to another key waits, also when another context is idle", waits && !done);
      pool.release(&a);
      t.join();
      check("... and gets it once it is released", got == ca);
    }
    {
      std::atomic<bool> stop(false);
      GL::Context *got = ca;
      std::thread t([&] { got = pool.acquireContext(&a, *ca, [&] { return stop.load(); }); });
      std::this_thread::sleep_for(std::chrono::milliseconds(50));
      stop = true;
      pool.wake();
      t.join();
      check("acquireContext(abort): nullptr once abort() is true and wake() is called", got == nullptr);
    }
    {
      // (c holds ca; this thread makes it current)
      GL::CurrentContext current(*ca);
      check("acquireContext() on a thread that holds a context: an idle one is given",
            current.ok() && pool.acquireContext(&b, *cb) == cb);
      check("... and for one that is lent, nullptr without waiting", pool.acquireContext(&a, *cb) == nullptr);
      GL::Context *got = ca;
      std::thread([&] { got = pool.tryAcquireContext(&c, *ca); }).join();
      check("tryAcquireContext() of the key's context while another thread holds it: nullptr", got == nullptr);
      pool.release(&b);
    }
    pool.release(&c);
    {
      GL::ContextPool::Lease lease(pool, &c, *cb);
      check("Lease(pool, key, context): that context, not the one that the key held last", lease.context() == cb);
    }
    check("... given back at the end, as the one that the key held last", pool.acquire(&c) == cb);
    pool.release(&c);
  }

  /// RenderSession::keepOutput() and the next render that reads the image, on one context: the
  /// pixels, without an upload or a readback; GPUImageUse; readBack(); what can't be kept
  void checkKeptOutputs(GLTestInstance &instance, GL::Context &c1, GL::Context &c2)
  {
    const OfxRectI window = { -3, 2, 13, 14 }, part = { 0, 4, 10, 12 };
    const GL::PixelDepth Float = GL::PixelDepth::Float;
    const GL::Components RGBA = GL::Components::RGBA;
    TestImage wide(window, Float, RGBA, 0, false);
    fillWide(wide);
    ChainBench bench(instance);
    ImageEffect::GPUImagePtr elsewhere; // (on c1, read on c2 below)
    try {
      GL::CurrentContext current(c1);
      auto f = [&](const char *name) { return c1.getProcAddress(name); };
      const IsTextureFn isTexture = reinterpret_cast<IsTextureFn>(f("glIsTexture"));
      unsigned int name = 0;
      ImageEffect::GPUImagePtr kept = bench.keep(current, wide, &name);
      if (!kept) {
        return;
      }
      const OfxRectI b = kept->bounds();
      check("a kept image: OpenGL, its context, bounds, depth, components and size; the context has 1 live image",
            kept->available() && kept->api() == ImageEffect::GPUImage::API::OpenGL && kept->device() == &c1 &&
              GL::contextOf(*kept) == &c1 && b.x1 == window.x1 && b.y1 == window.y1 && b.x2 == window.x2 && b.y2 == window.y2 &&
              kept->depth() == kOfxBitDepthFloat && kept->components() == kOfxImageComponentRGBA && kept->rowBytes() == 0 &&
              kept->bytes() == 16u * 12u * 16u && c1.liveImages() == 1);

      {
        ClipImage all(bench.source, window, Float, RGBA, true), some(bench.source, window, Float, RGBA, true);
        std::string error = "unset";
        check("readBack() of the whole image: its pixels, negative and above 1 included",
              GL::readBack(current, *kept, all, window, &error) && error.empty() && all.pixels.memory == wide.memory);
        bool ok = GL::readBack(current, *kept, some, part);
        for (int y = window.y1; y < window.y2; ++y) {
          for (int x = window.x1; x < window.x2; ++x) {
            const bool in = x >= part.x1 && x < part.x2 && y >= part.y1 && y < part.y2;
            const std::vector<unsigned char> untouched(16, 0xCD);
            ok = ok && std::memcmp(some.pixels.pixel(x, y), in ? wide.pixel(x, y) : untouched.data(), 16) == 0;
          }
        }
        check("readBack() of a part: only those pixels are written; the image is still available", ok && kept->available());
        ClipImage none(bench.source, window, Float, RGBA, false);
        check("readBack() without host memory, or of pixels that the image doesn't have: false, with the reason",
              !GL::readBack(current, *kept, none, window, &error) && !error.empty() &&
                !GL::readBack(current, *kept, all, { 0, 0, 1, 1 }));
      }

      ChainBench::Loaded l = bench.load(current, kept, Use::Shared, window);
      check("an input that others read later: a copy made on the GPU, no upload, the same pixels",
            l.from(0, 1, 1) && samePixels(l.rgba, window, wide) && l.name != name && l.deleted && kept->available());
      l = bench.load(current, kept, Use::Last, part);
      check("the last read, of a part: a copy of that part; the image stays",
            l.from(0, 1, 1) && samePixels(l.rgba, part, wide) && kept->available());
      l = bench.load(current, kept, Use::Last, window, nullptr, kOfxBitDepthByte);
      check("the last read, with another depth (an explicit clipLoadTexture format): a copy; the image stays",
            l.from(0, 1, 1) && samePixels(l.rgba, window, wide, true) && kept->available());
      l = bench.load(current, kept, Use::Last, window);
      check("the last read: the texture itself, which clipFreeTexture deletes; the image isn't available any more",
            l.from(0, 1, 0) && samePixels(l.rgba, window, wide) && l.name == name && l.deleted && !isTexture(name) &&
              !kept->available() && !GL::contextOf(*kept) && c1.liveImages() == 0);
      l = bench.load(current, kept, Use::Shared, window);
      check("an input whose image is gone, without host memory: no texture and an input failure, never a black input (" +
              l.failure + ")",
            !l.texture && l.failed && !l.failure.empty() && !l.outOfMemory);
      l = bench.load(current, kept, Use::Shared, window, &wide);
      check("... with host memory: uploaded", l.from(1, 0, 0) && samePixels(l.rgba, window, wide));

      const int maxSize = c1.info().maxTextureSize;
      const OfxRectI tooWide = { 0, 0, maxSize + 1, 1 };
      const TestImage wideRow(tooWide, Float, RGBA, 0, false);
      l = bench.load(current, nullptr, Use::Shared, tooWide, &wideRow);
      check("an input larger than GL_MAX_TEXTURE_SIZE: a failure, but not outOfMemory()", l.badAlloc && l.failed && !l.outOfMemory && !l.failure.empty());

      // what a plug-in leaves: sampling parameters, a scissor, a rasterizer discard, no draw buffer,
      // and in the channels that the components lack, anything
      const ChainBench::Loaded fresh = bench.load(current, nullptr, Use::Shared, window, &wide);
      for (GL::Components comps : { GL::Components::Alpha, GL::Components::RGB }) {
        const bool alpha = comps == GL::Components::Alpha;
        ClipImage *image = new ClipImage(bench.output, window, Float, comps, false);
        kept.reset();
        {
          GL::RenderSession session(bench.attachment, current);
          GL::Texture &t = session.setOutput(*image, window);
          reinterpret_cast<ClearColorFn>(f("glClearColor"))(0.25f, 0.5f, 0.75f, 0.125f);
          reinterpret_cast<ClearFn>(f("glClear"))(0x4000 /* GL_COLOR_BUFFER_BIT */);
          reinterpret_cast<ScissorFn>(f("glScissor"))(0, 0, 1, 1);
          reinterpret_cast<EnumFn>(f("glEnable"))(0x0C11 /* GL_SCISSOR_TEST */);
          reinterpret_cast<BindTextureFn>(f("glBindTexture"))(0x0DE1, t.index());
          const TexParameteriFn set = reinterpret_cast<TexParameteriFn>(f("glTexParameteri"));
          set(0x0DE1, 0x2800, fresh.magFilter == 0x2600 ? 0x2601 : 0x2600); // GL_NEAREST, GL_LINEAR
          set(0x0DE1, 0x2802, fresh.wrapS == 0x2901 ? 0x812F : 0x2901);     // GL_REPEAT, GL_CLAMP_TO_EDGE
          reinterpret_cast<EnumFn>(f("glDrawBuffer"))(0 /* GL_NONE */);
          reinterpret_cast<EnumFn>(f("glEnable"))(0x8C89 /* GL_RASTERIZER_DISCARD; an error before OpenGL 3.0 */);
          kept = session.keepOutput();
          reinterpret_cast<EnumFn>(f("glDisable"))(0x8C89);
          reinterpret_cast<EnumFn>(f("glDisable"))(0x0C11);
          reinterpret_cast<ClearColorFn>(f("glClearColor"))(0.f, 0.f, 0.f, 0.f);
        }
        image->releaseReference();
        l = bench.load(current, kept, Use::Last, window, nullptr, nullptr, comps);
        const float expected[4] = { alpha ? 0.f : 0.25f, alpha ? 0.f : 0.5f, alpha ? 0.f : 0.75f, alpha ? 0.125f : 1.f };
        bool ok = l.from(0, 1, 0) && !l.rgba.empty();
        for (size_t i = 0; i < l.rgba.size(); ++i) {
          ok = ok && l.rgba[i] == expected[i % 4];
        }
        check(std::string("a kept ") + (alpha ? "Alpha" : "RGB") + " output: read as " +
                (alpha ? "(0, 0, 0, a)" : "(r, g, b, 1)") + " in every pixel, whatever the plug-in left there",
              ok);
        check("... with the sampling parameters of a new texture", l.magFilter == fresh.magFilter && l.wrapS == fresh.wrapS);
      }

      // outputs that can't be kept
      {
        ClipImage *image = new ClipImage(bench.output, window, Float, RGBA, true);
        {
          GL::RenderSession session(bench.attachment, current);
          check("canKeepOutput() before setOutput(): false", !session.canKeepOutput());
          session.setOutput(*image, part);
          const bool can = session.canKeepOutput();
          kept = session.keepOutput();
          check("a render window smaller than the image: canKeepOutput() is false, and keepOutput() fails the session (" +
                  session.failure() + ")",
                !can && !kept && session.inputFailed() && !session.failure().empty() && !session.outOfMemory());
        }
        image->releaseReference();
        image = new ClipImage(bench.output, window, GL::PixelDepth::Byte, RGBA, true);
        {
          GL::RenderSession session(bench.attachment, current);
          const bool otherDepth = session.setOutput(*image, window).depth() != GL::PixelDepth::Byte;
          check("a byte output rendered in a float texture (kOfxOpenGLPropPixelDepth): canKeepOutput() is false",
                otherDepth && !session.canKeepOutput());
          session.readOutput();
          check("... and readOutput() reads it back", session.transferCounts().readbacks == 1 && !session.inputFailed());
        }
        image->releaseReference();
        image = new ClipImage(bench.output, window, Float, RGBA, false);
        {
          GL::RenderSession session(bench.attachment, current);
          GL::Texture &t = session.setOutput(*image, window);
          bool threw = false;
          try {
            session.readOutput();
          } catch (const std::runtime_error &) {
            threw = true;
          }
          check("readOutput() to an image without host memory: std::runtime_error", threw);
          reinterpret_cast<BindTextureFn>(f("glBindTexture"))(0x0DE1, t.index());
          reinterpret_cast<TexImage2DFn>(f("glTexImage2D"))(0x0DE1, 0, 0x8814 /* GL_RGBA32F */, 4, 4, 0, 0x1908, 0x1406, nullptr);
          reinterpret_cast<BindTextureFn>(f("glBindTexture"))(0x0DE1, 0);
          kept = session.keepOutput();
          check("an output texture that the plug-in gave another size: keepOutput() fails the session (" + session.failure() + ")",
                !kept && session.inputFailed());
        }
        image->releaseReference();
      }
      elsewhere = bench.keep(current, wide);
    } catch (const std::exception &e) {
      check(std::string("kept outputs: ") + e.what(), false);
      instance.session = nullptr;
      instance.inputImage = nullptr;
    }
    if (elsewhere) {
      GL::CurrentContext current(c2);
      ChainBench::Loaded l = bench.load(current, elsewhere, Use::Last, window);
      check("an image of another context, without host memory: an input failure", !l.texture && l.failed);
      l = bench.load(current, elsewhere, Use::Last, window, &wide);
      check("... with host memory: uploaded, and the image stays on its context",
            l.from(1, 0, 0) && samePixels(l.rgba, window, wide) && GL::contextOf(*elsewhere) == &c1);
      ClipImage to(bench.source, window, Float, RGBA, true);
      std::string error;
      check("readBack() of an image of another context: false, with the reason",
            !GL::readBack(current, *elsewhere, to, window, &error) && !error.empty());
    }
  }

  /// A kept image destroyed on any thread, with its context current there or elsewhere, lost or
  /// destroyed, and Context::pendingDeletionBytes(); the contexts that ContextPool lends and
  /// destroys when some have live images
  void checkKeptImageLifetime(GLTestInstance &instance)
  {
    const OfxRectI window = { 0, 0, 16, 8 };
    const std::size_t size = 16 * 8 * 16;
    TestImage pixels(window, GL::PixelDepth::Float, GL::Components::RGBA, 0, false);
    fillWide(pixels);
    std::atomic<bool> lose(false), noMemory(false), factoryFails(false);
    std::atomic<int> created(0);
    GL::Hooks hooks;
    hooks.driverCall = [&lose, &noMemory](const std::function<void()> &call) {
      if (noMemory) {
        throw std::bad_alloc();
      }
      if (lose) {
        throw std::runtime_error("lost");
      }
      call();
    };
    try {
      std::unique_ptr<GL::Context> context = GL::createContext(hooks, gBackends);
      if (!context) {
        check("a context for the kept images' lifetime", false);
        return;
      }
      ChainBench bench(instance);
      ImageEffect::GPUImagePtr kept, second;
      unsigned int name = 0;
      IsTextureFn isTexture = nullptr;
      {
        GL::CurrentContext current(*context);
        isTexture = reinterpret_cast<IsTextureFn>(context->getProcAddress("glIsTexture"));
        kept = bench.keep(current, pixels, &name);
        const bool was = isTexture(name);
        kept.reset();
        check("an image destroyed with its context current: its texture deleted at once",
              was && !isTexture(name) && context->liveImages() == 0 && context->pendingDeletionBytes() == 0);
        kept = bench.keep(current, pixels, &name);
        std::thread([&] { kept.reset(); }).join();
        check("an image destroyed on another thread while its context is current here: the texture stays, pending",
              isTexture(name) && context->liveImages() == 0 && context->pendingDeletionBytes() == size);
        lose = true;
        const bool trimmed = context->trimTexturePool();
        lose = false;
        check("... and while Hooks::driverCall throws, it stays pending",
              !trimmed && isTexture(name) && context->pendingDeletionBytes() == size);
      }
      {
        GL::CurrentContext current(*context);
        check("... and is deleted when the context is next current", !isTexture(name) && context->pendingDeletionBytes() == 0);
        kept = bench.keep(current, pixels, &name);
        second = bench.keep(current, pixels);
      }
      lose = true;
      {
        GL::CurrentContext current(*context);
        check("a make-current that fails: the images aren't available",
              !current.ok() && !kept->available() && !second->available() && !GL::contextOf(*second));
      }
      kept.reset();
      check("... one destroyed then is pending", context->pendingDeletionBytes() == size && context->liveImages() == 1);
      lose = false;
      {
        GL::CurrentContext current(*context);
        check("a make-current that works again: the pending texture is deleted, and the other image is available again",
              current.ok() && !isTexture(name) && context->pendingDeletionBytes() == 0 && second->available());
        const ChainBench::Loaded l = bench.load(current, second, Use::Shared, window);
        check("... with its pixels", l.from(0, 1, 1) && samePixels(l.rgba, window, pixels));

        ClipImage *image = new ClipImage(bench.output, window, GL::PixelDepth::Float, GL::Components::RGBA, false);
        {
          GL::RenderSession session(bench.attachment, current);
          session.setOutput(*image, window);
          noMemory = true;
          const ImageEffect::GPUImagePtr none = session.keepOutput();
          noMemory = false;
          check("keepOutput() out of memory: outOfMemory()", !none && session.inputFailed() && session.outOfMemory());
        }
        image->releaseReference();
      }
      bench.attachment.detach();
      context.reset();
      check("an image whose context is destroyed: not available", !second->available() && !GL::contextOf(*second));
      second.reset(); // (after its context)

      int a = 0, b = 0, c = 0, d = 0;
      GL::ContextPool pool([&]() -> std::unique_ptr<GL::Context> {
        ++created;
        return factoryFails ? nullptr : GL::createContext(hooks, gBackends);
      }, 2);
      GL::Context *first = nullptr;
      {
        GL::ContextPool::Lease lease(pool, &a);
        first = lease.context();
        GL::CurrentContext current(*first);
        kept = bench.keep(current, pixels);
      }
      bench.attachment.detach();
      check("releaseIdle(): an idle context with a live image stays", pool.releaseIdle() == 0 && pool.size() == 1 && kept->available());
      factoryFails = true;
      {
        GL::ContextPool::Lease lease(pool, &b);
        check("acquire() with an idle context that has a live image: a new one is tried, and if that fails, the idle one is lent",
              created == 2 && lease.context() == first);
        check("... with none idle, the factory is called again", pool.tryAcquire(&c) == nullptr && created == 3);
      }
      {
        GL::ContextPool::Lease lease(pool, &c);
        check("... with one idle, a factory that failed isn't called again", created == 3 && lease.context() == first);
      }
      check("... nor by tryAcquire()", pool.tryAcquire(&d) == first && created == 3);
      factoryFails = false;
      {
        GL::ContextPool::Lease lease(pool, &b);
        check("... once it works, a second context", created == 4 && lease.context() && lease.context() != first);
      }
      pool.release(&d);
      {
        GL::ContextPool::Lease other(pool, &c);
        check("acquire() by a new key: the idle context without live images", other.context() && other.context() != first);
        GL::ContextPool::Lease last(pool, &a);
        check("... then the one with live images, at the maximum", last.context() == first && created == 4);
      }
      kept.reset();
      check("an image destroyed while its context is idle: pending in the pool", pool.pendingDeletionBytes() == size);
      check("... and trimUnclaimedTexturePools() deletes it",
            pool.trimUnclaimedTexturePools() && pool.pendingDeletionBytes() == 0 && first->liveImages() == 0);
      check("... then releaseIdle() destroys the contexts", pool.releaseIdle() == 2 && pool.size() == 0);
    } catch (const std::exception &e) {
      check(std::string("kept images' lifetime: ") + e.what(), false);
      instance.session = nullptr;
      instance.inputImage = nullptr;
    }
  }

  /// Two renders of the plug-in in a chain: the second reads the first's output on the GPU
  void checkRenderChain(GLTestInstance &instance, GL::Context &context)
  {
    const OfxRectI window = { 0, 0, 64, 48 };
    // (an output is kept in its image's depth, hostDemo's choice: the plug-in accepts any)
    Property::String *depths = instance.getProps().fetchStringProperty(kOfxOpenGLPropPixelDepth, true);
    if (!depths) {
      check("the plug-in's kOfxOpenGLPropPixelDepth, for a chain", false);
      return;
    }
    depths->reset();
    int n = 0;
    for (const char *depth : { kOfxBitDepthFloat, kOfxBitDepthShort, kOfxBitDepthByte }) {
      depths->setValue(depth, n++);
    }
    GL::Attachment attachment(instance);
    ImageEffect::GPUImagePtr kept;
    ImageEffect::GPUTransferCounts first, second;
    RenderResult r = glRender(instance, attachment, context, window, "checker:5", false,
                              [&](GL::RenderSession &session, MyHost::MyClipInstance &) {
      kept = session.canKeepOutput() ? session.keepOutput() : nullptr;
      first = session.transferCounts();
    });
    check("a chain: the plug-in's output stays on the GPU" + (kept ? " (" + kept->depth() + ")" : std::string()),
          r.status == kOfxStatOK && kept && first.uploads == 1 && first.kept == 1);
    if (!kept) {
      return;
    }
    Use use = Use::Shared;
    instance.inputImage = [&]() -> ImageEffect::Image * {
      ImageEffect::ClipInstance &source = *instance.getClip(kOfxImageEffectSimpleSourceClipName);
      ClipImage *image = new ClipImage(source, window, GL::PixelDepth::Float, GL::Components::RGBA, false);
      image->setStringProperty(kOfxImageEffectPropPixelDepth, kept->depth());
      image->setGPUImage(kept, use);
      return image;
    };
    r = glRender(instance, attachment, context, window, "checker:5", false,
                 [&](GL::RenderSession &session, MyHost::MyClipInstance &) { second = session.transferCounts(); });
    check("... the next render reads a copy, and draws the same as from host memory (" + describeError(r) + ")",
          r.status == kOfxStatOK && r.maxError <= 1e-3f && r.inputRange > 0.5f && second.uploads == 0 && second.reused == 1 &&
            second.copies == 1 && kept->available());
    use = Use::Last;
    r = glRender(instance, attachment, context, window, "checker:5", false,
                 [&](GL::RenderSession &session, MyHost::MyClipInstance &source) {
      second = session.transferCounts();
      // the plug-in's other fetches of that clip: the image was given for the last read
      check("... a second clipLoadTexture after the last read: no texture and an input failure",
            !session.loadTexture(source, 0., nullptr, nullptr) && session.inputFailed());
      const OfxImageEffectSuiteV1 *suite =
        static_cast<const OfxImageEffectSuiteV1 *>(ImageEffect::gImageEffectHost->fetchSuite(kOfxImageEffectSuite, 1));
      OfxPropertySetHandle h = reinterpret_cast<OfxPropertySetHandle>(&source); // (must be set to NULL)
      check("... clipGetImage of an image without host memory: kOfxStatFailed, not a null pointer to read",
            suite->clipGetImage(source.getHandle(), 0., nullptr, &h) == kOfxStatFailed && h == nullptr);
    });
    instance.inputImage = nullptr;
    check("... the last one reads it with no upload and no copy, and draws the same as from host memory (" + describeError(r) + ")",
          r.status == kOfxStatOK && r.maxError <= 1e-3f && r.inputRange > 0.5f && second.uploads == 0 && second.reused == 1 &&
            second.copies == 0 && !kept->available() && r.inputTexturesDeleted);
  }

  /// #362, #368, #369, #387; #378, which fixed #373 in Examples/OpenGL (its rectangle stays in
  /// the render window): the host was right, so the output comparison stays functional.
  void checkRenders(GLTestHost &host, GL::Context &c1, GL::Context &c2)
  {
    const char *path = std::getenv("OFX_PLUGIN_PATH");
    if (!path || !*path) {
      skip("OFX_PLUGIN_PATH is not set: the render checks");
      return;
    }
    const char *pluginId = "com.genarts:OpenGLSamplePlugin"; // Examples/OpenGL
    ImageEffect::PluginCache imageEffectPluginCache(&host);
    imageEffectPluginCache.registerInCache(*PluginCache::getPluginCache());
    PluginCache::getPluginCache()->scanPluginFiles();
    ImageEffect::ImageEffectPlugin *plugin = imageEffectPluginCache.getPluginById(pluginId);
    if (!plugin) {
      skip(std::string("plug-in ") + pluginId + " in OFX_PLUGIN_PATH");
      return;
    }
    ImageEffect::Instance *base = plugin->createInstance(kOfxImageEffectContextFilter, NULL);
    GLTestInstance *instance = dynamic_cast<GLTestInstance *>(base);
    check("createInstance", instance != nullptr);
    if (!instance) {
      return;
    }
    const OfxStatus created = instance->createInstanceAction();
    check("createInstanceAction", created == kOfxStatOK || created == kOfxStatReplyDefault);
    check("getClipPreferences", instance->getClipPreferences());

    // chooseRenderMode() (#362): Examples/OpenGL says "needed"; with "true": OpenGL if the host
    // has it, else the CPU; "needed" without OpenGL: None, unless the plug-in set
    // kOfxImageEffectPropCPURenderSupported to "true" itself (#418: then the CPU, with a warning;
    // not the host's "true"); "false": the CPU, or None if the plug-in can't render on the CPU
    // either
    Property::Set &props = instance->getProps();
    const char *const gl = kOfxImageEffectPropOpenGLRenderSupported, *const cpu = kOfxImageEffectPropCPURenderSupported;
    check("chooseRenderMode(\"needed\", OpenGL) = OpenGL (Examples/OpenGL's own \"needed\")",
          props.getStringProperty(gl) == "needed" && GL::chooseRenderMode(*instance, true) == GL::RenderMode::OpenGL);
    GPUChecks::checkRules({
      { "chooseRenderMode(\"true\", OpenGL) = OpenGL", { { &props, gl, "true" } },
        [&] { return GL::chooseRenderMode(*instance, true) == GL::RenderMode::OpenGL; } },
      { "chooseRenderMode(\"true\", no OpenGL) = CPU", { { &props, gl, "true" } },
        [&] { return GL::chooseRenderMode(*instance, false) == GL::RenderMode::CPU; } },
      { "chooseRenderMode(\"needed\", no OpenGL) = None", { { &props, gl, "needed" } },
        [&] { return GL::chooseRenderMode(*instance, false) == GL::RenderMode::None; } },
      { "chooseRenderMode(\"needed\", the host's CPU \"true\", no OpenGL) = None", { { &props, gl, "needed" }, { &props, cpu, "true" } },
        [&] { return GL::chooseRenderMode(*instance, false) == GL::RenderMode::None; } },
      { "chooseRenderMode(\"needed\", the plug-in's CPU \"true\", no OpenGL) = CPU (a warning)",
        { { &props, gl, "needed" }, { &props, cpu, "true", true } },
        [&] { return GL::chooseRenderMode(*instance, false) == GL::RenderMode::CPU; } },
      { "chooseRenderMode(\"needed\", the plug-in's CPU \"true\", OpenGL) = OpenGL",
        { { &props, gl, "needed" }, { &props, cpu, "true", true } },
        [&] { return GL::chooseRenderMode(*instance, true) == GL::RenderMode::OpenGL; } },
      { "chooseRenderMode(\"needed\", the plug-in's CPU \"false\", no OpenGL) = None",
        { { &props, gl, "needed" }, { &props, cpu, "false", true } },
        [&] { return GL::chooseRenderMode(*instance, false) == GL::RenderMode::None; } },
      { "chooseRenderMode(\"false\", OpenGL) = CPU", { { &props, gl, "false" } },
        [&] { return GL::chooseRenderMode(*instance, true) == GL::RenderMode::CPU; } },
      { "chooseRenderMode(\"false\", CPU \"false\") = None", { { &props, gl, "false" }, { &props, cpu, "false" } },
        [&] { return GL::chooseRenderMode(*instance, true) == GL::RenderMode::None; } },
    });
    // (the renders below: "true", the CPU "true")
    props.setStringProperty(gl, "true");
    props.setStringProperty(cpu, "true");

    gContexts[0] = &c1;
    gContexts[1] = &c2;
    {
      GL::Attachment attachment(*instance);
      const OfxRectI window = { 0, 0, 64, 48 };
      RenderResult r = glRender(*instance, attachment, c1, window, "checker:5");
      check("render on c1: kOfxStatOK", r.status == kOfxStatOK);
      check("render on c1 (checker input): the output is the input with the red rectangle (" + describeError(r) + ")",
            r.maxError <= 1e-3f && r.inputRange > 0.5f);
      check("render on c1: Attached, with c1 current",
            instance->actions == std::vector<std::string>({ "attached:c1" }));
      check("clipFreeTexture: the plug-in freed its handles", r.liveTextures == 0);
      // ("the OpenGL texture it referred to has been deleted (for source clips)", clipFreeTexture;
      // not given back to the context's idle textures)
      check("clipFreeTexture: input textures deleted", r.inputTexturesDeleted);
      check("clipFreeTexture: the output texture kept for the host", r.outputTextureKept);
      check("attachment: c1", attachment.context() == &c1);
      checkReadbackWindow(*instance, attachment, c1);

      const GPUBufferPoolStats before = c1.texturePoolStats();
      r = glRender(*instance, attachment, c1, window, "checker:5");
      check("second render on c1: no other context action", r.status == kOfxStatOK && instance->actions.size() == 1);
      check("second render on c1: its output texture is the one an earlier render of the window gave back, and "
            "given back again (Hooks::bufferPoolBytes)",
            c1.texturePoolStats().reuses == before.reuses + 1 && c1.texturePoolStats().idle == before.idle);

      // a window that doesn't start at 0: the viewport is the render window's
      r = glRender(*instance, attachment, c2, { 16, 8, 80, 40 }, "ramp");
      check("render on c2: Detached with c1 current, then Attached with c2 current",
            instance->actions == std::vector<std::string>({ "attached:c1", "detached:c1", "attached:c2" }));
      check("render on c2 (ramp input), window at (16, 8): the output (" + describeError(r) + ")",
            r.status == kOfxStatOK && r.maxError <= 1e-3f && r.inputRange > 0.01f);

      r = glRender(*instance, attachment, c2, window, "checker:5", /*leakInputTexture=*/true);
      check("an input texture not freed: live until the end of the session", r.liveTextures == 1);
      {
        GL::CurrentContext current(c2);
        const IsTextureFn isTexture = reinterpret_cast<IsTextureFn>(c2.getProcAddress("glIsTexture"));
        // (the session disposes of it: given back with the output's texture, not deleted as
        // clipFreeTexture's are)
        const long long kept = c2.texturePoolStats().idle - r.poolBeforeEnd.idle;
        const unsigned int t = instance->inputTextures.empty() ? 0 : instance->inputTextures[0];
        check("an input texture not freed: given back to the context's idle textures at the end of the session, with "
              "the output's",
              instance->inputTextures.size() == 1 && t != 0 && isTexture(t) && kept == 2);
      }

#ifdef OFX_EXTENSIONS_NATRON
      {
        // the transform hostDemo attaches to an input image (--transform-edges=2: an identity, if
        // its clip accepts one) is on the texture; without it, the texture has no such property
        const double identity[9] = { 1., 0., 0., 0., 1., 0., 0., 0., 1. };
        bool without = false, with = false;
        glRender(*instance, attachment, c2, window, "checker:5", false,
                 [&](GL::RenderSession &session, MyHost::MyClipInstance &source) {
                   ImageEffect::Texture *t = session.loadTexture(source, 0., nullptr, nullptr);
                   without = t && GPUChecks::hasNoTransform(*t);
                   if (t) {
                     t->releaseReference(); // (clipFreeTexture)
                   }
                   const int can = source.getProps().getIntProperty(kFnOfxImageEffectCanTransform);
                   source.getProps().setIntProperty(kFnOfxImageEffectCanTransform, 1);
                   instance->setTransformEdges(2);
                   t = session.loadTexture(source, 0., nullptr, nullptr);
                   with = t && GPUChecks::hasTransform(*t, identity, 2);
                   if (t) {
                     t->releaseReference();
                   }
                   instance->setTransformEdges(-1);
                   source.getProps().setIntProperty(kFnOfxImageEffectCanTransform, can);
                 });
        check("an input image's attached transform is on its texture; an input without one gives a texture without the "
              "properties", without && with);
      }
#endif

      {
        // Detached needs c2 current, and this thread holds c1: not sent, still attached
        GL::CurrentContext other(c1);
        check("detach() from a thread that holds another context: not sent, still attached",
              attachment.detach() == kOfxStatFailed && attachment.context() == &c2 && instance->actions.size() == 3);
      }

      r = glRender(*instance, attachment, c2, window, "checker:5#alpha");
      check("render of an Alpha input and output: the output is written to .a and read back (" + describeError(r) + ")",
            r.status == kOfxStatOK && r.maxError <= 1e-3f && r.inputRange > 0.5f);
      checkStatusesAndFormats(host, *instance, attachment, c2);

      // kOfxOpenGLPropPixelDepth: "the target buffers where the plug-in renders to will be set to
      // one of the supported formats": with float only, the output texture is float, whatever
      // the output image's depth
      Property::String *depths = instance->getProps().fetchStringProperty(kOfxOpenGLPropPixelDepth, true);
      check("the plug-in's kOfxOpenGLPropPixelDepth", depths != nullptr);
      if (depths) {
        depths->reset();
        depths->setValue(kOfxBitDepthFloat, 0);
        r = glRender(*instance, attachment, c2, window, "checker:5");
        check("kOfxOpenGLPropPixelDepth float only: a float output texture (" + instance->outputTextureDepth +
              "), read back to the image (" + describeError(r) + ")",
              instance->outputTextureDepth == kOfxBitDepthFloat && r.status == kOfxStatOK && r.maxError <= 1e-3f);
      }

      const OfxStatus detached = attachment.detach();
      check("detach(): Detached with c2 current",
            (detached == kOfxStatOK || detached == kOfxStatReplyDefault) && instance->actions.size() == 4 &&
            instance->actions.back() == "detached:c2" && attachment.context() == nullptr);
      check("detach() again: nothing sent", attachment.detach() == kOfxStatReplyDefault && instance->actions.size() == 4);
    }
    check("~Attachment of a detached instance: nothing sent", instance->actions.size() == 4);
    checkCrosswiseAndNested(plugin, *instance, c1, c2);
    checkSwitchWaits(*instance, c1, c2);
    checkConcurrentAttachment(*instance, c1, c2);
    checkExclusiveContext(*instance);
    checkSwitchFromReserved(plugin, *instance);
    checkMarkedRendersWait(plugin);
    checkPoolLowered();
    checkFlushResources(host, *instance);
    checkTrimAttached(*instance);
    checkKeptOutputs(*instance, c1, c2);
    checkKeptImageLifetime(*instance);
    {
      // a host's float clear value (Hooks::floatOutputClearBits): the output texture starts with it
      GL::Hooks nanHooks;
      nanHooks.floatOutputClearBits = MyHost::kNonFiniteUnwrittenBits;
      std::unique_ptr<GL::Context> nan = GL::createContext(nanHooks, gBackends);
      check("a context with Hooks::floatOutputClearBits", nan != nullptr);
      if (nan) {
        // float, byte and short output images (the texture is float: kOfxOpenGLPropPixelDepth
        // float only, above): the bits for the float one only
        ImageEffect::ClipInstance *output = instance->getClip(kOfxImageEffectOutputClipName);
        const std::string depth = output->getPixelDepth();
        for (const char *d : { kOfxBitDepthFloat, kOfxBitDepthByte, kOfxBitDepthShort }) {
          output->setPixelDepth(d);
          GL::Attachment attachment(*instance);
          checkReadbackWindow(*instance, attachment, *nan, nanHooks.floatOutputClearBits);
        }
        output->setPixelDepth(depth);
      }
    }
    checkRenderChain(*instance, c1);
    instance->destroyInstanceAction();
    delete instance;
  }

} // namespace

int main()
{
  checkBackendNames();
  checkDefaultBackends();
  checkDefaultRendererOrder();
  checkEglDeviceSkipped();
  checkGLXWithoutDisplay();
  if (!parseBackends()) {
    return 1;
  }
  checkPool();
  checkAcquireContext();
  checkTrimUnclaimed();
  checkCurrentContext();
  checkLostHold();
  checkSuspend();

  GL::Hooks hooks;
  hooks.log = [](OFX::Host::LogLevel level, const std::string &message) {
    static const char *const kLevels[] = { "error", "warning", "info", "debug" };
    std::printf("  [%s] %s\n", kLevels[static_cast<int>(level)], message.c_str());
  };
  std::string error;
  std::unique_ptr<GL::Context> c1 = GL::createContext(hooks, gBackends, -1, &error);
  if (!c1) {
    skip("no OpenGL context (" + error + "): the texture and render checks");
  } else {
    const std::vector<GL::RendererInfo> renderers = GL::listRenderers(hooks, gBackends);
    check("listRenderers: at least one", !renderers.empty());
    checkRendererSelection(hooks, renderers);
    checkSoftwareRefused(renderers);
    checkLoaderInsideDriverCall(*c1);
    for (const GL::RendererInfo &r : renderers) {
      std::printf("  renderer %s %d: %s, %s, %s%s, max texture %d, GLSL %s, video memory %lld MiB\n",
                  GL::backendName(r.backend), r.id, r.renderer.c_str(), r.vendor.c_str(), r.version.c_str(),
                  r.software ? " (software)" : "", r.maxTextureSize, r.shadingLanguageVersion.c_str(),
                  static_cast<long long>(r.videoMemoryBytes >> 20));
      // EGL's only source is GL_NVX_gpu_memory_info, not asked of a software rasterizer
      // (Context::initialize())
      const bool egl = r.backend == GL::Backend::EGLSurfaceless || r.backend == GL::Backend::EGLDevice;
      check(std::string("renderer ") + GL::backendName(r.backend) + " " + std::to_string(r.id) +
              ": the video memory is known or 0, and 0 for an EGL software rasterizer",
            r.videoMemoryBytes >= 0 && !(egl && r.software && r.videoMemoryBytes != 0));
    }
    // OpenGL 2.0 and later have GL_SHADING_LANGUAGE_VERSION (the compatibility and legacy profiles)
    check("the context's GLSL version (GL_SHADING_LANGUAGE_VERSION)",
          c1->info().version.compare(0, 2, "1.") == 0 || !c1->info().shadingLanguageVersion.empty());
    {
      GL::CurrentContext current(*c1);
      check("CurrentContext on an OpenGL context: current in the driver", current.ok() && currentNativeContext() == c1->nativeContext());
      std::unique_ptr<GL::Context> other = GL::createContext(hooks, gBackends);
      check("createContext() while a context is current: that one is current again after",
            other && currentNativeContext() == c1->nativeContext());
      if (other) {
        GL::CurrentContext refused(*other);
        check("a scope on a second context while the thread holds one: refused, the first stays current",
              !refused.ok() && currentNativeContext() == c1->nativeContext());
      }
      if (current.ok()) {
        checkTextures(*c1);
        checkTextureClears(*c1);
      }
    }
    checkTexturePool(hooks);
    checkCreatorThreadEnds(hooks);
    checkEGLThreadRelease(hooks, *c1);
    std::unique_ptr<GL::Context> c2 = GL::createContext(hooks, gBackends, -1, &error);
    check("a second context", c2 != nullptr);
    if (c2) {
      PluginCache::useStdOFXPluginsLocation(false); // only OFX_PLUGIN_PATH
      GLTestHost host;
      ImageEffect::gImageEffectHost = &host;
      // the host can render with OpenGL (a plug-in reads it in kOfxActionDescribe)
      host.getProperties().setStringProperty(kOfxImageEffectPropOpenGLRenderSupported, "true");
      checkRenders(host, *c1, *c2);
    }
  }
  std::printf("openglRenderChecks: %d failure(s)\n", GPUChecks::gFailures);
  return GPUChecks::gFailures ? 1 : 0;
}
