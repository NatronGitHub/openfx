// Copyright OpenFX and contributors to the OpenFX project.
// SPDX-License-Identifier: BSD-3-Clause

/** @brief This file contains code that skins the ofx param suite */

#include <algorithm> // find
#include <limits> // numeric_limits (DBL_MAX is missing with some C++20 toolchains)
#include <type_traits> // is_same
#include <cstring>
#include <stdexcept> // invalid_argument, logic_error
#ifdef DEBUG
#include <iostream>
#endif
#include "ofxsSupportPrivate.h"
#include "ofxParametricParam.h"
#ifdef OFX_EXTENSIONS_NUKE
#include "nuke/camera.h"
#include "nuke/fnOfxExtensions.h" // kFnOfxParamTypeViewChooser, kFnOfxParamTypeViewPair
#endif

template<typename T>
static inline void
unused(const T&) {}

#ifdef DEBUG
// We check that strings contained in StringParam are UTF-8 encoded
// See http://openfx.sourceforge.net/Documentation/1.4/ofxProgrammingReference.html#kOfxParamTypeString
//
// From http://stackoverflow.com/questions/1031645/how-to-detect-utf-8-in-plain-c
static bool is_utf8(const char * string)
{
  if(!string)
    return 0;
  
  const unsigned char * bytes = (const unsigned char *)string;
  while(*bytes)
  {
    if( (// ASCII
         // use bytes[0] <= 0x7F to allow ASCII control characters
         bytes[0] == 0x09 ||
         bytes[0] == 0x0A ||
         bytes[0] == 0x0D ||
         (0x20 <= bytes[0] && bytes[0] <= 0x7E)
         )
       ) {
      bytes += 1;
      continue;
    }
    
    if( (// non-overlong 2-byte
         (0xC2 <= bytes[0] && bytes[0] <= 0xDF) &&
         (0x80 <= bytes[1] && bytes[1] <= 0xBF)
         )
       ) {
      bytes += 2;
      continue;
    }
    
    if( (// excluding overlongs
         bytes[0] == 0xE0 &&
         (0xA0 <= bytes[1] && bytes[1] <= 0xBF) &&
         (0x80 <= bytes[2] && bytes[2] <= 0xBF)
         ) ||
       (// straight 3-byte
        ((0xE1 <= bytes[0] && bytes[0] <= 0xEC) ||
         bytes[0] == 0xEE ||
         bytes[0] == 0xEF) &&
        (0x80 <= bytes[1] && bytes[1] <= 0xBF) &&
        (0x80 <= bytes[2] && bytes[2] <= 0xBF)
        ) ||
       (// excluding surrogates
        bytes[0] == 0xED &&
        (0x80 <= bytes[1] && bytes[1] <= 0x9F) &&
        (0x80 <= bytes[2] && bytes[2] <= 0xBF)
        )
       ) {
      bytes += 3;
      continue;
    }
    
    if( (// planes 1-3
         bytes[0] == 0xF0 &&
         (0x90 <= bytes[1] && bytes[1] <= 0xBF) &&
         (0x80 <= bytes[2] && bytes[2] <= 0xBF) &&
         (0x80 <= bytes[3] && bytes[3] <= 0xBF)
         ) ||
       (// planes 4-15
        (0xF1 <= bytes[0] && bytes[0] <= 0xF3) &&
        (0x80 <= bytes[1] && bytes[1] <= 0xBF) &&
        (0x80 <= bytes[2] && bytes[2] <= 0xBF) &&
        (0x80 <= bytes[3] && bytes[3] <= 0xBF)
        ) ||
       (// plane 16
        bytes[0] == 0xF4 &&
        (0x80 <= bytes[1] && bytes[1] <= 0x8F) &&
        (0x80 <= bytes[2] && bytes[2] <= 0xBF) &&
        (0x80 <= bytes[3] && bytes[3] <= 0xBF)
        )
       ) {
      bytes += 4;
      continue;
    }
    
    return 0;
  }
  
  return 1;
}
#endif // DEBUG

/** @brief The core 'OFX Support' namespace, used by plugin implementations. All code for these are defined in the common support libraries. */
namespace OFX {

  /** @brief dummy page positioning parameter to be passed to @ref OFX::PageParamDescriptor::addChild */
  DummyParamDescriptor PageParamDescriptor::gSkipRow(kOfxParamPageSkipRow);

  /** @brief dummy page positioning parameter to be passed to @ref OFX::PageParamDescriptor::addChild */
  DummyParamDescriptor PageParamDescriptor::gSkipColumn(kOfxParamPageSkipColumn);

  /** @brief turns a ParamTypeEnum into the char * that raw OFX uses */
  const char * mapParamTypeEnumToString(ParamTypeEnum v)
  {
    switch(v) 
    {
    case eStringParam : return kOfxParamTypeString ;
    case eIntParam : return kOfxParamTypeInteger ;
    case eInt2DParam : return kOfxParamTypeInteger2D ;
    case eInt3DParam : return kOfxParamTypeInteger3D ;
    case eDoubleParam : return kOfxParamTypeDouble ;
    case eDouble2DParam : return kOfxParamTypeDouble2D ;
    case eDouble3DParam : return kOfxParamTypeDouble3D ;
    case eRGBParam : return kOfxParamTypeRGB ;
    case eRGBAParam : return kOfxParamTypeRGBA ;
    case eBooleanParam : return kOfxParamTypeBoolean ;
    case eChoiceParam : return kOfxParamTypeChoice ;
    case eStrChoiceParam : return kOfxParamTypeStrChoice;
    case eCustomParam : return kOfxParamTypeCustom ;
    case eGroupParam : return kOfxParamTypeGroup ;
    case ePageParam : return kOfxParamTypePage ;
    case ePushButtonParam : return kOfxParamTypePushButton ;
    case eParametricParam : return kOfxParamTypeParametric ;
    case eBytesParam : return kOfxParamTypeBytes ;
#ifdef OFX_EXTENSIONS_NUKE
    case eViewChooserParam : return kFnOfxParamTypeViewChooser ;
    case eViewPairParam : return kFnOfxParamTypeViewPair ;
#endif
    default: assert(false);
    }
    return kOfxParamTypeInteger;
  }

  static
  bool isEqual(const char* t1, const char* t2)
  {
    return strcmp(t1, t2)==0;
  }

  static
  ParamTypeEnum mapParamTypeStringToEnum(const char * v)
  {
    if(isEqual(kOfxParamTypeString,v)) 
      return eStringParam ;
    else if(isEqual(kOfxParamTypeInteger,v)) 
      return eIntParam ;
    else if(isEqual(kOfxParamTypeInteger2D,v)) 
      return eInt2DParam ;
    else if(isEqual(kOfxParamTypeInteger3D,v)) 
      return eInt3DParam ;
    else if(isEqual(kOfxParamTypeDouble,v)) 
      return eDoubleParam ;
    else if(isEqual(kOfxParamTypeDouble2D,v))
      return eDouble2DParam ;
    else if(isEqual(kOfxParamTypeDouble3D,v)) 
      return eDouble3DParam ;
    else if(isEqual(kOfxParamTypeRGB,v))
      return eRGBParam ;
    else if(isEqual(kOfxParamTypeRGBA,v))
      return eRGBAParam ;
    else if(isEqual(kOfxParamTypeBoolean,v))
      return eBooleanParam ;
    else if(isEqual(kOfxParamTypeChoice,v))
      return eChoiceParam ;
    else if (isEqual(kOfxParamTypeStrChoice, v))
      return eStrChoiceParam;
    else if(isEqual(kOfxParamTypeCustom ,v))
      return eCustomParam ;
    else if(isEqual(kOfxParamTypeGroup,v))
      return eGroupParam ;
    else if(isEqual(kOfxParamTypePage,v)) 
      return ePageParam ;
    else if(isEqual(kOfxParamTypePushButton,v))
      return ePushButtonParam ;
    else if(isEqual(kOfxParamTypeParametric,v))
      return eParametricParam ;
    else if(isEqual(kOfxParamTypeBytes,v))
      return eBytesParam ;
#ifdef OFX_EXTENSIONS_NUKE
    else if(isEqual(kFnOfxParamTypeViewChooser,v))
      return eViewChooserParam ;
    else if(isEqual(kFnOfxParamTypeViewPair,v))
      return eViewPairParam ;
#endif
    else
      assert(false);
    return ePushButtonParam ;
  }

#ifdef OFX_EXTENSIONS_VEGAS
  /** @brief map a std::string to a keyframe interpolation type */
  VegasInterpolationEnum mapToInterpolationEnum(const std::string &s)
  {
    if(s == kOfxVegasKeyframeInterpolationUnknown) return eVegasInterpolationUnknown;
    if(s == kOfxVegasKeyframeInterpolationLinear)  return eVegasInterpolationLinear;
    if(s == kOfxVegasKeyframeInterpolationFast)    return eVegasInterpolationFast; 
    if(s == kOfxVegasKeyframeInterpolationSlow)    return eVegasInterpolationSlow; 
    if(s == kOfxVegasKeyframeInterpolationSmooth)  return eVegasInterpolationSmooth; 
    if(s == kOfxVegasKeyframeInterpolationSharp)   return eVegasInterpolationSharp;  
    if(s == kOfxVegasKeyframeInterpolationHold)    return eVegasInterpolationHold;  
    if(s == kOfxVegasKeyframeInterpolationManual)  return eVegasInterpolationManual; 
    if(s == kOfxVegasKeyframeInterpolationSplit)   return eVegasInterpolationSplit;
    OFX::Log::error(true, "Unknown keyframe Interpolation '%s'", s.c_str());
    throw std::invalid_argument(s);
  }

  const char* mapToInterpolationTypeEnum(OFX::VegasInterpolationEnum type)
  {
         if(type == OFX::eVegasInterpolationUnknown) return kOfxVegasKeyframeInterpolationUnknown;
    else if(type == OFX::eVegasInterpolationLinear)  return kOfxVegasKeyframeInterpolationLinear; 
    else if(type == OFX::eVegasInterpolationFast)    return kOfxVegasKeyframeInterpolationFast;   
    else if(type == OFX::eVegasInterpolationSlow)    return kOfxVegasKeyframeInterpolationSlow;   
    else if(type == OFX::eVegasInterpolationSmooth)  return kOfxVegasKeyframeInterpolationSmooth; 
    else if(type == OFX::eVegasInterpolationSharp)   return kOfxVegasKeyframeInterpolationSharp;  
    else if(type == OFX::eVegasInterpolationHold)    return kOfxVegasKeyframeInterpolationHold;   
    else if(type == OFX::eVegasInterpolationManual)  return kOfxVegasKeyframeInterpolationManual; 
    else if(type == OFX::eVegasInterpolationSplit)   return kOfxVegasKeyframeInterpolationSplit;  
    OFX::Log::error(true, "Unknown interpolation type enum '%d'", type);
    return 0;
  }
#endif

  ////////////////////////////////////////////////////////////////////////////////
  // the base class for all param descriptors

  /** @brief ctor */
  ParamDescriptor::ParamDescriptor(const std::string &name, ParamTypeEnum type, OfxPropertySetHandle props)
    : _paramName(name)
    , _paramType(type)
    , _paramProps(props)
  {
    // validate the properities on this descriptor
    if(type != eDummyParam)
      OFX::Validation::validateParameterProperties(type, props, true); 
  }

  ParamDescriptor::~ParamDescriptor()
  {
  }

  /** @brief set the label property */
  void 
    ParamDescriptor::setLabel(const std::string &label)
  {
    _paramProps.propSetString(kOfxPropLabel, label);
  }

  /** @brief set the label properties */
  void 
    ParamDescriptor::setLabels(const std::string &label, const std::string &shortLabel, const std::string &longLabel)
  {
    setLabel(label);
    _paramProps.propSetString(kOfxPropShortLabel, shortLabel, false);
    _paramProps.propSetString(kOfxPropLongLabel, longLabel, false);
  }

  /** @brief set the param hint */
  void 
    ParamDescriptor::setHint(const std::string &v)
  {
    _paramProps.propSetString(kOfxParamPropHint, v, false);
  }

  /** @brief set the param label and hint */
  void 
    ParamDescriptor::setLabelAndHint(const std::string &label, const std::string &hint)
  {
    setLabel(label);
    setHint(hint);
  }

  /** @brief set the script name, default is the name it was defined with */
  void
    ParamDescriptor::setScriptName(const std::string &v)
  {
    _paramProps.propSetString(kOfxParamPropScriptName, v, false);
  }

  /** @brief set the secretness of the param, defaults to false */
  void 
    ParamDescriptor::setIsSecret(bool v)
  {
    OFX::Private::propSetIntOr(_paramProps, kOfxParamPropSecret, v, 0);
  }

  /** @brief set the if the param is enabled, defaults to true */
  void 
    ParamDescriptor::setEnabled(bool v)
  {
    OFX::Private::propSetIntOr(_paramProps, kOfxParamPropEnabled, v, 1);
  }

#ifdef OFX_EXTENSIONS_VEGAS
  /** @brief set if the parameter is expanded (Vegas specific), defaults to true */
  void 
    ParamDescriptor::setParameterExpanded(bool v)
  {
    _paramProps.propSetInt(kOfxParamPropParameterExpanded, v, false);
  }
#endif

#ifdef OFX_EXTENSIONS_NUKE
  void
    ParamDescriptor::setLayoutHint(const ELayoutHint layoutHint, int padWidth)
  {
    _paramProps.propSetInt(kOfxParamPropLayoutHint, static_cast<int>(layoutHint), false);
    if (layoutHint == eLayoutHintNoNewLine) {
      _paramProps.propSetInt(kOfxParamPropLayoutPadWidth, padWidth, false);
    }
  }
#endif
    
#ifdef OFX_EXTENSIONS_NATRON
    /** @brief When set to true, the parameter is specific to an effect instance of the plug-in and should have a
     unique representation for each instance. See descripton of kNatronOfxImageEffectContextTracker for more details
     on multiple instances and difference between shared and specific parameters.*/
  void
    ParamDescriptor::setInstanceSpecific(bool isSpecific)
  {
    _paramProps.propSetInt(kNatronOfxParamPropIsInstanceSpecific, (int)isSpecific, false);
  }

  /*Indicates if the plug-in description is written in markdown or plain-text otherwise */
  void
    ParamDescriptor::setDescriptionIsMarkdown(bool markdown)
  {
    _paramProps.propSetInt(kNatronOfxPropDescriptionIsMarkdown, (int)markdown, 0, false);
  }

  void
    ParamDescriptor::setInViewportLayoutHint(const ELayoutHint layoutHint, int padWidth)
  {
    _paramProps.propSetInt(kNatronOfxParamPropInViewerContextLayoutHint, static_cast<int>(layoutHint), false);
    if (layoutHint == eLayoutHintNoNewLine) {
      _paramProps.propSetInt(kNatronOfxParamPropInViewerContextLayoutPadWidth, padWidth, false);
    }
  }

  void
    ParamDescriptor::setInViewportLabel(const std::string& label)
  {
    _paramProps.propSetString(kNatronOfxParamPropInViewerContextLabel, label, 0, false);
  }

  void
    ParamDescriptor::setInViewportIsSecret(bool secret)
  {
    _paramProps.propSetInt(kNatronOfxParamPropInViewerContextSecret, (int)secret, 0, false);
  }
#endif

  /** @brief set the group param that is the parent of this one, default is to be ungrouped at the root level */
  void 
    ParamDescriptor::setParent(const GroupParamDescriptor &v)
  {
    OFX::Private::propSetStringOr(_paramProps, kOfxParamPropParent, v.getName(), "");
  }

  /** @brief set the icon file name (SVG or PNG) */
  void 
    ParamDescriptor::setIcon(const std::string &v, bool pngFormat)
  {
    _paramProps.propSetString(kOfxPropIcon, v, (int)pngFormat, false); // introduced in OFX 1.2
  }
    
  bool
  ParamDescriptor::getHostHasNativeOverlayHandle() const
  {
    bool v = _paramProps.propGetInt(kOfxParamPropHasHostOverlayHandle, 0, false) != 0; // OFX 1.2
    return v;
  }
    
  void
  ParamDescriptor::setUseHostNativeOverlayHandle(bool use)
  {
    _paramProps.propSetInt(kOfxParamPropUseHostOverlayHandle, use, 0, false); // OFX 1.2
  }

  void
  ParamDescriptor::setInteractSizeAspect(double aspect)
  {
    _paramProps.propSetDouble(kOfxParamPropInteractSizeAspect, aspect, false);
  }

  void
  ParamDescriptor::setInteractMinimumSize(double x, double y)
  {
    const double v[2] = { x, y };
    _paramProps.propSetDoubleN(kOfxParamPropInteractMinimumSize, v, 2, false);
  }

  void
  ParamDescriptor::setInteractPreferredSize(int x, int y)
  {
    const int v[2] = { x, y };
    _paramProps.propSetIntN(kOfxParamPropInteractPreferedSize, v, 2, false);
  }

  ////////////////////////////////////////////////////////////////////////////////
  // the base class for all params that can hold a value

  /** @brief ctor */
  ValueParamDescriptor::ValueParamDescriptor(const std::string &name, ParamTypeEnum type, OfxPropertySetHandle props)
    : ParamDescriptor(name, type, props)
  {
  }

  /** @brief dtor */
  ValueParamDescriptor::~ValueParamDescriptor()
  {
  }

  /** @brief set whether the param can animate, defaults to true in most cases */
  void ValueParamDescriptor::setAnimates(bool v)
  {
    OFX::Private::propSetIntOr(_paramProps, kOfxParamPropAnimates, v, 1);
  }

  /** @brief set whether the param is persistent, defaults to true */
  void ValueParamDescriptor::setIsPersistent(bool v)
  {
    OFX::Private::propSetIntOr(_paramProps, kOfxParamPropPersistant, v, 1);
  }

  /** @brief Set's whether the value of the param is significant (ie: affects the rendered image), defaults to true */
  void ValueParamDescriptor::setEvaluateOnChange(bool v)
  {
    OFX::Private::propSetIntOr(_paramProps, kOfxParamPropEvaluateOnChange, v, 1);
  }

  /** @brief Set's whether the value of the param is significant (ie: affects the rendered image), defaults to true */
  void ValueParamDescriptor::setCanUndo(bool v)
  {
    _paramProps.propSetInt(kOfxParamPropCanUndo, v, 0, false);
  }

  /** @brief Set's how any cache should be invalidated if the parameter is changed, defaults to eCacheInvalidateValueChange */
  void ValueParamDescriptor::setCacheInvalidation(CacheInvalidationEnum v)
  {
    switch(v) 
    {
    case eCacheInvalidateValueChange :
      OFX::Private::propSetStringOr(_paramProps, kOfxParamPropCacheInvalidation, kOfxParamInvalidateValueChange, kOfxParamInvalidateValueChange);
      break;

    case eCacheInvalidateValueChangeToEnd :
      OFX::Private::propSetStringOr(_paramProps, kOfxParamPropCacheInvalidation, kOfxParamInvalidateValueChangeToEnd, kOfxParamInvalidateValueChange);
      break;

    case eCacheInvalidateValueAll :
      OFX::Private::propSetStringOr(_paramProps, kOfxParamPropCacheInvalidation, kOfxParamInvalidateAll, kOfxParamInvalidateValueChange);
      break;
    }
  }

  void ValueParamDescriptor::setInteractDescriptor(ParamInteractDescriptor* desc)
  {
    _interact.reset(desc);
    OFX::Private::propSetPointerOr(_paramProps, kOfxParamPropInteractV1, (void*)desc->getMainEntry(), NULL);
    desc->setParamName(getName());
  }

  ////////////////////////////////////////////////////////////////////////////////
  // int param descriptor

  /** @brief ctor */

  static const char *mapInterpTypeEnumToStr(InterpTypeEnum v)
  {
    switch (v) {
    case eInterpTypeConstantStep: return kOfxParamInterpTypeConstantStep;
    case eInterpTypeSmooth: return kOfxParamInterpTypeSmooth;
    case eInterpTypeLinear:
    default: return kOfxParamInterpTypeLinear;
    }
  }

  static const char *mapColourManagementEnumToStr(ColourManagementEnum v)
  {
    switch (v) {
    case eColourManagementManaged: return kOfxParamColourManagementManaged;
    case eColourManagementSRGB: return kOfxParamColourManagementSRGB;
    case eColourManagementNone:
    default: return kOfxParamColourManagementNone;
    }
  }

  static ColourManagementEnum mapStrToColourManagementEnum(const std::string &s)
  {
    if (s == kOfxParamColourManagementManaged) return eColourManagementManaged;
    if (s == kOfxParamColourManagementSRGB) return eColourManagementSRGB;
    return eColourManagementNone; // absent, empty or unknown
  }

  /// Set the range and display range of a new numeric param descriptor to the spec's defaults (OFX
  /// 1.4 ofxParam.h, kOfxParamPropMin: "Default - the smallest possible value corresponding to the
  /// parameter type (eg: INT_MIN for an integer, -DBL_MAX for a double parameter)", and the largest
  /// for kOfxParamPropMax; the same for the display range), so that the host has them even if the
  /// plug-in never sets them: DaVinci Resolve clamps a Double or Int param that has no range and
  /// display range to (-1,1) or (0,0) (openfx-misc's README-hosts.txt). A conforming host already
  /// has these values: nothing changes there. The min first: "Setting this will also reset
  /// kOfxParamPropDisplayMin" (ofxParam.h). The plug-in didn't ask for these writes: best effort,
  /// they never throw.
  template <typename T>
  static void setSpecDefaultRange(PropertySet &props, int dimension)
  {
    static const struct { const char* name; bool isMin; } ranges[] = {
      { kOfxParamPropMin, true }, { kOfxParamPropMax, false },
      { kOfxParamPropDisplayMin, true }, { kOfxParamPropDisplayMax, false },
    };
    for (const auto& r : ranges) {
      const T v = r.isMin ? std::numeric_limits<T>::lowest() : std::numeric_limits<T>::max();
      for (int i = 0; i < dimension; ++i) {
        if constexpr (std::is_same<T, int>::value) {
          props.propSetInt(r.name, v, i, false);
        } else {
          props.propSetDouble(r.name, v, i, false);
        }
      }
    }
  }

  IntParamDescriptor::IntParamDescriptor(const std::string &name, OfxPropertySetHandle props)
    : IntParamDescriptor(name, eIntParam, props)
  {
  }

  IntParamDescriptor::IntParamDescriptor(const std::string &name, ParamTypeEnum type, OfxPropertySetHandle props)
    : ValueParamDescriptor(name, type, props)
  {
    setSpecDefaultRange<int>(_paramProps, 1);
  }

  /// set kOfxParamInterpType (not in OFX 1.5.1) on a numeric param descriptor: false, and no error,
  /// on a host that lacks it (an OFX 1.4 host, or one that has it only on 1D params)
  static bool setInterpTypeProp(PropertySet &paramProps, InterpTypeEnum v)
  {
    return OFX::Private::propSetStringIfSupported(paramProps, kOfxParamInterpType, mapInterpTypeEnumToStr(v));
  }

  /** @brief set the default interpolation (kOfxParamInterpType, not in OFX 1.5.1) */
  bool IntParamDescriptor::setInterpType(InterpTypeEnum v)
  {
    return setInterpTypeProp(_paramProps, v);
  }

  /** @brief set the default value, default is 0 */
  void 
    IntParamDescriptor::setDefault(int v)
  {
    _paramProps.propSetInt(kOfxParamPropDefault, v);
  }

  /** @brief set the hard min/max range, default is INT_MIN, INT_MAX */
  void 
    IntParamDescriptor::setRange(int min, int max)
  {
    _paramProps.propSetInt(kOfxParamPropMin, min);
    _paramProps.propSetInt(kOfxParamPropMax, max);
  }

  /** @brief set the display min and max, default is to be the same as the range param */
  void 
    IntParamDescriptor::setDisplayRange(int min, int max)
  {
    _paramProps.propSetInt(kOfxParamPropDisplayMin, min);
    _paramProps.propSetInt(kOfxParamPropDisplayMax, max);
  }

  ////////////////////////////////////////////////////////////////////////////////
  // 2D int param descriptor

  /** @brief ctor */
  Int2DParamDescriptor::Int2DParamDescriptor(const std::string &name, OfxPropertySetHandle props)
    : Int2DParamDescriptor(name, eInt2DParam, props)
  {
  }

  Int2DParamDescriptor::Int2DParamDescriptor(const std::string &name, ParamTypeEnum type, OfxPropertySetHandle props)
    : ValueParamDescriptor(name, type, props)
  {
    setSpecDefaultRange<int>(_paramProps, 2);
  }

  /** @brief set the default interpolation of every dimension (kOfxParamInterpType, not in OFX 1.5.1) */
  bool Int2DParamDescriptor::setInterpType(InterpTypeEnum v)
  {
    return setInterpTypeProp(_paramProps, v);
  }

  /** @brief set the default value, default is 0 */
  void 
    Int2DParamDescriptor::setDefault(int x, int y)
  {
    int v[2] = {x, y};
    _paramProps.propSetIntN(kOfxParamPropDefault, v, 2);
  }

