// Copyright OpenFX and contributors to the OpenFX project.
// SPDX-License-Identifier: BSD-3-Clause

/*
  decline-host-test.ofx: a binary with one image effect plug-in whose OfxSetHost declines a host
  named kDeclinedHostName (kOfxPropName), and accepts any other host. suiteHandleChecks'
  Regression::cachedBinaryDeclinesHost() puts it in a bundle of its own, outside OFX_PLUGIN_PATH,
  so that the host decides at each load of the binary whether the binary declines it. Not
  installed.
*/

#include <cstring>

#include "ofxCore.h"
#include "ofxImageEffect.h"
#include "ofxProperty.h"

namespace {
const char *const kDeclinedHostName = "decline-host-test: declined";

OfxStatus mainEntry(const char *action, const void * /*handle*/, OfxPropertySetHandle /*inArgs*/,
                    OfxPropertySetHandle /*outArgs*/)
{
  if (std::strcmp(action, kOfxActionLoad) == 0 || std::strcmp(action, kOfxActionDescribe) == 0 ||
      std::strcmp(action, kOfxActionUnload) == 0) {
    return kOfxStatOK;
  }
  return kOfxStatReplyDefault;
}

void setHost(OfxHost * /*host*/) {}

OfxPlugin gPlugin = {kOfxImageEffectPluginApi, 1, "org.openeffects.tests.declineHost", 1, 0, setHost, mainEntry};
} // namespace

// ofxCore.h: "Plug-in can return kOfxStatFailed to indicate it has nothing to do here, it's not for
// this Host and it should be skipped silently."
OfxExport OfxStatus OfxSetHost(const OfxHost *host)
{
  const OfxPropertySuiteV1 *props =
      host ? static_cast<const OfxPropertySuiteV1 *>(host->fetchSuite(host->host, kOfxPropertySuite, 1)) : nullptr;
  const char *name = nullptr;
  if (props && props->propGetString(host->host, kOfxPropName, 0, &name) == kOfxStatOK && name &&
      std::strcmp(name, kDeclinedHostName) == 0) {
    return kOfxStatFailed;
  }
  return kOfxStatOK;
}

OfxExport int OfxGetNumberOfPlugins(void)
{
  return 1;
}

OfxExport OfxPlugin *OfxGetPlugin(int nth)
{
  return nth == 0 ? &gPlugin : nullptr;
}
