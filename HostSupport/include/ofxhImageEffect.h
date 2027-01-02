
// Copyright OpenFX and contributors to the OpenFX project.
// SPDX-License-Identifier: BSD-3-Clause

#ifndef OFX_IMAGE_EFFECT_H
#define OFX_IMAGE_EFFECT_H

#include "ofxCore.h"
#include "ofxImageEffect.h"

#include "ofxhHost.h"
#include "ofxhClip.h"
#include "ofxhProgress.h"
#include "ofxhTimeLine.h"
#include "ofxhParam.h"
#include "ofxhMemory.h"
#include "ofxhInteract.h"

#include <thread>
#ifdef OFX_EXTENSIONS_NATRON
#include "ofxNatron.h"
#endif

#ifdef _MSC_VER
//Use visual studio extension
#define __PRETTY_FUNCTION__ __FUNCSIG__
#endif

namespace OFX {

  namespace Host {

    // forward declare    
    class Plugin;

    namespace Memory {
      class Instance;
    }

    namespace ImageEffect {

      // forward declare
      class ImageEffectPlugin;
      class OverlayInstance;
      class Instance;
      class Descriptor;

      /// An image effect host, passed to the setHost function of all image effect plugins
      class Host : public OFX::Host::Host {
      public :
        Host();

        /// fetch a suite
        virtual const void *fetchSuite(const char *suiteName, int suiteVersion);

        /// Create a new instance of an image effect plug-in.
        ///
        /// It is called by ImageEffectPlugin::createInstance which the
        /// client code calls when it wants to make a new instance.
        /// 
        ///   \arg clientData - the clientData passed into the ImageEffectPlugin::createInstance
        ///   \arg plugin - the plugin being created
        ///   \arg desc - the descriptor for that plugin
        ///   \arg context - the context to be created in
        virtual Instance* newInstance(void* clientData,
                                      ImageEffectPlugin* plugin,
                                      Descriptor& desc,
                                      const std::string& context) = 0;

        /// Function called as each plugin binary is found and loaded from disk
        /// or when it is unloaded.
        ///
        /// The scan of a plug-in (ImageEffect::PluginCache::loadFromPlugin()) calls it with
        /// loading=true before it sends kOfxActionLoad and kOfxActionDescribe (and by default
        /// kOfxActionUnload, see Host::keepPluginsLoadedAfterScan()) to the plug-in, so a host can
        /// tell which plug-in it is describing. It is called with loading=false when the plug-in is
        /// deleted (PluginCache::clearPluginCache()), before the plug-in gets its kOfxActionUnload
        /// (if it is loaded). It is not called around the kOfxActionUnload that follows the scan,
        /// nor when the first use of a plug-in (ImageEffectPlugin::getPluginHandle()) loads it.
        ///
        /// Use this in any dialogue etc... showing progress
        /// \arg loading - whether this plugin is loading or unloading
        /// \arg id - the plugin ID
        /// \arg versionMajor - the plugin major version number
        /// \arg versionMinor - the plugin minor version number
        virtual void loadingStatus(bool loading, const std::string &id, int versionMajor, int versionMinor);
        
        /// Override this to filter out plugins which the host can't support for whatever reason.
        /// The plug-in scan calls it only for the plug-ins that canRenderOnHost() accepts.
        ///
        ///   \arg plugin - the plugin to examine
        ///   \arg reason - set this to report the reason the plugin was not loaded
        virtual bool pluginSupported(ImageEffectPlugin *plugin, std::string &reason) const;

        /// Override this to create a descriptor, this makes the 'root' descriptor
        virtual Descriptor *makeDescriptor(ImageEffectPlugin* plugin) = 0;

        /// used to construct a context description, rootContext is the main context
        virtual Descriptor *makeDescriptor(const Descriptor &rootContext, ImageEffectPlugin *plug) = 0;        

        /// used to construct populate the cache
        virtual Descriptor *makeDescriptor(const std::string &bundlePath, ImageEffectPlugin *plug) = 0;

        /// Override this to initialise an image effect descriptor after it has been
        /// created.
        virtual void initDescriptor(Descriptor* desc);

        /// Override this and return true if the host implements the OFX 1.5 DrawSuite, i.e.
        /// if its overlay interacts (Interact::Instance) override the draw*() hooks.
        /// Then fetchSuite(kOfxDrawSuite, 1) succeeds, and overlays registered with
        /// kOfxImageEffectPluginPropOverlayInteractV2 are used. Default: false.
        virtual bool supportsDrawSuite() const;

        /// Override this and return true if the host implements kOfxParamPropColourManagement
        /// (next OFX release, after 1.5.1) on RGB and RGBA params, i.e. if it converts the
        /// kOfxParamColourManagementManaged (ACES2065-1) and kOfxParamColourManagementSRGB values
        /// for its swatches and colour pickers, stores them as such in its projects, and converts
        /// the values of legacy projects. Then RGB and RGBA param descriptors have the property
        /// (default kOfxParamColourManagementNone, all three values accepted, read-only for the
        /// plug-in on instances). Default: false: the property is absent, a plug-in's set fails
        /// (kOfxStatErrUnknown), and the plug-in falls back to None ("A host that does not
        /// implement it will fail the set"). Asked when each RGB or RGBA param is described.
        virtual bool supportsParamColourManagement() const;

#ifdef OFX_EXTENSIONS_NUKE
        /// Override this and return true if the host implements the view params of the Nuke
        /// extension (nuke/fnOfxExtensions.h): kFnOfxParamTypeViewChooser, a "1D int param" whose
        /// value is a view, and kFnOfxParamTypeViewPair, a "2D int param" whose values are two views.
        /// Then paramDefine accepts them, with the properties of an Integer and an Integer2D param,
        /// and the host's newParam() must make a Param::IntegerInstance for a view chooser and a
        /// Param::Integer2DInstance for a view pair. Default: false: paramDefine returns
        /// kOfxStatErrUnknown for them ("if the type is unknown", ofxParam.h), as for any other type
        /// the host doesn't have, and plug-ins fall back to other params. Asked at each paramDefine.
        virtual bool supportsNukeViewParams() const;
#endif

#ifdef OFX_EXTENSIONS_NATRON
        /// Override this and return false to behave as a host without the Natron extension that
        /// gives Choice params (kOfxParamTypeChoice) a kOfxParamPropChoiceEnum (ofxParam.h), as an
        /// OFX 1.4 host: OFX 1.5 defines the property for StrChoice params only, which always have
        /// it. Then the Choice param descriptors and instances don't have it, and plug-ins fall back
        /// to the option labels. Default: true. Asked when each Choice param is described.
        virtual bool supportsChoiceParamEnum() const;

        /// Override this and return false to behave as a host without the Natron extension
        /// kOfxImageClipPropFormat (ofxNatron.h), as an OFX 1.4 host (OFX 1.5 has no clip format).
        /// Then the clip instances and the out args of kOfxImageEffectActionGetClipPreferences don't
        /// have it, and plug-ins fall back to the project size. Default: true. Asked when each clip
        /// instance is created and at each clip preferences action.
        virtual bool supportsClipFormat() const;
#endif

        /// Override this and return true if the host draws overlays with OpenGL (it makes an
        /// OpenGL context current around kOfxInteractActionDraw) and prefers that to the
        /// DrawSuite. Then, when a plug-in sets both kOfxImageEffectPluginPropOverlayInteractV1
        /// and kOfxImageEffectPluginPropOverlayInteractV2, the V1 (OpenGL) entry is used, since
        /// OpenGL can draw more than the DrawSuite; plug-ins that only set V2 still get V2. The
        /// spec does not say which entry a host calls when both are set; it only says how each
        /// one draws (ofxInteract.h, kOfxInteractActionDraw: "If this is called via
        /// kOfxImageEffectPluginPropOverlayInteractV2, drawing MUST use DrawSuite. If this is
        /// called via kOfxImageEffectPluginPropOverlayInteractV1, drawing SHOULD use OpenGL.").
        /// The ofxInteracts.rst sentence "If the plugin requests OverlayInteractV2 and the host
        /// supports it, then the plugin *must* do all drawing with the DrawSuite" is about how
        /// the V2 entry draws when the host calls it, not about which entry the host picks.
        /// A host that returns true must make an OpenGL context current around every V1 draw
        /// (the kOfxInteractActionDraw precondition "the openGL context for this interact has
        /// been set"): plug-ins with their own V1 drawing code call OpenGL there.
        /// Only meaningful if supportsDrawSuite() is true. It must return the same value for
        /// the whole session (the choice is made when an overlay descriptor is described).
        /// Default: false (V2 when both are set).
        virtual bool preferOverlayInteractV1() const;

        /// Override this and return true to ignore the components that the plug-in requests for
        /// this clip in kOfxImageEffectActionGetClipPreferences (a test-host hook: it simulates a
        /// host that doesn't honour them). The output then keeps the default components that
        /// Instance::setDefaultClipPreferences() chose. An input gets the components of its source
        /// (ClipInstance::getUnmappedComponents(), as the clip supports them): no remap, neither the
        /// plug-in's request nor the default one of an optional input (to the most chromatic
        /// components of the connected inputs) or of a transition's SourceFrom and SourceTo (to
        /// their union). The clip's kOfxImageClipPropComponents reports
        /// them. Default: false (the requests are applied).
        virtual bool keepClipComponents(const ClipInstance &clip) const;

#ifdef OFX_SUPPORTS_MULTITHREAD
        // these functions must be implemented if the host supports OfxMultiThreadSuiteV1
        // all the following functions are described in ofxMultiThread.h
        //