  /** @brief set the hard min/max range, default is INT_MIN, INT_MAX */
  void 
    Int2DParamDescriptor::setRange(int xmin, int ymin,
    int xmax, int ymax)
  {
    int vmin[2] = {xmin, ymin};
    _paramProps.propSetIntN(kOfxParamPropMin, vmin, 2);
    int vmax[2] = {xmax, ymax};
    _paramProps.propSetIntN(kOfxParamPropMax, vmax, 2);
  }

  /** @brief set the display min and max, default is to be the same as the range param */
  void 
    Int2DParamDescriptor::setDisplayRange(int xmin, int ymin,
    int xmax, int ymax)
  {
    int vmin[2] = {xmin, ymin};
    _paramProps.propSetIntN(kOfxParamPropDisplayMin, vmin, 2);
    int vmax[2] = {xmax, ymax};
    _paramProps.propSetIntN(kOfxParamPropDisplayMax, vmax, 2);
  }

  void Int2DParamDescriptor::setDimensionLabels(const std::string& x, const std::string& y)
  {
    _paramProps.propSetString(kOfxParamPropDimensionLabel, x, 0, false);
    _paramProps.propSetString(kOfxParamPropDimensionLabel, y, 1, false);
  }

#ifdef OFX_EXTENSIONS_NUKE
  ////////////////////////////////////////////////////////////////////////////////
  // view chooser and view pair param descriptors (Nuke extension): 1D and 2D int params

  ViewChooserParamDescriptor::ViewChooserParamDescriptor(const std::string &name, OfxPropertySetHandle props)
    : IntParamDescriptor(name, eViewChooserParam, props)
  {
  }

  ViewPairParamDescriptor::ViewPairParamDescriptor(const std::string &name, OfxPropertySetHandle props)
    : Int2DParamDescriptor(name, eViewPairParam, props)
  {
  }
#endif

  ////////////////////////////////////////////////////////////////////////////////
  // 3D int param descriptor

  /** @brief ctor */
  Int3DParamDescriptor::Int3DParamDescriptor(const std::string &name, OfxPropertySetHandle props)
    : ValueParamDescriptor(name, eInt3DParam, props)
  {
    setSpecDefaultRange<int>(_paramProps, 3);
  }

  /** @brief set the default interpolation of every dimension (kOfxParamInterpType, not in OFX 1.5.1) */
  bool Int3DParamDescriptor::setInterpType(InterpTypeEnum v)
  {
    return setInterpTypeProp(_paramProps, v);
  }

  /** @brief set the default value, default is 0 */
  void 
    Int3DParamDescriptor::setDefault(int x, int y, int z)
  {
    int v[3] = {x, y, z};
    _paramProps.propSetIntN(kOfxParamPropDefault, v, 3);
  }

  /** @brief set the hard min/max range, default is INT_MIN, INT_MAX */
  void 
    Int3DParamDescriptor::setRange(int xmin, int ymin, int zmin,
    int xmax, int ymax, int zmax)
  {
    int vmin[3] = {xmin, ymin, zmin};
    _paramProps.propSetIntN(kOfxParamPropMin, vmin, 3);
    int vmax[3] = {xmax, ymax, zmax};
    _paramProps.propSetIntN(kOfxParamPropMax, vmax, 3);
  }

  /** @brief set the display min and max, default is to be the same as the range param */
  void 
    Int3DParamDescriptor::setDisplayRange(int xmin, int ymin, int zmin,
    int xmax, int ymax, int zmax)
  {
    int vmin[3] = {xmin, ymin, zmin};
    _paramProps.propSetIntN(kOfxParamPropDisplayMin, vmin, 3);
    int vmax[3] = {xmax, ymax, zmax};
    _paramProps.propSetIntN(kOfxParamPropDisplayMax, vmax, 3);
  }

  void Int3DParamDescriptor::setDimensionLabels(const std::string& x, const std::string& y, const std::string& z)
  {
    _paramProps.propSetString(kOfxParamPropDimensionLabel, x, 0, false);
    _paramProps.propSetString(kOfxParamPropDimensionLabel, y, 1, false);
    _paramProps.propSetString(kOfxParamPropDimensionLabel, z, 2, false);
  }

  ////////////////////////////////////////////////////////////////////////////////
  // base class for all double param descriptors

  /** @brief hidden constructor */
  BaseDoubleParamDescriptor::BaseDoubleParamDescriptor(const std::string &name, ParamTypeEnum type, OfxPropertySetHandle props)
    : ValueParamDescriptor(name, type, props)
  {
  }

  /// set kOfxParamPropDoubleType ("Default - kOfxParamDoubleTypePlain"): a host without the property,
  /// or one that refuses the type (kOfxStatErrValue, e.g. a spatial type of OFX 1.2 in an OFX 1.1 host),
  /// keeps a plain double param
  static void setDoubleTypeProp(PropertySet &props, const char *type)
  {
    try {
      OFX::Private::propSetStringOr(props, kOfxParamPropDoubleType, type, kOfxParamDoubleTypePlain);
    } catch (const OFX::Exception::PropertyValueIllegalToHost &) {
      OFX::Log::warning(true, "setDoubleType(%s): the host refused this double type: the param is a plain double", type);
    }
  }

  /** @brief set the type of the double param, defaults to eDoubleTypePlain */
  void BaseDoubleParamDescriptor::setDoubleType(DoubleTypeEnum v)
  {
    switch(v) 
    {
    case eDoubleTypePlain :
      setDoubleTypeProp(_paramProps, kOfxParamDoubleTypePlain);
      break;
    case eDoubleTypeAngle :
      setDoubleTypeProp(_paramProps, kOfxParamDoubleTypeAngle);
      break;
    case eDoubleTypeScale :
      setDoubleTypeProp(_paramProps, kOfxParamDoubleTypeScale);
      break;
    case eDoubleTypeTime :
      setDoubleTypeProp(_paramProps, kOfxParamDoubleTypeTime);
      break;
    case eDoubleTypeAbsoluteTime :
      setDoubleTypeProp(_paramProps, kOfxParamDoubleTypeAbsoluteTime);
      break;
    case eDoubleTypeX :
      setDoubleTypeProp(_paramProps, kOfxParamDoubleTypeX);
      break;
    case eDoubleTypeXAbsolute :
      setDoubleTypeProp(_paramProps, kOfxParamDoubleTypeXAbsolute);
      break;
    case eDoubleTypeY :
      setDoubleTypeProp(_paramProps, kOfxParamDoubleTypeY);
      break;
    case eDoubleTypeYAbsolute :
      setDoubleTypeProp(_paramProps, kOfxParamDoubleTypeYAbsolute);
      break;
    case eDoubleTypeXY :
      setDoubleTypeProp(_paramProps, kOfxParamDoubleTypeXY);
      break;
    case eDoubleTypeXYAbsolute :
      setDoubleTypeProp(_paramProps, kOfxParamDoubleTypeXYAbsolute);
      break;
#ifdef kOfxParamDoubleTypeNormalisedX
    case eDoubleTypeNormalisedX :
      setDoubleTypeProp(_paramProps, kOfxParamDoubleTypeNormalisedX);
      break;
    case eDoubleTypeNormalisedY :
      setDoubleTypeProp(_paramProps, kOfxParamDoubleTypeNormalisedY);
      break;
    case eDoubleTypeNormalisedXAbsolute :
      setDoubleTypeProp(_paramProps, kOfxParamDoubleTypeNormalisedXAbsolute);
      break;
    case eDoubleTypeNormalisedYAbsolute :
      setDoubleTypeProp(_paramProps, kOfxParamDoubleTypeNormalisedYAbsolute);
      break;
    case eDoubleTypeNormalisedXY :
      setDoubleTypeProp(_paramProps, kOfxParamDoubleTypeNormalisedXY);
      break;
    case eDoubleTypeNormalisedXYAbsolute :
      setDoubleTypeProp(_paramProps, kOfxParamDoubleTypeNormalisedXYAbsolute);
      break;
#endif
#ifdef OFX_EXTENSIONS_VEGAS
    case eDoubleTypePolar :
      setDoubleTypeProp(_paramProps, kOfxParamDoubleTypePolar);
      break;
    case eDoubleTypeChrominance :
      setDoubleTypeProp(_paramProps, kOfxParamDoubleTypeChrominance);
      break;
#endif
    }
    // OFX 1.5.1 ofxParam.h, kOfxParamPropDefaultCoordinateSystem: "Default -
    // kOfxParamCoordinatesCanonical", "Property Set - Non normalised spatial double parameters, ie:
    // any double param who's kOfxParamPropDoubleType is set to one of... kOfxParamDoubleTypeX,
    // XAbsolute, Y, YAbsolute, XY, XYAbsolute". Nuke 10 defaults XY and XYAbsolute to normalised
    // (openfx-misc's README-hosts.txt), so write the plug-in's choice, or canonical. Only where the
    // host has the property: an OFX 1.1 host takes defaults as canonical anyway. If the host refused
    // the type (the param stays Plain), this still writes where the host has the property: harmless,
    // since the hosts that refuse spatial types are OFX 1.1 hosts, which don't have it
    switch (v) {
    case eDoubleTypeX :
    case eDoubleTypeXAbsolute :
    case eDoubleTypeY :
    case eDoubleTypeYAbsolute :
    case eDoubleTypeXY :
    case eDoubleTypeXYAbsolute :
      if (supportsDefaultCoordinateSystem()) {
        setDefaultCoordinateSystem(_defaultCoordinateSystem);
      }
      break;
    default :
      break;
    }
  }

  /** @brief returns true if the param descriptor prop kOfxParamPropDefaultCoordinateSystem is present */
  bool BaseDoubleParamDescriptor::supportsDefaultCoordinateSystem()
  {
    //OfxStatus stat = Private::gPropSuite->propSetString(_paramProps.propSetHandle(), kOfxParamPropDefaultCoordinateSystem, 0, kOfxParamCoordinatesCanonical);
    const char *value = NULL;
    OfxStatus stat = Private::gPropSuite->propGetString(_paramProps.propSetHandle(), kOfxParamPropDefaultCoordinateSystem, 0, &value);
    return (stat == kOfxStatOK);
  }

  /** @brief set the type of coordinate system for default values */
  void BaseDoubleParamDescriptor::setDefaultCoordinateSystem(DefaultCoordinateSystemEnum v)
  {
    // this property was introduced with OpenFX 1.2. Remembered for setDoubleType()
    _defaultCoordinateSystem = v;
    switch(v)
    {
    case eCoordinatesCanonical :
      _paramProps.propSetString(kOfxParamPropDefaultCoordinateSystem, kOfxParamCoordinatesCanonical, false);
      break;
    case eCoordinatesNormalised :
      _paramProps.propSetString(kOfxParamPropDefaultCoordinateSystem, kOfxParamCoordinatesNormalised, false);
      break;
    }
  }

  /** @brief set the sensitivity of any gui slider */
  void BaseDoubleParamDescriptor::setIncrement(double v)
  {
    OFX::Private::propSetDoubleOr(_paramProps, kOfxParamPropIncrement, v, 1.);
  }

  /** @brief set the number of digits printed after a decimal point in any gui */
  void BaseDoubleParamDescriptor::setDigits(int v)
  {
    OFX::Private::propSetIntOr(_paramProps, kOfxParamPropDigits, v, 2);
  }

  /** @brief set the default interpolation of every dimension (kOfxParamInterpType, not in OFX 1.5.1) */
  bool BaseDoubleParamDescriptor::setInterpType(InterpTypeEnum v)
  {
    return setInterpTypeProp(_paramProps, v);
  }

  ////////////////////////////////////////////////////////////////////////////////
  // double param descriptor

  /** @brief ctor */
  DoubleParamDescriptor::DoubleParamDescriptor(const std::string &name, OfxPropertySetHandle props)
    : BaseDoubleParamDescriptor(name, eDoubleParam, props)
  {
    setSpecDefaultRange<double>(_paramProps, 1);
  }

  /** @brief set the default value, default is 0 */
  void 
    DoubleParamDescriptor::setDefault(double v)
  {
    _paramProps.propSetDouble(kOfxParamPropDefault, v);
  }

  /** @brief set the hard min/max range, default is DOUBLE_MIN, DOUBLE_MAX */
  void 
    DoubleParamDescriptor::setRange(double min, double max)
  {
    _paramProps.propSetDouble(kOfxParamPropMin, min);
    _paramProps.propSetDouble(kOfxParamPropMax, max);
  }

  /** @brief set the display min and max, default is to be the same as the range param */
  void 
    DoubleParamDescriptor::setDisplayRange(double min, double max)
  {
    _paramProps.propSetDouble(kOfxParamPropDisplayMin, min);
    _paramProps.propSetDouble(kOfxParamPropDisplayMax, max);
  }

  ////////////////////////////////////////////////////////////////////////////////
  // 2D double param descriptor

  /** @brief ctor */
  Double2DParamDescriptor::Double2DParamDescriptor(const std::string &name, OfxPropertySetHandle props)
    : BaseDoubleParamDescriptor(name, eDouble2DParam, props)
  {
    setSpecDefaultRange<double>(_paramProps, 2);
  }

#ifdef OFX_EXTENSIONS_NATRON
  /**
   * @brief Set as the
   **/
  void Double2DParamDescriptor::setRectanglePart(RectangleParamPartEnum rectanglePart)
  {
    int i = 0; // (eRectangleParamPartNone)
    switch (rectanglePart) {
      case eRectangleParamPartNone:
        i = 0;
        break;
      case eRectangleParamPartPosition:
        i = 1;
        break;
      case eRectangleParamPartSize:
        i = 2;
        break;
    }
    _paramProps.propSetInt(kNatronOfxParamPropTypeRectangle, i, 0, false);
  }
#endif
  
  /** @brief set the default value, default is 0 */
  void 
    Double2DParamDescriptor::setDefault(double x, double y)
  {
    double v[2] = {x, y};
    _paramProps.propSetDoubleN(kOfxParamPropDefault, v, 2);
  }

  /** @brief set the hard min/max range, default is DOUBLE_MIN, DOUBLE_MAX */
  void 
    Double2DParamDescriptor::setRange(double xmin, double ymin,
    double xmax, double ymax)
  {
    double vmin[2] = {xmin, ymin};
    _paramProps.propSetDoubleN(kOfxParamPropMin, vmin, 2);
    double vmax[2] = {xmax, ymax};
    _paramProps.propSetDoubleN(kOfxParamPropMax, vmax, 2);
  }

  /** @brief set the display min and max, default is to be the same as the range param */
  void 
    Double2DParamDescriptor::setDisplayRange(double xmin, double ymin,
    double xmax, double ymax)
  {
    double vmin[2] = {xmin, ymin};
    _paramProps.propSetDoubleN(kOfxParamPropDisplayMin, vmin, 2);
    double vmax[2] = {xmax, ymax};
    _paramProps.propSetDoubleN(kOfxParamPropDisplayMax, vmax, 2);
  }

  void Double2DParamDescriptor::setDimensionLabels(const std::string& x, const std::string& y)
  {
    OFX::Private::propSetStringOr(_paramProps, kOfxParamPropDimensionLabel, x, "x", 0);
    OFX::Private::propSetStringOr(_paramProps, kOfxParamPropDimensionLabel, y, "y", 1);
  }

#ifdef OFX_EXTENSIONS_VEGAS
  /** @brief set the color wheel level value, default is 0.75 */
  void Double2DParamDescriptor::setColorWheelLevel(double x)
  {
    _paramProps.propSetDouble(kOfxParamPropColorWheelLevel, x, false);
  }
#endif

  ////////////////////////////////////////////////////////////////////////////////
  // 3D double param descriptor

  /** @brief ctor */
  Double3DParamDescriptor::Double3DParamDescriptor(const std::string &name, OfxPropertySetHandle props)
    : BaseDoubleParamDescriptor(name, eDouble3DParam, props)
  {
    setSpecDefaultRange<double>(_paramProps, 3);
  }
  
#ifdef OFX_EXTENSIONS_NATRON
  /**
   * @brief Set the (1-based) matrix row
   **/
  void Double3DParamDescriptor::setMatrixRow(int rowIndex)
  {
    _paramProps.propSetInt(kNatronOfxParamPropDoubleTypeMatrix3x3, rowIndex, 0, false);
  }
#endif

  /** @brief set the default value, default is 0 */
  void 
    Double3DParamDescriptor::setDefault(double x, double y, double z)
  {
    double v[3] = {x, y, z};
    _paramProps.propSetDoubleN(kOfxParamPropDefault, v, 3);
  }

  /** @brief set the hard min/max range, default is -DBL_MAX, DBL_MAX */
  void 
    Double3DParamDescriptor::setRange(double xmin, double ymin, double zmin,
    double xmax, double ymax, double zmax)
  {
    double vmin[3] = {xmin, ymin, zmin};
    _paramProps.propSetDoubleN(kOfxParamPropMin, vmin, 3);
    double vmax[3] = {xmax, ymax, zmax};
    _paramProps.propSetDoubleN(kOfxParamPropMax, vmax, 3);
  }

  /** @brief set the display min and max, default is to be the same as the range param */
  void 
    Double3DParamDescriptor::setDisplayRange(double xmin, double ymin, double zmin,
    double xmax, double ymax, double zmax)
  {
    double vmin[3] = {xmin, ymin, zmin};
    _paramProps.propSetDoubleN(kOfxParamPropDisplayMin, vmin, 3);
    double vmax[3] = {xmax, ymax, zmax};
    _paramProps.propSetDoubleN(kOfxParamPropDisplayMax, vmax, 3);
  }

  void Double3DParamDescriptor::setDimensionLabels(const std::string& x, const std::string& y, const std::string& z)
  {
    OFX::Private::propSetStringOr(_paramProps, kOfxParamPropDimensionLabel, x, "x", 0);
    OFX::Private::propSetStringOr(_paramProps, kOfxParamPropDimensionLabel, y, "y", 1);
    OFX::Private::propSetStringOr(_paramProps, kOfxParamPropDimensionLabel, z, "z", 2);
  }

  ////////////////////////////////////////////////////////////////////////////////
  // RGB param descriptor

  /** @brief hidden constructor */
  RGBParamDescriptor::RGBParamDescriptor(const std::string &name, OfxPropertySetHandle props)
    : ValueParamDescriptor(name, eRGBParam, props)
  {
  }

  /** @brief declare the encoding of the colour values (kOfxParamPropColourManagement, not in OFX 1.5.1).
   "A plug-in MUST check the status returned when setting this property", hence the return value. */
  bool RGBParamDescriptor::setColourManagement(ColourManagementEnum v)
  {
    return OFX::Private::propSetStringIfSupported(_paramProps, kOfxParamPropColourManagement, mapColourManagementEnumToStr(v));
  }

  /** @brief set the default interpolation of every dimension (kOfxParamInterpType, not in OFX 1.5.1) */
  bool RGBParamDescriptor::setInterpType(InterpTypeEnum v)
  {
    return setInterpTypeProp(_paramProps, v);
  }

  /** @brief set the default value */
  void  RGBParamDescriptor::setDefault(double r, double g, double b)
  {
    double v[3] = {r, g, b};
    _paramProps.propSetDoubleN(kOfxParamPropDefault, v, 3);
  }

  /** @brief set the hard min/max range, default is 0., 1. */
  void 
    RGBParamDescriptor::setRange(double rmin, double gmin, double bmin,
    double rmax, double gmax, double bmax)
  {
    double vmin[3] = {rmin, gmin, bmin};
    _paramProps.propSetDoubleN(kOfxParamPropMin, vmin, 3);
    double vmax[3] = {rmax, gmax, bmax};
    _paramProps.propSetDoubleN(kOfxParamPropMax, vmax, 3);
  }

  /** @brief set the display min and max, default is to be the same as the range param */
  void 
    RGBParamDescriptor::setDisplayRange(double rmin, double gmin, double bmin,
    double rmax, double gmax, double bmax)
  {
    double vmin[3] = {rmin, gmin, bmin};
    _paramProps.propSetDoubleN(kOfxParamPropDisplayMin, vmin, 3);
    double vmax[3] = {rmax, gmax, bmax};
    _paramProps.propSetDoubleN(kOfxParamPropDisplayMax, vmax, 3);
  }

  void RGBParamDescriptor::setDimensionLabels(const std::string& r, const std::string& g, const std::string& b)
  {
    OFX::Private::propSetStringOr(_paramProps, kOfxParamPropDimensionLabel, r, "x", 0);
    OFX::Private::propSetStringOr(_paramProps, kOfxParamPropDimensionLabel, g, "y", 1);
    OFX::Private::propSetStringOr(_paramProps, kOfxParamPropDimensionLabel, b, "z", 2);
  }

#ifdef OFX_EXTENSIONS_VEGAS
  /** @brief set the default UI color space of the RGB param, defaults to eColorSpaceHSV */
  void RGBParamDescriptor::setDefaultColorSpace(ColorSpaceEnum v)
  {
    switch(v) 
    {
    case eColorSpaceRGB :
      _paramProps.propSetString(kOfxParamColorDefaultColorspace, kOfxParamColorColorspaceRGB, false);
      break;
    case eColorSpaceHSV :
      _paramProps.propSetString(kOfxParamColorDefaultColorspace, kOfxParamColorColorspaceHSV, false);
      break;
    case eColorSpaceHSL :
      _paramProps.propSetString(kOfxParamColorDefaultColorspace, kOfxParamColorColorspaceHSL, false);
      break;
    case eColorSpaceLab :
      _paramProps.propSetString(kOfxParamColorDefaultColorspace, kOfxParamColorColorspaceLab, false);
      break;
    }
  }
#endif

  ////////////////////////////////////////////////////////////////////////////////
  // RGBA param descriptor

  /** @brief hidden constructor */
  RGBAParamDescriptor::RGBAParamDescriptor(const std::string &name, OfxPropertySetHandle props)
    : ValueParamDescriptor(name, eRGBAParam, props)
  {
  }

  /** @brief declare the encoding of the colour values (kOfxParamPropColourManagement, not in OFX 1.5.1).
   "A plug-in MUST check the status returned when setting this property", hence the return value. */
  bool RGBAParamDescriptor::setColourManagement(ColourManagementEnum v)
  {
    return OFX::Private::propSetStringIfSupported(_paramProps, kOfxParamPropColourManagement, mapColourManagementEnumToStr(v));
  }

  /** @brief set the default interpolation of every dimension (kOfxParamInterpType, not in OFX 1.5.1) */
  bool RGBAParamDescriptor::setInterpType(InterpTypeEnum v)
  {
    return setInterpTypeProp(_paramProps, v);
  }

  /** @brief set the default value */
  void  RGBAParamDescriptor::setDefault(double r, double g, double b, double a)
  {
    double v[4] = {r, g, b, a};
    _paramProps.propSetDoubleN(kOfxParamPropDefault, v, 4);
  }


  /** @brief set the hard min/max range, default is 0., 1. */
  void 
    RGBAParamDescriptor::setRange(double rmin, double gmin, double bmin, double amin,
    double rmax, double gmax, double bmax, double amax)
  {
    double vmin[4] = {rmin, gmin, bmin, amin};
    _paramProps.propSetDoubleN(kOfxParamPropMin, vmin, 4);
    double vmax[4] = {rmax, gmax, bmax, amax};
    _paramProps.propSetDoubleN(kOfxParamPropMax, vmax, 4);
  }

  /** @brief set the display min and max, default is to be the same as the range param */
  void 
    RGBAParamDescriptor::setDisplayRange(double rmin, double gmin, double bmin, double amin,
    double rmax, double gmax, double bmax, double amax)
  {
    double vmin[4] = {rmin, gmin, bmin, amin};
    _paramProps.propSetDoubleN(kOfxParamPropDisplayMin, vmin, 4);
    double vmax[4] = {rmax, gmax, bmax, amax};
    _paramProps.propSetDoubleN(kOfxParamPropDisplayMax, vmax, 4);
  }

  void RGBAParamDescriptor::setDimensionLabels(const std::string& r, const std::string& g, const std::string& b, const std::string& a)
  {
    OFX::Private::propSetStringOr(_paramProps, kOfxParamPropDimensionLabel, r, "x", 0);
    OFX::Private::propSetStringOr(_paramProps, kOfxParamPropDimensionLabel, g, "y", 1);
    OFX::Private::propSetStringOr(_paramProps, kOfxParamPropDimensionLabel, b, "z", 2);
    OFX::Private::propSetStringOr(_paramProps, kOfxParamPropDimensionLabel, a, "w", 3);
  }

#ifdef OFX_EXTENSIONS_VEGAS
  /** @brief set the default UI color space of the RGB param, defaults to eColorSpaceHSV */
  void RGBAParamDescriptor::setDefaultColorSpace(ColorSpaceEnum v)
  {
    switch(v) 
    {
    case eColorSpaceRGB :
      _paramProps.propSetString(kOfxParamColorDefaultColorspace, kOfxParamColorColorspaceRGB, false);
      break;
    case eColorSpaceHSV :
      _paramProps.propSetString(kOfxParamColorDefaultColorspace, kOfxParamColorColorspaceHSV, false);
      break;
    case eColorSpaceHSL :
      _paramProps.propSetString(kOfxParamColorDefaultColorspace, kOfxParamColorColorspaceHSL, false);
      break;
    case eColorSpaceLab :
      _paramProps.propSetString(kOfxParamColorDefaultColorspace, kOfxParamColorColorspaceLab, false);
      break;
    }
  }
#endif

