// Copyright OpenFX and contributors to the OpenFX project.
// SPDX-License-Identifier: BSD-3-Clause
#ifndef HOST_DEMO_PARAM_INSTANCE_H
#define HOST_DEMO_PARAM_INSTANCE_H

#include <cstddef>
#include <string>
#include <vector>

// the curve math of HostSupport's examples, by its path from here (SF.12), so that every build of
// these sources finds it without an include directory: hostDemo's, the check programs', and the
// plug-in repositories' test hosts
#include "../src/curves/ofxhCurveExample.h"

namespace MyHost {

  /// the parameter type whose values a parameter of this type has: the type itself, but
  /// kOfxParamTypeInteger for kFnOfxParamTypeViewChooser and kOfxParamTypeInteger2D for
  /// kFnOfxParamTypeViewPair, a "1D int param" and a "2D int param" (nuke/fnOfxExtensions.h,
  /// Host::enableNukeViewParams())
  std::string valueType(const std::string& type);

  // All the param instances below store their value, initialised from the
  // default value of the descriptor (kOfxParamPropDefault). The numeric ones (MyCurve) may have
  // keys, and so may the string choice ones when the host advertises string choice animation
  // (kOfxParamHostPropSupportsStrChoiceAnimation, --strchoice); the string, custom and bytes ones,
  // and the string choice ones otherwise, don't animate: get(time, ...) returns the stored value,
  // and set(time, ...) sets it.

  class MyPushbuttonInstance : public OFX::Host::Param::PushbuttonInstance {
  protected:
    MyEffectInstance*   _effect;
    OFX::Host::Param::Descriptor& _descriptor;
  public:
    MyPushbuttonInstance(MyEffectInstance* effect, const std::string& name, OFX::Host::Param::Descriptor& descriptor);
  };

  class MyStringInstance : public OFX::Host::Param::StringInstance {
    std::string _s;
  protected:
    MyEffectInstance*   _effect;
    OFX::Host::Param::Descriptor& _descriptor;
  public:
    MyStringInstance(MyEffectInstance* effect, const std::string& name, OFX::Host::Param::Descriptor& descriptor);
    OfxStatus get(std::string&);
    OfxStatus get(OfxTime time, std::string&);
    OfxStatus set(const char*);
    OfxStatus set(OfxTime time, const char*);
  };

  class MyCustomInstance : public OFX::Host::Param::CustomInstance {
    std::string _s;
  protected:
    MyEffectInstance*   _effect;
    OFX::Host::Param::Descriptor& _descriptor;
  public:
    MyCustomInstance(MyEffectInstance* effect, const std::string& name, OFX::Host::Param::Descriptor& descriptor);
    OfxStatus get(std::string&);
    OfxStatus get(OfxTime time, std::string&);
    OfxStatus set(const char*);
    OfxStatus set(OfxTime time, const char*);
  };

  class MyBytesInstance : public OFX::Host::Param::BytesInstance {
    std::vector<unsigned char> _value;
  protected:
    MyEffectInstance*   _effect;
    OFX::Host::Param::Descriptor& _descriptor;
  public:
    MyBytesInstance(MyEffectInstance* effect, const std::string& name, OFX::Host::Param::Descriptor& descriptor);
    OfxStatus get(std::vector<unsigned char>&);
    OfxStatus get(OfxTime time, std::vector<unsigned char>&);
    OfxStatus set(const unsigned char* data, size_t length);
    OfxStatus set(OfxTime time, const unsigned char* data, size_t length);
  };

  /// The value of an animatable parameter (integer, double, boolean, choice, colour, 2D and 3D):
  /// a constant value, or keys, set with paramSetValueAtTime (or hostDemo's -s name@t=value).
  /// Between keys, values are interpolated linearly (eLinear), linearly then rounded (integers,
  /// eLinearRounded), or held until the next key (booleans and choices, eConstant); before the
  /// first key and after the last one, they are those of the first and last keys: the curve math
  /// of HostSupport's examples (ofxhCurveExample.h), which the Python host's parameters share.
  /// paramSetValue on a parameter with keys sets the key at the current time (the time of the
  /// action, see MyEffectInstance::timeLineGetTime()). A parameter that doesn't animate
  /// (kOfxParamPropAnimates=0) has no keys: paramSetValueAtTime sets its value.
  class MyCurve {
  public:
    typedef OFX::Host::CurveExample::Keys<std::vector<double> > Keys; ///< by increasing time
    /// hostAnimates: false if the host doesn't animate this type of parameter (no keys, whatever
    /// kOfxParamPropAnimates)
    MyCurve(MyEffectInstance* effect, const OFX::Host::Param::Descriptor& descriptor, int dimension,
            OFX::Host::CurveExample::Interpolation interpolation, const double* defaultValue,
            bool hostAnimates = true);
    void getCurrent(double* v) const;
    void get(OfxTime time, double* v) const;
    OfxStatus set(const double* v); ///< kOfxStatErrValue if a value is not finite
    OfxStatus set(OfxTime time, const double* v); ///< kOfxStatErrValue if the time or a value is not finite
    void derive(OfxTime time, double* v) const;
    OfxStatus integrate(OfxTime time1, OfxTime time2, double* v) const; ///< kOfxStatErrValue if a bound is not finite
    OfxStatus getNumKeys(unsigned int& nKeys) const;
    OfxStatus getKeyTime(int nth, OfxTime& time) const;
    OfxStatus getKeyIndex(OfxTime time, int direction, int& index) const;
    OfxStatus deleteKey(OfxTime time);
    OfxStatus deleteAllKeys();
    const Keys& getKeys() const { return _keys; }
    int getDimension() const { return static_cast<int>(_dimension); }
    bool getAnimates() const { return _animates; }
  private:
    Keys::const_iterator keyAtOrAfter(OfxTime time) const;
    Keys::const_iterator findKey(OfxTime time) const;
    OfxTime currentTime() const;
    MyEffectInstance* _effect;
    std::size_t _dimension;
    OFX::Host::CurveExample::Interpolation _interpolation;
    bool _animates;
    std::vector<double> _value; // without keys
    Keys _keys;
  };

