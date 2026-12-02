// Copyright OpenFX and contributors to the OpenFX project.
// SPDX-License-Identifier: BSD-3-Clause

////////////////////////////////////////////////////////////////////////////////
/// multiThreadChecks: functional checks of HostSupport's own multi-thread suite
/// (OfxMultiThreadSuiteV1 without OFX_SUPPORTS_MULTITHREAD, ImageEffect::setNumThreads(), #451),
/// against ofxMultiThread.h (each check quotes what it follows):
/// - the suite itself, called as a plug-in does: the thread count, the calls and indices of
///   multiThread(), multiThreadIndex() and multiThreadIsSpawnedThread(), the recursion rule, the
///   statuses, the GPU renders (one thread), the spawned threads' stack size (#458), and the
///   mutexes (lock count, recursion, handles);
/// - the image reference count (ImageBase), which the plug-in's threads change at once;
/// - Support/Plugins/MultiThread (MultiThreadTest), which checks the suite from a plug-in, rendered
///   on hostDemo's host classes with 1 and 4 threads (the same output), through the Support
///   library's Processor (with a nested one), in the render actions with OpenGL (1 thread, in
///   BeginSequenceRender and Render), and from a thread function (an action there isn't in a
///   thread function). It needs OFX_PLUGIN_PATH; without it, its checks are skipped, unless
///   OFXH_REQUIRE=1 (ctest), which makes them fail.
/// Run by ctest (cpp-multiThreadChecks, cmake/OpenFXTests.cmake); exits with 1 if a check fails.

#include <algorithm>
#include <atomic>
#include <chrono>
#include <condition_variable>
#include <cstdio>
#include <cstdlib>
#include <list>
#include <map>
#include <memory>
#include <mutex>
#include <new>
#include <set>
#include <stdexcept>
#include <string>
#include <thread>
#include <vector>

#include "ofxCore.h"
#include "ofxMultiThread.h"

#include "ofxhClip.h"
#include "ofxhImageEffect.h"
#include "ofxhImageEffectAPI.h"
#include "ofxhPluginCache.h"
#include "hostDemoEffectInstance.h"
#include "hostDemoClipInstance.h"
#include "hostDemoHostDescriptor.h"
#ifdef OFX_EXTENSIONS_NUKE
#include "nuke/fnOfxExtensions.h"
#endif

using namespace OFX::Host;

namespace {

  int gChecks = 0;
  int gFailures = 0;

  void check(const std::string &what, bool ok)
  {
    ++gChecks;
    if (!ok) {
      ++gFailures;
      std::printf("multiThreadChecks: %s: FAILED\n", what.c_str());
    }
  }

  /// what the thread functions of checkMultiThread() saw
  struct Calls {
    std::mutex mutex;  // guards the rest
    std::vector<unsigned int> indices, maxes, suiteIndices;
    std::vector<int> spawned;
    std::vector<std::thread::id> threads;
    std::vector<OfxStatus> nested;
    // the barrier: every thread function waits for all n (so they run at once)
    std::condition_variable arrived;
    unsigned int waiting = 0;
    bool barrierTimedOut = false;
    bool barrier = false;
    unsigned int barrierCount = 0;
  };

  const OfxMultiThreadSuiteV1 *gMT = nullptr;

  void nestedFunction(unsigned int, unsigned int, void *) {}

  void recordFunction(unsigned int index, unsigned int max, void *arg)
  {
    Calls &c = *static_cast<Calls *>(arg);
    unsigned int suiteIndex = max + 1;
    gMT->multiThreadIndex(&suiteIndex);
    const int spawned = gMT->multiThreadIsSpawnedThread();
    const OfxStatus nested = gMT->multiThread(nestedFunction, 2, nullptr);
    std::unique_lock<std::mutex> lock(c.mutex);
    c.indices.push_back(index);
    c.maxes.push_back(max);
    c.suiteIndices.push_back(suiteIndex);
    c.spawned.push_back(spawned);
    c.threads.push_back(std::this_thread::get_id());
    c.nested.push_back(nested);
    if (c.barrier) {
      ++c.waiting;
      c.arrived.notify_all();
      if (!c.arrived.wait_for(lock, std::chrono::seconds(20), [&] { return c.waiting >= c.barrierCount; })) {
        c.barrierTimedOut = true;
      }
    }
  }

