// Copyright OpenFX and contributors to the OpenFX project.
// SPDX-License-Identifier: BSD-3-Clause

#include <math.h>
#include <new> // std::bad_alloc
#include <iostream>
#include <algorithm>
#include <atomic>
#include <cassert>
#include <condition_variable>
#include <cstdint>
#include <cstring> // strcmp
#include <mutex>
#include <set>
#include <string>
#include <thread>
#include <utility> // std::move
#include <vector>

// ofx
#include "ofxCore.h"
#include "ofxImageEffect.h"
#ifdef OFX_SUPPORTS_DIALOG
#include "ofxDialog.h"
#endif
#ifdef OFX_EXTENSIONS_VEGAS
#include "ofxSonyVegas.h"
#endif
#ifdef OFX_EXTENSIONS_TUTTLE
#include "tuttle/ofxReadWrite.h"
#endif
#ifdef OFX_EXTENSIONS_NUKE
#include "nuke/fnOfxExtensions.h"
#endif
#ifdef OFX_EXTENSIONS_NATRON
#include "ofxNatron.h"
#endif

// ofx host
#include "ofxhBinary.h"
#include "ofxhPropertySuite.h"
#include "ofxhClip.h"
#include "ofxhParam.h"
#include "ofxhMemory.h"
#include "ofxhImageEffect.h"
#include "ofxhPluginAPICache.h"
#include "ofxhPluginCache.h"
#include "ofxhHost.h"
#include "ofxhImageEffectAPI.h"
#include <sstream>
#include <string_view>
#include "ofxhUtilities.h"
#include "gpu/ofxhGPUSupport.h" // GPU::pluginSupports(), GPU::hostSupports()
#include "ofxParametricParam.h" // kOfxParamHostPropSupportsParametricAnimation, declared by every host
#ifdef OFX_SUPPORTS_PARAMETRIC
#include "ofxhParametricParam.h"
#endif
#ifdef OFX_SUPPORTS_OPENGLRENDER
#include "ofxOpenGLRender.h"
#endif
#include "ofxGPURender.h" // CPU (OFX 1.5.1), Metal texture (next OFX release) and OpenCL images (OFX 1.5) render props
#include "ofxColour.h" // OFX 1.5: colour management
#include "ofxOld.h" // old plugins may rely on deprecated properties being present

#include <string.h>
#include <stdarg.h>

#ifndef OFX_SUPPORTS_MULTITHREAD
#include <cerrno>
#include <exception> // std::terminate()
#include <functional>
#include <memory>
#include <system_error>
#ifdef _WIN32
#include <process.h> // _beginthreadex() (windows.h: from ofxhBinary.h)
#else
#include <pthread.h>
#endif
#endif

namespace OFX {

  namespace Host {

    /// the identifier and version of plugin, for the warnings that are once per plug-in
    static std::string pluginName(const Plugin *plugin)
    {
      return plugin ? plugin->getIdentifier() + " " + std::to_string(plugin->getVersionMajor()) + "." +
        std::to_string(plugin->getVersionMinor()) : std::string("(no plug-in)");
    }

    /// the contexts whose clip preferences fix only the components of the mandated clips, not their
    /// depths or pixel aspect ratio (see Instance::pluginMayNotSetComponents())
    static bool onlyComponentsFixed(const std::string &context)
    {
      return context == kOfxImageEffectContextFilter || context == kOfxImageEffectContextGenerator;
    }

    /// true the first time in the process for plugin (identifier and version) and what (the kind of
    /// warning, and what it names): the warnings that are once per plug-in
    static bool firstTimeFor(const Plugin *plugin, const std::string &what)
    {
      static std::mutex mutex;
      static std::set<std::string> warned;
      std::string key = pluginName(plugin) + '\n' + what;
      std::lock_guard<std::mutex> lock(mutex);
      return warned.insert(std::move(key)).second;
    }

    namespace GPU {

      void warnStrayNeeded(const Property::Set &props, const Plugin *plugin)
      {
        // "needed" is a value of kOfxImageEffectPropOpenGLRenderSupported only: "A host treats a
        // plug-in's "needed" as "true"" for the others (ofxGPURender.h)
        std::string stray;
        for (const char *p : { kOfxImageEffectPropCudaRenderSupported, kOfxImageEffectPropCudaStreamSupported,
                               kOfxImageEffectPropMetalRenderSupported, kOfxImageEffectPropOpenCLRenderSupported }) {
          if (props.getStringProperty(p) == "needed") {
            stray += (stray.empty() ? "k" : ", k") + std::string(p);
          }
        }
        if (stray.empty()) {
          return;
        }
        if (!firstTimeFor(plugin, "stray needed")) {
          return;
        }
        logMessage(LogLevel::Warning, "OFX: warning: " + pluginName(plugin) + ": " + stray + " \"needed\", a value of "
                   "kOfxImageEffectPropOpenGLRenderSupported only: treated as \"true\"");
      }

      void warnStrayNeeded(const ImageEffect::Instance &effect)
      {
        warnStrayNeeded(effect.getProps(), effect.getPlugin());
      }

      bool pluginSupports(const ImageEffect::Instance &effect, const char *prop)
      {
        return pluginSupports(effect.getProps(), effect.getPlugin(), prop);
      }

    } // GPU

    namespace ImageEffect {

      // The per-clip properties of the action arguments are named by a prefix followed by the clip
      // name, e.g. "OfxImageClipPropRoI_Source" for the Source clip (ofxImageEffect.h).
      static const char kClipPropRoIPrefix[] = "OfxImageClipPropRoI_";
      static const char kClipPropFrameRangePrefix[] = "OfxImageClipPropFrameRange_";
#     ifdef OFX_EXTENSIONS_NUKE
      static const char kClipPropFrameRangeViewPrefix[] = "OfxImageClipPropFrameRangeView_";
#     endif
      static const char kClipPropComponentsPrefix[] = "OfxImageClipPropComponents_";
      static const char kClipPropDepthPrefix[] = "OfxImageClipPropDepth_";
      static const char kClipPropPARPrefix[] = "OfxImageClipPropPAR_";
      
      /// properties common on an effect and a descriptor
      static const Property::PropSpec effectDescriptorStuff[] = {
        /* name                                 type                   dim. r/o default value */
        { kOfxPropType,                         Property::eString,     1, true,  kOfxTypeImageEffect },
        { kOfxPropLabel,                        Property::eString,     1, false, "" },
        { kOfxPropShortLabel,                   Property::eString,     1, false, "" },
        { kOfxPropLongLabel,                    Property::eString,     1, false, "" },
        { kOfxPropVersion,                      Property::eInt,        0, false, "0" },
        { kOfxPropVersionLabel,                 Property::eString,     1, false, "" },
        { kOfxPropPluginDescription,            Property::eString,     1, false, "" },
        { kOfxImageEffectPropSupportedContexts, Property::eString,     0, false, "" },
        { kOfxImageEffectPluginPropGrouping,    Property::eString,     1, false, "" },
        { kOfxImageEffectPluginPropObsolete,    Property::eInt,        1, false, "0" },
        { kOfxPluginPropParamPageOrder,         Property::eString,     0, false, "" },
        { kOfxImageEffectPluginPropSingleInstance, Property::eInt,     1, false, "0" },
        { kOfxImageEffectPluginRenderThreadSafety, Property::eString,  1, false, kOfxImageEffectRenderInstanceSafe },
        { kOfxImageEffectPluginPropHostFrameThreading, Property::eInt, 1, false, "1" },
        { kOfxImageEffectPluginPropOverlayInteractV1, Property::ePointer, 1, false, NULL },
        { kOfxImageEffectPluginPropOverlayInteractV2, Property::ePointer, 1, false, NULL },
        { kOfxImageEffectPropSupportsMultiResolution, Property::eInt,  1, false, "1" } ,
        { kOfxImageEffectPropSupportsTiles,     Property::eInt,        1, false, "1" }, 
        { kOfxImageEffectPropTemporalClipAccess, Property::eInt,       1, false, "0" },
        { kOfxImageEffectPropSupportedPixelDepths, Property::eString,  0, false, "" }, 
        { kOfxImageEffectPluginPropFieldRenderTwiceAlways, Property::eInt, 1, false, "1" } ,
        { kOfxImageEffectPropSupportsMultipleClipDepths, Property::eInt, 1, false, "0" },
        { kOfxImageEffectPropSupportsMultipleClipPARs,   Property::eInt, 1, false, "0" },
        { kOfxImageEffectPropClipPreferencesSlaveParam, Property::eString, 0, false, "" },
        { kOfxImageEffectInstancePropSequentialRender, Property::eInt, 1, false, "0" },
        { kOfxImageEffectPropRenderQualityDraft, Property::eInt, 1, false, "0" },
        { kOfxImageEffectPropNoSpatialAwareness, Property::eString, 1, false, "false" },
        { kOfxImageEffectPropColourManagementStyle, Property::eString, 1, false, kOfxImageEffectColourManagementNone },
        { kOfxImageEffectPropColourManagementAvailableConfigs, Property::eString, 0, false, "" },
        { kOfxPluginPropFilePath, Property::eString, 1, true, ""},
        // OFX 1.3, required by the spec on every host: "false" unless the plug-in says otherwise
        { kOfxImageEffectPropOpenGLRenderSupported, Property::eString, 1, false, "false"},
#ifdef OFX_SUPPORTS_OPENGLRENDER
        { kOfxOpenGLPropPixelDepth, Property::eString,  0, false, "" }, 
#endif
        { kOfxImageEffectPropOpenCLRenderSupported, Property::eString, 1, false, "false"},
        { kOfxImageEffectPropCudaRenderSupported, Property::eString, 1, false, "false" },
        { kOfxImageEffectPropCudaStreamSupported, Property::eString, 1, false, "false" },
        { kOfxImageEffectPropMetalRenderSupported, Property::eString, 1, false, "false" },
#ifdef OFX_EXTENSIONS_NUKE
        { kFnOfxImageEffectPropMultiPlanar,   Property::eInt, 1, false, "0" },
        { kFnOfxImageEffectPropPassThroughComponents,   Property::eInt, 1, false, "0" },
        { kFnOfxImageEffectPropViewAware,   Property::eInt, 1, false, "0" },
        { kFnOfxImageEffectPropViewInvariance,   Property::eInt, 1, false, "0" },
        { kFnOfxImageEffectCanTransform,   Property::eInt, 1, false, "0" },
        //{ ".length", Property::eDouble, 1, false, ""}, // Unknown Nuke property
#endif
#ifdef OFX_EXTENSIONS_TUTTLE
        { kTuttleOfxImageEffectPropSupportedExtensions, Property::eString,     0, false, "" },
        { kTuttleOfxImageEffectPropEvaluation, Property::eDouble, 1, false, "-1" },
#endif
#ifdef OFX_EXTENSIONS_VEGAS
        { kOfxProbPluginVegasPresetThumbnail,   Property::eString,     0, false, "" },
        { kOfxImageEffectPropVegasUpliftGUID,   Property::eString,     0, false, "" },
        { kOfxImageEffectPropHelpFile,          Property::eString,     1, false, "" },
        { kOfxImageEffectPropHelpContextID,     Property::eInt,        1, false, "0" },
#endif
#ifdef OFX_EXTENSIONS_NATRON
        { kNatronOfxImageEffectPropChannelSelector, Property::eString, 1, false, kOfxImageComponentRGBA },
        { kNatronOfxImageEffectPropHostMasking, Property::eInt, 1, false, "0" },
        { kNatronOfxImageEffectPropHostMixing, Property::eInt, 1, false, "0" },
        { kNatronOfxImageEffectPropProjectId, Property::eString, 1, true, "" },
        { kNatronOfxImageEffectPropGroupId, Property::eString, 1, true, "" },
        { kNatronOfxImageEffectPropInstanceId, Property::eString, 1, true, "" },
        { kNatronOfxPropDescriptionIsMarkdown, Property::eInt,     1, false, "0" },
        { kNatronOfxImageEffectSelectionRectangle, Property::eDouble,     4, false, "" },
        { kNatronOfxImageEffectPropInViewerContextParamsOrder, Property::eString,     0, false, "" },
        { kNatronOfxImageEffectPropInViewerContextDefaultShortcuts, Property::eString, 0, false, "" },
        { kNatronOfxImageEffectPropInViewerContextShortcutSymbol, Property::eInt, 0, false, "" },
        { kNatronOfxImageEffectPropInViewerContextShortcutHasControlModifier, Property::eInt, 0, false, "" },
        { kNatronOfxImageEffectPropInViewerContextShortcutHasShiftModifier, Property::eInt, 0, false, "" },
        { kNatronOfxImageEffectPropInViewerContextShortcutHasAltModifier, Property::eInt, 0, false, "" },
        { kNatronOfxImageEffectPropInViewerContextShortcutHasMetaModifier, Property::eInt, 0, false, "" },
        { kNatronOfxImageEffectPropInViewerContextShortcutHasKeypadModifier, Property::eInt, 0, false, "" },
        { kOfxImageEffectPropRenderAllPlanes, Property::eInt, 1, false, "0"},
#endif
        // OFX 1.5 / 1.5.1 / next OFX release (after 1.5.1: kOfxImageEffectPropMetalTextureSupported)
        // GPU plug-in descriptor properties, with their spec defaults.
        // These describe what the plug-in can do; they don't advertise any host capability.
        { kOfxImageEffectPropCPURenderSupported, Property::eString, 1, false, "true" },
        { kOfxImageEffectPropMetalTextureSupported, Property::eString, 1, false, "false" },
        { kOfxImageEffectPropOpenCLSupported, Property::eString, 1, false, "false" },
        Property::propSpecEnd
      };

      //
      // Base
      //

      Base::Base(const Property::Set &set) 
        : _properties(set) 
      {}

      Base::Base(const Property::PropSpec * propSpec)
        : _properties(propSpec) 
      {}

      Base::~Base() {}

      /// obtain a handle on this for passing to the C api
      OfxImageEffectHandle Base::getHandle() const {
        return (OfxImageEffectHandle)this;
      }
      
      /// get the properties set
      Property::Set &Base::getProps() {
        return _properties;
      }

      /// get the properties set, const version
      const Property::Set &Base::getProps() const {
        return _properties;
      }

      // The labels fall back as in ClipBase: short and long to the label, the label to the name
      // ("setting kOfxPropLabel will also reset ::kOfxPropShortLabel and ::kOfxPropLongLabel", ofxCore.h).

      const std::string &Base::getShortLabel() const
      {
        const std::string &s = _properties.getStringProperty(kOfxPropShortLabel);
        if(s == "") {
          return getLabel();
        }
        return s;
      }
        
      const std::string &Base::getLabel() const
      {
        const std::string &s = _properties.getStringProperty(kOfxPropLabel);
        if(s == "") {
          return _properties.getStringProperty(kOfxPropName);
        }
        return s;
      }
        
      const std::string &Base::getLongLabel() const
      {
        const std::string &s = _properties.getStringProperty(kOfxPropLongLabel);
        if(s == "") {
          return getLabel();
        }
        return s;
      }

      /// is the given context supported
      bool Base::isContextSupported(const std::string &s) const
      {
        return _properties.findStringPropValueIndex(kOfxImageEffectPropSupportedContexts, s) != -1;
      }

      /// what is the name of the group the plug-in belongs to
      const std::string &Base::getPluginGrouping() const
      {
        return _properties.getStringProperty(kOfxImageEffectPluginPropGrouping);
      }

      /// is the effect single instance
      bool Base::isSingleInstance() const
      {
        return _properties.getIntProperty(kOfxImageEffectPluginPropSingleInstance) != 0;
      }

      /// what is the thread safety on this effect
      const std::string &Base::getRenderThreadSafety() const
      {
        return _properties.getStringProperty(kOfxImageEffectPluginRenderThreadSafety);
      }

      /// should the host attempt to managed multi-threaded rendering if it can
      /// via tiling or some such
      bool Base::getHostFrameThreading() const
      {
        return _properties.getIntProperty(kOfxImageEffectPluginPropHostFrameThreading) != 0;
      }

      /// get the overlay interact main entry if it exists
      OfxPluginEntryPoint *Base::getOverlayInteractMainEntry() const
      {
        if (isOverlayInteractV2()) {
          return getOverlayInteractV2MainEntry();
        }
        return getOverlayInteractV1MainEntry();
      }

      OfxPluginEntryPoint *Base::getOverlayInteractV1MainEntry() const
      {
        return (OfxPluginEntryPoint *)(_properties.getPointerProperty(kOfxImageEffectPluginPropOverlayInteractV1));
      }

      OfxPluginEntryPoint *Base::getOverlayInteractV2MainEntry() const
      {
        if (!_properties.fetchProperty(kOfxImageEffectPluginPropOverlayInteractV2, true)) {
          return NULL;
        }
        return (OfxPluginEntryPoint *)(_properties.getPointerProperty(kOfxImageEffectPluginPropOverlayInteractV2));
      }

      bool Base::isOverlayInteractV2() const
      {
        if (!gImageEffectHost || !gImageEffectHost->supportsDrawSuite() || getOverlayInteractV2MainEntry() == NULL) {
          return false;
        }
        // both entries: the host's choice (Host::preferOverlayInteractV1())
        return !(gImageEffectHost->preferOverlayInteractV1() && getOverlayInteractV1MainEntry() != NULL);
      }

      /// does the effect support images of differing sizes
      bool Base::supportsMultiResolution() const
      {
        return _properties.getIntProperty(kOfxImageEffectPropSupportsMultiResolution) != 0;
      }

      /// does the effect support tiled rendering
      bool Base::supportsTiles() const
      {
        return _properties.getIntProperty(kOfxImageEffectPropSupportsTiles) != 0;
      }

      /// does this effect need random temporal access
      bool Base::temporalAccess() const
      {
        return _properties.getIntProperty(kOfxImageEffectPropTemporalClipAccess) != 0;
      }

      /// is the given RGBA/A pixel depth supported by the effect
      bool Base::isPixelDepthSupported(const std::string &s) const
      {
        return _properties.findStringPropValueIndex(kOfxImageEffectPropSupportedPixelDepths, s) != -1;
      }

#ifdef OFX_SUPPORTS_OPENGLRENDER
      /// is the given RGBA/A OpenGL pixel depth supported by the effect
      bool Base::isOpenGLPixelDepthSupported(const std::string &s) const
      {
        // if property is empty, all depths are supported
        return _properties.getDimension(kOfxOpenGLPropPixelDepth) == 0 || _properties.findStringPropValueIndex(kOfxOpenGLPropPixelDepth, s) != -1;
      }
#endif

      /// when field rendering, does the effect need to be called
      /// twice to render a frame in all Base::circumstances (with different fields)
      bool Base::fieldRenderTwiceAlways() const
      {
        return _properties.getIntProperty(kOfxImageEffectPluginPropFieldRenderTwiceAlways) != 0;
      }
        
      /// does the effect support multiple clip depths
      bool Base::supportsMultipleClipDepths() const
      {
        return _properties.getIntProperty(kOfxImageEffectPropSupportsMultipleClipDepths) != 0;
      }
        
      /// does the effect support multiple clip pixel aspect ratios
      bool Base::supportsMultipleClipPARs() const
      {
        return _properties.getIntProperty(kOfxImageEffectPropSupportsMultipleClipPARs) != 0;
      }
        
      /// does changing the named param re-tigger a clip preferences action
      bool Base::isClipPreferencesSlaveParam(const std::string &s) const
      {
        return _properties.findStringPropValueIndex(kOfxImageEffectPropClipPreferencesSlaveParam, s) != -1;
      }

        
      /// does the effect require sequential render
      bool Base::requiresSequentialRender() const
      {
        return _properties.getIntProperty(kOfxImageEffectInstancePropSequentialRender) == 1;
      }
        
      /// does the effect prefer sequential render
      bool Base::prefersSequentialRender() const
      {
        return _properties.getIntProperty(kOfxImageEffectInstancePropSequentialRender) != 0;
      }
        
      /// does the effect support render quality
      bool Base::supportsRenderQuality() const
      {
        return _properties.getIntProperty(kOfxImageEffectPropRenderQualityDraft) != 0;
      }

#ifdef OFX_EXTENSIONS_NUKE
      /// does this effect handle transform effects
      bool Base::canTransform() const
      {
        return _properties.getIntProperty(kFnOfxImageEffectCanTransform) != 0;
      }
        
      bool Base::isMultiPlanar() const
      {
        return _properties.getIntProperty(kFnOfxImageEffectPropMultiPlanar) != 0;
      }
        
#ifdef OFX_EXTENSIONS_NATRON
      bool Base::isHostMaskingEnabled() const
      {
        return _properties.getIntProperty(kNatronOfxImageEffectPropHostMasking) != 0;
      }
        
      bool Base::isHostMixingEnabled() const
      {
        return _properties.getIntProperty(kNatronOfxImageEffectPropHostMixing) != 0;
      }
#endif
        
      Base::OfxPassThroughLevelEnum Base::getPassThroughForNonRenderedPlanes() const
      {
          
          int p =  _properties.getIntProperty(kFnOfxImageEffectPropPassThroughComponents);
          if (p == 2) {
              return Base::ePassThroughLevelEnumRenderAllRequestedPlanes;
          }
          if (!isMultiPlanar()) {
              return Base::ePassThroughLevelEnumPassThroughAllNonRenderedPlanes;
          }
          if (p == 0) {
              return Base::ePassThroughLevelEnumBlockAllNonRenderedPlanes;
          } else if (p == 1) {
              return Base::ePassThroughLevelEnumPassThroughAllNonRenderedPlanes;
          } else {
              return Base::ePassThroughLevelEnumPassThroughAllNonRenderedPlanes;
          }
      }
        
      bool Base::isViewAware() const
      {
        return _properties.getIntProperty(kFnOfxImageEffectPropViewAware) != 0;
      }
        
      int Base::getViewInvariance() const
      {
        return _properties.getIntProperty(kFnOfxImageEffectPropViewInvariance);
      }
#endif

      bool Base::isObsolete() const
      {
        return _properties.getIntProperty(kOfxImageEffectPluginPropObsolete) != 0;
      }

#ifdef OFX_EXTENSIONS_NATRON
      GPUPreference Base::getGPUPreference() const
      {
        const Property::Int *p = _properties.fetchIntProperty(kNatronOfxImageEffectPropGPUPreference, true);
        switch (p ? p->getValue() : 0) {
        case 1: return GPUPreference::InChain;
        case 2: return GPUPreference::CPU;
        default: return GPUPreference::Alone;
        }
      }

      bool Base::isPluginDescriptionInMarkdown() const
      {
        return _properties.getIntProperty(kNatronOfxPropDescriptionIsMarkdown) != 0;
      }

      void Base::getPluginDefaultShortcuts(std::list<PluginShortcut>* shortcuts) const
      {
        if (!shortcuts) {
          return;
        }
        const int nIds = _properties.getDimension(kNatronOfxImageEffectPropInViewerContextDefaultShortcuts);
        const int nSyms = _properties.getDimension(kNatronOfxImageEffectPropInViewerContextShortcutSymbol);
        const int nCtrl = _properties.getDimension(kNatronOfxImageEffectPropInViewerContextShortcutHasControlModifier);
        const int nShift = _properties.getDimension(kNatronOfxImageEffectPropInViewerContextShortcutHasShiftModifier);
        const int nAlt = _properties.getDimension(kNatronOfxImageEffectPropInViewerContextShortcutHasAltModifier);
        const int nMeta = _properties.getDimension(kNatronOfxImageEffectPropInViewerContextShortcutHasMetaModifier);
        const int nKeypad = _properties.getDimension(kNatronOfxImageEffectPropInViewerContextShortcutHasKeypadModifier);

        // Invalid properties
        if (nIds != nSyms || nIds != nCtrl || nIds != nShift || nIds != nAlt || nIds != nMeta || nIds != nKeypad) {
          return;
        }

        for (int i = 0; i < nIds; ++i) {
          PluginShortcut p;
          p.shortcutID = _properties.getStringProperty(kNatronOfxImageEffectPropInViewerContextDefaultShortcuts, i);
          p.symbol = _properties.getIntProperty(kNatronOfxImageEffectPropInViewerContextShortcutSymbol, i);
          p.hasCtrlModifier = _properties.getIntProperty(kNatronOfxImageEffectPropInViewerContextShortcutHasControlModifier, i);
          p.hasShiftModifier = _properties.getIntProperty(kNatronOfxImageEffectPropInViewerContextShortcutHasShiftModifier, i);
          p.hasAltModifier = _properties.getIntProperty(kNatronOfxImageEffectPropInViewerContextShortcutHasAltModifier, i);
          p.hasMetaModifier = _properties.getIntProperty(kNatronOfxImageEffectPropInViewerContextShortcutHasMetaModifier, i);
          p.hasKeypadModifier = _properties.getIntProperty(kNatronOfxImageEffectPropInViewerContextShortcutHasKeypadModifier, i);
          shortcuts->push_back(p);
        }

      }

      // Get a list of the parameters name that are to be displayed in the viewport
      void Base::getInViewportParametersName(std::list<std::string>* parameterNames) const
      {
        if (!parameterNames) {
          return;
        }
        const int nItems = _properties.getDimension(kNatronOfxImageEffectPropInViewerContextParamsOrder);
        for (int i = 0; i < nItems; ++i) {
          std::string paramName = _properties.getStringProperty(kNatronOfxImageEffectPropInViewerContextParamsOrder, i);
          parameterNames->push_back(paramName);
        }
      }

      // Update the selection rectangle property
      void Base::setSelectionRectangleState(double x1, double y1, double x2, double y2)
      {
        _properties.setDoubleProperty(kNatronOfxImageEffectSelectionRectangle, x1, 0);
        _properties.setDoubleProperty(kNatronOfxImageEffectSelectionRectangle, y1, 1);
        _properties.setDoubleProperty(kNatronOfxImageEffectSelectionRectangle, x2, 2);
        _properties.setDoubleProperty(kNatronOfxImageEffectSelectionRectangle, y2, 3);
      }

#endif // OFX_EXTENSIONS_NATRON
      ////////////////////////////////////////////////////////////////////////////////
      // descriptor

      /// the properties that a descriptor, and so its instances, have only if the host supports them
      static void addHostDependentProperties(Property::Set &properties)
      {
#ifdef OFX_EXTENSIONS_NATRON
        // "Any other host must not have it there, so that setting it fails" (ofxNatron.h)
        if (gImageEffectHost->getProperties().getIntProperty(kNatronOfxImageEffectPropGPUPreference) != 0) {
          properties.createProperty({ kNatronOfxImageEffectPropGPUPreference, Property::eInt, 1, false, "0" });
        }
#else
        (void)properties;
#endif
      }

      // The labels default to the plug-in identifier: ofxCore.h, kOfxPropLabel: "Default - the
      // ::kOfxPropName the object was created with", and kOfxPropShortLabel, kOfxPropLongLabel:
      // "Default - initially ::kOfxPropName, but will be reset if ::kOfxPropLabel is changed". An
      // effect descriptor has no kOfxPropName: the identifier is what it was created with.
      Descriptor::Descriptor(Plugin *plug) 
        : Base(effectDescriptorStuff)
        , _plugin(plug)
        , _labelHook(_properties)
      {
        Property::addLabelProperties(_properties, plug->getIdentifier(), _labelHook);
        addHostDependentProperties(_properties);
        _properties.setStringProperty(kOfxPluginPropFilePath, plug->getBinary()->getBundlePath());
        gImageEffectHost->initDescriptor(this);
      }

      Descriptor::Descriptor(const Descriptor &other, Plugin *plug) 
        : Base(other._properties)
        , _plugin(plug)
        , _labelHook(_properties)
      {
        linkLabels(); // (the labels and their defaults are copied)
        _properties.setStringProperty(kOfxPluginPropFilePath, plug->getBinary()->getBundlePath());
        gImageEffectHost->initDescriptor(this);
      }

      Descriptor::Descriptor(const std::string &bundlePath, Plugin *plug) 
        : Base(effectDescriptorStuff) 
        , _plugin(plug)
        , _labelHook(_properties)
      {
        Property::addLabelProperties(_properties, plug ? plug->getIdentifier() : std::string(), _labelHook);
        addHostDependentProperties(_properties);
        _properties.setStringProperty(kOfxPluginPropFilePath, bundlePath);
        gImageEffectHost->initDescriptor(this);
      }

      void Descriptor::linkLabels()
      {
        _labelHook.link(kOfxPropLabel, kOfxPropShortLabel);
        _labelHook.link(kOfxPropLabel, kOfxPropLongLabel);
      }

      Descriptor::~Descriptor()	
      {	
        for(std::map<std::string, ClipDescriptor*>::iterator it = _clips.begin(); it != _clips.end(); ++it)	
          delete it->second;
        _clips.clear();
      }		


      /// create a new clip and add this to the clip map
      ClipDescriptor *Descriptor::defineClip(const std::string &name) {
        ClipDescriptor *c = new ClipDescriptor(name);
        _clips[name] = c;
        _clipsByOrder.push_back(c);
        return c;
      }

      /// implemented for Param::SetDescriptor
      Property::Set &Descriptor::getParamSetProps()
      {
        return _properties;
      }

      /// get the interact description, this will also call describe on the interact
      Interact::Descriptor &Descriptor::getOverlayDescriptor(int bitDepthPerComponent, bool hasAlpha)
      {
        if(_overlayDescriptor.getState() == Interact::eUninitialised) {
          // OK, we need to describe it, set the entry point and describe away
          _overlayDescriptor.setEntryPoint(getOverlayInteractMainEntry());
          _overlayDescriptor.describe(bitDepthPerComponent, hasAlpha);
        }

        return _overlayDescriptor;
      }

      /// get the clips
      const std::map<std::string, ClipDescriptor*> &Descriptor::getClips() const {
        return _clips;
      }

      void Descriptor::addClip(const std::string &name, ClipDescriptor *clip) {
        _clips[name] = clip;
        _clipsByOrder.push_back(clip);
      }

      //
      // Instance
      //

      /// see ThumbnailRenderScope (ofxhImageEffect.h)
      static const Property::PropSpec ofx15ThumbnailRenderArgs[] = {
        { kOfxImageEffectPropThumbnailRender, Property::eString, 1, true, "false" },
        Property::propSpecEnd
      };

      /// OFX 1.5.1: kOfxImageEffectPropNoSpatialAwareness is in the inArgs of BeginSequenceRender
      /// and Render: "The host will indicate this type of render by setting
      /// kOfxImageEffectPropNoSpatialAwareness to "true" in the arguments passed to
      /// kOfxImageEffectActionBeginSequenceRender and kOfxImageEffectActionRender".
      static const Property::PropSpec ofx151NoSpatialAwarenessArgs[] = {
        { kOfxImageEffectPropNoSpatialAwareness, Property::eString, 1, true, "false" },
        Property::propSpecEnd
      };

      /// see ThumbnailRenderScope
      static thread_local bool gThumbnailRenderThread = false;

      ThumbnailRenderScope::ThumbnailRenderScope(bool thumbnail)
        : _previous(gThumbnailRenderThread)
      {
        gThumbnailRenderThread = thumbnail;
      }

      ThumbnailRenderScope::~ThumbnailRenderScope()
      {
        gThumbnailRenderThread = _previous;
      }

      bool ThumbnailRenderScope::isActive()
      {
        return gThumbnailRenderThread;
      }

      bool isThumbnailRenderThread()
      {
        return gThumbnailRenderThread;
      }

      void setThumbnailRenderArg(Property::Set &inArgs)
      {
        inArgs.setStringProperty(kOfxImageEffectPropThumbnailRender, gThumbnailRenderThread ? "true" : "false");
      }

      void setThumbnailRenderArg(Property::Set &inArgs, const Instance *effect)
      {
        const bool thumbnail = effect ? effect->isThumbnailRender() : gThumbnailRenderThread;
        inArgs.setStringProperty(kOfxImageEffectPropThumbnailRender, thumbnail ? "true" : "false");
      }

#ifndef OFX_SUPPORTS_MULTITHREAD
      /// HostSupport's own multi-thread suite (setNumThreads()): the thread function that this
      /// thread runs, if any. Index 0 when it runs none: "If there are no threads currently
      /// spawned, then this function will set threadIndex to 0" (ofxMultiThread.h, multiThreadIndex).
      struct ThreadFunctionState {
        bool inside = false;     ///< in a thread function of multiThread() (multiThreadIsSpawnedThread())
        unsigned int index = 0;  ///< its index (multiThreadIndex())
      };
      static thread_local ThreadFunctionState gThreadFunction;

