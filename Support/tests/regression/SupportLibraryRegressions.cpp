// Copyright OpenFX and contributors to the OpenFX project.
// SPDX-License-Identifier: BSD-3-Clause

/*
  The regression tests of support-library-test: each one reproduces a bug that was found and
  fixed in the Support library, and names its issue or PR; it stays as long as the bug could come
  back. Run by main() (../functional/SupportLibraryTest.cpp, which has the functional tests) after the
  functional tests; a failure prints "FAILED regression: ...".
*/

#include <map>
#include <stdexcept>
#include <string>
#include <utility>
#include <vector>

#include "../SupportLibraryTest.h"
#include "ofxsInteract.h"
#include "ofxsMultiThread.h"
#include "ofxKeySyms.h"

#ifdef __APPLE__
#include <mach-o/dyld.h>
#include <mach-o/loader.h>
#endif

namespace OFX {
  extern bool gHostDescriptionHasInit; // ofxsImageEffect.cpp
  extern ImageEffectHostDescription gHostDescription;
}

using namespace SupportLibraryTest;

namespace {

  class TestInteract : public OFX::OverlayInteract {
  public:
    TestInteract(OfxInteractHandle handle, OFX::ImageEffect* effect) : OFX::OverlayInteract(handle) { (void)effect; }
  };

  class TestInteractDescriptor : public OFX::DefaultEffectOverlayDescriptor<TestInteractDescriptor, TestInteract> {};

  /// #219 (8a3428e6): a NULL action passed to the interact entry point returns kOfxStatFailed
  /// (std::string(NULL) is undefined behaviour). The image effect entry point's twin is
  /// Support/Plugins/tests/regression/test_entry_point.py.
  void testNullInteractAction()
  {
    RegressionSection section;
    TestInteractDescriptor desc;
    CHECK(OFX::Private::interactMainEntry(NULL, NULL, NULL, NULL, desc) == kOfxStatFailed);
  }

  struct ThrowingMutex {
    int locks;
    int unlocks;
    ThrowingMutex() : locks(0), unlocks(0) {}
    void lock() { ++locks; }
    void unlock() { ++unlocks; throw std::runtime_error("unlock failed"); }
  };

  /// #219: OFX::MultiThread::AutoMutexT's destructor doesn't throw (std::terminate()) when the
  /// mutex's unlock() throws; an explicit unlock() still throws, and the destructor doesn't unlock
  /// again
  void testAutoMutexDestructorDoesNotThrow()
  {
    RegressionSection section;
    ThrowingMutex m;
    bool caught = false;
    try {
      // would call std::terminate() if the exception left ~AutoMutexT()
      OFX::MultiThread::AutoMutexT<ThrowingMutex> lock(m);
    } catch (...) {
      caught = true;
    }
    CHECK(!caught);
    CHECK(m.locks == 1);
    CHECK(m.unlocks == 1);

    // an explicit unlock() still throws, and the destructor doesn't unlock again
    caught = false;
    ThrowingMutex m2;
    {
      OFX::MultiThread::AutoMutexT<ThrowingMutex> lock2(m2);
      try {
        lock2.unlock();
      } catch (const std::runtime_error&) {
        caught = true;
      }
    }
    CHECK(caught);
    CHECK(m2.unlocks == 1);
  }

  /// #304 (45578b69): OFX::ParamSet::EditBlock's destructor doesn't throw (std::terminate()) when
  /// the host's paramEditEnd() fails, and ParamSet::endEditBlock() still reports the failure (the
  /// options are functional checks, testEditBlock() in SupportLibraryTest.cpp)
  void testEditBlockDestructorDoesNotThrow()
  {
    RegressionSection section;
    OfxParameterSuiteV1 suite = OfxParameterSuiteV1();
    suite.paramEditBegin = editBegin;
    suite.paramEditEnd = editEnd;
    OfxParameterSuiteV1* saved = OFX::Private::gParamSuite;
    OFX::Private::gParamSuite = &suite;
    TestEditParamSet set;

    // the destructor doesn't throw when paramEditEnd() fails
    resetEditSuite(kOfxStatOK, kOfxStatFailed);
    bool caught = false;
    try {
      // would call std::terminate() if the exception left ~EditBlock()
      EditBlock eb(set, "test");
    } catch (...) {
      caught = true;
    }
    CHECK(!caught);
    CHECK(gEditBegins == 1 && gEditEnds == 1);

    // ParamSet::endEditBlock() still reports the failure
    caught = false;
    try {
      set.endEditBlock();
    } catch (const OFX::Exception::Suite& e) {
      caught = e.status() == kOfxStatFailed;
    }
    CHECK(caught);

    OFX::Private::gParamSuite = saved;
  }

