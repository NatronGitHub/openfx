// Copyright OpenFX and contributors to the OpenFX project.
// SPDX-License-Identifier: BSD-3-Clause

////////////////////////////////////////////////////////////////////////////////
/// The regression checks of suiteHandleChecks: each one reproduces a bug that was found and fixed
/// in HostSupport, and names its issue or PR; it stays as long as the bug could come back. They
/// are linked into suiteHandleChecks and called by it where their state is ready (the param
/// descriptors of main(), the instance of Support/Plugins/Invert, the plug-in cache it scanned);
/// each one opens a RegressionSection, so its failures print "suiteHandleChecks: regression: ...".
/// The functional checks are in ../functional/suiteHandleChecks.cpp, the shared harness in
/// ../suiteHandleChecks.h.

#include <algorithm> // std::copy (defaultRegionOfDefinition)
#include <cfloat>
#include <climits>
#include <cstdlib>
#include <filesystem> // seekPluginFileUtf8
#include <fstream>
#include <iterator> // std::next
#include <new>
#include <random> // random_device (seekPluginFileUtf8)

#include "suiteHandleChecks.h"

#include "ofxDrawSuite.h"
#include "ofxInteract.h"
#include "ofxMemory.h"
#include "ofxMessage.h"
#include "ofxParametricParam.h"
#include "ofxProgress.h"
#include "ofxTimeLine.h"
#include "ofxhClip.h"
#include "ofxhInteract.h"
#include "ofxhMemory.h"
#include "ofxhPluginAPICache.h"
#include "ofxhPluginCache.h"
#include "ofxhUtilities.h" // utf8_to_utf16, utf16_to_utf8 (Windows)
#ifdef OFX_EXTENSIONS_VEGAS
#include "ofxSonyVegas.h"
#endif
#if !defined(_WIN32)
#include <fcntl.h> // open (lowestFreeFd)
#include <unistd.h> // close
#endif

namespace SuiteHandleChecks {
namespace Regression {

  /// #200 (ecdce164; the NULL count from its review, 7cb7dc58): propGetDimension checks the
  /// magic number of the set, as the other property functions do: a handle that is not a property
  /// set (here zeroed memory), NULL, or a NULL count gives kOfxStatErrBadHandle, and the count is
  /// left alone
  void propGetDimension(const OfxPropertySuiteV1 *propSuite, OfxPropertySetHandle paramDescriptor)
  {
    RegressionSection section;
    std::vector<unsigned char> notASet(2 * sizeof(Property::Set), 0);
    int dim = -1;
    check("propGetDimension(NULL) = kOfxStatErrBadHandle", propSuite->propGetDimension(NULL, kOfxParamPropDefault, &dim) == kOfxStatErrBadHandle && dim == -1);
    check("propGetDimension(NULL count) = kOfxStatErrBadHandle", propSuite->propGetDimension(paramDescriptor, kOfxParamPropDefault, NULL) == kOfxStatErrBadHandle);
    check("propGetDimension(not a property set) = kOfxStatErrBadHandle",
          propSuite->propGetDimension((OfxPropertySetHandle)&notASet[0], kOfxParamPropDefault, &dim) == kOfxStatErrBadHandle && dim == -1);
    check("propGetDimension(param descriptor, kOfxParamPropDefault) = kOfxStatOK",
          propSuite->propGetDimension(paramDescriptor, kOfxParamPropDefault, &dim) == kOfxStatOK && dim == 1);
    check("propGetDimension(param descriptor, unknown property) = kOfxStatErrUnknown",
          propSuite->propGetDimension(paramDescriptor, "OfxNoSuchProperty", &dim) == kOfxStatErrUnknown);
  }

  ////////////////////////////////////////////////////////////////////////////////
  // Bytes param defaults

  /// a Bytes instance that records what setDefault() sees, as a host that overrides it (Natron)
  class TestBytes : public Param::BytesInstance {
  public:
    int setDefaultCalls;
    const OfxBytes *seenDefault;              ///< kOfxParamPropDefault in the last setDefault()
    std::vector<unsigned char> seenGetDefault; ///< getDefault() in the last setDefault()
    TestBytes(Param::Descriptor &d, Param::SetInstance *s) : Param::BytesInstance(d, s), setDefaultCalls(0), seenDefault(NULL) {}
    virtual void setDefault()
    {
      ++setDefaultCalls;
      seenDefault = (const OfxBytes *)getProperties().getPointerProperty(kOfxParamPropDefault);
      seenGetDefault = getDefault();
    }
    virtual OfxStatus get(std::vector<unsigned char> &v) { v.clear(); return kOfxStatOK; }
    virtual OfxStatus get(OfxTime, std::vector<unsigned char> &v) { v.clear(); return kOfxStatOK; }
    virtual OfxStatus set(const unsigned char *, size_t) { return kOfxStatOK; }
    virtual OfxStatus set(OfxTime, const unsigned char *, size_t) { return kOfxStatOK; }
  };

  /// the OfxBytes of kOfxParamPropDefault, through the property suite
  const OfxBytes gGetFailed = { NULL, 0 }; ///< what getBytesDefault() returns if propGetPointer fails
  const OfxBytes *getBytesDefault(const OfxPropertySuiteV1 *propSuite, OfxPropertySetHandle h)
  {
    void *p = NULL;
    if (propSuite->propGetPointer(h, kOfxParamPropDefault, 0, &p) != kOfxStatOK) {
      return &gGetFailed; // never a valid default
    }
    return (const OfxBytes *)p;
  }

  bool sameBytes(const OfxBytes *b, const unsigned char *data, size_t length)
  {
    return b && b->length == length && b->data && std::memcmp(b->data, data, length) == 0;
  }

  /// the Bytes default checks, on a descriptor (bytes == NULL) or on an instance
  void checkBytesDefault(const OfxPropertySuiteV1 *propSuite, OfxPropertySetHandle h, const char *what, TestBytes *bytes)
  {
    const unsigned char orig[4] = { 1, 2, 3, 4 };
    const OfxBytes *stackAddress = NULL;
    const unsigned char *bufAddress = NULL;
    int calls = bytes ? bytes->setDefaultCalls : 0;
    {
      unsigned char buf[4];
      std::memcpy(buf, orig, sizeof(buf));
      OfxBytes stackBytes = { buf, sizeof(buf) };
      stackAddress = &stackBytes;
      bufAddress = buf;
      check((std::string(what) + ": propSetPointer(default, stack OfxBytes) = kOfxStatOK").c_str(),
            propSuite->propSetPointer(h, kOfxParamPropDefault, 0, &stackBytes) == kOfxStatOK);
      // the plug-in reuses its buffer
      std::memset(buf, 0xff, sizeof(buf));
      stackBytes.data = NULL;
      stackBytes.length = 0;
    }
    const OfxBytes *def = getBytesDefault(propSuite, h);
    check((std::string(what) + ": the default is a copy, not the plug-in's OfxBytes").c_str(),
          def != NULL && def != stackAddress && def->data != bufAddress);
    check((std::string(what) + ": the copy has the original length and bytes").c_str(), sameBytes(def, orig, sizeof(orig)));
    if (bytes) {
      check((std::string(what) + ": getDefault() has the original bytes").c_str(),
            bytes->getDefault().size() == sizeof(orig) && std::memcmp(&bytes->getDefault()[0], orig, sizeof(orig)) == 0);
      check((std::string(what) + ": setDefault() called once, and sees the copy").c_str(),
            bytes->setDefaultCalls == calls + 1 && bytes->seenDefault == def && bytes->seenGetDefault == bytes->getDefault());
    }

    // the plug-in may pass a pointer into the host's copy (alias-safe copy)
    if (def && def->data && def->length == sizeof(orig)) {
      OfxBytes alias = { def->data + 1, 2 };
      check((std::string(what) + ": propSetPointer(default, into the host's copy) = kOfxStatOK").c_str(),
            propSuite->propSetPointer(h, kOfxParamPropDefault, 0, &alias) == kOfxStatOK);
      check((std::string(what) + ": a default into the host's copy is copied").c_str(),
            sameBytes(getBytesDefault(propSuite, h), orig + 1, 2) && (!bytes || bytes->getDefault().size() == 2));
    }

    check((std::string(what) + ": propSetPointer(default, NULL) = kOfxStatOK").c_str(),
          propSuite->propSetPointer(h, kOfxParamPropDefault, 0, NULL) == kOfxStatOK);
    check((std::string(what) + ": a NULL default stays NULL").c_str(), getBytesDefault(propSuite, h) == NULL && (!bytes || bytes->getDefault().empty()));

    unsigned char buf2[2] = { 5, 6 };
    OfxBytes b2 = { buf2, sizeof(buf2) };
    check((std::string(what) + ": propReset(default) = kOfxStatOK").c_str(),
          propSuite->propSetPointer(h, kOfxParamPropDefault, 0, &b2) == kOfxStatOK &&
          sameBytes(getBytesDefault(propSuite, h), buf2, sizeof(buf2)) &&
          propSuite->propReset(h, kOfxParamPropDefault) == kOfxStatOK);
    check((std::string(what) + ": propReset gives a NULL default").c_str(), getBytesDefault(propSuite, h) == NULL && (!bytes || bytes->getDefault().empty()));

    OfxBytes noData = { NULL, 4 };
    check((std::string(what) + ": propSetPointer(default, {NULL, 4}) = kOfxStatErrValue").c_str(),
          propSuite->propSetPointer(h, kOfxParamPropDefault, 0, &b2) == kOfxStatOK &&
          propSuite->propSetPointer(h, kOfxParamPropDefault, 0, &noData) == kOfxStatErrValue);
    check((std::string(what) + ": {NULL, 4} gives a NULL default").c_str(), getBytesDefault(propSuite, h) == NULL && (!bytes || bytes->getDefault().empty()));
    if (bytes) {
      check((std::string(what) + ": {NULL, 4}: setDefault() sees the NULL default").c_str(), bytes->seenDefault == NULL && bytes->seenGetDefault.empty());
    }
  }

  /// #191, for #188: Bytes params (OFX 1.5) copy their default, which the plug-in owns (the
  /// descriptor kept the plug-in's pointer, which dangled once the plug-in reused its buffer).
  /// The C++ API, as the param suite's paramDefine refuses Bytes if the host doesn't support them.
  void bytesDefault(const OfxPropertySuiteV1 *propSuite, TestSetDescriptor &setDesc, TestSetInstance &setInst)
  {
    RegressionSection section;
    Param::Descriptor *bytesDesc = setDesc.paramDefine(kOfxParamTypeBytes, "bytes");
    check("paramDefine(Bytes)", bytesDesc != NULL);
    if (!propSuite || !bytesDesc) {
      return;
    }
    checkBytesDefault(propSuite, bytesDesc->getPropHandle(), "Bytes descriptor", NULL);

    // an instance copies the descriptor's default, and points its property to its own copy
    const unsigned char descBytes[3] = { 7, 8, 9 };
    OfxBytes descDefault = { descBytes, sizeof(descBytes) };
    check("Bytes descriptor: propSetPointer(default) = kOfxStatOK",
          propSuite->propSetPointer(bytesDesc->getPropHandle(), kOfxParamPropDefault, 0, &descDefault) == kOfxStatOK);
    const OfxBytes *descCopy = getBytesDefault(propSuite, bytesDesc->getPropHandle());
    TestBytes bytesInst(*bytesDesc, &setInst);
    const OfxBytes *instDefault = getBytesDefault(propSuite, bytesInst.getPropHandle());
    check("Bytes instance: the default is the instance's copy",
          instDefault != NULL && instDefault != descCopy && instDefault != &descDefault && instDefault->data != descCopy->data &&
          sameBytes(instDefault, descBytes, sizeof(descBytes)) &&
          bytesInst.getDefault().size() == sizeof(descBytes) && std::memcmp(&bytesInst.getDefault()[0], descBytes, sizeof(descBytes)) == 0);
    check("Bytes instance: setDefault() not called by the constructor", bytesInst.setDefaultCalls == 0);
    checkBytesDefault(propSuite, bytesInst.getPropHandle(), "Bytes instance", &bytesInst);
    check("Bytes instance: the descriptor's default is unchanged", sameBytes(getBytesDefault(propSuite, bytesDesc->getPropHandle()), descBytes, sizeof(descBytes)));

    // an instance of a descriptor with a NULL default has a NULL default
    check("Bytes descriptor: propSetPointer(default, NULL) = kOfxStatOK",
          propSuite->propSetPointer(bytesDesc->getPropHandle(), kOfxParamPropDefault, 0, NULL) == kOfxStatOK);
    TestBytes nullInst(*bytesDesc, &setInst);
    check("Bytes instance of a NULL default: NULL", getBytesDefault(propSuite, nullInst.getPropHandle()) == NULL && nullInst.getDefault().empty());
  }