      /// gThreadFunction is state while the scope lives (restored after; an automatic object)
      class ThreadFunctionScope {
      public:
        explicit ThreadFunctionScope(ThreadFunctionState state) : _saved(gThreadFunction) { gThreadFunction = state; }
        ~ThreadFunctionScope() { gThreadFunction = _saved; }
        ThreadFunctionScope(const ThreadFunctionScope &) = delete;
        ThreadFunctionScope &operator=(const ThreadFunctionScope &) = delete;
      private:
        ThreadFunctionState _saved;
      };

#ifdef OFX_SUPPORTS_OPENGLRENDER
      /// the innermost render action of this thread (beginRenderAction(), renderAction(),
      /// endRenderAction()) is an OpenGL one (openGLRender):
      /// the multi-thread suite then runs the thread functions on this thread, where the context is
      static thread_local bool gOpenGLRenderThread = false;

      /// gOpenGLRenderThread is openGL while the scope lives (restored after; an automatic object)
      class OpenGLRenderThreadScope {
      public:
        explicit OpenGLRenderThreadScope(bool openGL) : _saved(gOpenGLRenderThread) { gOpenGLRenderThread = openGL; }
        ~OpenGLRenderThreadScope() { gOpenGLRenderThread = _saved; }
        OpenGLRenderThreadScope(const OpenGLRenderThreadScope &) = delete;
        OpenGLRenderThreadScope &operator=(const OpenGLRenderThreadScope &) = delete;
      private:
        bool _saved;
      };
#endif
#endif // !OFX_SUPPORTS_MULTITHREAD

      /// see GPURenderScope: the innermost scope of the thread
      static thread_local GPURenderScope *gGPURenderScope = nullptr;

      GPURenderScope::GPURenderScope(const Instance &effect, API api, void *queue)
        : _effect(effect), _api(api), _queue(api == API::CPU ? nullptr : queue), _previous(gGPURenderScope)
        , _thread(std::this_thread::get_id())
      {
        gGPURenderScope = this;
      }

      GPURenderScope::~GPURenderScope()
      {
        // an automatic object: destroyed on its own thread, innermost first
        assert(gGPURenderScope == this && std::this_thread::get_id() == _thread);
        gGPURenderScope = _previous;
      }

      bool gpuRenderFailed(OfxStatus st)
      {
        return st == kOfxStatGPURenderFailed || st == kOfxStatGPUOutOfMemory || st == kOfxStatErrMemory;
      }

      /// a Warning, once per plug-in (identifier and version) in the process: the plug-in's prop
      /// is "needed", and its kOfxImageEffectPropCPURenderSupported is an explicit "true"
      static void warnNeededAndCPU(const Instance &effect, const char *prop)
      {
        if (firstTimeFor(effect.getPlugin(), std::string("needed and CPU ") + prop)) {
          logMessage(LogLevel::Warning, "OFX: warning: " + pluginName(effect.getPlugin()) + ": k" + prop + " is \"needed\" (it can't render on the CPU) "
                     "but it set kOfxImageEffectPropCPURenderSupported to \"true\": CPU renders are allowed");
        }
      }

      bool canRenderOnCPU(const Instance &effect)
      {
        // kOfxImageEffectPropOpenGLRenderSupported "needed": "this means that an plug-in has to have
        // OpenGL support, without which it cannot work" (ofxGPURender.h). The other render support
        // properties have no "needed": a host treats it as "true" (#529)
        const Property::Set &props = effect.getProps();
        const std::string &cpu = props.getStringProperty(kOfxImageEffectPropCPURenderSupported);
        if (cpu == "false") {
          return false;
        }
        if (props.getStringProperty(kOfxImageEffectPropOpenGLRenderSupported) != "needed") {
          return true;
        }
        const Property::Property *explicitCPU = props.fetchProperty(kOfxImageEffectPropCPURenderSupported, true);
        if (cpu != "true" || !explicitCPU || !explicitCPU->isSetByPlugin()) {
          return false;
        }
        warnNeededAndCPU(effect, kOfxImageEffectPropOpenGLRenderSupported);
        return true;
      }

      bool canRenderOnHost(const Descriptor &descriptor, std::string &reason)
      {
        const Property::Set &props = descriptor.getProps();
        GPU::warnStrayNeeded(props, descriptor.getPlugin());
        // OpenGL "needed": "this means that an plug-in has to have OpenGL support, without which it
        // cannot work" (ofxGPURender.h): not offered by a host whose OpenGL isn't "true", whatever
        // its kOfxImageEffectPropCPURenderSupported (as canRenderOnCPU() but without its exception
        // for the plug-in's own CPU "true": a descriptor read from the plug-in cache doesn't keep
        // Property::isSetByPlugin(), and a fresh and a cached scan must agree)
        if (props.getStringProperty(kOfxImageEffectPropOpenGLRenderSupported) == "needed" &&
            !GPU::hostSupports(kOfxImageEffectPropOpenGLRenderSupported)) {
          reason = "its kOfxImageEffectPropOpenGLRenderSupported is \"needed\", and the host's isn't \"true\"";
          return false;
        }
        if (props.getStringProperty(kOfxImageEffectPropCPURenderSupported) != "false") {
          return true;
        }
        // "A host SHOULD NOT offer a plug-in that sets this property to "false" if none of these
        // GPU APIs is supported by both the host (on its descriptor) and the plug-in"
        // (kOfxImageEffectPropCPURenderSupported, ofxGPURender.h). The render support properties:
        // "true" or "needed" (GPU::pluginSupports()); Metal textures and OpenCL Images: "true" only
        for (const char *prop : { kOfxImageEffectPropOpenGLRenderSupported, kOfxImageEffectPropCudaRenderSupported,
                                  kOfxImageEffectPropMetalRenderSupported, kOfxImageEffectPropOpenCLRenderSupported }) {
          if (GPU::pluginSupports(props, descriptor.getPlugin(), prop) && GPU::hostSupports(prop)) {
            return true;
          }
        }
        for (const char *prop : { kOfxImageEffectPropMetalTextureSupported, kOfxImageEffectPropOpenCLSupported }) {
          if (props.getStringProperty(prop) == "true" && GPU::hostSupports(prop)) {
            return true;
          }
        }
        reason = "its kOfxImageEffectPropCPURenderSupported is \"false\", and the host supports none of its GPU APIs";
        return false;
      }

      bool cudaStreamsSupported(const Instance &effect)
      {
        return GPU::pluginSupports(effect, kOfxImageEffectPropCudaStreamSupported) &&
          GPU::hostSupports(kOfxImageEffectPropCudaStreamSupported);
      }

      const GPURenderScope *GPURenderScope::find(const Instance &effect)
      {
        for (const GPURenderScope *s = gGPURenderScope; s; s = s->_previous) {
          if (&s->_effect == &effect) {
            return s;
          }
        }
        return nullptr;
      }

      const GPURenderScope *GPURenderScope::current()
      {
        return gGPURenderScope;
      }

      /// kOfxImageEffectPropOpenCLEnabled, kOfxImageEffectPropOpenCLCommandQueue,
      /// kOfxImageEffectPropMetalEnabled, kOfxImageEffectPropMetalTextureEnabled,
      /// kOfxImageEffectPropMetalCommandQueue and kOfxImageEffectPropCudaEnabled of the inArgs of
      /// BeginSequenceRender, Render and EndSequenceRender (which have them), and
      /// kOfxImageEffectPropCudaStream, created in the inArgs only for a CUDA render with a stream
      /// when the host and the plug-in both support CUDA streams: it "will only be set if the host
      /// and plug-in both support CUDA streams". See GPURenderScope
      static void setGPURenderArgs(Property::Set &inArgs, const Instance &effect)
      {
        const GPURenderScope *scope = GPURenderScope::find(effect);
        const bool openCL = scope && scope->api() == GPURenderScope::API::OpenCL;
        const bool metal = scope && scope->api() == GPURenderScope::API::Metal;
        const bool metalTextures = scope && scope->api() == GPURenderScope::API::MetalTextures;
        const bool cuda = scope && scope->api() == GPURenderScope::API::CUDA;
        inArgs.setIntProperty(kOfxImageEffectPropOpenCLEnabled, openCL ? 1 : 0);
        inArgs.setPointerProperty(kOfxImageEffectPropOpenCLCommandQueue, openCL ? scope->queue() : nullptr);
        // "For a given action the host MUST set at most one of the two enabled properties"
        inArgs.setIntProperty(kOfxImageEffectPropMetalEnabled, metal ? 1 : 0);
        inArgs.setIntProperty(kOfxImageEffectPropMetalTextureEnabled, metalTextures ? 1 : 0);
        inArgs.setPointerProperty(kOfxImageEffectPropMetalCommandQueue, metal || metalTextures ? scope->queue() : nullptr);
        inArgs.setIntProperty(kOfxImageEffectPropCudaEnabled, cuda ? 1 : 0);
        // ofxGPURender.h, kOfxImageEffectPropCudaStream: "This property will only be set if the host
        // and plug-in both support CUDA streams." Otherwise it is absent: a plug-in that finds it
        // would enqueue its work on it and not wait for it ("If not set: the plug-in SHOULD ensure
        // that any asynchronous operations it enqueues have completed before returning").
        if (cuda && scope->queue() && cudaStreamsSupported(effect)) {
          static const Property::PropSpec stream = { kOfxImageEffectPropCudaStream, Property::ePointer, 1, true, NULL };
          inArgs.createProperty(stream);
          inArgs.setPointerProperty(kOfxImageEffectPropCudaStream, scope->queue());
        }
      }

      bool Instance::isNoSpatialAwarenessRender() const
      {
        return false;
      }

      void Instance::setNoSpatialAwarenessArg(Property::Set &inArgs) const
      {
        // only plug-ins that declared they can render without spatial awareness may be asked to:
        // "false - the plugin cannot render without spatial awareness and the host should bypass it
        // for renders that require no spatial awareness."
        const bool canDo = getProps().getStringProperty(kOfxImageEffectPropNoSpatialAwareness) == "true";
        inArgs.setStringProperty(kOfxImageEffectPropNoSpatialAwareness,
                                 (canDo && isNoSpatialAwarenessRender()) ? "true" : "false");
      }

      bool Instance::isThumbnailRender() const
      {
        return ThumbnailRenderScope::isActive();
      }

      std::string Instance::getBehaviourWhenUnlicensed() const
      {
        return std::string();
      }

      static const Property::PropSpec unlicensedBehaviourArgs[] = {
        { kOfxImageEffectPropBehaviourWhenUnlicensed, Property::eString, 1, true, "" },
        Property::propSpecEnd
      };

      void Instance::setBehaviourWhenUnlicensedArg(Property::Set &inArgs) const
      {
        const std::string behaviour = getBehaviourWhenUnlicensed();
        if (behaviour != kOfxUnlicensedContinue && behaviour != kOfxUnlicensedFail) {
          return;
        }
        inArgs.addProperties(unlicensedBehaviourArgs);
        inArgs.setStringProperty(kOfxImageEffectPropBehaviourWhenUnlicensed, behaviour);
      }

      /// next OFX release, after 1.5.1: kOfxImageEffectPropMetalTextureEnabled is in the inArgs of
      /// Render, BeginSequenceRender and EndSequenceRender (0: images are not Metal textures).
      static const Property::PropSpec ofx15MetalTextureArgs[] = {
        { kOfxImageEffectPropMetalTextureEnabled, Property::eInt, 1, true, "0" },
        Property::propSpecEnd
      };

      bool hostSupportsKeyModifiers()
      {
        if (!gImageEffectHost) {
          return false;
        }
        return gImageEffectHost->getProperties().getIntProperty(kOfxInteractHostPropSupportsKeyModifiers) != 0;
      }

      namespace {
        /// an action argument that the host must offer (hostOffersActionArg()): what it needs
        struct OfferedArg {
          std::string_view prop;
          const char *suite;     ///< the host's fetchSuite() gives this suite, at suiteVersion
          int suiteVersion;
          const char *hostProp;  ///< or (no suite) the host descriptor has this property, whatever its value
        };

        /// the offered action arguments. The host profiles of the sample hosts
        /// (ofxhHostProfiles.h) remove the host properties of OFX 1.5 from the descriptor, and
        /// those of OFX 1.2 to 1.4 with OFX 1.1: an argument is passed to a host whose
        /// descriptor has the host property of its feature
        constexpr OfferedArg kOfferedActionArgs[] = {
          // OFX 1.5 GPU renders ("all 0 or missing" without a GPU API, ofxGPURender.h)
          { kOfxImageEffectPropOpenCLEnabled, nullptr, 0, kOfxImageEffectPropOpenCLRenderSupported },
          { kOfxImageEffectPropOpenCLCommandQueue, nullptr, 0, kOfxImageEffectPropOpenCLRenderSupported },
          { kOfxImageEffectPropCudaEnabled, nullptr, 0, kOfxImageEffectPropCudaRenderSupported },
          { kOfxImageEffectPropCudaStream, nullptr, 0, kOfxImageEffectPropCudaStreamSupported },
          { kOfxImageEffectPropMetalEnabled, nullptr, 0, kOfxImageEffectPropMetalRenderSupported },
          { kOfxImageEffectPropMetalCommandQueue, nullptr, 0, kOfxImageEffectPropMetalRenderSupported },
          { kOfxImageEffectPropMetalTextureEnabled, nullptr, 0, kOfxImageEffectPropMetalTextureSupported },
          // OFX 1.5.1, as kOfxImageEffectPropCPURenderSupported ("introduced: 1.5.1")
          { kOfxImageEffectPropThumbnailRender, nullptr, 0, kOfxImageEffectPropCPURenderSupported },
          { kOfxImageEffectPropNoSpatialAwareness, nullptr, 0, kOfxImageEffectPropCPURenderSupported },
          // OFX 1.2 to 1.4 (an OFX 1.1 host has none)
          { kOfxImageEffectPropSequentialRenderStatus, nullptr, 0, kOfxImageEffectInstancePropSequentialRender },
          { kOfxImageEffectPropInteractiveRenderStatus, nullptr, 0, kOfxImageEffectInstancePropSequentialRender },
          { kOfxImageEffectPropOpenGLEnabled, nullptr, 0, kOfxImageEffectPropOpenGLRenderSupported },
          { kOfxImageEffectPropRenderQualityDraft, nullptr, 0, kOfxImageEffectPropRenderQualityDraft },
#     ifdef OFX_EXTENSIONS_NUKE
          // the views are in the plane suite V2 ("adds support for views", fnOfxExtensions.h)
          { kFnOfxImageEffectPropView, kFnOfxImageEffectPlaneSuite, 2, nullptr },
          { kOfxImageEffectPropRenderPlanes, kFnOfxImageEffectPlaneSuite, 2, nullptr },
          { kOfxImageEffectPropIdentityPlane, kFnOfxImageEffectPlaneSuite, 2, nullptr },
#     endif
#     ifdef OFX_EXTENSIONS_VEGAS
          // the stereoscopic suite stands for the whole Vegas extension, render quality included
          { kOfxImageEffectPropRenderView, kOfxVegasStereoscopicImageEffectSuite, 1, nullptr },
          { kOfxImageEffectPropViewsToRender, kOfxVegasStereoscopicImageEffectSuite, 1, nullptr },
          { kOfxImageEffectPropRenderQuality, kOfxVegasStereoscopicImageEffectSuite, 1, nullptr },
#     endif
#     ifdef OFX_EXTENSIONS_NATRON
          { kNatronOfxImageEffectPropOpenGLContextData, nullptr, 0, kNatronOfxHostIsNatron },
          { kNatronOfxPropPickerColour, nullptr, 0, kNatronOfxHostIsNatron },
          { kOfxInteractPropScreenPixelRatio, nullptr, 0, kNatronOfxHostIsNatron },
          { kNatronOfxInteractPropDrawSuiteShadows, nullptr, 0, kNatronOfxHostIsNatron },
          { kNatronOfxImageEffectPropTransformEdges, nullptr, 0, kNatronOfxImageEffectHostPropSupportsTransformEdges },
#     endif
        };

        bool hostOffers(const OfferedArg &arg)
        {
          if (arg.suite) {
            return gImageEffectHost->fetchSuite(arg.suite, arg.suiteVersion) != nullptr;
          }
          return gImageEffectHost->getProperties().fetchProperty(arg.hostProp) != nullptr;
        }

        /// the offered action argument prop, or NULL if prop isn't one of them
        const OfferedArg *findOfferedArg(std::string_view prop)
        {
          for (const OfferedArg &arg : kOfferedActionArgs) {
            if (arg.prop == prop) {
              return &arg;
            }
          }
          return nullptr;
        }
      }

      bool hostOffersActionArg(const char *prop)
      {
        if (!gImageEffectHost || !prop) {
          return true;
        }
        const OfferedArg *arg = findOfferedArg(prop);
        return !arg || hostOffers(*arg);
      }

      void removeUnofferedActionArgs(Property::Set &args)
      {
        if (!gImageEffectHost) {
          return;
        }
        // (called at every action: scanning the table for each arg allocates nothing, and is
        // faster than looking up the whole table in args)
        const Property::PropertyMap &props = args.getProperties();
        for (auto it = props.begin(); it != props.end();) {
          const std::string &name = (it++)->first; // (removing it leaves the next iterator valid)
          const OfferedArg *arg = findOfferedArg(name);
          if (arg && !hostOffers(*arg)) {
            args.removeProperty(name);
          }
        }
      }

      static const Property::PropSpec effectInstanceStuff[] = {
        /* name                                 type                   dim.   r/o    default value */
        { kOfxImageEffectPropContext,           Property::eString,     1, true, "" },
        { kOfxPropInstanceData,                 Property::ePointer,    1, false, NULL },
        // "plugin instance, (read only)" (ofxImageEffect.h, OFX 1.5.1)
        { kOfxImageEffectPropPluginHandle,      Property::ePointer,    1, true,  NULL },
        { kOfxImageEffectPropProjectSize,       Property::eDouble,     2, true,  "0" },
        { kOfxImageEffectPropProjectOffset,     Property::eDouble,     2, true,  "0" },
        { kOfxImageEffectPropProjectExtent,     Property::eDouble,     2, true,  "0" },
        { kOfxImageEffectPropProjectPixelAspectRatio, Property::eDouble, 1, true,  "0" },
        { kOfxImageEffectInstancePropEffectDuration, Property::eDouble, 1, true,  "0" },
        { kOfxImageEffectPropFrameRate ,        Property::eDouble,     1, true,  "0" },
        { kOfxPropIsInteractive,                Property::eInt,        1, true, "0" },
#     ifdef kOfxImageEffectPropInAnalysis
        { kOfxImageEffectPropInAnalysis,        Property::eInt,        1, false, "0" }, // removed in OFX 1.4
#     endif
#     ifdef OFX_EXTENSIONS_NUKE
        //{ ".verbosityProp",                Property::eInt,        2, true, "0" }, // Unknown Nuke property
#     endif
#     ifdef OFX_EXTENSIONS_VEGAS
        { kOfxImageEffectPropVegasContext,      Property::eString,     1, true, "" },
#     endif
#     ifdef OFX_EXTENSIONS_NATRON
        { kNatronOfxExtraCreatedPlanes,         Property::eString,    0, true, ""},
#     endif
        Property::propSpecEnd
      };

      Instance::Instance(ImageEffectPlugin* plugin,
                         Descriptor         &other, 
                         const std::string  &context,
                         bool               interactive) 
        : Base(other)
        , _plugin(plugin)
        , _context(context)
        , _descriptor(&other)
        , _interactive(interactive)
        , _created(false)
        , _ownsData(true)
        , _clipPrefsDirty(true)
        , _continuousSamples(false)
        , _frameVarying(false)
        , _outputFrameRate(24)
        , _outputPixelAspectRatio(1.)
#ifdef OFX_EXTENSIONS_NATRON
        , _outputFormat()
#endif
      {
        // this will add parameters that are needed in an instance but not a Descriptor
        _properties.addProperties(effectInstanceStuff);
        // the descriptor's kOfxPropType was copied by Base(other): an instance handle is
        // kOfxTypeImageEffectInstance ("Used as a value for ::kOfxPropType on image effect instance
        // handles", ofxImageEffect.h)
        _properties.setStringProperty(kOfxPropType, kOfxTypeImageEffectInstance);

        // OFX 1.5: on the instance, kOfxImageEffectPropColourManagementStyle is the style
        // chosen by the host ("The chosen style must be set by the host using this property
        // on an image effect instance"), not the plug-in's capability copied from the
        // descriptor. A host that doesn't do colour management leaves it at None.
        _properties.addProperty(new Property::String(kOfxImageEffectPropColourManagementStyle, 1, true,
                                                     kOfxImageEffectColourManagementNone));
        addColourManagementInstanceProperties();
        _properties.setChainedSet(&other.getProps());
        // kOfxPropParamSetNeedsSyncing: hidden from the plug-in until it sets it (see
        // syncPrivateDataAction()); declared now, so that the property map never changes after
        // construction (render threads may read it while the plug-in sets the property)
        _properties.createProperty({ kOfxPropParamSetNeedsSyncing, Property::eInt, 1, false, "0" });
        _properties.hideNeedsSyncingUntilPluginSets();

        _properties.setPointerProperty(kOfxImageEffectPropPluginHandle, _plugin->getPluginHandle()->getOfxPlugin());

        _properties.setStringProperty(kOfxImageEffectPropContext,context);
        _properties.setIntProperty(kOfxPropIsInteractive,interactive);

        installInstanceGetHooks();
      }

      void Instance::installInstanceGetHooks()
      {
        // the double properties of the instance are computed by the host (getDoubleProperty()
        // and getDoublePropertyN()): hook them. The others (e.g. the context, kOfxPropIsInteractive,
        // kOfxImageEffectInstancePropSequentialRender) are stored in the set.
        for (const Property::PropSpec *spec = effectInstanceStuff; spec->name; ++spec) {
          if (spec->type == Property::eDouble) {
            _properties.setGetHook(spec->name, this);
          }
        }
      }

      Instance::Instance(const Instance& other)
      : Base(other)
      , Param::SetInstance(other)
      , _plugin(other._plugin)
      , _context(other._context)
      , _descriptor(other._descriptor)
      , _clips(other._clips)
      , _interactive(other._interactive)
      , _created(false)
      , _ownsData(false)
      , _clipPrefsDirty(other._clipPrefsDirty)
      , _continuousSamples(other._continuousSamples)
      , _frameVarying(other._frameVarying)
      , _outputPreMultiplication(other._outputPreMultiplication)
      , _outputFielding(other._outputFielding)
      , _outputFrameRate(other._outputFrameRate)
      , _outputPixelAspectRatio(other._outputPixelAspectRatio)
#ifdef OFX_EXTENSIONS_NATRON
      , _outputFormat(other._outputFormat)
#endif
      {
        // Base(other) copied the property set, but a Property::Set copy has no chained set, and its
        // properties have no get hooks: without them, a copy (e.g. a host's render clone) would
        // report the stored defaults (0) for the project size, frame rate, duration...
        _properties.setChainedSet(&_descriptor->getProps());
        installInstanceGetHooks();
        // the copy is another plug-in instance: it starts with the default, NULL, not the other
        // instance's pointer. ofxCore.h, kOfxPropInstanceData: "Default - NULL. This data pointer
        // is unique to each plug-in instance, so two instances of the same plug-in do not share the
        // same data pointer."
        _properties.setPointerProperty(kOfxPropInstanceData, nullptr);
      }

      /// implemented for Param::SetDescriptor
      Property::Set &Instance::getParamSetProps()
      {
        return _properties;
      }

      /// called after construction to populate clips and params
      OfxStatus Instance::populate() 
      {        
        const std::vector<ClipDescriptor*>& clips = _descriptor->getClipsByOrder();

        int counter = 0;
        for(std::vector<ClipDescriptor*>::const_iterator it=clips.begin();
            it!=clips.end();
            ++it, ++counter) {
            const std::string &name =  (*it)->getName();
            // foreach clip descriptor make a clip instance
            ClipInstance* instance = newClipInstance(this, *it, counter);   
            if(!instance) return kOfxStatFailed;

            _clips[name] = instance;
          }        

        const std::list<Param::Descriptor*>& map = _descriptor->getParamList();

        std::map<std::string,std::vector<Param::Instance*> > parameters;
        std::map<std::string, Param::Instance*> groups;

        for(std::list<Param::Descriptor*>::const_iterator it=map.begin();
            it!=map.end();
            ++it) {
            Param::Descriptor* descriptor = (*it);
            // get the param descriptor
            if(!descriptor) return kOfxStatErrValue;

            // name of the parameter
            std::string name = descriptor->getName();

            // get a param instance from a param descriptor
            Param::Instance* instance = newParam(name,*descriptor);
            if(!instance) return kOfxStatFailed;
          
            // add the value into the param set instance
            OfxStatus st = addParam(name,instance);
            if(st != kOfxStatOK) {
              // (e.g. kOfxStatErrExists) not added, so not owned by the param set
              delete instance;
              return st;
            }

            std::string parent = instance->getParentName();
          
            if(parent!="")
              parameters[parent].push_back(instance);

            if(instance->getType()==kOfxParamTypeGroup){
              groups[instance->getName()]=instance;
            }
          }

        // for each group parameter made
        for(std::map<std::string, Param::Instance*>::iterator it=groups.begin();
            it!=groups.end();
            ++it) {
            // cast to a group instance
            Param::GroupInstance* group = dynamic_cast<Param::GroupInstance*>(it->second);

            // if cast ok
            if(group){
              // find the parameters whose parent was this group
              std::map<std::string,std::vector<Param::Instance*> >::iterator it2 = parameters.find(group->getName());
              if(it2!=parameters.end()){
                // associate the group with its children, and the children with its parent group
                group->setChildren(it2->second);
              }
            }
          }

        return kOfxStatOK;
      }

      // a property calls its GetHook's getDimension() only if it has a variable dimension, and the
      // image effect instance hooks fixed-dimension double properties only: this is not called
      int Instance::getDimension(const std::string &name) const OFX_EXCEPTION_SPEC {
#       ifdef OFX_DEBUG_PROPERTIES
        std::cout << "OFX: failing in " << __PRETTY_FUNCTION__ << " with name=" << name << std::endl;
#       else
        (void)name;
#       endif
        throw Property::Exception(kOfxStatErrMissingHostFeature);
      }

      int Instance::upperGetDimension(const std::string &name) {
        return _properties.getDimension(name);
      }

      void Instance::notify(const std::string &/*name*/, bool /*singleValue*/, int /*indexOrN*/) OFX_EXCEPTION_SPEC
      { 
#       ifdef OFX_DEBUG_PROPERTIES
        std::cout << "OFX: failing in " << __PRETTY_FUNCTION__ << std::endl;
#       endif
      }

      // don't know what to do
      void Instance::reset(const std::string &/*name*/) OFX_EXCEPTION_SPEC {
#       ifdef OFX_DEBUG_PROPERTIES
        std::cout << "OFX: failing in " << __PRETTY_FUNCTION__ << std::endl;
#       endif
        throw Property::Exception(kOfxStatErrMissingHostFeature);
      }


      // get the virutals for viewport size, pixel scale, background colour
      double Instance::getDoubleProperty(const std::string &name, int index) const OFX_EXCEPTION_SPEC
      {
        if (index < 0) throw Property::Exception(kOfxStatErrBadIndex);
        if(name==kOfxImageEffectPropProjectSize){
          if(index>=2) throw Property::Exception(kOfxStatErrBadIndex);
          double values[2];
          getProjectSize(values[0],values[1]);
          return values[index];
        }
        else if(name==kOfxImageEffectPropProjectOffset){
          if(index>=2) throw Property::Exception(kOfxStatErrBadIndex);
          double values[2];
          getProjectOffset(values[0],values[1]);
          return values[index];
        }
        else if(name==kOfxImageEffectPropProjectExtent){
          if(index>=2) throw Property::Exception(kOfxStatErrBadIndex);
          double values[2];
          getProjectExtent(values[0],values[1]);
          return values[index];
        }
        else if(name==kOfxImageEffectPropProjectPixelAspectRatio){
          if(index>=1) throw Property::Exception(kOfxStatErrBadIndex);
          return getProjectPixelAspectRatio();
        }
        else if(name==kOfxImageEffectInstancePropEffectDuration){
          if(index>=1) throw Property::Exception(kOfxStatErrBadIndex);
          return getEffectDuration();
        }
        else if(name==kOfxImageEffectPropFrameRate){
          if(index>=1) throw Property::Exception(kOfxStatErrBadIndex);
          return getFrameRate();
        }
        else
          throw Property::Exception(kOfxStatErrUnknown);        
      }

      void Instance::getDoublePropertyN(const std::string &name, double* first, int n) const OFX_EXCEPTION_SPEC
      {
        double values[2];
        if(name==kOfxImageEffectPropProjectSize){
          getProjectSize(values[0],values[1]);
          Property::copyHookValuesN(first, values, n, 2);
        }
        else if(name==kOfxImageEffectPropProjectOffset){
          getProjectOffset(values[0],values[1]);
          Property::copyHookValuesN(first, values, n, 2);
        }
        else if(name==kOfxImageEffectPropProjectExtent){
          getProjectExtent(values[0],values[1]);
          Property::copyHookValuesN(first, values, n, 2);
        }
        else if(name==kOfxImageEffectPropProjectPixelAspectRatio){
          values[0] = getProjectPixelAspectRatio();
          Property::copyHookValuesN(first, values, n, 1);
        }
        else if(name==kOfxImageEffectInstancePropEffectDuration){
          values[0] = getEffectDuration();
          Property::copyHookValuesN(first, values, n, 1);
        }
        else if(name==kOfxImageEffectPropFrameRate){
          values[0] = getFrameRate();
          Property::copyHookValuesN(first, values, n, 1);
        }
        else
          throw Property::Exception(kOfxStatErrUnknown);
      }

      const std::string &Instance::getStringProperty(const std::string &name, int n) const OFX_EXCEPTION_SPEC
      {
#ifdef OFX_EXTENSIONS_NATRON // kNatronOfxExtraCreatedPlanes and getUserCreatedPlanes() are Natron extensions
        if (name==kNatronOfxExtraCreatedPlanes) {
          const std::vector<std::string>& userPlanes = getUserCreatedPlanes();
          if (n >= 0 && n < (int)userPlanes.size()) {
            return userPlanes[n];
          } else {
            throw Property::Exception(kOfxStatErrBadIndex);
          }
        }
#else
        (void)name;
        (void)n;
#endif
        throw Property::Exception(kOfxStatErrValue);
      }

      void Instance::getStringPropertyN([[maybe_unused]] const std::string &name, [[maybe_unused]] const char** values, int count) const OFX_EXCEPTION_SPEC
      {
        if (count < 0) throw Property::Exception(kOfxStatErrBadIndex);
        if (count == 0) return;
#ifdef OFX_EXTENSIONS_NATRON
        if (name==kNatronOfxExtraCreatedPlanes) {
          const std::vector<std::string>& userPlanes = getUserCreatedPlanes();
          int minCount = (int)userPlanes.size() < count ? (int)userPlanes.size() : count;
          for (int i = 0; i < minCount; ++i) {
            values[i] = userPlanes[i].c_str();
          }
          if (count > (int)userPlanes.size()) {
            // don't leave the rest of the caller's buffer uninitialised
            throw Property::Exception(kOfxStatErrBadIndex);
          }
          return;
        }
#endif
        throw Property::Exception(kOfxStatErrValue);
      }

#ifdef OFX_EXTENSIONS_NATRON
      const std::vector<std::string>& Instance::getUserCreatedPlanes() const
      {
        static const std::vector<std::string> emptyVec;
        return emptyVec;
      }

#endif

      Instance::~Instance(){
        // destroy the instance, only if succesfully created
        if (_created) {
#         ifdef OFX_DEBUG_ACTIONS
          std::cout << "OFX WARNING: OFX::Host::ImageEffect::Instance::destroyInstanceAction() was not called before the OFX::Host::ImageEffect::Instance destructor."<<std::endl;
#         endif
          destroyInstanceAction();
        }
        /// clobber my clips
        if (_ownsData) {
          std::map<std::string, ClipInstance*>::iterator i;
          for(i = _clips.begin(); i != _clips.end(); ++i) {
            if(i->second)
              delete i->second;
            i->second = NULL;
          }
        }
      }

      /// this is used to populate with any extra action in argumnents that may be needed
      void Instance::setCustomInArgs(const std::string &/*action*/, Property::Set &/*inArgs*/)
      {
      }
      
      /// this is used to populate with any extra action out argumnents that may be needed
      void Instance::setCustomOutArgs(const std::string &/*action*/, Property::Set &/*outArgs*/)
      {
      }

