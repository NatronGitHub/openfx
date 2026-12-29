#ifndef _ofxsParam_H_
#define _ofxsParam_H_

// Copyright OpenFX and contributors to the OpenFX project.
// SPDX-License-Identifier: BSD-3-Clause


/** @file This file contains core code that wraps OFX parameters with C++ classes.

This file only holds code that is visible to a plugin implementation, and so hides much
of the direct OFX objects and any library side only functions.

The classes that skin parameters are broken into two sets, those used during the description phase, 
eg OFX::IntParamDescriptor and those representing instances eg, OFX::IntParamInstance. The members on
each represent the actions that can be carried out on those particular OFX objects.

 */

#include <atomic>
#include <memory>
#include "ofxsCore.h"

#ifdef OFX_EXTENSIONS_NUKE
#include "nuke/camera.h"
#include "nuke/fnPublicOfxExtensions.h"
#endif
#ifdef OFX_EXTENSIONS_NATRON
#include "ofxNatron.h"
#endif
#include "ofxOld.h" // required for kOfxParamDoubleTypeNormalised*

/** @brief Feature macro: defined when the Int, Int2D, Int3D, Double, Double2D and Double3D
    descriptors try to set the spec's default range and display range (DaVinci Resolve clamps
    params without them), and BaseDoubleParamDescriptor::setDoubleType() tries to set the default
    coordinate system of the X, XAbsolute, Y, YAbsolute, XY and XYAbsolute types to the plug-in's
    setDefaultCoordinateSystem() choice, or canonical. Code that only set these spec defaults can
    drop those calls. */
#define OFXS_SUPPORT_HAS_SPEC_PARAM_DEFAULTS 1

/** @brief Feature macro: defined when OFX::Param has getUseHostNativeOverlayHandle(), which reads
    kOfxParamPropUseHostOverlayHandle on the param instance: the plug-in's request that the host
    draw a native overlay handle (false if the host doesn't have the property). */
#define OFXS_SUPPORT_HAS_PARAM_USE_HOST_OVERLAY_HANDLE 1

#ifdef OFX_EXTENSIONS_NUKE
/** @brief Feature macro: defined when ParamSetDescriptor has defineViewChooserParam() and
    defineViewPairParam(), the view chooser and view pair params of the Nuke extension (NULL on a
    host that doesn't know their types), with OFX_EXTENSIONS_NUKE. */
#define OFXS_SUPPORT_HAS_VIEW_PARAMS 1
#endif

/** @brief Nasty macro used to define empty protected copy ctors and assign ops */
// Declared but not defined: these must never be called. (Defining them inline would make
// the compiler instantiate member destructors, e.g. std::unique_ptr<ParamInteractDescriptor>
// with an incomplete type, which C++23 libc++ rejects.)
#define mDeclareProtectedAssignAndCC(CLASS) \
  CLASS &operator=(const CLASS &); \
  CLASS(const CLASS &);
#define mDeclareProtectedAssignAndCCBase(CLASS,BASE) \
  CLASS &operator=(const CLASS &); \
  CLASS(const CLASS &);

/** @brief The core 'OFX Support' namespace, used by plugin implementations. All code for these are defined in the common support libraries.
 */
namespace OFX {

    class ParamInteractDescriptor;
    /* forward class declarations of the  descriptors */
    class ParamDescriptor;
    class ValueParamDescriptor;
    class IntParamDescriptor;
    class Int2DParamDescriptor;
    class Int3DParamDescriptor;    
    class DoubleParamDescriptor;
    class Double2DParamDescriptor;
    class Double3DParamDescriptor;    
    class StringParamDescriptor;
    class RGBAParamDescriptor;
    class RGBParamDescriptor;
    class BooleanParamDescriptor;
    class ChoiceParamDescriptor;
    class StrChoiceParamDescriptor;
    class GroupParamDescriptor;
    class PageParamDescriptor;
    class PushButtonParamDescriptor;
    class CustomParamDescriptor;
    class BytesParamDescriptor;
#ifdef OFX_EXTENSIONS_NUKE
    class ViewChooserParamDescriptor;
    class ViewPairParamDescriptor;
#endif
    class ParamSetDescriptor;

    /* forward class declarations of the instances */
    class Param;
    class ValueParam;
    class IntParam;
    class Int2DParam;
    class Int3DParam;    
    class DoubleParam;
    class Double2DParam;
    class Double3DParam;    
    class RGBAParam;
    class RGBParam;
    class StringParam;
    class BooleanParam;
    class ChoiceParam;
    class StrChoiceParam;
    class CustomParam;
    class BytesParam;
    class GroupParam;
    class PageParam;
    class PushButtonParam;
#ifdef OFX_EXTENSIONS_NUKE
    class ViewChooserParam;
    class ViewPairParam;
#endif
    class ParamSet;


    /** @brief Enumerates the different types of parameter */
    /** @brief encoding of the values of a colour param (kOfxParamPropColourManagement, not in OFX 1.5.1) */
    enum ColourManagementEnum {
        eColourManagementNone,    /**< kOfxParamColourManagementNone: legacy, unmanaged values (default) */
        eColourManagementManaged, /**< kOfxParamColourManagementManaged: ACES2065-1 (AP0) scene-linear values */
        eColourManagementSRGB     /**< kOfxParamColourManagementSRGB: sRGB values in [0..1], for UI/overlay colours */
    };

    /** @brief default interpolation of an int, double or colour param of any dimension (kOfxParamInterpType, not in OFX 1.5.1) */
    enum InterpTypeEnum {
        eInterpTypeConstantStep, /**< kOfxParamInterpTypeConstantStep */
        eInterpTypeLinear,       /**< kOfxParamInterpTypeLinear (default) */
        eInterpTypeSmooth        /**< kOfxParamInterpTypeSmooth */
    };

    enum ParamTypeEnum {eDummyParam,
                        eStringParam,
                        eIntParam,
                        eInt2DParam,
                        eInt3DParam,
                        eDoubleParam,
                        eDouble2DParam,
                        eDouble3DParam,
                        eRGBParam,
                        eRGBAParam,
                        eBooleanParam,
                        eChoiceParam,
                        eStrChoiceParam,
                        eCustomParam,
                        eGroupParam,
                        ePageParam,
                        ePushButtonParam,
                        eParametricParam,
                        eBytesParam, // OFX 1.5 kOfxParamTypeBytes (appended: existing values are unchanged)
#ifdef OFX_EXTENSIONS_NUKE
                        eViewChooserParam, // kFnOfxParamTypeViewChooser (nuke/fnOfxExtensions.h), appended
                        eViewPairParam,    // kFnOfxParamTypeViewPair (nuke/fnOfxExtensions.h), appended
#endif
                        };

    /** @brief Enumerates the different types of cache invalidation */
    enum CacheInvalidationEnum {eCacheInvalidateValueChange,
                                eCacheInvalidateValueChangeToEnd,
                                eCacheInvalidateValueAll};

    /** @brief Enumerates how we search for keys in an animating parameter */
    enum KeySearchEnum {eKeySearchBackwards,
                        eKeySearchNear,
                        eKeySearchForwards};

    /** @brief Enumerates the differing types of string params */
    enum StringTypeEnum {
        eStringTypeSingleLine,
        eStringTypeMultiLine,
        eStringTypeFilePath,
        eStringTypeDirectoryPath,
        eStringTypeLabel,
        eStringTypeRichTextFormat
    };

    /** @brief Enumerates the differing types of double params */
    enum DoubleTypeEnum {
        eDoubleTypePlain, //!< parameter has no special interpretation
        eDoubleTypeAngle, //!< parameter is to be interpretted as an angle
        eDoubleTypeScale, //!< parameter is to be interpretted as a scale factor
        eDoubleTypeTime, //!< parameter represents a time value (1D only)
        eDoubleTypeAbsoluteTime, //!< parameter represents an absolute time value (1D only),
        eDoubleTypeX, //!< a size in the X dimension dimension (1D only), new for 1.2
        eDoubleTypeXAbsolute, //!< a position in the X dimension (1D only), new for 1.2
        eDoubleTypeY, //!< a size in the Y dimension dimension (1D only), new for 1.2
        eDoubleTypeYAbsolute, //!< a position in the X dimension (1D only), new for 1.2
        eDoubleTypeXY, //!< a size in the X and Y dimension (2D only), new for 1.2
        eDoubleTypeXYAbsolute, //!< a position in the X and Y dimension (2D only), new for 1.2
#ifdef kOfxParamDoubleTypeNormalisedX
        eDoubleTypeNormalisedX, //!< normalised size with respect to the project's X dimension (1D only), deprecated for 1.2
        eDoubleTypeNormalisedY, //!< normalised absolute position on the X axis (1D only), deprecated for 1.2
        eDoubleTypeNormalisedXAbsolute, //!< normalised size wrt to the project's Y dimension (1D only), deprecated for 1.2
        eDoubleTypeNormalisedYAbsolute, //!< normalised absolute position on the Y axis (1D only), deprecated for 1.2
        eDoubleTypeNormalisedXY, //!< normalised to the project's X and Y size (2D only), deprecated for 1.2
        eDoubleTypeNormalisedXYAbsolute, //!< normalised to the projects X and Y size, and is an absolute position on the image plane, deprecated for 1.2
#endif
#ifdef OFX_EXTENSIONS_VEGAS
        eDoubleTypePolar,
        eDoubleTypeChrominance 
#endif
    };

    /** @brief Enumerates the differing types of coordinate system for default values */
    enum DefaultCoordinateSystemEnum {
        eCoordinatesCanonical, //!< canonical coordinate system
        eCoordinatesNormalised, //!< normalized coordinate system
    };

#ifdef OFX_EXTENSIONS_NUKE
    enum ELayoutHint {
      eLayoutHintNormal = kOfxParamPropLayoutHintNormal,
      eLayoutHintDivider = kOfxParamPropLayoutHintDivider,
      eLayoutHintNoNewLine = kOfxParamPropLayoutHintNoNewLine
    };
#endif

#ifdef OFX_EXTENSIONS_VEGAS
    /** @brief Enumerates the types of interpolation for vegas keyframes */
    enum VegasInterpolationEnum {
      eVegasInterpolationUnknown,
      eVegasInterpolationLinear, 
      eVegasInterpolationFast,   
      eVegasInterpolationSlow,   
      eVegasInterpolationSmooth, 
      eVegasInterpolationSharp,  
      eVegasInterpolationHold,   
      eVegasInterpolationManual, 
      eVegasInterpolationSplit
      };

    /** @brief Enumerates the types of color spaces vegas uses in color UI parameters */
    enum ColorSpaceEnum {
      eColorSpaceRGB,
      eColorSpaceHSV,
      eColorSpaceHSL,
      eColorSpaceLab
    };
#endif

    /** @brief turns a ParamTypeEnum into the char * that raw OFX uses */
    const char *
    mapParamTypeEnumToString(ParamTypeEnum v);

#ifdef OFX_EXTENSIONS_VEGAS
    VegasInterpolationEnum 
    mapToInterpolationEnum(const std::string &s);

    const char* 
    mapToInterpolationTypeEnum(OFX::VegasInterpolationEnum type);
#endif

    ////////////////////////////////////////////////////////////////////////////////
    /** @brief Base class for all param descriptors */
    class ParamDescriptor {
    protected :
        mDeclareProtectedAssignAndCC(ParamDescriptor);

    protected :
        std::string    _paramName;
        ParamTypeEnum  _paramType;
        PropertySet    _paramProps;

        /** @brief hidden constructors */
        ParamDescriptor(const std::string &name, ParamTypeEnum type, OfxPropertySetHandle props);

        friend class ParamSetDescriptor;
    public :
        /** @brief dtor */
        virtual ~ParamDescriptor();

        ParamTypeEnum getType(void) const {return _paramType;}

        /** @brief name */
        const std::string &getName(void) const {return _paramName;}

      /** @brief Get the property set */
      PropertySet &getPropertySet()
      {
        return _paramProps;
      }


        /** @brief set the label property in a param */
        void setLabel(const std::string &label);

        /** @brief set the label properties in a param */
        void setLabels(const std::string &label, const std::string &shortLabel, const std::string &longLabel);

        /** @brief set the param hint */
        void setHint(const std::string &hint);

        /** @brief set the param label and hint */
        void setLabelAndHint(const std::string &label, const std::string &hint);

        /** @brief set the script name, default is the name it was created with */
        void setScriptName(const std::string &hint);

        /** @brief set the secretness of the param, defaults to false */
        void setIsSecret(bool v);

        /** @brief whether the param is secret and disabled, defaults to false */
        void setIsSecretAndDisabled(bool v) { setEnabled(!v); setIsSecret(v); }

#ifdef OFX_EXTENSIONS_VEGAS
        /** @brief set the default expanded of the param, defaults to false */
        void setParameterExpanded(bool v);
#endif

        /** @brief set the group param that is the parent of this one, default is to be ungrouped at the root level */
        void setParent(const GroupParamDescriptor &v);

        /** @brief set the icon file name (SVG or PNG) */
        void setIcon(const std::string &v, bool pngFormat);

        /** @brief whether the param is enabled, defaults to true */
        void setEnabled(bool v);

#ifdef OFX_EXTENSIONS_NUKE
        /** @brief Layout hint

         @param layoutHint  @see kOfxParamPropLayoutHint
         eLayoutHintNormal  - for a new line after the parameter (default)
         eLayoutHintDivider - for a separator between this parameter and the one to follow
         eLayoutHintNoNewLine - for no new line, continue the next parameter on the same horizontal level
         
         @param padWidth @see kOfxParamPropLayoutPadWidth
         It tells the host how much space (in pixels) to leave between the current parameter and the next parameter in
         horizontal layouts. A value of 0 (default) corresponds to stretchable space.
         */
        void setLayoutHint(const ELayoutHint layoutHint, int padWidth = 0);
#endif
        
#ifdef OFX_EXTENSIONS_NATRON
        /** @brief When set to true, the parameter is specific to an effect instance of the plug-in and should have a
         unique representation for each instance. See descripton of kNatronOfxImageEffectContextTracker for more details
         on multiple instances and difference between shared and specific parameters.*/
        void setInstanceSpecific(bool isSpecific);