  ////////////////////////////////////////////////////////////////////////////////
  // bool param descriptor

  /** @brief hidden constructor */
  BooleanParamDescriptor::BooleanParamDescriptor(const std::string &name, OfxPropertySetHandle props)
    : ValueParamDescriptor(name, eBooleanParam, props)
  {
  }

  /** @brief set the default value */
  void BooleanParamDescriptor::setDefault(bool v)
  {
    _paramProps.propSetInt(kOfxParamPropDefault, int(v));
  }

#ifdef OFX_EXTENSIONS_NATRON
  /*If called, the parameter will be defined as an action in the host viewport toolbar. The parameter should be added to a group on which the property kNatronOfxParamPropInViewerContextIsInToolbar was set to 1 */
  void BooleanParamDescriptor::setAsInViewportToolbuttonAction()
  {
    _paramProps.propSetInt(kNatronOfxParamPropInViewerContextIsInToolbar, 1, 0, false);
  }

  void BooleanParamDescriptor::setAsToggableButton()
  {
    _paramProps.propSetInt(kNatronOfxBooleanParamPropIsToggableButton, 1, 0, false);
  }

  /*If called, the host can add an entry in the shortcut editor for this parameter when the user is using the viewport.
   The default value for the shortcut may be specified on the ImageEffectDescriptor by calling the function setDefaultParamInViewportShortcut()*/
  void BooleanParamDescriptor::setInViewportCanHaveShortcut()
  {
    _paramProps.propSetInt(kNatronOfxParamPropInViewerContextCanHaveShortcut, 1, 0, false);
  }

#endif
  ////////////////////////////////////////////////////////////////////////////////
  // choice param descriptor

  /** @brief hidden constructor */
  ChoiceParamDescriptor::ChoiceParamDescriptor(const std::string &name, OfxPropertySetHandle props)
    : ValueParamDescriptor(name, eChoiceParam, props)
  {
  }

  /** @brief hidden constructor of defineChoiceParamByID() */
  ChoiceParamDescriptor::ChoiceParamDescriptor(const std::string &name, ParamTypeEnum type, OfxPropertySetHandle props)
    : ValueParamDescriptor(name, type, props)
    , _byID(true)
  {
    assert(type == eChoiceParam || type == eStrChoiceParam);
  }

  void ChoiceParamDescriptor::writeStrChoiceDefault()
  {
    if (!isStrChoice() || _defaultIndex < 0) {
      return;
    }
    if (_defaultIndex < static_cast<int>(_ids.size())) {
      _paramProps.propSetString(kOfxParamPropDefault, _ids[_defaultIndex]);
    } else {
      // no such option (yet): "the host should use the first defined option"
      _paramProps.propReset(kOfxParamPropDefault);
    }
  }

  /** @brief set the default value */
  void ChoiceParamDescriptor::setDefault(int v)
  {
    if (_byID && v < 0) {
      throw std::invalid_argument("Choice param '" + _paramName + "': setDefault(" + std::to_string(v) + ")");
    }
    _defaultIndex = v;
    if (isStrChoice()) {
      writeStrChoiceDefault();
    } else {
      _paramProps.propSetInt(kOfxParamPropDefault, v);
    }
  }

  void ChoiceParamDescriptor::setDefaultID(const std::string &id)
  {
    const auto it = std::find(_ids.begin(), _ids.end(), id);
    if (it == _ids.end()) {
      throw std::invalid_argument("Choice param '" + _paramName + "': setDefaultID(\"" + id + "\") of no option");
    }
    setDefault(static_cast<int>(it - _ids.begin()));
  }

  /** @brief how many options do we have */
  int ChoiceParamDescriptor::getNOptions(void)
  {
    int nCurrentValues = _paramProps.propGetDimension(kOfxParamPropChoiceOption);
    return nCurrentValues;
  }

  /** @brief set the default value */

  /// set the UI order of option nth (kOfxParamPropChoiceOrder, OFX 1.5), if requested.
  /// The host may not support this property: don't throw.
  static void setChoiceOrder(PropertySet &props, int nth, int order)
  {
    if (order != INT_MIN) {
      props.propSetInt(kOfxParamPropChoiceOrder, order, nth, false);
    }
  }

  /// clear kOfxParamPropChoiceOrder, if the host knows it and it was set
  static void resetChoiceOrder(PropertySet &props)
  {
    if (props.propGetDimension(kOfxParamPropChoiceOrder, false) > 0) {
      props.propReset(kOfxParamPropChoiceOrder);
    }
  }

  /// clear kOfxParamPropChoiceEnum, if the host knows it and it was set
  static void resetChoiceEnum(PropertySet &props)
  {
    if (props.propGetDimension(kOfxParamPropChoiceEnum, false) > 0) {
      props.propReset(kOfxParamPropChoiceEnum);
    }
  }

  /// the ID of a choice option: its enum (kOfxParamPropChoiceEnum), else its label
  static const std::string &optionID(const std::string &optionLabel, const std::string &optionEnum)
  {
    return optionEnum.empty() ? optionLabel : optionEnum;
  }

  void ChoiceParamDescriptor::appendOption(const std::string &optionLabel, const std::string& optionHint, const std::string& optionEnum)
  {
    appendOption(optionLabel, optionHint, optionEnum, INT_MIN);
  }

  void ChoiceParamDescriptor::appendOption(const std::string &optionLabel, const std::string& optionHint, const std::string& optionEnum, int order)
  {
    const std::string id = optionID(optionLabel, optionEnum);
    if (_byID && std::find(_ids.begin(), _ids.end(), id) != _ids.end()) {
      throw std::invalid_argument("Choice param '" + _paramName + "': option ID \"" + id + "\" appended twice");
    }
    int nCurrentValues = _paramProps.propGetDimension(kOfxParamPropChoiceOption);
    if(!optionHint.empty()) {
#ifdef OFX_EXTENSIONS_TUTTLE
      // Choice label is an ofx extension. If the host doesn't support it,
      // we put this information into the parameter hint.
      // from https://github.com/tuttleofx/TuttleOFX/commit/ae6e14e99f62b5efa89e4de4a3bc33129ac6afd0
      if (_paramProps.propExists(kOfxParamPropChoiceLabelOption)) {
         _paramProps.propSetString(kOfxParamPropChoiceLabelOption, optionHint, nCurrentValues);
      } else
#endif
      {
        // If the kOfxParamPropChoiceLabelOption doesn't exist, we put that information into the Hint.
        // It's better than nothing...
        std::string hint = _paramProps.propGetString(kOfxParamPropHint, false);
        if(!hint.empty()) {
          hint += "\n";
          if( nCurrentValues == 0 ) {
            hint += "\n";
          }
        }
        hint += optionLabel + ": " + optionHint;
        _paramProps.propSetString(kOfxParamPropHint, hint, false);
      }
    }
    if (isStrChoice()) {
      // "The Option and Enum arrays must be of the same length" (OFX 1.5, String-Valued Choice Parameters)
      _paramProps.propSetString(kOfxParamPropChoiceEnum, id, nCurrentValues);
    }
#ifdef OFX_EXTENSIONS_NATRON
    else if (_paramProps.propExists(kOfxParamPropChoiceEnum)) {
      _paramProps.propSetString(kOfxParamPropChoiceEnum, id, nCurrentValues);
    }
#endif
    _paramProps.propSetString(kOfxParamPropChoiceOption, optionLabel, nCurrentValues);
    setChoiceOrder(_paramProps, nCurrentValues, order);
    _ids.resize(nCurrentValues); // (options set through getPropertySet() have no ID here)
    _ids.push_back(id);
    writeStrChoiceDefault();
  }

  /** @brief set the default value */
  void ChoiceParamDescriptor::resetOptions(void)
  {
    _paramProps.propReset(kOfxParamPropChoiceOption);
    resetChoiceOrder(_paramProps);
#ifdef OFX_EXTENSIONS_TUTTLE
    if (_paramProps.propGetDimension(kOfxParamPropChoiceLabelOption, false) > 0) {
      _paramProps.propReset(kOfxParamPropChoiceLabelOption);
    }
#endif
#ifdef OFX_EXTENSIONS_NATRON
    // also clear the option enums, as resetOptions(newEntries, ...) does, or appendOption() would
    // leave stale enums after the new options
    resetChoiceEnum(_paramProps);
#else
    if (isStrChoice()) {
      resetChoiceEnum(_paramProps);
    }
#endif
    _ids.clear();
    writeStrChoiceDefault(); // (unset until its option is appended again)
  }

  /** @brief set to the default value */
  void ChoiceParamDescriptor::resetOptions(const std::vector<std::string>& newEntries,
                                           const std::vector<std::string>& newEntriesHint,
                                           const std::vector<std::string>& newEntriesEnum)
  {
    // the new entries have no UI order
    resetChoiceOrder(_paramProps);
    assert(newEntries.size() == newEntriesHint.size() || newEntriesHint.empty());
    assert(newEntries.size() == newEntriesEnum.size() || newEntriesEnum.empty());
    _ids.clear();

    if ((newEntries.size() != newEntriesHint.size() && !newEntriesHint.empty()) ||
        (newEntries.size() != newEntriesEnum.size() && !newEntriesEnum.empty())) {
      // Invalid parameters or empty newEntries, reset the property
#ifdef OFX_EXTENSIONS_TUTTLE
      if (_paramProps.propGetDimension(kOfxParamPropChoiceLabelOption, false) > 0) {
        _paramProps.propReset(kOfxParamPropChoiceLabelOption);
      }
#endif
#ifdef OFX_EXTENSIONS_NATRON
      resetChoiceEnum(_paramProps);
#else
      if (isStrChoice()) {
        resetChoiceEnum(_paramProps);
      }
#endif
      _paramProps.propReset(kOfxParamPropChoiceOption);
      writeStrChoiceDefault();
    } else {
      // the IDs, as appendOption() makes them
      std::vector<std::string> ids(newEntries.size());
      for (std::size_t i = 0; i < newEntries.size(); ++i) {
        ids[i] = newEntriesEnum.empty() ? newEntries[i] : optionID(newEntries[i], newEntriesEnum[i]);
        if (_byID && std::find(ids.begin(), ids.begin() + i, ids[i]) != ids.begin() + i) {
          throw std::invalid_argument("Choice param '" + _paramName + "': option ID \"" + ids[i] + "\" given twice");
        }
      }
      // Set the new entries
#ifdef OFX_EXTENSIONS_TUTTLE
      if (_paramProps.propExists(kOfxParamPropChoiceLabelOption)) {
        if (!newEntriesHint.empty()) {
          _paramProps.propSetStringN(kOfxParamPropChoiceLabelOption, newEntriesHint, false);
        } else {
          _paramProps.propReset(kOfxParamPropChoiceLabelOption);
        }
      }
#endif
      if (isStrChoice()) {
        _paramProps.propSetStringN(kOfxParamPropChoiceEnum, ids);
      }
#ifdef OFX_EXTENSIONS_NATRON
      else if (_paramProps.propExists(kOfxParamPropChoiceEnum)) {
        if (_byID) {
          // the IDs, as appendOption() writes them
          _paramProps.propSetStringN(kOfxParamPropChoiceEnum, ids, false);
        } else if (!newEntriesEnum.empty()) {
          _paramProps.propSetStringN(kOfxParamPropChoiceEnum, newEntriesEnum, false);
        } else {
          _paramProps.propReset(kOfxParamPropChoiceEnum);
        }
      }
#endif
      _paramProps.propSetStringN(kOfxParamPropChoiceOption, newEntries);
      _ids = ids;
      writeStrChoiceDefault();
    }
  }


#ifdef OFX_EXTENSIONS_NATRON
  /** @brief whether the menu should be cascading, and each option contains a slash-separated path to the item, defaults to false. */
  void ChoiceParamDescriptor::setCascading(const bool v)
  {
    _paramProps.propSetInt(kNatronOfxParamPropChoiceCascading, v, false);
  }

  /** @brief whether the plugin keeps a selected option that its new options lack (kNatronOfxParamPropChoiceKeepsMissingOption), defaults to false. */
  void ChoiceParamDescriptor::setKeepsMissingOption(const bool v)
  {
    _paramProps.propSetInt(kNatronOfxParamPropChoiceKeepsMissingOption, v, false);
  }

#endif

  ////////////////////////////////////////////////////////////////////////////////
  // string choice param descriptor

  /** @brief hidden constructor */
  StrChoiceParamDescriptor::StrChoiceParamDescriptor(const std::string& p_Name, OfxPropertySetHandle p_Props)
      : ValueParamDescriptor(p_Name, eStrChoiceParam, p_Props)
  {
  }

  /** @brief set the default value */
  void StrChoiceParamDescriptor::setDefault(const std::string& p_DefaultValue)
  {
      _paramProps.propSetString(kOfxParamPropDefault, p_DefaultValue);
  }

  /** @brief append an option */
  void StrChoiceParamDescriptor::appendOption(const std::string& p_Enum, const std::string& p_Option, int order)
  {
      const int numOptions = _paramProps.propGetDimension(kOfxParamPropChoiceOption);
      assert(numOptions == _paramProps.propGetDimension(kOfxParamPropChoiceEnum));

      _paramProps.propSetString(kOfxParamPropChoiceEnum, p_Enum, numOptions);
      _paramProps.propSetString(kOfxParamPropChoiceOption, p_Option, numOptions);
      setChoiceOrder(_paramProps, numOptions, order);
  }

  /** @brief how many options do we have */
  int StrChoiceParamDescriptor::getNOptions()
  {
      const int numOptions = _paramProps.propGetDimension(kOfxParamPropChoiceOption);
      assert(numOptions == _paramProps.propGetDimension(kOfxParamPropChoiceEnum));

      return numOptions;
  }

  /** @brief clear all the options so as to add some new ones in */
  void StrChoiceParamDescriptor::resetOptions(void)
  {
      _paramProps.propReset(kOfxParamPropChoiceEnum);
      _paramProps.propReset(kOfxParamPropChoiceOption);
      resetChoiceOrder(_paramProps);
  }

  ////////////////////////////////////////////////////////////////////////////////
  // string param descriptor

  /** @brief hidden ctor */
  StringParamDescriptor::StringParamDescriptor(const std::string &name, OfxPropertySetHandle props)
    : ValueParamDescriptor(name, eStringParam, props)
  {
  }

  /** @brief set the default value, default is 0 */
  void StringParamDescriptor::setDefault(const std::string &v)
  {
    _paramProps.propSetString(kOfxParamPropDefault, v);
  }

  /** @brief sets the kind of the string param, defaults to eStringSingleLine */
  void StringParamDescriptor::setStringType(StringTypeEnum v)
  {
    switch (v) 
    {
    case eStringTypeSingleLine :
      OFX::Private::propSetStringOr(_paramProps, kOfxParamPropStringMode, kOfxParamStringIsSingleLine, kOfxParamStringIsSingleLine);
      break;
    case eStringTypeMultiLine :
      OFX::Private::propSetStringOr(_paramProps, kOfxParamPropStringMode, kOfxParamStringIsMultiLine, kOfxParamStringIsSingleLine);
      break;
    case eStringTypeFilePath :
      OFX::Private::propSetStringOr(_paramProps, kOfxParamPropStringMode, kOfxParamStringIsFilePath, kOfxParamStringIsSingleLine);
      break;
    case eStringTypeDirectoryPath :
      OFX::Private::propSetStringOr(_paramProps, kOfxParamPropStringMode, kOfxParamStringIsDirectoryPath, kOfxParamStringIsSingleLine);
      break;
    case eStringTypeLabel :
      OFX::Private::propSetStringOr(_paramProps, kOfxParamPropStringMode, kOfxParamStringIsLabel, kOfxParamStringIsSingleLine);
      break;
    case eStringTypeRichTextFormat :
      OFX::Private::propSetStringOr(_paramProps, kOfxParamPropStringMode, kOfxParamStringIsRichTextFormat, kOfxParamStringIsSingleLine);
      break;
    }
  }

  /** @brief if the string param is a file path, say that we are picking an existing file, defaults to true */
  void StringParamDescriptor::setFilePathExists(bool v)
  {
    OFX::Private::propSetIntOr(_paramProps, kOfxParamPropStringFilePathExists, int(v), 1);
  }

  ////////////////////////////////////////////////////////////////////////////////
  // custom param descriptor

  /** @brief hidden ctor */
  CustomParamDescriptor::CustomParamDescriptor(const std::string &name, OfxPropertySetHandle props)
    : ValueParamDescriptor(name, eCustomParam, props)
  {
  }

  /** @brief set the default value, default is 0 */
  void CustomParamDescriptor::setDefault(const std::string &v)
  {
    _paramProps.propSetString(kOfxParamPropDefault, v);
  }

  void CustomParamDescriptor::setCustomInterpolation(bool v)
  {
    OFX::Private::propSetPointerOr(_paramProps, kOfxParamPropCustomInterpCallbackV1, v ? (void*)OFX::Private::customParamInterpolationV1Entry : NULL, NULL);
  }

  ////////////////////////////////////////////////////////////////////////////////
  // Bytes param descriptor (OFX 1.5)

  /** @brief hidden ctor */
  BytesParamDescriptor::BytesParamDescriptor(const std::string &name, OfxPropertySetHandle props)
    : ValueParamDescriptor(name, eBytesParam, props)
  {
    _defaultBytes.data = NULL;
    _defaultBytes.length = 0;
  }

  /** @brief set the default value.
   kOfxParamPropDefault is a "pointer to OfxBytes struct of one dimension, or nullptr". The data
   is copied into this descriptor, which lives until the plug-in is unloaded, so the pointer
   stays valid for the host. */
  void BytesParamDescriptor::setDefault(const void *data, size_t length)
  {
    if (!data || length == 0) {
      _defaultData.clear();
      _defaultBytes.data = NULL;
      _defaultBytes.length = 0;
      _paramProps.propSetPointer(kOfxParamPropDefault, NULL);
      return;
    }
    const unsigned char *p = (const unsigned char *)data;
    _defaultData.assign(p, p + length);
    _defaultBytes.data = &_defaultData[0];
    _defaultBytes.length = _defaultData.size();
    _paramProps.propSetPointer(kOfxParamPropDefault, (void *)&_defaultBytes);
  }

  void BytesParamDescriptor::setDefault(const std::vector<unsigned char> &v)
  {
    setDefault(v.empty() ? NULL : &v[0], v.size());
  }

  ////////////////////////////////////////////////////////////////////////////////
  // group param descriptor

  /** @brief hidden constructor */
  GroupParamDescriptor::GroupParamDescriptor(const std::string &name, OfxPropertySetHandle props)
    : ParamDescriptor(name, eGroupParam, props)
  {
  }

  /** @brief whether the initial state of a group is open or closed in a hierarchical layout, defaults to true */
  void GroupParamDescriptor::setOpen(const bool v)
  {
    _paramProps.propSetInt(kOfxParamPropGroupOpen, v, false); // introduced in OFX 1.2
  }

#ifdef OFX_EXTENSIONS_NUKE
  void GroupParamDescriptor::setAsTab()
  {
    _paramProps.propSetInt(kFnOfxParamPropGroupIsTab, 1, false); // Nuke extension
  }
#endif

#ifdef OFX_EXTENSIONS_NATRON
  void GroupParamDescriptor::setAsDialog()
  {
    _paramProps.propSetInt(kNatronOfxGroupParamPropIsDialog, 1, false);
  }

  void
    GroupParamDescriptor::setAsInViewportToolbutton(bool canHaveShortcut)
  {
    _paramProps.propSetInt(kNatronOfxParamPropInViewerContextIsInToolbar, 1, false);
    _paramProps.propSetInt(kNatronOfxParamPropInViewerContextCanHaveShortcut, (int)canHaveShortcut, false);
  }
#endif
  ////////////////////////////////////////////////////////////////////////////////
  // page param descriptor

  /** @brief hidden constructor */
  PageParamDescriptor::PageParamDescriptor(const std::string &name, OfxPropertySetHandle props)
    : ParamDescriptor(name, ePageParam, props)
  {
  }

#ifdef OFX_EXTENSIONS_NATRON

  void PageParamDescriptor::setAsInViewportToolbar()
  {
    _paramProps.propSetInt(kNatronOfxParamPropInViewerContextIsInToolbar, 1, 0, false);
  }
#endif

  /** @brief adds a child parameter. Note the two existing pseudo params, gColumnSkip  and gRowSkip */
  void PageParamDescriptor::addChild(const ParamDescriptor &p)
  {
    int nKids = _paramProps.propGetDimension(kOfxParamPropPageChild, false);
    OFX::Private::propSetStringOr(_paramProps, kOfxParamPropPageChild, p.getName(), "", nKids); // (default: "")
  }

  ////////////////////////////////////////////////////////////////////////////////
  // pushbutton param descriptor

  /** @brief hidden constructor */
  PushButtonParamDescriptor::PushButtonParamDescriptor(const std::string &name, OfxPropertySetHandle props)
    : ParamDescriptor(name, ePushButtonParam, props)
  {
  }

#ifdef OFX_EXTENSIONS_NATRON
  /*If called, the host can add an entry in the shortcut editor for this parameter when the user is using the viewport.
   The default value for the shortcut may be specified on the ImageEffectDescriptor by calling the function setDefaultParamInViewportShortcut()*/
  void PushButtonParamDescriptor::setInViewportCanHaveShortcut()
  {
    _paramProps.propSetInt(kNatronOfxParamPropInViewerContextCanHaveShortcut, 1, 0, false);
  }
#endif

  ////////////////////////////////////////////////////////////////////////////////
  // parametric param descriptor

  /** @brief hidden constructor */
  ParametricParamDescriptor::ParametricParamDescriptor(const std::string &name, OfxPropertySetHandle props)
    : ParamDescriptor(name, eParametricParam, props)
    , _ofxParamHandle(NULL)
    , _paramSet(NULL)
  {
  }

  void ParametricParamDescriptor::setParamSet(ParamSetDescriptor& paramSet)
  {
    _paramSet = &paramSet;
    OfxStatus stat = OFX::Private::gParamSuite->paramGetHandle(_paramSet->getParamSetHandle(), getName().c_str(), &_ofxParamHandle, 0);
    throwSuiteStatusException(stat);
  }

  void ParametricParamDescriptor::setRange(const double min, const double max)
  {
    double r[2] = {min, max};
    _paramProps.propSetDoubleN(kOfxParamPropParametricRange, r, 2);
  }

#ifdef OFX_EXTENSIONS_NATRON
  bool ParametricParamDescriptor::supportsPeriodic()
  {
    return _paramProps.propExists(kNatronOfxParamPropParametricIsPeriodic);
  }

  void ParametricParamDescriptor::setPeriodic(bool periodic)
  {
    _paramProps.propSetInt(kNatronOfxParamPropParametricIsPeriodic, (int)periodic, 0, false);
  }
#endif

  void ParametricParamDescriptor::setDimension(const int dimension)
  {
    _paramProps.propSetInt(kOfxParamPropParametricDimension, dimension);
  }

  void ParametricParamDescriptor::setDimensionLabel(const std::string& label, const int id)
  {
    _paramProps.propSetString(kOfxParamPropDimensionLabel, label, id);
  }

  void ParametricParamDescriptor::setDimensionRange(double min, double max, const int id)
  {
    _paramProps.propSetDouble(kOfxParamPropMin, min, id, false); // OFX 1.4 spec does not say this parameter exists
    _paramProps.propSetDouble(kOfxParamPropMax, max, id, false);
  }

  void ParametricParamDescriptor::setDimensionDisplayRange(double min, double max, const int id)
  {
    _paramProps.propSetDouble(kOfxParamPropDisplayMin, min, id, false); // OFX 1.4 spec does not say this parameter exists
    _paramProps.propSetDouble(kOfxParamPropDisplayMax, max, id, false);
  }

  void ParametricParamDescriptor::setUIColour(const int id, const OfxRGBColourD& color)
  {
    _paramProps.propSetDouble(kOfxParamPropParametricUIColour, color.r, id*3 + 0);
    _paramProps.propSetDouble(kOfxParamPropParametricUIColour, color.g, id*3 + 1);
    _paramProps.propSetDouble(kOfxParamPropParametricUIColour, color.b, id*3 + 2);
  }

  void ParametricParamDescriptor::addControlPoint(const int id, const OfxTime time, const double x, const double y, const bool addKey)
  {
#  ifndef NDEBUG
    if ( OFX::IsNaN(time) ) {
      throwSuiteStatusException(kOfxStatErrValue);
    }
#  endif
    if (!OFX::Private::gParametricParameterSuite) {
      throwHostMissingSuiteException(kOfxParametricParameterSuite);
    }
    OfxStatus stat = OFX::Private::gParametricParameterSuite->parametricParamAddControlPoint(_ofxParamHandle, id, time, x, y, addKey);
    throwSuiteStatusException(stat);
  }

  void ParametricParamDescriptor::setIdentity(const int id)
  {
    addControlPoint(id, 0, 0, 0, false);
    addControlPoint(id, 0, 1, 1, false);
  }
    
