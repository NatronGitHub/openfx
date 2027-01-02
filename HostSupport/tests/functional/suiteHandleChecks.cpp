// Copyright OpenFX and contributors to the OpenFX project.
// SPDX-License-Identifier: BSD-3-Clause

////////////////////////////////////////////////////////////////////////////////
/// suiteHandleChecks: unit checks of HostSupport on hostDemo's host classes. This file has the
/// functional checks: the contracts of the OFX suites (their handle and argument checks, the
/// statuses of the spec) and of HostSupport's API (property and param behaviour, the image effect
/// inArgs, GPURenderScope). The regression checks, each for a fixed bug, are in
/// ../regression/suiteHandleRegressions.cpp, linked into the same program, and print
/// "suiteHandleChecks: regression: ..." when they fail. Each check*() function says what it checks,
/// why, and its issue, PR or spec section.
/// The checks of an effect instance need Support/Plugins/Invert in OFX_PLUGIN_PATH; without it
/// they are skipped, unless OFXH_REQUIRE=1 (CI), which makes them fail.
/// Run by ctest (cpp-suiteHandleChecks, cmake/OpenFXTests.cmake) and by the Makefile build
/// (.github/scripts/make-build-test.sh); exits with 1 if a check fails.

#include <algorithm>
#include <climits>
#include <cmath> // std::fabs
#include <cstdio>
#include <cstdint>
#include <cstring>
#include <list>
#include <memory>
#include <set>
#include <stdexcept>
#include <string>
#include <vector>
#include <atomic>
#include <thread>

#include "ofxCore.h"
#include "ofxParam.h"
#include "ofxProgress.h"
#include "ofxTimeLine.h"
#include "ofxMemory.h"
#include "ofxMessage.h"

#include "ofxhPropertySuite.h"
#include "ofxhParam.h"
#include "ofxhImageEffect.h"
#include "ofxhMemory.h"
#include "hostDemoHostDescriptor.h"

// the interact and draw suites, and an effect instance of a plug-in found in OFX_PLUGIN_PATH
#include <cstdlib>
#include <limits>
#include <map>
#include "ofxInteract.h"
#include "ofxDrawSuite.h"
#include "ofxhInteract.h"
#include "ofxhPluginCache.h"
#include "ofxhImageEffectAPI.h"
#include "hostDemoEffectInstance.h"
#include "hostDemoClipInstance.h"
#include "ofxGPURender.h"
#include "ofxColour.h"
#include <iostream>
#include <sstream>
#include <stdexcept>

#include "suiteHandleChecks.h"
#include "../../src/gpu/ofxhGPUPool.h"  // (internal, header only: checkBufferPool())
#include "ofxParametricParam.h"
#ifdef OFX_HOSTSUPPORT_PARAMETRIC_EXAMPLE
#include "ofxhParametricParam.h"
#include "ofxhParametricParamExample.h"
#endif

using namespace OFX::Host;
using namespace SuiteHandleChecks;

namespace {

  class TestChoice : public Param::ChoiceInstance {
  public:
    TestChoice(Param::Descriptor &d, Param::SetInstance *s) : Param::ChoiceInstance(d, s) {}
    virtual OfxStatus get(int &v) { v = 0; return kOfxStatOK; }
    virtual OfxStatus get(OfxTime, int &v) { v = 0; return kOfxStatOK; }
    virtual OfxStatus set(int) { return kOfxStatOK; }
    virtual OfxStatus set(OfxTime, int) { return kOfxStatOK; }
  };

  /// an RGBA instance with a constant value, (0, 0, 0, 1)
  class TestRGBA : public Param::RGBAInstance {
  public:
    TestRGBA(Param::Descriptor &d, Param::SetInstance *s) : Param::RGBAInstance(d, s) {}
    virtual OfxStatus get(double &r, double &g, double &b, double &a) { r = g = b = 0.; a = 1.; return kOfxStatOK; }
    virtual OfxStatus get(OfxTime, double &r, double &g, double &b, double &a) { return get(r, g, b, a); }
    virtual OfxStatus set(double, double, double, double) { return kOfxStatOK; }
    virtual OfxStatus set(OfxTime, double, double, double, double) { return kOfxStatOK; }
  };

  /// a group instance that counts the setOpen() calls (the host is told of kOfxParamPropGroupOpen)
  class TestGroup : public Param::GroupInstance {
  public:
    int opens;
    TestGroup(Param::Descriptor &d, Param::SetInstance *s) : Param::GroupInstance(d, s), opens(0) {}
    virtual void setOpen() { ++opens; }
  };
}

namespace {
  /// an interact instance with no view: swapBuffers() and redraw() count their calls
  class TestInteract : public Interact::Instance {
  public:
    int swaps, redraws;
    TestInteract(Interact::Descriptor &d) : Interact::Instance(d, NULL), swaps(0), redraws(0) {}
#ifdef kOfxInteractPropViewportSize // removed in OFX 1.4
    virtual void getViewportSize(double &w, double &h) const { w = h = 100.; }
#endif
    virtual void getPixelScale(double &x, double &y) const { x = y = 1.; }
#ifdef OFX_EXTENSIONS_NATRON
    virtual double getScreenPixelRatio() const { return 2.; } // a HiDPI screen
#endif
    virtual void getBackgroundColour(double &r, double &g, double &b) const { r = g = b = 0.; }
    virtual bool getSuggestedColour(double &, double &, double &) const { return false; }
    virtual OfxStatus swapBuffers() { ++swaps; return kOfxStatOK; }
    virtual OfxStatus redraw() { ++redraws; return kOfxStatOK; }
  };

  /// an interact instance that passes the keyboard modifiers (proposed for OFX 1.6): Shift, and a reserved bit
  class KeyModifiersInteract : public TestInteract {
  public:
    explicit KeyModifiersInteract(Interact::Descriptor &d) : TestInteract(d) {}
    virtual bool supportsKeyModifiers() const { return true; }
    virtual int getKeyModifiers() const { return kOfxKeyModifierShift | 0x40; }
  };

  /// HostSupport's messages (setLogHook()) go to lines, and std::cerr to cerr (which must stay
  /// empty), while it lives
  struct LogCapture {
    std::vector<std::pair<LogLevel, std::string>> lines;
    std::ostringstream cerr;
    std::streambuf *saved = std::cerr.rdbuf(cerr.rdbuf());
    LogCapture() { setLogHook(&LogCapture::hook, this); }
    ~LogCapture() { setLogHook(nullptr, nullptr); std::cerr.rdbuf(saved); }
    LogCapture(const LogCapture &) = delete;
    LogCapture &operator=(const LogCapture &) = delete;
    static void hook(LogLevel level, const std::string &message, void *user)
    {
      static_cast<LogCapture *>(user)->lines.emplace_back(level, message);
    }
    /// the Warnings that start with prefix, and all the lines (log, one per line)
    size_t warnings(const std::string &prefix, std::string &log) const
    {
      size_t n = 0;
      for (const auto &l : lines) {
        log += l.second + "\n";
        if (l.first == LogLevel::Warning && l.second.compare(0, prefix.size(), prefix) == 0) {
          ++n;
        }
      }
      return n;
    }
  };

  /// GPU::warnStrayNeeded() warns once per plug-in in the process: whichever of checkOfferRule()
  /// (the plug-in scan's warning) and checkCudaStreamArg() (the render's) sees Invert's stray
  /// "needed" first expects its one Warning, and sets this
  bool gStrayNeededWarned = false;

  /// what the interact's kOfxInteractActionDraw saw (gInteractEntry)
  const OfxDrawSuiteV1 *gDrawSuite = NULL;
  void *gDrawInteractHandle = NULL;  ///< the handle of the interact instance being drawn
  void *gDrawDescriptorHandle = NULL; ///< the handle of its descriptor
  int gDraws = 0;
  bool gDrawContextIsHandle = false;
  OfxStatus gDrawInstanceStatus = kOfxStatOK, gDrawDescriptorStatus = kOfxStatOK, gDrawNullStatus = kOfxStatOK;
#ifdef OFX_EXTENSIONS_NATRON
  double gDrawScreenPixelRatio = 0.; ///< kOfxInteractPropScreenPixelRatio in the draw action's inArgs
#endif
  std::set<std::string> gDrawArgs; ///< the offered arguments (kOfferedArgs) in the draw action's inArgs
  int gDrawKeyModifiers = -1; ///< kOfxInteractPropKeyModifiers in the draw action's inArgs, -1 if absent
  /// the plug-in writes (through the property suite) of the draw action's inArgs that were refused
  /// (kOfxStatErrValue), and those that weren't
  std::string gDrawArgWritesRefused, gDrawArgWritesAccepted;

  /// the interact's entry point: in kOfxInteractActionDraw, use the DrawSuite with the draw
  /// context, with the descriptor's handle and with NULL
  OfxStatus gInteractEntry(const char *action, const void *handle, OfxPropertySetHandle inArgs, OfxPropertySetHandle)
  {
    if (std::string(action) != kOfxInteractActionDraw || !inArgs) {
      return kOfxStatReplyDefault;
    }
    ++gDraws;
    void *context = reinterpret_cast<Property::Set *>(inArgs)->getPointerProperty(kOfxInteractPropDrawContext);
    gDrawContextIsHandle = context != NULL && context == handle && handle == gDrawInteractHandle;
    gDrawArgs = offeredArgsOf(*reinterpret_cast<Property::Set *>(inArgs));
    gDrawKeyModifiers = reinterpret_cast<Property::Set *>(inArgs)->fetchProperty(kOfxInteractPropKeyModifiers) ?
      reinterpret_cast<Property::Set *>(inArgs)->getIntProperty(kOfxInteractPropKeyModifiers) : -1;
#ifdef OFX_EXTENSIONS_NATRON
    gDrawScreenPixelRatio = gDrawArgs.count(kOfxInteractPropScreenPixelRatio) ?
      reinterpret_cast<Property::Set *>(inArgs)->getDoubleProperty(kOfxInteractPropScreenPixelRatio) : 0.;
#endif
    // the interact actions' inArgs are "read only" (ofxInteract.h: kOfxInteractPropPixelScale,
    // kOfxInteractPropBackgroundColour, kOfxInteractPropPenPosition, kOfxInteractPropPenViewportPosition,
    // kOfxInteractPropPenPressure; ofxDrawSuite.h: kOfxInteractPropDrawContext), as the render actions' are
    {
      const OfxPropertySuiteV1 *props = (const OfxPropertySuiteV1 *)Property::GetSuite(1);
      gDrawArgWritesRefused.clear();
      gDrawArgWritesAccepted.clear();
      const auto record = [](const char *name, OfxStatus st) {
        (st == kOfxStatErrValue ? gDrawArgWritesRefused : gDrawArgWritesAccepted) += std::string(name) + " ";
      };
      record(kOfxInteractPropPixelScale, props->propSetDouble(inArgs, kOfxInteractPropPixelScale, 0, 2.));
      record(kOfxInteractPropBackgroundColour, props->propSetDouble(inArgs, kOfxInteractPropBackgroundColour, 0, 1.));
      record(kOfxInteractPropPenPosition, props->propSetDouble(inArgs, kOfxInteractPropPenPosition, 0, 1.));
      record(kOfxInteractPropPenViewportPosition, props->propSetInt(inArgs, kOfxInteractPropPenViewportPosition, 0, 1));
      record(kOfxInteractPropPenPressure, props->propSetDouble(inArgs, kOfxInteractPropPenPressure, 0, 1.));
      record(kOfxInteractPropDrawContext, props->propSetPointer(inArgs, kOfxInteractPropDrawContext, 0, NULL));
      record(kOfxPropTime, props->propSetDouble(inArgs, kOfxPropTime, 0, 1.));
      record(kOfxImageEffectPropRenderScale, props->propSetDouble(inArgs, kOfxImageEffectPropRenderScale, 0, 2.));
    }
    // the base Instance doesn't implement the DrawSuite: "kOfxStatErrMissingHostFeature" means
    // that the call reached the instance
    gDrawInstanceStatus = gDrawSuite->setLineWidth((OfxDrawContextHandle)context, 1.f);
    gDrawDescriptorStatus = gDrawSuite->setLineWidth((OfxDrawContextHandle)gDrawDescriptorHandle, 1.f);
    gDrawNullStatus = gDrawSuite->setLineWidth(NULL, 1.f);
    return kOfxStatOK;
  }

  /// the interact suite (#192, 27aaa658): NULL and descriptor handles are kOfxStatErrBadHandle,
  /// NULL outputs; the DrawSuite: NULL, descriptor and instance handles, outside and inside
  /// kOfxInteractActionDraw (ofxDrawSuite.h: "kOfxStatFailed - failure, e.g. if function is called
  /// outside kOfxInteractActionDraw")
  void checkInteractSuites()
  {
    const OfxInteractSuiteV1 *is = (const OfxInteractSuiteV1 *)Interact::GetSuite(1);
    gDrawSuite = (const OfxDrawSuiteV1 *)Interact::GetDrawSuite(1);
    check("interact and draw suites", is && gDrawSuite);
    if (!is || !gDrawSuite) {
      return;
    }
    Interact::Descriptor desc;
    desc.setEntryPoint(gInteractEntry);
    TestInteract inst(desc);
    OfxInteractHandle descHandle = desc.getHandle();
    OfxInteractHandle instHandle = inst.getHandle();

    check("interactSwapBuffers(NULL) = kOfxStatErrBadHandle", is->interactSwapBuffers(NULL) == kOfxStatErrBadHandle);
    check("interactSwapBuffers(descriptor) = kOfxStatErrBadHandle", is->interactSwapBuffers(descHandle) == kOfxStatErrBadHandle);
    check("interactSwapBuffers(instance) = kOfxStatOK", is->interactSwapBuffers(instHandle) == kOfxStatOK && inst.swaps == 1);
    check("interactRedraw(NULL) = kOfxStatErrBadHandle", is->interactRedraw(NULL) == kOfxStatErrBadHandle);
    check("interactRedraw(descriptor) = kOfxStatErrBadHandle", is->interactRedraw(descHandle) == kOfxStatErrBadHandle);
    check("interactRedraw(instance) = kOfxStatOK", is->interactRedraw(instHandle) == kOfxStatOK && inst.redraws == 1);

    OfxPropertySetHandle props = (OfxPropertySetHandle)&inst;
    check("interactGetPropertySet(NULL) = kOfxStatErrBadHandle", is->interactGetPropertySet(NULL, &props) == kOfxStatErrBadHandle);
    check("interactGetPropertySet(NULL): *property = NULL", props == NULL);
    check("interactGetPropertySet(NULL output) = kOfxStatErrBadHandle", is->interactGetPropertySet(instHandle, NULL) == kOfxStatErrBadHandle);
    check("interactGetPropertySet(descriptor) = kOfxStatOK",
          is->interactGetPropertySet(descHandle, &props) == kOfxStatOK && props == desc.getPropHandle());
    check("interactGetPropertySet(instance) = kOfxStatOK",
          is->interactGetPropertySet(instHandle, &props) == kOfxStatOK && props == inst.getPropHandle());

    // ofxDrawSuite.h: "kOfxStatFailed - failure, e.g. if function is called outside kOfxInteractActionDraw"
    check("DrawSuite(NULL) = kOfxStatFailed", gDrawSuite->setLineWidth(NULL, 1.f) == kOfxStatFailed);
    check("DrawSuite(descriptor) = kOfxStatFailed", gDrawSuite->setLineWidth((OfxDrawContextHandle)descHandle, 1.f) == kOfxStatFailed);
    check("DrawSuite(instance, outside the draw action) = kOfxStatFailed",
          gDrawSuite->setLineWidth((OfxDrawContextHandle)instHandle, 1.f) == kOfxStatFailed);

    gDrawInteractHandle = instHandle;
    gDrawDescriptorHandle = descHandle;
    OfxPointD renderScale = { 1., 1. };
    const OfxStatus drawStatus = inst.drawAction(0., renderScale
#ifdef OFX_EXTENSIONS_NUKE
                                                 , 0
#endif
#ifdef OFX_EXTENSIONS_NATRON
                                                 , NULL
#endif
                                                 );
    check("drawAction = kOfxStatOK", drawStatus == kOfxStatOK && gDraws == 1);
    check("kOfxInteractPropDrawContext is the interact handle", gDrawContextIsHandle);
    check("the draw action's inArgs are read-only for the plug-in (kOfxStatErrValue): " + gDrawArgWritesAccepted + "accepted",
          gDrawArgWritesAccepted.empty() && !gDrawArgWritesRefused.empty());
    check("DrawSuite(draw context, in the draw action) reaches the instance", gDrawInstanceStatus == kOfxStatErrMissingHostFeature);
    check("DrawSuite(descriptor, in the draw action) = kOfxStatFailed", gDrawDescriptorStatus == kOfxStatFailed);
    check("DrawSuite(NULL, in the draw action) = kOfxStatFailed", gDrawNullStatus == kOfxStatFailed);
#ifdef OFX_EXTENSIONS_NATRON
    // ofxNatron.h: kOfxInteractPropScreenPixelRatio is in the inArgs of the interact actions, Draw
    // included, and not on the interact instance's property set
    check("kOfxInteractPropScreenPixelRatio in the draw action's inArgs", gDrawScreenPixelRatio == 2.);
    check("kOfxInteractPropScreenPixelRatio not on the interact instance",
          inst.getProperties().fetchProperty(kOfxInteractPropScreenPixelRatio, true) == NULL);
#endif
    std::set<std::string> drawArgs;
#ifdef OFX_EXTENSIONS_NUKE
    drawArgs.insert(kFnOfxImageEffectPropView);
#endif
#ifdef OFX_EXTENSIONS_NATRON
    drawArgs.insert({ kOfxInteractPropScreenPixelRatio, kNatronOfxPropPickerColour, kNatronOfxInteractPropDrawSuiteShadows });
#endif
    check("the draw action's extension arguments (the view, the screen pixel ratio, the picker colour, the shadows)",
          gDrawArgs == drawArgs);
    check("no kOfxInteractPropKeyModifiers from an interact without supportsKeyModifiers()", gDrawKeyModifiers == -1);

    // ofxInteract.h: the host sets kOfxInteractPropKeyModifiers in the inArgs of the interact
    // actions if it supports it, and then sets kOfxInteractHostPropSupportsKeyModifiers to 1.
    // HostSupport declares it only when both the host property and the interact say so, and
    // clears the reserved bits ("hosts must set them to 0")
    {
      Property::Set &hostProps = ImageEffect::gImageEffectHost->getProperties();
      for (int hostSupports = 0; hostSupports < 2; ++hostSupports) {
        hostProps.setIntProperty(kOfxInteractHostPropSupportsKeyModifiers, hostSupports);
        KeyModifiersInteract keyInst(desc);
        gDrawInteractHandle = keyInst.getHandle();
        const OfxStatus keyDrawStatus = keyInst.drawAction(0., renderScale
#ifdef OFX_EXTENSIONS_NUKE
                                                           , 0
#endif
#ifdef OFX_EXTENSIONS_NATRON
                                                           , NULL
#endif
                                                           );
        check(hostSupports ? "kOfxInteractPropKeyModifiers in the draw action's inArgs, without the reserved bits"
                           : "no kOfxInteractPropKeyModifiers without kOfxInteractHostPropSupportsKeyModifiers",
              keyDrawStatus == kOfxStatOK && gDrawKeyModifiers == (hostSupports ? kOfxKeyModifierShift : -1));
      }
      // the host property alone is not enough: an interact without supportsKeyModifiers() passes
      // no property ("an interact that doesn't override them passes no property", ofxhInteract.h)
      hostProps.setIntProperty(kOfxInteractHostPropSupportsKeyModifiers, 1);
      gDrawInteractHandle = instHandle;
      const OfxStatus plainDrawStatus = inst.drawAction(0., renderScale
#ifdef OFX_EXTENSIONS_NUKE
                                                        , 0
#endif
#ifdef OFX_EXTENSIONS_NATRON
                                                        , NULL
#endif
                                                        );
      check("no kOfxInteractPropKeyModifiers from an interact without supportsKeyModifiers(), with the host property at 1",
            plainDrawStatus == kOfxStatOK && gDrawKeyModifiers == -1);
      hostProps.setIntProperty(kOfxInteractHostPropSupportsKeyModifiers, 0);
    }

    // an OFX 1.4 host (hostDemo --ofx14) offers no extension: the interact actions get none of
    // their arguments, and the draw still works
    ImageEffect::Host *host = ImageEffect::gImageEffectHost;
    TestHost ofx14;
    ofx14.restrictToOFX14();
    ImageEffect::gImageEffectHost = &ofx14;
    {
      TestInteract ofx14Inst(desc);
      gDrawInteractHandle = ofx14Inst.getHandle();
      gDrawArgs = drawArgs;
      const OfxStatus ofx14DrawStatus = ofx14Inst.drawAction(0., renderScale
#ifdef OFX_EXTENSIONS_NUKE
                                                             , 0
#endif
#ifdef OFX_EXTENSIONS_NATRON
                                                             , NULL
#endif
                                                             );
      check("ofx14: drawAction = kOfxStatOK, with no extension argument (no view, screen pixel ratio, picker colour or shadows)",
            ofx14DrawStatus == kOfxStatOK && gDraws == 5 && gDrawContextIsHandle && gDrawArgs.empty());
    }
    ImageEffect::gImageEffectHost = host;
    gDrawInteractHandle = gDrawDescriptorHandle = NULL;
  }

  /// a host that doesn't implement kOfxParamPropColourManagement (the HostSupport default; hostDemo,
  /// and so TestHost, opt in)
  class NoParamColourManagementHost : public TestHost {
  public:
    virtual bool supportsParamColourManagement() const { return false; }
  };

  /// kOfxParamPropChoiceOrder as the plug-in sees it (ChoiceOrderHook)
  std::vector<int> choiceOrder(const OfxPropertySuiteV1 *ps, OfxPropertySetHandle h)
  {
    int n = -1;
    ps->propGetDimension(h, kOfxParamPropChoiceOrder, &n);
    std::vector<int> order(n > 0 ? n : 0);
    for (int i = 0; i < n; ++i) {
      ps->propGetInt(h, kOfxParamPropChoiceOrder, i, &order[i]);
    }
    return order;
  }

  /// the spec's kOfxParamPropChoiceOrder (#357, 86a71041): the options' length, an index for each
  /// entry nobody set; partial orders completed, options appended or cut, propReset
  void checkChoiceOrder(const OfxPropertySuiteV1 *ps)
  {
    typedef std::vector<int> Order;
    const char *const options[] = { "P", "Q", "R", "S" };
    // a descriptor: the default, then a partial order set value by value (completed with the index)
    Param::Descriptor natural(kOfxParamTypeChoice, "natural");
    natural.addStandardParamProps(kOfxParamTypeChoice);
    OfxPropertySetHandle h = natural.getPropHandle();
    for (int i = 0; i < 3; ++i) {
      ps->propSetString(h, kOfxParamPropChoiceOption, i, options[i]);
    }
    const int ordinal[] = { 0, 1, 2 }, partial[] = { 5, 1, 2 };
    check("choice order: the default is 0..n-1", choiceOrder(ps, h) == Order(ordinal, ordinal + 3));
    Param::Descriptor part(kOfxParamTypeChoice, "partial");
    part.addStandardParamProps(kOfxParamTypeChoice);
    h = part.getPropHandle();
    for (int i = 0; i < 3; ++i) {
      ps->propSetString(h, kOfxParamPropChoiceOption, i, options[i]);
    }
    ps->propSetInt(h, kOfxParamPropChoiceOrder, 0, 5);
    ps->propSetInt(h, kOfxParamPropChoiceOrder, 1, 1);
    check("choice order: a partial order is completed with the indexes", choiceOrder(ps, h) == Order(partial, partial + 3));
    // A and B appended without an order, then C with the order 0: the duplicate is the plug-in's
    Param::Descriptor mixed(kOfxParamTypeChoice, "mixed");
    mixed.addStandardParamProps(kOfxParamTypeChoice);
    h = mixed.getPropHandle();
    for (int i = 0; i < 3; ++i) {
      ps->propSetString(h, kOfxParamPropChoiceOption, i, options[i]);
    }
    ps->propSetInt(h, kOfxParamPropChoiceOrder, 2, 0);
    const int dup[] = { 0, 1, 0 };
    check("choice order: the plug-in's values are kept", choiceOrder(ps, h) == Order(dup, dup + 3));
    // an instance: its descriptor's values; an option appended gets its index
    Param::Descriptor ordered(kOfxParamTypeChoice, "ordered");
    ordered.addStandardParamProps(kOfxParamTypeChoice);
    h = ordered.getPropHandle();
    for (int i = 0; i < 4; ++i) {
      ps->propSetString(h, kOfxParamPropChoiceOption, i, options[i]);
    }
    const int explicitOrder[] = { 0, 10, 30, 20 }, appended[] = { 0, 10, 30, 20, 4 };
    ps->propSetIntN(h, kOfxParamPropChoiceOrder, 4, explicitOrder);
    TestChoice inst(ordered, NULL);
    OfxPropertySetHandle ih = inst.getPropHandle();
    check("choice order: the instance has the descriptor's", choiceOrder(ps, ih) == Order(explicitOrder, explicitOrder + 4));
    ps->propSetString(ih, kOfxParamPropChoiceOption, 4, "Late");
    check("choice order: an appended option gets its index", choiceOrder(ps, ih) == Order(appended, appended + 5));
    ps->propSetInt(ih, kOfxParamPropChoiceOrder, 4, 15);
    check("choice order: the plug-in's order of the appended option", choiceOrder(ps, ih)[4] == 15);
    // options that shrink without a reset (as a host may set them) cut the order
    const char *const two[] = { "A", "B" };
    const int cut[] = { 0, 10 }, cutAppended[] = { 0, 10, 2 };
    ps->propSetStringN(ih, kOfxParamPropChoiceOption, 2, two);
    check("choice order: cut when the options shrink", choiceOrder(ps, ih) == Order(cut, cut + 2));
    ps->propSetString(ih, kOfxParamPropChoiceOption, 2, "C");
    check("choice order: then an appended option gets its index", choiceOrder(ps, ih) == Order(cutAppended, cutAppended + 3));
    // a value set on a default instance changes that value only
    TestChoice natInst(natural, NULL);
    ih = natInst.getPropHandle();
    ps->propSetInt(ih, kOfxParamPropChoiceOrder, 0, 5);
    check("choice order: one value set on the default", choiceOrder(ps, ih) == Order(partial, partial + 3));
    // resetting the order or the options goes back to the default
    ps->propReset(ih, kOfxParamPropChoiceOrder);
    check("choice order: reset of the order", choiceOrder(ps, ih) == Order(ordinal, ordinal + 3));
    ps->propSetInt(ih, kOfxParamPropChoiceOrder, 0, 5);
    ps->propReset(ih, kOfxParamPropChoiceOption);
    check("choice order: reset with the options", choiceOrder(ps, ih).empty());
    ps->propSetString(ih, kOfxParamPropChoiceOption, 0, "A");
    check("choice order: then the default again", choiceOrder(ps, ih) == Order(1, 0));
  }

