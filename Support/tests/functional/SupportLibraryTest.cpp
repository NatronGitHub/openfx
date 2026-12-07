// Copyright OpenFX and contributors to the OpenFX project.
// SPDX-License-Identifier: BSD-3-Clause

/*
  Self-test of Support library code that needs no host (target support-library-test, built with
  -DBUILD_EXAMPLE_PLUGINS=ON). This file has the functional tests (each one's comment gives its
  PR); the regression tests, each for a fixed bug, are in ../regression/SupportLibraryRegressions.cpp,
  linked into the same program and run after these:

  - OFX::ParamSet::EditBlock's options (eBeginOnChange, eHostErrorsIgnore) begin and end the edit
    block when they should;
  - lazy registration (a static OFX::PluginFactories(f) object): the function set from a static
    initializer is called once, at the first OfxGetNumberOfPlugins(), and its factories are the
    plug-ins of the binary;
  - the accessors of a property the host may not have (OFX::Private::propGetIntOr() and the
    others, ofxsProperty.cpp): a property the host doesn't have gives the default, or writes
    nothing; other failures throw; propSetStringIfSupported() returns whether the host took it;
  - OFX::Param::getUseHostNativeOverlayHandle(): kOfxParamPropUseHostOverlayHandle's value on the
    instance, or false, without an exception, if the host doesn't have it;
  - OFX::MultiThread::Processor::multiThread() and getNumCPUs() with a thread suite that lacks
    multiThread or multiThreadNumCPUs: single-threaded, no crash;
  - OFX::MultiThread::Mutex (built with OFX_USE_MULTITHREAD_MUTEX) without the host's mutex
    functions: a lock count, nested in the holding thread, positive or negative initially, with
    two threads that lock and unlock in turn, and destroyed while locked;
  - the double param descriptors' default coordinate system: no write while Plain or non-spatial;
    setDoubleType() to a spatial type writes the plug-in's setDefaultCoordinateSystem() choice,
    made before or after, or canonical, over a host's reset (Nuke: normalised);
  - ImageEffectDescriptor::setSequentialRender(): the three values of
    kOfxImageEffectInstancePropSequentialRender, read back by getSequentialRender(), and the bool
    overload, another value as eSequentialRenderYes; a host without the property gives
    eSequentialRenderNo (#437); at compile time, setSequentialRender(int) doesn't compile on
    ImageEffectDescriptor and ImageEffect (it used to write 1 for 2), while bool and the enum do
    (week review 2026-12-06, openfx#395);
  - OFX::EndSequenceRenderArguments' frameRange and frameStep, from the inArgs of
    kOfxImageEffectActionEndSequenceRender through a plug-in's entry point, or 0 if the host
    omits them (#443);
  - OFX::MultiThread::ThreadScope: nullptr outside any scope, nesting, restored when an exception
    leaves a scope, two independent kinds, and per-thread values on several threads at once;
  - with OFXS_SUPPORT_HAS_VIEW_PARAMS (defined exactly with OFX_EXTENSIONS_NUKE: checked at compile
    time, #504), the view params (kFnOfxParamTypeViewChooser and
    kFnOfxParamTypeViewPair): define*Param() returns NULL when the host doesn't know the type
    (kOfxStatErrUnknown or kOfxStatErrUnsupported) and throws for other failures; their
    descriptors and instances are Int and Int2D ones of their own types; a plug-in tells them from
    the Int and Int2D params of its fallback with getParamType(); the hosts on which such a
    define doesn't call paramDefine, as it would crash them (Natron before 2.6:
    paramDefineOfUnknownTypeMayCrash());
  - with OFX_EXTENSIONS_NATRON, OFX::Clip::setLabels() writes the label first, so that a host
    whose label write resets the short and long labels (ofxCore.h, kOfxPropLabel) keeps them;
  - with OFX_EXTENSIONS_NATRON, OFX::Private::decodeNativeOverlayHandle(), which decodes the host's
    kNatronOfxPropNativeOverlays strings (ofxNatron.h) into ImageEffectHostDescription::nativeInteracts;
  - with OFX_EXTENSIONS_NATRON, the edge handling of folded transforms
    (kNatronOfxImageEffectPropTransformEdges): the TransformArguments::transformEdges that
    getTransform() sets goes into the out args of kFnOfxImageEffectActionGetTransform only on a
    host with kNatronOfxImageEffectHostPropSupportsTransformEdges, and
    OFX::ImageBase::getTransformEdges() reads the image's value, none if absent, not valid or without
    a kFnOfxPropMatrix2D; a TransformArguments starts with transformEdges none (#495).

  The regression tests: a null action passed to the interact entry point; AutoMutexT's and
  EditBlock's destructors don't throw; define*Param() of an existing name with another type
  throws; setPixelAspectRatio() doesn't write the host's PAR again; ParamDescriptor's interact
  size setters write the param descriptor (#436); defineBytesParam() doesn't call paramDefine on
  Natron 2.5, which would crash (#479); on macOS, this binary has no
  thread-local variables (#385).

  The null action through an image effect's entry point (OfxPlugin::mainEntry) is tested on a
  plug-in bundle, in Support/Plugins/tests/regression/test_entry_point.py.

  Prints one line per failed check, the number of checks of each kind, and exits with 0 if all
  passed.
*/

#include <algorithm>
#include <atomic>
#include <chrono>
#include <cstdarg>
#include <cstdio>
#include <cstring>
#include <map>
#include <new>
#include <thread>
#include <stdexcept>
#include <string>
#include <type_traits> // canSetSequentialRender
#include <utility> // std::declval
#include <vector>

#include "../SupportLibraryTest.h"
#include "ofxsInteract.h"
#include "ofxsMultiThread.h"
#ifdef OFX_EXTENSIONS_NUKE
#include "nuke/fnOfxExtensions.h"
#endif

namespace OFX {
  extern bool gHostDescriptionHasInit; // ofxsImageEffect.cpp
  extern ImageEffectHostDescription gHostDescription;
}

using namespace SupportLibraryTest;

namespace {

  // #304 (45578b69): EditBlock's options (the no-throw destructor is a regression test)
  void testEditBlock()
  {
    OfxParameterSuiteV1 suite = OfxParameterSuiteV1();
    suite.paramEditBegin = editBegin;
    suite.paramEditEnd = editEnd;
    OfxParameterSuiteV1* saved = OFX::Private::gParamSuite;
    OFX::Private::gParamSuite = &suite;
    TestEditParamSet set;
    bool caught = false;

    // by default, a failed begin throws from the constructor, and there is no end
    resetEditSuite(kOfxStatFailed, kOfxStatOK);
    try {
      EditBlock eb(set, "test");
    } catch (const OFX::Exception::Suite&) {
      caught = true;
    }
    CHECK(caught);
    CHECK(gEditBegins == 1 && gEditEnds == 0);

    // cond false: no edit block, even after open()
    resetEditSuite(kOfxStatOK, kOfxStatOK);
    {
      EditBlock eb(set, "test", false);
      eb.open();
    }
    CHECK(gEditBegins == 0 && gEditEnds == 0);

    // eHostErrorsIgnore: a failed begin is ignored, and there is no end
    resetEditSuite(kOfxStatFailed, kOfxStatOK);
    caught = false;
    try {
      EditBlock eb(set, "test", true, EditBlock::eBeginNow, EditBlock::eHostErrorsIgnore);
    } catch (...) {
      caught = true;
    }
    CHECK(!caught);
    CHECK(gEditBegins == 1 && gEditEnds == 0);

    // eBeginOnChange: no change, no edit block
    resetEditSuite(kOfxStatOK, kOfxStatOK);
    {
      EditBlock eb(set, "test", true, EditBlock::eBeginOnChange);
    }
    CHECK(gEditBegins == 0 && gEditEnds == 0);

    // eBeginOnChange: begun by the first open() only, ended once
    resetEditSuite(kOfxStatOK, kOfxStatOK);
    {
      EditBlock eb(set, "test", true, EditBlock::eBeginOnChange);
      CHECK(gEditBegins == 0);
      eb.open();
      eb.open();
      CHECK(gEditBegins == 1);
    }
    CHECK(gEditBegins == 1 && gEditEnds == 1);

    // eBeginOnChange: a failed begin throws from open() (not retried), and there is no end
    resetEditSuite(kOfxStatFailed, kOfxStatOK);
    caught = false;
    {
      EditBlock eb(set, "test", true, EditBlock::eBeginOnChange);
      try {
        eb.open();
      } catch (const OFX::Exception::Suite&) {
        caught = true;
      }
      eb.open();
    }
    CHECK(caught);
    CHECK(gEditBegins == 1 && gEditEnds == 0);

    // the 3-argument form with an option (cond true, not the enum converted to bool)
    resetEditSuite(kOfxStatOK, kOfxStatOK);
    {
      EditBlock eb(set, "test", EditBlock::eBeginOnChange);
      CHECK(gEditBegins == 0);
      eb.open();
      CHECK(gEditBegins == 1);
    }
    CHECK(gEditBegins == 1 && gEditEnds == 1);
    resetEditSuite(kOfxStatOK, kOfxStatOK);
    {
      EditBlock eb(set, "test", EditBlock::eBeginNow);
      CHECK(gEditBegins == 1);
    }
    CHECK(gEditBegins == 1 && gEditEnds == 1);

    // both options: a failed begin is ignored, not retried, and there is no end
    resetEditSuite(kOfxStatFailed, kOfxStatOK);
    caught = false;
    try {
      EditBlock eb(set, "test", EditBlock::eBeginOnChange, EditBlock::eHostErrorsIgnore);
      eb.open();
      eb.open();
    } catch (...) {
      caught = true;
    }
    CHECK(!caught);
    CHECK(gEditBegins == 1 && gEditEnds == 0);

    OFX::Private::gParamSuite = saved;
  }

  // lazy registration (#306): one plug-in, registered at the first OfxGetNumberOfPlugins()
  mDeclarePluginFactory(LazyTestFactory, {}, {});
  void LazyTestFactory::describe(OFX::ImageEffectDescriptor&) {}
  void LazyTestFactory::describeInContext(OFX::ImageEffectDescriptor&, OFX::ContextEnum) {}
  OFX::ImageEffect* LazyTestFactory::createInstance(OfxImageEffectHandle, OFX::ContextEnum) { return NULL; }

