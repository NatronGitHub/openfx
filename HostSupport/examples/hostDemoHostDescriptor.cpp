// Copyright OpenFX and contributors to the OpenFX project.
// SPDX-License-Identifier: BSD-3-Clause

#include <iostream>
#include <cstdlib> // getenv
#include <cstring> // strcmp
#include <fstream>
#include <string>
#include <vector>

// ofx
#include "ofxCore.h"
#include "ofxImageEffect.h"
#include "ofxPixels.h"
#include "ofxMessage.h"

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

// the OFX 1.4 and 1.1 profiles (--ofx14, --ofx11), shared with the Python host (ofxh)
#include "../src/ofxhHostProfiles.h"

// my host
#include "hostDemoHostDescriptor.h"
#include "hostDemoEffectInstance.h"
#include "hostDemoClipInstance.h"

namespace MyHost
{ 
  Host::Host()
    : _profile(Profile::eDefault)
    , _keepLoaded(false)
    , _normalisedDefaults(true)
  {
    const char *keepLoaded = getenv("OFX_HOSTDEMO_KEEP_LOADED");
    _keepLoaded = keepLoaded != NULL && strcmp(keepLoaded, "1") == 0;
    // set host properties... TODO
    _properties.setIntProperty(kOfxPropAPIVersion, 1, 0);
    _properties.setIntProperty(kOfxPropAPIVersion, 4, 1);
    _properties.setStringProperty(kOfxPropName, "OFXDemoHost");
    _properties.setStringProperty(kOfxPropLabel, "OFX Demo Host");
    _properties.setIntProperty(kOfxPropVersion, 1, 0);
    _properties.setIntProperty(kOfxPropVersion, 0, 1);
    _properties.setStringProperty(kOfxPropVersionLabel, "1.0");
    _properties.setIntProperty(kOfxImageEffectHostPropIsBackground, 0);
    _properties.setIntProperty(kOfxImageEffectPropSupportsOverlays, 0);
    // images of any size and offset; the inputs of a plug-in that doesn't support them are cropped
    // and padded to the project extent (MyClipInstance::fetchImage())
    _properties.setIntProperty(kOfxImageEffectPropSupportsMultiResolution, 1);
    _properties.setIntProperty(kOfxImageEffectPropSupportsTiles, true);
    _properties.setIntProperty(kOfxImageEffectPropTemporalClipAccess, true);
    _properties.setStringProperty(kOfxImageEffectPropSupportedComponents,  kOfxImageComponentRGBA, 0);
    _properties.setStringProperty(kOfxImageEffectPropSupportedComponents,  kOfxImageComponentAlpha, 1);
    // the depths of MyImage (hostDemoClipInstance.cpp) and of -d: no half. HostSupport leaves the
    // property empty ("the host must set it"), and a plug-in reading it would find no depth
    _properties.setStringProperty(kOfxImageEffectPropSupportedPixelDepths, kOfxBitDepthByte, 0);
    _properties.setStringProperty(kOfxImageEffectPropSupportedPixelDepths, kOfxBitDepthShort, 1);
    _properties.setStringProperty(kOfxImageEffectPropSupportedPixelDepths, kOfxBitDepthFloat, 2);
    _properties.setStringProperty(kOfxImageEffectPropSupportedContexts, kOfxImageEffectContextGenerator, 0 );
    _properties.setStringProperty(kOfxImageEffectPropSupportedContexts, kOfxImageEffectContextFilter, 1);
    _properties.setStringProperty(kOfxImageEffectPropSupportedContexts, kOfxImageEffectContextGeneral, 2 );
    _properties.setStringProperty(kOfxImageEffectPropSupportedContexts, kOfxImageEffectContextTransition, 3 );
    _properties.setIntProperty(kOfxImageEffectPropSupportsMultipleClipDepths, 0);
    // MyEffectInstance::newParam() implements MyStrChoiceInstance
    _properties.setIntProperty(kOfxParamHostPropSupportsStrChoice, 1);
    // MyEffectInstance::newParam() implements MyBytesInstance
    _properties.setIntProperty(kOfxHostSupportHostPropSupportsBytes, 1);
    _properties.setIntProperty(kOfxImageEffectPropSupportsMultipleClipPARs, 0);
    // 2: "the host will have set kOfxImageEffectPropSequentialRenderStatus on the relevant
    // actions" (hostDemo does, from --frames)
    _properties.setIntProperty(kOfxImageEffectInstancePropSequentialRender, 2);
    _properties.setIntProperty(kOfxImageEffectPropSetableFrameRate, 0);
    _properties.setIntProperty(kOfxImageEffectPropSetableFielding, 0);
    _properties.setIntProperty(kOfxParamHostPropSupportsCustomInteract, 0 );
    _properties.setIntProperty(kOfxParamHostPropSupportsStringAnimation, 0 );
    // (keys held until the next key: MyCurve)
    _properties.setIntProperty(kOfxParamHostPropSupportsChoiceAnimation, 1 );
    _properties.setIntProperty(kOfxParamHostPropSupportsBooleanAnimation, 1 );
    _properties.setIntProperty(kOfxParamHostPropSupportsCustomAnimation, 0 );
    _properties.setIntProperty(kOfxParamHostPropMaxParameters, -1);
    _properties.setIntProperty(kOfxParamHostPropMaxPages, 0);
    _properties.setIntProperty(kOfxParamHostPropPageRowColumnCount, 0, 0 );
    _properties.setIntProperty(kOfxParamHostPropPageRowColumnCount, 0, 1 );
  }
  