  // a param set with a param "p" already defined, without a host (no param suite is called)
  class TestParamSet : public OFX::ParamSetDescriptor {
  public:
    TestParamSet() { _definedParams["p"] = new OFX::DummyParamDescriptor("p"); }
  };

  /// #282, fixes #257: define*Param() throws OFX::Exception::TypeRequest when a param of the same
  /// name but another type was already defined (it returned the other type's descriptor)
  void testDefineParamTypeMismatchThrows()
  {
    RegressionSection section;
    TestParamSet set;
    bool thrown = false;
    try {
      set.defineIntParam("p");
    } catch (const OFX::Exception::TypeRequest&) {
      thrown = true;
    }
    CHECK(thrown);
  }

  // the property suite functions the clip property validation of debug builds calls
  OfxStatus propGetInt(OfxPropertySetHandle, const char*, int, int* v) { *v = 7; return kOfxStatOK; }
  OfxStatus propGetString(OfxPropertySetHandle, const char*, int, const char** v) { *v = "set"; return kOfxStatOK; }

  // ClipPreferencesSetter::setPixelAspectRatio(): outArgs holds the host's PAR (1); the host
  // answers a write with gParSetStatus
  OfxStatus gParSetStatus = kOfxStatOK;
  int gParSets = 0;
  OfxStatus parGetDouble(OfxPropertySetHandle, const char*, int, double* v) { *v = 1.; return kOfxStatOK; }
  OfxStatus parSetDouble(OfxPropertySetHandle, const char*, int, double) { ++gParSets; return gParSetStatus; }
  OfxStatus parGetDimension(OfxPropertySetHandle, const char*, int*) { return kOfxStatErrUnknown; }

  // the constructor is protected
  struct TestClip : public OFX::Clip {
    explicit TestClip(OfxPropertySetHandle h) : OFX::Clip(NULL, kOfxImageEffectOutputClipName, NULL, h) {}
  };

  /// #355 (5e0963ce): ClipPreferencesSetter::setPixelAspectRatio(): the host's PAR isn't written
  /// again (openfx-io GenericReader in a host without multiple clip PARs), and a refused or
  /// unknown PAR is a warning, not an exception; other failures throw. Also (7ddbf4f8 wrote it):
  /// a host without multiple clip PARs gets no write of another PAR, "the plugin may not remap
  /// them" (ofxClipPreferences.rst, Specifying Pixel Aspect Ratios)
  void testSetPixelAspectRatio()
  {
    RegressionSection section;
    OfxPropertySuiteV1 suite = OfxPropertySuiteV1();
    suite.propGetDouble = parGetDouble;
    suite.propSetDouble = parSetDouble;
    suite.propGetInt = propGetInt; // (for the clip property validation of debug builds)
    suite.propGetString = propGetString;
    suite.propGetDimension = parGetDimension;
    OfxPropertySuiteV1* saved = OFX::Private::gPropSuite;
    OFX::Private::gPropSuite = &suite;
    int dummy = 0;
    OfxPropertySetHandle h = reinterpret_cast<OfxPropertySetHandle>(&dummy);
    TestClip clip(h);
    std::map<std::string, std::string> none, pars;
    pars[kOfxImageEffectOutputClipName] = "OfxImageClipPropPAR_Output";
    OFX::ClipPreferencesSetter setter(OFX::PropertySet(h), none, none, pars);

    const bool savedMultiplePARs = OFX::gHostDescription.supportsMultipleClipPARs;
    // the host's PAR (openfx-io GenericReader's 1 in a host without multiple clip PARs): no write
    OFX::gHostDescription.supportsMultipleClipPARs = false;
    gParSets = 0;
    setter.setPixelAspectRatio(clip, 1.);
    CHECK(gParSets == 0 && setter.didSomething());

    // another PAR, in a host without multiple clip PARs: no write, whatever the host would
    // answer, and no exception
    for (OfxStatus st : {kOfxStatOK, kOfxStatErrValue, kOfxStatErrBadHandle}) {
      gParSetStatus = st;
      gParSets = 0;
      bool caught = false;
      try {
        setter.setPixelAspectRatio(clip, 2.);
      } catch (...) {
        caught = true;
      }
      CHECK(gParSets == 0 && !caught);
    }

    // in a host with multiple clip PARs: the host's PAR isn't written either
    OFX::gHostDescription.supportsMultipleClipPARs = true;
    gParSetStatus = kOfxStatOK;
    gParSets = 0;
    setter.setPixelAspectRatio(clip, 1.);
    CHECK(gParSets == 0);

    // another PAR: written; refused (read-only) or unknown to the host, a warning, not an exception
    for (OfxStatus st : {kOfxStatOK, kOfxStatErrValue, kOfxStatErrUnknown, kOfxStatErrUnsupported}) {
      gParSetStatus = st;
      gParSets = 0;
      bool caught = false;
      try {
        setter.setPixelAspectRatio(clip, 2.);
      } catch (...) {
        caught = true;
      }
      CHECK(gParSets == 1 && !caught);
    }

    // other failures throw
    gParSetStatus = kOfxStatErrBadHandle;
    bool caught = false;
    try {
      setter.setPixelAspectRatio(clip, 2.);
    } catch (const OFX::Exception::Suite&) {
      caught = true;
    }
    CHECK(caught);

    gParSetStatus = kOfxStatOK;
    OFX::gHostDescription.supportsMultipleClipPARs = savedMultiplePARs;
    OFX::Private::gPropSuite = saved;
  }

