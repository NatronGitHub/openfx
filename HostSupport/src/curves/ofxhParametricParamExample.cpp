// Copyright OpenFX and contributors to the OpenFX project.
// SPDX-License-Identifier: BSD-3-Clause

// The example parametric parameter suite: see ofxhParametricParamExample.h.

#include "ofxhParametricParamExample.h"
#include "ofxhParametricParam.h"
#include "ofxhCurveExample.h"

#include <algorithm>
#include <atomic>
#include <cmath>
#include <new>
#include <string>

#include "ofxParametricParam.h"
#include "ofxhPropertySuite.h"

namespace OFX {
  namespace Host {
    namespace ParametricParamExample {

      namespace {
        /// the host property of a curve's control points (key0, value0, key1, value1...): this
        /// prefix and the curve's index
        const char kControlPointsProp[] = "sf.openfx.net.OfxHostSupportParametricExampleControlPoints_";

        /// two keys closer than this are the same control point (parametricParamAddControlPoint)
        const double kKeyEpsilon = 1e-6;

        std::atomic<bool> gEnabled(false);

        bool isCurve(const Param::Base &param, int curve)
        {
          return curve >= 0 && curve < param.getProperties().getIntProperty(kOfxParamPropParametricDimension);
        }

        /// the value of a curve at x: linear between the control points (the curve math of
        /// ofxhCurveExample.h), constant outside them, the identity without any
        double evaluate(const ControlPoints &points, double x)
        {
          if (points.empty()) {
            return x;
          }
          if (!(x > points.front().first)) { // (and a NaN x; at a step on the first key, its first value)
            return points.front().second;
          }
          return CurveExample::value(points, x, CurveExample::eLinear);
        }

        /// run f(param, control points of the curve) for a suite function: kOfxStatErrBadHandle for a
        /// handle that isn't a parametric param's, kOfxStatErrBadIndex for a curve that isn't one of
        /// its; no C++ exception reaches the plug-in. The handle is a Param::Base (a descriptor or an
        /// instance, Base::getHandle()), as for the param suite.
        template <class F>
        OfxStatus withCurve(OfxParamHandle handle, int curve, F f)
        {
          try {
            Param::Base *param = reinterpret_cast<Param::Base *>(handle);
            if (!param || !param->verifyMagic() || param->getType() != kOfxParamTypeParametric) {
              return kOfxStatErrBadHandle;
            }
            if (!isCurve(*param, curve)) {
              return kOfxStatErrBadIndex;
            }
            return f(*param, getControlPoints(*param, curve));
          } catch (const std::bad_alloc &) {
            return kOfxStatErrMemory;
          } catch (const Property::Exception &e) {
            return e.getStatus();
          } catch (...) {
            return kOfxStatFailed;
          }
        }

        // the suite's functions. The time arguments and addAnimationKey are ignored: the curves don't
        // animate (kOfxParamHostPropSupportsParametricAnimation is 0). A NULL output is
        // kOfxStatErrBadHandle, as in HostSupport's param suite. A curve or control point index
        // out of range is kOfxStatErrBadIndex ("a given index was invalid or unavailable",
        // ofxCore.h), and a key or value that isn't finite is kOfxStatErrValue ("something failed
        // due an illegal value"), also where the suite's documentation lists no such status.

        OfxStatus getValue(OfxParamHandle handle, int curve, OfxTime, double position, double *value)
        {
          return withCurve(handle, curve, [&](Param::Base &, const ControlPoints &points) {
            if (!value) {
              return kOfxStatErrBadHandle;
            }
            *value = evaluate(points, position);
            return kOfxStatOK;
          });
        }

        OfxStatus getNControlPoints(OfxParamHandle handle, int curve, double, int *n)
        {
          return withCurve(handle, curve, [&](Param::Base &, const ControlPoints &points) {
            if (!n) {
              return kOfxStatErrBadHandle;
            }
            *n = static_cast<int>(points.size());
            return kOfxStatOK;
          });
        }

        OfxStatus getNthControlPoint(OfxParamHandle handle, int curve, double, int nth, double *key, double *value)
        {
          return withCurve(handle, curve, [&](Param::Base &, const ControlPoints &points) {
            if (!key || !value) {
              return kOfxStatErrBadHandle;
            }
            if (nth < 0 || nth >= static_cast<int>(points.size())) {
              return kOfxStatErrBadIndex;
            }
            *key = points[nth].first;
            *value = points[nth].second;
            return kOfxStatOK;
          });
        }