  const char* profileName(Profile profile)
  {
    switch (profile) {
      case Profile::eOFX14: return "ofx14";
      case Profile::eOFX11: return "ofx11";
      case Profile::eDefault: break;
    }
    return "default";
  }

  void Host::restrictToOFX11()
  {
    _profile = Profile::eOFX11;
    // kOFX11HostProps, with VEGAS Pro 12's host description (README-hosts.txt): API version 1.1,
    // no tiles, no multi-resolution, no overlays, 8-bit and float depths only, a single clip PAR
    OFX::Host::Profiles::restrictToOFX11(_properties);
    // kOfxParamPropDefaultCoordinateSystem is OFX 1.2: as --no-normalised-defaults
    _normalisedDefaults = false;
  }

  void Host::removeSequentialRender(OFX::Host::Property::Set& props) const
  {
    // (as Resolve and Nuke: see restrictToOFX11())
    if (_profile == Profile::eOFX11) {
      props.removeProperty(kOfxImageEffectInstancePropSequentialRender);
    }
  }

  void Host::restrictToOFX14()
  {
    _profile = Profile::eOFX14;
    OFX::Host::Profiles::restrictToOFX14(_properties);
  }

  const void *Host::fetchSuite(const char *suiteName, int suiteVersion)
  {
    if (_profile != Profile::eDefault) {
      const OFX::Host::Profiles::SuiteVersion* suites =
        _profile == Profile::eOFX14 ? OFX::Host::Profiles::kOFX14Suites : OFX::Host::Profiles::kOFX11Suites;
      if (!OFX::Host::Profiles::hasSuite(suites, suiteName, suiteVersion)) {
        return NULL;
      }
    }
    return OFX::Host::ImageEffect::Host::fetchSuite(suiteName, suiteVersion);
  }

#if defined(OFX_EXTENSIONS_VEGAS) || defined(OFX_EXTENSIONS_NUKE)
  std::vector<View> Host::views() const
  {
    if (!_views.empty()) {
      return _views;
    }
    if (_profile != Profile::eDefault) {
      return {View{"main", ""}};
    }
    return {View{"left", "l"}, View{"right", "r"}};
  }
#endif

  OFX::Host::ImageEffect::Instance* Host::newInstance(void* /*clientData*/,
                                                      OFX::Host::ImageEffect::ImageEffectPlugin* plugin,
                                                      OFX::Host::ImageEffect::Descriptor& desc,
                                                      const std::string& context)
  {
    MyEffectInstance* instance = new MyEffectInstance(plugin, desc, context);
    removeSequentialRender(instance->getProps());
#if defined(OFX_EXTENSIONS_VEGAS) || defined(OFX_EXTENSIONS_NUKE)
    instance->setViews(views(), !_views.empty());
#endif
    if (_profile == Profile::eOFX11) {
      instance->setRefusePersistentMessages();
    }
#ifdef OFX_EXTENSIONS_NATRON
    instance->setTransformEdges(_transformEdges);
#endif
    return instance;
  }

  void Host::enableSetableFielding()
  {
    // "1 - which means a plugin is able to change the output clip's fielding in the
    // ::kOfxImageEffectActionGetClipPreferences action" (ofxImageEffect.h)
    _properties.setIntProperty(kOfxImageEffectPropSetableFielding, 1);
  }

#ifdef OFX_EXTENSIONS_NATRON
  void Host::setTransformEdges(int edges)
  {
    _transformEdges = edges;
    // "1 the host reads kNatronOfxImageEffectPropTransformEdges in the out args of
    // kFnOfxImageEffectActionGetTransform, folds the values of a chain of transforms, and sets the
    // folded value on the images it attaches a kFnOfxPropMatrix2D to" (ofxNatron.h): hostDemo only
    // does the last part, with an identity matrix
    _properties.setIntProperty(kNatronOfxImageEffectHostPropSupportsTransformEdges, 1);
  }

  void Host::enableStrChoice()
  {
    // "1 the host loads a Choice param saved in a project into a StrChoice param
    // (kOfxParamTypeStrChoice) of the same name, keeping its value and keyframes by option ID"
    // (ofxNatron.h): hostDemo loads no project, and sets the values by option ID (-s)
    _properties.setIntProperty(kNatronOfxParamHostPropRestoresChoiceAsStrChoice, 1);
    // "Indicates if the host supports animation of string choice params" (ofxParam.h, OFX 1.5): a
    // MyStrChoiceInstance that animates keeps keys, by option ID, held until the next key
    _properties.setIntProperty(kOfxParamHostPropSupportsStrChoiceAnimation, 1);
  }

