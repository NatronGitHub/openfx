// Copyright OpenFX and contributors to the OpenFX project.
// SPDX-License-Identifier: BSD-3-Clause

#ifndef OFXH_CURVE_EXAMPLE_H
#define OFXH_CURVE_EXAMPLE_H

/// The curve math of HostSupport's examples, header-only: the keys of a curve, a list of
/// (time, value) in time order, interpolated between two keys and constant before the first key
/// and after the last one, with the key bookkeeping of the KeyframeParam functions (find, set and
/// delete a key within kKeyTimeEpsilon) and the option-ID table of string choices. It is the
/// sample implementation of
/// - animated parameters (paramGetValueAtTime, paramGetDerivative, paramGetIntegral of
///   ofxParam.h): the class Curve, which hostDemo's parameters and the Python host's (ofxh) use,
///   with one value per dimension;
/// - the curves of the example parametric parameter suite (ofxhParametricParamExample.h), with
///   one value per key, smooth (eSmooth).
/// A real host has its own curves (e.g. Natron's, with their interpolation modes and tangents), and
/// leaves this directory out: HostSupport's library includes this file only in the example suite's
/// source, which the CMake option OFX_HOSTSUPPORT_PARAMETRIC_EXAMPLE adds.

#include <algorithm>
#include <cassert>
#include <cmath>
#include <cstddef>
#include <functional>
#include <iterator>
#include <string>
#include <utility>
#include <vector>

#include "ofxCore.h" // OfxStatus
#include "ofxhUtilities.h" // OFX::IsNaN, OFX::IsInfinite

namespace OFX {
  namespace Host {
    namespace CurveExample {

      /// between two keys: linear, linear then rounded to the nearest integer (integer
      /// parameters), held until the next key (booleans and choices), or smooth (parametric
      /// curves: see smoothSlope(); value() only, not derivative() or integral())
      enum Interpolation { eLinear, eLinearRounded, eConstant, eSmooth };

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

      /// two key times closer than this are the same key ("some small delta", paramGetKeyIndex)
      constexpr double kKeyTimeEpsilon = 1e-4;

      /// the first key at or after t (std::lower_bound)
      template <class Value> auto keyAtOrAfter(const Keys<Value> &keys, double t)
      {
        return std::lower_bound(keys.begin(), keys.end(), t,
          [](const std::pair<double, Value> &key, double time) { return key.first < time; });
      }

      /// the key nearest to t, if within kKeyTimeEpsilon; else keys.end()
      template <class Value> auto findKey(const Keys<Value> &keys, double t)
      {
        auto best = keys.end();
        for (auto it = keyAtOrAfter(keys, t - kKeyTimeEpsilon);
             it != keys.end() && it->first <= t + kKeyTimeEpsilon; ++it) {
          if (best == keys.end() || std::fabs(it->first - t) < std::fabs(best->first - t)) {
            best = it;
          }
        }
        return best;
      }

      /// the index of a key, as paramGetKeyIndex: direction == 0, the key at t (within
      /// kKeyTimeEpsilon); > 0, the next key after t; < 0, the previous key before t. -1 if there
      /// is none.
      template <class Value> int keyIndex(const Keys<Value> &keys, double t, int direction)
      {
        auto it = keys.end();
        if (direction == 0) {
          it = findKey(keys, t);
        } else if (direction > 0) {
          it = keyAfter(keys, t + kKeyTimeEpsilon);
        } else {
          it = keyAtOrAfter(keys, t - kKeyTimeEpsilon);
          it = it == keys.begin() ? keys.end() : std::prev(it);
        }
        return it == keys.end() ? -1 : static_cast<int>(std::distance(keys.begin(), it));
      }

      /// sets the key at t (within kKeyTimeEpsilon), or inserts a new key in time order
      template <class Value> void setKey(Keys<Value> &keys, double t, Value value)
      {
        auto key = keys.begin() + (findKey(keys, t) - keys.cbegin());
        if (key == keys.end()) {
          key = keys.insert(keyAfter(keys, t), std::make_pair(t, Value()));
        }
        key->second = std::move(value);
      }