      /// this is used to populate with any extra action out argumnents that may be needed
      void Instance::examineOutArgs(const std::string &/*action*/, OfxStatus, const Property::Set &/*outArgs*/)
      {
      }

      /// check for connection
      bool Instance::checkClipConnectionStatus() const
      {
        std::map<std::string, ClipInstance*>::const_iterator i;      
        for(i = _clips.begin(); i != _clips.end(); ++i) {
          if(!i->second->isOptional() && !i->second->getConnected()) {
            return false;
          }
        }
        return true;
      }

      // override this to make processing abort, return 1 to abort processing
      int Instance::abort() { 
        return 0; 
      }

      // override this to use your own memory instance - must inherrit from memory::instance
      Memory::Instance* Instance::newMemoryInstance(size_t /*nBytes*/) {
        return 0; 
      }

      // return an memory::instance calls makeMemoryInstance that can be overriden
      Memory::Instance* Instance::imageMemoryAlloc(size_t nBytes){
        Memory::Instance* instance = newMemoryInstance(nBytes);
        if(instance)
          return instance;
        else{
          Memory::Instance* instance = new Memory::Instance;
          instance->alloc(nBytes);
          return instance;
        }
      }

      // call the effect entry point
      OfxStatus Instance::mainEntry(const char *action, 
                                    const void *handle, 
                                    Property::Set *inArgs,
                                    Property::Set *outArgs)
      {
        if(_plugin){
          PluginHandle* pHandle = _plugin->getPluginHandle();
          if(pHandle){
            OfxPlugin* ofxPlugin = pHandle->getOfxPlugin();
            if(ofxPlugin){
              
              // the arguments the host doesn't offer are left out (an OFX 1.4 host passes no
              // extension or OFX 1.5 argument), before the host application's own (setCustomInArgs())
              OfxPropertySetHandle inHandle = 0;
              if(inArgs) {
                removeUnofferedActionArgs(*inArgs);
                setCustomInArgs(action, *inArgs);
                inHandle = inArgs->getHandle();
              }
              
              OfxPropertySetHandle outHandle = 0;
              if(outArgs) {
                removeUnofferedActionArgs(*outArgs);
                setCustomOutArgs(action, *outArgs);
                outHandle = outArgs->getHandle();
              }
                
              OfxStatus stat;
              try {
#ifndef OFX_SUPPORTS_MULTITHREAD
                // an action that a thread function calls (e.g. an upstream render, through
                // clipGetImage) runs in no thread function: its multiThread() is not recursive,
                // and multiThreadIndex() and multiThreadIsSpawnedThread() give 0 there
                ThreadFunctionScope notInThreadFunction(ThreadFunctionState{});
#endif
                stat = ofxPlugin->mainEntry(action, handle, inHandle, outHandle);
              } CatchAllSetStatus(stat, gImageEffectHost, ofxPlugin, action);

              if(outArgs) 
                examineOutArgs(action, stat, *outArgs);

              return stat;
            }
            return kOfxStatFailed;
          }
          return kOfxStatFailed;
        }
        return kOfxStatFailed;
      }

      // get the nth clip, in order of declaration
      ClipInstance* Instance::getNthClip(int index)
      {
        // NULL for an index out of range, or a clip not made (operator[] would insert a NULL clip)
        const std::vector<ClipDescriptor*>& clips = _descriptor->getClipsByOrder();
        if (index < 0 || (size_t)index >= clips.size() || !clips[index]) {
          return NULL;
        }
        return getClip(clips[index]->getName());
      }

      ClipInstance* Instance::getClip(const std::string& name) const {
        std::map<std::string,ClipInstance*>::const_iterator it = _clips.find(name);
        if(it!=_clips.end()){
          return it->second;
        }
        return 0;
      }

      // create an image effect instance
      OfxStatus Instance::createInstanceAction() 
      {
        /// we need to init the clips before we call create instance incase
        /// they try and fetch something in create instance, which they are allowed
        setDefaultClipPreferences();

#       ifdef OFX_DEBUG_ACTIONS
          OfxPlugin *ofxp = _plugin->getPluginHandle()->getOfxPlugin();
          const char* id = ofxp->pluginIdentifier;
          std::cout << "OFX: "<<id<<"("<<(void*)ofxp<<")->"<<kOfxActionCreateInstance<<"()"<<std::endl;
#       endif
        // now tell the plug-in to create instance
        OfxStatus st = mainEntry(kOfxActionCreateInstance,this->getHandle(),0,0);
#       ifdef OFX_DEBUG_ACTIONS
          std::cout << "OFX: "<<id<<"("<<(void*)ofxp<<")->"<<kOfxActionCreateInstance<<"()->"<<StatStr(st)<<std::endl;
#       endif

        // kOfxStatReplyDefault: "the action was ignored, but all was well anyway"
        if (st == kOfxStatOK || st == kOfxStatReplyDefault) {
          _created = true;
        }

        return st;
      }

      // destroy the instance, only if succesfully created
      OfxStatus Instance::destroyInstanceAction()
      {
        OfxStatus st = kOfxStatFailed;
        if (_created) {
#         ifdef OFX_DEBUG_ACTIONS
            OfxPlugin *ofxp = _plugin->getPluginHandle()->getOfxPlugin();
            const char* id = ofxp->pluginIdentifier;
            std::cout << "OFX: "<<id<<"("<<(void*)ofxp<<")->"<<kOfxActionDestroyInstance<<"()"<<std::endl;
#         endif
          st = mainEntry(kOfxActionDestroyInstance,this->getHandle(),0,0);
#         ifdef OFX_DEBUG_ACTIONS
            std::cout << "OFX: "<<id<<"("<<(void*)ofxp<<")->"<<kOfxActionDestroyInstance<<"()->"<<StatStr(st)<<std::endl;
#         endif
          // "what is returned is moot, a bit like throwing an exception in a C++
          // destructor, so the host should continue destruction of the instance
          // regardless": never send kOfxActionDestroyInstance twice.
          _created = false;
        }

        return st;
      }

      // begin/change/end instance changed
      OfxStatus Instance::beginInstanceChangedAction(const std::string & why)
      {
        Property::PropSpec stuff[] = {
          { kOfxPropChangeReason, Property::eString, 1, true, why.c_str() },
          Property::propSpecEnd
        };

        Property::Set inArgs(stuff);
        inArgs.addProperties(ofx15ThumbnailRenderArgs);
        setThumbnailRenderArg(inArgs, this);

#       ifdef OFX_DEBUG_ACTIONS
          std::cout << "OFX: "<<(void*)this<<"->"<<kOfxActionBeginInstanceChanged<<"("<<why<<")"<<std::endl;
#       endif
        OfxStatus st = mainEntry(kOfxActionBeginInstanceChanged,this->getHandle(), &inArgs, 0);
#       ifdef OFX_DEBUG_ACTIONS
          std::cout << "OFX: "<<(void*)this<<"->"<<kOfxActionBeginInstanceChanged<<"("<<why<<")->"<<StatStr(st)<<std::endl;
#       endif
        return st;
      }

      OfxStatus Instance::paramInstanceChangedAction(const std::string & paramName,
                                                     const std::string & why,
                                                     OfxTime     time,
                                                     OfxPointD   renderScale)
      {        
        Param::Instance* param = getParam(paramName);

        if(isClipPreferencesSlaveParam(paramName))
          _clipPrefsDirty = true;

        if (!param) {
          return kOfxStatFailed;
        }
        if ( OFX::IsNaN(time) ) {
          return kOfxStatFailed;
        }

        Property::PropSpec stuff[] = {
          { kOfxPropType, Property::eString, 1, true, kOfxTypeParameter },
          { kOfxPropName, Property::eString, 1, true, paramName.c_str() },
          { kOfxPropChangeReason, Property::eString, 1, true, why.c_str() },
          { kOfxPropTime, Property::eDouble, 1, true, "0" },
          { kOfxImageEffectPropRenderScale, Property::eDouble, 2, true, "0" },
#       ifdef OFX_EXTENSIONS_NUKE
          { kFnOfxImageEffectPropView, Property::eInt, 1, true, "0" },
#       endif
          Property::propSpecEnd
        };

        Property::Set inArgs(stuff);
        inArgs.addProperties(ofx15ThumbnailRenderArgs);
        setThumbnailRenderArg(inArgs, this);

        // add the second dimension of the render scale
        inArgs.setDoubleProperty(kOfxPropTime,time);

        inArgs.setDoublePropertyN(kOfxImageEffectPropRenderScale, &renderScale.x, 2);
#       ifdef OFX_DEBUG_ACTIONS
          std::cout << "OFX: "<<(void*)this<<"->"<<kOfxActionInstanceChanged<<"("<<kOfxTypeParameter<<","<<paramName<<","<<why<<","<<time<<",("<<renderScale.x<<","<<renderScale.y<<"))"<<std::endl;
#       endif

        OfxStatus st = mainEntry(kOfxActionInstanceChanged,this->getHandle(), &inArgs, 0);
#       ifdef OFX_DEBUG_ACTIONS
          std::cout << "OFX: "<<(void*)this<<"->"<<kOfxActionInstanceChanged<<"("<<kOfxTypeParameter<<","<<paramName<<","<<why<<","<<time<<",("<<renderScale.x<<","<<renderScale.y<<"))->"<<StatStr(st)<<std::endl;
#       endif
        return st;
      }

      OfxStatus Instance::clipInstanceChangedAction(const std::string & clipName,
                                                    const std::string & why,
                                                    OfxTime     time,
                                                    OfxPointD   renderScale)
      {
        if ( OFX::IsNaN(time) ) {
          return kOfxStatFailed;
        }
        _clipPrefsDirty = true;
        std::map<std::string,ClipInstance*>::iterator it=_clips.find(clipName);
        if(it!=_clips.end())
          return (it->second)->instanceChangedAction(why,time,renderScale);
        else
          return kOfxStatFailed;
      }

      OfxStatus Instance::endInstanceChangedAction(const std::string & why)
      {
        Property::PropSpec whyStuff[] = {
          { kOfxPropChangeReason, Property::eString, 1, true, why.c_str() },
          Property::propSpecEnd
        };

        Property::Set inArgs(whyStuff);
#       ifdef OFX_DEBUG_ACTIONS
          std::cout << "OFX: "<<(void*)this<<"->"<<kOfxActionEndInstanceChanged<<"("<<why<<")"<<std::endl;
#       endif

        OfxStatus st = mainEntry(kOfxActionEndInstanceChanged,this->getHandle(), &inArgs, 0);
#       ifdef OFX_DEBUG_ACTIONS
          std::cout << "OFX: "<<(void*)this<<"->"<<kOfxActionEndInstanceChanged<<"("<<why<<")->"<<StatStr(st)<<std::endl;
#       endif
        return st;
      }

      // purge your caches
      OfxStatus Instance::purgeCachesAction(){
#       ifdef OFX_DEBUG_ACTIONS
          std::cout << "OFX: "<<(void*)this<<"->"<<kOfxActionPurgeCaches<<"()"<<std::endl;
#       endif
        OfxStatus st = mainEntry(kOfxActionPurgeCaches ,this->getHandle(),0,0);
#       ifdef OFX_DEBUG_ACTIONS
          std::cout << "OFX: "<<(void*)this<<"->"<<kOfxActionPurgeCaches<<"()->"<<StatStr(st)<<std::endl;
#       endif
        return st;
      }

      // sync your private data
      OfxStatus Instance::syncPrivateDataAction(){
#       ifdef OFX_DEBUG_ACTIONS
          std::cout << "OFX: "<<(void*)this<<"->"<<kOfxActionSyncPrivateData<<"()"<<std::endl;
#       endif
        // ofxParam.h, kOfxPropParamSetNeedsSyncing: "If it is set to 1, the host will call
        // SyncPrivateData and then set it to zero before doing the copy/save. If it is set to 0, the
        // host will assume that the param data correctly represents the private state, and will not
        // call SyncPrivateData before copying/saving. If this property is not set, the host will
        // always call SyncPrivateData before copying or saving the effect (as if the property were
        // set to 1 -- but the host will not create or modify the property)." The plug-in sees the
        // property only once it has set it (Property::Set::hideNeedsSyncingUntilPluginSets()): until
        // then it is "not set".
        Property::Int* s = _properties.isNeedsSyncingHidden() ? nullptr : _properties.fetchIntProperty(kOfxPropParamSetNeedsSyncing);
        bool needsSyncing = s ? s->getValue() : true;
        OfxStatus st = kOfxStatReplyDefault;
        if (needsSyncing) {
          st = mainEntry(kOfxActionSyncPrivateData,this->getHandle(),0,0);
          if (s) {
            s->setValue(0);
          }
        }
#       ifdef OFX_DEBUG_ACTIONS
          std::cout << "OFX: "<<(void*)this<<"->"<<kOfxActionSyncPrivateData<<"()->"<<StatStr(st)<<std::endl;
#       endif
        return st;
      }

      // begin/end edit instance
      OfxStatus Instance::beginInstanceEditAction(){
#       ifdef OFX_DEBUG_ACTIONS
          std::cout << "OFX: "<<(void*)this<<"->"<<kOfxActionBeginInstanceEdit<<"()"<<std::endl;
#       endif
        OfxStatus st = mainEntry(kOfxActionBeginInstanceEdit,this->getHandle(),0,0);
#       ifdef OFX_DEBUG_ACTIONS
          std::cout << "OFX: "<<(void*)this<<"->"<<kOfxActionBeginInstanceEdit<<"()->"<<StatStr(st)<<std::endl;
#       endif
        return st;
      }

      OfxStatus Instance::endInstanceEditAction(){
#       ifdef OFX_DEBUG_ACTIONS
          std::cout << "OFX: "<<(void*)this<<"->"<<kOfxActionEndInstanceEdit<<"()"<<std::endl;
#       endif
        OfxStatus st = mainEntry(kOfxActionEndInstanceEdit,this->getHandle(),0,0);
#       ifdef OFX_DEBUG_ACTIONS
          std::cout << "OFX: "<<(void*)this<<"->"<<kOfxActionEndInstanceEdit<<"()->"<<StatStr(st)<<std::endl;
#       endif
        return st;
      }

#   ifdef OFX_SUPPORTS_OPENGLRENDER
      // attach/detach OpenGL context
      OfxStatus Instance::contextAttachedAction(
#                                              ifdef OFX_EXTENSIONS_NATRON
                                                void* &contextData
#                                              endif
                                                )
      {
        static const Property::PropSpec outStuff[] = {
#ifdef OFX_EXTENSIONS_NATRON
          { kNatronOfxImageEffectPropOpenGLContextData , Property::ePointer, 1, false, NULL },
#endif
          Property::propSpecEnd
        };

        Property::Set outArgs(outStuff);
#       ifdef OFX_EXTENSIONS_NATRON
        // "outArgs is redundant and set to NULL" (ofxGPURender.h): the context data is Natron's
        // extension, for the hosts that offer it
        const bool natronContextData = hostOffersActionArg(kNatronOfxImageEffectPropOpenGLContextData);
        if (!natronContextData) {
          contextData = NULL;
        }
#       else
        const bool natronContextData = false;
#       endif

#       ifdef OFX_DEBUG_ACTIONS
          std::cout << "OFX: "<<(void*)this<<"->"<<kOfxActionOpenGLContextAttached<<"()"<<std::endl;
#       endif
        OfxStatus st = mainEntry(kOfxActionOpenGLContextAttached,this->getHandle(), 0, natronContextData ? &outArgs : 0);
        if(natronContextData && (st == kOfxStatOK || st == kOfxStatReplyDefault)) {
#        ifdef OFX_EXTENSIONS_NATRON
          contextData = outArgs.getPointerProperty(kNatronOfxImageEffectPropOpenGLContextData);
#        endif
        }
#       ifdef OFX_DEBUG_ACTIONS
        std::cout << "OFX: "<<(void*)this<<"->"<<kOfxActionOpenGLContextAttached<<"()->"<<StatStr(st);
#        ifdef OFX_EXTENSIONS_NATRON
        if(st == kOfxStatOK) {
          std::cout << ": (" << contextData << ")";
        }
#        endif
        std::cout << std::endl;
#       endif
        return st;
      }

      OfxStatus Instance::contextDetachedAction(
#                                              ifdef OFX_EXTENSIONS_NATRON
                                                void* contextData
#                                              endif
                                                )
      {
        static const Property::PropSpec inStuff[] = {
#ifdef OFX_EXTENSIONS_NATRON
          { kNatronOfxImageEffectPropOpenGLContextData , Property::ePointer, 1, false, NULL },
#endif
          Property::propSpecEnd
        };

        Property::Set inArgs(inStuff);

#ifdef OFX_EXTENSIONS_NATRON
        inArgs.setPointerProperty(kNatronOfxImageEffectPropOpenGLContextData, contextData);
        // "inArgs is redundant and set to NULL" (ofxGPURender.h), as in contextAttachedAction()
        const bool natronContextData = hostOffersActionArg(kNatronOfxImageEffectPropOpenGLContextData);
#else
        const bool natronContextData = false;
#endif

#       ifdef OFX_DEBUG_ACTIONS
        std::cout << "OFX: "<<(void*)this<<"->"<<kOfxActionOpenGLContextDetached<<"(";
#       ifdef OFX_EXTENSIONS_NATRON
        std:: cout << contextData;
#       endif
        std::cout << ")" <<std::endl;
#       endif
        OfxStatus st = mainEntry(kOfxActionOpenGLContextDetached,this->getHandle(),natronContextData ? &inArgs : 0,0);
#       ifdef OFX_DEBUG_ACTIONS
          std::cout << "OFX: "<<(void*)this<<"->"<<kOfxActionOpenGLContextDetached<<"()->"<<StatStr(st)<<std::endl;
#       endif
        return st;
      }
#   endif

      OfxStatus Instance::beginRenderAction(OfxTime  startFrame,
                                            OfxTime  endFrame,
                                            OfxTime  step,
                                            bool     interactive,
                                            OfxPointD   renderScale,
                                            bool     sequentialRender,
                                            bool     interactiveRender,
#                                         ifdef OFX_SUPPORTS_OPENGLRENDER
                                            bool     openGLRender,
#                                          ifdef OFX_EXTENSIONS_NATRON
                                            void*    contextData,
#                                          endif
#                                         endif
                                            bool     draftRender
#                                         ifdef OFX_EXTENSIONS_NUKE
                                            ,
                                            int view
#                                         endif
                                            )
      {
        if ( OFX::IsNaN(startFrame) ||
             OFX::IsNaN(endFrame) ||
             OFX::IsNaN(step) ) {
          return kOfxStatFailed;
        }
        Property::PropSpec stuff[] = {
          { kOfxImageEffectPropFrameRange, Property::eDouble, 2, true, "0" },
          { kOfxImageEffectPropFrameStep, Property::eDouble, 1, true, "0" }, 
          { kOfxPropIsInteractive, Property::eInt, 1, true, "0" },
          { kOfxImageEffectPropRenderScale, Property::eDouble, 2, true, "0" },
          { kOfxImageEffectPropSequentialRenderStatus, Property::eInt, 1, true, "0" },
          { kOfxImageEffectPropInteractiveRenderStatus, Property::eInt, 1, true, "0" },
#       ifdef OFX_SUPPORTS_OPENGLRENDER
          { kOfxImageEffectPropOpenGLEnabled, Property::eInt, 1, true, "0" }, // OFX 1.3
#        ifdef OFX_EXTENSIONS_NATRON
          { kNatronOfxImageEffectPropOpenGLContextData , Property::ePointer, 1, false, NULL },
#        endif
#       endif
          { kOfxImageEffectPropRenderQualityDraft, Property::eInt, 1, true, "0" }, // OFX 1.4
          { kOfxImageEffectPropOpenCLEnabled, Property::eInt, 1, true, "0" },
          { kOfxImageEffectPropCudaEnabled, Property::eInt, 1, true, "0" },
          { kOfxImageEffectPropMetalEnabled, Property::eInt, 1, true, "0" },
          { kOfxImageEffectPropOpenCLCommandQueue, Property::ePointer, 1, true, NULL },
          { kOfxImageEffectPropMetalCommandQueue, Property::ePointer, 1, true, NULL },
#       ifdef OFX_EXTENSIONS_NUKE
          { kFnOfxImageEffectPropView, Property::eInt, 1, true, "0" },
#       endif
          Property::propSpecEnd
        };

        Property::Set inArgs(stuff);
        inArgs.addProperties(ofx15ThumbnailRenderArgs);
        setThumbnailRenderArg(inArgs, this);
        inArgs.addProperties(ofx15MetalTextureArgs);
        setGPURenderArgs(inArgs, *this);
        inArgs.addProperties(ofx151NoSpatialAwarenessArgs);
        setNoSpatialAwarenessArg(inArgs);
        setBehaviourWhenUnlicensedArg(inArgs);

        // set up second dimension for frame range and render scale
        inArgs.setDoubleProperty(kOfxImageEffectPropFrameRange,startFrame, 0);
        inArgs.setDoubleProperty(kOfxImageEffectPropFrameRange,endFrame, 1);

        inArgs.setDoubleProperty(kOfxImageEffectPropFrameStep,step);

        inArgs.setIntProperty(kOfxPropIsInteractive,interactive);

        inArgs.setDoublePropertyN(kOfxImageEffectPropRenderScale, &renderScale.x, 2);

        inArgs.setIntProperty(kOfxImageEffectPropSequentialRenderStatus,sequentialRender);
        inArgs.setIntProperty(kOfxImageEffectPropInteractiveRenderStatus,interactiveRender);
#     ifdef OFX_SUPPORTS_OPENGLRENDER
        inArgs.setIntProperty(kOfxImageEffectPropOpenGLEnabled,openGLRender);
#      ifdef OFX_EXTENSIONS_NATRON
        inArgs.setPointerProperty(kNatronOfxImageEffectPropOpenGLContextData, contextData);
#      endif
#     endif
        inArgs.setIntProperty(kOfxImageEffectPropRenderQualityDraft,draftRender);

#     ifdef OFX_EXTENSIONS_NUKE
        inArgs.setIntProperty(kFnOfxImageEffectPropView,view);
#     endif

#       ifdef OFX_DEBUG_ACTIONS
          std::cout << "OFX: "<<(void*)this<<"->"<<kOfxImageEffectActionBeginSequenceRender<<"(("<<startFrame<<","<<endFrame<<"),"<<step<<","<<interactive<<",("<<renderScale.x<<","<<renderScale.y<<"),"<<sequentialRender<<","<<interactiveRender<<","<<draftRender
#         ifdef OFX_EXTENSIONS_NUKE
          <<","<<view
#         endif
          <<")"<<std::endl;
#       endif

#     if !defined(OFX_SUPPORTS_MULTITHREAD) && defined(OFX_SUPPORTS_OPENGLRENDER)
        OpenGLRenderThreadScope openGLThread(openGLRender);
#     endif
        OfxStatus st = mainEntry(kOfxImageEffectActionBeginSequenceRender, this->getHandle(), &inArgs, 0);
#       ifdef OFX_DEBUG_ACTIONS
          std::cout << "OFX: "<<(void*)this<<"->"<<kOfxImageEffectActionBeginSequenceRender<<"(("<<startFrame<<","<<endFrame<<"),"<<step<<","<<interactive<<",("<<renderScale.x<<","<<renderScale.y<<"),"<<sequentialRender<<","<<interactiveRender<<","<<draftRender
#         ifdef OFX_EXTENSIONS_NUKE
          <<","<<view
#         endif
          <<")->"<<StatStr(st)<<std::endl;
#       endif
        return st;
      }

      OfxStatus Instance::renderAction(OfxTime      time,
                                       const std::string &  field,
                                       const OfxRectI    &renderRoI,
                                       OfxPointD   renderScale,
                                       bool     sequentialRender,
                                       bool     interactiveRender,
#                                    ifdef OFX_SUPPORTS_OPENGLRENDER
                                       bool     openGLRender,
#                                     ifdef OFX_EXTENSIONS_NATRON
                                       void*    contextData,
#                                     endif
#                                    endif
                                       bool     draftRender
#if defined(OFX_EXTENSIONS_VEGAS) || defined(OFX_EXTENSIONS_NUKE)
                                       ,
                                       int view
#endif
#ifdef OFX_EXTENSIONS_VEGAS
                                       ,
                                       int nViews
#endif
#ifdef OFX_EXTENSIONS_NUKE
                                        ,
                                        const std::list<std::string>& planes
#endif
                                       )
      {
        if ( OFX::IsNaN(time) ) {
          return kOfxStatFailed;
        }
        static const Property::PropSpec inStuff[] = {
          { kOfxPropTime, Property::eDouble, 1, true, "0" },
          { kOfxImageEffectPropFieldToRender, Property::eString, 1, true, "" }, 
          { kOfxImageEffectPropRenderWindow, Property::eInt, 4, true, "0" },
          { kOfxImageEffectPropRenderScale, Property::eDouble, 2, true, "0" },
          { kOfxImageEffectPropSequentialRenderStatus, Property::eInt, 1, true, "0" },
          { kOfxImageEffectPropInteractiveRenderStatus, Property::eInt, 1, true, "0" },
#       ifdef OFX_SUPPORTS_OPENGLRENDER
          { kOfxImageEffectPropOpenGLEnabled, Property::eInt, 1, true, "0" }, // OFX 1.3
#        ifdef OFX_EXTENSIONS_NATRON
          { kNatronOfxImageEffectPropOpenGLContextData , Property::ePointer, 1, false, NULL },
#        endif
#       endif
          { kOfxImageEffectPropRenderQualityDraft, Property::eInt, 1, true, "0" }, // OFX 1.4
          { kOfxImageEffectPropOpenCLEnabled, Property::eInt, 1, true, "0" },
          { kOfxImageEffectPropCudaEnabled, Property::eInt, 1, true, "0" },
          { kOfxImageEffectPropMetalEnabled, Property::eInt, 1, true, "0" },
          { kOfxImageEffectPropOpenCLCommandQueue, Property::ePointer, 1, true, NULL },
          { kOfxImageEffectPropMetalCommandQueue, Property::ePointer, 1, true, NULL },
#       ifdef OFX_EXTENSIONS_VEGAS
          { kOfxImageEffectPropRenderView, Property::eInt, 1, true, "0" },
          { kOfxImageEffectPropViewsToRender, Property::eInt, 1, true, "1" },
          { kOfxImageEffectPropRenderQuality, Property::eString, 1, true, "" },
#       endif
#       ifdef OFX_EXTENSIONS_NUKE
          { kFnOfxImageEffectPropView, Property::eInt, 1, true, "0" },
          { kOfxImageEffectPropRenderPlanes, Property::eString, 0, true, "" },
#       endif
          Property::propSpecEnd
        };

        Property::Set inArgs(inStuff);
        inArgs.addProperties(ofx15ThumbnailRenderArgs);
        setThumbnailRenderArg(inArgs, this);
        inArgs.addProperties(ofx15MetalTextureArgs);
        setGPURenderArgs(inArgs, *this);
        inArgs.addProperties(ofx151NoSpatialAwarenessArgs);
        setNoSpatialAwarenessArg(inArgs);
        setBehaviourWhenUnlicensedArg(inArgs);
        
        inArgs.setStringProperty(kOfxImageEffectPropFieldToRender,field);
        inArgs.setDoubleProperty(kOfxPropTime,time);
        inArgs.setIntPropertyN(kOfxImageEffectPropRenderWindow, &renderRoI.x1, 4);
        inArgs.setDoublePropertyN(kOfxImageEffectPropRenderScale, &renderScale.x, 2);
        inArgs.setIntProperty(kOfxImageEffectPropSequentialRenderStatus,sequentialRender);
        inArgs.setIntProperty(kOfxImageEffectPropInteractiveRenderStatus,interactiveRender);
#     ifdef OFX_SUPPORTS_OPENGLRENDER
        inArgs.setIntProperty(kOfxImageEffectPropOpenGLEnabled,openGLRender);
#      ifdef OFX_EXTENSIONS_NATRON
        inArgs.setPointerProperty(kNatronOfxImageEffectPropOpenGLContextData, contextData);
#      endif
#     endif
        inArgs.setIntProperty(kOfxImageEffectPropRenderQualityDraft,draftRender);
#     ifdef OFX_EXTENSIONS_VEGAS
        inArgs.setIntProperty(kOfxImageEffectPropRenderView,view);
        inArgs.setIntProperty(kOfxImageEffectPropViewsToRender,nViews);
#     endif
#     ifdef OFX_EXTENSIONS_NUKE
        inArgs.setIntProperty(kFnOfxImageEffectPropView,view);
        int k = 0;
        for (std::list<std::string>::const_iterator it = planes.begin(); it != planes.end(); ++it,++k) {
            inArgs.setStringProperty(kOfxImageEffectPropRenderPlanes,*it,k);
        }
#     endif
#     if defined(OFX_EXTENSIONS_VEGAS) || defined(OFX_EXTENSIONS_NUKE)
        for(std::map<std::string, ClipInstance*>::iterator it=_clips.begin();
            it!=_clips.end();
            ++it) {
            it->second->setView(view);
        }
#     endif

#       ifdef OFX_DEBUG_ACTIONS
          OfxPlugin *ofxp = _plugin->getPluginHandle()->getOfxPlugin();
          const char* id = ofxp->pluginIdentifier;
          std::cout << "OFX: "<<id<<"("<<(void*)ofxp<<")->"<<kOfxImageEffectActionRender<<"("<<time<<","<<field<<",("<<renderRoI.x1<<","<<renderRoI.y1<<","<<renderRoI.x2<<","<<renderRoI.y2<<"),("<<renderScale.x<<","<<renderScale.y<<"),"<<sequentialRender<<","<<interactiveRender<<","<<draftRender
#         if defined(OFX_EXTENSIONS_VEGAS) || defined(OFX_EXTENSIONS_NUKE)
          <<","<<view
#         endif
#         ifdef OFX_EXTENSIONS_VEGAS
          <<","<<nViews
#         endif
          <<")"<<std::endl;
#       endif

#     if !defined(OFX_SUPPORTS_MULTITHREAD) && defined(OFX_SUPPORTS_OPENGLRENDER)
        OpenGLRenderThreadScope openGLThread(openGLRender);
#     endif
        OfxStatus st = mainEntry(kOfxImageEffectActionRender,this->getHandle(), &inArgs, 0);
#       ifdef OFX_DEBUG_ACTIONS
          std::cout << "OFX: "<<id<<"("<<(void*)ofxp<<")->"<<kOfxImageEffectActionRender<<"("<<time<<","<<field<<",("<<renderRoI.x1<<","<<renderRoI.y1<<","<<renderRoI.x2<<","<<renderRoI.y2<<"),("<<renderScale.x<<","<<renderScale.y<<"),"<<sequentialRender<<","<<interactiveRender<<","<<draftRender
#         if defined(OFX_EXTENSIONS_VEGAS) || defined(OFX_EXTENSIONS_NUKE)
          <<","<<view
#         endif
#         ifdef OFX_EXTENSIONS_VEGAS
          <<","<<nViews
#         endif
          <<")->"<<StatStr(st)<<std::endl;
#       endif
        return st;
      }

