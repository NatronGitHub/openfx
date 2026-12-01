// Copyright OpenFX and contributors to the OpenFX project.
// SPDX-License-Identifier: BSD-3-Clause

// MultiThreadTest: a test plug-in of the host's multi-thread suite (OfxMultiThreadSuiteV1,
// ofxMultiThread.h). It renders Output = gain * Source (RGB; alpha copied), float RGBA, with the
// rows split over the threads of multiThread(), and checks the suite's contract on the way:
// - multiThread(func, numCPUs + 1) calls func once per index 0..n-1, n = multiThreadNumCPUs()
//   ("the threads will be limited to the number of CPUs returned by multiThreadNumCPUs"), each
//   told n ("the number of threads actually launched"), on n distinct threads ("nThreads separate
//   threads of computation");
// - in func, multiThreadIndex() is its index, multiThreadIsSpawnedThread() is 1 (on the render's
//   thread too, which the host may use as thread 0), and a nested multiThread() is
//   kOfxStatErrExists ("This function cannot be called recursively"); outside, they are 0;
// - a mutex created with lockCount 1 ("Creates a new mutex with lockCount locks on the mutex
//   initially set") is held by the render's thread: the other threads' mutexTryLock() is
//   kOfxStatFailed, the render's thread may lock it again (a lock count), and after its one unlock
//   another thread gets it;
// - in func, the plug-in calls the parameter suite (paramGetValue), and with "fetchInThreads" the
//   image effect suite (clipGetImage, clipReleaseImage) and the property suite, as a plug-in may;
// - with "supportProcessor", the same through the Support library's OFX::MultiThread::Processor,
//   whose nested Processor in a thread function must run inline, once, as (0, 1).
// A failed check makes the render fail, with an error message that says which. A render that
// passes logs "MultiThreadTest: <n> threads" (kOfxMessageLog), and BeginSequenceRender logs
// "MultiThreadTest: BeginSequenceRender: <n> CPUs". The output doesn't depend on n.
// Used by HostSupport/tests/functional/multiThreadChecks.cpp and
// HostSupport/python/tests/functional/test_multithread.py (#451).

#if defined(_WIN32) || defined(__WIN32__) || defined(WIN32)
#include <windows.h>
#endif

#include <set>
#include <string>
#include <thread>
#include <vector>

#include "ofxMultiThread.h"
#include "ofxsImageEffect.h"
#include "ofxsMultiThread.h"

#define kParamGain "gain"
#define kParamFetchInThreads "fetchInThreads"
#define kParamSupportProcessor "supportProcessor"

namespace {

  /// what the thread functions share (the render's thread fills it before multiThread())
  struct ThreadData {
    const OfxMultiThreadSuiteV1 *mt = nullptr;
    const OfxImageEffectSuiteV1 *effects = nullptr;
    const OfxPropertySuiteV1 *props = nullptr;
    const OfxParameterSuiteV1 *params = nullptr;
    unsigned int expected = 0;      ///< the thread count multiThread() must launch
    std::thread::id renderThread;   ///< the thread of the render action
    OfxMutexHandle held = nullptr;  ///< created with lockCount 1 by the render's thread
    OfxMutexHandle record = nullptr;  ///< guards calls, ids and errors
    std::vector<int> calls;         ///< the calls of each index
    std::vector<std::thread::id> ids;  ///< the thread of each index
    std::string errors;
    OfxParamHandle gain = nullptr;
    bool fetchInThreads = false;
    OfxImageClipHandle srcClip = nullptr, dstClip = nullptr;
    OfxTime time = 0.;
    void *dstData = nullptr;        ///< the output image's pixels (a fetch in a thread gets them too)
    const OFX::Image *src = nullptr;
    OFX::Image *dst = nullptr;
    OfxRectI window = { 0, 0, 0, 0 };
  };