        /*Indicates if the parameter description is written in markdown or plain-text otherwise */
        void setDescriptionIsMarkdown(bool markdown);

        /** @brief Layout hint for the host viewport

         @param layoutHint  @see kOfxParamPropLayoutHint
         eLayoutHintNormal  - for a new line after the parameter (default)
         eLayoutHintDivider - for a separator between this parameter and the one to follow
         eLayoutHintNoNewLine - for no new line, continue the next parameter on the same horizontal level

         @param padWidth @see kOfxParamPropLayoutPadWidth
         It tells the host how much space (in pixels) to leave between the current parameter and the next parameter in
         horizontal layouts. A value of 0 (default) corresponds to stretchable space.
        */
        void setInViewportLayoutHint(const ELayoutHint layoutHint, int padWidth = 0);

        /*Set the label of the parameter that should be displayed on the host viewport*/
        void setInViewportLabel(const std::string& label);

        /*Set whether the parameter should be secret or not in the host viewport. This is only relevant if the parameter has been added to the kNatronOfxImageEffectPropInViewerContextParamsOrder property on the image effect descriptor.*/
        void setInViewportIsSecret(bool secret);
#endif
        
        bool getHostHasNativeOverlayHandle() const;
        
        void setUseHostNativeOverlayHandle(bool use);

        /** @brief kOfxParamPropInteractSizeAspect: the preferred aspect ratio (x size/y size) of
            the param's custom interface. OFX 1.5.1 ofxParam.h: "If set to anything other than 0.0,
            the custom interface for this parameter will be of a size with this aspect ratio",
            "double x 1", on the "plugin parameter descriptor (read/write) and instance (read
            only)", as are the two sizes below (all params but groups and pages). */
        void setInteractSizeAspect(double aspect);

        /** @brief kOfxParamPropInteractMinimumSize: the minimum size of the param's custom
            interface, in screen pixels. OFX 1.5.1: "Any custom interface will not be less than
            this size", "double x 2", "Default - 10,10". */
        void setInteractMinimumSize(double x, double y);

        /** @brief kOfxParamPropInteractPreferedSize: the preferred size of the param's custom
            interface, in screen pixels. OFX 1.5.1: "A host should attempt to set a parameter's
            custom interface on a parameter to be this size if possible", "int x 2",
            "Default - 10,10". */
        void setInteractPreferredSize(int x, int y);
    };

    ////////////////////////////////////////////////////////////////////////////////
    /** @brief Used to implement dummy parameters for page positioning commands */
    class DummyParamDescriptor : public ParamDescriptor {
    public :
        /** @brief ctor */
        DummyParamDescriptor(const std::string &name) 
          : ParamDescriptor(name, eDummyParam, 0)
        {}  
    };

    ////////////////////////////////////////////////////////////////////////////////
    /** @brief Wraps up a value holding param */
    class ValueParamDescriptor : public ParamDescriptor {
    protected :
        mDeclareProtectedAssignAndCCBase(ValueParamDescriptor,ParamDescriptor);
        ValueParamDescriptor(void); // not defined: must never be called

    protected :
        /** @brief hidden constructor */
        ValueParamDescriptor(const std::string &name, ParamTypeEnum type, OfxPropertySetHandle props);

        friend class ParamSetDescriptor;
        auto_ptr<ParamInteractDescriptor> _interact;
    public :
        /** @brief dtor */
        ~ValueParamDescriptor();

        /** @brief set whether the param can animate, defaults to true in most cases */
        void setAnimates(bool v);

        /** @brief set whether the param is persistent, defaults to true */
        void setIsPersistent(bool v);

        /** @brief upstream (AcademySoftwareFoundation/openfx) spelling of setIsPersistent() */
        void setIsPersistant(bool v) { setIsPersistent(v); }

        /** @brief Set's whether the value of the param is significant (ie: affects the rendered image), defaults to true */
        void setEvaluateOnChange(bool v);
    
        /** @brief Set's how any cache should be invalidated if the parameter is changed, defaults to eCacheInvalidateValueChange */
        void setCacheInvalidation(CacheInvalidationEnum v);

        /// @brief Set whether the param should appear on any undo stack
        void setCanUndo(bool v);

        void setInteractDescriptor(ParamInteractDescriptor* desc);
    };

    ////////////////////////////////////////////////////////////////////////////////
    /** @brief Wraps up a string param */
    class StringParamDescriptor : public ValueParamDescriptor {
    protected :
        mDeclareProtectedAssignAndCCBase(StringParamDescriptor,ValueParamDescriptor);

    protected :
        /** @brief hidden constructor */
        StringParamDescriptor(const std::string &name, OfxPropertySetHandle props);

        friend class ParamSetDescriptor;

    public :
        /** @brief set the default value, default is 0 */
        void setDefault(const std::string &v);

        /** @brief sets the kind of the string param, defaults to eStringSingleLine */
        void setStringType(StringTypeEnum v);

        /** @brief if the string param is a file path, say that we are picking an existing file, rather than posibly specifying a new one, defaults to true */
        void setFilePathExists(bool v);
    };

    ////////////////////////////////////////////////////////////////////////////////
    /** @brief Wraps up an integer param */
    class IntParamDescriptor : public ValueParamDescriptor {
    protected :
        mDeclareProtectedAssignAndCCBase(IntParamDescriptor,ValueParamDescriptor);

    protected :
        /** @brief hidden constructor */
        IntParamDescriptor(const std::string &name, OfxPropertySetHandle props);

        /** @brief hidden constructor, for the param types that are 1D int params */
        IntParamDescriptor(const std::string &name, ParamTypeEnum type, OfxPropertySetHandle props);

        friend class ParamSetDescriptor;

    public :
        /** @brief set the default interpolation (kOfxParamInterpType, not in OFX 1.5.1), defaults to eInterpTypeLinear.
         Returns false if the host doesn't support it. */
        bool setInterpType(InterpTypeEnum v);

        /** @brief set the default value, default is 0 */
        void setDefault(int v);

        /** @brief set the hard min/max range, default is INT_MIN, INT_MAX */
        void setRange(int min, int max);

        /** @brief set the display min and max, default is to be the same as the range param */
        void setDisplayRange(int min, int max);
    };
    
    ////////////////////////////////////////////////////////////////////////////////
    /** @brief Wraps up an 2d integer param */
    class Int2DParamDescriptor : public ValueParamDescriptor {
    protected :
        mDeclareProtectedAssignAndCCBase(Int2DParamDescriptor,ValueParamDescriptor);

    protected :
        /** @brief hidden constructor */
        Int2DParamDescriptor(const std::string &name, OfxPropertySetHandle props);

        /** @brief hidden constructor, for the param types that are 2D int params */
        Int2DParamDescriptor(const std::string &name, ParamTypeEnum type, OfxPropertySetHandle props);

        friend class ParamSetDescriptor;

    public :
        /** @brief set the default interpolation of every dimension (kOfxParamInterpType, not in OFX 1.5.1),
         defaults to eInterpTypeLinear. Returns false if the host doesn't support it (or only on 1D params). */
        bool setInterpType(InterpTypeEnum v);

        /** @brief set the dimension labels */
        void setDimensionLabels(const std::string &x,
                                const std::string &y);

        /** @brief set the default value, default is 0 */
        void setDefault(int x, int y);

        /** @brief set the hard min/max range, default is INT_MIN, INT_MAX */
        void setRange(int minX, int minY,
                      int maxX, int maxY);

        /** @brief set the display min and max, default is to be the same as the range param */
        void setDisplayRange(int minX, int minY,
                            int maxX, int maxY);
    };

#ifdef OFX_EXTENSIONS_NUKE
    ////////////////////////////////////////////////////////////////////////////////
    /** @brief Wraps up a view chooser param (Nuke extension, kFnOfxParamTypeViewChooser in
     nuke/fnOfxExtensions.h: "a param as view chooser, which returns an int indicating the view
     chosen", a "1D int param"). The host draws it as a menu of the project's views.

     Hosts may not support it: use ParamSetDescriptor::defineViewChooserParam(), which returns
     NULL on such hosts instead of throwing, and fall back to an Int param of the same name. It is
     an IntParamDescriptor, so the rest of the description can be shared. (A plug-in that falls
     back to a Choice param instead keeps a separate ChoiceParam pointer, whose
     ChoiceParam::getValue(int&) gives the view; only the labels and hints are shared then.)
     @code
     IntParamDescriptor *param = desc.defineViewChooserParam(kParamView);
     if (!param) {
       param = desc.defineIntParam(kParamView); // the host has no view chooser
     }
     param->setLabel(kParamViewLabel);
     param->setDefault(0);
     param->setAnimates(false); // a view is not animated
     @endcode
     */
    class ViewChooserParamDescriptor : public IntParamDescriptor {
    protected :
        mDeclareProtectedAssignAndCCBase(ViewChooserParamDescriptor,IntParamDescriptor);

        /** @brief hidden constructor */
        ViewChooserParamDescriptor(const std::string &name, OfxPropertySetHandle props);

        friend class ParamSetDescriptor;
    };

    ////////////////////////////////////////////////////////////////////////////////
    /** @brief Wraps up a view pair param (Nuke extension, kFnOfxParamTypeViewPair in
     nuke/fnOfxExtensions.h: a param "which returns an int indicating a pair of views", a "2D int
     param"). The host draws it as two menus of the project's views.

     Hosts may not support it: use ParamSetDescriptor::defineViewPairParam(), which returns NULL
     on such hosts instead of throwing, and fall back to an Int2D param of the same name. It is an
     Int2DParamDescriptor, as ViewChooserParamDescriptor is an IntParamDescriptor. (A plug-in that
     falls back to two Choice params instead keeps separate ChoiceParam pointers, whose
     ChoiceParam::getValue(int&) give the views; only the labels and hints are shared then.)
     */
    class ViewPairParamDescriptor : public Int2DParamDescriptor {
    protected :
        mDeclareProtectedAssignAndCCBase(ViewPairParamDescriptor,Int2DParamDescriptor);

        /** @brief hidden constructor */
        ViewPairParamDescriptor(const std::string &name, OfxPropertySetHandle props);

        friend class ParamSetDescriptor;
    };
#endif
  
    ////////////////////////////////////////////////////////////////////////////////
    /** @brief Wraps up an 3d integer param */
    class Int3DParamDescriptor : public ValueParamDescriptor {
    protected :
        mDeclareProtectedAssignAndCCBase(Int3DParamDescriptor,ValueParamDescriptor);

    protected :
        /** @brief hidden constructor */
        Int3DParamDescriptor(const std::string &name, OfxPropertySetHandle props);

        friend class ParamSetDescriptor;

    public :
        /** @brief set the default interpolation of every dimension (kOfxParamInterpType, not in OFX 1.5.1),
         defaults to eInterpTypeLinear. Returns false if the host doesn't support it (or only on 1D params). */
        bool setInterpType(InterpTypeEnum v);

        /** @brief set the dimension labels */
        void setDimensionLabels(const std::string &x,
                                const std::string &y,
                                const std::string &z);

        /** @brief set the default value, default is 0 */
        void setDefault(int x, int y, int z);

        /** @brief set the hard min/max range, default is INT_MIN, INT_MAX */
        void setRange(int minX, int minY, int minZ,
                      int maxX, int maxY, int maxZ);

        /** @brief set the display min and max, default is to be the same as the range param */
        void setDisplayRange(int minX, int minY, int minZ,
                            int maxX, int maxY, int maxZ);
    };

    ////////////////////////////////////////////////////////////////////////////////
    /** @brief Common base to all double param types */
    class BaseDoubleParamDescriptor : public ValueParamDescriptor {
    protected :
        mDeclareProtectedAssignAndCCBase(BaseDoubleParamDescriptor,ValueParamDescriptor);

    protected :
        /** @brief hidden constructor */
        BaseDoubleParamDescriptor(const std::string &name, ParamTypeEnum type, OfxPropertySetHandle props);

        friend class ParamSetDescriptor;
    public :
        /** @brief set the default interpolation of every dimension (kOfxParamInterpType, not in OFX 1.5.1),
         defaults to eInterpTypeLinear. Returns false if the host doesn't support it (or only on 1D params). */
        bool setInterpType(InterpTypeEnum v);

        /** @brief set the type of the double param, defaults to eDoubleTypePlain.

            For the spatial types (X, XAbsolute, Y, YAbsolute, XY, XYAbsolute), also tries to set
            the default coordinate system: see setDefaultCoordinateSystem(). */
        void setDoubleType(DoubleTypeEnum v);

        /** @brief returns true if the param descriptor prop kOfxParamPropDefaultCoordinateSystem is present */
        bool supportsDefaultCoordinateSystem();

        /** @brief set the type of coordinate system for default values, default is canonical.

            Written now, and again by setDoubleType() for the spatial types. */
        void setDefaultCoordinateSystem(DefaultCoordinateSystemEnum v);

        /** @brief set the sensitivity of any gui slider */
        void setIncrement(double v);

        /** @brief set the number of digits printed after a decimal point in any gui */
        void setDigits(int v);

    private :
        /** @brief what setDoubleType() writes for the spatial types */
        DefaultCoordinateSystemEnum _defaultCoordinateSystem = eCoordinatesCanonical;
    };
  
    ////////////////////////////////////////////////////////////////////////////////
    /** @brief Wraps up a double param */
    class DoubleParamDescriptor : public BaseDoubleParamDescriptor {
    protected :
        mDeclareProtectedAssignAndCCBase(DoubleParamDescriptor,BaseDoubleParamDescriptor);

    protected :
        /** @brief hidden constructor */
        DoubleParamDescriptor(const std::string &name, OfxPropertySetHandle props);

        friend class ParamSetDescriptor;

    public :
        /** @brief if the double type is Absolute time, show a time marker on the time line if possible */
        void setShowTimeMarker(bool v);

        /** @brief set the default value, default is 0 */
        void setDefault(double v);

        /** @brief set the hard min/max range, default is INT_MIN, INT_MAX */
        void setRange(double min, double max);

        /** @brief set the display min and max, default is to be the same as the range param */
        void setDisplayRange(double min, double max);
    };
  