        OfxStatus setNthControlPoint(OfxParamHandle handle, int curve, double, int nth, double key, double value, bool)
        {
          return withCurve(handle, curve, [&](Param::Base &param, ControlPoints points) {
            if (nth < 0 || nth >= static_cast<int>(points.size())) {
              return kOfxStatErrBadIndex;
            }
            points[nth] = std::make_pair(key, value); // (the order may change: "be careful when iterating")
            return setControlPoints(param, curve, points);
          });
        }

        OfxStatus addControlPoint(OfxParamHandle handle, int curve, double, double key, double value, bool)
        {
          return withCurve(handle, curve, [&](Param::Base &param, ControlPoints points) {
            ControlPoints::iterator it = std::find_if(points.begin(), points.end(),
              [&](const std::pair<double, double> &p) { return std::fabs(p.first - key) < kKeyEpsilon; });
            if (it != points.end()) {
              *it = std::make_pair(key, value);
            } else {
              points.push_back(std::make_pair(key, value));
            }
            return setControlPoints(param, curve, points);
          });
        }

        OfxStatus deleteControlPoint(OfxParamHandle handle, int curve, int nth)
        {
          return withCurve(handle, curve, [&](Param::Base &param, ControlPoints points) {
            if (nth < 0 || nth >= static_cast<int>(points.size())) {
              return kOfxStatErrBadIndex;
            }
            points.erase(points.begin() + nth);
            return setControlPoints(param, curve, points);
          });
        }

        OfxStatus deleteAllControlPoints(OfxParamHandle handle, int curve)
        {
          return withCurve(handle, curve, [&](Param::Base &param, const ControlPoints &) {
            return setControlPoints(param, curve, ControlPoints());
          });
        }
      }

      void enableSuite()
      {
        gEnabled.store(true);
      }

      ControlPoints getControlPoints(const Param::Base &param, int curve)
      {
        ControlPoints points;
        const std::string name = kControlPointsProp + std::to_string(curve);
        const Property::Set &props = param.getProperties();
        if (!isCurve(param, curve) || !props.fetchProperty(name)) {
          return points;
        }
        std::vector<double> v(props.getDimension(name));
        if (!v.empty()) {
          props.getDoublePropertyN(name, v.data(), static_cast<int>(v.size()));
        }
        for (size_t i = 0; i + 1 < v.size(); i += 2) {
          points.push_back(std::make_pair(v[i], v[i + 1]));
        }
        return points;
      }

      OfxStatus checkControlPoints(const ControlPoints &points)
      {
        for (const std::pair<double, double> &p : points) {
          if (!std::isfinite(p.first) || !std::isfinite(p.second)) {
            return kOfxStatErrValue; // (a NaN key has no place in the order, an infinite one makes NaNs)
          }
        }
        return kOfxStatOK;
      }

      OfxStatus setControlPoints(Param::Base &param, int curve, ControlPoints points)
      {
        if (!isCurve(param, curve)) {
          return kOfxStatErrBadIndex;
        }
        const OfxStatus st = checkControlPoints(points);
        if (st != kOfxStatOK) {
          return st;
        }
        try {
          std::stable_sort(points.begin(), points.end(),
            [](const std::pair<double, double> &a, const std::pair<double, double> &b) { return a.first < b.first; });
          std::vector<double> v;
          for (const std::pair<double, double> &p : points) {
            v.push_back(p.first);
            v.push_back(p.second);
          }
          const std::string name = kControlPointsProp + std::to_string(curve);
          Property::Set &props = param.getProperties();
          if (!props.fetchProperty(name)) {
            // variable dimension, read-only for the plug-in (which uses the suite)
            const Property::PropSpec spec = { name.c_str(), Property::eDouble, 0, true, "" };
            props.createProperty(spec);
          }
          props.setDoublePropertyN(name, v.data(), static_cast<int>(v.size()));
          return kOfxStatOK;
        } catch (const std::bad_alloc &) {
          return kOfxStatErrMemory;
        } catch (const Property::Exception &e) {
          return e.getStatus();
        }
      }
    }

    namespace ParametricParam {
      void *GetSuite(int version)
      {
        static OfxParametricParameterSuiteV1 suite = {
          ParametricParamExample::getValue,
          ParametricParamExample::getNControlPoints,
          ParametricParamExample::getNthControlPoint,
          ParametricParamExample::setNthControlPoint,
          ParametricParamExample::addControlPoint,
          ParametricParamExample::deleteControlPoint,
          ParametricParamExample::deleteAllControlPoints,
        };
        return version == 1 && ParametricParamExample::gEnabled.load() ? &suite : nullptr;
      }
    }
  }
}