  // a host whose string params return NULL with kOfxStatOK; every property read fails (the
  // property validation of debug builds catches the failures)
  int gNullParam = 0;
  OfxStatus nullGetPropertySet(OfxParamHandle, OfxPropertySetHandle* h)
  {
    *h = reinterpret_cast<OfxPropertySetHandle>(&gNullParam);
    return kOfxStatOK;
  }
  OfxStatus nullGetValue(OfxParamHandle, ...)
  {
    return kOfxStatOK; // writes nothing: Support must not read an uninitialised pointer
  }
  OfxStatus nullGetValueAtTime(OfxParamHandle, OfxTime, ...)
  {
    return kOfxStatOK;
  }
#ifdef OFX_EXTENSIONS_VEGAS
  OfxStatus nullGetKeyInterpolation(OfxParamHandle, OfxTime, char** v)
  {
    *v = NULL;
    return kOfxStatOK;
  }
#endif
  OfxStatus unknownGetInt(OfxPropertySetHandle, const char*, int, int*) { return kOfxStatErrUnknown; }
  OfxStatus unknownGetDouble(OfxPropertySetHandle, const char*, int, double*) { return kOfxStatErrUnknown; }
  OfxStatus unknownGetString(OfxPropertySetHandle, const char*, int, const char**) { return kOfxStatErrUnknown; }
  OfxStatus unknownGetPointer(OfxPropertySetHandle, const char*, int, void**) { return kOfxStatErrUnknown; }
  OfxStatus unknownGetDimension(OfxPropertySetHandle, const char*, int*) { return kOfxStatErrUnknown; }

  // the constructors are protected
  struct TestStringParam : public OFX::StringParam {
    TestStringParam() : OFX::StringParam(NULL, "s", reinterpret_cast<OfxParamHandle>(&gNullParam)) {}
  };
  struct TestCustomParam : public OFX::CustomParam {
    TestCustomParam() : OFX::CustomParam(NULL, "c", reinterpret_cast<OfxParamHandle>(&gNullParam)) {}
  };

