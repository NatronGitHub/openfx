// Copyright OpenFX and contributors to the OpenFX project.
// SPDX-License-Identifier: BSD-3-Clause

#if defined(_WIN32) || defined(__WIN32__) || defined(WIN32)
#include <windows.h>
#endif

#ifdef __APPLE__
#include <OpenGL/gl.h>
#else
#include <GL/gl.h>
#endif

#include <stdio.h>
#include <cmath>
#include <sstream>
#include <stdexcept>
#include <string>
#include "ofxGPURender.h" // kOfxStatGPURenderFailed
#include "ofxsImageEffect.h"
#include "ofxsMultiThread.h"
#include "ofxsInteract.h"

#include "../include/ofxsProcessing.H"
#include "../include/ofxsRenderMessage.H"

/** @brief the short name of a field (none, both, lower, upper, single or doubled), for the fieldTest messages */
static const char* fieldText(OFX::FieldEnum field)
{
  switch (field) {
  case OFX::eFieldNone: return "none";
  case OFX::eFieldBoth: return "both";
  case OFX::eFieldLower: return "lower";
  case OFX::eFieldUpper: return "upper";
  case OFX::eFieldSingle: return "single";
  case OFX::eFieldDoubled: return "doubled";
  }
  return "?";
}

static const OfxPointD kBoxSize = {5, 5};

template <class T> 
inline T Minimum(T a, T b) {    return (a < b) ? a : b;}

template <class T> 
inline T Absolute(T a) { return (a < 0) ? -a : a;}

class PositionInteract : public OFX::OverlayInteract 
{
protected :
  enum StateEnum {
    eInActive,
    ePoised,
    ePicked
  };

  StateEnum _state;
  OFX::Double2DParam* _position;
public :
  PositionInteract(OfxInteractHandle handle, OFX::ImageEffect* effect) 
    : OFX::OverlayInteract(handle)
    , _state(eInActive)
  {
    _position = effect->fetchDouble2DParam("widgetPos");
  }

  // overridden functions from OFX::Interact to do things
  virtual bool draw(const OFX::DrawArgs &args);
  virtual bool penMotion(const OFX::PenArgs &args);
  virtual bool penDown(const OFX::PenArgs &args);
  virtual bool penUp(const OFX::PenArgs &args);
  OfxPointD getCanonicalPosition(double time) const
  {
    OfxPointD retVal;
    _position->getValueAtTime(time, retVal.x, retVal.y);
    return retVal; 
  }
  void setCanonicalPosition(double x, double y, double time)
  {
    _position->setValueAtTime(time, x, y);
  }
};

bool PositionInteract::draw(const OFX::DrawArgs &args)
{
  OfxRGBColourF col = { 0.f, 0.f, 0.f };
  switch(_state) 
  {
  case eInActive : col.r = col.g = col.b = 0.0f; break;
  case ePoised   : col.r = col.g = col.b = 0.5f; break;
  case ePicked   : col.r = col.g = col.b = 1.0f; break;
  }

  // make the box a constant size on screen by scaling by the pixel scale
  float dx = (float)(kBoxSize.x / args.pixelScale.x);
  float dy = (float)(kBoxSize.y / args.pixelScale.y);

  // Draw a cross hair, the current coordinate system aligns with the image plane.
  glPushMatrix();

  // draw the bo
  OfxPointD pos = getCanonicalPosition(args.time);
  glColor3f(col.r, col.g, col.b);
  glTranslated(pos.x, pos.y, 0);
  glBegin(GL_POLYGON);
  glVertex2f(-dx, -dy);
  glVertex2f(-dx,  dy);
  glVertex2f( dx,  dy);
  glVertex2f( dx, -dy);
  glEnd();
  glPopMatrix();

  glPushMatrix();
  // draw a complementary outline
  glColor3f(1.0f - col.r, 1.0f - col.g, 1.0f - col.b);
  glTranslated(pos.x, pos.y, 0);
  glBegin(GL_LINE_LOOP);
  glVertex2f(-dx, -dy);
  glVertex2f(-dx,  dy);
  glVertex2f( dx,  dy);
  glVertex2f( dx, -dy);
  glEnd();
  glPopMatrix();

  return true;
}

// overridden functions from OFX::Interact to do things
bool PositionInteract::penMotion(const OFX::PenArgs &args)
{
  // figure the size of the box in cannonical coords
  float dx = (float)(kBoxSize.x / args.pixelScale.x);
  float dy = (float)(kBoxSize.y / args.pixelScale.y);

  OfxPointD pos = getCanonicalPosition(args.time);

  // pen position is in cannonical coords
  OfxPointD penPos = args.penPosition;

  switch(_state) 
  {
  case eInActive : 
  case ePoised   : 
    {
      // are we in the box, become 'poised'
      StateEnum newState;
      penPos.x -= pos.x;
      penPos.y -= pos.y;
      if(Absolute(penPos.x) < dx &&
        Absolute(penPos.y) < dy) {
          newState = ePoised;
      }
      else {
        newState = eInActive;
      }

      if(_state != newState) {
        _state = newState;
        _effect->redrawOverlays();
      }
    }
    break;

  case ePicked   : 
    {
      setCanonicalPosition(penPos.x, penPos.y, args.time);
      _effect->redrawOverlays();
    }
    break;
  }
  return _state != eInActive;
}

bool PositionInteract::penDown(const OFX::PenArgs &args)
{
  penMotion(args);
  if(_state == ePoised) {
    _state = ePicked;
    setCanonicalPosition(args.penPosition.x, args.penPosition.y, args.time);
    _effect->redrawOverlays();
  }

  return _state == ePicked;
}

bool PositionInteract::penUp(const OFX::PenArgs &args)
{
  if(_state == ePicked) 
  {
    _state = ePoised;
    penMotion(args);
    _effect->redrawOverlays();
    return true;
  }
  return false;
}

class GenericTestBase : public OFX::ImageProcessor {
protected :
  OFX::Image *_srcImg;
public :
  GenericTestBase(OFX::ImageEffect &instance): OFX::ImageProcessor(instance), _srcImg(NULL)
  {        
  }
  void setSrcImg(OFX::Image *v) {_srcImg = v;}
};

template <class PIX, int nComponents, int max>
class ImageGenericTester : public GenericTestBase 
{
public :
  ImageGenericTester(OFX::ImageEffect &instance) : GenericTestBase(instance){}
  void multiThreadProcessImages(const OfxRectI& procWindow, const OfxPointD& /*renderScale*/)
  {
    for(int y = procWindow.y1; y < procWindow.y2; y++) 
    {
      if(_effect.abort()) 
        break;
      PIX *dstPix = (PIX *) _dstImg->getPixelAddress(procWindow.x1, y);
      for(int x = procWindow.x1; x < procWindow.x2; x++) 
      {
        PIX *srcPix = (PIX *)  (_srcImg ? _srcImg->getPixelAddress(x, y) : 0);
        if(srcPix) 
        {
          for(int c = 0; c < nComponents; c++)
            dstPix[c] = max - srcPix[c];
        }
        else 
        {
          for(int c = 0; c < nComponents; c++)
            dstPix[c] = 0;
        }
        dstPix += nComponents;
      }
    }
  }
};