      OfxStatus Instance::endRenderAction(OfxTime  startFrame,
                                          OfxTime  endFrame,
                                          OfxTime  step,
                                          bool     interactive,
                                          OfxPointD   renderScale,
                                          bool     sequentialRender,
                                          bool     interactiveRender,
#                                       ifdef OFX_SUPPORTS_OPENGLRENDER
                                          bool     openGLRender,
#                                        ifdef OFX_EXTENSIONS_NATRON
                                          void*    contextData,
#                                        endif
#                                       endif
                                          bool     draftRender
#                                       ifdef OFX_EXTENSIONS_NUKE
                                          ,
                                          int view
#                                       endif
                                          )
      {
        if ( OFX::IsNaN(startFrame) ||
             OFX::IsNaN(endFrame) ||
             OFX::IsNaN(step) ) {
          return kOfxStatFailed;
        }
        static const Property::PropSpec inStuff[] = {
          { kOfxImageEffectPropFrameRange, Property::eDouble, 2, true, "0" },
          { kOfxImageEffectPropFrameStep, Property::eDouble, 1, true, "0" }, 
          { kOfxPropIsInteractive, Property::eInt, 1, true, "0" },
          { kOfxImageEffectPropRenderScale, Property::eDouble, 2, true, "0" },
          { kOfxImageEffectPropSequentialRenderStatus, Property::eInt, 1, true, "0" },
          { kOfxImageEffectPropInteractiveRenderStatus, Property::eInt, 1, true, "0" },
#       ifdef OFX_SUPPORTS_OPENGLRENDER
          { kOfxImageEffectPropOpenGLEnabled, Property::eInt, 1, true, "0" }, // OFX 1.3
#        ifdef OFX_EXTENSIONS_NATRON
          { kNatronOfxImageEffectPropOpenGLContextData , Property::ePointer, 1, false, NULL },
#        endif
#       endif
          { kOfxImageEffectPropRenderQualityDraft, Property::eInt, 1, true, "0" }, // OFX 1.4
          { kOfxImageEffectPropOpenCLEnabled, Property::eInt, 1, true, "0" },
          { kOfxImageEffectPropCudaEnabled, Property::eInt, 1, true, "0" },
          { kOfxImageEffectPropMetalEnabled, Property::eInt, 1, true, "0" },
          { kOfxImageEffectPropOpenCLCommandQueue, Property::ePointer, 1, true, NULL },
          { kOfxImageEffectPropMetalCommandQueue, Property::ePointer, 1, true, NULL },
#       ifdef OFX_EXTENSIONS_NUKE
          { kFnOfxImageEffectPropView, Property::eInt, 1, true, "0" },
#       endif
          Property::propSpecEnd
        };

        Property::Set inArgs(inStuff);
        // kOfxImageEffectPropThumbnailRender (1.5.1 EndSequenceRender inArgs): see ThumbnailRenderScope
        inArgs.addProperties(ofx15ThumbnailRenderArgs);
        setThumbnailRenderArg(inArgs, this);
        inArgs.addProperties(ofx15MetalTextureArgs);
        setGPURenderArgs(inArgs, *this);

        inArgs.setDoubleProperty(kOfxImageEffectPropFrameStep,step);

        inArgs.setDoubleProperty(kOfxImageEffectPropFrameRange,startFrame, 0);
        inArgs.setDoubleProperty(kOfxImageEffectPropFrameRange,endFrame, 1);
        inArgs.setIntProperty(kOfxPropIsInteractive,interactive);
        inArgs.setDoublePropertyN(kOfxImageEffectPropRenderScale, &renderScale.x, 2);
        inArgs.setIntProperty(kOfxImageEffectPropSequentialRenderStatus,sequentialRender);
        inArgs.setIntProperty(kOfxImageEffectPropInteractiveRenderStatus,interactiveRender);
#     ifdef OFX_SUPPORTS_OPENGLRENDER
        inArgs.setIntProperty(kOfxImageEffectPropOpenGLEnabled,openGLRender);
#      ifdef OFX_EXTENSIONS_NATRON
        inArgs.setPointerProperty(kNatronOfxImageEffectPropOpenGLContextData, contextData);
#      endif
#     endif
        inArgs.setIntProperty(kOfxImageEffectPropRenderQualityDraft,draftRender);
#     ifdef OFX_EXTENSIONS_NUKE
        inArgs.setIntProperty(kFnOfxImageEffectPropView,view);
#     endif
#       ifdef OFX_DEBUG_ACTIONS
          OfxPlugin *ofxp = _plugin->getPluginHandle()->getOfxPlugin();
          const char* id = ofxp->pluginIdentifier;
          std::cout << "OFX: "<<id<<"("<<(void*)ofxp<<")->"<<kOfxImageEffectActionEndSequenceRender<<"(("<<startFrame<<","<<endFrame<<"),"<<step<<","<<interactive<<",("<<renderScale.x<<","<<renderScale.y<<"),"<<sequentialRender<<","<<interactiveRender<<","<<draftRender
#         ifdef OFX_EXTENSIONS_NUKE
          <<","<<view
#         endif
          <<")"<<std::endl;
#       endif

#     if !defined(OFX_SUPPORTS_MULTITHREAD) && defined(OFX_SUPPORTS_OPENGLRENDER)
        OpenGLRenderThreadScope openGLThread(openGLRender);
#     endif
        OfxStatus st = mainEntry(kOfxImageEffectActionEndSequenceRender,this->getHandle(), &inArgs, 0);
#       ifdef OFX_DEBUG_ACTIONS
          std::cout << "OFX: "<<id<<"("<<(void*)ofxp<<")->"<<kOfxImageEffectActionEndSequenceRender<<"(("<<startFrame<<","<<endFrame<<"),"<<step<<","<<interactive<<",("<<renderScale.x<<","<<renderScale.y<<"),"<<sequentialRender<<","<<interactiveRender<<","<<draftRender
#         ifdef OFX_EXTENSIONS_NUKE
          <<","<<view
#         endif
          <<")->"<<StatStr(st)<<std::endl;
#       endif
        return st;
      }

#ifdef OFX_EXTENSIONS_NUKE
      OfxStatus Instance::getTransformAction(OfxTime time,
                                             const std::string& field,
                                             OfxPointD renderScale,
                                             bool draftRender,
                                             int view,
                                             std::string& clip,
                                             double transform[9]
#                                         ifdef OFX_EXTENSIONS_NATRON
                                             ,
                                             int* transformEdges
#                                         endif
                                             )
      try {
        if ( OFX::IsNaN(time) ) {
          return kOfxStatFailed;
        }
        static const Property::PropSpec inStuff[] = {
          { kOfxPropTime, Property::eDouble, 1, true, "0" },
          { kOfxImageEffectPropFieldToRender, Property::eString, 1, true, "" }, 
          { kOfxImageEffectPropRenderScale, Property::eDouble, 2, true, "0" },
          { kOfxImageEffectPropRenderQualityDraft, Property::eInt, 1, true, "0" }, // OFX 1.4
          { kFnOfxImageEffectPropView, Property::eInt, 1, true, "0" },
          Property::propSpecEnd
        };

        static const Property::PropSpec outStuff[] = {
          { kOfxPropName, Property::eString, 1, false, "" },
          { kFnOfxPropMatrix2D, Property::eDouble, 9, false, "0.0" },
#       ifdef OFX_EXTENSIONS_NATRON
          // the plug-in's edge handling (ofxNatron.h); the host application decides whether it
          // reads it (kNatronOfxImageEffectHostPropSupportsTransformEdges)
          { kNatronOfxImageEffectPropTransformEdges, Property::eInt, 1, false, "0" },
#       endif
          Property::propSpecEnd
        };

        Property::Set inArgs(inStuff);
        Property::Set outArgs(outStuff);

        inArgs.setStringProperty(kOfxImageEffectPropFieldToRender,field);
        inArgs.setDoubleProperty(kOfxPropTime,time);
        inArgs.setDoublePropertyN(kOfxImageEffectPropRenderScale, &renderScale.x, 2);
        inArgs.setIntProperty(kOfxImageEffectPropRenderQualityDraft,draftRender);
        inArgs.setIntProperty(kFnOfxImageEffectPropView, view);
        for(std::map<std::string, ClipInstance*>::iterator it=_clips.begin();
            it!=_clips.end();
            ++it) {
            it->second->setView(view);
        }

#       ifdef OFX_DEBUG_ACTIONS
          OfxPlugin *ofxp = _plugin->getPluginHandle()->getOfxPlugin();
          const char* id = ofxp->pluginIdentifier;
          std::cout << "OFX: "<<id<<"("<<(void*)ofxp<<")->"<<kFnOfxImageEffectActionGetTransform<<"("<<time<<","<<field<<",("<<renderScale.x<<","<<renderScale.y<<"),"<<view<<")"<<std::endl;
#       endif

        OfxStatus st = mainEntry(kFnOfxImageEffectActionGetTransform,this->getHandle(), &inArgs, &outArgs);
#       ifdef OFX_DEBUG_ACTIONS
          std::cout << "OFX: "<<id<<"("<<(void*)ofxp<<")->"<<kFnOfxImageEffectActionGetTransform<<"("<<time<<","<<field<<",("<<renderScale.x<<","<<renderScale.y<<"),"<<view<<")->"<<StatStr(st)<<std::endl;
#       endif

        if(st == kOfxStatOK) {
          clip = outArgs.getStringProperty(kOfxPropName);
          outArgs.getDoublePropertyN(kFnOfxPropMatrix2D, transform, 9);
#       ifdef OFX_EXTENSIONS_NATRON
          if (transformEdges) {
            const int edges = outArgs.getIntProperty(kNatronOfxImageEffectPropTransformEdges);
            *transformEdges = (edges == kNatronOfxImageEffectPropTransformEdgesBlackOutside ||
                               edges == kNatronOfxImageEffectPropTransformEdgesExtend) ? edges : kNatronOfxImageEffectPropTransformEdgesNone;
          }
#       endif
        }

        return st;
      }
      catch (const Property::Exception &) {
        // e.g. the plug-in returned NaN values in outArgs (Set::getDoubleProperty() throws
        // kOfxStatErrValue): the action failed, but the exception must not reach the host
        return kOfxStatFailed;
      }
#endif // OFX_EXTENSIONS_NUKE

      /// the project window, in canonical coordinates
      static OfxRectD projectWindow(const Instance& instance)
      {
        OfxRectD rod;
        double width, height;
        instance.getProjectOffset(rod.x1, rod.y1);
        instance.getProjectSize(width, height);
        rod.x2 = rod.x1 + width;
        rod.y2 = rod.y1 + height;
        return rod;
      }

      /// calculate the default rod for this effect instance
      OfxRectD Instance::calcDefaultRegionOfDefinition(OfxTime  time,
                                                       OfxPointD   /*renderScale*/
#                                                      ifdef OFX_EXTENSIONS_NUKE
                                                       ,
                                                       int view
#                                                      endif
                                                       ) const
      {
        OfxRectD rod;
        if ( OFX::IsNaN(time) ) {
          rod.x1 = rod. x2 = rod.y1 = rod.y2 = 0.;
          return rod;
        }

        // figure out the default contexts
        if(
#ifdef OFX_EXTENSIONS_TUTTLE
           _context == kOfxImageEffectContextReader ||
#endif
           _context == kOfxImageEffectContextGenerator) {
          // generator is the project window
          rod = projectWindow(*this);
        }                                     
        else if(_context == kOfxImageEffectContextFilter ||
#ifdef OFX_EXTENSIONS_TUTTLE
                _context == kOfxImageEffectContextWriter ||
#endif
                _context == kOfxImageEffectContextPaint) {
          // filter and paint default to the input clip
          ClipInstance *clip = getClip(kOfxImageEffectSimpleSourceClipName);
          if(clip) {
#          ifdef OFX_EXTENSIONS_NUKE
            rod = clip->getRegionOfDefinition(time, view);
#          else
            rod = clip->getRegionOfDefinition(time);
#          endif
          } else {
            throw Property::Exception(kOfxStatFailed);
          }
        }
        else if(_context == kOfxImageEffectContextTransition) {
          // transition is the union of the two clips
          ClipInstance *clipFrom = getClip(kOfxImageEffectTransitionSourceFromClipName);
          ClipInstance *clipTo = getClip(kOfxImageEffectTransitionSourceToClipName);
          if(clipFrom && clipTo) {
#          ifdef OFX_EXTENSIONS_NUKE
            rod = clipFrom->getRegionOfDefinition(time, view);
            rod = Union(rod, clipTo->getRegionOfDefinition(time, view));
#          else
            rod = clipFrom->getRegionOfDefinition(time);
            rod = Union(rod, clipTo->getRegionOfDefinition(time));
#          endif
          } else {
            throw Property::Exception(kOfxStatFailed);
          }
        }
        else if(_context == kOfxImageEffectContextGeneral
#ifdef OFX_EXTENSIONS_NATRON
            || _context == kNatronOfxImageEffectContextTracker
#endif
                ) {
          // general context is the union of the connected clips that are not
          // optional, and of Source if it is connected
          bool gotOne = false;
          for(std::map<std::string, ClipInstance*>::const_iterator it=_clips.begin();
              it!=_clips.end();
              ++it) {
            ClipInstance *clip = it->second;
            if(!clip->isOutput() && clip->getConnected() &&
               (!clip->isOptional() || clip->getName() == kOfxImageEffectSimpleSourceClipName)) {
#            ifdef OFX_EXTENSIONS_NUKE
              if(!gotOne)
                rod = clip->getRegionOfDefinition(time, view);
              else
                rod = Union(rod, clip->getRegionOfDefinition(time, view));
#            else
              if(!gotOne)
                rod = clip->getRegionOfDefinition(time);
              else
                rod = Union(rod, clip->getRegionOfDefinition(time));
#            endif
              gotOne = true;
            }
          }
            
          if(!gotOne) {
            /// none connected? then be the project window
            rod = projectWindow(*this);
          }
            
        }
        else if(_context == kOfxImageEffectContextRetimer) {
          // retimer
          ClipInstance *clip = getClip(kOfxImageEffectSimpleSourceClipName);
          if(clip) {
            Param::DoubleInstance *param = dynamic_cast<Param::DoubleInstance *>(getParam(kOfxImageEffectRetimerParamName));
            if(param) {
              double srctime;
              OfxStatus stat = param->get(time, srctime);
              if (stat != kOfxStatOK) {
                throw Property::Exception(stat);
              }
#            ifdef OFX_EXTENSIONS_NUKE
              rod = clip->getRegionOfDefinition(floor(srctime), view);
              rod = Union(rod, clip->getRegionOfDefinition(ceil(srctime), view));
#            else
              rod = clip->getRegionOfDefinition(floor(srctime));
              rod = Union(rod, clip->getRegionOfDefinition(ceil(srctime)));
#            endif
            } else {
                throw Property::Exception(kOfxStatFailed);
            }
          } else {
            throw Property::Exception(kOfxStatFailed);
          }
        }
        else {
          // unknown context
          throw Property::Exception(kOfxStatErrMissingHostFeature);
        }

        return rod;
      }

      ////////////////////////////////////////////////////////////////////////////////
      // RoD call
      OfxStatus Instance::getRegionOfDefinitionAction(OfxTime  time,
                                                      OfxPointD   renderScale,
#ifdef OFX_EXTENSIONS_NUKE
                                                      int view,
#endif
                                                      OfxRectD &rod)
      try {
        if ( OFX::IsNaN(time) ) {
          return kOfxStatFailed;
        }
        static const Property::PropSpec inStuff[] = {
          { kOfxPropTime, Property::eDouble, 1, true, "0" },
          { kOfxImageEffectPropRenderScale, Property::eDouble, 2, true, "0" },
#ifdef OFX_EXTENSIONS_NUKE
          { kFnOfxImageEffectPropView, Property::eInt, 1, true, "0" },
#endif
          Property::propSpecEnd
        };

        static const Property::PropSpec outStuff[] = {
          { kOfxImageEffectPropRegionOfDefinition , Property::eDouble, 4, false, "0" },
          Property::propSpecEnd
        };

        Property::Set inArgs(inStuff);
        inArgs.addProperties(ofx15ThumbnailRenderArgs);
        setThumbnailRenderArg(inArgs, this);
        Property::Set outArgs(outStuff);
        
        inArgs.setDoubleProperty(kOfxPropTime,time);
#ifdef OFX_EXTENSIONS_NUKE
        inArgs.setIntProperty(kFnOfxImageEffectPropView, view);
#endif
        inArgs.setDoublePropertyN(kOfxImageEffectPropRenderScale, &renderScale.x, 2);

        // "kOfxImageEffectPropRegionOfDefinition the calculated region of definition,
        // initially set by the host to the default RoD"
        OfxRectD defaultRod = {0., 0., 0., 0.};
        bool hasDefaultRod = false;
        try {
          defaultRod = calcDefaultRegionOfDefinition(time, renderScale
#                                                    ifdef OFX_EXTENSIONS_NUKE
                                                     ,
                                                     view
#                                                    endif
                                                     );
          hasDefaultRod = true;
          outArgs.setDoublePropertyN(kOfxImageEffectPropRegionOfDefinition, &defaultRod.x1, 4);
        } catch (const Property::Exception &) {
          // no default RoD available (e.g. unknown context): leave it to zero
        }

#       ifdef OFX_DEBUG_ACTIONS
          OfxPlugin *ofxp = _plugin->getPluginHandle()->getOfxPlugin();
          const char* id = ofxp->pluginIdentifier;
          std::cout << "OFX: "<<id<<"("<<(void*)ofxp<<")->"<<kOfxImageEffectActionGetRegionOfDefinition<<"("<<time<<",("<<renderScale.x<<","<<renderScale.y<<"))"<<std::endl;
#       endif
        OfxStatus stat = mainEntry(kOfxImageEffectActionGetRegionOfDefinition,
                                   this->getHandle(),
                                   &inArgs,
                                   &outArgs);
        if(stat == kOfxStatOK) {
          outArgs.getDoublePropertyN(kOfxImageEffectPropRegionOfDefinition, &rod.x1, 4);
        }
        else if(stat == kOfxStatReplyDefault) {
          rod = hasDefaultRod ? defaultRod : calcDefaultRegionOfDefinition(time, renderScale
#                                                                          ifdef OFX_EXTENSIONS_NUKE
                                                                           ,
                                                                           view
#                                                                          endif
                                                                           );
        }
        OfxRectD frame;
        if ((stat == kOfxStatOK || stat == kOfxStatReplyDefault) && getSingleResolutionFrame(frame)) {
          // the output has the frame of its inputs (getSingleResolutionFrame())
          rod = frame;
        }


#       ifdef OFX_DEBUG_ACTIONS
          std::cout << "OFX: "<<id<<"("<<(void*)ofxp<<")->"<<kOfxImageEffectActionGetRegionOfDefinition<<"("<<time<<",("<<renderScale.x<<","<<renderScale.y<<"))->"<<StatStr(stat);
          if(stat == kOfxStatOK) {
              std::cout << ": ("<<rod.x1<<","<<rod.y1<<","<<rod.x2<<","<<rod.y2<<")";
          }
          std::cout << std::endl;
#       endif
          
        return stat;
      }
      catch (const Property::Exception &) {
        // e.g. the plug-in returned NaN values in outArgs (Set::getDoubleProperty() throws
        // kOfxStatErrValue): the action failed, but the exception must not reach the host
        return kOfxStatFailed;
      }

      /// get the region of interest for each input and return it in the given std::map
      OfxStatus Instance::getRegionOfInterestAction(OfxTime  time,
                                                    OfxPointD   renderScale,
#ifdef OFX_EXTENSIONS_NUKE
                                                    int view,
#endif
                                                    const OfxRectD &roi,
                                                    std::map<ClipInstance *, OfxRectD>& rois) 
      try {
        if ( OFX::IsNaN(time) ) {
          return kOfxStatFailed;
        }
        OfxStatus stat = kOfxStatReplyDefault;

        // reset the map
        rois.clear();

        // If an effect does not support tiles, it cannot *render* tiles, but it still may implement
        // kOfxImageEffectActionGetRegionsOfInterest. For example, if an input clip is not needed, it can
        // set the roi to an empty region on that input. On it can set the roi on each input to the
        // renderwindow instead of the input region of definition.
        // The only difference between effects that support tiles and thos that don't is the defaut
        // region set on each input:
        // - for effects that support tiles, it is the renderwindow
        // - for effect that don't, it is the region of definition of the input clip
        //
        // Same goes for the input clips: if an input clip does not support tiles, then set the default
        // RoI for this clip to its RoD, but still call action and let the effect have the final decision.
        bool supportstiles = supportsTiles();
        OfxRectD frame;
        const bool hasFrame = getSingleResolutionFrame(frame);

        /// set up the in args 
        static const Property::PropSpec inStuff[] = {
          { kOfxPropTime, Property::eDouble, 1, true, "0" },
          { kOfxImageEffectPropRenderScale, Property::eDouble, 2, true, "0" },
          { kOfxImageEffectPropRegionOfInterest , Property::eDouble, 4, true, 0 },
#         ifdef OFX_EXTENSIONS_NUKE
          { kFnOfxImageEffectPropView, Property::eInt, 1, true, "0" },
#         endif
          Property::propSpecEnd
        };
        Property::Set inArgs(inStuff);
        inArgs.addProperties(ofx15ThumbnailRenderArgs);
        setThumbnailRenderArg(inArgs, this);

        inArgs.setDoublePropertyN(kOfxImageEffectPropRenderScale, &renderScale.x, 2);
        inArgs.setDoubleProperty(kOfxPropTime,time);
        inArgs.setDoublePropertyN(kOfxImageEffectPropRegionOfInterest, &roi.x1, 4);
#       ifdef OFX_EXTENSIONS_NUKE
        inArgs.setIntProperty(kFnOfxImageEffectPropView, view);
#       endif

        // "outArgs has a set of 4 dimensional double properties, one for each of the input clips to
        // the effect" (ofxImageEffect.h, kOfxImageEffectActionGetRegionsOfInterest): none for the
        // output clip, in the generator context too
        Property::Set outArgs;
        for (std::map<std::string, ClipInstance*>::iterator it=_clips.begin();
            it!=_clips.end();
            ++it) {
          if (!it->second->isOutput()
#             ifdef OFX_EXTENSIONS_TUTTLE
              || getContext() == kOfxImageEffectContextReader
#             endif
              ) {
            Property::PropSpec s;
            std::string name = kClipPropRoIPrefix + it->first;

            s.name = name.c_str();
            s.type = Property::eDouble;
            s.dimension = 4;
            s.readonly = false;
            s.defaultValue = "";
            outArgs.createProperty(s);
            
            /// initialise to the default
            if (supportstiles && it->second->supportsTiles()) {
              outArgs.setDoublePropertyN(s.name, &roi.x1, 4);
            } else {
              OfxRectD rod = roi;
              // needed to be able to fetch the RoD
              if (it->second->isOutput() || it->second->getConnected()) {
#               ifdef OFX_EXTENSIONS_NUKE
                rod = it->second->getRegionOfDefinition(time, view);
#               else
                rod = it->second->getRegionOfDefinition(time);
#               endif
              }
              outArgs.setDoublePropertyN(s.name, &rod.x1, 4);
            }
          }
        }

#       ifdef OFX_DEBUG_ACTIONS
        OfxPlugin *ofxp = _plugin->getPluginHandle()->getOfxPlugin();
        const char* id = ofxp->pluginIdentifier;
        std::cout << "OFX: "<<id<<"("<<(void*)ofxp<<")->"<<kOfxImageEffectActionGetRegionsOfInterest<<"("<<time<<",("<<renderScale.x<<","<<renderScale.y<<"),("<<roi.x1<<","<<roi.y1<<","<<roi.x2<<","<<roi.y2<<"))"<<std::endl;
#       endif
        /// call the action
        stat = mainEntry(kOfxImageEffectActionGetRegionsOfInterest,
                         this->getHandle(),
                         &inArgs,
                         &outArgs);

#       ifdef OFX_DEBUG_ACTIONS
        std::cout << "OFX: "<<id<<"("<<(void*)ofxp<<")->"<<kOfxImageEffectActionGetRegionsOfInterest<<"("<<time<<",("<<renderScale.x<<","<<renderScale.y<<"),("<<roi.x1<<","<<roi.y1<<","<<roi.x2<<","<<roi.y2<<"))->"<<StatStr(stat);
        if (stat == kOfxStatOK) {
          std::cout << ": ";
          for(std::map<std::string, ClipInstance*>::iterator it=_clips.begin();
              it!=_clips.end();
              ++it) {
            // only the clips that have an RoI in outArgs (see above): the output has none
            if (it->second->isOutput()
#ifdef OFX_EXTENSIONS_TUTTLE
                && getContext() != kOfxImageEffectContextReader
#endif
                ) {
              continue;
            }
            std::string name = kClipPropRoIPrefix + it->first;
            OfxRectD thisRoi;
            thisRoi.x1 = outArgs.getDoubleProperty(name,0);
            thisRoi.y1 = outArgs.getDoubleProperty(name,1);
            thisRoi.x2 = outArgs.getDoubleProperty(name,2);
            thisRoi.y2 = outArgs.getDoubleProperty(name,3);
            std::cout << it->first << "->("<<thisRoi.x1<<","<<thisRoi.y1<<","<<thisRoi.x2<<","<<thisRoi.y2<<") ";
          }
        }
        std::cout << std::endl;
#       endif
        // get the results
        for (std::map<std::string, ClipInstance*>::iterator it=_clips.begin();
             it!=_clips.end();
             ++it) {
          if (!it->second->isOutput()
#ifdef OFX_EXTENSIONS_TUTTLE
              || getContext() == kOfxImageEffectContextReader
#endif
              ) {
            if (it->second->isOutput() || it->second->getConnected()) { // needed to be able to fetch the RoD
                  
              std::string name = kClipPropRoIPrefix + it->first;
              OfxRectD thisRoi;
              thisRoi.x1 = outArgs.getDoubleProperty(name,0);
              thisRoi.y1 = outArgs.getDoubleProperty(name,1);
              thisRoi.x2 = outArgs.getDoubleProperty(name,2);
              thisRoi.y2 = outArgs.getDoubleProperty(name,3);
                  
              // and DON'T clamp it to the clip's rod
              // We cannot clip it against the RoD because the RoI may be used for frames
              // at different a time or view than the current time and view passed to this action
              // which would result in a wrong clipping. Unfortunately only the implementation of
              // the host can do the correct clipping.
              //thisRoi = Clamp(thisRoi, rod);
              // The single-resolution frame is the same at every time and view: an input's RoI is
              // the frame, cropped to the region the plug-in asked for if it supports tiles. An empty
              // RoI (the input isn't needed) stays empty.
              if (hasFrame && !it->second->isOutput() && thisRoi.x1 < thisRoi.x2 && thisRoi.y1 < thisRoi.y2) {
                thisRoi = (supportstiles && it->second->supportsTiles()) ? Clamp(thisRoi, frame) : frame;
              }
              rois[it->second] = thisRoi;
            }
          }
        }
        return stat;
      }
      catch (const Property::Exception &) {
        // e.g. the plug-in returned NaN values in outArgs (Set::getDoubleProperty() throws
        // kOfxStatErrValue): the action failed, but the exception must not reach the host
        return kOfxStatFailed;
      }

      bool Instance::getSingleResolutionFrame(OfxRectD& frame) const
      {
        // kOfxImageEffectPropSupportsMultiResolution: "Multiple resolution images mean... input
        // and output images can be of any size; input and output images can be offset from the
        // origin". ofxProcessingArch.rst: "some plugin effects cannot handle sub RoD images, or
        // even images not rooted at the origin", and "The simplest systems... The RoDs, RoIs,
        // images and project sizes in such systems are exactly the same, always." The frame is
        // the project extent, which "is always rooted at 0,0" (kOfxImageEffectPropProjectExtent),
        // not the project size, which "is a sub set of the kOfxImageEffectPropProjectExtent" (e.g.
        // a letter-box) at the project offset, so not always at the origin.
        if (!cropsAndPadsImages() ||
            (supportsMultiResolution() &&
             gImageEffectHost->getProperties().getIntProperty(kOfxImageEffectPropSupportsMultiResolution) != 0)) {
          return false;
        }
        frame.x1 = frame.y1 = 0.;
        getProjectExtent(frame.x2, frame.y2);
        return true;
      }

#ifdef OFX_EXTENSIONS_NUKE
      OfxStatus Instance::getClipComponentsAction(OfxTime time,
                                                  int view,
                                                  ComponentsMap& clipComponents,
                                                  ClipInstance*& passThroughClip,
                                                  OfxTime& passThroughTime,
                                                  int& passThroughView)
      try {
          if ( OFX::IsNaN(time) ) {
              return kOfxStatFailed;
          }
          OfxStatus stat = kOfxStatReplyDefault;
          
          
          Property::PropSpec inStuff[] = {
              { kOfxPropTime, Property::eDouble, 1, true, "0" },
              { kFnOfxImageEffectPropView, Property::eInt, 1, true, "0" },
              Property::propSpecEnd
          };
          Property::Set inArgs(inStuff);
          inArgs.setDoubleProperty(kOfxPropTime,time);
          inArgs.setIntProperty(kFnOfxImageEffectPropView, view);
          
          
          Property::PropSpec outStuff[] = {
              { kFnOfxImageEffectPropPassThroughClip, Property::eString, 1, false, "" },
              { kFnOfxImageEffectPropPassThroughTime, Property::eDouble, 1, false, "0" },
              { kFnOfxImageEffectPropPassThroughView, Property::eInt, 1, false, "0" },
              Property::propSpecEnd
          };
          Property::Set outArgs(outStuff);
          
          outArgs.setDoubleProperty(kFnOfxImageEffectPropPassThroughTime,time);
          outArgs.setIntProperty(kFnOfxImageEffectPropPassThroughView, view);
          
          bool passThroughSet = false;
          ClipInstance* firstNonOptional = 0;
          
          for(std::map<std::string, ClipInstance*>::iterator it=_clips.begin();
              it!=_clips.end();
              ++it) {
              
              if (it->first == kOfxImageEffectSimpleSourceClipName) {
                  outArgs.setStringProperty(kFnOfxImageEffectPropPassThroughClip, it->first);
                  passThroughSet = true;
              } else if (it->first == "A" && !it->second->isOptional()) {
                  outArgs.setStringProperty(kFnOfxImageEffectPropPassThroughClip, it->first);
                  passThroughSet = true;
              }
              
              if (!passThroughSet && !it->second->isOptional()) {
                  firstNonOptional = it->second;
              }
              Property::PropSpec s;
              std::string name = kFnOfxImageEffectActionGetClipComponentsPropString + it->first;
              
              s.name = name.c_str();
              s.type = Property::eString;
              s.dimension = 0;
              s.readonly = false;
              s.defaultValue = "";
              outArgs.createProperty(s);
    
          }
          if (firstNonOptional && !passThroughSet) {
              outArgs.setStringProperty(kFnOfxImageEffectPropPassThroughClip, firstNonOptional->getName());
          }
          
#         ifdef OFX_DEBUG_ACTIONS
          OfxPlugin *ofxp = _plugin->getPluginHandle()->getOfxPlugin();
          const char* id = ofxp->pluginIdentifier;
          std::cout << "OFX: "<<id<<"("<<(void*)ofxp<<")->"<<kFnOfxImageEffectActionGetClipComponents<<"("<<time<<"," <<  view << ")"<<std::endl;
#         endif
          
          stat = mainEntry(kFnOfxImageEffectActionGetClipComponents,
                           this->getHandle(),
                           &inArgs,
                           &outArgs);
          
#         ifdef OFX_DEBUG_ACTIONS
          std::cout << "OFX: "<<id<<"("<<(void*)ofxp<<")->"<<kFnOfxImageEffectActionGetClipComponents<<"("<<time<<"," <<  view << ")->"<<StatStr(stat);
          if (stat == kOfxStatOK) {
              std::cout << ": ";
              for(std::map<std::string, ClipInstance*>::iterator it=_clips.begin();
                  it!=_clips.end();
                  ++it) {
                  std::string name = kFnOfxImageEffectActionGetClipComponentsPropString + it->first;
                  std::cout << it->first << "->[";
                  
                  int nRanges = outArgs.getDimension(name);
                  for(int r=0;r<nRanges;++r){
                      std::string component = outArgs.getStringProperty(name,r);
                      std::cout <<"("<< component <<")";
                      if (r < nRanges-1) {
                          std::cout << ",";
                      }
                  }
                  std::cout << "]";
                  
              }
          }
          std::cout << std::endl;
#         endif
          
          if (stat == kOfxStatOK) {
              
              std::string passthroughClipName = outArgs.getStringProperty(kFnOfxImageEffectPropPassThroughClip);
              
              for(std::map<std::string, ClipInstance*>::iterator it=_clips.begin();
                  it!=_clips.end();
                  ++it) {
                  ClipInstance *clip = it->second;
                  std::string name = kFnOfxImageEffectActionGetClipComponentsPropString + it->first;
                  int nRanges = outArgs.getDimension(name);
                  std::list<std::string> components;
                  for (int r = 0 ; r < nRanges; ++r) {
                      std::string component = outArgs.getStringProperty(name,r);
                      components.push_back(component);
                  }
                  clipComponents.insert(std::make_pair(clip, components));
                  
                  if (it->first == passthroughClipName) {
                      passThroughClip = it->second;
                  }
              }
              
              passThroughTime = outArgs.getDoubleProperty(kFnOfxImageEffectPropPassThroughTime);
              passThroughView = outArgs.getIntProperty(kFnOfxImageEffectPropPassThroughView);
          }
          return stat;
      }
      catch (const Property::Exception &) {
        // e.g. the plug-in returned NaN values in outArgs (Set::getDoubleProperty() throws
        // kOfxStatErrValue): the action failed, but the exception must not reach the host
        return kOfxStatFailed;
      }
        