  /// the offered arguments of the actions (kOfferedArgs, ImageEffect::hostOffersActionArg()): the
  /// default host (hostDemo's) offers the extensions it is built with and OFX 1.5, and passes
  /// their arguments; an OFX 1.4 host (hostDemo --ofx14) offers neither, and passes only the OFX
  /// 1.2 to 1.4 render arguments (kOFX14OfferedArgs); an OFX 1.1 host (--ofx11) passes none of
  /// them: no view or plane (Nuke), no render view, views to render or render quality (Vegas), no
  /// OpenGL context data (Natron), whose kOfxActionOpenGLContextAttached and Detached get "inArgs
  /// is redundant and set to NULL", "outArgs is redundant and set to NULL" (ofxGPURender.h), no
  /// GPU, thumbnail or no-spatial-awareness argument (OFX 1.5)
  void checkOfferedArgs(TestEffectInstance &instance)
  {
    typedef std::set<std::string> Args;
    // OFX 1.5 and 1.2 to 1.4, in Begin/EndSequenceRender and Render
    Args gpu = { kOfxImageEffectPropOpenCLEnabled, kOfxImageEffectPropOpenCLCommandQueue, kOfxImageEffectPropCudaEnabled,
                 kOfxImageEffectPropMetalEnabled, kOfxImageEffectPropMetalCommandQueue,
                 kOfxImageEffectPropMetalTextureEnabled, kOfxImageEffectPropThumbnailRender,
                 kOfxImageEffectPropSequentialRenderStatus, kOfxImageEffectPropInteractiveRenderStatus,
                 kOfxImageEffectPropRenderQualityDraft };
#ifdef OFX_SUPPORTS_OPENGLRENDER
    gpu.insert(kOfxImageEffectPropOpenGLEnabled);
#endif
    Args timed = { kOfxImageEffectPropThumbnailRender }, identityOut;
#ifdef OFX_EXTENSIONS_NUKE
    timed.insert(kFnOfxImageEffectPropView);
    gpu.insert(kFnOfxImageEffectPropView);
    identityOut.insert({ kFnOfxImageEffectPropView, kOfxImageEffectPropIdentityPlane });
#endif
    Args identityIn = timed;
    identityIn.insert(identityOut.begin(), identityOut.end());
#if defined(OFX_SUPPORTS_OPENGLRENDER) && defined(OFX_EXTENSIONS_NATRON)
    const Args openGL = { kNatronOfxImageEffectPropOpenGLContextData };
    gpu.insert(kNatronOfxImageEffectPropOpenGLContextData);
#endif
    const Args end = gpu;
    Args begin = gpu, rendered = gpu;
    begin.insert(kOfxImageEffectPropNoSpatialAwareness);
    rendered.insert(kOfxImageEffectPropNoSpatialAwareness);
#ifdef OFX_EXTENSIONS_NUKE
    rendered.insert(kOfxImageEffectPropRenderPlanes);
#endif
#ifdef OFX_EXTENSIONS_VEGAS
    rendered.insert({ kOfxImageEffectPropRenderView, kOfxImageEffectPropViewsToRender, kOfxImageEffectPropRenderQuality });
#endif
    Args ofx14Args;
    for (const char *const *a = kOFX14OfferedArgs; *a; ++a) {
      ofx14Args.insert(*a);
    }
    enum class Profile { Default, OFX14, OFX11 };
    ImageEffect::Host *host = ImageEffect::gImageEffectHost;
    TestHost ofx14, ofx11;
    ofx14.restrictToOFX14();
    ofx11.restrictToOFX11();
    const struct { const char *name; ImageEffect::Host *host; Profile profile; } profiles[] = {
      { "default", host, Profile::Default }, { "ofx14", &ofx14, Profile::OFX14 }, { "ofx11", &ofx11, Profile::OFX11 },
    };
    const OfxPointD renderScale = { 1., 1. };
    for (const auto &p : profiles) {
      ImageEffect::gImageEffectHost = p.host;
      instance.offeredInArgs.clear();
      instance.offeredOutArgs.clear();
      const std::string what = std::string(p.name) + ": the offered arguments of ";
      // the arguments of the default host, those of them that the profile offers
      auto expect = [&](const Args &args) {
        Args e;
        for (const std::string &a : args) {
          if (p.profile == Profile::Default || (p.profile == Profile::OFX14 && ofx14Args.count(a))) {
            e.insert(a);
          }
        }
        return e;
      };

      // hostOffersActionArg(), and removeUnofferedActionArgs() on a set with every offered
      // argument (the interacts' too) and another one
      Property::Set all;
      Args allArgs;
      bool offers = ImageEffect::hostOffersActionArg(kOfxPropTime);
      for (const char *const *a = kOfferedArgs; *a; ++a) {
        offers = offers && ImageEffect::hostOffersActionArg(*a) == (expect(Args{ *a }).size() == 1);
        all.createProperty(Property::PropSpec{ *a, Property::eInt, 1, true, "0" });
        allArgs.insert(*a);
      }
      all.createProperty(Property::PropSpec{ kOfxPropTime, Property::eDouble, 1, true, "0" });
      ImageEffect::removeUnofferedActionArgs(all);
      check(what + "hostOffersActionArg() (another argument: true), removeUnofferedActionArgs() (another one stays)",
            offers && offeredArgsOf(all) == expect(allArgs) && all.fetchProperty(kOfxPropTime) != nullptr);

      beginEndSequenceRender(&instance);
      render(&instance);
      check(what + "BeginSequenceRender, Render and EndSequenceRender",
            instance.offeredInArgs[kOfxImageEffectActionBeginSequenceRender] == expect(begin) &&
            instance.offeredInArgs[kOfxImageEffectActionRender] == expect(rendered) &&
            instance.offeredInArgs[kOfxImageEffectActionEndSequenceRender] == expect(end));

      OfxRectD rod = { 0., 0., 0., 0. };
      instance.getRegionOfDefinitionAction(0., renderScale,
#ifdef OFX_EXTENSIONS_NUKE
                                           0,
#endif
                                           rod);
      check(what + "GetRegionOfDefinition", instance.offeredInArgs[kOfxImageEffectActionGetRegionOfDefinition] == expect(timed));

      OfxTime time = 0.;
      std::string clip;
#ifdef OFX_EXTENSIONS_NUKE
      int view = 0;
      std::string plane = kFnOfxImagePlaneColour;
#endif
      instance.isIdentityAction(time, kOfxImageFieldNone, OfxRectI{ 0, 0, 16, 16 }, renderScale,
#ifdef OFX_EXTENSIONS_NUKE
                                view, plane,
#endif
                                clip);
      check(what + "IsIdentity (inArgs and outArgs), the colour plane asked for",
            instance.offeredInArgs[kOfxImageEffectActionIsIdentity] == expect(identityIn) &&
            instance.offeredOutArgs[kOfxImageEffectActionIsIdentity] == expect(identityOut));

#ifdef OFX_EXTENSIONS_NATRON
      // the transform action's outArgs, where a plug-in writes its edge handling: with no
      // kNatronOfxImageEffectPropTransformEdges in them, the write fails and the edges are none
      instance.transformReply = true;
      instance.transformEdgesReply = kNatronOfxImageEffectPropTransformEdgesExtend;
      std::string transformClip;
      double m[9] = { 0. };
      int edges = -1;
      const OfxStatus transformStatus =
        instance.getTransformAction(1., kOfxImageFieldNone, renderScale, false, 0, transformClip, m, &edges);
      instance.transformReply = false;
      instance.transformEdgesReply = -1;
      const bool transformEdges = p.profile == Profile::Default;
      check(what + "GetTransform's outArgs: kNatronOfxImageEffectPropTransformEdges " +
            (transformEdges ? "written and passed" : "absent, its write kOfxStatErrUnknown, and the edges none"),
            transformStatus == kOfxStatOK && transformClip == kOfxImageEffectSimpleSourceClipName &&
            instance.offeredOutArgs[kFnOfxImageEffectActionGetTransform] ==
              (transformEdges ? Args{ kNatronOfxImageEffectPropTransformEdges } : Args()) &&
            (transformEdges ? instance.transformEdgesWriteStatus == kOfxStatOK && edges == kNatronOfxImageEffectPropTransformEdgesExtend :
                              instance.transformEdgesWriteStatus == kOfxStatErrUnknown && edges == kNatronOfxImageEffectPropTransformEdgesNone));
#endif

#ifdef OFX_SUPPORTS_OPENGLRENDER
      const bool natron = p.profile == Profile::Default &&
# ifdef OFX_EXTENSIONS_NATRON
        true;
      void *contextData = &instance; // (not NULL: Attached sets it)
      instance.contextAttachedAction(contextData);
      instance.contextDetachedAction(NULL);
      check(what + "OpenGLContextAttached: no context data without the extension",
            natron || contextData == NULL);
# else
        false;
      instance.contextAttachedAction();
      instance.contextDetachedAction();
# endif
      check(what + "OpenGLContextAttached (outArgs) and OpenGLContextDetached (inArgs): " +
            (natron ? "the context data" : "NULL"),
            instance.hasOutArgs[kOfxActionOpenGLContextAttached] == natron &&
            instance.hasInArgs[kOfxActionOpenGLContextDetached] == natron
# ifdef OFX_EXTENSIONS_NATRON
            && (!natron || (instance.offeredOutArgs[kOfxActionOpenGLContextAttached] == openGL &&
                            instance.offeredInArgs[kOfxActionOpenGLContextDetached] == openGL))
# endif
            );
#endif
    }
    ImageEffect::gImageEffectHost = host;
  }

  /// the inArgs of the sequence render and render actions (#203, #209): kOfxImageEffectPropThumbnailRender
  /// and kOfxImageEffectPropBehaviourWhenUnlicensed (the spec's text is quoted below)
  void checkRenderInArgs(TestEffectInstance &instance)
  {
    // kOfxImageEffectPropThumbnailRender is in the inArgs of BeginSequenceRender and of
    // EndSequenceRender (OFX 1.5.1), with the value of the ThumbnailRenderScope
    beginEndSequenceRender(&instance);
    check("Begin/EndSequenceRender inArgs: kOfxImageEffectPropThumbnailRender = \"false\"",
          instance.thumbnailArg[kOfxImageEffectActionBeginSequenceRender] == "false" &&
          instance.thumbnailArg[kOfxImageEffectActionEndSequenceRender] == "false");
    {
      ImageEffect::ThumbnailRenderScope thumbnail(true);
      beginEndSequenceRender(&instance);
    }
    check("Begin/EndSequenceRender inArgs in a ThumbnailRenderScope: kOfxImageEffectPropThumbnailRender = \"true\"",
          instance.thumbnailArg[kOfxImageEffectActionBeginSequenceRender] == "true" &&
          instance.thumbnailArg[kOfxImageEffectActionEndSequenceRender] == "true");

    // kOfxImageEffectPropBehaviourWhenUnlicensed (next OFX release) is in the inArgs of
    // BeginSequenceRender and Render if the host sets a valid value
    // (Instance::getBehaviourWhenUnlicensed()), never in those of EndSequenceRender, and absent
    // by default: "not set (indicating the host has not implemented this functionality)"
    static const struct { const char *value, *expected; } unlicensed[] = {
      { "", "absent" },
      { kOfxUnlicensedFail, kOfxUnlicensedFail },
      { kOfxUnlicensedContinue, kOfxUnlicensedContinue },
      { "OfxUnlicensedNoSuchValue", "absent" },
    };
    instance.getClipPreferences();
    for (const auto &u : unlicensed) {
      instance.unlicensedBehaviour = u.value;
      beginEndSequenceRender(&instance);
      render(&instance);
      check((std::string("Begin/EndSequenceRender and Render inArgs, the host's behaviour \"") + u.value +
             "\": kOfxImageEffectPropBehaviourWhenUnlicensed " + u.expected + " (EndSequenceRender: absent)").c_str(),
            instance.unlicensedArg[kOfxImageEffectActionBeginSequenceRender] == u.expected &&
            instance.unlicensedArg[kOfxImageEffectActionRender] == u.expected &&
            instance.unlicensedArg[kOfxImageEffectActionEndSequenceRender] == "absent");
    }
    instance.unlicensedBehaviour.clear();
  }

#ifdef OFX_EXTENSIONS_NATRON
  /// the edge handling of folded transforms (ofxNatron.h, #495): the host descriptor has
  /// kNatronOfxImageEffectHostPropSupportsTransformEdges, 0 by default ("Hosts that predate it
  /// don't set it"); the outArgs of kFnOfxImageEffectActionGetTransform have
  /// kNatronOfxImageEffectPropTransformEdges, which the plug-in writes ("the plug-in sets the edge
  /// handling of its own transform"), and getTransformAction() passes its value when asked for it:
  /// 1 or 2, else 0 ("missing or another value: 0"), with the clip and the matrix as before
  void checkTransformEdges(MyHost::Host &host, TestEffectInstance &instance)
  {
    Property::Set &hostProps = host.getProperties();
    check("host descriptor: kNatronOfxImageEffectHostPropSupportsTransformEdges, 0 by default",
          hostProps.fetchProperty(kNatronOfxImageEffectHostPropSupportsTransformEdges) != nullptr &&
          hostProps.getIntProperty(kNatronOfxImageEffectHostPropSupportsTransformEdges) == 0);
    static const struct { int reply; int expected; } cases[] = {
      { -1, kNatronOfxImageEffectPropTransformEdgesNone }, // not set by the plug-in
      { kNatronOfxImageEffectPropTransformEdgesNone, kNatronOfxImageEffectPropTransformEdgesNone },
      { kNatronOfxImageEffectPropTransformEdgesBlackOutside, kNatronOfxImageEffectPropTransformEdgesBlackOutside },
      { kNatronOfxImageEffectPropTransformEdgesExtend, kNatronOfxImageEffectPropTransformEdgesExtend },
      { 3, kNatronOfxImageEffectPropTransformEdgesNone },
    };
    instance.transformReply = true;
    for (const auto &c : cases) {
      instance.transformEdgesReply = c.reply;
      std::string clip;
      double m[9] = { 0. };
      int edges = -1;
      const OfxStatus st = instance.getTransformAction(1., kOfxImageFieldNone, OfxPointD{ 1., 1. }, false, 0, clip, m, &edges);
      check("getTransformAction(), the plug-in's kNatronOfxImageEffectPropTransformEdges " + std::to_string(c.reply) +
            " (-1: not set): written, and passed as " + std::to_string(c.expected),
            st == kOfxStatOK && instance.transformEdgesWriteStatus == kOfxStatOK && edges == c.expected);
      check("getTransformAction(): the clip and the matrix with kNatronOfxImageEffectPropTransformEdges",
            clip == kOfxImageEffectSimpleSourceClipName && m[2] == 10. && m[5] == 20.);
    }
    // a host application that doesn't ask for it (Natron 2.5's call)
    instance.transformEdgesReply = kNatronOfxImageEffectPropTransformEdgesExtend;
    std::string clip;
    double m[9] = { 0. };
    check("getTransformAction() without transformEdges",
          instance.getTransformAction(1., kOfxImageFieldNone, OfxPointD{ 1., 1. }, false, 0, clip, m) == kOfxStatOK &&
          clip == kOfxImageEffectSimpleSourceClipName && m[2] == 10.);
    instance.transformReply = false;
    instance.transformEdgesReply = -1;
  }
#endif

  /// a copy of an instance (a host's render clone) reports the host's values of the hooked
  /// instance properties, not their stored defaults (0), finds the descriptor's properties through
  /// the chain, and starts with a NULL kOfxPropInstanceData (ofxCore.h: "This data pointer is
  /// unique to each plug-in instance"); #384
  void checkInstanceCopy(TestEffectInstance &instance)
  {
    const OfxPropertySuiteV1 *ps = (const OfxPropertySuiteV1 *)Property::GetSuite(1);
    Property::Set &descProps = instance.getDescriptor().getProps();
    descProps.createProperty({ "TestDescriptorOnly", Property::eString, 1, false, "descriptor" });
    void *data = nullptr; // (set by the plug-in in CreateInstance: Support's ImageEffect)
    check("instance: kOfxPropInstanceData is set",
          ps->propGetPointer(instance.getProps().getHandle(), kOfxPropInstanceData, 0, &data) == kOfxStatOK && data != nullptr);
    {
      TestEffectInstance copy(instance);
      OfxPropertySetHandle h = copy.getProps().getHandle();
      double size[2] = { 0., 0. }, offset[2] = { -1., -1. }, extent[2] = { 0., 0. };
      double par = 0., duration = 0., rate = 0.;
      double xs = 0., ys = 0., xo = 0., yo = 0., xe = 0., ye = 0.;
      instance.getProjectSize(xs, ys);
      instance.getProjectOffset(xo, yo);
      instance.getProjectExtent(xe, ye);
      check("instance copy: kOfxImageEffectPropProjectSize, Offset and Extent are the host's",
            ps->propGetDoubleN(h, kOfxImageEffectPropProjectSize, 2, size) == kOfxStatOK &&
            ps->propGetDoubleN(h, kOfxImageEffectPropProjectOffset, 2, offset) == kOfxStatOK &&
            ps->propGetDoubleN(h, kOfxImageEffectPropProjectExtent, 2, extent) == kOfxStatOK &&
            xs > 0. && size[0] == xs && size[1] == ys && offset[0] == xo && offset[1] == yo &&
            extent[0] == xe && extent[1] == ye);
      check("instance copy: kOfxImageEffectPropProjectPixelAspectRatio, kOfxImageEffectInstancePropEffectDuration "
            "and kOfxImageEffectPropFrameRate are the host's",
            ps->propGetDouble(h, kOfxImageEffectPropProjectPixelAspectRatio, 0, &par) == kOfxStatOK &&
            ps->propGetDouble(h, kOfxImageEffectInstancePropEffectDuration, 0, &duration) == kOfxStatOK &&
            ps->propGetDouble(h, kOfxImageEffectPropFrameRate, 0, &rate) == kOfxStatOK &&
            par > 0. && par == instance.getProjectPixelAspectRatio() &&
            duration == instance.getEffectDuration() && rate > 0. && rate == instance.getFrameRate());
      const char *value = nullptr;
      check("instance copy: a descriptor property through the chained set",
            ps->propGetString(h, "TestDescriptorOnly", 0, &value) == kOfxStatOK && value && std::string(value) == "descriptor");
      void *copyData = data;
      check("instance copy: kOfxPropInstanceData is NULL",
            ps->propGetPointer(h, kOfxPropInstanceData, 0, &copyData) == kOfxStatOK && copyData == nullptr);
      void *mainData = nullptr;
      check("instance: kOfxPropInstanceData unchanged by the copy",
            ps->propGetPointer(instance.getProps().getHandle(), kOfxPropInstanceData, 0, &mainData) == kOfxStatOK && mainData == data);
    }
    descProps.removeProperty("TestDescriptorOnly");
  }

  /// the output depth: the plug-in may set it only if the host and the plug-in both support
  /// multiple clip depths (ofxClipPreferences.rst); otherwise the host's depth stays, even when the
  /// ePluginReadOnlyWarn policy accepts the plug-in's write (Invert doesn't support multiple clip
  /// depths, and supports 8 bits, 16 bits and float); #384
  void checkClipPreferencesDepths(MyHost::Host &host, TestEffectInstance &instance)
  {
    ImageEffect::ClipInstance *output = instance.getClip(kOfxImageEffectOutputClipName);
    check("output clip", output != nullptr);
    if (!output) {
      return;
    }
    instance.getClipPreferences();
    const std::string hostDepth = output->getPixelDepth();
    const std::string other = hostDepth == kOfxBitDepthFloat ? kOfxBitDepthByte : kOfxBitDepthFloat;
    const Property::PluginReadOnlyPolicyEnum policy = Property::getPluginReadOnlyPolicy();
    Property::setPluginReadOnlyPolicy(Property::ePluginReadOnlyWarn);
    instance.outputDepthWrite = other;
    const bool prefs = instance.getClipPreferences();
    check(("GetClipPreferences, no multiple clip depths, ePluginReadOnlyWarn: the write of the output depth " + other +
           " is accepted, and the output depth stays " + hostDepth).c_str(),
          prefs && instance.outputDepthWriteStatus == kOfxStatOK && output->getPixelDepth() == hostDepth);
    Property::Set &hostProps = host.getProperties();
    const int hostMultiple = hostProps.getIntProperty(kOfxImageEffectPropSupportsMultipleClipDepths);
    const int pluginMultiple = instance.getProps().getIntProperty(kOfxImageEffectPropSupportsMultipleClipDepths);
    hostProps.setIntProperty(kOfxImageEffectPropSupportsMultipleClipDepths, 1);
    check("GetClipPreferences, the host supports multiple clip depths, not the plug-in: the output depth stays",
          instance.getClipPreferences() && output->getPixelDepth() == hostDepth);
    instance.getProps().setIntProperty(kOfxImageEffectPropSupportsMultipleClipDepths, 1);
    check(("GetClipPreferences, both support multiple clip depths: the plug-in's output depth " + other).c_str(),
          instance.getClipPreferences() && instance.outputDepthWriteStatus == kOfxStatOK && output->getPixelDepth() == other);
    instance.outputDepthWrite.clear();
    instance.getProps().setIntProperty(kOfxImageEffectPropSupportsMultipleClipDepths, pluginMultiple);
    hostProps.setIntProperty(kOfxImageEffectPropSupportsMultipleClipDepths, hostMultiple);
    Property::setPluginReadOnlyPolicy(policy);
    instance.getClipPreferences();
  }

  typedef ImageEffect::GPURenderScope::API API;

  /// what setGPURenderArgs() (ofxhImageEffect.cpp) puts in the inArgs of BeginSequenceRender,
  /// Render and EndSequenceRender in a GPURenderScope of api with queue (ofxhImageEffect.h): the
  /// enabled property of api 1 and its queue, the other APIs' 0 and NULL, all 0 and NULL for API
  /// CPU (ofxGPURender.h: the host sets kOfxImageEffectPropOpenCLEnabled, MetalEnabled,
  /// MetalTextureEnabled or CudaEnabled "to indicate that it is passing images as" OpenCL, Metal
  /// or CUDA memory; "For a given action the host MUST set at most one of the two enabled
  /// properties" of Metal); kOfxImageEffectPropCudaStream "will only be set if the host and
  /// plug-in both support CUDA streams" (streams), and only with a queue
  GPUArgs expectedGPUArgs(API api, void *queue, bool streams)
  {
    GPUArgs e;
    e.openCL = api == API::OpenCL ? 1 : 0;
    e.openCLQueue = api == API::OpenCL ? queue : nullptr;
    e.metal = api == API::Metal ? 1 : 0;
    e.metalTextures = api == API::MetalTextures ? 1 : 0;
    e.metalQueue = api == API::Metal || api == API::MetalTextures ? queue : nullptr;
    e.cuda = api == API::CUDA ? 1 : 0;
    e.hasStream = api == API::CUDA && queue && streams;
    e.stream = e.hasStream ? queue : nullptr;
    return e;
  }

  /// the inArgs of no GPURenderScope: all 0 and NULL, no kOfxImageEffectPropCudaStream
  GPUArgs noGPUArgs() { return expectedGPUArgs(API::CPU, nullptr, false); }

  /// Begin/EndSequenceRender and Render of instance: the GPU properties of their inArgs are expected
  bool gpuArgsAre(TestEffectInstance &instance, const GPUArgs &expected)
  {
    instance.gpuArgs.clear();
    beginEndSequenceRender(&instance);
    render(&instance);
    bool ok = true;
    for (const char *a : { kOfxImageEffectActionBeginSequenceRender, kOfxImageEffectActionRender,
                           kOfxImageEffectActionEndSequenceRender }) {
      ok = ok && instance.gpuArgs.count(a) && instance.gpuArgs[a] == expected;
    }
    return ok;
  }

  /// The GPU render properties (#387), "plug-in descriptor (read/write) [...] plug-in instance change
  /// (read/write)" (ofxGPURender.h): "An instance inherits the value set on the plug-in
  /// descriptor until the plug-in sets this property on the instance; a host must not substitute
  /// its own default at the instance level" (upstream main). An instance of a descriptor that set
  /// a non-default value reads it, whatever the host's own value; the plug-in's set on the instance
  /// changes the instance only.
  void checkGPUPropertyInheritance(MyHost::Host &host, ImageEffect::ImageEffectPlugin *plugin)
  {
    const OfxPropertySuiteV1 *ps = (const OfxPropertySuiteV1 *)host.fetchSuite(kOfxPropertySuite, 1);
    const OfxImageEffectSuiteV1 *es = (const OfxImageEffectSuiteV1 *)host.fetchSuite(kOfxImageEffectSuite, 1);
    ImageEffect::Descriptor *desc = plugin->getContext(kOfxImageEffectContextFilter);
    check("GPU properties: the property and image effect suites, the filter descriptor", ps && es && desc);
    if (!ps || !es || !desc) {
      return;
    }
    // (name, a value other than the descriptor default, another value the plug-in may set)
    const struct { const char *name, *described, *set; } props[] = {
      { kOfxImageEffectPropOpenGLRenderSupported, "needed", "false" },
      { kOfxImageEffectPropOpenCLRenderSupported, "true", "false" },
      { kOfxImageEffectPropOpenCLSupported, "true", "false" },
      { kOfxImageEffectPropCudaRenderSupported, "true", "false" },
      { kOfxImageEffectPropCudaStreamSupported, "true", "false" },
      { kOfxImageEffectPropMetalRenderSupported, "true", "false" },
      { kOfxImageEffectPropCPURenderSupported, "false", "true" },
    };
    Property::Set &dp = desc->getProps();
    Property::Set &hp = host.getProperties();
    std::vector<std::string> savedDescriptor, savedHost;
    for (const auto &p : props) {
      savedDescriptor.push_back(dp.getStringProperty(p.name));
      savedHost.push_back(hp.getStringProperty(p.name));
      dp.setStringProperty(p.name, p.described);
      // the host's own value differs from the descriptor's: the instance must not take it
      hp.setStringProperty(p.name, std::string(p.described) == "false" ? "true" : "false");
    }
    ImageEffect::Instance *instance = plugin->createInstance(kOfxImageEffectContextFilter, NULL);
    check("GPU properties: an instance", instance != NULL);
    if (instance) {
      OfxPropertySetHandle ih = NULL;
      check("GPU properties: getPropertySet(instance)", es->getPropertySet(instance->getHandle(), &ih) == kOfxStatOK && ih);
      for (const auto &p : props) {
        const char *v = NULL;
        const bool inherited = ih && ps->propGetString(ih, p.name, 0, &v) == kOfxStatOK && v && std::string(v) == p.described;
        check((std::string("an instance reads the descriptor's ") + p.name + " (\"" + p.described + "\"), not the host's").c_str(),
              inherited);
        const bool set = ih && ps->propSetString(ih, p.name, 0, p.set) == kOfxStatOK &&
          ps->propGetString(ih, p.name, 0, &v) == kOfxStatOK && v && std::string(v) == p.set &&
          dp.getStringProperty(p.name) == p.described;
        check((std::string("the plug-in sets ") + p.name + " on the instance: the instance's only").c_str(), set);
      }
      instance->destroyInstanceAction();
    }
    delete instance;
    for (size_t i = 0; i < sizeof(props) / sizeof(props[0]); ++i) {
      dp.setStringProperty(props[i].name, savedDescriptor[i]);
      hp.setStringProperty(props[i].name, savedHost[i]);
    }
  }

#ifdef OFX_EXTENSIONS_NATRON
  /// kNatronOfxImageEffectPropGPUPreference (ofxNatron.h): the effect descriptors and instances
  /// have it only in a host that set it to 1 on its host descriptor: "Any other host must not have
  /// it there, so that setting it fails (::kOfxStatErrUnknown)". With it, the default is 0, an
  /// instance starts with its descriptor's value, the plug-in's set on the instance changes the
  /// instance only, and getGPUPreference() reads each (a value that ofxNatron.h doesn't have as
  /// Alone); without it, that is Alone.
  void checkGPUPreference(MyHost::Host &host, ImageEffect::ImageEffectPlugin *plugin)
  {
    using Preference = ImageEffect::GPUPreference;
    const char *const name = kNatronOfxImageEffectPropGPUPreference;
    const OfxPropertySuiteV1 *ps = (const OfxPropertySuiteV1 *)host.fetchSuite(kOfxPropertySuite, 1);
    Property::Set &hp = host.getProperties();
    check("GPU preference: 0 on the host descriptor by default", hp.getIntProperty(name) == 0);
    // (a host with the value 0, one without the property, as an OFX 1.4 host, and one with 1)
    for (int c = 0; c < 3; ++c) {
      const bool applied = c == 2;
      const Preference set = applied ? Preference::CPU : Preference::Alone;  // (the plug-in sets 2)
      if (c == 1) {
        hp.removeProperty(name);
      } else {
        hp.createProperty({ name, Property::eInt, 1, true, applied ? "1" : "0" });
      }
      const std::string what = applied ? "GPU preference, a host that uses it: " :
        c == 1 ? "GPU preference, a host without the property: " : "GPU preference, another host: ";
      const OfxStatus expected = applied ? kOfxStatOK : kOfxStatErrUnknown;
      ImageEffect::Descriptor desc(plugin);
      // (the constructor for a context read from the plug-in cache)
      ImageEffect::Descriptor cached(plugin->getBinary()->getBundlePath(), plugin);
      const OfxPropertySetHandle dh = desc.getProps().getHandle();
      int v = -1;
      check((what + "the descriptors' property, 0 by default").c_str(),
            ps->propGetInt(dh, name, 0, &v) == expected && v == (applied ? 0 : -1) &&
            desc.getGPUPreference() == Preference::Alone &&
            ps->propGetInt(cached.getProps().getHandle(), name, 0, &v) == expected);
      check((what + "set on the descriptor").c_str(),
            ps->propSetInt(dh, name, 0, 2) == expected && desc.getGPUPreference() == set);
      ImageEffect::Descriptor context(desc, plugin);
      check((what + "the context's descriptor has the value").c_str(), context.getGPUPreference() == set);
      const std::unique_ptr<ImageEffect::Instance> instance(
        host.newInstance(NULL, plugin, context, kOfxImageEffectContextFilter));
      check((what + "an instance has its descriptor's value").c_str(), instance && instance->getGPUPreference() == set);
      if (instance) {
        check((what + "set on the instance: the instance's only").c_str(),
              ps->propSetInt(instance->getProps().getHandle(), name, 0, 1) == expected &&
              instance->getGPUPreference() == (applied ? Preference::InChain : Preference::Alone) &&
              context.getGPUPreference() == set);
        const TestEffectInstance *const test = dynamic_cast<const TestEffectInstance *>(instance.get());
        check((what + "a copy of the instance has the instance's value").c_str(),
              test && TestEffectInstance(*test).getGPUPreference() == instance->getGPUPreference());
        check((what + "a value that isn't one of the property's: as 0").c_str(),
              ps->propSetInt(instance->getProps().getHandle(), name, 0, 3) == expected &&
              instance->getGPUPreference() == Preference::Alone);
      }
    }
    hp.setIntProperty(name, 0);
  }
#endif

