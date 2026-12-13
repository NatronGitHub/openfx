// Copyright OpenFX and contributors to the OpenFX project.
// SPDX-License-Identifier: BSD-3-Clause

#ifndef OFXH_PARAMETRIC_PARAM_EXAMPLE_H
#define OFXH_PARAMETRIC_PARAM_EXAMPLE_H

/// An example implementation of the parametric parameter suite (OfxParametricParameterSuiteV1,
/// ofxParametricParam.h) for the hosts built on HostSupport: the smallest one that follows the
/// specification. hostDemo (its CMake build, with --parametric) and the Python host (ofxh) use
/// it; a real host would rather plug in its own curves.
///
/// What it does:
/// - each curve of a parametric param (kOfxParamPropParametricDimension of them) is a list of
///   control points (key, value), by increasing key. It is smooth between two control points: a
///   cubic Hermite curve with Natron's smooth slopes (the Catmull-Rom slopes, horizontal at a
///   local extremum as kOfxHostParametricInterpolationSmooth of this fork's version 2 extension
///   says, and shortened so that the curve never overshoots its control points; the line between
///   two control points when there are only two). Version 1 of the suite leaves the
///   interpolation to the host ("A host would probably represent this to a user as a cubic
///   curve", ofxParametricParam.h). It is constant before the first control point and
///   after the last one: the curve math of ofxhCurveExample.h (CurveExample::eSmooth), which is
///   also hostDemo's and the Python host's sample implementation of animated parameters
///   (linear). A curve without control points is the identity, the default that
///   ofxParametricParam.h gives ("The default default value of a parametric curve is to be an
///   identity lookup").
/// - the suite works on a param descriptor as on an instance: the control points of a curve are a
///   (host) property of the param, which an instance copies from its descriptor, so that it starts
///   with the curves the plug-in set on the descriptor ("When a new instance is made, it will have
///   these curve values as a default").
/// - addControlPoint() with a key within 1e-6 of an existing one moves that control point ("If a
///   key exists sufficiently close to 'key', then it will be set to the indicated control point").
///
/// What it leaves out:
/// - animation: the curves don't depend on time, and addAnimationKey is ignored. The host
///   descriptor's kOfxParamHostPropSupportsParametricAnimation stays 0 (HostSupport's default).
/// - version 2 of the suite (OFX_SUPPORTS_PARAMETRIC_V2: interpolation modes, derivatives at the
///   control points): GetSuite(2) is NULL.
/// - undo, change notifications (a host would redraw its curve editor), and the plug-in's
///   kOfxParamPropParametricInteractBackground.
///
/// Using it: build HostSupport with the CMake option OFX_HOSTSUPPORT_PARAMETRIC_EXAMPLE, which adds
/// this directory to OfxHost and turns OFX_SUPPORTS_PARAMETRIC on. Call enableSuite() before loading
/// plug-ins, return a Param::Instance for kOfxParamTypeParametric from newParam() (e.g.
/// `new Param::Instance(descriptor, this)`), and read or set the curves with getControlPoints()
/// and setControlPoints().
///
/// Replacing it: a host with its own implementation leaves the option off (its default when the host
/// sets OFX_SUPPORTS_PARAMETRIC or OFX_SUPPORTS_PARAMETRIC_V2; without the example hosts and the
/// Python bindings, the option is off), and adds its own ofxhParametricParam.h, with
/// ParametricParam::GetSuite(), and its sources to OfxHost (see OFX_SUPPORTS_PARAMETRIC in the
/// top-level CMakeLists.txt). Nothing else in HostSupport's library
/// uses this directory (HostSupport/src/curves).

#include <utility>
#include <vector>

#include "ofxCore.h"
#include "ofxhParam.h"

namespace OFX {
  namespace Host {
    namespace ParametricParamExample {

      /// the control points (key, value) of a curve, by increasing key
      using ControlPoints = std::vector<std::pair<double, double>>;

      /// offer the suite: ParametricParam::GetSuite(1) is NULL until a host calls this, before it
      /// loads plug-ins (until then, paramDefine() of a parametric param is
      /// kOfxStatErrUnsupported, or kOfxStatErrUnknown on a host without
      /// kOfxParamHostPropSupportsParametricAnimation). A host calls it if its newParam() makes the
      /// parametric instances: hosts that share one HostSupport build don't all do (hostDemo with
      /// --parametric and the Python host do; openfx-io's and openfx-arena's test hosts, which reuse
      /// hostDemo's host classes, don't).
      void enableSuite();

      /// the control points of curve `curve` of a parametric param (descriptor or instance); none
      /// for a curve that isn't one of the param's
      ControlPoints getControlPoints(const Param::Base &param, int curve);

      /// kOfxStatOK, or kOfxStatErrValue if a key or a value isn't finite
      OfxStatus checkControlPoints(const ControlPoints &points);

      /// set the control points of curve `curve` (sorted here, by key): kOfxStatOK, or
      /// kOfxStatErrBadIndex for a curve that isn't one of the param's, the status of
      /// checkControlPoints() (and nothing set) for points that aren't finite; throws nothing
      OfxStatus setControlPoints(Param::Base &param, int curve, ControlPoints points);
    }
  }
}

#endif
