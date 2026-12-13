// Copyright OpenFX and contributors to the OpenFX project.
// SPDX-License-Identifier: BSD-3-Clause

#ifndef OFXH_HOST_PROFILES_H
#define OFXH_HOST_PROFILES_H

/// @file ofxhHostProfiles.h The OFX 1.4 and OFX 1.1 host profiles of HostSupport's sample hosts:
/// hostDemo --ofx14 and --ofx11 (HostSupport/examples/hostDemoHostDescriptor.cpp) and the Python
/// host's ofxh.init(profile="ofx14") and "ofx11" (HostSupport/python/src/ofxhPythonAdapters.cpp),
/// which must offer plug-ins the same host. Not installed: the hosts include it by its relative
/// path, as ofxhCurveExample.h (#562).

#include <cstring>
#include <set>
#include <string>
#include <vector>

#include "ofxCore.h"
// (before ofxDialog.h, which uses OfxImageEffectHandle without including ofxImageEffect.h)
#include "ofxImageEffect.h"
#include "ofxDialog.h"
#include "ofxInteract.h"
#include "ofxMemory.h"
#include "ofxMessage.h"
#include "ofxMultiThread.h"
#include "ofxOpenGLRender.h"
#include "ofxParametricParam.h"
#include "ofxProgress.h"
#include "ofxProperty.h"
#include "ofxTimeLine.h"
#include "ofxhHost.h"  // kOfxHostSupportHostPointer
#include "ofxhPropertySuite.h"