  /// ImageEffect::GPURenderScope (ofxhImageEffect.h; #370, #379, #388, parts of #361), for every
  /// API, on Invert, without a device: the GPU properties of the inArgs of BeginSequenceRender,
  /// Render and EndSequenceRender are those of the scope's API (expectedGPUArgs()); a scope
  /// applies to its own instance only ("Other instances' actions [...] are left alone"); scopes
  /// nest and the innermost one applies (a nested scope of each other API, and of API CPU: "as
  /// without a scope"); the outer scope is back after a nested one; none is left after them, and
  /// without a scope the inArgs are all 0 and NULL. One table: the scope code is the same for
  /// every API, and runs here on every CI OS (these rows replaced the per-API blocks of
  /// openclRenderChecks, metalRenderChecks and cudaRenderChecks, which ran only with a device or
  /// a fake driver). Both the host and the plug-in support CUDA streams here; checkCudaStreamArg()
  /// has the other cases.
  void checkGPURenderScope(MyHost::Host &host, TestEffectInstance &instance, ImageEffect::ImageEffectPlugin &plugin)
  {
    static const struct { API api; const char *name; } apis[] = {
      { API::CPU, "CPU" }, { API::OpenCL, "OpenCL" }, { API::Metal, "Metal" }, { API::MetalTextures, "MetalTextures" },
      { API::CUDA, "CUDA" },
    };
    Property::Set &hostProps = host.getProperties();
    Property::Set &pluginProps = instance.getProps();
    const std::string hostStreams = hostProps.getStringProperty(kOfxImageEffectPropCudaStreamSupported);
    const std::string pluginStreams = pluginProps.getStringProperty(kOfxImageEffectPropCudaStreamSupported);
    hostProps.setStringProperty(kOfxImageEffectPropCudaStreamSupported, "true");
    pluginProps.setStringProperty(kOfxImageEffectPropCudaStreamSupported, "true");
    const std::unique_ptr<ImageEffect::Instance> otherInstance(plugin.createInstance(kOfxImageEffectContextFilter, NULL));
    TestEffectInstance *other = dynamic_cast<TestEffectInstance *>(otherInstance.get());
    check("GPURenderScope: another instance of the plug-in", other != nullptr);
    if (other) {
      const OfxStatus st = other->createInstanceAction();
      check("GPURenderScope: createInstanceAction of the other instance", st == kOfxStatOK || st == kOfxStatReplyDefault);
    }
    check("GPURenderScope: no scope: all 0 and NULL, no kOfxImageEffectPropCudaStream", gpuArgsAre(instance, noGPUArgs()));
    for (const auto &a : apis) {
      const std::string what = std::string("GPURenderScope of API ") + a.name;
      int queue = 0, otherQueue = 0;
      if (other) {
        ImageEffect::GPURenderScope scope(*other, a.api, &queue);
        check(what + " of another instance: this instance's inArgs all 0 and NULL", gpuArgsAre(instance, noGPUArgs()));
      }
      {
        ImageEffect::GPURenderScope outer(instance, a.api, &queue);
        check(what + (a.api == API::CPU ? ": all 0 and NULL, as without a scope" :
                      a.api == API::CUDA ? ": its enabled property 1 and its queue, the other APIs' 0 and NULL, "
                                           "kOfxImageEffectPropCudaStream the queue" :
                                           ": its enabled property 1 and its queue, the other APIs' 0 and NULL"),
              gpuArgsAre(instance, expectedGPUArgs(a.api, &queue, true)));
        for (const auto &b : apis) {
          if (b.api == a.api) {
            continue;
          }
          {
            ImageEffect::GPURenderScope inner(instance, b.api, &otherQueue);
            check(what + ", a nested scope of API " + b.name + ": the nested scope's inArgs",
                  gpuArgsAre(instance, expectedGPUArgs(b.api, &otherQueue, true)));
          }
          check(what + ", after the nested scope of API " + b.name + ": the outer scope again",
                ImageEffect::GPURenderScope::find(instance) == &outer && outer.api() == a.api &&
                outer.queue() == (a.api == API::CPU ? nullptr : &queue) &&
                gpuArgsAre(instance, expectedGPUArgs(a.api, &queue, true)));
        }
      }
      check(what + ": no scope left, all 0 and NULL",
            ImageEffect::GPURenderScope::find(instance) == nullptr && gpuArgsAre(instance, noGPUArgs()));
    }
    {
      // kOfxImageEffectPropCudaStream: "If not set: the plug-in SHOULD ensure that any
      // asynchronous operations it enqueues have completed before returning" (a scope without one)
      ImageEffect::GPURenderScope noStream(instance, API::CUDA, nullptr);
      check("GPURenderScope of API CUDA without a queue: kOfxImageEffectPropCudaEnabled 1, no kOfxImageEffectPropCudaStream",
            gpuArgsAre(instance, expectedGPUArgs(API::CUDA, nullptr, true)));
    }
    if (other) {
      other->destroyInstanceAction();
    }
    hostProps.setStringProperty(kOfxImageEffectPropCudaStreamSupported, hostStreams);
    pluginProps.setStringProperty(kOfxImageEffectPropCudaStreamSupported, pluginStreams);
  }

  /// kOfxImageEffectPropCudaStream (#384; ofxGPURender.h): "This property will only be set if the
  /// host and plug-in both support CUDA streams", the plug-in's stray "needed" ("A host treats a
  /// plug-in's "needed" as "true"", ofxGPURender.h, #529) included, with one Warning for the
  /// plug-in through setLogHook()'s hook, whatever the number of reads, unless checkOfferRule()
  /// already saw it (gStrayNeededWarned: GPU::warnStrayNeeded() is once per plug-in); and a nested CUDA scope
  /// without a stream. (The scopes of the other APIs, nested or not, and no scope:
  /// checkGPURenderScope().)
  void checkCudaStreamArg(MyHost::Host &host, TestEffectInstance &instance)
  {
    Property::Set &hostProps = host.getProperties();
    Property::Set &pluginProps = instance.getProps();
    const std::string hostStreams = hostProps.getStringProperty(kOfxImageEffectPropCudaStreamSupported);
    const std::string pluginStreams = pluginProps.getStringProperty(kOfxImageEffectPropCudaStreamSupported);
    int streamTag = 0;
    {
      ImageEffect::GPURenderScope scope(instance, API::CUDA, &streamTag);
      hostProps.setStringProperty(kOfxImageEffectPropCudaStreamSupported, "false");
      pluginProps.setStringProperty(kOfxImageEffectPropCudaStreamSupported, "true");
      check("CUDA scope, the host without CUDA streams: kOfxImageEffectPropCudaEnabled 1, no kOfxImageEffectPropCudaStream",
            gpuArgsAre(instance, expectedGPUArgs(API::CUDA, &streamTag, false)));
      hostProps.setStringProperty(kOfxImageEffectPropCudaStreamSupported, "true");
      pluginProps.setStringProperty(kOfxImageEffectPropCudaStreamSupported, "false");
      check("CUDA scope, the plug-in without CUDA streams: no kOfxImageEffectPropCudaStream",
            gpuArgsAre(instance, expectedGPUArgs(API::CUDA, &streamTag, false)));
      pluginProps.setStringProperty(kOfxImageEffectPropCudaStreamSupported, "needed");
      {
        LogCapture capture;
        check("CUDA scope, the host supports CUDA streams, the plug-in says \"needed\" (treated as \"true\"): "
              "kOfxImageEffectPropCudaStream is the scope's stream",
              gpuArgsAre(instance, expectedGPUArgs(API::CUDA, &streamTag, true)) &&
              gpuArgsAre(instance, expectedGPUArgs(API::CUDA, &streamTag, true)));
        const ImageEffect::ImageEffectPlugin *plugin = instance.getPlugin();
        std::string log;
        const size_t warnings = capture.warnings("OFX: warning: " + (plugin ? plugin->getIdentifier() : std::string()) + " ", log);
        if (gStrayNeededWarned) {
          check("the stray \"needed\" of kOfxImageEffectPropCudaStreamSupported: no new Warning for the plug-in "
                "(the plug-in scan's check warned about it, once per plug-in), nothing on std::cerr (" + log +
                capture.cerr.str() + ")", plugin && warnings == 0 && capture.cerr.str().empty());
        } else {
          check("the stray \"needed\" of kOfxImageEffectPropCudaStreamSupported: one Warning for the plug-in, naming "
                "it, nothing on std::cerr (" + log + capture.cerr.str() + ")",
                plugin && warnings == 1 && log.find("kOfxImageEffectPropCudaStreamSupported \"needed\"") != std::string::npos &&
                log.find("treated as \"true\"") != std::string::npos && capture.cerr.str().empty());
          gStrayNeededWarned = true;
        }
      }
      pluginProps.setStringProperty(kOfxImageEffectPropCudaStreamSupported, "true");
      check("CUDA scope, both support CUDA streams: kOfxImageEffectPropCudaStream is the scope's stream",
            gpuArgsAre(instance, expectedGPUArgs(API::CUDA, &streamTag, true)));
      {
        ImageEffect::GPURenderScope noStream(instance, API::CUDA, nullptr);
        check("a nested CUDA scope without a stream: kOfxImageEffectPropCudaEnabled 1, no kOfxImageEffectPropCudaStream",
              gpuArgsAre(instance, expectedGPUArgs(API::CUDA, nullptr, true)));
      }
    }
    hostProps.setStringProperty(kOfxImageEffectPropCudaStreamSupported, hostStreams);
    pluginProps.setStringProperty(kOfxImageEffectPropCudaStreamSupported, pluginStreams);
  }

  /// kOfxPropParamSetNeedsSyncing (ofxParam.h): "If this property is not set, the host will always
  /// call SyncPrivateData before copying or saving the effect (as if the property were set to 1 --
  /// but the host will not create or modify the property)": absent until the plug-in sets it; then
  /// 1 syncs and is set to 0, and 0 doesn't sync; copied to a render clone; only on an effect
  /// instance's param set; set by one thread while four others read (#384; the race half shows
  /// only under ThreadSanitizer, which CI doesn't run: without it, these checks see the values)
  void checkNeedsSyncing(TestEffectInstance &instance)
  {
    const OfxPropertySuiteV1 *ps = (const OfxPropertySuiteV1 *)Property::GetSuite(1);
    OfxPropertySetHandle h = instance.getParamSetProps().getHandle();
    const size_t nProps = instance.getParamSetProps().getProperties().size();
    TestEffectInstance concurrent(instance); // (a copy taken while the property is hidden)
    int v = -1, dim = -1;
    check("kOfxPropParamSetNeedsSyncing: hidden at first (propGetInt, propGetDimension, propReset = kOfxStatErrUnknown)",
          ps->propGetInt(h, kOfxPropParamSetNeedsSyncing, 0, &v) == kOfxStatErrUnknown &&
          ps->propGetDimension(h, kOfxPropParamSetNeedsSyncing, &dim) == kOfxStatErrUnknown &&
          ps->propReset(h, kOfxPropParamSetNeedsSyncing) == kOfxStatErrUnknown);
    check("kOfxPropParamSetNeedsSyncing: declared with the instance (the property map doesn't change later)",
          instance.getParamSetProps().fetchIntProperty(kOfxPropParamSetNeedsSyncing) != nullptr);
    int syncs = instance.syncs;
    instance.syncPrivateDataAction();
    instance.syncPrivateDataAction();
    check("kOfxPropParamSetNeedsSyncing not set: SyncPrivateData every time, and the property stays hidden",
          instance.syncs == syncs + 2 && ps->propGetInt(h, kOfxPropParamSetNeedsSyncing, 0, &v) == kOfxStatErrUnknown);
    check("kOfxPropParamSetNeedsSyncing: propSetDouble, propSetInt(index 1), propSetIntN(count 2) = kOfxStatErrUnknown, still hidden",
          ps->propSetDouble(h, kOfxPropParamSetNeedsSyncing, 0, 1.) == kOfxStatErrUnknown &&
          ps->propSetInt(h, kOfxPropParamSetNeedsSyncing, 1, 1) == kOfxStatErrUnknown &&
          ps->propSetIntN(h, kOfxPropParamSetNeedsSyncing, 2, std::vector<int>(2, 1).data()) == kOfxStatErrUnknown &&
          ps->propGetInt(h, kOfxPropParamSetNeedsSyncing, 0, &v) == kOfxStatErrUnknown);
    check("kOfxPropParamSetNeedsSyncing: propSetInt(0) = kOfxStatOK, shows it, int X 1",
          ps->propSetInt(h, kOfxPropParamSetNeedsSyncing, 0, 0) == kOfxStatOK &&
          ps->propGetDimension(h, kOfxPropParamSetNeedsSyncing, &dim) == kOfxStatOK && dim == 1 &&
          ps->propGetInt(h, kOfxPropParamSetNeedsSyncing, 0, &v) == kOfxStatOK && v == 0);
    check("kOfxPropParamSetNeedsSyncing: the property map is unchanged",
          instance.getParamSetProps().getProperties().size() == nProps);
    syncs = instance.syncs;
    instance.syncPrivateDataAction();
    check("kOfxPropParamSetNeedsSyncing 0: no SyncPrivateData", instance.syncs == syncs);
    const int one = 1;
    check("kOfxPropParamSetNeedsSyncing: propSetIntN(1) = kOfxStatOK", ps->propSetIntN(h, kOfxPropParamSetNeedsSyncing, 1, &one) == kOfxStatOK);
    instance.syncPrivateDataAction();
    check("kOfxPropParamSetNeedsSyncing 1: one SyncPrivateData, then 0",
          instance.syncs == syncs + 1 && ps->propGetInt(h, kOfxPropParamSetNeedsSyncing, 0, &v) == kOfxStatOK && v == 0);
    instance.syncPrivateDataAction();
    check("kOfxPropParamSetNeedsSyncing 0 (set by the host after the sync): no SyncPrivateData", instance.syncs == syncs + 1);
    TestEffectInstance copy(instance);
    check("instance copy: kOfxPropParamSetNeedsSyncing copied, shown",
          ps->propGetInt(copy.getParamSetProps().getHandle(), kOfxPropParamSetNeedsSyncing, 0, &v) == kOfxStatOK && v == 0);
    // only on an effect instance's param set
    Property::Set other;
    check("kOfxPropParamSetNeedsSyncing on another property set: propSetInt = kOfxStatErrUnknown",
          ps->propSetInt(other.getHandle(), kOfxPropParamSetNeedsSyncing, 0, 1) == kOfxStatErrUnknown);
    check("kOfxPropParamSetNeedsSyncing on the effect descriptor: propSetInt = kOfxStatErrUnknown",
          ps->propSetInt(instance.getDescriptor().getParamSetProps().getHandle(), kOfxPropParamSetNeedsSyncing, 0, 1) == kOfxStatErrUnknown);

    // the plug-in sets it (e.g. in InstanceChanged) while render threads read the instance's
    // properties: the readers see it hidden, then 1, and the other properties throughout (a data
    // race on the property map would show under ThreadSanitizer)
    OfxPropertySetHandle ch = concurrent.getParamSetProps().getHandle();
    std::atomic<bool> stop(false);
    std::atomic<int> bad(0), hiddenReads(0), shownReads(0);
    std::vector<std::thread> readers;
    for (int t = 0; t < 4; ++t) {
      readers.emplace_back([&] {
        while (!stop.load()) {
          int value = -1;
          const char *context = nullptr;
          const OfxStatus st = ps->propGetInt(ch, kOfxPropParamSetNeedsSyncing, 0, &value);
          if (st == kOfxStatErrUnknown) {
            ++hiddenReads;
          } else if (st == kOfxStatOK && value == 1) {
            ++shownReads;
          } else {
            ++bad;
          }
          // (the host's own lookups too, of this property and of others, in the same map)
          if (ps->propGetString(ch, kOfxImageEffectPropContext, 0, &context) != kOfxStatOK || !context ||
              !concurrent.getParamSetProps().fetchProperty(kOfxPropIsInteractive) ||
              !concurrent.getParamSetProps().fetchProperty(kOfxPropParamSetNeedsSyncing)) {
            ++bad;
          }
        }
      });
    }
    while (hiddenReads.load() < 1000) {
      std::this_thread::yield();
    }
    // (one writer: two plug-in threads writing the same value while others read it would race on
    // the value, as for any property)
    std::atomic<int> writeFailures(0);
    std::thread writer([&] {
      if (ps->propSetInt(ch, kOfxPropParamSetNeedsSyncing, 0, 1) != kOfxStatOK) {
        ++writeFailures;
      }
    });
    writer.join();
    while (shownReads.load() < 1000) {
      std::this_thread::yield();
    }
    stop = true;
    for (auto &r : readers) {
      r.join();
    }
    check("kOfxPropParamSetNeedsSyncing set by a plug-in thread while four others read the set: the set is OK, "
          "the readers see it hidden then 1, and the other properties throughout",
          writeFailures == 0 && bad == 0 && hiddenReads >= 1000 && shownReads >= 1000);
  }

  /// the labels of an object, through the property suite (ofxCore.h, kOfxPropLabel: "Default -
  /// the ::kOfxPropName the object was created with", name, here the plug-in identifier for an
  /// effect descriptor; "Note that resetting this will also reset ::kOfxPropShortLabel and
  /// ::kOfxPropLongLabel"); #384. The C++ getters' fallbacks (#229) are Regression::effectLabels().
  void checkLabels(const OfxPropertySuiteV1 *ps, OfxPropertySetHandle h, const std::string &what, const std::string &name)
  {
    auto labels = [&](const std::string &label, const std::string &shortLabel, const std::string &longLabel) {
      const char *l = nullptr, *s = nullptr, *g = nullptr;
      return ps->propGetString(h, kOfxPropLabel, 0, &l) == kOfxStatOK && ps->propGetString(h, kOfxPropShortLabel, 0, &s) == kOfxStatOK &&
             ps->propGetString(h, kOfxPropLongLabel, 0, &g) == kOfxStatOK && l && s && g &&
             label == l && shortLabel == s && longLabel == g;
    };
    check((what + ": the labels default to " + name).c_str(), labels(name, name, name));
    check((what + ": propSetString(kOfxPropLabel): the short and long labels follow").c_str(),
          ps->propSetString(h, kOfxPropLabel, 0, "label") == kOfxStatOK && labels("label", "label", "label"));
    check((what + ": then the short and long labels: kept").c_str(),
          ps->propSetString(h, kOfxPropShortLabel, 0, "short") == kOfxStatOK &&
          ps->propSetString(h, kOfxPropLongLabel, 0, "long") == kOfxStatOK && labels("label", "short", "long"));
    check((what + ": propSetString(kOfxPropLabel) again: resets the short and long labels").c_str(),
          ps->propSetString(h, kOfxPropLabel, 0, "label2") == kOfxStatOK && labels("label2", "label2", "label2"));
    const char *const oneLabel[] = { "label3" };
    check((what + ": propSetStringN(kOfxPropLabel): the same").c_str(),
          ps->propSetString(h, kOfxPropShortLabel, 0, "short") == kOfxStatOK &&
          ps->propSetStringN(h, kOfxPropLabel, 1, oneLabel) == kOfxStatOK && labels("label3", "label3", "label3"));
    check((what + ": propReset(kOfxPropLabel): all back to " + name).c_str(),
          ps->propSetString(h, kOfxPropShortLabel, 0, "short") == kOfxStatOK &&
          ps->propReset(h, kOfxPropLabel) == kOfxStatOK && labels(name, name, name));
    // only the plug-in's writes: the host's own C++ set of the label leaves the short and long labels
    Property::Set *set = reinterpret_cast<Property::Set *>(h);
    set->setStringProperty(kOfxPropLabel, "host label");
    check((what + ": the host's setStringProperty(kOfxPropLabel): the short and long labels unchanged").c_str(),
          labels("host label", name, name));
    check((what + ": propReset(kOfxPropLabel) again").c_str(), ps->propReset(h, kOfxPropLabel) == kOfxStatOK && labels(name, name, name));
  }

  /// a Double2D instance that logs the host's setRange(), setDisplayRange(), setIncrement() and
  /// setDigits() calls, and counts its setLabel() calls with the labels the last one saw
  class TestDouble2D : public Param::Double2DInstance {
  public:
    std::string calls;
    int labelCalls = 0;
    std::string seenLabels; ///< "label|short|long" at the last setLabel()
    TestDouble2D(Param::Descriptor &d, Param::SetInstance *s) : Param::Double2DInstance(d, s) {}
    virtual OfxStatus get(double &x, double &y) { x = y = 0.; return kOfxStatOK; }
    virtual OfxStatus get(OfxTime, double &x, double &y) { return get(x, y); }
    virtual OfxStatus set(double, double) { return kOfxStatOK; }
    virtual OfxStatus set(OfxTime, double, double) { return kOfxStatOK; }
    virtual void setRange() { calls += "range "; }
    virtual void setDisplayRange() { calls += "display "; }
    virtual void setIncrement() { calls += "increment "; }
    virtual void setDigits() { calls += "digits "; }
    virtual void setLabel()
    {
      ++labelCalls;
      seenLabels = getLabel() + "|" + getShortLabel() + "|" + getLongLabel();
    }
  };

  /// the host is told of the plug-in's labels: HostSupport calls the param instance's setLabel()
  /// when the plug-in sets kOfxPropLabel, kOfxPropShortLabel or kOfxPropLongLabel, and its last
  /// call sees the three labels. In the order of OFX::Param::setLabels() (ofxsParams.cpp): the
  /// label first, since "resetting this will also reset ::kOfxPropShortLabel and
  /// ::kOfxPropLongLabel" (ofxCore.h, kOfxPropLabel), then the short and long labels. The call
  /// counts are pinned: a label write or reset calls setLabel() three times (the two linked copies,
  /// then the label's own hook), a short or long label write once.
  void checkInstanceLabelsSeenByHost(const OfxPropertySuiteV1 *ps, TestDouble2D &inst)
  {
    OfxPropertySetHandle ih = inst.getPropHandle();
    auto setAndSee = [&](const char *prop, const char *value, int calls, const std::string &seen) {
      inst.labelCalls = 0;
      inst.seenLabels.clear();
      return ps->propSetString(ih, prop, 0, value) == kOfxStatOK && inst.labelCalls == calls && inst.seenLabels == seen;
    };
    check("param instance: propSetString(kOfxPropLabel): three setLabel() calls, the last sees the label and the short and long labels it resets",
          setAndSee(kOfxPropLabel, "Label", 3, "Label|Label|Label"));
    check("param instance: then propSetString(kOfxPropShortLabel): one setLabel() call, which sees the plug-in's short label",
          setAndSee(kOfxPropShortLabel, "Short", 1, "Label|Short|Label"));
    check("param instance: then propSetString(kOfxPropLongLabel): one setLabel() call, which sees the plug-in's three labels",
          setAndSee(kOfxPropLongLabel, "Long label", 1, "Label|Short|Long label"));
    check("param instance: propReset(kOfxPropLabel): three setLabel() calls, the last sees the default labels",
          [&] {
            inst.labelCalls = 0;
            return ps->propReset(ih, kOfxPropLabel) == kOfxStatOK && inst.labelCalls == 3 && inst.seenLabels == "d2|d2|d2";
          }());
  }

#ifdef OFX_EXTENSIONS_NATRON
  /// a clip instance (of no effect instance) that counts its setLabel() calls with the labels the
  /// last one saw
  class TestClipInstance : public MyHost::MyClipInstance {
  public:
    int labelCalls = 0;
    std::string seenLabels; ///< "label|short|long" at the last setLabel()
    TestClipInstance(ImageEffect::ClipDescriptor &d) : MyHost::MyClipInstance(nullptr, &d) {}
    virtual void setLabel()
    {
      ++labelCalls;
      seenLabels = getLabel() + "|" + getShortLabel() + "|" + getLongLabel();
    }
  };