  int gLazyRegistrations = 0;
  void registerLazyTestPlugins(OFX::PluginFactoryArray& factories)
  {
    ++gLazyRegistrations;
    static LazyTestFactory factory("net.sf.openfx.lazyRegistrationTest", 1, 0);
    factories.push_back(&factory);
  }
  OFX::PluginFactories gLazyRegistration(&registerLazyTestPlugins);

  /// #306.
  void testLazyRegistration()
  {
    CHECK(OFX::PluginFactories::lazyRegistration() == &registerLazyTestPlugins);
    CHECK(gLazyRegistrations == 0); // not at static initialization
    CHECK(OfxGetNumberOfPlugins() == 1);
    CHECK(gLazyRegistrations == 1);
    OfxPlugin* plugin = OfxGetPlugin(0);
    CHECK(plugin != NULL && std::string(plugin->pluginIdentifier) == "net.sf.openfx.lazyRegistrationTest");
    // called once
    CHECK(OfxGetNumberOfPlugins() == 1);
    CHECK(OfxGetPlugin(0) == plugin);
    CHECK(gLazyRegistrations == 1);
  }

  // the accessors of a property an OFX 1.1 host may not have (#351): a property suite whose
  // functions return gPropStatus (and 7, 0.5, "set" on success)
  OfxStatus gPropStatus = kOfxStatOK;
  int gPropSets = 0;
  OfxStatus propSetInt(OfxPropertySetHandle, const char*, int, int) { ++gPropSets; return gPropStatus; }
  OfxStatus propSetDouble(OfxPropertySetHandle, const char*, int, double) { ++gPropSets; return gPropStatus; }
  OfxStatus propSetString(OfxPropertySetHandle, const char*, int, const char*) { ++gPropSets; return gPropStatus; }
  OfxStatus propSetPointer(OfxPropertySetHandle, const char*, int, void*) { ++gPropSets; return gPropStatus; }
  OfxStatus propGetInt(OfxPropertySetHandle, const char*, int, int* v) { *v = 7; return gPropStatus; }
  OfxStatus propGetDouble(OfxPropertySetHandle, const char*, int, double* v) { *v = 0.5; return gPropStatus; }
  OfxStatus propGetString(OfxPropertySetHandle, const char*, int, const char** v) { *v = "set"; return gPropStatus; }

  /// #351 (OFX 1.1 hosts).
  void testPropertyDefaults()
  {
    OfxPropertySuiteV1 suite = OfxPropertySuiteV1();
    suite.propSetInt = propSetInt;
    suite.propSetDouble = propSetDouble;
    suite.propSetString = propSetString;
    suite.propSetPointer = propSetPointer;
    suite.propGetInt = propGetInt;
    suite.propGetDouble = propGetDouble;
    suite.propGetString = propGetString;
    OfxPropertySuiteV1* saved = OFX::Private::gPropSuite;
    OFX::Private::gPropSuite = &suite;
    int dummy = 0;
    OFX::PropertySet props(reinterpret_cast<OfxPropertySetHandle>(&dummy));
    using namespace OFX::Private;

    // the host has it: its value, and the write
    gPropStatus = kOfxStatOK;
    CHECK(propGetIntOr(props, "p", 1) == 7);
    CHECK(propGetDoubleOr(props, "p", 1.) == 0.5);
    CHECK(propGetStringOr(props, "p", "default") == "set");
    gPropSets = 0;
    propSetIntOr(props, "p", 3, 1);
    CHECK(gPropSets == 1);

    // the host doesn't have it (kOfxStatErrUnknown, or kOfxStatErrUnsupported from some hosts): the
    // default, and no exception, whatever the value written
    for (OfxStatus st : {kOfxStatErrUnknown, kOfxStatErrUnsupported}) {
      gPropStatus = st;
      CHECK(propGetIntOr(props, "p", 1) == 1);
      CHECK(propGetDoubleOr(props, "p", 2.) == 2.);
      CHECK(propGetStringOr(props, "p", "default") == "default");
      bool caught = false;
      try {
        propSetIntOr(props, "p", 1, 1);
        propSetIntOr(props, "p", 3, 1);
        propSetDoubleOr(props, "p", 3., 1.);
        propSetStringOr(props, "p", "value", "");
        propSetPointerOr(props, "p", &dummy, NULL);
      } catch (...) {
        caught = true;
      }
      CHECK(!caught);
    }

    // other failures throw, as in PropertySet
    gPropStatus = kOfxStatErrValue;
    bool caught = false;
    try {
      propSetIntOr(props, "p", 3, 1);
    } catch (const OFX::Exception::PropertyValueIllegalToHost&) {
      caught = true;
    }
    CHECK(caught);
    gPropStatus = kOfxStatErrBadHandle;
    caught = false;
    try {
      propGetIntOr(props, "p", 1);
    } catch (const OFX::Exception::Suite&) {
      caught = true;
    }
    CHECK(caught);

    // propSetStringIfSupported(): whether the host took the value, whatever the throw flag
    for (bool throwOnUnsupported : {true, false}) {
      OFX::PropertySet::setThrowOnUnsupportedProperties(throwOnUnsupported);
      for (OfxStatus st : {kOfxStatOK, kOfxStatErrUnknown, kOfxStatErrValue, kOfxStatErrBadHandle}) {
        gPropStatus = st;
        CHECK(propSetStringIfSupported(props, "p", "value") == (st == kOfxStatOK));
      }
    }
    OFX::PropertySet::setThrowOnUnsupportedProperties(true);

    gPropStatus = kOfxStatOK;
    OFX::Private::gPropSuite = saved;
  }

  // Param::getUseHostNativeOverlayHandle() (#364) on an instance: the host has
  // kOfxParamPropUseHostOverlayHandle (gOverlayValue), or not (kOfxStatErrUnknown)
  OfxStatus gOverlayStatus = kOfxStatOK;
  int gOverlayValue = 0;
  OfxStatus overlayGetInt(OfxPropertySetHandle, const char* name, int idx, int* v)
  {
    if (std::strcmp(name, kOfxParamPropUseHostOverlayHandle) != 0 || idx != 0) {
      return kOfxStatErrUnknown;
    }
    *v = gOverlayValue;
    return gOverlayStatus;
  }
  int gOverlayPropSet = 0;
  OfxStatus overlayGetPropertySet(OfxParamHandle, OfxPropertySetHandle* h)
  {
    *h = reinterpret_cast<OfxPropertySetHandle>(&gOverlayPropSet);
    return kOfxStatOK;
  }

  // the constructor is protected; eDummyParam has no property validation
  struct TestParam : public OFX::Param {
    TestParam() : OFX::Param(NULL, "p", OFX::eDummyParam, reinterpret_cast<OfxParamHandle>(&gOverlayPropSet)) {}
  };

  /// #364.
  void testUseHostNativeOverlayHandle()
  {
    OfxPropertySuiteV1 propSuite = OfxPropertySuiteV1();
    propSuite.propGetInt = overlayGetInt;
    OfxParameterSuiteV1 paramSuite = OfxParameterSuiteV1();
    paramSuite.paramGetPropertySet = overlayGetPropertySet;
    OfxPropertySuiteV1* savedProp = OFX::Private::gPropSuite;
    OfxParameterSuiteV1* savedParam = OFX::Private::gParamSuite;
    OFX::Private::gPropSuite = &propSuite;
    OFX::Private::gParamSuite = &paramSuite;
    {
      TestParam param;
      // present: its value
      gOverlayStatus = kOfxStatOK;
      gOverlayValue = 0;
      CHECK(!param.getUseHostNativeOverlayHandle());
      gOverlayValue = 1;
      CHECK(param.getUseHostNativeOverlayHandle());
      // absent: false ("Default - 0"), no exception
      for (OfxStatus st : {kOfxStatErrUnknown, kOfxStatErrUnsupported}) {
        gOverlayStatus = st;
        bool caught = false;
        bool v = true;
        try {
          v = param.getUseHostNativeOverlayHandle();
        } catch (...) {
          caught = true;
        }
        CHECK(!caught);
        CHECK(!v);
      }
    }
    gOverlayStatus = kOfxStatOK;
    OFX::Private::gPropSuite = savedProp;
    OFX::Private::gParamSuite = savedParam;
  }

  // A fake host for one param descriptor: string properties in a map. When the type becomes XY or
  // XYAbsolute, it resets kOfxParamPropDefaultCoordinateSystem to gHostReset (normalised, as Nuke
  // does). With resetHost(true), the property exists only from then on.
  std::map<std::string, std::string> gStrings;
  const char* gHostReset = kOfxParamCoordinatesNormalised;
  int gCoordWrites = 0; // writes of kOfxParamPropDefaultCoordinateSystem
  int gDoubleWrites = 0; // the descriptor constructors write only the four range properties
  OfxStatus recSetDouble(OfxPropertySetHandle, const char*, int, double) { ++gDoubleWrites; return kOfxStatOK; }
  OfxStatus recSetString(OfxPropertySetHandle, const char* name, int, const char* v)
  {
    const std::string n = name, value = v;
    if (n == kOfxParamPropDefaultCoordinateSystem) {
      ++gCoordWrites;
      if (!gStrings.count(n)) {
        return kOfxStatErrUnknown;
      }
    }
    gStrings[n] = value;
    if (n == kOfxParamPropDoubleType && (value == kOfxParamDoubleTypeXY || value == kOfxParamDoubleTypeXYAbsolute)) {
      gStrings[kOfxParamPropDefaultCoordinateSystem] = gHostReset;
    }
    return kOfxStatOK;
  }
  OfxStatus recGetString(OfxPropertySetHandle, const char* name, int, const char** v)
  {
    if (!gStrings.count(name)) {
      return kOfxStatErrUnknown;
    }
    *v = gStrings[name].c_str();
    return kOfxStatOK;
  }

  // for the property validation of debug builds: the host has the string properties in gStrings
  // (dimension 1), and no other property
  OfxStatus recGetDimension(OfxPropertySetHandle, const char* name, int* count)
  {
    if (!gStrings.count(name)) {
      return kOfxStatErrUnknown;
    }
    *count = 1;
    return kOfxStatOK;
  }

  // the constructor is protected
  struct TestDouble2DDescriptor : public OFX::Double2DParamDescriptor {
    explicit TestDouble2DDescriptor(OfxPropertySetHandle h) : OFX::Double2DParamDescriptor("p", h) {}
  };