  /// a mutex of the suite, destroyed with the object (R.1)
  class SuiteMutex {
  public:
    SuiteMutex(const OfxMultiThreadSuiteV1 *mt, int lockCount) : _mt(mt)
    {
      if (_mt->mutexCreate(&_handle, lockCount) != kOfxStatOK) {
        OFX::throwSuiteStatusException(kOfxStatFailed);
      }
    }
    ~SuiteMutex() { _mt->mutexDestroy(_handle); }
    SuiteMutex(const SuiteMutex &) = delete;
    SuiteMutex &operator=(const SuiteMutex &) = delete;
    OfxMutexHandle handle() const { return _handle; }

  private:
    const OfxMultiThreadSuiteV1 *_mt;
    OfxMutexHandle _handle = nullptr;
  };

  void nestedFunction(unsigned int, unsigned int, void *) {}

  /// one thread of the render: the checks, then its rows of the render window
  void threadFunction(unsigned int index, unsigned int n, void *arg)
  {
    ThreadData &d = *static_cast<ThreadData *>(arg);
    std::string err;
    auto fail = [&](const std::string &what) { err += " thread " + std::to_string(index) + ": " + what + ";"; };
    if (n != d.expected) {
      fail("threadMax " + std::to_string(n) + ", expected " + std::to_string(d.expected));
    }
    unsigned int i = n + 1;
    if (d.mt->multiThreadIndex(&i) != kOfxStatOK || i != index) {
      fail("multiThreadIndex() is " + std::to_string(i));
    }
    if (d.mt->multiThreadIsSpawnedThread() != 1) {
      fail("multiThreadIsSpawnedThread() isn't 1");
    }
    if (d.mt->multiThread(nestedFunction, 2, nullptr) != kOfxStatErrExists) {
      fail("a nested multiThread() isn't kOfxStatErrExists");
    }
    const OfxStatus tryLock = d.mt->mutexTryLock(d.held);
    if (std::this_thread::get_id() == d.renderThread) {
      // (the holder: one more lock)
      if (tryLock != kOfxStatOK || d.mt->mutexUnLock(d.held) != kOfxStatOK) {
        fail("the render's thread can't lock again the mutex it holds");
      }
    } else if (tryLock != kOfxStatFailed) {
      fail("mutexTryLock() of the mutex that the render's thread holds isn't kOfxStatFailed");
      if (tryLock == kOfxStatOK) {
        d.mt->mutexUnLock(d.held);
      }
    }
    double gain = 0.;
    if (d.params->paramGetValue(d.gain, &gain) != kOfxStatOK) {
      fail("paramGetValue() failed");
    }
    if (d.fetchInThreads) {
      // the output: the render's one image ("the same image" each fetch: its pixels)
      OfxPropertySetHandle out = nullptr;
      void *data = nullptr;
      if (d.effects->clipGetImage(d.dstClip, d.time, nullptr, &out) != kOfxStatOK ||
          d.props->propGetPointer(out, kOfxImagePropData, 0, &data) != kOfxStatOK || data != d.dstData) {
        fail("clipGetImage() of the output isn't the render's output image");
      }
      if (out && d.effects->clipReleaseImage(out) != kOfxStatOK) {
        fail("clipReleaseImage() of the output failed");
      }
      OfxPropertySetHandle in = nullptr;
      if (d.src) {
        int bounds[4] = { 0, 0, 0, 0 };
        if (d.effects->clipGetImage(d.srcClip, d.time, nullptr, &in) != kOfxStatOK ||
            d.props->propGetIntN(in, kOfxImagePropBounds, 4, bounds) != kOfxStatOK) {
          fail("clipGetImage() of the source failed");
        }
        if (in && d.effects->clipReleaseImage(in) != kOfxStatOK) {
          fail("clipReleaseImage() of the source failed");
        }
      }
    }

    // the rows of this thread
    const int h = d.window.y2 - d.window.y1;
    const int y1 = d.window.y1 + static_cast<int>(static_cast<long long>(h) * index / n);
    const int y2 = d.window.y1 + static_cast<int>(static_cast<long long>(h) * (index + 1) / n);
    for (int y = y1; y < y2; ++y) {
      for (int x = d.window.x1; x < d.window.x2; ++x) {
        float *o = static_cast<float *>(d.dst->getPixelAddress(x, y));
        const float *s = d.src ? static_cast<const float *>(d.src->getPixelAddress(x, y)) : nullptr;
        if (!o) {
          continue;
        }
        for (int c = 0; c < 4; ++c) {
          o[c] = !s ? 0.f : c < 3 ? static_cast<float>(gain * s[c]) : s[c];
        }
      }
    }

    if (d.mt->mutexLock(d.record) != kOfxStatOK) {
      fail("mutexLock() failed");  // (no lock: the record below races, the render fails anyway)
    }
    if (index < d.calls.size()) {
      ++d.calls[index];
      d.ids[index] = std::this_thread::get_id();
    } else {
      err += " index " + std::to_string(index) + " out of range;";
    }
    d.errors += err;
    d.mt->mutexUnLock(d.record);
  }

