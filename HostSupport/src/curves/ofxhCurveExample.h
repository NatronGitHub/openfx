// Copyright OpenFX and contributors to the OpenFX project.
// SPDX-License-Identifier: BSD-3-Clause

#ifndef OFXH_CURVE_EXAMPLE_H
#define OFXH_CURVE_EXAMPLE_H

/// The curve math of HostSupport's examples, header-only: a curve is a list of keys (time, value)
/// in time order, interpolated between two keys and constant before the first key and after the
/// last one. It is the sample implementation of
/// - animated parameters (paramGetValueAtTime, paramGetDerivative, paramGetIntegral of
///   ofxParam.h): hostDemo's parameters (MyCurve) and the Python host's (ofxh) use it, with
///   one value per dimension;
/// - the curves of the example parametric parameter suite (ofxhParametricParamExample.h), with
///   one value per key, linear.
/// A real host has its own curves (e.g. Natron's, with their interpolation modes and tangents), and
/// leaves this directory out: HostSupport's library includes this file only in the example suite's
/// source, which the CMake option OFX_HOSTSUPPORT_PARAMETRIC_EXAMPLE adds.

#include <algorithm>
#include <cmath>
#include <cstddef>
#include <iterator>
#include <utility>
#include <vector>

namespace OFX {
  namespace Host {
    namespace CurveExample {

      /// between two keys: linear, linear then rounded to the nearest integer (integer
      /// parameters), or held until the next key (booleans and choices)
      enum Interpolation { eLinear, eLinearRounded, eConstant };

      /// the keys (time, value) of a curve, in time order; the value is a double, or one double per
      /// dimension. value() accepts keys at the same time (a step: the last one wins from that time
      /// on); derivative() and integral() need distinct times.
      template <class Value> using Keys = std::vector<std::pair<double, Value>>;

      /// dimension k of a value
      inline double component(double v, std::size_t) { return v; }
      inline double component(const std::vector<double> &v, std::size_t k) { return v[k]; }

      /// the first key after t (std::upper_bound): keys.end() after the last key, and for a NaN t
      template <class Value> auto keyAfter(const Keys<Value> &keys, double t)
      {
        return std::upper_bound(keys.begin(), keys.end(), t,
          [](double time, const std::pair<double, Value> &key) { return time < key.first; });
      }

      /// dimension k of the value at t of a curve with keys (not empty): interpolated between the
      /// key at or before t and the first key after it; before the first key, the first key's
      /// value, and after the last one (or for a NaN t), the last key's
      template <class Value> double value(const Keys<Value> &keys, double t, Interpolation interpolation, std::size_t k = 0)
      {
        const auto hi = keyAfter(keys, t);
        if (hi == keys.begin()) {
          return component(hi->second, k);
        }
        const auto lo = std::prev(hi);
        const double v0 = component(lo->second, k);
        if (hi == keys.end() || interpolation == eConstant) {
          return v0;
        }
        const double a = (t - lo->first) / (hi->first - lo->first);
        const double v = v0 + a * (component(hi->second, k) - v0);
        return interpolation == eLinearRounded ? std::floor(v + 0.5) : v;
      }

      /// dimension k of the derivative at t of value(): the slope between the two keys around t,
      /// 0 outside the keys and for a held curve. Keys at distinct times; eLinear or eConstant: "Only
      /// double and colour params can have their derivatives found" (ofxParam.h), and the slope
      /// isn't the derivative of a rounded curve.
      template <class Value> double derivative(const Keys<Value> &keys, double t, Interpolation interpolation, std::size_t k = 0)
      {
        const auto hi = keyAfter(keys, t);
        if (interpolation == eConstant || hi == keys.begin() || hi == keys.end()) {
          return 0.;
        }
        const auto lo = std::prev(hi);
        return (component(hi->second, k) - component(lo->second, k)) / (hi->first - lo->first);
      }

      /// dimension k of the integral of value() from t1 to t2 (finite; negative if t2 < t1): the
      /// trapezoid, or the held value, between the breakpoints (t1, the key times, t2). Keys not
      /// empty, at distinct times; eLinear or eConstant: "Only double and colour params can be
      /// integrated" (ofxParam.h), and the trapezoid isn't the integral of a rounded curve.
      template <class Value> double integral(const Keys<Value> &keys, double t1, double t2, Interpolation interpolation, std::size_t k = 0)
      {
        const double sign = t2 < t1 ? -1. : 1.;
        if (t2 < t1) {
          std::swap(t1, t2);
        }
        // the breakpoints: t1, the key times between t1 and t2, t2
        std::vector<double> t(1, t1);
        for (auto it = keyAfter(keys, t1); it != keys.end() && it->first < t2; ++it) {
          t.push_back(it->first);
        }
        t.push_back(t2);
        double sum = 0.;
        for (size_t i = 0; i + 1 < t.size(); ++i) {
          const double a = value(keys, t[i], interpolation, k);
          // the curve is linear (or constant, with the value at its start) on [t[i], t[i+1]]
          const double b = interpolation == eConstant ? a : value(keys, t[i + 1], interpolation, k);
          sum += 0.5 * (a + b) * (t[i + 1] - t[i]);
        }
        return sum * sign;
      }
    }
  }
}

#endif