    ////////////////////////////////////////////////////////////////////////////////
    /** @brief Wraps up a 2D double param */
    class Double2DParamDescriptor : public BaseDoubleParamDescriptor {
    protected :
        mDeclareProtectedAssignAndCCBase(Double2DParamDescriptor,BaseDoubleParamDescriptor);

    protected :
        /** @brief hidden constructor */
        Double2DParamDescriptor(const std::string &name, OfxPropertySetHandle props);

        friend class ParamSetDescriptor;

    public :
      
      
#ifdef OFX_EXTENSIONS_NATRON
        enum RectangleParamPartEnum
        {
          eRectangleParamPartNone,
          eRectangleParamPartPosition,
          eRectangleParamPartSize
        };
      
        /**
         * @brief Set as the
         **/
        void setRectanglePart(RectangleParamPartEnum rectanglePart);
#endif
      
        /** @brief set the dimension labels */
        void setDimensionLabels(const std::string &x,
                                const std::string &y);

        /** @brief set kOfxParamPropUseHostOverlayHandle (upstream OpenFX's name for ParamDescriptor::setUseHostNativeOverlayHandle) */
        void setUseHostOverlayHandle(bool v) { setUseHostNativeOverlayHandle(v); }

        /** @brief set the default value, default is 0 */
        void setDefault(double x, double y);

        /** @brief set the hard min/max range, default is INT_MIN, INT_MAX */
        void setRange(double minX, double minY,
                      double maxX, double maxY);

        /** @brief set the display min and max, default is to be the same as the range param */
        void setDisplayRange(double minX, double minY,
                            double maxX, double maxY);

#ifdef OFX_EXTENSIONS_VEGAS
        /** @brief set the color wheel level value, default is 0.75 */
        void setColorWheelLevel(double x);
#endif
    };
  
    ////////////////////////////////////////////////////////////////////////////////
    /** @brief Wraps up a 3D double param */
    class Double3DParamDescriptor : public BaseDoubleParamDescriptor {
    protected :
        mDeclareProtectedAssignAndCCBase(Double3DParamDescriptor,BaseDoubleParamDescriptor);

    protected :
        /** @brief hidden constructor */
        Double3DParamDescriptor(const std::string &name, OfxPropertySetHandle props);

        friend class ParamSetDescriptor;

    public :
      
#ifdef OFX_EXTENSIONS_NATRON
        /**
         * @brief Set the (1-based) matrix row
         **/
        void setMatrixRow(int rowIndex);
#endif
      
        /** @brief set the dimension labels */
        void setDimensionLabels(const std::string &x,
                                const std::string &y,
                                const std::string &z);

        /** @brief set the default value, default is 0 */
        void setDefault(double x, double y, double z);

        /** @brief set the hard min/max range, default is -DBL_MAX, DBL_MAX */
        void setRange(double minX, double minY, double minZ,
                      double maxX, double maxY, double maxZ);

        /** @brief set the display min and max, default is to be the same as the range param */
        void setDisplayRange(double minX, double minY, double minZ,
                            double maxX, double maxY, double maxZ);
    };

    ////////////////////////////////////////////////////////////////////////////////
    /** @brief Wraps up an RGB colour param */
    class RGBParamDescriptor : public ValueParamDescriptor {
    protected :
        mDeclareProtectedAssignAndCCBase(RGBParamDescriptor,ValueParamDescriptor);

    protected :
        /** @brief hidden constructor */
        RGBParamDescriptor(const std::string &name, OfxPropertySetHandle props);

        // so it can make one
        friend class ParamSetDescriptor;
    public :
        /** @brief set the default interpolation of every dimension (kOfxParamInterpType, not in OFX 1.5.1),
         defaults to eInterpTypeLinear. Returns false if the host doesn't support it (or only on 1D params). */
        bool setInterpType(InterpTypeEnum v);

        /** @brief declare how the values of this colour param are encoded (kOfxParamPropColourManagement, not in OFX 1.5.1).
         Must be called at describe time. Returns false if the host doesn't support it: the plugin then
         MUST use eColourManagementNone (legacy, unmanaged) values. */
        bool setColourManagement(ColourManagementEnum v);

        /** @brief set the dimension labels */
        void setDimensionLabels(const std::string &r,
                                const std::string &g,
                                const std::string &b);

        /** @brief set the default value */
        void setDefault(double r, double g, double b);

        /** @brief set the hard min/max range, default is 0., 1. */
        void setRange(double minR, double minG, double minB,
                      double maxR, double maxG, double maxB);

        /** @brief set the display min and max, default is to be the same as the range param */
        void setDisplayRange(double minR, double minG, double minB,
                            double maxR, double maxG, double maxB);
#ifdef OFX_EXTENSIONS_VEGAS
        /** @brief set the default UI color space of the RGB param, defaults to eColorSpaceHSV */
        void setDefaultColorSpace(ColorSpaceEnum v);
#endif
    };

    ////////////////////////////////////////////////////////////////////////////////
    /** @brief Wraps up an RGBA colour param */
    class RGBAParamDescriptor : public ValueParamDescriptor {
    protected :
        mDeclareProtectedAssignAndCCBase(RGBAParamDescriptor,ValueParamDescriptor);

    protected :
        /** @brief hidden constructor */
        RGBAParamDescriptor(const std::string &name, OfxPropertySetHandle props);

        // so it can make one
        friend class ParamSetDescriptor;
    public :
        /** @brief set the default interpolation of every dimension (kOfxParamInterpType, not in OFX 1.5.1),
         defaults to eInterpTypeLinear. Returns false if the host doesn't support it (or only on 1D params). */
        bool setInterpType(InterpTypeEnum v);

        /** @brief declare how the values of this colour param are encoded (kOfxParamPropColourManagement, not in OFX 1.5.1).
         Must be called at describe time. Returns false if the host doesn't support it: the plugin then
         MUST use eColourManagementNone (legacy, unmanaged) values. */
        bool setColourManagement(ColourManagementEnum v);

        /** @brief set the dimension labels */
        void setDimensionLabels(const std::string &r,
                                const std::string &g,
                                const std::string &b,
                                const std::string &a);

        /** @brief set the default value */
        void setDefault(double r, double g, double b, double a);

        /** @brief set the hard min/max range, default is 0., 1. */
        void setRange(double minR, double minG, double minB, double minA,
                      double maxR, double maxG, double maxB, double maxA);

        /** @brief set the display min and max, default is to be the same as the range param */
        void setDisplayRange(double minR, double minG, double minB, double minA,
                            double maxR, double maxG, double maxB, double maxA);
#ifdef OFX_EXTENSIONS_VEGAS
        /** @brief set the default UI color space of the RGB param, defaults to eColorSpaceHSV */
        void setDefaultColorSpace(ColorSpaceEnum v);
#endif
    };

    ////////////////////////////////////////////////////////////////////////////////
    /** @brief Wraps up a boolean param */
    class BooleanParamDescriptor : public ValueParamDescriptor {
    protected :
        mDeclareProtectedAssignAndCCBase(BooleanParamDescriptor,ValueParamDescriptor);

    protected :
        /** @brief hidden constructor */
        BooleanParamDescriptor(const std::string &name, OfxPropertySetHandle props);

        // so it can make one
        friend class ParamSetDescriptor;
    public :
        /** @brief set the default value */
        void setDefault(bool v);

#ifdef OFX_EXTENSIONS_NATRON
      /*If called, the parameter will be defined as an action in the host viewport toolbar. The parameter should be added to a group on which the property kNatronOfxParamPropInViewerContextIsInToolbar was set to 1 */
        void setAsInViewportToolbuttonAction();

      /*If called, the boolean parameter will be represented as a toggable button instead of a checkbox*/
        void setAsToggableButton();

      /*If called, the host can add an entry in the shortcut editor for this parameter when the user is using the viewport.
       The default value for the shortcut may be specified on the ImageEffectDescriptor by calling the function setDefaultParamInViewportShortcut()*/
        void setInViewportCanHaveShortcut();
#endif
    };
  
    ////////////////////////////////////////////////////////////////////////////////
    /** @brief whether a param of ParamSetDescriptor::defineChoiceParamByID() animates */
    enum ChoiceAnimationEnum {
        eChoiceAnimationHostDefault, ///< a Choice param keeps the host's default; a StrChoice param doesn't animate (kOfxParamPropAnimates 0, the spec's default for choice types)
        eChoiceAnimationNo,          ///< kOfxParamPropAnimates 0
        eChoiceAnimationYes          ///< kOfxParamPropAnimates 1: a StrChoice param only where the host animates StrChoice params, else a Choice param
    };

    ////////////////////////////////////////////////////////////////////////////////
    /** @brief Wraps up a choice param

     Made by ParamSetDescriptor::defineChoiceParam(), a Choice param (kOfxParamTypeChoice), or by
     ParamSetDescriptor::defineChoiceParamByID(), a Choice or a StrChoice param (kOfxParamTypeStrChoice,
     isStrChoice()), described the same way: in both, the options are given by appendOption() and
     the default by setDefault() or setDefaultID().
     */
    class ChoiceParamDescriptor : public ValueParamDescriptor {
    protected :
        mDeclareProtectedAssignAndCCBase(ChoiceParamDescriptor,ValueParamDescriptor);

    protected :
        /** @brief hidden constructor */
        ChoiceParamDescriptor(const std::string &name, OfxPropertySetHandle props);

        /** @brief hidden constructor of defineChoiceParamByID(): type is eChoiceParam or eStrChoiceParam */
        ChoiceParamDescriptor(const std::string &name, ParamTypeEnum type, OfxPropertySetHandle props);

        // so it can make one
        friend class ParamSetDescriptor;

    private :
        bool _byID = false;              ///< made by defineChoiceParamByID(): an ID is appended once only, a default index is >= 0
        std::vector<std::string> _ids;   ///< the ID of each option (its name, else its label)
        int _defaultIndex = -1;          ///< the default set by setDefault() or setDefaultID(), -1 if none

        /** @brief StrChoice: write the ID of option _defaultIndex as the default, or reset the default
         while there is no such option (so that the default is always one of the enums, or unset) */
        void writeStrChoiceDefault();

    public :
        /** @brief whether the param is a StrChoice param (made by defineChoiceParamByID() on a host that restores a Choice param as a StrChoice) */
        bool isStrChoice() const { return getType() == eStrChoiceParam; }

        /** @brief set the default value, an option index.
         A StrChoice param keeps the index, and gets the ID of that option whenever it exists (also
         after resetOptions()); while it doesn't, the default is unset and the host uses the first
         option ("If no default value is set by the plugin, the host should use the first defined
         option", OFX 1.5). On a param of defineChoiceParamByID(), a negative index throws
         std::invalid_argument, whatever its type. */
        void setDefault(int v);

        /** @brief set the default value, the ID of an option already appended (its name, else its
         label), as setDefault() of its index. An unknown ID throws std::invalid_argument. */
        void setDefaultID(const std::string &id);

        /** @brief append an option
         @param label The label of the option as it should appear on the GUI 
         @param hint A hint for the option that could be displayed by the host in a tooltip
         @param name The unique identifier for that option. If empty this is by default set to the label.
                It is the option's kOfxParamPropChoiceEnum on a StrChoice param, and on a Choice param
                where the host has that property (Natron extension). On a param of
                defineChoiceParamByID(), an ID appended twice throws std::invalid_argument.
         */
        void appendOption(const std::string &label, const std::string& hint = "", const std::string& name = "");

        /** @brief append an option, with its UI order (kOfxParamPropChoiceOrder, OFX 1.5)
         @param order the position of the option in the host UI, see kOfxParamPropChoiceOrder.
                Pass INT_MIN to not set it. If used, it should be given for every option.
                Ignored by hosts that don't support kOfxParamPropChoiceOrder.
         */
        void appendOption(const std::string &label, const std::string& hint, const std::string& name, int order);

        /** @brief append an option with its UI order, upstream (AcademySoftwareFoundation/openfx) signature */
        void appendOption(const std::string &label, const std::string& hint, int order) { appendOption(label, hint, std::string(), order); }

        /** @brief how many options do we have */
        int getNOptions(void);

        /** @brief clear all the options so as to add some new ones in */
        void resetOptions(void);

        /** @brief clear all the options so as to add some new ones in */
        void resetOptions(const std::vector<std::string>& newEntries,
                          const std::vector<std::string>& newEntriesLabels = std::vector<std::string>(),
                          const std::vector<std::string>& newEntriesIDS = std::vector<std::string>());

#ifdef OFX_EXTENSIONS_NATRON
        /** @brief whether the menu should be cascading, and each option contains a slash-separated path to the item, defaults to false. */
        void setCascading(const bool v);

        /** @brief whether the plugin keeps a selected option that its new options lack, so that the host may give it a
            saved option that is missing (kNatronOfxParamPropChoiceKeepsMissingOption), defaults to false. */
        void setKeepsMissingOption(const bool v);

#endif
    };

    ////////////////////////////////////////////////////////////////////////////////
    /** @brief Wraps up a string choice param */
    class StrChoiceParamDescriptor : public ValueParamDescriptor
    {
    protected :
        mDeclareProtectedAssignAndCCBase(StrChoiceParamDescriptor, ValueParamDescriptor);

    protected :
        /** @brief hidden constructor */
        StrChoiceParamDescriptor(const std::string& p_Name, OfxPropertySetHandle p_Props);

        // so it can make one
        friend class ParamSetDescriptor;
        
    public :
        /** @brief set the default value */
        void setDefault(const std::string& p_DefaultValue);

        /** @brief append an option. order: UI position (kOfxParamPropChoiceOrder, OFX 1.5), INT_MIN to not set it */
        void appendOption(const std::string& p_Enum, const std::string& p_Option, int order = INT_MIN);

        /** @brief how many options do we have */
        int getNOptions();

        /** @brief clear all the options so as to add some new ones in */
        void resetOptions();
    };

    ////////////////////////////////////////////////////////////////////////////////
    /** @brief Wraps up a group param, not much to it really */
    class GroupParamDescriptor : public ParamDescriptor {
    protected :
        mDeclareProtectedAssignAndCCBase(GroupParamDescriptor,ParamDescriptor);

    protected :
        /** @brief hidden constructor */
        GroupParamDescriptor(const std::string &name, OfxPropertySetHandle props);