  /// a Support library Processor inside a thread function: OFX::MultiThread::isSpawnedThread() is
  /// 1 there, so it runs its function once, (0, 1), on that thread, without calling multiThread()
  /// (which would be kOfxStatErrExists, and make Processor::multiThread() throw)
  class NestedProcessor : public OFX::MultiThread::Processor {
  public:
    int calls = 0;
    unsigned int max = 0;
    std::thread::id thread;
    void multiThreadFunction(unsigned int, unsigned int nThreads) override
    {
      ++calls;
      max = nThreads;
      thread = std::this_thread::get_id();
    }
  };

  /// supportProcessor: the thread functions through the Support library's Processor (what most
  /// plug-ins use), each running a NestedProcessor first
  class RowProcessor : public OFX::MultiThread::Processor {
  public:
    explicit RowProcessor(ThreadData &d) : _d(d) {}
    void multiThreadFunction(unsigned int index, unsigned int nThreads) override
    {
      NestedProcessor nested;
      std::string err;
      try {
        nested.multiThread(2);
      } catch (...) {
        err = " thread " + std::to_string(index) + ": a nested Processor threw;";
      }
      if (err.empty() && (nested.calls != 1 || nested.max != 1 || nested.thread != std::this_thread::get_id())) {
        err = " thread " + std::to_string(index) + ": a nested Processor didn't run once, (0, 1), on its thread;";
      }
      if (!err.empty()) {
        _d.mt->mutexLock(_d.record);
        _d.errors += err;
        _d.mt->mutexUnLock(_d.record);
      }
      threadFunction(index, nThreads, &_d);
    }

  private:
    ThreadData &_d;
  };

  class MultiThreadTestPlugin : public OFX::ImageEffect {
  public:
    explicit MultiThreadTestPlugin(OfxImageEffectHandle handle)
      : ImageEffect(handle)
      , _dstClip(fetchClip(kOfxImageEffectOutputClipName))
      , _srcClip(fetchClip(kOfxImageEffectSimpleSourceClipName))
      , _fetchInThreads(fetchBooleanParam(kParamFetchInThreads))
      , _supportProcessor(fetchBooleanParam(kParamSupportProcessor))
    {
    }

    void render(const OFX::RenderArguments &args) override;

    /// logs "MultiThreadTest: BeginSequenceRender: <n> CPUs" (multiThreadNumCPUs()): a host whose
    /// OpenGL context is on the action's thread only reports 1 there
    void beginSequenceRender(const OFX::BeginSequenceRenderArguments &args) override
    {
      (void)args;
      const OfxMultiThreadSuiteV1 *mt = static_cast<const OfxMultiThreadSuiteV1 *>(OFX::fetchSuite(kOfxMultiThreadSuite, 1, true));
      unsigned int n = 0;
      if (mt && mt->multiThreadNumCPUs(&n) == kOfxStatOK) {
        sendMessage(OFX::Message::eMessageLog, "", "MultiThreadTest: BeginSequenceRender: " + std::to_string(n) + " CPUs");
      }
    }

  private:
    OFX::Clip *_dstClip;
    OFX::Clip *_srcClip;
    OFX::BooleanParam *_fetchInThreads;
    OFX::BooleanParam *_supportProcessor;
  };