  /// the host is told of the plug-in's clip labels (#401, as checkInstanceLabelsSeenByHost() for
  /// params): with the Natron extension that lets a plug-in change a clip instance's labels
  /// (standard OFX: "clip instance (read only)"), HostSupport calls the clip instance's setLabel()
  /// once for each write of kOfxPropLabel, kOfxPropShortLabel or kOfxPropLongLabel, so its last call
  /// sees the three labels, in the order of OFX::Clip::setLabels() (ofxsImageEffect.cpp: the label,
  /// then the short and long labels, #414) and in the reverse order (Support before #414). A clip
  /// instance's label write leaves its short and long labels (no link, unlike descriptors and
  /// params). Without the short and long labels' hooks, the label-first order would leave the host
  /// with the old short and long labels.
  void checkClipInstanceLabelsSeenByHost(const OfxPropertySuiteV1 *ps)
  {
    ImageEffect::ClipDescriptor desc("Source");
    TestClipInstance clip(desc);
    OfxPropertySetHandle h = clip.getPropHandle();
    auto setAndSee = [&](const char *prop, const char *value, int calls, const std::string &seen) {
      clip.labelCalls = 0;
      clip.seenLabels.clear();
      return ps->propSetString(h, prop, 0, value) == kOfxStatOK && clip.labelCalls == calls && clip.seenLabels == seen;
    };
    check("clip instance: propSetString(kOfxPropLabel): one setLabel() call, which sees the label",
          setAndSee(kOfxPropLabel, "Input", 1, "Input|Source|Source"));
    check("clip instance: then propSetString(kOfxPropShortLabel): one setLabel() call, which sees the short label",
          setAndSee(kOfxPropShortLabel, "Src", 1, "Input|Src|Source"));
    check("clip instance: then propSetString(kOfxPropLongLabel): one setLabel() call, which sees the three labels",
          setAndSee(kOfxPropLongLabel, "Source image", 1, "Input|Src|Source image"));
    check("clip instance: the short and long labels, then propSetString(kOfxPropLabel): the last setLabel() sees the three",
          setAndSee(kOfxPropShortLabel, "I", 1, "Input|I|Source image") && setAndSee(kOfxPropLongLabel, "The input", 1, "Input|I|The input") &&
          setAndSee(kOfxPropLabel, "In", 1, "In|I|The input"));
    // (a clip instance's label has no link to its short and long labels, see ClipDescriptor)
    check("clip instance: propReset(kOfxPropLabel): one setLabel() call, which sees the default label",
          [&] {
            clip.labelCalls = 0;
            return ps->propReset(h, kOfxPropLabel) == kOfxStatOK && clip.labelCalls == 1 && clip.seenLabels == "Source|I|The input";
          }());
    check("clip instance: the host's setStringProperty(kOfxPropShortLabel): one setLabel() call too (ofxhClip.h)",
          [&] {
            clip.labelCalls = 0;
            clip.getProps().setStringProperty(kOfxPropShortLabel, "S");
            return clip.labelCalls == 1 && clip.seenLabels == "Source|S|The input";
          }());
  }
#endif

  /// the plug-in read-only flags of the effect, clip and image property sets, against OFX 1.5.1
  /// (the "Property Set" lines of the headers and ofxPropertiesByObject.rst): kOfxPropType is
  /// "any object handle (read only)", a clip descriptor's kOfxPropName is "(read only) the name the
  /// clip was created with", and a clip instance's kOfxImageClipPropPreferredColourspaces is
  /// "clip instance (read only)" (the plug-in sets it in the GetClipPreferences out args). Their
  /// writes are refused with kOfxStatErrValue (the default ePluginReadOnlyEnforce policy); the
  /// host's own writes are not. The clip instance labels are writable with the Natron extension
  /// only (checkClipInstanceLabelsSeenByHost()).
  void checkClipAndImageReadOnly(const OfxPropertySuiteV1 *ps)
  {
    {
      ImageEffect::Descriptor effect("/nonexistent", NULL);
      check("effect descriptor: propSetString(kOfxPropType) = kOfxStatErrValue",
            ps->propSetString(effect.getProps().getHandle(), kOfxPropType, 0, "x") == kOfxStatErrValue);
    }
    ImageEffect::ClipDescriptor desc("Source");
    OfxPropertySetHandle dh = desc.getPropHandle();
    const char *value = nullptr;
    check("clip descriptor: propSetString(kOfxPropType) = kOfxStatErrValue",
          ps->propSetString(dh, kOfxPropType, 0, "x") == kOfxStatErrValue);
    check("clip descriptor: propSetString(kOfxPropName) = kOfxStatErrValue, unchanged",
          ps->propSetString(dh, kOfxPropName, 0, "x") == kOfxStatErrValue &&
          ps->propGetString(dh, kOfxPropName, 0, &value) == kOfxStatOK && std::string(value) == "Source");
    check("clip descriptor: propSetString(kOfxPropLabel) = kOfxStatOK",
          ps->propSetString(dh, kOfxPropLabel, 0, "Input") == kOfxStatOK);

    MyHost::MyClipInstance clip(nullptr, &desc);
    OfxPropertySetHandle ch = clip.getPropHandle();
    check("clip instance: propSetString(kOfxPropType) = kOfxStatErrValue",
          ps->propSetString(ch, kOfxPropType, 0, "x") == kOfxStatErrValue);
    check("clip instance: propSetString(kOfxImageClipPropPreferredColourspaces) = kOfxStatErrValue",
          ps->propSetString(ch, kOfxImageClipPropPreferredColourspaces, 0, kOfxColourspaceRaw) == kOfxStatErrValue);
    std::vector<std::string> prefs;
    clip.setPreferredColourspaces({ kOfxColourspaceRaw });
    clip.getPreferredColourspaces(prefs);
    check("clip instance: the host's setPreferredColourspaces() is not refused",
          prefs.size() == 1 && prefs[0] == kOfxColourspaceRaw);
#ifdef OFX_EXTENSIONS_NATRON
    check("clip instance, Natron extension: propSetString(kOfxPropLabel) = kOfxStatOK",
          ps->propSetString(ch, kOfxPropLabel, 0, "In") == kOfxStatOK);
#else
    check("clip instance: propSetString(kOfxPropLabel) = kOfxStatErrValue",
          ps->propSetString(ch, kOfxPropLabel, 0, "In") == kOfxStatErrValue);
#endif

    ImageEffect::Image image;
    check("image: propSetString(kOfxPropType) = kOfxStatErrValue, unchanged",
          ps->propSetString(image.getPropHandle(), kOfxPropType, 0, "x") == kOfxStatErrValue &&
          ps->propGetString(image.getPropHandle(), kOfxPropType, 0, &value) == kOfxStatOK &&
          std::string(value) == kOfxTypeImage);
  }

  /// the plug-in read-only flags of an effect instance (see checkClipAndImageReadOnly()):
  /// kOfxImageEffectPropPluginHandle is "plugin instance, (read only)"; the plug-in may change
  /// kOfxImageEffectInstancePropSequentialRender ("plugin instance (read/write)"),
  /// kOfxImageEffectPropSupportsTiles ("instance (read/write)"), and
  /// kOfxImageEffectPropOpenGLRenderSupported and kOfxImageEffectPropCPURenderSupported ("plug-in
  /// instance change (read/write)")
  void checkEffectInstanceReadOnly(TestEffectInstance &instance)
  {
    const OfxPropertySuiteV1 *ps = (const OfxPropertySuiteV1 *)Property::GetSuite(1);
    OfxPropertySetHandle h = instance.getProps().getHandle();
    void *handle = nullptr;
    void *after = nullptr;
    int dummy = 0;
    check("effect instance: propSetPointer(kOfxImageEffectPropPluginHandle) = kOfxStatErrValue, unchanged",
          ps->propGetPointer(h, kOfxImageEffectPropPluginHandle, 0, &handle) == kOfxStatOK && handle != nullptr &&
          ps->propSetPointer(h, kOfxImageEffectPropPluginHandle, 0, &dummy) == kOfxStatErrValue &&
          ps->propGetPointer(h, kOfxImageEffectPropPluginHandle, 0, &after) == kOfxStatOK && after == handle);
    check("effect instance: propSetString(kOfxPropType) = kOfxStatErrValue",
          ps->propSetString(h, kOfxPropType, 0, "x") == kOfxStatErrValue);
    for (const char *prop : { kOfxImageEffectInstancePropSequentialRender, kOfxImageEffectPropSupportsTiles }) {
      int old = -1, now = -1;
      const bool ok = ps->propGetInt(h, prop, 0, &old) == kOfxStatOK &&
                      ps->propSetInt(h, prop, 0, old ? 0 : 1) == kOfxStatOK &&
                      ps->propGetInt(h, prop, 0, &now) == kOfxStatOK && now == (old ? 0 : 1);
      ps->propSetInt(h, prop, 0, old);
      check((std::string("effect instance: propSetInt(") + prop + ") = kOfxStatOK").c_str(), ok);
    }
    for (const char *prop : { kOfxImageEffectPropOpenGLRenderSupported, kOfxImageEffectPropCPURenderSupported }) {
      const char *old = nullptr;
      const bool ok = ps->propGetString(h, prop, 0, &old) == kOfxStatOK;
      const std::string saved = ok && old ? old : "";
      check((std::string("effect instance: propSetString(") + prop + ") = kOfxStatOK").c_str(),
            ok && ps->propSetString(h, prop, 0, saved.c_str()) == kOfxStatOK);
    }
  }

  /// the labels of clip and param descriptors and of param instances (see checkLabels()), and the
  /// display range of numeric params (ofxParam.h, kOfxParamPropMin: "Setting this will also reset
  /// ::kOfxParamPropDisplayMin"; Max: DisplayMax): it takes the new Min (Max), per dimension; the
  /// host's own writes don't (#384); and the plug-in read-only flags of the effect descriptor, clip
  /// and image sets (checkClipAndImageReadOnly())
  void checkLinkedProperties(const OfxPropertySuiteV1 *ps, TestSetDescriptor &setDesc, TestSetInstance &setInst)
  {
    {
      ImageEffect::ClipDescriptor clip("Source");
      checkLabels(ps, clip.getPropHandle(), "clip descriptor", "Source");
    }
#ifdef OFX_EXTENSIONS_NATRON
    checkClipInstanceLabelsSeenByHost(ps);
#endif
    checkClipAndImageReadOnly(ps);
    Param::Descriptor *d2 = setDesc.paramDefine(kOfxParamTypeDouble2D, "d2");
    check("paramDefine(Double2D)", d2 != nullptr);
    if (!d2) {
      return;
    }
    checkLabels(ps, d2->getPropHandle(), "param descriptor", "d2");
    OfxPropertySetHandle h = d2->getPropHandle();
    auto display = [&](double min0, double min1, double max0, double max1) {
      double mins[2] = { 0., 0. }, maxs[2] = { 0., 0. };
      return ps->propGetDoubleN(h, kOfxParamPropDisplayMin, 2, mins) == kOfxStatOK &&
             ps->propGetDoubleN(h, kOfxParamPropDisplayMax, 2, maxs) == kOfxStatOK &&
             mins[0] == min0 && mins[1] == min1 && maxs[0] == max0 && maxs[1] == max1;
    };
    const double dmin[2] = { 0., 0. }, dmax[2] = { 10., 10. };
    check("Double2D descriptor: propSetDoubleN(display range) = kOfxStatOK",
          ps->propSetDoubleN(h, kOfxParamPropDisplayMin, 2, dmin) == kOfxStatOK &&
          ps->propSetDoubleN(h, kOfxParamPropDisplayMax, 2, dmax) == kOfxStatOK && display(0., 0., 10., 10.));
    const double rmin[2] = { -5., -6. }, rmax[2] = { 5., 6. };
    check("Double2D descriptor: propSetDoubleN(kOfxParamPropMin, Max): the display range is the range",
          ps->propSetDoubleN(h, kOfxParamPropMin, 2, rmin) == kOfxStatOK &&
          ps->propSetDoubleN(h, kOfxParamPropMax, 2, rmax) == kOfxStatOK && display(-5., -6., 5., 6.));
    check("Double2D descriptor: propSetDouble(kOfxParamPropMin, index 1): that index only",
          ps->propSetDouble(h, kOfxParamPropMin, 1, -1.) == kOfxStatOK && display(-5., -1., 5., 6.));
    check("Double2D descriptor: a display range set after the range is kept",
          ps->propSetDoubleN(h, kOfxParamPropDisplayMin, 2, dmin) == kOfxStatOK && display(0., 0., 5., 6.));
    const double maxDouble = std::numeric_limits<double>::max();
    check("Double2D descriptor: propReset(kOfxParamPropMax): the display max is the default max",
          ps->propReset(h, kOfxParamPropMax) == kOfxStatOK && display(0., 0., maxDouble, maxDouble));
    d2->getProperties().setDoubleProperty(kOfxParamPropMin, -7., 0);
    check("Double2D descriptor: the host's setDoubleProperty(kOfxParamPropMin): the display min unchanged",
          d2->getProperties().getDoubleProperty(kOfxParamPropMin, 0) == -7. && display(0., 0., maxDouble, maxDouble));
    check("Double2D descriptor: propSetDouble(kOfxParamPropMin) again: the display min follows",
          ps->propSetDouble(h, kOfxParamPropMin, 0, -5.) == kOfxStatOK && display(-5., 0., maxDouble, maxDouble));
    check("Double2D descriptor: propSetDouble(kOfxParamPropDisplayMin) doesn't change the min",
          ps->propSetDouble(h, kOfxParamPropDisplayMin, 0, 1.) == kOfxStatOK &&
          d2->getProperties().getDoubleProperty(kOfxParamPropMin, 0) == -5.);

    // an instance: the same, and the host is told of the range, then of the display range
    TestDouble2D inst(*d2, &setInst);
    OfxPropertySetHandle ih = inst.getPropHandle();
    checkLabels(ps, ih, "param instance", "d2");
    checkInstanceLabelsSeenByHost(ps, inst);
    inst.calls.clear();
    check("Double2D instance: propSetDoubleN(kOfxParamPropMin): the display min follows; setRange(), then setDisplayRange()",
          ps->propSetDoubleN(ih, kOfxParamPropMin, 2, rmin) == kOfxStatOK && inst.calls == "range display " &&
          inst.getProperties().getDoubleProperty(kOfxParamPropDisplayMin, 0) == -5. &&
          inst.getProperties().getDoubleProperty(kOfxParamPropDisplayMin, 1) == -6.);
    inst.calls.clear();
    check("Double2D instance: propSetDouble(kOfxParamPropMax, index 0): that index only; setRange(), then setDisplayRange()",
          ps->propSetDouble(ih, kOfxParamPropMax, 0, 3.) == kOfxStatOK && inst.calls == "range display " &&
          inst.getProperties().getDoubleProperty(kOfxParamPropDisplayMax, 0) == 3. &&
          inst.getProperties().getDoubleProperty(kOfxParamPropDisplayMax, 1) == maxDouble);
    inst.calls.clear();
    check("Double2D instance: propSetDouble(kOfxParamPropDisplayMin): setDisplayRange() only",
          ps->propSetDouble(ih, kOfxParamPropDisplayMin, 0, 1.) == kOfxStatOK && inst.calls == "display ");
    // a host-side write (e.g. Natron's OfxParamToKnob::onMinMaxChanged(), which mirrors a knob's
    // new range): the display range stays, and the host is told of the range only
    inst.calls.clear();
    inst.getProperties().setDoubleProperty(kOfxParamPropMin, -9., 0);
    check("Double2D instance: the host's setDoubleProperty(kOfxParamPropMin): the display min unchanged, setRange() only",
          inst.calls == "range " && inst.getProperties().getDoubleProperty(kOfxParamPropMin, 0) == -9. &&
          inst.getProperties().getDoubleProperty(kOfxParamPropDisplayMin, 0) == 1.);
    inst.calls.clear();
    check("Double2D instance: then the plug-in's propSetDouble(kOfxParamPropMin): the display min follows",
          ps->propSetDouble(ih, kOfxParamPropMin, 0, -8.) == kOfxStatOK && inst.calls == "range display " &&
          inst.getProperties().getDoubleProperty(kOfxParamPropDisplayMin, 0) == -8.);

    // kOfxParamPropIncrement and kOfxParamPropDigits: "plugin parameter descriptor (read/write) and
    // instance (read/write)" (ofxParam.h), and the host is told
    inst.calls.clear();
    double increment = 0.;
    check("Double2D instance: propSetDouble(kOfxParamPropIncrement): setIncrement()",
          ps->propSetDouble(ih, kOfxParamPropIncrement, 0, 0.25) == kOfxStatOK && inst.calls == "increment " &&
          ps->propGetDouble(ih, kOfxParamPropIncrement, 0, &increment) == kOfxStatOK && increment == 0.25);
    inst.calls.clear();
    int digits = 0;
    check("Double2D instance: propSetInt(kOfxParamPropDigits): setDigits()",
          ps->propSetInt(ih, kOfxParamPropDigits, 0, 5) == kOfxStatOK && inst.calls == "digits " &&
          ps->propGetInt(ih, kOfxParamPropDigits, 0, &digits) == kOfxStatOK && digits == 5);

    // an integer param, whose range is int
    OfxPropertySetHandle ip = setInst.getParams().find("i")->second->getPropHandle();
    int idisplay = 0;
    check("Integer instance: propSetInt(kOfxParamPropMin): the display min follows",
          ps->propSetInt(ip, kOfxParamPropMin, 0, -3) == kOfxStatOK &&
          ps->propGetInt(ip, kOfxParamPropDisplayMin, 0, &idisplay) == kOfxStatOK && idisplay == -3);
  }

  /// the progress (ofxProgress.h) and timeline (ofxTimeLine.h) suites, one block for every handle:
  /// NULL and an effect descriptor are kOfxStatErrBadHandle (#187); a valid effect instance
  /// (instance, if not NULL: a real instance of a plug-in, HostSupport needs its binary to make
  /// one; #192, #201): a NULL label or message is an empty string; kOfxStatErrBadHandle, "the
  /// progress handle was invalid", without an ongoing progress (thrown by TestEffectInstance, as
  /// Natron does); gotoTime of NaN and of +-infinity, and a thrown kOfxStatErrValue, are
  /// kOfxStatErrValue ("the time was an illegal value"), another thrown status kOfxStatFailed;
  /// NULL outputs. (The #201 rows check the statuses the spec gives, in the middle of one
  /// progress and timeline sequence: they stay here.)
  void checkProgressAndTimeline(MyHost::Host &host, void *descriptor, MyHost::MyEffectInstance *myInstance)
  {
    const OfxProgressSuiteV1 *progress1 = (const OfxProgressSuiteV1 *)host.fetchSuite(kOfxProgressSuite, 1);
    const OfxProgressSuiteV2 *progress2 = (const OfxProgressSuiteV2 *)host.fetchSuite(kOfxProgressSuite, 2);
    const OfxTimeLineSuiteV1 *timeline = (const OfxTimeLineSuiteV1 *)host.fetchSuite(kOfxTimeLineSuite, 1);
    check("progress V1/V2 and timeline suites", progress1 && progress2 && timeline);
    if (!progress1 || !progress2 || !timeline) {
      return;
    }
    void *handles[2] = { NULL, descriptor };
    for (int i = 0; i < 2; ++i) {
      void *h = handles[i];
      double t = 0., t1 = 0., t2 = 0.;
      const bool bad =
        progress1->progressStart(h, "label") == kOfxStatErrBadHandle &&
        progress2->progressStart(h, "message", NULL) == kOfxStatErrBadHandle &&
        progress2->progressUpdate(h, 0.5) == kOfxStatErrBadHandle &&
        progress2->progressEnd(h) == kOfxStatErrBadHandle &&
        timeline->getTime(h, &t) == kOfxStatErrBadHandle &&
        timeline->gotoTime(h, 1.) == kOfxStatErrBadHandle &&
        timeline->getTimeBounds(h, &t1, &t2) == kOfxStatErrBadHandle;
      check(i == 0 ? "progress and timeline(NULL) = kOfxStatErrBadHandle" :
                     "progress and timeline(descriptor) = kOfxStatErrBadHandle", bad);
    }
    if (!myInstance) {
      return;
    }
    void *h = (void *)myInstance->getHandle();
    // a NULL label or message id is an empty string
    const size_t n = myInstance->getProgress().size();
    // V1 and V2 share progressUpdate and progressEnd (so the checks below are for both)
    check("progress V1 and V2: the same progressUpdate and progressEnd",
          progress1->progressUpdate == progress2->progressUpdate && progress1->progressEnd == progress2->progressEnd);
    // TestEffectInstance throws kOfxStatErrBadHandle without an ongoing progress: the suite returns it
    check("progressUpdate(instance, no progress started) = kOfxStatErrBadHandle", progress2->progressUpdate(h, 0.5) == kOfxStatErrBadHandle);
    check("progressEnd(instance, no progress started) = kOfxStatErrBadHandle", progress2->progressEnd(h) == kOfxStatErrBadHandle);
    check("progressUpdate V1(instance, no progress started) = kOfxStatErrBadHandle", progress1->progressUpdate(h, 0.5) == kOfxStatErrBadHandle);
    check("progressStart V1(instance, NULL label) = kOfxStatOK",
          progress1->progressStart(h, NULL) == kOfxStatOK && myInstance->getProgress().size() == n + 1 &&
          myInstance->getProgress().back().message.empty() && myInstance->getProgress().back().id.empty());
    check("progressEnd(instance) = kOfxStatOK", progress1->progressEnd(h) == kOfxStatOK && myInstance->getProgress().back().ends > 0);
    check("progressStart V2(instance, NULL message, NULL messageId) = kOfxStatOK",
          progress2->progressStart(h, NULL, NULL) == kOfxStatOK && myInstance->getProgress().size() == n + 2 &&
          myInstance->getProgress().back().message.empty() && myInstance->getProgress().back().id.empty());
    check("progressStart V2(instance, message, NULL messageId) = kOfxStatOK",
          progress2->progressStart(h, "message", NULL) == kOfxStatOK && myInstance->getProgress().size() == n + 3 &&
          myInstance->getProgress().back().message == "message" && myInstance->getProgress().back().id.empty());
    check("progressUpdate(instance) = kOfxStatOK", progress2->progressUpdate(h, 0.5) == kOfxStatOK);
    check("progressEnd V2(instance) = kOfxStatOK", progress2->progressEnd(h) == kOfxStatOK);
    check("progressUpdate(instance, after progressEnd) = kOfxStatErrBadHandle", progress2->progressUpdate(h, 0.5) == kOfxStatErrBadHandle);
    check("progressEnd(instance, after progressEnd) = kOfxStatErrBadHandle", progress2->progressEnd(h) == kOfxStatErrBadHandle);

    double t = -1., t1 = -1., t2 = -1.;
    check("gotoTime(instance, 3) = kOfxStatOK", timeline->gotoTime(h, 3.) == kOfxStatOK);
    check("gotoTime(instance, NaN) = kOfxStatErrValue", timeline->gotoTime(h, std::numeric_limits<double>::quiet_NaN()) == kOfxStatErrValue);
    check("gotoTime(instance, +infinity) = kOfxStatErrValue", timeline->gotoTime(h, std::numeric_limits<double>::infinity()) == kOfxStatErrValue);
    check("gotoTime(instance, -infinity) = kOfxStatErrValue", timeline->gotoTime(h, -std::numeric_limits<double>::infinity()) == kOfxStatErrValue);
    // a thrown kOfxStatErrValue is passed through; any other thrown status is kOfxStatFailed
    check("gotoTime(instance, 1e300), the host throws kOfxStatErrValue: kOfxStatErrValue", timeline->gotoTime(h, 1e300) == kOfxStatErrValue);
    check("gotoTime(instance, 12345), the host throws kOfxStatErrFatal: kOfxStatFailed", timeline->gotoTime(h, 12345.) == kOfxStatFailed);
    check("getTime(instance) = kOfxStatOK, the time before the refused times", timeline->getTime(h, &t) == kOfxStatOK && t == 3.);
    check("getTime(instance, NULL) = kOfxStatErrBadHandle", timeline->getTime(h, NULL) == kOfxStatErrBadHandle);
    check("getTimeBounds(instance) = kOfxStatOK", timeline->getTimeBounds(h, &t1, &t2) == kOfxStatOK && t1 <= t2);
    check("getTimeBounds(instance, NULL, &lastTime) = kOfxStatErrBadHandle", timeline->getTimeBounds(h, NULL, &t2) == kOfxStatErrBadHandle);
    check("getTimeBounds(instance, &firstTime, NULL) = kOfxStatErrBadHandle", timeline->getTimeBounds(h, &t1, NULL) == kOfxStatErrBadHandle);
  }

  /// OFXH_REQUIRE=1 (CI, and ctest's cpp-suiteHandleChecks): the checks that need a plug-in fail instead of
  /// being skipped (as in the GPU checks, gpuRenderChecks.h)
  bool required()
  {
    const char *r = std::getenv("OFXH_REQUIRE");
    return r && std::string(r) == "1";
  }