  void ParametricParamDescriptor::setIdentity()
  {
    const int nbCurves = _paramProps.propGetInt(kOfxParamPropParametricDimension);
    for(int i = 0; i < nbCurves; ++i) {
      setIdentity(i);
    }
  }
    
  void ParametricParamDescriptor::setInteractDescriptor(ParamInteractDescriptor* desc)
  {
    _interact.reset(desc);
    _paramProps.propSetPointer(kOfxParamPropParametricInteractBackground, (void*)desc->getMainEntry());
    desc->setParamName(getName());
  }

  ////////////////////////////////////////////////////////////////////////////////
  // Descriptor for a set of parameters
  /** @brief hidden ctor */
  ParamSetDescriptor::ParamSetDescriptor(void)
    : _paramSetHandle(NULL)
  {
  }

  ParamDescriptor* ParamSetDescriptor::getParamDescriptor(const std::string& name) const
  {
    std::map<std::string, ParamDescriptor*>::const_iterator it = _definedParams.find(name);
    if(it!=_definedParams.end())
      return it->second;
    return 0;
  }

  /** @brief set the param set handle */
  void
    ParamSetDescriptor::setParamSetHandle(OfxParamSetHandle h)
  {
    // set me handle
    _paramSetHandle = h;

    if(h) {
      // fetch me props
      OfxPropertySetHandle props;
      OfxStatus stat = OFX::Private::gParamSuite->paramSetGetPropertySet(h, &props);
      _paramSetProps.propSetHandle(props);
      throwSuiteStatusException(stat);
    }
    else {
      _paramSetProps.propSetHandle(NULL);
    }
  }

  /** @brief dtor */
  ParamSetDescriptor::~ParamSetDescriptor()
  {
    // delete any descriptor we may have constructed
    std::map<std::string, ParamDescriptor *>::iterator iter;
    for(iter = _definedParams.begin(); iter != _definedParams.end(); ++iter) {
      if(iter->second) {
        delete iter->second;
        iter->second = NULL;
      }
    }
  }

  /** @brief estabilishes the order of page params. Do it by calling it in turn for each page */
  void 
    ParamSetDescriptor::setPageParamOrder(PageParamDescriptor &p)
  {
    int nPages = _paramSetProps.propGetDimension(kOfxPluginPropParamPageOrder, false);
    OFX::Private::propSetStringOr(_paramSetProps, kOfxPluginPropParamPageOrder, p.getName(), "", nPages); // (default: "")
  }


  /** @brief calls the raw OFX routine to define a param */
  void ParamSetDescriptor::defineRawParam(const std::string &name, ParamTypeEnum paramType, OfxPropertySetHandle &props)
  {
    OfxStatus stat = OFX::Private::gParamSuite->paramDefine(_paramSetHandle, mapParamTypeEnumToString(paramType), name.c_str(), &props);
    throwSuiteStatusException(stat);
  }

  /** @brief if a param has been defined in this set, go find it */
  ParamDescriptor *
    ParamSetDescriptor::findPreviouslyDefinedParam(const std::string &name) const
  {
    // search
    std::map<std::string, ParamDescriptor *>::const_iterator search;
    search = _definedParams.find(name);
    if(search == _definedParams.end())
      return NULL;
    return search->second;
  }

  /** @brief Define an integer param, only callable from describe in context */
  IntParamDescriptor * 
    ParamSetDescriptor::defineIntParam(const std::string &name)
  { 
    IntParamDescriptor *param = NULL;
    defineParamDescriptor(name, eIntParam, param);
    return param;
  }

  /** @brief Define a 2D integer param */
  Int2DParamDescriptor *ParamSetDescriptor::defineInt2DParam(const std::string &name)
  {
    Int2DParamDescriptor *param = NULL;
    defineParamDescriptor(name, eInt2DParam, param);
    return param;
  }

  /** @brief Define a 3D integer param */
  Int3DParamDescriptor *ParamSetDescriptor::defineInt3DParam(const std::string &name)
  {
    Int3DParamDescriptor *param = NULL;
    defineParamDescriptor(name, eInt3DParam, param);
    return param;
  }

  /** @brief Define an double param, only callable from describe in context */
  DoubleParamDescriptor * 
    ParamSetDescriptor::defineDoubleParam(const std::string &name)
  { 
    DoubleParamDescriptor *param = NULL;
    defineParamDescriptor(name, eDoubleParam, param);
    return param;
  }

  /** @brief Define a 2D double param */
  Double2DParamDescriptor *ParamSetDescriptor::defineDouble2DParam(const std::string &name)
  {
    Double2DParamDescriptor *param = NULL;
    defineParamDescriptor(name, eDouble2DParam, param);
    return param;
  }

  /** @brief Define a 3D double param */
  Double3DParamDescriptor *ParamSetDescriptor::defineDouble3DParam(const std::string &name)
  {
    Double3DParamDescriptor *param = NULL;
    defineParamDescriptor(name, eDouble3DParam, param);
    return param;
  }

  /** @brief Define a string param */
  StringParamDescriptor *ParamSetDescriptor::defineStringParam(const std::string &name)
  {
    StringParamDescriptor *param = NULL;
    defineParamDescriptor(name, eStringParam, param);
    return param;
  }

  /** @brief Define a RGBA param */
  RGBAParamDescriptor *ParamSetDescriptor::defineRGBAParam(const std::string &name)
  {
    RGBAParamDescriptor *param = NULL;
    defineParamDescriptor(name, eRGBAParam, param);
    return param;
  }

  /** @brief Define an RGB  param */
  RGBParamDescriptor *ParamSetDescriptor::defineRGBParam(const std::string &name)
  {
    RGBParamDescriptor *param = NULL;
    defineParamDescriptor(name, eRGBParam, param);
    return param;
  }

  /** @brief Define a Boolean  param */
  BooleanParamDescriptor *ParamSetDescriptor::defineBooleanParam(const std::string &name)
  {
    BooleanParamDescriptor *param = NULL;
    defineParamDescriptor(name, eBooleanParam, param);
    return param;
  }

  /** @brief Define a Choice param */
  ChoiceParamDescriptor *ParamSetDescriptor::defineChoiceParam(const std::string &name)
  {
    ChoiceParamDescriptor *param = NULL;
    defineParamDescriptor(name, eChoiceParam, param);
    return param;
  }

  /** @brief Define a choice param identified by its options' IDs */
  ChoiceParamDescriptor *ParamSetDescriptor::defineChoiceParamByID(const std::string &name, ChoiceAnimationEnum animation)
  {
    const ImageEffectHostDescription *host = getImageEffectHostDescription();
    const bool strChoice = host && host->supportsStrChoice && host->restoresChoiceAsStrChoice &&
                           (animation != eChoiceAnimationYes || host->supportsStrChoiceAnimation);
    const ParamTypeEnum type = strChoice ? eStrChoiceParam : eChoiceParam;

    // as defineParamDescriptor(), with the type decided here
    if (ParamDescriptor *existing = findPreviouslyDefinedParam(name)) {
      ChoiceParamDescriptor *param = dynamic_cast<ChoiceParamDescriptor *>(existing);
      if (!param || existing->getType() != type) {
        throw OFX::Exception::TypeRequest(("Trying to redefine existing param '" + name + "' with a different type").c_str());
      }
#   ifdef DEBUG
      throw std::logic_error("Trying to redefine existing param '" + name + "'");
#   else
      return param;
#   endif
    }
    OfxPropertySetHandle props;
    defineRawParam(name, type, props);
    auto *param = new ChoiceParamDescriptor(name, type, props);
    _definedParams[name] = param;

    if (strChoice) {
      // always written: "Default - 1" (OFX 1.5.1 ofxParam.h, not in upstream main), but choice params
      // "do not animate by default" (Parameters, Animation, OFX 1.5.1 and upstream main)
      param->setAnimates(animation == eChoiceAnimationYes);
    } else if (animation != eChoiceAnimationHostDefault) {
      param->setAnimates(animation == eChoiceAnimationYes);
    }
    return param;
  }

  /** @brief Define a String Choice param */
  StrChoiceParamDescriptor* ParamSetDescriptor::defineStrChoiceParam(const std::string& p_Name)
  {
      StrChoiceParamDescriptor* param = NULL;
      defineParamDescriptor(p_Name, eStrChoiceParam, param);
      return param;
  }

  /** @brief Define a group param */
  GroupParamDescriptor *ParamSetDescriptor::defineGroupParam(const std::string &name)
  {
    GroupParamDescriptor *param = NULL;
    defineParamDescriptor(name, eGroupParam, param);
    return param;
  }

  /** @brief Define a Page param */
  PageParamDescriptor *ParamSetDescriptor::definePageParam(const std::string &name)
  {
    PageParamDescriptor *param = NULL;
    defineParamDescriptor(name, ePageParam, param);
    return param;
  }

  /** @brief Define a push button  param */
  PushButtonParamDescriptor *ParamSetDescriptor::definePushButtonParam(const std::string &name)
  {
    PushButtonParamDescriptor *param = NULL;
    defineParamDescriptor(name, ePushButtonParam, param);
    return param;
  }

  /** @brief Define a parametric param */
  ParametricParamDescriptor* ParamSetDescriptor::defineParametricParam(const std::string &name)
  {
    ParametricParamDescriptor* param = NULL;
    if (defineParamDescriptor(name, eParametricParam, param)) {
      // Parametric parameters need the ParamSet !
      param->setParamSet(*this);
    }
    return param;
  }

  /** @brief Define a custom param */
  CustomParamDescriptor *ParamSetDescriptor::defineCustomParam(const std::string &name)
  {
    CustomParamDescriptor *param = NULL;
    defineParamDescriptor(name, eCustomParam, param);
    return param;
  }

  namespace Private {
    bool paramDefineOfUnknownTypeMayCrash(const ImageEffectHostDescription* host)
    {
      if (!host) {
        return false;
      }
      bool natron = host->hostName == "fr.inria.Natron";
#ifdef OFX_EXTENSIONS_NATRON
      natron = natron || host->isNatron;
#endif
      return natron && (host->versionMajor < 2 || (host->versionMajor == 2 && host->versionMinor < 6));
    }
  }

  template <class T> T *
  ParamSetDescriptor::defineParamDescriptorIfSupported(const std::string &name, ParamTypeEnum paramType)
  {
    if (Private::paramDefineOfUnknownTypeMayCrash(getImageEffectHostDescription())) {
      return NULL; // (it doesn't have the type either)
    }
    T *param = NULL;
    try {
      defineParamDescriptor(name, paramType, param);
    } catch (const OFX::Exception::Suite &e) {
      if (e.status() == kOfxStatErrUnsupported || e.status() == kOfxStatErrUnknown) {
        return NULL;
      }
      throw;
    }
    return param;
  }

  /** @brief Define a Bytes param (OFX 1.5); NULL if the host doesn't support them */
  BytesParamDescriptor *ParamSetDescriptor::defineBytesParam(const std::string &name)
  {
    // the OFX standard has no host property for Bytes params: a host that doesn't
    // support them returns kOfxStatErrUnsupported (or kOfxStatErrUnknown, before OFX 1.5)
    return defineParamDescriptorIfSupported<BytesParamDescriptor>(name, eBytesParam);
  }

#ifdef OFX_EXTENSIONS_NUKE
  /** @brief Define a view chooser param (Nuke extension); NULL if the host doesn't know the type */
  ViewChooserParamDescriptor *ParamSetDescriptor::defineViewChooserParam(const std::string &name)
  {
    // the Nuke extension has no host property for it: a host that doesn't know the type returns
    // kOfxStatErrUnknown ("if the type is unknown", ofxParam.h)
    return defineParamDescriptorIfSupported<ViewChooserParamDescriptor>(name, eViewChooserParam);
  }

  /** @brief Define a view pair param (Nuke extension); NULL if the host doesn't know the type */
  ViewPairParamDescriptor *ParamSetDescriptor::defineViewPairParam(const std::string &name)
  {
    return defineParamDescriptorIfSupported<ViewPairParamDescriptor>(name, eViewPairParam);
  }
#endif

  /** @brief Fetch an integer param */
  IntParamDescriptor * 
    ParamSetDescriptor::fetchIntParam(const std::string &name) const
  { 
    IntParamDescriptor *param = NULL;
    fetchParamDescriptor(name, eIntParam, param);
    return param;
  }

  /** @brief Fetch a 2D integer param */
  Int2DParamDescriptor *ParamSetDescriptor::fetchInt2DParam(const std::string &name) const
  {
    Int2DParamDescriptor *param = NULL;
    fetchParamDescriptor(name, eInt2DParam, param);
    return param;
  }

  /** @brief Fetch a 3D integer param */
  Int3DParamDescriptor *ParamSetDescriptor::fetchInt3DParam(const std::string &name) const
  {
    Int3DParamDescriptor *param = NULL;
    fetchParamDescriptor(name, eInt3DParam, param);
    return param;
  }

  /** @brief Fetch an double param */
  DoubleParamDescriptor *ParamSetDescriptor::fetchDoubleParam(const std::string &name) const
  { 
    DoubleParamDescriptor *param = NULL;
    fetchParamDescriptor(name, eDoubleParam, param);
    return param;
  }

  /** @brief Fetch a 2D double param */
  Double2DParamDescriptor *ParamSetDescriptor::fetchDouble2DParam(const std::string &name) const
  {
    Double2DParamDescriptor *param = NULL;
    fetchParamDescriptor(name, eDouble2DParam, param);
    return param;
  }

  /** @brief Fetch a 3D double param */
  Double3DParamDescriptor *ParamSetDescriptor::fetchDouble3DParam(const std::string &name) const
  {
    Double3DParamDescriptor *param = NULL;
    fetchParamDescriptor(name, eDouble3DParam, param);
    return param;
  }

  /** @brief Fetch a string param */
  StringParamDescriptor *ParamSetDescriptor::fetchStringParam(const std::string &name) const
  {
    StringParamDescriptor *param = NULL;
    fetchParamDescriptor(name, eStringParam, param);
    return param;
  }

  /** @brief Fetch a RGBA param */
  RGBAParamDescriptor *ParamSetDescriptor::fetchRGBAParam(const std::string &name) const
  {
    RGBAParamDescriptor *param = NULL;
    fetchParamDescriptor(name, eRGBAParam, param);
    return param;
  }

  /** @brief Fetch an RGB  param */
  RGBParamDescriptor *ParamSetDescriptor::fetchRGBParam(const std::string &name) const
  {
    RGBParamDescriptor *param = NULL;
    fetchParamDescriptor(name, eRGBParam, param);
    return param;
  }

  /** @brief Fetch a Boolean  param */
  BooleanParamDescriptor *ParamSetDescriptor::fetchBooleanParam(const std::string &name) const
  {
    BooleanParamDescriptor *param = NULL;
    fetchParamDescriptor(name, eBooleanParam, param);
    return param;
  }

  /** @brief Fetch a Choice param */
  ChoiceParamDescriptor *ParamSetDescriptor::fetchChoiceParam(const std::string &name) const
  {
    // a Choice or a StrChoice param (defineChoiceParamByID()): its class tells
    ParamDescriptor *param = findPreviouslyDefinedParam(name);
    if (!param) {
      throw std::logic_error("Trying to fetch inexistant param descriptor '" + name + "'");
    }
    auto *choice = dynamic_cast<ChoiceParamDescriptor *>(param);
    if (!choice) {
      throw OFX::Exception::TypeRequest(("Param descriptor '" + name + "' is not a Choice param").c_str());
    }
    return choice;
  }

  /** @brief Fetch a group param */
  GroupParamDescriptor *ParamSetDescriptor::fetchGroupParam(const std::string &name) const
  {
    GroupParamDescriptor *param = NULL;
    fetchParamDescriptor(name, eGroupParam, param);
    return param;
  }

  /** @brief Fetch a Page param */
  PageParamDescriptor *ParamSetDescriptor::fetchPageParam(const std::string &name) const
  {
    PageParamDescriptor *param = NULL;
    fetchParamDescriptor(name, ePageParam, param);
    return param;
  }

  /** @brief Fetch a push button  param */
  PushButtonParamDescriptor *ParamSetDescriptor::fetchPushButtonParam(const std::string &name) const
  {
    PushButtonParamDescriptor *param = NULL;
    fetchParamDescriptor(name, ePushButtonParam, param);
    return param;
  }

  /** @brief Fetch a custom param */
  CustomParamDescriptor *ParamSetDescriptor::fetchCustomParam(const std::string &name) const
  {
    CustomParamDescriptor *param = NULL;
    fetchParamDescriptor(name, eCustomParam, param);
    return param;
  }

  /** @brief Fetch a Bytes param */
  BytesParamDescriptor *ParamSetDescriptor::fetchBytesParam(const std::string &name) const
  {
    BytesParamDescriptor *param = NULL;
    fetchParamDescriptor(name, eBytesParam, param);
    return param;
  }

#ifdef OFX_EXTENSIONS_NUKE
  /** @brief Fetch a view chooser param (Nuke extension) */
  ViewChooserParamDescriptor *ParamSetDescriptor::fetchViewChooserParam(const std::string &name) const
  {
    ViewChooserParamDescriptor *param = NULL;
    fetchParamDescriptor(name, eViewChooserParam, param);
    return param;
  }

  /** @brief Fetch a view pair param (Nuke extension) */
  ViewPairParamDescriptor *ParamSetDescriptor::fetchViewPairParam(const std::string &name) const
  {
    ViewPairParamDescriptor *param = NULL;
    fetchParamDescriptor(name, eViewPairParam, param);
    return param;
  }
#endif

  /** @brief Fetch a parametric param */
  ParametricParamDescriptor *ParamSetDescriptor::fetchParametricParam(const std::string &name) const
  {
    ParametricParamDescriptor *param = NULL;
    fetchParamDescriptor(name, eParametricParam, param);
    return param;
  }

  ////////////////////////////////////////////////////////////////////////////////
  /** @brief Base class for all param instances */
  Param::Param(const ParamSet *paramSet, const std::string &name, ParamTypeEnum type, OfxParamHandle handle)
    : _paramSet(paramSet)
    , _paramName(name)
    , _paramType(type)
    , _paramHandle(handle)      
  {
    // fetch our property handle
    OfxPropertySetHandle propHandle;
    OfxStatus stat = OFX::Private::gParamSuite->paramGetPropertySet(handle, &propHandle);
    throwSuiteStatusException(stat);
    _paramProps.propSetHandle(propHandle);

    // and validate the properties
    OFX::Validation::validateParameterProperties(type, _paramProps, false);
  }

  /** @brief dtor */
  Param::~Param()
  {
  }

  /** @brief get name */
  const std::string &Param::getName(void) const
  {
    return _paramName;
  }

  /** @brief, set the label properties in a param */
  void Param::setLabel(const std::string &label)
  {
    _paramProps.propSetString(kOfxPropLabel, label);
  }

  /** @brief, set the label properties in a param */
  void Param::setLabels(const std::string &label, const std::string &shortLabel, const std::string &longLabel)
  {
    // the label first: setting it resets the short and long labels (ofxCore.h, kOfxPropLabel: "Note
    // that resetting this will also reset ::kOfxPropShortLabel and ::kOfxPropLongLabel"), so a later
    // setLabel() resets those set here too
    setLabel(label);
    _paramProps.propSetString(kOfxPropShortLabel, shortLabel, false);
    _paramProps.propSetString(kOfxPropLongLabel, longLabel, false);
  }

  /** @brief set the secretness of the param, defaults to false */
  void Param::setIsSecret(bool v)
  {
    OFX::Private::propSetIntOr(_paramProps, kOfxParamPropSecret, v, 0);
  }

  /** @brief set the param hint */
  void Param::setHint(const std::string &v)
  {
    _paramProps.propSetString(kOfxParamPropHint, v, false);
  }

  /** @brief whether the param is enabled */
  void Param::setEnabled(bool v)
  {
    OFX::Private::propSetIntOr(_paramProps, kOfxParamPropEnabled, v, 1);
  }

  /** @brief set the private data pointer */
  void Param::setDataPtr(void* ptr)
  {
    OFX::Private::propSetPointerOr(_paramProps, kOfxParamPropDataPtr, ptr, NULL);
  }

  /** @brief fetch the label */
  void Param::getLabel(std::string &label) const
  {
    label      = _paramProps.propGetString(kOfxPropLabel);
  }

  /** @brief fetch the labels */
  void Param::getLabels(std::string &label, std::string &shortLabel, std::string &longLabel) const
  {
    getLabel(label);
    shortLabel = _paramProps.propGetString(kOfxPropShortLabel, false);
    longLabel  = _paramProps.propGetString(kOfxPropLongLabel, false);
  }

  /** @brief get whether the param is secret */
  bool Param::getIsSecret(void) const
  {
    bool v = OFX::Private::propGetIntOr(_paramProps, kOfxParamPropSecret, 0) != 0;
    return v;
  }

  /** @brief whether the param is enabled */
  bool Param::getIsEnable(void) const
  {
    bool v = OFX::Private::propGetIntOr(_paramProps, kOfxParamPropEnabled, 1) != 0;
    return v;
  }

  /** @brief get the private data pointer */
  void* Param::getDataPtr(void) const
  {
    return   _paramProps.propGetPointer(kOfxParamPropDataPtr, false); // "Default - NULL"
  }

  /** @brief get the param hint */
  std::string Param::getHint(void) const
  {
    std::string v  = _paramProps.propGetString(kOfxParamPropHint, false);
    return v;
  }

  /** @brief get the script name */
  std::string Param::getScriptName(void) const
  {
    std::string v  = _paramProps.propGetString(kOfxParamPropScriptName, false);
    return v;
  }

  /** @brief get the group param that is the parent of this one */
  GroupParam *Param::getParent(void) const
  {
    std::string v  = OFX::Private::propGetStringOr(_paramProps, kOfxParamPropParent, "");
    if(v == "") return NULL;
    return _paramSet->fetchGroupParam(v);
  }

  /** @brief get the icon file name (SVG or PNG) */
  std::string Param::getIcon(bool pngFormat) const
  {
    std::string v  = _paramProps.propGetString(kOfxPropIcon, (int)pngFormat, false); // OFX 1.2
    return v;
  }
    
  bool Param::getHostHasNativeOverlayHandle() const
  {
    bool v = _paramProps.propGetInt(kOfxParamPropHasHostOverlayHandle, 0, false) != 0; // OFX 1.2
    return v;
  }

  bool Param::getUseHostNativeOverlayHandle() const
  {
    // "Default - 0" (OFX 1.5.1 ofxParam.h; see ofxsParam.h)
    return OFX::Private::propGetIntOr(_paramProps, kOfxParamPropUseHostOverlayHandle, 0) != 0;
  }

  OfxPointD Param::getInteractSize() const
  {
    // "If not this is set to (0,0)" (OFX 1.5.1 ofxParam.h; see ofxsParam.h)
    OfxPointD size = { OFX::Private::propGetDoubleOr(_paramProps, kOfxParamPropInteractSize, 0., 0),
                       OFX::Private::propGetDoubleOr(_paramProps, kOfxParamPropInteractSize, 0., 1) };
    return size;
  }

#ifdef OFX_EXTENSIONS_NATRON
  /*Set the label of the parameter that should be displayed on the host viewport*/
  void Param::setInViewportLabel(const std::string& label)
  {
    _paramProps.propSetString(kNatronOfxParamPropInViewerContextLabel, label, false);
  }

  /*Set whether the parameter should be secret or not in the host viewport. This is only relevant if the parameter has been added to the kNatronOfxImageEffectPropInViewerContextParamsOrder property on the image effect descriptor.*/
  void Param::setInViewportIsSecret(bool secret)
  {
    _paramProps.propSetInt(kNatronOfxParamPropInViewerContextSecret, (int)secret, false);
  }

#endif

  ////////////////////////////////////////////////////////////////////////////////
  /** @brief Wraps up a value holding param */

  /** @brief hidden constructor */
  ValueParam::ValueParam(const ParamSet *paramSet, const std::string &name, ParamTypeEnum type, OfxParamHandle handle)
    : Param(paramSet, name, type, handle)
  {
  }

  /** @brief dtor */
  ValueParam::~ValueParam()
  {
  }

  /** @brief Set's whether the value of the param is significant (ie: affects the rendered image) */
  void 
    ValueParam::setEvaluateOnChange(bool v)
  {
    OFX::Private::propSetIntOr(_paramProps, kOfxParamPropEvaluateOnChange, v, 1);
  }

  /** @brief is the param animating */
  bool 
    ValueParam::getIsAnimating(void) const
  {
    return _paramProps.propGetInt(kOfxParamPropIsAnimating) != 0;
  }

  /** @brief is the param auto keing */
  bool 
    ValueParam::getIsAutoKeying(void) const
  {
    return _paramProps.propGetInt(kOfxParamPropIsAutoKeying) != 0;
  }

  /** @brief is the param persistent */
  bool 
    ValueParam::getIsPersistent(void) const
  {
    return OFX::Private::propGetIntOr(_paramProps, kOfxParamPropPersistant, 1) != 0;
  }

  /** @brief Get's whether the value of the param is significant (ie: affects the rendered image) */
  bool 
    ValueParam::getEvaluateOnChange(void) const
  {
    return OFX::Private::propGetIntOr(_paramProps, kOfxParamPropEvaluateOnChange, 1) != 0;
  }