      /// deletes the key at t (within kKeyTimeEpsilon): false if there is none. When it deletes the
      /// last key, its value goes to lastValue (the value of the curve without keys).
      template <class Value> bool deleteKey(Keys<Value> &keys, double t, Value &lastValue)
      {
        const auto it = findKey(keys, t);
        if (it == keys.end()) {
          return false;
        }
        if (keys.size() == 1) {
          lastValue = it->second;
        }
        keys.erase(it);
        return true;
      }

      /// the option IDs that a string choice parameter has had, so that its curve holds their
      /// indices (an option ID stays the same when the options change); index 0 is the default
      class OptionIDs {
      public:
        explicit OptionIDs(std::string defaultID) : _ids(1, std::move(defaultID)) {}
        /// the index of an ID, added if it is new
        double index(const std::string &id)
        {
          const auto it = std::find(_ids.begin(), _ids.end(), id);
          if (it != _ids.end()) {
            return static_cast<double>(it - _ids.begin());
          }
          _ids.push_back(id);
          return static_cast<double>(_ids.size() - 1);
        }
        /// the ID of a value of the curve
        const std::string &id(double index) const { return _ids[static_cast<std::size_t>(index)]; }

      private:
        std::vector<std::string> _ids;
      };

      /// dimension k of the slope between keys i and i + 1 (at distinct times)
      template <class Value> double secant(const Keys<Value> &keys, std::size_t i, std::size_t k)
      {
        return (component(keys[i + 1].second, k) - component(keys[i].second, k)) / (keys[i + 1].first - keys[i].first);
      }

      /// dimension k of the slope of an eSmooth curve at key i, between a key before it and a key
      /// after it (keys[i + 1].first > keys[i - 1].first): the Catmull-Rom slope (vnext - vprev) /
      /// (tnext - tprev), and 0 at a local extremum ("horizontal if outside the range",
      /// kOfxHostParametricInterpolationSmooth, this fork's version 2 extension of
      /// ofxParametricParam.h); then, as Natron's smooth keys, shortened so that each Bezier handle
      /// of the key (its value plus or minus the slope times a third of the interval) stays between
      /// the key's value and its neighbour's, so that the curve doesn't overshoot its keys
      template <class Value> double smoothInnerSlope(const Keys<Value> &keys, std::size_t i, std::size_t k)
      {
        const double t0 = keys[i - 1].first, t1 = keys[i].first, t2 = keys[i + 1].first;
        const double v0 = component(keys[i - 1].second, k);
        const double v1 = component(keys[i].second, k);
        const double v2 = component(keys[i + 1].second, k);
        if ((v0 < v1 && v1 > v2) || (v0 > v1 && v1 < v2)) {
          return 0.;
        }
        double m = (v2 - v0) / (t2 - t0);
        // (an interval of length 0, a step, has no handle)
        if (t1 > t0) {
          const double limit = 3. * std::fabs(v1 - v0) / (t1 - t0);
          m = (std::max)(-limit, (std::min)(m, limit));
        }
        if (t2 > t1) {
          const double limit = 3. * std::fabs(v2 - v1) / (t2 - t1);
          m = (std::max)(-limit, (std::min)(m, limit));
        }
        return m;
      }

      /// dimension k of the slope of an eSmooth curve of three keys or more at key i, where the
      /// curve is evaluated next to it (the interval between key i and its neighbour on that side
      /// isn't empty): at the first and the last key, the slope that makes the second derivative 0
      /// there (a natural end, as Natron's end keys), which stays between 0 and 1.5 times the slope
      /// to the next (previous) key: no overshoot either; else smoothInnerSlope(). (value() draws
      /// two keys as the line between them.)
      template <class Value> double smoothSlope(const Keys<Value> &keys, std::size_t i, std::size_t k)
      {
        const std::size_t n = keys.size();
        if (i == 0) {
          return 1.5 * secant(keys, 0, k) - 0.5 * smoothInnerSlope(keys, 1, k);
        }
        if (i == n - 1) {
          return 1.5 * secant(keys, n - 2, k) - 0.5 * smoothInnerSlope(keys, n - 2, k);
        }
        return smoothInnerSlope(keys, i, k);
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
        const double h = hi->first - lo->first;
        const double a = (t - lo->first) / h;
        const double v1 = component(hi->second, k);
        if (interpolation == eSmooth && keys.size() > 2) {
          // the cubic Hermite segment with the slopes of smoothSlope() at its two keys (two keys:
          // the line, below, exactly as a linear curve)
          const std::size_t i = static_cast<std::size_t>(lo - keys.begin());
          const double b = 1. - a;
          return (1. + 2. * a) * b * b * v0 + a * b * b * h * smoothSlope(keys, i, k)
                 + a * a * (3. - 2. * a) * v1 - a * a * b * h * smoothSlope(keys, i + 1, k);
        }
        const double v = v0 + a * (v1 - v0);
        return interpolation == eLinearRounded ? std::floor(v + 0.5) : v;
      }