  void throwingFunction(unsigned int index, unsigned int, void *arg)
  {
    static_cast<std::atomic<int> *>(arg)->fetch_add(1);
    if (index == 1) {
      throw std::runtime_error("thread function");
    }
  }

  void badAllocFunction(unsigned int index, unsigned int, void *)
  {
    if (index == 0) {
      throw std::bad_alloc();
    }
  }

  /// setNumThreads() and multiThreadNumCPUs(): "the number of CPUs available for SMP processing"
  /// is the configured count, 1 by default (a single-threaded host's suite), 0 taken as 1
  void checkThreadCount()
  {
    check("getNumThreads() is 1 by default", ImageEffect::getNumThreads() == 1);
    unsigned int n = 0;
    check("multiThreadNumCPUs() is 1 by default", gMT->multiThreadNumCPUs(&n) == kOfxStatOK && n == 1);
    check("multiThreadNumCPUs(NULL) is kOfxStatFailed", gMT->multiThreadNumCPUs(nullptr) == kOfxStatFailed);
    ImageEffect::setNumThreads(0);
    check("setNumThreads(0) is 1", ImageEffect::getNumThreads() == 1);
    ImageEffect::setNumThreads(4);
    check("multiThreadNumCPUs() is setNumThreads()'s", gMT->multiThreadNumCPUs(&n) == kOfxStatOK && n == 4 &&
          ImageEffect::getNumThreads() == 4);
  }

  /// multiThread(func, nThreads) with 4 threads: "Each thread will call 'func' passing in the
  /// index of the thread and the number of threads actually launched"; "nThreads can be more than
  /// the value returned by multiThreadNumCPUs, however the threads will be limited to the number
  /// of CPUs returned by multiThreadNumCPUs"; "spawn nThreads separate threads of computation"
  /// (they run at once: a barrier of all of them returns); multiThreadIndex() "returns the thread
  /// index, which is the same as the threadIndex argument", "If there are no threads currently
  /// spawned, then this function will set threadIndex to 0"; multiThreadIsSpawnedThread() is 1
  /// in the thread functions (the calling thread's index 0 too) and 0 outside; "This function
  /// cannot be called recursively", "kOfxStatErrExists, failed in an attempt to call
  /// multiThread recursively"
  void checkMultiThread()
  {
    ImageEffect::setNumThreads(4);
    for (unsigned int requested : { 8u, 4u, 2u, 1u, 0u }) {
      const unsigned int expected = requested == 0 ? 1 : std::min(requested, 4u);
      const std::string what = "multiThread(func, " + std::to_string(requested) + ") with 4 threads: ";
      Calls c;
      c.barrier = true;
      c.barrierCount = expected;
      check(what + "kOfxStatOK", gMT->multiThread(recordFunction, requested, &c) == kOfxStatOK);
      check(what + std::to_string(expected) + " calls", c.indices.size() == expected);
      check(what + "the indices 0..n-1 once each",
            std::set<unsigned int>(c.indices.begin(), c.indices.end()).size() == expected &&
            *std::max_element(c.indices.begin(), c.indices.end()) == expected - 1);
      bool maxes = true, suite = true, spawned = true, nested = true;
      for (size_t i = 0; i < c.indices.size(); ++i) {
        maxes = maxes && c.maxes[i] == expected;
        suite = suite && c.suiteIndices[i] == c.indices[i];
        spawned = spawned && c.spawned[i] == 1;
        nested = nested && c.nested[i] == kOfxStatErrExists;
      }
      check(what + "threadMax is the number launched", maxes);
      check(what + "multiThreadIndex() is the index", suite);
      check(what + "multiThreadIsSpawnedThread() is 1 in the thread functions", spawned);
      check(what + "a nested multiThread() is kOfxStatErrExists", nested);
      check(what + "distinct threads, running at once",
            std::set<std::thread::id>(c.threads.begin(), c.threads.end()).size() == expected && !c.barrierTimedOut);
      bool calling = false;
      for (size_t i = 0; i < c.indices.size(); ++i) {
        calling = calling || (c.indices[i] == 0 && c.threads[i] == std::this_thread::get_id());
      }
      check(what + "index 0 runs on the calling thread", calling);
    }
    unsigned int index = 7;
    check("outside multiThread(), multiThreadIndex() is 0 and multiThreadIsSpawnedThread() 0",
          gMT->multiThreadIndex(&index) == kOfxStatOK && index == 0 && gMT->multiThreadIsSpawnedThread() == 0);
    check("multiThreadIndex(NULL) is kOfxStatFailed", gMT->multiThreadIndex(nullptr) == kOfxStatFailed);
    check("multiThread(NULL) is kOfxStatFailed", gMT->multiThread(nullptr, 2, nullptr) == kOfxStatFailed);
    // (the spec has no status for a thread function that throws: the suite catches it, as
    // Natron's, and every thread function still runs and is waited for)
    std::atomic<int> calls(0);
    check("a thread function that throws: kOfxStatFailed, after all of them ran",
          gMT->multiThread(throwingFunction, 4, &calls) == kOfxStatFailed && calls == 4);
    check("a thread function that throws std::bad_alloc: kOfxStatErrMemory",
          gMT->multiThread(badAllocFunction, 4, nullptr) == kOfxStatErrMemory);
  }