        // so it can make one
        friend class ParamSetDescriptor;
    public :
        /** @brief whether the initial state of a group is open or closed in a hierarchical layout, defaults to false */
        void setOpen(const bool v);

#ifdef OFX_EXTENSIONS_NUKE
        void setAsTab();
#endif

#ifdef OFX_EXTENSIONS_NATRON
      /*tells if a group parameter can be displayed as a dialog by the host when its kOfxParamPropGroupOpen
       property is set to 1.*/
        void setAsDialog();

        /*If called, the group will be defined as a Toolbutton in the host viewport toolbar.
         @param canHaveShortcut If true, the host can add an entry in the shortcut editor for this toolbutton when the user is using the viewport.
         The default value for the shortcut may be specified on the ImageEffectDescriptor by calling the function setDefaultParamInViewportShortcut()*/
        void setAsInViewportToolbutton(bool canHaveShortcut);

#endif
    };

    ////////////////////////////////////////////////////////////////////////////////
    /** @brief Wraps up a page param, not much to it really */
    class PageParamDescriptor : public ParamDescriptor {
    protected :
        mDeclareProtectedAssignAndCCBase(PageParamDescriptor,ParamDescriptor);

    protected :
        /** @brief hidden constructor */
        PageParamDescriptor(const std::string &name, OfxPropertySetHandle props);

        // so it can make one
        friend class ParamSetDescriptor;
    public :

        /** @brief adds a child parameter. Note the two existing pseudo params, gColumnSkip  and gRowSkip */
        void addChild(const ParamDescriptor &p);

        /** @brief dummy page positioning parameter to be passed to @ref OFX::PageParamDescriptor::addChild */
        static DummyParamDescriptor gSkipRow;

        /** @brief dummy page positioning parameter to be passed to @ref OFX::PageParamDescriptor::addChild */
        static DummyParamDescriptor gSkipColumn;

#ifdef OFX_EXTENSIONS_NATRON
      /*If called, the page will be defined as a Toolbar in the host viewport.*/
      void setAsInViewportToolbar();
#endif
    };

    ////////////////////////////////////////////////////////////////////////////////
    /** @brief Wraps up a push button param, not much to it at all */
    class PushButtonParamDescriptor : public ParamDescriptor {
    protected :
        mDeclareProtectedAssignAndCCBase(PushButtonParamDescriptor,ParamDescriptor);

    protected :
        /** @brief hidden constructor */
        PushButtonParamDescriptor(const std::string &name, OfxPropertySetHandle props);

        // so it can make one
        friend class ParamSetDescriptor;
    public :

#ifdef OFX_EXTENSIONS_NATRON
      /*If called, the host can add an entry in the shortcut editor for this parameter when the user is using the viewport.
       The default value for the shortcut may be specified on the ImageEffectDescriptor by calling the function setDefaultParamInViewportShortcut()*/
      void setInViewportCanHaveShortcut();
#endif
    };

    ////////////////////////////////////////////////////////////////////////////////
    /** @brief Wraps up a push button param, not much to it at all */
    class ParametricParamDescriptor : public ParamDescriptor
    {
    protected:
        mDeclareProtectedAssignAndCCBase(ParametricParamDescriptor,ParamDescriptor);
        ParametricParamDescriptor(void); // not defined: must never be called

    protected:
        /** @brief hidden constructor */
        ParametricParamDescriptor(const std::string& name, OfxPropertySetHandle props);

        OfxParamHandle _ofxParamHandle;
        ParamSetDescriptor* _paramSet;
        auto_ptr<ParamInteractDescriptor> _interact;

        // so it can make one
        friend class ParamSetDescriptor;
        void setParamSet( ParamSetDescriptor& paramSet );

    public:
        void setDimension( const int dimension );

        void setRange( const double min, const double max );

        void setDimensionLabel( const std::string& label, const int id );

        void setDimensionRange( double min, double max, const int id );

        void setDimensionDisplayRange( double min, double max, const int id );

        void setUIColour( const int id, const OfxRGBColourD& color );

        void addControlPoint( const int id, const OfxTime time, const double x, const double y, const bool addKey );
        
        void setIdentity( const int id );
        
        void setIdentity();
        
        void setInteractDescriptor(ParamInteractDescriptor* desc);

#ifdef OFX_EXTENSIONS_NATRON
        bool supportsPeriodic();

        void setPeriodic(bool periodic);
#endif
    };

    ////////////////////////////////////////////////////////////////////////////////
    /** @brief Wraps up a custom param, haven't added animation support yet */
    class CustomParamDescriptor : public ValueParamDescriptor {
    protected :
        mDeclareProtectedAssignAndCCBase(CustomParamDescriptor,ValueParamDescriptor);

    protected :
        /** @brief hidden constructor */
        CustomParamDescriptor(const std::string &name, OfxPropertySetHandle props);

        // so it can make one
        friend class ParamSetDescriptor;
    public :
        /** @brief set the default value of the param */
        void setDefault(const std::string &v);    

        void setCustomInterpolation(bool v);
    };

    ////////////////////////////////////////////////////////////////////////////////
    /** @brief Wraps up a Bytes param (OFX 1.5 kOfxParamTypeBytes): an opaque block of plug-in data.

     Hosts may not support it: use ParamSetDescriptor::defineBytesParam(), which returns NULL
     on such hosts instead of throwing, and fall back to e.g. a hidden String param.
     Bytes params don't animate by default.
     */
    class BytesParamDescriptor : public ValueParamDescriptor {
    protected :
        mDeclareProtectedAssignAndCCBase(BytesParamDescriptor,ValueParamDescriptor);

        std::vector<unsigned char> _defaultData; ///< the default value, kept alive while the plug-in is loaded
        OfxBytes _defaultBytes;                  ///< what kOfxParamPropDefault points to

    protected :
        /** @brief hidden constructor */
        BytesParamDescriptor(const std::string &name, OfxPropertySetHandle props);

        // so it can make one
        friend class ParamSetDescriptor;
    public :
        /** @brief set the default value of the param (the data is copied) */
        void setDefault(const void *data, size_t length);

        /** @brief set the default value of the param (the data is copied) */
        void setDefault(const std::vector<unsigned char> &v);
    };

    ////////////////////////////////////////////////////////////////////////////////
    /** @brief Describes a set of properties */
    class ParamSetDescriptor { 
    protected :
        mDeclareProtectedAssignAndCC(ParamSetDescriptor);

        /** @brief calls the raw OFX routine to define a param */
        void defineRawParam(const std::string &name, ParamTypeEnum paramType, OfxPropertySetHandle &props);

        /** @brief Define a param descriptor of the given type

            Throws OFX::Exception::TypeRequest if a param of the same name but another type was
            already defined. */
        template <class T> bool
        defineParamDescriptor(const std::string &name, ParamTypeEnum paramType, T * &paramPtr)
        {
            paramPtr = NULL;

            // have we made it already in this param set and is it of the correct type
            if(ParamDescriptor *param  = findPreviouslyDefinedParam(name)) {
                // (a ChoiceParamDescriptor of defineChoiceParamByID() has the StrChoice type, not the class)
                T *typed = dynamic_cast<T *>(param);
                if(typed && param->getType() == paramType) {
#                 ifdef DEBUG
                    throw std::logic_error("Trying to redefine existing param '" + name + "'");
#                 else
                    paramPtr = typed;
                    return true;
#                 endif
                } else {
                    // in all builds: returning NULL would make the plug-in dereference it
                    throw OFX::Exception::TypeRequest(("Trying to redefine existing param '" + name + "' with a different type").c_str());
                }
            }
            else {
                // ok define one and add it in
                OfxPropertySetHandle props;
                defineRawParam(name, paramType, props);
    
                // make out support descriptor class
                paramPtr = new T(name, props);

                // add it to our map of described ones
                _definedParams[name] = paramPtr;
            }
            return true;
        }

    private :
        /** @brief Define a param descriptor of a type that the host may not have: NULL, without
            throwing, if paramDefine returns kOfxStatErrUnknown ("if the type is unknown") or
            kOfxStatErrUnsupported ("if the type is known but unsupported"), ofxParam.h, or
            without calling it on a host that may crash instead (Natron before 2.6:
            OFX::Private::paramDefineOfUnknownTypeMayCrash()); other failures throw, as in
            defineParamDescriptor() (ofxsParams.cpp) */
        template <class T> T *
        defineParamDescriptorIfSupported(const std::string &name, ParamTypeEnum paramType);

    protected :
        /** @brief Fetch a param of the given name and type */
        template <class T> void
        fetchParamDescriptor(const std::string &name, ParamTypeEnum paramType, T * &paramPtr) const
        {
            paramPtr = NULL;

            // have we made it already in this param set and is it an int?
            if(ParamDescriptor *param  = findPreviouslyDefinedParam(name)) {
                // (a ChoiceParamDescriptor of defineChoiceParamByID() has the StrChoice type, not the class)
                T *typed = dynamic_cast<T *>(param);
                if(typed && param->getType() == paramType) {
                    paramPtr = typed;
                }
                else
                  throw OFX::Exception::TypeRequest("Fetching param and attempting to return the wrong type");
            }
            else {
              throw std::logic_error("Trying to fetch inexistant param descriptor '" + name + "'");
            }
        }

    protected :
        /** @brief Properties that belong to this param set */
        PropertySet _paramSetProps;

        /** @brief Parameter set handle */
        OfxParamSetHandle _paramSetHandle;

        /** @brief Set of all previously defined parameters, defined on demand */
        std::map<std::string, ParamDescriptor *> _definedParams;

        /** @brief Hidden ctor */
        ParamSetDescriptor(void);

        /** @brief set the param set handle */
        void setParamSetHandle(OfxParamSetHandle h);

        /** @brief find a param in the map */
        ParamDescriptor *findPreviouslyDefinedParam(const std::string &name) const;

    public :
        OfxParamSetHandle getParamSetHandle()
        {
            return _paramSetHandle;
        }

        virtual ~ParamSetDescriptor();
        /** @brief tries to fetch a ParamDescriptor, returns 0 if it isn't there*/
        ParamDescriptor* getParamDescriptor(const std::string& name) const;

        /** @brief estabilishes the order of page params. Do it by calling it in turn for each page */
        void setPageParamOrder(PageParamDescriptor &p);

        /** @brief Define an integer param */
        IntParamDescriptor *defineIntParam(const std::string &name);

        /** @brief Define a 2D integer param */
        Int2DParamDescriptor *defineInt2DParam(const std::string &name);

        /** @brief Define a 3D integer param */
        Int3DParamDescriptor *defineInt3DParam(const std::string &name);
    
        /** @brief Define an double param */
        DoubleParamDescriptor *defineDoubleParam(const std::string &name);

        /** @brief Define a 2D double param */
        Double2DParamDescriptor *defineDouble2DParam(const std::string &name);

        /** @brief Define a 3D double param */
        Double3DParamDescriptor *defineDouble3DParam(const std::string &name);
    
        /** @brief Define a string param */
        StringParamDescriptor *defineStringParam(const std::string &name);

        /** @brief Define a RGBA param */
        RGBAParamDescriptor *defineRGBAParam(const std::string &name);

        /** @brief Define an RGB  param */
        RGBParamDescriptor *defineRGBParam(const std::string &name);

        /** @brief Define a Boolean  param */
        BooleanParamDescriptor *defineBooleanParam(const std::string &name);

        /** @brief Define a Choice param */
        ChoiceParamDescriptor *defineChoiceParam(const std::string &name);

        /** @brief Define a choice param whose options are identified by their ID, not by their index

         The param is a StrChoice param (kOfxParamTypeStrChoice, OFX 1.5) on a host that has them
         (kOfxParamHostPropSupportsStrChoice), that restores a Choice param saved in a project as a
         StrChoice param of the same name (kNatronOfxParamHostPropRestoresChoiceAsStrChoice,
         ofxNatron.h), and, for eChoiceAnimationYes, that animates StrChoice params
         (kOfxParamHostPropSupportsStrChoiceAnimation). On every other host, for example OFX 1.4 hosts
         and hosts that have no StrChoice params, it is the Choice param that defineChoiceParam()
         makes. The decision is made here, once: the instance's ChoiceParam has the same type.

         The plug-in describes and reads it as a Choice param, by option index, in both cases: the
         ChoiceParamDescriptor writes each option's ID (appendOption()'s name, else its label) as its
         kOfxParamPropChoiceEnum, and ChoiceParam maps the StrChoice value to its index. So that the
         projects saved with the Choice param, or with an earlier version of the plug-in, load:
         - each option's ID must be the old Choice param's kOfxParamPropChoiceEnum of that option, or
           its old label where it had none (the host restores values and keyframes by ID; for
           projects saved before option IDs existed, it may also match an option's exact label
           when no ID matches, but don't rely on it);
         - options are only appended, never removed nor moved in the list: the index stays the
           value of a Choice param, saved as is in the projects of the hosts without StrChoice. Give
           the UI order with appendOption()'s order (kOfxParamPropChoiceOrder);
         - to retire an option, give it a negative order ("some hosts may choose to hide options
           with negative Order values", OFX 1.5), or replace the param with a new one;
         - keep its animation: eChoiceAnimationYes if the old Choice param animated (setAnimates(true)),
           else eChoiceAnimationNo or eChoiceAnimationHostDefault; otherwise the keyframes of old
           projects are lost where the host restores the param as a StrChoice.
         Options that change after describe (dynamic or host-driven options) need defineChoiceParam():
         where the param is a StrChoice param, ChoiceParam's appendOption(), resetOptions() and
         setEnum() throw (they would change the IDs; setOption() changes a label only, and works).

         @param animation whether the param animates: see ChoiceAnimationEnum. Don't call setAnimates()
                on the descriptor: the animation decides the type. On a StrChoice param
                kOfxParamPropAnimates is always written, since the spec's texts disagree: OFX 1.5.1's
                ofxParam.h has "Default - 1" (no longer in upstream main), and the Parameters chapter
                (OFX 1.5.1 and main) "If the host does support animation on them, then they do not
                animate by default" for Choice and StrChoice params.
         */
        ChoiceParamDescriptor *defineChoiceParamByID(const std::string &name, ChoiceAnimationEnum animation);