  std::string coords()
  {
    return gStrings.count(kOfxParamPropDefaultCoordinateSystem) ? gStrings[kOfxParamPropDefaultCoordinateSystem] : "absent";
  }

  void resetHost(bool coordsOnlyWhenSpatial, const char* hostReset = kOfxParamCoordinatesNormalised)
  {
    gStrings.clear();
    if (!coordsOnlyWhenSpatial) {
      gStrings[kOfxParamPropDefaultCoordinateSystem] = kOfxParamCoordinatesNormalised;
    }
    gHostReset = hostReset;
    gCoordWrites = gDoubleWrites = 0;
  }

  // the double params' default coordinate system written by setDoubleType() (#354)
  void testDefaultCoordinateSystem()
  {
    OfxPropertySuiteV1 suite = OfxPropertySuiteV1();
    suite.propSetInt = propSetInt; // the ones of testPropertyDefaults()
    suite.propGetInt = propGetInt;
    suite.propGetDouble = propGetDouble;
    suite.propSetDouble = recSetDouble;
    suite.propSetString = recSetString;
    suite.propGetString = recGetString;
    suite.propGetDimension = recGetDimension;
    OfxPropertySuiteV1* saved = OFX::Private::gPropSuite;
    OFX::Private::gPropSuite = &suite;
    int dummy = 0;
    OfxPropertySetHandle h = reinterpret_cast<OfxPropertySetHandle>(&dummy);
    const std::string canonical = kOfxParamCoordinatesCanonical;
    const std::string normalised = kOfxParamCoordinatesNormalised;

    for (int onlyWhenSpatial = 0; onlyWhenSpatial < 2; ++onlyWhenSpatial) {
      const std::string initial = onlyWhenSpatial ? "absent" : normalised; // the host's own value
      // the default ranges are set (2 x 4); no coordinate system write while Plain or non-spatial;
      // a spatial type without a choice gives canonical
      resetHost(onlyWhenSpatial != 0);
      {
        TestDouble2DDescriptor d(h);
        CHECK(gDoubleWrites == 8);
        d.setDoubleType(OFX::eDoubleTypePlain);
        d.setDoubleType(OFX::eDoubleTypeScale);
        CHECK(gCoordWrites == 0 && coords() == initial);
        d.setDoubleType(OFX::eDoubleTypeXYAbsolute); // the host resets to normalised
        CHECK(coords() == canonical);
      }
      // normalised chosen before setDoubleType(), possibly while the host doesn't have the property
      // yet, is written by setDoubleType() over the host's reset to canonical
      resetHost(onlyWhenSpatial != 0, kOfxParamCoordinatesCanonical);
      {
        TestDouble2DDescriptor d(h);
        d.setDefaultCoordinateSystem(OFX::eCoordinatesNormalised);
        CHECK(coords() == initial);
        d.setDoubleType(OFX::eDoubleTypeXY);
        CHECK(coords() == normalised);
      }
    }
    // normalised chosen after setDoubleType() is written at once, and survives a later type change
    resetHost(false, kOfxParamCoordinatesCanonical);
    {
      TestDouble2DDescriptor d(h);
      d.setDoubleType(OFX::eDoubleTypeXY);
      CHECK(coords() == canonical);
      d.setDefaultCoordinateSystem(OFX::eCoordinatesNormalised);
      CHECK(coords() == normalised);
      d.setDoubleType(OFX::eDoubleTypeXYAbsolute); // the host resets to canonical
      CHECK(coords() == normalised);
    }
    OFX::Private::gPropSuite = saved;
  }

  // A fake host for one effect descriptor: kOfxImageEffectInstancePropSequentialRender in
  // gSequential, or absent (gHasSequential false, as on Resolve's and Nuke's effect descriptors)
  int gEffectProps = 0;
  bool gHasSequential = true;
  int gSequential = 0;
  OfxStatus seqGetPropertySet(OfxImageEffectHandle, OfxPropertySetHandle* h)
  {
    *h = reinterpret_cast<OfxPropertySetHandle>(&gEffectProps);
    return kOfxStatOK;
  }
  OfxStatus seqGetParamSet(OfxImageEffectHandle, OfxParamSetHandle* h)
  {
    *h = NULL;
    return kOfxStatOK;
  }
  OfxStatus seqSetInt(OfxPropertySetHandle h, const char* name, int idx, int v)
  {
    if (h != reinterpret_cast<OfxPropertySetHandle>(&gEffectProps) || idx != 0 ||
        std::strcmp(name, kOfxImageEffectInstancePropSequentialRender) != 0 || !gHasSequential) {
      return kOfxStatErrUnknown;
    }
    gSequential = v;
    return kOfxStatOK;
  }
  OfxStatus seqGetInt(OfxPropertySetHandle h, const char* name, int idx, int* v)
  {
    if (h != reinterpret_cast<OfxPropertySetHandle>(&gEffectProps) || idx != 0 ||
        std::strcmp(name, kOfxImageEffectInstancePropSequentialRender) != 0 || !gHasSequential) {
      return kOfxStatErrUnknown;
    }
    *v = gSequential;
    return kOfxStatOK;
  }

  // week review 2026-12-06 (openfx#395): setSequentialRender(int) is deleted on both classes, so an
  // int (or another integer, or another unscoped enum) no longer picks the bool overload silently,
  // e.g. setSequentialRender(2) writing 1 instead of eSequentialRenderIfPossible; bool and the enum
  // are still accepted. Checked at compile time: whether T::setSequentialRender(A) can be called.
  template <class T, class A, class = void>
  struct canSetSequentialRender : std::false_type {};
  template <class T, class A>
  struct canSetSequentialRender<T, A, decltype(void(std::declval<T &>().setSequentialRender(std::declval<A>())))> : std::true_type {};
  static_assert(!canSetSequentialRender<OFX::ImageEffectDescriptor, int>::value, "ImageEffectDescriptor::setSequentialRender(int) must not compile");
  static_assert(!canSetSequentialRender<OFX::ImageEffect, int>::value, "ImageEffect::setSequentialRender(int) must not compile");
  static_assert(canSetSequentialRender<OFX::ImageEffectDescriptor, bool>::value && canSetSequentialRender<OFX::ImageEffectDescriptor, OFX::SequentialRenderEnum>::value,
                "ImageEffectDescriptor::setSequentialRender() takes a bool and the enum");
  static_assert(canSetSequentialRender<OFX::ImageEffect, bool>::value && canSetSequentialRender<OFX::ImageEffect, OFX::SequentialRenderEnum>::value,
                "ImageEffect::setSequentialRender() takes a bool and the enum");

  // #437: ImageEffectDescriptor::setSequentialRender(SequentialRenderEnum) writes the three values of
  // kOfxImageEffectInstancePropSequentialRender, "int X 1" (OFX 1.5.1 ofxImageEffect.h: 0 "does not
  // need to be sequentially rendered", 1 "needs to be", 2 "best to render sequentially, but will
  // still produce correct results if not"), and getSequentialRender() reads them back;
  // setSequentialRender(bool), which plug-ins use, writes 0 or 1; another value from the host reads
  // as eSequentialRenderYes. A host without the property (Resolve, Nuke) gives eSequentialRenderNo,
  // without an exception.
  void testSequentialRender()
  {
    OfxPropertySuiteV1 propSuite = OfxPropertySuiteV1();
    propSuite.propSetInt = seqSetInt;
    propSuite.propGetInt = seqGetInt;
    OfxImageEffectSuiteV1 effectSuite = OfxImageEffectSuiteV1();
    effectSuite.getPropertySet = seqGetPropertySet;
    effectSuite.getParamSet = seqGetParamSet;
    OfxPropertySuiteV1* savedProp = OFX::Private::gPropSuite;
    OfxImageEffectSuiteV1* savedEffect = OFX::Private::gEffectSuite;
    OFX::Private::gPropSuite = &propSuite;
    OFX::Private::gEffectSuite = &effectSuite;
    {
      int dummy = 0;
      OFX::ImageEffectDescriptor desc(reinterpret_cast<OfxImageEffectHandle>(&dummy));
      const struct { OFX::SequentialRenderEnum v; int prop; } values[] = {
        { OFX::eSequentialRenderIfPossible, 2 },
        { OFX::eSequentialRenderYes, 1 },
        { OFX::eSequentialRenderNo, 0 },
      };
      gHasSequential = true;
      for (const auto& c : values) {
        gSequential = -1;
        desc.setSequentialRender(c.v);
        CHECK(gSequential == c.prop);
        CHECK(desc.getSequentialRender() == c.v);
      }
      desc.setSequentialRender(true);
      CHECK(gSequential == 1 && desc.getSequentialRender() == OFX::eSequentialRenderYes);
      desc.setSequentialRender(false);
      CHECK(gSequential == 0 && desc.getSequentialRender() == OFX::eSequentialRenderNo);
      // another value from the host is Yes, as nonzero was true for the former bool getter
      for (int other : {3, -1}) {
        gSequential = other;
        CHECK(desc.getSequentialRender() == OFX::eSequentialRenderYes);
      }

      gHasSequential = false;
      bool caught = false;
      OFX::SequentialRenderEnum v = OFX::eSequentialRenderYes;
      try {
        desc.setSequentialRender(OFX::eSequentialRenderIfPossible);
        desc.setSequentialRender(true);
        v = desc.getSequentialRender();
      } catch (...) {
        caught = true;
      }
      CHECK(!caught && v == OFX::eSequentialRenderNo);
    }
    gHasSequential = true;
    OFX::Private::gPropSuite = savedProp;
    OFX::Private::gEffectSuite = savedEffect;
  }