  /// with 1 thread (the default), multiThread() runs func(0, 1) on the calling thread, as the
  /// single-threaded suite did before #451, but multiThreadIndex() and multiThreadIsSpawnedThread()
  /// follow the thread function there too
  void checkOneThread()
  {
    ImageEffect::setNumThreads(1);
    Calls c;
    check("multiThread(func, 4) with 1 thread: kOfxStatOK", gMT->multiThread(recordFunction, 4, &c) == kOfxStatOK);
    check("multiThread(func, 4) with 1 thread: func(0, 1) once, on the calling thread",
          c.indices.size() == 1 && c.indices[0] == 0 && c.maxes[0] == 1 && c.threads[0] == std::this_thread::get_id() &&
          c.spawned[0] == 1 && c.nested[0] == kOfxStatErrExists);
  }

  /// a stack buffer as big as plug-ins written for Natron may use in a thread function: 4 MB, of
  /// the spawned threads' 8 MB. A smaller stack crashes in the compiler's stack probe on macOS
  /// (512 KB by default) and Windows (1 MB); Linux's default is already 8 MB, so the check can't
  /// see a regression there (measuring the stack size would, for more code than it is worth)
  constexpr size_t kStackBufferSize = size_t(4) * 1024 * 1024;

  /// writes and reads back a kStackBufferSize stack buffer (volatile: it can't be elided); true
  /// if it read what it wrote
  bool touchStackBuffer()
  {
    volatile unsigned char buffer[kStackBufferSize];
    for (size_t i = 0; i < kStackBufferSize; i += 512) {
      buffer[i] = static_cast<unsigned char>(i >> 9);
    }
    bool ok = true;
    for (size_t i = 0; i < kStackBufferSize; i += 512) {
      ok = ok && buffer[i] == static_cast<unsigned char>(i >> 9);
    }
    return ok;
  }

  /// touchStackBuffer(), never inlined (a volatile pointer): inlined, its frame would be in
  /// stackBufferFunction()'s, allocated (and probed, e.g. by MinGW's ___chkstk_ms) on entry, before
  /// the index test, so on thread 0 too
  bool (*volatile gTouchStackBuffer)() = touchStackBuffer;