  /// #423: StringParam and CustomParam getValue()/getValueAtTime() read a NULL string (or a host
  /// that writes nothing) as "", as propGetString() does (std::string(NULL) is undefined behaviour).
  /// Without the fix, the library reads an uninitialised pointer: the test may crash rather than fail.
  void testNullStringParamValue()
  {
    RegressionSection section;
    OfxPropertySuiteV1 propSuite = OfxPropertySuiteV1();
    propSuite.propGetInt = unknownGetInt;
    propSuite.propGetDouble = unknownGetDouble;
    propSuite.propGetString = unknownGetString;
    propSuite.propGetPointer = unknownGetPointer;
    propSuite.propGetDimension = unknownGetDimension;
    OfxParameterSuiteV1 paramSuite = OfxParameterSuiteV1();
    paramSuite.paramGetPropertySet = nullGetPropertySet;
    paramSuite.paramGetValue = nullGetValue;
    paramSuite.paramGetValueAtTime = nullGetValueAtTime;
    OfxPropertySuiteV1* savedProp = OFX::Private::gPropSuite;
    OfxParameterSuiteV1* savedParam = OFX::Private::gParamSuite;
    OFX::Private::gPropSuite = &propSuite;
    OFX::Private::gParamSuite = &paramSuite;
    {
      TestStringParam s;
      TestCustomParam c;
      std::string v = "x";
      s.getValue(v);
      CHECK(v.empty());
      v = "x";
      s.getValueAtTime(0., v);
      CHECK(v.empty());
      v = "x";
      c.getValue(v);
      CHECK(v.empty());
      v = "x";
      c.getValueAtTime(0., v);
      CHECK(v.empty());
#ifdef OFX_EXTENSIONS_VEGAS
      // the Vegas key interpolation: NULL is eVegasInterpolationUnknown
      OfxVegasKeyframeSuiteV1 vegasSuite = OfxVegasKeyframeSuiteV1();
      vegasSuite.paramGetKeyInterpolation = nullGetKeyInterpolation;
      OfxVegasKeyframeSuiteV1* savedVegas = OFX::Private::gVegasKeyframeSuite;
      OFX::Private::gVegasKeyframeSuite = &vegasSuite;
      CHECK(s.getKeyInterpolation(0.) == OFX::eVegasInterpolationUnknown);
      OFX::Private::gVegasKeyframeSuite = savedVegas;
#endif
    }
    OFX::Private::gPropSuite = savedProp;
    OFX::Private::gParamSuite = savedParam;
  }

  // kOfxParamPropInteractSize on the param's property set, (3.5, 4.5) unless gSizeStatus fails
  OfxStatus gSizeStatus = kOfxStatOK;
  OfxStatus sizeGetDouble(OfxPropertySetHandle h, const char* name, int idx, double* v)
  {
    if (h != reinterpret_cast<OfxPropertySetHandle>(&gNullParam) || std::string(name) != kOfxParamPropInteractSize) {
      return kOfxStatErrUnknown;
    }
    if (gSizeStatus == kOfxStatOK) {
      *v = idx == 0 ? 3.5 : 4.5;
    }
    return gSizeStatus;
  }

  /// #425: Param::getInteractSize() reads kOfxParamPropInteractSize, "double x 2" on the "plugin
  /// parameter instance", from the param's property set (ParamInteract::getInteractSize() read it as
  /// int from the interact's, which doesn't have it, and threw); (0,0) if the host doesn't have it
  void testParamInteractSize()
  {
    RegressionSection section;
    OfxPropertySuiteV1 propSuite = OfxPropertySuiteV1();
    propSuite.propGetInt = unknownGetInt;
    propSuite.propGetDouble = sizeGetDouble;
    propSuite.propGetString = unknownGetString;
    propSuite.propGetPointer = unknownGetPointer;
    propSuite.propGetDimension = unknownGetDimension;
    OfxParameterSuiteV1 paramSuite = OfxParameterSuiteV1();
    paramSuite.paramGetPropertySet = nullGetPropertySet;
    OfxPropertySuiteV1* savedProp = OFX::Private::gPropSuite;
    OfxParameterSuiteV1* savedParam = OFX::Private::gParamSuite;
    OFX::Private::gPropSuite = &propSuite;
    OFX::Private::gParamSuite = &paramSuite;
    {
      TestCustomParam c;
      gSizeStatus = kOfxStatOK;
      OfxPointD size = c.getInteractSize();
      CHECK(size.x == 3.5 && size.y == 4.5);
      for (OfxStatus st : {kOfxStatErrUnknown, kOfxStatErrUnsupported}) {
        gSizeStatus = st;
        bool caught = false;
        try {
          size = c.getInteractSize();
        } catch (...) {
          caught = true;
        }
        CHECK(!caught && size.x == 0. && size.y == 0.);
      }
    }
    gSizeStatus = kOfxStatOK;
    OFX::Private::gPropSuite = savedProp;
    OFX::Private::gParamSuite = savedParam;
  }