  // A fake host for kOfxImageEffectActionEndSequenceRender: one effect instance, whose property
  // set has kOfxPropInstanceData and the context, and the action's inArgs, whose int and double
  // properties are in gEndSeqInArgs
  int gEndSeqEffectProps = 0;
  int gEndSeqInArgsProps = 0;
  OfxPropertySetHandle endSeqEffect() { return reinterpret_cast<OfxPropertySetHandle>(&gEndSeqEffectProps); }
  OfxPropertySetHandle endSeqInArgs() { return reinterpret_cast<OfxPropertySetHandle>(&gEndSeqInArgsProps); }
  void* gEndSeqInstanceData = nullptr;
  std::map<std::string, std::vector<double>> gEndSeqInArgs;
  bool isEndSeqEffectProp(OfxPropertySetHandle h, const char* name, int idx = 0)
  {
    return h == endSeqEffect() && idx == 0 &&
           (std::strcmp(name, kOfxPropInstanceData) == 0 || std::strcmp(name, kOfxImageEffectPropContext) == 0);
  }
  // the value of an inArgs property, nullptr if absent
  const std::vector<double>* endSeqInArg(OfxPropertySetHandle h, const char* name)
  {
    auto it = gEndSeqInArgs.find(name);
    return h == endSeqInArgs() && it != gEndSeqInArgs.end() ? &it->second : nullptr;
  }
  OfxStatus endSeqGetPropertySet(OfxImageEffectHandle, OfxPropertySetHandle* h)
  {
    *h = endSeqEffect();
    return kOfxStatOK;
  }
  OfxStatus endSeqGetDimension(OfxPropertySetHandle h, const char* name, int* count)
  {
    const std::vector<double>* v = endSeqInArg(h, name);
    if (!v && !isEndSeqEffectProp(h, name)) {
      return kOfxStatErrUnknown;
    }
    *count = v ? static_cast<int>(v->size()) : 1;
    return kOfxStatOK;
  }
  OfxStatus endSeqSetPointer(OfxPropertySetHandle h, const char* name, int idx, void* v)
  {
    if (!isEndSeqEffectProp(h, name, idx) || std::strcmp(name, kOfxPropInstanceData) != 0) {
      return kOfxStatErrUnknown;
    }
    gEndSeqInstanceData = v;
    return kOfxStatOK;
  }
  OfxStatus endSeqGetPointer(OfxPropertySetHandle h, const char* name, int idx, void** v)
  {
    if (!isEndSeqEffectProp(h, name, idx) || std::strcmp(name, kOfxPropInstanceData) != 0) {
      return kOfxStatErrUnknown;
    }
    *v = gEndSeqInstanceData;
    return kOfxStatOK;
  }
  OfxStatus endSeqGetString(OfxPropertySetHandle h, const char* name, int idx, const char** v)
  {
    if (!isEndSeqEffectProp(h, name, idx) || std::strcmp(name, kOfxImageEffectPropContext) != 0) {
      return kOfxStatErrUnknown;
    }
    *v = kOfxImageEffectContextFilter;
    return kOfxStatOK;
  }
  OfxStatus endSeqGetDouble(OfxPropertySetHandle h, const char* name, int idx, double* v)
  {
    const std::vector<double>* p = endSeqInArg(h, name);
    if (!p || idx < 0 || idx >= static_cast<int>(p->size())) {
      return kOfxStatErrUnknown;
    }
    *v = (*p)[idx];
    return kOfxStatOK;
  }
  OfxStatus endSeqGetInt(OfxPropertySetHandle h, const char* name, int idx, int* v)
  {
    double d = 0.;
    const OfxStatus st = endSeqGetDouble(h, name, idx, &d);
    *v = static_cast<int>(d);
    return st;
  }
  OfxStatus endSeqGetDoubleN(OfxPropertySetHandle h, const char* name, int count, double* v)
  {
    const std::vector<double>* p = endSeqInArg(h, name);
    if (!p || count < 0 || count > static_cast<int>(p->size())) {
      return kOfxStatErrUnknown;
    }
    std::copy(p->begin(), p->begin() + count, v);
    return kOfxStatOK;
  }

  // an effect instance that keeps the arguments of its last endSequenceRender
  class EndSequenceEffect : public OFX::ImageEffect {
  public:
    explicit EndSequenceEffect(OfxImageEffectHandle h) : OFX::ImageEffect(h) {}
    void render(const OFX::RenderArguments&) override {}
    void endSequenceRender(const OFX::EndSequenceRenderArguments& args) override
    {
      ended = true;
      last = args;
    }
    bool ended = false;
    OFX::EndSequenceRenderArguments last = {};
  };

  // #443: OFX::EndSequenceRenderArguments has the frameRange and frameStep of the inArgs, which
  // kOfxImageEffectActionEndSequenceRender has as BeginSequenceRender has them (ofxImageEffect.h:
  // "kOfxImageEffectPropFrameRange the range of frames (inclusive) that will be rendered",
  // "kOfxImageEffectPropFrameStep what is the step between frames"), so that a plug-in can match an
  // end to its begin. A host that omits them gives 0 to 0 and 0, without an exception: Support
  // didn't read them before. Through the entry point of testLazyRegistration's plug-in.
  void testEndSequenceRenderArguments()
  {
    OfxPropertySuiteV1 propSuite = OfxPropertySuiteV1();
    propSuite.propGetDimension = endSeqGetDimension;
    propSuite.propSetPointer = endSeqSetPointer;
    propSuite.propGetPointer = endSeqGetPointer;
    propSuite.propGetString = endSeqGetString;
    propSuite.propGetInt = endSeqGetInt;
    propSuite.propGetDouble = endSeqGetDouble;
    propSuite.propGetDoubleN = endSeqGetDoubleN;
    OfxImageEffectSuiteV1 effectSuite = OfxImageEffectSuiteV1();
    effectSuite.getPropertySet = endSeqGetPropertySet;
    effectSuite.getParamSet = seqGetParamSet;
    OfxPropertySuiteV1* savedProp = OFX::Private::gPropSuite;
    OfxImageEffectSuiteV1* savedEffect = OFX::Private::gEffectSuite;
    const bool savedHostInit = OFX::gHostDescriptionHasInit;
    OFX::Private::gPropSuite = &propSuite;
    OFX::Private::gEffectSuite = &effectSuite;
    OFX::gHostDescriptionHasInit = true; // (the instance's constructor reads the host description)
    OfxPlugin* plugin = OfxGetPlugin(0);
    CHECK(plugin != nullptr);
    if (plugin) {
      OfxImageEffectHandle handle = reinterpret_cast<OfxImageEffectHandle>(&gEndSeqEffectProps);
      EndSequenceEffect effect(handle);
      const struct { const char* what; bool hasRange; double min, max, step; } cases[] = {
        { "the host's range and step", true, 3., 7., 0.5 },
        { "a host without them", false, 0., 0., 0. },
      };
      for (const auto& c : cases) {
        gEndSeqInArgs = { { kOfxImageEffectPropRenderScale, { 1., 1. } }, { kOfxPropIsInteractive, { 0. } } };
        if (c.hasRange) {
          gEndSeqInArgs[kOfxImageEffectPropFrameRange] = { c.min, c.max };
          gEndSeqInArgs[kOfxImageEffectPropFrameStep] = { c.step };
        }
        effect.ended = false;
        effect.last.frameRange.min = effect.last.frameRange.max = effect.last.frameStep = -1.;
        const OfxStatus st = plugin->mainEntry(kOfxImageEffectActionEndSequenceRender, handle, endSeqInArgs(), nullptr);
        const OFX::EndSequenceRenderArguments& got = effect.last;
        report((st == kOfxStatOK || st == kOfxStatReplyDefault) && effect.ended, __FILE__, __LINE__,
               std::string(c.what) + ": endSequenceRender called");
        report(got.frameRange.min == c.min && got.frameRange.max == c.max && got.frameStep == c.step, __FILE__,
               __LINE__, std::string(c.what) + ": frameRange and frameStep");
      }
    }
    OFX::gHostDescriptionHasInit = savedHostInit;
    OFX::Private::gPropSuite = savedProp;
    OFX::Private::gEffectSuite = savedEffect;
  }

#ifdef OFX_EXTENSIONS_NATRON
  // A fake host whose property sets are maps, by name: the effect instance, the inArgs and outArgs
  // of an action, a clip and an image. Getting a property it doesn't have gives
  // kOfxStatErrUnknown; setting one adds it.
  struct FakePropSet {
    std::map<std::string, std::vector<std::string>> strings;
    std::map<std::string, std::vector<int>> ints;
    std::map<std::string, std::vector<double>> doubles;
    std::map<std::string, void*> pointers;
  };
  FakePropSet& fakeProps(OfxPropertySetHandle h) { return *reinterpret_cast<FakePropSet*>(h); }
  OfxPropertySetHandle fakeHandle(FakePropSet& p) { return reinterpret_cast<OfxPropertySetHandle>(&p); }
  template <class T>
  OfxStatus fakeGet(const std::map<std::string, std::vector<T>>& m, const char* name, int idx, T* v)
  {
    auto it = m.find(name);
    if (it == m.end() || idx < 0 || idx >= static_cast<int>(it->second.size())) {
      return kOfxStatErrUnknown;
    }
    *v = it->second[idx];
    return kOfxStatOK;
  }
  template <class T>
  OfxStatus fakeSet(std::map<std::string, std::vector<T>>& m, const char* name, int idx, const T& v)
  {
    std::vector<T>& values = m[name];
    if (idx < 0) {
      return kOfxStatErrBadIndex;
    }
    if (idx >= static_cast<int>(values.size())) {
      values.resize(idx + 1);
    }
    values[idx] = v;
    return kOfxStatOK;
  }
  OfxStatus fakeSetString(OfxPropertySetHandle h, const char* name, int idx, const char* v) { return fakeSet(fakeProps(h).strings, name, idx, std::string(v)); }
  OfxStatus fakeSetInt(OfxPropertySetHandle h, const char* name, int idx, int v) { return fakeSet(fakeProps(h).ints, name, idx, v); }
  OfxStatus fakeSetDoubleN(OfxPropertySetHandle h, const char* name, int count, const double* v)
  {
    fakeProps(h).doubles[name].assign(v, v + count);
    return kOfxStatOK;
  }
  OfxStatus fakeSetPointer(OfxPropertySetHandle h, const char* name, int idx, void* v)
  {
    if (idx != 0) {
      return kOfxStatErrBadIndex;
    }
    fakeProps(h).pointers[name] = v;
    return kOfxStatOK;
  }
  OfxStatus fakeGetString(OfxPropertySetHandle h, const char* name, int idx, const char** v)
  {
    const auto& m = fakeProps(h).strings;
    auto it = m.find(name);
    if (it == m.end() || idx < 0 || idx >= static_cast<int>(it->second.size())) {
      return kOfxStatErrUnknown;
    }
    *v = it->second[idx].c_str();
    return kOfxStatOK;
  }
  OfxStatus fakeGetInt(OfxPropertySetHandle h, const char* name, int idx, int* v) { return fakeGet(fakeProps(h).ints, name, idx, v); }
  OfxStatus fakeGetDouble(OfxPropertySetHandle h, const char* name, int idx, double* v) { return fakeGet(fakeProps(h).doubles, name, idx, v); }
  OfxStatus fakeGetDoubleN(OfxPropertySetHandle h, const char* name, int count, double* v)
  {
    for (int i = 0; i < count; ++i) {
      const OfxStatus st = fakeGetDouble(h, name, i, &v[i]);
      if (st != kOfxStatOK) {
        return st;
      }
    }
    return kOfxStatOK;
  }
  OfxStatus fakeGetPointer(OfxPropertySetHandle h, const char* name, int idx, void** v)
  {
    const auto& m = fakeProps(h).pointers;
    auto it = m.find(name);
    if (it == m.end() || idx != 0) {
      return kOfxStatErrUnknown;
    }
    *v = it->second;
    return kOfxStatOK;
  }
  OfxStatus fakeGetDimension(OfxPropertySetHandle h, const char* name, int* count)
  {
    const FakePropSet& p = fakeProps(h);
    if (p.strings.count(name)) { *count = static_cast<int>(p.strings.at(name).size()); }
    else if (p.ints.count(name)) { *count = static_cast<int>(p.ints.at(name).size()); }
    else if (p.doubles.count(name)) { *count = static_cast<int>(p.doubles.at(name).size()); }
    else if (p.pointers.count(name)) { *count = 1; }
    else { return kOfxStatErrUnknown; }
    return kOfxStatOK;
  }
  FakePropSet gTransformEffectProps;
  OfxStatus transformGetPropertySet(OfxImageEffectHandle, OfxPropertySetHandle* h)
  {
    *h = fakeHandle(gTransformEffectProps);
    return kOfxStatOK;
  }