  /// #232 (1bca1a61; the instance rows moved by #356): OfxImageEffectSuiteV1::abort returns "0 if
  /// the effect should continue [...] 1 if the effect should abort" (ofxImageEffect.h), not a
  /// status: one table of handles and of what the host's Instance::abort() returns (-1: it
  /// throws). A handle that is not an effect instance (NULL, a descriptor) gives 1.
  void abort(MyHost::Host &host, OfxImageEffectHandle descriptor, TestEffectInstance *instance)
  {
    RegressionSection section;
    const OfxImageEffectSuiteV1 *ies = (const OfxImageEffectSuiteV1 *)host.fetchSuite(kOfxImageEffectSuite, 1);
    check("image effect suite (abort)", ies != NULL);
    if (!ies) {
      return;
    }
    enum Handle { kNull, kDescriptor, kInstance };
    static const struct { Handle handle; int value, expected; const char *what; } aborts[] = {
      { kNull, 0, 1, "abort(NULL) = 1" },
      { kDescriptor, 0, 1, "abort(descriptor) = 1" },
      { kInstance, 0, 0, "abort(instance), Instance::abort() = 0: 0" },
      { kInstance, 1, 1, "abort(instance), Instance::abort() = 1: 1" },
      { kInstance, 2, 1, "abort(instance), Instance::abort() = 2: 1" },
      { kInstance, -1, 1, "abort(instance), Instance::abort() throws: 1" },
    };
    for (const auto &a : aborts) {
      if (a.handle == kInstance && !instance) {
        continue; // (no plug-in instance: checkEffectInstance() reports why)
      }
      if (a.handle == kInstance) {
        instance->abortValue = a.value;
      }
      const OfxImageEffectHandle h = a.handle == kInstance ? instance->getHandle() : a.handle == kDescriptor ? descriptor : NULL;
      check(a.what, ies->abort(h) == a.expected);
    }
    if (instance) {
      instance->abortValue = 0;
    }
  }

  ////////////////////////////////////////////////////////////////////////////////
  // std::bad_alloc from the host

  /// a clip instance whose image and texture fetches fail with std::bad_alloc, as a host's do
  /// when it runs out of memory
  class OutOfMemoryClip : public ImageEffect::ClipInstance {
    std::string _s;
  public:
    OutOfMemoryClip(ImageEffect::ClipDescriptor &d) : ImageEffect::ClipInstance(NULL, d), _s(kOfxBitDepthFloat) {}
    virtual const std::string &getUnmappedBitDepth() const { return _s; }
    virtual const std::string &getUnmappedComponents() const { return _s; }
    virtual const std::string &getPremult() const { return _s; }
#ifdef OFX_EXTENSIONS_NATRON
    virtual OfxRectI getFormat() const { OfxRectI r = { 0, 0, 1, 1 }; return r; }
#endif
    virtual double getAspectRatio() const { return 1.; }
    virtual double getFrameRate() const { return 25.; }
    virtual void getFrameRange(double &s, double &e) const { s = 0.; e = 1.; }
    virtual const std::string &getFieldOrder() const { return _s; }
    virtual bool getConnected() const { return true; }
    virtual double getUnmappedFrameRate() const { return 25.; }
    virtual void getUnmappedFrameRange(double &s, double &e) const { s = 0.; e = 1.; }
    virtual bool getContinuousSamples() const { return false; }
    virtual ImageEffect::Image *getImage(OfxTime, const OfxRectD *) { throw std::bad_alloc(); }
#ifdef OFX_EXTENSIONS_NUKE
    virtual ImageEffect::Image *getImagePlane(OfxTime, int, const std::string &, const OfxRectD *) { throw std::bad_alloc(); }
    virtual OfxRectD getRegionOfDefinition(OfxTime, int) const { throw std::bad_alloc(); }
#endif
#ifdef OFX_SUPPORTS_OPENGLRENDER
    virtual ImageEffect::Texture *loadTexture(OfxTime, const char *, const OfxRectD *) { throw std::bad_alloc(); }
#endif
#ifdef OFX_EXTENSIONS_VEGAS
    virtual ImageEffect::Image *getStereoscopicImage(OfxTime, int, const OfxRectD *) { throw std::bad_alloc(); }
#endif
#if defined(OFX_EXTENSIONS_VEGAS) || defined(OFX_EXTENSIONS_NUKE)
    virtual void setView(int) {}
#endif
    virtual OfxRectD getRegionOfDefinition(OfxTime) const { throw std::bad_alloc(); }
  };

  /// image memory whose lock fails with std::bad_alloc (e.g. a host that pages it back in)
  class OutOfMemoryImageMemory : public Memory::Instance {
  public:
    virtual void lock() { throw std::bad_alloc(); }
  };

  /// #202 (fcc72d4d, 33bc9005): a std::bad_alloc from the host is kOfxStatErrMemory, and the
  /// returned handle or pointer NULL (it reached the plug-in as an exception, or as
  /// kOfxStatFailed with a dangling output): clipGetImage, clipGetRegionOfDefinition,
  /// imageMemoryLock, clipLoadTexture, the image plane suite V2 and the Vegas stereoscopic suite
  void badAlloc(MyHost::Host &host)
  {
    RegressionSection section;
    ImageEffect::ClipDescriptor desc(kOfxImageEffectSimpleSourceClipName);
    OutOfMemoryClip clip(desc);
    OfxImageClipHandle ch = clip.getHandle();
    const OfxRectD region = { 0., 0., 1., 1. };
    void *bad = &clip; // not NULL: the functions must set it to NULL
    const OfxImageEffectSuiteV1 *ies = (const OfxImageEffectSuiteV1 *)host.fetchSuite(kOfxImageEffectSuite, 1);
    check("image effect suite", ies != NULL);
    if (ies) {
      OfxPropertySetHandle img = (OfxPropertySetHandle)bad;
      check("clipGetImage(std::bad_alloc) = kOfxStatErrMemory", ies->clipGetImage(ch, 0., &region, &img) == kOfxStatErrMemory && img == NULL);
      OfxRectD rod = region;
      check("clipGetRegionOfDefinition(std::bad_alloc) = kOfxStatErrMemory", ies->clipGetRegionOfDefinition(ch, 0., &rod) == kOfxStatErrMemory);
      OutOfMemoryImageMemory mem;
      void *ptr = bad;
      check("imageMemoryLock(std::bad_alloc) = kOfxStatErrMemory", ies->imageMemoryLock(mem.getHandle(), &ptr) == kOfxStatErrMemory && ptr == NULL);
    }
#ifdef OFX_SUPPORTS_OPENGLRENDER
    const OfxImageEffectOpenGLRenderSuiteV1 *gl = (const OfxImageEffectOpenGLRenderSuiteV1 *)host.fetchSuite(kOfxOpenGLRenderSuite, 1);
    check("OpenGL render suite", gl != NULL);
    if (gl) {
      OfxPropertySetHandle tex = (OfxPropertySetHandle)bad;
      check("clipLoadTexture(std::bad_alloc) = kOfxStatErrMemory", gl->clipLoadTexture(ch, 0., NULL, &region, &tex) == kOfxStatErrMemory && tex == NULL);
    }
#endif
#ifdef OFX_EXTENSIONS_NUKE
    const FnOfxImageEffectPlaneSuiteV2 *planes = (const FnOfxImageEffectPlaneSuiteV2 *)host.fetchSuite(kFnOfxImageEffectPlaneSuite, 2);
    check("image plane suite V2", planes != NULL);
    if (planes) {
      OfxPropertySetHandle img = (OfxPropertySetHandle)bad;
      check("clipGetImagePlane(std::bad_alloc) = kOfxStatErrMemory",
            planes->clipGetImagePlane(ch, 0., 0, kFnOfxImagePlaneColour, &region, &img) == kOfxStatErrMemory && img == NULL);
      OfxRectD rod = region;
      check("clipGetRegionOfDefinition V2 (view)(std::bad_alloc) = kOfxStatErrMemory", planes->clipGetRegionOfDefinition(ch, 0., 0, &rod) == kOfxStatErrMemory);
    }
#endif
#ifdef OFX_EXTENSIONS_VEGAS
    const OfxVegasStereoscopicImageSuiteV1 *stereo =
      (const OfxVegasStereoscopicImageSuiteV1 *)host.fetchSuite(kOfxVegasStereoscopicImageEffectSuite, 1);
    check("Vegas stereoscopic image suite", stereo != NULL);
    if (stereo) {
      OfxRectD r = region;
      OfxPropertySetHandle img = (OfxPropertySetHandle)bad;
      check("clipGetStereoscopicImage(std::bad_alloc) = kOfxStatErrMemory",
            stereo->clipGetStereoscopicImage(ch, 0., 0, &r, &img) == kOfxStatErrMemory && img == NULL);
    }
#endif
  }

  /// #204 (a31bf5a8, 3ec41168): memoryFree of a pointer that memoryAlloc didn't return is
  /// kOfxStatErrBadHandle ("allocatedData was not a valid pointer returned by
  /// OfxMemorySuiteV1::memoryAlloc", ofxMemory.h), instead of free()ing it: a pointer inside a
  /// block, and one into a buffer of the plug-in's (the 64-byte "header" before each pointer is
  /// zeroed memory the test owns)
  void memoryFree(MyHost::Host &host)
  {
    RegressionSection section;
    const OfxMemorySuiteV1 *mem = (const OfxMemorySuiteV1 *)host.fetchSuite(kOfxMemorySuite, 1);
    check("memory suite", mem != NULL);
    if (!mem) {
      return;
    }
    void *p = NULL;
    check("memoryAlloc(100) = kOfxStatOK", mem->memoryAlloc(NULL, 100, &p) == kOfxStatOK && p != NULL);
    if (p) {
      std::memset(p, 0, 100);
      // 64 bytes into the block, not returned by memoryAlloc: its "header" is p[0..63], zeroed above
      check("memoryFree(inside a block) = kOfxStatErrBadHandle", mem->memoryFree((char *)p + 64) == kOfxStatErrBadHandle);
      check("memoryFree(memoryAlloc's pointer) = kOfxStatOK", mem->memoryFree(p) == kOfxStatOK);
    }
    // 64 bytes into a zeroed buffer: the 64-byte "header" before it is inside the buffer
    std::vector<double> notABlock(16, 0.);
    check("memoryFree(not from memoryAlloc) = kOfxStatErrBadHandle", mem->memoryFree(&notABlock[8]) == kOfxStatErrBadHandle);
  }

  /// the host descriptor lists the pixel depths, components and contexts that hostDemo supports
  void checkHostDescriptor(MyHost::Host &host, const std::string &profile)
  {
    Property::Set &p = host.getProperties();
    const std::string what = "host descriptor (" + profile + "): ";
    check((what + "kOfxImageEffectPropSupportedPixelDepths is not empty").c_str(),
          p.getDimension(kOfxImageEffectPropSupportedPixelDepths) > 0);
    const char *const depths[] = { kOfxBitDepthByte, kOfxBitDepthShort, kOfxBitDepthHalf, kOfxBitDepthFloat };
    for (size_t i = 0; i < sizeof(depths) / sizeof(depths[0]); ++i) {
      const bool listed = p.findStringPropValueIndex(kOfxImageEffectPropSupportedPixelDepths, depths[i]) != -1;
      check((what + depths[i] + " is listed if and only if MyImage makes it").c_str(),
            listed == MyHost::MyImage::isSupported(depths[i], kOfxImageComponentRGBA));
    }
    const int nComps = p.getDimension(kOfxImageEffectPropSupportedComponents);
    check((what + "kOfxImageEffectPropSupportedComponents is not empty").c_str(), nComps > 0);
    for (int i = 0; i < nComps; ++i) {
      const std::string c = p.getStringProperty(kOfxImageEffectPropSupportedComponents, i);
      check((what + "MyImage makes the listed components " + c).c_str(),
            MyHost::MyImage::isSupported(kOfxBitDepthFloat, c));
    }
    check((what + "RGBA and Alpha are listed").c_str(),
          p.findStringPropValueIndex(kOfxImageEffectPropSupportedComponents, kOfxImageComponentRGBA) != -1 &&
          p.findStringPropValueIndex(kOfxImageEffectPropSupportedComponents, kOfxImageComponentAlpha) != -1);
    check((what + "kOfxImageEffectPropSupportedContexts lists filter, general and generator (-c)").c_str(),
          p.findStringPropValueIndex(kOfxImageEffectPropSupportedContexts, kOfxImageEffectContextFilter) != -1 &&
          p.findStringPropValueIndex(kOfxImageEffectPropSupportedContexts, kOfxImageEffectContextGeneral) != -1 &&
          p.findStringPropValueIndex(kOfxImageEffectPropSupportedContexts, kOfxImageEffectContextGenerator) != -1);
  }

  /// #213, for openfx-misc#222 (HostSupport left them empty): the host descriptor lists the pixel
  /// depths, components and contexts that hostDemo supports: the depths and components of
  /// MyImage, and the contexts of -c (filter, general and generator); in the default profile and
  /// with --ofx14 (they are OFX 1.4 host properties)
  void hostDescriptor(MyHost::Host &host)
  {
    RegressionSection section;
    checkHostDescriptor(host, "default");
    MyHost::Host host14;
    host14.restrictToOFX14();
    checkHostDescriptor(host14, "ofx14");
  }

  ////////////////////////////////////////////////////////////////////////////////
  // properties and the plug-in cache