  // the interact size writes to gSizeProps (a param descriptor's property set): each property's
  // type ("double" or "int") and values; a write to another property set fails, and every write
  // returns gSizeWriteStatus (a host without the properties) unless it is kOfxStatOK
  int gSizeProps = 0;
  OfxStatus gSizeWriteStatus = kOfxStatOK;
  std::map<std::string, std::pair<std::string, std::vector<double> > > gSizeWrites;
  OfxStatus sizeWrite(OfxPropertySetHandle h, const char* name, const char* type, int count, const double* v)
  {
    if (h != reinterpret_cast<OfxPropertySetHandle>(&gSizeProps)) {
      return kOfxStatErrBadHandle;
    }
    if (gSizeWriteStatus != kOfxStatOK) {
      return gSizeWriteStatus;
    }
    gSizeWrites[name] = std::make_pair(std::string(type), std::vector<double>(v, v + count));
    return kOfxStatOK;
  }
  OfxStatus sizeSetDouble(OfxPropertySetHandle h, const char* name, int idx, double v)
  {
    return idx == 0 ? sizeWrite(h, name, "double", 1, &v) : kOfxStatErrBadIndex;
  }
  OfxStatus sizeSetDoubleN(OfxPropertySetHandle h, const char* name, int count, const double* v)
  {
    return sizeWrite(h, name, "double", count, v);
  }
  OfxStatus sizeSetInt(OfxPropertySetHandle h, const char* name, int idx, int v)
  {
    const double d = v;
    return idx == 0 ? sizeWrite(h, name, "int", 1, &d) : kOfxStatErrBadIndex;
  }
  OfxStatus sizeSetIntN(OfxPropertySetHandle h, const char* name, int count, const int* v)
  {
    const std::vector<double> d(v, v + count);
    return sizeWrite(h, name, "int", count, d.data());
  }

  // the constructor is protected; eDummyParam has no property validation
  struct TestSizeParamDescriptor : public OFX::ParamDescriptor {
    TestSizeParamDescriptor() : OFX::ParamDescriptor("p", OFX::eDummyParam, reinterpret_cast<OfxPropertySetHandle>(&gSizeProps)) {}
  };

  /// #436: kOfxParamPropInteractSizeAspect ("double x 1"), kOfxParamPropInteractMinimumSize
  /// ("double x 2") and kOfxParamPropInteractPreferedSize ("int x 2") are written to the param
  /// descriptor, their "plugin parameter descriptor (read/write)" (OFX 1.5.1 ofxParam.h), by
  /// ParamDescriptor's setters (ParamInteractDescriptor's wrote them to the interact descriptor,
  /// where the spec doesn't put them: a host that follows the spec never saw them; Natron reads
  /// them from there, NatronGitHub/Natron#2187). A host without the properties: no exception.
  void testParamDescriptorInteractSize()
  {
    RegressionSection section;
    OfxPropertySuiteV1 propSuite = OfxPropertySuiteV1();
    propSuite.propSetDouble = sizeSetDouble;
    propSuite.propSetDoubleN = sizeSetDoubleN;
    propSuite.propSetInt = sizeSetInt;
    propSuite.propSetIntN = sizeSetIntN;
    OfxPropertySuiteV1* savedProp = OFX::Private::gPropSuite;
    OFX::Private::gPropSuite = &propSuite;
    gSizeWrites.clear();
    {
      TestSizeParamDescriptor d;
      d.setInteractSizeAspect(1.5);
      d.setInteractMinimumSize(20.5, 30.5);
      d.setInteractPreferredSize(100, 50);
    }
    typedef std::pair<std::string, std::vector<double> > Write;
    CHECK(gSizeWrites.size() == 3);
    CHECK(gSizeWrites[kOfxParamPropInteractSizeAspect] == Write("double", {1.5}));
    CHECK(gSizeWrites[kOfxParamPropInteractMinimumSize] == Write("double", {20.5, 30.5}));
    CHECK(gSizeWrites[kOfxParamPropInteractPreferedSize] == Write("int", {100., 50.}));
    for (OfxStatus st : {kOfxStatErrUnknown, kOfxStatErrUnsupported}) {
      gSizeWriteStatus = st;
      gSizeWrites.clear();
      bool caught = false;
      try {
        TestSizeParamDescriptor d;
        d.setInteractSizeAspect(1.5);
        d.setInteractMinimumSize(20.5, 30.5);
        d.setInteractPreferredSize(100, 50);
      } catch (...) {
        caught = true;
      }
      CHECK(!caught && gSizeWrites.empty());
    }
    gSizeWriteStatus = kOfxStatOK;
    OFX::Private::gPropSuite = savedProp;
  }