      OfxStatus Instance::getFrameViewsNeeded(OfxTime time,
                                              int view,
                                              ViewsRangeMap& rangeMap)
      try {
          if ( OFX::IsNaN(time) ) {
              return kOfxStatFailed;
          }
          OfxStatus stat = kOfxStatReplyDefault;
          Property::Set outArgs;
          
          
          Property::PropSpec inStuff[] = {
              { kOfxPropTime, Property::eDouble, 1, true, "0" },
              { kFnOfxImageEffectPropView, Property::eInt, 1, true, "0" },
              Property::propSpecEnd
          };
          Property::Set inArgs(inStuff);
          inArgs.setDoubleProperty(kOfxPropTime, time);
          inArgs.setIntProperty(kFnOfxImageEffectPropView, view);
          
          for (std::map<std::string, ClipInstance*>::iterator it=_clips.begin();
               it!=_clips.end();
               ++it) {
              if (!it->second->isOutput()) {
                  Property::PropSpec s;
                  std::string name = kClipPropFrameRangeViewPrefix + it->first;
                  
                  s.name = name.c_str();
                  s.type = Property::eDouble;
                  s.dimension = 0;
                  s.readonly = false;
                  s.defaultValue = "";
                  outArgs.createProperty(s);
                  outArgs.setDoubleProperty(name, time, 0);
                  outArgs.setDoubleProperty(name, time, 1);
                  outArgs.setDoubleProperty(name, view, 2);
              }
          }
          
#         ifdef OFX_DEBUG_ACTIONS
          OfxPlugin *ofxp = _plugin->getPluginHandle()->getOfxPlugin();
          const char* id = ofxp->pluginIdentifier;
          std::cout << "OFX: "<<id<<"("<<(void*)ofxp<<")->"<<kFnOfxImageEffectActionGetFrameViewsNeeded<<"("<<time<<"," <<  view << ")"<<std::endl;
#         endif
          
          stat = mainEntry(kFnOfxImageEffectActionGetFrameViewsNeeded,
                           this->getHandle(),
                           &inArgs,
                           &outArgs);
          
#         ifdef OFX_DEBUG_ACTIONS
          std::cout << "OFX: "<<id<<"("<<(void*)ofxp<<")->"<<kFnOfxImageEffectActionGetFrameViewsNeeded<<"("<<time<<"," <<  view << ")->"<<StatStr(stat);
          if (stat == kOfxStatOK) {
              std::cout << ": ";
              for(std::map<std::string, ClipInstance*>::iterator it=_clips.begin();
                  it!=_clips.end();
                  ++it) {
                  std::string name = kClipPropFrameRangeViewPrefix + it->first;
                  std::cout << it->first << "->[";
                  
                  int nRanges = outArgs.getDimension(name);
                  for(int r=0;r<nRanges;){
                      double min = outArgs.getDoubleProperty(name,r);
                      double max = outArgs.getDoubleProperty(name,r+1);
                      int view = (int)outArgs.getDoubleProperty(name, r+2);
                      r += 3;
                      std::cout <<"("<< min <<"," <<max<<","<<view <<")";
                      if (r < nRanges-1) {
                          std::cout << ",";
                      }
                  }
                  std::cout << "]";
                  
              }
          }
          std::cout << std::endl;
#         endif
          
          OfxRangeD defaultRange;
          defaultRange.min =
          defaultRange.max = time;
          int defaultView = view;
          
          std::vector<OfxRangeD> defaultRangeV;
          defaultRangeV.push_back(defaultRange);
          std::map<int,std::vector<OfxRangeD> > defaultFrameViewMap;
          defaultFrameViewMap.insert(std::make_pair(defaultView, defaultRangeV));
          
          for(std::map<std::string, ClipInstance*>::iterator it=_clips.begin();
              it!=_clips.end();
              ++it) {
              
              if (it->second->isOutput()) {
                  continue;
              }
              
              ClipInstance *clip = it->second;
              if (stat != kOfxStatOK) {
                  rangeMap.insert(std::make_pair(clip, defaultFrameViewMap));
              } else {
                  
                  std::map<int,std::vector<OfxRangeD> > frameViewMap;
                  
                  std::string name = kClipPropFrameRangeViewPrefix + it->first;
                  int nRanges = outArgs.getDimension(name);
                  for (int r = 0 ; r < nRanges; ){
                      OfxRangeD range;
                      range.min = outArgs.getDoubleProperty(name,r);
                      range.max = outArgs.getDoubleProperty(name,r+1);
                      int view = (int)outArgs.getDoubleProperty(name, r+2);
                      r += 3;
                      
                      
                      std::map<int,std::vector<OfxRangeD> >::iterator foundView = frameViewMap.find(view);
                      if (foundView != frameViewMap.end()) {
                          foundView->second.push_back(range);
                      } else {
                          std::vector<OfxRangeD> rangeV;
                          rangeV.push_back(range);
                          frameViewMap.insert(std::make_pair(view, rangeV));
                      }
                      
                  }
                  rangeMap.insert(std::make_pair(clip, frameViewMap));
              }
          }
          return stat;
      }
      catch (const Property::Exception &) {
        // e.g. the plug-in returned NaN values in outArgs (Set::getDoubleProperty() throws
        // kOfxStatErrValue): the action failed, but the exception must not reach the host
        return kOfxStatFailed;
      }
#endif

      ////////////////////////////////////////////////////////////////////////////////
      /// see how many frames are needed from each clip to render the indicated frame
      OfxStatus Instance::getFrameNeededAction(OfxTime time, 
                                               RangeMap &rangeMap)
      try {
        if ( OFX::IsNaN(time) ) {
          return kOfxStatFailed;
        }
        OfxStatus stat = kOfxStatReplyDefault;
        Property::Set outArgs;
      
        if(temporalAccess()) {
          static const Property::PropSpec inStuff[] = {
            { kOfxPropTime, Property::eDouble, 1, true, "0" },          
#ifdef OFX_EXTENSIONS_NUKE
            { kFnOfxImageEffectPropView, Property::eInt, 1, true, "0" },
#endif
            Property::propSpecEnd
          };
          Property::Set inArgs(inStuff);       
          inArgs.addProperties(ofx15ThumbnailRenderArgs);
          setThumbnailRenderArg(inArgs, this);
          inArgs.setDoubleProperty(kOfxPropTime,time);
        
        
          for(std::map<std::string, ClipInstance*>::iterator it=_clips.begin();
              it!=_clips.end();
              ++it) {
            if(!it->second->isOutput()) {
              Property::PropSpec s;
              std::string name = kClipPropFrameRangePrefix + it->first;
              
              s.name = name.c_str();
              s.type = Property::eDouble;
              s.dimension = 0;
              s.readonly = false;
              s.defaultValue = "";
              outArgs.createProperty(s);
              /// intialise it to the current frame
              outArgs.setDoubleProperty(name, time, 0);
              outArgs.setDoubleProperty(name, time, 1);
            }
          }

#         ifdef OFX_DEBUG_ACTIONS
            OfxPlugin *ofxp = _plugin->getPluginHandle()->getOfxPlugin();
            const char* id = ofxp->pluginIdentifier;
            std::cout << "OFX: "<<id<<"("<<(void*)ofxp<<")->"<<kOfxImageEffectActionGetFramesNeeded<<"("<<time<<")"<<std::endl;
#         endif
          stat = mainEntry(kOfxImageEffectActionGetFramesNeeded,
                           this->getHandle(),
                           &inArgs,
                           &outArgs);
#         ifdef OFX_DEBUG_ACTIONS
            std::cout << "OFX: "<<id<<"("<<(void*)ofxp<<")->"<<kOfxImageEffectActionGetFramesNeeded<<"("<<time<<")->"<<StatStr(stat);
            if (stat == kOfxStatOK) {
                std::cout << ": ";
                for(std::map<std::string, ClipInstance*>::iterator it=_clips.begin();
                    it!=_clips.end();
                    ++it) {
                    ClipInstance *clip = it->second;

                    if(!clip->isOutput()) {
                        std::string name = kClipPropFrameRangePrefix + it->first;
                        std::cout << it->first << "->[";

                        int nRanges = outArgs.getDimension(name);
                        for(int r=0;r<nRanges;){
                            double min = outArgs.getDoubleProperty(name,r);
                            double max = outArgs.getDoubleProperty(name,r+1);
                            r += 2;
                            std::cout <<"("<<min<<","<<max<<")";
                            if (r < nRanges-1) {
                                std::cout << ",";
                            }
                        }
                        std::cout << "]";
                    }
                }
            }
            std::cout << std::endl;
#         endif
        }
        
        OfxRangeD defaultRange;
        defaultRange.min = 
          defaultRange.max = time;

        for(std::map<std::string, ClipInstance*>::iterator it=_clips.begin();
            it!=_clips.end();
            ++it) {
          ClipInstance *clip = it->second;
          
          if(!clip->isOutput()) {
            if(stat != kOfxStatOK) {
              rangeMap[clip].push_back(defaultRange);
            }
            else {
              std::string name = kClipPropFrameRangePrefix + it->first;
          
              int nRanges = outArgs.getDimension(name);
              if(nRanges%2 != 0)
                return kOfxStatFailed; // bad! needs to be divisible by 2

              if(nRanges == 0) {
                rangeMap[clip].push_back(defaultRange);
              }
              else {
                for(int r=0;r<nRanges;){
                  double min = outArgs.getDoubleProperty(name,r);
                  double max = outArgs.getDoubleProperty(name,r+1);
                  r += 2;
                
                  OfxRangeD range;
                  range.min = min;
                  range.max = max;
                  rangeMap[clip].push_back(range);
                }
              }
            }
          }
        }

        return stat;
      }
      catch (const Property::Exception &) {
        // e.g. the plug-in returned NaN values in outArgs (Set::getDoubleProperty() throws
        // kOfxStatErrValue): the action failed, but the exception must not reach the host
        return kOfxStatFailed;
      }

      OfxStatus Instance::isIdentityAction(OfxTime     &time,
                                           const std::string &  field,
                                           const OfxRectI &renderRoI,
                                           OfxPointD   renderScale,
#ifdef OFX_EXTENSIONS_NUKE
                                           int& view,
                                           std::string& plane,
#endif
                                           std::string &clip)
      try {
        if ( OFX::IsNaN(time) ) {
          return kOfxStatFailed;
        }
        static const Property::PropSpec inStuff[] = {
          { kOfxPropTime, Property::eDouble, 1, true, "0" },
          { kOfxImageEffectPropFieldToRender, Property::eString, 1, true, "" }, 
          { kOfxImageEffectPropRenderWindow, Property::eInt, 4, true, "0" },
          { kOfxImageEffectPropRenderScale, Property::eDouble, 2, true, "0" },
#ifdef OFX_EXTENSIONS_NUKE
          { kFnOfxImageEffectPropView, Property::eInt, 1, true, "0" },
          { kOfxImageEffectPropIdentityPlane, Property::eString, 1, true, ""},
#endif
          Property::propSpecEnd
        };

        static const Property::PropSpec outStuff[] = {
          { kOfxPropTime, Property::eDouble, 1, false, "0.0" },
          { kOfxPropName, Property::eString, 1, false, "" },
#ifdef OFX_EXTENSIONS_NUKE
          { kFnOfxImageEffectPropView, Property::eInt, 1, false, "0" },
          { kOfxImageEffectPropIdentityPlane, Property::eString, 1, false, ""},
#endif
          Property::propSpecEnd
        };

        Property::Set inArgs(inStuff);        
        inArgs.addProperties(ofx15ThumbnailRenderArgs);
        setThumbnailRenderArg(inArgs, this);

        inArgs.setStringProperty(kOfxImageEffectPropFieldToRender,field);
        inArgs.setDoubleProperty(kOfxPropTime,time);
        inArgs.setIntPropertyN(kOfxImageEffectPropRenderWindow, &renderRoI.x1, 4);
        inArgs.setDoublePropertyN(kOfxImageEffectPropRenderScale, &renderScale.x, 2);
#ifdef OFX_EXTENSIONS_NUKE
        // an empty plane: a host without the image-plane extension (e.g. an OFX 1.4 host), which
        // passes no kOfxImageEffectPropIdentityPlane in inArgs or outArgs
        const bool hasPlane = !plane.empty();
        inArgs.setIntProperty(kFnOfxImageEffectPropView, view);
        if (hasPlane) {
          inArgs.setStringProperty(kOfxImageEffectPropIdentityPlane, plane);
        } else {
          inArgs.removeProperty(kOfxImageEffectPropIdentityPlane);
        }
#endif
          
        Property::Set outArgs(outStuff);
#ifdef OFX_EXTENSIONS_NUKE
        // set the default value on outArgs for backward compatibility
        outArgs.setIntProperty(kFnOfxImageEffectPropView, view);
        if (hasPlane) {
          outArgs.setStringProperty(kOfxImageEffectPropIdentityPlane, plane);
        } else {
          outArgs.removeProperty(kOfxImageEffectPropIdentityPlane);
        }
#endif

#       ifdef OFX_DEBUG_ACTIONS
          OfxPlugin *ofxp = _plugin->getPluginHandle()->getOfxPlugin();
          const char* id = ofxp->pluginIdentifier;
          std::cout << "OFX: "<<id<<"("<<(void*)ofxp<<")->"<<kOfxImageEffectActionIsIdentity<<"("<<time<<","<<field<<",("<<renderRoI.x1<<","<<renderRoI.y1<<","<<renderRoI.x2<<","<<renderRoI.y2<<"),("<<renderScale.x<<","<<renderScale.y<<"))"<<std::endl;
#       endif
        outArgs.setDoubleProperty(kOfxPropTime,time);

        OfxStatus st = mainEntry(kOfxImageEffectActionIsIdentity,
                                 this->getHandle(),
                                 &inArgs,
                                 &outArgs);        

#       ifdef OFX_DEBUG_ACTIONS
          std::cout << "OFX: "<<id<<"("<<(void*)ofxp<<")->"<<kOfxImageEffectActionIsIdentity<<"("<<time<<","<<field<<",("<<renderRoI.x1<<","<<renderRoI.y1<<","<<renderRoI.x2<<","<<renderRoI.y2<<"),("<<renderScale.x<<","<<renderScale.y<<"))->"<<StatStr(st);
          if(st==kOfxStatOK){
              std::cout << ": "<<outArgs.getDoubleProperty(kOfxPropTime)<<","<<outArgs.getStringProperty(kOfxPropName);
          }
          std::cout<<std::endl;
#       endif

        if(st==kOfxStatOK){
          time = outArgs.getDoubleProperty(kOfxPropTime);
          clip = outArgs.getStringProperty(kOfxPropName);
#ifdef OFX_EXTENSIONS_NUKE
          // (not in outArgs if the host doesn't offer the views and planes: hostOffersActionArg())
          if (outArgs.fetchProperty(kFnOfxImageEffectPropView)) {
            view = outArgs.getIntProperty(kFnOfxImageEffectPropView);
          }
          if (hasPlane && outArgs.fetchProperty(kOfxImageEffectPropIdentityPlane)) {
            plane = outArgs.getStringProperty(kOfxImageEffectPropIdentityPlane);
          }
#endif
        }
        
        return st;
      }
      catch (const Property::Exception &) {
        // e.g. the plug-in returned NaN values in outArgs (Set::getDoubleProperty() throws
        // kOfxStatErrValue): the action failed, but the exception must not reach the host
        return kOfxStatFailed;
      }

      /// Get whether the component is a supported 'chromatic' component (RGBA or alpha) in
      /// the base API.
      /// Override this if you have extended your chromatic colour types (eg RGB) and want
      /// the clip preferences logic to still work
      bool Instance::isChromaticComponent(const std::string &str) const
      {
        if(str == kOfxImageComponentRGBA)
          return true;
        if(str == kOfxImageComponentRGB)
          return true;
#      ifdef OFX_EXTENSIONS_NATRON
        if(str == kNatronOfxImageComponentXY)
          return true;
#      endif
        if(str == kOfxImageComponentAlpha)
          return true;
        return false;
      }
      
      /// function to check for multiple bit depth support
      /// The answer will depend on host, plugin and context
      bool Instance::canCurrentlyHandleMultipleClipDepths() const
      {
        /// does the host support 'em
        bool hostSupports = gImageEffectHost->getProperties().getIntProperty(kOfxImageEffectPropSupportsMultipleClipDepths) != 0;;

        /// does the plug-in support 'em
        bool pluginSupports = supportsMultipleClipDepths();

        /// no support, so no
        if(!hostSupports || !pluginSupports)
          return false;

        /// if filter context, no support, tempted to change this though
        if(_context == kOfxImageEffectContextFilter)
          return false;

        /// if filter context, no support
        if(_context == kOfxImageEffectContextGenerator ||
           _context == kOfxImageEffectContextTransition ||
           _context == kOfxImageEffectContextPaint ||
           _context == kOfxImageEffectContextRetimer)
          return false;
        
        /// OK we're cool
        return true;
      }
      
      /// Setup the default clip preferences on the clips
      void Instance::setDefaultClipPreferences()
      {
        /// is there multiple bit depth support? Depends on host, plugin and context
        bool multiBitDepth = canCurrentlyHandleMultipleClipDepths();

        /// OK find the deepest chromatic component on our input clips and the one with the
        /// most components
        bool hasSetCompsAndDepth = false;
        std::string deepestBitDepth = kOfxBitDepthNone;
        std::string mostComponents  = kOfxImageComponentNone;       
        std::string maskComponents  = kOfxImageComponentNone; // the masks' most chromatic (see below)
        // the union of two chromatic components (or kOfxImageComponentNone, none yet): if one is
        // Alpha and the other anything else than just Alpha, RGBA; else the most chromatic. Alpha
        // alone gives Alpha, as the spec and Support's ImageEffect::getDefaultOutputClipComponents() say
        auto joinComponents = [this](const std::string &a, const std::string &b) -> std::string {
          if (a != kOfxImageComponentNone && b != kOfxImageComponentNone &&
              (a == kOfxImageComponentAlpha) != (b == kOfxImageComponentAlpha)) {
            return kOfxImageComponentRGBA;
          }
          return findMostChromaticComponents(a, b);
        };
        // the components of a connected input clip, as it supports them, if they are chromatic;
        // else kOfxImageComponentNone
        auto connectedComponents = [this](const char *name) -> std::string {
          const ClipInstance *clip = getClip(name);
          if (clip && clip->getConnected()) {
            const std::string comp = clip->findSupportedComp(clip->getUnmappedComponents());
            if (isChromaticComponent(comp)) {
              return comp;
            }
          }
          return kOfxImageComponentNone;
        };
        double frameRate = getFrameRate(); //< default to the project frame rate
        double par = getProjectPixelAspectRatio(); //< the first connected input's, else the project's
        bool parSet = false;
        std::string premult;
        for(std::map<std::string, ClipInstance*>::iterator it=_clips.begin();
            it!=_clips.end();
            ++it) {
          ClipInstance *clip = it->second;

          if(!clip->isOutput()) {
            bool connected = clip->getConnected();
             
            if (connected) {
              frameRate = Maximum(frameRate, clip->getFrameRate());
              if (!parSet) {
                par = clip->getAspectRatio();
                parSet = true;
              }
            }

            std::string rawComp  = clip->getUnmappedComponents();
            rawComp = clip->findSupportedComp(rawComp); // turn that into a comp the plugin expects on that clip

            const std::string &rawDepth = clip->getUnmappedBitDepth();
            const std::string &rawPreMult = clip->getPremult();            
              
            if(isChromaticComponent(rawComp)) {
              // Note: first chromatic input gives the default output premult too, even if not connected
              // (else the output of generators may be opaque even if the host default is premultiplied)
              if(rawComp == kOfxImageComponentRGBA && (connected || premult.empty())) {
                if(rawPreMult == kOfxImagePreMultiplied)
                  premult = kOfxImagePreMultiplied;
                else if(rawPreMult == kOfxImageUnPreMultiplied && premult != kOfxImagePreMultiplied)
                  premult = kOfxImageUnPreMultiplied;
              }
                
              if(connected) {
                //Update deepest bitdepth and most components only if the infos are relevant, i.e: only if the clip is connected
                hasSetCompsAndDepth = true;
                deepestBitDepth = FindDeepestBitDepth(deepestBitDepth, rawDepth);
                // a mask ("will only ever have single channel alpha images fetched from it",
                // kOfxImageClipPropIsMask) stays out of the union, whatever the clips' order: an RGB
                // Source with a mask keeps an RGB default (Alpha and RGB would make RGBA), as
                // https://github.com/NatronGitHub/Natron/pull/2529 does; it still counts for the depth
                if (clip->isMask()) {
                  maskComponents = findMostChromaticComponents(maskComponents, rawComp);
                } else {
                  mostComponents = joinComponents(mostComponents, rawComp);
                }
              }
            }
          }
        }
        // the masks only count as the most chromatic, after the union: with only masks connected,
        // Alpha ("otherwise A if the effect has any inputs", ofxClipPreferences.rst)
        mostComponents = findMostChromaticComponents(mostComponents, maskComponents);
        if (!hasSetCompsAndDepth) {
          mostComponents = kOfxImageComponentRGBA;
          deepestBitDepth = kOfxBitDepthFloat;
        }
        // the output's components follow the context's rules (ofxImageEffectContexts.rst), whatever
        // the other inputs (which "must all be optional"):
        // - filter: "a plugin cannot change the component type of the *Output* clip, it will
        //   always be the same as the *Source* clip";
        // - paint and retimer: "the component type of *Source* and *Output* will always be the
        //   same" (the paint context's Brush stays Alpha);
        // - transition: "the component types of the "SourceFrom", "SourceTo" and *Output* clips
        //   will always be the same": all three get the union of the two sources' components.
        // The general context has "no constraints": the union of all the connected inputs but the
        // masks (see above).
        // The clips get the same default pixel depth in all these contexts, as
        // canCurrentlyHandleMultipleClipDepths() is false there. In the paint, retimer and
        // transition contexts ("the pixel depths of [these] clips will always be the same", "a
        // plugin cannot change any of the pixel preferences of any of the clips"),
        // getClipPreferences() also ignores the plug-in's components, depths and output pixel aspect
        // ratio on the mandated clips (pluginMayNotSetPixelPreferences()); in the filter and generator
        // contexts, only their components (pluginMayNotSetComponents()).
        std::string outputComponents = mostComponents;
        std::string transitionComponents = kOfxImageComponentNone; // transition: SourceFrom's and SourceTo's
        if (_context == kOfxImageEffectContextFilter ||
            _context == kOfxImageEffectContextPaint ||
            _context == kOfxImageEffectContextRetimer) {
          const std::string sourceComp = connectedComponents(kOfxImageEffectSimpleSourceClipName);
          if (sourceComp != kOfxImageComponentNone) {
            outputComponents = sourceComp;
          }
        } else if (_context == kOfxImageEffectContextTransition) {
          const std::string sources = joinComponents(connectedComponents(kOfxImageEffectTransitionSourceFromClipName),
                                                     connectedComponents(kOfxImageEffectTransitionSourceToClipName));
          if (sources != kOfxImageComponentNone) {
            outputComponents = transitionComponents = sources;
          }
        }

        /// set some stuff up
        _outputFrameRate           = frameRate;
        _outputPixelAspectRatio    = par;
        _outputFielding            = getDefaultOutputFielding();
        _continuousSamples         = false;
        _frameVarying              = false;

        /// now find the best depth that the plugin supports
        deepestBitDepth = bestSupportedDepth(deepestBitDepth);

        /// now add the clip gubbins to the out args
        for(std::map<std::string, ClipInstance*>::iterator it=_clips.begin();
            it!=_clips.end();
            ++it) {
          ClipInstance *clip = it->second;

          std::string comp, depth;

          std::string rawComp  = clip->getUnmappedComponents();
          rawComp = clip->findSupportedComp(rawComp); // turn that into a comp the plugin expects on that clip
          const std::string &rawDepth = clip->getUnmappedBitDepth();

          if(isChromaticComponent(rawComp)) {
                
            if(clip->isOutput() || clip->isOptional()) {
              // "Optional input clips can always have their component types remapped"
              // http://openfx.sourceforge.net/Documentation/1.3/ofxProgrammingReference.html#id482755
              depth = deepestBitDepth;
              comp = clip->findSupportedComp(clip->isOutput() ? outputComponents : mostComponents);
                  
              clip->setPixelDepth(depth);
              clip->setComponents(comp);
              if(clip->isOutput() && premult.empty() &&
                 (comp == kOfxImageComponentRGBA || comp == kOfxImageComponentAlpha)) {
                premult = kOfxImagePreMultiplied;
              }
            }
            else {
              // a mandated input keeps its own components, but for the transition context's
              // SourceFrom and SourceTo, which get the same as the Output (see above)
              const bool transitionSource = transitionComponents != kOfxImageComponentNone &&
                (it->first == kOfxImageEffectTransitionSourceFromClipName ||
                 it->first == kOfxImageEffectTransitionSourceToClipName);
              comp  = transitionSource ? clip->findSupportedComp(transitionComponents) : rawComp;
              depth = multiBitDepth ? bestSupportedDepth(rawDepth) : deepestBitDepth;
                  
              clip->setPixelDepth(depth);
              clip->setComponents(comp);
            }
          }
          else {
            /// hmm custom component type, don't touch it and pass it through
            clip->setPixelDepth(rawDepth);
            clip->setComponents(rawComp);
          }
        }
        // default to a reasonable value if there is no input
        if (premult.empty()) {
          premult = kOfxImageOpaque;
        }
        // set output premultiplication
        _outputPreMultiplication = premult;
      }

      /// Initialise the clip preferences arguments, override this to do
      /// stuff with wierd components etc...
      void Instance::setupClipPreferencesArgs(Property::Set &outArgs)
      {
        /// reset all the clip prefs stuff to their defaults
        setDefaultClipPreferences();

        static const Property::PropSpec clipPrefsStuffs []=
          {
            { kOfxImageEffectPropFrameRate,          Property::eDouble,  1, false,  "1" },
            { kOfxImageEffectPropPreMultiplication,  Property::eString,  1, false,  "" },
            { kOfxImageClipPropFieldOrder,           Property::eString,  1, false,  "" },
            { kOfxImageClipPropContinuousSamples,    Property::eInt,     1, false,  "0" },
            { kOfxImageEffectFrameVarying,           Property::eInt,     1, false,  "0" },
            Property::propSpecEnd
          };
        
        outArgs.addProperties(clipPrefsStuffs);
#ifdef OFX_EXTENSIONS_NATRON
        // the output format (kOfxImageClipPropFormat, a Natron extension), if the host has it
        // (Host::supportsClipFormat()); without it, setting the default format below does nothing
        if (!gImageEffectHost || gImageEffectHost->supportsClipFormat()) {
          static const Property::PropSpec formatStuffs[] = {
            { kOfxImageClipPropFormat,             Property::eInt,     4, false,   "0"},
            Property::propSpecEnd
          };
          outArgs.addProperties(formatStuffs);
        }
#endif
        
        /// set the default for those

        /// the plug-in may set the clip depths iff the host and the plug-in both support multiple clip
        /// depths, but not those of the mandated clips in the paint, retimer and transition contexts
        const bool pluginMaySetDepths =
          gImageEffectHost->getProperties().getIntProperty(kOfxImageEffectPropSupportsMultipleClipDepths) != 0 &&
          supportsMultipleClipDepths();

        outArgs.setStringProperty(kOfxImageClipPropFieldOrder, _outputFielding);
        outArgs.setStringProperty(kOfxImageEffectPropPreMultiplication, _outputPreMultiplication);

        /// now add the clip gubbins to the out args
        double projectPAR = getProjectPixelAspectRatio();

#ifdef OFX_EXTENSIONS_NATRON
        double projectExtent[2];
        double projectOffset[2];
        getProjectOffset(projectOffset[0], projectOffset[1]);
        getProjectExtent(projectExtent[0], projectExtent[1]);
        // Project format is in canonical coordinates, so divide by PAR
        if (projectPAR != 0.) {
          projectOffset[0] /= projectPAR;
          projectExtent[0] /= projectPAR;
        }
        // the output's default format (ofxNatron.h, as Natron): the format of the first connected
        // non-optional input, in the order of declaration; else the first connected optional input's;
        // else (a generator, nothing connected) the project's
        OfxRectI outputFormat = { (int)(projectOffset[0] + 0.5),
                                  (int)(projectOffset[1] + 0.5),
                                  (int)(projectOffset[0] + projectExtent[0] + 0.5),
                                  (int)(projectOffset[1] + projectExtent[1] + 0.5)};
#endif




        const bool pluginMultipleClipPARs = supportsMultipleClipPARs();
        const bool hostMultipleClipPARs =
          gImageEffectHost->getProperties().getIntProperty(kOfxImageEffectPropSupportsMultipleClipPARs) != 0;
        /// get the PAR of inputs, if it has different PARs and the effect does not support multiple clips PAR, throw an exception
        double inputPar = 1.;

        bool inputParSet = false;
        for (std::map<std::string, ClipInstance*>::iterator it2 = _clips.begin(); it2 != _clips.end(); ++it2) {
          if (!it2->second->isOutput() && it2->second->getConnected()) {
            if (!inputParSet) {
              inputPar = it2->second->getAspectRatio();
              inputParSet = true;
            } else if (!pluginMultipleClipPARs && inputPar != it2->second->getAspectRatio()) {
              // We have several inputs with different aspect ratio, which should be forbidden by the host.
              throw Property::Exception(kOfxStatErrValue);
            }
          }
        }
#ifdef OFX_EXTENSIONS_NATRON
        const ClipInstance *firstOptional = NULL;
        const ClipInstance *firstNonOptional = NULL;
        for (int i = 0; !firstNonOptional && i < getNClips(); ++i) {
          const ClipInstance *clip = getNthClip(i);
          if (clip && !clip->isOutput() && clip->getConnected()) {
            if (!clip->isOptional()) {
              firstNonOptional = clip;
            } else if (!firstOptional) {
              firstOptional = clip;
            }
          }
        }
        if (const ClipInstance *formatClip = firstNonOptional ? firstNonOptional : firstOptional) {
          outputFormat = formatClip->getFormat();
        }
#endif

        for(std::map<std::string, ClipInstance*>::iterator it=_clips.begin();
            it!=_clips.end();
            ++it) {
          ClipInstance *clip = it->second;

          std::string componentParamName = kClipPropComponentsPrefix + it->first;
          std::string depthParamName     = kClipPropDepthPrefix + it->first;
          std::string parParamName       = kClipPropPARPrefix + it->first;

          Property::PropSpec specComp = {componentParamName.c_str(),  Property::eString, 0, false,          ""}; // note the support for multi-planar clips
          outArgs.createProperty(specComp);
          outArgs.setStringProperty(componentParamName.c_str(), clip->getComponents().c_str()); // as it is variable dimension, there is no default value, so we have to set it explicitly

          // The plug-in may only set the clip depths if both the host and the plug-in support multiple clip
          // depths (ofxClipPreferences.rst: "If both the plugin and host set this to 1, then the plugin can,
          // during the kOfxImageEffectActionGetClipPreferences, specify how the host is to map each clip,
          // including the output clip. Note that this is the only case where a plugin may set the output
          // depth."), but not on a mandated clip in the paint, retimer and transition contexts ("a plugin
          // cannot change any of the pixel preferences of any of the clips", ofxImageEffectContexts.rst).
          // Otherwise the property is read-only, and plug-in writes are refused.
          const bool pluginMaySetDepth = pluginMaySetDepths && !pluginMayNotSetPixelPreferences(*clip);
          Property::PropSpec specDep = {depthParamName.c_str(),       Property::eString, 1, !pluginMaySetDepth, clip->getPixelDepth().c_str()};
          outArgs.createProperty(specDep);

          // The plug-in may set a clip's PAR if the host supports multiple clip PARs and either the
          // plug-in does too, or the clip is the output and no input is connected (a generator).
          // ofxImageEffect.h, kOfxImageEffectPropSupportsMultipleClipPARs: "it will allow the plugin
          // to explicitly set the output clip's aspect ratio"; ofxClipPreferences.rst: "If *both* the
          // plugin and host set this to 1, then the plugin can [...] specify how the host is to map
          // each clip". With no input, there is no input PAR to match.
          const bool pluginMaySetPAR =
            hostMultipleClipPARs && (pluginMultipleClipPARs || (clip->isOutput() && !inputParSet));
          Property::PropSpec specPAR = {parParamName.c_str(),         Property::eDouble, 1, !pluginMaySetPAR, "1"};
          outArgs.createProperty(specPAR);
          if (!clip->isOutput()) {
            // If the clip is input, use the same par for all inputs unless the plug-in supports multiple clips PAR
            double par;
            if (!pluginMultipleClipPARs && inputParSet) {
                par = inputPar;
            } else if (pluginMultipleClipPARs) {
                par = clip->getAspectRatio();
            } else {
                par = projectPAR;
            }
            outArgs.setDoubleProperty(parParamName, par);
          } else {
            // the output: the inputs' PAR, else the project's
            outArgs.setDoubleProperty(parParamName, inputParSet ? inputPar : projectPAR);
          }
        }
          
        //Set the output frame rate according to what input clips have. Several inputs with different frame rates should be
        //forbidden by the host.
        bool outputFrameRateSet = false;
        double outputFrameRate = _outputFrameRate;
        for (std::map<std::string, ClipInstance*>::iterator it2 = _clips.begin(); it2 != _clips.end(); ++it2) {
            if (!it2->second->isOutput() && it2->second->getConnected()) {
                if (!outputFrameRateSet) {
                    outputFrameRate = it2->second->getFrameRate();
                    outputFrameRateSet = true;
                } else if (outputFrameRate != it2->second->getFrameRate()) {
                    // We have several inputs with different frame rates
                    throw Property::Exception(kOfxStatErrValue);
                }
            }
        }
          
        // the default until the action sets one, as the plug-in gets it (getClipPreferences() compares
        // the plug-in's rate with it when the host's kOfxImageEffectPropSetableFrameRate is 0)
        _outputFrameRate = outputFrameRate;
        outArgs.setDoubleProperty(kOfxImageEffectPropFrameRate, outputFrameRate);
#ifdef OFX_EXTENSIONS_NATRON
        outArgs.setIntPropertyN(kOfxImageClipPropFormat, (const int*)&outputFormat.x1, 4);
        // the default until the action sets one (as setDefaultClipPreferences() does for the others)
        _outputFormat = outputFormat;
#endif

        // OFX 1.5 colour management
        setupClipPreferencesColourArgs(outArgs);
      }