  /// the malformed properties of a plug-in cache: one table for the element reader
  /// (APICache::propertySetXMLRead, propertyValues()) and for readCache() of a whole cache
  /// (pluginCacheRescanAndRead()). Each case is an error, not an assert nor a huge allocation
  /// (#218); cacheIndex: the value index that replaces the first index="0" of the cache's
  /// kOfxImageEffectPropSupportedContexts (a variable-dimension property), or NULL; bogusElement:
  /// <bogus/> in the cache's <apiproperties>
  struct MalformedCase {
    const char *what;
    const char *dimension, *index, *element; ///< for the element reader
    const char *cacheIndex;
    bool bogusElement;
  };
  const MalformedCase kMalformed[] = {
    { "a variable-dimension property value at index 1000000000", "0", "1000000000", "value", "1000000000", false },
    { "a variable-dimension property value at index 2000000000", "0", "2000000000", "value", "2000000000", false },
    { "a variable-dimension property value at index 1 before index 0", "0", "1", "value", "1", false },
    { "a 1-dimension property value at index 1", "1", "1", "value", NULL, false },
    { "a property value at index 99999999999999999999", "0", "99999999999999999999", "value", "99999999999999999999", false },
    { "a property value at index \"x\"", "0", "x", "value", "x", false },
    { "an unknown element", "0", "0", "bogus", NULL, true },
  };

  /// #218 (bec213bb, a C++ Core Guidelines review): property values: a pointer property defaults
  /// to NULL, whatever the default string of its spec; doubles turn into strings that read back
  /// exactly (the plug-in cache, and the numeric param limits); the numeric params' limits are
  /// the type's; a malformed property in the cache is an error (kMalformed)
  void propertyValues()
  {
    RegressionSection section;
    static const Property::PropSpec pointerSpec[] = {
      { "TestPointerZero", Property::ePointer, 1, true, "0" },
      { "TestPointerNull", Property::ePointer, 1, false, NULL },
      Property::propSpecEnd
    };
    Property::Set pointers(pointerSpec);
    check("a pointer property with the default \"0\" is NULL", pointers.getPointerProperty("TestPointerZero") == NULL);
    check("a pointer property with no default is NULL", pointers.getPointerProperty("TestPointerNull") == NULL);

    const double values[] = { DBL_MAX, -DBL_MAX, DBL_MIN, -DBL_MIN, 0.1, 1. / 3., 5e-324 };
    for (size_t i = 0; i < sizeof(values) / sizeof(values[0]); ++i) {
      const std::string s = Property::castToString(values[i]);
      check(("castToString(" + s + ") reads back exactly (stringToDouble)").c_str(), Property::stringToDouble(s) == values[i]);
      check(("castToString(" + s + ") reads back exactly (atof)").c_str(), std::atof(s.c_str()) == values[i]);
    }

    // a double param's limits are exactly -DBL_MAX and DBL_MAX, an int param's INT_MIN and INT_MAX
    Param::Descriptor dbl(kOfxParamTypeDouble, "dbl");
    Param::Descriptor dbl2(kOfxParamTypeDouble2D, "dbl2");
    Param::Descriptor integer(kOfxParamTypeInteger, "int");
    dbl.addStandardParamProps(kOfxParamTypeDouble);
    dbl2.addStandardParamProps(kOfxParamTypeDouble2D);
    integer.addStandardParamProps(kOfxParamTypeInteger);
    const Property::Set &dp = dbl.getProperties();
    const Property::Set &dp2 = dbl2.getProperties();
    const Property::Set &ip = integer.getProperties();
    check("double param: kOfxParamPropMax == DBL_MAX, kOfxParamPropMin == -DBL_MAX",
          dp.getDoubleProperty(kOfxParamPropMax) == DBL_MAX && dp.getDoubleProperty(kOfxParamPropMin) == -DBL_MAX);
    check("double param: kOfxParamPropDisplayMax == DBL_MAX, kOfxParamPropDisplayMin == -DBL_MAX",
          dp.getDoubleProperty(kOfxParamPropDisplayMax) == DBL_MAX && dp.getDoubleProperty(kOfxParamPropDisplayMin) == -DBL_MAX);
    check("double 2D param: kOfxParamPropMax[1] == DBL_MAX, kOfxParamPropMin[1] == -DBL_MAX",
          dp2.getDoubleProperty(kOfxParamPropMax, 1) == DBL_MAX && dp2.getDoubleProperty(kOfxParamPropMin, 1) == -DBL_MAX);
    check("int param: kOfxParamPropMax == INT_MAX, kOfxParamPropMin == INT_MIN",
          ip.getIntProperty(kOfxParamPropMax) == INT_MAX && ip.getIntProperty(kOfxParamPropMin) == INT_MIN);

    // the element reader: a value index beyond the values read so far (a variable dimension) or
    // the dimension (a fixed one), a bad index, or an unknown element, is an error
    for (const MalformedCase &c : kMalformed) {
      Property::Set set;
      Property::Property *current = NULL;
      std::map<std::string, std::string> prop, value;
      prop["name"] = "TestStrings";
      prop["type"] = "string";
      prop["dimension"] = c.dimension;
      value["index"] = c.index;
      value["value"] = "v";
      bool refused = false;
      try {
        APICache::propertySetXMLRead("property", prop, set, current);
        APICache::propertySetXMLRead(c.element, value, set, current);
      } catch (const std::runtime_error &) {
        refused = true;
      }
      check((std::string("plug-in cache: ") + c.what + " is an error").c_str(),
            refused && (!current || current->getDimension() <= 1));
    }
    {
      Property::Set set;
      Property::Property *current = NULL;
      std::map<std::string, std::string> prop, value;
      prop["name"] = "TestDoubles";
      prop["type"] = "double";
      prop["dimension"] = "0";
      bool ok = true;
      try {
        APICache::propertySetXMLRead("property", prop, set, current);
        for (int i = 0; i < 3; ++i) {
          value["index"] = Property::castToString(i);
          value["value"] = Property::castToString(values[i]); // as propertySetXMLWrite
          APICache::propertySetXMLRead("value", value, set, current);
        }
      } catch (...) {
        ok = false;
      }
      check("plug-in cache: DBL_MAX, -DBL_MAX and DBL_MIN read back exactly",
            ok && set.getDimension("TestDoubles") == 3 && set.getDoubleProperty("TestDoubles", 0) == DBL_MAX &&
            set.getDoubleProperty("TestDoubles", 1) == -DBL_MAX && set.getDoubleProperty("TestDoubles", 2) == DBL_MIN);
    }
  }

  /// an int property that counts its live copies, and whose deepCopy() can throw
  /// (inside the class, Property names the base class OFX::Host::Property::Property)
  typedef OFX::Host::Property::Int IntProperty;
  class CountedInt : public IntProperty {
  public:
    static int live;
    bool throwOnCopy;
    CountedInt(const std::string &name, bool throws)
      : IntProperty(name, 1, false, 0), throwOnCopy(throws) { ++live; }
    CountedInt(const CountedInt &other) : IntProperty(other), throwOnCopy(other.throwOnCopy) { ++live; }
    virtual ~CountedInt() { --live; }
    virtual CountedInt *deepCopy() const
    {
      if (throwOnCopy) {
        throw std::bad_alloc();
      }
      return new CountedInt(*this);
    }
  };
  int CountedInt::live = 0;

  /// #232: the copy of a property set that throws midway deletes the copies that it made (the
  /// properties are copied in the order of their names: C throws, after A and B)
  void setCopyThrows()
  {
    RegressionSection section;
    {
      Property::Set set;
      set.addProperty(new CountedInt("A", false));
      set.addProperty(new CountedInt("B", false));
      set.addProperty(new CountedInt("C", true));
      bool thrown = false;
      try {
        Property::Set copy(set);
      } catch (const std::bad_alloc &) {
        thrown = true;
      }
      check("Set(const Set&): a property copy that throws: the exception reaches the caller, and no copy leaks",
            thrown && CountedInt::live == 3);
      Property::Set noThrow;
      noThrow.addProperty(new CountedInt("A", false));
      {
        Property::Set copy(noThrow);
        check("Set(const Set&) copies the properties", CountedInt::live == 5 && copy.fetchProperty("A") != NULL &&
              copy.fetchProperty("A") != noThrow.fetchProperty("A"));
      }
    }
    check("the properties are deleted with their sets", CountedInt::live == 0);
  }

  /// #229 (97094174): the labels of an image effect, through the C++ getters, fall back to the
  /// label, then to the name (the short and long labels gave "" when only the label was set). The
  /// functional checks of the labels through the property suite are checkLabels()
  /// (functional/suiteHandleChecks.cpp).
  void effectLabels()
  {
    RegressionSection section;
    static const Property::PropSpec spec[] = {
      { kOfxPropName, Property::eString, 1, false, "name" },
      { kOfxPropLabel, Property::eString, 1, false, "" },
      { kOfxPropShortLabel, Property::eString, 1, false, "" },
      { kOfxPropLongLabel, Property::eString, 1, false, "" },
      Property::propSpecEnd
    };
    ImageEffect::Base effect(spec);
    check("effect labels: no label, the name",
          effect.getLabel() == "name" && effect.getShortLabel() == "name" && effect.getLongLabel() == "name");
    effect.getProps().setStringProperty(kOfxPropLabel, "label");
    check("effect labels: a label, no short or long label: the label",
          effect.getLabel() == "label" && effect.getShortLabel() == "label" && effect.getLongLabel() == "label");
    effect.getProps().setStringProperty(kOfxPropShortLabel, "short");
    effect.getProps().setStringProperty(kOfxPropLongLabel, "long");
    check("effect labels: the short and long labels",
          effect.getLabel() == "label" && effect.getShortLabel() == "short" && effect.getLongLabel() == "long");
  }

  /// #324 (#339): setPluginHostPath(hostId) adds the host's own directories, .../OFX/hostId, and
  /// not the standard one, .../OFX/Plugins, on every OS; on Windows, getStdOFXPluginPath(hostId)
  void pluginHostPath()
  {
    RegressionSection section;
    const auto endsWith = [](const std::string &s, const std::string &end) {
      return s.size() >= end.size() && s.compare(s.size() - end.size(), end.size(), end) == 0;
    };
    const std::string hostId = "SuiteHandleChecksHost";
#if defined(WINDOWS)
    const std::string suffix = "\\OFX\\" + hostId;
    // (the default hostId first, as in a host: the PluginCache constructor)
    const std::string stdPath = OFX::utf16_to_utf8(PluginCache::getStdOFXPluginPath());
    check("getStdOFXPluginPath() ends with \\OFX\\Plugins", endsWith(stdPath, "\\OFX\\Plugins"));
    check("getStdOFXPluginPath(hostId) is getStdOFXPluginPath() with hostId instead of Plugins",
          OFX::utf16_to_utf8(PluginCache::getStdOFXPluginPath(hostId)) == stdPath.substr(0, stdPath.size() - std::strlen("Plugins")) + hostId);
#else
    const std::string suffix = "/OFX/" + hostId;
#endif
    PluginCache pc; // (not the singleton)
    const std::list<std::string> before = pc.getPluginPath();
    pc.setPluginHostPath(hostId);
    const std::list<std::string> &after = pc.getPluginPath();
    check("setPluginHostPath(hostId) adds directories", after.size() > before.size());
    bool allHost = true;
    for (std::list<std::string>::const_iterator it = std::next(after.begin(), before.size()); it != after.end(); ++it) {
      if (!endsWith(*it, suffix)) {
        std::printf("suiteHandleChecks: setPluginHostPath(\"%s\") added %s\n", hostId.c_str(), it->c_str());
        allHost = false;
      }
    }
    check("setPluginHostPath(hostId) adds only .../OFX/hostId directories", allHost);
  }

  /// Week review 2026-12-06, openfx#395 (after 53012cd8, which made OFX_PLUGIN_PATH UTF-8 on
  /// Windows): seekPluginFile() opens its candidates with OFX::fopenUtf8(). With the narrow fopen(),
  /// a file in a plug-in directory named outside the ANSI code page (here "entree-" with an e-acute,
  /// then two CJK characters) was not found on Windows. The check guards that bug only on Windows
  /// with an ANSI code page other than UTF-8 (the GitHub runners use 1252); elsewhere UTF-8 is the
  /// native encoding, and it passes either way. The scan also loads (and unloads) the plug-ins of
  /// OFX_PLUGIN_PATH, which the PluginCache constructor reads, as a host's scan would.
  void seekPluginFileUtf8()
  {
    RegressionSection section;
    namespace fs = std::filesystem;
    // (unique: two builds may run their checks at the same time)
    const std::string name = "suiteHandleChecks-entr\xC3\xA9" "e-\xE6\x97\xA5\xE6\x9C\xAC-" + std::to_string(std::random_device()());
    std::error_code ec; // (a failure fails the checks below, without an exception)
#if defined(WINDOWS)
    const fs::path dir = fs::temp_directory_path(ec) / fs::path(OFX::utf8_to_utf16(name));
    const std::string dirUtf8 = OFX::utf16_to_utf8(dir.wstring());
    const std::string expected = dirUtf8 + "\\seek.txt";
#else
    const fs::path dir = fs::temp_directory_path(ec) / name;
    const std::string dirUtf8 = dir.string();
    const std::string expected = dirUtf8 + "/seek.txt";
#endif
    fs::create_directories(dir, ec);
    { std::ofstream(dir / "seek.txt") << "seek\n"; }
    {
      PluginCache pc; // (not the singleton)
      pc.addFileToPath(dirUtf8, false);
      pc.scanPluginFiles(); // (seekPluginFile() looks in the directories of the last scan)
      const std::string found = pc.seekPluginFile("seek.txt");
      if (found != expected) {
        std::printf("suiteHandleChecks: seekPluginFile(\"seek.txt\") found \"%s\", not %s\n", found.c_str(), expected.c_str());
      }
      check("seekPluginFile() finds the file in a directory with a non-ASCII UTF-8 name", found == expected);
      FILE *f = found.empty() ? NULL : OFX::fopenUtf8(found, "r");
      check("OFX::fopenUtf8() opens the file seekPluginFile() found", f != NULL);
      if (f) {
        std::fclose(f);
      }
    }
    fs::remove_all(dir, ec);
  }