namespace OFX::Host::Profiles {

/// The host descriptor properties of OFX 1.4: those whose documentation says "Property Set - host
/// descriptor" in the OFX 1.4 headers (tag OFX_Release_1_4_TAG), and the list of properties on the
/// image effect host of the OFX 1.4 reference (Documentation/ofxPropertiesByObject.xml), which adds
/// kOfxPropType, kOfxPropName, kOfxPropLabel, kOfxImageEffectPropSupportedContexts,
/// kOfxImageEffectPropRenderQualityDraft and kOfxImageEffectHostPropNativeOrigin. Everything else
/// is an OFX 1.5+ or extension property (upstream's headers mark the OFX 1.5 ones as introduced or
/// added in version 1.5): StrChoice, Bytes, CPU, OpenCL, CUDA and Metal render support, colour
/// management, the Natron and Nuke host extensions.
inline constexpr const char* kOFX14HostProps[] = {
  kOfxPropAPIVersion, kOfxPropType, kOfxPropName, kOfxPropLabel, kOfxPropVersion,
  kOfxPropVersionLabel, kOfxPropHostOSHandle,
  kOfxImageEffectHostPropIsBackground, kOfxImageEffectPropSupportsOverlays,
  kOfxImageEffectPropSupportsMultiResolution, kOfxImageEffectPropSupportsTiles,
  kOfxImageEffectPropTemporalClipAccess, kOfxImageEffectPropSupportedComponents,
  kOfxImageEffectPropSupportedPixelDepths, kOfxImageEffectPropSupportedContexts,
  kOfxImageEffectPropSupportsMultipleClipDepths, kOfxImageEffectPropSupportsMultipleClipPARs,
  kOfxImageEffectPropSetableFrameRate, kOfxImageEffectPropSetableFielding,
  kOfxImageEffectInstancePropSequentialRender, kOfxImageEffectPropOpenGLRenderSupported,
  kOfxImageEffectPropRenderQualityDraft, kOfxImageEffectHostPropNativeOrigin,
  kOfxParamHostPropSupportsCustomInteract, kOfxParamHostPropSupportsStringAnimation,
  kOfxParamHostPropSupportsChoiceAnimation, kOfxParamHostPropSupportsBooleanAnimation,
  kOfxParamHostPropSupportsCustomAnimation, kOfxParamHostPropSupportsParametricAnimation,
  kOfxParamHostPropMaxParameters, kOfxParamHostPropMaxPages, kOfxParamHostPropPageRowColumnCount,
  kOfxHostSupportHostPointer,  // not an OFX property: HostSupport's fetchSuite needs it
  nullptr};

/// The host descriptor properties of OFX 1.1, found as for kOFX14HostProps in the OFX 1.1 headers
/// (tag OFX_Release_1_1_TAG), plus kOfxPropAPIVersion: an OFX 1.2 property that VEGAS Pro reports
/// (1.1). OFX 1.2 added kOfxPropVersion, kOfxPropVersionLabel, kOfxPropHostOSHandle,
/// kOfxImageEffectInstancePropSequentialRender and kOfxParamHostPropSupportsParametricAnimation,
/// 1.3 kOfxImageEffectPropOpenGLRenderSupported, 1.4 kOfxImageEffectPropRenderQualityDraft and
/// kOfxImageEffectHostPropNativeOrigin.
inline constexpr const char* kOFX11HostProps[] = {
  kOfxPropAPIVersion, kOfxPropType, kOfxPropName, kOfxPropLabel,
  kOfxImageEffectHostPropIsBackground, kOfxImageEffectPropSupportsOverlays,
  kOfxImageEffectPropSupportsMultiResolution, kOfxImageEffectPropSupportsTiles,
  kOfxImageEffectPropTemporalClipAccess, kOfxImageEffectPropSupportedComponents,
  kOfxImageEffectPropSupportedPixelDepths, kOfxImageEffectPropSupportedContexts,
  kOfxImageEffectPropSupportsMultipleClipDepths, kOfxImageEffectPropSupportsMultipleClipPARs,
  kOfxImageEffectPropSetableFrameRate, kOfxImageEffectPropSetableFielding,
  kOfxParamHostPropSupportsCustomInteract, kOfxParamHostPropSupportsStringAnimation,
  kOfxParamHostPropSupportsChoiceAnimation, kOfxParamHostPropSupportsBooleanAnimation,
  kOfxParamHostPropSupportsCustomAnimation,
  kOfxParamHostPropMaxParameters, kOfxParamHostPropMaxPages, kOfxParamHostPropPageRowColumnCount,
  kOfxHostSupportHostPointer,  // not an OFX property: HostSupport's fetchSuite needs it
  nullptr};

struct SuiteVersion {
  const char* name;
  int version;
};

/// The suites of OFX 1.4 (the suite structs of the OFX 1.4 headers): not the DrawSuite, the OpenCL
/// program suite (OFX 1.5), or the Natron, Nuke and Vegas extension suites.
inline constexpr SuiteVersion kOFX14Suites[] = {
  {kOfxPropertySuite, 1}, {kOfxMemorySuite, 1}, {kOfxImageEffectSuite, 1},
  {kOfxParameterSuite, 1}, {kOfxParametricParameterSuite, 1}, {kOfxInteractSuite, 1},
  {kOfxMessageSuite, 1}, {kOfxMessageSuite, 2}, {kOfxProgressSuite, 1}, {kOfxProgressSuite, 2},
  {kOfxTimeLineSuite, 1}, {kOfxMultiThreadSuite, 1}, {kOfxOpenGLRenderSuite, 1},
  {kOfxDialogSuite, 1},
  {nullptr, 0}};

/// The suites of OFX 1.1 but the interact suite, plus the message suite V2 (OFX 1.2), as VEGAS Pro
/// 12 lists them.
inline constexpr SuiteVersion kOFX11Suites[] = {
  {kOfxPropertySuite, 1}, {kOfxMemorySuite, 1}, {kOfxImageEffectSuite, 1},
  {kOfxParameterSuite, 1}, {kOfxMessageSuite, 1}, {kOfxMessageSuite, 2}, {kOfxProgressSuite, 1},
  {kOfxTimeLineSuite, 1}, {kOfxMultiThreadSuite, 1},
  {nullptr, 0}};

/// whether suites (one of the tables above) has suiteName at suiteVersion
inline bool hasSuite(const SuiteVersion* suites, const char* suiteName, int suiteVersion)
{
  if (!suiteName) {
    return false;
  }
  for (int i = 0; suites[i].name; ++i) {
    if (std::strcmp(suiteName, suites[i].name) == 0 && suiteVersion == suites[i].version) {
      return true;
    }
  }
  return false;
}

/// keep only the host properties of keepList (one of the tables above)
inline void keepHostProperties(Property::Set& properties, const char* const* keepList)
{
  std::set<std::string> keep;
  for (int i = 0; keepList[i]; ++i) {
    keep.insert(keepList[i]);
  }
  std::vector<std::string> extra;
  for (const auto& prop : properties.getProperties()) {
    if (!keep.count(prop.first)) {
      extra.push_back(prop.first);
    }
  }
  // a plug-in reading one of them gets kOfxStatErrUnknown, and paramDefine() of a StrChoice or
  // Bytes param (no kOfxParamHostPropSupportsStrChoice or kOfxHostSupportHostPropSupportsBytes)
  // returns kOfxStatErrUnknown, as for an unknown type
  for (const std::string& name : extra) {
    properties.removeProperty(name);
  }
}

/// the host descriptor of the OFX 1.4 profile: kOFX14HostProps, with the values of the default host
inline void restrictToOFX14(Property::Set& properties)
{
  keepHostProperties(properties, kOFX14HostProps);
}

/// the host descriptor of the OFX 1.1 profile: kOFX11HostProps, with the values of VEGAS Pro 12's
/// host description (openfx-misc's README-hosts.txt): API version 1.1, no tiles, no
/// multi-resolution, no overlays, no custom interacts, a single clip PAR, 8-bit and float depths
/// only. kOfxParamPropDefaultCoordinateSystem is OFX 1.2: the host must also stop setting it on
/// the double params, which this doesn't do (hostDemo's and ofxh's _normalisedDefaults).
inline void restrictToOFX11(Property::Set& properties)
{
  keepHostProperties(properties, kOFX11HostProps);
  properties.setIntProperty(kOfxPropAPIVersion, 1, 0);
  properties.setIntProperty(kOfxPropAPIVersion, 1, 1);
  properties.setIntProperty(kOfxImageEffectPropSupportsTiles, 0);
  properties.setIntProperty(kOfxImageEffectPropSupportsMultiResolution, 0);
  properties.setIntProperty(kOfxImageEffectPropSupportsOverlays, 0);
  properties.setIntProperty(kOfxParamHostPropSupportsCustomInteract, 0);
  properties.setIntProperty(kOfxImageEffectPropSupportsMultipleClipPARs, 0);
  properties.removeProperty(kOfxImageEffectPropSupportedPixelDepths);
  const Property::PropSpec depths = {kOfxImageEffectPropSupportedPixelDepths, Property::eString, 0, true,
                                     ""};
  properties.createProperty(depths);
  properties.setStringProperty(kOfxImageEffectPropSupportedPixelDepths, kOfxBitDepthByte, 0);
  properties.setStringProperty(kOfxImageEffectPropSupportedPixelDepths, kOfxBitDepthFloat, 1);
}

}  // namespace OFX::Host::Profiles

#endif  // OFXH_HOST_PROFILES_H
