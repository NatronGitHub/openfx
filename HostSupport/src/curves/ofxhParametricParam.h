// Copyright OpenFX and contributors to the OpenFX project.
// SPDX-License-Identifier: BSD-3-Clause

#ifndef OFXH_PARAMETRIC_PARAM_H
#define OFXH_PARAMETRIC_PARAM_H

/// The header that HostSupport includes when it is built with OFX_SUPPORTS_PARAMETRIC
/// (ofxhImageEffect.cpp): the host provides it, and fetchSuite() returns
/// ParametricParam::GetSuite(version) for kOfxParametricParameterSuite. This one goes with
/// HostSupport's example implementation (ofxhParametricParamExample.h, CMake option
/// OFX_HOSTSUPPORT_PARAMETRIC_EXAMPLE). A host with its own implementation puts its own header of
/// this name on HostSupport's include path instead, and doesn't build this directory.

namespace OFX {
  namespace Host {
    namespace ParametricParam {
      /// the parametric parameter suite of that version (OfxParametricParameterSuiteV1 for 1), or NULL
      void *GetSuite(int version);
    }
  }
}

#endif