  /// touchStackBuffer() in the spawned threads (index 0 is on the calling thread, whose stack isn't
  /// the suite's: 1 or 2 MB on Windows)
  void stackBufferFunction(unsigned int index, unsigned int, void *arg)
  {
    if (index != 0 && gTouchStackBuffer()) {
      static_cast<std::atomic<unsigned int> *>(arg)->fetch_add(1);
    }
  }

  /// the spawned threads have the stack size of Natron's render threads (8 MB, #458), not the
  /// platform's default (512 KB on macOS): a thread function with a 4 MB stack buffer runs, with
  /// 4 threads (it crashes with a smaller stack)
  void checkStackSize()
  {
    ImageEffect::setNumThreads(4);
    std::atomic<unsigned int> ok(0);
    check("a thread function with a " + std::to_string(kStackBufferSize >> 20) +
          " MB stack buffer, 4 threads: kOfxStatOK",
          gMT->multiThread(stackBufferFunction, 4, &ok) == kOfxStatOK && ok == 3);
  }

  /// a thread that runs f() (the main thread checks the suite's mutexes from another thread)
  template <class F> auto onOtherThread(F f) -> decltype(f())
  {
    decltype(f()) r{};
    std::thread t([&] { r = f(); });
    t.join();
    return r;
  }

  /// the mutexes: "Creates a new mutex with lockCount locks on the mutex initially set" (held by
  /// the calling thread), "This can be negative" (no locks); "A successful lock causes the mutex's
  /// lock count to be increased by one and to block any other calls to lock the mutex until it
  /// is unlocked"; "Unlocking a mutex decreases its lock count by one"; mutexTryLock "kOfxStatFailed
  /// - if it did not get the lock"; "kOfxStatErrBadHandle - if the handle was bad"
  void checkMutexes()
  {
    OfxMutexHandle m = nullptr;
    check("mutexCreate(lockCount 2) is kOfxStatOK", gMT->mutexCreate(&m, 2) == kOfxStatOK && m != nullptr);
    auto otherTryLock = [&] {
      return onOtherThread([&] {
        const OfxStatus st = gMT->mutexTryLock(m);
        if (st == kOfxStatOK) {
          gMT->mutexUnLock(m);
        }
        return st;
      });
    };
    check("lockCount 2: another thread can't lock it", otherTryLock() == kOfxStatFailed);
    check("lockCount 2: the creating thread unlocks it once", gMT->mutexUnLock(m) == kOfxStatOK);
    check("lockCount 2, unlocked once: another thread still can't lock it", otherTryLock() == kOfxStatFailed);
    check("another thread can't unlock it (kOfxStatFailed)",
          onOtherThread([&] { return gMT->mutexUnLock(m); }) == kOfxStatFailed);
    check("lockCount 2: the creating thread unlocks it twice", gMT->mutexUnLock(m) == kOfxStatOK);
    check("lockCount 2, unlocked twice: another thread can lock it", otherTryLock() == kOfxStatOK);
    check("an unlocked mutex: mutexUnLock() is kOfxStatFailed", gMT->mutexUnLock(m) == kOfxStatFailed);
    check("mutexLock() twice (recursive)", gMT->mutexLock(m) == kOfxStatOK && gMT->mutexTryLock(m) == kOfxStatOK);
    // another thread's mutexLock() blocks until the lock count is 0
    std::atomic<bool> locked(false);
    std::thread waiter([&] {
      if (gMT->mutexLock(m) == kOfxStatOK) {
        locked = true;
        gMT->mutexUnLock(m);
      }
    });
    std::this_thread::sleep_for(std::chrono::milliseconds(50));
    check("another thread's mutexLock() waits while it is held", !locked);
    gMT->mutexUnLock(m);
    std::this_thread::sleep_for(std::chrono::milliseconds(50));
    check("another thread's mutexLock() waits while it is held (count 1 of 2)", !locked);
    gMT->mutexUnLock(m);
    waiter.join();
    check("another thread's mutexLock() gets it when the count is 0", locked);
    check("mutexDestroy() is kOfxStatOK", gMT->mutexDestroy(m) == kOfxStatOK);

    check("mutexCreate(lockCount -1) is kOfxStatOK", gMT->mutexCreate(&m, -1) == kOfxStatOK);
    check("lockCount -1: unlocked (another thread can lock it)", otherTryLock() == kOfxStatOK);
    check("lockCount -1: mutexUnLock() is kOfxStatFailed", gMT->mutexUnLock(m) == kOfxStatFailed);
    gMT->mutexDestroy(m);

    check("mutexCreate(NULL) is kOfxStatFailed", gMT->mutexCreate(nullptr, 0) == kOfxStatFailed);
    // a handle that mutexCreate() didn't return
    struct NotAMutex {
      unsigned long long words[8] = {};
    } notAMutex;
    OfxMutexHandle bad = reinterpret_cast<OfxMutexHandle>(&notAMutex);
    for (OfxMutexHandle h : { static_cast<OfxMutexHandle>(nullptr), bad }) {
      const std::string what = h ? "a bad handle" : "NULL";
      check("mutexLock(" + what + ") is kOfxStatErrBadHandle", gMT->mutexLock(h) == kOfxStatErrBadHandle);
      check("mutexUnLock(" + what + ") is kOfxStatErrBadHandle", gMT->mutexUnLock(h) == kOfxStatErrBadHandle);
      check("mutexTryLock(" + what + ") is kOfxStatErrBadHandle", gMT->mutexTryLock(h) == kOfxStatErrBadHandle);
      check("mutexDestroy(" + what + ") is kOfxStatErrBadHandle", gMT->mutexDestroy(h) == kOfxStatErrBadHandle);
    }
  }