        /** @brief Define a String Choice param */
        StrChoiceParamDescriptor* defineStrChoiceParam(const std::string& p_Name);

        /** @brief Define a group param */
        GroupParamDescriptor *defineGroupParam(const std::string &name);

        /** @brief Define a Page param */
        PageParamDescriptor *definePageParam(const std::string &name);

        /** @brief Define a push button param */
        PushButtonParamDescriptor *definePushButtonParam(const std::string &name);

        /** @brief Define a parametric param */
        ParametricParamDescriptor* defineParametricParam(const std::string &name);

        /** @brief Define a custom param */
        CustomParamDescriptor *defineCustomParam(const std::string &name);

        /** @brief Define a Bytes param (OFX 1.5).
         Returns NULL, without throwing, if the host doesn't support Bytes params
         (paramDefine returns kOfxStatErrUnsupported or kOfxStatErrUnknown), and on Natron before
         2.6 without calling paramDefine (Natron 2.5 crashes on a type it doesn't know). */
        BytesParamDescriptor *defineBytesParam(const std::string &name);

#ifdef OFX_EXTENSIONS_NUKE
        /** @brief Define a view chooser param (Nuke extension, kFnOfxParamTypeViewChooser).
         Returns NULL, without throwing, if the host doesn't know the type (paramDefine returns
         kOfxStatErrUnknown, as OFX 1.4 and 1.5 hosts do for a type they don't have, or
         kOfxStatErrUnsupported), and on Natron before 2.6 without calling paramDefine (Natron
         2.5 crashes on a type it doesn't know): then define an Int param instead (see
         ViewChooserParamDescriptor). */
        ViewChooserParamDescriptor *defineViewChooserParam(const std::string &name);

        /** @brief Define a view pair param (Nuke extension, kFnOfxParamTypeViewPair).
         Returns NULL, without throwing, if the host doesn't know the type, as defineViewChooserParam(). */
        ViewPairParamDescriptor *defineViewPairParam(const std::string &name);
#endif

        
        /** @brief Fetch an integer param */
        IntParamDescriptor *fetchIntParam(const std::string &name) const;

        /** @brief Fetch a 2D integer param */
        Int2DParamDescriptor *fetchInt2DParam(const std::string &name) const;

        /** @brief Fetch a 3D integer param */
        Int3DParamDescriptor *fetchInt3DParam(const std::string &name) const;
    
        /** @brief Fetch an double param */
        DoubleParamDescriptor *fetchDoubleParam(const std::string &name) const;

        /** @brief Fetch a 2D double param */
        Double2DParamDescriptor *fetchDouble2DParam(const std::string &name) const;

        /** @brief Fetch a 3D double param */
        Double3DParamDescriptor *fetchDouble3DParam(const std::string &name) const;
    
        /** @brief Fetch a string param */
        StringParamDescriptor *fetchStringParam(const std::string &name) const;

        /** @brief Fetch a RGBA param */
        RGBAParamDescriptor *fetchRGBAParam(const std::string &name) const;

        /** @brief Fetch an RGB  param */
        RGBParamDescriptor *fetchRGBParam(const std::string &name) const;

        /** @brief Fetch a Boolean  param */
        BooleanParamDescriptor *fetchBooleanParam(const std::string &name) const;

        /** @brief Fetch a Choice param, or a StrChoice param of defineChoiceParamByID() */
        ChoiceParamDescriptor *fetchChoiceParam(const std::string &name) const;

        /** @brief Fetch a group param */
        GroupParamDescriptor *fetchGroupParam(const std::string &name) const;

        /** @brief Fetch a page param */
        PageParamDescriptor *fetchPageParam(const std::string &name) const;

        /** @brief Fetch a push button param */
        PushButtonParamDescriptor *fetchPushButtonParam(const std::string &name) const;

        /** @brief Fetch a custom param */
        CustomParamDescriptor *fetchCustomParam(const std::string &name) const;

        /** @brief Fetch a Bytes param (OFX 1.5) */
        BytesParamDescriptor *fetchBytesParam(const std::string &name) const;

#ifdef OFX_EXTENSIONS_NUKE
        /** @brief Fetch a view chooser param (Nuke extension) */
        ViewChooserParamDescriptor *fetchViewChooserParam(const std::string &name) const;

        /** @brief Fetch a view pair param (Nuke extension) */
        ViewPairParamDescriptor *fetchViewPairParam(const std::string &name) const;
#endif

        /** @brief Fetch a parametric param */
        ParametricParamDescriptor *fetchParametricParam(const std::string &name) const;
    };

    ////////////////////////////////////////////////////////////////////////////////
    /** @brief Base class for all param instances */
    class Param {
    protected :
        // don't ever use these!
        mDeclareProtectedAssignAndCC(Param);
    
    protected :
        const ParamSet      *_paramSet; // who do I belong to
        std::string    _paramName;
        ParamTypeEnum  _paramType;
        PropertySet    _paramProps;
        OfxParamHandle _paramHandle;

        /** @brief hidden constructor */
        Param(const ParamSet *paramSet, const std::string &name, ParamTypeEnum type, OfxParamHandle handle);

        friend class ParamSet;
    public :
        /** @brief dtor */
        virtual ~Param();

        /** @brief get name */
        const std::string &getName(void) const;
    
        /** @brief, set the label property in a param */
        void setLabel(const std::string &label);

        /** @brief, set the label properties in a param */
        void setLabels(const std::string &label, const std::string &shortLabel, const std::string &longLabel);

        /** @brief return the derived type of this parameter */
        ParamTypeEnum getType(void) const {return _paramType;}

        /** @brief set the secretness of the param, defaults to false */
        void setIsSecret(bool v);

        /** @brief whether the param is secret and disabled, defaults to false */
        void setIsSecretAndDisabled(bool v) { setEnabled(!v); setIsSecret(v); }

        /** @brief set the param hint */
        void setHint(const std::string &hint);

        /** @brief whether the param is enabled */
        void setEnabled(bool v);

        /** @brief set the param data ptr */
        void setDataPtr(void* ptr);

        /** @brief fetch the label */
        void getLabel(std::string &label) const;

        /** @brief fetch the labels */
        void getLabels(std::string &label, std::string &shortLabel, std::string &longLabel) const;

        /** @brief get whether the param is secret */
        bool getIsSecret(void) const;

        /** @brief whether the param is enabled */
        bool getIsEnable(void) const;
    
        /** @brief get the param data ptr */
        void* getDataPtr(void) const;

        /** @brief get the param hint */
        std::string getHint(void) const;

        /** @brief get the script name */
        std::string getScriptName(void) const;

        /** @brief get the group param that is the parent of this one */
        GroupParam *getParent(void) const;

        /** @brief get the icon file name (SVG or PNG) */
        std::string getIcon(bool pngFormat) const;

        /** @brief kOfxParamPropHasHostOverlayHandle, read on the instance: the host's capability.
            OFX 1.5.1: "If set to 1, then the host is flagging that there is some sort of native
            user overlay interface handle available for the given parameter", on the "plugin
            parameter descriptor (read only)". The spec doesn't define it on instances, so a host
            may not have it there (Natron defines it there; HostSupport copies descriptor
            properties to instances, so HostSupport-based hosts that define it have it there).
            It differs from kOfxParamPropUseHostOverlayHandle, the plug-in's choice. The protocol:
            at describe time, read ParamDescriptor::getHostHasNativeOverlayHandle() and, if true,
            call setUseHostNativeOverlayHandle(true); on the instance, read
            getUseHostNativeOverlayHandle(). Kept for source compatibility. */
        bool getHostHasNativeOverlayHandle() const;

        /** @brief kOfxParamPropUseHostOverlayHandle, read on the instance: the plug-in's own
            request, copied from the descriptor, that the host draw a native overlay handle for
            this param. False if the host doesn't have the property.
            OFX 1.5.1: "If set to 1, then a plugin is flaging to the host that the host should use
            a native UI overlay handle for the given parameter. [...] A plugin can use
            ::kOfxParamPropHasHostOverlayHandle to see if handles are available on the given
            parameter", on the "plugin parameter descriptor (read/write only) and
            instance (read only)", with "Default - 0".
            True means that the host draws the handle, so the interact shouldn't draw its own, only
            if the plug-in followed the protocol: it called setUseHostNativeOverlayHandle(true)
            only if ParamDescriptor::getHostHasNativeOverlayHandle() was true. */
        bool getUseHostNativeOverlayHandle() const;

        /** @brief kOfxParamPropInteractSize: the current size of the param's custom interface,
            in screen pixels. OFX 1.5.1 ofxParam.h: "This is set by a host to indicate the current
            size of a custom interface if the plug-in has one. If not this is set to (0,0)",
            "double x 2", on the "plugin parameter instance (read only)". (0,0) if the host
            doesn't have the property. */
        OfxPointD getInteractSize() const;

#ifdef OFX_EXTENSIONS_NATRON
      /*Set the label of the parameter that should be displayed on the host viewport*/
      void setInViewportLabel(const std::string& label);

      /*Set whether the parameter should be secret or not in the host viewport. This is only relevant if the parameter has been added to the kNatronOfxImageEffectPropInViewerContextParamsOrder property on the image effect descriptor.*/
      void setInViewportIsSecret(bool secret);
#endif

    };
  
    ////////////////////////////////////////////////////////////////////////////////
    /** @brief Wraps up a value holding param */
    class ValueParam : public Param {
    protected :
        mDeclareProtectedAssignAndCCBase(ValueParam,Param);
    protected :
        /** @brief hidden constructor */
        ValueParam(const ParamSet *paramSet, const std::string &name, ParamTypeEnum type, OfxParamHandle handle);
      
        friend class ParamSet;
    public :
        /** @brief dtor */
        ~ValueParam();

        /** @brief Set's whether the value of the param is significant (ie: affects the rendered image) */
        void setEvaluateOnChange(bool v);
    
        /** @brief is the param animating */
        bool getIsAnimating(void) const;

        /** @brief is the param animating */
        bool getIsAutoKeying(void) const;
    
        /** @brief is the param animating */
        bool getIsPersistent(void) const;

        /** @brief upstream (AcademySoftwareFoundation/openfx) spelling of getIsPersistent() */
        bool getIsPersistant(void) const { return getIsPersistent(); }
    
        /** @brief Get's whether the value of the param is significant (ie: affects the rendered image) */
        bool getEvaluateOnChange(void) const;

        /** @brief Get's whether the value of the param is significant (ie: affects the rendered image) */
        CacheInvalidationEnum getCacheInvalidation(void) const;

        /** @brief if the param is animating, the number of keys in it, otherwise 0 */
        unsigned int getNumKeys(void) const;

        /** @brief get the time of the nth key, nth must be between 0 and getNumKeys-1, else
            std::out_of_range is thrown */
        double getKeyTime(int nthKey) const;

        /** @brief find the index of a key by a time */
        int getKeyIndex(double time, 
                        KeySearchEnum searchDir) const;
    
        /** @brief deletes a key at the given time */
        void deleteKeyAtTime(double time);

        /** @brief delete all the keys */
        void deleteAllKeys(void);

        /** @brief copy parameter from another, including any animation etc... */
        void copyFrom(const ValueParam& from, OfxTime dstOffset, const OfxRangeD *frameRange);

#ifdef OFX_EXTENSIONS_VEGAS
        /** @brief gets the interpolation type of a key at the given time */
        VegasInterpolationEnum getKeyInterpolation(double time) const;
    
        /** @brief sets the interpolation type of a key at the given time */
        void setKeyInterpolation(double time, VegasInterpolationEnum interpolation);
#endif
    };

    ////////////////////////////////////////////////////////////////////////////////
    /** @brief Wraps up an integer param */
    class IntParam : public ValueParam {
    protected :
        mDeclareProtectedAssignAndCCBase(IntParam,ValueParam);

    protected :
        /** @brief hidden constructor */
        IntParam(const ParamSet *paramSet, const std::string &name, OfxParamHandle handle);

        /** @brief hidden constructor, for the param types that are 1D int params */
        IntParam(const ParamSet *paramSet, const std::string &name, ParamTypeEnum type, OfxParamHandle handle);

        friend class ParamSet;
    public :
        /** @brief set the default value */
        void setDefault(int v);

        /** @brief set the hard min/max range, default is INT_MIN, INT_MAX */
        void setRange(int min, int max);

        /** @brief set the display min and max, default is to be the same as the range param */
        void setDisplayRange(int min, int max);

        /** @brief get the default value */
        void getDefault(int &v) const;

        /** @brief get the default value */
        int getDefault(void) const {int v; getDefault(v); return v;}

        /** @brief get the hard min/max range, default is INT_MIN, INT_MAX */
        void getRange(int &min, int &max) const;

        /** @brief get the display min and max, default is to be the same as the range param */
        void getDisplayRange(int &min, int &max) const;

        /** @brief get value */
        void  getValue(int &v) const;

        /** @brief and a nicer one */
        int getValue(void) const {int v; getValue(v); return v;}

        /** @brief get the value at a time */
        void getValueAtTime(double t, int &v) const;

        /** @brief and a nicer one */
        int getValueAtTime(double t) const {int v; getValueAtTime(t, v); return v;}

        /** @brief set value */
        void setValue(int v);

        /** @brief set the value at a time, implicitly adds a keyframe */
        void setValueAtTime(double t, int v);

        /** @brief delete all keys and set to default value */
        void resetToDefault();
    };  

    ////////////////////////////////////////////////////////////////////////////////
    /** @brief Wraps up an integer param */
    class Int2DParam : public ValueParam {
    protected :
        mDeclareProtectedAssignAndCCBase(Int2DParam,ValueParam);

    protected :
        /** @brief hidden constructor */
        Int2DParam(const ParamSet *paramSet, const std::string &name, OfxParamHandle handle);

        /** @brief hidden constructor, for the param types that are 2D int params */
        Int2DParam(const ParamSet *paramSet, const std::string &name, ParamTypeEnum type, OfxParamHandle handle);

        friend class ParamSet;
    public :
        /** @brief set the default value, default is 0 */
        void setDefault(int x, int y);

        /** @brief set the default value, default is 0 */
        void setDefault(const OfxPointI &v) {setDefault(v.x, v.y);}