  /** @brief Get's whether the value of the param is significant (ie: affects the rendered image) */
  CacheInvalidationEnum 
    ValueParam::getCacheInvalidation(void) const
  {
    std::string v = OFX::Private::propGetStringOr(_paramProps, kOfxParamPropCacheInvalidation, kOfxParamInvalidateValueChange);
    if(v == kOfxParamInvalidateValueChange)
      return eCacheInvalidateValueChange;
    else if(v == kOfxParamInvalidateValueChangeToEnd)
      return eCacheInvalidateValueChangeToEnd;
    else // if(v == kOfxParamInvalidateAll)
      return eCacheInvalidateValueAll;
  }

  /** @brief if the param is animating, the number of keys in it, otherwise 0 */
  unsigned int 
    ValueParam::getNumKeys(void) const
  {
    if(!OFX::Private::gParamSuite->paramGetNumKeys) throwHostMissingSuiteException("paramGetNumKeys");
    unsigned int v = 0;
    OfxStatus stat = OFX::Private::gParamSuite->paramGetNumKeys(_paramHandle, &v);
    throwSuiteStatusException(stat);
    return v;
  }

  /** @brief get the time of the nth key, nth must be between 0 and getNumKeys-1 */
  double 
    ValueParam::getKeyTime(int nthKey) const
  {
    if(!OFX::Private::gParamSuite->paramGetKeyTime) throwHostMissingSuiteException("paramGetKeyTime");
    double v = 0;
    OfxStatus stat = OFX::Private::gParamSuite->paramGetKeyTime(_paramHandle, nthKey, &v);

    // oops?
    // kOfxStatErrBadIndex is what ofxParam.h specifies ("the nthKey does not exist"), kOfxStatFailed
    // what older hosts return
    if(stat == kOfxStatFailed || stat == kOfxStatErrBadIndex) throw std::out_of_range("ValueParam::getKeyTime key index out of range");
    throwSuiteStatusException(stat); 
    return v;
  }

  /** @brief find the index of a key by a time */
  int 
    ValueParam::getKeyIndex(double time, 
    KeySearchEnum searchDir) const
  {
#  ifndef NDEBUG
    if ( OFX::IsNaN(time) ) {
      throwSuiteStatusException(kOfxStatErrValue);
    }
#  endif
    if(!OFX::Private::gParamSuite->paramGetKeyIndex) throwHostMissingSuiteException("paramGetKeyIndex");
    int v = 0;

    // turn enum into -1,0,1
    int dir = searchDir == eKeySearchBackwards ? -1 : (searchDir == eKeySearchNear ? 0 : 1);

    // call raw param function
    OfxStatus stat = OFX::Private::gParamSuite->paramGetKeyIndex(_paramHandle, time, dir, &v);

    // oops?
    if(stat == kOfxStatFailed) return -1; // if search failed, return -1
    throwSuiteStatusException(stat); 
    return v;
  }

  /** @brief deletes a key at the given time */
  void 
    ValueParam::deleteKeyAtTime(double time)
  {
#  ifndef NDEBUG
    if ( OFX::IsNaN(time) ) {
      throwSuiteStatusException(kOfxStatErrValue);
    }
#  endif
    if(!OFX::Private::gParamSuite->paramDeleteKey) throwHostMissingSuiteException("paramDeleteKey");
    OfxStatus stat = OFX::Private::gParamSuite->paramDeleteKey(_paramHandle, time);
    // if no key at time, fail quietly: kOfxStatErrBadIndex is what ofxParam.h specifies ("no key at
    // the given time"), kOfxStatFailed what older hosts return
    if(stat == kOfxStatFailed || stat == kOfxStatErrBadIndex) return;
    throwSuiteStatusException(stat); 
  }

  /** @brief delete all the keys */
  void 
    ValueParam::deleteAllKeys(void)
  { 
    if(!OFX::Private::gParamSuite->paramDeleteAllKeys) throwHostMissingSuiteException("paramDeleteAllKeys");
    OfxStatus stat = OFX::Private::gParamSuite->paramDeleteAllKeys(_paramHandle);
    throwSuiteStatusException(stat); 
  }

  /** @brief copy parameter from another, including any animation etc... */
  void ValueParam::copyFrom(const ValueParam& from, OfxTime dstOffset, const OfxRangeD *frameRange)
  {
    if(!OFX::Private::gParamSuite->paramCopy) throwHostMissingSuiteException("paramCopy");
    OfxStatus stat = OFX::Private::gParamSuite->paramCopy(_paramHandle, from._paramHandle, dstOffset, frameRange);
    throwSuiteStatusException(stat);
  }

#ifdef OFX_EXTENSIONS_VEGAS
  /** @brief gets the interpolation type of a key at the given time */
  VegasInterpolationEnum ValueParam::getKeyInterpolation(double time) const
  {
#  ifndef NDEBUG
    if ( OFX::IsNaN(time) ) {
      throwSuiteStatusException(kOfxStatErrValue);
    }
#  endif
    if(!OFX::Private::gVegasKeyframeSuite) throwHostMissingSuiteException("vegasKeyframeSuite");
    char *cStr = nullptr;
    OfxStatus stat = OFX::Private::gVegasKeyframeSuite->paramGetKeyInterpolation(_paramHandle, time, &cStr);
    throwSuiteStatusException(stat); 
    // a host may return NULL (std::string(NULL) is undefined behaviour)
    return cStr ? mapToInterpolationEnum(cStr) : eVegasInterpolationUnknown;
  }
  
  /** @brief sets the interpolation type of a key at the given time */
  void ValueParam::setKeyInterpolation(double time, VegasInterpolationEnum interpolation)
  {
#  ifndef NDEBUG
    if ( OFX::IsNaN(time) ) {
      throwSuiteStatusException(kOfxStatErrValue);
    }
#  endif
    if(!OFX::Private::gVegasKeyframeSuite) throwHostMissingSuiteException("vegasKeyframeSuite");
    OfxStatus stat = OFX::Private::gVegasKeyframeSuite->paramSetKeyInterpolation(_paramHandle, time, mapToInterpolationTypeEnum(interpolation));
    throwSuiteStatusException(stat); 
  }
#endif

  ////////////////////////////////////////////////////////////////////////////////
  // Wraps up an integer param */

  /** @brief hidden constructor */
  IntParam::IntParam(const ParamSet *paramSet, const std::string &name, OfxParamHandle handle)
    : IntParam(paramSet, name, eIntParam, handle)
  {
  }

  IntParam::IntParam(const ParamSet *paramSet, const std::string &name, ParamTypeEnum type, OfxParamHandle handle)
    : ValueParam(paramSet, name, type, handle)
  {
  }

  /** @brief set the default value */
  void IntParam::setDefault(int v)
  {
    _paramProps.propSetInt(kOfxParamPropDefault, v);
  }

  /** @brief set the hard min/max range, default is INT_MIN, INT_MAX */
  void IntParam::setRange(int min, int max)
  {
    _paramProps.propSetInt(kOfxParamPropMin, min);
    _paramProps.propSetInt(kOfxParamPropMax, max);
  }

  /** @brief set the display min and max, default is to be the same as the range param */
  void IntParam::setDisplayRange(int min, int max)
  {
    _paramProps.propSetInt(kOfxParamPropDisplayMin, min);
    _paramProps.propSetInt(kOfxParamPropDisplayMax, max);
  }

  /** @brief get the default value */
  void IntParam::getDefault(int &v) const
  {    
    v = _paramProps.propGetInt(kOfxParamPropDefault);
  }

  /** @brief get the hard min/max range, default is INT_MIN, INT_MAX */
  void IntParam::getRange(int &min, int &max) const
  {
    min = _paramProps.propGetInt(kOfxParamPropMin);
    max = _paramProps.propGetInt(kOfxParamPropMax);
  }

  /** @brief get the display min and max, default is to be the same as the range param */
  void IntParam::getDisplayRange(int &min, int &max) const
  {
    min = _paramProps.propGetInt(kOfxParamPropDisplayMin);
    max = _paramProps.propGetInt(kOfxParamPropDisplayMax);
  }

  /** @brief get value */
  void IntParam::getValue(int &v) const
  {
    OfxStatus stat = OFX::Private::gParamSuite->paramGetValue(_paramHandle, &v);
    throwSuiteStatusException(stat);
  }

  /** @brief get the value at a time */
  void IntParam::getValueAtTime(double t, int &v) const
  {
#  ifndef NDEBUG
    if ( OFX::IsNaN(t) ) {
      throwSuiteStatusException(kOfxStatErrValue);
    }
#  endif
    OfxStatus stat = OFX::Private::gParamSuite->paramGetValueAtTime(_paramHandle, t, &v);
    throwSuiteStatusException(stat);
  }

  /** @brief set value */
  void IntParam::setValue(int v)
  {
    OfxStatus stat = OFX::Private::gParamSuite->paramSetValue(_paramHandle, v);
    throwSuiteStatusException(stat);
  }

  /** @brief set the value at a time, implicitly adds a keyframe */
  void IntParam::setValueAtTime(double t, int v)
  {
#  ifndef NDEBUG
    if ( OFX::IsNaN(t) ) {
      throwSuiteStatusException(kOfxStatErrValue);
    }
#  endif
    if(!OFX::Private::gParamSuite->paramSetValueAtTime) throwHostMissingSuiteException("paramSetValueAtTime");
    OfxStatus stat = OFX::Private::gParamSuite->paramSetValueAtTime(_paramHandle, t, v);
    throwSuiteStatusException(stat);
  }

  /** @brief delete all keys and set to default value */
  void IntParam::resetToDefault()
  {
    deleteAllKeys();
    int v;
    getDefault(v);
    setValue(v);
  }

  ////////////////////////////////////////////////////////////////////////////////
  // 2D Int params

  /** @brief hidden constructor */
  Int2DParam::Int2DParam(const ParamSet *paramSet, const std::string &name, OfxParamHandle handle)
    : Int2DParam(paramSet, name, eInt2DParam, handle)
  {
  }

  Int2DParam::Int2DParam(const ParamSet *paramSet, const std::string &name, ParamTypeEnum type, OfxParamHandle handle)
    : ValueParam(paramSet, name, type, handle)
  {
  }

#ifdef OFX_EXTENSIONS_NUKE
  ////////////////////////////////////////////////////////////////////////////////
  // view chooser and view pair params (Nuke extension): 1D and 2D int params

  ViewChooserParam::ViewChooserParam(const ParamSet *paramSet, const std::string &name, OfxParamHandle handle)
    : IntParam(paramSet, name, eViewChooserParam, handle)
  {
  }

  ViewPairParam::ViewPairParam(const ParamSet *paramSet, const std::string &name, OfxParamHandle handle)
    : Int2DParam(paramSet, name, eViewPairParam, handle)
  {
  }
#endif

  /** @brief set the default value */
  void Int2DParam::setDefault(int x, int y)
  {
    int v[2] = {x, y};
    _paramProps.propSetIntN(kOfxParamPropDefault, v, 2);
  }

  /** @brief set the hard min/max range, default is INT_MIN, INT_MAX */
  void 
    Int2DParam::setRange(int xmin, int ymin,
    int xmax, int ymax)
  {
    int vmin[2] = {xmin, ymin};
    _paramProps.propSetIntN(kOfxParamPropMin, vmin, 2);
    int vmax[2] = {xmax, ymax};
    _paramProps.propSetIntN(kOfxParamPropMax, vmax, 2);
  }

  /** @brief set the display min and max, default is to be the same as the range param */
  void 
    Int2DParam::setDisplayRange(int xmin, int ymin,
    int xmax, int ymax)
  {
    int vmin[2] = {xmin, ymin};
    _paramProps.propSetIntN(kOfxParamPropDisplayMin, vmin, 2);
    int vmax[2] = {xmax, ymax};
    _paramProps.propSetIntN(kOfxParamPropDisplayMax, vmax, 2);
  }

  /** @brief het the default value */
  void Int2DParam::getDefault(int &x, int &y) const
  {    
    x = _paramProps.propGetInt(kOfxParamPropDefault, 0);
    y = _paramProps.propGetInt(kOfxParamPropDefault, 1);
  }


  /** @brief get the hard min/max range, default is INT_MIN, INT_MAX */
  void 
    Int2DParam::getRange(int &xmin, int &ymin,
    int &xmax, int &ymax) const
  {
    xmin = _paramProps.propGetInt(kOfxParamPropMin, 0);
    ymin = _paramProps.propGetInt(kOfxParamPropMin, 1);
    xmax = _paramProps.propGetInt(kOfxParamPropMax, 0);
    ymax = _paramProps.propGetInt(kOfxParamPropMax, 1);
  }

  /** @brief get the display min and max, default is to be the same as the range param */
  void 
    Int2DParam::getDisplayRange(int &xmin, int &ymin,
    int &xmax, int &ymax) const
  {
    xmin = _paramProps.propGetInt(kOfxParamPropDisplayMin, 0);
    ymin = _paramProps.propGetInt(kOfxParamPropDisplayMin, 1);
    xmax = _paramProps.propGetInt(kOfxParamPropDisplayMax, 0);
    ymax = _paramProps.propGetInt(kOfxParamPropDisplayMax, 1);
  }

  /** @brief get value */
  void Int2DParam::getValue(int &x, int &y) const
  {
    OfxStatus stat = OFX::Private::gParamSuite->paramGetValue(_paramHandle, &x, &y);
    throwSuiteStatusException(stat);
  }

  /** @brief get the value at a time */
  void Int2DParam::getValueAtTime(double t, int &x, int &y) const
  {
#  ifndef NDEBUG
    if ( OFX::IsNaN(t) ) {
      throwSuiteStatusException(kOfxStatErrValue);
    }
#  endif
    OfxStatus stat = OFX::Private::gParamSuite->paramGetValueAtTime(_paramHandle, t, &x, &y);
    throwSuiteStatusException(stat);
  }

  /** @brief set value */
  void Int2DParam::setValue(int x, int y)
  {
    OfxStatus stat = OFX::Private::gParamSuite->paramSetValue(_paramHandle, x, y);
    throwSuiteStatusException(stat);
  }

  /** @brief set the value at a time, implicitly adds a keyframe */
  void Int2DParam::setValueAtTime(double t, int x, int y)
  {
#  ifndef NDEBUG
    if ( OFX::IsNaN(t) ) {
      throwSuiteStatusException(kOfxStatErrValue);
    }
#  endif
    if(!OFX::Private::gParamSuite->paramSetValueAtTime) throwHostMissingSuiteException("paramSetValueAtTime");
    OfxStatus stat = OFX::Private::gParamSuite->paramSetValueAtTime(_paramHandle, t, x, y);
    throwSuiteStatusException(stat);
  }

  /** @brief delete all keys and set to default value */
  void Int2DParam::resetToDefault()
  {
    deleteAllKeys();
    int v0, v1;
    getDefault(v0, v1);
    setValue(v0, v1);
  }


  ////////////////////////////////////////////////////////////////////////////////
  // 3D Int params

  /** @brief hidden constructor */
  Int3DParam::Int3DParam(const ParamSet *paramSet, const std::string &name, OfxParamHandle handle)
    : ValueParam(paramSet, name, eInt3DParam, handle)
  {
  }

  /** @brief set the default value */
  void Int3DParam::setDefault(int x, int y, int z)
  {
    int v[3] = {x, y, z};
    _paramProps.propSetIntN(kOfxParamPropDefault, v, 3);
  }

  /** @brief set the hard min/max range, default is INT_MIN, INT_MAX */
  void 
    Int3DParam::setRange(int xmin, int ymin, int zmin,
    int xmax, int ymax, int zmax)
  {
    int vmin[3] = {xmin, ymin, zmin};
    _paramProps.propSetIntN(kOfxParamPropMin, vmin, 3);
    int vmax[3] = {xmax, ymax, zmax};
    _paramProps.propSetIntN(kOfxParamPropMax, vmax, 3);
  }

  /** @brief set the display min and max, default is to be the same as the range param */
  void 
    Int3DParam::setDisplayRange(int xmin, int ymin, int zmin,
    int xmax, int ymax, int zmax)
  {
    int vmin[3] = {xmin, ymin, zmin};
    _paramProps.propSetIntN(kOfxParamPropDisplayMin, vmin, 3);
    int vmax[3] = {xmax, ymax, zmax};
    _paramProps.propSetIntN(kOfxParamPropDisplayMax, vmax, 3);
  }

  /** @brief get the default value */
  void Int3DParam::getDefault(int &x, int &y, int &z) const
  {    
    x = _paramProps.propGetInt(kOfxParamPropDefault, 0);
    y = _paramProps.propGetInt(kOfxParamPropDefault, 1);
    z = _paramProps.propGetInt(kOfxParamPropDefault, 2);
  }


  /** @brief get the hard min/max range, default is INT_MIN, INT_MAX */
  void 
    Int3DParam::getRange(int &xmin, int &ymin, int &zmin,
    int &xmax, int &ymax, int &zmax) const
  {
    xmin = _paramProps.propGetInt(kOfxParamPropMin, 0);
    ymin = _paramProps.propGetInt(kOfxParamPropMin, 1);
    zmin = _paramProps.propGetInt(kOfxParamPropMin, 2);
    xmax = _paramProps.propGetInt(kOfxParamPropMax, 0);
    ymax = _paramProps.propGetInt(kOfxParamPropMax, 1);
    zmax = _paramProps.propGetInt(kOfxParamPropMax, 2);
  }

  /** @brief get the display min and max, default is to be the same as the range param */
  void 
    Int3DParam::getDisplayRange(int &xmin, int &ymin, int &zmin,
    int &xmax, int &ymax, int &zmax) const
  {
    xmin = _paramProps.propGetInt(kOfxParamPropDisplayMin, 0);
    ymin = _paramProps.propGetInt(kOfxParamPropDisplayMin, 1);
    zmin = _paramProps.propGetInt(kOfxParamPropDisplayMin, 2);
    xmax = _paramProps.propGetInt(kOfxParamPropDisplayMax, 0);
    ymax = _paramProps.propGetInt(kOfxParamPropDisplayMax, 1);
    zmax = _paramProps.propGetInt(kOfxParamPropDisplayMax, 2);
  }

  /** @brief get value */
  void Int3DParam::getValue(int &x, int &y, int &z) const
  {
    OfxStatus stat = OFX::Private::gParamSuite->paramGetValue(_paramHandle, &x, &y, &z);
    throwSuiteStatusException(stat);
  }

  /** @brief get the value at a time */
  void Int3DParam::getValueAtTime(double t, int &x, int &y, int &z) const
  {
#  ifndef NDEBUG
    if ( OFX::IsNaN(t) ) {
      throwSuiteStatusException(kOfxStatErrValue);
    }
#  endif
    OfxStatus stat = OFX::Private::gParamSuite->paramGetValueAtTime(_paramHandle, t, &x, &y, &z);
    throwSuiteStatusException(stat);
  }

  /** @brief set value */
  void Int3DParam::setValue(int x, int y, int z)
  {
    OfxStatus stat = OFX::Private::gParamSuite->paramSetValue(_paramHandle, x, y, z);
    throwSuiteStatusException(stat);
  }

  /** @brief set the value at a time, implicitly adds a keyframe */
  void Int3DParam::setValueAtTime(double t, int x, int y, int z)
  {
#  ifndef NDEBUG
    if ( OFX::IsNaN(t) ) {
      throwSuiteStatusException(kOfxStatErrValue);
    }
#  endif
    if(!OFX::Private::gParamSuite->paramSetValueAtTime) throwHostMissingSuiteException("paramSetValueAtTime");
    OfxStatus stat = OFX::Private::gParamSuite->paramSetValueAtTime(_paramHandle, t, x, y, z);
    throwSuiteStatusException(stat);
  }

  /** @brief delete all keys and set to default value */
  void Int3DParam::resetToDefault()
  {
    deleteAllKeys();
    int v0, v1, v2;
    getDefault(v0, v1, v2);
    setValue(v0, v1, v2);
  }

  ////////////////////////////////////////////////////////////////////////////////
  // common base to all double params

  /** @brief hidden constructor */
  BaseDoubleParam::BaseDoubleParam(const ParamSet *paramSet, const std::string &name, ParamTypeEnum type, OfxParamHandle handle)
    : ValueParam(paramSet, name, type, handle)
  {
  }

  /** @brief set the sensitivity of any gui slider */
  void BaseDoubleParam::setIncrement(double v)
  {
    OFX::Private::propSetDoubleOr(_paramProps, kOfxParamPropIncrement, v, 1.);
  }

  /** @brief set the number of digits printed after a decimal point in any gui */
  void BaseDoubleParam::setDigits(int v)
  {
    OFX::Private::propSetIntOr(_paramProps, kOfxParamPropDigits, v, 2);
  }

  /** @brief get the sensitivity of any gui slider */
  void BaseDoubleParam::getIncrement(double &v) const
  {
    v = OFX::Private::propGetDoubleOr(_paramProps, kOfxParamPropIncrement, 1.);
  }

  /** @brief get the number of digits printed after a decimal point in any gui */
  void BaseDoubleParam::getDigits(int &v) const
  {
    v = OFX::Private::propGetIntOr(_paramProps, kOfxParamPropDigits, 2);
  }

  /** @brief get the type of the double param, defaults to eDoubleTypePlain */
  void BaseDoubleParam::getDoubleType(DoubleTypeEnum &v) const
  {
    std::string str = OFX::Private::propGetStringOr(_paramProps, kOfxParamPropDoubleType, kOfxParamDoubleTypePlain);

    if(str == kOfxParamDoubleTypePlain)
      v = eDoubleTypePlain;
    else if(str == kOfxParamDoubleTypeAngle)
      v = eDoubleTypeAngle;
    else if(str == kOfxParamDoubleTypeScale)
      v = eDoubleTypeScale;
    else if(str == kOfxParamDoubleTypeTime)
      v = eDoubleTypeTime;
    else if(str == kOfxParamDoubleTypeAbsoluteTime)
      v = eDoubleTypeAbsoluteTime;
    else if(str == kOfxParamDoubleTypeX)
      v = eDoubleTypeX;
    else if(str == kOfxParamDoubleTypeXAbsolute)
      v = eDoubleTypeXAbsolute;
    else if(str == kOfxParamDoubleTypeY)
      v = eDoubleTypeY;
    else if(str == kOfxParamDoubleTypeYAbsolute)
      v = eDoubleTypeYAbsolute;
    else if(str == kOfxParamDoubleTypeXY)
      v = eDoubleTypeXY;
    else if(str == kOfxParamDoubleTypeXYAbsolute)
      v = eDoubleTypeXYAbsolute;
#ifdef kOfxParamDoubleTypeNormalisedX
    else if(str == kOfxParamDoubleTypeNormalisedX)
      v = eDoubleTypeNormalisedX;
    else if(str == kOfxParamDoubleTypeNormalisedY)
      v = eDoubleTypeNormalisedY;
    else if(str == kOfxParamDoubleTypeNormalisedXAbsolute)
      v = eDoubleTypeNormalisedXAbsolute;
    else if(str == kOfxParamDoubleTypeNormalisedYAbsolute)
      v = eDoubleTypeNormalisedYAbsolute;
    else if(str == kOfxParamDoubleTypeNormalisedXY)
      v = eDoubleTypeNormalisedXY;
    else if(str == kOfxParamDoubleTypeNormalisedXYAbsolute)
      v = eDoubleTypeNormalisedXYAbsolute;
#endif
    else
      v = eDoubleTypePlain;
  }

  /** @brief get the type of coordinate system for default values */
  void BaseDoubleParam::getDefaultCoordinateSystem(DefaultCoordinateSystemEnum &v) const
  {
    // OFX 1.2 ("Default - kOfxParamCoordinatesCanonical"): without it, defaults are canonical, as in OFX 1.1
    std::string str = OFX::Private::propGetStringOr(_paramProps, kOfxParamPropDefaultCoordinateSystem, kOfxParamCoordinatesCanonical);

    if(str == kOfxParamCoordinatesNormalised)
      v = eCoordinatesNormalised;
    else
      v = eCoordinatesCanonical;
  }

  ////////////////////////////////////////////////////////////////////////////////
  // Wraps up an double param */

  /** @brief hidden constructor */
  DoubleParam::DoubleParam(const ParamSet *paramSet, const std::string &name, OfxParamHandle handle)
    : BaseDoubleParam(paramSet, name, eDoubleParam, handle)
  {
  }

  /** @brief set the default value */
  void DoubleParam::setDefault(double v)
  {
    _paramProps.propSetDouble(kOfxParamPropDefault, v);
  }

  /** @brief set the hard min/max range, default is DOUBLE_MIN, DOUBLE_MAX */
  void DoubleParam::setRange(double min, double max)
  {
    _paramProps.propSetDouble(kOfxParamPropMin, min);
    _paramProps.propSetDouble(kOfxParamPropMax, max);
  }

  /** @brief set the display min and max, default is to be the same as the range param */
  void DoubleParam::setDisplayRange(double min, double max)
  {
    _paramProps.propSetDouble(kOfxParamPropDisplayMin, min);
    _paramProps.propSetDouble(kOfxParamPropDisplayMax, max);
  }

  /** @brief get the default value */
  void DoubleParam::getDefault(double &v) const
  {    
    v = _paramProps.propGetDouble(kOfxParamPropDefault);
  }