  // a write at an index, for the deprecated setters, which write one value at a time
  OfxStatus sizeWriteAt(OfxPropertySetHandle h, const char* name, const char* type, int idx, double v)
  {
    if (h != reinterpret_cast<OfxPropertySetHandle>(&gSizeProps)) {
      return kOfxStatErrBadHandle;
    }
    if (gSizeWriteStatus != kOfxStatOK) {
      return gSizeWriteStatus;
    }
    std::pair<std::string, std::vector<double> > &w = gSizeWrites[name];
    w.first = type;
    if ((int)w.second.size() <= idx) {
      w.second.resize(idx + 1);
    }
    w.second[idx] = v;
    return kOfxStatOK;
  }
  OfxStatus sizeSetDoubleAt(OfxPropertySetHandle h, const char* name, int idx, double v)
  {
    return sizeWriteAt(h, name, "double", idx, v);
  }
  OfxStatus sizeSetIntAt(OfxPropertySetHandle h, const char* name, int idx, int v)
  {
    return sizeWriteAt(h, name, "int", idx, v);
  }

  // ParamInteractDescriptor is abstract
  struct TestParamInteractDescriptor : public OFX::ParamInteractDescriptor {
    OFX::Interact* createInstance(OfxInteractHandle, OFX::ImageEffect*) override { return nullptr; }
    OfxPluginEntryPoint* getMainEntry() override { return nullptr; }
  };

  /// OFX 1.5.1's size setters of ParamInteractDescriptor stay, deprecated, as in upstream
  /// AcademySoftwareFoundation/openfx#303 (e58b0a18): they write the hints to the interact's
  /// properties (where a host doesn't look for them: ParamDescriptor's setters are the ones to
  /// use), the minimum size as doubles, and a host that rejects a hint is no error.
  void testParamInteractDescriptorDeprecatedSize()
  {
    RegressionSection section;
    OfxPropertySuiteV1 propSuite = OfxPropertySuiteV1();
    propSuite.propSetDouble = sizeSetDoubleAt;
    propSuite.propSetInt = sizeSetIntAt;
    OfxPropertySuiteV1* savedProp = OFX::Private::gPropSuite;
    OFX::Private::gPropSuite = &propSuite;
    OFX::PropertySet props(reinterpret_cast<OfxPropertySetHandle>(&gSizeProps));
    // (calls of the deprecated setters, on purpose)
#if defined(_MSC_VER)
#pragma warning(push)
#pragma warning(disable : 4996)
#else
#pragma GCC diagnostic push
#pragma GCC diagnostic ignored "-Wdeprecated-declarations"
#endif
    const auto setAll = [&props]() {
      TestParamInteractDescriptor d;
      d.setPropertySet(&props);
      d.setInteractSizeAspect(1.5);
      d.setInteractMinimumSize(20, 30);
      d.setInteractPreferredSize(100, 50);
    };
#if defined(_MSC_VER)
#pragma warning(pop)
#else
#pragma GCC diagnostic pop
#endif
    gSizeWrites.clear();
    setAll();
    typedef std::pair<std::string, std::vector<double> > Write;
    CHECK(gSizeWrites.size() == 3);
    CHECK(gSizeWrites[kOfxParamPropInteractSizeAspect] == Write("double", {1.5}));
    CHECK(gSizeWrites[kOfxParamPropInteractMinimumSize] == Write("double", {20., 30.}));
    CHECK(gSizeWrites[kOfxParamPropInteractPreferedSize] == Write("int", {100., 50.}));
    for (OfxStatus st : {kOfxStatErrUnknown, kOfxStatErrUnsupported}) {
      gSizeWriteStatus = st;
      gSizeWrites.clear();
      bool caught = false;
      try {
        setAll();
      } catch (...) {
        caught = true;
      }
      CHECK(!caught && gSizeWrites.empty());
    }
    gSizeWriteStatus = kOfxStatOK;
    OFX::Private::gPropSuite = savedProp;
  }

#ifdef __APPLE__
  // dyld never unloads an image that has thread-local variables (MachOAnalyzer::neverUnload()):
  // the Support library must have none, so that plug-ins built with it can be unloaded
  /// #385 (#386): this binary, which links the Support library (with OFX_USE_MULTITHREAD_MUTEX,
  /// a configuration no plug-in has), has no thread-local variables (MH_HAS_TLV_DESCRIPTORS).
  /// PluginUnloadTest checks the same on every example plug-in.
  void testNoThreadLocalVariables()
  {
    RegressionSection section;
    for (uint32_t i = 0; i < _dyld_image_count(); ++i) {
      const struct mach_header* h = _dyld_get_image_header(i);
      if (h && h->filetype == MH_EXECUTE) {
        report(!(h->flags & MH_HAS_TLV_DESCRIPTORS), __FILE__, __LINE__,
               std::string(_dyld_get_image_name(i)) + " has no thread-local variables (MH_HAS_TLV_DESCRIPTORS)");
        return;
      }
    }
    report(false, __FILE__, __LINE__, "an executable image found");
  }
#endif