  /// a path in UTF-8, as the plug-in cache takes it
  std::string toUtf8(const std::filesystem::path &p)
  {
#if defined(WINDOWS)
    return OFX::utf16_to_utf8(p.wstring());
#else
    return p.string();
#endif
  }

  /// the number of image effect plug-ins of a plug-in cache with this identifier
  int countPlugins(const std::list<Plugin *> &plugins, const std::string &id)
  {
    int n = 0;
    for (std::list<Plugin *>::const_iterator it = plugins.begin(); it != plugins.end(); ++it) {
      n += ((*it)->getIdentifier() == id);
    }
    return n;
  }

  /// a PluginCache other than the singleton, with its image effect API cache (destroyed after the
  /// plug-ins of cache). registerInCache() sets ImageEffect::gImageEffectHost: the destructor
  /// restores it (the same host).
  struct ScratchCache {
    MyHost::Host &host;
    ImageEffect::PluginCache effects;
    PluginCache cache;
    explicit ScratchCache(MyHost::Host &h) : host(h), effects(&h) { effects.registerInCache(cache); }
    ~ScratchCache() { ImageEffect::gImageEffectHost = &host; }
    ScratchCache(const ScratchCache &) = delete;
    ScratchCache &operator=(const ScratchCache &) = delete;
    /// readCache(text): false if it threw std::runtime_error (a malformed cache), whose message is
    /// printed unless quiet
    bool read(const std::string &text, bool quiet = false)
    {
      std::istringstream is(text);
      try {
        cache.readCache(is);
      } catch (const std::runtime_error &e) {
        if (!quiet) {
          std::printf("suiteHandleChecks: readCache: %s\n", e.what());
        }
        return false;
      }
      return true;
    }
    /// writePluginCache()
    std::string written()
    {
      std::ostringstream os;
      cache.writePluginCache(os);
      return os.str();
    }
  };

  /// #218 (bec213bb, f53333b2): a binary changed since the cache (another mtime) is loaded by the
  /// first scan, and not again by the second one: the plug-in stays the same, and isn't added
  /// twice. Run when no other plug-in cache has the binary loaded (two caches loading one library
  /// would share its Load/Unload state).
  void changedBinary(MyHost::Host &host, const CacheSnapshot &snapshot, const std::string &pluginId)
  {
    RegressionSection section;
    const int nInvert = snapshot.nInvert;
    std::string changed = snapshot.xml;
    const size_t bundle = snapshot.bundle.empty() ? std::string::npos : changed.find(snapshot.bundle);
    const size_t mtime = bundle == std::string::npos ? bundle : changed.find("mtime=\"", bundle);
    const size_t end = mtime == std::string::npos ? mtime : changed.find('"', mtime + strlen("mtime=\""));
    check("the cache has the mtime of the Invert binary", end != std::string::npos);
    if (end != std::string::npos) {
      changed.replace(mtime, end + 1 - mtime, "mtime=\"1\"");
      ScratchCache other(host);
      const bool ok = other.read(changed);
      other.cache.scanPluginFiles();
      ImageEffect::ImageEffectPlugin *first = other.effects.getPluginById(pluginId);
      const size_t n = other.cache.getPlugins().size();
      check("a changed binary: the cache is read, the first scan loads its plug-in, and the cache is dirty",
            ok && first != NULL && other.cache.dirty() && countPlugins(other.cache.getPlugins(), pluginId) == nInvert);
      other.cache.scanPluginFiles();
      // other.effects.getPlugins().size() == n holds because image effects are the only API registered here
      check("a changed binary: the second scan doesn't load it again (same plug-in, same count)",
            other.effects.getPluginById(pluginId) == first && other.cache.getPlugins().size() == n &&
            countPlugins(other.cache.getPlugins(), pluginId) == nInvert && other.effects.getPlugins().size() == n);
    }
  }

  /// #235 (2a935eac, 463449ae): a binary of the plug-in cache that can't be stat()ed (e.g.
  /// removed) is invalid, and the plug-ins the cache has for it are not used, even if the cache
  /// recorded the mtime and size that a failed stat() gives (0); the cache converges
  void cachedInvalidBinary(MyHost::Host &host, const CacheSnapshot &snapshot)
  {
    const std::string &cache = snapshot.xml;
    RegressionSection section;
    {
      PluginBinary pb("/nonexistent/x.ofx.bundle/Contents/MacOS/x.ofx", "/nonexistent/x.ofx.bundle", 0, 0);
      check("a cached binary that doesn't exist (mtime 0, size 0) is invalid, and not changed", pb.isInvalid() && !pb.hasBinaryChanged());
      PluginBinary pb2("/nonexistent/x.ofx.bundle/Contents/MacOS/x.ofx", "/nonexistent/x.ofx.bundle", 1, 2);
      check("a cached binary that doesn't exist (another mtime and size) is invalid, and changed", pb2.isInvalid() && pb2.hasBinaryChanged());
      // a binary cached valid that can no longer be stat()ed: its scan records the mtime and size
      // of a failed stat(), so that the cache is rewritten once, and then stays clean
      pb2.loadPluginInfo(NULL);
      check("a cached binary that doesn't exist: loadPluginInfo() records mtime 0 and size 0",
            pb2.getFileModificationTime() == 0 && pb2.getFileSize() == 0 && pb2.getNPlugins() == 0);
    }
    std::string missing = cache;
    const size_t invert = snapshot.bundle.empty() ? std::string::npos : missing.find(snapshot.bundle);
    const size_t bundle = invert == std::string::npos ? invert : missing.rfind("<bundle>", invert);
    const size_t path = bundle == std::string::npos ? bundle : missing.find(" path=\"", bundle);
    const size_t pathEnd = path == std::string::npos ? path : missing.find('"', path + strlen(" path=\""));
    const size_t mtime = pathEnd == std::string::npos ? pathEnd : missing.find(" mtime=\"", pathEnd);
    const size_t end = mtime == std::string::npos ? mtime : missing.find("/>", mtime);
    const size_t plugin = end == std::string::npos ? end : missing.find("<plugin ", end);
    const bool hasPlugin = plugin != std::string::npos && plugin < missing.find("</bundle>", end);
    check("the Invert <bundle> of the cache has a <binary> with a path and an mtime, and a <plugin>", hasPlugin);
    if (!hasPlugin) {
      return;
    }
    missing.replace(mtime, end - mtime, " mtime=\"0\" size=\"0\"");
    missing.replace(path, pathEnd + 1 - path, " path=\"/nonexistent/x.ofx.bundle/Contents/MacOS/x.ofx\"");
    ScratchCache other(host);
    const bool ok = other.read(missing);
    const std::string w = other.written();
    const size_t wBundle = w.find("/nonexistent/x.ofx.bundle/Contents/MacOS/x.ofx");
    const size_t wEnd = wBundle == std::string::npos ? wBundle : w.find("</bundle>", wBundle);
    check("a cached binary that doesn't exist (mtime 0, size 0): its cached plug-ins are not read",
          ok && wEnd != std::string::npos && w.substr(wBundle, wEnd - wBundle).find("<plugin ") == std::string::npos);
  }

  /// A binary of the plug-in cache that declines the host (OfxSetHost) when it is loaded after the
  /// scan, as for a host that changed its name without changing its cache version: the cache becomes
  /// dirty, and is written with the binary and no plug-ins, so that the next scan doesn't load it. A
  /// binary that declines at the scan is cached the same way. decline-host-test.ofx
  /// (DeclineHostBinary.cpp) declines a host by its name.
  void cachedBinaryDeclinesHost(MyHost::Host &host)
  {
#ifdef OFXH_DECLINE_HOST_BINARY
    RegressionSection section;
    namespace fs = std::filesystem;
    const char *const pluginId = "org.openeffects.tests.declineHost";
    const char *const declinedName = "decline-host-test: declined"; // (DeclineHostBinary.cpp)
    std::error_code ec; // (a failure fails the checks below, without an exception)
    // (unique: two builds may run their checks at the same time)
    const fs::path root = fs::temp_directory_path(ec) / ("suiteHandleChecks-decline-" + std::to_string(std::random_device()()));
    const fs::path archDir = root / "decline-host-test.ofx.bundle" / "Contents" / OFXH_ARCHDIR;
    Property::Set &hostProps = host.getProperties();
    // restores the host's name and removes root, also if a scan throws
    struct Restore {
      Property::Set &props;
      const std::string name;
      const fs::path &dir;
      ~Restore()
      {
        props.setStringProperty(kOfxPropName, name);
        std::error_code e;
        fs::remove_all(dir, e);
      }
    } restore{ hostProps, hostProps.getStringProperty(kOfxPropName), root };
    fs::create_directories(archDir, ec);
    const bool copied = !ec && fs::copy_file(fs::path(OFXH_DECLINE_HOST_BINARY), archDir / "decline-host-test.ofx", ec);
    check("decline-host-test.ofx in a bundle", copied);
    if (!copied) {
      return;
    }
    // the <bundle> of the binary in a written cache, empty if there is none
    const auto bundleOf = [](const std::string &xml) {
      const size_t at = xml.find("decline-host-test.ofx.bundle");
      const size_t begin = at == std::string::npos ? at : xml.rfind("<bundle>", at);
      const size_t end = at == std::string::npos ? at : xml.find("</bundle>", at);
      return begin == std::string::npos || end == std::string::npos ? std::string() : xml.substr(begin, end - begin);
    };
    const auto listsPlugin = [&bundleOf](const std::string &xml) { return bundleOf(xml).find("<plugin ") != std::string::npos; };

    std::string accepted, declined;
    {
      ScratchCache writer(host);
      writer.cache.prependFileToPath(toUtf8(root));
      writer.cache.scanPluginFiles();
      accepted = writer.written();
      check("a binary that accepts the host: the scan caches it with its plug-in",
            countPlugins(writer.cache.getPlugins(), pluginId) == 1 && listsPlugin(accepted));
    }
    hostProps.setStringProperty(kOfxPropName, declinedName);
    {
      ScratchCache other(host);
      other.cache.prependFileToPath(toUtf8(root));
      const bool ok = other.read(accepted);
      other.cache.scanPluginFiles();
      ImageEffect::ImageEffectPlugin *plugin = other.effects.getPluginById(pluginId);
      check("the binary and its plug-in read from the cache: the scan doesn't load it, the cache isn't dirty",
            ok && plugin != NULL && !other.cache.dirty());
      PluginHandle *handle = plugin ? plugin->getPluginHandle() : NULL;
      check("the cached binary declines the host at its first load: no plug-in, and the cache is dirty",
            plugin != NULL && handle == NULL && plugin->getBinary()->setHostFailed() && other.cache.dirty());
      declined = other.written();
      check("the cached binary that declined the host is written with no plug-in",
            !bundleOf(declined).empty() && !listsPlugin(declined));
    }
    {
      ScratchCache next(host);
      next.cache.prependFileToPath(toUtf8(root));
      const bool ok = next.read(declined);
      next.cache.scanPluginFiles();
      check("the next scan, on that cache: no plug-in, and the cache isn't dirty",
            ok && countPlugins(next.cache.getPlugins(), pluginId) == 0 && !next.cache.dirty());
    }
    {
      ScratchCache scan(host);
      scan.cache.prependFileToPath(toUtf8(root));
      scan.cache.scanPluginFiles();
      const std::string w = scan.written();
      check("a binary that declines the host at the scan: the cache is dirty, and written with the binary and no plug-in",
            scan.cache.dirty() && countPlugins(scan.cache.getPlugins(), pluginId) == 0 && !bundleOf(w).empty() && !listsPlugin(w));
    }
#else
    (void)host; // (built without CMake: HostSupport/examples/Makefile)
#endif
  }