      /// dimension k of the derivative at t of value(): the slope between the two keys around t,
      /// 0 outside the keys and for a held curve. Keys at distinct times; eLinear or eConstant: "Only
      /// double and colour params can have their derivatives found" (ofxParam.h), and the slope
      /// isn't the derivative of a rounded curve. Not eSmooth (the parametric curves have no
      /// derivative in the suite): the slope would be the secant's.
      template <class Value> double derivative(const Keys<Value> &keys, double t, Interpolation interpolation, std::size_t k = 0)
      {
        assert(interpolation != eSmooth);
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
      /// integrated" (ofxParam.h), and the trapezoid isn't the integral of a rounded curve. Not
      /// eSmooth (the parametric curves have no integral in the suite): the trapezoids would miss
      /// the cubic's area.
      template <class Value> double integral(const Keys<Value> &keys, double t1, double t2, Interpolation interpolation, std::size_t k = 0)
      {
        assert(interpolation != eSmooth);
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

      /// The value of an animatable parameter (integer, double, boolean, choice, colour, 2D and 3D;
      /// the string choices of the hosts that animate them), with the KeyframeParam functions of
      /// ofxParam.h: a constant value, or keys, set with paramSetValueAtTime. Between keys, the
      /// values are interpolated linearly (eLinear), linearly then rounded (integers,
      /// eLinearRounded), or held until the next key (booleans and choices, eConstant); before the
      /// first key and after the last one, they are those of the first and last keys.
      /// paramSetValue on a parameter with keys sets the key at the current time, which the
      /// constructor's callback gives (the host's timeLineGetTime(): hostDemo and ofxh set it to
      /// the time of the current action), and which a curve without keys doesn't ask for. A
      /// parameter that doesn't animate has no keys: paramSetValueAtTime sets its value.
      class Curve {
      public:
        using Keys = CurveExample::Keys<std::vector<double>>; ///< by increasing time
        using TimeFunction = std::function<double()>;

        /// defaultValue: one value per dimension. animates: false for a parameter without keys
        /// (kOfxParamPropAnimates=0, or a type of parameter that the host doesn't animate).
        Curve(TimeFunction currentTime, Interpolation interpolation, std::vector<double> defaultValue, bool animates)
          : _currentTime(std::move(currentTime))
          , _interpolation(interpolation)
          , _animates(animates)
          , _value(std::move(defaultValue))
        {
        }

        void getCurrent(double *v) const
        {
          // (without asking the current time when there are no keys)
          get(_keys.empty() ? 0. : _currentTime(), v);
        }

        void get(OfxTime time, double *v) const
        {
          for (std::size_t k = 0; k < _value.size(); ++k) {
            v[k] = _keys.empty() ? _value[k] : value(_keys, time, _interpolation, k);
          }
        }

        // Every member that takes a `const double *v` or a `double *v` reads or writes v[k] for k
        // below the dimension, in an index loop. std::copy, std::fill, std::all_of,
        // std::vector::assign and the iterator constructor would turn [v, v + dimension) into a
        // memmove or memset of a runtime size, which GCC 13 to 16 wrongly flag (-Warray-bounds,
        // -Wstringop-overread) once inlined into a one-dimensional parameter's get() or set(),
        // whose v is the address of a single double (the dimension is 1 there).

        /// kOfxStatErrValue if a value is not finite: an infinite key time or value would give
        /// inf/inf, inf-inf or 0*inf (NaN) in the interpolation, the derivative and the integral
        OfxStatus set(const double *v)
        {
          if (!allFinite(v)) {
            return kOfxStatErrValue;
          }
          if (_keys.empty()) {
            _value = values(v);
            return kOfxStatOK;
          }
          return set(_currentTime(), v); // a parameter with keys: the key at the current time
        }

        /// kOfxStatErrValue if the time or a value is not finite
        OfxStatus set(OfxTime time, const double *v)
        {
          if (!isFinite(time) || !allFinite(v)) {
            return kOfxStatErrValue;
          }
          if (!_animates) {
            _value = values(v);
            return kOfxStatOK;
          }
          setKey(_keys, time, values(v));
          return kOfxStatOK;
        }

        void derive(OfxTime time, double *v) const
        {
          for (std::size_t k = 0; k < _value.size(); ++k) {
            v[k] = derivative(_keys, time, _interpolation, k);
          }
        }

        /// the integral of the (piecewise linear or piecewise constant) curve from time1 to time2;
        /// kOfxStatErrValue if a bound is not finite (an infinite interval gives inf-inf or 0*inf)
        OfxStatus integrate(OfxTime time1, OfxTime time2, double *v) const
        {
          if (!isFinite(time1) || !isFinite(time2)) {
            for (std::size_t k = 0; k < _value.size(); ++k) {
              v[k] = 0.;
            }
            return kOfxStatErrValue;
          }
          for (std::size_t k = 0; k < _value.size(); ++k) {
            v[k] = _keys.empty() ? _value[k] * (time2 - time1) : integral(_keys, time1, time2, _interpolation, k);
          }
          return kOfxStatOK;
        }

        OfxStatus getNumKeys(unsigned int &nKeys) const
        {
          nKeys = static_cast<unsigned int>(_keys.size());
          return kOfxStatOK;
        }

        OfxStatus getKeyTime(int nth, OfxTime &time) const
        {
          if (nth < 0 || nth >= static_cast<int>(_keys.size())) {
            return kOfxStatErrBadIndex; // "the nthKey does not exist"
          }
          time = _keys[nth].first;
          return kOfxStatOK;
        }

        /// direction == 0: the key at time (within kKeyTimeEpsilon); > 0: the next key after
        /// time; < 0: the previous key before time
        OfxStatus getKeyIndex(OfxTime time, int direction, int &index) const
        {
          index = keyIndex(_keys, time, direction); // "set to -1 if no key was found"
          return index < 0 ? kOfxStatFailed : kOfxStatOK; // kOfxStatFailed: "the search failed to find a key"
        }

        OfxStatus deleteKey(OfxTime time)
        {
          // the last key: its value stays
          return CurveExample::deleteKey(_keys, time, _value) ? kOfxStatOK
                                                              : kOfxStatErrBadIndex; // "no key at the given time"
        }

        OfxStatus deleteAllKeys()
        {
          if (!_keys.empty()) {
            getCurrent(&_value[0]); // the value at the current time stays
            _keys.clear();
          }
          return kOfxStatOK;
        }

        const Keys &getKeys() const { return _keys; }
        int getDimension() const { return static_cast<int>(_value.size()); }
        bool getAnimates() const { return _animates; }

      private:
        // (bit tests, which -ffast-math doesn't remove)
        static bool isFinite(double v) { return !OFX::IsNaN(v) && !OFX::IsInfinite(v); }
        bool allFinite(const double *v) const
        {
          for (std::size_t k = 0; k < _value.size(); ++k) {
            if (!isFinite(v[k])) {
              return false;
            }
          }
          return true;
        }

        /// v[0], ..., v[dimension - 1]
        std::vector<double> values(const double *v) const
        {
          std::vector<double> r(_value.size());
          for (std::size_t k = 0; k < r.size(); ++k) {
            r[k] = v[k];
          }
          return r;
        }

        TimeFunction _currentTime;
        Interpolation _interpolation;
        bool _animates;
        std::vector<double> _value; // without keys; its size is the dimension
        Keys _keys;
      };
    }
  }
}

#endif