      /// the idea here is the clip prefs live as active props on the effect
      /// and are set up by clip preferences. The action manages the clip
      /// preferences bits. We also monitor clip and param changes and
      /// flag when clip prefs is dirty.      
      /// call the clip preferences action
      bool Instance::getClipPreferences()
      try {
        /// create the out args with the stuff that does not depend on individual clips
        Property::Set outArgs;

        setupClipPreferencesArgs(outArgs);


#       ifdef OFX_DEBUG_ACTIONS
          OfxPlugin *ofxp = _plugin->getPluginHandle()->getOfxPlugin();
          const char* id = ofxp->pluginIdentifier;
          std::cout << "OFX: "<<id<<"("<<(void*)ofxp<<")->"<<kOfxImageEffectActionGetClipPreferences<<"()"<<std::endl;
#       endif
        OfxStatus st = mainEntry(kOfxImageEffectActionGetClipPreferences,
                                 this->getHandle(),
                                 0,
                                 &outArgs);
#       ifdef OFX_DEBUG_ACTIONS
          std::cout << "OFX: "<<id<<"("<<(void*)ofxp<<")->"<<kOfxImageEffectActionGetClipPreferences<<"()->"<<StatStr(st);
#       endif

        if(st!=kOfxStatOK && st!=kOfxStatReplyDefault) {
#       ifdef OFX_DEBUG_ACTIONS
            std::cout << std::endl;
#       endif
          /// ouch
          return false;
        }

#       ifdef OFX_DEBUG_ACTIONS
          std::cout << ": ";
#       endif
        /// OK, go pump the components/depths back into the clips themselves
        std::string ignored; // the requests ignored (pluginMayNotSetComponents(), pluginMayNotSetPixelPreferences())
        for(std::map<std::string, ClipInstance*>::iterator it=_clips.begin();
            it!=_clips.end();
            ++it) {
            ClipInstance *clip = it->second;

            std::string componentParamName = kClipPropComponentsPrefix + it->first;
            std::string depthParamName = kClipPropDepthPrefix + it->first;
            std::string parParamName = kClipPropPARPrefix + it->first;

#       ifdef OFX_DEBUG_ACTIONS
            std::cout << it->first<<"->"<<outArgs.getStringProperty(depthParamName)<<","<<outArgs.getStringProperty(componentParamName)<<","<<outArgs.getDoubleProperty(parParamName)<<" ";
#       endif

            // a depth that the plug-in may not set (read-only, see setupClipPreferencesArgs()) keeps
            // the one setDefaultClipPreferences() chose, even if the ePluginReadOnlyWarn or
            // ePluginReadOnlyIgnore policy let the plug-in write it: then "the host will
            // transparently map all of an effect's input and output clips to a single depth"
            // (ofxClipPreferences.rst)
            const Property::String *depthProp = outArgs.fetchStringProperty(depthParamName);
            const bool fixedPixelPreferences = pluginMayNotSetPixelPreferences(*clip);
            if (depthProp && !depthProp->getPluginReadOnly()) {
              clip->setPixelDepth(depthProp->getValue());
            } else if (depthProp && fixedPixelPreferences && depthProp->getValue() != clip->getPixelDepth()) {
              // (written despite the read-only flag: the ePluginReadOnlyWarn or Ignore policy)
              ignored += " " + depthParamName + " " + depthProp->getValue() + ";";
            }
            const std::string components = outArgs.getStringProperty(componentParamName);
            if (gImageEffectHost->keepClipComponents(*clip)) {
              if (!clip->isOutput()) {
                // the output keeps the default that setDefaultClipPreferences() chose
                clip->setComponents(clip->findSupportedComp(clip->getUnmappedComponents()));
              }
            } else if (!pluginMayNotSetComponents(*clip)) {
              clip->setComponents(components);
            } else if (components != clip->getComponents()) {
              // the default stays
              ignored += " " + componentParamName + " " + components + ";";
            }
            // only the output PAR is kept: the input PARs belong to the host (ClipInstance has no PAR
            // setter). The PAR "must be set to a positive non zero double value" (ofxImageEffect.h):
            // otherwise the default stays.
            if (clip->isOutput()) {
              const double par = outArgs.getDoubleProperty(parParamName);
              if (par > 0. && !OFX::IsNaN(par) && !OFX::IsInfinite(par)) {
                if (!fixedPixelPreferences) {
                  _outputPixelAspectRatio = par;
                } else if (par != _outputPixelAspectRatio) {
                  // the default stays
                  std::ostringstream value;
                  value << par;
                  ignored += " " + parParamName + " " + value.str() + ";";
                }
              }
            }
          }

        // once per plug-in, context and set of ignored requests (a host may run the action at each
        // param change), naming each clip and property
        if (!ignored.empty() && firstTimeFor(_plugin, "pixel preferences " + _context + ignored)) {
          const std::string rule = onlyComponentsFixed(_context) ?
            "\"mandated input clips cannot have their component types remapped, nor can the output\" (ofxClipPreferences.rst)" :
            "\"a plugin cannot change any of the pixel preferences of any of the clips\" (ofxImageEffectContexts.rst)";
          logMessage(LogLevel::Warning, "OFX: warning: " + pluginName(_plugin) + ": kOfxImageEffectActionGetClipPreferences in " +
                     _context + ": " + rule + ", ignored:" + ignored);
        }
        // kOfxImageEffectPropSetableFrameRate "0 - in which case the plugin may not change the frame
        // rate of the output clip" (ofxImageEffect.h): then the default stays, with a warning once per
        // plug-in and value
        const double frameRate = outArgs.getDoubleProperty(kOfxImageEffectPropFrameRate);
        if (frameRate != _outputFrameRate &&
            gImageEffectHost->getProperties().getIntProperty(kOfxImageEffectPropSetableFrameRate) == 0) {
          std::ostringstream value;
          value << frameRate;
          if (firstTimeFor(_plugin, "output frame rate " + value.str())) {
            logMessage(LogLevel::Warning, "OFX: warning: " + pluginName(_plugin) +
                       ": kOfxImageEffectActionGetClipPreferences: the host's kOfxImageEffectPropSetableFrameRate is 0, "
                       "\"the plugin may not change the frame rate of the output clip\" (ofxImageEffect.h), ignored: "
                       "kOfxImageEffectPropFrameRate " + value.str());
          }
        } else {
          _outputFrameRate = frameRate;
        }
        // kOfxImageEffectPropSetableFielding "0 - in which case the plugin may not change the fielding
        // of the output clip", and kOfxImageClipPropFieldOrder "must be one of kOfxImageFieldNone,
        // kOfxImageFieldLower, kOfxImageFieldUpper" (ofxImageEffect.h): otherwise the default stays,
        // with a warning once per plug-in and value
        const std::string fielding = outArgs.getStringProperty(kOfxImageClipPropFieldOrder);
        if (fielding != _outputFielding) {
          std::string rule;
          if (gImageEffectHost->getProperties().getIntProperty(kOfxImageEffectPropSetableFielding) == 0) {
            rule = "the host's kOfxImageEffectPropSetableFielding is 0, \"the plugin may not change the fielding of "
                   "the output clip\"";
          } else if (fielding != kOfxImageFieldNone && fielding != kOfxImageFieldLower && fielding != kOfxImageFieldUpper) {
            rule = "kOfxImageClipPropFieldOrder \"must be one of kOfxImageFieldNone, kOfxImageFieldLower, "
                   "kOfxImageFieldUpper\"";
          }
          if (rule.empty()) {
            _outputFielding = fielding;
          } else if (firstTimeFor(_plugin, "output fielding " + fielding)) {
            logMessage(LogLevel::Warning, "OFX: warning: " + pluginName(_plugin) +
                       ": kOfxImageEffectActionGetClipPreferences: " + rule + " (ofxImageEffect.h), ignored: "
                       "kOfxImageClipPropFieldOrder " + fielding);
          }
        }
        _outputPreMultiplication   = outArgs.getStringProperty(kOfxImageEffectPropPreMultiplication);
        _continuousSamples = outArgs.getIntProperty(kOfxImageClipPropContinuousSamples) != 0;
        _frameVarying      = outArgs.getIntProperty(kOfxImageEffectFrameVarying) != 0;
#ifdef OFX_EXTENSIONS_NATRON
        // the plug-in's output format, else the default that setupClipPreferencesArgs() set (a host
        // profile without the extension may have removed the property: then the default stays)
        if (const Property::Int *format = outArgs.fetchIntProperty(kOfxImageClipPropFormat)) {
          format->getValueN(&_outputFormat.x1, 4);
        }
#endif
        // OFX 1.5 colour management: the colourspaces requested by the plug-in, for each input clip
        readClipPreferencesColourArgs(outArgs);
#       ifdef OFX_DEBUG_ACTIONS
          std::cout << _outputFrameRate<<","<<_outputFielding<<","<<_outputPreMultiplication<<","<<_continuousSamples<<","<<_frameVarying<<std::endl;
#       endif

        _clipPrefsDirty  = false;

        return true;
      }
      catch (const Property::Exception &) {
        // e.g. the plug-in returned NaN values in outArgs (Set::getDoubleProperty() throws
        // kOfxStatErrValue): the action failed, but the exception must not reach the host
        return false;
      }

      /// ofxImageEffectContexts.rst, the paint, retimer and transition contexts: "a plugin cannot
      /// change any of the pixel preferences of any of the clips"; ofxClipPreferences.rst lists the
      /// per-clip ones: "the depth of a clip's pixels, input or output clip", "the components of a
      /// clip's pixels, input or output clip", "the pixel aspect ratio of a clip, input or output
      /// clip"; and "optional input clips do not have any context specific restrictions on plugin set
      /// preferences"
      bool Instance::pluginMayNotSetPixelPreferences(const ClipInstance &clip) const
      {
        return (_context == kOfxImageEffectContextPaint ||
                _context == kOfxImageEffectContextRetimer ||
                _context == kOfxImageEffectContextTransition) &&
          (clip.isOutput() || !clip.isOptional());
      }

      /// ofxClipPreferences.rst: "In all contexts, except for the general context, mandated input
      /// clips cannot have their component types remapped, nor can the output. Optional input clips
      /// can always have their component types remapped."; ofxImageEffectContexts.rst, the generator
      /// and filter contexts: "a plugin cannot change the component type of the *Output* clip" (and
      /// nothing about the depths or the pixel aspect ratio, which stay the plug-in's to set)
      bool Instance::pluginMayNotSetComponents(const ClipInstance &clip) const
      {
        return pluginMayNotSetPixelPreferences(clip) ||
          (onlyComponentsFixed(_context) && (clip.isOutput() || !clip.isOptional()));
      }

      /// find the most chromatic components out of the two. Override this if you define
      /// more chromatic components
      const std::string &Instance::findMostChromaticComponents(const std::string &a, const std::string &b) const
      {
        if(a == kOfxImageComponentNone)
          return b;
        if(a == kOfxImageComponentRGBA)
          return a;
        if(b == kOfxImageComponentRGBA)
          return b;
        if(a == kOfxImageComponentRGB)
          return a;
        if(b == kOfxImageComponentRGB)
          return b;
        return a;
      }

      /// given the bit depth, find the best match for it.
      const std::string &Instance::bestSupportedDepth(const std::string &depth) const
      {
        static const std::string none(kOfxBitDepthNone);
        static const std::string bytes(kOfxBitDepthByte);
        static const std::string shorts(kOfxBitDepthShort);
        static const std::string halfs(kOfxBitDepthHalf);
        static const std::string floats(kOfxBitDepthFloat);

        // a depth that both the plug-in and the host support: "Indicates the bit depths support by a
        // plug-in or host" (kOfxImageEffectPropSupportedPixelDepths, on the plug-in and the host
        // descriptors); a host that lists none restricts nothing
        const Property::Set *hostProps = gImageEffectHost ? &gImageEffectHost->getProperties() : nullptr;
        const auto supported = [this, hostProps](const std::string &d) {
          return isPixelDepthSupported(d) &&
                 (!hostProps || hostProps->getDimension(kOfxImageEffectPropSupportedPixelDepths) == 0 ||
                  hostProps->findStringPropValueIndex(kOfxImageEffectPropSupportedPixelDepths, d) != -1);
        };

        if(depth == none)
          return none;

        if(supported(depth))
          return depth;
        
        // the same fallbacks as Support's getDefaultBitdepth(): the nearest supported depth, half
        // before short and byte for float (it keeps more of a float image) where the host has half
        if(depth == floats) {
          if(supported(halfs))
            return halfs;
          if(supported(shorts))
            return shorts;
          if(supported(bytes))
            return bytes;
        }
          
        if(depth == halfs) {
          if(supported(floats))
            return floats;
          if(supported(shorts))
            return shorts;
          if(supported(bytes))
            return bytes;
        }
          
        if(depth == shorts) {
          if(supported(floats))
            return floats;
          if(supported(halfs))
            return halfs;
          if(supported(bytes))
            return bytes;
        }

        if(depth == bytes) {
          if(supported(shorts))
            return shorts;
          if(supported(halfs))
            return halfs;
          if(supported(floats))
            return floats;
        }
        
        /// WTF? Something wrong here
        return none;          
      }

#ifdef OFX_EXTENSIONS_NATRON
      bool Instance::isInViewportParam(const std::string& paramName) const
      {
        int nDim = getProps().getDimension(kNatronOfxImageEffectPropInViewerContextParamsOrder);
        for (int i = 0; i < nDim; ++i) {
          const std::string& p = getProps().getStringProperty(kNatronOfxImageEffectPropInViewerContextParamsOrder, i);
          if (paramName == p) {
            return true;
          }
        }
        return false;
      }
#endif

      /// get the interact description, this will also call describe on the interact
      Interact::Descriptor &Instance::getOverlayDescriptor(int bitDepthPerComponent, bool hasAlpha)
      {
        return _descriptor->getOverlayDescriptor(bitDepthPerComponent, hasAlpha);
      }

      ////////////////////////////////////////////////////////////////////////////////
      // OFX 1.5 colour management (ofxColour.h)

      /// effect instance properties set by the host once it has negotiated a colour management
      /// style ("The host must set this property to indicate the native colour management config
      /// the plug-in should be used to look up colourspace strings", "A host must set this property
      /// on any effect instances where it has negotiated OCIO colour management", ...). An empty
      /// string means "not defined".
      static const Property::PropSpec effectInstanceColourStuffs[] = {
        { kOfxImageEffectPropColourManagementConfig, Property::eString, 1, true, "" },
        { kOfxImageEffectPropOCIOConfig, Property::eString, 1, true, "" },
        { kOfxImageEffectPropDisplayColourspace, Property::eString, 1, true, "" },
        { kOfxImageEffectPropOCIODisplay, Property::eString, 1, true, "" },
        { kOfxImageEffectPropOCIOView, Property::eString, 1, true, "" },
        Property::propSpecEnd
      };

      void Instance::addColourManagementInstanceProperties()
      {
        _properties.addProperties(effectInstanceColourStuffs);
      }

      /// rank of a colour management style: "The assumption is that OCIO > Full > Core > Basic"
      static int colourManagementStyleRank(const std::string &style)
      {
        if (style == kOfxImageEffectColourManagementBasic) return 1;
        if (style == kOfxImageEffectColourManagementCore) return 2;
        if (style == kOfxImageEffectColourManagementFull) return 3;
        if (style == kOfxImageEffectColourManagementOCIO) return 4;
        return 0; // None, empty or unknown
      }

      std::string Instance::negotiateColourManagementStyle(const std::string &hostStyle,
                                                           const std::string &pluginStyle)
      {
        // "the highest style supported by both host and plug-in should usually be chosen by the
        // host". Each side declares the highest style it supports, and supporting a style is
        // taken to imply supporting the lower ones (as in upstream's ColourSpace example).
        const int h = colourManagementStyleRank(hostStyle);
        const int p = colourManagementStyleRank(pluginStyle);
        const int r = h < p ? h : p;
        switch (r) {
          case 1: return kOfxImageEffectColourManagementBasic;
          case 2: return kOfxImageEffectColourManagementCore;
          case 3: return kOfxImageEffectColourManagementFull;
          case 4: return kOfxImageEffectColourManagementOCIO;
          default: return kOfxImageEffectColourManagementNone;
        }
      }

      const std::string &Instance::getColourManagementStyle() const
      {
        return _properties.getStringProperty(kOfxImageEffectPropColourManagementStyle);
      }

      void Instance::setColourManagementStyle(const std::string &style)
      {
        _properties.setStringProperty(kOfxImageEffectPropColourManagementStyle, style);
      }

      static const char kOfxColourspaceCrossReferencePrefix[] = "OfxColourspace_";

      std::string Instance::resolveColourspace(const std::string &colourspace) const
      {
        // "Cross-referencing between clips is possible by setting this property to
        // OfxColourspace_<clip>". Follow at most as many references as there are clips,
        // to stop on cycles.
        std::string cs = colourspace;
        const std::size_t prefixLen = sizeof(kOfxColourspaceCrossReferencePrefix) - 1;
        for (std::size_t n = 0; n <= _clips.size(); ++n) {
          if (cs.compare(0, prefixLen, kOfxColourspaceCrossReferencePrefix) != 0) {
            return cs;
          }
          std::map<std::string, ClipInstance*>::const_iterator it = _clips.find(cs.substr(prefixLen));
          if (it == _clips.end() || !it->second) {
            return std::string(); // reference to an unknown clip
          }
          cs = it->second->getColourspace();
        }
        return std::string(); // cycle
      }

      std::string Instance::preferredColourspacesPropertyName(const std::string &clipName)
      {
        return std::string(kOfxImageClipPropPreferredColourspaces) + "_" + clipName;
      }

      void Instance::setupClipPreferencesColourArgs(Property::Set &outArgs)
      {
        // kOfxImageEffectActionGetClipPreferences outArgs: "a set of char * X 1 properties, one
        // for each of the input clips currently attached, labelled with
        // OfxImageClipPropPreferredColourspaces_ post pended with the clip's name". The value is
        // an ordered list (most preferred first), so the property has a variable dimension.
        for (std::map<std::string, ClipInstance*>::iterator it = _clips.begin(); it != _clips.end(); ++it) {
          if (!it->second || it->second->isOutput()) {
            continue;
          }
          const std::string name = preferredColourspacesPropertyName(it->first);
          if (outArgs.fetchProperty(name)) {
            continue;
          }
          Property::PropSpec spec = { name.c_str(), Property::eString, 0, false, "" };
          outArgs.createProperty(spec);
        }
      }

      void Instance::readClipPreferencesColourArgs(const Property::Set &outArgs)
      {
        for (std::map<std::string, ClipInstance*>::iterator it = _clips.begin(); it != _clips.end(); ++it) {
          if (!it->second || it->second->isOutput()) {
            continue;
          }
          const std::string name = preferredColourspacesPropertyName(it->first);
          std::vector<std::string> prefs;
          if (outArgs.fetchProperty(name)) {
            const int n = outArgs.getDimension(name);
            for (int i = 0; i < n; ++i) {
              prefs.push_back(outArgs.getStringProperty(name, i));
            }
          }
          it->second->setPreferredColourspaces(prefs);
        }
      }

      OfxStatus Instance::getOutputColourspaceAction(const std::vector<std::string> &preferredColourspaces,
                                                     std::string &colourspace)
      try {
        colourspace.clear();
        static const Property::PropSpec inStuff[] = {
          { kOfxImageClipPropPreferredColourspaces, Property::eString, 0, true, "" },
          Property::propSpecEnd
        };
        static const Property::PropSpec outStuff[] = {
          { kOfxImageClipPropColourspace, Property::eString, 1, false, "" },
          Property::propSpecEnd
        };
        Property::Set inArgs(inStuff);
        Property::Set outArgs(outStuff);
        for (std::size_t i = 0; i < preferredColourspaces.size(); ++i) {
          inArgs.setStringProperty(kOfxImageClipPropPreferredColourspaces, preferredColourspaces[i], (int)i);
        }

#       ifdef OFX_DEBUG_ACTIONS
          OfxPlugin *ofxp = _plugin->getPluginHandle()->getOfxPlugin();
          const char* id = ofxp->pluginIdentifier;
          std::cout << "OFX: "<<id<<"("<<(void*)ofxp<<")->"<<kOfxImageEffectActionGetOutputColourspace<<"()"<<std::endl;
#       endif
        OfxStatus st = mainEntry(kOfxImageEffectActionGetOutputColourspace,
                                 this->getHandle(),
                                 &inArgs,
                                 &outArgs);
#       ifdef OFX_DEBUG_ACTIONS
          std::cout << "OFX: "<<id<<"("<<(void*)ofxp<<")->"<<kOfxImageEffectActionGetOutputColourspace<<"()->"<<StatStr(st)<<std::endl;
#       endif

        ClipInstance *output = getClip(kOfxImageEffectOutputClipName);
        if (st == kOfxStatOK) {
          colourspace = outArgs.getStringProperty(kOfxImageClipPropColourspace);
        } else if (st == kOfxStatReplyDefault) {
          // "the action was not trapped and the host should use the colourspace of the first
          // input clip": the first connected input clip, in the order of declaration.
          const std::vector<ClipDescriptor*> &clips = _descriptor->getClipsByOrder();
          for (std::size_t i = 0; i < clips.size(); ++i) {
            if (!clips[i] || clips[i]->isOutput()) {
              continue;
            }
            ClipInstance *clip = getClip(clips[i]->getName());
            if (clip && clip->getConnected()) {
              colourspace = clip->getColourspace();
              break;
            }
          }
        } else {
          return st;
        }
        // "On a successful return from this action, the host must set kOfxImageClipPropColourspace
        // on the instance's output clip to the value from outArgs" (it may be a cross-reference)
        if (output) {
          output->setColourspace(colourspace);
        }
        return st;
      }
      catch (const Property::Exception &) {
        return kOfxStatFailed;
      }

      OfxStatus Instance::getTimeDomainAction(OfxRangeD& range)
      try {
        static const Property::PropSpec outStuff[] = {
          { kOfxImageEffectPropFrameRange , Property::eDouble, 2, false, "0.0" },
          Property::propSpecEnd
        };

        Property::Set outArgs(outStuff);  

#       ifdef OFX_DEBUG_ACTIONS
          OfxPlugin *ofxp = _plugin->getPluginHandle()->getOfxPlugin();
          const char* id = ofxp->pluginIdentifier;
          std::cout << "OFX: "<<id<<"("<<(void*)ofxp<<")->"<<kOfxImageEffectActionGetTimeDomain<<"()"<<std::endl;
#       endif
        OfxStatus st = mainEntry(kOfxImageEffectActionGetTimeDomain,
                                 this->getHandle(),
                                 0,
                                 &outArgs);
#       ifdef OFX_DEBUG_ACTIONS
          std::cout << "OFX: "<<id<<"("<<(void*)ofxp<<")->"<<kOfxImageEffectActionGetTimeDomain<<"()->"<<StatStr(st);
          if (st == kOfxStatOK) {
              std::cout << ": ("<<outArgs.getDoubleProperty(kOfxImageEffectPropFrameRange,0)<<","<<outArgs.getDoubleProperty(kOfxImageEffectPropFrameRange,1)<<")";
          }          std::cout << std::endl;
#       endif
        if(st!=kOfxStatOK) return st;

        range.min = outArgs.getDoubleProperty(kOfxImageEffectPropFrameRange,0);
        range.max = outArgs.getDoubleProperty(kOfxImageEffectPropFrameRange,1);

        return kOfxStatOK;
      }
      catch (const Property::Exception &) {
        // e.g. the plug-in returned NaN values in outArgs (Set::getDoubleProperty() throws
        // kOfxStatErrValue): the action failed, but the exception must not reach the host
        return kOfxStatFailed;
      }

 #ifdef OFX_SUPPORTS_DIALOG
      // OfxDialogSuite
      /// @see kOfxActionDialog
      OfxStatus Instance::dialog(void *instanceData)
      {
        static const Property::PropSpec inStuff[] = {
          { kOfxPropInstanceData, Property::ePointer, 1, true, NULL },
          Property::propSpecEnd
        };

        Property::Set inArgs(inStuff);        

        inArgs.setPointerProperty(kOfxPropInstanceData, instanceData);

#       ifdef OFX_DEBUG_ACTIONS
          OfxPlugin *ofxp = _plugin->getPluginHandle()->getOfxPlugin();
          const char* id = ofxp->pluginIdentifier;
          std::cout << "OFX: "<<id<<"("<<(void*)ofxp<<")->"<<kOfxActionDialog<<"("<<instanceData<<")"<<std::endl;
#       endif
        OfxStatus st = mainEntry(kOfxActionDialog,
                                 this->getHandle(),
                                 &inArgs,
                                 0);
#       ifdef OFX_DEBUG_ACTIONS
          std::cout << "OFX: "<<id<<"("<<(void*)ofxp<<")->"<<kOfxActionDialog<<"("<<instanceData<<")->"<<StatStr(st);
          std::cout << std::endl;
#       endif

        return st;
      }
#endif

      /// implemented for Param::SetInstance
      void Instance::paramChangedByPlugin(Param::Instance *param)
      {
        if (!_created) {
          // setValue() was probably called from kOfxActionCreateInstance 
          // this is legal according to http://openfx.sourceforge.net/Documentation/1.3/ofxProgrammingReference.html#SettingParams
          // but kOfxActionInstanceChanged should not be called according to the preconditions of http://openfx.sourceforge.net/Documentation/1.3/ofxProgrammingReference.html#kOfxActionInstanceChanged
          return;
        }
        double frame  = getFrameRecursive();
        OfxPointD renderScale; getRenderScaleRecursive(renderScale.x, renderScale.y);

        beginInstanceChangedAction(kOfxChangePluginEdited);
        paramInstanceChangedAction(param->getName(), kOfxChangePluginEdited, frame, renderScale);
        endInstanceChangedAction(kOfxChangePluginEdited);
      }

      ////////////////////////////////////////////////////////////////////////////////
      ////////////////////////////////////////////////////////////////////////////////
      ////////////////////////////////////////////////////////////////////////////////
      /// The image effect suite functions
      static OfxStatus getPropertySet(OfxImageEffectHandle h1, 
                                      OfxPropertySetHandle *h2)
      {        
#       ifdef OFX_DEBUG_PROPERTIES
        std::cout << "OFX: getPropertySet - " << h1 << " = ...";
#       endif
        try {
        if (!h2) {
#         ifdef OFX_DEBUG_PROPERTIES
          std::cout << ' ' << StatStr(kOfxStatErrBadHandle) << std::endl;
#         endif
          return kOfxStatErrBadHandle;
        }

        Base *effectBase = fromHandle<ImageEffect::Base>(h1);

        if (!effectBase) {
          *h2 = NULL;

#         ifdef OFX_DEBUG_PROPERTIES
          std::cout << ' ' << StatStr(kOfxStatErrBadHandle) << std::endl;
#         endif
          return kOfxStatErrBadHandle;
        }

        *h2 = effectBase->getProps().getHandle();

#       ifdef OFX_DEBUG_PROPERTIES
        std::cout << *h2 << ' ' << StatStr(kOfxStatOK) << std::endl;
#       endif
        return kOfxStatOK;
        } catch (...) {
          *h2 = NULL;

#         ifdef OFX_DEBUG_PROPERTIES
          std::cout << ' ' << StatStr(kOfxStatErrBadHandle) << std::endl;
#         endif
          return kOfxStatErrBadHandle;
        }
      }

      static OfxStatus getParamSet(OfxImageEffectHandle h1, 
                                   OfxParamSetHandle *h2)
      {
#       ifdef OFX_DEBUG_PARAMETERS
        std::cout << "OFX: getParamSet - " << h1 << " = ...";
#       endif
        try {
        if (!h2) {
          return kOfxStatErrBadHandle;
        }

        ImageEffect::Base *effectBase = fromHandle<ImageEffect::Base>(h1);

        if (!effectBase) {
          *h2 = NULL;

#         ifdef OFX_DEBUG_PARAMETERS
          std::cout << ' ' << StatStr(kOfxStatErrBadHandle) << std::endl;
#         endif
          return kOfxStatErrBadHandle;
        }

        ImageEffect::Descriptor *effectDescriptor = dynamic_cast<ImageEffect::Descriptor*>(effectBase);

        if(effectDescriptor) {
          *h2 = effectDescriptor->getParamSetHandle();

#         ifdef OFX_DEBUG_PARAMETERS
          std::cout << *h2 << ' ' << StatStr(kOfxStatOK) << std::endl;
#         endif
          return kOfxStatOK;
        }

        ImageEffect::Instance *effectInstance = dynamic_cast<ImageEffect::Instance*>(effectBase);

        if(effectInstance) {
          *h2 = effectInstance->getParamSetHandle();

#         ifdef OFX_DEBUG_PARAMETERS
          std::cout << *h2 << ' ' << StatStr(kOfxStatOK) << std::endl;
#         endif
          return kOfxStatOK;
        }

        *h2 = NULL;

#       ifdef OFX_DEBUG_PARAMETERS
        std::cout << ' ' << StatStr(kOfxStatErrBadHandle) << std::endl;
#       endif
        return kOfxStatErrBadHandle;
        } catch (...) {
          *h2 = NULL;

#         ifdef OFX_DEBUG_PARAMETERS
          std::cout << ' ' << StatStr(kOfxStatErrBadHandle) << std::endl;
#         endif
          return kOfxStatErrBadHandle;
        }
      }
      
      static OfxStatus clipDefine(OfxImageEffectHandle h1, 
                                  const char *name, 
                                  OfxPropertySetHandle *h2)
      {
        try {
        if (!h2) {
          return kOfxStatErrBadHandle;
        }

        ImageEffect::Base *effectBase = fromHandle<ImageEffect::Base>(h1);
        
        if (!effectBase) {
          *h2 = NULL;

          return kOfxStatErrBadHandle;
        }

        ImageEffect::Descriptor *effectDescriptor = dynamic_cast<ImageEffect::Descriptor*>(effectBase);
        
        if(effectDescriptor){ 
          const std::map<std::string, ClipDescriptor*> &clips = effectDescriptor->getClips();
          std::map<std::string, ClipDescriptor*>::const_iterator found = clips.find(name);
          if (found != clips.end()) {
            // clip names are unique: don't define a second clip with the same name
            // (it was leaked and instantiated twice). Return the existing clip
            // properties so that a plug-in ignoring the status keeps working.
            *h2 = found->second->getPropHandle();

            return kOfxStatErrExists;
          }
          ClipDescriptor *clip = effectDescriptor->defineClip(name);
          *h2 = clip->getPropHandle();

          return kOfxStatOK;
        }

        *h2 = NULL;

        return kOfxStatErrBadHandle;
        } catch (...) {
          *h2 = NULL;

          return kOfxStatErrBadHandle;
        }
      }
      