  /// #218 (bec213bb, f53333b2): plug-in cache rescans and reads: a rescan doesn't duplicate the
  /// plug-ins (getPluginById() stable, also by (id, major)); the cache reads into the PluginCache
  /// that reads it, not the singleton; and a malformed cache (kMalformed) is discarded entirely.
  /// Returns the cache the singleton writes, for changedBinary() and cachedInvalidBinary().
  CacheSnapshot pluginCacheRescanAndRead(MyHost::Host &host, ImageEffect::PluginCache &imageEffectPluginCache,
                                         ImageEffect::Instance &instance, const std::string &pluginId)
  {
    RegressionSection section;
    PluginCache *pc = PluginCache::getPluginCache();
    const size_t nPlugins = pc->getPlugins().size();
    const size_t nEffects = imageEffectPluginCache.getPlugins().size();
    const size_t nIds = imageEffectPluginCache.getPluginsByID().size();
    const int nInvert = countPlugins(pc->getPlugins(), pluginId);
    ImageEffect::ImageEffectPlugin *const before = imageEffectPluginCache.getPluginById(pluginId);
    ImageEffect::ImageEffectPlugin *const instancePlugin = instance.getPlugin();
    pc->scanPluginFiles();
    check("rescan: getPluginById() is the same plug-in", imageEffectPluginCache.getPluginById(pluginId) == before);
    check("rescan: the instance's plug-in is the one getPluginById() gives",
          instance.getPlugin() == instancePlugin && instancePlugin == before);
    check("rescan: as many plug-ins (PluginCache::getPlugins())", pc->getPlugins().size() == nPlugins && countPlugins(pc->getPlugins(), pluginId) == nInvert);
    check("rescan: as many image effect plug-ins (ImageEffect::PluginCache::getPlugins())",
          imageEffectPluginCache.getPlugins().size() == nEffects && imageEffectPluginCache.getPluginsByID().size() == nIds);
    check("rescan: getPluginById() finds the plug-in", imageEffectPluginCache.getPluginById(pluginId) != NULL);
    check("getPluginById(no such plug-in) = NULL", imageEffectPluginCache.getPluginById("no.such.plugin") == NULL);
    check("getPluginById(id, major) finds the plug-in", imageEffectPluginCache.getPluginById(pluginId, imageEffectPluginCache.getPluginById(pluginId)->getVersionMajor()) == imageEffectPluginCache.getPluginById(pluginId));

    std::ostringstream written;
    pc->writePluginCache(written);
    const std::string cache = written.str();
    {
      // read into another PluginCache: the singleton doesn't change, and the other one writes
      // the same cache
      ScratchCache other(host);
      const bool ok = other.read(cache);
      std::ostringstream singleton;
      pc->writePluginCache(singleton);
      check("readCache() on a PluginCache other than the singleton reads into it", ok && other.written() == cache);
      check("readCache() on a PluginCache other than the singleton leaves the singleton", singleton.str() == cache && pc->getPlugins().size() == nPlugins);
      other.cache.scanPluginFiles();
      ImageEffect::ImageEffectPlugin *a = imageEffectPluginCache.getPluginById(pluginId);
      ImageEffect::ImageEffectPlugin *b = other.effects.getPluginById(pluginId);
      check("the plug-in read from the cache, after the scan", b != NULL && b != a && countPlugins(other.cache.getPlugins(), pluginId) == nInvert);
    }
#ifdef OFX_EXTENSIONS_NATRON
    {
      // kNatronOfxImageEffectPropGPUPreference in the cache of a host that uses it: a host
      // that doesn't "must not have it there" (ofxNatron.h) ignores it, and reads the rest
      const char *const name = kNatronOfxImageEffectPropGPUPreference;
      const char *const start = "<apiproperties>";
      const size_t api = cache.find(start);
      std::string with = cache;
      if (api != std::string::npos) {
        with.insert(api + strlen(start), std::string("<property name=\"") + name + "\" type=\"int\" dimension=\"1\">"
                                         "<value index=\"0\" value=\"1\"/></property>");
      }
      for (bool applied : { false, true }) {
        host.getProperties().setIntProperty(name, applied ? 1 : 0);
        ScratchCache other(host);
        const bool ok = api != std::string::npos && other.read(with) && (applied || other.written() == cache);
        other.cache.scanPluginFiles(); // (getPlugins() lists the plug-ins after a scan)
        int n = 0, set = 0;
        for (Plugin *plug : other.cache.getPlugins()) {
          if (ImageEffect::ImageEffectPlugin *p = dynamic_cast<ImageEffect::ImageEffectPlugin *>(plug)) {
            n += p->getDescriptor().getProps().fetchProperty(name) != nullptr;
            set += p->getDescriptor().getGPUPreference() == ImageEffect::GPUPreference::InChain;
          }
        }
        check(applied ? "a cache with the GPU preference property, a host that uses it: read, for its plug-in" :
                        "a cache with the GPU preference property, another host: ignored, and the rest read",
              ok && (n > 0) == applied && set == (applied ? 1 : 0) && !other.cache.getPlugins().empty());
      }
      host.getProperties().setIntProperty(name, 0);
    }
#endif
    {
      // a malformed cache is discarded entirely (readCache() throws, nothing read is kept): the
      // cases of kMalformed that a whole cache can have
      const size_t api = cache.find("<apiproperties>");
      const size_t contexts = cache.find("\"" kOfxImageEffectPropSupportedContexts "\"");
      const size_t value = contexts == std::string::npos ? contexts : cache.find("index=\"0\"", contexts);
      check("the cache has an <apiproperties> and a kOfxImageEffectPropSupportedContexts value", api != std::string::npos && value != std::string::npos);
      for (const MalformedCase &c : kMalformed) {
        std::string bad = cache;
        if (c.bogusElement && api != std::string::npos) {
          bad.insert(api + strlen("<apiproperties>"), "<bogus/>");
        } else if (c.cacheIndex && value != std::string::npos) {
          bad.replace(value, strlen("index=\"0\""), std::string("index=\"") + c.cacheIndex + "\"");
        } else {
          continue; // (the element reader only, in propertyValues())
        }
        ScratchCache other(host);
        const bool refused = !other.read(bad, true);
        check((std::string("readCache() of a cache with ") + c.what + " fails, and keeps nothing").c_str(),
              refused && other.written().find("<bundle>") == std::string::npos);
      }
    }

    CacheSnapshot snapshot;
    snapshot.xml = cache;
    snapshot.nInvert = nInvert;
    // (the plug-in after the rescan: if a rescan replaced it, the checks above fail, and this reads
    // no freed pointer)
    ImageEffect::ImageEffectPlugin *const after = imageEffectPluginCache.getPluginById(pluginId);
    if (after && after->getBinary()) {
      const std::string &path = after->getBinary()->getBundlePath();
      const size_t slash = path.find_last_of("/\\");
      // (with its separator: a bundle "...invert.ofx.bundle" of another name doesn't match)
      snapshot.bundle = slash == std::string::npos ? path : path.substr(slash);
    }
    check("the bundle of the plug-in's binary", snapshot.bundle.size() > 1);
    return snapshot;
  }

  /// an effect instance of a project with an offset, as a letterboxed one: offset (5, 7), size 768x576
  class OffsetProjectInstance : public MyHost::MyEffectInstance {
  public:
    using MyHost::MyEffectInstance::MyEffectInstance;
    void getProjectOffset(double &x, double &y) const override { x = 5; y = 7; }
    void getProjectSize(double &x, double &y) const override { x = 768; y = 576; }
    void getProjectExtent(double &x, double &y) const override { x = 773; y = 583; }
  };

  /// The default region of definition is the project window, from the project offset, in the
  /// generator context and in the general context when no input that counts is connected; a non
  /// optional input that isn't connected doesn't count (upstream
  /// https://github.com/AcademySoftwareFoundation/openfx/pull/305). The fork's
  /// include/ofxImageEffect.h: "generator context - defaults to the project window", "general
  /// context - defaults to the union of the RoDs of all the connected non optional input clips and
  /// the 'Source' input clip (if it exists and it is connected) at the given time; if none is
  /// connected, then it is the project window". The Tester plug-in has no getRegionOfDefinition
  /// (the Support library replies default), and its Source is not optional in the general context;
  /// the noise plug-in returns an infinite RoD, so its generator default is read from
  /// calcDefaultRegionOfDefinition().
  void defaultRegionOfDefinition(ImageEffect::PluginCache &imageEffectPluginCache)
  {
    RegressionSection section;
    const OfxRectD window = { 5., 7., 773., 583. };
    const OfxPointD scale = { 1., 1. };
    const auto same = [](const OfxRectD &a, const OfxRectD &b) {
      return a.x1 == b.x1 && a.y1 == b.y1 && a.x2 == b.x2 && a.y2 == b.y2;
    };
    const auto print = [](const char *what, const OfxRectD &r) {
      std::printf("suiteHandleChecks: %s: (%g, %g, %g, %g)\n", what, r.x1, r.y1, r.x2, r.y2);
    };
    ImageEffect::ImageEffectPlugin *tester = imageEffectPluginCache.getPluginById("net.sf.openfx.GenericTestPlugin");
    ImageEffect::Descriptor *general = tester ? tester->getContext(kOfxImageEffectContextGeneral) : NULL;
    check("default RoD: the Tester plug-in in the general context", general != NULL);
    if (general) {
      OffsetProjectInstance inst(tester, *general, kOfxImageEffectContextGeneral);
      const bool created = inst.populate() == kOfxStatOK && inst.createInstanceAction() == kOfxStatOK;
      check("default RoD: the Tester instance", created);
      if (created) {
        // every input disconnected (hostDemo's inputs are connected to a pattern by default), but
        // Source when sourceRod is given, connected to an input with that RoD
        const auto rodWith = [&](const double *sourceRod) {
          const int n = (int)inst.getDescriptor().getClipsByOrder().size();
          for (int i = 0; i < n; ++i) {
            MyHost::MyClipInstance *clip = dynamic_cast<MyHost::MyClipInstance *>(inst.getNthClip(i));
            if (clip && !clip->isOutput()) {
              MyHost::InputSpec spec;
              spec.type = MyHost::InputSpec::eNone;
              if (sourceRod && clip->getName() == kOfxImageEffectSimpleSourceClipName) {
                spec.type = MyHost::InputSpec::eRod;
                std::copy(sourceRod, sourceRod + 4, spec.rod);
              }
              clip->setInput(spec);
            }
          }
          OfxRectD rod = { 0., 0., 0., 0. };
          const OfxStatus st = inst.getRegionOfDefinitionAction(0., scale,
#ifdef OFX_EXTENSIONS_NUKE
                                                                0,
#endif
                                                                rod);
          if (st != kOfxStatReplyDefault) {
            std::printf("suiteHandleChecks: the Tester's getRegionOfDefinition: %s\n", OFX::StatStr(st));
          }
          return st == kOfxStatReplyDefault ? rod : OfxRectD{ 0., 0., 0., 0. };
        };
        const OfxRectD unconnected = rodWith(nullptr);
        if (!same(unconnected, window)) {
          print("general context, no input connected: RoD", unconnected);
        }
        check("default RoD, general context, its non optional Source and its optional inputs unconnected: the project window "
              "(5, 7, 773, 583)", same(unconnected, window));
        const double sourceRod[4] = { 10., 20., 30., 40. };
        const OfxRectD connected = rodWith(sourceRod);
        if (!same(connected, OfxRectD{ 10., 20., 30., 40. })) {
          print("general context, Source connected: RoD", connected);
        }
        check("default RoD, general context, Source connected, the other inputs unconnected: Source's RoD",
              same(connected, OfxRectD{ 10., 20., 30., 40. }));
        inst.destroyInstanceAction();
      }
    }
    ImageEffect::ImageEffectPlugin *noise = imageEffectPluginCache.getPluginById("net.sf.openfx.noisePlugin");
    ImageEffect::Descriptor *generator = noise ? noise->getContext(kOfxImageEffectContextGenerator) : NULL;
    check("default RoD: the noise plug-in in the generator context", generator != NULL);
    if (generator) {
      OffsetProjectInstance inst(noise, *generator, kOfxImageEffectContextGenerator);
      const OfxRectD rod = inst.calcDefaultRegionOfDefinition(0., scale
#ifdef OFX_EXTENSIONS_NUKE
                                                             , 0
#endif
                                                             );
      if (!same(rod, window)) {
        print("generator context: default RoD", rod);
      }
      check("default RoD, generator context: the project window (5, 7, 773, 583)", same(rod, window));
    }
  }

  /// the clips of an instance: getNthClip() is NULL out of range (#218, bec213bb); and, with the
  /// Nuke extensions, the base class's kFnOfxImageEffectPropComponentsPresent: the colour plane
  /// whatever the components, none on a disconnected input (#342, #347), and the string a plug-in
  /// got stays valid across a disconnect and a reconnect (#355)
  void clips(ImageEffect::Instance *instance)
  {
    RegressionSection section;
    // getNthClip(): NULL out of range
    const int nClips = (int)instance->getDescriptor().getClipsByOrder().size();
    check("getNthClip(0) != NULL", nClips > 0 && instance->getNthClip(0) != NULL);
    check("getNthClip(-1) = NULL", instance->getNthClip(-1) == NULL);
    check("getNthClip(number of clips) = NULL", instance->getNthClip(nClips) == NULL);
#ifdef OFX_EXTENSIONS_NUKE
    ImageEffect::ClipInstance *source = instance->getClip(kOfxImageEffectSimpleSourceClipName);
    ImageEffect::ClipInstance *output = instance->getClip(kOfxImageEffectOutputClipName);
    const OfxPropertySuiteV1 *props = (const OfxPropertySuiteV1 *)Property::GetSuite(1);
    check("Source and Output clips", source && output && props);
    if (source && output && props) {
      const std::string sourceComponents = source->getComponents(), outputComponents = output->getComponents();
      source->setComponents(kOfxImageComponentRGBA);
      output->setComponents(kOfxImageComponentAlpha);
      const char *s = NULL, *o = NULL;
      const OfxStatus ss = props->propGetString(source->getPropHandle(), kFnOfxImageEffectPropComponentsPresent, 0, &s);
      const OfxStatus os = props->propGetString(output->getPropHandle(), kFnOfxImageEffectPropComponentsPresent, 0, &o);
      int sn = -1, on = -1;
      props->propGetDimension(source->getPropHandle(), kFnOfxImageEffectPropComponentsPresent, &sn);
      props->propGetDimension(output->getPropHandle(), kFnOfxImageEffectPropComponentsPresent, &on);
      check("kFnOfxImageEffectPropComponentsPresent of Source and Output", ss == kOfxStatOK && os == kOfxStatOK && s && o);
      check("kFnOfxImageEffectPropComponentsPresent of Source and Output: dimension 1", sn == 1 && on == 1);
      if (s && o) {
        check("kFnOfxImageEffectPropComponentsPresent of Source and Output: the colour plane, whatever the components (RGBA, Alpha)",
              std::strcmp(s, kFnOfxImagePlaneColour) == 0 && std::strcmp(o, kFnOfxImagePlaneColour) == 0);
      }
      source->setComponents(sourceComponents);
      output->setComponents(outputComponents);
      // a disconnected input: "the planes [...] that exist on the clip", none
      MyHost::MyClipInstance *mySource = dynamic_cast<MyHost::MyClipInstance *>(source);
      check("Source is a MyClipInstance", mySource != NULL);
      if (mySource) {
        const MyHost::InputSpec input = mySource->getInput();
        MyHost::InputSpec none;
        none.type = MyHost::InputSpec::eNone;
        mySource->setInput(none);
        int dn = -1;
        const OfxStatus ds = props->propGetDimension(source->getPropHandle(), kFnOfxImageEffectPropComponentsPresent, &dn);
        check("kFnOfxImageEffectPropComponentsPresent of a disconnected Source: dimension 0", ds == kOfxStatOK && dn == 0);
        mySource->setInput(input);
        dn = -1;
        props->propGetDimension(source->getPropHandle(), kFnOfxImageEffectPropComponentsPresent, &dn);
        check("kFnOfxImageEffectPropComponentsPresent of Source connected again: dimension 1", dn == 1);
        // the const char* a plug-in kept stays valid: the same string after a disconnect and a reconnect
        const char *again = NULL;
        props->propGetString(source->getPropHandle(), kFnOfxImageEffectPropComponentsPresent, 0, &again);
        check("kFnOfxImageEffectPropComponentsPresent of Source connected again: the same string", s && again == s);
      }
    }
#endif
  }