  /// a mutex may be destroyed by the thread that gets it from an unlock, as soon as it has it:
  /// the unlock must not touch the mutex after another thread can have it (#451 review: it
  /// notified its condition variable after releasing its lock). This runs the pattern; the
  /// window of that use after free is too small to hit here, and it is in libc++'s code, which
  /// ASan and TSan don't see: the review reproduced it with a widened window
  void checkDestroyAfterUnlock()
  {
    bool ok = true;
    for (int i = 0; i < 1000 && ok; ++i) {
      OfxMutexHandle m = nullptr;
      ok = gMT->mutexCreate(&m, 1) == kOfxStatOK;  // (held by this thread)
      std::atomic<bool> waiting(false);
      std::atomic<OfxStatus> st(kOfxStatOK);
      std::thread t([&] {
        waiting = true;
        if (gMT->mutexLock(m) != kOfxStatOK || gMT->mutexUnLock(m) != kOfxStatOK || gMT->mutexDestroy(m) != kOfxStatOK) {
          st = kOfxStatFailed;
        }
      });
      while (!waiting) {
        std::this_thread::yield();
      }
      std::this_thread::yield();  // (the other thread is waiting for the lock, most of the time)
      ok = ok && gMT->mutexUnLock(m) == kOfxStatOK;
      t.join();
      ok = ok && st == kOfxStatOK;
    }
    check("a mutex destroyed by the thread that gets it from an unlock (1000 times)", ok);
  }

  /// an image that counts its deletions
  class CountedImage : public ImageEffect::Image {
  public:
    explicit CountedImage(std::atomic<int> &deleted) : _deleted(deleted) {}
    ~CountedImage() override { ++_deleted; }
  private:
    std::atomic<int> &_deleted;
  };

  /// the image reference count: the plug-in's threads fetch the same image (the host adds a
  /// reference, e.g. to the render's output image) and release it at once; the image is deleted
  /// once, by the last release (a data race on a plain int lost counts: #451)
  void checkImageReferences()
  {
    std::atomic<int> deleted(0);
    ImageEffect::Image *image = new CountedImage(deleted);
    std::vector<std::thread> threads;
    for (int t = 0; t < 4; ++t) {
      threads.emplace_back([image] {
        for (int i = 0; i < 20000; ++i) {
          image->addReference();
          image->releaseReference();
        }
      });
    }
    for (std::thread &t : threads) {
      t.join();
    }
    check("image references from 4 threads at once: not deleted", deleted == 0);
    image->releaseReference();
    check("image references from 4 threads at once: deleted by the last release", deleted == 1);
  }