      /// Map a clip handle to a clip instance. The handle is ClipBase::getHandle(), the address of
      /// the (polymorphic) ClipBase, so it is cast through ClipBase, as in effectHandleToInstance():
      /// a reinterpret_cast to ClipInstance would also accept a descriptor. A NULL, descriptor or
      /// other pointer (fromHandle<ClipBase>(), its magic number) gives NULL ("kOfxStatErrBadHandle -
      /// the clip handle was invalid", ofxImageEffect.h).
      static ClipInstance *clipHandleToInstance(OfxImageClipHandle handle)
      {
        ClipBase *clipBase = fromHandle<ClipBase>(handle);
        return clipBase ? dynamic_cast<ClipInstance*>(clipBase) : NULL;
      }

      static OfxStatus clipGetPropertySet(OfxImageClipHandle clip,
                                          OfxPropertySetHandle *propHandle){        
#       ifdef OFX_DEBUG_PROPERTIES
        std::cout << "OFX: clipGetPropertySet - " << clip << " = ...";
#       endif
        try {
        if (!propHandle) {
          return kOfxStatErrBadHandle;
        }

        // any clip (its properties): an instance, or a descriptor
        ClipBase *clipBase = fromHandle<ClipBase>(clip);

        if (!clipBase) {
          *propHandle = NULL;

#         ifdef OFX_DEBUG_PROPERTIES
          std::cout << ' ' << StatStr(kOfxStatErrBadHandle) << std::endl;
#         endif
          return kOfxStatErrBadHandle;
        }

        *propHandle = clipBase->getPropHandle();
#       ifdef OFX_DEBUG_PROPERTIES
        std::cout << *propHandle << ' ' << StatStr(kOfxStatOK) << std::endl;
#       endif
        return kOfxStatOK;
        } catch (...) {
          *propHandle = NULL;

#         ifdef OFX_DEBUG_PROPERTIES
          std::cout << ' ' << StatStr(kOfxStatErrBadHandle) << std::endl;
#         endif
          return kOfxStatErrBadHandle;
        }
      }
      
      /// does the optional region of an image fetch have a NaN coordinate? (the host converts it
      /// to pixels, ints)
      static bool hasNaN(const OfxRectD *region)
      {
        return region && (OFX::IsNaN(region->x1) || OFX::IsNaN(region->y1) ||
                          OFX::IsNaN(region->x2) || OFX::IsNaN(region->y2));
      }

      /// image, for a plug-in that reads its pixels, or nullptr (the image released) if they are only
      /// in its gpuImage(): a null kOfxImagePropData is for RenderSession::loadTexture()
      static Image *withPixels(Image *image, const ClipInstance &clip)
      {
        if (image && image->gpuImage() && !image->getPointerProperty(kOfxImagePropData)) {
          logMessage(LogLevel::Error, "OFX: clip " + clip.getName() + ": its image is only on the GPU, not in host memory");
          image->releaseReference();
          return nullptr;
        }
        return image;
      }

      static OfxStatus clipGetImage(OfxImageClipHandle h1, 
                                    OfxTime time, 
                                    const OfxRectD *h2,
                                    OfxPropertySetHandle *h3)
      {
        try {
        if (!h3) {
          return kOfxStatErrBadHandle;
        }

        ClipInstance *clipInstance = clipHandleToInstance(h1);

        if (!clipInstance) {
          *h3 = NULL;
          return kOfxStatErrBadHandle;
        }

        // no image at a NaN time or over a NaN region: "kOfxStatFailed - the image could not be
        // fetched" (ofxImageEffect.h), and the handle NULL, as on the other failures
        if (OFX::IsNaN(time) || hasNaN(h2)) {
          *h3 = NULL;
          return kOfxStatFailed;
        }

        Image* image = withPixels(clipInstance->getImage(time,h2), *clipInstance);
        if(!image) {
          *h3 = NULL;

          return kOfxStatFailed;
        }

        *h3 = image->getPropHandle();

        return kOfxStatOK;
        } catch (const std::bad_alloc&) {
          // "::kOfxStatErrMemory - the host had not enough memory to complete the operation, plugin
          // should abort whatever it was doing." (ofxImageEffect.h, clipGetImage); the other suite
          // functions below do the same
          *h3 = NULL;

          return kOfxStatErrMemory;
        } catch (...) {
          *h3 = NULL;

          return kOfxStatErrBadHandle;
        }
      }

#ifdef OFX_EXTENSIONS_VEGAS
      static OfxStatus clipGetStereoscopicImage(OfxImageClipHandle h1,
                                                OfxTime time,
                                                int view,
                                                OfxRectD *h2,
                                                OfxPropertySetHandle *h3)
      {
        try {
        if (!h3) {
          return kOfxStatErrBadHandle;
        }
        ClipInstance *clipInstance = clipHandleToInstance(h1);

        if (!clipInstance) {
          *h3 = NULL;

          return kOfxStatErrBadHandle;
        }
        // (see clipGetImage)
        if (OFX::IsNaN(time) || hasNaN(h2)) {
          *h3 = NULL;

          return kOfxStatFailed;
        }

        Image* image = withPixels(clipInstance->getStereoscopicImage(time,view,h2), *clipInstance);
        if(!image) {
          *h3 = NULL;

          return kOfxStatFailed;
        }

        *h3 = image->getPropHandle();

        return kOfxStatOK;
        } catch (const std::bad_alloc&) {
          // kOfxStatErrMemory (see clipGetImage; ofxSonyVegas.h documents no statuses)
          *h3 = NULL;

          return kOfxStatErrMemory;
        } catch (...) {
          *h3 = NULL;

          return kOfxStatErrBadHandle;
        }
      }
#endif
      
      static OfxStatus clipReleaseImage(OfxPropertySetHandle h1)
      {
        try {
        Property::Set *pset = fromHandle<Property::Set>(h1);

        if (!pset) {
          return kOfxStatErrBadHandle;
        }

        Image *image = dynamic_cast<Image*>(pset);

        if(image){
          // clip::image has a virtual destructor for derived classes
          image->releaseReference();

          return kOfxStatOK;
        }

        return kOfxStatErrBadHandle;
        } catch (...) {
          return kOfxStatErrBadHandle;
        }
      }
      
      static OfxStatus clipGetHandle(OfxImageEffectHandle imageEffect,
                                     const char *name,
                                     OfxImageClipHandle *clip,
                                     OfxPropertySetHandle *propertySet)
      {
        try {
        if (!clip) {
          return kOfxStatErrBadHandle;
        }
        *clip = NULL;
        if (propertySet) {
          *propertySet = NULL;
        }

        ImageEffect::Base *effectBase = fromHandle<ImageEffect::Base>(imageEffect);

        if (!effectBase || !name) {
          return kOfxStatErrBadHandle;
        }

        // "Not a valid call in any of the describe actions": the handle may be a descriptor,
        // which has no clip instances (a reinterpret_cast would use it as an instance).
        ImageEffect::Instance *effectInstance = dynamic_cast<ImageEffect::Instance*>(effectBase);

        if(effectInstance){
          ClipInstance* instance = effectInstance->getClip(name);
          if(!instance)
            return kOfxStatErrBadHandle;
          *clip = instance->getHandle();
          if(propertySet)
            *propertySet = instance->getPropHandle();
          return kOfxStatOK;
        }

        return kOfxStatErrBadHandle;
        } catch (...) {
          return kOfxStatErrBadHandle;
        }
      }
      
      /// clipGetRegionOfDefinition, with or without a view: getRoD(clipInstance, rod) calls the
      /// matching ClipInstance::getRegionOfDefinitionStatus(). On every failure, bounds is the
      /// empty rectangle; the RoD at a NaN time, a RoD that the host can't determine or that
      /// isn't valid, and an exception from the host are "kOfxStatFailed - the region could not
      /// be determined" (ofxImageEffect.h)
      template <class GetRoD>
      static OfxStatus clipRegionOfDefinition(OfxImageClipHandle clip, OfxTime time, OfxRectD *bounds,
                                              GetRoD getRoD)
      {
        if (!bounds) {
          return kOfxStatErrBadHandle;
        }
        bounds->x1 = bounds->y1 = bounds->x2 = bounds->y2 = 0.;
        try {
          ClipInstance *clipInstance = clipHandleToInstance(clip); // (doesn't throw)

          if (!clipInstance) {
            return kOfxStatErrBadHandle;
          }
          if (OFX::IsNaN(time)) {
            return kOfxStatFailed;
          }
          OfxRectD rod;
          const OfxStatus stat = getRoD(*clipInstance, rod);
          if (stat != kOfxStatOK) {
            return stat == kOfxStatErrMemory ? stat : kOfxStatFailed;
          }
          *bounds = rod;

          return kOfxStatOK;
        } catch (const std::bad_alloc&) {
          // kOfxStatErrMemory (see clipGetImage)
          return kOfxStatErrMemory;
        } catch (...) {
          // the handle is valid: the host couldn't determine the region
          return kOfxStatFailed;
        }
      }

      static OfxStatus clipGetRegionOfDefinition(OfxImageClipHandle clip,
                                                 OfxTime time,
                                                 OfxRectD *bounds)
      {
        return clipRegionOfDefinition(clip, time, bounds, [time](const ClipInstance &c, OfxRectD &rod) {
          return c.getRegionOfDefinitionStatus(time, rod);
        });
      }

      // OfxImageEffectSuiteV1::abort: should processing be aborted? "@returns - 0 if the effect
      // should continue whatever processing it is doing - 1 if the effect should abort whatever
      // processing it is doing" (ofxImageEffect.h). The result is not an OfxStatus: a handle that
      // is not an image effect instance (NULL, a descriptor, garbage), or an exception from the
      // host's Instance::abort(), gives 1, so that the plug-in stops. Named effectAbort, not
      // abort, so that it doesn't hide ::abort() in this file.
      static int effectAbort(OfxImageEffectHandle imageEffect)
      {
        try {
          ImageEffect::Base *effectBase = fromHandle<ImageEffect::Base>(imageEffect);
          if (!effectBase) {
            return 1;
          }
          ImageEffect::Instance *effectInstance = dynamic_cast<ImageEffect::Instance*>(effectBase);
          if (!effectInstance) {
            return 1;
          }
          return effectInstance->abort() != 0 ? 1 : 0;
        } catch (...) {
          return 1;
        }
      }
      
      static OfxStatus imageMemoryAlloc(OfxImageEffectHandle instanceHandle, 
                                        size_t nBytes,
                                        OfxImageMemoryHandle *memoryHandle)
      {
        try {
        if (!memoryHandle) {
          return kOfxStatErrBadHandle;
        }

        Memory::Instance* memory;

        if(instanceHandle){

          // the handle must be an effect instance (a descriptor has no imageMemoryAlloc()); NULL
          // is the host's memory
          ImageEffect::Base *effectBase = fromHandle<ImageEffect::Base>(instanceHandle);
          ImageEffect::Instance *effectInstance = effectBase ? dynamic_cast<ImageEffect::Instance*>(effectBase) : NULL;
          if (!effectInstance) {
            *memoryHandle = NULL;
            return kOfxStatErrBadHandle;
          }

          memory = effectInstance->imageMemoryAlloc(nBytes);
        }
        else {
          memory = gImageEffectHost->imageMemoryAlloc(nBytes);
        }

        if (memory) {
          *memoryHandle = memory->getHandle();
          return kOfxStatOK;
        } else {
          *memoryHandle = NULL;
          return kOfxStatErrMemory;
        }
        } catch (std::bad_alloc&) {
          *memoryHandle = NULL;
          return kOfxStatErrMemory;
        } catch (...) {
          *memoryHandle = NULL;
          return kOfxStatErrBadHandle;
        }
      }
      
      static OfxStatus imageMemoryFree(OfxImageMemoryHandle memoryHandle){
        try {
        Memory::Instance *memoryInstance = fromHandle<Memory::Instance>(memoryHandle);

        if(memoryInstance) {
          if (memoryInstance->freeMem()) {
            delete memoryInstance;
          }
          return kOfxStatOK;
        }
        else 
          return kOfxStatErrBadHandle; 
        } catch (...) {
          return kOfxStatErrBadHandle;
        }
      }

      static
      OfxStatus imageMemoryLock(OfxImageMemoryHandle memoryHandle,
                                void **returnedPtr){
        try {
        if (!returnedPtr) {
          return kOfxStatErrBadHandle;
        }

        Memory::Instance *memoryInstance = fromHandle<Memory::Instance>(memoryHandle);

        if(memoryInstance) {
          memoryInstance->lock();
          void *ptr = NULL;
          try {
            ptr = memoryInstance->getPtr();
          } catch (...) {
            memoryInstance->unlock();
            throw;
          }
          if (!ptr) {
            // a lock that failed isn't counted: the next imageMemoryUnlock() unlocks a lock that
            // succeeded ("kOfxStatErrMemory, if there was not enough memory to satisfy the call,
            // *returnedPtr is set to NULL", ofxImageEffect.h)
            memoryInstance->unlock();
          }
          *returnedPtr = ptr;

          return ptr ? kOfxStatOK : kOfxStatErrMemory;
        }

        *returnedPtr = NULL;

        return kOfxStatErrBadHandle; 
        } catch (const std::bad_alloc&) {
          // "kOfxStatErrMemory if there was not enough memory to satisfy the call, *returnedPtr is
          // set to NULL" (ofxImageEffect.h, imageMemoryLock)
          *returnedPtr = NULL;
          return kOfxStatErrMemory;
        } catch (...) {
          *returnedPtr = NULL;
          return kOfxStatErrBadHandle;
        }
      }
      
      static OfxStatus imageMemoryUnlock(OfxImageMemoryHandle memoryHandle){
        try {
        Memory::Instance *memoryInstance = fromHandle<Memory::Instance>(memoryHandle);

        if(memoryInstance){
          memoryInstance->unlock();

          return kOfxStatOK;
        }

        return kOfxStatErrBadHandle; 
        } catch (...) {
          return kOfxStatErrBadHandle;
        }
      }

      static const struct OfxImageEffectSuiteV1 gImageEffectSuite = {
        getPropertySet,
        getParamSet,
        clipDefine,
        clipGetHandle,
        clipGetPropertySet,
        clipGetImage,
        clipReleaseImage,
        clipGetRegionOfDefinition,
        effectAbort,
        imageMemoryAlloc,
        imageMemoryFree,
        imageMemoryLock,
        imageMemoryUnlock
      };

#   ifdef OFX_EXTENSIONS_VEGAS
      static const struct OfxVegasStereoscopicImageEffectSuiteV1 gVegasStereoscopicImageEffectSuite = {
        clipGetStereoscopicImage
      };
#   endif

#   ifdef OFX_EXTENSIONS_NUKE
        
      static OfxStatus clipGetImagePlane(OfxImageClipHandle clip,
                                         OfxTime       time,
                                         int           view,
                                         const char   *plane,
                                         const OfxRectD *region,
                                         OfxPropertySetHandle   *imageHandle)
      {
        try {
          if (!imageHandle) {
            return kOfxStatErrBadHandle;
          }

          ClipInstance *clipInstance = clipHandleToInstance(clip);
          if (!clipInstance) {
            *imageHandle = NULL;

            return kOfxStatErrBadHandle;
          }
          // (see clipGetImage)
          if (OFX::IsNaN(time) || hasNaN(region)) {
            *imageHandle = NULL;

            return kOfxStatFailed;
          }
          Image* image = withPixels(clipInstance->getImagePlane(time, view, plane, region), *clipInstance);
          if(!image) {
            *imageHandle = NULL;

            return kOfxStatFailed;
          }

          *imageHandle = image->getPropHandle();

          return kOfxStatOK;


        } catch (const std::bad_alloc&) {
          // kOfxStatErrMemory (see clipGetImage; nuke/fnOfxExtensions.h has the same text)
          *imageHandle = NULL;
          return kOfxStatErrMemory;
        } catch (...) {
          *imageHandle = NULL;
          return kOfxStatErrBadHandle;
        }

      }

      static OfxStatus clipGetImagePlane(OfxImageClipHandle clip,
                                         OfxTime       time,
                                         const char   *plane,
                                         const OfxRectD *region,
                                         OfxPropertySetHandle   *imageHandle)
      {
        return clipGetImagePlane(clip, time, -1, plane, region, imageHandle);
      }



      /// get the rod on the given clip at the given time for the given view
      static OfxStatus clipGetRegionOfDefinition(OfxImageClipHandle clip,
                                                 OfxTime            time,
                                                 int                view,
                                                 OfxRectD           *bounds)
      {
        return clipRegionOfDefinition(clip, time, bounds, [time, view](const ClipInstance &c, OfxRectD &rod) {
          return c.getRegionOfDefinitionStatus(time, view, rod);
        });
      }

      /// get the textual representation of the view
      static OfxStatus getViewName(OfxImageEffectHandle effect,
                                   int                  view,
                                   const char         **viewName)
      {
        try {
          if (!viewName) {
            return kOfxStatErrBadHandle;
          }

          ImageEffect::Base *effectBase = fromHandle<ImageEffect::Base>(effect);

          if (!effectBase) {
            *viewName = 0;
            return kOfxStatErrBadHandle;
          }

          ImageEffect::Instance *effectInstance = dynamic_cast<ImageEffect::Instance*>(effectBase);
          if (!effectInstance) {
            *viewName = 0;
            return kOfxStatErrBadHandle;
          }

          return effectInstance->getViewName(view, viewName);
        } catch (...) {
          *viewName = 0;
          return kOfxStatErrBadHandle;
        }
      }

      /// get the number of views
      static OfxStatus getViewCount(OfxImageEffectHandle effect,
                                    int                 *nViews)
      {
        try {
          if (!nViews) {
            return kOfxStatErrBadHandle;
          }

          ImageEffect::Base *effectBase = fromHandle<ImageEffect::Base>(effect);

          if (!effectBase) {
            *nViews = 0;
            return kOfxStatErrBadHandle;
          }

          ImageEffect::Instance *effectInstance = dynamic_cast<ImageEffect::Instance*>(effectBase);
          if (!effectInstance) {
            *nViews = 0;
            return kOfxStatErrBadHandle;
          }

          return effectInstance->getViewCount(nViews);
        } catch (...) {
          *nViews = 0;
          return kOfxStatErrBadHandle;
        }
      }

      static const struct FnOfxImageEffectPlaneSuiteV1 gPlaneSuiteV1 = {
        clipGetImagePlane
      };

      static const struct FnOfxImageEffectPlaneSuiteV2 gPlaneSuiteV2 = {
        clipGetImagePlane,
        clipGetRegionOfDefinition,
        getViewName,
        getViewCount
      };
#   endif

#   ifdef OFX_SUPPORTS_OPENGLRENDER
      ////////////////////////////////////////////////////////////////////////////////
      ////////////////////////////////////////////////////////////////////////////////
      ////////////////////////////////////////////////////////////////////////////////
      /// The OpenGL render suite functions

      static OfxStatus clipLoadTexture(OfxImageClipHandle h1,
                                       OfxTime time,
                                       const char   *format,
                                       const OfxRectD *h2,
                                       OfxPropertySetHandle *h3)
      {
        try {
        if (!h3) {
          return kOfxStatErrBadHandle;
        }

        ClipInstance *clipInstance = clipHandleToInstance(h1);

        if (!clipInstance) {
          *h3 = NULL;
          return kOfxStatErrBadHandle;
        }

        if(clipInstance){
          // (see clipGetImage)
          if (OFX::IsNaN(time) || hasNaN(h2)) {
            *h3 = NULL;

            return kOfxStatFailed;
          }
          Texture* texture = clipInstance->loadTexture(time,format,h2);
          if(!texture) {
            *h3 = NULL;

            return kOfxStatFailed;
          }

          *h3 = texture->getPropHandle();

          return kOfxStatOK;
        }
        
        return kOfxStatErrBadHandle;
        } catch (const std::bad_alloc&) {
          // "::kOfxStatErrMemory - not enough OpenGL memory was available for the effect to load
          // the texture." (ofxGPURender.h, clipLoadTexture). std::bad_alloc is a failed CPU memory
          // allocation (e.g. the host's staging buffer), not OpenGL memory, but the plug-in should
          // react the same way: abort the GL render, so that the host may retry on the CPU
          *h3 = NULL;

          return kOfxStatErrMemory;
        } catch (...) {
          *h3 = NULL;

          return kOfxStatErrBadHandle;
        }
      }

      static OfxStatus clipFreeTexture(OfxPropertySetHandle h1)
      {
        try {
        Property::Set *pset = fromHandle<Property::Set>(h1);

        if (!pset) {
          return kOfxStatErrBadHandle;
        }

        Texture *texture = dynamic_cast<Texture*>(pset);

        if(texture){
          // clip::texture has a virtual destructor for derived classes
          texture->releaseReference();
          return kOfxStatOK;
        }
        else 
          return kOfxStatErrBadHandle;
        } catch (...) {
          return kOfxStatErrBadHandle;
        }
      }

      static OfxStatus flushResources( )
      {
        // "kOfxStatOK - the host has actually released some resources, kOfxStatReplyDefault -
        // nothing the host could do.." (ofxGPURender.h, flushResources): without a host, nothing;
        // C++ exceptions must not propagate into the plug-in
        if (!gImageEffectHost) {
          return kOfxStatReplyDefault;
        }
        try {
          return gImageEffectHost->flushOpenGLResources();
        } catch (...) {
          return kOfxStatReplyDefault;
        }
      }

      static const struct OfxImageEffectOpenGLRenderSuiteV1 gOpenGLRenderSuite = {
        clipLoadTexture,
        clipFreeTexture,
        flushResources
      };
#   endif

      ////////////////////////////////////////////////////////////////////////////////
      // OFX 1.5 OpenCL program suite, implemented by the host (see Host::compileOpenCLProgram)
      static OfxStatus compileOpenCLProgram(const char *pszProgramSource, int fOptional, void *pResult)
      {
        if (!gImageEffectHost || !pszProgramSource || !pResult) {
          if (pResult) {
            *static_cast<void **>(pResult) = NULL; // (pResult is a cl_program*: no program)
          }
          return kOfxStatErrBadHandle;
        }
        try {
          return gImageEffectHost->compileOpenCLProgram(pszProgramSource, fOptional, pResult);
        } catch (...) {
          // C++ exceptions must not propagate into the plug-in
          return kOfxStatFailed;
        }
      }

      static const struct OfxOpenCLProgramSuiteV1 gOpenCLProgramSuite = {
        compileOpenCLProgram
      };

      bool Host::supportsOpenCLProgramSuite() const
      {
        return false;
      }

      OfxStatus Host::compileOpenCLProgram(const char */*pszProgramSource*/, int /*fOptional*/, void */*pResult*/)
      {
        return kOfxStatErrUnsupported;
      }

      /// Map a message suite handle to an effect instance.
      /// The handle may be NULL, a descriptor or an instance (see ofxMessage.h),
      /// so it must not be blindly cast to ImageEffect::Instance.
      static ImageEffect::Instance *messageHandleToInstance(void *handle, bool &isValidEffect)
      {
        ImageEffect::Base *effectBase = fromHandle<ImageEffect::Base>(handle);
        isValidEffect = effectBase != NULL;
        if (!isValidEffect) {
          return NULL;
        }
        return dynamic_cast<ImageEffect::Instance*>(effectBase);
      }

      /// message suite function for an image effect. A NULL type or format, or no host to post
      /// the message on, is "kOfxStatFailed - if the message could not be posted for some reason"
      /// (ofxMessage.h): the host's vmessage() is not called with them
      static OfxStatus message(void *handle, const char *type, const char *id, const char *format, ...)
      {
        try {
          if (!type || !format) {
            return kOfxStatFailed;
          }
          bool isValidEffect;
          ImageEffect::Instance *effectInstance = messageHandleToInstance(handle, isValidEffect);
          if (!effectInstance && !gImageEffectHost) {
            return kOfxStatFailed;
          }
          OfxStatus stat;
          va_list args;
          va_start(args,format);
          try {
            if (effectInstance) {
              stat = effectInstance->vmessage(type,id,format,args);
            } else {
              // NULL handle or descriptor handle: post the message on the host
              stat = gImageEffectHost->vmessage(type,id,format,args);
            }
          } catch (...) {
            va_end(args);
            throw;
          }
          va_end(args);
          return stat;
        } catch (...) {
          return kOfxStatFailed;
        }
      }

      /// the handle must be an effect instance handle, "may NOT be null": else "kOfxStatErrBadHandle -
      /// the handle was rubbish", and nothing is printed; a NULL type or format is "kOfxStatFailed - if
      /// the message could not be posted for some reason" (ofxMessage.h)
      static OfxStatus setPersistentMessage(void *handle, const char *type, const char *id, const char *format, ...)
      {
        try {
          bool isValidEffect;
          ImageEffect::Instance *effectInstance = messageHandleToInstance(handle, isValidEffect);
          if (!effectInstance) {
            return kOfxStatErrBadHandle;
          }
          if (!type || !format) {
            return kOfxStatFailed;
          }
          OfxStatus stat;
          va_list args;
          va_start(args,format);
          try {
            stat = effectInstance->setPersistentMessage(type,id,format,args);
          } catch (...) {
            va_end(args);
            throw;
          }
          va_end(args);
          return stat;
        } catch (...) {
          return kOfxStatFailed;
        }
      }

      static OfxStatus clearPersistentMessage(void *handle)
      {
        try {
          bool isValidEffect;
          ImageEffect::Instance *effectInstance = messageHandleToInstance(handle, isValidEffect);
          if (effectInstance) {
            return effectInstance->clearPersistentMessage();
          }
          // a descriptor never has persistent messages: nothing to clear
          return isValidEffect ? kOfxStatOK : kOfxStatErrBadHandle;
        } catch (...) {
          return kOfxStatFailed;
        }
      }

      /// message suite for an image effect plugin (backward-compatible with OfxMessageSuiteV1)
      static const struct OfxMessageSuiteV2 gMessageSuite = {
        message,
        setPersistentMessage,
        clearPersistentMessage
      };

#ifdef OFX_SUPPORTS_DIALOG
        
#ifdef OFX_SUPPORTS_DIALOG_V1
      ////////////////////////////////////////////////////////////////////////////////
      ////////////////////////////////////////////////////////////////////////////////
      // Dialog suite functions
      static OfxStatus requestDialogV1(void *user_data)
      {
        // In OfxDialogSuiteV1, only the host can figure out which effect instance triggered
        // that request.
        return gImageEffectHost->requestDialog(NULL, NULL, user_data);
      }

      static OfxStatus notifyredrawPendingV1()
      {
        return gImageEffectHost->notifyRedrawPending(NULL, NULL);
      }


      /// dialog suite for an image effect plugin
      static const struct OfxDialogSuiteV1 gDialogSuiteV1 = {
        requestDialogV1,
        notifyredrawPendingV1
      };
#endif

      static OfxStatus requestDialog(OfxImageEffectHandle instance, OfxPropertySetHandle inArgs, void *instanceData)
      {
        // In OfxDialogSuiteV1, only the host can figure out which effect instance triggered
        // that request.
        return gImageEffectHost->requestDialog(instance, inArgs, instanceData);
      }

      static OfxStatus notifyredrawPending(OfxImageEffectHandle instance, OfxPropertySetHandle inArgs)
      {
        return gImageEffectHost->notifyRedrawPending(instance, inArgs);
      }

      /// dialog suite for an image effect plugin
      static const struct OfxDialogSuiteV2 gDialogSuiteV2 = {
        requestDialog,
        notifyredrawPending
      };
#endif // OFX_SUPPORTS_DIALOG

      ////////////////////////////////////////////////////////////////////////////////
      /// make an overlay interact for an image effect
      OverlayInteract::OverlayInteract(ImageEffect::Instance &effect, int bitDepthPerComponent, bool hasAlpha)
        :  Interact::Instance(effect.getOverlayDescriptor(bitDepthPerComponent, hasAlpha),
                              (void *)(effect.getHandle()))
        , _instance(effect)
      {
      }

      ////////////////////////////////////////////////////////////////////////////////
      ////////////////////////////////////////////////////////////////////////////////
      // Progress suite functions

      /// Map a progress or timeline suite handle to an effect instance.
      /// The handle is the effect's OfxImageEffectHandle, Base::getHandle(), the address of
      /// the (polymorphic) ImageEffect::Base, so it is cast through Base, as in
      /// messageHandleToInstance(): a reinterpret_cast to Instance would also accept a
      /// descriptor. A NULL (it "cannot be NULL"), describe-time (descriptor) handle, or a
      /// pointer to something else (fromHandle<ImageEffect::Base>(), its magic number) gives NULL.
      static Instance *effectHandleToInstance(void *handle)
      {
        ImageEffect::Base *effectBase = fromHandle<ImageEffect::Base>(handle);
        if (!effectBase) {
          return NULL;
        }
        return dynamic_cast<Instance*>(effectBase);
      }

      /// begin progressing
      static OfxStatus ProgressStartV1(void *effectInstance,
                                       const char *label)
      {
        try {
          // "kOfxStatErrBadHandle - effectInstance was invalid"
          Instance *me = effectHandleToInstance(effectInstance);
          if (!me)
            return kOfxStatErrBadHandle;
          me->progressStart(label ? label : "", "");
          return kOfxStatOK;
        } catch (...) {
          // "kOfxStatFailed - the progress object failed for some reason"
          return kOfxStatFailed;
        }
      }
      

      /// begin progressing
      static OfxStatus ProgressStart(void *effectInstance,
                                     const char *message,
                                     const char *messageid)
      {
        try {
          // "kOfxStatErrBadHandle - effectInstance was invalid"
          Instance *me = effectHandleToInstance(effectInstance);
          if (!me)
            return kOfxStatErrBadHandle;
          // messageId "may be NULL, or "", in which case no override will occur"
          me->progressStart(message ? message : "", messageid ? messageid : "");
          return kOfxStatOK;
        } catch (...) {
          // "kOfxStatFailed - the progress object failed for some reason"
          return kOfxStatFailed;
        }
      }
      
      /// the status of a host's exception if the suite function documents it, else kOfxStatFailed
      static OfxStatus documentedOrFailed(const Property::Exception &e, OfxStatus documented)
      {
        return e.getStatus() == documented ? documented : kOfxStatFailed;
      }

      /// finish progressing
      static OfxStatus ProgressEnd(void *effectInstance)
      {
        try {
          // "kOfxStatErrBadHandle - the progress handle was invalid"
          Instance *me = effectHandleToInstance(effectInstance);
          if (!me)
            return kOfxStatErrBadHandle;
          me->progressEnd();
          return kOfxStatOK;
        } catch (const OFX::Host::Property::Exception& e) {
          // e.g. no progress was started: "kOfxStatErrBadHandle - the progress handle was invalid" (ofxProgress.h)
          return documentedOrFailed(e, kOfxStatErrBadHandle);
        } catch (...) {
          // C++ exceptions must not propagate into the plug-in
          return kOfxStatFailed;
        }
      }

      /// update progressing
      static OfxStatus ProgressUpdate(void *effectInstance, double progress)
      {
        try {
          // "kOfxStatErrBadHandle - the progress handle was invalid"
          Instance *me = effectHandleToInstance(effectInstance);
          if (!me)
            return kOfxStatErrBadHandle;
          bool v = me->progressUpdate(progress);
          return v ? kOfxStatOK : kOfxStatReplyNo;
        } catch (const OFX::Host::Property::Exception& e) {
          // as ProgressEnd (not kOfxStatReplyNo, which tells the plug-in to abort)
          return documentedOrFailed(e, kOfxStatErrBadHandle);
        } catch (...) {
          // C++ exceptions must not propagate into the plug-in
          return kOfxStatFailed;
        }
      }

      /// our progress suite
      struct OfxProgressSuiteV1 gProgressSuiteV1 = {
        ProgressStartV1,
        ProgressUpdate,
        ProgressEnd
      };

      struct OfxProgressSuiteV2 gProgressSuiteV2 = {
        ProgressStart,
        ProgressUpdate,
        ProgressEnd
      };


      ////////////////////////////////////////////////////////////////////////////////
      ////////////////////////////////////////////////////////////////////////////////
      // timeline suite functions