  // a paramDefine that counts its calls and doesn't know the type, as a host without Bytes params
  int gParamDefines = 0;
  OfxStatus countingParamDefine(OfxParamSetHandle, const char*, const char*, OfxPropertySetHandle* props)
  {
    ++gParamDefines;
    *props = NULL;
    return kOfxStatErrUnknown;
  }

  // the constructor is protected
  struct TestBytesParamSetDescriptor : public OFX::ParamSetDescriptor {};

  /// #479: defineBytesParam() on Natron before 2.6
  /// returns NULL without calling paramDefine. Natron 2.5 crashes in paramDefine on a type it
  /// doesn't know (its OfxImageEffectDescriptor::paramDefine uses the NULL descriptor of its
  /// HostSupport), and kOfxParamTypeBytes is one; defineBytesParam() called it
  void testDefineBytesParamOnNatron25()
  {
    RegressionSection section;
    OfxParameterSuiteV1 suite = OfxParameterSuiteV1();
    suite.paramDefine = countingParamDefine;
    OfxParameterSuiteV1* saved = OFX::Private::gParamSuite;
    OFX::Private::gParamSuite = &suite;
    const bool savedInit = OFX::gHostDescriptionHasInit;
    const OFX::ImageEffectHostDescription savedHost = OFX::gHostDescription;
    OFX::gHostDescriptionHasInit = true;
    OFX::gHostDescription.hostName = "fr.inria.Natron";
    OFX::gHostDescription.versionMajor = 2;
    OFX::gHostDescription.versionMinor = 5;
    {
      TestBytesParamSetDescriptor desc;
      gParamDefines = 0;
      bool caught = false;
      OFX::BytesParamDescriptor* bytes = NULL;
      try {
        bytes = desc.defineBytesParam("bytes");
      } catch (...) {
        caught = true;
      }
      CHECK(!caught && bytes == NULL);
      CHECK(gParamDefines == 0);
    }
    OFX::gHostDescription = savedHost;
    OFX::gHostDescriptionHasInit = savedInit;
    OFX::Private::gParamSuite = saved;
  }

#ifdef OFX_EXTENSIONS_NATRON
  // a host whose effect descriptor properties are maps, by name and index
  std::map<std::pair<std::string, int>, int> gShortcutInts;
  std::map<std::pair<std::string, int>, std::string> gShortcutStrings;
  int dimensionOf(const std::string& name)
  {
    int n = 0;
    for (const auto& e : gShortcutInts) {
      n += e.first.first == name;
    }
    for (const auto& e : gShortcutStrings) {
      n += e.first.first == name;
    }
    return n;
  }
  OfxStatus shortcutSetInt(OfxPropertySetHandle, const char* name, int i, int v)
  {
    gShortcutInts[std::make_pair(std::string(name), i)] = v;
    return kOfxStatOK;
  }
  OfxStatus shortcutSetString(OfxPropertySetHandle, const char* name, int i, const char* v)
  {
    gShortcutStrings[std::make_pair(std::string(name), i)] = v;
    return kOfxStatOK;
  }
  OfxStatus shortcutGetDimension(OfxPropertySetHandle, const char* name, int* n)
  {
    *n = dimensionOf(name);
    return kOfxStatOK;
  }
  int gShortcutEffect = 0;
  OfxStatus shortcutGetPropertySet(OfxImageEffectHandle, OfxPropertySetHandle* h)
  {
    *h = reinterpret_cast<OfxPropertySetHandle>(&gShortcutEffect);
    return kOfxStatOK;
  }
  OfxStatus shortcutGetParamSet(OfxImageEffectHandle, OfxParamSetHandle* h)
  {
    *h = NULL;
    return kOfxStatOK;
  }

