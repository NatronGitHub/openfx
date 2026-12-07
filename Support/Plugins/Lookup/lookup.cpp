// Copyright OpenFX and contributors to the OpenFX project.
// SPDX-License-Identifier: BSD-3-Clause

// A colour lookup through a parametric parameter (ofxParametricParam.h): each of the red, green and
// blue curves of the "lookup" parameter maps a channel, which the render evaluates with
// parametricParamGetValue at each pixel (a real plug-in would rather fill a lookup table once per
// render). The default curves invert the colours, as the example of the OFX Programming Reference
// (control points (0, 1) and (1, 0) on the descriptor). The parametric parameter suite is optional
// for hosts: without it, the plug-in has no parameter and copies its input.

#if defined(_WIN32) || defined(__WIN32__) || defined(WIN32)
#include <windows.h>
#endif

#include <algorithm>
#include "ofxsImageEffect.h"
#include "ofxsMultiThread.h"

#include "ofxsProcessing.H"
#include "ofxsRenderMessage.H"

#define kParamLookup "lookup"

class LookupBase : public OFX::ImageProcessor {
protected:
  OFX::Image *_srcImg;
  const OFX::ParametricParam *_lookup; // NULL: a copy
  double _time;
public:
  explicit LookupBase(OFX::ImageEffect &instance)
    : OFX::ImageProcessor(instance), _srcImg(NULL), _lookup(NULL), _time(0.) {}
  void setSrcImg(OFX::Image *v) { _srcImg = v; }
  void setLookup(const OFX::ParametricParam *lookup, double time) { _lookup = lookup; _time = time; }
};

/// R, G and B through their curves (the values of integer depths normalised to [0, 1], and rounded
/// and clamped back), alpha copied
template <class PIX, int nComponents, int max>
class ImageLookup : public LookupBase {
public:
  explicit ImageLookup(OFX::ImageEffect &instance) : LookupBase(instance) {}

  void multiThreadProcessImages(const OfxRectI &procWindow, const OfxPointD & /*renderScale*/)
  {
    for (int y = procWindow.y1; y < procWindow.y2; y++) {
      if (_effect.abort()) break;
      PIX *dstPix = (PIX *)_dstImg->getPixelAddress(procWindow.x1, y);
      for (int x = procWindow.x1; x < procWindow.x2; x++) {
        const PIX *srcPix = (const PIX *)(_srcImg ? _srcImg->getPixelAddress(x, y) : 0);
        for (int c = 0; c < nComponents; c++) {
          if (!srcPix) {
            dstPix[c] = 0; // no source pixel: black and transparent
          } else if (!_lookup || c == 3) {
            dstPix[c] = srcPix[c];
          } else {
            const double v = _lookup->getValue(c, _time, srcPix[c] / (double)max) * max;
            dstPix[c] = max == 1 ? (PIX)v : (PIX)std::min<double>(max, std::max(0., v + 0.5));
          }
        }
        dstPix += nComponents;
      }
    }
  }
};

class LookupPlugin : public OFX::ImageEffect {
  OFX::Clip *dstClip_;
  OFX::Clip *srcClip_;
  OFX::ParametricParam *lookup_; // NULL without the parametric parameter suite
  OFX::RenderMessage renderMessage_;

  void setupAndProcess(LookupBase &processor, const OFX::RenderArguments &args)
  {
    OFX::auto_ptr<OFX::Image> dst(renderMessage_.fetchOutput(*this, *dstClip_, args));
    OFX::auto_ptr<OFX::Image> src(srcClip_->fetchImage(args.time));
    if (src.get()) {
      renderMessage_.checkSource(*this, *src, *dst);
      checkBadRenderScaleOrField(src, args);
    }
    renderMessage_.clear(*this);
    processor.setDstImg(dst.get());
    processor.setSrcImg(src.get());
    processor.setLookup(lookup_, args.time);
    processor.setRenderWindow(args.renderWindow, args.renderScale);
    processor.process();
  }

  template <int nComponents> void renderComponents(const OFX::RenderArguments &args)
  {
    switch (dstClip_->getPixelDepth()) {
    case OFX::eBitDepthUByte: { ImageLookup<unsigned char, nComponents, 255> p(*this); setupAndProcess(p, args); break; }
    case OFX::eBitDepthUShort: { ImageLookup<unsigned short, nComponents, 65535> p(*this); setupAndProcess(p, args); break; }
    case OFX::eBitDepthFloat: { ImageLookup<float, nComponents, 1> p(*this); setupAndProcess(p, args); break; }
    default: OFX::throwSuiteStatusException(kOfxStatErrUnsupported);
    }
  }

public:
  explicit LookupPlugin(OfxImageEffectHandle handle)
    : ImageEffect(handle)
    , dstClip_(fetchClip(kOfxImageEffectOutputClipName))
    , srcClip_(fetchClip(kOfxImageEffectSimpleSourceClipName))
    , lookup_(paramExists(kParamLookup) ? fetchParametricParam(kParamLookup) : NULL)
  {}

  virtual void render(const OFX::RenderArguments &args)
  {
    if (dstClip_->getPixelComponents() == OFX::ePixelComponentRGBA) {
      renderComponents<4>(args);
    } else {
      renderComponents<3>(args);
    }
  }
};

mDeclarePluginFactory(LookupExamplePluginFactory, {}, {});

using namespace OFX;

void LookupExamplePluginFactory::describe(OFX::ImageEffectDescriptor &desc)
{
  desc.setLabels("Lookup", "Lookup", "Lookup");
  desc.setPluginGrouping("OFX");
  desc.addSupportedContext(eContextFilter);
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
}

void LookupExamplePluginFactory::describeInContext(OFX::ImageEffectDescriptor &desc, OFX::ContextEnum /*context*/)
{
  ClipDescriptor *srcClip = desc.defineClip(kOfxImageEffectSimpleSourceClipName);
  srcClip->addSupportedComponent(ePixelComponentRGBA);
  srcClip->addSupportedComponent(ePixelComponentRGB);
  srcClip->setTemporalClipAccess(false);
  srcClip->setSupportsTiles(true);

  ClipDescriptor *dstClip = desc.defineClip(kOfxImageEffectOutputClipName);
  dstClip->addSupportedComponent(ePixelComponentRGBA);
  dstClip->addSupportedComponent(ePixelComponentRGB);
  dstClip->setSupportsTiles(true);

  if (!getImageEffectHostDescription()->supportsParametricParameter) {
    return; // (a copy)
  }
  ParametricParamDescriptor *lookup = desc.defineParametricParam(kParamLookup);
  lookup->setLabel("Lookup");
  lookup->setHint("The red, green and blue curves, each applied to its channel (inverted by default).");
  lookup->setDimension(3);
  lookup->setRange(0., 1.);
  const char *const labels[3] = { "red", "green", "blue" };
  for (int c = 0; c < 3; ++c) {
    lookup->setDimensionLabel(labels[c], c);
    const OfxRGBColourD colour = { c == 0 ? 1. : 0., c == 1 ? 1. : 0., c == 2 ? 1. : 0. };
    lookup->setUIColour(c, colour);
    // the default curve, set on the descriptor: an invert
    lookup->addControlPoint(c, 0., 0., 1., false);
    lookup->addControlPoint(c, 0., 1., 0., false);
  }
}

OFX::ImageEffect *LookupExamplePluginFactory::createInstance(OfxImageEffectHandle handle, OFX::ContextEnum /*context*/)
{
  return new LookupPlugin(handle);
}

static LookupExamplePluginFactory p("org.openeffects.support.lookupPlugin", 1, 0);
mRegisterPluginFactoryInstance(p)