  // the KeyframeParam functions of the animatable parameters, and access to their curve
#define MYHOST_CURVE_METHODS \
    OfxStatus getNumKeys(unsigned int& nKeys) const { return _curve.getNumKeys(nKeys); } \
    OfxStatus getKeyTime(int nth, OfxTime& time) const { return _curve.getKeyTime(nth, time); } \
    OfxStatus getKeyIndex(OfxTime time, int direction, int& index) const { return _curve.getKeyIndex(time, direction, index); } \
    OfxStatus deleteKey(OfxTime time) { return _curve.deleteKey(time); } \
    OfxStatus deleteAllKeys() { return _curve.deleteAllKeys(); } \
    const MyCurve& getCurve() const { return _curve; }

  class MyIntegerInstance : public OFX::Host::Param::IntegerInstance {
    MyCurve _curve;
  protected:
    MyEffectInstance*   _effect;
    OFX::Host::Param::Descriptor& _descriptor;
  public:
    MyIntegerInstance(MyEffectInstance* effect, const std::string& name, OFX::Host::Param::Descriptor& descriptor);
    OfxStatus get(int&);
    OfxStatus get(OfxTime time, int&);
    OfxStatus set(int);
    OfxStatus set(OfxTime time, int);
    MYHOST_CURVE_METHODS
  };

  class MyDoubleInstance : public OFX::Host::Param::DoubleInstance {
    MyCurve _curve;
  protected:
    MyEffectInstance*   _effect;
    OFX::Host::Param::Descriptor& _descriptor;
  public:
    MyDoubleInstance(MyEffectInstance* effect, const std::string& name, OFX::Host::Param::Descriptor& descriptor);
    OfxStatus get(double&);
    OfxStatus get(OfxTime time, double&);
    OfxStatus set(double);
    OfxStatus set(OfxTime time, double);
    OfxStatus derive(OfxTime time, double&);
    OfxStatus integrate(OfxTime time1, OfxTime time2, double&);
    MYHOST_CURVE_METHODS
  };

  class MyBooleanInstance : public OFX::Host::Param::BooleanInstance {
    MyCurve _curve;
  protected:
    MyEffectInstance*   _effect;
    OFX::Host::Param::Descriptor& _descriptor;
  public:
    MyBooleanInstance(MyEffectInstance* effect, const std::string& name, OFX::Host::Param::Descriptor& descriptor);
    OfxStatus get(bool&);
    OfxStatus get(OfxTime time, bool&);
    OfxStatus set(bool);
    OfxStatus set(OfxTime time, bool);
    MYHOST_CURVE_METHODS
  };

  class MyChoiceInstance : public OFX::Host::Param::ChoiceInstance {
    MyCurve _curve;
  protected:
    MyEffectInstance*   _effect;
    OFX::Host::Param::Descriptor& _descriptor;
  public:
    MyChoiceInstance(MyEffectInstance* effect, const std::string& name, OFX::Host::Param::Descriptor& descriptor);
    OfxStatus get(int&);
    OfxStatus get(OfxTime time, int&);
    OfxStatus set(int);
    OfxStatus set(OfxTime time, int);
    MYHOST_CURVE_METHODS
  };

  /// keys held until the next key, as a choice's, if the host animates string choices
  /// (kOfxParamHostPropSupportsStrChoiceAnimation, --strchoice) and the parameter animates; else one
  /// value. The curve's values are indices in _ids, the option IDs the parameter has had.
  class MyStrChoiceInstance : public OFX::Host::Param::StrChoiceInstance {
    std::vector<std::string> _ids;
    MyCurve _curve;
    double idIndex(const std::string& id);
  protected:
    MyEffectInstance*   _effect;
    OFX::Host::Param::Descriptor& _descriptor;
  public:
    MyStrChoiceInstance(MyEffectInstance* effect,  const std::string& name, OFX::Host::Param::Descriptor& descriptor);
    OfxStatus get(std::string&);
    OfxStatus get(OfxTime time, std::string&);
    OfxStatus set(const char*);
    OfxStatus set(OfxTime time, const char*);
    /// the option ID of a value of the curve (an index into the IDs the param has had)
    const std::string& idOf(double index) const { return _ids[static_cast<std::size_t>(index)]; }
    MYHOST_CURVE_METHODS
  };