        /// @see OfxMultiThreadSuiteV1.multiThread()
        virtual OfxStatus multiThread(OfxThreadFunctionV1 func,unsigned int nThreads, void *customArg) = 0;
          
        /// @see OfxMultiThreadSuiteV1.multiThreadNumCPUS()
        virtual OfxStatus multiThreadNumCPUS(unsigned int *nCPUs) const = 0;

        /// @see OfxMultiThreadSuiteV1.multiThreadIndex()
        virtual OfxStatus multiThreadIndex(unsigned int *threadIndex) const = 0;
          
        /// @see OfxMultiThreadSuiteV1.multiThreadIsSpawnedThread()
        virtual int multiThreadIsSpawnedThread() const = 0;
          
        /// @see OfxMultiThreadSuiteV1.mutexCreate()
        virtual OfxStatus mutexCreate(OfxMutexHandle *mutex, int lockCount) = 0;
          
        /// @see OfxMultiThreadSuiteV1.mutexDestroy()
        virtual OfxStatus mutexDestroy(const OfxMutexHandle mutex) = 0;

        /// @see OfxMultiThreadSuiteV1.mutexLock()
        virtual OfxStatus mutexLock(const OfxMutexHandle mutex) = 0;
          
        /// @see OfxMultiThreadSuiteV1.mutexUnLock()
        virtual OfxStatus mutexUnLock(const OfxMutexHandle mutex) = 0;
          
        /// @see OfxMultiThreadSuiteV1.mutexTryLock()
        virtual OfxStatus mutexTryLock(const OfxMutexHandle mutex) = 0;
#endif // OFX_SUPPORTS_MULTITHREAD

#ifdef OFX_SUPPORTS_DIALOG
        // dialog suite
        // In OfxDialogSuiteV1, only the host can figure out which effect instance triggered
        // that request.

        /// @see OfxDialogSuite.requestDialog()
        virtual OfxStatus requestDialog(OfxImageEffectHandle instance, OfxPropertySetHandle inArgs, void *instanceData) = 0;

        /// @see OfxDialogSuite.notifyRedrawPending()
        virtual OfxStatus notifyRedrawPending(OfxImageEffectHandle instance, OfxPropertySetHandle inArgs) = 0;
#endif

#     ifdef OFX_SUPPORTS_OPENGLRENDER
        /// @see OfxImageEffectOpenGLRenderSuiteV1.flushResources()
        virtual OfxStatus flushOpenGLResources() const = 0;
#     endif

        /// override this to use your own memory instance - must inherrit from memory::instance
        virtual Memory::Instance* newMemoryInstance(size_t nBytes);

        // return an memory::instance calls makeMemoryInstance that can be overriden
        Memory::Instance* imageMemoryAlloc(size_t nBytes);

        /// OFX 1.5 OpenCL program suite (OfxOpenCLProgramSuiteV1, ofxGPURender.h), an optional
        /// suite "the host can provide for building OpenCL programs for the plug-in".
        /// Override to return true if the host implements compileOpenCLProgram(); otherwise
        /// (the default) fetchSuite(kOfxOpenCLProgramSuite, 1) returns NULL.
        virtual bool supportsOpenCLProgramSuite() const;

        /// @see OfxOpenCLProgramSuiteV1.compileProgram(): compile pszProgramSource and store the
        /// cl_program in *(cl_program*)pResult. If fOptional is non-zero, the host may skip
        /// compiling on this call. Only called if supportsOpenCLProgramSuite() returns true.
        /// The default returns kOfxStatErrUnsupported.
        virtual OfxStatus compileOpenCLProgram(const char *pszProgramSource, int fOptional, void *pResult);
      };

      /// our global host object, set when the plugin cache is created
      extern Host *gImageEffectHost;

#ifndef OFX_SUPPORTS_MULTITHREAD
      /// The thread count of HostSupport's own multi-thread suite (OfxMultiThreadSuiteV1, without
      /// OFX_SUPPORTS_MULTITHREAD): multiThreadNumCPUs() reports it, and multiThread(func, nThreads)
      /// runs func on min(nThreads, it) threads: the calling thread (index 0) and new threads.
      /// During a GPU render on the calling thread (a GPURenderScope other than CPU, or one of the
      /// render actions with OpenGL: BeginSequenceRender, Render, EndSequenceRender), the suite
      /// reports 1 and runs func on the calling thread only: the plug-in's threads would have no
      /// GPU context or render scope.
      /// Default 1, the suite of a single-threaded host. 0 is taken as 1, and a count above
      /// kMaxNumThreads as kMaxNumThreads (multiThread() needs memory for each thread before it
      /// starts any: a huge count would exhaust it; "This value may be less than the actual
      /// number of CPUs on a machine", ofxMultiThread.h). Process-wide; a call
      /// during a render may or may not apply to it. The new threads have the stack size of
      /// Natron's render threads: 8 MB, or the platform's default for new threads if it is larger
      /// (on Linux, `ulimit -s`). Thread 0 runs on the calling thread's stack (a host's main
      /// thread: on Windows, link the host with an 8 MB stack reserve, as Natron.exe and hostDemo).
      void setNumThreads(unsigned int n);
      unsigned int getNumThreads();

      /// the largest thread count of setNumThreads()
      constexpr unsigned int kMaxNumThreads = 1024;
#endif

      /// does the host application pass the keyboard modifiers (proposed for OFX 1.6)? true if
      /// kOfxInteractHostPropSupportsKeyModifiers is 1 on gImageEffectHost. Then
      /// kOfxInteractPropKeyModifiers is declared in the inArgs of the actions of the interacts
      /// whose Interact::Instance::supportsKeyModifiers() returns true, see there.
      bool hostSupportsKeyModifiers();

      /// does gImageEffectHost offer the action argument prop? A host passes only the arguments of
      /// the features it offers: an OFX 1.4 host (hostDemo --ofx14, ofxh's profile "ofx14") passes
      /// none of the extensions and of OFX 1.5 (but kOfxInteractPropDrawContext, see below), an OFX
      /// 1.1 host (--ofx11, "ofx11") none of OFX 1.2 to 1.4 either. True for another prop, and
      /// without gImageEffectHost. The arguments, and what the host offers for them:
      /// - Nuke views and planes (kFnOfxImageEffectPropView, kOfxImageEffectPropRenderPlanes,
      ///   kOfxImageEffectPropIdentityPlane): fetchSuite(kFnOfxImageEffectPlaneSuite, 2);
      /// - Vegas views and render quality (kOfxImageEffectPropRenderView,
      ///   kOfxImageEffectPropViewsToRender, kOfxImageEffectPropRenderQuality):
      ///   fetchSuite(kOfxVegasStereoscopicImageEffectSuite, 1), which stands for the whole Vegas
      ///   extension;
      /// - the others: the host descriptor has a property, whatever its value:
      ///   - Natron's OpenGL context data (kNatronOfxImageEffectPropOpenGLContextData) and interact
      ///     arguments (kNatronOfxPropPickerColour, kOfxInteractPropScreenPixelRatio,
      ///     kNatronOfxInteractPropDrawSuiteShadows): kNatronOfxHostIsNatron (the Natron
      ///     extension's host properties);
      ///   - Natron's kNatronOfxImageEffectPropTransformEdges:
      ///     kNatronOfxImageEffectHostPropSupportsTransformEdges (the host application decides
      ///     whether it reads the plug-in's);
      ///   - the OFX 1.5 GPU render arguments: their API's render support property
      ///     (kOfxImageEffectPropOpenCLEnabled and kOfxImageEffectPropOpenCLCommandQueue:
      ///     kOfxImageEffectPropOpenCLRenderSupported; kOfxImageEffectPropCudaEnabled:
      ///     kOfxImageEffectPropCudaRenderSupported; kOfxImageEffectPropCudaStream:
      ///     kOfxImageEffectPropCudaStreamSupported; kOfxImageEffectPropMetalEnabled and
      ///     kOfxImageEffectPropMetalCommandQueue: kOfxImageEffectPropMetalRenderSupported;
      ///     kOfxImageEffectPropMetalTextureEnabled: kOfxImageEffectPropMetalTextureSupported);
      ///   - kOfxImageEffectPropThumbnailRender and kOfxImageEffectPropNoSpatialAwareness (OFX
      ///     1.5.1): kOfxImageEffectPropCPURenderSupported (OFX 1.5.1);
      ///   - kOfxImageEffectPropSequentialRenderStatus and
      ///     kOfxImageEffectPropInteractiveRenderStatus (OFX 1.2):
      ///     kOfxImageEffectInstancePropSequentialRender; kOfxImageEffectPropOpenGLEnabled (OFX
      ///     1.3): kOfxImageEffectPropOpenGLRenderSupported; kOfxImageEffectPropRenderQualityDraft
      ///     (OFX 1.4): the host's kOfxImageEffectPropRenderQualityDraft.
      /// kOfxImageEffectPropBehaviourWhenUnlicensed is passed only by a host application that
      /// sets it (Instance::getBehaviourWhenUnlicensed()). kOfxInteractPropDrawContext (OFX 1.5)
      /// stays: plug-ins read it only with the DrawSuite, which an OFX 1.4 host doesn't offer.
      bool hostOffersActionArg(const char *prop);