  /// the default clip depth (ImageEffect::Instance::bestSupportedDepth()) is a depth that both the
  /// plug-in and the host support ("Indicates the bit depths support by a plug-in or host",
  /// kOfxImageEffectPropSupportedPixelDepths). hostDemo's host supports byte, short and float, not
  /// half: a float default on a plug-in that supports half and short is short (it was half, which
  /// hostDemo can't make), and a half one on a byte, half and float plug-in is float. The plug-in's
  /// depths are set on the instance, and restored after.
  void hostDepths(ImageEffect::Instance *instance)
  {
    RegressionSection section;
    Property::String *depths = instance->getProps().fetchStringProperty(kOfxImageEffectPropSupportedPixelDepths);
    check("the instance's kOfxImageEffectPropSupportedPixelDepths", depths != NULL);
    if (!depths) {
      return;
    }
    std::vector<std::string> saved;
    for (int i = 0; i < depths->getDimension(); ++i) {
      saved.push_back(depths->getValue(i));
    }
    const struct { const char *depth; std::vector<const char *> plugin; const char *expected; } cases[] = {
      { kOfxBitDepthFloat, { kOfxBitDepthHalf, kOfxBitDepthShort }, kOfxBitDepthShort },
      { kOfxBitDepthHalf, { kOfxBitDepthByte, kOfxBitDepthHalf, kOfxBitDepthFloat }, kOfxBitDepthFloat },
    };
    for (const auto &c : cases) {
      depths->setValueN(c.plugin.data(), (int)c.plugin.size());
      const std::string got = instance->bestSupportedDepth(c.depth);
      if (got != c.expected) {
        std::printf("suiteHandleChecks: host depths: %s gives %s\n", c.depth, got.c_str());
      }
      check(std::string("host depths: ") + c.depth + " on a plug-in without it gives " + c.expected +
            ", which hostDemo's host supports", got == c.expected);
    }
    std::vector<const char *> values;
    for (const std::string &d : saved) {
      values.push_back(d.c_str());
    }
    depths->setValueN(values.data(), (int)values.size());
  }

  /// MyImage::getPixelRGB8(), which hostDemo writes PPM files with, gives a two-component plane
  /// (motion vectors, disparity: -i Clip@Plane=spec) its two components and 0 for blue: it read
  /// blue from an uninitialized array (GCC 11: -Wmaybe-uninitialized). An uninitialized value may
  /// happen to be 0, so this check can pass without the fix; it stays as a regression check.
  void twoComponentPixels(ImageEffect::Instance *instance)
  {
    RegressionSection section;
    MyHost::MyClipInstance *source = dynamic_cast<MyHost::MyClipInstance *>(instance->getClip(kOfxImageEffectSimpleSourceClipName));
    check("two-component planes: the Source clip is a MyClipInstance", source != NULL);
    MyHost::InputPlane plane;
    std::string clip, name, error;
    const bool parsed = MyHost::parseInputPlaneArg("Source@ForwardMotionVector=solid:0.2,0.4,0.6,1", clip, name, plane, error);
    check("two-component planes: Source@ForwardMotionVector=solid:0.2,0.4,0.6,1 is parsed", parsed);
    if (!source || !parsed) {
      return;
    }
    const OfxRectI bounds = { 0, 0, 2, 2 };
    const OfxPointD scale = { 1., 1. };
    const MyHost::MyImage image(*source, 0., 0, bounds, bounds, scale, false, &plane);
    for (int y = 0; y < 2; ++y) {
      for (int x = 0; x < 2; ++x) {
        int rgb[3] = { -1, -1, -1 };
        bool notWritten = false;
        const bool inside = image.getPixelRGB8(x, y, rgb, notWritten);
        if (rgb[0] != 51 || rgb[1] != 102 || rgb[2] != 0) {
          std::printf("suiteHandleChecks: two-component planes: pixel (%d,%d) of %s gives %d %d %d\n", x, y,
                      image.getDepth().c_str(), rgb[0], rgb[1], rgb[2]);
        }
        check("two-component planes: getPixelRGB8() gives u, v and 0", inside && !notWritten &&
              image.getNComponents() == 2 && rgb[0] == 51 && rgb[1] == 102 && rgb[2] == 0);
      }
    }
  }

  /// an image effect API cache whose newPlugin() throws, as when it runs out of memory
  class ThrowingEffectsCache : public ImageEffect::PluginCache {
  public:
    std::string thrownFor; ///< the file of the binary whose plug-in made it throw
    explicit ThrowingEffectsCache(ImageEffect::Host *host) : ImageEffect::PluginCache(host) {}
    using ImageEffect::PluginCache::newPlugin;
    virtual Plugin *newPlugin(PluginBinary *pb, int /*pi*/, OfxPlugin * /*plug*/)
    {
      thrownFor = pb->getFilePath();
      throw std::bad_alloc();
    }
  };

#if !defined(_WIN32)
  /// the lowest free file descriptor: it is higher if one leaked
  int lowestFreeFd()
  {
    const int fd = open("/dev/null", O_RDONLY);
    if (fd >= 0) {
      close(fd);
    }
    return fd;
  }
#endif

  /// #232: a scan that throws (here from the API cache, while the first binary is scanned) passes
  /// the exception to the caller, and closes the directories it opened (a file descriptor leak)
  void scanThrows(MyHost::Host &host)
  {
    RegressionSection section;
#if !defined(_WIN32)
    const int fd = lowestFreeFd();
#endif
    bool thrown = false;
    {
      ThrowingEffectsCache throwingEffects(&host); // (destroyed after the plug-ins of other)
      PluginCache other;
      throwingEffects.registerInCache(other);
      try {
        other.scanPluginFiles();
      } catch (const std::bad_alloc &) {
        thrown = true;
      }
      check("a scan that throws: the exception reaches the caller", thrown && !throwingEffects.thrownFor.empty());
    }
#if !defined(_WIN32)
    check("a scan that throws closes the directories it opened", lowestFreeFd() == fd);
#endif
    ImageEffect::gImageEffectHost = &host;
  }

  /// Natron#1385 (https://github.com/NatronGitHub/Natron/issues/1385): kOfxPropType of a param
  /// instance is kOfxTypeParameterInstance ("string value on the ::kOfxPropType property for all
  /// parameter instances", ofxParam.h; a valid value of kOfxPropType, ofxCore.h), and of its
  /// descriptor kOfxTypeParameter ("for all parameter definitions"). The instance copies the
  /// descriptor's properties, which left kOfxTypeParameter on it. Read-only for the plug-in on both.
  void paramInstanceType(const OfxParameterSuiteV1 *ps, const OfxPropertySuiteV1 *propSuite,
                         OfxParamHandle descParam, OfxParamHandle instParam)
  {
    RegressionSection section;
    OfxPropertySetHandle dp = NULL, ip = NULL;
    const bool ok = ps->paramGetPropertySet(descParam, &dp) == kOfxStatOK && ps->paramGetPropertySet(instParam, &ip) == kOfxStatOK;
    check("paramInstanceType: the property sets of the param descriptor and instance", ok);
    if (!ok) {
      return;
    }
    const char *type = NULL;
    check("param descriptor: kOfxPropType = kOfxTypeParameter",
          propSuite->propGetString(dp, kOfxPropType, 0, &type) == kOfxStatOK && type && std::strcmp(type, kOfxTypeParameter) == 0);
    type = NULL;
    const bool instanceType = propSuite->propGetString(ip, kOfxPropType, 0, &type) == kOfxStatOK && type &&
                              std::strcmp(type, kOfxTypeParameterInstance) == 0;
    if (!instanceType) {
      std::printf("suiteHandleChecks: param instance: kOfxPropType = %s\n", type ? type : "(none)");
    }
    check("param instance: kOfxPropType = kOfxTypeParameterInstance", instanceType);
    check("param instance: propSetString(kOfxPropType) = kOfxStatErrValue",
          propSuite->propSetString(ip, kOfxPropType, 0, kOfxTypeParameter) == kOfxStatErrValue);
  }

  /// Natron#1385 (https://github.com/NatronGitHub/Natron/issues/1385): an effect handle that is
  /// not an effect descriptor or instance (here zeroed memory) is rejected by every suite function
  /// that takes one. ImageEffect::Base had no magic number, and its verifyMagic() (a virtual call
  /// on that memory) always returned true. The statuses: "kOfxStatErrBadHandle - effectInstance
  /// was invalid" (ofxProgress.h), "the effect handle was invalid" (ofxTimeLine.h),
  /// "kOfxStatErrBadHandle if instanceHandle is not valid, memoryHandle is set to NULL"
  /// (imageMemoryAlloc, ofxImageEffect.h), "the handle was rubbish" (setPersistentMessage and
  /// clearPersistentMessage, ofxMessage.h). message() has no bad-handle status: the message goes
  /// to the host, as for a NULL handle. abort() gives 1 (stop). A real descriptor still passes.
  void effectHandleMagic(MyHost::Host &host, OfxImageEffectHandle descriptor)
  {
    RegressionSection section;
    const OfxProgressSuiteV1 *progress1 = (const OfxProgressSuiteV1 *)host.fetchSuite(kOfxProgressSuite, 1);
    const OfxProgressSuiteV2 *progress2 = (const OfxProgressSuiteV2 *)host.fetchSuite(kOfxProgressSuite, 2);
    const OfxTimeLineSuiteV1 *timeline = (const OfxTimeLineSuiteV1 *)host.fetchSuite(kOfxTimeLineSuite, 1);
    const OfxImageEffectSuiteV1 *effects = (const OfxImageEffectSuiteV1 *)host.fetchSuite(kOfxImageEffectSuite, 1);
    const OfxMessageSuiteV2 *messages = (const OfxMessageSuiteV2 *)host.fetchSuite(kOfxMessageSuite, 2);
    check("effectHandleMagic: the progress, timeline, image effect and message suites",
          progress1 && progress2 && timeline && effects && messages);
    if (!progress1 || !progress2 || !timeline || !effects || !messages) {
      return;
    }
    std::vector<unsigned char> notAnEffect(2 * sizeof(ImageEffect::Instance), 0);
    void *h = &notAnEffect[0];
    double t = 0., t1 = 0., t2 = 0.;
    check("progress(not an effect) = kOfxStatErrBadHandle",
          progress1->progressStart(h, "label") == kOfxStatErrBadHandle &&
          progress2->progressStart(h, "message", NULL) == kOfxStatErrBadHandle &&
          progress2->progressUpdate(h, 0.5) == kOfxStatErrBadHandle &&
          progress2->progressEnd(h) == kOfxStatErrBadHandle);
    check("timeline(not an effect) = kOfxStatErrBadHandle",
          timeline->getTime(h, &t) == kOfxStatErrBadHandle &&
          timeline->gotoTime(h, 1.) == kOfxStatErrBadHandle &&
          timeline->getTimeBounds(h, &t1, &t2) == kOfxStatErrBadHandle);
    OfxPropertySetHandle props = (OfxPropertySetHandle)&host; // (not NULL: the function sets it to NULL)
    OfxParamSetHandle params = (OfxParamSetHandle)&host;
    check("getPropertySet(not an effect) = kOfxStatErrBadHandle, NULL",
          effects->getPropertySet((OfxImageEffectHandle)h, &props) == kOfxStatErrBadHandle && props == NULL);
    check("getParamSet(not an effect) = kOfxStatErrBadHandle, NULL",
          effects->getParamSet((OfxImageEffectHandle)h, &params) == kOfxStatErrBadHandle && params == NULL);
    OfxImageClipHandle clip = (OfxImageClipHandle)&host;
    props = (OfxPropertySetHandle)&host;
    check("clipDefine(not an effect) = kOfxStatErrBadHandle, NULL",
          effects->clipDefine((OfxImageEffectHandle)h, kOfxImageEffectSimpleSourceClipName, &props) == kOfxStatErrBadHandle && props == NULL);
    props = (OfxPropertySetHandle)&host;
    check("clipGetHandle(not an effect) = kOfxStatErrBadHandle, NULL",
          effects->clipGetHandle((OfxImageEffectHandle)h, kOfxImageEffectSimpleSourceClipName, &clip, &props) == kOfxStatErrBadHandle &&
          clip == NULL && props == NULL);
    check("abort(not an effect) = 1", effects->abort((OfxImageEffectHandle)h) == 1);
    OfxImageMemoryHandle memory = (OfxImageMemoryHandle)&host;
    check("imageMemoryAlloc(not an effect) = kOfxStatErrBadHandle, NULL",
          effects->imageMemoryAlloc((OfxImageEffectHandle)h, 16, &memory) == kOfxStatErrBadHandle && memory == NULL);
    check("message(not an effect) is posted on the host, as for NULL",
          messages->message(h, kOfxMessageLog, NULL, "effectHandleMagic\n") == messages->message(NULL, kOfxMessageLog, NULL, "effectHandleMagic\n"));
    check("setPersistentMessage(not an effect) = kOfxStatErrBadHandle",
          messages->setPersistentMessage(h, kOfxMessageError, NULL, "effectHandleMagic\n") == kOfxStatErrBadHandle);
    check("clearPersistentMessage(not an effect) = kOfxStatErrBadHandle", messages->clearPersistentMessage(h) == kOfxStatErrBadHandle);
#ifdef OFX_EXTENSIONS_NUKE
    const FnOfxImageEffectPlaneSuiteV2 *planes = (const FnOfxImageEffectPlaneSuiteV2 *)host.fetchSuite(kFnOfxImageEffectPlaneSuite, 2);
    check("effectHandleMagic: the Nuke plane suite V2", planes != NULL);
    if (planes) {
      int nViews = -1;
      const char *viewName = "x";
      check("getViewCount(not an effect) = kOfxStatErrBadHandle, 0",
            planes->getViewCount((OfxImageEffectHandle)h, &nViews) == kOfxStatErrBadHandle && nViews == 0);
      check("getViewName(not an effect) = kOfxStatErrBadHandle, NULL",
            planes->getViewName((OfxImageEffectHandle)h, 0, &viewName) == kOfxStatErrBadHandle && viewName == NULL);
    }
#endif
    check("getPropertySet(effect descriptor) = kOfxStatOK",
          effects->getPropertySet(descriptor, &props) == kOfxStatOK && props != NULL);
  }