  /// ImageEffect::canRenderOnCPU() (#418), the CPU rule of the four GPU components'
  /// chooseRenderMode() and cpuRetryAllowed(), on instances of plugin (Invert, which doesn't set
  /// kOfxImageEffectPropCPURenderSupported). "needed" (kOfxImageEffectPropOpenGLRenderSupported:
  /// "this means that an plug-in has to have OpenGL support, without which it cannot work"): no
  /// CPU render with the default "true", the host's "true", the plug-in's "false" or after its
  /// propReset; the CPU with the plug-in's own "true" (Property::isSetByPlugin()), and one Warning
  /// (setLogHook()) for the plug-in, whatever the number of calls. "true" keeps the CPU. The other
  /// render support properties have no "needed" ("A host treats a plug-in's "needed" as "true"",
  /// #529): it says nothing about the CPU. The plug-in's write
  /// reaches the instances through the context descriptor (Describe, DescribeInContext) and a
  /// copy; a new Load and Describe (createInstance() after kOfxActionUnload) starts from a fresh
  /// descriptor. (A plug-in read from the plug-in cache isn't checked here: its descriptor has the
  /// cache's values, written by the host, so not the plug-in's, and createInstance() describes
  /// it with the same Load and Describe.) The warning goes through setLogHook()'s hook (installed
  /// here, then removed), not std::cerr. The program's first canRenderOnCPU() of this plug-in with
  /// an explicit CPU "true" (the warning is once per plug-in), with no other instance of the
  /// plug-in (it unloads it).
  void checkCPURenderRule(ImageEffect::PluginCache &cache, ImageEffect::ImageEffectPlugin *plugin)
  {
    const OfxPropertySuiteV1 *ps = (const OfxPropertySuiteV1 *)Property::GetSuite(1);
    const char *const cpu = kOfxImageEffectPropCPURenderSupported;
    auto pluginSet = [&](const ImageEffect::Instance *i) {
      const Property::Property *p = i ? i->getProps().fetchProperty(cpu) : nullptr;
      return p && p->isSetByPlugin();
    };
    LogCapture capture;
    std::unique_ptr<ImageEffect::Instance> instance(plugin->createInstance(kOfxImageEffectContextFilter, NULL));
    check("CPU rule: an instance", instance != nullptr);
    if (!instance) {
      return;
    }
    Property::Set &props = instance->getProps();
    OfxPropertySetHandle h = props.getHandle();
    {
      const char *const p = kOfxImageEffectPropOpenGLRenderSupported;
      const std::string name = std::string(p) + " \"needed\"";
      props.setStringProperty(p, "needed");
      check(name + ", the default CPU \"true\": no CPU render", !pluginSet(instance.get()) && !ImageEffect::canRenderOnCPU(*instance));
      props.setStringProperty(cpu, "true");
      check(name + ", the host's CPU \"true\": no CPU render", !ImageEffect::canRenderOnCPU(*instance));
      ps->propSetString(h, cpu, 0, "false");
      check(name + ", the plug-in's CPU \"false\": no CPU render", pluginSet(instance.get()) && !ImageEffect::canRenderOnCPU(*instance));
      ps->propSetString(h, cpu, 0, "true");
      check(name + ", the plug-in's CPU \"true\": the CPU", ImageEffect::canRenderOnCPU(*instance) && ImageEffect::canRenderOnCPU(*instance));
      ps->propReset(h, cpu);
      check(name + ", the plug-in's propReset of the CPU (\"true\"): no CPU render",
            props.getStringProperty(cpu) == "true" && !pluginSet(instance.get()) && !ImageEffect::canRenderOnCPU(*instance));
      ps->propSetString(h, cpu, 0, "true");
      props.setStringProperty(cpu, "true");
      check(name + ", the host's CPU \"true\" after the plug-in's: no CPU render", !ImageEffect::canRenderOnCPU(*instance));
      props.setStringProperty(p, "true");
      check(std::string(p) + " \"true\", the default CPU \"true\": the CPU", ImageEffect::canRenderOnCPU(*instance));
      props.setStringProperty(p, "false");
    }
    for (const char *p : { kOfxImageEffectPropCudaRenderSupported, kOfxImageEffectPropCudaStreamSupported,
                           kOfxImageEffectPropMetalRenderSupported, kOfxImageEffectPropMetalTextureSupported,
                           kOfxImageEffectPropOpenCLRenderSupported, kOfxImageEffectPropOpenCLSupported }) {
      props.setStringProperty(p, "needed");
      check(std::string(p) + " \"needed\", the default CPU \"true\": the CPU (no CPU aspect)", ImageEffect::canRenderOnCPU(*instance));
      props.setStringProperty(p, "false");
    }
    instance.reset();
    std::string log;
    const size_t warnings = capture.warnings("OFX: warning: " + plugin->getIdentifier() + " ", log);
    check("CPU rule: one Warning for the plug-in through setLogHook()'s hook, naming both properties and the outcome, "
          "nothing on std::cerr (" + log + capture.cerr.str() + ")",
          warnings == 1 && log.find("kOfxImageEffectPropOpenGLRenderSupported is \"needed\"") != std::string::npos &&
          log.find("kOfxImageEffectPropCPURenderSupported to \"true\": CPU renders are allowed") != std::string::npos &&
          capture.cerr.str().empty());

    // the plug-in's write on its context descriptor (Describe or DescribeInContext): the instances
    // and their copies have it
    ImageEffect::Descriptor *desc = plugin->getContext(kOfxImageEffectContextFilter);
    check("CPU rule: the filter descriptor", desc != nullptr);
    if (!desc) {
      return;
    }
    ps->propSetString(desc->getProps().getHandle(), cpu, 0, "true");
    instance.reset(plugin->createInstance(kOfxImageEffectContextFilter, NULL));
    check("the descriptor's CPU \"true\" set by the plug-in: the instance's is the plug-in's", pluginSet(instance.get()));
    TestEffectInstance *t = dynamic_cast<TestEffectInstance *>(instance.get());
    check("CPU rule: the instance is a TestEffectInstance (TestHost::newInstance())", t != nullptr);
    if (t) {
      const TestEffectInstance copy(*t);
      check("the descriptor's CPU \"true\" set by the plug-in: a copy of the instance's is the plug-in's", pluginSet(&copy));
    }
    instance.reset();
    // a new Load and Describe start from a fresh descriptor: nothing of an earlier load is the
    // plug-in's (Invert doesn't set the CPU). loadFromPlugin() (the scan's: the plug-in is loaded,
    // so no Describe) ends with kOfxActionUnload
    if (ImageEffect::gImageEffectHost->keepPluginsLoadedAfterScan()) {
      std::printf("skipped: the CPU rule after kOfxActionUnload (OFX_HOSTDEMO_KEEP_LOADED: no unload)\n");
      return;
    }
    const Property::Property *base = plugin->getDescriptor().getProps().fetchProperty(cpu);
    ps->propSetString(plugin->getDescriptor().getProps().getHandle(), cpu, 0, "true");
    cache.loadFromPlugin(plugin);
    check("the base descriptor's CPU \"true\" set by the plug-in, then kOfxActionUnload: still the plug-in's",
          base && base->isSetByPlugin());
    instance.reset(plugin->createInstance(kOfxImageEffectContextFilter, NULL));
    check("createInstance(): Load and Describe again: the descriptor's and a new instance's CPU aren't the plug-in's",
          instance && base && !base->isSetByPlugin() && !pluginSet(instance.get()));
  }

  /// ImageEffect::canRenderOnHost(), the rule of the plug-in scan (PluginCache::pluginSupported(),
  /// #529): "A host SHOULD NOT offer a plug-in that sets [kOfxImageEffectPropCPURenderSupported]
  /// to "false" if none of these GPU APIs is supported by both the host (on its descriptor) and
  /// the plug-in" (ofxGPURender.h). On the base descriptor of plugin (Invert) and the host
  /// descriptor, their values put back after each row: OpenGL "true" or "needed", the other render
  /// support properties "true" or a stray "needed" ("A host treats a plug-in's "needed" as
  /// "true""); not CUDA streams (they come on top of CUDA render), nor a "needed" of Metal
  /// textures or OpenCL Images (not one of their values). OpenGL "needed" with the host's OpenGL
  /// not "true": not offered, whatever the plug-in's CPU, also its own "true" (canRenderOnCPU()'s
  /// exception doesn't apply at the scan), on a fresh descriptor (the plug-in's write through the
  /// property suite, Property::isSetByPlugin()) and on one read from the plug-in cache (which
  /// doesn't keep isSetByPlugin()): the two scans agree. One Warning for the stray "needed" rows
  /// (GPU::warnStrayNeeded(), at the scan), unless checkCudaStreamArg() saw it first
  /// (gStrayNeededWarned).
  void checkOfferRule(ImageEffect::PluginCache &cache, ImageEffect::ImageEffectPlugin *plugin)
  {
    const OfxPropertySuiteV1 *ps = (const OfxPropertySuiteV1 *)Property::GetSuite(1);
    const char *const gl = kOfxImageEffectPropOpenGLRenderSupported;
    Property::Set &props = plugin->getDescriptor().getProps();
    Property::Set &host = ImageEffect::gImageEffectHost->getProperties();
    struct Setting { Property::Set *set; const char *name; const char *value; };
    std::string reason;
    /// canRenderOnHost() with settings applied (then put back), and its reason
    auto offered = [&](const std::vector<Setting> &settings) {
      std::vector<std::string> saved;
      for (const Setting &s : settings) {
        saved.push_back(s.set->getStringProperty(s.name));
        s.set->setStringProperty(s.name, s.value);
      }
      reason.clear();
      const bool ok = ImageEffect::canRenderOnHost(plugin->getDescriptor(), reason);
      for (size_t i = settings.size(); i-- > 0;) {
        settings[i].set->setStringProperty(settings[i].name, saved[i]);
      }
      return ok;
    };
    const char *const cpu = kOfxImageEffectPropCPURenderSupported;
    LogCapture capture;
    check("offer rule: the plug-in's CPU \"true\" (the default), no GPU API: offered", offered({}));
    check("offer rule: the plug-in's CPU \"false\", no GPU API: not offered, with a reason",
          !offered({ { &props, cpu, "false" } }) && reason.find(cpu) != std::string::npos);
    std::string scan;
    {
      const std::string saved = props.getStringProperty(cpu);
      props.setStringProperty(cpu, "false");
      const bool refused = !cache.pluginSupported(plugin, scan);
      props.setStringProperty(cpu, saved);
      check("offer rule: the plug-in scan's PluginCache::pluginSupported() refuses it (" + scan + ")",
            refused && scan.find(cpu) != std::string::npos);
      scan.clear();
      check("offer rule: ... and accepts it with its CPU \"true\"", cache.pluginSupported(plugin, scan));
    }
    const struct { const char *prop, *value; bool offered; } rows[] = {
      { kOfxImageEffectPropOpenGLRenderSupported, "true", true },
      { kOfxImageEffectPropOpenGLRenderSupported, "needed", true },
      { kOfxImageEffectPropCudaRenderSupported, "true", true },
      { kOfxImageEffectPropCudaRenderSupported, "needed", true }, // (stray: "true")
      { kOfxImageEffectPropMetalRenderSupported, "true", true },
      { kOfxImageEffectPropMetalRenderSupported, "needed", true },
      { kOfxImageEffectPropMetalTextureSupported, "true", true },
      { kOfxImageEffectPropMetalTextureSupported, "needed", false }, // (not one of its values)
      { kOfxImageEffectPropOpenCLRenderSupported, "true", true },
      { kOfxImageEffectPropOpenCLRenderSupported, "needed", true },
      { kOfxImageEffectPropOpenCLSupported, "true", true },
      { kOfxImageEffectPropCudaStreamSupported, "true", false }, // (not a render API)
    };
    for (const auto &r : rows) {
      const std::string name = std::string("offer rule: the plug-in's CPU \"false\" and ") + r.prop + " \"" + r.value + "\"";
      check(name + ", the host's \"true\": " + (r.offered ? "offered" : "not offered"),
            offered({ { &props, cpu, "false" }, { &props, r.prop, r.value }, { &host, r.prop, "true" } }) == r.offered);
      check(name + ", the host's \"false\": not offered",
            !offered({ { &props, cpu, "false" }, { &props, r.prop, r.value }, { &host, r.prop, "false" } }));
    }
    // OpenGL "needed" ("without which it cannot work"): the host's OpenGL decides, whatever the CPU
    for (const char *hostGL : { "true", "false" }) {
      const bool expected = std::strcmp(hostGL, "true") == 0;
      const std::string outcome = std::string(", the host's OpenGL \"") + hostGL + "\": " + (expected ? "offered" : "not offered");
      check("offer rule: OpenGL \"needed\", the default CPU \"true\"" + outcome,
            offered({ { &props, gl, "needed" }, { &host, gl, hostGL } }) == expected &&
            (expected || reason.find(gl) != std::string::npos));
      check("offer rule: OpenGL \"needed\", the CPU \"false\"" + outcome,
            offered({ { &props, cpu, "false" }, { &props, gl, "needed" }, { &host, gl, hostGL } }) == expected);
    }
    check("offer rule: the CPU \"false\", OpenGL \"needed\" and CUDA \"true\", the host's CUDA only: not offered",
          !offered({ { &props, cpu, "false" }, { &props, gl, "needed" }, { &props, kOfxImageEffectPropCudaRenderSupported, "true" },
                     { &host, gl, "false" }, { &host, kOfxImageEffectPropCudaRenderSupported, "true" } }));
    const std::string savedGL = props.getStringProperty(gl), savedCPU = props.getStringProperty(cpu);
    const Property::Property *ownCPU = props.fetchProperty(cpu, true);
    {
      // the fresh descriptor: the plug-in's own CPU "true" (through the property suite)
      ps->propSetString(props.getHandle(), cpu, 0, "true");
      const bool own = ownCPU && ownCPU->isSetByPlugin();
      check("offer rule (a fresh scan): OpenGL \"needed\", the plug-in's own CPU \"true\", the host's OpenGL \"false\": not offered",
            own && !offered({ { &props, gl, "needed" }, { &host, gl, "false" } }));
      check("offer rule (a fresh scan): ... the host's OpenGL \"true\": offered",
            own && offered({ { &props, gl, "needed" }, { &host, gl, "true" } }));
    }
    {
      // the same descriptor read from the plug-in cache (another PluginCache, as a host's next run)
      props.setStringProperty(gl, "needed");
      std::ostringstream written;
      PluginCache::getPluginCache()->writePluginCache(written);
      props.setStringProperty(gl, savedGL);
      props.setStringProperty(cpu, savedCPU);
      ImageEffect::Host *const effectHost = ImageEffect::gImageEffectHost;
      const std::string hostGL = host.getStringProperty(gl);
      for (const char *scanGL : { "false", "true" }) {
        host.setStringProperty(gl, scanGL);
        ImageEffect::PluginCache effects(effectHost);
        PluginCache other;
        effects.registerInCache(other);
        std::istringstream is(written.str());
        bool read = true;
        try {
          other.readCache(is);
        } catch (const std::runtime_error &) {
          read = false;
        }
        other.scanPluginFiles();
        ImageEffect::ImageEffectPlugin *cached = effects.getPluginById(plugin->getIdentifier());
        if (std::strcmp(scanGL, "false") == 0) {
          check("offer rule (a cached scan): OpenGL \"needed\", the plug-in's CPU \"true\", the host's OpenGL \"false\": "
                "not offered, as by the fresh scan", read && cached == nullptr);
        } else {
          const Property::Property *cachedCPU = cached ? cached->getDescriptor().getProps().fetchProperty(cpu, true) : nullptr;
          check("offer rule (a cached scan): ... the host's OpenGL \"true\": offered, from the cache (OpenGL \"needed\", "
                "the CPU \"true\" not the plug-in's)",
                read && cached && cached->getDescriptor().getProps().getStringProperty(gl) == "needed" &&
                cachedCPU && cachedCPU->getStringValue(0) == "true" && !cachedCPU->isSetByPlugin());
          host.setStringProperty(gl, "false");
          reason.clear();
          check("offer rule (a cached scan): ... and canRenderOnHost() of the cached descriptor with the host's OpenGL "
                "\"false\": not offered, as the fresh one",
                cached && !ImageEffect::canRenderOnHost(cached->getDescriptor(), reason) && reason.find(gl) != std::string::npos);
        }
        ImageEffect::gImageEffectHost = effectHost;
      }
      host.setStringProperty(gl, hostGL);
    }
    std::string log;
    const size_t warnings = capture.warnings("OFX: warning: " + plugin->getIdentifier() + " ", log);
    if (gStrayNeededWarned) {
      check("offer rule: no new Warning for the plug-in (its stray \"needed\" was warned about before), "
            "nothing on std::cerr (" + log + capture.cerr.str() + ")", warnings == 0 && capture.cerr.str().empty());
    } else {
      check("offer rule: the plug-in scan's one Warning for the plug-in's stray \"needed\" (on CUDA, the first row), "
            "nothing on std::cerr (" + log + capture.cerr.str() + ")",
            warnings == 1 && log.find(std::string(kOfxImageEffectPropCudaRenderSupported) + " \"needed\"") != std::string::npos &&
            log.find("treated as \"true\"") != std::string::npos && capture.cerr.str().empty());
      gStrayNeededWarned = true;
    }
  }

  /// a clip instance whose RoD is rod, and whose getRegionOfDefinitionStatus() returns
  /// rodStatus unless it is kOfxStatOK (a host that knows the RoD upstream failed, as Natron), or
  /// throws if rodThrows; it counts the image fetches that reach it
  class RoDClip : public ImageEffect::ClipInstance {
    std::string _s;
  public:
    OfxRectD rod = { 0., 0., 10., 10. };
    OfxStatus rodStatus = kOfxStatOK;
    bool rodThrows = false;
    int fetches = 0;
    RoDClip(ImageEffect::ClipDescriptor &d) : ImageEffect::ClipInstance(NULL, d), _s(kOfxBitDepthFloat) {}
    const std::string &getUnmappedBitDepth() const override { return _s; }
    const std::string &getUnmappedComponents() const override { return _s; }
    const std::string &getPremult() const override { return _s; }
#ifdef OFX_EXTENSIONS_NATRON
    OfxRectI getFormat() const override { OfxRectI r = { 0, 0, 1, 1 }; return r; }
#endif
    double getAspectRatio() const override { return 1.; }
    double getFrameRate() const override { return 25.; }
    void getFrameRange(double &s, double &e) const override { s = 0.; e = 1.; }
    const std::string &getFieldOrder() const override { return _s; }
    bool getConnected() const override { return true; }
    double getUnmappedFrameRate() const override { return 25.; }
    void getUnmappedFrameRange(double &s, double &e) const override { s = 0.; e = 1.; }
    bool getContinuousSamples() const override { return false; }
    ImageEffect::Image *getImage(OfxTime, const OfxRectD *) override { ++fetches; return NULL; }
#ifdef OFX_EXTENSIONS_NUKE
    ImageEffect::Image *getImagePlane(OfxTime, int, const std::string &, const OfxRectD *) override { ++fetches; return NULL; }
    OfxRectD getRegionOfDefinition(OfxTime, int) const override { return rod; }
    OfxStatus getRegionOfDefinitionStatus(OfxTime time, int view, OfxRectD &r) const override
    {
      if (rodThrows) {
        throw std::runtime_error("no RoD");
      }
      if (rodStatus != kOfxStatOK) {
        r = rod;
        return rodStatus;
      }
      return ImageEffect::ClipInstance::getRegionOfDefinitionStatus(time, view, r);
    }
#endif
#ifdef OFX_SUPPORTS_OPENGLRENDER
    ImageEffect::Texture *loadTexture(OfxTime, const char *, const OfxRectD *) override { ++fetches; return NULL; }
#endif
#ifdef OFX_EXTENSIONS_VEGAS
    ImageEffect::Image *getStereoscopicImage(OfxTime, int, const OfxRectD *) override { ++fetches; return NULL; }
#endif
#if defined(OFX_EXTENSIONS_VEGAS) || defined(OFX_EXTENSIONS_NUKE)
    void setView(int) override {}
#endif
    OfxRectD getRegionOfDefinition(OfxTime) const override { return rod; }
    OfxStatus getRegionOfDefinitionStatus(OfxTime time, OfxRectD &r) const override
    {
      if (rodThrows) {
        throw std::runtime_error("no RoD");
      }
      if (rodStatus != kOfxStatOK) {
        r = rod;
        return rodStatus;
      }
      return ImageEffect::ClipInstance::getRegionOfDefinitionStatus(time, r);
    }
  };

  /// clipGetRegionOfDefinition: "kOfxStatFailed - the region could not be determined"
  /// (ofxImageEffect.h): when the host says so (ClipInstance::getRegionOfDefinitionStatus()) or
  /// throws, at a NaN time, and for an invalid rectangle (x2 < x1, or a NaN coordinate) from the
  /// default; the host's kOfxStatErrMemory is passed on; an empty rectangle is a valid RoD. On a
  /// failure, the bounds are the empty rectangle
  void checkClipRegionOfDefinition(MyHost::Host &host)
  {
    const OfxImageEffectSuiteV1 *ies = (const OfxImageEffectSuiteV1 *)host.fetchSuite(kOfxImageEffectSuite, 1);
    check("image effect suite", ies != NULL);
    if (!ies) {
      return;
    }
    ImageEffect::ClipDescriptor desc(kOfxImageEffectSimpleSourceClipName);
    RoDClip clip(desc);
    const OfxImageClipHandle ch = clip.getHandle();
    const auto isEmpty = [](const OfxRectD &r) { return r.x1 == 0. && r.y1 == 0. && r.x2 == 0. && r.y2 == 0.; };
#ifdef OFX_EXTENSIONS_NUKE
    const FnOfxImageEffectPlaneSuiteV2 *planes = (const FnOfxImageEffectPlaneSuiteV2 *)host.fetchSuite(kFnOfxImageEffectPlaneSuite, 2);
    check("image plane suite V2", planes != NULL);
#endif
    const auto rodIs = [&](const std::string &what, OfxStatus expected, bool empty) {
      OfxRectD b = { 1., 2., 3., 4. };
      check("clipGetRegionOfDefinition, " + what,
            ies->clipGetRegionOfDefinition(ch, 0., &b) == expected && (empty ? isEmpty(b) : b.x2 == clip.rod.x2));
#ifdef OFX_EXTENSIONS_NUKE
      OfxRectD v = { 1., 2., 3., 4. };
      check("clipGetRegionOfDefinition V2 (view), " + what,
            planes && planes->clipGetRegionOfDefinition(ch, 0., 0, &v) == expected && (empty ? isEmpty(v) : v.x2 == clip.rod.x2));
#endif
    };
    rodIs("a RoD = kOfxStatOK", kOfxStatOK, false);
    clip.rod.x1 = clip.rod.y1 = clip.rod.x2 = clip.rod.y2 = 0.;
    rodIs("the empty RoD (a valid one) = kOfxStatOK", kOfxStatOK, true);
    clip.rod.x2 = -1.;
    rodIs("x2 < x1 = kOfxStatFailed, empty", kOfxStatFailed, true);
    clip.rod.x2 = std::numeric_limits<double>::quiet_NaN();
    rodIs("a NaN coordinate = kOfxStatFailed, empty", kOfxStatFailed, true);
    clip.rod.x2 = 10.;
    clip.rodStatus = kOfxStatFailed;
    rodIs("the host's kOfxStatFailed (the RoD upstream failed) = kOfxStatFailed, empty", kOfxStatFailed, true);
    clip.rodStatus = kOfxStatErrMemory;
    rodIs("the host's kOfxStatErrMemory = kOfxStatErrMemory, empty", kOfxStatErrMemory, true);
    clip.rodStatus = kOfxStatOK;
    clip.rodThrows = true;
    rodIs("the host throws = kOfxStatFailed, empty", kOfxStatFailed, true);
    clip.rodThrows = false;

    const double nan = std::numeric_limits<double>::quiet_NaN();
    OfxRectD b = { 1., 2., 3., 4. };
    check("clipGetRegionOfDefinition(NaN time) = kOfxStatFailed, empty",
          ies->clipGetRegionOfDefinition(ch, nan, &b) == kOfxStatFailed && isEmpty(b));
#ifdef OFX_EXTENSIONS_NUKE
    b.x1 = 1.;
    check("clipGetRegionOfDefinition V2 (view)(NaN time) = kOfxStatFailed, empty",
          planes && planes->clipGetRegionOfDefinition(ch, nan, 0, &b) == kOfxStatFailed && isEmpty(b));
#endif
  }

  /// a NaN time or region: the image fetches (clipGetImage and its variants) fail before they
  /// reach the host (which converts the region to ints), and set the handle to NULL, as on the
  /// other failures
  void checkClipNaNArguments(MyHost::Host &host)
  {
    const OfxImageEffectSuiteV1 *ies = (const OfxImageEffectSuiteV1 *)host.fetchSuite(kOfxImageEffectSuite, 1);
    if (!ies) {
      return;
    }
    ImageEffect::ClipDescriptor desc(kOfxImageEffectSimpleSourceClipName);
    RoDClip clip(desc);
    const OfxImageClipHandle ch = clip.getHandle();
    const double nan = std::numeric_limits<double>::quiet_NaN();
#ifdef OFX_EXTENSIONS_NUKE
    const FnOfxImageEffectPlaneSuiteV2 *planes = (const FnOfxImageEffectPlaneSuiteV2 *)host.fetchSuite(kFnOfxImageEffectPlaneSuite, 2);
#endif
    const OfxRectD region = { 0., 0., 1., 1. }, nanRegion = { 0., 0., nan, 1. };
    void *bad = &clip; // not NULL: the functions must set it to NULL
    OfxPropertySetHandle img = (OfxPropertySetHandle)bad;
    check("clipGetImage(NaN time) = kOfxStatFailed, NULL, not fetched",
          ies->clipGetImage(ch, nan, &region, &img) == kOfxStatFailed && img == NULL && clip.fetches == 0);
    img = (OfxPropertySetHandle)bad;
    check("clipGetImage(NaN region) = kOfxStatFailed, NULL, not fetched",
          ies->clipGetImage(ch, 0., &nanRegion, &img) == kOfxStatFailed && img == NULL && clip.fetches == 0);
    img = (OfxPropertySetHandle)bad;
    check("clipGetImage(no image) = kOfxStatFailed, NULL, fetched",
          ies->clipGetImage(ch, 0., &region, &img) == kOfxStatFailed && img == NULL && clip.fetches == 1);
#ifdef OFX_EXTENSIONS_NUKE
    img = (OfxPropertySetHandle)bad;
    check("clipGetImagePlane(NaN region) = kOfxStatFailed, NULL, not fetched",
          planes && planes->clipGetImagePlane(ch, 0., 0, kFnOfxImagePlaneColour, &nanRegion, &img) == kOfxStatFailed &&
          img == NULL && clip.fetches == 1);
#endif
#ifdef OFX_EXTENSIONS_VEGAS
    const OfxVegasStereoscopicImageSuiteV1 *stereo =
      (const OfxVegasStereoscopicImageSuiteV1 *)host.fetchSuite(kOfxVegasStereoscopicImageEffectSuite, 1);
    OfxRectD r = region, nr = nanRegion;
    img = (OfxPropertySetHandle)bad;
    check("clipGetStereoscopicImage(NaN time) = kOfxStatFailed, NULL, not fetched",
          stereo && stereo->clipGetStereoscopicImage(ch, nan, 0, &r, &img) == kOfxStatFailed && img == NULL && clip.fetches == 1);
    img = (OfxPropertySetHandle)bad;
    check("clipGetStereoscopicImage(NaN region) = kOfxStatFailed, NULL, not fetched",
          stereo && stereo->clipGetStereoscopicImage(ch, 0., 0, &nr, &img) == kOfxStatFailed && img == NULL && clip.fetches == 1);
#endif
#ifdef OFX_SUPPORTS_OPENGLRENDER
    const OfxImageEffectOpenGLRenderSuiteV1 *gl = (const OfxImageEffectOpenGLRenderSuiteV1 *)host.fetchSuite(kOfxOpenGLRenderSuite, 1);
    img = (OfxPropertySetHandle)bad;
    check("clipLoadTexture(NaN region) = kOfxStatFailed, NULL, not fetched",
          gl && gl->clipLoadTexture(ch, 0., NULL, &nanRegion, &img) == kOfxStatFailed && img == NULL && clip.fetches == 1);
#endif
  }

  /// image memory whose lock gives no memory (getPtr() is NULL), e.g. a host that can't page it
  /// back in; locks() is its lock count
  class NoMemory : public Memory::Instance {
  public:
    void *getPtr() override { return NULL; }
    int locks() const { return _locked; }
  };

  /// imageMemoryLock: "kOfxStatErrMemory, if there was not enough memory to satisfy the call,
  /// *returnedPtr is set to NULL" (ofxImageEffect.h); the lock that failed isn't counted, so the
  /// plug-in's next unlock balances a lock that succeeded
  void checkImageMemoryLockFailure(MyHost::Host &host)
  {
    const OfxImageEffectSuiteV1 *ies = (const OfxImageEffectSuiteV1 *)host.fetchSuite(kOfxImageEffectSuite, 1);
    if (!ies) {
      return;
    }
    NoMemory mem;
    void *ptr = &mem;
    check("imageMemoryLock(no memory) = kOfxStatErrMemory, NULL, not counted",
          ies->imageMemoryLock(mem.getHandle(), &ptr) == kOfxStatErrMemory && ptr == NULL && mem.locks() == 0);
  }