        /** @brief set the hard min/max range, default is INT_MIN, INT_MAX */
        void setRange(int minX, int minY,
                      int maxX, int maxY);

        /** @brief set the display min and max, default is to be the same as the range param */
        void setDisplayRange(int minX, int minY,
                            int maxX, int maxY);

        /** @brief get the default value */
        void getDefault(int &x, int &y) const;

        /** @brief get the default value */
        OfxPointI getDefault(void) const {OfxPointI v; getDefault(v.x, v.y); return v;}

        /** @brief get the hard min/max range, default is INT_MIN, INT_MAX */
        void getRange(int &minX, int &minY,
                      int& maxX, int &maxY) const;

        /** @brief get the display min and max, default is to be the same as the range param */
        void getDisplayRange(int &minX, int &minY,
                            int &maxX, int &maxY) const;

        /** @brief get value */
        void getValue(int &x, int &y) const;

        /** @brief get the  value */
        OfxPointI getValue(void) const {OfxPointI v; getValue(v.x, v.y); return v;}

        /** @brief get the value at a time */
        void getValueAtTime(double t, int &x, int &y) const;

        /** @brief get the  value */
        OfxPointI getValueAtTime(double t) const {OfxPointI v; getValueAtTime(t, v.x, v.y); return v;}

        /** @brief set value */
        void setValue(int x, int y);

        /** @brief set the current value */
        void setValue(const OfxPointI &v) {setValue(v.x, v.y);}

        /** @brief set the value at a time, implicitly adds a keyframe */
        void setValueAtTime(double t, int x, int y);

        /** @brief set the current value */
        void setValueAtTime(double t, const OfxPointI &v) {setValueAtTime(t, v.x, v.y);}

        /** @brief delete all keys and set to default value */
        void resetToDefault();
    };

#ifdef OFX_EXTENSIONS_NUKE
    ////////////////////////////////////////////////////////////////////////////////
    /** @brief Wraps up a view chooser param (Nuke extension, kFnOfxParamTypeViewChooser): an
     IntParam whose value is the chosen view.

     On a host without view chooser params the plug-in defined an Int param of the same name
     instead (ParamSetDescriptor::defineViewChooserParam()); fetch the one that exists:
     @code
     IntParam *view = (getParamType(kParamView) == eViewChooserParam) ?
                      fetchViewChooserParam(kParamView) : fetchIntParam(kParamView);
     @endcode
     */
    class ViewChooserParam : public IntParam {
    protected :
        mDeclareProtectedAssignAndCCBase(ViewChooserParam,IntParam);

        /** @brief hidden constructor */
        ViewChooserParam(const ParamSet *paramSet, const std::string &name, OfxParamHandle handle);

        friend class ParamSet;
    };

    ////////////////////////////////////////////////////////////////////////////////
    /** @brief Wraps up a view pair param (Nuke extension, kFnOfxParamTypeViewPair): an
     Int2DParam whose two values are the chosen views. Fetch it as ViewChooserParam, with
     eViewPairParam and fetchInt2DParam() for the fallback. */
    class ViewPairParam : public Int2DParam {
    protected :
        mDeclareProtectedAssignAndCCBase(ViewPairParam,Int2DParam);

        /** @brief hidden constructor */
        ViewPairParam(const ParamSet *paramSet, const std::string &name, OfxParamHandle handle);

        friend class ParamSet;
    };
#endif

    ////////////////////////////////////////////////////////////////////////////////
    /** @brief Wraps up an integer param */
    class Int3DParam : public ValueParam {
    protected :
        mDeclareProtectedAssignAndCCBase(Int3DParam,ValueParam);

    protected :
        /** @brief hidden constructor */
        Int3DParam(const ParamSet *paramSet, const std::string &name, OfxParamHandle handle);

        friend class ParamSet;
    public :
        /** @brief set the default value, default is 0 */
        void setDefault(int x, int y, int z);

        /** @brief set the hard min/max range, default is INT_MIN, INT_MAX */
        void setRange(int minX, int minY, int minZ,
                      int maxX, int maxY, int maxZ);

        /** @brief set the display min and max, default is to be the same as the range param */
        void setDisplayRange(int minX, int minY, int minZ,
                            int maxX, int maxY, int maxZ);

        /** @brief get the default value */
        void getDefault(int &x, int &y, int &z) const;

        /** @brief get the hard min/max range, default is INT_MIN, INT_MAX */
        void getRange(int &minX, int &minY, int &minZ,
                      int& maxX, int &maxY, int &maxZ) const;

        /** @brief get the display min and max, default is to be the same as the range param */
        void getDisplayRange(int &minX, int &minY, int &minZ,
                            int& maxX, int &maxY, int &maxZ) const;

        /** @brief get value */
        void getValue(int &x, int &y, int &z) const;

        /** @brief get the  value */
        Ofx3DPointI getValue(void) const {Ofx3DPointI v; getValue(v.x, v.y, v.z); return v;}

        /** @brief get the value at a time */
        void getValueAtTime(double t, int &x, int &y, int &z) const;

        /** @brief get the value at a time */
        Ofx3DPointI getValueAtTime(double t) const {Ofx3DPointI v; getValueAtTime(t, v.x, v.y, v.z); return v;}

        /** @brief set value */
        void setValue(int x, int y, int z);

        /** @brief set the value at a time, implicitly adds a keyframe */
        void setValueAtTime(double t, int x, int y, int z);

        /** @brief delete all keys and set to default value */
        void resetToDefault();
    };

    ////////////////////////////////////////////////////////////////////////////////
    /** @brief Common base to all double param types */
    class BaseDoubleParam : public ValueParam {
    protected :
        mDeclareProtectedAssignAndCCBase(BaseDoubleParam,ValueParam);

    protected :
        /** @brief hidden constructor */
        BaseDoubleParam(const ParamSet *paramSet, const std::string &name, ParamTypeEnum type, OfxParamHandle handle);

        friend class ParamSet;
    public :
        /** @brief set the sensitivity of any gui slider */
        void setIncrement(double v);

        /** @brief set the number of digits printed after a decimal point in any gui */
        void setDigits(int v);

        /** @brief get the sensitivity of any gui slider */
        void getIncrement(double &v) const;

        /** @brief get the number of digits printed after a decimal point in any gui */
        void getDigits(int &v) const;

        /** @brief get the type of the double param */
        void getDoubleType(DoubleTypeEnum &v) const;

        /** @brief get the type of coordinate system for default values */
        void getDefaultCoordinateSystem(DefaultCoordinateSystemEnum &v) const;
    };

    ////////////////////////////////////////////////////////////////////////////////
    /** @brief Wraps up a double param */
    class DoubleParam : public BaseDoubleParam {
    protected :
        mDeclareProtectedAssignAndCCBase(DoubleParam,BaseDoubleParam);

    protected :
        /** @brief hidden constructor */
        DoubleParam(const ParamSet *paramSet, const std::string &name, OfxParamHandle handle);

        friend class ParamSet;
    public :
        /** @brief set the default value */
        void setDefault(double v);

        /** @brief if the double type is Absolute time, show a time marker on the time line if possible */
        void setShowTimeMarker(bool v);

        /** @brief set the hard min/max range, default is DOUBLE_MIN, DOUBLE_MAX */
        void setRange(double min, double max);

        /** @brief set the display min and max, default is to be the same as the range param */
        void setDisplayRange(double min, double max);

        /** @brief get the default value */
        void getDefault(double &v) const;

        /** @brief get the default value */
        double getDefault(void) const {double v; getDefault(v); return v;}

        /** @brief get the hard min/max range, default is DOUBLE_MIN, DOUBLE_MAX */
        void getRange(double &min, double &max) const;

        /** @brief get the display min and max, default is to be the same as the range param */
        void getDisplayRange(double &min, double &max) const;

        /** @brief get value */
        void getValue(double &v) const;

        /** @brief get value */
        double getValue(void) const {double v; getValue(v); return v;}

        /** @brief get the value at a time */
        void getValueAtTime(double t, double &v) const;

        /** @brief get value */
        double getValueAtTime(double t) const {double v; getValueAtTime(t, v); return v;}

        /** @brief set value */
        void setValue(double v);

        /** @brief set the value at a time, implicitly adds a keyframe */
        void setValueAtTime(double t, double v);

        /** @brief differentiate the param */
        void differentiate(double t, double &v);

        /** @brief differentiate the param  */
        double differentiate(double t) {double v; differentiate(t, v); return v;}

        /** @brief integrate the param */
        void integrate(double t1, double t2, double &v);

        /** @brief integrate the param */
        double integrate(double t1, double t2) {double v; integrate(t1, t2, v); return v;}

        /** @brief delete all keys and set to default value */
        void resetToDefault();
    };

    ////////////////////////////////////////////////////////////////////////////////
    /** @brief Wraps up a double param */
    class Double2DParam : public BaseDoubleParam {
    protected :
        mDeclareProtectedAssignAndCCBase(Double2DParam,BaseDoubleParam);

    protected :
        /** @brief hidden constructor */
        Double2DParam(const ParamSet *paramSet, const std::string &name, OfxParamHandle handle);

        friend class ParamSet;
    public :
        /** @brief set the default value, default is 0 */
        void setDefault(double x, double y);

        /** @brief set the hard min/max range, default is DOUBLE_MIN, DOUBLE_MAX */
        void setRange(double minX, double minY,
                      double maxX, double maxY);

        /** @brief set the display min and max, default is to be the same as the range param */
        void setDisplayRange(double minX, double minY,
                            double maxX, double maxY);

        /** @brief get the default value */
        void getDefault(double &x, double &y) const;

        /** @brief get the hard min/max range, default is DOUBLE_MIN, DOUBLE_MAX */
        void getRange(double &minX, double &minY,
                      double& maxX, double &maxY) const;

        /** @brief get the display min and max, default is to be the same as the range param */
        void getDisplayRange(double &minX, double &minY,
                            double &maxX, double &maxY) const;

        /** @brief get value */
        void getValue(double &x, double &y) const;

        /** @brief get value */
        OfxPointD getValue(void) const {OfxPointD v; getValue(v.x, v.y); return v;}

        /** @brief get the value at a time */
        void getValueAtTime(double t, double &x, double &y) const;

        /** @brief get the  value */
        OfxPointD getValueAtTime(double t) const {OfxPointD v; getValueAtTime(t, v.x, v.y); return v;}

        /** @brief set value */
        void setValue(double x, double y);

        /** @brief set the current value */
        void setValue(const OfxPointD &v) {setValue(v.x, v.y);}

        /** @brief set the value at a time, implicitly adds a keyframe */
        void setValueAtTime(double t, double x, double y);

        /** @brief set the value at a time, implicitly adds a keyframe */
        void setValueAtTime(double t, const OfxPointD &v) {setValueAtTime(t, v.x, v.y);}

        /** @brief differentiate the param */
        void differentiate(double t, double &x, double &y);

        /** @brief differentiate the param  */
        OfxPointD differentiate(double t) {OfxPointD v; differentiate(t, v.x, v.y); return v;}

        /** @brief integrate the param */
        void integrate(double t1, double t2, double &x, double &y);

        /** @brief integrate the param */
        OfxPointD integrate(double t1, double t2) {OfxPointD v; integrate(t1, t2, v.x, v.y); return v;}

        /** @brief delete all keys and set to default value */
        void resetToDefault();
    };

    ////////////////////////////////////////////////////////////////////////////////
    /** @brief Wraps up a double param */
    class Double3DParam : public BaseDoubleParam {
    protected :
        mDeclareProtectedAssignAndCCBase(Double3DParam,BaseDoubleParam);

    protected :
        /** @brief hidden constructor */
        Double3DParam(const ParamSet *paramSet, const std::string &name, OfxParamHandle handle);

        friend class ParamSet;
    public :
        /** @brief set the default value, default is 0 */
        void setDefault(double x, double y, double z);

        /** @brief set the hard min/max range, default is DOUBLE_MIN, DOUBLE_MAX */
        void setRange(double minX, double minY, double minZ,
                      double maxX, double maxY, double maxZ);

        /** @brief set the display min and max, default is to be the same as the range param */
        void setDisplayRange(double minX, double minY, double minZ,
                            double maxX, double maxY, double maxZ);

        /** @brief get the default value */
        void getDefault(double &x, double &y, double &z) const;

        /** @brief get the hard min/max range, default is DOUBLE_MIN, DOUBLE_MAX */
        void getRange(double &minX, double &minY, double &minZ,
                      double& maxX, double &maxY, double &maxZ) const;

        /** @brief get the display min and max, default is to be the same as the range param */
        void getDisplayRange(double &minX, double &minY, double &minZ,
                            double& maxX, double &maxY, double &maxZ) const;

        /** @brief get value */
        void getValue(double &x, double &y, double &z) const;

        /** @brief get the  value */
        Ofx3DPointD getValue(void) const {Ofx3DPointD v; getValue(v.x, v.y, v.z); return v;}

        /** @brief get the value at a time */
        void getValueAtTime(double t, double &x, double &y, double &z) const;

        /** @brief get the value at a time */
        Ofx3DPointD getValueAtTime(double t) const {Ofx3DPointD v; getValueAtTime(t, v.x, v.y, v.z); return v;}

        /** @brief set value */
        void setValue(double x, double y, double z);

        /** @brief set the value at a time, implicitly adds a keyframe */
        void setValueAtTime(double t, double x, double y, double z);

        /** @brief differentiate the param */
        void differentiate(double t, double &x, double &y, double &z);

        /** @brief differentiate the param  */
        Ofx3DPointD differentiate(double t) {Ofx3DPointD v; differentiate(t, v.x, v.y, v.z); return v;}

        /** @brief integrate the param */
        void integrate(double t1, double t2, double &x, double &y, double &z);

        /** @brief integrate the param */
        Ofx3DPointD integrate(double t1, double t2) {Ofx3DPointD v; integrate(t1, t2, v.x, v.y, v.z); return v;}

        /** @brief delete all keys and set to default value */
        void resetToDefault();
    };
  
    ////////////////////////////////////////////////////////////////////////////////
    /** @brief Wraps up an RGB param */
    class RGBParam : public ValueParam {
    protected :
        mDeclareProtectedAssignAndCCBase(RGBParam,ValueParam);