template<class TypeCarrier, int kComponents, int kMax>
class Analyser
{
public:
  Analyser(OFX::Clip* srcClip, OFX::DoubleParam* dbl)
  {
    OfxRangeD range = srcClip->getFrameRange();
    for(double d = range.min; d< range.max; ++d)
    {
      OFX::auto_ptr<OFX::Image> src(srcClip->fetchImage(d));
      dbl->setValueAtTime(d, d);
    }
  }
};

////////////////////////////////////////////////////////////////////////////////
/** @brief The plugin that does our work */
class GenericTestPlugin : public OFX::ImageEffect 
{
protected :
  OFX::Clip *dstClip_;
  OFX::Clip *srcClip_;
  OFX::RenderMessage renderMessage_;

public :
  double nestedTime_; ///< the time of the last plug-in edit of keysDouble (keysTest)

  GenericTestPlugin(OfxImageEffectHandle handle) : ImageEffect(handle), dstClip_(NULL), srcClip_(NULL), nestedTime_(0.)
  {
    dstClip_ = fetchClip(kOfxImageEffectOutputClipName);
    srcClip_ = fetchClip(kOfxImageEffectSimpleSourceClipName);
    // the general context's masks, fetched as masked plug-ins do: getDefaultOutputClipComponents()
    // reads only the fetched clips (defaultOutputComponents)
    if (getContext() == OFX::eContextGeneral) {
      fetchClip("Mask");
      fetchClip("Weight");
    }
    // a test of the Support library in hosts that lack kOfxImageEffectInstancePropSequentialRender
    // (on the effect descriptor in Resolve and Nuke; hostDemo --ofx11 has it nowhere): writing its
    // default ("Default - 0") must not fail the instance creation
    setSequentialRender(false);
#ifdef OFX_EXTENSIONS_NUKE
    // the view params, or the Int and Int2D params of their fallback (describeInContext)
    OFX::IntParam* viewChooser = (getParamType("viewChooser") == OFX::eViewChooserParam) ?
                                 fetchViewChooserParam("viewChooser") : fetchIntParam("viewChooser");
    OFX::Int2DParam* viewPair = (getParamType("viewPair") == OFX::eViewPairParam) ?
                                fetchViewPairParam("viewPair") : fetchInt2DParam("viewPair");
    (void)viewChooser->getValue();
    (void)viewPair->getValue();
#endif
    setGPURenderSupport();
  }

  // a test of the Support library and of hosts (gpuRenderTest): the descriptor declares OpenGL,
  // OpenCL (Buffers and Images), Metal (buffers and textures) and CUDA render, and the instance sets them "false" unless gpuRenderTest is checked, as
  // a plug-in does whose parameters choose a path without a GPU kernel. The host must use the
  // instance's values ("An instance inherits the value set on the plug-in descriptor until the
  // plug-in sets this property on the instance", ofxGPURender.h).
  void setGPURenderSupport()
  {
    bool gpu = fetchBooleanParam("gpuRenderTest")->getValue();
#ifdef OFX_EXTENSIONS_NATRON
    // gpuOnlyInChainTest: no GPU render unless the host takes kNatronOfxImageEffectPropGPUOnlyInChain,
    // "a plug-in may take a successful set as the promise that the rule is applied, and otherwise say
    // that it has no GPU render" (ofxNatron.h)
    if (fetchBooleanParam("gpuOnlyInChainTest")->getValue()) {
      const bool taken = setGPUOnlyInChain(true);
      gpu = gpu && taken;
      sendMessage(OFX::Message::eMessageMessage, "", taken ? "GPU only in chain: taken" : "GPU only in chain: refused");
    }
#endif
#ifdef OFX_SUPPORTS_OPENGLRENDER
    setSupportsOpenGLRender(gpu);
#endif
    setSupportsOpenCLRender(gpu);
    setSupportsOpenCLImagesRender(gpu);
    setSupportsMetalRender(gpu);
    setSupportsMetalTextureRender(gpu);
    setSupportsCudaRender(gpu);
    setSupportsCudaStream(gpu);
  }

  /* two tests of the Support library in hosts that lack a feature: neither may fail the action */
  virtual void getClipPreferences(OFX::ClipPreferencesSetter &clipPreferences)
  {
    // the output PAR is the source's: in a host without multiple clip PARs
    // (kOfxImageEffectPropSupportsMultipleClipPARs 0, e.g. VEGAS and hostDemo), the Support library
    // doesn't write it ("the plugin may not remap them", ofxClipPreferences.rst)
    clipPreferences.setPixelAspectRatio(*dstClip_, srcClip_->getPixelAspectRatio());
    // a test hook: requests that a host ignores on the mandated clips in the paint context ("a
    // plugin cannot change any of the pixel preferences of any of the clips",
    // ofxImageEffectContexts.rst) and, for the components, in the filter context ("mandated input
    // clips cannot have their component types remapped, nor can the output",
    // ofxClipPreferences.rst), but applies on the optional Extra; the output PAR needs a host and
    // a plug-in with multiple clip PARs
    if (fetchBooleanParam("clipPreferencesRequest")->getValue()) {
      for (OFX::Clip *clip : { srcClip_, fetchClip("Extra"), dstClip_ }) {
        clipPreferences.setClipComponents(*clip, OFX::ePixelComponentAlpha);
        clipPreferences.setClipBitDepth(*clip, OFX::eBitDepthFloat);
      }
      clipPreferences.setPixelAspectRatio(*dstClip_, 2.);
    }
    // a test hook of the Support library: the Output gets getDefaultOutputClipComponents()
    // (test_context_clip_preferences.py: the general context's masks), which reads only the
    // fetched clips; a host applies it only in the general context
    if (fetchBooleanParam("defaultOutputComponents")->getValue()) {
      clipPreferences.setClipComponents(*dstClip_, getDefaultOutputClipComponents());
    }
    // a test hook, as NoOp's Set Field Order: outputFieldingTest, which exists only in a host that
    // lets a plug-in set the output fielding (kOfxImageEffectPropSetableFielding), sets it to
    // lower (1) or upper (2); forceOutputFieldingTest does it in any host, which HostSupport ignores
    // when the host says 0, and may also set both (3), a value that a field order can't have
    int fielding = fetchIntParam("forceOutputFieldingTest")->getValue();
    if (fielding == 0 && paramExists("outputFieldingTest")) {
      fielding = fetchIntParam("outputFieldingTest")->getValue();
    }
    if (fielding != 0) {
      clipPreferences.setOutputFielding(fielding == 1 ? OFX::eFieldLower :
                                        fielding == 2 ? OFX::eFieldUpper : OFX::eFieldBoth);
    }
    // a test hook: forceOutputFrameRateTest, when positive, sets the output frame rate, which
    // HostSupport ignores when the host's kOfxImageEffectPropSetableFrameRate is 0
    const double frameRate = fetchDoubleParam("forceOutputFrameRateTest")->getValue();
    if (frameRate > 0.) {
      clipPreferences.setOutputFrameRate(frameRate);
    }
#ifdef OFX_EXTENSIONS_NATRON
    // a test hook: outputFormatTest 2 sets the output format (kOfxImageClipPropFormat, a Natron
    // extension), which the render then reports
    if (fetchIntParam("outputFormatTest")->getValue() == 2) {
      const OfxRectI format = { -10, -20, 300, 200 };
      clipPreferences.setOutputFormat(format);
    }
#endif
    // kOfxParamPropDefaultCoordinateSystem (OFX 1.2) is canonical in a host without it
    // (hostDemo --ofx11 or --no-normalised-defaults)
    OFX::DefaultCoordinateSystemEnum coords;
    fetchDouble2DParam("widgetPos")->getDefaultCoordinateSystem(coords);
    (void)coords;
  }