  /// the message suite (ofxMessage.h): a NULL message type or format can't be posted ("kOfxStatFailed -
  /// if the message could not be posted for some reason"), and neither can a message when there is no
  /// host; setPersistentMessage on a handle that isn't an effect instance is "kOfxStatErrBadHandle - the
  /// handle was rubbish". None of them reaches the host's vmessage() (hostDemo's would dereference the
  /// type) or prints the format. instance: an effect instance (NULL: its checks are skipped)
  void checkMessageSuite(MyHost::Host &host, ImageEffect::Instance *instance)
  {
    const OfxMessageSuiteV2 *ms = (const OfxMessageSuiteV2 *)host.fetchSuite(kOfxMessageSuite, 2);
    check("message suite V2", ms != NULL);
    if (!ms) {
      return;
    }
    std::vector<unsigned char> notAnEffect(2 * sizeof(ImageEffect::Instance), 0);
    void *h = &notAnEffect[0];
    check("message(NULL type) = kOfxStatFailed", ms->message(NULL, NULL, NULL, "x") == kOfxStatFailed);
    check("message(NULL format) = kOfxStatFailed", ms->message(NULL, kOfxMessageLog, NULL, NULL) == kOfxStatFailed);
    check("setPersistentMessage(not an effect, NULL format) = kOfxStatErrBadHandle",
          ms->setPersistentMessage(h, kOfxMessageError, NULL, NULL) == kOfxStatErrBadHandle);
    check("setPersistentMessage(NULL, NULL format) = kOfxStatErrBadHandle",
          ms->setPersistentMessage(NULL, kOfxMessageError, NULL, NULL) == kOfxStatErrBadHandle);
    ImageEffect::Host *saved = ImageEffect::gImageEffectHost;
    ImageEffect::gImageEffectHost = NULL;
    check("message(NULL handle, no host) = kOfxStatFailed", ms->message(NULL, kOfxMessageLog, NULL, "%s", "x") == kOfxStatFailed);
    ImageEffect::gImageEffectHost = saved;
    if (instance) {
      void *ih = instance->getHandle();
      check("message(instance, NULL type), (NULL format) = kOfxStatFailed",
            ms->message(ih, NULL, NULL, "x") == kOfxStatFailed && ms->message(ih, kOfxMessageLog, NULL, NULL) == kOfxStatFailed);
      check("setPersistentMessage(instance, NULL type), (NULL format) = kOfxStatFailed",
            ms->setPersistentMessage(ih, NULL, NULL, "x") == kOfxStatFailed &&
            ms->setPersistentMessage(ih, kOfxMessageError, NULL, NULL) == kOfxStatFailed);
    }
  }

  /// the checks on an effect instance of Support/Plugins/Invert, found in OFX_PLUGIN_PATH (the
  /// functional ones, and the regression checks that need it); descriptor: an effect descriptor,
  /// for the handle checks of the same suites
  void checkEffectInstance(MyHost::Host &host, OfxImageEffectHandle descriptor)
  {
    const char *path = std::getenv("OFX_PLUGIN_PATH");
    if (!path || !*path) {
      if (required()) {
        check("OFX_PLUGIN_PATH is set (OFXH_REQUIRE=1)", false);
      } else {
        std::printf("suiteHandleChecks: OFX_PLUGIN_PATH is not set: the effect instance checks are skipped\n");
      }
      checkProgressAndTimeline(host, (void *)descriptor, nullptr);
      checkMessageSuite(host, nullptr);
      Regression::abort(host, descriptor, nullptr);
      return;
    }
    const char *pluginId = "net.sf.openfx.invertPlugin"; // Support/Plugins/Invert, as hostDemo
    ImageEffect::PluginCache imageEffectPluginCache(&host);
    imageEffectPluginCache.registerInCache(*PluginCache::getPluginCache());
    PluginCache::getPluginCache()->scanPluginFiles();
    ImageEffect::ImageEffectPlugin *plugin = imageEffectPluginCache.getPluginById(pluginId);
    check((std::string("plug-in ") + pluginId + " in OFX_PLUGIN_PATH").c_str(), plugin != NULL);
    if (plugin) {
      checkOfferRule(imageEffectPluginCache, plugin); // first: the scan's stray "needed" Warning
    }
    ImageEffect::Instance *instance = plugin ? plugin->createInstance(kOfxImageEffectContextFilter, NULL) : NULL;
    MyHost::MyEffectInstance *myInstance = dynamic_cast<MyHost::MyEffectInstance *>(instance);
    check("createInstance", myInstance != NULL);
    CacheSnapshot snapshot; // for Regression::changedBinary() and cachedInvalidBinary()
    const std::string bundlePath = plugin ? plugin->getBinary()->getBundlePath() : std::string(); // for Regression::pluginPathRank()
    if (myInstance) {
      const OfxStatus stat = instance->createInstanceAction();
      check("createInstanceAction", stat == kOfxStatOK || stat == kOfxStatReplyDefault);

      snapshot = Regression::pluginCacheRescanAndRead(host, imageEffectPluginCache, *instance, pluginId);
      Regression::clips(instance);
      Regression::defaultRegionOfDefinition(imageEffectPluginCache);
      Regression::hostDepths(instance);
      Regression::twoComponentPixels(instance);
      checkGPUPropertyInheritance(host, plugin);
#ifdef OFX_EXTENSIONS_NATRON
      checkGPUPreference(host, plugin);
#endif

      TestEffectInstance *test = dynamic_cast<TestEffectInstance *>(instance);
      check("TestEffectInstance", test != NULL);
      if (test) {
        checkRenderInArgs(*test);
        Regression::abort(host, descriptor, test);
        checkInstanceCopy(*test);
        checkClipPreferencesDepths(host, *test);
        checkGPURenderScope(host, *test, *plugin);
        checkCudaStreamArg(host, *test);
        checkNeedsSyncing(*test);
        checkEffectInstanceReadOnly(*test);
#ifdef OFX_EXTENSIONS_NATRON
        checkTransformEdges(host, *test);
#endif
        checkOfferedArgs(*test);
      } else {
        Regression::abort(host, descriptor, nullptr);
      }
      {
        ImageEffect::Descriptor fresh(plugin);
        checkLabels((const OfxPropertySuiteV1 *)Property::GetSuite(1), fresh.getProps().getHandle(), "effect descriptor",
                    plugin->getIdentifier());
      }
      checkProgressAndTimeline(host, (void *)descriptor, myInstance);
      checkMessageSuite(host, instance);
      // before deleting the instance, while it is whole (ofxhImageEffect.h)
      instance->destroyInstanceAction();
    } else {
      checkProgressAndTimeline(host, (void *)descriptor, nullptr);
      checkMessageSuite(host, nullptr);
      Regression::abort(host, descriptor, nullptr);
    }
    delete instance;
    if (plugin) {
      checkCPURenderRule(imageEffectPluginCache, plugin);
    }
    PluginCache::clearPluginCache();
    if (!snapshot.xml.empty()) {
      Regression::changedBinary(host, snapshot, pluginId);
      Regression::cachedInvalidBinary(host, snapshot);
    }
    if (!bundlePath.empty()) {
      Regression::pluginPathRank(host, bundlePath, pluginId);
      Regression::aliasedBinaryRescan(host, bundlePath, pluginId);
    }
    Regression::cachedBinaryDeclinesHost(host);
    Regression::scanThrows(host);
  }
}

namespace {
  /// the "descriptor (read/write) and instance (read only)" properties are read-only on instances
  /// (refused with kOfxStatErrValue: the default ePluginReadOnlyEnforce policy), but writable on
  /// descriptors; kOfxParamPropGroupOpen stays writable on instances (ofxNatron.h, 4 and 9); #205
  /// (b9c68b7d)
  void checkParamInstanceReadOnly(const OfxParameterSuiteV1 *ps, const OfxPropertySuiteV1 *propSuite,
                                  TestSetDescriptor &setDesc, TestSetInstance &setInst,
                                  OfxParamHandle instParam, OfxParamHandle descParam)
  {
    OfxPropertySetHandle ip = NULL, dp = NULL;
    check("paramGetPropertySet(instance), (descriptor)",
          ps->paramGetPropertySet(instParam, &ip) == kOfxStatOK && ps->paramGetPropertySet(descParam, &dp) == kOfxStatOK);
    if (ip && dp) {
      check("propSetInt(descriptor, kOfxParamPropAnimates) = kOfxStatOK", propSuite->propSetInt(dp, kOfxParamPropAnimates, 0, 1) == kOfxStatOK);
      int animates = -1;
      check("propSetInt(instance, kOfxParamPropAnimates) = kOfxStatErrValue, unchanged",
            propSuite->propSetInt(ip, kOfxParamPropAnimates, 0, 0) == kOfxStatErrValue &&
            propSuite->propGetInt(ip, kOfxParamPropAnimates, 0, &animates) == kOfxStatOK && animates == 1);
      check("propReset(instance, kOfxParamPropAnimates) = kOfxStatErrValue", propSuite->propReset(ip, kOfxParamPropAnimates) == kOfxStatErrValue);
      check("propSetString(instance, kOfxParamPropScriptName) = kOfxStatErrValue", propSuite->propSetString(ip, kOfxParamPropScriptName, 0, "x") == kOfxStatErrValue);
      check("propSetInt(instance, kOfxParamPropCanUndo) = kOfxStatErrValue", propSuite->propSetInt(ip, kOfxParamPropCanUndo, 0, 0) == kOfxStatErrValue);
      check("propSetInt(instance, kOfxParamPropPersistant) = kOfxStatErrValue", propSuite->propSetInt(ip, kOfxParamPropPersistant, 0, 0) == kOfxStatErrValue);
      check("propSetString(instance, kOfxParamPropParent) = kOfxStatErrValue", propSuite->propSetString(ip, kOfxParamPropParent, 0, "g") == kOfxStatErrValue);
      check("propSetInt(instance, kOfxParamPropIsAnimating) = kOfxStatErrValue", propSuite->propSetInt(ip, kOfxParamPropIsAnimating, 0, 1) == kOfxStatErrValue);
      // ofxPropertiesByObject.rst (OFX 1.5.1): kOfxPropName and kOfxPropIcon are "read/write in the
      // descriptor, read only on an instance"
      const char *name = NULL;
      check("propSetString(instance, kOfxPropName) = kOfxStatErrValue, unchanged",
            propSuite->propSetString(ip, kOfxPropName, 0, "renamed") == kOfxStatErrValue &&
            propSuite->propGetString(ip, kOfxPropName, 0, &name) == kOfxStatOK && name && std::string(name) == "i");
      check("propSetString(descriptor, kOfxPropIcon) = kOfxStatOK", propSuite->propSetString(dp, kOfxPropIcon, 0, "i.svg") == kOfxStatOK);
      check("propSetString(instance, kOfxPropIcon) = kOfxStatErrValue", propSuite->propSetString(ip, kOfxPropIcon, 1, "i.png") == kOfxStatErrValue);
      // under ePluginReadOnlyWarn (Natron's policy), the write is accepted (with a warning)
      const Property::PluginReadOnlyPolicyEnum policy = Property::getPluginReadOnlyPolicy();
      Property::setPluginReadOnlyPolicy(Property::ePluginReadOnlyWarn);
      check("ePluginReadOnlyWarn: propSetInt(instance, kOfxParamPropCanUndo) = kOfxStatOK",
            propSuite->propSetInt(ip, kOfxParamPropCanUndo, 0, 0) == kOfxStatOK);
      Property::setPluginReadOnlyPolicy(policy);
      check("policy restored: propSetInt(instance, kOfxParamPropCanUndo) = kOfxStatErrValue",
            propSuite->propSetInt(ip, kOfxParamPropCanUndo, 0, 1) == kOfxStatErrValue);
      // the plug-in-writable instance properties stay writable
      check("propSetInt(instance, kOfxParamPropEnabled) = kOfxStatOK", propSuite->propSetInt(ip, kOfxParamPropEnabled, 0, 1) == kOfxStatOK);
      check("propSetString(instance, kOfxPropLabel) = kOfxStatOK", propSuite->propSetString(ip, kOfxPropLabel, 0, "label") == kOfxStatOK);
      // the host's C++ setters are not restricted
      Param::Instance *inst = setInst.getParams().find("i")->second;
      inst->getProperties().setIntProperty(kOfxParamPropIsAnimating, 1);
      check("host setIntProperty(instance, kOfxParamPropIsAnimating)", inst->getProperties().getIntProperty(kOfxParamPropIsAnimating) == 1);
    }
    // kOfxParamPropDefaultCoordinateSystem, on the non-normalised spatial double params: "read/write in the
    // descriptor, read only on an instance" (ofxPropertiesByObject.rst, OFX 1.5.1)
    OfxParamHandle spatialDesc = NULL;
    OfxPropertySetHandle sp = NULL;
    check("paramDefine(double2D spatial) = kOfxStatOK",
          ps->paramDefine(setDesc.getParamSetHandle(), kOfxParamTypeDouble2D, "spatial", &sp) == kOfxStatOK && sp != NULL &&
          ps->paramGetHandle(setDesc.getParamSetHandle(), "spatial", &spatialDesc, NULL) == kOfxStatOK);
    if (sp) {
      check("propSetString(descriptor, kOfxParamPropDoubleType, XY), (kOfxParamPropDefaultCoordinateSystem, normalised) = kOfxStatOK",
            propSuite->propSetString(sp, kOfxParamPropDoubleType, 0, kOfxParamDoubleTypeXY) == kOfxStatOK &&
            propSuite->propSetString(sp, kOfxParamPropDefaultCoordinateSystem, 0, kOfxParamCoordinatesNormalised) == kOfxStatOK);
      TestDouble2D spatial(*setDesc.getParams().find("spatial")->second, &setInst);
      const char *system = NULL;
      check("propSetString(instance, kOfxParamPropDefaultCoordinateSystem) = kOfxStatErrValue, unchanged",
            propSuite->propSetString(spatial.getPropHandle(), kOfxParamPropDefaultCoordinateSystem, 0,
                                     kOfxParamCoordinatesCanonical) == kOfxStatErrValue &&
            propSuite->propGetString(spatial.getPropHandle(), kOfxParamPropDefaultCoordinateSystem, 0, &system) == kOfxStatOK &&
            system && std::string(system) == kOfxParamCoordinatesNormalised);
    }
    // kOfxParamPropGroupOpen on a group instance: writable, and the host is told
    Param::Descriptor *groupDesc = setDesc.paramDefine(kOfxParamTypeGroup, "group");
    check("paramDefine(group)", groupDesc != NULL);
    if (groupDesc) {
      TestGroup group(*groupDesc, &setInst);
      check("propSetInt(group instance, kOfxParamPropGroupOpen) = kOfxStatOK, setOpen() called",
            propSuite->propSetInt(group.getPropHandle(), kOfxParamPropGroupOpen, 0, 0) == kOfxStatOK && group.opens == 1 &&
            group.getProperties().getIntProperty(kOfxParamPropGroupOpen) == 0);
      check("propSetString(group instance, kOfxParamPropParent) = kOfxStatErrValue",
            propSuite->propSetString(group.getPropHandle(), kOfxParamPropParent, 0, "g") == kOfxStatErrValue);
    }
  }

  /// kOfxParamPropColourManagement (next OFX release) on RGB and RGBA param descriptors, with a
  /// host that opts in (TestHost, as hostDemo: Host::supportsParamColourManagement()): "It
  /// defaults to ::kOfxParamColourManagementNone", and "A host that supports this property MUST
  /// accept all three values"; "A plug-in MUST NOT change it on a parameter instance"; "The
  /// property is ignored on parameter types other than RGB and RGBA" (#209: 9a2ee8f2, c0166f6e)
  void checkParamColourManagement(TestHost &host, const OfxParameterSuiteV1 *ps, const OfxPropertySuiteV1 *propSuite,
                                  TestSetDescriptor &setDesc, TestSetInstance &setInst, OfxPropertySetHandle dp)
  {
    OfxParamSetHandle descSet = setDesc.getParamSetHandle();
    check("TestHost::supportsParamColourManagement()", host.supportsParamColourManagement());
    const char *const colourTypes[] = { kOfxParamTypeRGBA, kOfxParamTypeRGB };
    const char *const colourNames[] = { "rgba", "rgb" };
    const char *const managements[] = { kOfxParamColourManagementManaged, kOfxParamColourManagementSRGB,
                                        kOfxParamColourManagementNone, kOfxParamColourManagementManaged };
    for (int t = 0; t < 2; ++t) {
      const std::string what = std::string("paramDefine(") + colourTypes[t] + ")";
      OfxPropertySetHandle cp = NULL;
      check((what + " = kOfxStatOK").c_str(), ps->paramDefine(descSet, colourTypes[t], colourNames[t], &cp) == kOfxStatOK && cp != NULL);
      if (!cp) {
        continue;
      }
      const char *value = NULL;
      check((what + ": kOfxParamPropColourManagement = kOfxParamColourManagementNone").c_str(),
            propSuite->propGetString(cp, kOfxParamPropColourManagement, 0, &value) == kOfxStatOK && value &&
            std::string(value) == kOfxParamColourManagementNone);
      for (int m = 0; m < 4; ++m) {
        value = NULL;
        check((what + ": propSetString(kOfxParamPropColourManagement, " + managements[m] + ") = kOfxStatOK, reads back").c_str(),
              propSuite->propSetString(cp, kOfxParamPropColourManagement, 0, managements[m]) == kOfxStatOK &&
              propSuite->propGetString(cp, kOfxParamPropColourManagement, 0, &value) == kOfxStatOK && value &&
              std::string(value) == managements[m]);
      }
    }
    Param::Descriptor *rgbaDesc = setDesc.getParams().count("rgba") ? setDesc.getParams().find("rgba")->second : NULL;
    if (rgbaDesc) {
      TestRGBA rgba(*rgbaDesc, &setInst);
      const char *value = NULL;
      check("RGBA instance: kOfxParamPropColourManagement = kOfxParamColourManagementManaged, from the descriptor",
            propSuite->propGetString(rgba.getPropHandle(), kOfxParamPropColourManagement, 0, &value) == kOfxStatOK && value &&
            std::string(value) == kOfxParamColourManagementManaged);
      check("RGBA instance: propSetString(kOfxParamPropColourManagement) = kOfxStatErrValue",
            propSuite->propSetString(rgba.getPropHandle(), kOfxParamPropColourManagement, 0, kOfxParamColourManagementSRGB) == kOfxStatErrValue);
    }
    const char *intValue = NULL;
    check("integer descriptor: no kOfxParamPropColourManagement (kOfxStatErrUnknown)",
          propSuite->propGetString(dp, kOfxParamPropColourManagement, 0, &intValue) == kOfxStatErrUnknown);

    // a host that doesn't opt in (the HostSupport default): "A host that does not implement it
    // will fail the set; in that case the plug-in MUST fall back to
    // ::kOfxParamColourManagementNone behaviour"
    {
      NoParamColourManagementHost noColourHost;
      ImageEffect::gImageEffectHost = &noColourHost;
      const char *const noNames[] = { "rgbaNoCM", "rgbNoCM" };
      for (int t = 0; t < 2; ++t) {
        const std::string what = std::string("host without param colour management: paramDefine(") + colourTypes[t] + ")";
        OfxPropertySetHandle cp = NULL;
        check((what + " = kOfxStatOK").c_str(), ps->paramDefine(descSet, colourTypes[t], noNames[t], &cp) == kOfxStatOK && cp != NULL);
        if (!cp) {
          continue;
        }
        const char *value = NULL;
        int dim = -1;
        check((what + ": no kOfxParamPropColourManagement").c_str(),
              propSuite->propGetString(cp, kOfxParamPropColourManagement, 0, &value) == kOfxStatErrUnknown &&
              propSuite->propGetDimension(cp, kOfxParamPropColourManagement, &dim) == kOfxStatErrUnknown);
        check((what + ": propSetString(kOfxParamPropColourManagement, Managed) = kOfxStatErrUnknown").c_str(),
              propSuite->propSetString(cp, kOfxParamPropColourManagement, 0, kOfxParamColourManagementManaged) == kOfxStatErrUnknown);
      }
      ImageEffect::gImageEffectHost = &host;
    }
  }

  /// Integer2D and Integer3D instances with a constant value, (1, 2) and (1, 2, 3)
  class TestInteger2D : public Param::Integer2DInstance {
  public:
    TestInteger2D(Param::Descriptor &d, Param::SetInstance *s) : Param::Integer2DInstance(d, s) {}
    OfxStatus get(int &x, int &y) override { x = 1; y = 2; return kOfxStatOK; }
    OfxStatus get(OfxTime, int &x, int &y) override { return get(x, y); }
    OfxStatus set(int, int) override { return kOfxStatOK; }
    OfxStatus set(OfxTime, int, int) override { return kOfxStatOK; }
  };
  class TestInteger3D : public Param::Integer3DInstance {
  public:
    TestInteger3D(Param::Descriptor &d, Param::SetInstance *s) : Param::Integer3DInstance(d, s) {}
    OfxStatus get(int &x, int &y, int &z) override { x = 1; y = 2; z = 3; return kOfxStatOK; }
    OfxStatus get(OfxTime, int &x, int &y, int &z) override { return get(x, y, z); }
    OfxStatus set(int, int, int) override { return kOfxStatOK; }
    OfxStatus set(OfxTime, int, int, int) override { return kOfxStatOK; }
  };

  /// kOfxParamInterpType (next OFX release) on the integer, double and colour params of every
  /// dimension: "Default - ::kOfxParamInterpTypeLinear", "plugin parameter descriptor (read/write)
  /// and instance (read only)". A plug-in may never set it: the value is then the table's Linear,
  /// and Property::isSetByPlugin() is false, so that a host can use its own default interpolation;
  /// a plug-in's value, Linear included, is isSetByPlugin(), and an instance keeps both. Not on
  /// the other params (Boolean, Choice, String; the parametric params' curves have their own).
  void checkParamInterpType(const OfxParameterSuiteV1 *ps, const OfxPropertySuiteV1 *propSuite, TestSetDescriptor &setDesc,
                            TestSetInstance &setInst)
  {
    OfxParamSetHandle descSet = setDesc.getParamSetHandle();
    const char *const types[] = { kOfxParamTypeInteger, kOfxParamTypeInteger2D, kOfxParamTypeInteger3D,
                                  kOfxParamTypeDouble, kOfxParamTypeDouble2D, kOfxParamTypeDouble3D,
                                  kOfxParamTypeRGB, kOfxParamTypeRGBA };
    const char *const values[] = { kOfxParamInterpTypeConstantStep, kOfxParamInterpTypeSmooth, kOfxParamInterpTypeLinear };
    auto setByPlugin = [](const Param::Base &p) {
      const Property::String *prop = p.getProperties().fetchStringProperty(kOfxParamInterpType);
      return prop && prop->isSetByPlugin();
    };
    for (const char *type : types) {
      const std::string name = std::string("interp") + type;
      const std::string what = std::string("paramDefine(") + type + ")";
      OfxPropertySetHandle cp = NULL;
      check(what + " = kOfxStatOK", ps->paramDefine(descSet, type, name.c_str(), &cp) == kOfxStatOK && cp != NULL);
      if (!cp) {
        continue;
      }
      Param::Descriptor *d = setDesc.getParams().find(name)->second;
      const char *value = NULL;
      int n = -1;
      check(what + ": kOfxParamInterpType of dimension 1, Linear, not set by the plug-in",
            propSuite->propGetDimension(cp, kOfxParamInterpType, &n) == kOfxStatOK && n == 1 &&
            propSuite->propGetString(cp, kOfxParamInterpType, 0, &value) == kOfxStatOK && value &&
            std::string(value) == kOfxParamInterpTypeLinear && !setByPlugin(*d));
      for (const char *v : values) {
        value = NULL;
        check(what + ": propSetString(kOfxParamInterpType, " + v + ") = kOfxStatOK, reads back, set by the plug-in",
              propSuite->propSetString(cp, kOfxParamInterpType, 0, v) == kOfxStatOK &&
              propSuite->propGetString(cp, kOfxParamInterpType, 0, &value) == kOfxStatOK && value &&
              std::string(value) == v && setByPlugin(*d));
      }
      check(what + ": propReset(kOfxParamInterpType): Linear, not set by the plug-in",
            propSuite->propReset(cp, kOfxParamInterpType) == kOfxStatOK &&
            propSuite->propGetString(cp, kOfxParamInterpType, 0, &value) == kOfxStatOK && value &&
            std::string(value) == kOfxParamInterpTypeLinear && !setByPlugin(*d));
    }
    // the instances: the descriptor's value, and whether the plug-in set it; read only
    Param::Descriptor *d2 = setDesc.getParams().find(std::string("interp") + kOfxParamTypeDouble2D)->second;
    Param::Descriptor *i3 = setDesc.getParams().find(std::string("interp") + kOfxParamTypeInteger3D)->second;
    Param::Descriptor *rgba = setDesc.getParams().find(std::string("interp") + kOfxParamTypeRGBA)->second;
    propSuite->propSetString(d2->getPropHandle(), kOfxParamInterpType, 0, kOfxParamInterpTypeLinear);
    propSuite->propSetString(i3->getPropHandle(), kOfxParamInterpType, 0, kOfxParamInterpTypeConstantStep);
    {
      TestDouble2D d2Inst(*d2, &setInst);
      TestInteger3D i3Inst(*i3, &setInst);
      TestRGBA rgbaInst(*rgba, &setInst);
      const struct { Param::Instance *inst; const char *what; const char *value; bool byPlugin; } insts[] = {
        { &d2Inst, "Double2D instance", kOfxParamInterpTypeLinear, true },
        { &i3Inst, "Integer3D instance", kOfxParamInterpTypeConstantStep, true },
        { &rgbaInst, "RGBA instance (never set)", kOfxParamInterpTypeLinear, false },
      };
      for (const auto &c : insts) {
        const char *value = NULL;
        check(std::string(c.what) + ": kOfxParamInterpType = " + c.value + ", from the descriptor, set by the plug-in: " +
              (c.byPlugin ? "yes" : "no"),
              propSuite->propGetString(c.inst->getPropHandle(), kOfxParamInterpType, 0, &value) == kOfxStatOK && value &&
              std::string(value) == c.value && setByPlugin(*c.inst) == c.byPlugin);
        check(std::string(c.what) + ": propSetString(kOfxParamInterpType) = kOfxStatErrValue (instance read only)",
              propSuite->propSetString(c.inst->getPropHandle(), kOfxParamInterpType, 0, kOfxParamInterpTypeSmooth) == kOfxStatErrValue);
      }
    }
    // the other params don't have it
    const char *const others[] = { kOfxParamTypeBoolean, kOfxParamTypeChoice, kOfxParamTypeString };
    for (const char *type : others) {
      const std::string name = std::string("noInterp") + type;
      OfxPropertySetHandle cp = NULL;
      int n = -1;
      check(std::string("paramDefine(") + type + "): no kOfxParamInterpType (kOfxStatErrUnknown)",
            ps->paramDefine(descSet, type, name.c_str(), &cp) == kOfxStatOK && cp != NULL &&
            propSuite->propGetDimension(cp, kOfxParamInterpType, &n) == kOfxStatErrUnknown);
    }
  }