  /// Natron#1385 (https://github.com/NatronGitHub/Natron/issues/1385): of two plug-ins with the
  /// same identifier and version (identifiers "should be unique among all plug-ins",
  /// ofxPluginStruct.rst), the one in the earlier plug-in path entry wins (HostSupport's rule),
  /// the entry that holds a bundle being the first one that is a directory above it, and the
  /// three lookups (getPluginsByIDMajor(), getPluginsByID(), getPluginById(), which hostDemo and
  /// ofxh use) agree. The last entry that was a string prefix of the bundle path was taken: "OFX",
  /// listed last, took the bundle of "OFXPlugins", listed first (no separator check), and "n/OFX",
  /// listed last, the bundle of "n/OFX/sub", listed first (the last match); and getPluginById()
  /// and getPluginsByID() kept the copy confirmed first, which, from a plug-in cache written with
  /// another path order (the third case), is not the first entry's. A non-recursive entry above
  /// the second entry, listed before the first, ranked the second entry's bundle as its own,
  /// although only the second entry's scan finds it (the fourth case): the rank is now the first
  /// entry whose scan found the bundle. Each case copies the bundle of the plug-in (bundlePath)
  /// into the first and the second entries, and checks that the first copy wins. The entries go
  /// before those of OFX_PLUGIN_PATH (which holds the original).
  void pluginPathRank(MyHost::Host &host, const std::string &bundlePath, const std::string &pluginId)
  {
    RegressionSection section;
    namespace fs = std::filesystem;
#if defined(WINDOWS)
    const fs::path bundle(OFX::utf8_to_utf16(bundlePath));
#else
    const fs::path bundle(bundlePath);
#endif
    struct Case {
      const char *what;
      const char *first, *second, *third; ///< the entries, in plug-in path order; the third holds no copy
      bool reversedCache; ///< read a cache that a scan with the first two entries swapped wrote
      const char *nonRecursive; ///< if not null, an entry before the others, scanned non-recursively, holding no copy
    };
    const Case cases[] = {
      { "an entry that is a string prefix of an earlier one, without a separator", "OFXPlugins", "q", "OFX", false, nullptr },
      { "an entry that holds an earlier one", "n/OFX/sub", "q", "n/OFX", false, nullptr },
      { "a plug-in cache written with the first two entries swapped", "a", "b", "c", true, nullptr },
      { "a non-recursive entry above a later one", "b", "a/sub", "c", false, "a" },
    };
    std::error_code ec; // (a failure fails the checks below, without an exception)
    // (unique: two builds may run their checks at the same time)
    const fs::path root = fs::temp_directory_path(ec) / ("suiteHandleChecks-rank-" + std::to_string(std::random_device()()));
    int n = 0;
    for (const Case &c : cases) {
      const fs::path dir = root / std::to_string(n++);
      const fs::path first = dir / fs::path(c.first).make_preferred(), second = dir / fs::path(c.second).make_preferred(), third = dir / fs::path(c.third).make_preferred();
      bool copied = true;
      for (const fs::path &d : { first, second, third }) {
        fs::create_directories(d, ec);
        copied = copied && !ec;
      }
      for (const fs::path &d : { first, second }) {
        fs::copy(bundle, d / bundle.filename(), fs::copy_options::recursive, ec);
        copied = copied && !ec;
      }
      check(std::string("plug-in path rank, ") + c.what + ": the copies of the bundle", copied);
      if (!copied) {
        continue;
      }
      std::string cacheXml;
      if (c.reversedCache) {
        ScratchCache writer(host);
        writer.cache.prependFileToPath(toUtf8(third));
        writer.cache.prependFileToPath(toUtf8(first));
        writer.cache.prependFileToPath(toUtf8(second));
        writer.cache.scanPluginFiles();
        cacheXml = writer.written();
      }
      const std::string expected = toUtf8(first / bundle.filename());
      std::string byMajor, byId, byIdMap;
      {
        ScratchCache other(host);
        const bool read = !c.reversedCache || other.read(cacheXml);
        check(std::string("plug-in path rank, ") + c.what + ": the cache is read", read);
        other.cache.prependFileToPath(toUtf8(third));
        other.cache.prependFileToPath(toUtf8(second));
        other.cache.prependFileToPath(toUtf8(first));
        if (c.nonRecursive) {
          other.cache.prependFileToPath(toUtf8(dir / c.nonRecursive), false);
        }
        other.cache.scanPluginFiles();
        for (const auto &it : other.effects.getPluginsByIDMajor()) {
          if (it.first.getId() == pluginId) {
            byMajor += (byMajor.empty() ? "" : " ") + it.second->getBinary()->getBundlePath();
          }
        }
        ImageEffect::ImageEffectPlugin *plugin = other.effects.getPluginById(pluginId);
        byId = plugin ? plugin->getBinary()->getBundlePath() : "(none)";
        const auto found = other.effects.getPluginsByID().find(pluginId);
        byIdMap = found != other.effects.getPluginsByID().end() ? found->second->getBinary()->getBundlePath() : "(none)";
      }
      // (one major version: Invert has one plug-in with this identifier)
      const struct { const char *lookup; const std::string &winner; } lookups[] = {
        { "getPluginsByIDMajor()", byMajor }, { "getPluginById()", byId }, { "getPluginsByID()", byIdMap },
      };
      for (const auto &l : lookups) {
        if (l.winner != expected) {
          std::printf("suiteHandleChecks: plug-in path rank, %s: %s gives %s\n", c.what, l.lookup, l.winner.c_str());
        }
        check(std::string("plug-in path rank, ") + c.what + ": " + l.lookup + " gives the plug-in of the first entry", l.winner == expected);
      }
    }
    fs::remove_all(root, ec);
  }

  /// Natron#2863: a binary reached through two paths (the directory and "<dir>/.") is one binary, scanned once.
  /// A rescan whose path lists the second spelling first keeps the binary, and its plug-in, under the
  /// path in the cache: a new PluginBinary would load and describe the plug-in again, and deleting the
  /// old one would send kOfxActionUnload under the new one.
  void aliasedBinaryRescan(MyHost::Host &host, const std::string &bundlePath, const std::string &pluginId)
  {
    RegressionSection section;
    namespace fs = std::filesystem;
#if defined(WINDOWS)
    const fs::path bundle(OFX::utf8_to_utf16(bundlePath));
#else
    const fs::path bundle(bundlePath);
#endif
    std::error_code ec; // (a failure fails the checks below, without an exception)
    // (unique: two builds may run their checks at the same time)
    const fs::path dir = fs::temp_directory_path(ec) / ("suiteHandleChecks-alias-" + std::to_string(std::random_device()()));
    fs::create_directories(dir, ec);
    bool copied = !ec;
    fs::copy(bundle, dir / bundle.filename(), fs::copy_options::recursive, ec);
    copied = copied && !ec;
    check("aliased binary: the copy of the bundle", copied);
    if (copied) {
      int n = -1; // the copies of the plug-in that the directory and OFX_PLUGIN_PATH give
      {
        ScratchCache once(host);
        once.cache.prependFileToPath(toUtf8(dir));
        once.cache.scanPluginFiles();
        n = countPlugins(once.cache.getPlugins(), pluginId);
      }
      ScratchCache other(host);
      other.cache.prependFileToPath(toUtf8(dir));
      other.cache.addFileToPath(toUtf8(dir / "."));
      other.cache.scanPluginFiles();
      ImageEffect::ImageEffectPlugin *const first = other.effects.getPluginById(pluginId);
      const std::string firstBundle = first ? first->getBinary()->getBundlePath() : std::string();
      check("aliased binary: the directory and <dir>/. give the plug-in once, under the directory",
            first != NULL && countPlugins(other.cache.getPlugins(), pluginId) == n &&
            firstBundle == toUtf8(dir / bundle.filename()));
      // the path is now <dir>/., <dir>, (OFX_PLUGIN_PATH), <dir>/.
      other.cache.prependFileToPath(toUtf8(dir / "."));
      other.cache.scanPluginFiles();
      ImageEffect::ImageEffectPlugin *const second = other.effects.getPluginById(pluginId);
      check("aliased binary: a rescan with <dir>/. first keeps the plug-in and its path",
            second == first && countPlugins(other.cache.getPlugins(), pluginId) == n &&
            second != NULL && second->getBinary()->getBundlePath() == firstBundle);
    }
    fs::remove_all(dir, ec);
  }