  /* a test hook of the host, in the general context: the time domain is the frame range that the
     host gives the optional Extra clip, connected or not (hostDemo's file:...~first,last and
     --unconnected-frame-range; a real plug-in ignores a disconnected clip's range) */
  virtual bool getTimeDomain(OfxRangeD &range)
  {
    if (getContext() != OFX::eContextGeneral) {
      return false;
    }
    range = fetchClip("Extra")->getFrameRange();
    return true;
  }

  /* test hooks of the host, as messages, never an identity: fieldTest sends the field that
     isIdentity gets; identityPlaneTest (the image-plane extension) the plane it gets
     (kOfxImageEffectPropIdentityPlane), "none" if it gets none or an empty one */
  virtual bool isIdentity(const OFX::IsIdentityArguments &args, OFX::Clip *& /*identityClip*/,
                          double & /*identityTime*/
#ifdef OFX_EXTENSIONS_NUKE
                          , int & /*identityView*/, std::string & /*identityPlane*/
#endif
                          )
  {
    if (fetchBooleanParam("fieldTest")->getValue()) {
      sendMessage(OFX::Message::eMessageMessage, "", std::string("isIdentity field: ") + fieldText(args.fieldToRender));
    }
#ifdef OFX_EXTENSIONS_NUKE
    if (fetchBooleanParam("identityPlaneTest")->getValue()) {
      sendMessage(OFX::Message::eMessageMessage, "",
                  "identity plane: " + (args.plane.empty() ? std::string("none") : args.plane));
    }
#endif
    return false;
  }

#ifdef OFX_EXTENSIONS_NUKE
  /* a test hook of the Support library's GetClipComponents action (hostDemo --multiplane):
     clipComponentsTest 0 is the default implementation (kOfxStatReplyDefault), 1 fails before
     setting anything, 2 asks for the colour plane on Source and Output with Source as the
     pass-through clip, 3 succeeds without setting anything, 4 sets what 2 sets, then fails */
  virtual OfxStatus getClipComponents(const OFX::ClipComponentsArguments &args,
                                      OFX::ClipComponentsSetter &clipComponents)
  {
    const int mode = fetchIntParam("clipComponentsTest")->getValue();
    switch (mode) {
      case 1:
        return kOfxStatFailed;
      case 2:
      case 4:
        clipComponents.addClipPlane(*srcClip_, kFnOfxImagePlaneColour);
        clipComponents.addClipPlane(*dstClip_, kFnOfxImagePlaneColour);
        clipComponents.setPassThroughClip(srcClip_, args.time, args.view);
        return (mode == 4) ? kOfxStatFailed : kOfxStatOK;
      case 3:
        return kOfxStatOK;
      default:
        return ImageEffect::getClipComponents(args, clipComponents);
    }
  }
#endif

  virtual void render(const OFX::RenderArguments &args);
  void setupAndProcess(GenericTestBase &, const OFX::RenderArguments &args);
  template <int nComponents> void renderComponents(const OFX::RenderArguments &args);

