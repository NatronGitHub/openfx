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
  - setInterpType() on the integer, double and colour param descriptors of every dimension writes
    kOfxParamInterpType, and returns false, without an exception, on a host that rejects it
    (without the property, or refusing the value);
  - ImageEffectDescriptor::setSequentialRender(): the three values of
    kOfxImageEffectInstancePropSequentialRender, read back by getSequentialRender(), and the bool
    overload, another value as eSequentialRenderYes; a host without the property gives
    eSequentialRenderNo (#437); at compile time, setSequentialRender(int) doesn't compile on
    ImageEffectDescriptor and ImageEffect (it used to write 1 for 2), while bool and the enum do
    (week review 2026-12-06, openfx#395);
  - setGPUPreference() of ImageEffectDescriptor and ImageEffect (Natron's extension): the value is
    written, and whether the host took it is returned, without an exception on a host that lacks it;
  - OFX::EndSequenceRenderArguments' frameRange and frameStep, from the inArgs of
    kOfxImageEffectActionEndSequenceRender through a plug-in's entry point, or 0 if the host
    omits them (#443);
  - the arguments of the extensions that an OFX 1.4 host doesn't pass, through a plug-in's entry
    point: without them, a render gets view 0 and the colour plane (Nuke and Vegas views, Nuke
    planes), and the OpenGL context actions get NULL inArgs and outArgs (Natron's context data:
    contextAttached(false), contextDetached(NULL)); with them, the host's values (#601);
  - ImageEffect::getDefaultOutputClipComponents() follows each context's rules, as HostSupport's
    default clip preferences: the Source's components in the filter, paint and retimer contexts,
    the union of SourceFrom's and SourceTo's in the transition context, whatever the optional
    inputs; else the union of the connected inputs but the masks
    (https://github.com/NatronGitHub/openfx/pull/565); RGBA with no connected input, the Output
    fetched or not (https://github.com/NatronGitHub/openfx/issues/568);
  - ImageEffect::getDefaultBitdepth(), as HostSupport's default: the deepest depth of the
    connected inputs with chromatic components, the masks included, float with none, mapped to the
    nearest depth that the effect supports (half for float), the Output fetched or not (it gave
    none, https://github.com/NatronGitHub/openfx/pull/576);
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
  - ParamSetDescriptor::defineChoiceParamByID(), on a fake host: a StrChoice param exactly where
    the host has StrChoice params, restores a Choice param as a StrChoice
    (kNatronOfxParamHostPropRestoresChoiceAsStrChoice) and, for eChoiceAnimationYes, animates
    StrChoice params; else a Choice param; kOfxParamPropAnimates; the options, IDs, order, hints and
    default written in both types, and the errors (an ID appended twice, an unknown default ID,
    setAnimates(true) on a host without StrChoice animation); ChoiceParam's index API on a StrChoice
    param (a value that is none of the enums gives the default and, in all builds, one
    kOfxMessageLog message per param instance, without an exception if the host has no message
    suite or refuses the message (#514); an index out of range is kOfxStatErrValue, the options
    can't change), and the param set templates, which check the class
    of a param already defined or fetched (a StrChoice ChoiceParam isn't a StrChoiceParam);
  - the keyboard modifiers of the interact actions (kOfxInteractPropKeyModifiers, proposed for OFX 1.6): the
    host's value in the inArgs (its reserved bits masked) gives InteractArgs::keyModifiers and
    the state of ImageEffect::getKeyModifiers(), isShiftDown(), isControlDown(), isAltDown() and
    isMetaDown(), and of the same Interact helpers; without the property (kOfxStatErrUnknown),
    the state is tracked from the key symbols of the key actions, left and right keys apart, and
    kOfxInteractActionLoseFocus resets it; through the interact entry point, an overlay updates
    the effect's state while a parameter interact of the same effect tracks its own;
  - with OFX_EXTENSIONS_NATRON, OFX::Clip::setLabels() writes the label first, so that a host
    whose label write resets the short and long labels (ofxCore.h, kOfxPropLabel) keeps them;
  - with OFX_EXTENSIONS_NATRON, the edge handling of folded transforms
    (kNatronOfxImageEffectPropTransformEdges): the TransformArguments::transformEdges that
    getTransform() sets goes into the out args of kFnOfxImageEffectActionGetTransform only on a
    host with kNatronOfxImageEffectHostPropSupportsTransformEdges, and
    OFX::ImageBase::getTransformEdges() reads the image's value, none if absent, not valid or without
    a kFnOfxPropMatrix2D; a TransformArguments starts with transformEdges none (#495).

  The regression tests: a null action passed to the interact entry point; AutoMutexT's and
  EditBlock's destructors don't throw; define*Param() of an existing name with another type
  throws; setPixelAspectRatio() doesn't write the host's PAR again, nor another PAR in a host
  without multiple clip PARs; ParamDescriptor's interact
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
#include <cstdlib> // atoi
#include <cstring>
#include <iterator> // prev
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
#ifdef OFX_SUPPORTS_OPENGLRENDER
#include "ofxGPURender.h" // kOfxActionOpenGLContextAttached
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

  // A fake host for kOfxParamInterpType: it takes the property on every numeric param descriptor
  // (gInterpStatus kOfxStatOK), or rejects it with gInterpStatus: kOfxStatErrUnknown (an OFX 1.4
  // host, or one that has it only on 1D params and is asked on a 2D one), kOfxStatErrUnsupported,
  // or kOfxStatErrValue (a host that refuses the value); the last value taken is in gInterp
  OfxStatus gInterpStatus = kOfxStatOK;
  std::string gInterp;
  OfxStatus interpSetString(OfxPropertySetHandle, const char* name, int, const char* v)
  {
    if (std::string(name) != kOfxParamInterpType) {
      return kOfxStatErrUnknown;
    }
    if (gInterpStatus == kOfxStatOK) {
      gInterp = v;
    }
    return gInterpStatus;
  }
  OfxStatus interpSetDouble(OfxPropertySetHandle, const char*, int, double) { return kOfxStatOK; }

  // the constructors are protected
  struct TestIntDescriptor : public OFX::IntParamDescriptor {
    explicit TestIntDescriptor(OfxPropertySetHandle h) : OFX::IntParamDescriptor("p", h) {}
  };
  struct TestInt2DDescriptor : public OFX::Int2DParamDescriptor {
    explicit TestInt2DDescriptor(OfxPropertySetHandle h) : OFX::Int2DParamDescriptor("p", h) {}
  };
  struct TestInt3DDescriptor : public OFX::Int3DParamDescriptor {
    explicit TestInt3DDescriptor(OfxPropertySetHandle h) : OFX::Int3DParamDescriptor("p", h) {}
  };
  struct TestDoubleDescriptor : public OFX::DoubleParamDescriptor {
    explicit TestDoubleDescriptor(OfxPropertySetHandle h) : OFX::DoubleParamDescriptor("p", h) {}
  };
  struct TestDouble3DDescriptor : public OFX::Double3DParamDescriptor {
    explicit TestDouble3DDescriptor(OfxPropertySetHandle h) : OFX::Double3DParamDescriptor("p", h) {}
  };
  struct TestRGBDescriptor : public OFX::RGBParamDescriptor {
    explicit TestRGBDescriptor(OfxPropertySetHandle h) : OFX::RGBParamDescriptor("p", h) {}
  };
  struct TestRGBADescriptor : public OFX::RGBAParamDescriptor {
    explicit TestRGBADescriptor(OfxPropertySetHandle h) : OFX::RGBAParamDescriptor("p", h) {}
  };

  // setInterpType() on every integer, double and colour param descriptor, of any dimension: it
  // writes kOfxParamInterpType's value and returns true; on a host that rejects it (without the
  // property, or refusing the value) it returns false, without an exception, so the describe goes on
  template <class Descriptor>
  void checkSetInterpType(OfxPropertySetHandle h, const char* what)
  {
    Descriptor d(h);
    const struct { OFX::InterpTypeEnum e; const char* s; } values[] = {
      { OFX::eInterpTypeConstantStep, kOfxParamInterpTypeConstantStep },
      { OFX::eInterpTypeSmooth, kOfxParamInterpTypeSmooth },
      { OFX::eInterpTypeLinear, kOfxParamInterpTypeLinear },
    };
    gInterpStatus = kOfxStatOK;
    for (const auto& v : values) {
      gInterp.clear();
      report(d.setInterpType(v.e) && gInterp == v.s, __FILE__, __LINE__, std::string(what) + ": setInterpType(" + v.s + ")");
    }
    for (OfxStatus st : {kOfxStatErrUnknown, kOfxStatErrUnsupported, kOfxStatErrValue}) {
      gInterpStatus = st;
      gInterp.clear();
      bool caught = false;
      bool ok = true;
      try {
        ok = d.setInterpType(OFX::eInterpTypeConstantStep);
      } catch (...) {
        caught = true;
      }
      report(!caught && !ok && gInterp.empty(), __FILE__, __LINE__,
             std::string(what) + ": setInterpType() on a host that rejects it with " + OFX::mapStatusToString(st));
    }
    gInterpStatus = kOfxStatOK;
  }

  void testInterpType()
  {
    OfxPropertySuiteV1 suite = OfxPropertySuiteV1();
    suite.propSetInt = propSetInt; // the ones of testPropertyDefaults()
    suite.propGetInt = propGetInt;
    suite.propGetDouble = propGetDouble;
    suite.propSetDouble = interpSetDouble;
    suite.propSetString = interpSetString;
    suite.propGetString = recGetString;
    suite.propGetDimension = recGetDimension;
    OfxPropertySuiteV1* saved = OFX::Private::gPropSuite;
    OFX::Private::gPropSuite = &suite;
    gStrings.clear();
    int dummy = 0;
    OfxPropertySetHandle h = reinterpret_cast<OfxPropertySetHandle>(&dummy);
    checkSetInterpType<TestIntDescriptor>(h, "Integer");
    checkSetInterpType<TestInt2DDescriptor>(h, "Integer2D");
    checkSetInterpType<TestInt3DDescriptor>(h, "Integer3D");
    checkSetInterpType<TestDoubleDescriptor>(h, "Double");
    checkSetInterpType<TestDouble2DDescriptor>(h, "Double2D");
    checkSetInterpType<TestDouble3DDescriptor>(h, "Double3D");
    checkSetInterpType<TestRGBDescriptor>(h, "RGB");
    checkSetInterpType<TestRGBADescriptor>(h, "RGBA");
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

  // A fake host whose property sets are maps, by name: the effect instance (fakeEffect(): its
  // handle is its property set, which fakeGetPropertySet() gives), the inArgs and outArgs of an
  // action, a clip and an image. Getting a property it doesn't have gives kOfxStatErrUnknown;
  // setting one adds it. fakePropertySuite() is its property suite.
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
  OfxStatus fakeGetIntN(OfxPropertySetHandle h, const char* name, int count, int* v)
  {
    for (int i = 0; i < count; ++i) {
      const OfxStatus st = fakeGetInt(h, name, i, &v[i]);
      if (st != kOfxStatOK) {
        return st;
      }
    }
    return kOfxStatOK;
  }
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
  OfxPropertySuiteV1 fakePropertySuite()
  {
    OfxPropertySuiteV1 suite = OfxPropertySuiteV1();
    suite.propSetString = fakeSetString;
    suite.propSetInt = fakeSetInt;
    suite.propSetDoubleN = fakeSetDoubleN;
    suite.propSetPointer = fakeSetPointer;
    suite.propGetString = fakeGetString;
    suite.propGetInt = fakeGetInt;
    suite.propGetDouble = fakeGetDouble;
    suite.propGetDoubleN = fakeGetDoubleN;
    suite.propGetIntN = fakeGetIntN;
    suite.propGetPointer = fakeGetPointer;
    suite.propGetDimension = fakeGetDimension;
    return suite;
  }
  OfxImageEffectHandle fakeEffect(FakePropSet& p) { return reinterpret_cast<OfxImageEffectHandle>(&p); }
  OfxStatus fakeGetPropertySet(OfxImageEffectHandle effect, OfxPropertySetHandle* h)
  {
    *h = reinterpret_cast<OfxPropertySetHandle>(effect);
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

#ifdef OFX_EXTENSIONS_NATRON
  // ImageEffectDescriptor::setGPUPreference() and ImageEffect::setGPUPreference() write
  // kNatronOfxImageEffectPropGPUPreference (ofxNatron.h) and return whether the host took it. A
  // host that doesn't use it doesn't have the property: false, without an exception.
  OfxStatus gPreferenceStatus = kOfxStatOK;
  OfxStatus preferenceSetInt(OfxPropertySetHandle h, const char* name, int idx, int v)
  {
    const bool refused = gPreferenceStatus != kOfxStatOK && std::strcmp(name, kNatronOfxImageEffectPropGPUPreference) == 0;
    return refused ? gPreferenceStatus : fakeSetInt(h, name, idx, v);
  }
  template <class Effect> void checkGPUPreference(Effect& effect, FakePropSet& props)
  {
    std::map<std::string, std::vector<int>>& ints = props.ints;
    for (OFX::GPUPreferenceEnum v : {OFX::eGPUPreferenceAlone, OFX::eGPUPreferenceInChain, OFX::eGPUPreferenceCPU}) {
      for (OfxStatus st : {kOfxStatOK, kOfxStatErrUnknown, kOfxStatErrUnsupported}) {
        gPreferenceStatus = st;
        ints.erase(kNatronOfxImageEffectPropGPUPreference);
        bool caught = false, taken = false;
        try {
          taken = effect.setGPUPreference(v);
        } catch (...) {
          caught = true;
        }
        const auto it = ints.find(kNatronOfxImageEffectPropGPUPreference);
        CHECK(!caught && taken == (st == kOfxStatOK));
        CHECK(taken ? it != ints.end() && it->second == std::vector<int>{ int(v) } : it == ints.end());
      }
    }
    gPreferenceStatus = kOfxStatOK;
  }
  void testGPUPreference()
  {
    OfxPropertySuiteV1 propSuite = fakePropertySuite();
    propSuite.propSetInt = preferenceSetInt;
    OfxImageEffectSuiteV1 effectSuite = OfxImageEffectSuiteV1();
    effectSuite.getPropertySet = fakeGetPropertySet;
    effectSuite.getParamSet = seqGetParamSet;
    OfxPropertySuiteV1* savedProp = OFX::Private::gPropSuite;
    OfxImageEffectSuiteV1* savedEffect = OFX::Private::gEffectSuite;
    const bool savedHostInit = OFX::gHostDescriptionHasInit;
    OFX::Private::gPropSuite = &propSuite;
    OFX::Private::gEffectSuite = &effectSuite;
    OFX::gHostDescriptionHasInit = true; // (the instance's constructor reads the host description)
    {
      FakePropSet descProps, effectProps;
      OFX::ImageEffectDescriptor desc(fakeEffect(descProps));
      checkGPUPreference(desc, descProps);
      effectProps.strings[kOfxImageEffectPropContext] = { kOfxImageEffectContextFilter };
      EndSequenceEffect effect(fakeEffect(effectProps));
      checkGPUPreference(effect, effectProps);
    }
    OFX::gHostDescriptionHasInit = savedHostInit;
    OFX::Private::gPropSuite = savedProp;
    OFX::Private::gEffectSuite = savedEffect;
  }
#endif

  // #443: OFX::EndSequenceRenderArguments has the frameRange and frameStep of the inArgs, which
  // kOfxImageEffectActionEndSequenceRender has as BeginSequenceRender has them (ofxImageEffect.h:
  // "kOfxImageEffectPropFrameRange the range of frames (inclusive) that will be rendered",
  // "kOfxImageEffectPropFrameStep what is the step between frames"), so that a plug-in can match an
  // end to its begin. A host that omits them gives 0 to 0 and 0, without an exception: Support
  // didn't read them before. Through the entry point of testLazyRegistration's plug-in.
  void testEndSequenceRenderArguments()
  {
    OfxPropertySuiteV1 propSuite = fakePropertySuite();
    OfxImageEffectSuiteV1 effectSuite = OfxImageEffectSuiteV1();
    effectSuite.getPropertySet = fakeGetPropertySet;
    effectSuite.getParamSet = seqGetParamSet;
    OfxPropertySuiteV1* savedProp = OFX::Private::gPropSuite;
    OfxImageEffectSuiteV1* savedEffect = OFX::Private::gEffectSuite;
    const bool savedHostInit = OFX::gHostDescriptionHasInit;
    OFX::Private::gPropSuite = &propSuite;
    OFX::Private::gEffectSuite = &effectSuite;
    OFX::gHostDescriptionHasInit = true; // (the instance's constructor reads the host description)
    FakePropSet effectProps;
    effectProps.strings[kOfxImageEffectPropContext] = { kOfxImageEffectContextFilter };
    OfxPlugin* plugin = OfxGetPlugin(0);
    CHECK(plugin != nullptr);
    if (plugin) {
      OfxImageEffectHandle handle = fakeEffect(effectProps);
      EndSequenceEffect effect(handle);
      const struct { const char* what; bool hasRange; double min, max, step; } cases[] = {
        { "the host's range and step", true, 3., 7., 0.5 },
        { "a host without them", false, 0., 0., 0. },
      };
      for (const auto& c : cases) {
        FakePropSet inArgs;
        inArgs.doubles[kOfxImageEffectPropRenderScale] = { 1., 1. };
        inArgs.ints[kOfxPropIsInteractive] = { 0 };
        if (c.hasRange) {
          inArgs.doubles[kOfxImageEffectPropFrameRange] = { c.min, c.max };
          inArgs.doubles[kOfxImageEffectPropFrameStep] = { c.step };
        }
        effect.ended = false;
        effect.last.frameRange.min = effect.last.frameRange.max = effect.last.frameStep = -1.;
        const OfxStatus st = plugin->mainEntry(kOfxImageEffectActionEndSequenceRender, handle, fakeHandle(inArgs), nullptr);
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

  // an interact of a fake host: its handle is its property set, which fakeInteractGetPropertySet()
  // gives
  OfxStatus fakeInteractGetPropertySet(OfxInteractHandle interact, OfxPropertySetHandle* h)
  {
    *h = reinterpret_cast<OfxPropertySetHandle>(interact);
    return kOfxStatOK;
  }
  class KeyModifiersInteract : public OFX::OverlayInteract {
  public:
    explicit KeyModifiersInteract(OfxInteractHandle h) : OFX::OverlayInteract(h) {}
  };

  // interacts created through the Support dispatch, which record the keyboard modifiers of the
  // args of their last action
  int gLastKeyModifiers = -1;
  template <class BASE>
  class RecordModifiers : public BASE {
  public:
    using BASE::BASE;
    bool penDown(const OFX::PenArgs& args) override { gLastKeyModifiers = args.keyModifiers; return true; }
    bool keyDown(const OFX::KeyArgs& args) override { gLastKeyModifiers = args.keyModifiers; return true; }
    bool keyUp(const OFX::KeyArgs& args) override { gLastKeyModifiers = args.keyModifiers; return true; }
    void loseFocus(const OFX::FocusArgs& args) override { gLastKeyModifiers = args.keyModifiers; }
  };
  class DispatchOverlay : public RecordModifiers<OFX::OverlayInteract> {
  public:
    DispatchOverlay(OfxInteractHandle h, OFX::ImageEffect*) : RecordModifiers<OFX::OverlayInteract>(h) {}
  };
  class DispatchParamInteract : public RecordModifiers<OFX::ParamInteract> {
  public:
    DispatchParamInteract(OfxInteractHandle h, OFX::ImageEffect* e, const std::string&)
      : RecordModifiers<OFX::ParamInteract>(h, e) {}
  };
  class DispatchOverlayDescriptor
    : public OFX::DefaultEffectOverlayDescriptor<DispatchOverlayDescriptor, DispatchOverlay> {};
  class DispatchParamInteractDescriptor
    : public OFX::DefaultParamInteractDescriptor<DispatchParamInteractDescriptor, DispatchParamInteract> {};

  // The keyboard modifiers proposed for OFX 1.6 (kOfxInteractPropKeyModifiers, ofxInteract.h): "a plug-in must
  // check that status in each action and, if the property is missing, fall back to tracking the
  // modifier key symbols from the key actions it gets, and reset the tracked state on
  // kOfxInteractActionLoseFocus". The Support library reads the property and tracks the keys
  // without it: for the effect (Private::updateKeyModifiers(), which the interact dispatch calls
  // before each overlay action) and its overlays, and separately for each parameter interact
  // (Interact::getKeyModifiers()); InteractArgs has the host's value. The second part goes
  // through the interact entry point.
  void testKeyModifiers()
  {
    OfxPropertySuiteV1 propSuite = fakePropertySuite();
    OfxImageEffectSuiteV1 effectSuite = OfxImageEffectSuiteV1();
    effectSuite.getPropertySet = fakeGetPropertySet;
    effectSuite.getParamSet = seqGetParamSet;
    OfxInteractSuiteV1 interactSuite = OfxInteractSuiteV1();
    interactSuite.interactGetPropertySet = fakeInteractGetPropertySet;
    OfxPropertySuiteV1* savedProp = OFX::Private::gPropSuite;
    OfxImageEffectSuiteV1* savedEffect = OFX::Private::gEffectSuite;
    OfxInteractSuiteV1* savedInteract = OFX::Private::gInteractSuite;
    const bool savedHostInit = OFX::gHostDescriptionHasInit;
    OFX::Private::gPropSuite = &propSuite;
    OFX::Private::gEffectSuite = &effectSuite;
    OFX::Private::gInteractSuite = &interactSuite;
    OFX::gHostDescriptionHasInit = true; // (the instance's constructor reads the host description)
    {
      FakePropSet effectProps;
      effectProps.strings[kOfxImageEffectPropContext] = { kOfxImageEffectContextFilter };
      OfxImageEffectHandle handle = fakeEffect(effectProps);
      EndSequenceEffect effect(handle);
      FakePropSet interactProps;
      interactProps.pointers[kOfxPropEffectInstance] = handle;
      KeyModifiersInteract interact(reinterpret_cast<OfxInteractHandle>(&interactProps));

      // the inArgs of an interact action, with the modifiers if hostModifiers >= 0, and a key
      // symbol if keySym != 0
      auto action = [&](const char* name, int hostModifiers, int keySym) {
        FakePropSet inArgs;
        inArgs.doubles[kOfxPropTime] = { 0. };
        inArgs.doubles[kOfxImageEffectPropRenderScale] = { 1., 1. };
        if (hostModifiers >= 0) {
          inArgs.ints[kOfxInteractPropKeyModifiers] = { hostModifiers };
        }
        if (keySym != 0) {
          inArgs.ints[kOfxPropKeySym] = { keySym };
        }
        const OFX::PropertySet props(fakeHandle(inArgs));
        const bool hasModifiers = OFX::Private::updateKeyModifiers(effect, name, props);
        const OFX::InteractArgs args(props);
        report(hasModifiers == (hostModifiers >= 0) && args.hasKeyModifiers == (hostModifiers >= 0), __FILE__,
               __LINE__, std::string(name) + ": the host passes the modifiers or not");
        return args.keyModifiers;
      };
      // the state of the effect, through all its getters and the interact's
      auto state = [&](int expected, const char* what) {
        const bool effectOK = effect.getKeyModifiers() == expected &&
                              effect.isShiftDown() == ((expected & kOfxKeyModifierShift) != 0) &&
                              effect.isControlDown() == ((expected & kOfxKeyModifierControl) != 0) &&
                              effect.isAltDown() == ((expected & kOfxKeyModifierAlt) != 0) &&
                              effect.isMetaDown() == ((expected & kOfxKeyModifierMeta) != 0);
        const bool interactOK = interact.getKeyModifiers() == expected &&
                                interact.isShiftDown() == effect.isShiftDown() &&
                                interact.isControlDown() == effect.isControlDown() &&
                                interact.isAltDown() == effect.isAltDown() &&
                                interact.isMetaDown() == effect.isMetaDown();
        report(effectOK && interactOK, __FILE__, __LINE__, std::string(what) + ": the modifiers' state");
      };

      state(0, "before any action");
      // the host's value, without its reserved bits
      const int fromHost = action(kOfxInteractActionPenDown, kOfxKeyModifierShift | kOfxKeyModifierAlt | 0x30, 0);
      report(fromHost == (kOfxKeyModifierShift | kOfxKeyModifierAlt), __FILE__, __LINE__,
             "InteractArgs::keyModifiers: the host's value, masked");
      state(kOfxKeyModifierShift | kOfxKeyModifierAlt, "the host's value");
      // a host without the property: lose focus resets the state, the key actions set it
      action(kOfxInteractActionLoseFocus, -1, 0);
      state(0, "lose focus without the property");
      report(action(kOfxInteractActionKeyDown, -1, kOfxKey_Control_L) == 0, __FILE__, __LINE__,
             "InteractArgs::keyModifiers: 0 without the property");
      state(kOfxKeyModifierControl, "key down of Control_L");
      action(kOfxInteractActionKeyDown, -1, kOfxKey_Control_R);
      action(kOfxInteractActionKeyRepeat, -1, kOfxKey_Meta_R);
      state(kOfxKeyModifierControl | kOfxKeyModifierMeta, "key down of Control_R, key repeat of Meta_R");
      action(kOfxInteractActionKeyUp, -1, kOfxKey_Control_L);
      state(kOfxKeyModifierControl | kOfxKeyModifierMeta, "key up of Control_L, Control_R still down");
      action(kOfxInteractActionKeyUp, -1, kOfxKey_Control_R);
      action(kOfxInteractActionKeyDown, -1, kOfxKey_a); // not a modifier
      action(kOfxInteractActionPenMotion, -1, 0); // a pen action without the property keeps the state
      state(kOfxKeyModifierMeta, "key up of Control_R, a key and a pen motion");
      action(kOfxInteractActionLoseFocus, -1, 0);
      state(0, "lose focus without the property, after tracking");
    }
    // Through the dispatch (the interact entry point), an overlay interact and a parameter
    // interact of the same effect: the overlay updates the effect's state, the parameter interact
    // has its own (tracked from the key actions it gets, reset by its own lose focus), and each
    // action's args have the host's value, else that state.
    {
      FakePropSet effectProps;
      effectProps.strings[kOfxImageEffectPropContext] = { kOfxImageEffectContextFilter };
      OfxImageEffectHandle handle = fakeEffect(effectProps);
      EndSequenceEffect effect(handle);
      FakePropSet overlayProps;
      overlayProps.pointers[kOfxPropEffectInstance] = handle;
      FakePropSet paramProps;
      paramProps.pointers[kOfxPropEffectInstance] = handle;
      OfxPluginEntryPoint* overlayEntry = DispatchOverlayDescriptor().getMainEntry();
      OfxPluginEntryPoint* paramEntry = DispatchParamInteractDescriptor().getMainEntry();
      const void* overlay = &overlayProps;
      const void* param = &paramProps;
      report(overlayEntry(kOfxActionCreateInstance, overlay, nullptr, nullptr) == kOfxStatOK &&
             paramEntry(kOfxActionCreateInstance, param, nullptr, nullptr) == kOfxStatOK,
             __FILE__, __LINE__, "dispatch: create an overlay and a parameter interact");
      // send an action, with the modifiers if hostModifiers >= 0; the args' keyModifiers
      auto send = [&](OfxPluginEntryPoint* entry, const void* interact, const char* name, int hostModifiers,
                      int keySym) {
        FakePropSet inArgs;
        inArgs.doubles[kOfxPropTime] = { 0. };
        inArgs.doubles[kOfxImageEffectPropRenderScale] = { 1., 1. };
        inArgs.doubles[kOfxInteractPropPixelScale] = { 1., 1. };
        inArgs.doubles[kOfxInteractPropBackgroundColour] = { 0., 0., 0. };
        inArgs.doubles[kOfxInteractPropPenPosition] = { 0., 0. };
        inArgs.doubles[kOfxInteractPropPenPressure] = { 1. };
        inArgs.ints[kOfxPropKeySym] = { keySym };
        inArgs.strings[kOfxPropKeyString] = { "" };
        if (hostModifiers >= 0) {
          inArgs.ints[kOfxInteractPropKeyModifiers] = { hostModifiers };
        }
        gLastKeyModifiers = -1;
        const OfxStatus st = entry(name, interact, fakeHandle(inArgs), nullptr);
        return (st == kOfxStatOK || st == kOfxStatReplyDefault) ? gLastKeyModifiers : -2;
      };
      const int shift = kOfxKeyModifierShift;
      const int control = kOfxKeyModifierControl;
      // a host without the property
      report(send(overlayEntry, overlay, kOfxInteractActionKeyDown, -1, kOfxKey_Shift_L) == shift &&
             effect.getKeyModifiers() == shift, __FILE__, __LINE__,
             "dispatch, tracking: an overlay's key down of Shift_L sets the effect's state");
      report(send(paramEntry, param, kOfxInteractActionPenDown, -1, 0) == 0, __FILE__, __LINE__,
             "dispatch, tracking: a parameter interact doesn't read the overlay's state");
      report(send(paramEntry, param, kOfxInteractActionKeyDown, -1, kOfxKey_Control_L) == control &&
             effect.getKeyModifiers() == shift, __FILE__, __LINE__,
             "dispatch, tracking: a parameter interact tracks its own keys, not the effect's state");
      report(send(paramEntry, param, kOfxInteractActionLoseFocus, -1, 0) == 0 &&
             effect.getKeyModifiers() == shift, __FILE__, __LINE__,
             "dispatch, tracking: a parameter interact's lose focus resets only its own state");
      report(send(overlayEntry, overlay, kOfxInteractActionPenDown, -1, 0) == shift, __FILE__, __LINE__,
             "dispatch, tracking: an overlay's pen down gets the effect's state");
      report(send(overlayEntry, overlay, kOfxInteractActionLoseFocus, -1, 0) == 0 &&
             effect.getKeyModifiers() == 0, __FILE__, __LINE__,
             "dispatch, tracking: an overlay's lose focus resets the effect's state");
      // a host that passes the property
      report(send(paramEntry, param, kOfxInteractActionPenDown, kOfxKeyModifierAlt | 0x40, 0) == kOfxKeyModifierAlt &&
             effect.getKeyModifiers() == 0, __FILE__, __LINE__,
             "dispatch, host: a parameter interact gets the host's value, masked, and leaves the effect's state");
      report(send(overlayEntry, overlay, kOfxInteractActionKeyUp, kOfxKeyModifierMeta, kOfxKey_Shift_L) ==
             kOfxKeyModifierMeta && effect.getKeyModifiers() == kOfxKeyModifierMeta, __FILE__, __LINE__,
             "dispatch, host: an overlay gets the host's value, which sets the effect's state");
      report(overlayEntry(kOfxActionDestroyInstance, overlay, nullptr, nullptr) == kOfxStatOK &&
             paramEntry(kOfxActionDestroyInstance, param, nullptr, nullptr) == kOfxStatOK,
             __FILE__, __LINE__, "dispatch: destroy the interacts");
    }
    OFX::gHostDescriptionHasInit = savedHostInit;
    OFX::Private::gPropSuite = savedProp;
    OFX::Private::gEffectSuite = savedEffect;
    OFX::Private::gInteractSuite = savedInteract;
  }

  // an effect instance that keeps the arguments of its last render, and what its last
  // contextAttached and contextDetached got
  class ExtensionArgsEffect : public OFX::ImageEffect {
  public:
    explicit ExtensionArgsEffect(OfxImageEffectHandle h) : OFX::ImageEffect(h) {}
    void render(const OFX::RenderArguments& args) override { last = args; }
    void* contextAttached(bool createContextData) override
    {
      attached = createContextData ? 1 : 0;
      return &last; // (any data: the host passes it back only if it takes it)
    }
    void contextDetached(void* contextData) override { detached = contextData; }
    OFX::RenderArguments last = {};
    int attached = -1;
    void* detached = &attached;
  };

  // The arguments of the extensions that an OFX 1.4 host doesn't pass: the render's view and planes
  // (Nuke: kFnOfxImageEffectPropView, kOfxImageEffectPropRenderPlanes, "If empty, this can be
  // assumed that the plane kFnOfxImagePlaneColour should be rendered at least"), Vegas' render view
  // (kOfxImageEffectPropRenderView), and Natron's OpenGL context data
  // (kNatronOfxImageEffectPropOpenGLContextData), whose actions then get "inArgs is redundant and
  // set to NULL", "outArgs is redundant and set to NULL" (ofxGPURender.h). Without them a render
  // gets view 0 and the colour plane, contextAttached(false) and contextDetached(NULL), without an
  // exception; with them, the host's. Through the entry point of testLazyRegistration's plug-in.
  void testExtensionArgFallbacks()
  {
    OfxPropertySuiteV1 propSuite = fakePropertySuite();
    OfxImageEffectSuiteV1 effectSuite = OfxImageEffectSuiteV1();
    effectSuite.getPropertySet = fakeGetPropertySet;
    effectSuite.getParamSet = seqGetParamSet;
    OfxPropertySuiteV1* savedProp = OFX::Private::gPropSuite;
    OfxImageEffectSuiteV1* savedEffect = OFX::Private::gEffectSuite;
    const bool savedHostInit = OFX::gHostDescriptionHasInit;
    OFX::Private::gPropSuite = &propSuite;
    OFX::Private::gEffectSuite = &effectSuite;
    OFX::gHostDescriptionHasInit = true;
    FakePropSet effectProps;
    effectProps.strings[kOfxImageEffectPropContext] = { kOfxImageEffectContextFilter };
    OfxPlugin* plugin = OfxGetPlugin(0);
    CHECK(plugin != nullptr);
    if (plugin) {
      OfxImageEffectHandle handle = fakeEffect(effectProps);
      ExtensionArgsEffect effect(handle);
      for (bool extensions : { false, true }) {
        const std::string what = extensions ? "a host with the extensions: " : "an OFX 1.4 host: ";
        FakePropSet inArgs;
        inArgs.doubles[kOfxPropTime] = { 0. };
        inArgs.doubles[kOfxImageEffectPropRenderScale] = { 1., 1. };
        inArgs.ints[kOfxImageEffectPropRenderWindow] = { 0, 0, 8, 8 };
        inArgs.strings[kOfxImageEffectPropFieldToRender] = { kOfxImageFieldNone };
        if (extensions) {
#ifdef OFX_EXTENSIONS_NUKE
          inArgs.ints[kFnOfxImageEffectPropView] = { 1 };
          inArgs.strings[kOfxImageEffectPropRenderPlanes] = { kFnOfxImagePlaneBackwardMotionVector };
#endif
#ifdef OFX_EXTENSIONS_VEGAS
          inArgs.ints[kOfxImageEffectPropRenderView] = { 1 };
#endif
        }
        effect.last = OFX::RenderArguments();
        const OfxStatus st = plugin->mainEntry(kOfxImageEffectActionRender, handle, fakeHandle(inArgs), nullptr);
        CHECK(st == kOfxStatOK);
#if defined(OFX_EXTENSIONS_VEGAS) || defined(OFX_EXTENSIONS_NUKE)
        report(effect.last.renderView == (extensions ? 1 : 0), __FILE__, __LINE__, what + "the render view");
#endif
#ifdef OFX_EXTENSIONS_NUKE
        const std::list<std::string> planes = { extensions ? kFnOfxImagePlaneBackwardMotionVector : kFnOfxImagePlaneColour };
        report(effect.last.planes == planes, __FILE__, __LINE__, what + "the render planes");
#endif
#ifdef OFX_SUPPORTS_OPENGLRENDER
        FakePropSet glArgs;
# ifdef OFX_EXTENSIONS_NATRON
        void* data = &effect;
        glArgs.pointers[kNatronOfxImageEffectPropOpenGLContextData] = nullptr;
        // (a host with the extension: a context data property, in which the plug-in puts its data)
        const bool natron = extensions;
# else
        void* data = nullptr;
        const bool natron = false;
# endif
        OfxPropertySetHandle args = natron ? fakeHandle(glArgs) : nullptr;
        effect.attached = -1;
        const OfxStatus attached = plugin->mainEntry(kOfxActionOpenGLContextAttached, handle, nullptr, args);
        report((attached == kOfxStatOK || attached == kOfxStatReplyDefault) && effect.attached == (natron ? 1 : 0),
               __FILE__, __LINE__, what + "contextAttached(" + (natron ? "true" : "false") + ")");
# ifdef OFX_EXTENSIONS_NATRON
        if (natron) {
          report(glArgs.pointers[kNatronOfxImageEffectPropOpenGLContextData] == &effect.last, __FILE__, __LINE__,
                 what + "contextAttached's data in the outArgs");
          glArgs.pointers[kNatronOfxImageEffectPropOpenGLContextData] = data;
        }
# endif
        const OfxStatus detached = plugin->mainEntry(kOfxActionOpenGLContextDetached, handle, args, nullptr);
        report((detached == kOfxStatOK || detached == kOfxStatReplyDefault) && effect.detached == (natron ? data : nullptr),
               __FILE__, __LINE__, what + "contextDetached(" + (natron ? "the inArgs' data" : "NULL") + ")");
#endif
      }
    }
    OFX::gHostDescriptionHasInit = savedHostInit;
    OFX::Private::gPropSuite = savedProp;
    OFX::Private::gEffectSuite = savedEffect;
  }

  // the clips of the fake effect instance of testDefaultOutputClipComponents(), by name: a clip's
  // handle is its property set
  std::map<std::string, FakePropSet>* gFakeClips = nullptr;
  OfxStatus fakeClipGetHandle(OfxImageEffectHandle, const char* name, OfxImageClipHandle* clip, OfxPropertySetHandle* props)
  {
    auto it = gFakeClips->find(name);
    if (it == gFakeClips->end()) {
      return kOfxStatErrBadIndex;
    }
    *props = fakeHandle(it->second);
    *clip = reinterpret_cast<OfxImageClipHandle>(*props);
    return kOfxStatOK;
  }

  // an effect instance that fetches clips and gives its default output components and depth
  class DefaultComponentsEffect : public OFX::ImageEffect {
  public:
    explicit DefaultComponentsEffect(OfxImageEffectHandle h) : OFX::ImageEffect(h) {}
    void render(const OFX::RenderArguments&) override {}
    using OFX::ImageEffect::getDefaultOutputClipComponents;
    using OFX::ImageEffect::getDefaultBitdepth;
  };

  // https://github.com/NatronGitHub/openfx/pull/565: ImageEffect::getDefaultOutputClipComponents() follows the context rules
  // of ofxImageEffectContexts.rst, as HostSupport's default clip preferences do (0b0d874d): filter,
  // "a plugin cannot change the component type of the *Output* clip, it will always be the same as
  // the *Source* clip"; paint and retimer, "the component type of *Source* and *Output* will always
  // be the same"; transition, "the component types of the "SourceFrom", "SourceTo" and *Output*
  // clips will always be the same" (their union). An optional input doesn't change the Output's
  // components there; the general context, a mandated input not connected or not fetched keep the
  // union of the connected inputs but the masks. Each clip's components are mapped to those it
  // supports, the Output's last, as HostSupport's ClipInstance::findSupportedComp() does (an RGB
  // input of a clip without RGB is RGBA, else Alpha; a clip that supports a single component of
  // none of these gets it). With no connected input, RGBA ("otherwise RGBA if there are no inputs",
  // ofxClipPreferences.rst), as HostSupport, even if the plug-in hasn't fetched the Output (before
  // https://github.com/NatronGitHub/openfx/issues/568, none).
  void testDefaultOutputClipComponents()
  {
    OfxPropertySuiteV1 propSuite = fakePropertySuite();
    OfxImageEffectSuiteV1 effectSuite = OfxImageEffectSuiteV1();
    effectSuite.getPropertySet = fakeGetPropertySet;
    effectSuite.getParamSet = seqGetParamSet;
    effectSuite.clipGetHandle = fakeClipGetHandle;
    OfxPropertySuiteV1* savedProp = OFX::Private::gPropSuite;
    OfxImageEffectSuiteV1* savedEffect = OFX::Private::gEffectSuite;
    const bool savedHostInit = OFX::gHostDescriptionHasInit;
    OFX::Private::gPropSuite = &propSuite;
    OFX::Private::gEffectSuite = &effectSuite;
    OFX::gHostDescriptionHasInit = true; // (the instance's constructor reads the host description)

    const char* const A = kOfxImageComponentAlpha;
    const char* const RGB = kOfxImageComponentRGB;
    const char* const RGBA = kOfxImageComponentRGBA;
    const std::vector<std::string> all = { RGBA, RGB, A };
    // a clip: its name, its unmapped components (nullptr: not connected), the components it
    // supports (empty: all) and whether it is a mask
    struct ClipCase { const char* name; const char* comps; std::vector<std::string> supported; bool isMask; };
    struct Case {
      const char* what;
      const char* context;
      std::vector<ClipCase> inputs; // fetched, in this order
      std::vector<std::string> outputSupported; // empty: all
      OFX::PixelComponentEnum expected;
      bool fetchOutput = true; // false: the plug-in hasn't fetched the Output clip
    };
    const Case cases[] = {
      { "filter, an RGB Source and an RGBA optional input", kOfxImageEffectContextFilter,
        { { "Source", RGB, {}, false }, { "Extra", RGBA, {}, false } }, {}, OFX::ePixelComponentRGB },
      { "filter, an Alpha Source and an RGB optional input", kOfxImageEffectContextFilter,
        { { "Source", A, {}, false }, { "Extra", RGB, {}, false } }, {}, OFX::ePixelComponentAlpha },
      { "filter, an RGB Source that supports only RGBA", kOfxImageEffectContextFilter,
        { { "Source", RGB, { RGBA, A }, false }, { "Extra", A, {}, false } }, {}, OFX::ePixelComponentRGBA },
      { "filter, an RGB Source, an Output that supports only RGBA and Alpha", kOfxImageEffectContextFilter,
        { { "Source", RGB, {}, false } }, { RGBA, A }, OFX::ePixelComponentRGBA },
      { "filter, the Source not connected: the union", kOfxImageEffectContextFilter,
        { { "Source", nullptr, {}, false }, { "Extra", RGB, {}, false } }, {}, OFX::ePixelComponentRGB },
      { "filter, the Source not fetched: the union", kOfxImageEffectContextFilter,
        { { "A", A, {}, false }, { "B", RGB, {}, false } }, {}, OFX::ePixelComponentRGBA },
      { "paint, an RGB Source, an Alpha Brush and an RGBA optional input", kOfxImageEffectContextPaint,
        { { "Source", RGB, {}, false }, { "Brush", A, { A }, false }, { "Extra", RGBA, {}, false } }, {},
        OFX::ePixelComponentRGB },
      { "retimer, an Alpha Source and an RGBA optional input", kOfxImageEffectContextRetimer,
        { { "Source", A, {}, false }, { "Extra", RGBA, {}, false } }, {}, OFX::ePixelComponentAlpha },
      { "transition, an RGB SourceFrom and SourceTo and an Alpha optional input", kOfxImageEffectContextTransition,
        { { "SourceFrom", RGB, {}, false }, { "SourceTo", RGB, {}, false }, { "Extra", A, {}, false } }, {},
        OFX::ePixelComponentRGB },
      { "transition, an Alpha SourceFrom and an RGB SourceTo: their union", kOfxImageEffectContextTransition,
        { { "SourceFrom", A, {}, false }, { "SourceTo", RGB, {}, false } }, {}, OFX::ePixelComponentRGBA },
      { "transition, only an Alpha SourceTo connected", kOfxImageEffectContextTransition,
        { { "SourceFrom", nullptr, {}, false }, { "SourceTo", A, {}, false }, { "Extra", RGB, {}, false } }, {},
        OFX::ePixelComponentAlpha },
      { "general, an RGB Source and an Alpha optional input: the union", kOfxImageEffectContextGeneral,
        { { "Source", RGB, {}, false }, { "Extra", A, {}, false } }, {}, OFX::ePixelComponentRGBA },
      { "general, an RGB Source and an Alpha mask", kOfxImageEffectContextGeneral,
        { { "Source", RGB, {}, false }, { "Mask", A, {}, true } }, {}, OFX::ePixelComponentRGB },
      { "general, nothing connected", kOfxImageEffectContextGeneral,
        { { "Source", nullptr, {}, false } }, {}, OFX::ePixelComponentRGBA },
      { "general, nothing connected, the Output not fetched", kOfxImageEffectContextGeneral,
        { { "Source", nullptr, {}, false } }, {}, OFX::ePixelComponentRGBA, false },
      { "generator, no input, the Output not fetched", kOfxImageEffectContextGenerator,
        {}, {}, OFX::ePixelComponentRGBA, false },
      { "general, an RGBA Source, an Output that supports a single custom component", kOfxImageEffectContextGeneral,
        { { "Source", RGBA, {}, false } }, { "com.example.CustomComponent" }, OFX::ePixelComponentCustom },
    };
    for (const Case& c : cases) {
      std::map<std::string, FakePropSet> clips;
      gFakeClips = &clips;
      for (const ClipCase& in : c.inputs) {
        FakePropSet& p = clips[in.name];
        p.ints[kOfxImageClipPropConnected] = { in.comps ? 1 : 0 };
        p.strings[kOfxImageClipPropUnmappedComponents] = { in.comps ? in.comps : kOfxImageComponentNone };
        p.strings[kOfxImageEffectPropSupportedComponents] = in.supported.empty() ? all : in.supported;
        p.ints[kOfxImageClipPropIsMask] = { in.isMask ? 1 : 0 };
      }
      clips[kOfxImageEffectOutputClipName].strings[kOfxImageEffectPropSupportedComponents] =
        c.outputSupported.empty() ? all : c.outputSupported;
      FakePropSet effectProps;
      effectProps.strings[kOfxImageEffectPropContext] = { c.context };
      OFX::PixelComponentEnum got = OFX::ePixelComponentNone;
      bool caught = false;
      try {
        DefaultComponentsEffect effect(fakeEffect(effectProps));
        if (c.fetchOutput) {
          effect.fetchClip(kOfxImageEffectOutputClipName);
        }
        for (const ClipCase& in : c.inputs) {
          effect.fetchClip(in.name);
        }
        got = effect.getDefaultOutputClipComponents();
      } catch (...) {
        caught = true;
      }
      report(!caught && got == c.expected, __FILE__, __LINE__,
             std::string(c.what) + ": " + std::to_string(static_cast<int>(got)) + ", expected " +
             std::to_string(static_cast<int>(c.expected)));
    }
    gFakeClips = nullptr;

    OFX::gHostDescriptionHasInit = savedHostInit;
    OFX::Private::gPropSuite = savedProp;
    OFX::Private::gEffectSuite = savedEffect;
  }

  // ImageEffect::getDefaultBitdepth(), as HostSupport's default clip preferences: the deepest
  // unmapped depth of the connected inputs with chromatic components (the masks included; not an
  // input with a custom component type, which HostSupport passes through), float with none
  // connected, mapped to the nearest of the effect's kOfxImageEffectPropSupportedPixelDepths (half
  // for float before short and byte; only depths that the host description lists too, if it lists
  // any; unmapped if the instance has no such property). Before
  // https://github.com/NatronGitHub/openfx/pull/576, it read the depths that the input clips support
  // (a property they don't have: it threw), mapped the Output's depth with its components (none), and
  // gave none without a fetched Output.
  void testDefaultBitdepth()
  {
    OfxPropertySuiteV1 propSuite = fakePropertySuite();
    OfxImageEffectSuiteV1 effectSuite = OfxImageEffectSuiteV1();
    effectSuite.getPropertySet = fakeGetPropertySet;
    effectSuite.getParamSet = seqGetParamSet;
    effectSuite.clipGetHandle = fakeClipGetHandle;
    OfxPropertySuiteV1* savedProp = OFX::Private::gPropSuite;
    OfxImageEffectSuiteV1* savedEffect = OFX::Private::gEffectSuite;
    const bool savedHostInit = OFX::gHostDescriptionHasInit;
    OFX::Private::gPropSuite = &propSuite;
    OFX::Private::gEffectSuite = &effectSuite;
    OFX::gHostDescriptionHasInit = true; // (the instance's constructor reads the host description)

    const std::vector<std::string> all = { kOfxBitDepthByte, kOfxBitDepthShort, kOfxBitDepthHalf, kOfxBitDepthFloat };
    // an input: its name, its unmapped depth (nullptr: not connected), and its unmapped components,
    // which it supports (nullptr: RGBA)
    struct Input { const char* name; const char* depth; const char* comps = nullptr; };
    struct Case {
      const char* what;
      std::vector<Input> inputs; // fetched
      bool hasSupported; // the instance has kOfxImageEffectPropSupportedPixelDepths
      std::vector<std::string> supported;
      bool fetchOutput;
      OFX::BitDepthEnum expected;
      std::vector<OFX::BitDepthEnum> hostDepths = {}; // the host's supported depths (none: no restriction)
    };
    const std::vector<OFX::BitDepthEnum> hostDemoDepths = { OFX::eBitDepthUByte, OFX::eBitDepthUShort, OFX::eBitDepthFloat };
    const Case cases[] = {
      { "a byte Source and a short mask: the deepest", { { "Source", kOfxBitDepthByte }, { "Mask", kOfxBitDepthShort } },
        true, all, true, OFX::eBitDepthUShort },
      { "a short Source, the effect supports byte and float", { { "Source", kOfxBitDepthShort } },
        true, { kOfxBitDepthByte, kOfxBitDepthFloat }, true, OFX::eBitDepthFloat },
      { "a short Source, the Output not fetched", { { "Source", kOfxBitDepthShort } },
        true, all, false, OFX::eBitDepthUShort },
      { "nothing connected, the Output not fetched: float", { { "Source", nullptr } },
        true, all, false, OFX::eBitDepthFloat },
      { "nothing connected, the effect supports only byte", { { "Source", nullptr } },
        true, { kOfxBitDepthByte }, true, OFX::eBitDepthUByte },
      { "a half Source, an instance without the supported depths: unmapped", { { "Source", kOfxBitDepthHalf } },
        false, {}, true, OFX::eBitDepthHalf },
      { "a float Source, the effect supports byte and half: half", { { "Source", kOfxBitDepthFloat } },
        true, { kOfxBitDepthByte, kOfxBitDepthHalf }, true, OFX::eBitDepthHalf },
      { "a byte Source, the effect supports half and float: half", { { "Source", kOfxBitDepthByte } },
        true, { kOfxBitDepthHalf, kOfxBitDepthFloat }, true, OFX::eBitDepthHalf },
      { "a byte Source and a float input with custom components: the Source's", { { "Source", kOfxBitDepthByte },
        { "Custom", kOfxBitDepthFloat, "com.example.CustomComponent" } }, true, all, true, OFX::eBitDepthUByte },
      { "a float Source, the effect supports half and short, a host with half: half", { { "Source", kOfxBitDepthFloat } },
        true, { kOfxBitDepthHalf, kOfxBitDepthShort }, true, OFX::eBitDepthHalf,
        { OFX::eBitDepthUByte, OFX::eBitDepthUShort, OFX::eBitDepthHalf, OFX::eBitDepthFloat } },
      { "a float Source, the effect supports half and short, a host without half (hostDemo's): short",
        { { "Source", kOfxBitDepthFloat } }, true, { kOfxBitDepthHalf, kOfxBitDepthShort }, true, OFX::eBitDepthUShort,
        hostDemoDepths },
      { "a byte Source, the effect supports half and float, a host without half: float", { { "Source", kOfxBitDepthByte } },
        true, { kOfxBitDepthHalf, kOfxBitDepthFloat }, true, OFX::eBitDepthFloat, hostDemoDepths },
    };
    const OFX::ImageEffectHostDescription::PixelDepthArray savedHostDepths = OFX::gHostDescription._supportedPixelDepths;
    for (const Case& c : cases) {
      OFX::gHostDescription._supportedPixelDepths = c.hostDepths;
      std::map<std::string, FakePropSet> clips;
      gFakeClips = &clips;
      for (const Input& in : c.inputs) {
        FakePropSet& p = clips[in.name];
        p.ints[kOfxImageClipPropConnected] = { in.depth ? 1 : 0 };
        p.strings[kOfxImageClipPropUnmappedPixelDepth] = { in.depth ? in.depth : kOfxBitDepthNone };
        p.strings[kOfxImageClipPropUnmappedComponents] = { in.comps ? in.comps : kOfxImageComponentRGBA };
        p.strings[kOfxImageEffectPropSupportedComponents] = { in.comps ? in.comps : kOfxImageComponentRGBA };
      }
      // (the Output's components, which the old code read as depths)
      clips[kOfxImageEffectOutputClipName].strings[kOfxImageEffectPropSupportedComponents] = { kOfxImageComponentRGBA };
      FakePropSet effectProps;
      effectProps.strings[kOfxImageEffectPropContext] = { kOfxImageEffectContextGeneral };
      if (c.hasSupported) {
        effectProps.strings[kOfxImageEffectPropSupportedPixelDepths] = c.supported;
      }
      OFX::BitDepthEnum got = OFX::eBitDepthNone;
      bool caught = false;
      try {
        DefaultComponentsEffect effect(fakeEffect(effectProps));
        if (c.fetchOutput) {
          effect.fetchClip(kOfxImageEffectOutputClipName);
        }
        for (const Input& in : c.inputs) {
          effect.fetchClip(in.name);
        }
        got = effect.getDefaultBitdepth();
      } catch (...) {
        caught = true;
      }
      report(!caught && got == c.expected, __FILE__, __LINE__,
             std::string(c.what) + ": " + (caught ? std::string("exception") : std::to_string(static_cast<int>(got))) +
             ", expected " + std::to_string(static_cast<int>(c.expected)));
    }
    OFX::gHostDescription._supportedPixelDepths = savedHostDepths;
    gFakeClips = nullptr;

    OFX::gHostDescriptionHasInit = savedHostInit;
    OFX::Private::gPropSuite = savedProp;
    OFX::Private::gEffectSuite = savedEffect;
  }

#ifdef OFX_EXTENSIONS_NATRON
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
    OfxPropertySuiteV1 propSuite = fakePropertySuite();
    OfxImageEffectSuiteV1 effectSuite = OfxImageEffectSuiteV1();
    effectSuite.getPropertySet = fakeGetPropertySet;
    effectSuite.getParamSet = seqGetParamSet;
    OfxPropertySuiteV1* savedProp = OFX::Private::gPropSuite;
    OfxImageEffectSuiteV1* savedEffect = OFX::Private::gEffectSuite;
    const bool savedHostInit = OFX::gHostDescriptionHasInit;
    const bool savedSupports = OFX::gHostDescription.supportsTransformEdges;
    OFX::Private::gPropSuite = &propSuite;
    OFX::Private::gEffectSuite = &effectSuite;
    OFX::gHostDescriptionHasInit = true; // (the instance's constructor reads the host description)
    FakePropSet effectProps;
    effectProps.strings[kOfxImageEffectPropContext] = { kOfxImageEffectContextFilter };
    OfxPlugin* plugin = OfxGetPlugin(0);
    CHECK(plugin != nullptr);
    if (plugin) {
      FakePropSet clipProps;
      OfxImageEffectHandle handle = fakeEffect(effectProps);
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

  // A fake host for the choice params of defineChoiceParamByID(): params of a type and a name, each
  // with its properties, which exist only if the host has them (a set of another one is
  // kOfxStatErrUnknown, as a host without that property), all stored as strings; its value, and its
  // keys. A StrChoice param's paramSetValue of a string that is none of its enums is kOfxStatErrValue
  // (as HostSupport); a project load sets FakeParam::value directly.
  struct ChoiceFakeParam {
    std::string type;
    std::map<std::string, std::vector<std::string>> props;
    std::string value;
    std::map<double, std::string> keys;
  };
  std::map<std::string, ChoiceFakeParam> gChoiceParams;
  bool gChoiceNatronEnums = true;   // Choice params have kOfxParamPropChoiceEnum (the Natron extension)
  bool gChoiceLabelOption = false;  // choice params have kOfxParamPropChoiceLabelOption (the TuttleOFX extension)

  ChoiceFakeParam& choiceParam(OfxPropertySetHandle h) { return *reinterpret_cast<ChoiceFakeParam*>(h); }
  bool choiceHas(OfxPropertySetHandle h, const char* name) { return choiceParam(h).props.count(name) != 0; }
  OfxStatus choiceSet(OfxPropertySetHandle h, const char* name, int idx, const std::string& v)
  {
    if (!choiceHas(h, name)) {
      return kOfxStatErrUnknown;
    }
    std::vector<std::string>& values = choiceParam(h).props[name];
    if (idx >= (int)values.size()) {
      values.resize(idx + 1);
    }
    values[idx] = v;
    return kOfxStatOK;
  }
  OfxStatus choiceGet(OfxPropertySetHandle h, const char* name, int idx, const std::string** v)
  {
    if (!choiceHas(h, name)) {
      return kOfxStatErrUnknown;
    }
    const std::vector<std::string>& values = choiceParam(h).props[name];
    if (idx < 0 || idx >= (int)values.size()) {
      return kOfxStatErrBadIndex;
    }
    *v = &values[idx];
    return kOfxStatOK;
  }
  OfxStatus choiceSetString(OfxPropertySetHandle h, const char* name, int idx, const char* v) { return choiceSet(h, name, idx, v); }
  OfxStatus choiceSetInt(OfxPropertySetHandle h, const char* name, int idx, int v) { return choiceSet(h, name, idx, std::to_string(v)); }
  OfxStatus choiceSetStringN(OfxPropertySetHandle h, const char* name, int count, const char* const* v)
  {
    if (!choiceHas(h, name)) {
      return kOfxStatErrUnknown;
    }
    choiceParam(h).props[name].assign(v, v + count);
    return kOfxStatOK;
  }
  OfxStatus choiceGetString(OfxPropertySetHandle h, const char* name, int idx, const char** v)
  {
    const std::string* s = nullptr;
    const OfxStatus st = choiceGet(h, name, idx, &s);
    if (st == kOfxStatOK) {
      *v = s->c_str();
    }
    return st;
  }
  OfxStatus choiceGetInt(OfxPropertySetHandle h, const char* name, int idx, int* v)
  {
    const std::string* s = nullptr;
    const OfxStatus st = choiceGet(h, name, idx, &s);
    if (st == kOfxStatOK) {
      *v = std::atoi(s->c_str());
    }
    return st;
  }
  OfxStatus choiceGetStringN(OfxPropertySetHandle h, const char* name, int count, const char** v)
  {
    for (int i = 0; i < count; ++i) {
      const OfxStatus st = choiceGetString(h, name, i, &v[i]);
      if (st != kOfxStatOK) {
        return st;
      }
    }
    return kOfxStatOK;
  }
  OfxStatus choiceGetDimension(OfxPropertySetHandle h, const char* name, int* n)
  {
    if (!choiceHas(h, name)) {
      return kOfxStatErrUnknown;
    }
    *n = (int)choiceParam(h).props[name].size();
    return kOfxStatOK;
  }
  OfxStatus choiceReset(OfxPropertySetHandle h, const char* name)
  {
    if (!choiceHas(h, name)) {
      return kOfxStatErrUnknown;
    }
    choiceParam(h).props[name].clear();
    return kOfxStatOK;
  }

  // a new param, with the properties that the host has for its type ("-1": kOfxParamPropAnimates
  // not written by the plug-in)
  ChoiceFakeParam& choiceNewParam(const std::string& name, const std::string& type)
  {
    ChoiceFakeParam& p = gChoiceParams[name];
    p = ChoiceFakeParam();
    p.type = type;
    p.props[kOfxParamPropType] = { type };
    p.props[kOfxParamPropHint] = { "" };
    p.props[kOfxParamPropAnimates] = { "-1" };
    const bool str = type == kOfxParamTypeStrChoice;
    p.props[kOfxParamPropDefault] = { str ? "" : "0" };
    if (type == kOfxParamTypeChoice || str) {
      p.props[kOfxParamPropChoiceOption];
      p.props[kOfxParamPropChoiceOrder];
      if (str || gChoiceNatronEnums) {
        p.props[kOfxParamPropChoiceEnum];
      }
#ifdef OFX_EXTENSIONS_TUTTLE
      if (gChoiceLabelOption) {
        p.props[kOfxParamPropChoiceLabelOption];
      }
#endif
#ifdef OFX_EXTENSIONS_NATRON
      p.props[kNatronOfxParamPropChoiceCascading] = { "0" };
      if (!str) {
        p.props[kNatronOfxParamPropChoiceKeepsMissingOption] = { "0" };
      }
#endif
    }
    return p;
  }
  OfxStatus choiceParamDefine(OfxParamSetHandle, const char* type, const char* name, OfxPropertySetHandle* props)
  {
    *props = reinterpret_cast<OfxPropertySetHandle>(&choiceNewParam(name, type));
    return kOfxStatOK;
  }
  OfxStatus choiceParamGetHandle(OfxParamSetHandle, const char* name, OfxParamHandle* h, OfxPropertySetHandle* props)
  {
    std::map<std::string, ChoiceFakeParam>::iterator it = gChoiceParams.find(name);
    if (it == gChoiceParams.end()) {
      return kOfxStatErrUnknown;
    }
    *h = reinterpret_cast<OfxParamHandle>(&it->second);
    if (props) {
      *props = reinterpret_cast<OfxPropertySetHandle>(&it->second);
    }
    return kOfxStatOK;
  }
  OfxStatus choiceParamGetPropertySet(OfxParamHandle h, OfxPropertySetHandle* props)
  {
    *props = reinterpret_cast<OfxPropertySetHandle>(h);
    return kOfxStatOK;
  }
  ChoiceFakeParam& choiceParam(OfxParamHandle h) { return *reinterpret_cast<ChoiceFakeParam*>(h); }
  // a char** for a StrChoice param, an int* for a Choice param
  OfxStatus choiceGetValue(ChoiceFakeParam& p, const double* t, va_list ap)
  {
    // at a time, with keys: the key at or before it (a choice doesn't interpolate), else the first
    const std::string* v = &p.value;
    if (t && !p.keys.empty()) {
      auto it = p.keys.upper_bound(*t);
      v = it == p.keys.begin() ? &it->second : &std::prev(it)->second;
    }
    if (p.type == kOfxParamTypeStrChoice) {
      *va_arg(ap, char**) = const_cast<char*>(v->c_str());
    } else {
      *va_arg(ap, int*) = std::atoi(v->c_str());
    }
    return kOfxStatOK;
  }
  OfxStatus choiceSetValue(ChoiceFakeParam& p, double* t, va_list ap)
  {
    std::string v;
    if (p.type == kOfxParamTypeStrChoice) {
      v = va_arg(ap, const char*);
      const std::vector<std::string>& enums = p.props[kOfxParamPropChoiceEnum];
      if (std::find(enums.begin(), enums.end(), v) == enums.end()) {
        return kOfxStatErrValue;
      }
    } else {
      v = std::to_string(va_arg(ap, int));
    }
    (t ? p.keys[*t] : p.value) = v;
    return kOfxStatOK;
  }
  OfxStatus choiceParamGetValue(OfxParamHandle h, ...)
  {
    va_list ap;
    va_start(ap, h);
    const OfxStatus st = choiceGetValue(choiceParam(h), nullptr, ap);
    va_end(ap);
    return st;
  }
  OfxStatus choiceParamGetValueAtTime(OfxParamHandle h, OfxTime t, ...)
  {
    va_list ap;
    va_start(ap, t);
    const double time = t;
    const OfxStatus st = choiceGetValue(choiceParam(h), &time, ap);
    va_end(ap);
    return st;
  }
  OfxStatus choiceParamSetValue(OfxParamHandle h, ...)
  {
    va_list ap;
    va_start(ap, h);
    const OfxStatus st = choiceSetValue(choiceParam(h), nullptr, ap);
    va_end(ap);
    return st;
  }
  OfxStatus choiceParamSetValueAtTime(OfxParamHandle h, OfxTime t, ...)
  {
    va_list ap;
    va_start(ap, t);
    double time = t;
    const OfxStatus st = choiceSetValue(choiceParam(h), &time, ap);
    va_end(ap);
    return st;
  }

  // a message suite that records the kOfxMessageLog messages, and returns gChoiceMessageReply
  struct ChoiceLogMessage {
    void* handle;
    std::string text;
  };
  std::vector<ChoiceLogMessage> gChoiceLogMessages;
  OfxStatus gChoiceMessageReply = kOfxStatOK;
  OfxStatus choiceMessage(void* handle, const char* type, const char*, const char* format, ...)
  {
    if (std::strcmp(type, kOfxMessageLog) == 0) {
      char buf[1024];
      va_list ap;
      va_start(ap, format);
      std::vsnprintf(buf, sizeof buf, format, ap);
      va_end(ap);
      gChoiceLogMessages.push_back({ handle, buf });
    }
    return gChoiceMessageReply;
  }

  // the constructors are protected
  struct ChoiceTestParamSetDescriptor : public OFX::ParamSetDescriptor {};
  struct ChoiceTestParamSet : public OFX::ParamSet {};

  std::string choiceProp(const std::string& param, const char* name, int idx = 0)
  {
    const std::vector<std::string>& v = gChoiceParams[param].props[name];
    return idx < (int)v.size() ? v[idx] : "<none>";
  }
  std::vector<std::string> choiceProps(const std::string& param, const char* name)
  {
    return gChoiceParams[param].props[name];
  }

  template <class E, class F> bool throws(F f)
  {
    try {
      f();
    } catch (const E&) {
      return true;
    } catch (...) {
      return false;
    }
    return false;
  }

  /// defineChoiceParamByID(): a StrChoice param exactly on a host with
  /// kOfxParamHostPropSupportsStrChoice, kNatronOfxParamHostPropRestoresChoiceAsStrChoice and, for
  /// eChoiceAnimationYes, kOfxParamHostPropSupportsStrChoiceAnimation; else today's Choice param. Its
  /// descriptor writes the same options, enums (the IDs) and default in both types; the instance's
  /// ChoiceParam reads and writes a StrChoice value as an index. And the param set templates check
  /// the class, not only the type (a ChoiceParam of a StrChoice param isn't a StrChoiceParam).
  void testChoiceParamByID()
  {
    OfxParameterSuiteV1 paramSuite = OfxParameterSuiteV1();
    paramSuite.paramDefine = choiceParamDefine;
    paramSuite.paramGetHandle = choiceParamGetHandle;
    paramSuite.paramGetPropertySet = choiceParamGetPropertySet;
    paramSuite.paramGetValue = choiceParamGetValue;
    paramSuite.paramGetValueAtTime = choiceParamGetValueAtTime;
    paramSuite.paramSetValue = choiceParamSetValue;
    paramSuite.paramSetValueAtTime = choiceParamSetValueAtTime;
    OfxPropertySuiteV1 propSuite = OfxPropertySuiteV1();
    propSuite.propSetString = choiceSetString;
    propSuite.propSetInt = choiceSetInt;
    propSuite.propSetStringN = choiceSetStringN;
    propSuite.propGetString = choiceGetString;
    propSuite.propGetInt = choiceGetInt;
    propSuite.propGetStringN = choiceGetStringN;
    propSuite.propGetDimension = choiceGetDimension;
    propSuite.propReset = choiceReset;
    // the suites, the host description and the fake params are restored however this test ends
    struct Restore {
      OfxParameterSuiteV1* params = OFX::Private::gParamSuite;
      OfxPropertySuiteV1* props = OFX::Private::gPropSuite;
      OfxMessageSuiteV1* messages = OFX::Private::gMessageSuite;
      bool init = OFX::gHostDescriptionHasInit;
      OFX::ImageEffectHostDescription host = OFX::gHostDescription;
      Restore() = default;
      Restore(const Restore&) = delete;
      Restore& operator=(const Restore&) = delete;
      ~Restore()
      {
        gChoiceParams.clear();
        gChoiceLabelOption = false;
        gChoiceLogMessages.clear();
        gChoiceMessageReply = kOfxStatOK;
        OFX::gHostDescription = host;
        OFX::gHostDescriptionHasInit = init;
        OFX::Private::gParamSuite = params;
        OFX::Private::gPropSuite = props;
        OFX::Private::gMessageSuite = messages;
      }
    } restore;
    OfxMessageSuiteV1 messageSuite = OfxMessageSuiteV1();
    messageSuite.message = choiceMessage;
    OFX::Private::gParamSuite = &paramSuite;
    OFX::Private::gPropSuite = &propSuite;
    OFX::Private::gMessageSuite = &messageSuite;
    OFX::gHostDescriptionHasInit = true;
    auto setHost = [](bool strChoice, bool strChoiceAnimation, bool restores) {
      OFX::gHostDescription.supportsStrChoice = strChoice;
      OFX::gHostDescription.supportsStrChoiceAnimation = strChoiceAnimation;
      OFX::gHostDescription.restoresChoiceAsStrChoice = restores;
    };

    // the decision table, and kOfxParamPropAnimates: always written on a StrChoice param (0 for
    // eChoiceAnimationHostDefault, the spec's default for choice types), only for No and Yes on a
    // Choice param ("-1": the host's default)
    const OFX::ChoiceAnimationEnum animations[] = { OFX::eChoiceAnimationHostDefault, OFX::eChoiceAnimationNo, OFX::eChoiceAnimationYes };
    for (int strChoice = 0; strChoice < 2; ++strChoice) {
      for (int strAnim = 0; strAnim < 2; ++strAnim) {
        for (int restores = 0; restores < 2; ++restores) {
          for (OFX::ChoiceAnimationEnum a : animations) {
            setHost(strChoice, strAnim, restores);
            ChoiceTestParamSetDescriptor desc;
            OFX::ChoiceParamDescriptor* p = desc.defineChoiceParamByID("p", a);
            const bool expectStr = strChoice && restores && (a != OFX::eChoiceAnimationYes || strAnim);
            const std::string animates = choiceProp("p", kOfxParamPropAnimates);
            const std::string expectAnimates =
              a == OFX::eChoiceAnimationYes ? "1" : a == OFX::eChoiceAnimationNo ? "0" :
              expectStr ? "0" : "-1";
            report(p != nullptr && p->isStrChoice() == expectStr &&
                   gChoiceParams["p"].type == (expectStr ? kOfxParamTypeStrChoice : kOfxParamTypeChoice) &&
                   animates == expectAnimates, __FILE__, __LINE__,
                   "defineChoiceParamByID(" + std::to_string(int(a)) + ") with StrChoice " + std::to_string(strChoice) +
                   ", StrChoiceAnimation " + std::to_string(strAnim) + ", RestoresChoiceAsStrChoice " +
                   std::to_string(restores) + ": " + (expectStr ? "StrChoice" : "Choice") + ", animates " + expectAnimates +
                   " (got " + gChoiceParams["p"].type + ", " + animates + ")");
            CHECK(desc.fetchChoiceParam("p") == p);
          }
        }
      }
    }
    {
      // no host description: a Choice param
      OFX::gHostDescriptionHasInit = false;
      ChoiceTestParamSetDescriptor desc;
      CHECK(!desc.defineChoiceParamByID("p", OFX::eChoiceAnimationHostDefault)->isStrChoice());
      OFX::gHostDescriptionHasInit = true;
    }

    // the options in both types: the enum is the ID (the name, else the label), the order is
    // written, a hint goes to kOfxParamPropChoiceLabelOption where the host has it, else to the hint
    for (int str = 0; str < 2; ++str) {
      for (int labelOption = 0; labelOption < 2; ++labelOption) {
        setHost(true, true, str);
        gChoiceLabelOption = labelOption;
        ChoiceTestParamSetDescriptor desc;
        OFX::ChoiceParamDescriptor* p = desc.defineChoiceParamByID("p", OFX::eChoiceAnimationNo);
        p->setDefault(2); // not appended yet: unset, written when it is (StrChoice)
        CHECK(choiceProp("p", kOfxParamPropDefault) == (str ? "<none>" : "2"));
        p->appendOption("A", "", "a", 1);
        p->appendOption("B", "the b", "", 0);
        CHECK(choiceProp("p", kOfxParamPropDefault) == (str ? "<none>" : "2"));
        p->appendOption("C", "", "c", 2);
        CHECK(p->getNOptions() == 3);
        CHECK(choiceProps("p", kOfxParamPropChoiceOption) == std::vector<std::string>({ "A", "B", "C" }));
        CHECK(choiceProps("p", kOfxParamPropChoiceOrder) == std::vector<std::string>({ "1", "0", "2" }));
#ifdef OFX_EXTENSIONS_NATRON
        const bool enums = true; // (where the host has them, as gChoiceNatronEnums)
#else
        const bool enums = str != 0; // (a Choice param's enums are the Natron extension)
#endif
        if (enums) {
          CHECK(choiceProps("p", kOfxParamPropChoiceEnum) == std::vector<std::string>({ "a", "B", "c" }));
        }
        CHECK(choiceProp("p", kOfxParamPropDefault) == (str ? "c" : "2"));
#ifdef OFX_EXTENSIONS_TUTTLE
        if (labelOption) {
          CHECK(choiceProp("p", kOfxParamPropChoiceLabelOption, 1) == "the b" && choiceProp("p", kOfxParamPropHint).empty());
        } else
#endif
        {
          CHECK(choiceProp("p", kOfxParamPropHint) == "B: the b");
        }
        p->setDefaultID("B");
        CHECK(choiceProp("p", kOfxParamPropDefault) == (str ? "B" : "1"));
        p->setDefault(0);
        CHECK(choiceProp("p", kOfxParamPropDefault) == (str ? "a" : "0"));
        // the errors, in both types: an ID appended twice, an unknown default ID, a negative default
        CHECK(throws<std::invalid_argument>([p] { p->appendOption("A again", "", "a"); }));
        CHECK(throws<std::invalid_argument>([p] { p->appendOption("B"); }));
        CHECK(p->getNOptions() == 3);
        CHECK(throws<std::invalid_argument>([p] { p->setDefaultID("b"); }));
        CHECK(throws<std::invalid_argument>([p] { p->setDefault(-1); }));
        CHECK(choiceProp("p", kOfxParamPropDefault) == (str ? "a" : "0"));
#ifdef OFX_EXTENSIONS_NATRON
        p->setCascading(true); // (HostSupport has it on StrChoice params too)
        CHECK(choiceProp("p", kNatronOfxParamPropChoiceCascading) == "1");
        // a Choice param property only: on a StrChoice param, the host's kOfxStatErrUnknown doesn't throw
        p->setKeepsMissingOption(true);
        CHECK(choiceProp("p", kNatronOfxParamPropChoiceKeepsMissingOption) == (str ? "<none>" : "1"));
#endif
      }
    }
    gChoiceLabelOption = false;
    {
      // defineChoiceParam(): duplicate IDs are left as they were
      ChoiceTestParamSetDescriptor desc;
      OFX::ChoiceParamDescriptor* p = desc.defineChoiceParam("old");
      p->appendOption("A");
      CHECK(!throws<std::exception>([p] { p->appendOption("A"); }));
      CHECK(!p->isStrChoice() && p->getNOptions() == 2);
      p->setDefaultID("A"); // (the first)
      CHECK(choiceProp("old", kOfxParamPropDefault) == "0");
    }

    // the descriptor's resetOptions(), in both types: the IDs as appendOption() makes them, and the
    // default stays an index, the ID of that option whenever it exists (else unset)
    for (int str = 0; str < 2; ++str) {
      setHost(true, true, str);
      ChoiceTestParamSetDescriptor desc;
      OFX::ChoiceParamDescriptor* p = desc.defineChoiceParamByID("p", OFX::eChoiceAnimationNo);
      CHECK(p->isStrChoice() == (str != 0));
#ifdef OFX_EXTENSIONS_NATRON
      const bool enums = true;
#else
      const bool enums = str != 0;
#endif
      p->appendOption("A");
      p->appendOption("B");
      p->appendOption("C");
      p->setDefault(1);
      CHECK(choiceProp("p", kOfxParamPropDefault) == (str ? "B" : "1"));
      p->resetOptions({ "X", "Y", "Z" });
      CHECK(choiceProps("p", kOfxParamPropChoiceOption) == std::vector<std::string>({ "X", "Y", "Z" }));
      if (enums) {
        CHECK(choiceProps("p", kOfxParamPropChoiceEnum) == std::vector<std::string>({ "X", "Y", "Z" }));
      }
      CHECK(choiceProp("p", kOfxParamPropDefault) == (str ? "Y" : "1"));
      p->resetOptions({ "X", "Y" }, std::vector<std::string>(), { "x", "" }); // (an empty enum: the label)
      if (enums) {
        CHECK(choiceProps("p", kOfxParamPropChoiceEnum) == std::vector<std::string>({ "x", "Y" }));
      }
      CHECK(choiceProp("p", kOfxParamPropDefault) == (str ? "Y" : "1"));
      p->setDefaultID("x");
      CHECK(choiceProp("p", kOfxParamPropDefault) == (str ? "x" : "0"));
      p->setDefault(1);
      p->resetOptions({ "X" }); // no option 1: unset
      CHECK(choiceProp("p", kOfxParamPropDefault) == (str ? "<none>" : "1"));
      p->resetOptions();
      CHECK(p->getNOptions() == 0 && choiceProp("p", kOfxParamPropDefault) == (str ? "<none>" : "1"));
      p->appendOption("P");
      p->appendOption("Q");
      CHECK(choiceProp("p", kOfxParamPropDefault) == (str ? "Q" : "1"));
      CHECK(throws<std::invalid_argument>([p] { p->resetOptions({ "R", "R" }); }));
    }

    // the param set descriptor's templates check the class: a StrChoice ChoiceParamDescriptor isn't
    // a StrChoiceParamDescriptor, in all builds (before, a C-style cast of the wrong class)
    {
      setHost(true, true, true);
      ChoiceTestParamSetDescriptor desc;
      desc.defineChoiceParamByID("p", OFX::eChoiceAnimationNo);
      CHECK(throws<OFX::Exception::TypeRequest>([&desc] { desc.defineStrChoiceParam("p"); }));
      setHost(true, false, true); // (eChoiceAnimationYes: a Choice param now)
      CHECK(throws<OFX::Exception::TypeRequest>([&desc] { desc.defineChoiceParamByID("p", OFX::eChoiceAnimationYes); }));
      desc.defineStrChoiceParam("s");
      CHECK(throws<OFX::Exception::TypeRequest>([&desc] { desc.defineChoiceParamByID("s", OFX::eChoiceAnimationNo); }));
      CHECK(throws<OFX::Exception::TypeRequest>([&desc] { desc.fetchChoiceParam("s"); }));
    }

    // the instance: a StrChoice param, read and written by index
    gChoiceParams.clear();
    {
      ChoiceFakeParam& s = choiceNewParam("s", kOfxParamTypeStrChoice);
      s.props[kOfxParamPropChoiceOption] = { "A", "B", "C" };
      s.props[kOfxParamPropChoiceEnum] = { "a", "b", "c" };
      s.props[kOfxParamPropDefault] = { "b" };
      s.value = "c";
      ChoiceFakeParam& c = choiceNewParam("c", kOfxParamTypeChoice);
      c.props[kOfxParamPropChoiceOption] = { "A", "B" };
      c.value = "1";
      choiceNewParam("i", kOfxParamTypeInteger);
    }
    {
      ChoiceTestParamSet set;
      OFX::ChoiceParam* s = set.fetchChoiceParam("s");
      CHECK(s != nullptr && s->isStrChoice() && set.fetchChoiceParam("s") == s);
      CHECK(s->getValue() == 2 && s->getValueAtTime(1.) == 2);
      CHECK(set.getParam("s") == s);
      int d = -1;
      s->getDefault(d);
      CHECK(d == 1);
      // a project's value that is none of the enums: the default, and one kOfxMessageLog message per
      // param instance, in all builds (#514), on a NULL handle: this param set is no ImageEffect
      CHECK(gChoiceLogMessages.empty());
      gChoiceParams["s"].value = "removed";
      CHECK(s->getValue() == 1);
      CHECK(gChoiceLogMessages.size() == 1 && gChoiceLogMessages[0].handle == nullptr &&
            gChoiceLogMessages[0].text ==
              "StrChoice param 's': its value \"removed\" is none of its enums, read as option 1 (the default)");
      gChoiceParams["s"].props[kOfxParamPropDefault] = { "neither" }; // (and a default that is none: the first)
      CHECK(s->getValue() == 0);
      CHECK(gChoiceLogMessages.size() == 1); // (once)
      s->getDefault(d);
      CHECK(d == 0);
      s->setDefault(2);
      CHECK(choiceProp("s", kOfxParamPropDefault) == "c");
      s->setValue(0);
      CHECK(gChoiceParams["s"].value == "a");
      s->setValueAtTime(3., 1);
      CHECK(gChoiceParams["s"].keys.count(3.) && gChoiceParams["s"].keys[3.] == "b");
      bool caught = false;
      try {
        s->setValue(3);
      } catch (const OFX::Exception::Suite& e) {
        caught = e.status() == kOfxStatErrValue;
      }
      CHECK(caught && gChoiceParams["s"].value == "a");
      CHECK(throws<OFX::Exception::Suite>([s] { s->setValueAtTime(1., -1); }));
      std::string v;
      s->getOption(1, v);
      CHECK(s->getNOptions() == 3 && v == "B");
      s->getEnum(2, v);
      CHECK(v == "c");
      std::vector<std::string> options, names;
      s->getOptions(&options, nullptr, &names);
      CHECK(options.size() == 3 && names == std::vector<std::string>({ "a", "b", "c" }));
      // the options can't change after describe
      CHECK(throws<std::logic_error>([s] { s->appendOption("D"); }));
      CHECK(throws<std::logic_error>([s] { s->appendOption("D", "", "d", 3); }));
      s->setOption(0, "AA"); // (a label: allowed)
      CHECK(choiceProp("s", kOfxParamPropChoiceOption, 0) == "AA" && choiceProp("s", kOfxParamPropChoiceEnum, 0) == "a");
      CHECK(throws<std::logic_error>([s] { s->resetOptions(); }));
#ifdef OFX_EXTENSIONS_NATRON
      CHECK(throws<std::logic_error>([s] { s->setEnum(0, "aa"); }));
#endif
      CHECK(choiceProps("s", kOfxParamPropChoiceOption).size() == 3);
      // the ParamSet templates check the class: a ChoiceParam isn't a StrChoiceParam; getParam()
      // gives the param fetched, whatever its class
      CHECK(throws<OFX::Exception::TypeRequest>([&set] { set.fetchStrChoiceParam("s"); }));
      CHECK(set.getParam("s") == s);

      // an animated StrChoice param, with keys at two times: the index of each
      gChoiceParams["s"].keys.clear();
      s->setValueAtTime(0., 2);
      s->setValueAtTime(10., 0);
      CHECK(s->getValueAtTime(0.) == 2 && s->getValueAtTime(5.) == 2 && s->getValueAtTime(10.) == 0 &&
            s->getValueAtTime(20.) == 0);

      // a Choice param: as before
      OFX::ChoiceParam* c = set.fetchChoiceParam("c");
      CHECK(c != nullptr && !c->isStrChoice() && c->getValue() == 1);
      c->setValue(0);
      CHECK(gChoiceParams["c"].value == "0");
      c->appendOption("C");
      CHECK(c->getNOptions() == 3);
      // another type
      CHECK(throws<OFX::Exception::TypeRequest>([&set] { set.fetchChoiceParam("i"); }));
    }
    {
      // another instance of the param (another param set) reports once too; a host that returns
      // kOfxStatReplyDefault or an error, whose message suite has no message function, or that has
      // no message suite gives the default without an exception
      gChoiceLogMessages.clear();
      gChoiceParams["s"].props[kOfxParamPropDefault] = { "a" };
      gChoiceParams["s"].value = "100%"; // (a '%' in the value is written as is)
      const OfxStatus replies[] = { kOfxStatReplyDefault, kOfxStatFailed };
      for (OfxStatus reply : replies) {
        gChoiceMessageReply = reply;
        ChoiceTestParamSet set;
        OFX::ChoiceParam* s = set.fetchChoiceParam("s");
        CHECK(s->getValue() == 0 && s->getValue() == 0);
      }
      CHECK(gChoiceLogMessages.size() == 2 &&
            gChoiceLogMessages[1].text ==
              "StrChoice param 's': its value \"100%\" is none of its enums, read as option 0 (the default)");
      gChoiceMessageReply = kOfxStatOK;
      messageSuite.message = nullptr;
      {
        ChoiceTestParamSet set;
        CHECK(set.fetchChoiceParam("s")->getValue() == 0);
      }
      OFX::Private::gMessageSuite = nullptr;
      {
        ChoiceTestParamSet set;
        CHECK(set.fetchChoiceParam("s")->getValue() == 0);
      }
      CHECK(gChoiceLogMessages.size() == 2);
      OFX::Private::gMessageSuite = &messageSuite;
    }
    {
      // a StrChoice param fetched as a StrChoiceParam first isn't a ChoiceParam
      ChoiceTestParamSet set;
      CHECK(set.fetchStrChoiceParam("s") != nullptr);
      CHECK(throws<OFX::Exception::TypeRequest>([&set] { set.fetchChoiceParam("s"); }));
    }
  }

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
  testExtensionArgFallbacks(); // (after testLazyRegistration: its plug-in)
  testKeyModifiers();
  testDefaultOutputClipComponents();
  testDefaultBitdepth();
  testPropertyDefaults();
  testUseHostNativeOverlayHandle();
  testDefaultCoordinateSystem();
  testInterpType();
  testSequentialRender();
  testThreadSuiteWithoutFunctions();
  testMutexWithoutMutexFunctions();
  testThreadScope();
  testParamDefineOfUnknownTypeMayCrash();
  testChoiceParamByID();
#ifdef OFXS_SUPPORT_HAS_VIEW_PARAMS
  testViewParams();
#else
  std::printf("support-library-test: OFX_EXTENSIONS_NUKE is off, the view params not tested\n");
#endif
#ifdef OFX_EXTENSIONS_NATRON
  testClipSetLabels();
  testGPUPreference();
  testTransformEdges(); // (after testLazyRegistration: its plug-in)
#else
  std::printf("support-library-test: OFX_EXTENSIONS_NATRON is off, Clip::setLabels(), setGPUPreference() and the transform edges not tested\n");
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