  void MultiThreadTestPlugin::render(const OFX::RenderArguments &args)
  {
    ThreadData d;
    d.mt = static_cast<const OfxMultiThreadSuiteV1 *>(OFX::fetchSuite(kOfxMultiThreadSuite, 1, true));
    d.effects = static_cast<const OfxImageEffectSuiteV1 *>(OFX::fetchSuite(kOfxImageEffectSuite, 1, true));
    d.props = static_cast<const OfxPropertySuiteV1 *>(OFX::fetchSuite(kOfxPropertySuite, 1, true));
    d.params = static_cast<const OfxParameterSuiteV1 *>(OFX::fetchSuite(kOfxParameterSuite, 1, true));
    if (!d.mt || !d.effects || !d.props || !d.params) {
      OFX::throwSuiteStatusException(kOfxStatErrMissingHostFeature);
    }
    OFX::auto_ptr<OFX::Image> dst(_dstClip->fetchImage(args.time));
    OFX::auto_ptr<OFX::Image> src(_srcClip->fetchImage(args.time));
    if (!dst.get() || dst->getPixelDepth() != OFX::eBitDepthFloat || dst->getPixelComponents() != OFX::ePixelComponentRGBA ||
        (src.get() && (src->getPixelDepth() != OFX::eBitDepthFloat || src->getPixelComponents() != OFX::ePixelComponentRGBA))) {
      OFX::throwSuiteStatusException(kOfxStatErrImageFormat);
    }

    std::string errors;
    unsigned int index = 1;
    if (d.mt->multiThreadIsSpawnedThread() != 0 || d.mt->multiThreadIndex(&index) != kOfxStatOK || index != 0) {
      errors += " outside the thread functions, multiThreadIsSpawnedThread() or multiThreadIndex() isn't 0;";
    }
    unsigned int nCPUs = 0;
    if (d.mt->multiThreadNumCPUs(&nCPUs) != kOfxStatOK || nCPUs == 0) {
      OFX::throwSuiteStatusException(kOfxStatFailed);
    }
    OfxParamSetHandle paramSet = nullptr;
    if (d.effects->getParamSet(getHandle(), &paramSet) != kOfxStatOK ||
        d.params->paramGetHandle(paramSet, kParamGain, &d.gain, nullptr) != kOfxStatOK) {
      OFX::throwSuiteStatusException(kOfxStatFailed);
    }
    const SuiteMutex held(d.mt, 1), record(d.mt, 0);
    d.held = held.handle();
    d.record = record.handle();
    d.expected = nCPUs;
    d.renderThread = std::this_thread::get_id();
    d.calls.assign(nCPUs, 0);
    d.ids.assign(nCPUs, std::thread::id());
    d.fetchInThreads = _fetchInThreads->getValue();
    d.srcClip = _srcClip->getHandle();
    d.dstClip = _dstClip->getHandle();
    d.time = args.time;
    d.dstData = dst->getPixelData();
    d.src = src.get();
    d.dst = dst.get();
    d.window = args.renderWindow;

    // (one more than the CPUs: the suite launches nCPUs)
    OfxStatus st = kOfxStatOK;
    if (_supportProcessor->getValue()) {
      RowProcessor processor(d);
      try {
        processor.multiThread(nCPUs + 1);
      } catch (const OFX::Exception::Suite &e) {
        st = e.status();
      } catch (...) {
        st = kOfxStatFailed;
      }
    } else {
      st = d.mt->multiThread(threadFunction, nCPUs + 1, &d);
    }
    errors += d.errors;
    if (st != kOfxStatOK) {
      errors += " multiThread() returned " + std::to_string(st) + ";";
    }
    for (unsigned int i = 0; i < nCPUs; ++i) {
      if (d.calls[i] != 1) {
        errors += " index " + std::to_string(i) + " ran " + std::to_string(d.calls[i]) + " times;";
      }
    }
    if (std::set<std::thread::id>(d.ids.begin(), d.ids.end()).size() != nCPUs) {
      errors += " the thread functions didn't run on " + std::to_string(nCPUs) + " distinct threads;";
    }
    // the render's thread holds it once (lockCount 1): after one unlock, another thread gets it
    // (no unlock at count 0: undefined in some hosts, e.g. on a recursive mutex of Qt)
    OfxStatus otherTryLock = kOfxStatFailed;
    if (d.mt->mutexUnLock(d.held) == kOfxStatOK) {
      std::thread other([&] {
        otherTryLock = d.mt->mutexTryLock(d.held);
        if (otherTryLock == kOfxStatOK) {
          d.mt->mutexUnLock(d.held);
        }
      });
      other.join();
    }
    if (otherTryLock != kOfxStatOK) {
      errors += " the mutex created with lockCount 1 isn't held once by the render's thread;";
    }
    if (!errors.empty()) {
      sendMessage(OFX::Message::eMessageError, "", "MultiThreadTest:" + errors);
      OFX::throwSuiteStatusException(kOfxStatFailed);
    }
    sendMessage(OFX::Message::eMessageLog, "", "MultiThreadTest: " + std::to_string(nCPUs) + " threads");
  }

}  // namespace