      /// remove from args (an action's inArgs or outArgs) the props that gImageEffectHost doesn't
      /// offer (hostOffersActionArg()): Instance::mainEntry() does it in
      /// every action of an image effect instance, and Interact::Instance in its arguments
      void removeUnofferedActionArgs(Property::Set &args);

#ifdef OFX_EXTENSIONS_NATRON
      /// the values of kNatronOfxImageEffectPropGPUPreference (ofxNatron.h), a plug-in's advice on
      /// where to render an effect that can render on the CPU and on the GPU
      enum class GPUPreference {
        Alone = 0,    ///< the GPU is worth it even for this effect alone, or no advice
        InChain = 1,  ///< the GPU is worth it only when copies are saved, next to effects that render there
        CPU = 2       ///< the CPU is faster, even there
      };
#endif

      ////////////////////////////////////////////////////////////////////////////////
      /// base class to both effect descriptors and instances
      class Base : public HandleMagic<0x0fe1385e> {
      protected:
        Property::Set   _properties;

      public:
        Base(const Property::Set &set);
        Base(const Property::PropSpec * propSpec);
        virtual ~Base();

        /// obtain a handle on this for passing to the C api
        OfxImageEffectHandle getHandle() const;

        /// get the properties set
        Property::Set &getProps();

        /// get the properties set, const version
        const Property::Set &getProps() const;

        /// short label of the effect: kOfxPropShortLabel, else its label (getLabel())
        const std::string &getShortLabel() const;
        
        /// label of the effect: kOfxPropLabel, else its name (kOfxPropName)
        const std::string &getLabel() const;
        
        /// long label of the effect: kOfxPropLongLabel, else its label (getLabel())
        const std::string &getLongLabel() const;

        /// is the given context supported
        bool isContextSupported(const std::string &s) const;

        /// what is the name of the group the plug-in belongs to
        const std::string &getPluginGrouping() const;

        /// is the effect single instance
        bool isSingleInstance() const;

        /// what is the thread safety on this effect
        const std::string &getRenderThreadSafety() const;

        /// should the host attempt to managed multi-threaded rendering if it can
        /// via tiling or some such
        bool getHostFrameThreading() const;

        /// get the overlay interact main entry if it exists.
        ///
        /// This is the kOfxImageEffectPluginPropOverlayInteractV2 entry if the plug-in set
        /// one and the host supports the DrawSuite (Host::supportsDrawSuite()), unless the
        /// plug-in also set a V1 entry and the host prefers it (Host::preferOverlayInteractV1());
        /// else the kOfxImageEffectPluginPropOverlayInteractV1 entry. When the V2 entry is
        /// called, "the plugin *must* do all drawing with the DrawSuite, not OpenGL"
        /// (Documentation/sources/Reference/ofxInteracts.rst).
        OfxPluginEntryPoint *getOverlayInteractMainEntry() const;

        /// the kOfxImageEffectPluginPropOverlayInteractV1 entry (OpenGL drawing), or NULL
        OfxPluginEntryPoint *getOverlayInteractV1MainEntry() const;

        /// the kOfxImageEffectPluginPropOverlayInteractV2 entry (DrawSuite drawing), or NULL
        OfxPluginEntryPoint *getOverlayInteractV2MainEntry() const;

        /// true if getOverlayInteractMainEntry() returns the V2 entry, i.e. the overlay
        /// draws with the DrawSuite (the host must not expect OpenGL calls from it)
        bool isOverlayInteractV2() const;

        /// does the effect support images of differing sizes
        bool supportsMultiResolution() const;

        /// does the effect support tiled rendering
        bool supportsTiles() const;

        /// does this effect need random temporal access
        bool temporalAccess() const;

        /// is the given RGBA/A pixel depth supported by the effect
        bool isPixelDepthSupported(const std::string &s) const;

#ifdef OFX_SUPPORTS_OPENGLRENDER
        /// is the given RGBA/A OpenGL pixel depth supported by the effect
        bool isOpenGLPixelDepthSupported(const std::string &s) const;
#endif
        /// when field rendering, does the effect need to be called
        /// twice to render a frame in all circumstances (with different fields)
        bool fieldRenderTwiceAlways() const;
        
        /// does the effect support multiple clip depths
        bool supportsMultipleClipDepths() const;
        
        /// does the effect support multiple clip pixel aspect ratios
        bool supportsMultipleClipPARs() const;
        
        /// does changing the named param re-tigger a clip preferences action
        bool isClipPreferencesSlaveParam(const std::string &s) const;

        /// does the effect require sequential render
        bool requiresSequentialRender() const;
        
        /// does the effect prefer sequential render
        bool prefersSequentialRender() const;
        
        /// does the effect support render quality
        bool supportsRenderQuality() const;

#ifdef OFX_EXTENSIONS_NUKE
        /// does this effect handle transform effects
        bool canTransform() const;
      
        /// Indicates that a host or plugin can fetch more than a type of image from a clip
        bool isMultiPlanar() const;
        
#ifdef OFX_EXTENSIONS_NATRON
        ///Indicates that the plug-in would like to have a mask automatically handled by the host if possible
        bool isHostMaskingEnabled() const;
          
        ///Indicates that the plug-in would like to have a "Mix" parameter handled by the host if possible
        bool isHostMixingEnabled() const;
#endif
        
        enum OfxPassThroughLevelEnum {
            ePassThroughLevelEnumBlockAllNonRenderedPlanes = 0,
            ePassThroughLevelEnumPassThroughAllNonRenderedPlanes,
            ePassThroughLevelEnumRenderAllRequestedPlanes,
        };
          
        /// If true, the plug-in is asking to pass-through all non rendered planes in output, otherwise they should be blocked and non
        /// accessible from below
        OfxPassThroughLevelEnum getPassThroughForNonRenderedPlanes() const;
          
        /// Indicates to the host that the plugin is view aware, in which case it will have to use the view calls
        bool isViewAware() const;
          
        /// Indicates to the host that a view aware plugin produces the same image independent of the view being rendered
        int getViewInvariance() const;
#endif

        /// is this plug-in obsolete (kOfxImageEffectPluginPropObsolete, next OFX release, after 1.5.1):
        /// hidden from new use, still loaded by existing projects. Made obsolete by another version
        /// of the same plug-in in the bundle or, in this fork (which relaxes upstream's rule that one
        /// version must not be obsolete), superseded by another plug-in or by a host-internal node.
        bool isObsolete() const;

#ifdef OFX_EXTENSIONS_NATRON
        /// The plug-in's advice on where to render this effect, if it can render on the CPU and on
        /// the GPU (kNatronOfxImageEffectPropGPUPreference, ofxNatron.h): the host application
        /// chooses. An application that uses it says so by setting this property to 1 on its host
        /// descriptor (Host::getProperties()), before PluginCache::readCache() and
        /// scanPluginFiles(), which make the effect descriptors; only then do the descriptors and
        /// instances have it, and it is Alone otherwise, as for a value that ofxNatron.h doesn't
        /// have. An application that starts or stops doing so must change its plug-in cache version
        /// (PluginCache::setCacheVersion()): the cache keeps what the plug-ins described.
        GPUPreference getGPUPreference() const;

        // Is the plug-in description string encoded in markdown instead of plain-text ?
        bool isPluginDescriptionInMarkdown() const;

        struct PluginShortcut
        {
          std::string shortcutID;
          int symbol;
          bool hasCtrlModifier;
          bool hasAltModifier;
          bool hasShiftModifier;
          bool hasMetaModifier;
          bool hasKeypadModifier;
        };

        // Get the default shortcuts defined for in viewport parameters
        void getPluginDefaultShortcuts(std::list<PluginShortcut>* shortcuts) const;

        // Get a list of the parameters name that are to be displayed in the viewport
        void getInViewportParametersName(std::list<std::string>* parameterNames) const;

        // Update the selection rectangle property
        void setSelectionRectangleState(double x1, double y1, double x2, double y2);
#endif
      };