  // an effect instance whose getTransform() returns a translation of its "Source" clip, with the
  // edge handling in `edges` (left unset if `setsEdges` is false)
  class TransformEdgesEffect : public OFX::ImageEffect {
  public:
    TransformEdgesEffect(OfxImageEffectHandle h, OfxPropertySetHandle clipProps)
      : OFX::ImageEffect(h), source(clipProps) {}
    void render(const OFX::RenderArguments&) override {}
    bool getTransform(const OFX::TransformArguments& args, OFX::Clip*& transformClip, double transformMatrix[9]) override
    {
      edgesOnCall = args.transformEdges;
      if (setsEdges) {
        args.transformEdges = edges;
      }
      const double m[9] = { 1., 0., 10., 0., 1., 20., 0., 0., 1. };
      std::copy(m, m + 9, transformMatrix);
      transformClip = &source;
      return true;
    }
    struct SourceClip : public OFX::Clip {
      explicit SourceClip(OfxPropertySetHandle h) : OFX::Clip(nullptr, "Source", nullptr, h) {}
    } source;
    bool setsEdges = false;
    OFX::TransformEdgesEnum edges = OFX::eTransformEdgesNone;
    OFX::TransformEdgesEnum edgesOnCall = OFX::eTransformEdgesExtend;
  };

  // #495: the edge handling of folded transforms (ofxNatron.h, kNatronOfxImageEffectPropTransformEdges
  // "in the out args of kFnOfxImageEffectActionGetTransform, the plug-in sets the edge handling of
  // its own transform", and on the image "the folded edge handling ... A missing property is 0").
  // Through the entry point of testLazyRegistration's plug-in: getTransform() is called with
  // transformEdges none, and what it sets is in the out args, with the matrix, only on a host
  // that has kNatronOfxImageEffectHostPropSupportsTransformEdges (an OFX 1.4 host has no such
  // property in its out args). ImageBase::getTransformEdges() gives the image's value, or none.
  void testTransformEdges()
  {
    OfxPropertySuiteV1 propSuite = OfxPropertySuiteV1();
    propSuite.propSetString = fakeSetString;
    propSuite.propSetInt = fakeSetInt;
    propSuite.propSetDoubleN = fakeSetDoubleN;
    propSuite.propSetPointer = fakeSetPointer;
    propSuite.propGetString = fakeGetString;
    propSuite.propGetInt = fakeGetInt;
    propSuite.propGetDouble = fakeGetDouble;
    propSuite.propGetDoubleN = fakeGetDoubleN;
    propSuite.propGetPointer = fakeGetPointer;
    propSuite.propGetDimension = fakeGetDimension;
    OfxImageEffectSuiteV1 effectSuite = OfxImageEffectSuiteV1();
    effectSuite.getPropertySet = transformGetPropertySet;
    effectSuite.getParamSet = seqGetParamSet;
    OfxPropertySuiteV1* savedProp = OFX::Private::gPropSuite;
    OfxImageEffectSuiteV1* savedEffect = OFX::Private::gEffectSuite;
    const bool savedHostInit = OFX::gHostDescriptionHasInit;
    const bool savedSupports = OFX::gHostDescription.supportsTransformEdges;
    OFX::Private::gPropSuite = &propSuite;
    OFX::Private::gEffectSuite = &effectSuite;
    OFX::gHostDescriptionHasInit = true; // (the instance's constructor reads the host description)
    gTransformEffectProps = FakePropSet();
    gTransformEffectProps.strings[kOfxImageEffectPropContext] = { kOfxImageEffectContextFilter };
    OfxPlugin* plugin = OfxGetPlugin(0);
    CHECK(plugin != nullptr);
    if (plugin) {
      FakePropSet clipProps;
      OfxImageEffectHandle handle = reinterpret_cast<OfxImageEffectHandle>(&gTransformEffectProps);
      TransformEdgesEffect effect(handle, fakeHandle(clipProps));
      const struct { const char* what; bool hostSupports, setsEdges; OFX::TransformEdgesEnum edges; int expected; } cases[] = {
        { "a host with the extension, black outside", true, true, OFX::eTransformEdgesBlackOutside, kNatronOfxImageEffectPropTransformEdgesBlackOutside },
        { "a host with the extension, extend edges", true, true, OFX::eTransformEdgesExtend, kNatronOfxImageEffectPropTransformEdgesExtend },
        { "a host with the extension, getTransform() leaves it", true, false, OFX::eTransformEdgesNone, kNatronOfxImageEffectPropTransformEdgesNone },
        // set unconditionally by the plug-in: not in the out args (an OFX 1.4 host)
        { "a host without the extension", false, true, OFX::eTransformEdgesExtend, -1 },
      };
      for (const auto& c : cases) {
        OFX::gHostDescription.supportsTransformEdges = c.hostSupports;
        effect.setsEdges = c.setsEdges;
        effect.edges = c.edges;
        effect.edgesOnCall = OFX::eTransformEdgesExtend;
        FakePropSet inArgs;
        inArgs.doubles[kOfxPropTime] = { 1. };
        inArgs.doubles[kOfxImageEffectPropRenderScale] = { 1., 1. };
        inArgs.strings[kOfxImageEffectPropFieldToRender] = { kOfxImageFieldNone };
        FakePropSet outArgs;
        const OfxStatus st = plugin->mainEntry(kFnOfxImageEffectActionGetTransform, handle, fakeHandle(inArgs), fakeHandle(outArgs));
        report(st == kOfxStatOK && effect.edgesOnCall == OFX::eTransformEdgesNone, __FILE__, __LINE__,
               std::string(c.what) + ": getTransform() called, with transformEdges none");
        report(outArgs.strings[kOfxPropName] == std::vector<std::string>{ "Source" } && outArgs.doubles[kFnOfxPropMatrix2D].size() == 9 &&
               outArgs.doubles[kFnOfxPropMatrix2D][2] == 10., __FILE__, __LINE__, std::string(c.what) + ": the clip and the matrix");
        const auto it = outArgs.ints.find(kNatronOfxImageEffectPropTransformEdges);
        const int got = it == outArgs.ints.end() ? -1 : it->second.at(0);
        report(got == c.expected, __FILE__, __LINE__,
               std::string(c.what) + ": kNatronOfxImageEffectPropTransformEdges " + std::to_string(got) + ", expected " + std::to_string(c.expected));
      }
    }

    // a TransformArguments that isn't brace-initialized (as the library's, or a plug-in's own) has
    // transformEdges none: its default member initializer (built over bytes that aren't 0)
    {
      alignas(OFX::TransformArguments) unsigned char buffer[sizeof(OFX::TransformArguments)];
      std::memset(buffer, 0xff, sizeof(buffer));
      const OFX::TransformArguments* a = new (buffer) OFX::TransformArguments;
      int edges = -1;
      static_assert(sizeof(a->transformEdges) == sizeof(edges), "TransformEdgesEnum is an int");
      std::memcpy(&edges, &a->transformEdges, sizeof(edges));
      CHECK(edges == OFX::eTransformEdgesNone);
      a->~TransformArguments();
    }

    // ImageBase::getTransformEdges(): the image's value, none if absent or not a valid value, or
    // if the image has no kFnOfxPropMatrix2D (ofxNatron.h: "On an image that has a kFnOfxPropMatrix2D")
    const struct { int value; bool hasMatrix; OFX::TransformEdgesEnum expected; } images[] = {
      { -1, true, OFX::eTransformEdgesNone }, // absent
      { kNatronOfxImageEffectPropTransformEdgesNone, true, OFX::eTransformEdgesNone },
      { kNatronOfxImageEffectPropTransformEdgesBlackOutside, true, OFX::eTransformEdgesBlackOutside },
      { kNatronOfxImageEffectPropTransformEdgesExtend, true, OFX::eTransformEdgesExtend },
      { 3, true, OFX::eTransformEdgesNone },
      { kNatronOfxImageEffectPropTransformEdgesExtend, false, OFX::eTransformEdgesNone },
    };
    for (const auto& c : images) {
      FakePropSet image;
      image.ints[kOfxImagePropRowBytes] = { 16 };
      image.doubles[kOfxImagePropPixelAspectRatio] = { 1. };
      image.strings[kOfxImageEffectPropComponents] = { kOfxImageComponentRGBA };
      image.strings[kOfxImageEffectPropPixelDepth] = { kOfxBitDepthFloat };
      image.strings[kOfxImageEffectPropPreMultiplication] = { kOfxImagePreMultiplied };
      image.ints[kOfxImagePropRegionOfDefinition] = { 0, 0, 1, 1 };
      image.ints[kOfxImagePropBounds] = { 0, 0, 1, 1 };
      image.strings[kOfxImagePropField] = { kOfxImageFieldNone };
      image.strings[kOfxImagePropUniqueIdentifier] = { "image" };
      if (c.hasMatrix) {
        image.doubles[kFnOfxPropMatrix2D] = { 1., 0., 10., 0., 1., 20., 0., 0., 1. };
      }
      if (c.value >= 0) {
        image.ints[kNatronOfxImageEffectPropTransformEdges] = { c.value };
      }
      bool caught = false;
      OFX::TransformEdgesEnum got = OFX::eTransformEdgesExtend;
      try {
        OFX::ImageBase img(fakeHandle(image));
        got = img.getTransformEdges();
        CHECK(img.getTransformIsIdentity() != c.hasMatrix);
      } catch (...) {
        caught = true;
      }
      report(!caught && got == c.expected, __FILE__, __LINE__,
             "ImageBase::getTransformEdges() of an image with value " + std::to_string(c.value) + " (-1: absent)" +
             (c.hasMatrix ? "" : ", without a kFnOfxPropMatrix2D"));
    }

    OFX::gHostDescription.supportsTransformEdges = savedSupports;
    OFX::gHostDescriptionHasInit = savedHostInit;
    OFX::Private::gPropSuite = savedProp;
    OFX::Private::gEffectSuite = savedEffect;
  }
#endif