  class MyRGBAInstance : public OFX::Host::Param::RGBAInstance {
    MyCurve _curve;
  protected:
    MyEffectInstance*   _effect;
    OFX::Host::Param::Descriptor& _descriptor;
  public:
    MyRGBAInstance(MyEffectInstance* effect, const std::string& name, OFX::Host::Param::Descriptor& descriptor);
    OfxStatus get(double&,double&,double&,double&);
    OfxStatus get(OfxTime time, double&,double&,double&,double&);
    OfxStatus set(double,double,double,double);
    OfxStatus set(OfxTime time, double,double,double,double);
    OfxStatus derive(OfxTime time, double&,double&,double&,double&);
    OfxStatus integrate(OfxTime time1, OfxTime time2, double&,double&,double&,double&);
    MYHOST_CURVE_METHODS
  };

  class MyRGBInstance : public OFX::Host::Param::RGBInstance {
    MyCurve _curve;
  protected:
    MyEffectInstance*   _effect;
    OFX::Host::Param::Descriptor& _descriptor;
  public:
    MyRGBInstance(MyEffectInstance* effect, const std::string& name, OFX::Host::Param::Descriptor& descriptor);
    OfxStatus get(double&,double&,double&);
    OfxStatus get(OfxTime time, double&,double&,double&);
    OfxStatus set(double,double,double);
    OfxStatus set(OfxTime time, double,double,double);
    OfxStatus derive(OfxTime time, double&,double&,double&);
    OfxStatus integrate(OfxTime time1, OfxTime time2, double&,double&,double&);
    MYHOST_CURVE_METHODS
  };

  class MyDouble2DInstance : public OFX::Host::Param::Double2DInstance {
    MyCurve _curve;
  protected:
    MyEffectInstance*   _effect;
    OFX::Host::Param::Descriptor& _descriptor;
  public:
    MyDouble2DInstance(MyEffectInstance* effect, const std::string& name, OFX::Host::Param::Descriptor& descriptor);
    OfxStatus get(double&,double&);
    OfxStatus get(OfxTime time, double&,double&);
    OfxStatus set(double,double);
    OfxStatus set(OfxTime time, double,double);
    OfxStatus derive(OfxTime time, double&,double&);
    OfxStatus integrate(OfxTime time1, OfxTime time2, double&,double&);
    MYHOST_CURVE_METHODS
  };

  class MyInteger2DInstance : public OFX::Host::Param::Integer2DInstance {
    MyCurve _curve;
  protected:
    MyEffectInstance*   _effect;
    OFX::Host::Param::Descriptor& _descriptor;
  public:
    MyInteger2DInstance(MyEffectInstance* effect, const std::string& name, OFX::Host::Param::Descriptor& descriptor);
    OfxStatus get(int&,int&);
    OfxStatus get(OfxTime time, int&,int&);
    OfxStatus set(int,int);
    OfxStatus set(OfxTime time, int,int);
    MYHOST_CURVE_METHODS
  };

  class MyDouble3DInstance : public OFX::Host::Param::Double3DInstance {
    MyCurve _curve;
  protected:
    MyEffectInstance*   _effect;
    OFX::Host::Param::Descriptor& _descriptor;
  public:
    MyDouble3DInstance(MyEffectInstance* effect, const std::string& name, OFX::Host::Param::Descriptor& descriptor);
    OfxStatus get(double&,double&,double&);
    OfxStatus get(OfxTime time, double&,double&,double&);
    OfxStatus set(double,double,double);
    OfxStatus set(OfxTime time, double,double,double);
    OfxStatus derive(OfxTime time, double&,double&,double&);
    OfxStatus integrate(OfxTime time1, OfxTime time2, double&,double&,double&);
    MYHOST_CURVE_METHODS
  };

  class MyInteger3DInstance : public OFX::Host::Param::Integer3DInstance {
    MyCurve _curve;
  protected:
    MyEffectInstance*   _effect;
    OFX::Host::Param::Descriptor& _descriptor;
  public:
    MyInteger3DInstance(MyEffectInstance* effect, const std::string& name, OFX::Host::Param::Descriptor& descriptor);
    OfxStatus get(int&,int&,int&);
    OfxStatus get(OfxTime time, int&,int&,int&);
    OfxStatus set(int,int,int);
    OfxStatus set(OfxTime time, int,int,int);
    MYHOST_CURVE_METHODS
  };

}

#endif // HOST_DEMO_PARAM_INSTANCE_H