      /// an image effect plugin descriptor
      class Descriptor 
        : public Base
        , public Param::SetDescriptor {
      private :
        // private CC
        Descriptor(const Descriptor &other)
          : Base(other._properties)
          , Param::SetDescriptor()
          , _plugin(other._plugin)
          , _labelHook(_properties)
        {
          linkLabels();
        }

        /// the short and long labels follow the label (ofxCore.h, kOfxPropLabel: "Note that
        /// resetting this will also reset ::kOfxPropShortLabel and ::kOfxPropLongLabel")
        void linkLabels();

      protected:
        Plugin                                 *_plugin;       ///< the plugin I belong to
        Property::LinkedPropertiesHook          _labelHook;    ///< see linkLabels()
        std::map<std::string, ClipDescriptor*>  _clips;        ///< clips descriptors by name
        std::vector<ClipDescriptor*>            _clipsByOrder; ///< clip descriptors in order of declaration
        mutable Interact::Descriptor            _overlayDescriptor; ///< descriptor to use for overlays, it has delayed description

      public:
        /// used to construct the global description
        Descriptor(Plugin *plug);        
        
        /// used to construct a context description, 'other' is the main context
        Descriptor(const Descriptor &rootContext, Plugin *plug);        
        
        /// used to construct populate the cache
        Descriptor(const std::string &bundlePath, Plugin *plug);

        /// dtor
        virtual ~Descriptor();

        /// implemented for Param::SetDescriptor
        virtual Property::Set &getParamSetProps();

        /// get the plugin I belong to
        Plugin *getPlugin() const {return _plugin;}

        /// create a new clip and add this to the clip map
        virtual ClipDescriptor *defineClip(const std::string &name);

        /// get the clips
        const std::map<std::string, ClipDescriptor*> &getClips() const;

        /// add a new clip
        void addClip(const std::string &name, ClipDescriptor *clip);

        /// get the clips in order of construction
        const std::vector<ClipDescriptor*> &getClipsByOrder() const
        {
          return _clipsByOrder;
        }

        /// Get the interact description, this will also call describe on the interact
        /// This will return NULL if there is not main entry point or if the description failed
        /// otherwise it will return the described overlay
        Interact::Descriptor &getOverlayDescriptor(int bitDepthPerComponent = 8, bool hasAlpha = false);

        /// Reset the overlay descriptor (getOverlayDescriptor()) to its undescribed state, e.g. when
        /// the plug-in is unloaded: it is described again, with the current entry point, at the
        /// next getOverlayDescriptor()
        void resetOverlayDescriptor() { _overlayDescriptor.reset(); }
      };      

      /// a map used to specify needed frame ranges on set of clips
      typedef std::map<ClipInstance *, std::vector<OfxRangeD> > RangeMap;

#ifdef OFX_EXTENSIONS_NUKE
      /// a map used to indicate needed frame/views ranges for all input clips
      typedef std::map<ClipInstance*, std::map<int, std::vector<OfxRangeD> > > ViewsRangeMap;
        
      /// a map used to specify clip components on clips
      typedef std::map<ClipInstance*,std::list<std::string> > ComponentsMap;
#endif

      /// OFX 1.5.1 thumbnail renders (kOfxImageEffectPropThumbnailRender).
      ///
      /// kOfxImageEffectPropThumbnailRender ("true"/"false") is in the inArgs of
      /// actions: OFX 1.5.1 lists GetRegionOfDefinition, GetRegionsOfInterest,
      /// GetFramesNeeded, IsIdentity, BeginSequenceRender, Render and
      /// EndSequenceRender (and GetClipPreferences, inconsistently: its inArgs are
      /// NULL); upstream main adds BeginInstanceChanged and InstanceChanged, and
      /// drops EndSequenceRender. The action wrappers of Instance
      /// (beginInstanceChangedAction, paramInstanceChangedAction,
      /// ClipInstance::instanceChangedAction, beginRenderAction, renderAction,
      /// endRenderAction, getRegionOfDefinitionAction,
      /// getRegionOfInterestAction, getFrameNeededAction, isIdentityAction) set it
      /// according to Instance::isThumbnailRender(), whose default implementation
      /// returns true while a ThumbnailRenderScope(true) is alive in the calling thread.
      /// Hosts that spread one render over several threads override
      /// Instance::isThumbnailRender() instead.
      ///
      /// The flag is per thread rather than per instance, so that a host can render
      /// a thumbnail of an effect on one thread while the same instance renders full
      /// images on other threads, without changing the signatures of the wrappers.
      /// Each action gets the value at the time it is called: for EndSequenceRender
      /// to say the same as its BeginSequenceRender, keep the scope alive from
      /// beginRenderAction to endRenderAction:
      ///
      ///     {
      ///       OFX::Host::ImageEffect::ThumbnailRenderScope thumbnail(true);
      ///       effect->getRegionOfDefinitionAction(...);
      ///       effect->beginRenderAction(...);
      ///       effect->renderAction(...);
      ///       effect->endRenderAction(...);
      ///     }
      class ThumbnailRenderScope {
      public:
        explicit ThumbnailRenderScope(bool thumbnail = true);
        ~ThumbnailRenderScope();
        /// whether a ThumbnailRenderScope(true) is the innermost scope alive in the calling thread
        static bool isActive();
      private:
        bool _previous;
        ThumbnailRenderScope(const ThumbnailRenderScope &); // not copyable
        ThumbnailRenderScope &operator=(const ThumbnailRenderScope &);
      };

      /// whether actions called from the current thread are thumbnail renders
      bool isThumbnailRenderThread();

      /// set kOfxImageEffectPropThumbnailRender in action inArgs according to
      /// isThumbnailRenderThread() (the property must already exist in inArgs).
      /// The action wrappers of Instance use Instance::isThumbnailRender() instead.
      void setThumbnailRenderArg(Property::Set &inArgs);

      /// same, according to effect->isThumbnailRender() (or isThumbnailRenderThread() if effect is NULL)
      void setThumbnailRenderArg(Property::Set &inArgs, const Instance *effect);

      /// OFX 1.5 GPU render other than OpenGL (ofxGPURender.h): while the scope is alive, the
      /// BeginSequenceRender, Render and EndSequenceRender actions that the calling thread sends to
      /// effect (beginRenderAction(), renderAction(), endRenderAction()) have, in their inArgs:
      /// - API OpenCL: kOfxImageEffectPropOpenCLEnabled 1 and kOfxImageEffectPropOpenCLCommandQueue
      ///   queue (a cl_command_queue);
      /// - API Metal: kOfxImageEffectPropMetalEnabled 1 and kOfxImageEffectPropMetalCommandQueue
      ///   queue (an id<MTLCommandQueue>);
      /// - API MetalTextures: kOfxImageEffectPropMetalTextureEnabled 1 and
      ///   kOfxImageEffectPropMetalCommandQueue queue, with kOfxImageEffectPropMetalEnabled 0: "a host
      ///   MUST NOT set both properties to 1" (ofxGPURender.h);
      /// - API CUDA: kOfxImageEffectPropCudaEnabled 1, and kOfxImageEffectPropCudaStream queue (a
      ///   CUstream, the runtime API's cudaStream_t) if queue isn't NULL and
      ///   cudaStreamsSupported(effect): it "will only be set if the host and plug-in both support
      ///   CUDA streams", so the inArgs have no kOfxImageEffectPropCudaStream otherwise (also
      ///   without a scope);
      /// and the other APIs' properties 0 and NULL; without a scope, all 0 and NULL. Other
      /// instances' actions, e.g. those of a render nested in a clipGetImage() on this thread, are
      /// left alone. Scopes nest: the innermost one for effect applies.
      ///
      /// "If a plug-in and host have both set kOfxImageEffectPropOpenCLRenderSupported="true" or
      /// have both set kOfxImageEffectPropOpenCLSupported="true" then the host MAY set this property
      /// to indicate that it is passing images as OpenCL Buffers or Images", likewise for
      /// kOfxImageEffectPropCudaRenderSupported and "CUDA memory pointers", and "If a plug-in and
      /// host have both set kOfxImageEffectPropMetalRenderSupported="true" then the host MAY set
      /// this property to indicate that it is passing images as Metal buffers", and likewise with
      /// kOfxImageEffectPropMetalTextureSupported for Metal textures (ofxGPURender.h): open it only
      /// then, and return those images from ClipInstance::getImage() meanwhile (the RenderSession of
      /// openfx::HostSupportOpenCL, ofxhOpenCLRender.h, of openfx::HostSupportMetal,
      /// ofxhMetalRender.h, and of openfx::HostSupportCUDA, ofxhCUDARender.h, do both). As with
      /// ThumbnailRenderScope, keep it alive from beginRenderAction() to endRenderAction() on each
      /// thread that sends them.
      ///
      /// An automatic object: the scopes of a thread are a stack, so each one is destroyed on the
      /// thread that created it, innermost first (asserted in debug builds).
      ///
      /// The calls a plug-in makes during the render on the render's thread see it (current()):
      /// OfxOpenCLProgramSuiteV1::compileProgram has no context argument, so a host finds the
      /// OpenCL context to build for from current()->queue() ("The OpenCL context can be found from
      /// the command queue using clGetCommandQueueInfo with CL_QUEUE_CONTEXT", ofxGPURender.h; see
      /// OpenCL::currentQueue(), ofxhOpenCLRender.h). A host whose multi-thread suite runs the
      /// plug-in's thread functions on other threads (OFX_SUPPORTS_MULTITHREAD) passes the scope on:
      /// in its multiThread(), it reads current() on the calling thread, and opens
      /// GPURenderScope(s->effect(), s->api(), s->queue()) on each thread around the function.
      /// HostSupport's own suite runs them on the calling thread only while current() is a GPU
      /// scope (see setNumThreads()).
      class GPURenderScope {
      public:
        enum class API { CPU, OpenCL, Metal, MetalTextures, CUDA };
        /// api CPU: as without a scope (e.g. a nested render of the same instance on the CPU)
        GPURenderScope(const Instance &effect, API api, void *queue);
        ~GPURenderScope();
        GPURenderScope(const GPURenderScope &) = delete;
        GPURenderScope &operator=(const GPURenderScope &) = delete;
        /// the innermost scope of the calling thread for effect, nullptr if none
        static const GPURenderScope *find(const Instance &effect);
        /// the innermost scope of the calling thread, whatever its instance, nullptr if none
        static const GPURenderScope *current();
        const Instance &effect() const { return _effect; }
        API api() const { return _api; }
        void *queue() const { return _queue; }
      private:
        const Instance &_effect;
        API _api;
        void *_queue;
        GPURenderScope *_previous;
        std::thread::id _thread;
      };