  /** @brief get the hard min/max range, default is DOUBLE_MIN, DOUBLE_MAX */
  void DoubleParam::getRange(double &min, double &max) const
  {
    min = _paramProps.propGetDouble(kOfxParamPropMin);
    max = _paramProps.propGetDouble(kOfxParamPropMax);
  }

  /** @brief get the display min and max, default is to be the same as the range param */
  void DoubleParam::getDisplayRange(double &min, double &max) const
  {
    min = _paramProps.propGetDouble(kOfxParamPropDisplayMin);
    max = _paramProps.propGetDouble(kOfxParamPropDisplayMax);
  }

  /** @brief get value */
  void DoubleParam::getValue(double &v) const
  {
    OfxStatus stat = OFX::Private::gParamSuite->paramGetValue(_paramHandle, &v);
    throwSuiteStatusException(stat);
  }

  /** @brief get the value at a time */
  void DoubleParam::getValueAtTime(double t, double &v) const
  {
#  ifndef NDEBUG
    if ( OFX::IsNaN(t) ) {
      throwSuiteStatusException(kOfxStatErrValue);
    }
#  endif
    OfxStatus stat = OFX::Private::gParamSuite->paramGetValueAtTime(_paramHandle, t, &v);
    throwSuiteStatusException(stat);
  }

  /** @brief set value */
  void DoubleParam::setValue(double v)
  {
#  ifndef NDEBUG
    if ( OFX::IsNaN(v) ) {
      throwSuiteStatusException(kOfxStatErrValue);
    }
#  endif
    OfxStatus stat = OFX::Private::gParamSuite->paramSetValue(_paramHandle, v);
    throwSuiteStatusException(stat);
  }

  /** @brief set the value at a time, implicitly adds a keyframe */
  void DoubleParam::setValueAtTime(double t, double v)
  {
#  ifndef NDEBUG
    if ( OFX::IsNaN(t) || OFX::IsNaN(v) ) {
      throwSuiteStatusException(kOfxStatErrValue);
    }
#  endif
    if(!OFX::Private::gParamSuite->paramSetValueAtTime) throwHostMissingSuiteException("paramSetValueAtTime");
    OfxStatus stat = OFX::Private::gParamSuite->paramSetValueAtTime(_paramHandle, t, v);
    throwSuiteStatusException(stat);
  }

  /** @brief get the value at a time */
  void DoubleParam::differentiate(double t, double &v)
  {
#  ifndef NDEBUG
    if ( OFX::IsNaN(t) ) {
      throwSuiteStatusException(kOfxStatErrValue);
    }
#  endif
    if(!OFX::Private::gParamSuite->paramGetDerivative) throwHostMissingSuiteException("paramGetDerivative");
    OfxStatus stat = OFX::Private::gParamSuite->paramGetDerivative(_paramHandle, t, &v);
    throwSuiteStatusException(stat);
  }

  /** @brief get the value at a time */
  void DoubleParam::integrate(double t1, double t2, double &v)
  {
#  ifndef NDEBUG
    if ( OFX::IsNaN(t1) || OFX::IsNaN(t2) ) {
      throwSuiteStatusException(kOfxStatErrValue);
    }
#  endif
    if(!OFX::Private::gParamSuite->paramGetIntegral) throwHostMissingSuiteException("paramGetIntegral");
    OfxStatus stat = OFX::Private::gParamSuite->paramGetIntegral(_paramHandle, t1, t2, &v);
    throwSuiteStatusException(stat);
  }

  /** @brief delete all keys and set to default value */
  void DoubleParam::resetToDefault()
  {
    deleteAllKeys();
    double v;
    getDefault(v);
    setValue(v);
  }

  ////////////////////////////////////////////////////////////////////////////////
  // 2D Double params

  /** @brief hidden constructor */
  Double2DParam::Double2DParam(const ParamSet *paramSet, const std::string &name, OfxParamHandle handle)
    : BaseDoubleParam(paramSet, name, eDouble2DParam, handle)
  {
  }

  /** @brief set the default value */
  void Double2DParam::setDefault(double x, double y)
  {
    double v[2] = {x, y};
    _paramProps.propSetDoubleN(kOfxParamPropDefault, v, 2);
  }

  /** @brief set the hard min/max range, default is DOUBLE_MIN, DOUBLE_MAX */
  void 
    Double2DParam::setRange(double xmin, double ymin,
    double xmax, double ymax)
  {
    double vmin[2] = {xmin, ymin};
    _paramProps.propSetDoubleN(kOfxParamPropMin, vmin, 2);
    double vmax[2] = {xmax, ymax};
    _paramProps.propSetDoubleN(kOfxParamPropMax, vmax, 2);
  }

  /** @brief set the display min and max, default is to be the same as the range param */
  void 
    Double2DParam::setDisplayRange(double xmin, double ymin,
    double xmax, double ymax)
  {
    double vmin[2] = {xmin, ymin};
    _paramProps.propSetDoubleN(kOfxParamPropDisplayMin, vmin, 2);
    double vmax[2] = {xmax, ymax};
    _paramProps.propSetDoubleN(kOfxParamPropDisplayMax, vmax, 2);
  }

  /** @brief get the default value */
  void Double2DParam::getDefault(double &x, double &y) const
  {    
    x = _paramProps.propGetDouble(kOfxParamPropDefault, 0);
    y = _paramProps.propGetDouble(kOfxParamPropDefault, 1);
  }


  /** @brief get the hard min/max range, default is DOUBLE_MIN, DOUBLE_MAX */
  void 
    Double2DParam::getRange(double &xmin, double &ymin,
    double &xmax, double &ymax) const
  {
    xmin = _paramProps.propGetDouble(kOfxParamPropMin, 0);
    ymin = _paramProps.propGetDouble(kOfxParamPropMin, 1);
    xmax = _paramProps.propGetDouble(kOfxParamPropMax, 0);
    ymax = _paramProps.propGetDouble(kOfxParamPropMax, 1);
  }

  /** @brief get the display min and max, default is to be the same as the range param */
  void 
    Double2DParam::getDisplayRange(double &xmin, double &ymin,
    double &xmax, double &ymax) const
  {
    xmin = _paramProps.propGetDouble(kOfxParamPropDisplayMin, 0);
    ymin = _paramProps.propGetDouble(kOfxParamPropDisplayMin, 1);
    xmax = _paramProps.propGetDouble(kOfxParamPropDisplayMax, 0);
    ymax = _paramProps.propGetDouble(kOfxParamPropDisplayMax, 1);
  }

  /** @brief get value */
  void Double2DParam::getValue(double &x, double &y) const
  {
    OfxStatus stat = OFX::Private::gParamSuite->paramGetValue(_paramHandle, &x, &y);
    throwSuiteStatusException(stat);
  }

  /** @brief get the value at a time */
  void Double2DParam::getValueAtTime(double t, double &x, double &y) const
  {
#  ifndef NDEBUG
    if ( OFX::IsNaN(t) ) {
      throwSuiteStatusException(kOfxStatErrValue);
    }
#  endif
    OfxStatus stat = OFX::Private::gParamSuite->paramGetValueAtTime(_paramHandle, t, &x, &y);
    throwSuiteStatusException(stat);
  }

  /** @brief set value */
  void Double2DParam::setValue(double x, double y)
  {
#  ifndef NDEBUG
    if ( OFX::IsNaN(x) || OFX::IsNaN(y) ) {
      throwSuiteStatusException(kOfxStatErrValue);
    }
#  endif
    OfxStatus stat = OFX::Private::gParamSuite->paramSetValue(_paramHandle, x, y);
    throwSuiteStatusException(stat);
  }

  /** @brief set the value at a time, implicitly adds a keyframe */
  void Double2DParam::setValueAtTime(double t, double x, double y)
  {
#  ifndef NDEBUG
    if ( OFX::IsNaN(t) || OFX::IsNaN(x) || OFX::IsNaN(y) ) {
      throwSuiteStatusException(kOfxStatErrValue);
    }
#  endif
    if(!OFX::Private::gParamSuite->paramSetValueAtTime) throwHostMissingSuiteException("paramSetValueAtTime");
    OfxStatus stat = OFX::Private::gParamSuite->paramSetValueAtTime(_paramHandle, t, x, y);
    throwSuiteStatusException(stat);
  }

  /** @brief get the value at a time */
  void Double2DParam::differentiate(double t, double &x, double &y)
  {
#  ifndef NDEBUG
    if ( OFX::IsNaN(t) ) {
      throwSuiteStatusException(kOfxStatErrValue);
    }
#  endif
    if(!OFX::Private::gParamSuite->paramGetDerivative) throwHostMissingSuiteException("paramGetDerivative");
    OfxStatus stat = OFX::Private::gParamSuite->paramGetDerivative(_paramHandle, t, &x, &y);
    throwSuiteStatusException(stat);
  }

  /** @brief get the value at a time */
  void Double2DParam::integrate(double t1, double t2, double &x, double &y)
  {
#  ifndef NDEBUG
    if ( OFX::IsNaN(t1) || OFX::IsNaN(t2) ) {
      throwSuiteStatusException(kOfxStatErrValue);
    }
#  endif
    if(!OFX::Private::gParamSuite->paramGetIntegral) throwHostMissingSuiteException("paramGetIntegral");
    OfxStatus stat = OFX::Private::gParamSuite->paramGetIntegral(_paramHandle, t1, t2, &x, &y);
    throwSuiteStatusException(stat);
  }

  /** @brief delete all keys and set to default value */
  void Double2DParam::resetToDefault()
  {
    deleteAllKeys();
    double v0, v1;
    getDefault(v0, v1);
    setValue(v0, v1);
  }

  ////////////////////////////////////////////////////////////////////////////////
  // 3D Double params

  /** @brief hidden constructor */
  Double3DParam::Double3DParam(const ParamSet *paramSet, const std::string &name, OfxParamHandle handle)
    : BaseDoubleParam(paramSet, name, eDouble3DParam, handle)
  {
  }

  /** @brief set the default value */
  void Double3DParam::setDefault(double x, double y, double z)
  {
    double v[3] = {x, y, z};
    _paramProps.propSetDoubleN(kOfxParamPropDefault, v, 3);
  }

  /** @brief set the hard min/max range, default is DOUBLE_MIN, DOUBLE_MAX */
  void 
    Double3DParam::setRange(double xmin, double ymin, double zmin,
    double xmax, double ymax, double zmax)
  {
    double vmin[3] = {xmin, ymin, zmin};
    _paramProps.propSetDoubleN(kOfxParamPropMin, vmin, 3);
    double vmax[3] = {xmax, ymax, zmax};
    _paramProps.propSetDoubleN(kOfxParamPropMax, vmax, 3);
  }

  /** @brief set the display min and max, default is to be the same as the range param */
  void 
    Double3DParam::setDisplayRange(double xmin, double ymin, double zmin,
    double xmax, double ymax, double zmax)
  {
    double vmin[3] = {xmin, ymin, zmin};
    _paramProps.propSetDoubleN(kOfxParamPropDisplayMin, vmin, 3);
    double vmax[3] = {xmax, ymax, zmax};
    _paramProps.propSetDoubleN(kOfxParamPropDisplayMax, vmax, 3);
  }

  /** @brief get the default value */
  void Double3DParam::getDefault(double &x, double &y, double &z) const
  {    
    x = _paramProps.propGetDouble(kOfxParamPropDefault, 0);
    y = _paramProps.propGetDouble(kOfxParamPropDefault, 1);
    z = _paramProps.propGetDouble(kOfxParamPropDefault, 2);
  }


  /** @brief get the hard min/max range, default is DOUBLE_MIN, DOUBLE_MAX */
  void 
    Double3DParam::getRange(double &xmin, double &ymin, double &zmin,
    double &xmax, double &ymax, double &zmax) const
  {
    xmin = _paramProps.propGetDouble(kOfxParamPropMin, 0);
    ymin = _paramProps.propGetDouble(kOfxParamPropMin, 1);
    zmin = _paramProps.propGetDouble(kOfxParamPropMin, 2);
    xmax = _paramProps.propGetDouble(kOfxParamPropMax, 0);
    ymax = _paramProps.propGetDouble(kOfxParamPropMax, 1);
    zmax = _paramProps.propGetDouble(kOfxParamPropMax, 2);
  }

  /** @brief get the display min and max, default is to be the same as the range param */
  void 
    Double3DParam::getDisplayRange(double &xmin, double &ymin, double &zmin,
    double &xmax, double &ymax, double &zmax) const
  {
    xmin = _paramProps.propGetDouble(kOfxParamPropDisplayMin, 0);
    ymin = _paramProps.propGetDouble(kOfxParamPropDisplayMin, 1);
    zmin = _paramProps.propGetDouble(kOfxParamPropDisplayMin, 2);
    xmax = _paramProps.propGetDouble(kOfxParamPropDisplayMax, 0);
    ymax = _paramProps.propGetDouble(kOfxParamPropDisplayMax, 1);
    zmax = _paramProps.propGetDouble(kOfxParamPropDisplayMax, 2);
  }

  /** @brief get value */
  void Double3DParam::getValue(double &x, double &y, double &z) const
  {
    OfxStatus stat = OFX::Private::gParamSuite->paramGetValue(_paramHandle, &x, &y, &z);
    throwSuiteStatusException(stat);
  }

  /** @brief get the value at a time */
  void Double3DParam::getValueAtTime(double t, double &x, double &y, double &z) const
  {
#  ifndef NDEBUG
    if ( OFX::IsNaN(t) ) {
      throwSuiteStatusException(kOfxStatErrValue);
    }
#  endif
    OfxStatus stat = OFX::Private::gParamSuite->paramGetValueAtTime(_paramHandle, t, &x, &y, &z);
    throwSuiteStatusException(stat);
  }

  /** @brief set value */
  void Double3DParam::setValue(double x, double y, double z)
  {
#  ifndef NDEBUG
    if ( OFX::IsNaN(x) || OFX::IsNaN(y) || OFX::IsNaN(z) ) {
      throwSuiteStatusException(kOfxStatErrValue);
    }
#  endif
    OfxStatus stat = OFX::Private::gParamSuite->paramSetValue(_paramHandle, x, y, z);
    throwSuiteStatusException(stat);
  }

  /** @brief set the value at a time, implicitly adds a keyframe */
  void Double3DParam::setValueAtTime(double t, double x, double y, double z)
  {
#  ifndef NDEBUG
    if ( OFX::IsNaN(t) || OFX::IsNaN(x) || OFX::IsNaN(y) || OFX::IsNaN(z) ) {
      throwSuiteStatusException(kOfxStatErrValue);
    }
#  endif
    if(!OFX::Private::gParamSuite->paramSetValueAtTime) throwHostMissingSuiteException("paramSetValueAtTime");
    OfxStatus stat = OFX::Private::gParamSuite->paramSetValueAtTime(_paramHandle, t, x, y, z);
    throwSuiteStatusException(stat);
  }

  /** @brief get the value at a time */
  void Double3DParam::differentiate(double t, double &x, double &y, double &z)
  {
#  ifndef NDEBUG
    if ( OFX::IsNaN(t) ) {
      throwSuiteStatusException(kOfxStatErrValue);
    }
#  endif
    if(!OFX::Private::gParamSuite->paramGetDerivative) throwHostMissingSuiteException("paramGetDerivative");
    OfxStatus stat = OFX::Private::gParamSuite->paramGetDerivative(_paramHandle, t, &x, &y, &z);
    throwSuiteStatusException(stat);
  }

  /** @brief get the value at a time */
  void Double3DParam::integrate(double t1, double t2, double &x, double &y, double &z)
  {
#  ifndef NDEBUG
    if ( OFX::IsNaN(t1) || OFX::IsNaN(t2) ) {
      throwSuiteStatusException(kOfxStatErrValue);
    }
#  endif
    if(!OFX::Private::gParamSuite->paramGetIntegral) throwHostMissingSuiteException("paramGetIntegral");
    OfxStatus stat = OFX::Private::gParamSuite->paramGetIntegral(_paramHandle, t1, t2, &x, &y, &z);
    throwSuiteStatusException(stat);
  }

  /** @brief delete all keys and set to default value */
  void Double3DParam::resetToDefault()
  {
    deleteAllKeys();
    double v0, v1, v2;
    getDefault(v0, v1, v2);
    setValue(v0, v1, v2);
  }

  ////////////////////////////////////////////////////////////////////////////////
  // RGB colour param
  /** @brief hidden constructor */
  RGBParam::RGBParam(const ParamSet *paramSet, const std::string &name, OfxParamHandle handle)
    : ValueParam(paramSet, name, eRGBParam, handle)
  {
  }

  /** @brief encoding of the colour values (kOfxParamPropColourManagement), eColourManagementNone if absent */
  ColourManagementEnum RGBParam::getColourManagement(void) const
  {
    return mapStrToColourManagementEnum(_paramProps.propGetString(kOfxParamPropColourManagement, false));
  }

  /** @brief set the default value */
  void RGBParam::setDefault(double r, double g, double b)
  {
    double v[3] = {r, g, b};
    _paramProps.propSetDoubleN(kOfxParamPropDefault, v, 3);
  }


  /** @brief get the default value */
  void RGBParam::getDefault(double &r, double &g, double &b) const
  {    
    r = _paramProps.propGetDouble(kOfxParamPropDefault, 0);
    g = _paramProps.propGetDouble(kOfxParamPropDefault, 1);
    b = _paramProps.propGetDouble(kOfxParamPropDefault, 2);
  }

  /** @brief get value */
  void RGBParam::getValue(double &r, double &g, double &b) const
  {
    OfxStatus stat = OFX::Private::gParamSuite->paramGetValue(_paramHandle, &r, &g, &b);
    throwSuiteStatusException(stat);
  }

  /** @brief get the value at a time */
  void RGBParam::getValueAtTime(double t, double &r, double &g, double &b) const
  {
#  ifndef NDEBUG
    if ( OFX::IsNaN(t) ) {
      throwSuiteStatusException(kOfxStatErrValue);
    }
#  endif
    OfxStatus stat = OFX::Private::gParamSuite->paramGetValueAtTime(_paramHandle, t, &r, &g, &b);
    throwSuiteStatusException(stat);
  }

  /** @brief set value */
  void RGBParam::setValue(double r, double g, double b)
  {
#  ifndef NDEBUG
    if ( OFX::IsNaN(r) || OFX::IsNaN(g) || OFX::IsNaN(b) ) {
      throwSuiteStatusException(kOfxStatErrValue);
    }
#  endif
    OfxStatus stat = OFX::Private::gParamSuite->paramSetValue(_paramHandle, r, g, b);
    throwSuiteStatusException(stat);
  }

  /** @brief set the value at a time, implicitly adds a keyframe */
  void RGBParam::setValueAtTime(double t, double r, double g, double b)
  {
#  ifndef NDEBUG
    if ( OFX::IsNaN(r) || OFX::IsNaN(g) || OFX::IsNaN(b) || OFX::IsNaN(t) ) {
      throwSuiteStatusException(kOfxStatErrValue);
    }
#  endif
    if(!OFX::Private::gParamSuite->paramSetValueAtTime) throwHostMissingSuiteException("paramSetValueAtTime");
    OfxStatus stat = OFX::Private::gParamSuite->paramSetValueAtTime(_paramHandle, t, r, g, b);
    throwSuiteStatusException(stat);
  }

  /** @brief delete all keys and set to default value */
  void RGBParam::resetToDefault()
  {
    deleteAllKeys();
    double v0, v1, v2;
    getDefault(v0, v1, v2);
    setValue(v0, v1, v2);
  }

  ////////////////////////////////////////////////////////////////////////////////
  // RGBA colour param
  /** @brief hidden constructor */
  RGBAParam::RGBAParam(const ParamSet *paramSet, const std::string &name, OfxParamHandle handle)
    : ValueParam(paramSet, name, eRGBAParam, handle)
  {
  }

  /** @brief encoding of the colour values (kOfxParamPropColourManagement), eColourManagementNone if absent */
  ColourManagementEnum RGBAParam::getColourManagement(void) const
  {
    return mapStrToColourManagementEnum(_paramProps.propGetString(kOfxParamPropColourManagement, false));
  }

  /** @brief set the default value */
  void RGBAParam::setDefault(double r, double g, double b, double a)
  {
    double v[4] = {r, g, b, a};
    _paramProps.propSetDoubleN(kOfxParamPropDefault, v, 4);
  }


  /** @brief get the default value */
  void RGBAParam::getDefault(double &r, double &g, double &b, double &a) const
  {    
    r = _paramProps.propGetDouble(kOfxParamPropDefault, 0);
    g = _paramProps.propGetDouble(kOfxParamPropDefault, 1);
    b = _paramProps.propGetDouble(kOfxParamPropDefault, 2);
    a = _paramProps.propGetDouble(kOfxParamPropDefault, 3);
  }

  /** @brief get value */
  void RGBAParam::getValue(double &r, double &g, double &b, double &a) const
  {
    OfxStatus stat = OFX::Private::gParamSuite->paramGetValue(_paramHandle, &r, &g, &b, &a);
    throwSuiteStatusException(stat);
  }

  /** @brief get the value at a time */
  void RGBAParam::getValueAtTime(double t, double &r, double &g, double &b, double &a) const
  {
#  ifndef NDEBUG
    if ( OFX::IsNaN(t) ) {
      throwSuiteStatusException(kOfxStatErrValue);
    }
#  endif
    OfxStatus stat = OFX::Private::gParamSuite->paramGetValueAtTime(_paramHandle, t, &r, &g, &b, &a);
    throwSuiteStatusException(stat);
  }

  /** @brief set value */
  void RGBAParam::setValue(double r, double g, double b, double a)
  {
#  ifndef NDEBUG
    if ( OFX::IsNaN(r) || OFX::IsNaN(g) || OFX::IsNaN(b) || OFX::IsNaN(a) ) {
      throwSuiteStatusException(kOfxStatErrValue);
    }
#  endif
    OfxStatus stat = OFX::Private::gParamSuite->paramSetValue(_paramHandle, r, g, b, a);
    throwSuiteStatusException(stat);
  }

  /** @brief set the value at a time, implicitly adds a keyframe */
  void RGBAParam::setValueAtTime(double t, double r, double g, double b, double a)
  {
#  ifndef NDEBUG
    if ( OFX::IsNaN(t) || OFX::IsNaN(r) || OFX::IsNaN(g) || OFX::IsNaN(b) || OFX::IsNaN(a) ) {
      throwSuiteStatusException(kOfxStatErrValue);
    }
#  endif
    if(!OFX::Private::gParamSuite->paramSetValueAtTime) throwHostMissingSuiteException("paramSetValueAtTime");
    OfxStatus stat = OFX::Private::gParamSuite->paramSetValueAtTime(_paramHandle, t, r, g, b, a);
    throwSuiteStatusException(stat);
  }

  /** @brief delete all keys and set to default value */
  void RGBAParam::resetToDefault()
  {
    deleteAllKeys();
    double v0, v1, v2, v3;
    getDefault(v0, v1, v2, v3);
    setValue(v0, v1, v2, v3);
  }

  ////////////////////////////////////////////////////////////////////////////////
  // Wraps up a string param */

  /** @brief hidden constructor */
  StringParam::StringParam(const ParamSet *paramSet, const std::string &name, OfxParamHandle handle)
    : ValueParam(paramSet, name, eStringParam, handle)
  {
  }

  StringParam::StringParam(const ParamSet *paramSet, const std::string &name, ParamTypeEnum type, OfxParamHandle handle)
    : ValueParam(paramSet, name, type, handle)
  {
  }

  /** @brief set the default value */
  void StringParam::setDefault(const std::string &v)
  {
    _paramProps.propSetString(kOfxParamPropDefault, v);
  }

  /** @brief get the default value */
  void StringParam::getDefault(std::string &v) const
  {    
    v = _paramProps.propGetString(kOfxParamPropDefault);
  }

  /** @brief get value */
  void StringParam::getValue(std::string &v) const
  {
    char *cStr = nullptr;
    OfxStatus stat = OFX::Private::gParamSuite->paramGetValue(_paramHandle, &cStr);
    throwSuiteStatusException(stat);
# ifdef DEBUG
    if (cStr && !is_utf8(cStr)) {
      std::cout << "Warning: string param '" << getName() << "' contains a non-UTF-8 string: " << cStr << std::endl;
    }
# endif
    // a host may return NULL, read as "" (as propGetString does)
    v = cStr ? cStr : "";
  }

  /** @brief get the value at a time */
  void StringParam::getValueAtTime(double t, std::string &v) const
  {
#  ifndef NDEBUG
    if ( OFX::IsNaN(t) ) {
      throwSuiteStatusException(kOfxStatErrValue);
    }
#  endif
    char *cStr = nullptr;
    OfxStatus stat = OFX::Private::gParamSuite->paramGetValueAtTime(_paramHandle, t, &cStr);
    throwSuiteStatusException(stat);
# ifdef DEBUG
    if (cStr && !is_utf8(cStr)) {
      std::cout << "Warning: string param '" << getName() << "' contains a non-UTF-8 string: " << cStr << std::endl;
    }
# endif
    // a host may return NULL, read as "" (as propGetString does)
    v = cStr ? cStr : "";
  }