  /// #395: a param, param set, clip, image memory or interact handle that is not one (zeroed
  /// memory; a property set handle, such as the one that paramDefine, clipDefine or clipGetHandle
  /// returns, passed for the param or clip handle, or getPropertySet's for the param set; or a
  /// handle of another type, such as the effect handle passed for its param set) is rejected by every suite function that takes one. Param::Base, ClipBase and
  /// Memory::Instance had no magic number, and their verifyMagic() (a virtual call on that memory)
  /// always returned true; Param::BaseSet and Interact::Base had no check at all. The statuses:
  /// "kOfxStatErrBadHandle - if the parameter handle was invalid" (ofxParam.h; "if the plugin
  /// handle was invalid" for paramDefine and paramGetHandle, "if the instance handle was invalid"
  /// for paramEditBegin and paramEditEnd), "the clip handle was invalid" (clipGetImage, clipGetRegionOfDefinition,
  /// ofxImageEffect.h), "kOfxStatErrBadHandle if the value of memoryHandle was not a valid pointer
  /// returned by OfxImageEffectSuiteV1::imageMemoryAlloc" (imageMemoryFree, imageMemoryLock,
  /// imageMemoryUnlock); ofxInteract.h lists none, so the interact suite gives kOfxStatErrBadHandle
  /// as for NULL, and the DrawSuite kOfxStatFailed (ofxDrawSuite.h). Real handles still pass.
  void handleMagic(MyHost::Host &host, const OfxParameterSuiteV1 *ps, OfxParamHandle instParam)
  {
    RegressionSection section;
    const OfxImageEffectSuiteV1 *ies = (const OfxImageEffectSuiteV1 *)host.fetchSuite(kOfxImageEffectSuite, 1);
    const OfxInteractSuiteV1 *is = (const OfxInteractSuiteV1 *)Interact::GetSuite(1);
    const OfxDrawSuiteV1 *draw = (const OfxDrawSuiteV1 *)Interact::GetDrawSuite(1);
    check("handleMagic: the param, image effect, interact and draw suites", ps && ies && is && draw);
    if (!ps || !ies || !is || !draw) {
      return;
    }
    std::vector<unsigned char> zeroed(4096, 0);
    Param::Descriptor paramDesc(kOfxParamTypeDouble, "d");
    ImageEffect::ClipDescriptor clipDesc(kOfxImageEffectSimpleSourceClipName);
    Interact::Descriptor interactDesc;
    // each kind of handle, as zeroed memory and as a property set handle (that of a param, a clip
    // and an interact descriptor)
    TestSetDescriptor setDesc;
    TestSetInstance setInst;
    ImageEffect::Descriptor effectDesc("/nonexistent", NULL);
    const struct {
      const char *what;
      void *notParam, *notParamSet, *notClip, *notMemory, *notInteract;
    } foreign[] = {
      { "zeroed memory", &zeroed[0], &zeroed[0], &zeroed[0], &zeroed[0], &zeroed[0] },
      { "a property set", paramDesc.getPropHandle(), setDesc.getParamSetProps().getHandle(), clipDesc.getPropHandle(),
        paramDesc.getPropHandle(), interactDesc.getPropHandle() },
      // a real handle of another type: each magic number differs, at the same offset
      { "another handle type", clipDesc.getHandle(), effectDesc.getHandle(), paramDesc.getHandle(), clipDesc.getHandle(),
        paramDesc.getHandle() },
    };
    const OfxRectD region = { 0., 0., 1., 1. };
    for (const auto &f : foreign) {
      const std::string as = std::string("(") + f.what + ")";
      OfxPropertySetHandle props = (OfxPropertySetHandle)&host; // not NULL: the function sets it to NULL
      const OfxParamHandle p = (OfxParamHandle)f.notParam;
      double d = 0., d2 = 0.;
      unsigned int n = 0;
      int index = 0;
      check("paramGetPropertySet" + as + " = kOfxStatErrBadHandle", ps->paramGetPropertySet(p, &props) == kOfxStatErrBadHandle);
      check("paramGetValue, paramGetValueAtTime, paramGetDerivative, paramGetIntegral" + as + " = kOfxStatErrBadHandle",
            ps->paramGetValue(p, &d) == kOfxStatErrBadHandle && ps->paramGetValueAtTime(p, 0., &d) == kOfxStatErrBadHandle &&
            ps->paramGetDerivative(p, 0., &d) == kOfxStatErrBadHandle && ps->paramGetIntegral(p, 0., 1., &d) == kOfxStatErrBadHandle);
      check("paramSetValue, paramSetValueAtTime" + as + " = kOfxStatErrBadHandle",
            ps->paramSetValue(p, 1.) == kOfxStatErrBadHandle && ps->paramSetValueAtTime(p, 0., 1.) == kOfxStatErrBadHandle);
      check("paramGetNumKeys, paramGetKeyTime, paramGetKeyIndex" + as + " = kOfxStatErrBadHandle",
            ps->paramGetNumKeys(p, &n) == kOfxStatErrBadHandle && ps->paramGetKeyTime(p, 0, &d2) == kOfxStatErrBadHandle &&
            ps->paramGetKeyIndex(p, 0., 0, &index) == kOfxStatErrBadHandle);
      check("paramDeleteKey, paramDeleteAllKeys" + as + " = kOfxStatErrBadHandle",
            ps->paramDeleteKey(p, 0.) == kOfxStatErrBadHandle && ps->paramDeleteAllKeys(p) == kOfxStatErrBadHandle);
      check("paramCopy" + as + " = kOfxStatErrBadHandle",
            ps->paramCopy(instParam, p, 0., NULL) == kOfxStatErrBadHandle && ps->paramCopy(p, instParam, 0., NULL) == kOfxStatErrBadHandle);

      const OfxParamSetHandle s = (OfxParamSetHandle)f.notParamSet;
      OfxParamHandle ph = (OfxParamHandle)&host;
      props = (OfxPropertySetHandle)&host;
      check("paramDefine" + as + " = kOfxStatErrBadHandle, NULL",
            ps->paramDefine(s, kOfxParamTypeDouble, "x", &props) == kOfxStatErrBadHandle && props == NULL);
      props = (OfxPropertySetHandle)&host;
      check("paramGetHandle" + as + " = kOfxStatErrBadHandle, NULL",
            ps->paramGetHandle(s, "x", &ph, &props) == kOfxStatErrBadHandle && ph == NULL && props == NULL);
      props = (OfxPropertySetHandle)&host;
      check("paramSetGetPropertySet" + as + " = kOfxStatErrBadHandle", ps->paramSetGetPropertySet(s, &props) == kOfxStatErrBadHandle);
      check("paramEditBegin, paramEditEnd" + as + " = kOfxStatErrBadHandle",
            ps->paramEditBegin(s, "edit") == kOfxStatErrBadHandle && ps->paramEditEnd(s) == kOfxStatErrBadHandle);

      const OfxImageClipHandle c = (OfxImageClipHandle)f.notClip;
      props = (OfxPropertySetHandle)&host;
      check("clipGetPropertySet" + as + " = kOfxStatErrBadHandle, NULL", ies->clipGetPropertySet(c, &props) == kOfxStatErrBadHandle && props == NULL);
      props = (OfxPropertySetHandle)&host;
      check("clipGetImage" + as + " = kOfxStatErrBadHandle, NULL", ies->clipGetImage(c, 0., &region, &props) == kOfxStatErrBadHandle && props == NULL);
      OfxRectD rod = region;
      check("clipGetRegionOfDefinition" + as + " = kOfxStatErrBadHandle", ies->clipGetRegionOfDefinition(c, 0., &rod) == kOfxStatErrBadHandle);
#ifdef OFX_SUPPORTS_OPENGLRENDER
      const OfxImageEffectOpenGLRenderSuiteV1 *gl = (const OfxImageEffectOpenGLRenderSuiteV1 *)host.fetchSuite(kOfxOpenGLRenderSuite, 1);
      props = (OfxPropertySetHandle)&host;
      check("clipLoadTexture" + as + " = kOfxStatErrBadHandle, NULL",
            gl && gl->clipLoadTexture(c, 0., NULL, &region, &props) == kOfxStatErrBadHandle && props == NULL);
#endif
#ifdef OFX_EXTENSIONS_NUKE
      const FnOfxImageEffectPlaneSuiteV1 *planes1 = (const FnOfxImageEffectPlaneSuiteV1 *)host.fetchSuite(kFnOfxImageEffectPlaneSuite, 1);
      const FnOfxImageEffectPlaneSuiteV2 *planes2 = (const FnOfxImageEffectPlaneSuiteV2 *)host.fetchSuite(kFnOfxImageEffectPlaneSuite, 2);
      props = (OfxPropertySetHandle)&host;
      check("clipGetImagePlane V1" + as + " = kOfxStatErrBadHandle, NULL",
            planes1 && planes1->clipGetImagePlane(c, 0., kFnOfxImagePlaneColour, &region, &props) == kOfxStatErrBadHandle && props == NULL);
      props = (OfxPropertySetHandle)&host;
      check("clipGetImagePlane V2" + as + " = kOfxStatErrBadHandle, NULL",
            planes2 && planes2->clipGetImagePlane(c, 0., 0, kFnOfxImagePlaneColour, &region, &props) == kOfxStatErrBadHandle && props == NULL);
      check("clipGetRegionOfDefinition V2 (view)" + as + " = kOfxStatErrBadHandle",
            planes2 && planes2->clipGetRegionOfDefinition(c, 0., 0, &rod) == kOfxStatErrBadHandle);
#endif
#ifdef OFX_EXTENSIONS_VEGAS
      const OfxVegasStereoscopicImageSuiteV1 *stereo =
        (const OfxVegasStereoscopicImageSuiteV1 *)host.fetchSuite(kOfxVegasStereoscopicImageEffectSuite, 1);
      OfxRectD r = region;
      props = (OfxPropertySetHandle)&host;
      check("clipGetStereoscopicImage" + as + " = kOfxStatErrBadHandle, NULL",
            stereo && stereo->clipGetStereoscopicImage(c, 0., 0, &r, &props) == kOfxStatErrBadHandle && props == NULL);
#endif

      const OfxImageMemoryHandle m = (OfxImageMemoryHandle)f.notMemory;
      void *ptr = &host;
      check("imageMemoryLock" + as + " = kOfxStatErrBadHandle, NULL", ies->imageMemoryLock(m, &ptr) == kOfxStatErrBadHandle && ptr == NULL);
      check("imageMemoryUnlock" + as + " = kOfxStatErrBadHandle", ies->imageMemoryUnlock(m) == kOfxStatErrBadHandle);
      check("imageMemoryFree" + as + " = kOfxStatErrBadHandle", ies->imageMemoryFree(m) == kOfxStatErrBadHandle);

      const OfxInteractHandle i = (OfxInteractHandle)f.notInteract;
      props = (OfxPropertySetHandle)&host;
      check("interactSwapBuffers, interactRedraw" + as + " = kOfxStatErrBadHandle",
            is->interactSwapBuffers(i) == kOfxStatErrBadHandle && is->interactRedraw(i) == kOfxStatErrBadHandle);
      check("interactGetPropertySet" + as + " = kOfxStatErrBadHandle, NULL",
            is->interactGetPropertySet(i, &props) == kOfxStatErrBadHandle && props == NULL);
      check("DrawSuite setLineWidth" + as + " = kOfxStatFailed", draw->setLineWidth((OfxDrawContextHandle)i, 1.f) == kOfxStatFailed);
    }

    // the real handles still pass
    OfxPropertySetHandle props = NULL;
    check("paramGetPropertySet(param descriptor) = kOfxStatOK",
          ps->paramGetPropertySet(paramDesc.getHandle(), &props) == kOfxStatOK && props == paramDesc.getPropHandle());
    int v = -1;
    check("paramGetValue(param instance) = kOfxStatOK", ps->paramGetValue(instParam, &v) == kOfxStatOK);
    props = NULL;
    check("paramSetGetPropertySet(param set descriptor) = kOfxStatOK",
          ps->paramSetGetPropertySet(setDesc.getParamSetHandle(), &props) == kOfxStatOK && props == setDesc.getParamSetProps().getHandle());
    props = NULL;
    check("paramDefine(param set descriptor) = kOfxStatOK",
          ps->paramDefine(setDesc.getParamSetHandle(), kOfxParamTypeDouble, "x", &props) == kOfxStatOK && props != NULL);
    OfxParamHandle ph = NULL;
    check("paramGetHandle(param set descriptor) = kOfxStatOK",
          ps->paramGetHandle(setDesc.getParamSetHandle(), "x", &ph, NULL) == kOfxStatOK && ph != NULL);
    check("paramEditBegin, paramEditEnd(param set instance) = kOfxStatOK",
          ps->paramEditBegin(setInst.getParamSetHandle(), "edit") == kOfxStatOK && ps->paramEditEnd(setInst.getParamSetHandle()) == kOfxStatOK);
    ImageEffect::ClipDescriptor clipDesc2(kOfxImageEffectSimpleSourceClipName);
    OutOfMemoryClip clip(clipDesc2);
    props = NULL;
    check("clipGetPropertySet(clip instance) = kOfxStatOK",
          ies->clipGetPropertySet(clip.getHandle(), &props) == kOfxStatOK && props == clip.getPropHandle());
    props = NULL;
    check("clipGetPropertySet(clip descriptor) = kOfxStatOK",
          ies->clipGetPropertySet(clipDesc.getHandle(), &props) == kOfxStatOK && props == clipDesc.getPropHandle());
    props = (OfxPropertySetHandle)&host;
    check("clipGetImage(clip descriptor) = kOfxStatErrBadHandle, NULL",
          ies->clipGetImage(clipDesc.getHandle(), 0., &region, &props) == kOfxStatErrBadHandle && props == NULL);
    OfxImageMemoryHandle memory = NULL;
    void *ptr = NULL;
    check("imageMemoryAlloc, Lock, Unlock, Free(image memory) = kOfxStatOK",
          ies->imageMemoryAlloc(NULL, 16, &memory) == kOfxStatOK && memory != NULL &&
          ies->imageMemoryLock(memory, &ptr) == kOfxStatOK && ptr != NULL &&
          ies->imageMemoryUnlock(memory) == kOfxStatOK && ies->imageMemoryFree(memory) == kOfxStatOK);
    props = NULL;
    check("interactGetPropertySet(interact descriptor) = kOfxStatOK",
          is->interactGetPropertySet(interactDesc.getHandle(), &props) == kOfxStatOK && props == interactDesc.getPropHandle());
  }

  /// #395: the parametric param suite (HostSupport's example) rejects a param handle that is not
  /// one, as the param suite ("kOfxStatErrBadHandle - if the parameter handle was invalid",
  /// ofxParametricParam.h)
  void parametricHandleMagic(const OfxParametricParameterSuiteV1 *pp, OfxPropertySetHandle paramProps)
  {
    RegressionSection section;
    std::vector<unsigned char> zeroed(4096, 0);
    const OfxParamHandle foreign[] = { (OfxParamHandle)&zeroed[0], (OfxParamHandle)paramProps };
    for (OfxParamHandle p : foreign) {
      int n = -1;
      double v = -1.;
      check("parametric: GetNControlPoints, GetValue(not a param) = kOfxStatErrBadHandle",
            pp->parametricParamGetNControlPoints(p, 0, 0., &n) == kOfxStatErrBadHandle &&
            pp->parametricParamGetValue(p, 0, 0., 0.5, &v) == kOfxStatErrBadHandle);
    }
  }

} // Regression
} // SuiteHandleChecks