      /// The wall-clock seconds (std::chrono::steady_clock) that a GPU RenderSession (OpenGL,
      /// OpenCL, Metal, CUDA: its transferTimes()) has spent moving images between the CPU and the
      /// device, summed over its copies, so that a host can report where a GPU render's time goes.
      /// The uploads and the output's clear are queued without a wait (OpenGL: no glFinish;
      /// OpenCL: non-blocking writes and fills; Metal: committed blits; CUDA: on the plug-in's
      /// stream), except with CUDA when the plug-in doesn't use the host's stream, where each copy
      /// is still waited for. Their device time then falls in the render action or in the
      /// readback, which waits once for every queued copy and the render, and so includes the
      /// device side of the inputs' copies. A CUDA upload from pageable memory may still wait in
      /// its call: the driver "may synchronize with the stream and stage the copy into pinned
      /// memory" before it returns (CUDA Driver API, "API synchronization behavior", Memcpy,
      /// Asynchronous: https://docs.nvidia.com/cuda/cuda-driver-api/api-sync-behavior.html), so an
      /// input fetched during the render action may count the plug-in's work queued before it in
      /// upload. The copies made at the same time on several threads (inputs fetched from the
      /// multi-thread suite) each count, so with concurrent fetches upload can exceed the
      /// wall-clock time. The render action's own time is the host's to measure: its wall-clock
      /// time, less the uploads made meanwhile. That includes the host's fetches of the CPU input
      /// images, which the plug-in's clipGetImage or clipLoadTexture makes during the action.
      struct GPUTransferTimes {
        /// CPU to device: the output's clear (setOutput(); an upload of the clear's pattern where
        /// the device can't clear it: OpenCL before 1.2 or without clEnqueueFill*, a CUDA driver
        /// without cuMemsetD8Async or cuMemsetD32Async) and each input the plug-in fetches, with
        /// the device memory made for them and their staging copies. Not the host's fetch of the
        /// CPU images themselves.
        double upload = 0;
        /// device to CPU: readOutput(), with its wait for the work that the plug-in queued on the
        /// device and didn't wait for (CUDA streams, OpenCL queues, Metal command buffers, OpenGL)
        double readback = 0;
      };

      /// The CPU retry after a failed GPU render (OpenGL, OpenCL, Metal, CUDA), shared by the GPU
      /// components (ofxhOpenGLRender.h, ofxhOpenCLRender.h, ofxhMetalRender.h, ofxhCUDARender.h):
      /// st is a GPU failure after which the host may render on the CPU: kOfxStatGPURenderFailed
      /// ("GPU render failed in a non-memory-related way"), kOfxStatGPUOutOfMemory ("GPU render ran
      /// out of memory") or kOfxStatErrMemory (ofxGPURender.h)
      bool gpuRenderFailed(OfxStatus st);
      /// the plug-in can render on the CPU, the rule of the GPU components' chooseRenderMode() and
      /// cpuRetryAllowed(), in the render actions: its kOfxImageEffectPropCPURenderSupported isn't
      /// "false" ("the host or plug-in does not support CPU rendering", ofxGPURender.h, OFX 1.5.1),
      /// and its kOfxImageEffectPropOpenGLRenderSupported isn't "needed" ("this means that an
      /// plug-in has to have OpenGL support, without which it cannot work", ofxGPURender.h). "In
      /// the render actions [...], a host SHOULD render a plug-in that sets this property to
      /// "false" only with a GPU API that the plug-in supports, never with images in CPU memory";
      /// "The other actions are not restricted" (ofxGPURender.h): HostSupport's clips give CPU
      /// images outside a GPURenderScope, e.g. in kOfxActionInstanceChanged. The other render
      /// support properties have no "needed": "A host treats a plug-in's "needed" as "true""
      /// (#529). Except, where HostSupport departs from the spec: a plug-in whose OpenGL is
      /// "needed" and that set kOfxImageEffectPropCPURenderSupported to "true" itself
      /// (Property::isSetByPlugin(), not the default "true") may render on the CPU, and a Warning
      /// goes to setLogHook()'s hook (ofxhUtilities.h; default std::cerr), once per plug-in
      /// (identifier and version), as the two properties contradict each other.
      bool canRenderOnCPU(const Instance &effect);
      /// the plug-in of descriptor (its base descriptor, after kOfxActionDescribe or read from the
      /// plug-in cache) can render on this host; else false, with reason, and the plug-in scan
      /// ignores it (PluginCache::pluginSupported()), with a Warning:
      /// - its OpenGL is "needed" and the host descriptor's (gImageEffectHost) isn't "true": false,
      ///   whatever its kOfxImageEffectPropCPURenderSupported (without canRenderOnCPU()'s exception,
      ///   which the plug-in cache can't keep);
      /// - its kOfxImageEffectPropCPURenderSupported isn't "false": true;
      /// - else true if the host and the plug-in both support one of its GPU APIs ("A host SHOULD
      ///   NOT offer a plug-in that sets this property to "false" if none of these GPU APIs is
      ///   supported by both the host (on its descriptor) and the plug-in", ofxGPURender.h).
      /// Each scan applies it again, to the cached plug-ins too (set the host descriptor's GPU
      /// properties before the scan), but describes again only the plug-ins whose binary changed:
      /// a host whose GPU properties change keeps a plug-in cache per configuration (the Guide,
      /// ofxHostSupport.rst). Also warns once per plug-in about a stray "needed".
      bool canRenderOnHost(const Descriptor &descriptor, std::string &reason);
      /// the host descriptor (gImageEffectHost) and the plug-in both support CUDA streams: their
      /// kOfxImageEffectPropCudaStreamSupported is "true" (for the plug-in, a stray "needed" too,
      /// which "A host treats [...] as "true""). kOfxImageEffectPropCudaStream "will only be set if
      /// the host and plug-in both support CUDA streams" (ofxGPURender.h): see GPURenderScope.
      bool cudaStreamsSupported(const Instance &effect);