      /// timeline suite function
      static OfxStatus TimeLineGetTime(void *effectInstance, double *time)
      {
        try {
          // "kOfxStatErrBadHandle - the effect handle was invalid"; a NULL return pointer
          // is rejected the same way, as in clipGetHandle() and imageMemoryAlloc()
          Instance *me = effectHandleToInstance(effectInstance);
          if (!me || !time)
            return kOfxStatErrBadHandle;
          *time = me->timeLineGetTime();
          return kOfxStatOK;
        } catch (...) {
          // "kOfxStatFailed - the enquiry failed for some host specific reason"
          return kOfxStatFailed;
        }
      }

      /// timeline suite function
      static OfxStatus TimeLineGotoTime(void *effectInstance, double time)
      {
        try {
          // "kOfxStatErrBadHandle - the effect handle was invalid"
          Instance *me = effectHandleToInstance(effectInstance);
          if (!me)
            return kOfxStatErrBadHandle;
          // "kOfxStatErrValue - the time was an illegal value" (ofxTimeLine.h): NaN and +-infinity
          if (OFX::IsNaN(time) || OFX::IsInfinite(time))
            return kOfxStatErrValue;
          me->timeLineGotoTime(time);
          return kOfxStatOK;
        } catch (const OFX::Host::Property::Exception& e) {
          // e.g. a time the host can't go to: "kOfxStatErrValue - the time was an illegal value"
          return documentedOrFailed(e, kOfxStatErrValue);
        } catch (...) {
          // "kOfxStatFailed - the change failed for some host specific reason"
          return kOfxStatFailed;
        }
      }
      
      /// timeline suite function
      static OfxStatus TimeLineGetBounds(void *effectInstance, double *firstTime, double *lastTime)
      {
        try {
          // "kOfxStatErrBadHandle - the effect handle was invalid"; NULL return pointers
          // are rejected the same way, as in clipGetHandle() and imageMemoryAlloc()
          Instance *me = effectHandleToInstance(effectInstance);
          if (!me || !firstTime || !lastTime)
            return kOfxStatErrBadHandle;
          me->timeLineGetBounds(*firstTime, *lastTime);
          return kOfxStatOK;
        } catch (...) {
          // "kOfxStatFailed - the enquiry failed for some host specific reason"
          return kOfxStatFailed;
        }
      }

      /// our progress suite
      struct OfxTimeLineSuiteV1 gTimelineSuite = {
        TimeLineGetTime,
        TimeLineGotoTime,
        TimeLineGetBounds
      };

      ////////////////////////////////////////////////////////////////////////////////
#ifdef OFX_SUPPORTS_MULTITHREAD
      // Forward all multithread suite calls to the host implementation.
 
      static OfxStatus multiThread(OfxThreadFunctionV1 func,
                                   unsigned int nThreads,
                                   void *customArg)
      {
        return gImageEffectHost->multiThread(func, nThreads, customArg);
      }

      static OfxStatus multiThreadNumCPUs(unsigned int *nCPUs)
      {
        return gImageEffectHost->multiThreadNumCPUS(nCPUs);
      }

      static OfxStatus multiThreadIndex(unsigned int *threadIndex){
        return gImageEffectHost->multiThreadIndex(threadIndex);
      }

      static int multiThreadIsSpawnedThread(void){
        return gImageEffectHost->multiThreadIsSpawnedThread();
      }

      static OfxStatus mutexCreate(OfxMutexHandle *mutex, int lockCount)
      {
        return gImageEffectHost->mutexCreate(mutex, lockCount);
      }

      static OfxStatus mutexDestroy(const OfxMutexHandle mutex)
      {
        return gImageEffectHost->mutexDestroy(mutex);
      }

      static OfxStatus mutexLock(const OfxMutexHandle mutex){
        return gImageEffectHost->mutexLock(mutex);
      }
       
      static OfxStatus mutexUnLock(const OfxMutexHandle mutex){
        return gImageEffectHost->mutexUnLock(mutex);
      }       

      static OfxStatus mutexTryLock(const OfxMutexHandle mutex){
        return gImageEffectHost->mutexTryLock(mutex);
      }
#else // !OFX_SUPPORTS_MULTITHREAD
      // HostSupport's own multi-thread suite: multiThread() runs the thread functions on the
      // calling thread and on new threads, as many as setNumThreads() says.

      /// setNumThreads()
      static std::atomic<unsigned int> gNumThreads{1};

      void setNumThreads(unsigned int n)
      {
        gNumThreads = std::clamp(n, 1u, kMaxNumThreads);
      }

      unsigned int getNumThreads()
      {
        return gNumThreads;
      }

      /// the calling thread is in a GPU render: its context, queue or render scope is on this
      /// thread only, so the thread functions run here
      static bool gpuRenderThread()
      {
        const GPURenderScope *scope = GPURenderScope::current();
        if (scope && scope->api() != GPURenderScope::API::CPU) {
          return true;
        }
#ifdef OFX_SUPPORTS_OPENGLRENDER
        return gOpenGLRenderThread;
#else
        return false;
#endif
      }

      /// func(index, n, customArg) as thread function index: multiThreadIndex() and
      /// multiThreadIsSpawnedThread() say so meanwhile. No exception leaves it (it runs on a
      /// spawned thread): the status of the call (as the other suite functions map them)
      static OfxStatus runThreadFunction(OfxThreadFunctionV1 *func, unsigned int index, unsigned int n, void *customArg)
      {
        ThreadFunctionScope scope(ThreadFunctionState{ true, index });
        try {
          func(index, n, customArg);
          return kOfxStatOK;
        } catch (const std::bad_alloc &) {
          return kOfxStatErrMemory;
        } catch (...) {
          return kOfxStatFailed;
        }
      }

      /// The stack size of the spawned threads, that of Natron's render threads (Natron RB-2.6,
      /// Engine/ThreadPool.h NATRON_RENDER_THREAD_STACK_SIZE and Engine/ThreadPool.cpp
      /// getRenderThreadStackSize()): 8 MB, or the default stack size of new threads if it is
      /// larger (POSIX: on Linux, `ulimit -s`). Plug-ins written for Natron may keep large buffers
      /// on the stack; the default is 512 KB on macOS, 1 MB on Windows (#458). On Windows, Natron
      /// commits 4 MB of a reserve of 8 MB, the one Natron.exe is linked with (ThreadPool.h); a
      /// host of HostSupport may set no reserve (hostDemo and the check programs set 8 MB, for
      /// their main thread: #469), so the threads reserve 8 MB themselves
      /// (STACK_SIZE_PARAM_IS_A_RESERVATION), and commit it as they use it.
      static size_t spawnedThreadStackSize()
      {
        static const size_t size = [] {
          size_t s = size_t(8) * 1024 * 1024;
#ifndef _WIN32
          pthread_attr_t attr;
          if (pthread_attr_init(&attr) == 0) {
            size_t defaultSize = 0;
            if (pthread_attr_getstacksize(&attr, &defaultSize) == 0 && defaultSize > s)
              s = defaultSize;
            pthread_attr_destroy(&attr);
          }
#endif
          return s;
        }();
        return size;
      }

      /// The spawned threads of one multiThread() call. They wait until start(): if one can't be
      /// created, none calls its function (each would be told n threads, and the missing indices
      /// would never run). Joined by join() or the destructor, which cancels them if start() wasn't
      /// called (CP.25: no thread is left unjoined, whatever throws). Native threads, not
      /// std::thread, which can't set the stack size (spawnedThreadStackSize()).
      class SpawnedThreads {
      public:
        SpawnedThreads() = default;
        ~SpawnedThreads()
        {
          release(Start::Cancel);
          joinAll();
        }
        SpawnedThreads(const SpawnedThreads &) = delete;
        SpawnedThreads &operator=(const SpawnedThreads &) = delete;

        void reserve(size_t n) { _threads.reserve(n); }

        /// a new thread that runs f() after start() (nothing if cancelled). The one place where
        /// the threads are created. Throws std::system_error if the thread can't be created.
        template <class F> void spawn(F f)
        {
          auto body = std::make_unique<std::function<void()>>([this, f] {
            if (waitForStart())
              f();
          });
          _threads.reserve(_threads.size() + 1);  // (no throw after the thread exists)
#ifdef _WIN32
          const uintptr_t h = _beginthreadex(nullptr, static_cast<unsigned>(spawnedThreadStackSize()),
                                             &threadMain, body.get(), STACK_SIZE_PARAM_IS_A_RESERVATION, nullptr);
          if (h == 0)
            throw std::system_error(errno, std::generic_category(), "multiThread: _beginthreadex");
          _threads.push_back(reinterpret_cast<HANDLE>(h));
#else
          pthread_attr_t attr;
          int err = pthread_attr_init(&attr);
          if (err == 0) {
            err = pthread_attr_setstacksize(&attr, spawnedThreadStackSize());
            pthread_t t;
            if (err == 0)
              err = pthread_create(&t, &attr, &threadMain, body.get());
            pthread_attr_destroy(&attr);
            if (err == 0)
              _threads.push_back(t);
          }
          if (err != 0)
            throw std::system_error(err, std::generic_category(), "multiThread: pthread_create");
#endif
          body.release();  // (the thread's now: threadMain() deletes it)
        }

        void start() { release(Start::Go); }

        void join() { joinAll(); }

      private:
        enum class Start { Wait, Go, Cancel };

#ifdef _WIN32
        using Handle = HANDLE;
        static unsigned __stdcall threadMain(void *body)
        {
          run(body);
          return 0;
        }
#else
        using Handle = pthread_t;
        static void *threadMain(void *body)
        {
          run(body);
          return nullptr;
        }
#endif

        /// the thread's body, then deleted. An exception that leaves it terminates, as on a
        /// std::thread (f() catches the thread function's: runThreadFunction())
        static void run(void *body) noexcept
        {
          const std::unique_ptr<std::function<void()>> f(static_cast<std::function<void()> *>(body));
          (*f)();
        }

        /// joins every thread. A join that fails (it can't with these handles) terminates, as
        /// std::thread's destructor would: returning would leave a running thread that uses this
        /// object and the caller's status (CP.26)
        void joinAll() noexcept
        {
          for (Handle h : _threads) {
#ifdef _WIN32
            const bool joined = WaitForSingleObject(h, INFINITE) == WAIT_OBJECT_0;
            CloseHandle(h);
#else
            const bool joined = pthread_join(h, nullptr) == 0;
#endif
            if (!joined)
              std::terminate();
          }
          _threads.clear();
        }

        /// the first call decides (the destructor's Cancel after start() does nothing)
        void release(Start s)
        {
          std::lock_guard<std::mutex> lock(_mutex);
          if (_start == Start::Wait) {
            _start = s;
            _released.notify_all();
          }
        }

        bool waitForStart()
        {
          std::unique_lock<std::mutex> lock(_mutex);
          _released.wait(lock, [&] { return _start != Start::Wait; });
          return _start == Start::Go;
        }

        std::mutex _mutex;  // guards _start
        std::condition_variable _released;
        Start _start = Start::Wait;
        std::vector<Handle> _threads;  // joined by join() or the destructor
      };

      /// "This function will spawn nThreads separate threads of computation [...]. Each thread will
      /// call 'func' passing in the index of the thread and the number of threads actually
      /// launched." "nThreads can be more than the value returned by multiThreadNumCPUs, however
      /// the threads will be limited to the number of CPUs returned by multiThreadNumCPUs."
      /// "multiThread will not return until all the spawned threads have returned."
      /// "This function cannot be called recursively." (ofxMultiThread.h)
      /// Thread 0 is the calling thread. multiThreadIsSpawnedThread() is 1 in every thread
      /// function, including the calling thread's (as Natron's suite and the Support library's
      /// nested Processor rely on: a thread function that calls multiThread() is refused).
      static OfxStatus multiThread(OfxThreadFunctionV1 func,
                                   unsigned int nThreads,
                                   void *customArg)
      {
        if (!func)
          return kOfxStatFailed;
        // "kOfxStatErrExists, failed in an attempt to call multiThread recursively"
        if (gThreadFunction.inside)
          return kOfxStatErrExists;
        // (nThreads 0: one call, as before HostSupport had threads)
        const unsigned int n = std::max(1u, std::min(nThreads, gpuRenderThread() ? 1u : gNumThreads.load()));
        if (n == 1)
          return runThreadFunction(func, 0, 1, customArg);

        try {
          std::vector<OfxStatus> status(n, kOfxStatOK);  // (one slot per thread: no lock)
          const bool thumbnail = ThumbnailRenderScope::isActive();
          SpawnedThreads threads;  // (after status: joined before status goes)
          threads.reserve(n - 1);
          for (unsigned int i = 1; i < n; ++i) {
            threads.spawn([&, i] {
              // (the calling thread's thumbnail render, for the actions this thread may call)
              ThumbnailRenderScope thumbnailScope(thumbnail);
              status[i] = runThreadFunction(func, i, n, customArg);
            });
          }
          threads.start();
          status[0] = runThreadFunction(func, 0, n, customArg);
          threads.join();
          for (OfxStatus st : status) {
            if (st != kOfxStatOK)
              return st;
          }
          return kOfxStatOK;
        } catch (const std::bad_alloc &) {
          // (before start(): no thread function ran; the threads were cancelled and joined)
          return kOfxStatErrMemory;
        } catch (...) {
          // std::system_error: a thread couldn't be created ("kOfxStatFailed, the threading
          // function failed to launch": none ran; the destructor cancels and joins the others)
          return kOfxStatFailed;
        }
      }

      static OfxStatus multiThreadNumCPUs(unsigned int *nCPUs)
      {
        if (!nCPUs)
          return kOfxStatFailed;
        // "This value may be less than the actual number of CPUs on a machine"
        *nCPUs = gpuRenderThread() ? 1 : gNumThreads.load();
        return kOfxStatOK;
      }

      static OfxStatus multiThreadIndex(unsigned int *threadIndex){
        if (!threadIndex)
          return kOfxStatFailed;
        *threadIndex = gThreadFunction.index;
        return kOfxStatOK;
      }

      static int multiThreadIsSpawnedThread(void){
        return gThreadFunction.inside ? 1 : 0;
      }

      /// A mutex of the suite, recursive and counted: "A successful lock causes the mutex's lock
      /// count to be increased by one and to block any other calls to lock the mutex until it is
      /// unlocked", "Unlocking a mutex decreases its lock count by one" (ofxMultiThread.h). The
      /// handle is its address; a NULL handle, or a pointer whose magic number isn't the suite's, is
      /// "kOfxStatErrBadHandle - if the handle was bad", as in Natron's suite (a destroyed handle,
      /// or one destroyed while another thread waits for it, is the plug-in's error).
      class SuiteMutex {
      public:
        /// "Creates a new mutex with lockCount locks on the mutex initially set", held by the
        /// calling thread; a negative count ("This can be negative") is 0
        explicit SuiteMutex(int lockCount) : _count(std::max(lockCount, 0))
        {
          if (_count > 0)
            _owner = std::this_thread::get_id();
        }
        ~SuiteMutex() { _magic = 0; }
        SuiteMutex(const SuiteMutex &) = delete;
        SuiteMutex &operator=(const SuiteMutex &) = delete;

        /// the mutex of a handle, nullptr if it is NULL or its magic number isn't the suite's
        static SuiteMutex *fromHandle(OfxMutexHandle handle)
        {
          SuiteMutex *m = reinterpret_cast<SuiteMutex *>(handle);
          return m && m->_magic == kMagic ? m : nullptr;
        }

        void lock()
        {
          const std::thread::id me = std::this_thread::get_id();
          std::unique_lock<std::mutex> lock(_mutex);
          if (_count > 0 && _owner == me) {
            ++_count;
            return;
          }
          _unlocked.wait(lock, [&] { return _count == 0; });
          _owner = me;
          _count = 1;
        }

        bool tryLock()
        {
          const std::thread::id me = std::this_thread::get_id();
          std::lock_guard<std::mutex> lock(_mutex);
          if (_count > 0 && _owner != me)
            return false;
          _owner = me;
          ++_count;
          return true;
        }

        /// false if the calling thread doesn't hold it
        bool unlock()
        {
          std::lock_guard<std::mutex> lock(_mutex);
          if (_count == 0 || _owner != std::this_thread::get_id())
            return false;
          if (--_count == 0) {
            _owner = std::thread::id();
            // under the lock: the waiter that gets it may destroy the mutex as soon as it returns,
            // so _unlocked must not be touched after the lock is released
            _unlocked.notify_one();
          }
          return true;
        }

      private:
        static constexpr std::uint64_t kMagic = 0x4f66784d75746578ULL; // "OfxMutex"
        std::atomic<std::uint64_t> _magic{kMagic};  // (atomic: the store of the destructor stays)
        std::mutex _mutex;                  // guards _owner and _count
        std::condition_variable _unlocked;  // _count became 0
        std::thread::id _owner;             // the holder, while _count > 0
        int _count;                         // the lock count
      };

      static OfxStatus mutexCreate(OfxMutexHandle *mutex, int lockCount)
      {
        if (!mutex)
          return kOfxStatFailed;
        try {
          *mutex = reinterpret_cast<OfxMutexHandle>(new SuiteMutex(lockCount));
          return kOfxStatOK;
        } catch (const std::bad_alloc &) {
          *mutex = nullptr;
          return kOfxStatErrMemory;
        } catch (...) {
          // (std::system_error of std::condition_variable's constructor)
          *mutex = nullptr;
          return kOfxStatFailed;
        }
      }

      static OfxStatus mutexDestroy(const OfxMutexHandle mutex)
      {
        SuiteMutex *m = SuiteMutex::fromHandle(mutex);
        if (!m)
          return kOfxStatErrBadHandle;
        delete m;
        return kOfxStatOK;
      }

      static OfxStatus mutexLock(const OfxMutexHandle mutex){
        SuiteMutex *m = SuiteMutex::fromHandle(mutex);
        if (!m)
          return kOfxStatErrBadHandle;
        try {
          m->lock();
          return kOfxStatOK;
        } catch (...) {
          // (std::system_error of std::mutex)
          return kOfxStatFailed;
        }
      }

      static OfxStatus mutexUnLock(const OfxMutexHandle mutex){
        SuiteMutex *m = SuiteMutex::fromHandle(mutex);
        if (!m)
          return kOfxStatErrBadHandle;
        try {
          // (the spec has no status for a mutex the calling thread doesn't hold: kOfxStatFailed)
          return m->unlock() ? kOfxStatOK : kOfxStatFailed;
        } catch (...) {
          return kOfxStatFailed;
        }
      }

      static OfxStatus mutexTryLock(const OfxMutexHandle mutex){
        SuiteMutex *m = SuiteMutex::fromHandle(mutex);
        if (!m)
          return kOfxStatErrBadHandle;
        try {
          // "kOfxStatFailed - if it did not get the lock"
          return m->tryLock() ? kOfxStatOK : kOfxStatFailed;
        } catch (...) {
          return kOfxStatFailed;
        }
      }
#endif // !OFX_SUPPORTS_MULTITHREAD
       
      static const struct OfxMultiThreadSuiteV1 gMultiThreadSuite = {
        multiThread,
        multiThreadNumCPUs,
        multiThreadIndex,
        multiThreadIsSpawnedThread,
        mutexCreate,
        mutexDestroy,
        mutexLock,
        mutexUnLock,
        mutexTryLock
      };
      

      ////////////////////////////////////////////////////////////////////////////////
      /// The image effect host

      /// properties for the image effect host
      static const Property::PropSpec hostStuffs[] = {
        { kOfxImageEffectHostPropIsBackground, Property::eInt, 1, true, "0" },
        { kOfxImageEffectPropSupportsOverlays, Property::eInt, 1, true, "1" },
        { kOfxImageEffectPropSupportsMultiResolution, Property::eInt, 1, true, "1" },
        { kOfxImageEffectPropSupportsTiles, Property::eInt, 1, true, "1" },
        { kOfxImageEffectPropTemporalClipAccess, Property::eInt, 1, true, "1"  },
        // empty: the host application must list the components, depths and contexts that it
        // supports (in its Host constructor, as hostDemo and the ofxh Python host do), since they
        // depend on its image code. A plug-in reading an empty list finds no supported depth.
        { kOfxImageEffectPropSupportedComponents, Property::eString, 0, true, "" },
        { kOfxImageEffectPropSupportedPixelDepths, Property::eString, 0, true, "" },
        { kOfxImageEffectPropSupportedContexts, Property::eString, 0, true, "" },
        { kOfxImageEffectPropSupportsMultipleClipDepths, Property::eInt, 1, true, "1" },
        { kOfxImageEffectPropSupportsMultipleClipPARs, Property::eInt, 1, true, "0" },
        { kOfxImageEffectPropSetableFrameRate, Property::eInt, 1, true, "0" },
        { kOfxImageEffectPropSetableFielding, Property::eInt, 1, true, "0"  },
        { kOfxParamHostPropSupportsCustomInteract, Property::eInt, 1, true, "0" },
#     ifdef OFX_EXTENSIONS_NATRON
        // proposed interact cursor extension (NatronGitHub/openfx#4): empty, i.e. not
        // supported, unless the host application lists the cursors it can display
        { kOfxInteractHostPropSupportedCursors, Property::eString, 0, true, "" },
#     endif
        { kOfxParamHostPropSupportsStringAnimation, Property::eInt, 1, true, "0" },
        { kOfxParamHostPropSupportsChoiceAnimation, Property::eInt, 1, true, "0"  },
        { kOfxParamHostPropSupportsStrChoiceAnimation, Property::eInt, 1, true, "0"  },
        // set to 1 by hosts that implement Param::StrChoiceInstance in newParam()
        { kOfxParamHostPropSupportsStrChoice, Property::eInt, 1, true, "0"  },
        // set to 1 by hosts that implement Param::BytesInstance in newParam()
        { kOfxHostSupportHostPropSupportsBytes, Property::eInt, 1, true, "0"  },
        { kOfxParamHostPropSupportsBooleanAnimation, Property::eInt, 1, true, "0" },
        { kOfxParamHostPropSupportsCustomAnimation, Property::eInt, 1, true, "0" },
        { kOfxPropHostOSHandle, Property::ePointer, 1, true, NULL },
        // "0" is also right for hosts without parametric parameters
        { kOfxParamHostPropSupportsParametricAnimation, Property::eInt, 1, true, "0"},
#     ifdef OFX_SUPPORTS_PARAMETRIC
#      ifdef OFX_SUPPORTS_PARAMETRIC_V2
        { kOfxHostPropSupportedParametricInterpolations, Property::eString, 0, true, ""},
#      endif
#     endif
        { kOfxParamHostPropMaxParameters, Property::eInt, 1, true, "-1" },
        { kOfxParamHostPropMaxPages, Property::eInt, 1, true, "0" },
        { kOfxParamHostPropPageRowColumnCount, Property::eInt, 2, true, "0" },
        { kOfxImageEffectInstancePropSequentialRender, Property::eInt, 1, true, "0" }, // OFX 1.2
        // OFX 1.3, required by the spec on every host: "false" unless the host can render with OpenGL
        { kOfxImageEffectPropOpenGLRenderSupported, Property::eString, 1, true, "false"},
        { kOfxImageEffectPropRenderQualityDraft, Property::eInt, 1, true, "0" }, // OFX 1.4
        { kOfxImageEffectHostPropNativeOrigin, Property::eString, 1, true, kOfxHostNativeOriginBottomLeft }, // OFX 1.4
        { kOfxImageEffectPropOpenCLRenderSupported, Property::eString, 1, true, "false"},
        { kOfxImageEffectPropCudaRenderSupported, Property::eString, 1, true, "false" },
        { kOfxImageEffectPropCudaStreamSupported, Property::eString, 1, true, "false" },
        { kOfxImageEffectPropMetalRenderSupported, Property::eString, 1, true, "false" },
#     ifdef OFX_EXTENSIONS_NUKE
        { kFnOfxImageEffectPropMultiPlanar,   Property::eInt, 1, false, "0" },
        { kFnOfxImageEffectCanTransform,      Property::eInt, 1, true, "0" },
#     endif
#     ifdef OFX_EXTENSIONS_NATRON
        { kNatronOfxHostIsNatron, Property::eInt, 1, true, "0" },
        { kNatronOfxParamHostPropSupportsDynamicChoices, Property::eInt, 1, true, "0" },
        { kNatronOfxParamPropChoiceCascading, Property::eInt, 1, true, "0" },
        { kNatronOfxImageEffectPropChannelSelector, Property::eString, 1, true, kOfxImageComponentNone },
        { kNatronOfxImageEffectPropHostMasking, Property::eInt, 1, true, "0" },
        { kNatronOfxImageEffectPropHostMixing, Property::eInt, 1, true, "0" },
        { kNatronOfxPropDescriptionIsMarkdown, Property::eInt, 1, true, "0" },
        // a host application that uses this hint sets it to 1, before it reads the plug-in cache,
        // whose version it changes (Base::getGPUPreference()): only then do the effect descriptors
        // and instances have it (addHostDependentProperties())
        { kNatronOfxImageEffectPropGPUPreference, Property::eInt, 1, true, "0" },
        // a host application that folds the edge handling of transforms sets this to 1, passes
        // transformEdges to Instance::getTransformAction(), and sets the folded
        // kNatronOfxImageEffectPropTransformEdges on the images next to kFnOfxPropMatrix2D
        { kNatronOfxImageEffectHostPropSupportsTransformEdges, Property::eInt, 1, true, "0" },
        // a host application that loads a Choice param saved in a project into a StrChoice param of
        // the same name, by option ID, sets this to 1
        { kNatronOfxParamHostPropRestoresChoiceAsStrChoice, Property::eInt, 1, true, "0" },
#    endif
        // Proposed for OFX 1.6. A host application that sets this to 1 must override
        // Interact::Instance::supportsKeyModifiers() and getKeyModifiers() in all its interacts
        // (overlay and parameter interacts) to conform to the spec; an interact that doesn't
        // override them passes no property, so its plug-ins fall back to tracking the modifier keys
        { kOfxInteractHostPropSupportsKeyModifiers, Property::eInt, 1, true, "0" },
        // OFX 1.5 / 1.5.1 / next OFX release (after 1.5.1: kOfxImageEffectPropMetalTextureSupported)
        // host capabilities, with "not supported" defaults (a host
        // application that implements one of these sets it on its host descriptor).
        { kOfxImageEffectPropCPURenderSupported, Property::eString, 1, true, "true" },
        { kOfxImageEffectPropMetalTextureSupported, Property::eString, 1, true, "false" },
        { kOfxImageEffectPropOpenCLSupported, Property::eString, 1, true, "false" },
        { kOfxImageEffectPropColourManagementStyle, Property::eString, 1, true, kOfxImageEffectColourManagementNone },
        { kOfxImageEffectPropColourManagementAvailableConfigs, Property::eString, 0, true, "" },
        Property::propSpecEnd
      };    

      /// ctor
      Host::Host() 
      {
        /// add the properties for an image effect host, derived classs to set most of them
        _properties.addProperties(hostStuffs);
      }

      /// optionally over-ridden function to register the creation of a new descriptor in the host app
      void Host::initDescriptor(Descriptor* /*desc*/)
      {
      }

      /// Use this in any dialogue etc... showing progress
      void Host::loadingStatus(bool /*loading*/, const std::string &/*id*/, int /*versionMajor*/, int /*versionMinor*/)
      {
      }

      bool Host::pluginSupported(ImageEffectPlugin */*plugin*/, std::string &/*reason*/) const
      {
        return true;
      }

      // override this to use your own memory instance - must inherrit from memory::instance
      Memory::Instance* Host::newMemoryInstance(size_t /*nBytes*/) {
        return 0;
      }

      // return an memory::instance calls makeMemoryInstance that can be overriden
      Memory::Instance* Host::imageMemoryAlloc(size_t nBytes){
        Memory::Instance* instance = newMemoryInstance(nBytes);
        if(instance)
          return instance;
        else{
          Memory::Instance* instance = new Memory::Instance;
          instance->alloc(nBytes);
          return instance;
        }
      }

      bool Host::supportsDrawSuite() const
      {
        return false;
      }

      bool Host::supportsParamColourManagement() const
      {
        return false;
      }

#ifdef OFX_EXTENSIONS_NUKE
      bool Host::supportsNukeViewParams() const
      {
        return false;
      }
#endif

#ifdef OFX_EXTENSIONS_NATRON
      bool Host::supportsChoiceParamEnum() const
      {
        return true;
      }

      bool Host::supportsClipFormat() const
      {
        return true;
      }
#endif

      bool Host::preferOverlayInteractV1() const
      {
        return false;
      }

      bool Host::keepClipComponents(const ClipInstance &) const
      {
        return false;
      }

      /// our suite fetcher
      const void *Host::fetchSuite(const char *suiteName, int suiteVersion)
      {
        if (strcmp(suiteName, kOfxImageEffectSuite)==0) {
          if(suiteVersion==1)
            return (void *)&gImageEffectSuite;
          else
            return NULL;
        }
        else if (strcmp(suiteName, kOfxParameterSuite)==0) {
          return Param::GetSuite(suiteVersion);
        }
        else if (strcmp(suiteName, kOfxMessageSuite)==0) {
          // version 2 is backward-compatible
          if(suiteVersion==1 || suiteVersion==2)
            return (void *)&gMessageSuite;
          else 
            return NULL;
        }
#ifdef OFX_SUPPORTS_DIALOG
        else if (strcmp(suiteName, kOfxDialogSuite)==0) {
          if(suiteVersion==1)
#ifdef OFX_SUPPORTS_DIALOG_V1
            return (void *)&gDialogSuiteV1;
#else
            return (void *)0;
#endif
          else if(suiteVersion==2)
            return (void *)&gDialogSuiteV2;
          else 
            return NULL;
        }
#endif
        else if (strcmp(suiteName, kOfxInteractSuite)==0) {
          return Interact::GetSuite(suiteVersion);
        }
        else if (strcmp(suiteName, kOfxDrawSuite)==0) {
          // OFX 1.5 DrawSuite: only if the host implements the Interact::Instance draw hooks
          return supportsDrawSuite() ? Interact::GetDrawSuite(suiteVersion) : NULL;
        }
        else if (strcmp(suiteName, kOfxProgressSuite)==0) {
          if(suiteVersion==1) 
            return (void*)&gProgressSuiteV1;
          else if(suiteVersion==2)
            return (void*)&gProgressSuiteV2;
          else
            return 0;
        }
#     ifdef OFX_EXTENSIONS_VEGAS
        else if (strcmp(suiteName, kOfxVegasProgressSuite)==0) {
            if(suiteVersion == 1)
                return (void*)&gProgressSuiteV2;
            //if(suiteVersion == 2)
            //    return (void*)&gVegasProgressSuiteV2;
            else
                return NULL;
        }
#     endif
        else if (strcmp(suiteName, kOfxTimeLineSuite)==0) {
          if(suiteVersion==1) 
            return (void*)&gTimelineSuite;
          else
            return 0;
        }
        else if (strcmp(suiteName, kOfxMultiThreadSuite)==0) {
          if(suiteVersion == 1)
            return (void*)&gMultiThreadSuite;
          else
            return NULL;
        }
#     ifdef OFX_SUPPORTS_OPENGLRENDER
        else if (strcmp(suiteName, kOfxOpenGLRenderSuite)==0) {
          if(suiteVersion == 1)
            return (void*)&gOpenGLRenderSuite;
          else 
            return NULL;
        }
#     endif
        else if (strcmp(suiteName, kOfxOpenCLProgramSuite)==0) {
          // optional OFX 1.5 suite: only available if the host implements it
          if (suiteVersion == 1 && supportsOpenCLProgramSuite())
            return (void*)&gOpenCLProgramSuite;
          else
            return NULL;
        }
#     ifdef OFX_EXTENSIONS_VEGAS
        else if (strcmp(suiteName, kOfxVegasStereoscopicImageEffectSuite)==0) {
            if(suiteVersion == 1)
                return (void*)&gVegasStereoscopicImageEffectSuite;
            else
                return NULL;
        }
#     endif
#     ifdef OFX_SUPPORTS_PARAMETRIC
        else if (strcmp(suiteName, kOfxParametricParameterSuite)==0) {
          return ParametricParam::GetSuite(suiteVersion);
        }
#     endif
#     ifdef OFX_EXTENSIONS_NUKE
        else if (strcmp(suiteName,kFnOfxImageEffectPlaneSuite) == 0 && suiteVersion == 1) {
            return (void*)&gPlaneSuiteV1;
        }
        else if (strcmp(suiteName,kFnOfxImageEffectPlaneSuite) == 0 && suiteVersion == 2) {
            return (void*)&gPlaneSuiteV2;
        }
#     endif
        else  /// otherwise just grab the base class one, which is props and memory
          return OFX::Host::Host::fetchSuite(suiteName, suiteVersion);
      }

    } // ImageEffect

  } // Host

} // OFX
