// Copyright OpenFX and contributors to the OpenFX project.
// SPDX-License-Identifier: BSD-3-Clause
#ifndef HOST_DEMO_HOST_DESCRIPTOR_H
#define HOST_DEMO_HOST_DESCRIPTOR_H

#include <functional>
#include <utility>
#include <vector>

#include "hostDemoView.h"

namespace MyHost {

  /// the host profiles: the default one, --ofx14 and --ofx11
  enum class Profile { eDefault, eOFX14, eOFX11 };

  /// "default", "ofx14" or "ofx11" (the --report value, and the plug-in cache name suffix)
  const char* profileName(Profile profile);

  /// a host combines several things...
  ///    - a factory to create a new instance of your plugin
  ///      - it also gets to filter some calls during in the
  ///        API to check for validity and perform custom
  ///        operations (eg: add extra properties).
  ///    - it provides a description of the host application
  ///      which is passed back to the plugin.
  class Host : public OFX::Host::ImageEffect::Host
  {
  public:    
    Host();

    /// --ofx14: behave as a host that implements OFX 1.4 only. The host descriptor keeps only
    /// the OFX 1.4 host properties, fetchSuite() returns only the OFX 1.4 suites, and OfxSetHost
    /// is not called. Call it before the plug-in scan.
    void restrictToOFX14();

    /// --ofx11: behave as an OFX 1.1 host modelled on VEGAS Pro 12 (openfx-misc#66,
    /// openfx-misc's README-hosts.txt), with the quirks of other old hosts that the Support
    /// library must survive. Call it before the plug-in scan.
    /// - VEGAS Pro 12: the host descriptor keeps only the OFX 1.1 host properties, and
    ///   kOfxPropAPIVersion 1.1; no tiles, no multi-resolution, no overlays, 8-bit and float depths
    ///   only, a single clip PAR. fetchSuite() returns the OFX 1.1 suites but the interact suite,
    ///   plus the message suite V2. OfxSetHost is not called.
    /// - OFX 1.1: the double params have no kOfxParamPropDefaultCoordinateSystem (OFX 1.2), as
    ///   with disableNormalisedDefaults().
    /// - Resolve and Nuke: the plug-in descriptors have no kOfxImageEffectInstancePropSequentialRender
    ///   (README-hosts.txt); the instances don't have it either.
    /// - DaVinci Resolve and Fusion 2026: the persistent messages are refused
    ///   (https://github.com/creativevideotips/cvt-ltx-alpha-gen, src/ofx/src/plugin.cpp).
    void restrictToOFX11();

    /// --no-normalised-defaults: behave as a host that doesn't support normalised parameter
    /// defaults. The double param descriptors have no kOfxParamPropDefaultCoordinateSystem (a
    /// plug-in's set fails with kOfxStatErrUnknown), so their defaults are canonical. Call it
    /// before the plug-in scan.
    void disableNormalisedDefaults() { _normalisedDefaults = false; }

    /// --keep-components=output|inputs|all: behave as a host that doesn't honour the components
    /// a plug-in requests in kOfxImageEffectActionGetClipPreferences, for the output, the inputs
    /// (which then aren't remapped at all), or both (keepClipComponents()). Before the instance is
    /// created.
    void keepComponents(bool output, bool inputs)
    {
      _keepOutputComponents = output;
      _keepInputComponents = inputs;
    }

    /// keepComponents(): true for the clips whose requested components are ignored
    virtual bool keepClipComponents(const OFX::Host::ImageEffect::ClipInstance &clip) const
    {
      return clip.isOutput() ? _keepOutputComponents : _keepInputComponents;
    }

    /// the base class suites, or only the OFX 1.4 (1.1) ones with restrictToOFX14() (restrictToOFX11())
    virtual const void *fetchSuite(const char *suiteName, int suiteVersion);

    /// false with restrictToOFX14() or restrictToOFX11()
    virtual bool supportsOfxSetHost() const { return _profile == Profile::eDefault; }

#if defined(OFX_EXTENSIONS_VEGAS) || defined(OFX_EXTENSIONS_NUKE)
    /// the views rendered for each frame: those of setViews(), else two (a stereoscopic frame,
    /// "left" and "right"), or one ("main") with restrictToOFX14() or restrictToOFX11() (views are
    /// an extension)
    std::vector<View> views() const;