mDeclarePluginFactory(MultiThreadTestPluginFactory, {}, {});

void MultiThreadTestPluginFactory::describe(OFX::ImageEffectDescriptor &desc)
{
  desc.setLabels("MultiThreadTest", "MultiThreadTest", "MultiThreadTest");
  desc.setPluginGrouping("OFX");
  desc.setPluginDescription("A test of the host's multi-thread suite: Output = gain * Source, rendered on the "
                            "threads of multiThread(), whose contract it checks (the render fails otherwise).");
  desc.addSupportedContext(OFX::eContextFilter);
  desc.addSupportedBitDepth(OFX::eBitDepthFloat);
  desc.setSingleInstance(false);
  desc.setHostFrameThreading(false);
  desc.setSupportsMultiResolution(true);
  desc.setSupportsTiles(true);
  desc.setTemporalClipAccess(false);
  desc.setRenderTwiceAlways(false);
  desc.setSupportsMultipleClipPARs(false);
}

void MultiThreadTestPluginFactory::describeInContext(OFX::ImageEffectDescriptor &desc, OFX::ContextEnum /*context*/)
{
  OFX::ClipDescriptor *srcClip = desc.defineClip(kOfxImageEffectSimpleSourceClipName);
  srcClip->addSupportedComponent(OFX::ePixelComponentRGBA);
  srcClip->setSupportsTiles(true);
  OFX::ClipDescriptor *dstClip = desc.defineClip(kOfxImageEffectOutputClipName);
  dstClip->addSupportedComponent(OFX::ePixelComponentRGBA);
  dstClip->setSupportsTiles(true);

  OFX::DoubleParamDescriptor *gain = desc.defineDoubleParam(kParamGain);
  gain->setLabel("Gain");
  gain->setHint("Output = gain * Source (RGB). Each thread function reads it (paramGetValue).");
  gain->setDefault(0.5);
  gain->setRange(0., 10.);
  gain->setDisplayRange(0., 2.);

  OFX::BooleanParamDescriptor *fetch = desc.defineBooleanParam(kParamFetchInThreads);
  fetch->setLabel("Fetch In Threads");
  fetch->setHint("Each thread function also fetches and releases the output and source images (clipGetImage), "
                 "as a plug-in may: the host must allow it on the plug-in's threads.");
  fetch->setDefault(false);
  fetch->setAnimates(false);

  OFX::BooleanParamDescriptor *processor = desc.defineBooleanParam(kParamSupportProcessor);
  processor->setLabel("Support Processor");
  processor->setHint("The thread functions run through the Support library's OFX::MultiThread::Processor, and each "
                     "runs a nested Processor, which must run once on its thread (multiThreadIsSpawnedThread() is 1).");
  processor->setDefault(false);
  processor->setAnimates(false);
}

OFX::ImageEffect *MultiThreadTestPluginFactory::createInstance(OfxImageEffectHandle handle, OFX::ContextEnum /*context*/)
{
  return new MultiThreadTestPlugin(handle);
}

static MultiThreadTestPluginFactory p("net.sf.openfx.MultiThreadTestPlugin", 1, 0);
mRegisterPluginFactoryInstance(p)