      /// an image effect plugin instance.
      ///
      /// Client code needs to filling the pure virtuals in this.
      ///
      /// Lifetime: construct, populate the params and clips, createInstanceAction(), ...,
      /// destroyInstanceAction(), then delete. The host must call destroyInstanceAction() before
      /// deleting the instance: kOfxActionDestroyInstance requires that "the instance has not had
      /// any of its members destroyed yet" (ofxCore.h), and the plug-in may call the host during
      /// that action (e.g. clearPersistentMessage(), a param get), which reaches the host's
      /// overrides. If it was not called, ~Instance() sends the action, but only as a safety net:
      /// by then the derived classes are destroyed, so the overridden virtuals are gone (a call to
      /// a pure virtual aborts) and the host's members too.
      class Instance : public Base,
                       public Param::SetInstance,
                       public Progress::ProgressI,
                       public TimeLine::TimeLineI,
                       private Property::NotifyHook, 
                       protected Property::GetHook // (derived hosts may install it on their own properties)
      {
      protected:
        OFX::Host::ImageEffect::ImageEffectPlugin    *_plugin;
        std::string                                   _context;
        Descriptor                                   *_descriptor;
        std::map<std::string, ClipInstance*>          _clips;
        bool                                          _interactive;
        bool                                          _created;
        bool                                          _ownsData; ///<false if this instance was created with the copy constructor

        bool                                          _clipPrefsDirty; ///< do we need to re-run the clip prefs action
        bool                                          _continuousSamples; ///< set by clip prefs
        bool                                          _frameVarying; ///< set by clip prefs
        std::string                                   _outputPreMultiplication;  ///< set by clip prefs
        std::string                                   _outputFielding;  ///< set by clip prefs
        double                                        _outputFrameRate; ///< set by clip prefs
        double                                        _outputPixelAspectRatio; ///< set by clip prefs
#ifdef OFX_EXTENSIONS_NATRON
        OfxRectI                                      _outputFormat; ///< set by clip prefs
#endif

      public:        
        /// constructor based on effect descriptor
        Instance(ImageEffectPlugin* plugin,
                 Descriptor         &other, 
                 const std::string  &context,
                 bool               interactive);

        /// copy ctor, all clips and parameters will hold a reference (that they do not own)
        /// to clips/parameters from the other instance. The other instance is expected to live
        /// at least as long as this instance. The copy has the other's properties, chained to
        /// the descriptor's, and the same host-computed ones (project size, frame rate...), except
        /// kOfxPropInstanceData, which is NULL: it is another plug-in instance, and it is not
        /// created (call createInstanceAction()).
        Instance(const Instance& other);

        /// Call destroyInstanceAction() first (see the class doc). If the instance is still
        /// created, the destructor sends kOfxActionDestroyInstance as a safety net only: the
        /// derived classes are already destroyed, and the plug-in's calls to the host during the
        /// action can't reach their overrides.
        virtual ~Instance();

        /// implemented for Param::SetInstance
        virtual Property::Set &getParamSetProps();

        /// implemented for Param::SetInstance
        virtual void paramChangedByPlugin(Param::Instance *param);

        /// get the descriptor for this instance
        const Descriptor &getDescriptor() const {return *_descriptor;}

        /// return the plugin this instance was created with
        OFX::Host::ImageEffect::ImageEffectPlugin*getPlugin() const { return _plugin; }

        /// return the context this instance was created with
        const std::string &getContext() const { return _context; }

        /// get the descriptor for this instance
        Descriptor &getDescriptor() {return *_descriptor;}

        /// get default output fielding. This is passed into the clip prefs action
        /// and  might be mapped (if the host allows such a thing)
        virtual const std::string &getDefaultOutputFielding() const = 0;

        /// get output fielding as set in the clip preferences action.
        const std::string &getOutputFielding() const {return _outputFielding; }

        /// get output fielding as set in the clip preferences action.
        const std::string &getOutputPreMultiplication() const {return _outputPreMultiplication; }

        /// get the output frame rate, as set in the clip prefences action.
        double getOutputFrameRate() const {return _outputFrameRate;}

        /// the output clip's pixel aspect ratio after the clip preferences action: the plug-in's
        /// if it may set it (see setupClipPreferencesArgs()), else the inputs' or the project's.
        double getOutputPixelAspectRatio() const {return _outputPixelAspectRatio;}

#ifdef OFX_EXTENSIONS_NATRON
        /// the output clip's format (kOfxImageClipPropFormat, in pixels at render scale 1) after the
        /// clip preferences action: the plug-in's, else the default (see setupClipPreferencesArgs());
        /// (0, 0, 0, 0) before the first action
        const OfxRectI &getOutputFormat() const {return _outputFormat;}
#endif


        /// called after construction to populate the various members
        /// ideally should be called in the ctor, but it relies on 
        /// virtuals so has to be delayed until after the effect is
        /// constructed
        OfxStatus populate();

        /// get the nth clip, in order of declaration
        ClipInstance* getNthClip(int index);

        /// get the nth clip, in order of declaration
        int getNClips() const
        {
          return int(_clips.size());
        }

        /// are the clip preferences currently dirty
        bool areClipPrefsDirty() const {return _clipPrefsDirty;}

        /// are all the non optional clips connected
        bool checkClipConnectionStatus() const;

        /// can this this instance render images at arbitrary times, not just frame boundaries
        /// set by getClipPreferenceAction()
        bool continuousSamples() const {return _continuousSamples;}

        /// does this instance generate a different picture on a frame change, even if the
        /// params and input images are exactly the same. eg: random noise generator
        bool isFrameVarying() const {return _frameVarying;}

        /// pure virtuals that must  be overriden
        virtual ClipInstance* getClip(const std::string& name) const;

        /// override this to make processing abort, return 1 to abort processing
        virtual int abort();

        /// override this to use your own memory instance - must inherrit from memory::instance
        virtual Memory::Instance* newMemoryInstance(size_t nBytes);

        // return an memory::instance calls makeMemoryInstance that can be overriden
        Memory::Instance* imageMemoryAlloc(size_t nBytes);

        /// make a clip
        virtual ClipInstance* newClipInstance(ImageEffect::Instance* plugin,
                                              ClipDescriptor* descriptor, 
                                              int index) = 0;

        /// message suite
        virtual OfxStatus vmessage(const char* type,
                                   const char* id,
                                   const char* format,	
                                   va_list args) = 0;  

        virtual OfxStatus setPersistentMessage(const char* type,
                                               const char* id,
                                               const char* format,
                                               va_list args) = 0;

        virtual OfxStatus clearPersistentMessage() = 0;  

        /// call the effect entry point
        virtual OfxStatus mainEntry(const char *action, 
                                    const void *handle, 
                                    Property::Set *inArgs,
                                    Property::Set *outArgs);

        int upperGetDimension(const std::string &name);

        /// overridden from Property::Notify
        virtual void notify(const std::string &name, bool singleValue, int indexOrN) OFX_EXCEPTION_SPEC;

        /// overridden from gethook,  get the virutals for viewport size, pixel scale, background colour
        virtual double getDoubleProperty(const std::string &name, int index) const OFX_EXCEPTION_SPEC;

        /// overridden from gethook,  get the virutals for viewport size, pixel scale, background colour
        virtual void getDoublePropertyN(const std::string &name, double *values, int count) const OFX_EXCEPTION_SPEC;

        virtual const std::string &getStringProperty(const std::string &name, int index) const  OFX_EXCEPTION_SPEC;

        virtual void getStringPropertyN(const std::string &name, const char** values, int count) const OFX_EXCEPTION_SPEC;

        /// overridden from gethook, don't know what to do
        virtual void reset(const std::string &name) OFX_EXCEPTION_SPEC;

        //// overridden from gethook
        virtual int getDimension(const std::string &name)  const OFX_EXCEPTION_SPEC;

        //
        // live parameters
        //
#ifdef OFX_EXTENSIONS_NATRON
        virtual const std::vector<std::string>& getUserCreatedPlanes() const;
#endif

        // The size of the current project in canonical coordinates.
        // The size of a project is a sub set of the kOfxImageEffectPropProjectExtent. For example a 
        // project may be a PAL SD project, but only be a letter-box within that. The project size is 
        // the size of this sub window. 
        virtual void getProjectSize(double& xSize, double& ySize) const = 0;

        // The offset of the current project in canonical coordinates. 
        // The offset is related to the kOfxImageEffectPropProjectSize and is the offset from the origin 
        // of the project 'subwindow'. For example for a PAL SD project that is in letterbox form, the
        // project offset is the offset to the bottom left hand corner of the letter box. The project 
        // offset is in canonical coordinates. 
        virtual void getProjectOffset(double& xOffset, double& yOffset) const = 0;

        // The extent of the current project in canonical coordinates. 
        // The extent is the size of the 'output' for the current project. See ProjectCoordinateSystems 
        // for more infomation on the project extent. The extent is in canonical coordinates and only 
        // returns the top right position, as the extent is always rooted at 0,0. For example a PAL SD 
        // project would have an extent of 768, 576. 
        virtual void getProjectExtent(double& xSize, double& ySize) const = 0;

        /// Return true if the host crops and pads the input images of a plug-in that doesn't support
        /// multiple resolutions (or of every plug-in, if the host doesn't) to one frame, that of
        /// getSingleResolutionFrame(). HostSupport then gives the output that frame as its RoD, and
        /// crops the regions of interest to it. The host gives the input clips that frame as their RoD
        /// (getRegionOfDefinition()), and their images cropped and padded to it. Default: false.
        virtual bool cropsAndPadsImages() const { return false; }

        /// If cropsAndPadsImages() and the plug-in or the host doesn't support multiple resolutions,
        /// set frame to the project extent, rooted at the origin (canonical coordinates), and return
        /// true. Else return false.
        bool getSingleResolutionFrame(OfxRectD& frame) const;

        // The pixel aspect ratio of the current project 
        virtual double getProjectPixelAspectRatio() const = 0;

        // The duration of the effect 
        // This contains the duration of the plug-in effect, in frames. 
        virtual double getEffectDuration() const = 0;

        // For an instance, this is the frame rate of the project the effect is in. 
        virtual double getFrameRate() const = 0;

        /// This is called whenever a param is changed by the plugin so that
        /// the recursive instanceChangedAction will be fed the correct frame 
        virtual double getFrameRecursive() const = 0;

        /// This is called whenever a param is changed by the plugin so that
        /// the recursive instanceChangedAction will be fed the correct
        /// renderScale
        virtual void getRenderScaleRecursive(double &x, double &y) const = 0;

        /// Get whether the component is a supported 'chromatic' component (RGBA or alpha) in
        /// the base API.
        /// Override this if you have extended your chromatic colour types (eg RGB) and want
        /// the clip preferences logic to still work
        virtual bool isChromaticComponent(const std::string &str) const;

        /// function to check for multiple bit depth support
        /// The answer will depend on host, plugin and context
        virtual bool canCurrentlyHandleMultipleClipDepths() const;

        /// calculate the default rod for this effect instance
        virtual OfxRectD calcDefaultRegionOfDefinition(OfxTime  time,
                                                       OfxPointD   renderScale
#                                                      ifdef OFX_EXTENSIONS_NUKE
                                                       ,
                                                       int view
#                                                      endif
                                                       ) const;

        //
        // actions
        //

        /// this is used to populate with any extra action in argumnents that may be needed
        virtual void setCustomInArgs(const std::string &action, Property::Set &inArgs);
        
        /// this is used to populate with any extra action out argumnents that may be needed
        virtual void setCustomOutArgs(const std::string &action, Property::Set &outArgs);
        
        /// this is used retrieve any out args after the action was called in mainEntry
        virtual void examineOutArgs(const std::string &action, OfxStatus stat, const Property::Set &outArgs);
        
        /// create an instance. This needs to be called _after_ construction and
        /// _after_ the host populates it's params and clips with the 'correct'
        /// values (either persisted ones or the defaults)
        virtual OfxStatus createInstanceAction();

        /// destroy an instance (kOfxActionDestroyInstance, only if createInstanceAction() succeeded,
        /// and only once). The host must call it before deleting the instance, while the instance
        /// is whole ("the instance has not had any of its members destroyed yet", ofxCore.h): the
        /// plug-in may call the host during the action, which reaches virtual functions
        virtual OfxStatus destroyInstanceAction();

        // begin/change/end instance changed

        //
        // why -
        //
        // kOfxChangeUserEdited   - the user or host changed the instance somehow and 
        //                          caused a change to something, this includes undo/redos, 
        //                          resets and loading values from files or presets,
        // kOfxChangePluginEdited - the plugin itself has changed the value of the instance 
        //                          in some action
        // kOfxChangeTime         - the time has changed and this has affected the value 
        //                          of the object because it varies over time
        //
        virtual OfxStatus beginInstanceChangedAction(const std::string &why);

        virtual OfxStatus paramInstanceChangedAction(const std::string &paramName,
                                                     const std::string & why,
                                                     OfxTime     time,
                                                     OfxPointD   renderScale);

        virtual OfxStatus clipInstanceChangedAction(const std::string &clipName,
                                                     const std::string & why,
                                                    OfxTime     time,
                                                    OfxPointD   renderScale);

        virtual OfxStatus endInstanceChangedAction(const std::string &why);

        // purge your caches
        virtual OfxStatus purgeCachesAction();

        // sync your private data
        virtual OfxStatus syncPrivateDataAction();

        // begin/end edit instance
        virtual OfxStatus beginInstanceEditAction();
        virtual OfxStatus endInstanceEditAction();

#     ifdef OFX_SUPPORTS_OPENGLRENDER
        // attach/detach OpenGL context
        virtual OfxStatus contextAttachedAction(
#                                              ifdef OFX_EXTENSIONS_NATRON
                                                void* &contextData
#                                              endif
                                                );
        virtual OfxStatus contextDetachedAction(
#                                              ifdef OFX_EXTENSIONS_NATRON
                                                void* contextData
#                                              endif
                                                );
#     endif

        // render action
        virtual OfxStatus beginRenderAction(OfxTime  startFrame,
                                            OfxTime  endFrame,
                                            OfxTime  step,
                                            bool     interactive,
                                            OfxPointD   renderScale,
                                            bool     sequentialRender,
                                            bool     interactiveRender,
#                                    ifdef OFX_SUPPORTS_OPENGLRENDER
                                            bool     openGLRender,
#                                         ifdef OFX_EXTENSIONS_NATRON
                                            void*    contextData,
#                                         endif
#                                    endif
                                            bool     draftRender
#                                         ifdef OFX_EXTENSIONS_NUKE
                                            ,
                                            int view
#                                         endif
                                            );

        virtual OfxStatus renderAction(OfxTime      time,
                                       const std::string &  field,
                                       const OfxRectI &renderRoI,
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
#                                    if defined(OFX_EXTENSIONS_VEGAS) || defined(OFX_EXTENSIONS_NUKE)
                                       ,
                                       int view
#                                    endif
#                                    ifdef OFX_EXTENSIONS_VEGAS
                                       ,
                                       int nViews
#                                    endif
#                                    ifdef OFX_EXTENSIONS_NUKE
                                       ,
                                       const std::list<std::string>& planes
#                                    endif
                                       );

        virtual OfxStatus endRenderAction(OfxTime  startFrame,
                                          OfxTime  endFrame,
                                          OfxTime  step,
                                          bool     interactive,
                                          OfxPointD   renderScale,
                                          bool     sequentialRender,
                                          bool     interactiveRender,
#                                    ifdef OFX_SUPPORTS_OPENGLRENDER
                                          bool     openGLRender,
#                                       ifdef OFX_EXTENSIONS_NATRON
                                          void*    contextData,
#                                       endif
#                                    endif
                                          bool     draftRender
#                                       ifdef OFX_EXTENSIONS_NUKE
                                          ,
                                          int view
#                                       endif
                                          );

#ifdef OFX_EXTENSIONS_NUKE
        /// call the transform action (kFnOfxImageEffectActionGetTransform). With the Natron
        /// extension, if transformEdges is not null and the action succeeds, it gets the
        /// plug-in's kNatronOfxImageEffectPropTransformEdges (0 if it didn't set it, or set a
        /// value that isn't valid)
        virtual OfxStatus getTransformAction(OfxTime time,
                                             const std::string& field,
                                             OfxPointD renderScale,
                                             bool draftRender,
                                             int view,
                                             std::string& clip,
                                             double transform[9]
#                                         ifdef OFX_EXTENSIONS_NATRON
                                             ,
                                             // overriders keep this default (C.140)
                                             int* transformEdges = nullptr
#                                         endif
                                             );
#endif

        /// Call the region of definition action the plugin at the given time
        /// and with the given render scales. The value is returned in rod.
        /// Note that if the plugin does not trap the action the default
        /// RoD is calculated and returned. 
        virtual OfxStatus getRegionOfDefinitionAction(OfxTime  time,
                                                      OfxPointD   renderScale,
#ifdef OFX_EXTENSIONS_NUKE
                                                      int view,
#endif
                                                      OfxRectD &rod);
        
        /// call the get region of interest action on the plugin for the 
        /// given frame and renderscale. The render RoI is passed in in
        /// roi, the std::map will contain the requested rois. Note
        /// That this call will check for tiling support and for
        /// default replies and set up the correct rois in these cases
        /// as well
        virtual OfxStatus getRegionOfInterestAction(OfxTime  time,
                                                    OfxPointD   renderScale,
#ifdef OFX_EXTENSIONS_NUKE
                                                    int view,
#endif
                                                    const OfxRectD &roi,
                                                    std::map<ClipInstance *, OfxRectD> &rois);
          
#ifdef OFX_EXTENSIONS_NUKE
          /// Call the clipComponents action on the plug-in for the given frame and view.
          /// Enquires which components are needed on input and produced on output
          /// For each clip a list of all components. For input clips the components needed, for output clips the components produced)
          /// The passThroughClip will be set to an input clip to use as pass-through for all non rendered planes
          /// The passThroughTime is the time at which to pass-through, must have been registered by getFramesNeeded
          /// The passThroughView is the time at which to pass-through, must have been registered by getFrameViewsNeeded
        virtual OfxStatus getClipComponentsAction(OfxTime time,
                                                  int view,
                                                  ComponentsMap& clipComponents,
                                                  ClipInstance*& passThroughClip,
                                                  OfxTime& passThroughTime,
                                                  int& passThroughView);
          /// get frames/views needed for the given frame/view
        virtual OfxStatus getFrameViewsNeeded(OfxTime time,
                                              int view,
                                              ViewsRangeMap& rangeMap);
#endif

        // get frames needed to render the given frame
        virtual OfxStatus getFrameNeededAction(OfxTime time, 
                                               RangeMap &rangeMap);
 
        // is identity. plane (OFX_EXTENSIONS_NUKE only): in: the plane to test
        // (kOfxImageEffectPropIdentityPlane); out: the identity's plane. An empty plane models a
        // host without the image-plane extension (e.g. an OFX 1.4 host): the property is left out
        // of inArgs and outArgs, and plane stays empty. Also on a host that doesn't offer the
        // views and planes (hostOffersActionArg()), whatever plane, and view then stays as it is.
        virtual OfxStatus isIdentityAction(OfxTime     &time,
                                           const std::string &  field,
                                           const OfxRectI  &renderRoI,
                                           OfxPointD   renderScale,
#ifdef OFX_EXTENSIONS_NUKE
                                           int& view,
                                           std::string& plane,
#endif
                                           std::string &clip);

        // time domain
        virtual OfxStatus getTimeDomainAction(OfxRangeD& range);

        /// @name OFX 1.5 colour management (ofxColour.h)
        /// All non-virtual. A host that does colour management chooses a style (e.g. with
        /// negotiateColourManagementStyle()), sets it with setColourManagementStyle(), sets the
        /// other instance properties (kOfxImageEffectPropColourManagementConfig, OCIO config,
        /// display...) with getProps().setStringProperty(), and sets the colourspace of each
        /// input clip with ClipInstance::setColourspace().
        ///
        /// The host may change these properties during the lifetime of the instance (e.g. a new
        /// project OCIO config, display or view). The spec defines no notification for that, but
        /// requires calling kOfxImageEffectActionGetOutputColourspace "again if the host changes any
        /// of the other colour properties" (and "whenever the effect instance is changed"): call
        /// getOutputColourspaceAction() again, and re-run the clip preferences if the input
        /// colourspaces changed. Plug-ins re-read the properties where they use them.
        /// kOfxImageEffectPropOCIOConfig is a "Filesystem path to the config or URI starting ocio://".
        /// @{

        /// the style "chosen by the host", on this instance (kOfxImageEffectColourManagementNone by default)
        const std::string &getColourManagementStyle() const;
        void setColourManagementStyle(const std::string &style);

        /// the highest style supported by both, given the highest style each one declares
        /// (the host's kOfxImageEffectPropColourManagementStyle and the plug-in descriptor's)
        static std::string negotiateColourManagementStyle(const std::string &hostStyle,
                                                          const std::string &pluginStyle);

        /// follow "OfxColourspace_<clip>" cross-references to an actual colourspace
        /// ("" if the reference is to an unknown clip, or cyclic)
        std::string resolveColourspace(const std::string &colourspace) const;

        /// "OfxImageClipPropPreferredColourspaces_<clip>"
        static std::string preferredColourspacesPropertyName(const std::string &clipName);

        /// Add the OfxImageClipPropPreferredColourspaces_<clip> properties of the input clips to
        /// the kOfxImageEffectActionGetClipPreferences outArgs. Called by setupClipPreferencesArgs();
        /// hosts that build their own outArgs must call it too.
        void setupClipPreferencesColourArgs(Property::Set &outArgs);

        /// Copy the preferred colourspaces set by the plug-in in the clip preferences outArgs to
        /// the input clips (see ClipInstance::getPreferredColourspaces()). Called by
        /// getClipPreferences(); hosts that override it must call it too.
        void readClipPreferencesColourArgs(const Property::Set &outArgs);

        /// kOfxImageEffectActionGetOutputColourspace: ask the plug-in which colourspace its output
        /// clip will be in, given the host's preferences (most preferred first). Returns the
        /// action status; on kOfxStatOK, colourspace is the plug-in's choice; on
        /// kOfxStatReplyDefault, it is the colourspace of the first connected input clip. In both
        /// cases it is also set on the output clip, as the spec requires (it may be a
        /// cross-reference, see resolveColourspace()). The action has no time or view argument:
        /// the result describes the output clip at all times and views.
        OfxStatus getOutputColourspaceAction(const std::vector<std::string> &preferredColourspaces,
                                             std::string &colourspace);
        /// @}

#ifdef OFX_SUPPORTS_DIALOG
        // OfxDialogSuiteV1
        /// @see kOfxActionDialog
        virtual OfxStatus dialog(void *instanceData);
#endif

        /// Get the interact description, this will also call describe on the interact
        /// This will return NULL if there is not main entry point or if the description failed
        /// otherwise it will return the described overlay
        /// This is called by the CTOR of OverlayInteract to get the descriptor to do things with
        Interact::Descriptor &getOverlayDescriptor(int bitDepthPerComponent = 8, bool hasAlpha = false);
       
      private:
        void addColourManagementInstanceProperties();
        /// the get hooks of the properties that the host computes (the eDouble ones of the
        /// instance: project size, frame rate...), installed by both constructors
        void installInstanceGetHooks();
      public:

        /// Setup the default clip preferences on the clips (ofxImageEffectContexts.rst: in the
        /// filter, paint and retimer contexts, the Output gets the Source's components; in the
        /// transition context, SourceFrom, SourceTo and the Output get the union of the two
        /// sources' components; in the general context, the union of the connected inputs'
        /// components except the masks'; each as its clip supports them)
        virtual void setDefaultClipPreferences();

        /// Initialise the clip preferences arguments, override this to do
        /// stuff with wierd components etc... Calls setDefaultClipPreferences
        virtual void setupClipPreferencesArgs(Property::Set &args);

        /// Run the clip preferences action from the effect.
        /// 
        /// This will look into the input clips and output clip
        /// and set the following properties that the effect should 
        /// fetch the image at.
        ///     - pixel depth
        ///     - components
        ///     - pixel aspect ratio
        /// It will also set on the effect itselff
        ///     - whether it is continuously samplable
        ///     - the premult state of the output
        ///     - whether the effect is frame varying
        ///     - the fielding of the output clip
        ///
        /// It is not run automatically. The host calls it once the effect is wired up.
        /// clipInstanceChangedAction(), and paramInstanceChangedAction() for a parameter
        /// listed in kOfxImageEffectPropClipPreferencesSlaveParam, only mark the clip
        /// preferences dirty: the host then calls runGetClipPrefsConditionally() (or this
        /// function, if areClipPrefsDirty()) before the next render.
        virtual bool getClipPreferences();

        /// calls getClipPreferences only if the prefs are dirty
        ///
        /// returns whether the clips prefs were dirty or not
        bool runGetClipPrefsConditionally()
        {
          if(areClipPrefsDirty()) {
            getClipPreferences();
            return true;
          }
          return false;
        }
        
        /// find the best supported bit depth for the given one: one that both the plug-in and the
        /// host descriptor (kOfxImageEffectPropSupportedPixelDepths) support, or none if they
        /// share no depth. Override this if you define more depths
        virtual const std::string &bestSupportedDepth(const std::string &depth) const;

        /// true if the plug-in's clip preferences may not change the components, depth and pixel
        /// aspect ratio of this clip: a mandated clip (the output, or a non-optional input) in the
        /// paint, retimer and transition contexts (ofxImageEffectContexts.rst: "a plugin cannot change
        /// any of the pixel preferences of any of the clips"). getClipPreferences() ignores them and
        /// logs a warning.
        bool pluginMayNotSetPixelPreferences(const ClipInstance &clip) const;

        /// true if the plug-in's clip preferences may not change the components of this clip: the
        /// clips of pluginMayNotSetPixelPreferences(), and the output and the mandated inputs in the
        /// filter and generator contexts (ofxClipPreferences.rst: "In all contexts, except for the
        /// general context, mandated input clips cannot have their component types remapped, nor can
        /// the output"). getClipPreferences() ignores them and logs a warning.
        bool pluginMayNotSetComponents(const ClipInstance &clip) const;

        /// find the most chromatic components out of the two. Override this if you define
        /// more chromatic components
        virtual const std::string &findMostChromaticComponents(const std::string &a, const std::string &b) const;
          
#ifdef OFX_EXTENSIONS_NUKE
        /// Returns the number of views (the plane suite's getViewCount returns the status)
        virtual OfxStatus getViewCount(int *nViews) const = 0;
          
        /// Returns the view textual representation
        /// The string is owned by the host and must be valid throughout the calling action.
        /// The plane suite's getViewName returns the status (e.g. kOfxStatErrBadIndex for an index
        /// that is not a view)
        virtual OfxStatus getViewName(int viewIndex, const char** name) const = 0;
#endif

#ifdef OFX_EXTENSIONS_NATRON
        // get the list of parameters (name) in the order they should appear in the host viewport
        virtual bool isInViewportParam(const std::string& paramName) const;
#endif

        /// OFX 1.5.1: is the action being built a "thumbnail" render
        /// (kOfxImageEffectPropThumbnailRender in the inArgs of BeginInstanceChanged,
        /// InstanceChanged, BeginSequenceRender, Render, GetRegionOfDefinition,
        /// GetRegionsOfInterest, GetFramesNeeded and IsIdentity)?
        ///
        /// Called by the action wrappers each time they build those inArgs. The default
        /// returns ThumbnailRenderScope::isActive(), i.e. whether a ThumbnailRenderScope(true)
        /// is alive in the calling thread. Hosts that dispatch the actions of one render to
        /// several threads (tiles on a thread pool, the multithread suite...) should override
        /// it to return their own per-render state (e.g. from their own thread-local render
        /// arguments).
        virtual bool isThumbnailRender() const;

        /// OFX 1.5.1: should the BeginSequenceRender and Render actions ask the plug-in to render
        /// without spatial awareness (kOfxImageEffectPropNoSpatialAwareness = "true" in their inArgs)?
        ///
        /// Called by beginRenderAction() and renderAction() each time they build their inArgs. The
        /// default returns false. Hosts that do such renders (e.g. LUT generation) override it to
        /// return their per-render state. "true" is only sent if the plug-in descriptor set
        /// kOfxImageEffectPropNoSpatialAwareness to "true"; for other plug-ins, the spec says the
        /// host "should bypass it for renders that require no spatial awareness".
        virtual bool isNoSpatialAwarenessRender() const;

        /// set kOfxImageEffectPropNoSpatialAwareness in inArgs (which must contain it), according
        /// to isNoSpatialAwarenessRender() and the plug-in descriptor.
        void setNoSpatialAwarenessArg(Property::Set &inArgs) const;

        /// kOfxImageEffectPropBehaviourWhenUnlicensed for the inArgs of BeginSequenceRender and Render
        /// (next OFX release, after 1.5.1): kOfxUnlicensedContinue, kOfxUnlicensedFail, or "" (the
        /// default, and any other value: not sent, which the spec allows). Called from render threads:
        /// must be thread-safe. A host that returns Continue or Fail must handle kOfxStatUnlicensed
        /// from beginRenderAction() and renderAction().
        virtual std::string getBehaviourWhenUnlicensed() const;

        /// add kOfxImageEffectPropBehaviourWhenUnlicensed to inArgs if getBehaviourWhenUnlicensed()
        /// returns kOfxUnlicensedContinue or kOfxUnlicensedFail; leave inArgs unchanged otherwise.
        void setBehaviourWhenUnlicensedArg(Property::Set &inArgs) const;
      };

      ////////////////////////////////////////////////////////////////////////////////
      /// An overlay interact for image effects, derived from one of these to
      /// be an overlay interact
      class OverlayInteract : public Interact::Instance {
      protected :
        /// our image effect instance
        ImageEffect::Instance &_instance;

      public    :
        /// ctor this calls Instance->getOverlayDescriptor to get the descriptor
        OverlayInteract(ImageEffect::Instance &v, int bitDepthPerComponent = 8, bool hasAlpha = false);
      };


    } // namespace ImageEffect

  } // namespace Host

} // namespace OFX

#endif // OFX_IMAGE_EFFECT_H