    /// --views: the views to render, each with its own colour in the default pattern
    void setViews(std::vector<View> views) { _views = std::move(views); }
#endif

#ifdef OFX_EXTENSIONS_NUKE
    /// --view-params: implement the view params of the Nuke extension (nuke/fnOfxExtensions.h),
    /// kFnOfxParamTypeViewChooser and kFnOfxParamTypeViewPair, as Integer and Integer2D params
    /// (MyEffectInstance::newParam()). Call it before the plug-in describes its contexts.
    void enableNukeViewParams() { _nukeViewParams = true; }

    /// false (the default: paramDefine returns kOfxStatErrUnknown for them), or true after
    /// enableNukeViewParams()
    virtual bool supportsNukeViewParams() const { return _nukeViewParams; }
#endif

    /// --setable-fielding, a test hook for the plug-ins that set the output fielding:
    /// kOfxImageEffectPropSetableFielding is 1, so that a plug-in may set it in getClipPreferences
    /// (a core OFX property: also with restrictToOFX14() and restrictToOFX11()). Call it before
    /// the plug-in scan.
    void enableSetableFielding();

#ifdef OFX_EXTENSIONS_NATRON
    /// --transform-edges=N, a test hook for the plug-ins that read the folded edge handling of
    /// transforms (ofxNatron.h): kNatronOfxImageEffectHostPropSupportsTransformEdges is 1, and
    /// every input image of an instance whose clip sets kFnOfxImageEffectCanTransform gets an
    /// identity kFnOfxPropMatrix2D and kNatronOfxImageEffectPropTransformEdges edges (0, 1 or 2).
    /// A real host folds transforms and their edge handling; hostDemo folds nothing: it never calls
    /// kFnOfxImageEffectActionGetTransform, and its own kFnOfxImageEffectCanTransform stays 0.
    /// Call it before the plug-in scan.
    void setTransformEdges(int edges);

    /// --strchoice, a test hook for the plug-ins' choice params identified by option ID (the
    /// Support library's defineChoiceParamByID()): kNatronOfxParamHostPropRestoresChoiceAsStrChoice
    /// and kOfxParamHostPropSupportsStrChoiceAnimation are 1, so that they are StrChoice params,
    /// which animate (MyStrChoiceInstance's keys). hostDemo loads no project. Call it before the
    /// plug-in scan.
    void enableStrChoice();

    /// --gpu-only-in-chain, a test hook for the plug-ins whose GPU render needs a host that applies
    /// the rule of kNatronOfxImageEffectPropGPUOnlyInChain (ofxNatron.h): it is 1 on the host
    /// descriptor, so that the effects have it and can set it. hostDemo has no chain to apply the
    /// rule to: with --gpu=MODE the user chose the GPU API of its one effect, for which a host
    /// ignores the value, and without it every render is on the CPU. Call it before the plug-in
    /// cache is read.
    void enableGPUOnlyInChain();

    /// kOfxParamPropChoiceEnum on Choice params (a Natron extension); false with restrictToOFX14()
    /// or restrictToOFX11(), as in an OFX 1.4 or 1.1 host
    virtual bool supportsChoiceParamEnum() const { return _profile == Profile::eDefault; }

    /// kOfxImageClipPropFormat on clips (a Natron extension); false with restrictToOFX14() or
    /// restrictToOFX11(), as in an OFX 1.4 or 1.1 host
    virtual bool supportsClipFormat() const { return _profile == Profile::eDefault; }
#endif

    /// true if the environment variable OFX_HOSTDEMO_KEEP_LOADED is 1: the scanned plug-ins stay
    /// loaded (one kOfxActionLoad and kOfxActionDescribe), instead of being unloaded after the
    /// scan and loaded again at their first use (for the checks of both behaviours)
    virtual bool keepPluginsLoadedAfterScan() const { return _keepLoaded; }

    /// kOfxParamPropColourManagement on RGB and RGBA params (a test-host hook: hostDemo doesn't
    /// convert colours); false with restrictToOFX14() or restrictToOFX11()
    virtual bool supportsParamColourManagement() const { return _profile == Profile::eDefault; }

    /// Create a new instance of an image effect plug-in.
    ///
    /// It is called by ImageEffectPlugin::createInstance which the
    /// client code calls when it wants to make a new instance.
    /// 
    ///   \arg clientData - the clientData passed into the ImageEffectPlugin::createInstance
    ///   \arg plugin - the plugin being created
    ///   \arg desc - the descriptor for that plugin
    ///   \arg context - the context to be created in
    virtual OFX::Host::ImageEffect::Instance* newInstance(void* clientData,
                                                          OFX::Host::ImageEffect::ImageEffectPlugin* plugin,
                                                          OFX::Host::ImageEffect::Descriptor& desc,
                                                          const std::string& context);