  void Host::enableGPUOnlyInChain()
  {
    // "On the host descriptor, 1 means that the host applies this rule. Such a host has the property
    // on its effect descriptors and instances" (ofxNatron.h)
    _properties.setIntProperty(kNatronOfxImageEffectPropGPUOnlyInChain, 1);
  }
#endif
  
  /// Override this to create a descriptor, this makes the 'root' descriptor
  OFX::Host::ImageEffect::Descriptor *Host::makeDescriptor(OFX::Host::ImageEffect::ImageEffectPlugin* plugin)
  {
    OFX::Host::ImageEffect::Descriptor *desc = new OFX::Host::ImageEffect::Descriptor(plugin);
    removeSequentialRender(desc->getProps());
    return desc;
  }

  namespace {
    /// --no-normalised-defaults: a context descriptor (where the plug-in defines its params) whose
    /// params have no kOfxParamPropDefaultCoordinateSystem, as in a host without normalised defaults
    class NoNormalisedDefaultsDescriptor : public OFX::Host::ImageEffect::Descriptor
    {
    public:
      NoNormalisedDefaultsDescriptor(const OFX::Host::ImageEffect::Descriptor& rootContext,
                                     OFX::Host::ImageEffect::ImageEffectPlugin* plugin)
        : OFX::Host::ImageEffect::Descriptor(rootContext, plugin)
      {
      }

      virtual OFX::Host::Param::Descriptor* paramDefine(const char* paramType, const char* name)
      {
        OFX::Host::Param::Descriptor* desc = OFX::Host::ImageEffect::Descriptor::paramDefine(paramType, name);
        if (desc) {
          desc->getProperties().removeProperty(kOfxParamPropDefaultCoordinateSystem);
        }
        return desc;
      }
    };
  }

  /// used to construct a context description, rootContext is the main context
  OFX::Host::ImageEffect::Descriptor *Host::makeDescriptor(const OFX::Host::ImageEffect::Descriptor &rootContext, 
                                                           OFX::Host::ImageEffect::ImageEffectPlugin *plugin)
  {
    OFX::Host::ImageEffect::Descriptor *desc = _normalisedDefaults ?
      new OFX::Host::ImageEffect::Descriptor(rootContext, plugin) : new NoNormalisedDefaultsDescriptor(rootContext, plugin);
    removeSequentialRender(desc->getProps());
    return desc;
  }
  
  /// used to construct populate the cache
  OFX::Host::ImageEffect::Descriptor *Host::makeDescriptor(const std::string &bundlePath, 
                                                           OFX::Host::ImageEffect::ImageEffectPlugin *plugin)
  {
    OFX::Host::ImageEffect::Descriptor *desc = new OFX::Host::ImageEffect::Descriptor(bundlePath, plugin);
    removeSequentialRender(desc->getProps());
    return desc;
  }
  
  /// message
  OfxStatus Host::vmessage(const char* type,
                           const char* /*id*/,
                           const char* format,
                           va_list args)
  {
    bool isQuestion = false;
    const char *prefix = "Message : ";
    if (strcmp(type, kOfxMessageLog) == 0) {
      prefix = "Log : ";
    }
    else if(strcmp(type, kOfxMessageFatal) == 0 ||
            strcmp(type, kOfxMessageError) == 0) {
      prefix = "Error : ";
    }
    else if(strcmp(type, kOfxMessageQuestion) == 0)  {
      prefix = "Question : ";
      isQuestion = true;
    }
    
    // Just dump our message to stdout, should be done with a proper
    // UI in a full ap, and post a dialogue for yes/no questions.
    fputs(prefix, stdout);
    vprintf(format, args);
    printf("\n");

    if(isQuestion) {
      /// can't do this properly in our example, as we need to raise a dialogue to ask a question, so just return yes
      return kOfxStatReplyYes;      
    }
    else {
      return kOfxStatOK;
    }
  }

  OfxStatus Host::setPersistentMessage(const char* type,
                                       const char* id,
                                       const char* format,
                                       va_list args)
  {
    return vmessage(type, id, format, args);
  }

  OfxStatus Host::clearPersistentMessage()
  {
    return kOfxStatOK;
  }

#ifdef OFX_SUPPORTS_DIALOG
  // dialog
  /// @see OfxDialogSuite.requestDialog()
  OfxStatus Host::requestDialog(OfxImageEffectHandle instance, OfxPropertySetHandle inArgs, void *instanceData)
  {
    return kOfxStatFailed;
  }

  /// @see OfxDialogSuite.notifyRedrawPending()
  OfxStatus Host::notifyRedrawPending(OfxImageEffectHandle instance, OfxPropertySetHandle inArgs)
  {
    return kOfxStatReplyDefault;
  }
#endif
}