  OfxStatus numCPUs4(unsigned int* n) { *n = 4; return kOfxStatOK; }

  struct CountingProcessor : public OFX::MultiThread::Processor {
    int calls = 0;
    unsigned int lastThreads = 0;
    void multiThreadFunction(unsigned int /*threadID*/, unsigned int nThreads) override { ++calls; lastThreads = nThreads; }
  };

  // a thread suite without some of its functions, as an OFX 1.1 host's (#351)
  void testThreadSuiteWithoutFunctions()
  {
    // the thread suite of a host that has only some of its functions (Sony Catalyst Edit has no
    // mutex functions): multiThread() runs in the calling thread instead of calling NULL
    OfxMultiThreadSuiteV1 suite = OfxMultiThreadSuiteV1();
    OfxMultiThreadSuiteV1* saved = OFX::Private::gThreadSuite;
    OFX::Private::gThreadSuite = &suite;
    CHECK(OFX::MultiThread::getNumCPUs() == 1); // no multiThreadNumCPUs
    CHECK(OFX::MultiThread::getThreadIndex() == 0); // no multiThreadIndex
    CHECK(!OFX::MultiThread::isSpawnedThread());
    suite.multiThreadNumCPUs = numCPUs4;
    CHECK(OFX::MultiThread::getNumCPUs() == 4);
    CountingProcessor p;
    bool caught = false;
    try {
      p.multiThread(); // 4 CPUs, but no multiThread function
    } catch (...) {
      caught = true;
    }
    CHECK(!caught);
    CHECK(p.calls == 1 && p.lastThreads == 1);
    OFX::Private::gThreadSuite = saved;
  }

  // whether another thread gets the mutex with tryLock() (and then releases it)
  bool otherThreadTryLock(OFX::MultiThread::Mutex& m)
  {
    bool got = false;
    std::thread t([&] { got = m.tryLock(); if (got) { m.unlock(); } });
    t.join();
    return got;
  }

  // OFX::MultiThread::Mutex without the host's mutex functions (#351)
  void testMutexWithoutMutexFunctions()
  {
    // a thread suite without the mutex functions (Sony Catalyst Edit)
    OfxMultiThreadSuiteV1 suite = OfxMultiThreadSuiteV1();
    OfxMultiThreadSuiteV1* saved = OFX::Private::gThreadSuite;
    OFX::Private::gThreadSuite = &suite;
    {
      OFX::MultiThread::Mutex m;
      CHECK(otherThreadTryLock(m));
      m.lock();
      CHECK(m.tryLock()); // nested in the holding thread
      CHECK(!otherThreadTryLock(m));
      m.unlock();
      CHECK(!otherThreadTryLock(m));
      m.unlock();
      CHECK(otherThreadTryLock(m));
    }
    {
      OFX::MultiThread::Mutex p(1); // held by the creating thread
      CHECK(!otherThreadTryLock(p));
      p.unlock();
      CHECK(otherThreadTryLock(p));
    }
    {
      OFX::MultiThread::Mutex n(-1); // "This can be negative": free until the count is positive
      n.lock(); // count 0
      CHECK(otherThreadTryLock(n));
      n.lock(); // count 1
      CHECK(!otherThreadTryLock(n));
      n.unlock();
      CHECK(otherThreadTryLock(n));
      n.unlock(); // count -1
      CHECK(n.tryLock()); // count 0: no lock taken
      CHECK(otherThreadTryLock(n));
    }
    {
      // two threads that each lock and unlock once, interleaved: A locks (count 0), B locks (1),
      // A unlocks (0), B unlocks (-1); then the mutex is free for a third thread
      OFX::MultiThread::Mutex t(-1);
      std::atomic<int> step(0);
      // wait for step s, at most 10 s (a step that never comes fails instead of hanging)
      auto at = [&](int s) {
        const auto end = std::chrono::steady_clock::now() + std::chrono::seconds(10);
        while (step.load() != s && std::chrono::steady_clock::now() < end) { std::this_thread::yield(); }
        CHECK(step.load() == s);
      };
      std::thread a([&] { at(0); t.lock(); step = 1; at(2); t.unlock(); step = 3; });
      std::thread b([&] { at(1); t.lock(); step = 2; at(3); t.unlock(); step = 4; });
      a.join();
      b.join();
      CHECK(otherThreadTryLock(t)); // count -1: it only counts up
      t.lock(); // count 0, no owner
      CHECK(otherThreadTryLock(t)); // the other thread takes it (count 1), then releases it
      t.unlock(); // count -1
    }
    {
      OFX::MultiThread::Mutex q(2); // destroyed while locked: harmless
    }
    OFX::Private::gThreadSuite = saved;
  }

  // two kinds of scope, as in openfx-io's GenericReader (render time, decoded window)
  struct TimeScope {
    explicit TimeScope(double t) : time(t), scope(this) {}
    double time;
    OFX::MultiThread::ThreadScope<TimeScope> scope;
  };
  struct WindowScope {
    explicit WindowScope(int w) : window(w), scope(this) {}
    int window;
    OFX::MultiThread::ThreadScope<WindowScope> scope;
  };

  double currentTime()
  {
    const TimeScope* s = OFX::MultiThread::ThreadScope<TimeScope>::current();
    return s ? s->time : -1.;
  }

  int currentWindow()
  {
    const WindowScope* s = OFX::MultiThread::ThreadScope<WindowScope>::current();
    return s ? s->window : -1;
  }

  // OFX::MultiThread::ThreadScope (#386): nullptr outside, nesting, restored on an exception, two
  // kinds, per thread (PluginUnloadTest's thread-scope-test.ofx tests it in a plug-in-like binary)
  void testThreadScope()
  {
    // before the first scope, the key doesn't exist yet
    CHECK(OFX::MultiThread::ThreadScope<TimeScope>::current() == nullptr);
    {
      TimeScope a(1.);
      CHECK(OFX::MultiThread::ThreadScope<TimeScope>::current() == &a);
      CHECK(currentWindow() == -1); // another kind
      {
        TimeScope b(2.); // nested
        WindowScope w(10);
        CHECK(currentTime() == 2. && currentWindow() == 10);
        try {
          TimeScope c(3.);
          WindowScope x(20);
          CHECK(currentTime() == 3. && currentWindow() == 20);
          throw std::runtime_error("leave the scopes");
        } catch (const std::runtime_error&) {
        }
        CHECK(currentTime() == 2. && currentWindow() == 10); // restored by the unwinding
      }
      CHECK(currentTime() == 1. && currentWindow() == -1);
      // another thread doesn't see this thread's scopes
      std::thread t([] { CHECK(currentTime() == -1. && currentWindow() == -1); });
      t.join();
    }
    CHECK(OFX::MultiThread::ThreadScope<TimeScope>::current() == nullptr);
    CHECK(OFX::MultiThread::ThreadScope<WindowScope>::current() == nullptr);

    // several threads in nested scopes at once, each sees its own values
    static constexpr int nThreads = 8;
    std::atomic<int> inside(0);
    std::vector<std::thread> threads;
    for (int i = 0; i < nThreads; ++i) {
      threads.emplace_back([i, &inside] {
        CHECK(currentTime() == -1.);
        TimeScope a(i);
        for (int j = 0; j < 1000; ++j) {
          WindowScope w(i * 1000 + j);
          if (j == 0) {
            // wait (at most 10 s) until all threads are in a scope
            ++inside;
            const auto end = std::chrono::steady_clock::now() + std::chrono::seconds(10);
            while (inside.load() < nThreads && std::chrono::steady_clock::now() < end) { std::this_thread::yield(); }
            CHECK(inside.load() == nThreads);
          }
          TimeScope b(i + 0.5);
          CHECK(currentTime() == i + 0.5 && currentWindow() == i * 1000 + j);
        }
        CHECK(currentTime() == i && currentWindow() == -1);
      });
    }
    for (std::thread& t : threads) {
      t.join();
    }
    CHECK(currentTime() == -1. && currentWindow() == -1);
  }

#ifdef OFX_EXTENSIONS_NATRON
  // A fake host for one clip instance: its labels in a map, and a label write resets the short and
  // long labels, as ofxCore.h describes (kOfxPropLabel: "Note that resetting this will also reset
  // ::kOfxPropShortLabel and ::kOfxPropLongLabel"). HostSupport's clip instances don't reset them.
  std::map<std::string, std::string> gClipLabels;
  OfxStatus clipSetString(OfxPropertySetHandle, const char* name, int, const char* v)
  {
    gClipLabels[name] = v;
    if (std::string(name) == kOfxPropLabel) {
      gClipLabels[kOfxPropShortLabel] = gClipLabels[kOfxPropLongLabel] = v;
    }
    return kOfxStatOK;
  }
  // (for the property validation of debug builds: the host has no other property)
  OfxStatus clipGetDimension(OfxPropertySetHandle, const char*, int*) { return kOfxStatErrUnknown; }

  // the constructor is protected; no effect instance
  struct TestClip : public OFX::Clip {
    explicit TestClip(OfxPropertySetHandle h) : OFX::Clip(nullptr, "Source", nullptr, h) {}
  };