  /** @brief set value */
  void StringParam::setValue(const std::string &v)
  {
    OfxStatus stat = OFX::Private::gParamSuite->paramSetValue(_paramHandle, v.c_str());
    throwSuiteStatusException(stat);
# ifdef DEBUG
    if (!is_utf8(v.c_str())) {
      std::cout << "Warning: string param '" << getName() << "' contains a non-UTF-8 string: " << v.c_str() << std::endl;
    }
# endif
  }

  /** @brief set the value at a time, implicitly adds a keyframe */
  void StringParam::setValueAtTime(double t, const std::string &v)
  {
#  ifndef NDEBUG
    if ( OFX::IsNaN(t) ) {
      throwSuiteStatusException(kOfxStatErrValue);
    }
#  endif
    if(!OFX::Private::gParamSuite->paramSetValueAtTime) throwHostMissingSuiteException("paramSetValueAtTime");
    OfxStatus stat = OFX::Private::gParamSuite->paramSetValueAtTime(_paramHandle, t, v.c_str());
    throwSuiteStatusException(stat);
# ifdef DEBUG
    if (!is_utf8(v.c_str())) {
      std::cout << "Warning: string param '" << getName() << "' contains a non-UTF-8 string: " << v.c_str() << std::endl;
    }
# endif
  }

  /** @brief delete all keys and set to default value */
  void StringParam::resetToDefault()
  {
    deleteAllKeys();
    std::string v;
    getDefault(v);
    setValue(v);
  }

  ////////////////////////////////////////////////////////////////////////////////
  // Wraps up a Boolean integer param */

  /** @brief hidden constructor */
  BooleanParam::BooleanParam(const ParamSet *paramSet, const std::string &name, OfxParamHandle handle)
    : ValueParam(paramSet, name, eBooleanParam, handle)
  {
  }

  /** @brief set the default value */
  void BooleanParam::setDefault(bool v)
  {
    _paramProps.propSetInt(kOfxParamPropDefault, v);
  }

  /** @brief get the default value */
  void BooleanParam::getDefault(bool &v) const
  {    
    v = _paramProps.propGetInt(kOfxParamPropDefault) != 0;
  }

  /** @brief get value */
  void BooleanParam::getValue(bool &v) const
  {
    int iVal;
    OfxStatus stat = OFX::Private::gParamSuite->paramGetValue(_paramHandle, &iVal);
    throwSuiteStatusException(stat);
    v = iVal != 0;
  }

  /** @brief get the value at a time */
  void BooleanParam::getValueAtTime(double t, bool &v) const
  {
#  ifndef NDEBUG
    if ( OFX::IsNaN(t) ) {
      throwSuiteStatusException(kOfxStatErrValue);
    }
#  endif
    int iVal;
    OfxStatus stat = OFX::Private::gParamSuite->paramGetValueAtTime(_paramHandle, t, &iVal);
    throwSuiteStatusException(stat);
    v = iVal != 0;
  }

  /** @brief set value */
  void BooleanParam::setValue(bool v)
  {
    int iVal = v;
    OfxStatus stat = OFX::Private::gParamSuite->paramSetValue(_paramHandle, iVal);
    throwSuiteStatusException(stat);
  }

  /** @brief set the value at a time, implicitly adds a keyframe */
  void BooleanParam::setValueAtTime(double t, bool v)
  {
#  ifndef NDEBUG
    if ( OFX::IsNaN(t) ) {
      throwSuiteStatusException(kOfxStatErrValue);
    }
#  endif
    if(!OFX::Private::gParamSuite->paramSetValueAtTime) throwHostMissingSuiteException("paramSetValueAtTime");
    int iVal = v;
    OfxStatus stat = OFX::Private::gParamSuite->paramSetValueAtTime(_paramHandle, t, iVal);
    throwSuiteStatusException(stat);
  }

  /** @brief delete all keys and set to default value */
  void BooleanParam::resetToDefault()
  {
    deleteAllKeys();
    bool v;
    getDefault(v);
    setValue(v);
  }

  ////////////////////////////////////////////////////////////////////////////////
  // Wraps up a choice integer param */

  /** @brief hidden constructor */
  ChoiceParam::ChoiceParam(const ParamSet *paramSet, const std::string &name, OfxParamHandle handle)
    : ValueParam(paramSet, name, eChoiceParam, handle)
  {
  }

  /** @brief hidden constructor of ParamSet::fetchChoiceParam() */
  ChoiceParam::ChoiceParam(const ParamSet *paramSet, const std::string &name, ParamTypeEnum type, OfxParamHandle handle)
    : ValueParam(paramSet, name, type, handle)
  {
    assert(type == eChoiceParam || type == eStrChoiceParam);
  }

  /// Posts msg as a kOfxMessageLog message ("Log messages are written out to a log and not to the
  /// end user", ofxMessage.h) through the message suite, on effect's handle, or a NULL handle if
  /// there is no effect (the handle "may be NULL"). Best effort: nothing on a host without the
  /// message suite, and the reply (kOfxStatReplyDefault, an error) is ignored.
  static void postLogMessage(const ImageEffect *effect, const std::string &msg)
  {
    const OfxMessageSuiteV1 *suite = Private::gMessageSuite;
    if (!suite || !suite->message) {
      return;
    }
    // a "%s" format, so that a '%' in msg is written as is
    (void)suite->message(effect ? effect->getHandle() : NULL, kOfxMessageLog, "", "%s", msg.c_str());
  }

  /// the index of value in kOfxParamPropChoiceEnum, or -1
  static int findChoiceEnum(const PropertySet &props, const std::string &value)
  {
    const int n = props.propGetDimension(kOfxParamPropChoiceEnum);
    for (int i = 0; i < n; ++i) {
      if (props.propGetString(kOfxParamPropChoiceEnum, i) == value) {
        return i;
      }
    }
    return -1;
  }

  int ChoiceParam::indexOfValue(const char *value) const
  {
    const std::string v = value ? value : ""; // a host may return NULL, read as "" (as StringParam does)
    const int index = findChoiceEnum(_paramProps, v);
    if (index >= 0) {
      return index;
    }
    // "it is recommended that the host use the default value in that case" (OFX 1.5, String-Valued
    // Choice Parameters): so does the plug-in, if the host doesn't
    int def;
    getDefault(def);
    if (!_warnedValue.exchange(true)) { // once per param instance
      const std::string msg = "StrChoice param '" + getName() + "': its value \"" + v +
                              "\" is none of its enums, read as option " + std::to_string(def) + " (the default)";
      OFX::Log::warning(true, "%s", msg.c_str()); // the OFX log, in DEBUG builds
      postLogMessage(dynamic_cast<const ImageEffect *>(_paramSet), msg); // the host's log, in all builds
    }
    return def;
  }

  std::string ChoiceParam::enumOfIndex(int index) const
  {
    if (index < 0 || index >= _paramProps.propGetDimension(kOfxParamPropChoiceEnum)) {
      throwSuiteStatusException(kOfxStatErrValue);
    }
    return _paramProps.propGetString(kOfxParamPropChoiceEnum, index);
  }

  void ChoiceParam::throwIfStrChoice(const char *what) const
  {
    if (isStrChoice()) {
      throw std::logic_error("StrChoice param '" + getName() + "': " + what + "() after describe "
                             "(the options of defineChoiceParamByID() are fixed: use defineChoiceParam())");
    }
  }

  /** @brief set the default value */
  void ChoiceParam::setDefault(int v)
  {
    if (isStrChoice()) {
      _paramProps.propSetString(kOfxParamPropDefault, enumOfIndex(v));
      return;
    }
    _paramProps.propSetInt(kOfxParamPropDefault, v);
  }

  /** @brief get the default value */
  void ChoiceParam::getDefault(int &v) const
  {
    if (isStrChoice()) {
      // a default that is none of the enums: "If no default value is set by the plugin, the host
      // should use the first defined option (index 0)"
      v = std::max(0, findChoiceEnum(_paramProps, _paramProps.propGetString(kOfxParamPropDefault)));
      return;
    }
    v = _paramProps.propGetInt(kOfxParamPropDefault);
  }

  /** @brief get value */
  void ChoiceParam::getValue(int &v) const
  {
    if (isStrChoice()) {
      char *cStr = nullptr;
      OfxStatus stat = OFX::Private::gParamSuite->paramGetValue(_paramHandle, &cStr);
      throwSuiteStatusException(stat);
      v = indexOfValue(cStr);
      return;
    }
    OfxStatus stat = OFX::Private::gParamSuite->paramGetValue(_paramHandle, &v);
    throwSuiteStatusException(stat);
  }

  /** @brief get the value at a time */
  void ChoiceParam::getValueAtTime(double t, int &v) const
  {
#  ifndef NDEBUG
    if ( OFX::IsNaN(t) ) {
      throwSuiteStatusException(kOfxStatErrValue);
    }
#  endif
    if (isStrChoice()) {
      char *cStr = nullptr;
      OfxStatus stat = OFX::Private::gParamSuite->paramGetValueAtTime(_paramHandle, t, &cStr);
      throwSuiteStatusException(stat);
      v = indexOfValue(cStr);
      return;
    }
    OfxStatus stat = OFX::Private::gParamSuite->paramGetValueAtTime(_paramHandle, t, &v);
    throwSuiteStatusException(stat);
  }

  /** @brief set value */
  void ChoiceParam::setValue(int v)
  {
    if (isStrChoice()) {
      const std::string e = enumOfIndex(v);
      OfxStatus stat = OFX::Private::gParamSuite->paramSetValue(_paramHandle, e.c_str());
      throwSuiteStatusException(stat);
      return;
    }
    OfxStatus stat = OFX::Private::gParamSuite->paramSetValue(_paramHandle, v);
    throwSuiteStatusException(stat);
  }

  /** @brief set the value at a time, implicitly adds a keyframe */
  void ChoiceParam::setValueAtTime(double t, int v)
  {
    if(!OFX::Private::gParamSuite->paramSetValueAtTime) throwHostMissingSuiteException("paramSetValueAtTime");
    if (isStrChoice()) {
      const std::string e = enumOfIndex(v);
      OfxStatus stat = OFX::Private::gParamSuite->paramSetValueAtTime(_paramHandle, t, e.c_str());
      throwSuiteStatusException(stat);
      return;
    }
    OfxStatus stat = OFX::Private::gParamSuite->paramSetValueAtTime(_paramHandle, t, v);
    throwSuiteStatusException(stat);
  }

  /** @brief how many options do we have */
  int ChoiceParam::getNOptions(void) const
  {
    int nCurrentValues = _paramProps.propGetDimension(kOfxParamPropChoiceOption);
    return nCurrentValues;
  }

  /** @brief get the option value */
  void ChoiceParam::getOption(int ix, std::string &v) const
  {
    v = _paramProps.propGetString(kOfxParamPropChoiceOption, ix);
  }

#ifdef OFX_EXTENSIONS_NATRON
  void ChoiceParam::setEnum(int item, const std::string &name)
  {
    throwIfStrChoice("setEnum");
    _paramProps.propSetString(kOfxParamPropChoiceEnum, name, item, false);
  }
#endif

  /** @brief get the option enum */
  void ChoiceParam::getEnum(int ix, std::string &name) const
  {
    name = _paramProps.propGetString(kOfxParamPropChoiceEnum, ix, false);
  }

  void ChoiceParam::getOptions(std::vector<std::string>* options, std::vector<std::string>* optionsHints, std::vector<std::string>* optionsNames) const
  {
    _paramProps.propGetStringN(kOfxParamPropChoiceOption, options);
#ifdef OFX_EXTENSIONS_TUTTLE
    if (optionsHints) {
      _paramProps.propGetStringN(kOfxParamPropChoiceLabelOption, optionsHints, false);
    }
#else
    unused(optionsHints);
#endif
    if (optionsNames) {
      // (kOfxParamPropChoiceEnum: a StrChoice param's, or a Choice param's with the Natron extension)
      _paramProps.propGetStringN(kOfxParamPropChoiceEnum, optionsNames, false);
    }
  }

  /** @brief add another option */
  void ChoiceParam::appendOption(const std::string &optionLabel, const std::string& optionHint, const std::string& optionEnum)
  {
    appendOption(optionLabel, optionHint, optionEnum, INT_MIN);
  }

  void ChoiceParam::appendOption(const std::string &optionLabel, const std::string& optionHint, const std::string& optionEnum, int order)
  {
    throwIfStrChoice("appendOption");
    int nCurrentValues = _paramProps.propGetDimension(kOfxParamPropChoiceOption);
    if(!optionHint.empty()) {
#ifdef OFX_EXTENSIONS_TUTTLE
      // Choice label is an ofx extension. If the host doesn't support it,
      // we put this information into the parameter hint.
      // from https://github.com/tuttleofx/TuttleOFX/commit/ae6e14e99f62b5efa89e4de4a3bc33129ac6afd0
      try {
        // this property is an optional extension.
         _paramProps.propSetString(kOfxParamPropChoiceLabelOption, optionHint, nCurrentValues);
      } catch (const std::exception&)
#endif
      {
        // If the kOfxParamPropChoiceLabelOption doesn't exist, we put that information into the Hint.
        // It's better than nothing...
        std::string hint = _paramProps.propGetString(kOfxParamPropHint, false);
        if(!hint.empty()) {
          hint += "\n";
          if( nCurrentValues == 0 ) {
            hint += "\n";
          }
        }
        hint += optionLabel + ": " + optionHint;
        _paramProps.propSetString(kOfxParamPropHint, hint, false);
      }
    }
#ifdef OFX_EXTENSIONS_NATRON
    if (_paramProps.propExists(kOfxParamPropChoiceEnum)) {
      _paramProps.propSetString(kOfxParamPropChoiceEnum, optionID(optionLabel, optionEnum), nCurrentValues);
    }
#else
    unused(optionEnum);
#endif
    _paramProps.propSetString(kOfxParamPropChoiceOption, optionLabel, nCurrentValues);
    setChoiceOrder(_paramProps, nCurrentValues, order);
  }

  /** @brief set the string of a specific option */
  void ChoiceParam::setOption(int item, const std::string &str)
  {
    // (a label: "instance (read/write)", also on a StrChoice param, whose IDs don't change)
    _paramProps.propSetString(kOfxParamPropChoiceOption, str, item);
  }

  /** @brief set to the default value */
  void ChoiceParam::resetOptions(const std::vector<std::string>& newEntries,
                                 const std::vector<std::string>& newEntriesHint,
                                 const std::vector<std::string>& newEntriesEnum)
  {
    throwIfStrChoice("resetOptions");
    // the new entries have no UI order
    resetChoiceOrder(_paramProps);
    assert(newEntries.size() == newEntriesHint.size() || newEntriesHint.empty());
    assert(newEntries.size() == newEntriesEnum.size() || newEntriesEnum.empty());

    if ((newEntries.size() != newEntriesHint.size() && !newEntriesHint.empty()) ||
        (newEntries.size() != newEntriesEnum.size() && !newEntriesEnum.empty())) {
      // Invalid parameters or empty newEntries, reset the property
#ifdef OFX_EXTENSIONS_TUTTLE
      if (_paramProps.propGetDimension(kOfxParamPropChoiceLabelOption, false) > 0) {
        _paramProps.propReset(kOfxParamPropChoiceLabelOption);
      }
#endif
#ifdef OFX_EXTENSIONS_NATRON
      if (_paramProps.propGetDimension(kOfxParamPropChoiceEnum, false) > 0) {
        _paramProps.propReset(kOfxParamPropChoiceEnum);
      }
#endif
      _paramProps.propReset(kOfxParamPropChoiceOption);
    } else {
      // Set the new entries
#ifdef OFX_EXTENSIONS_TUTTLE
      if (_paramProps.propExists(kOfxParamPropChoiceLabelOption)) {
        if (!newEntriesHint.empty()) {
          _paramProps.propSetStringN(kOfxParamPropChoiceLabelOption, newEntriesHint, false);
        } else {
          _paramProps.propReset(kOfxParamPropChoiceLabelOption);
        }
      }
#endif
#ifdef OFX_EXTENSIONS_NATRON
      if (_paramProps.propExists(kOfxParamPropChoiceEnum)) {
        if (!newEntriesEnum.empty()) {
          _paramProps.propSetStringN(kOfxParamPropChoiceEnum, newEntriesEnum, false);
        } else {
          _paramProps.propReset(kOfxParamPropChoiceEnum);
        }
      }
#endif
      _paramProps.propSetStringN(kOfxParamPropChoiceOption, newEntries);

    }
  }

  /** @brief delete all keys and set to default value */
  void ChoiceParam::resetToDefault()
  {
    deleteAllKeys();
    int v;
    getDefault(v);
    setValue(v);
  }

#ifdef OFX_EXTENSIONS_NATRON
    /** @brief whether the menu should be cascading, and each option contains a slash-separated path to the item, defaults to false. */
    bool ChoiceParam::getIsCascading() const
    {
        bool v = _paramProps.propGetInt(kNatronOfxParamPropChoiceCascading, false) != 0;
        return v;
    }

#endif

  ////////////////////////////////////////////////////////////////////////////////
  // Wraps up a string choice param */

  /** @brief hidden constructor */
  StrChoiceParam::StrChoiceParam(const ParamSet* p_ParamSet, const std::string& p_Name, OfxParamHandle p_Handle)
      : StringParam(p_ParamSet, p_Name, eStrChoiceParam, p_Handle) // validated as a StrChoice param, not as a String param
  {
  }

  /** @brief how many options do we have */
  int StrChoiceParam::getNOptions() const
  {
      const int numOptions = _paramProps.propGetDimension(kOfxParamPropChoiceOption);
      assert(numOptions == _paramProps.propGetDimension(kOfxParamPropChoiceEnum));

      return numOptions;
  }

  /** @brief add another option */
  void StrChoiceParam::appendOption(const std::string& p_Enum, const std::string& p_Option, int order)
  {
      const int numOptions = _paramProps.propGetDimension(kOfxParamPropChoiceOption);
      assert(numOptions == _paramProps.propGetDimension(kOfxParamPropChoiceEnum));

      _paramProps.propSetString(kOfxParamPropChoiceEnum, p_Enum, numOptions);
      _paramProps.propSetString(kOfxParamPropChoiceOption, p_Option, numOptions);
      setChoiceOrder(_paramProps, numOptions, order);
  }

  /** @brief set the string of a specific option */
  void StrChoiceParam::setOption(const std::string& p_Index, const std::string& p_Option)
  {
      const int numOptions = _paramProps.propGetDimension(kOfxParamPropChoiceOption);
      assert(numOptions == _paramProps.propGetDimension(kOfxParamPropChoiceEnum));

      for (int i = 0; i < numOptions; ++i)
      {
          const std::string& enumStr = _paramProps.propGetString(kOfxParamPropChoiceEnum, i);
          if (enumStr == p_Index)
          {
              _paramProps.propSetString(kOfxParamPropChoiceOption, p_Option, i);

              return;
          }
      }

      throwSuiteStatusException(kOfxStatErrBadIndex);
  }

  /** @brief get the option value */
  void StrChoiceParam::getOption(const std::string& p_Index, std::string& p_Option) const
  {
      const int numOptions = _paramProps.propGetDimension(kOfxParamPropChoiceOption);
      assert(numOptions == _paramProps.propGetDimension(kOfxParamPropChoiceEnum));

      for (int i = 0; i < numOptions; ++i)
      {
          const std::string& enumStr = _paramProps.propGetString(kOfxParamPropChoiceEnum, i);
          if (enumStr == p_Index)
          {
              p_Option = _paramProps.propGetString(kOfxParamPropChoiceOption, i);

              return;
          }
      }

      throwSuiteStatusException(kOfxStatErrBadIndex);
  }

  /** @brief set to the default value */
  void StrChoiceParam::resetOptions()
  {
      _paramProps.propReset(kOfxParamPropChoiceEnum);
      _paramProps.propReset(kOfxParamPropChoiceOption);
      resetChoiceOrder(_paramProps);
  }

  ////////////////////////////////////////////////////////////////////////////////
  // Wraps up a custom param */

  /** @brief hidden constructor */
  CustomParam::CustomParam(const ParamSet *paramSet, const std::string &name, OfxParamHandle handle)
    : ValueParam(paramSet, name, eCustomParam, handle)
  {
  }

  /** @brief set the default value */
  void CustomParam::setDefault(const std::string &v)
  {
    _paramProps.propSetString(kOfxParamPropDefault, v);
  }

  /** @brief get the default value */
  void CustomParam::getDefault(std::string &v) const
  {    
    v = _paramProps.propGetString(kOfxParamPropDefault);
  }

  /** @brief get value */
  void CustomParam::getValue(std::string &v) const
  {
    char *cStr = nullptr;
    OfxStatus stat = OFX::Private::gParamSuite->paramGetValue(_paramHandle, &cStr);
    throwSuiteStatusException(stat);
    // a host may return NULL, read as "" (as propGetString does)
    v = cStr ? cStr : "";
  }

  /** @brief get the value at a time */
  void CustomParam::getValueAtTime(double t, std::string &v) const
  {
#  ifndef NDEBUG
    if ( OFX::IsNaN(t) ) {
      throwSuiteStatusException(kOfxStatErrValue);
    }
#  endif
    char *cStr = nullptr;
    OfxStatus stat = OFX::Private::gParamSuite->paramGetValueAtTime(_paramHandle, t, &cStr);
    throwSuiteStatusException(stat);
    // a host may return NULL, read as "" (as propGetString does)
    v = cStr ? cStr : "";
  }

  /** @brief set value */
  void CustomParam::setValue(const std::string &v)
  {
    OfxStatus stat = OFX::Private::gParamSuite->paramSetValue(_paramHandle, v.c_str());
    throwSuiteStatusException(stat);
  }

  /** @brief set value */
  void CustomParam::setValue(const char* str)
  {
    OfxStatus stat = OFX::Private::gParamSuite->paramSetValue(_paramHandle, str);
    throwSuiteStatusException(stat);
  }

  /** @brief set the value at a time, implicitly adds a keyframe */
  void CustomParam::setValueAtTime(double t, const std::string &v)
  {
#  ifndef NDEBUG
    if ( OFX::IsNaN(t) ) {
      throwSuiteStatusException(kOfxStatErrValue);
    }
#  endif
    if(!OFX::Private::gParamSuite->paramSetValueAtTime) throwHostMissingSuiteException("paramSetValueAtTime");
    OfxStatus stat = OFX::Private::gParamSuite->paramSetValueAtTime(_paramHandle, t, v.c_str());
    throwSuiteStatusException(stat);
  }

  /** @brief delete all keys and set to default value */
  void CustomParam::resetToDefault()
  {
    deleteAllKeys();
    std::string v;
    getDefault(v);
    setValue(v);
  }

  ////////////////////////////////////////////////////////////////////////////////
  // Wraps up a Bytes param (OFX 1.5)

  /** @brief hidden constructor */
  BytesParam::BytesParam(const ParamSet *paramSet, const std::string &name, OfxParamHandle handle)
    : ValueParam(paramSet, name, eBytesParam, handle)
  {
  }

  static void copyBytes(const OfxBytes &bytes, std::vector<unsigned char> &v)
  {
    if (bytes.data && bytes.length > 0) {
      v.assign(bytes.data, bytes.data + bytes.length);
    } else {
      v.clear();
    }
  }

  /** @brief get the default value */
  void BytesParam::getDefault(std::vector<unsigned char> &v) const
  {
    const OfxBytes *def = (const OfxBytes *)_paramProps.propGetPointer(kOfxParamPropDefault, false);
    if (def) {
      copyBytes(*def, v);
    } else {
      v.clear();
    }
  }

  /** @brief get value */
  void BytesParam::getValue(std::vector<unsigned char> &v) const
  {
    OfxBytes bytes;
    bytes.data = NULL;
    bytes.length = 0;
    OfxStatus stat = OFX::Private::gParamSuite->paramGetValue(_paramHandle, &bytes);
    throwSuiteStatusException(stat);
    copyBytes(bytes, v);
  }

  /** @brief get the value at a time */
  void BytesParam::getValueAtTime(double t, std::vector<unsigned char> &v) const
  {
#  ifndef NDEBUG
    if ( OFX::IsNaN(t) ) {
      throwSuiteStatusException(kOfxStatErrValue);
    }
#  endif
    OfxBytes bytes;
    bytes.data = NULL;
    bytes.length = 0;
    OfxStatus stat = OFX::Private::gParamSuite->paramGetValueAtTime(_paramHandle, t, &bytes);
    throwSuiteStatusException(stat);
    copyBytes(bytes, v);
  }

  /** @brief set value */
  void BytesParam::setValue(const void *data, size_t length)
  {
    OfxBytes bytes;
    bytes.data = (const unsigned char *)data;
    bytes.length = data ? length : 0;
    OfxStatus stat = OFX::Private::gParamSuite->paramSetValue(_paramHandle, &bytes);
    throwSuiteStatusException(stat);
  }

  /** @brief set value */
  void BytesParam::setValue(const std::vector<unsigned char> &v)
  {
    setValue(v.empty() ? NULL : &v[0], v.size());
  }