    /// Override this to create a descriptor, this makes the 'root' descriptor
    virtual OFX::Host::ImageEffect::Descriptor *makeDescriptor(OFX::Host::ImageEffect::ImageEffectPlugin* plugin);

    /// used to construct a context description, rootContext is the main context
    virtual OFX::Host::ImageEffect::Descriptor *makeDescriptor(const OFX::Host::ImageEffect::Descriptor &rootContext, 
                                                               OFX::Host::ImageEffect::ImageEffectPlugin *plug);        

    /// used to construct populate the cache
    virtual OFX::Host::ImageEffect::Descriptor *makeDescriptor(const std::string &bundlePath, 
                                                               OFX::Host::ImageEffect::ImageEffectPlugin *plug);

    /// vmessage
    virtual OfxStatus vmessage(const char* type,
                               const char* id,
                               const char* format,
                               va_list args);

    /// vmessage
    virtual OfxStatus setPersistentMessage(const char* type,
                                           const char* id,
                                           const char* format,
                                           va_list args);
    /// vmessage
    virtual OfxStatus clearPersistentMessage();

#ifdef OFX_SUPPORTS_DIALOG
    /// @see OfxDialogSuiteV.requestDialog()
    virtual OfxStatus requestDialog(OfxImageEffectHandle instance, OfxPropertySetHandle inArgs, void *instanceData);

    /// @see OfxDialogSuiteV.notifyRedrawPending()
    virtual OfxStatus notifyRedrawPending(OfxImageEffectHandle instance, OfxPropertySetHandle inArgs);
#endif

    /// --gpu=opencl: the OpenCL program suite (OfxOpenCLProgramSuiteV1), compiled by compile
    /// (OpenCL::Device::compileProgram() for the render's queue); none if compile is empty (the
    /// default). Before the plug-in scan.
    typedef std::function<OfxStatus(const char *source, int fOptional, void *result)> OpenCLProgramCompiler;
    void setOpenCLProgramCompiler(OpenCLProgramCompiler compile) { _compileOpenCLProgram = std::move(compile); }
    /// the OpenCL program suite, with setOpenCLProgramCompiler()
    virtual bool supportsOpenCLProgramSuite() const { return static_cast<bool>(_compileOpenCLProgram); }
    virtual OfxStatus compileOpenCLProgram(const char *pszProgramSource, int fOptional, void *pResult)
    {
      return _compileOpenCLProgram ? _compileOpenCLProgram(pszProgramSource, fOptional, pResult) : kOfxStatErrUnsupported;
    }

#ifdef OFX_SUPPORTS_OPENGLRENDER
    /// @see OfxImageEffectOpenGLRenderSuiteV1.flushResources()
    /// "kOfxStatReplyDefault - nothing the host could do.." (flushResources, ofxGPURender.h): hostDemo
    /// has one OpenGL context, which the calling render uses, and keeps no other GPU resource (a
    /// host with a pool of contexts returns OpenGL::flushResources(pool), ofxhOpenGLContext.h)
    virtual OfxStatus flushOpenGLResources() const { return kOfxStatReplyDefault; };
#endif
  private:
    /// restrictToOFX11(): remove kOfxImageEffectInstancePropSequentialRender from a plug-in
    /// descriptor or instance
    void removeSequentialRender(OFX::Host::Property::Set& props) const;

    Profile _profile; ///< restrictToOFX14(), restrictToOFX11()
    bool _keepLoaded; ///< OFX_HOSTDEMO_KEEP_LOADED=1
    bool _normalisedDefaults; ///< false after disableNormalisedDefaults()
    bool _keepOutputComponents = false; ///< keepComponents()
    bool _keepInputComponents = false;  ///< keepComponents()
    OpenCLProgramCompiler _compileOpenCLProgram; ///< setOpenCLProgramCompiler()
    std::vector<View> _views; ///< setViews() (empty: the default views)
#ifdef OFX_EXTENSIONS_NUKE
    bool _nukeViewParams = false; ///< enableNukeViewParams()
#endif
#ifdef OFX_EXTENSIONS_NATRON
    int _transformEdges = -1; ///< setTransformEdges() (-1: none)
#endif
  };

  // my ofx host object
  extern Host gOfxHost;

}

#endif // HOST_DEMO_HOST_DESCRIPTOR_H