  // Clip::setLabels() (Natron extension) writes the label first, as Param::setLabels(), so that a
  // host that resets the short and long labels on a label write keeps the plug-in's (#414)
  void testClipSetLabels()
  {
    OfxPropertySuiteV1 suite = OfxPropertySuiteV1();
    suite.propSetString = clipSetString;
    suite.propGetDimension = clipGetDimension;
    OfxPropertySuiteV1* saved = OFX::Private::gPropSuite;
    OFX::Private::gPropSuite = &suite;
    int dummy = 0;
    {
      TestClip clip(reinterpret_cast<OfxPropertySetHandle>(&dummy));
      clip.setLabels("Input", "In", "The input");
      CHECK(gClipLabels[kOfxPropLabel] == "Input" && gClipLabels[kOfxPropShortLabel] == "In" &&
            gClipLabels[kOfxPropLongLabel] == "The input");
      clip.setLabel("Source"); // resets the short and long labels, on this host
      CHECK(gClipLabels[kOfxPropShortLabel] == "Source" && gClipLabels[kOfxPropLongLabel] == "Source");
    }
    OFX::Private::gPropSuite = saved;
  }

  typedef OFX::ImageEffectHostDescription::NativeOverlayHandle Handle;

  // decodeNativeOverlayHandle() (#219): ofxNatron.h's examples, '_' in names, bad strings refused
  // and the handle left unchanged
  void testDecodeNativeOverlayHandle()
  {
    // the examples of ofxNatron.h
    Handle h;
    CHECK(OFX::Private::decodeNativeOverlayHandle(
      "NatronNativeOverlayType_Point2D_NatronNativeOverlayParameterHint_Position_NatronNativeOverlayParameterType_OfxParamTypeDouble2D", h));
    CHECK(h.identifier == "Point2D");
    CHECK(h.parameters.size() == 1);
    if (h.parameters.size() == 1) {
      CHECK(h.parameters[0].first == "Position");
      CHECK(h.parameters[0].second == kOfxParamTypeDouble2D);
    }

    Handle c;
    CHECK(OFX::Private::decodeNativeOverlayHandle(
      "NatronNativeOverlayType_CornerPin2D"
      "_NatronNativeOverlayParameterHint_TopLeft_NatronNativeOverlayParameterType_OfxParamTypeDouble2D"
      "_NatronNativeOverlayParameterHint_TopRight_NatronNativeOverlayParameterType_OfxParamTypeDouble2D"
      "_NatronNativeOverlayParameterHint_BottomRIght_NatronNativeOverlayParameterType_OfxParamTypeDouble2D"
      "_NatronNativeOverlayParameterHint_BottomLeft_NatronNativeOverlayParameterType_OfxParamTypeInteger2D", c));
    CHECK(c.identifier == "CornerPin2D");
    CHECK(c.parameters.size() == 4);
    if (c.parameters.size() == 4) {
      CHECK(c.parameters[0].first == "TopLeft" && c.parameters[0].second == kOfxParamTypeDouble2D);
      CHECK(c.parameters[1].first == "TopRight" && c.parameters[1].second == kOfxParamTypeDouble2D);
      CHECK(c.parameters[2].first == "BottomRIght" && c.parameters[2].second == kOfxParamTypeDouble2D);
      CHECK(c.parameters[3].first == "BottomLeft" && c.parameters[3].second == kOfxParamTypeInteger2D);
    }

    // identifiers and hints may contain '_'
    Handle u;
    CHECK(OFX::Private::decodeNativeOverlayHandle(
      "NatronNativeOverlayType_My_Overlay_NatronNativeOverlayParameterHint_The_Center_NatronNativeOverlayParameterType_OfxParamTypeDouble2D", u));
    CHECK(u.identifier == "My_Overlay");
    CHECK(u.parameters.size() == 1 && u.parameters[0].first == "The_Center" && u.parameters[0].second == kOfxParamTypeDouble2D);

    // badly encoded strings are refused, and leave the handle unchanged
    const char* bad[] = {
      "",
      "NatronNativeOverlayType",
      "NatronNativeOverlayType_Point2D",                                       // no parameter
      "XNatronNativeOverlayType_Point2D_NatronNativeOverlayParameterHint_Position_NatronNativeOverlayParameterType_OfxParamTypeDouble2D",
      "NatronNativeOverlayType__NatronNativeOverlayParameterHint_Position_NatronNativeOverlayParameterType_OfxParamTypeDouble2D", // no identifier
      "NatronNativeOverlayType_Point2D_NatronNativeOverlayParameterHint_Position", // no type
      "NatronNativeOverlayType_Point2D_NatronNativeOverlayParameterHint__NatronNativeOverlayParameterType_OfxParamTypeDouble2D", // no hint
      "NatronNativeOverlayType_Point2D_NatronNativeOverlayParameterHint_Position_NatronNativeOverlayParameterType_", // empty type
      // a second parameter without a type
      ("NatronNativeOverlayType_Point2D_NatronNativeOverlayParameterHint_Position_NatronNativeOverlayParameterType_OfxParamTypeDouble2D"
       "_NatronNativeOverlayParameterHint_Scale"),
    };
    for (size_t i = 0; i < sizeof(bad) / sizeof(bad[0]); ++i) {
      Handle b = h;
      report(!OFX::Private::decodeNativeOverlayHandle(bad[i], b), __FILE__, __LINE__,
             std::string("the bad string '") + bad[i] + "' is refused");
      CHECK(b.identifier == h.identifier && b.parameters == h.parameters);
    }
  }
#endif

// the feature macro of the view params (#504): defined exactly with OFX_EXTENSIONS_NUKE, and the
// view-param tests use the API under it, as a plug-in would
#if defined(OFX_EXTENSIONS_NUKE) != defined(OFXS_SUPPORT_HAS_VIEW_PARAMS)
#error "OFXS_SUPPORT_HAS_VIEW_PARAMS must be defined exactly when the view params are (OFX_EXTENSIONS_NUKE)"
#endif

#ifdef OFXS_SUPPORT_HAS_VIEW_PARAMS
  // the view params (Nuke extension, nuke/fnOfxExtensions.h): a host whose paramDefine answers
  // gViewDefineStatus and records the type, and whose params have the type gViewType and the
  // values gViewValues
  OfxStatus gViewDefineStatus = kOfxStatOK;
  std::string gViewDefinedType;
  std::string gViewType;
  int gViewValues[2] = { 0, 0 };
  int gViewDummy = 0;
  OfxPropertySetHandle viewProps() { return reinterpret_cast<OfxPropertySetHandle>(&gViewDummy); }

  OfxStatus viewParamDefine(OfxParamSetHandle, const char* type, const char*, OfxPropertySetHandle* props)
  {
    gViewDefinedType = type;
    *props = gViewDefineStatus == kOfxStatOK ? viewProps() : NULL;
    return gViewDefineStatus;
  }
  OfxStatus viewParamGetHandle(OfxParamSetHandle, const char*, OfxParamHandle* h, OfxPropertySetHandle* props)
  {
    *h = reinterpret_cast<OfxParamHandle>(&gViewDummy);
    if (props) {
      *props = viewProps();
    }
    return kOfxStatOK;
  }
  OfxStatus viewParamGetPropertySet(OfxParamHandle, OfxPropertySetHandle* props)
  {
    *props = viewProps();
    return kOfxStatOK;
  }
  // (one or two int*: the number of ints of gViewType)
  OfxStatus viewParamGetValues(va_list ap)
  {
    const int n = gViewType == kFnOfxParamTypeViewPair || gViewType == kOfxParamTypeInteger2D ? 2 : 1;
    for (int i = 0; i < n; ++i) {
      *va_arg(ap, int*) = gViewValues[i];
    }
    return kOfxStatOK;
  }
  OfxStatus viewParamGetValue(OfxParamHandle h, ...)
  {
    va_list ap;
    va_start(ap, h);
    const OfxStatus st = viewParamGetValues(ap);
    va_end(ap);
    return st;
  }
  OfxStatus viewParamGetValueAtTime(OfxParamHandle, OfxTime t, ...)
  {
    va_list ap;
    va_start(ap, t);
    const OfxStatus st = viewParamGetValues(ap);
    va_end(ap);
    return st;
  }
  OfxStatus viewPropSetInt(OfxPropertySetHandle, const char*, int, int) { return kOfxStatOK; }
  OfxStatus viewPropGetInt(OfxPropertySetHandle, const char*, int, int* v) { *v = 0; return kOfxStatOK; }
  OfxStatus viewPropGetDouble(OfxPropertySetHandle, const char*, int, double* v) { *v = 0.; return kOfxStatOK; }
  OfxStatus viewPropGetPointer(OfxPropertySetHandle, const char*, int, void** v) { *v = NULL; return kOfxStatOK; }
  OfxStatus viewPropGetString(OfxPropertySetHandle, const char* name, int, const char** v)
  {
    *v = std::strcmp(name, kOfxParamPropType) == 0 ? gViewType.c_str() : "";
    return kOfxStatOK;
  }
  OfxStatus viewPropGetDimension(OfxPropertySetHandle, const char*, int* n) { *n = 1; return kOfxStatOK; }

  // the constructors are protected; getParamType() too
  struct TestViewParamSetDescriptor : public OFX::ParamSetDescriptor {};
  struct TestViewParamSet : public OFX::ParamSet {
    using OFX::ParamSet::getParamType;
  };