  // A test of the host's keyframe functions (paramSetValueAtTime, paramGetNumKeys, paramGetKeyTime,
  // paramGetKeyIndex, paramDeleteKey, paramDeleteAllKeys, paramGetValueAtTime, paramGetDerivative,
  // paramGetIntegral), for a host that interpolates linearly (hostDemo): returns "" if all is as
  // expected, else what isn't.
  std::string keysTest(double time)
  {
    std::ostringstream err;
#   define KEYS_CHECK(cond) do { if (!(cond)) { err << #cond << "; "; } } while (0)
#   define KEYS_NEAR(a, b) KEYS_CHECK(std::fabs((a) - (b)) < 1e-9)
    try {
      // the timeline is at the time of the action
      KEYS_NEAR(timeLineGetTime(), time);

      OFX::DoubleParam* d = fetchDoubleParam("keysDouble");
      d->deleteAllKeys();
      KEYS_CHECK(d->getNumKeys() == 0);
      KEYS_NEAR(d->differentiate(5.), 0.); // no key
      d->setValueAtTime(0., 1.);
      KEYS_NEAR(d->differentiate(5.), 0.); // one key
      KEYS_NEAR(d->integrate(2., 5.), 3.);
      d->setValueAtTime(10., 3.);
      d->setValueAtTime(4., 2.);
      KEYS_CHECK(d->getNumKeys() == 3);
      KEYS_NEAR(d->getKeyTime(0), 0.);
      KEYS_NEAR(d->getKeyTime(1), 4.);
      KEYS_NEAR(d->getKeyTime(2), 10.);
      bool outOfRange = false;
      try {
        d->getKeyTime(3);
      } catch (const std::out_of_range&) {
        outOfRange = true;
      }
      KEYS_CHECK(outOfRange);
      KEYS_CHECK(d->getKeyIndex(4., OFX::eKeySearchNear) == 1);
      KEYS_CHECK(d->getKeyIndex(4. + 5e-5, OFX::eKeySearchNear) == 1); // "some small delta"
      KEYS_CHECK(d->getKeyIndex(5., OFX::eKeySearchNear) == -1);
      KEYS_CHECK(d->getKeyIndex(5., OFX::eKeySearchForwards) == 2);
      KEYS_CHECK(d->getKeyIndex(5., OFX::eKeySearchBackwards) == 1);
      KEYS_CHECK(d->getKeyIndex(10., OFX::eKeySearchForwards) == -1);
      KEYS_CHECK(d->getKeyIndex(0., OFX::eKeySearchBackwards) == -1);
      KEYS_NEAR(d->getValueAtTime(2.), 1.5);
      KEYS_NEAR(d->getValueAtTime(7.), 2.5);
      KEYS_NEAR(d->getValueAtTime(-5.), 1.);
      KEYS_NEAR(d->getValueAtTime(20.), 3.);
      KEYS_NEAR(d->differentiate(2.), 0.25);
      KEYS_NEAR(d->differentiate(7.), 1. / 6.);
      KEYS_NEAR(d->differentiate(20.), 0.);
      KEYS_NEAR(d->integrate(0., 4.), 6.);
      KEYS_NEAR(d->integrate(-2., 0.), 2.);
      KEYS_NEAR(d->integrate(4., 0.), -6.);
      KEYS_NEAR(d->integrate(2., 7.), 1.75 * 2. + 2.25 * 3.); // across the key at 4
      d->setValueAtTime(4. + 5e-5, 2.5); // the same key
      KEYS_CHECK(d->getNumKeys() == 3);
      KEYS_NEAR(d->getValueAtTime(4.), 2.5);
      d->deleteKeyAtTime(4.);
      KEYS_CHECK(d->getNumKeys() == 2);
      KEYS_NEAR(d->getValueAtTime(5.), 2.);
      d->deleteKeyAtTime(5.); // no key there: fails quietly
      KEYS_CHECK(d->getNumKeys() == 2);
      // paramSetValue on a parameter with keys: the key at the current time, and the plug-in's
      // instanceChanged for its own change is at that time too
      nestedTime_ = -1e9;
      d->setValue(7.);
      KEYS_NEAR(d->getValueAtTime(time), 7.);
      KEYS_CHECK(d->getKeyIndex(time, OFX::eKeySearchNear) >= 0);
      KEYS_NEAR(nestedTime_, time);
      // deleteAllKeys: the value at the current time stays
      d->deleteAllKeys();
      d->setValueAtTime(0., 1.);
      d->setValueAtTime(10., 3.);
      const double atTime = d->getValueAtTime(time);
      d->deleteAllKeys();
      KEYS_CHECK(d->getNumKeys() == 0);
      KEYS_NEAR(d->getValueAtTime(-100.), atTime);
      KEYS_NEAR(d->getValueAtTime(100.), atTime);
      // deleting the last key: its value stays
      d->setValueAtTime(2., 5.);
      d->deleteKeyAtTime(2.);
      KEYS_CHECK(d->getNumKeys() == 0);
      KEYS_NEAR(d->getValueAtTime(100.), 5.);

      OFX::IntParam* i = fetchIntParam("keysInt");
      i->deleteAllKeys();
      i->setValueAtTime(0., 0);
      i->setValueAtTime(10., 5);
      KEYS_CHECK(i->getValueAtTime(3.) == 2); // 1.5, rounded
      KEYS_CHECK(i->getValueAtTime(10.) == 5);

      OFX::BooleanParam* b = fetchBooleanParam("keysBool");
      b->deleteAllKeys();
      b->setValueAtTime(0., false);
      b->setValueAtTime(10., true);
      KEYS_CHECK(!b->getValueAtTime(9.)); // held
      KEYS_CHECK(b->getValueAtTime(10.));

      OFX::ChoiceParam* c = fetchChoiceParam("keysChoice");
      c->deleteAllKeys();
      c->setValueAtTime(0., 0);
      c->setValueAtTime(10., 2);
      int ci = -1;
      c->getValueAtTime(9., ci);
      KEYS_CHECK(ci == 0); // held
      c->getValueAtTime(10., ci);
      KEYS_CHECK(ci == 2);

      OFX::RGBParam* rgb = fetchRGBParam("keysRGB");
      rgb->deleteAllKeys();
      rgb->setValueAtTime(0., 0., 0., 0.);
      rgb->setValueAtTime(10., 1., 2., 3.);
      double r, g, bl;
      rgb->getValueAtTime(5., r, g, bl);
      KEYS_NEAR(r, 0.5); KEYS_NEAR(g, 1.); KEYS_NEAR(bl, 1.5);

      // the derivative and integral of a 2D double (Support has them for 1D and 2D doubles)
      OFX::Double2DParam* xy = fetchDouble2DParam("keys2D");
      xy->deleteAllKeys();
      xy->setValueAtTime(0., 0., 0.);
      xy->setValueAtTime(10., 1., 2.);
      double x, y;
      xy->differentiate(5., x, y);
      KEYS_NEAR(x, 0.1); KEYS_NEAR(y, 0.2);
      xy->integrate(0., 10., x, y);
      KEYS_NEAR(x, 5.); KEYS_NEAR(y, 10.);
    } catch (const std::exception& e) {
      err << "exception: " << e.what() << "; ";
    }
#   undef KEYS_NEAR
#   undef KEYS_CHECK
    return err.str();
  }
  // editTest (hostDemo's -s @begin-edit and @end-edit): a successful instance edit action shows
  // editTest while an edit is open (setIsSecret(false)), and hides it when it ends; editTest 1 makes
  // kOfxActionBeginInstanceEdit fail (kOfxStatFailed), 2 kOfxActionEndInstanceEdit
  virtual void beginEdit()
  {
    OFX::IntParam* editTest = fetchIntParam("editTest");
    if (editTest->getValue() == 1) {
      OFX::throwSuiteStatusException(kOfxStatFailed);
    }
    editTest->setIsSecret(false);
  }
  virtual void endEdit()
  {
    OFX::IntParam* editTest = fetchIntParam("editTest");
    if (editTest->getValue() == 2) {
      OFX::throwSuiteStatusException(kOfxStatFailed);
    }
    editTest->setIsSecret(true);
  }

  void changedParam(const OFX::InstanceChangedArgs &args, const std::string &paramName)
  {
    if(paramName=="gpuRenderTest" || paramName=="gpuOnlyInChainTest")
    {
      setGPURenderSupport();
    }
    else if(paramName=="enableTest")
    {
      OFX::ChoiceParam* choice  = fetchChoiceParam("enableTest");
      OFX::DoubleParam* dbl = fetchDoubleParam("enableDbl");
      int value = 0;
      choice->getValueAtTime(args.time, value);
      dbl->setEnabled(value ==0 );
    }
    else if(paramName=="pbButton")
    {
      sendMessage(OFX::Message::eMessageMessage, "", "Push Button Pressed - TestPassed!");
    }
    else if(paramName=="messageText")
    {
      // the text is sent as a message, as is, even with printf conversions in it (Support passes
      // it as a "%s" argument of the message suite's format)
      std::string text;
      fetchStringParam("messageText")->getValue(text);
      sendMessage(OFX::Message::eMessageMessage, "", text);
      setPersistentMessage(OFX::Message::eMessageWarning, "", text);
    }
    else if(paramName=="keysDouble" && args.reason == OFX::eChangePluginEdit)
    {
      nestedTime_ = args.time; // (keysTest: the time of the instanceChanged of its own change)
    }
    else if(paramName=="keysTest")
    {
      const std::string err = keysTest(args.time);
      sendMessage(OFX::Message::eMessageMessage, "", err.empty() ? "Keys test passed" : "Keys test FAILED: " + err);
    }
#ifdef OFX_EXTENSIONS_NUKE
    else if(paramName=="viewsTest")
    {
      // the views of the host (the Nuke extension's plane suite), then what the name of the view
      // after the last gives: "views: left, right; view 2: kOfxStatErrBadIndex"
      const int n = getViewCount();
      std::string text = "views:";
      for (int i = 0; i < n; ++i) {
        text += (i == 0 ? " " : ", ") + getViewName(i);
      }
      text += "; view " + std::to_string(n) + ": ";
      try {
        text += '"' + getViewName(n) + '"';
      } catch (const OFX::Exception::Suite& e) {
        text += OFX::mapStatusToString(e.status());
      }
      sendMessage(OFX::Message::eMessageMessage, "", text);
    }
#endif
    else if(paramName=="widgetPos")
    {
      redrawOverlays();
    }
    else if(paramName == "analyseButton")
    {
      OFX::BitDepthEnum       dstBitDepth    = srcClip_->getPixelDepth();
      OFX::PixelComponentEnum dstComponents  = srcClip_->getPixelComponents();
      OFX::DoubleParam* dbl = fetchDoubleParam("analysisParam");

      if(dstComponents == OFX::ePixelComponentRGBA) 
      {
        switch(dstBitDepth) 
        {
        case OFX::eBitDepthUByte : 
          {
            Analyser<unsigned char, 4, 255> analyse(srcClip_, dbl);
            break;
          }
        case OFX::eBitDepthUShort :
          {
            Analyser<unsigned short, 4, 65535> analyse(srcClip_, dbl);
            break;
          }
        case OFX::eBitDepthFloat :
          {
            Analyser<float, 4, 1> analyse(srcClip_, dbl);
            break;
          }
        default :
          OFX::throwSuiteStatusException(kOfxStatErrUnsupported);
        }
      }
      else 
      {
        switch(dstBitDepth) 
        {
        case OFX::eBitDepthUByte :
          {
            Analyser<unsigned char, 1, 255> analyse(srcClip_, dbl);
            break;
          }
        case OFX::eBitDepthUShort :
          {
            Analyser<unsigned short, 1, 65535> analyse(srcClip_, dbl);
            break;
          }
        case OFX::eBitDepthFloat : 
          {
            Analyser<float, 1, 1> analyse(srcClip_, dbl);
            break;
          }
        default :
          OFX::throwSuiteStatusException(kOfxStatErrUnsupported);
        }
      }
    }
  }
};