    protected :
        /** @brief hidden constructor */
        RGBParam(const ParamSet *paramSet, const std::string &name, OfxParamHandle handle);

        friend class ParamSet;
    public :
        /** @brief how the values of this colour param are encoded (kOfxParamPropColourManagement), eColourManagementNone if absent */
        ColourManagementEnum getColourManagement(void) const;

        /** @brief set the default value, default is 0 */
        void setDefault(double r, double g, double b);

        /** @brief get default value */
        void getDefault(double &r, double &g, double &b) const;

        /** @brief get value */
        void getValue(double &r, double &g, double &b) const;

        /** @brief get value */
        OfxRGBColourD getValue() const { OfxRGBColourD v; getValue(v.r, v.g, v.b); return v; }

        /** @brief get the value at a time */
        void getValueAtTime(double t, double &r, double &g, double &b) const;

        /** @brief get the value at a time */
        OfxRGBColourD getValueAtTime(double t) const { OfxRGBColourD v; getValueAtTime(t, v.r, v.g, v.b); return v; }

        /** @brief set value */
        void setValue(double r, double g, double b);

        /** @brief set the value at a time, implicitly adds a keyframe */
        void setValueAtTime(double t, double r, double g, double b);

        /** @brief delete all keys and set to default value */
        void resetToDefault();
    };
 
  
    ////////////////////////////////////////////////////////////////////////////////
    /** @brief Wraps up an RGB param */
    class RGBAParam : public ValueParam {
    protected :
        mDeclareProtectedAssignAndCCBase(RGBAParam,ValueParam);

    protected :
        /** @brief hidden constructor */
        RGBAParam(const ParamSet *paramSet, const std::string &name, OfxParamHandle handle);

        friend class ParamSet;
    public :
        /** @brief how the values of this colour param are encoded (kOfxParamPropColourManagement), eColourManagementNone if absent */
        ColourManagementEnum getColourManagement(void) const;

        /** @brief set the default value, default is 0 */
        void setDefault(double r, double g, double b, double a);

        /** @brief get default value */
        void getDefault(double &r, double &g, double &b, double &a) const;

        /** @brief get value */
        void getValue(double &r, double &g, double &b, double &a) const;

        /** @brief get value */
        OfxRGBAColourD getValue() const { OfxRGBAColourD v; getValue(v.r, v.g, v.b, v.a); return v; }

        /** @brief get the value at a time */
        void getValueAtTime(double t, double &r, double &g, double &b, double &a) const;

        /** @brief get the value at a time */
        OfxRGBAColourD getValueAtTime(double t) const { OfxRGBAColourD v; getValueAtTime(t, v.r, v.g, v.b, v.a); return v; }

        /** @brief set value */
        void setValue(double r, double g, double b, double a);

        /** @brief set the value at a time, implicitly adds a keyframe */
        void setValueAtTime(double t, double r, double g, double b, double a);

        /** @brief delete all keys and set to default value */
        void resetToDefault();
    };

    ////////////////////////////////////////////////////////////////////////////////
    /** @brief Wraps up a string param */
    class StringParam : public ValueParam {
    protected :
        mDeclareProtectedAssignAndCCBase(StringParam,ValueParam);

    protected :
        /** @brief hidden constructor */
        StringParam(const ParamSet *paramSet, const std::string &name, OfxParamHandle handle);

        /** @brief hidden constructor, for the derived StrChoiceParam */
        StringParam(const ParamSet *paramSet, const std::string &name, ParamTypeEnum type, OfxParamHandle handle);

        friend class ParamSet;

    public :
        /** @brief set the default value */
        void setDefault(const std::string &v);

        /** @brief get the default value */
        void getDefault(std::string &v) const;

        /** @brief get value */
        void getValue(std::string &v) const;

        /** @brief get value */
        std::string getValue() const { std::string v; getValue( v ); return v; }

        /** @brief get the value at a time */
        void getValueAtTime(double t, std::string &v) const;

        /** @brief get the value at a time */
        std::string getValueAtTime( double t ) const { std::string v; getValueAtTime( t, v ); return v; }

        /** @brief set value */
        void setValue(const std::string &v);

        /** @brief set the value at a time, implicitly adds a keyframe */
        void setValueAtTime(double t, const std::string &v);

        /** @brief delete all keys and set to default value */
        void resetToDefault();
    };

    ////////////////////////////////////////////////////////////////////////////////
    /** @brief Wraps up a choice param

     A Choice param, or a StrChoice param of ParamSetDescriptor::defineChoiceParamByID()
     (isStrChoice()), whose value is read and written as the index of its option in
     kOfxParamPropChoiceEnum: getValue() of a string that is none of the enums gives the default's
     index (else 0), with a warning the first time for that param instance, in all builds: a
     kOfxMessageLog message on the effect's handle (a NULL handle if the param set is not an
     ImageEffect; nothing if the message suite's message function is NULL), and, in DEBUG builds,
     a line in the OFX log. setValue() of an index out of range throws
     OFX::Exception::Suite(kOfxStatErrValue). The IDs of a StrChoice param can't change after
     describe: appendOption(), setEnum() and resetOptions() throw std::logic_error there
     (setOption(), a label, works).

     A StrChoice param of defineChoiceParamByID() is a ChoiceParam: fetch it with fetchChoiceParam()
     only. Fetched first as a StrChoiceParam (fetchStrChoiceParam()), fetchChoiceParam() throws
     OFX::Exception::TypeRequest, and fetched first with fetchChoiceParam(), fetchStrChoiceParam()
     throws it; getParam() returns the param already fetched, whatever its class.
     */
    class ChoiceParam : public ValueParam {
    protected :
        mDeclareProtectedAssignAndCCBase(ChoiceParam,ValueParam);

    protected :
        /** @brief hidden constructor */
        ChoiceParam(const ParamSet *paramSet, const std::string &name, OfxParamHandle handle);

        /** @brief hidden constructor of ParamSet::fetchChoiceParam(): type is eChoiceParam or eStrChoiceParam */
        ChoiceParam(const ParamSet *paramSet, const std::string &name, ParamTypeEnum type, OfxParamHandle handle);

        // so it can make one
        friend class ParamSet;

    private :
        /** @brief StrChoice: the index of value in kOfxParamPropChoiceEnum, else that of the default (else 0), with a warning (see the class) */
        int indexOfValue(const char *value) const;

        /** @brief StrChoice: the enum of option index, or throw OFX::Exception::Suite(kOfxStatErrValue) */
        std::string enumOfIndex(int index) const;

        /** @brief StrChoice: throw std::logic_error, from an option setter (what) */
        void throwIfStrChoice(const char *what) const;

        /** @brief StrChoice: whether indexOfValue() warned (once per param) */
        mutable std::atomic<bool> _warnedValue{false};

    public :
        /** @brief whether the param is a StrChoice param (see ParamSetDescriptor::defineChoiceParamByID()) */
        bool isStrChoice() const { return getType() == eStrChoiceParam; }

        /** @brief set the default value */
        void setDefault(int v);

        /** @brief get the default value */
        void getDefault(int &v) const;

        /** @brief how many options do we have */
        int getNOptions(void) const;

        /** @brief append an option, default is to have not there */
        void appendOption(const std::string &label, const std::string& hint = "", const std::string& name = "");

        /** @brief append an option with its UI order (kOfxParamPropChoiceOrder, OFX 1.5), INT_MIN to not set it */
        void appendOption(const std::string &label, const std::string& hint, const std::string& name, int order);

        /** @brief append an option with its UI order, upstream (AcademySoftwareFoundation/openfx) signature */
        void appendOption(const std::string &label, const std::string& hint, int order) { appendOption(label, hint, std::string(), order); }

        /** @brief set an option label */
        void setOption(int item, const std::string &str);
    
        /** @brief get the option label */
        void getOption(int ix, std::string &v) const;

#ifdef OFX_EXTENSIONS_NATRON

        /** @brief set an option enum */
        void setEnum(int item, const std::string &name);
#endif

        /** @brief get the option enum (kOfxParamPropChoiceEnum: on a StrChoice param, and on a Choice
         param where the host has it, the Natron extension; else empty) */
        void getEnum(int ix, std::string &name) const;
      
        /** @brief get all options at once. Optionally, the label of the options can be retrieved at the same time*/
        void getOptions(std::vector<std::string>* options,std::vector<std::string>* optionsHints = 0, std::vector<std::string>* optionsNames = 0) const;

        /** @brief clear all the options so as to add some new ones in */
        void resetOptions(const std::vector<std::string>& newEntries = std::vector<std::string>(),
                          const std::vector<std::string>& newEntriesHint = std::vector<std::string>(),
                          const std::vector<std::string>& newEntriesEnum = std::vector<std::string>());

#ifdef OFX_EXTENSIONS_NATRON
        /** @brief whether the menu should be cascading, and each option contains a slash-separated path to the item, defaults to false. */
        bool getIsCascading(void) const;

        /** @brief Indicate whether the host can add a new choice on its own (probably via a GUI specific to this parameter). */
        bool getHostCanAddOptions() const;
#endif

        /** @brief get value */
        void getValue(int &v) const;

        /** @brief get value */
        int getValue(void) const {int v; getValue(v); return v;}

        /** @brief get the value at a time */
        void getValueAtTime(double t, int &v) const;

        /** @brief get the value at a time */
        int getValueAtTime(double t) const {int v; getValueAtTime(t, v); return v;}

        /** @brief set value */
        void setValue(int v);

        /** @brief set the value at a time, implicitly adds a keyframe */
        void setValueAtTime(double t, int v);

        /** @brief delete all keys and set to default value */
        void resetToDefault();
    };

    ////////////////////////////////////////////////////////////////////////////////
    /** @brief Wraps up a string choice param */
    class StrChoiceParam : public StringParam
    {
    protected :
        mDeclareProtectedAssignAndCCBase(StrChoiceParam, StringParam);

    protected :
        /** @brief hidden constructor */
        StrChoiceParam(const ParamSet* p_ParamSet, const std::string& p_Name, OfxParamHandle p_Handle);

        // so it can make one
        friend class ParamSet;
        
    public :
        /** @brief how many options do we have */
        int getNOptions() const;

        /** @brief append an option. order: UI position (kOfxParamPropChoiceOrder, OFX 1.5), INT_MIN to not set it */
        void appendOption(const std::string& p_Enum, const std::string& p_Option, int order = INT_MIN);

        /** @brief set an option */
        void setOption(const std::string& p_Index, const std::string& p_Option);

        /** @brief get the option value */
        void getOption(const std::string& p_Index, std::string& p_Option) const;

        /** @brief clear all the options so as to add some new ones in */
        void resetOptions();
    };

    ////////////////////////////////////////////////////////////////////////////////
    /** @brief Wraps up a boolean param */
    class BooleanParam : public ValueParam {
    protected :
        mDeclareProtectedAssignAndCCBase(BooleanParam,ValueParam);

    protected :
        /** @brief hidden constructor */
        BooleanParam(const ParamSet *paramSet, const std::string &name, OfxParamHandle handle);

        // so it can make one
        friend class ParamSet;
    public :
        /** @brief set the default value */
        void setDefault(bool v);

        /** @brief get the default value */
        void getDefault(bool &v) const;

        /** @brief get the default value */
        bool getDefault(void) const {bool v; getDefault(v); return v;}

        /** @brief get value */
        void getValue(bool &v) const;

        /** @brief get value */
        bool getValue(void) const {bool v; getValue(v); return v;}

        /** @brief get the value at a time */
        void getValueAtTime(double t, bool &v) const;

        /** @brief get value */
        bool getValueAtTime(double t) const {bool v; getValueAtTime(t, v); return v;}

        /** @brief set value */
        void setValue(bool v);

        /** @brief set the value at a time, implicitly adds a keyframe */
        void setValueAtTime(double t, bool v);

        /** @brief delete all keys and set to default value */
        void resetToDefault();
    };

    ////////////////////////////////////////////////////////////////////////////////
    /** @brief Wraps up a group param */
    class GroupParam : public Param {
    protected :
        mDeclareProtectedAssignAndCCBase(GroupParam,Param);

    protected :
        /** @brief hidden constructor */
        GroupParam(const ParamSet *paramSet, const std::string &name, OfxParamHandle handle);

        // so it can make one
        friend class ParamSet;
    public :
        /** @brief check whether the group is open or closed in a hierarchical layout, defaults to true */
        bool getIsOpen() const;
        /** @brief whether the group is open or closed in a hierarchical layout */
        void setOpen(const bool v);
    };

    ////////////////////////////////////////////////////////////////////////////////
    /** @brief Wraps up a group param */
    class PageParam : public Param {
    protected :
        mDeclareProtectedAssignAndCCBase(PageParam,Param);

    protected :
        /** @brief hidden constructor */
        PageParam(const ParamSet *paramSet, const std::string &name, OfxParamHandle handle);

        // so it can make one
        friend class ParamSet;
    public :
    };

    ////////////////////////////////////////////////////////////////////////////////
    /** @brief Wraps up a custom param, not animation support yet */
    class CustomParam : public ValueParam {
    protected :
        mDeclareProtectedAssignAndCCBase(CustomParam,ValueParam);

    protected :
        /** @brief hidden constructor */
        CustomParam(const ParamSet *paramSet, const std::string &name, OfxParamHandle handle);

        // so it can make one
        friend class ParamSet;
    public :
        /** @brief set the default value of the param */
        void setDefault(const std::string &v);    

        /** @brief get the default value of the param */
        void getDefault(std::string &v) const;    

        /** @brief get value */
        void getValue(std::string &v) const;

        /** @brief get value */
        std::string getValue() const { std::string v; getValue( v ); return v; }

        /** @brief get the value at a time */
        void getValueAtTime(double t, std::string &v) const;

        /** @brief get the value at a time */
        std::string getValueAtTime(double t) const { std::string v; getValueAtTime(t, v); return v; }

        /** @brief set value */
        void setValue(const std::string &v);

        /** @brief set value */
        void setValue(const char* str);

        /** @brief set the value at a time, implicitly adds a keyframe */
        void setValueAtTime(double t, const std::string &v);

        /** @brief delete all keys and set to default value */
        void resetToDefault();
    };