  /// #647: ImageEffectDescriptor::setDefaultParamInViewportShortcut() writes the keypad modifier, so that all
  /// six properties of a shortcut have the dimension of kNatronOfxImageEffectPropInViewerContextDefaultShortcuts
  /// (ofxNatron.h; Natron and HostSupport ignore every shortcut otherwise), and writes each modifier
  /// as 0 or 1 (it wrote the enum's bit, 2 for Ctrl)
  void testDefaultParamInViewportShortcut()
  {
    RegressionSection section;
    gShortcutInts.clear();
    gShortcutStrings.clear();
    OfxPropertySuiteV1 propSuite = OfxPropertySuiteV1();
    propSuite.propSetInt = shortcutSetInt;
    propSuite.propSetString = shortcutSetString;
    propSuite.propGetDimension = shortcutGetDimension;
    OfxImageEffectSuiteV1 effectSuite = OfxImageEffectSuiteV1();
    effectSuite.getPropertySet = shortcutGetPropertySet;
    effectSuite.getParamSet = shortcutGetParamSet;
    OfxPropertySuiteV1* savedProp = OFX::Private::gPropSuite;
    OfxImageEffectSuiteV1* savedEffect = OFX::Private::gEffectSuite;
    OFX::Private::gPropSuite = &propSuite;
    OFX::Private::gEffectSuite = &effectSuite;
    {
      int dummy = 0;
      OFX::ImageEffectDescriptor desc(reinterpret_cast<OfxImageEffectHandle>(&dummy));
      desc.setDefaultParamInViewportShortcut("a", kOfxKey_A, static_cast<OFX::ShortcutModifierEnum>(OFX::eShortcutModifierCtrl | OFX::eShortcutModifierKeypad));
      desc.setDefaultParamInViewportShortcut("b", kOfxKey_B, static_cast<OFX::ShortcutModifierEnum>(OFX::eShortcutModifierShift | OFX::eShortcutModifierAlt | OFX::eShortcutModifierMeta));
      desc.setDefaultParamInViewportShortcut("c", kOfxKey_C, OFX::eShortcutModifierNone);
      const char* const names[] = {
        kNatronOfxImageEffectPropInViewerContextDefaultShortcuts,
        kNatronOfxImageEffectPropInViewerContextShortcutSymbol,
        kNatronOfxImageEffectPropInViewerContextShortcutHasControlModifier,
        kNatronOfxImageEffectPropInViewerContextShortcutHasShiftModifier,
        kNatronOfxImageEffectPropInViewerContextShortcutHasAltModifier,
        kNatronOfxImageEffectPropInViewerContextShortcutHasMetaModifier,
        kNatronOfxImageEffectPropInViewerContextShortcutHasKeypadModifier,
      };
      for (const char* name : names) {
        CHECK(dimensionOf(name) == 3);
      }
      const int expected[3][5] = { { 1, 0, 0, 0, 1 }, { 0, 1, 1, 1, 0 }, { 0, 0, 0, 0, 0 } };
      for (int i = 0; i < 3; ++i) {
        CHECK(gShortcutStrings[std::make_pair(std::string(names[0]), i)] == std::string(1, (char)('a' + i)));
        CHECK(gShortcutInts[std::make_pair(std::string(names[1]), i)] == kOfxKey_A + i);
        for (int m = 0; m < 5; ++m) {
          CHECK(gShortcutInts[std::make_pair(std::string(names[2 + m]), i)] == expected[i][m]);
        }
      }
    }
    OFX::Private::gPropSuite = savedProp;
    OFX::Private::gEffectSuite = savedEffect;
  }
#endif

} // namespace

void SupportLibraryTest::runRegressions()
{
  testNullInteractAction();
  testAutoMutexDestructorDoesNotThrow();
  testEditBlockDestructorDoesNotThrow();
  testDefineParamTypeMismatchThrows();
  testSetPixelAspectRatio();
  testNullStringParamValue();
  testParamInteractSize();
  testParamDescriptorInteractSize();
  testParamInteractDescriptorDeprecatedSize();
  testDefineBytesParamOnNatron25();
#ifdef OFX_EXTENSIONS_NATRON
  testDefaultParamInViewportShortcut();
#endif
#ifdef __APPLE__
  testNoThreadLocalVariables();
#endif
}