  /// the statuses of the key functions, paramCopy, paramGetDerivative and paramGetIntegral on the
  /// params that have no keys, no value or no derivative:
  /// - a group or a page handle is a valid handle, of a param without keys: kOfxStatErrBadHandle is
  ///   only "if the parameter handle was invalid" (ofxParam.h, paramGetNumKeys to paramDeleteAllKeys);
  ///   their statuses are those of KeyframeParam's defaults;
  /// - paramCopy of a group, page or push button to one of its type copies nothing: kOfxStatOK
  ///   (its statuses are kOfxStatOK and kOfxStatErrBadHandle);
  /// - "Only double and colour params can have their derivatives found", "can be integrated"
  ///   (ofxParam.h): the integer params of any dimension return kOfxStatErrUnsupported, as the
  ///   other params without a derivative do (Instance::deriveV(), integrateV())
  void checkKeylessParams(const OfxParameterSuiteV1 *ps, TestSetDescriptor &setDesc, TestSetInstance &setInst)
  {
    const char *const types[] = { kOfxParamTypeGroup, kOfxParamTypePage, kOfxParamTypePushButton };
    const char *const names[] = { "keylessGroup", "keylessPage", "keylessButton" };
    for (int t = 0; t < 3; ++t) {
      Param::Descriptor *d = setDesc.paramDefine(types[t], names[t]);
      check(std::string("paramDefine(") + types[t] + ")", d != NULL);
      if (!d) {
        continue;
      }
      std::unique_ptr<Param::Instance> a, b;
      if (t == 0) {
        a.reset(new Param::GroupInstance(*d, &setInst));
        b.reset(new Param::GroupInstance(*d, &setInst));
      } else if (t == 1) {
        a.reset(new Param::PageInstance(*d, &setInst));
        b.reset(new Param::PageInstance(*d, &setInst));
      } else {
        a.reset(new Param::PushbuttonInstance(*d, &setInst));
        b.reset(new Param::PushbuttonInstance(*d, &setInst));
      }
      const OfxParamHandle h = a->getHandle();
      const std::string what = std::string(types[t]) + " instance: ";
      unsigned int n = 99;
      OfxTime time = -1.;
      int index = 99;
      check(what + "paramGetNumKeys = kOfxStatOK, 0", ps->paramGetNumKeys(h, &n) == kOfxStatOK && n == 0);
      check(what + "paramGetKeyTime = kOfxStatErrBadIndex", ps->paramGetKeyTime(h, 0, &time) == kOfxStatErrBadIndex);
      check(what + "paramGetKeyIndex = kOfxStatFailed, -1", ps->paramGetKeyIndex(h, 0., 0, &index) == kOfxStatFailed && index == -1);
      check(what + "paramDeleteKey = kOfxStatErrBadIndex", ps->paramDeleteKey(h, 0.) == kOfxStatErrBadIndex);
      check(what + "paramDeleteAllKeys = kOfxStatOK", ps->paramDeleteAllKeys(h) == kOfxStatOK);
      check(what + "paramGetNumKeys(NULL output) = kOfxStatErrBadHandle", ps->paramGetNumKeys(h, NULL) == kOfxStatErrBadHandle);
      check(what + "paramCopy(same type) = kOfxStatOK", ps->paramCopy(h, b->getHandle(), 0., NULL) == kOfxStatOK);
    }

    Param::Descriptor *i2 = setDesc.paramDefine(kOfxParamTypeInteger2D, "deriveInt2D");
    Param::Descriptor *i3 = setDesc.paramDefine(kOfxParamTypeInteger3D, "deriveInt3D");
    check("paramDefine(integer2D), (integer3D)", i2 != NULL && i3 != NULL);
    if (i2 && i3) {
      TestInteger2D int2D(*i2, &setInst);
      TestInteger3D int3D(*i3, &setInst);
      int x = 0, y = 0, z = 0;
      check("integer2D: paramGetDerivative, paramGetIntegral = kOfxStatErrUnsupported",
            ps->paramGetDerivative(int2D.getHandle(), 0., &x, &y) == kOfxStatErrUnsupported &&
            ps->paramGetIntegral(int2D.getHandle(), 0., 1., &x, &y) == kOfxStatErrUnsupported);
      check("integer3D: paramGetDerivative, paramGetIntegral = kOfxStatErrUnsupported",
            ps->paramGetDerivative(int3D.getHandle(), 0., &x, &y, &z) == kOfxStatErrUnsupported &&
            ps->paramGetIntegral(int3D.getHandle(), 0., 1., &x, &y, &z) == kOfxStatErrUnsupported);
    }
  }

#ifdef OFX_EXTENSIONS_NUKE
  /// a host that implements the view params of the Nuke extension
  class NukeViewParamsHost : public TestHost {
  public:
    virtual bool supportsNukeViewParams() const { return true; }
  };

  /// integer instances that store their value (the host's newParam() for a view chooser and a
  /// view pair)
  class TestStoredInteger : public Param::IntegerInstance {
    int _v = 0;
  public:
    TestStoredInteger(Param::Descriptor &d, Param::SetInstance *s) : Param::IntegerInstance(d, s) {}
    virtual OfxStatus get(int &v) { v = _v; return kOfxStatOK; }
    virtual OfxStatus get(OfxTime, int &v) { return get(v); }
    virtual OfxStatus set(int v) { _v = v; return kOfxStatOK; }
    virtual OfxStatus set(OfxTime, int v) { return set(v); }
  };
  class TestStoredInteger2D : public Param::Integer2DInstance {
    int _x = 0, _y = 0;
  public:
    TestStoredInteger2D(Param::Descriptor &d, Param::SetInstance *s) : Param::Integer2DInstance(d, s) {}
    virtual OfxStatus get(int &x, int &y) { x = _x; y = _y; return kOfxStatOK; }
    virtual OfxStatus get(OfxTime, int &x, int &y) { return get(x, y); }
    virtual OfxStatus set(int x, int y) { _x = x; _y = y; return kOfxStatOK; }
    virtual OfxStatus set(OfxTime, int x, int y) { return set(x, y); }
  };

  /// the view params of the Nuke extension (nuke/fnOfxExtensions.h): kFnOfxParamTypeViewChooser, a
  /// "1D int param", and kFnOfxParamTypeViewPair, a "2D int param". A host that doesn't implement
  /// them (the HostSupport default, hostDemo and so TestHost) doesn't know them: "kOfxStatErrUnknown
  /// - if the type is unknown" (ofxParam.h, paramDefine). A host that opts in
  /// (Host::supportsNukeViewParams()) defines them with the properties of an Integer and an
  /// Integer2D param, and its integer instances get and set their values; an unknown type stays
  /// unknown
  void checkNukeViewParams(TestHost &host, const OfxParameterSuiteV1 *ps, const OfxPropertySuiteV1 *propSuite,
                           TestSetDescriptor &setDesc, TestSetInstance &setInst)
  {
    OfxParamSetHandle descSet = setDesc.getParamSetHandle();
    const char *const types[] = { kFnOfxParamTypeViewChooser, kFnOfxParamTypeViewPair };
    const char *const names[] = { "viewChooser", "viewPair" };
    check("TestHost::supportsNukeViewParams() is false (hostDemo's)", !host.supportsNukeViewParams());
    for (int t = 0; t < 2; ++t) {
      OfxPropertySetHandle cp = (OfxPropertySetHandle)&setDesc;
      check(std::string("host without view params: paramDefine(") + types[t] + ") = kOfxStatErrUnknown, NULL",
            ps->paramDefine(descSet, types[t], names[t], &cp) == kOfxStatErrUnknown && cp == NULL);
    }
    check("host without view params: no descriptor", setDesc.getParams().count(names[0]) == 0 && setDesc.getParams().count(names[1]) == 0);

    NukeViewParamsHost viewHost;
    ImageEffect::gImageEffectHost = &viewHost;
    for (int t = 0; t < 2; ++t) {
      const int dim = t + 1;
      const std::string what = std::string("host with view params: paramDefine(") + types[t] + ")";
      OfxPropertySetHandle cp = NULL;
      check(what + " = kOfxStatOK", ps->paramDefine(descSet, types[t], names[t], &cp) == kOfxStatOK && cp != NULL);
      if (!cp) {
        continue;
      }
      const char *type = NULL;
      check(what + ": kOfxParamPropType", propSuite->propGetString(cp, kOfxParamPropType, 0, &type) == kOfxStatOK && type &&
            std::string(type) == types[t]);
      // the properties of an integer param of that dimension, with the spec's defaults
      const struct { const char *name; int value; } ints[] = {
        { kOfxParamPropDefault, 0 }, { kOfxParamPropMin, INT_MIN }, { kOfxParamPropMax, INT_MAX },
        { kOfxParamPropDisplayMin, INT_MIN }, { kOfxParamPropDisplayMax, INT_MAX } };
      for (const auto &p : ints) {
        int n = -1;
        bool ok = propSuite->propGetDimension(cp, p.name, &n) == kOfxStatOK && n == dim;
        for (int i = 0; ok && i < dim; ++i) {
          int v = -1;
          ok = propSuite->propGetInt(cp, p.name, i, &v) == kOfxStatOK && v == p.value;
        }
        check(what + ": " + p.name + " of dimension " + std::to_string(dim) + ", default " + std::to_string(p.value), ok);
      }
      int animates = -1;
      check(what + ": kOfxParamPropAnimates = 1 (an integer param's default)",
            propSuite->propGetInt(cp, kOfxParamPropAnimates, 0, &animates) == kOfxStatOK && animates == 1);
      int n = -1;
      if (dim == 2) {
        check(what + ": kOfxParamPropDimensionLabel of dimension 2",
              propSuite->propGetDimension(cp, kOfxParamPropDimensionLabel, &n) == kOfxStatOK && n == 2);
      }
      check(what + ": kOfxParamInterpType (integer params of any dimension)",
            propSuite->propGetDimension(cp, kOfxParamInterpType, &n) == kOfxStatOK && n == 1);
      for (int i = 0; i < dim; ++i) {
        check(what + ": propSetInt(kOfxParamPropDefault) = kOfxStatOK", propSuite->propSetInt(cp, kOfxParamPropDefault, i, i + 1) == kOfxStatOK);
      }
    }
    {
      OfxPropertySetHandle cp = (OfxPropertySetHandle)&setDesc;
      check("host with view params: paramDefine(unknown type) = kOfxStatErrUnknown, NULL",
            ps->paramDefine(descSet, "OfxParamTypeNoSuchType", "noSuchType", &cp) == kOfxStatErrUnknown && cp == NULL);
    }
    ImageEffect::gImageEffectHost = &host;

    // the instances (made with the host's integer instances): the descriptor's default, and the
    // values set and got through the param suite
    Param::Descriptor *chooserDesc = setDesc.getParams().count(names[0]) ? setDesc.getParams().find(names[0])->second : NULL;
    Param::Descriptor *pairDesc = setDesc.getParams().count(names[1]) ? setDesc.getParams().find(names[1])->second : NULL;
    if (chooserDesc) {
      TestStoredInteger chooser(*chooserDesc, &setInst);
      const OfxParamHandle h = chooser.getHandle();
      int def = -1, v = -1, vt = -1;
      check("view chooser instance: kOfxParamPropDefault, from the descriptor",
            propSuite->propGetInt(chooser.getPropHandle(), kOfxParamPropDefault, 0, &def) == kOfxStatOK && def == 1);
      check("view chooser instance: paramSetValue(2), paramGetValue and paramGetValueAtTime give 2",
            ps->paramSetValue(h, 2) == kOfxStatOK && ps->paramGetValue(h, &v) == kOfxStatOK && v == 2 &&
            ps->paramGetValueAtTime(h, 1., &vt) == kOfxStatOK && vt == 2);
    }
    if (pairDesc) {
      TestStoredInteger2D pair(*pairDesc, &setInst);
      const OfxParamHandle h = pair.getHandle();
      int x = -1, y = -1;
      check("view pair instance: paramSetValue(1, 3), paramGetValue gives (1, 3)",
            ps->paramSetValue(h, 1, 3) == kOfxStatOK && ps->paramGetValue(h, &x, &y) == kOfxStatOK && x == 1 && y == 3);
    }
  }
#endif

  /// the GPU components' pool of idle device resources (GPU::BufferPool, GPU::SessionResources;
  /// ofxhGPUPool.h), on fake resources and no device: reuse by key, the byte and count bounds, a
  /// failed make() that the idle resources' release lets work (the pool doesn't make a render fail
  /// that would work without it), a release that throws, and the session's endings
  void checkBufferPool()
  {
    using GPU::BufferPool;
    using GPU::PoolKey;
    using GPU::SessionResources;
    // the fake resources stay allocated until the end, so that no two have the same address
    std::vector<std::unique_ptr<int>> store;
    std::set<int *> live;
    bool throwOnRelease = false;
    const auto release = [&](void *r) {
      live.erase(static_cast<int *>(r));
      if (throwOnRelease) {
        throw std::runtime_error("release");
      }
    };
    const auto make = [&]() -> void * {
      store.push_back(std::make_unique<int>(0));
      live.insert(store.back().get());
      return store.back().get();
    };
    PoolKey a, b, big;
    a.bytes = 10;
    b.bytes = 10;
    b.kind = 1;  // (an image of the same bytes: another key)
    big.bytes = 60;
    {
      BufferPool pool(100, release);
      void *r = pool.take(a, make);
      pool.give(a, r);
      check("BufferPool: a resource given back is reused for its key", pool.take(a, make) == r);
      void *q = pool.take(b, make);
      check("BufferPool: and not for another key of the same bytes", q != r);
      pool.give(b, q);
      pool.give(a, r);
      void *s = pool.take(big, make);
      void *t = pool.take(big, make);
      pool.give(big, s);
      pool.give(big, t);
      GPUBufferPoolStats st = pool.stats();
      check("BufferPool: past maxBytes, the oldest idle ones released (b's, a's, then the first of 60 bytes)",
            st.idle == 1 && st.idleBytes == 60 && live.count(static_cast<int *>(q)) == 0 && live.count(static_cast<int *>(r)) == 0 &&
              live.count(static_cast<int *>(s)) == 0 && live.count(static_cast<int *>(t)) == 1);
      // make() fails while anything is idle, as a device without room for a new buffer
      bool failed = false;
      void *u = pool.take(a, [&]() -> void * {
        if (pool.stats().idle > 0) {
          failed = true;
          return nullptr;
        }
        return make();
      });
      st = pool.stats();
      check("BufferPool: a make() that fails while resources are idle: they are released and it works the 2nd time",
            failed && u && st.idle == 0 && live.count(static_cast<int *>(t)) == 0);
      pool.give(a, u);
      check("BufferPool: a make() that always fails: nullptr, the idle ones released",
            !pool.take(big, [] { return static_cast<void *>(nullptr); }) && pool.stats().idle == 0);
    }
    {
      BufferPool pool(1000, release, 3);
      std::vector<void *> r;
      for (int k = 0; k < 5; ++k) {
        r.push_back(pool.take(big, make));
      }
      for (void *x : r) {
        pool.give(big, x);
      }
      check("BufferPool: past maxIdle (3) within maxBytes, the oldest idle ones released",
            pool.stats().idle == 3 && live.count(static_cast<int *>(r[0])) == 0 && live.count(static_cast<int *>(r[1])) == 0 &&
              live.count(static_cast<int *>(r[4])) == 1);
    }
    check("BufferPool: its destruction releases the idle ones", live.empty());
    {
      // three of 10 bytes in a pool of 25: the third give() releases the first, then clear() the
      // other two, each release throwing
      BufferPool pool(25, release);
      std::vector<void *> r;
      for (int k = 0; k < 3; ++k) {
        r.push_back(make());
      }
      throwOnRelease = true;
      bool threw = false;
      try {
        for (void *x : r) {
          pool.give(a, x);
        }
        pool.clear();
      } catch (...) {
        threw = true;
      }
      throwOnRelease = false;
      check("BufferPool: a release that throws in give() and clear(): not passed on, the others released",
            !threw && pool.stats().idle == 0 && live.empty());
    }
    {
      BufferPool pool(100, release);
      {
        SessionResources session(pool);
        void *r = session.take(a, make);
        void *s = session.take(b, make);
        session.discard(s);
        check("SessionResources: discard() releases a resource at once", live.count(static_cast<int *>(s)) == 0 && live.size() == 1);
        check("SessionResources: all() has what it took and didn't discard", session.all() == std::vector<void *>{ r });
        session.end(SessionResources::Ending::Keep);
        check("SessionResources: end(Keep) gives them back to the pool", pool.stats().idle == 1 && live.size() == 1);
        check("SessionResources: the next session reuses it", session.take(a, make) == r && pool.stats().idle == 0);
        session.end(SessionResources::Ending::Release);
        check("SessionResources: end(Release) releases them", live.empty() && pool.stats().idle == 0);
        session.take(a, make);
      }
      check("SessionResources: its destruction releases what it didn't end", live.empty() && pool.stats().idle == 0);
      void *leaked = nullptr;
      {
        SessionResources session(pool);
        leaked = session.take(a, make);
        session.end(SessionResources::Ending::Leak);
      }
      check("SessionResources: end(Leak) neither keeps nor releases", live.size() == 1 && pool.stats().idle == 0);
      release(leaked);
    }
  }

  /// the staging host buffers of a device (GPU::HostStaging; ofxhGPUPool.h), which the copies of
  /// top-down rows and of misaligned OpenCL Image rows use: get() gives a new buffer, then the one
  /// given back (the smallest idle one that is large enough, and at most twice as large), never one
  /// in use; the bound on the
  /// idle bytes and on their number releases the oldest; a buffer larger than the bound, or any
  /// with a bound of 0, isn't kept; clear() frees the idle ones, and a buffer in use stays valid,
  /// also after the HostStaging is gone
  void checkHostStaging()
  {
    std::shared_ptr<char> outlives;  // (given back after its HostStaging is gone)
    {
      GPU::HostStaging staging(1000);
      std::shared_ptr<char> a = staging.get(100);
      char *pa = a.get();
      std::memset(pa, 0x5a, 100);
      std::shared_ptr<char> b = staging.get(100);
      check("HostStaging: two buffers in use are different", a && b && a.get() != b.get());
      a.reset();
      GPUBufferPoolStats s = staging.stats();
      check("HostStaging: one given back is idle", s.idle == 1 && s.idleBytes == 100 && s.allocations == 2);
      std::shared_ptr<char> c = staging.get(60);
      check("HostStaging: get(60) gives the idle buffer of 100 bytes again, not zeroed",
            c.get() == pa && static_cast<unsigned char>(c.get()[99]) == 0x5a && staging.stats().reuses == 1 &&
              staging.stats().idle == 0);
      std::shared_ptr<char> d = staging.get(200);
      check("HostStaging: get(200) with none idle large enough makes one", d && d.get() != pa && d.get() != b.get() &&
            staging.stats().allocations == 3);
      char *pc = c.get(), *pd = d.get();
      c.reset();
      d.reset();
      std::shared_ptr<char> e = staging.get(50);
      check("HostStaging: of the idle 100 and 200 bytes, get(50) gives the smallest", e.get() == pc);
      std::shared_ptr<char> f = staging.get(150);
      check("HostStaging: get(150) then the 200 bytes", f.get() == pd);
      e.reset();
      f.reset();
      b.reset();
      s = staging.stats();
      check("HostStaging: three idle buffers, 400 bytes", s.idle == 3 && s.idleBytes == 400);
      std::shared_ptr<char> block = staging.get(40);
      s = staging.stats();
      check("HostStaging: get(40) takes no idle buffer more than twice as large: it makes one",
            block && block.get() != pc && block.get() != pd && s.idle == 3 && s.allocations == 4);
      block.reset();
      std::shared_ptr<char> g = staging.get(700);
      g.reset();
      s = staging.stats();
      check("HostStaging: beyond the bound (1000 bytes), the oldest idle ones are released",
            s.idleBytes <= 1000 && s.idle < 4 && s.idleBytes >= 700);
      std::shared_ptr<char> h = staging.get(2000);
      h.reset();
      check("HostStaging: a buffer larger than the bound isn't kept", staging.stats().idleBytes <= 1000);
      staging.clear();
      std::vector<std::shared_ptr<char>> many;
      for (std::size_t i = 0; i < GPU::HostStaging::kMaxIdle + 4; ++i) {
        many.push_back(staging.get(1));
      }
      many.clear();
      check("HostStaging: at most kMaxIdle idle buffers, whatever their bytes",
            staging.stats().idle == static_cast<int>(GPU::HostStaging::kMaxIdle));
      std::shared_ptr<char> held = staging.get(10);
      std::memset(held.get(), 0x33, 10);
      staging.clear();
      s = staging.stats();
      check("HostStaging: clear() frees the idle ones; one in use stays valid",
            s.idle == 0 && s.idleBytes == 0 && held.get()[9] == 0x33);
      outlives = staging.get(10);
    }
    // (still valid, and freed by its deleter, which keeps the HostStaging's state alive)
    std::memset(outlives.get(), 0x44, 10);
    outlives.reset();
    GPU::HostStaging none(0);
    std::shared_ptr<char> a = none.get(16);
    a.reset();
    check("HostStaging(0): nothing kept idle", none.stats().idle == 0 && none.stats().idleBytes == 0);
    std::shared_ptr<char> b = none.get(16);
    check("HostStaging(0): each get() makes a buffer", b && none.stats().allocations == 2 && none.stats().reuses == 0);
  }

  /// the fill host buffers of a device (GPU::HostFill; ofxhGPUPool.h), which the output uploads of
  /// the fallbacks read: the pattern's bytes in memory order, repeated (0: all zeros), one buffer
  /// per pattern, grown on demand, and a buffer that a copy holds stays valid and unchanged after a
  /// growth or clear() replaced it; fillPattern() ends with a partial pattern when the size isn't a
  /// multiple of 4
  void checkHostFill()
  {
    GPU::HostFill fills;
    const auto filled = [](const std::shared_ptr<const char> &p, std::size_t n, std::uint32_t pattern) {
      if (!p) {
        return false;
      }
      unsigned char bytes[4];
      std::memcpy(bytes, &pattern, sizeof bytes);
      for (std::size_t i = 0; i < n; ++i) {
        if (static_cast<unsigned char>(p.get()[i]) != bytes[i % 4]) {
          return false;
        }
      }
      return true;
    };
    const std::uint32_t nan = 0x7fc0cdcdU;
    const std::shared_ptr<const char> zeros = fills.get(100, 0);
    check("HostFill: get(100, 0) gives 100 zero bytes", filled(zeros, 100, 0));
    check("HostFill: get(50, 0) after get(100, 0) gives the same buffer", fills.get(50, 0) == zeros);
    const std::shared_ptr<const char> pattern = fills.get(100, nan);
    check("HostFill: get(100, 0x7fc0cdcd) gives another buffer, the pattern's bytes repeated",
          pattern && pattern != zeros && filled(pattern, 100, nan));
    check("HostFill: get(50, 0) and get(40, 0x7fc0cdcd) then give the buffers of each pattern",
          fills.get(50, 0) == zeros && fills.get(40, nan) == pattern);
    const std::shared_ptr<const char> large = fills.get(1000, 0);
    check("HostFill: get(1000, 0) after get(100, 0) gives a new buffer of 1000 zero bytes",
          large && large != zeros && filled(large, 1000, 0));
    check("HostFill: the buffer held before the growth stays valid and zero", filled(zeros, 100, 0));
    check("HostFill: get(100, 0) after the growth gives the larger buffer, the pattern's is unchanged",
          fills.get(100, 0) == large && fills.get(100, nan) == pattern);
    fills.clear();
    check("HostFill: after clear(), the held buffers stay valid and unchanged",
          filled(large, 1000, 0) && filled(pattern, 100, nan));
    const std::shared_ptr<const char> again = fills.get(10, nan);
    check("HostFill: get(10, 0x7fc0cdcd) after clear() gives a new buffer of the pattern",
          again && again != pattern && filled(again, 10, nan));
    char tail[7] = { 0, 0, 0, 0, 0, 0, 0 };
    GPU::fillPattern(tail, sizeof tail, 0x04030201U);
    const std::uint32_t one = 0x04030201U;
    unsigned char b[4];
    std::memcpy(b, &one, sizeof b);
    check("fillPattern() of 7 bytes: the pattern, then its first 3 bytes",
          std::memcmp(tail, b, 4) == 0 && std::memcmp(tail + 4, b, 3) == 0);
    // a pattern of 4 equal bytes (0 included): a memset of all the bytes, the tail too
    for (const std::uint32_t same : { 0U, 0xcdcdcdcdU }) {
      char s[7] = { 1, 1, 1, 1, 1, 1, 1 };
      GPU::fillPattern(s, sizeof s, same);
      const std::vector<char> expected(sizeof s, static_cast<char>(same & 0xffU));
      check("fillPattern() of 7 bytes of a pattern of equal bytes (" + std::to_string(same & 0xffU) + "): all of them",
            std::memcmp(s, expected.data(), sizeof s) == 0);
    }
  }

  /// the memory suite (ofxMemory.h; #204): "Allocated memory will be aligned for any use", and a
  /// large block keeps malloc()'s alignment; 0 bytes; too large is kOfxStatErrMemory with a NULL
  /// output; NULL outputs and pointers are kOfxStatErrBadHandle. (memoryFree of a pointer that
  /// memoryAlloc didn't return: Regression::memoryFree().)
  void checkMemorySuite(MyHost::Host &host)
  {
    const OfxMemorySuiteV1 *mem = (const OfxMemorySuiteV1 *)host.fetchSuite(kOfxMemorySuite, 1);
    check("memory suite", mem != NULL);
    if (mem) {
      void *p = NULL;
      check("memoryAlloc(100) = kOfxStatOK", mem->memoryAlloc(NULL, 100, &p) == kOfxStatOK && p != NULL);
      // "Allocated memory will be aligned for any use."
      check("memoryAlloc: aligned for any use", p && (size_t)p % 16 == 0);
      // the header is 64 bytes: the data pointer and malloc()'s pointer agree modulo 64, so a large
      // block keeps the page (or 64-byte) alignment that malloc() gives it
      void *big = NULL;
      const size_t bigSize = 4 << 20;
      check("memoryAlloc(4 MB) = kOfxStatOK", mem->memoryAlloc(NULL, bigSize, &big) == kOfxStatOK && big != NULL);
      if (big) {
        void *m = std::malloc(bigSize + 64); // what malloc() gives a block of that size
        check("memoryAlloc(4 MB): the same alignment modulo 64 as malloc()", m && (size_t)big % 64 == (size_t)m % 64);
        std::free(m);
        check("memoryFree(4 MB) = kOfxStatOK", mem->memoryFree(big) == kOfxStatOK);
      }
      if (p) {
        check("memoryFree(memoryAlloc's pointer) = kOfxStatOK", mem->memoryFree(p) == kOfxStatOK);
      }
      p = NULL;
      check("memoryAlloc(0) = kOfxStatOK", mem->memoryAlloc(NULL, 0, &p) == kOfxStatOK && p != NULL && mem->memoryFree(p) == kOfxStatOK);
      p = &host;
      check("memoryAlloc(too large) = kOfxStatErrMemory, NULL", mem->memoryAlloc(NULL, (size_t)-1, &p) == kOfxStatErrMemory && p == NULL);
      check("memoryAlloc(NULL output) = kOfxStatErrBadHandle", mem->memoryAlloc(NULL, 1, NULL) == kOfxStatErrBadHandle);
      check("memoryFree(NULL) = kOfxStatErrBadHandle", mem->memoryFree(NULL) == kOfxStatErrBadHandle);
    }
  }
}

namespace {
  /// the value at time t of the TestString, TestStrChoice and TestBytesValue params: the frame, then
  /// padding (longer than a short-string buffer, so that a shared buffer would be reallocated)
  std::string valueAt(OfxTime t) { return std::to_string((int)t) + std::string(64, '.'); }