  /** @brief set the value at a time, implicitly adds a keyframe */
  void BytesParam::setValueAtTime(double t, const void *data, size_t length)
  {
#  ifndef NDEBUG
    if ( OFX::IsNaN(t) ) {
      throwSuiteStatusException(kOfxStatErrValue);
    }
#  endif
    if(!OFX::Private::gParamSuite->paramSetValueAtTime) throwHostMissingSuiteException("paramSetValueAtTime");
    OfxBytes bytes;
    bytes.data = (const unsigned char *)data;
    bytes.length = data ? length : 0;
    OfxStatus stat = OFX::Private::gParamSuite->paramSetValueAtTime(_paramHandle, t, &bytes);
    throwSuiteStatusException(stat);
  }

  /** @brief set the value at a time, implicitly adds a keyframe */
  void BytesParam::setValueAtTime(double t, const std::vector<unsigned char> &v)
  {
    setValueAtTime(t, v.empty() ? NULL : &v[0], v.size());
  }

  /** @brief delete all keys and set to default value */
  void BytesParam::resetToDefault()
  {
    deleteAllKeys();
    std::vector<unsigned char> v;
    getDefault(v);
    setValue(v);
  }

  ////////////////////////////////////////////////////////////////////////////////
  // Wraps up a group param
  /** @brief hidden constructor */
  GroupParam::GroupParam(const ParamSet *paramSet, const std::string &name, OfxParamHandle handle)
    : Param(paramSet, name, eGroupParam, handle)
  {
  }

  /** @brief whether the group is open or closed in a hierarchical layout */
  bool GroupParam::getIsOpen() const
  {
    bool v = _paramProps.propGetInt(kOfxParamPropGroupOpen, false) != 0; // introduced in OFX 1.2
    return v;
  }

  /** @brief whether the group is open or closed in a hierarchical layout, defaults to true */
  void GroupParam::setOpen(const bool v)
  {
    _paramProps.propSetInt(kOfxParamPropGroupOpen, v, false); // introduced in OFX 1.2
  }

  ////////////////////////////////////////////////////////////////////////////////
  // Wraps up a page param

  /** @brief hidden constructor */
  PageParam::PageParam(const ParamSet *paramSet, const std::string &name, OfxParamHandle handle)
    : Param(paramSet, name, ePageParam, handle)
  {
  }

  ////////////////////////////////////////////////////////////////////////////////
  // Wraps up a PushButton param

  /** @brief hidden constructor */
  PushButtonParam::PushButtonParam(const ParamSet *paramSet, const std::string &name, OfxParamHandle handle)
    : Param(paramSet, name, ePushButtonParam, handle)
  {
  }

  ////////////////////////////////////////////////////////////////////////////////
  // Wraps up a Parametric param

  /** @brief hidden constructor */
  ParametricParam::ParametricParam(const ParamSet* paramSet, const std::string &name, OfxParamHandle handle)
      : Param(paramSet, name, eParametricParam, handle)
  {}

  void ParametricParam::getRange(double &min, double &max) const
  {
    double r[2] = {0., 0.};
    _paramProps.propGetDoubleN(kOfxParamPropParametricRange, r, 2);
    min = r[0];
    max = r[1];
  }

  /** @brief set the hard min/max range, default is -DBL_MAX, DBL_MAX */
  void ParametricParam::setDimensionRange(int curveIndex, double min, double max)
  {
    // don't throw: the OFX 1.4 spec is not clear wether these properties exist
    _paramProps.propSetDouble(kOfxParamPropMin, min, curveIndex, false);
    _paramProps.propSetDouble(kOfxParamPropMax, max, curveIndex, false);
  }

  /** @brief set the display min and max, default is to be the same as the range param */
  void ParametricParam::setDimensionDisplayRange(int curveIndex, double min, double max)
  {
    // don't throw: the OFX 1.4 spec is not clear wether these properties exist
    _paramProps.propSetDouble(kOfxParamPropDisplayMin, min, curveIndex, false);
    _paramProps.propSetDouble(kOfxParamPropDisplayMax, max, curveIndex, false);
  }

  /** @brief get the hard min/max range, default is -DBL_MAX, DBL_MAX */
  void ParametricParam::getDimensionRange(int curveIndex, double &min, double &max) const
  {
    min = _paramProps.propGetDouble(kOfxParamPropMin, curveIndex, false);
    max = _paramProps.propGetDouble(kOfxParamPropMax, curveIndex, false);
  }

  /** @brief get the display min and max, default is to be the same as the range param */
  void ParametricParam::getDimensionDisplayRange(int curveIndex, double &min, double &max) const
  {
    min = _paramProps.propGetDouble(kOfxParamPropDisplayMin, curveIndex, false);
    max = _paramProps.propGetDouble(kOfxParamPropDisplayMax, curveIndex, false);
  }

  /** @brief Evaluates a parametric parameter

      \arg curveIndex            which dimension to evaluate
      \arg time                  the time to evaluate to the parametric param at
      \arg parametricPosition    the position to evaluate the parametric param at

      @returns the double value is returned
  */
  double ParametricParam::getValue(const int curveIndex,
                                    const OfxTime time,
                                    const double parametricPosition) const
  {
#  ifndef NDEBUG
    if ( OFX::IsNaN(time) ) {
      throwSuiteStatusException(kOfxStatErrValue);
    }
#  endif
    double returnValue = 0.0;
    if (!OFX::Private::gParametricParameterSuite) {
      throwHostMissingSuiteException(kOfxParametricParameterSuite);
    }
    OfxStatus stat = OFX::Private::gParametricParameterSuite->parametricParamGetValue(_paramHandle,
                                                                                       curveIndex,
                                                                                       time,
                                                                                       parametricPosition,
                                                                                       &returnValue);
    throwSuiteStatusException(stat);
    return returnValue;
  }

  /** @brief Returns the number of control points in the parametric param.

      \arg curveIndex            which dimension to check
      \arg time                  the time to check

      @returns the integer value is returned
  */
  int ParametricParam::getNControlPoints(const int curveIndex,
                                          const OfxTime time) const
  {
#  ifndef NDEBUG
    if ( OFX::IsNaN(time) ) {
      throwSuiteStatusException(kOfxStatErrValue);
    }
#  endif
    int returnValue = 0;
    if (!OFX::Private::gParametricParameterSuite) {
      throwHostMissingSuiteException(kOfxParametricParameterSuite);
    }
    OfxStatus stat = OFX::Private::gParametricParameterSuite->parametricParamGetNControlPoints(_paramHandle,
                                                                                                curveIndex,
                                                                                                time,
                                                                                                &returnValue);
    throwSuiteStatusException(stat);
    return returnValue;
  }

  /** @brief Returns the key/value pair of the nth control point.

      \arg curveIndex            which dimension to check
      \arg time                  the time to check
      \arg nthCtl                the nth control point to get the value of

      @returns a pair with key and value
  */
  std::pair<double, double> ParametricParam::getNthControlPoint(const int curveIndex,
                                                                const OfxTime time,
                                                                const int nthCtl) const
  {
#  ifndef NDEBUG
    if ( OFX::IsNaN(time) ) {
      throwSuiteStatusException(kOfxStatErrValue);
    }
#  endif
    std::pair<double, double> returnValue;
    if (!OFX::Private::gParametricParameterSuite) {
      throwHostMissingSuiteException(kOfxParametricParameterSuite);
    }
    OfxStatus stat = OFX::Private::gParametricParameterSuite->parametricParamGetNthControlPoint(_paramHandle,
                                                                                                 curveIndex,
                                                                                                 time,
                                                                                                 nthCtl,
                                                                                                 &returnValue.first,
                                                                                                 &returnValue.second);
    throwSuiteStatusException(stat);
    return returnValue;
  }

  /** @brief Modifies an existing control point on a curve

      \arg curveIndex            which dimension to set
      \arg time                  the time to set the value at
      \arg nthCtl                the control point to modify
      \arg key                   key of the control point
      \arg value                 value of the control point
      \arg addAnimationKey       if the param is an animatable, setting this to true will
      force an animation keyframe to be set as well as a curve key,
      otherwise if false, a key will only be added if the curve is already
      animating.

      @returns
      - ::kOfxStatOK            - all was fine
      - ::kOfxStatErrBadHandle  - if the paramter handle was invalid
      - ::kOfxStatErrUnknown    - if the type is unknown

      This modifies an existing control point. Note that by changing key, the order of the
      control point may be modified (as you may move it before or after anther point). So be
      careful when iterating over a curves control points and you change a key.
  */
  void ParametricParam::setNthControlPoints(const int curveIndex,
                                             const OfxTime time,
                                             const int nthCtl,
                                             const double key,
                                             const double value,
                                             const bool addAnimationKey)
  {
#  ifndef NDEBUG
    if ( OFX::IsNaN(time) ) {
      throwSuiteStatusException(kOfxStatErrValue);
    }
#  endif
    if (!OFX::Private::gParametricParameterSuite) {
      throwHostMissingSuiteException(kOfxParametricParameterSuite);
    }
    OfxStatus stat = OFX::Private::gParametricParameterSuite->parametricParamSetNthControlPoint(_paramHandle,
                                                                                                 curveIndex,
                                                                                                 time,
                                                                                                 nthCtl,
                                                                                                 key,
                                                                                                 value,
                                                                                                 addAnimationKey);
    throwSuiteStatusException(stat);
  }

  void ParametricParam::setNthControlPoints(const int curveIndex,
                                             const OfxTime time,
                                             const int nthCtl,
                                             const std::pair<double, double> ctrlPoint,
                                             const bool addAnimationKey)
  {
#  ifndef NDEBUG
    if ( OFX::IsNaN(time) ) {
      throwSuiteStatusException(kOfxStatErrValue);
    }
#  endif
    setNthControlPoints(curveIndex,
                         time,
                         nthCtl,
                         ctrlPoint.first,
                         ctrlPoint.second,
                         addAnimationKey);
  }

  /** @brief Adds a control point to the curve.

      \arg curveIndex            which dimension to set
      \arg time                  the time to set the value at
      \arg key                   key of the control point
      \arg value                 value of the control point
      \arg addAnimationKey       if the param is an animatable, setting this to true will
      force an animation keyframe to be set as well as a curve key,
      otherwise if false, a key will only be added if the curve is already
      animating.

      This will add a new control point to the given dimension of a parametric parameter. If a key exists
      sufficiently close to 'key', then it will be set to the indicated control point.
  */
  void ParametricParam::addControlPoint(const int curveIndex,
                                         const OfxTime time,
                                         const double key,
                                         const double value,
                                         const bool addAnimationKey)
  {
#  ifndef NDEBUG
    if ( OFX::IsNaN(time) ) {
      throwSuiteStatusException(kOfxStatErrValue);
    }
#  endif
    if (!OFX::Private::gParametricParameterSuite) {
      throwHostMissingSuiteException(kOfxParametricParameterSuite);
    }
    OfxStatus stat = OFX::Private::gParametricParameterSuite->parametricParamAddControlPoint(_paramHandle, curveIndex, time, key, value, addAnimationKey);
    throwSuiteStatusException(stat);
  }

  /** @brief Deletes the nth control point from a parametric param.

      \arg curveIndex            which dimension to delete
      \arg nthCtl                the control point to delete
  */
  void ParametricParam::deleteControlPoint(const int curveIndex,
                                            const int nthCtl)
  {
    if (!OFX::Private::gParametricParameterSuite) {
      throwHostMissingSuiteException(kOfxParametricParameterSuite);
    }
    OfxStatus stat = OFX::Private::gParametricParameterSuite->parametricParamDeleteControlPoint(_paramHandle, curveIndex, nthCtl);
    throwSuiteStatusException(stat);
  }

  /** @brief Delete all curve control points on the given param.

      \arg curveIndex            which dimension to clear
  */
  void ParametricParam::deleteControlPoint(const int curveIndex)
  {
    if (!OFX::Private::gParametricParameterSuite) {
      throwHostMissingSuiteException(kOfxParametricParameterSuite);
    }
    OfxStatus stat = OFX::Private::gParametricParameterSuite->parametricParamDeleteAllControlPoints(_paramHandle, curveIndex);
    throwSuiteStatusException(stat);
  }

  ////////////////////////////////////////////////////////////////////////////////
  //  for a set of parameters
  /** @brief hidden ctor */
  ParamSet::ParamSet(void)
    : _paramSetHandle(NULL)
  {
  }

  /** @brief set the param set handle */
  void
    ParamSet::setParamSetHandle(OfxParamSetHandle h)
  {
    // set me handle
    _paramSetHandle = h;

    if(h) {
      // fetch me props
      OfxPropertySetHandle props;
      OfxStatus stat = OFX::Private::gParamSuite->paramSetGetPropertySet(h, &props);
      _paramSetProps.propSetHandle(props);
      throwSuiteStatusException(stat);
    }
    else {
      _paramSetProps.propSetHandle(NULL);
    }
  }

  /** @brief dtor */
  ParamSet::~ParamSet()
  {
    // delete any descriptor we may have constructed
    std::map<std::string, Param *>::iterator iter;
    for(iter = _fetchedParams.begin(); iter != _fetchedParams.end(); ++iter) {
      if(iter->second) {
        delete iter->second;
        iter->second = NULL;
      }
    }
  }

  /** @brief calls the raw OFX routine to fetch a param */
  void ParamSet::fetchRawParam(const std::string &name, ParamTypeEnum paramType, OfxParamHandle &handle) const
  {
    OfxPropertySetHandle propHandle;

    OfxStatus stat = OFX::Private::gParamSuite->paramGetHandle(_paramSetHandle, name.c_str(), &handle, &propHandle);
    throwSuiteStatusException(stat);

    PropertySet props(propHandle);

    // make sure it is of our type
    std::string paramTypeStr = props.propGetString(kOfxParamPropType);
    if(paramTypeStr != mapParamTypeEnumToString(paramType)) {
      std::string msg = std::string("Parameter \"") + name + std::string("\" exists but has type ") + paramTypeStr + std::string(" instead of ") + mapParamTypeEnumToString(paramType);
      throw OFX::Exception::TypeRequest(msg.c_str());
    }
  }

  ParamTypeEnum ParamSet::getParamType(const std::string& name) const
  {
    OfxPropertySetHandle propHandle;
    OfxParamHandle handle;
    OfxStatus stat = OFX::Private::gParamSuite->paramGetHandle(_paramSetHandle, name.c_str(), &handle, &propHandle);
    throwSuiteStatusException(stat);
    PropertySet props(propHandle);
    // make sure it is of our type
    std::string paramTypeStr = props.propGetString(kOfxParamPropType);
    return mapParamTypeStringToEnum(paramTypeStr.c_str());
  }

  bool ParamSet::paramExists(const std::string& name) const
  {
    OfxParamHandle handle;
    OfxPropertySetHandle propHandle;
    OfxStatus stat = OFX::Private::gParamSuite->paramGetHandle(_paramSetHandle, name.c_str(), &handle, &propHandle);
    if(stat!=kOfxStatOK)
      return false;
    return true;
  }

  Param* ParamSet::getParam(const std::string& name) const
  {
    // a param already fetched, whatever its class (a StrChoice param fetched as a ChoiceParam)
    if (Param *param = findPreviouslyFetchedParam(name)) {
      return param;
    }
    OfxParamHandle handle;
    OfxPropertySetHandle propHandle;
    OfxStatus stat = OFX::Private::gParamSuite->paramGetHandle(_paramSetHandle, name.c_str(), &handle, &propHandle);
    throwSuiteStatusException(stat);

    PropertySet props(propHandle);

    // make sure it is of our type
    std::string paramTypeStr = props.propGetString(kOfxParamPropType);
    ParamTypeEnum t = mapParamTypeStringToEnum(paramTypeStr.c_str());
    switch(t) 
    {
    case eStringParam :
      {
        StringParam* ptr = 0;
        fetchParam(name, t, ptr);
        return ptr;
      }
    case eIntParam :           
      {
        IntParam* ptr = 0;
        fetchParam(name, t, ptr);
        return ptr;
      }
    case eInt2DParam : 
      {
        Int2DParam* ptr = 0;
        fetchParam(name, t, ptr);
        return ptr;
      }
    case eInt3DParam :
      {
        Int3DParam* ptr = 0;
        fetchParam(name, t, ptr);
        return ptr;
      }
    case eDoubleParam : 
      {
        DoubleParam* ptr = 0;
        fetchParam(name, t, ptr);
        return ptr;
      }
    case eDouble2DParam : 
      {
        Double2DParam* ptr = 0;
        fetchParam(name, t, ptr);
        return ptr;
      }
    case eDouble3DParam : 
      {
        Double3DParam* ptr = 0;
        fetchParam(name, t, ptr);
        return ptr;
      }
    case eRGBParam : 
      {
        RGBParam* ptr = 0;
        fetchParam(name, t, ptr);
        return ptr;
      }
    case eRGBAParam : 
      {
        RGBAParam* ptr = 0;
        fetchParam(name, t, ptr);
        return ptr;
      }
    case eBooleanParam : 
      {
        BooleanParam* ptr = 0;
        fetchParam(name, t, ptr);
        return ptr;
      }
    case eChoiceParam :           
      {
        ChoiceParam* ptr = 0;
        fetchParam(name, t, ptr);
        return ptr;
      }
    case eStrChoiceParam :
      {
        StrChoiceParam* ptr = 0;
        fetchParam(name, t, ptr);
        return ptr;
      }
    case eCustomParam : 
      {
        CustomParam* ptr = 0;
        fetchParam(name, t, ptr);
        return ptr;
      }
    case eGroupParam :
      {
        GroupParam* ptr = 0;
        fetchParam(name, t, ptr);
        return ptr;
      }
    case ePageParam : 
      {
        PageParam* ptr = 0;
        fetchParam(name, t, ptr);
        return ptr;
      }
    case ePushButtonParam : 
      {
        PushButtonParam* ptr = 0;
        fetchParam(name, t, ptr);
        return ptr;
      }
    case eParametricParam : 
      {
        ParametricParam* ptr = 0;
        fetchParam(name, t, ptr);
        return ptr;
      }
    case eBytesParam :
      {
        BytesParam* ptr = 0;
        fetchParam(name, t, ptr);
        return ptr;
      }
#ifdef OFX_EXTENSIONS_NUKE
    case eViewChooserParam :
      {
        ViewChooserParam* ptr = 0;
        fetchParam(name, t, ptr);
        return ptr;
      }
    case eViewPairParam :
      {
        ViewPairParam* ptr = 0;
        fetchParam(name, t, ptr);
        return ptr;
      }
#endif
    default:
      assert(false);
    }
    return 0;
  }

  /** @brief if a param has been fetched in this set, go find it */
  Param *
    ParamSet::findPreviouslyFetchedParam(const std::string &name) const
  {
    // search
    std::map<std::string, Param *>::const_iterator search;
    search = _fetchedParams.find(name);
    if(search == _fetchedParams.end())
      return NULL;
    return search->second;
  }

  /** @brief Fetch an integer param */
  IntParam * 
    ParamSet::fetchIntParam(const std::string &name) const
  { 
    IntParam *param = NULL;
    fetchParam(name, eIntParam, param);
    return param;
  }

  /** @brief Fetch a 2D integer param */
  Int2DParam *ParamSet::fetchInt2DParam(const std::string &name) const
  {
    Int2DParam *param = NULL;
    fetchParam(name, eInt2DParam, param);
    return param;
  }

  /** @brief Fetch a 3D integer param */
  Int3DParam *ParamSet::fetchInt3DParam(const std::string &name) const
  {
    Int3DParam *param = NULL;
    fetchParam(name, eInt3DParam, param);
    return param;
  }

  /** @brief Fetch an double param */
  DoubleParam * 
    ParamSet::fetchDoubleParam(const std::string &name) const
  { 
    DoubleParam *param = NULL;
    fetchParam(name, eDoubleParam, param);
    return param;
  }

  /** @brief Fetch a 2D double param */
  Double2DParam *ParamSet::fetchDouble2DParam(const std::string &name) const
  {
    Double2DParam *param = NULL;
    fetchParam(name, eDouble2DParam, param);
    return param;
  }

  /** @brief Fetch a 3D double param */
  Double3DParam *ParamSet::fetchDouble3DParam(const std::string &name) const
  {
    Double3DParam *param = NULL;
    fetchParam(name, eDouble3DParam, param);
    return param;
  }

  /** @brief Fetch a string param */
  StringParam *ParamSet::fetchStringParam(const std::string &name) const
  {
    StringParam *param = NULL;
    fetchParam(name, eStringParam, param);
    return param;
  }

  /** @brief Fetch a RGBA param */
  RGBAParam *ParamSet::fetchRGBAParam(const std::string &name) const
  {
    RGBAParam *param = NULL;
    fetchParam(name, eRGBAParam, param);
    return param;
  }

  /** @brief Fetch an RGB  param */
  RGBParam *ParamSet::fetchRGBParam(const std::string &name) const
  {
    RGBParam *param = NULL;
    fetchParam(name, eRGBParam, param);
    return param;
  }

  /** @brief Fetch a Boolean  param */
  BooleanParam *ParamSet::fetchBooleanParam(const std::string &name) const
  {
    BooleanParam *param = NULL;
    fetchParam(name, eBooleanParam, param);
    return param;
  }

  /** @brief Fetch a Choice param */
  ChoiceParam *ParamSet::fetchChoiceParam(const std::string &name) const
  {
    // as fetchParam(), with the type of the host's param: Choice, or StrChoice (defineChoiceParamByID())
    if (Param *param = findPreviouslyFetchedParam(name)) {
      auto *choice = dynamic_cast<ChoiceParam *>(param);
      if (!choice) {
        throw OFX::Exception::TypeRequest(("Parameter \"" + name + "\" was fetched as another class than ChoiceParam").c_str());
      }
      return choice;
    }
    // as fetchRawParam(), accepting both types
    OfxParamHandle handle;
    OfxPropertySetHandle propHandle;
    OfxStatus stat = OFX::Private::gParamSuite->paramGetHandle(_paramSetHandle, name.c_str(), &handle, &propHandle);
    throwSuiteStatusException(stat);
    const std::string typeStr = PropertySet(propHandle).propGetString(kOfxParamPropType);
    if (typeStr != kOfxParamTypeChoice && typeStr != kOfxParamTypeStrChoice) {
      throw OFX::Exception::TypeRequest(("Parameter \"" + name + "\" exists but has type " + typeStr +
                                         " instead of " kOfxParamTypeChoice " or " kOfxParamTypeStrChoice).c_str());
    }
    auto *param = new ChoiceParam(this, name, typeStr == kOfxParamTypeStrChoice ? eStrChoiceParam : eChoiceParam, handle);
    _fetchedParams[name] = param;
    return param;
  }

  /** @brief Fetch a Choice param */
  StrChoiceParam* ParamSet::fetchStrChoiceParam(const std::string& p_Name) const
  {
      StrChoiceParam* param = NULL;
      fetchParam(p_Name, eStrChoiceParam, param);
      return param;
  }

  /** @brief Fetch a group param */
  GroupParam *ParamSet::fetchGroupParam(const std::string &name) const
  {
    GroupParam *param = NULL;
    fetchParam(name, eGroupParam, param);
    return param;
  }

  /** @brief Fetch a Page param */
  PageParam *ParamSet::fetchPageParam(const std::string &name) const
  {
    PageParam *param = NULL;
    fetchParam(name, ePageParam, param);
    return param;
  }

  /** @brief Fetch a push button  param */
  PushButtonParam *ParamSet::fetchPushButtonParam(const std::string &name) const
  {
    PushButtonParam *param = NULL;
    fetchParam(name, ePushButtonParam, param);
    return param;
  }

  /** @brief Fetch a custom param */
  CustomParam *ParamSet::fetchCustomParam(const std::string &name) const
  {
    CustomParam *param = NULL;
    fetchParam(name, eCustomParam, param);
    return param;
  }

  /** @brief Fetch a Bytes param */
  BytesParam *ParamSet::fetchBytesParam(const std::string &name) const
  {
    BytesParam *param = NULL;
    fetchParam(name, eBytesParam, param);
    return param;
  }

#ifdef OFX_EXTENSIONS_NUKE
  /** @brief Fetch a view chooser param (Nuke extension) */
  ViewChooserParam *ParamSet::fetchViewChooserParam(const std::string &name) const
  {
    ViewChooserParam *param = NULL;
    fetchParam(name, eViewChooserParam, param);
    return param;
  }

  /** @brief Fetch a view pair param (Nuke extension) */
  ViewPairParam *ParamSet::fetchViewPairParam(const std::string &name) const
  {
    ViewPairParam *param = NULL;
    fetchParam(name, eViewPairParam, param);
    return param;
  }
#endif

  /** @brief Fetch a parametric param */
  ParametricParam *ParamSet::fetchParametricParam(const std::string &name) const
  {
    ParametricParam *param = NULL;
    fetchParam(name, eParametricParam, param);
    return param;
  }

  /// open an undoblock
  void ParamSet::beginEditBlock(const std::string &name)
  {
    OfxStatus stat = OFX::Private::gParamSuite->paramEditBegin(_paramSetHandle, name.c_str());
    throwSuiteStatusException(stat);
  }

  /// close an undoblock
  void ParamSet::endEditBlock()
  {
    OfxStatus stat = OFX::Private::gParamSuite->paramEditEnd(_paramSetHandle);
    throwSuiteStatusException(stat);
  }

}