void GenericTestPlugin::setupAndProcess(GenericTestBase &processor, const OFX::RenderArguments &args)
{
  // the output image: it must exist, with the clip's depth and components
  OFX::auto_ptr<OFX::Image> dst(renderMessage_.fetchOutput(*this, *dstClip_, args));
  OFX::auto_ptr<OFX::Image> src(srcClip_->fetchImage(args.time));

  if(src.get()) {
    renderMessage_.checkSource(*this, *src, *dst);
    checkBadRenderScaleOrField(src, args);
  }

  // the images are right: remove the message of an earlier failed render
  renderMessage_.clear(*this);

  processor.setDstImg(dst.get());
  processor.setSrcImg(src.get());
  processor.setRenderWindow(args.renderWindow, args.renderScale);
  processor.process();
}


void GenericTestPlugin::render(const OFX::RenderArguments &args)
{
  // gpuRenderTest: Tester has no GPU kernel. A GPU render fails as a GPU failure, after which the
  // host may render on the CPU ("kOfxStatGPURenderFailed", ofxGPURender.h); with
  // gpuRenderWritesNothing, it succeeds without writing the output
  bool gpuRender = args.isEnabledOpenCLRender || args.isEnabledMetalRender ||
                   args.isEnabledMetalTextureRender || args.isEnabledCudaRender;
#ifdef OFX_SUPPORTS_OPENGLRENDER
  gpuRender = gpuRender || args.openGLEnabled;
#endif
  if (gpuRender) {
    if (fetchBooleanParam("gpuRenderWritesNothing")->getValue()) {
      return;
    }
    OFX::throwSuiteStatusException(kOfxStatGPURenderFailed);
  }
  // a test of hosts: paramGetValue during a render is the value at the render's time
  {
    OFX::DoubleParam* keysDouble = fetchDoubleParam("keysDouble");
    if (std::fabs(keysDouble->getValue() - keysDouble->getValueAtTime(args.time)) > 1e-9) {
      // (clear an earlier render error first: otherwise setupAndProcess() would remove this message)
      renderMessage_.clear(*this);
      setPersistentMessage(OFX::Message::eMessageError, "", "render: paramGetValue isn't the value at the render's time");
    }
  }
  // a test hook of the host: fieldTest sends, at each render, the field to render, the field
  // order of the Source, Extra and Output clips, and the field of the Source image
  if (fetchBooleanParam("fieldTest")->getValue()) {
    OFX::auto_ptr<OFX::Image> src(srcClip_->isConnected() ? srcClip_->fetchImage(args.time) : NULL);
    OFX::Clip* extra = fetchClip("Extra");
    std::ostringstream text;
    text << "render field: " << fieldText(args.fieldToRender)
         << "; field order: Source " << fieldText(srcClip_->getFieldOrder())
         << ", Extra " << fieldText(extra->getFieldOrder())
         << ", Output " << fieldText(dstClip_->getFieldOrder())
         << "; Source image field: " << (src.get() ? fieldText(src->getField()) : "-");
    sendMessage(OFX::Message::eMessageMessage, "", text.str());
  }
#ifdef OFX_EXTENSIONS_NATRON
  // a test hook: outputFormatTest 1 or 2 sends the output clip's format as a message, at each render
  if (fetchIntParam("outputFormatTest")->getValue() != 0) {
    OfxRectI format;
    dstClip_->getFormat(format);
    std::ostringstream text;
    text << "output format: " << format.x1 << "," << format.y1 << "," << format.x2 << "," << format.y2;
    sendMessage(OFX::Message::eMessageMessage, "", text.str());
  }
#endif
  // a test of the Support library, intentional: the progressUpdate() and progressEnd() after
  // progressEnd() must not reach the host ("\post - you can no longer call progressUpdate on the
  // instance", ofxProgress.h); Support/Plugins/tests/regression/test_tester.py checks it in
  // hostDemo's report.
  // A host such as Natron may briefly show a progress for each render of this sample.
  progressStart("Tester render", "TesterRenderProgress");
  progressUpdate(0.5);
  progressEnd();
  progressUpdate(1.);
  progressEnd();

  // (RGB in the general context only)
  switch (dstClip_->getPixelComponents()) {
  case OFX::ePixelComponentRGBA:
    renderComponents<4>(args);
    break;
  case OFX::ePixelComponentRGB:
    renderComponents<3>(args);
    break;
  default:
    renderComponents<1>(args);
    break;
  }
}

template <int nComponents>
void GenericTestPlugin::renderComponents(const OFX::RenderArguments &args)
{
  switch (dstClip_->getPixelDepth()) {
  case OFX::eBitDepthUByte: {
    ImageGenericTester<unsigned char, nComponents, 255> fred(*this);
    setupAndProcess(fred, args);
    break;
  }
  case OFX::eBitDepthUShort: {
    ImageGenericTester<unsigned short, nComponents, 65535> fred(*this);
    setupAndProcess(fred, args);
    break;
  }
  case OFX::eBitDepthFloat: {
    ImageGenericTester<float, nComponents, 1> fred(*this);
    setupAndProcess(fred, args);
    break;
  }
  default:
    OFX::throwSuiteStatusException(kOfxStatErrUnsupported);
  }
}

class PositionOverlayDescriptor : public OFX::DefaultEffectOverlayDescriptor<PositionOverlayDescriptor, PositionInteract> {};

mDeclarePluginFactory(GenericTestExamplePluginFactory, {}, {});

// an optional Alpha mask input, which the plug-in doesn't read
static void defineMask(OFX::ImageEffectDescriptor &desc, const char *name)
{
  OFX::ClipDescriptor *maskClip = desc.defineClip(name);
  maskClip->addSupportedComponent(OFX::ePixelComponentAlpha);
  maskClip->setOptional(true);
  maskClip->setSupportsTiles(true);
  maskClip->setIsMask(true);
}