    ////////////////////////////////////////////////////////////////////////////////
    /** @brief Wraps up a Bytes param (OFX 1.5 kOfxParamTypeBytes): an opaque block of plug-in data */
    class BytesParam : public ValueParam {
    protected :
        mDeclareProtectedAssignAndCCBase(BytesParam,ValueParam);

    protected :
        /** @brief hidden constructor */
        BytesParam(const ParamSet *paramSet, const std::string &name, OfxParamHandle handle);

        // so it can make one
        friend class ParamSet;
    public :
        /** @brief get the default value of the param (copied) */
        void getDefault(std::vector<unsigned char> &v) const;

        /** @brief get value (copied: the host's buffer is only valid until the next call) */
        void getValue(std::vector<unsigned char> &v) const;

        /** @brief get the value at a time (copied) */
        void getValueAtTime(double t, std::vector<unsigned char> &v) const;

        /** @brief set value (the host copies the data) */
        void setValue(const void *data, size_t length);

        /** @brief set value */
        void setValue(const std::vector<unsigned char> &v);

        /** @brief set the value at a time, implicitly adds a keyframe */
        void setValueAtTime(double t, const void *data, size_t length);

        /** @brief set the value at a time, implicitly adds a keyframe */
        void setValueAtTime(double t, const std::vector<unsigned char> &v);

        /** @brief delete all keys and set to default value */
        void resetToDefault();
    };

    ////////////////////////////////////////////////////////////////////////////////
    /** @brief Wraps up a push button param, not much to it at all */
    class PushButtonParam : public Param {
    protected :
        mDeclareProtectedAssignAndCCBase(PushButtonParam,Param);

    protected :
        /** @brief hidden constructor */
        PushButtonParam(const ParamSet *paramSet, const std::string &name, OfxParamHandle handle);

        // so it can make one
        friend class ParamSet;
    public :
    };

    ////////////////////////////////////////////////////////////////////////////////
    /** @brief Wraps up a parametric param */
    class ParametricParam : public Param {
    private:
        mDeclareProtectedAssignAndCCBase(ParametricParam,Param);

    protected:
        /** @brief hidden constructor */
        ParametricParam(const ParamSet* paramSet, const std::string& name, OfxParamHandle handle);

        // so it can make one
        friend class ParamSet;

    public:

        /** @brief get the parametric range */
        void getRange(double &min, double &max) const;

        /** @brief set the hard min/max range, default is -DBL_MAX, DBL_MAX */
        void setDimensionRange(int curveIndex, double min, double max);

        /** @brief set the display min and max, default is to be the same as the range param */
        void setDimensionDisplayRange(int curveIndex, double min, double max);

        /** @brief get the hard min/max range, default is -DBL_MAX, DBL_MAX */
        void getDimensionRange(int curveIndex, double &min, double &max) const;

        /** @brief get the display min and max, default is to be the same as the range param */
        void getDimensionDisplayRange(int curveIndex, double &min, double &max) const;

        double getValue(int curveIndex,
                        OfxTime time,
                        double parametricPosition) const;

        int getNControlPoints(int curveIndex,
                              OfxTime time) const;

        std::pair<double, double> getNthControlPoint(int curveIndex,
                                                     OfxTime time,
                                                     int nthCtl) const;

        void setNthControlPoints(int curveIndex,
                                 OfxTime time,
                                 int nthCtl,
                                 double key,
                                 double value,
                                 bool addAnimationKey);

        void setNthControlPoints(int curveIndex,
                                 OfxTime time,
                                 int nthCtl,
                                 std::pair<double, double> ctrlPoint,
                                 bool addAnimationKey);

        void addControlPoint(int curveIndex,
                             OfxTime time,
                             double key,
                             double value,
                             bool addAnimationKey);

        void deleteControlPoint(int curveIndex,
                                int nthCtl);

        void deleteControlPoint(int curveIndex);
    };

#ifdef OFX_EXTENSIONS_NUKE
    ////////////////////////////////////////////////////////////////////////////////
    /** @brief Wraps up a camera param */
    class CameraParam : public Param {
    private:
        mDeclareProtectedAssignAndCCBase(CameraParam,Param);

    protected:
        /** @brief hidden constructor */
        CameraParam(/*OfxImageEffectHandle imageEffectHandle, */const ParamSet* paramSet, const std::string& name, NukeOfxCameraHandle handle);

        // so it can make one
        friend class ParamSet;
            
    public:
        Param* getParameter( const std::string& name );
            
    private:
        //OfxImageEffectHandle _imageEffectHandle;
    };
#endif

    ////////////////////////////////////////////////////////////////////////////////
    /** @brief A set of parameters in a plugin instance

    Ownership (R.3): the ParamSet owns every Param it fetches, and deletes them in its destructor.
    The pointers returned by the fetch*Param() functions are non-owning: never delete them, and
    don't use them after the instance is destroyed.

    Threading (CP.2): the first fetch of a parameter inserts it into an unsynchronized map. Fetch
    the parameters in the constructor of the effect (as the examples do), or at least before the
    host may call the instance from several threads (e.g. render); later fetches of an already
    fetched parameter only read the map, and may come from any thread.
    */
    class ParamSet { 
    protected :
        mDeclareProtectedAssignAndCC(ParamSet);
        /** @brief the type of the param of that name (e.g. to tell a param that a host may not
         support, such as a view chooser, from its fallback); throws if there is none */
        ParamTypeEnum getParamType(const std::string& name) const;
    private :
        /** @brief Properties that belong to this param set */
        PropertySet _paramSetProps;

        /** @brief Parameter set handle */
        OfxParamSetHandle _paramSetHandle;

        /** @brief Set of all previously fetched parameters, created on demand */
        mutable std::map<std::string, Param *> _fetchedParams;

        /** @brief see if we have a param of the given name in out map */
        Param *findPreviouslyFetchedParam(const std::string &name) const;

        /** @brief calls the raw OFX routine to define a param */
        void fetchRawParam(const std::string &name, ParamTypeEnum paramType, OfxParamHandle &handle) const;

        /** @brief Fetch a param of the given name and type */
        template <class T> void
        fetchParam(const std::string &name, ParamTypeEnum paramType, T * &paramPtr) const
        {
            paramPtr = NULL;

            // have we made it already in this param set and is it an int?
            if(Param *param  = findPreviouslyFetchedParam(name)) {
                // (a ChoiceParam of a StrChoice param has the StrChoice type, not the class)
                T *typed = dynamic_cast<T *>(param);
                if(typed && param->getType() == paramType) {
                    paramPtr = typed;
                }
                else
                  throw OFX::Exception::TypeRequest("Fetching param and attempting to return the wrong type");
            }
            else {
                // ok define one and add it in
                OfxParamHandle paramHandle;
                fetchRawParam(name, paramType, paramHandle);
    
                // make out support descriptor class
                paramPtr = new T(this, name, paramHandle);

                // add it to our map of described ones
                _fetchedParams[name] = paramPtr;
            }
        }

    protected :
        /** @brief Hidden ctor */
        ParamSet(void);

        /** @brief set the param set handle */
        void setParamSetHandle(OfxParamSetHandle h);

    public :
        virtual ~ParamSet();

        bool paramExists(const std::string& name) const;

        /// open an undoblock
        void beginEditBlock(const std::string &name);

        /// close an undoblock
        void endEditBlock();

        Param* getParam(const std::string& name) const;

        /** @brief Fetch an integer param */
        IntParam *fetchIntParam(const std::string &name) const;

        /** @brief Fetch a 2D integer param */
        Int2DParam *fetchInt2DParam(const std::string &name) const;

        /** @brief Fetch a 3D integer param */
        Int3DParam *fetchInt3DParam(const std::string &name) const;
    
        /** @brief Fetch an double param */
        DoubleParam *fetchDoubleParam(const std::string &name) const;

        /** @brief Fetch a 2D double param */
        Double2DParam *fetchDouble2DParam(const std::string &name) const;

        /** @brief Fetch a 3D double param */
        Double3DParam *fetchDouble3DParam(const std::string &name) const;
    
        /** @brief Fetch a string param */
        StringParam *fetchStringParam(const std::string &name) const;

        /** @brief Fetch a RGBA param */
        RGBAParam *fetchRGBAParam(const std::string &name) const;

        /** @brief Fetch an RGB  param */
        RGBParam *fetchRGBParam(const std::string &name) const;

        /** @brief Fetch a Boolean  param */
        BooleanParam *fetchBooleanParam(const std::string &name) const;

        /** @brief Fetch a Choice param, or a StrChoice param (one of ParamSetDescriptor::defineChoiceParamByID():
         its kOfxParamPropType says which). A param already fetched as a StrChoiceParam (fetchStrChoiceParam())
         throws OFX::Exception::TypeRequest, as fetchStrChoiceParam() of a param fetched here does. */
        ChoiceParam *fetchChoiceParam(const std::string &name) const;

        /** @brief Fetch a String Choice param */
        StrChoiceParam* fetchStrChoiceParam(const std::string& p_Name) const;

        /** @brief Fetch a group param */
        GroupParam *fetchGroupParam(const std::string &name) const;

        /** @brief Fetch a page param */
        PageParam *fetchPageParam(const std::string &name) const;

        /** @brief Fetch a push button param */
        PushButtonParam *fetchPushButtonParam(const std::string &name) const;

        /** @brief Fetch a custom param */
        CustomParam *fetchCustomParam(const std::string &name) const;

        /** @brief Fetch a Bytes param (OFX 1.5) */
        BytesParam *fetchBytesParam(const std::string &name) const;

#ifdef OFX_EXTENSIONS_NUKE
        /** @brief Fetch a view chooser param (Nuke extension); throws OFX::Exception::TypeRequest
         if the param has another type (e.g. the Int param of the fallback: see ViewChooserParam) */
        ViewChooserParam *fetchViewChooserParam(const std::string &name) const;

        /** @brief Fetch a view pair param (Nuke extension), as fetchViewChooserParam() */
        ViewPairParam *fetchViewPairParam(const std::string &name) const;
#endif

        /** @brief Fetch a parametric param */
        ParametricParam* fetchParametricParam(const std::string &name) const;

        /** @brief A convenience RAII class to make sure edit blocks are closed.

            By default, the edit block begins in the constructor (if cond is true), and a host error
            from paramEditBegin throws from the constructor.

            Options (both may be combined):
            - eBeginOnChange: the edit block begins only if a parameter actually changes. Call open()
              before each change (e.g. each setValue()): the first call begins the edit block, the
              next ones do nothing. If open() is never called, there is no edit block at all.
            - eHostErrorsIgnore: best effort: if the host refuses to begin the edit block (e.g.
              outside the kOfxActionInstanceChanged or interact actions, where the spec says edit
              blocks should be used), the changes are made without one. kOfxStatErrMemory still
              throws std::bad_alloc.

            For example:
            @code
            EditBlock eb(*this, "Set Defaults", EditBlock::eBeginOnChange, EditBlock::eHostErrorsIgnore);
            ...
            eb.open(); // before each setValue()
            @endcode

            The destructor ends the edit block only if it was begun, and never throws (a host error
            from paramEditEnd is ignored: a destructor can't report it). */
        class EditBlock {
        public:
            /** @brief when the edit block begins */
            enum BeginEnum {
                eBeginNow,      ///< in the constructor
                eBeginOnChange  ///< at the first open(), i.e. only if a parameter changes
            };

            /** @brief what a host error from paramEditBegin does */
            enum HostErrorsEnum {
                eHostErrorsThrow,  ///< throws an OFX::Exception::Suite
                eHostErrorsIgnore  ///< best effort: no edit block (std::bad_alloc still throws)
            };

            EditBlock(ParamSet& paramSet, const std::string &name, bool cond = true,
                      BeginEnum begin = eBeginNow, HostErrorsEnum hostErrors = eHostErrorsThrow)
            : _paramSet(paramSet)
            , _name(name)
            , _cond(cond)
            , _ignoreHostErrors(hostErrors == eHostErrorsIgnore)
            , _opened(false)
            , _begun(false)
            {
                if (begin == eBeginNow) {
                    open();
                }
            }

            /** @brief with options, cond true. (Without this overload, the enums would convert to
                bool cond.) */
            EditBlock(ParamSet& paramSet, const std::string &name,
                      BeginEnum begin, HostErrorsEnum hostErrors = eHostErrorsThrow)
            : EditBlock(paramSet, name, true, begin, hostErrors)
            {
            }

            /** @brief ends the edit block if it was begun. It doesn't throw: an exception that leaves
                a destructor calls std::terminate() (destructors are noexcept), and a
                destructor can't report the failure. */
            ~EditBlock()
            {
                if (_begun) {
                    try {
                        _paramSet.endEditBlock();
                    } catch (...) {
                        // the host failed to end the edit block: nothing more can be done here
                    }
                }
            }

            /** @brief begins the edit block (if cond is true) on the first call, does nothing on the
                next ones. With eBeginOnChange, call it before each parameter change. */
            void open()
            {
                if (!_cond || _opened) {
                    return;
                }
                _opened = true; // set first: a failed begin is not retried
                if (_ignoreHostErrors) {
                    try {
                        _paramSet.beginEditBlock(_name);
                    } catch (const OFX::Exception::Suite&) {
                        return; // the host refused it: no edit block
                    }
                } else {
                    _paramSet.beginEditBlock(_name);
                }
                _begun = true;
            }

        private:
            // not copyable: each copy would end the edit block (C.21, R.1)
            EditBlock(const EditBlock &) = delete;
            EditBlock &operator=(const EditBlock &) = delete;
            // pass the BeginEnum first: these would convert the HostErrorsEnum to bool cond
            EditBlock(ParamSet& paramSet, const std::string &name, HostErrorsEnum hostErrors) = delete;
            EditBlock(ParamSet& paramSet, const std::string &name, HostErrorsEnum hostErrors, BeginEnum begin) = delete;

            ParamSet& _paramSet;
            const std::string _name;
            const bool _cond;
            const bool _ignoreHostErrors;
            bool _opened; ///< open() was called
            bool _begun;  ///< the host began the edit block: the destructor ends it
        };
    };
};

// undeclare the protected assign and CC macro
#undef mDeclareProtectedAssignAndCC
#undef mDeclareProtectedAssignAndCCBase

#endif