  bool required()
  {
    const char *r = std::getenv("OFXH_REQUIRE");
    return r && std::string(r) == "1";
  }

  /// BeginSequenceRender, Render, EndSequenceRender of the instance on the project at scale 1, at
  /// time 0; the output's pixels (empty if the render failed)
  std::vector<float> render(MyHost::MyEffectInstance &instance, bool openGL, OfxStatus &status)
  {
    const OfxPointD renderScale = { 1., 1. };
    const OfxRectI window = instance.getProjectPixelRect(renderScale);
    std::map<ImageEffect::ClipInstance *, OfxRectD> rois;
    instance.setRenderState(renderScale, window, rois);
    MyHost::MyClipInstance *output =
      dynamic_cast<MyHost::MyClipInstance *>(instance.getClip(kOfxImageEffectOutputClipName));
    output->releaseOutputImage();
#ifndef OFX_SUPPORTS_OPENGLRENDER
    (void)openGL;
#endif
#ifdef OFX_EXTENSIONS_NUKE
    std::list<std::string> planes;
    planes.push_back(kFnOfxImagePlaneColour);
#endif
    for (auto action : { &ImageEffect::Instance::beginRenderAction, &ImageEffect::Instance::endRenderAction }) {
      if (action == &ImageEffect::Instance::endRenderAction) {
        status = instance.renderAction(0., kOfxImageFieldNone, window, renderScale, false, false,
#ifdef OFX_SUPPORTS_OPENGLRENDER
                                       openGL,
# ifdef OFX_EXTENSIONS_NATRON
                                       nullptr,
# endif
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
      }
      (instance.*action)(0., 0., 1., false, renderScale, false, false,
#ifdef OFX_SUPPORTS_OPENGLRENDER
                         openGL,
# ifdef OFX_EXTENSIONS_NATRON
                         nullptr,
# endif
#endif
                         false
#ifdef OFX_EXTENSIONS_NUKE
                         , 0
#endif
                         );
    }
    std::vector<float> pixels;
    const MyHost::MyImage *image = output->getOutputImage();
    if (status == kOfxStatOK && image) {
      const OfxRectI &b = image->getBounds();
      for (int y = b.y1; y < b.y2; ++y) {
        for (int x = b.x1; x < b.x2; ++x) {
          for (int c = 0; c < image->getNComponents(); ++c) {
            pixels.push_back(image->getComponentFloat(x, y, c));
          }
        }
      }
    }
    output->releaseOutputImage();
    instance.clearRenderState();
    return pixels;
  }

  /// the messages of the plug-in since 'from', as one string
  std::string messages(const MyHost::MyEffectInstance &instance, size_t from)
  {
    std::string r;
    const std::vector<MyHost::MessageRecord> &m = instance.getMessages();
    for (size_t i = from; i < m.size(); ++i) {
      r += m[i].type + ": " + m[i].text + "\n";
    }
    return r;
  }

  /// what checkActionInThreadFunction()'s thread function did
  struct ActionInThread {
    MyHost::MyEffectInstance *instance = nullptr;
    OfxStatus status = kOfxStatFailed;
    bool ran = false;
  };

  /// thread function 1 renders the instance (the render runs on that spawned thread)
  void renderInThreadFunction(unsigned int index, unsigned int, void *arg)
  {
    ActionInThread &a = *static_cast<ActionInThread *>(arg);
    if (index == 1) {
      a.ran = true;
      render(*a.instance, false, a.status);
    }
  }

  /// an action that a thread function calls (e.g. an upstream render through clipGetImage) is not
  /// in a thread function: its multiThread() isn't a recursive call ("This function cannot be
  /// called recursively" is about the thread functions themselves), and multiThreadIndex() and
  /// multiThreadIsSpawnedThread() are 0 there, which MultiThreadTest checks; its render runs on 2
  /// threads of its own
  void checkActionInThreadFunction(MyHost::MyEffectInstance &instance)
  {
    ImageEffect::setNumThreads(2);
    ActionInThread a;
    a.instance = &instance;
    const size_t from = instance.getMessages().size();
    check("a render action in a thread function: multiThread() is kOfxStatOK",
          gMT->multiThread(renderInThreadFunction, 2, &a) == kOfxStatOK && a.ran);
    const std::string m = messages(instance, from);
    check("a render action in a thread function succeeds, on 2 threads of its own" + (m.empty() ? "" : "; messages:\n" + m),
          a.status == kOfxStatOK && m.find("MultiThreadTest: 2 threads") != std::string::npos);
  }

  /// thread functions under a GPU render scope: "This value may be less than the actual number of
  /// CPUs on a machine, as the host may reserve other CPUs for itself": 1, and the function runs
  /// on the calling thread, where the scope (and the GPU context) is
  void checkGPURenderScope(const ImageEffect::Instance &instance)
  {
    ImageEffect::setNumThreads(4);
    int queue = 0;
    ImageEffect::GPURenderScope scope(instance, ImageEffect::GPURenderScope::API::OpenCL, &queue);
    unsigned int n = 0;
    check("in a GPURenderScope (OpenCL), multiThreadNumCPUs() is 1", gMT->multiThreadNumCPUs(&n) == kOfxStatOK && n == 1);
    Calls c;
    check("in a GPURenderScope (OpenCL), multiThread(func, 4) runs func(0, 1) on the calling thread",
          gMT->multiThread(recordFunction, 4, &c) == kOfxStatOK && c.indices.size() == 1 && c.maxes[0] == 1 &&
          c.threads[0] == std::this_thread::get_id());
    {
      ImageEffect::GPURenderScope cpu(instance, ImageEffect::GPURenderScope::API::CPU, nullptr);
      check("in a CPU GPURenderScope inside it, multiThreadNumCPUs() is 4",
            gMT->multiThreadNumCPUs(&n) == kOfxStatOK && n == 4);
    }
  }

  /// Support/Plugins/MultiThread (MultiThreadTest): its render checks the suite from the plug-in
  /// (see multiThread.cpp) and logs "MultiThreadTest: <n> threads"; with 1 and 4 threads the output
  /// is the same; in an OpenGL render action, 1 thread (the OpenGL context is on the render's
  /// thread)
  void checkPlugin(MyHost::Host &host)
  {
    const char *path = std::getenv("OFX_PLUGIN_PATH");
    if (!path || !*path) {
      if (required()) {
        check("OFX_PLUGIN_PATH is set (OFXH_REQUIRE=1)", false);
      } else {
        std::printf("multiThreadChecks: OFX_PLUGIN_PATH is not set: the plug-in checks are skipped\n");
      }
      return;
    }
    const char *pluginId = "net.sf.openfx.MultiThreadTestPlugin";
    ImageEffect::PluginCache cache(&host);
    cache.registerInCache(*PluginCache::getPluginCache());
    PluginCache::getPluginCache()->scanPluginFiles();
    ImageEffect::ImageEffectPlugin *plugin = cache.getPluginById(pluginId);
    check(std::string("plug-in ") + pluginId + " in OFX_PLUGIN_PATH", plugin != nullptr);
    if (plugin) {
      std::unique_ptr<ImageEffect::Instance> instance(plugin->createInstance(kOfxImageEffectContextFilter, nullptr));
      MyHost::MyEffectInstance *my = dynamic_cast<MyHost::MyEffectInstance *>(instance.get());
      check("createInstance", my != nullptr);
      if (my) {
        const OfxStatus st = my->createInstanceAction();
        check("createInstanceAction", st == kOfxStatOK || st == kOfxStatReplyDefault);
        check("getClipPreferences", my->getClipPreferences());
        struct Case {
          unsigned int threads;
          bool openGL;
          bool processor;  ///< supportProcessor: through the Support library's Processor
          unsigned int expected;
        };
        Param::BooleanInstance *processor =
          dynamic_cast<Param::BooleanInstance *>(my->getParam("supportProcessor"));
        check("MultiThreadTest's supportProcessor parameter", processor != nullptr);
        std::vector<float> reference;
        const Case cases[] = { { 1, false, false, 1 }, { 4, false, false, 4 }, { 4, false, true, 4 },
#ifdef OFX_SUPPORTS_OPENGLRENDER
                               { 4, true, false, 1 },
#endif
        };
        for (const Case &k : cases) {
          if (k.processor && !processor) {
            continue;
          }
          if (processor) {
            processor->set(k.processor);
          }
          ImageEffect::setNumThreads(k.threads);
          const std::string what = "MultiThreadTest with " + std::to_string(k.threads) + " threads" +
                                   (k.openGL ? " in an OpenGL render action" : "") +
                                   (k.processor ? " through the Support Processor (and a nested one)" : "") + ": ";
          const size_t from = my->getMessages().size();
          OfxStatus status = kOfxStatFailed;
          const std::vector<float> pixels = render(*my, k.openGL, status);
          const std::string m = messages(*my, from);
          check(what + "the render succeeds (the plug-in's checks pass)" + (m.empty() ? "" : "; messages:\n" + m),
                status == kOfxStatOK);
          check(what + "it ran on " + std::to_string(k.expected) + " threads",
                m.find("MultiThreadTest: " + std::to_string(k.expected) + " threads") != std::string::npos);
          // (BeginSequenceRender has the same rule: 1 with OpenGL)
          check(what + "multiThreadNumCPUs() is " + std::to_string(k.expected) + " in BeginSequenceRender",
                m.find("MultiThreadTest: BeginSequenceRender: " + std::to_string(k.expected) + " CPUs") != std::string::npos);
          if (reference.empty()) {
            reference = pixels;
            check(what + "an output", !pixels.empty());
          } else {
            check(what + "the output is the one of 1 thread", pixels == reference);
          }
        }
        if (processor) {
          processor->set(false);
        }
        checkActionInThreadFunction(*my);
        checkGPURenderScope(*instance);
        instance->destroyInstanceAction();
      }
    }
    PluginCache::clearPluginCache();
  }
}

int main()
{
  // (unbuffered: a crash shows the checks that ran before it)
  std::setvbuf(stdout, nullptr, _IONBF, 0);
  // only the plug-ins of OFX_PLUGIN_PATH; before the first getPluginCache()
  PluginCache::useStdOFXPluginsLocation(false);
  MyHost::Host host;
  ImageEffect::gImageEffectHost = &host; // (set by ImageEffectPluginCache in a real host)
  gMT = static_cast<const OfxMultiThreadSuiteV1 *>(host.fetchSuite(kOfxMultiThreadSuite, 1));
  check("the multi-thread suite", gMT != nullptr);
  if (!gMT) {
    return 1;
  }
  // (each group's name first: a crash shows where it happened)
  const auto run = [](const char *name, auto f) {
    std::printf("multiThreadChecks: %s\n", name);
    f();
  };
  run("checkThreadCount", checkThreadCount);
  run("checkMultiThread", checkMultiThread);
  run("checkOneThread", checkOneThread);
  run("checkStackSize", checkStackSize);
  run("checkMutexes", checkMutexes);
  run("checkDestroyAfterUnlock", checkDestroyAfterUnlock);
  run("checkImageReferences", checkImageReferences);
  run("checkPlugin", [&] { checkPlugin(host); });
  ImageEffect::setNumThreads(1);
  std::printf("multiThreadChecks: %d checks, %d failed\n", gChecks, gFailures);
  return gFailures ? 1 : 0;
}