using namespace OFX;
void GenericTestExamplePluginFactory::describe(OFX::ImageEffectDescriptor &desc)
{
  desc.setLabels("GenericTest", "GenericTest", "GenericTest");
  desc.setPluginGrouping("OFX");
  desc.addSupportedContext(eContextFilter);
  // (a host's default clip preferences in the paint context: HostSupport/python/tests)
  desc.addSupportedContext(eContextPaint);
  // (the general context's default Output components with masks: the same tests)
  desc.addSupportedContext(eContextGeneral);
  desc.addSupportedBitDepth(eBitDepthUByte);
  desc.addSupportedBitDepth(eBitDepthUShort);
  desc.addSupportedBitDepth(eBitDepthFloat);

  desc.setSingleInstance(false);
  desc.setHostFrameThreading(false);
  desc.setSupportsMultiResolution(true);
  desc.setSupportsTiles(true);
  desc.setTemporalClipAccess(false);
  desc.setRenderTwiceAlways(false);
  desc.setSupportsMultipleClipPARs(false);

  // gpuRenderTest: GPU render on the descriptor, which the instance turns off unless
  // gpuRenderTest is checked (setGPURenderSupport())
#ifdef OFX_SUPPORTS_OPENGLRENDER
  desc.setSupportsOpenGLRender(true);
#endif
  desc.setSupportsOpenCLRender(true);
  desc.setSupportsOpenCLImagesRender(true);
  desc.setSupportsMetalRender(true);
  desc.setSupportsMetalTextureRender(true);
  desc.setSupportsCudaRender(true);
  desc.setSupportsCudaStream(true);
#ifdef OFX_EXTENSIONS_NATRON
  // test_gpu_only_in_chain: taken only by a host that applies the rule of this property (hostDemo
  // --gpu-only-in-chain), whose describe JSON then has it
  desc.setGPUOnlyInChain(true);
#endif

  desc.setOverlayInteractDescriptor( new PositionOverlayDescriptor);
}