  // (not "Base": MSVC without /permissive-, its C++17 default, looks the name up when the template is
  // instantiated and finds the injected-class-name of Param::Base, a base of every Param::Instance,
  // instead of this template parameter)
  template <class StringParam> class TestStringValue : public StringParam {
  public:
    TestStringValue(Param::Descriptor &d, Param::SetInstance *s) : StringParam(d, s) {}
    virtual OfxStatus get(std::string &v) { v = valueAt(0.); return kOfxStatOK; }
    virtual OfxStatus get(OfxTime t, std::string &v) { v = valueAt(t); return kOfxStatOK; }
    virtual OfxStatus set(const char *) { return kOfxStatOK; }
    virtual OfxStatus set(OfxTime, const char *) { return kOfxStatOK; }
  };

  class TestBytesValue : public Param::BytesInstance {
  public:
    TestBytesValue(Param::Descriptor &d, Param::SetInstance *s) : Param::BytesInstance(d, s) {}
    virtual OfxStatus get(std::vector<unsigned char> &v) { return get(0., v); }
    virtual OfxStatus get(OfxTime t, std::vector<unsigned char> &v)
    {
      const std::string s = valueAt(t);
      v.assign(s.begin(), s.end());
      return kOfxStatOK;
    }
    virtual OfxStatus set(const unsigned char *, size_t) { return kOfxStatOK; }
    virtual OfxStatus set(OfxTime, const unsigned char *, size_t) { return kOfxStatOK; }
  };

  /// whether paramGetValueAtTime of a string-valued param (a const char *) or a bytes param (an
  /// OfxBytes) at t gives valueAt(t), still intact after a yield (the other threads' reads)
  bool readsValueAt(const OfxParameterSuiteV1 *ps, OfxParamHandle h, bool bytes, OfxTime t)
  {
    OfxStatus st = kOfxStatFailed;
    const char *data = NULL;
    size_t length = 0;
    if (bytes) {
      OfxBytes b = { NULL, 0 };
      st = ps->paramGetValueAtTime(h, t, &b);
      data = (const char *)b.data;
      length = b.length;
    } else {
      st = ps->paramGetValueAtTime(h, t, &data);
      length = data ? std::strlen(data) : 0;
    }
    std::this_thread::yield();
    return st == kOfxStatOK && data && std::string(data, length) == valueAt(t);
  }

  /// Concurrent reads of one string, custom, string-choice or bytes param (#422): "a main and render
  /// thread may both simultaneously attempt to access a parameter from a single effect instance. The
  /// locking should ... not block on read/read access" (ofxThreadSafety.rst), and a returned value
  /// string is valid "until the next OFX API function is called" (ofxCoreAPI.rst). Four threads read
  /// the param at their own time: each must get its own value, intact after the others' reads (a
  /// value the plug-in still holds while the others read). With one buffer per param, the threads
  /// wrote it at once (a data race, which ThreadSanitizer shows), and a thread could read another's
  /// value.
  void checkConcurrentValueReads(const OfxParameterSuiteV1 *ps, TestSetDescriptor &setDesc, TestSetInstance &setInst)
  {
    struct Case { const char *type, *name; bool bytes; };
    const Case cases[] = { { kOfxParamTypeString, "concurrentString", false },
                           { kOfxParamTypeCustom, "concurrentCustom", false },
                           { kOfxParamTypeStrChoice, "concurrentStrChoice", false },
                           { kOfxParamTypeBytes, "concurrentBytes", true } };
    for (const Case &c : cases) {
      Param::Descriptor *d = setDesc.paramDefine(c.type, c.name);
      check((std::string("concurrent reads: paramDefine(") + c.type + ")").c_str(), d != NULL);
      if (!d) {
        continue;
      }
      std::unique_ptr<Param::Instance> inst;
      if (c.bytes) {
        inst.reset(new TestBytesValue(*d, &setInst));
      } else if (std::string(c.type) == kOfxParamTypeStrChoice) {
        inst.reset(new TestStringValue<Param::StrChoiceInstance>(*d, &setInst));
      } else if (std::string(c.type) == kOfxParamTypeCustom) {
        inst.reset(new TestStringValue<Param::CustomInstance>(*d, &setInst));
      } else {
        inst.reset(new TestStringValue<Param::StringInstance>(*d, &setInst));
      }
      const OfxParamHandle h = inst->getHandle();
      std::atomic<int> bad(0);
      std::vector<std::thread> readers;
      for (int t = 1; t <= 4; ++t) {
        readers.emplace_back([&, t] {
          for (int i = 0; i < 2000; ++i) {
            if (!readsValueAt(ps, h, c.bytes, (OfxTime)t)) {
              ++bad;
            }
          }
        });
      }
      for (auto &r : readers) {
        r.join();
      }
      check((std::string("concurrent reads of a ") + c.type + " param by four threads at their own times: each "
             "gets its own value, intact while the others read").c_str(),
            bad == 0 && readsValueAt(ps, h, c.bytes, 0.));
    }
  }

  /// the paramDefine status of a parametric param on a host that offers no parametric parameter suite
  /// (in every build: HostSupport without OFX_SUPPORTS_PARAMETRIC too, e.g. the example OFF)
  void checkParametricStatuses(const OfxParameterSuiteV1 *ps, TestSetDescriptor &setDesc)
  {
    OfxPropertySetHandle props = NULL;
    // "kOfxStatErrUnsupported - if the type is known but unsupported" (ofxParam.h)
    check("parametric: paramDefine = kOfxStatErrUnsupported without the suite",
          ps->paramDefine(setDesc.getParamSetHandle(), kOfxParamTypeParametric, "unsupported", &props) ==
              kOfxStatErrUnsupported && setDesc.getParams().count("unsupported") == 0);
    // hostDemo --ofx11: an OFX 1.1 host, without the suite and without
    // kOfxParamHostPropSupportsParametricAnimation (both OFX 1.2), doesn't know the type:
    // "kOfxStatErrUnknown - if the type is unknown" (ofxParam.h)
    ImageEffect::Host *host = ImageEffect::gImageEffectHost;
    TestHost ofx11;
    ofx11.restrictToOFX11();
    ImageEffect::gImageEffectHost = &ofx11;
    check("parametric: paramDefine = kOfxStatErrUnknown on an OFX 1.1 host (hostDemo --ofx11)",
          ps->paramDefine(setDesc.getParamSetHandle(), kOfxParamTypeParametric, "ofx11", &props) ==
              kOfxStatErrUnknown && setDesc.getParams().count("ofx11") == 0);
    ImageEffect::gImageEffectHost = host;
  }

#ifdef OFX_HOSTSUPPORT_PARAMETRIC_EXAMPLE
  /// a host that knows the parametric type (it has kOfxParamHostPropSupportsParametricAnimation) but
  /// whose fetchSuite() hides the suite
  class NoParametricSuiteHost : public TestHost {
  public:
    const void *fetchSuite(const char *suiteName, int suiteVersion) override
    {
      return suiteName && std::strcmp(suiteName, kOfxParametricParameterSuite) == 0 ?
             nullptr : TestHost::fetchSuite(suiteName, suiteVersion);
    }
  };

  /// HostSupport's example parametric parameter suite (ofxhParametricParamExample.h): offered once a
  /// host enables it, version 1 only; the same curves on a descriptor and on an instance, which starts
  /// with its descriptor's ("When a new instance is made, it will have these curve values as a
  /// default", ofxParametricParam.h) and changes on its own; the identity without control points ("The
  /// default default value of a parametric curve is to be an identity lookup"), smooth between them
  /// (the line between two), constant outside them; addControlPoint() on a key "sufficiently close" moves that point; the
  /// statuses of bad handles, curves and indexes.
  void checkParametricExample(const OfxParameterSuiteV1 *ps, TestSetDescriptor &setDesc, OfxParamHandle notParametric)
  {
    check("parametric: no suite until a host enables it", ParametricParam::GetSuite(1) == NULL);
    OfxPropertySetHandle props = NULL;
    ParametricParamExample::enableSuite();
    const OfxParametricParameterSuiteV1 *pp = (const OfxParametricParameterSuiteV1 *)ParametricParam::GetSuite(1);
    check("parametric: the suite V1", pp != NULL);
    check("parametric: no suite V2", ParametricParam::GetSuite(2) == NULL);
    check("parametric: paramDefine = kOfxStatOK",
          ps->paramDefine(setDesc.getParamSetHandle(), kOfxParamTypeParametric, "curves", &props) == kOfxStatOK);
    {
      ImageEffect::Host *host = ImageEffect::gImageEffectHost;
      NoParametricSuiteHost hiding;
      ImageEffect::gImageEffectHost = &hiding;
      OfxPropertySetHandle hidden = NULL;
      check("parametric: paramDefine = kOfxStatErrUnsupported on a host whose fetchSuite() hides the suite",
            ps->paramDefine(setDesc.getParamSetHandle(), kOfxParamTypeParametric, "hidden", &hidden) ==
                kOfxStatErrUnsupported && setDesc.getParams().count("hidden") == 0);
      ImageEffect::gImageEffectHost = host;
    }
    if (!pp || !props) {
      return;
    }
    Param::Descriptor &d = *setDesc.getParams().find("curves")->second;
    // kOfxParamInterpType is on the integer, double and colour params, not on a parametric one,
    // whose curves have their own interpolation
    check("parametric: no kOfxParamInterpType", d.getProperties().fetchProperty(kOfxParamInterpType) == NULL);
    d.getProperties().setIntProperty(kOfxParamPropParametricDimension, 2);
    Regression::parametricHandleMagic(pp, props);
    const OfxParamHandle h = d.getHandle();
    double v = -1., key = -1.;
    int n = -1;
    check("parametric: a curve without control points is the identity",
          pp->parametricParamGetNControlPoints(h, 0, 0., &n) == kOfxStatOK && n == 0 &&
          pp->parametricParamGetValue(h, 0, 0., 0.25, &v) == kOfxStatOK && v == 0.25);
    // the spec's example, an invert, added in the reverse order
    check("parametric: addControlPoint on the descriptor = kOfxStatOK",
          pp->parametricParamAddControlPoint(h, 1, 0., 1., 0., false) == kOfxStatOK &&
          pp->parametricParamAddControlPoint(h, 1, 0., 0., 1., false) == kOfxStatOK);
    check("parametric: the control points, by key",
          pp->parametricParamGetNControlPoints(h, 1, 0., &n) == kOfxStatOK && n == 2 &&
          pp->parametricParamGetNthControlPoint(h, 1, 0., 0, &key, &v) == kOfxStatOK && key == 0. && v == 1.);
    double in = -1., below = -1., above = -1.;
    check("parametric: the line between two control points, constant outside them",
          pp->parametricParamGetValue(h, 1, 0., 0.25, &in) == kOfxStatOK && in == 0.75 &&
          pp->parametricParamGetValue(h, 1, 0., -1., &below) == kOfxStatOK && below == 1. &&
          pp->parametricParamGetValue(h, 1, 0., 2., &above) == kOfxStatOK && above == 0.);
    check("parametric: addControlPoint on a key sufficiently close moves that control point",
          pp->parametricParamAddControlPoint(h, 1, 0., 1. + 1e-9, 0.5, false) == kOfxStatOK &&
          pp->parametricParamGetNControlPoints(h, 1, 0., &n) == kOfxStatOK && n == 2 &&
          pp->parametricParamGetNthControlPoint(h, 1, 0., 1, &key, &v) == kOfxStatOK && v == 0.5);
    check("parametric: setNthControlPoint keeps the control points by key",
          pp->parametricParamSetNthControlPoint(h, 1, 0., 1, -1., 0.5, false) == kOfxStatOK &&
          pp->parametricParamGetNthControlPoint(h, 1, 0., 0, &key, &v) == kOfxStatOK && key == -1. && v == 0.5);
    check("parametric: setNthControlPoint back",
          pp->parametricParamSetNthControlPoint(h, 1, 0., 0, 1., 0., false) == kOfxStatOK);

    // an instance starts with the descriptor's curves, and changes on its own
    Param::Instance instance(d);
    const OfxParamHandle ih = instance.getHandle();
    check("parametric: an instance has its descriptor's curves",
          pp->parametricParamGetNControlPoints(ih, 1, 0., &n) == kOfxStatOK && n == 2 &&
          pp->parametricParamGetValue(ih, 1, 0., 0.25, &v) == kOfxStatOK && v == 0.75);
    check("parametric: deleteControlPoint, deleteAllControlPoints on the instance",
          pp->parametricParamDeleteControlPoint(ih, 1, 0) == kOfxStatOK &&
          pp->parametricParamGetNControlPoints(ih, 1, 0., &n) == kOfxStatOK && n == 1 &&
          pp->parametricParamGetValue(ih, 1, 0., 0.25, &v) == kOfxStatOK && v == 0. &&
          pp->parametricParamDeleteAllControlPoints(ih, 1) == kOfxStatOK &&
          pp->parametricParamGetValue(ih, 1, 0., 0.25, &v) == kOfxStatOK && v == 0.25);
    check("parametric: the descriptor keeps its curves",
          pp->parametricParamGetNControlPoints(h, 1, 0., &n) == kOfxStatOK && n == 2);
    double v0 = -1., v1 = -1.;
    // (smooth after the step: slope 2, the Catmull-Rom one, at the step's second point and 0.5 at the last
    // one, where the second derivative is 0: 2.6875 at 0.5)
    check("parametric: a step (two control points at a key): its first value at the key, smooth after it",
          ParametricParamExample::setControlPoints(instance, 0, {{0., 1.}, {0., 2.}, {1., 3.}}) == kOfxStatOK &&
          pp->parametricParamGetValue(ih, 0, 0., 0., &v0) == kOfxStatOK && v0 == 1. &&
          pp->parametricParamGetValue(ih, 0, 0., 0.5, &v) == kOfxStatOK && v == 2.6875 &&
          pp->parametricParamGetValue(ih, 0, 0., 1., &v1) == kOfxStatOK && v1 == 3.);
    check("parametric: at a NaN position, the first control point's value",
          pp->parametricParamGetValue(ih, 0, 0., std::numeric_limits<double>::quiet_NaN(), &v) == kOfxStatOK &&
          v == 1.);
    // (slope 0 at the maximum 0.25, -4/3 (Catmull-Rom) at 0.5, -5/6 at 1: 19/24 at 0.375, 7/32 at 0.75; linear:
    // 0.75 and 0.25)
    check("parametric: smooth between the interior control points of a longer curve",
          ParametricParamExample::setControlPoints(instance, 0, {{0., 0.}, {0.25, 1.}, {0.5, 0.5}, {1., 0.}}) ==
              kOfxStatOK &&
          pp->parametricParamGetValue(ih, 0, 0., 0.375, &v0) == kOfxStatOK && std::fabs(v0 - 19. / 24.) < 1e-12 &&
          pp->parametricParamGetValue(ih, 0, 0., 0.75, &v1) == kOfxStatOK && std::fabs(v1 - 7. / 32.) < 1e-12);

    // statuses
    check("parametric: a NULL handle = kOfxStatErrBadHandle",
          pp->parametricParamGetValue(NULL, 0, 0., 0., &v) == kOfxStatErrBadHandle);
    check("parametric: another param's handle = kOfxStatErrBadHandle",
          pp->parametricParamGetNControlPoints(notParametric, 0, 0., &n) == kOfxStatErrBadHandle);
    check("parametric: a curve that isn't one of the param's = kOfxStatErrBadIndex",
          pp->parametricParamGetValue(h, 2, 0., 0., &v) == kOfxStatErrBadIndex &&
          pp->parametricParamAddControlPoint(h, -1, 0., 0., 0., false) == kOfxStatErrBadIndex);
    check("parametric: a control point that isn't one of the curve's = kOfxStatErrBadIndex",
          pp->parametricParamGetNthControlPoint(h, 1, 0., 2, &key, &v) == kOfxStatErrBadIndex &&
          pp->parametricParamSetNthControlPoint(h, 1, 0., -1, 0., 0., false) == kOfxStatErrBadIndex &&
          pp->parametricParamDeleteControlPoint(h, 1, 2) == kOfxStatErrBadIndex);
    check("parametric: a NULL output = kOfxStatErrBadHandle",
          pp->parametricParamGetValue(h, 0, 0., 0., NULL) == kOfxStatErrBadHandle &&
          pp->parametricParamGetNthControlPoint(h, 1, 0., 0, NULL, &v) == kOfxStatErrBadHandle);
    const double nan = std::numeric_limits<double>::quiet_NaN(), inf = std::numeric_limits<double>::infinity();
    check("parametric: a key or a value that isn't finite = kOfxStatErrValue, the curve unchanged",
          pp->parametricParamAddControlPoint(h, 0, 0., nan, 0., false) == kOfxStatErrValue &&
          pp->parametricParamAddControlPoint(h, 0, 0., -inf, 0., false) == kOfxStatErrValue &&
          pp->parametricParamAddControlPoint(h, 0, 0., 0., nan, false) == kOfxStatErrValue &&
          pp->parametricParamSetNthControlPoint(h, 1, 0., 0, 0., inf, false) == kOfxStatErrValue &&
          pp->parametricParamGetNControlPoints(h, 0, 0., &n) == kOfxStatOK && n == 0 &&
          pp->parametricParamGetNthControlPoint(h, 1, 0., 0, &key, &v) == kOfxStatOK && key == 0. && v == 1.);
    check("parametric: setControlPoints() returns kOfxStatErrValue for a NaN value, and throws nothing",
          ParametricParamExample::setControlPoints(d, 0, ParametricParamExample::ControlPoints{{0., nan}}) ==
              kOfxStatErrValue &&
          ParametricParamExample::getControlPoints(d, 0).empty());
  }
#endif
}

int main()
{
  // only the plug-ins of OFX_PLUGIN_PATH (checkEffectInstance()); before the first getPluginCache()
  PluginCache::useStdOFXPluginsLocation(false);
  TestHost host;
  ImageEffect::gImageEffectHost = &host; // (set by ImageEffectPluginCache in a real host)

  const OfxParameterSuiteV1 *ps = (const OfxParameterSuiteV1 *)Param::GetSuite(1);
  check("param suite", ps != NULL);
  if (!ps) {
    return 1;
  }

  // the param suite's handle and argument checks (ofxParam.h; #187): paramDefine
  TestSetDescriptor setDesc;
  OfxParamSetHandle descSet = setDesc.getParamSetHandle();
  OfxPropertySetHandle props = (OfxPropertySetHandle)&setDesc;
  check("paramDefine(NULL type) = kOfxStatErrUnknown", ps->paramDefine(descSet, NULL, "a", &props) == kOfxStatErrUnknown);
  check("paramDefine(NULL type): *propertySet = NULL", props == NULL);
  check("paramDefine(NULL name) = kOfxStatErrValue", ps->paramDefine(descSet, kOfxParamTypeInteger, NULL, &props) == kOfxStatErrValue);
  check("paramDefine(unknown type) = kOfxStatErrUnknown", ps->paramDefine(descSet, "OfxParamTypeNoSuchType", "a", &props) == kOfxStatErrUnknown);
  check("paramDefine(integer) = kOfxStatOK", ps->paramDefine(descSet, kOfxParamTypeInteger, "i", &props) == kOfxStatOK && props != NULL);
  check("paramDefine(existing name) = kOfxStatErrExists", ps->paramDefine(descSet, kOfxParamTypeInteger, "i", &props) == kOfxStatErrExists && props != NULL);
  check("paramDefine(NULL set) = kOfxStatErrBadHandle", ps->paramDefine(NULL, kOfxParamTypeInteger, "j", &props) == kOfxStatErrBadHandle);

  TestSetInstance setInst;
  Param::Descriptor *intDesc = setDesc.getParams().find("i")->second;
  setInst.addParam("i", setInst.newParam("i", *intDesc));
  OfxParamSetHandle instSet = setInst.getParamSetHandle();
  check("paramDefine(instance's set) = kOfxStatErrBadHandle", ps->paramDefine(instSet, kOfxParamTypeInteger, "j", &props) == kOfxStatErrBadHandle);

  // paramGetHandle: a NULL name zeroes the outputs (#187)
  OfxParamHandle param = (OfxParamHandle)&setInst;
  props = (OfxPropertySetHandle)&setInst;
  check("paramGetHandle(NULL name) = kOfxStatErrUnknown", ps->paramGetHandle(instSet, NULL, &param, &props) == kOfxStatErrUnknown);
  check("paramGetHandle(NULL name): *param and *propertySet = NULL", param == NULL && props == NULL);
  OfxParamHandle instParam = NULL;
  check("paramGetHandle(instance) = kOfxStatOK", ps->paramGetHandle(instSet, "i", &instParam, NULL) == kOfxStatOK && instParam != NULL);
  OfxParamHandle descParam = NULL;
  check("paramGetHandle(descriptor) = kOfxStatOK", ps->paramGetHandle(descSet, "i", &descParam, NULL) == kOfxStatOK && descParam != NULL);

  // the value and key functions need an instance; paramGetPropertySet works on both (#187)
  int v = 0;
  unsigned int n = 0;
  check("paramGetValue(instance) = kOfxStatOK", ps->paramGetValue(instParam, &v) == kOfxStatOK && v == 1);
  check("paramGetValue(descriptor) = kOfxStatErrBadHandle", ps->paramGetValue(descParam, &v) == kOfxStatErrBadHandle);
  check("paramGetValue(NULL) = kOfxStatErrBadHandle", ps->paramGetValue(NULL, &v) == kOfxStatErrBadHandle);
  check("paramSetValue(descriptor) = kOfxStatErrBadHandle", ps->paramSetValue(descParam, 2) == kOfxStatErrBadHandle);
  check("paramGetNumKeys(descriptor) = kOfxStatErrBadHandle", ps->paramGetNumKeys(descParam, &n) == kOfxStatErrBadHandle);
  check("paramGetNumKeys(NULL output) = kOfxStatErrBadHandle", ps->paramGetNumKeys(instParam, NULL) == kOfxStatErrBadHandle);
  check("paramGetKeyTime(NULL output) = kOfxStatErrBadHandle", ps->paramGetKeyTime(instParam, 0, NULL) == kOfxStatErrBadHandle);
  check("paramGetKeyIndex(NULL output) = kOfxStatErrBadHandle", ps->paramGetKeyIndex(instParam, 0., 0, NULL) == kOfxStatErrBadHandle);
  check("paramCopy(instance, descriptor) = kOfxStatErrBadHandle", ps->paramCopy(instParam, descParam, 0., NULL) == kOfxStatErrBadHandle);
  props = NULL;
  check("paramGetPropertySet(descriptor) = kOfxStatOK", ps->paramGetPropertySet(descParam, &props) == kOfxStatOK && props == intDesc->getPropHandle());

  // the param properties, through the property suite
  const OfxPropertySuiteV1 *propSuite = (const OfxPropertySuiteV1 *)Property::GetSuite(1);
  check("property suite", propSuite != NULL);
  if (propSuite) {
    checkParamInstanceReadOnly(ps, propSuite, setDesc, setInst, instParam, descParam);
    checkParamColourManagement(host, ps, propSuite, setDesc, setInst, intDesc->getPropHandle());
    checkParamInterpType(ps, propSuite, setDesc, setInst);
#ifdef OFX_EXTENSIONS_NUKE
    checkNukeViewParams(host, ps, propSuite, setDesc, setInst);
#endif
    checkLinkedProperties(propSuite, setDesc, setInst);
    Regression::propGetDimension(propSuite, intDesc->getPropHandle());
    Regression::paramInstanceType(ps, propSuite, descParam, instParam);
  }

  checkKeylessParams(ps, setDesc, setInst);

  Regression::bytesDefault(propSuite, setDesc, setInst);

  // concurrent reads of string-valued and bytes params (#422)
  checkConcurrentValueReads(ps, setDesc, setInst);

  // the interact suite and the DrawSuite (no plug-in needed: a test interact)
  checkInteractSuites();

#ifdef OFX_SUPPORTS_OPENGLRENDER
  // clipLoadTexture of a NULL clip (ofxGPURender.h: "kOfxStatErrBadHandle - the clip handle
  // was invalid"), and the output set to NULL (#202)
  {
    const OfxImageEffectOpenGLRenderSuiteV1 *gl = (const OfxImageEffectOpenGLRenderSuiteV1 *)host.fetchSuite(kOfxOpenGLRenderSuite, 1);
    check("OpenGL render suite", gl != NULL);
    if (gl) {
      const OfxRectD region = { 0., 0., 1., 1. };
      OfxPropertySetHandle tex = (OfxPropertySetHandle)&host; // not NULL: the function must set it to NULL
      check("clipLoadTexture(NULL clip) = kOfxStatErrBadHandle, NULL", gl->clipLoadTexture(NULL, 0., NULL, &region, &tex) == kOfxStatErrBadHandle && tex == NULL);
    }
  }
#endif
  // std::bad_alloc in the image, image memory and texture functions (no plug-in needed: test clips)
  Regression::badAlloc(host);
  checkClipRegionOfDefinition(host);
  checkClipNaNArguments(host);
  checkImageMemoryLockFailure(host);

  checkMemorySuite(host);
  checkBufferPool();
  checkHostFill();
  checkHostStaging();
  Regression::memoryFree(host);

  // the C fetchSuite of the host (ofxCore.h; #187): NULL for a NULL host, a property set that
  // isn't the host's, or a NULL name
  OfxHost *ofxHost = host.getHandle();
  Property::Set notHostProps;
  check("fetchSuite(host) != NULL", ofxHost->fetchSuite(ofxHost->host, kOfxPropertySuite, 1) != NULL);
  check("fetchSuite(NULL host) = NULL", ofxHost->fetchSuite(NULL, kOfxPropertySuite, 1) == NULL);
  check("fetchSuite(not the host property set) = NULL", ofxHost->fetchSuite(notHostProps.getHandle(), kOfxPropertySuite, 1) == NULL);
  check("fetchSuite(NULL name) = NULL", ofxHost->fetchSuite(ofxHost->host, NULL, 1) == NULL);

  // the supported depths, components and contexts, in both profiles
  Regression::hostDescriptor(host);

  // pointer defaults, exact doubles, malformed properties in the plug-in cache
  Regression::propertyValues();
  Regression::setCopyThrows();

  // the effect labels' fallbacks
  Regression::effectLabels();

  // the default and the plug-in's kOfxParamPropChoiceOrder
  if (propSuite) {
    checkChoiceOrder(propSuite);
  }

  // the host's plug-in directories
  Regression::pluginHostPath();
  Regression::seekPluginFileUtf8();

  // a real effect instance (the progress and timeline functions on a valid handle, and on NULL
  // and on an effect descriptor, which needs no plug-in)
  ImageEffect::Descriptor effectDesc("/nonexistent", NULL);
  checkEffectInstance(host, effectDesc.getHandle());
  Regression::effectHandleMagic(host, effectDesc.getHandle());
  Regression::handleMagic(host, ps, instParam);

  checkParametricStatuses(ps, setDesc);
#ifdef OFX_HOSTSUPPORT_PARAMETRIC_EXAMPLE
  // (last: it enables the suite, which the host then offers)
  checkParametricExample(ps, setDesc, descParam);
#endif

  ImageEffect::gImageEffectHost = NULL;
  const char *kinds[2] = { "functional", "regression" };
  for (int k = 0; k < 2; ++k) {
    std::printf("suiteHandleChecks: %s: %d of %d checks OK\n", kinds[k], gChecks[k] - gFailures[k], gChecks[k]);
  }
  const int checks = gChecks[0] + gChecks[1], failures = gFailures[0] + gFailures[1];
  std::printf("suiteHandleChecks: %d of %d checks OK\n", checks - failures, checks);
  return failures ? 1 : 0;
}