  // the view params of the Nuke extension: a host that doesn't know them (paramDefine returns
  // kOfxStatErrUnknown, "if the type is unknown", or kOfxStatErrUnsupported) gives NULL and the
  // plug-in falls back to Int and Int2D params; other failures throw; on a host that has them, Int
  // and Int2D descriptors and instances of their own types, which the fallback code tells from the
  // Int and Int2D params with getParamType()
  void testViewParams()
  {
    OfxParameterSuiteV1 paramSuite = OfxParameterSuiteV1();
    paramSuite.paramDefine = viewParamDefine;
    paramSuite.paramGetHandle = viewParamGetHandle;
    paramSuite.paramGetPropertySet = viewParamGetPropertySet;
    paramSuite.paramGetValue = viewParamGetValue;
    paramSuite.paramGetValueAtTime = viewParamGetValueAtTime;
    OfxPropertySuiteV1 propSuite = OfxPropertySuiteV1();
    propSuite.propSetInt = viewPropSetInt;
    propSuite.propGetInt = viewPropGetInt;
    propSuite.propGetDouble = viewPropGetDouble;
    propSuite.propGetPointer = viewPropGetPointer;
    propSuite.propGetString = viewPropGetString;
    propSuite.propGetDimension = viewPropGetDimension;
    OfxParameterSuiteV1* savedParams = OFX::Private::gParamSuite;
    OfxPropertySuiteV1* savedProps = OFX::Private::gPropSuite;
    OFX::Private::gParamSuite = &paramSuite;
    OFX::Private::gPropSuite = &propSuite;

    // a host that doesn't know the types: NULL, no exception, and the fallback can be defined
    for (OfxStatus st : {kOfxStatErrUnknown, kOfxStatErrUnsupported}) {
      TestViewParamSetDescriptor desc;
      gViewDefineStatus = st;
      bool caught = false;
      OFX::ViewChooserParamDescriptor* chooser = NULL;
      OFX::ViewPairParamDescriptor* pair = NULL;
      try {
        chooser = desc.defineViewChooserParam("view");
        CHECK(gViewDefinedType == kFnOfxParamTypeViewChooser);
        pair = desc.defineViewPairParam("views");
        CHECK(gViewDefinedType == kFnOfxParamTypeViewPair);
      } catch (...) {
        caught = true;
      }
      CHECK(!caught && chooser == NULL && pair == NULL);
      CHECK(desc.getParamDescriptor("view") == NULL && desc.getParamDescriptor("views") == NULL);
      gViewDefineStatus = kOfxStatOK;
      OFX::IntParamDescriptor* fallback = desc.defineIntParam("view");
      CHECK(fallback != NULL && fallback->getType() == OFX::eIntParam && gViewDefinedType == kOfxParamTypeInteger);
    }

    // other failures throw, as for the other types
    {
      TestViewParamSetDescriptor desc;
      gViewDefineStatus = kOfxStatErrBadHandle;
      bool caught = false;
      try {
        desc.defineViewChooserParam("view");
      } catch (const OFX::Exception::Suite& e) {
        caught = e.status() == kOfxStatErrBadHandle;
      }
      CHECK(caught);
    }

    // a host that has them: Int and Int2D descriptors of their own types, fetched again by name
    {
      TestViewParamSetDescriptor desc;
      gViewDefineStatus = kOfxStatOK;
      OFX::ViewChooserParamDescriptor* chooser = desc.defineViewChooserParam("view");
      OFX::IntParamDescriptor* asInt = chooser;
      CHECK(chooser != NULL && asInt->getType() == OFX::eViewChooserParam);
      OFX::ViewPairParamDescriptor* pair = desc.defineViewPairParam("views");
      OFX::Int2DParamDescriptor* asInt2D = pair;
      CHECK(pair != NULL && asInt2D->getType() == OFX::eViewPairParam);
      CHECK(desc.fetchViewChooserParam("view") == chooser && desc.fetchViewPairParam("views") == pair);
      bool caught = false;
      try {
        desc.fetchIntParam("view"); // another type
      } catch (const OFX::Exception::TypeRequest&) {
        caught = true;
      }
      CHECK(caught);
      CHECK(std::strcmp(OFX::mapParamTypeEnumToString(OFX::eViewChooserParam), kFnOfxParamTypeViewChooser) == 0 &&
            std::strcmp(OFX::mapParamTypeEnumToString(OFX::eViewPairParam), kFnOfxParamTypeViewPair) == 0);
    }

    // the instances: the view params where the host has them, else the Int and Int2D params of the
    // fallback, told apart by getParamType() as ViewChooserParam's documentation says
    {
      TestViewParamSet set;
      gViewType = kFnOfxParamTypeViewChooser;
      gViewValues[0] = 2;
      CHECK(set.getParamType("view") == OFX::eViewChooserParam);
      OFX::IntParam* view = set.fetchViewChooserParam("view");
      CHECK(view != NULL && view->getType() == OFX::eViewChooserParam);
      CHECK(view->getValue() == 2 && view->getValueAtTime(1.) == 2);
      CHECK(set.getParam("view") == view);
      gViewType = kFnOfxParamTypeViewPair;
      gViewValues[0] = 1;
      gViewValues[1] = 3;
      CHECK(set.getParamType("views") == OFX::eViewPairParam);
      OFX::Int2DParam* views = set.fetchViewPairParam("views");
      CHECK(views != NULL && views->getType() == OFX::eViewPairParam);
      const OfxPointI v = views->getValue();
      CHECK(v.x == 1 && v.y == 3);
    }
    {
      TestViewParamSet set;
      gViewType = kOfxParamTypeInteger; // the fallback
      CHECK(set.getParamType("view") == OFX::eIntParam);
      bool caught = false;
      try {
        set.fetchViewChooserParam("view");
      } catch (const OFX::Exception::TypeRequest&) {
        caught = true;
      }
      CHECK(caught);
      gViewType = kOfxParamTypeInteger2D;
      CHECK(set.getParamType("views") == OFX::eInt2DParam);
      caught = false;
      try {
        set.fetchViewPairParam("views");
      } catch (const OFX::Exception::TypeRequest&) {
        caught = true;
      }
      CHECK(caught);
    }

    // Natron 2.5, which would crash in paramDefine (paramDefineOfUnknownTypeMayCrash()): NULL,
    // without calling it
    {
      const bool savedInit = OFX::gHostDescriptionHasInit;
      const OFX::ImageEffectHostDescription savedHost = OFX::gHostDescription;
      OFX::gHostDescriptionHasInit = true;
      OFX::gHostDescription.hostName = "fr.inria.Natron";
      OFX::gHostDescription.versionMajor = 2;
      OFX::gHostDescription.versionMinor = 5;
      TestViewParamSetDescriptor desc;
      gViewDefineStatus = kOfxStatOK;
      gViewDefinedType.clear();
      CHECK(desc.defineViewChooserParam("view") == NULL);
      CHECK(gViewDefinedType.empty());
      CHECK(desc.defineViewPairParam("views") == NULL);
      CHECK(gViewDefinedType.empty());
      // (defineBytesParam(): testDefineBytesParamOnNatron25(), regression/SupportLibraryRegressions.cpp)
      OFX::gHostDescription.versionMinor = 6; // Natron 2.6: paramDefine is called
      CHECK(desc.defineViewChooserParam("view") != NULL && gViewDefinedType == kFnOfxParamTypeViewChooser);
      OFX::gHostDescription = savedHost;
      OFX::gHostDescriptionHasInit = savedInit;
    }

    gViewDefineStatus = kOfxStatOK;
    OFX::Private::gParamSuite = savedParams;
    OFX::Private::gPropSuite = savedProps;
  }
#endif

  // the hosts on which defineBytesParam() and the view param define functions don't call
  // paramDefine: Natron before 2.6, which crashes on a type it doesn't know (its
  // OfxImageEffectDescriptor::paramDefine uses HostSupport's NULL descriptor), by name or, with the
  // Natron extension, by kNatronOfxHostIsNatron (Natron may give plug-ins another host name)
  void testParamDefineOfUnknownTypeMayCrash()
  {
    using OFX::Private::paramDefineOfUnknownTypeMayCrash;
    CHECK(!paramDefineOfUnknownTypeMayCrash(NULL));
    struct Case { const char* name; int major, minor; bool isNatron, mayCrash; };
    const Case cases[] = {
      { "fr.inria.Natron", 2, 5, false, true },
      { "fr.inria.Natron", 2, 4, false, true },
      { "fr.inria.Natron", 1, 9, false, true },
      { "fr.inria.Natron", 2, 6, false, false },
      { "fr.inria.Natron", 3, 0, false, false },
      { "uk.co.thefoundry.nuke", 2, 5, false, false },
      { "DaVinciResolve", 1, 0, false, false },
#ifdef OFX_EXTENSIONS_NATRON
      { "uk.co.thefoundry.nuke", 2, 5, true, true }, // Natron 2.5 with another host name
      { "uk.co.thefoundry.nuke", 2, 6, true, false },
#endif
    };
    for (const Case& c : cases) {
      OFX::ImageEffectHostDescription host;
      host.hostName = c.name;
      host.versionMajor = c.major;
      host.versionMinor = c.minor;
#ifdef OFX_EXTENSIONS_NATRON
      host.isNatron = c.isNatron;
#endif
      report(paramDefineOfUnknownTypeMayCrash(&host) == c.mayCrash, __FILE__, __LINE__,
             std::string(c.name) + " " + std::to_string(c.major) + "." + std::to_string(c.minor) +
             (c.isNatron ? " (kNatronOfxHostIsNatron)" : "") + (c.mayCrash ? ": may crash" : ": doesn't crash"));
    }
  }

} // namespace

int main()
{
  testEditBlock();
  testLazyRegistration();
  testEndSequenceRenderArguments(); // (after testLazyRegistration: its plug-in)
  testPropertyDefaults();
  testUseHostNativeOverlayHandle();
  testDefaultCoordinateSystem();
  testSequentialRender();
  testThreadSuiteWithoutFunctions();
  testMutexWithoutMutexFunctions();
  testThreadScope();
  testParamDefineOfUnknownTypeMayCrash();
#ifdef OFXS_SUPPORT_HAS_VIEW_PARAMS
  testViewParams();
#else
  std::printf("support-library-test: OFX_EXTENSIONS_NUKE is off, the view params not tested\n");
#endif
#ifdef OFX_EXTENSIONS_NATRON
  testClipSetLabels();
  testDecodeNativeOverlayHandle();
  testTransformEdges(); // (after testLazyRegistration: its plug-in)
#else
  std::printf("support-library-test: OFX_EXTENSIONS_NATRON is off, Clip::setLabels(), decodeNativeOverlayHandle() and the transform edges not tested\n");
#endif
  runRegressions();
  const char* kinds[2] = { "functional", "regression" };
  for (int k = 0; k < 2; ++k) {
    std::printf("support-library-test: %s: %d of %d checks passed\n", kinds[k], gChecks[k] - gFailures[k], gChecks[k].load());
  }
  const int failures = gFailures[0] + gFailures[1];
  if (failures) {
    std::printf("support-library-test: %d failed check(s)\n", failures);
    return 1;
  }
  std::printf("support-library-test: all checks passed\n");
  return 0;
}