void GenericTestExamplePluginFactory::describeInContext(OFX::ImageEffectDescriptor &desc, OFX::ContextEnum context)
{
  // the general context's masks, which the plug-in doesn't read: Mask is described and named
  // before the Source, Weight after it (the hosts' default Output components leave the masks out
  // whatever their order, test_context_clip_preferences.py); the Source and the Output take RGB
  // there too
  const bool general = context == eContextGeneral;
  if (general) {
    defineMask(desc, "Mask");
  }

  ClipDescriptor *srcClip = desc.defineClip(kOfxImageEffectSimpleSourceClipName);
  srcClip->addSupportedComponent(ePixelComponentRGBA);
  if (general) {
    srcClip->addSupportedComponent(ePixelComponentRGB);
  }
  srcClip->addSupportedComponent(ePixelComponentAlpha);
  srcClip->setTemporalClipAccess(false);
  srcClip->setSupportsTiles(true);
  srcClip->setIsMask(false);

  // the paint context's mandated Brush, which the plug-in doesn't read ("the only component
  // type it supports is 'alpha'", ofxImageEffectContexts.rst)
  if (context == eContextPaint) {
    ClipDescriptor *brushClip = desc.defineClip("Brush");
    brushClip->addSupportedComponent(ePixelComponentAlpha);
    brushClip->setSupportsTiles(true);
    brushClip->setIsMask(true);
  }
  if (general) {
    defineMask(desc, "Weight");
  }

  // an optional input that the plug-in fetches no images from: the host's default Output components are the
  // Source's, whatever this clip's (ofxImageEffectContexts.rst, the filter context: "a plugin cannot
  // change the component type of the *Output* clip, it will always be the same as the *Source*
  // clip"; the paint context: "the component type of *Source* and *Output* will always be the
  // same"; HostSupport/examples/tests/functional/test_hostdemo_cli.py,
  // HostSupport/python/tests/functional/test_context_clip_preferences.py)
  ClipDescriptor *extraClip = desc.defineClip("Extra");
  extraClip->addSupportedComponent(ePixelComponentRGBA);
  extraClip->addSupportedComponent(ePixelComponentAlpha);
  extraClip->setOptional(true);
  extraClip->setSupportsTiles(true);

  ClipDescriptor *dstClip = desc.defineClip(kOfxImageEffectOutputClipName);
  dstClip->addSupportedComponent(ePixelComponentRGBA);
  if (general) {
    dstClip->addSupportedComponent(ePixelComponentRGB);
  }
  dstClip->addSupportedComponent(ePixelComponentAlpha);
  dstClip->setSupportsTiles(true);

  DoubleParamDescriptor *param1 = desc.defineDoubleParam("MinMaxTest");
  param1->setLabels("Min/Max Test", "Min/Max Test", "Min/Max Test");
  param1->setScriptName("minMaxTest");
  param1->setHint("A double parameter to illustrate visual min/max.");
  param1->setDefault(50.0);
  param1->setRange(-1000, 1000);
  param1->setDisplayRange(-1000, 1000);
  param1->setDoubleType(eDoubleTypePlain);

  ChoiceParamDescriptor* param2 = desc.defineChoiceParam("enableTest");
  param2->setLabels("Enabler", "Enabler", "Enabler");
  param2->appendOption("Enable parameter", "Enable parameter");
  param2->appendOption("Disable parameter", "Disable parameter");

  DoubleParamDescriptor *param3 = desc.defineDoubleParam("enableDbl");
  param3->setLabels("Enabled by Enabler", "Enabled by Enabler", "Enabled by Enabler");


  BooleanParamDescriptor* bparam = desc.defineBooleanParam("Insignificant");
  bparam->setLabels("Insignificant", "Insignificant", "Insignificant");
  bparam->setHint("Shouldn't cause a re-render.");
  bparam->setEvaluateOnChange(false);

  // test_context_clip_preferences.py, test_hostdemo_cli.py: getClipPreferences requests Alpha
  // float on Source, Extra and Output, and an output PAR of 2 (a clip preferences slave param, so
  // that a host that sets it after the instance creation, as hostDemo, runs the action again)
  BooleanParamDescriptor* clipPrefsRequest = desc.defineBooleanParam("clipPreferencesRequest");
  clipPrefsRequest->setLabels("Clip Preferences Request", "Clip Preferences Request", "Clip Preferences Request");
  clipPrefsRequest->setHint("Request Alpha float images on Source, Extra and Output, and an output PAR of 2, in "
                            "the clip preferences.");
  clipPrefsRequest->setAnimates(false);
  clipPrefsRequest->setIsSecret(true);
  desc.addClipPreferencesSlaveParam(*clipPrefsRequest);

  // test_context_clip_preferences.py: getClipPreferences sets the Output components to the
  // Support library's getDefaultOutputClipComponents()
  BooleanParamDescriptor* defaultOutputComps = desc.defineBooleanParam("defaultOutputComponents");
  defaultOutputComps->setLabels("Default Output Components", "Default Output Components",
                                "Default Output Components");
  defaultOutputComps->setHint("Set the Output components to the Support library's default, in the clip "
                              "preferences.");
  defaultOutputComps->setAnimates(false);
  defaultOutputComps->setIsSecret(true);

#ifdef OFX_EXTENSIONS_NATRON
  // test_output_format.py, test_hostdemo_renders.py, test_graphhost.py, test_hostdemo_alone.py: 1
  // sends the output clip's format (kOfxImageClipPropFormat) as a message at each render; 2 also
  // sets it to -10,-20,300,200 in the clip preferences
  IntParamDescriptor* outputFormatTest = desc.defineIntParam("outputFormatTest");
  outputFormatTest->setLabels("Output Format Test", "Output Format Test", "Output Format Test");
  outputFormatTest->setHint("1: send the output format as a message at each render; 2: also set it to "
                            "-10,-20,300,200 in the clip preferences.");
  outputFormatTest->setRange(0, 2);
  outputFormatTest->setAnimates(false);
  outputFormatTest->setIsSecret(true);
  desc.addClipPreferencesSlaveParam(*outputFormatTest);
#endif

#ifdef OFX_EXTENSIONS_NUKE
  // test_hostdemo_renders.py: isIdentity sends the plane it gets (kOfxImageEffectPropIdentityPlane)
  // as a message, "identity plane: none" without one (e.g. hostDemo --ofx14)
  BooleanParamDescriptor* identityPlaneTest = desc.defineBooleanParam("identityPlaneTest");
  identityPlaneTest->setLabels("Identity Plane Test", "Identity Plane Test", "Identity Plane Test");
  identityPlaneTest->setHint("Send the plane that isIdentity gets as a message.");
  identityPlaneTest->setAnimates(false);
  identityPlaneTest->setIsSecret(true);

  // test_hostdemo_renders.py: what getClipComponents does (hostDemo --multiplane)
  IntParamDescriptor* clipComponentsTest = desc.defineIntParam("clipComponentsTest");
  clipComponentsTest->setLabels("Clip Components Test", "Clip Components Test", "Clip Components Test");
  clipComponentsTest->setHint("What the GetClipComponents action does: 0, the default; 1, fail before setting "
                              "anything; 2, the colour plane on Source and Output, Source passed through; 3, "
                              "succeed without setting anything; 4, set what 2 sets, then fail.");
  clipComponentsTest->setRange(0, 4);
  clipComponentsTest->setDisplayRange(0, 4);
  clipComponentsTest->setAnimates(false);
  clipComponentsTest->setIsSecret(true);
#endif

  // test_field_order.py: messages with the field that isIdentity and render get, the clips' field
  // orders and the Source image's field (hostDemo --field-order and --field-to-render)
  BooleanParamDescriptor* fieldTest = desc.defineBooleanParam("fieldTest");
  fieldTest->setLabels("Field Test", "Field Test", "Field Test");
  fieldTest->setHint("Send the field to render, the field orders of the clips and the field of the "
                     "Source image as messages, in isIdentity and render.");
  fieldTest->setAnimates(false);
  fieldTest->setIsSecret(true);

  // test_field_order.py: as NoOp's Set Field Order, only in a host with
  // kOfxImageEffectPropSetableFielding 1 (hostDemo --setable-fielding): 1 or 2 sets the output
  // fielding to lower or upper in getClipPreferences
  if (getImageEffectHostDescription()->supportsSetableFielding) {
    IntParamDescriptor* outputFieldingTest = desc.defineIntParam("outputFieldingTest");
    outputFieldingTest->setLabels("Output Fielding Test", "Output Fielding Test", "Output Fielding Test");
    outputFieldingTest->setHint("0: leave the output fielding; 1: set it to lower; 2: set it to upper, in "
                                "the clip preferences.");
    outputFieldingTest->setRange(0, 2);
    outputFieldingTest->setAnimates(false);
    outputFieldingTest->setIsSecret(true);
    desc.addClipPreferencesSlaveParam(*outputFieldingTest);
  }
  // the same in any host: test_field_order.py checks that HostSupport ignores it, with a warning,
  // when the host's kOfxImageEffectPropSetableFielding is 0
  IntParamDescriptor* forceOutputFieldingTest = desc.defineIntParam("forceOutputFieldingTest");
  forceOutputFieldingTest->setLabels("Force Output Fielding Test", "Force Output Fielding Test",
                                     "Force Output Fielding Test");
  forceOutputFieldingTest->setHint("As Output Fielding Test, whatever the host's kOfxImageEffectPropSetableFielding; "
                                   "3 sets both, which isn't a field order.");
  forceOutputFieldingTest->setRange(0, 3);
  forceOutputFieldingTest->setAnimates(false);
  forceOutputFieldingTest->setIsSecret(true);
  desc.addClipPreferencesSlaveParam(*forceOutputFieldingTest);
  // test_hostdemo_cli.py, test_output_frame_rate.py: when positive, the output frame rate that
  // getClipPreferences sets, whatever the host's kOfxImageEffectPropSetableFrameRate
  DoubleParamDescriptor* forceOutputFrameRateTest = desc.defineDoubleParam("forceOutputFrameRateTest");
  forceOutputFrameRateTest->setLabels("Force Output Frame Rate Test", "Force Output Frame Rate Test",
                                      "Force Output Frame Rate Test");
  forceOutputFrameRateTest->setHint("When positive, the output frame rate that the clip preferences set, whatever "
                                    "the host's kOfxImageEffectPropSetableFrameRate.");
  forceOutputFrameRateTest->setRange(0., 1000.);
  forceOutputFrameRateTest->setAnimates(false);
  forceOutputFrameRateTest->setIsSecret(true);
  desc.addClipPreferencesSlaveParam(*forceOutputFrameRateTest);

  // test_hostdemo_cli.py: the instance's GPU render support (setGPURenderSupport())
  BooleanParamDescriptor* gpuRenderTest = desc.defineBooleanParam("gpuRenderTest");
  gpuRenderTest->setLabels("GPU Render Test", "GPU Render Test", "GPU Render Test");
  gpuRenderTest->setHint("Keep the OpenGL, OpenCL, Metal and CUDA render support (and OpenCL Images, Metal textures) of the descriptor on the instance "
                         "(unchecked: the instance sets them to false). Tester has no GPU kernel: a GPU render "
                         "fails with kOfxStatGPURenderFailed.");
  gpuRenderTest->setAnimates(false);
  gpuRenderTest->setIsSecret(true);

#ifdef OFX_EXTENSIONS_NATRON
  // test_gpu_only_in_chain_render: a GPU render only in a host that takes
  // kNatronOfxImageEffectPropGPUOnlyInChain (setGPURenderSupport())
  BooleanParamDescriptor* gpuOnlyInChainTest = desc.defineBooleanParam("gpuOnlyInChainTest");
  gpuOnlyInChainTest->setLabels("GPU Only In Chain Test", "GPU Only In Chain Test", "GPU Only In Chain Test");
  gpuOnlyInChainTest->setHint("Ask the host for a GPU render only between GPU effects, send whether it took that as a "
                              "message, and if it didn't, ignore GPU Render Test: no GPU render.");
  gpuOnlyInChainTest->setAnimates(false);
  gpuOnlyInChainTest->setIsSecret(true);
#endif

  // test_hostdemo_cli.py: a GPU render that leaves the output unwritten (the host's check of it)
  BooleanParamDescriptor* gpuRenderWritesNothing = desc.defineBooleanParam("gpuRenderWritesNothing");
  gpuRenderWritesNothing->setLabels("GPU Render Writes Nothing", "GPU Render Writes Nothing", "GPU Render Writes Nothing");
  gpuRenderWritesNothing->setHint("With GPU Render Test, a GPU render returns kOfxStatOK without writing the output, as "
                                  "a plug-in that forgets its pixels, instead of failing.");
  gpuRenderWritesNothing->setAnimates(false);
  gpuRenderWritesNothing->setIsSecret(true);

  BooleanParamDescriptor* bparam2 = desc.defineBooleanParam("secretTest");
  bparam2->setLabels("SECRET!", "SECRET!", "SECRET!");
  bparam2->setIsSecret(true);
  bparam2->setHint("Shouldn't be shown in the user interface.");

  BooleanParamDescriptor* bparam3 = desc.defineBooleanParam("nonPersistent");
  bparam3->setLabels("Non-persistent", "Non-persistent", "Non-persistent");
  bparam3->setHint("Shouldn't be saved in the plugin description.");
  bparam3->setIsPersistent(false);
    
  DoubleParamDescriptor *param5 = desc.defineDoubleParam("animateDbl");
  param5->setLabels("No Animation", "No Animation", "No Animation");
  param5->setAnimates(false);

  DoubleParamDescriptor *param6 = desc.defineDoubleParam("angleTest");
  param6->setLabels("Angle?", "Angle?", "Angle?");
  param6->setRange(-180.0, 180.0);
  param6->setHint("An angle parameter.");
  param6->setDoubleType(eDoubleTypeAngle);

  PushButtonParamDescriptor* pb = desc.definePushButtonParam("pbButton");
  pb->setLabels("Push Me", "Push Me", "Push Me");

  // messageText: sent as a message when it changes (a test of the message suite's format)
  StringParamDescriptor* messageText = desc.defineStringParam("messageText");
  messageText->setLabels("Message Text", "Message Text", "Message Text");
  messageText->setAnimates(false);

  PushButtonParamDescriptor* pb2 = desc.definePushButtonParam("analyseButton");
  pb2->setLabels("Analyse", "Analyse", "Analyse");

  // keysTest: a test of the host's keyframe functions, on keysDouble, keysInt and keysBool (see
  // GenericTestPlugin::keysTest); it sends the message "Keys test passed", or what failed
  PushButtonParamDescriptor* pb3 = desc.definePushButtonParam("keysTest");
  pb3->setLabels("Keys Test", "Keys Test", "Keys Test");
#ifdef OFX_EXTENSIONS_NUKE
  // viewsTest: sends the views of the host (getViewCount, getViewName) as a message, and the
  // status of getViewName for the view after the last
  PushButtonParamDescriptor* viewsTest = desc.definePushButtonParam("viewsTest");
  viewsTest->setLabels("Views Test", "Views Test", "Views Test");
  // a test of the Support library: the view params of the Nuke extension, which the host draws as
  // menus of its views, or, on a host that doesn't have them (hostDemo), an Int and an Int2D
  // param of the same names
  IntParamDescriptor* viewChooser = desc.defineViewChooserParam("viewChooser");
  if (!viewChooser) {
    viewChooser = desc.defineIntParam("viewChooser");
  }
  viewChooser->setLabels("View", "View", "View");
  viewChooser->setDefault(1);
  viewChooser->setAnimates(false);
  Int2DParamDescriptor* viewPair = desc.defineViewPairParam("viewPair");
  if (!viewPair) {
    viewPair = desc.defineInt2DParam("viewPair");
  }
  viewPair->setLabels("Views", "Views", "Views");
  viewPair->setDefault(1, 0);
  viewPair->setAnimates(false);
#endif
  DoubleParamDescriptor* keysDouble = desc.defineDoubleParam("keysDouble");
  keysDouble->setLabels("Keys Double", "Keys Double", "Keys Double");
  IntParamDescriptor* keysInt = desc.defineIntParam("keysInt");
  keysInt->setLabels("Keys Int", "Keys Int", "Keys Int");
  BooleanParamDescriptor* keysBool = desc.defineBooleanParam("keysBool");
  keysBool->setLabels("Keys Bool", "Keys Bool", "Keys Bool");
  keysBool->setAnimates(true);
  ChoiceParamDescriptor* keysChoice = desc.defineChoiceParam("keysChoice");
  keysChoice->setLabels("Keys Choice", "Keys Choice", "Keys Choice");
  keysChoice->appendOption("a");
  keysChoice->appendOption("b");
  keysChoice->appendOption("c");
  keysChoice->setAnimates(true);
  RGBParamDescriptor* keysRGB = desc.defineRGBParam("keysRGB");
  keysRGB->setLabels("Keys RGB", "Keys RGB", "Keys RGB");
  Double2DParamDescriptor* keys2D = desc.defineDouble2DParam("keys2D");
  keys2D->setLabels("Keys 2D", "Keys 2D", "Keys 2D");

  // HostSupport/examples/tests/functional/test_instance_edit.py: shown while an instance edit is
  // open; 1 or 2 makes the begin or the end instance edit action fail (GenericTestPlugin::beginEdit())
  IntParamDescriptor* editTest = desc.defineIntParam("editTest");
  editTest->setLabels("Edit Test", "Edit Test", "Edit Test");
  editTest->setHint("Shown while an instance edit is open. 1: the begin instance edit action fails; 2: the end "
                    "instance edit action fails.");
  editTest->setRange(0, 2);
  editTest->setAnimates(false);
  editTest->setIsSecret(true);

  DoubleParamDescriptor *param7 = desc.defineDoubleParam("analysisParam");
  param7->setLabels("Analysis Slave", "Analysis Slave", "Analysis Slave");

  Double2DParamDescriptor* widgetPos = desc.defineDouble2DParam("widgetPos");
  widgetPos->setLabels("Widget Position", "Widget Position", "Widget Position");
  widgetPos->setDoubleType(OFX::eDoubleTypeXYAbsolute);
  widgetPos->setDefaultCoordinateSystem(eCoordinatesNormalised);
  widgetPos->setDimensionLabels("X Position", "Y Position");
  widgetPos->setDefault(0.5, 0.5);

  // a test of the Support library in hosts without kOfxPluginPropParamPageOrder (Flame 2027:
  // https://github.com/creativevideotips/cvt-ltx-alpha-gen, src/upstream-notes/ofx.md, "Flame host
  // behaviour"; HostSupport doesn't have it either): setPageParamOrder() must not fail the describe
  PageParamDescriptor* page = desc.definePageParam("Controls");
  page->setLabels("Controls", "Controls", "Controls");
  page->addChild(*param1);
  desc.setPageParamOrder(*page);
}

OFX::ImageEffect* GenericTestExamplePluginFactory::createInstance(OfxImageEffectHandle handle, OFX::ContextEnum /*context*/)
{
  return new GenericTestPlugin(handle);
}

static GenericTestExamplePluginFactory p("net.sf.openfx.GenericTestPlugin", 1, 0);
mRegisterPluginFactoryInstance(p)
