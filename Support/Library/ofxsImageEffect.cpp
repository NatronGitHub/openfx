// Copyright OpenFX and contributors to the OpenFX project.
// SPDX-License-Identifier: BSD-3-Clause

/** @brief This file contains code that skins the ofx effect suite */

#include "ofxsSupportPrivate.h"
#include <algorithm> // for find, min, max
#include <cstring> // for strlen
#include <sstream> // stringstream
#include <set>
#include <utility> // pair
#include <vector>
#include <mutex>
#ifdef DEBUG
#include <iostream>
#endif
#include <stdexcept>
#ifdef OFX_EXTENSIONS_NUKE
#include "nuke/fnOfxExtensions.h"
#endif
#ifdef OFX_EXTENSIONS_NATRON
#include "ofxNatron.h"
#endif
#ifdef OFX_SUPPORTS_OPENGLRENDER
#include "ofxOpenGLRender.h"
#endif
#include "ofxGPURender.h" // OFX 1.5 GPU render extension properties
#include "ofxColour.h" // OFX 1.5 colour management
#include "ofxSonyVegas.h" // the VEGAS host names (hostIsVegas), with or without OFX_EXTENSIONS_VEGAS
#include "ofxsCore.h"

#if defined __APPLE__ || defined __linux__ || defined __FreeBSD__
# if __GNUC__ >= 4
#  define LOCAL  __attribute__((visibility("hidden")))
# else
#  define LOCAL
# endif
#elif defined(_WIN32) || defined(__WIN32__) || defined(WIN32)
#  define LOCAL
#else
#  error Not building on your operating system quite yet
#endif

// string utility functions
static bool ends_with(std::string const & value, std::string const & ending)
{
  if (ending.size() > value.size()) return false;
  return std::equal(ending.rbegin(), ending.rend(), value.rbegin());
}

static bool starts_with(std::string const & value, std::string const & beginning)
{
  if (beginning.size() > value.size()) return false;
  return std::equal(beginning.begin(), beginning.end(), value.begin());
}

template<typename T>
static inline void
unused(const T&) {}

#ifdef DEBUG
//table for xml encoding compatibility with expat decoding
//see expat/src/xmltok_impl.h
//and expat/src/asciitab.h
static const int charXMLCompatiblity[] =
{
    /* 0x00 */ 0, 0, 0, 0,
    /* 0x04 */ 0, 0, 0, 0,
    /* 0x08 */ 0, 1, 1, 0,
    /* 0x0C */ 0, 1, 0, 0,
    /* 0x10 */ 0, 0, 0, 0,
    /* 0x14 */ 0, 0, 0, 0,
    /* 0x18 */ 0, 0, 0, 0,
    /* 0x1C */ 0, 0, 0, 0,
};

// Check the effect descriptor for potentially bad XML in the OFX Plugin cache.
//
// The function that wrote string properties to the OFX plugin cache used to
// escape only que quote (") character. As a result, if one of the string
// properties in the Image Effect descriptor contains special characters,
// the host may be unable to read the plugin cache, giving an "xml error 4"
// (error 4 is XML_ERROR_INVALID_TOKEN).
//
// The plugin label and grouping may not contain any of these bad characters.
// The plugin description may contain characters that do not corrupt the XML,
// because kOfxActionDescribe is usually called at plugin loading.
//
// Version with the bug:
// https://github.com/ofxa/openfx/blob/34ff595a2918e9e4065603d7fc4d500ae9efc421/HostSupport/include/ofxhXml.h
// Version without the bug:
// https://github.com/ofxa/openfx/blob/64ba52fff61894759fbf3942b92659b02b2b17cd/HostSupport/include/ofxhXml.h
//
// With the old version:
// - All characters within U+0001..U+001F and U+007F..U+009F, except \t \n \r (0x09 0x0A 0x0D) are forbidden
//   in label and grouping, because these may be used to build the GUI before loading the plugin.
//   They may appear in the description, although it is not recommended.
//   The strings are UTF-8: U+0080..U+009F (the C1 controls) are the two bytes C2 80..C2 9F, and
//   the bytes 0x80..0x9F alone are continuation bytes of other characters (e.g. U+2019 is E2 80 99).
// - The '<' and '&' characters generate bad XML in all cases
// - The '>' and '\'' characters are tolerated by the expat parser, although the XML is not valid
static void validateXMLString(std::string const & s, bool strict)
{
  int lt = 0;
  int amp = 0;
  int ctrl = 0;
  int ctrllast = 0; // the code point
  int ctrlexpatbug = 0; // control characters which expat can not decode anyway, because of a bug in xmltok.c:checkCharRefNumber
  char ctrlexpatbuglast = 0;
  for (size_t i=0;i<s.size();i++) {
    // The are exactly five characters which must be escaped
    // http://www.w3.org/TR/xml/#syntax
    switch (s[i]) {
      case '\t':
      case '\n':
      case '\r':
      case '"':
      case '\'':
      case '>':
        break;
      case '<':
        ++lt;
        break;
      case '&':
        ++amp;
        break;
      default: {
        unsigned char c = static_cast<unsigned char>(s[i]);
        unsigned char next = (i + 1 < s.size()) ? static_cast<unsigned char>(s[i + 1]) : 0;
        if (c == 0xC2 && 0x80 <= next && next <= 0x9F) {
          // a C1 control, U+0080..U+009F
          ++ctrl;
          ctrllast = next;
          ++i;
        } else if ((0x01 <= c && c <= 0x1f) || c == 0x7F) {
          ++ctrl;
          ctrllast = c;
          //characters such ase eot (0x04) and stx (0x02) make expat parser bail
          //see xmltok.c in expat checkCharRefNumber() to see how expat bails on these chars.
          //also see expat/src/asciitab.h to see which characters are nonxml compatible post decode
          //(we can still encode '&' and '<' with this table, but it prevents us from encoding eot)
          //everything is compatible past ascii 0x20, so we don't check higher than this.
          if(c <= 0x1F && charXMLCompatiblity[c] == 0) {
            ++ctrlexpatbug;
            ctrlexpatbuglast = c;
          }
        }
      } break;
    }
  }
  if (lt || amp || ctrl) {
    std::cout << "Warning: the following string value may break the OFX plugin cache on older hosts,\n";
    std::cout << "because it contains:\n";
    if (lt) {
      std::cout << lt << " '<' characters\n";
    }
    if (amp) {
      std::cout << amp << " '&' characters\n";
    }
    if (ctrl) {
      if (!strict) {
        std::cout << "(nonfatal) ";
      }
      std::cout << ctrl << " invalid characters in the range U+0001..U+001F or U+007F..U+009F, last one was code point " << ctrllast << std::endl;
    }
    if (ctrlexpatbug) {
      if (!strict) {
        std::cout << "(nonfatal) ";
      }
      std::cout << ctrlexpatbug << " invalid characters in the range 0x01..0x1f which expat cannot decode (will cause xml error 'reference to invalid character number (14)'), last one was ASCII=" << (int)ctrlexpatbuglast << std::endl;

    }
    std::cout << "Raw string value (length=" << s.size() << "):\n";
    std::cout << s << std::endl;
  }
}
#else
#define validateXMLString(s,b) (void)0;
#endif

/** @brief The core 'OFX Support' namespace, used by plugin implementations. All code for these are defined in the common support libraries. */
namespace OFX {

  //Put it all into a map, so we know when to delete what!
  struct OfxPlugInfo
  {
    OfxPlugInfo(): _factory(NULL), _plug(NULL) {}
    OfxPlugInfo(OFX::PluginFactory* f, OfxPlugin* p):_factory(f), _plug(p){}
    OFX::PluginFactory* _factory;
    OfxPlugin* _plug;
  };
  typedef std::map<std::string, OfxPlugInfo> OfxPlugInfoMap;
  // The plug-ins of this binary, filled by init() (OfxGetNumberOfPlugins) and never
  // restructured afterwards: kOfxActionUnload only clears an entry (see unloadAction), so that
  // mainEntryStr can look them up from any thread without a lock. Internal linkage (I.2, SF.22).
  static OfxPlugInfoMap plugInfoMap;

  typedef std::vector<OfxPlugin*> OfxPluginArray;
  static OfxPluginArray ofxPlugs;

  /** @brief the global host description */
  // External linkage: SupportExt (ofxsThreadSuite.cpp) declares gHostDescription, and
  // Support/tests/functional/DrawContextOpenGLTest.cpp and SupportLibraryTest.cpp
  // gHostDescriptionHasInit. Written only by the first load action of a plug-in of the binary (the
  // loads of the other plug-ins don't write them) and reset by the last unload action, so reading
  // them from other actions needs no lock.
  ImageEffectHostDescription gHostDescription;
  bool gHostDescriptionHasInit = false;

  bool ImageEffectHostDescription::supportsPixelComponent(const PixelComponentEnum component) const
  {
    return std::find(_supportedComponents.begin(), _supportedComponents.end(), component) != _supportedComponents.end();
  }
  bool ImageEffectHostDescription::supportsBitDepth( const BitDepthEnum bitDepth) const
  {
    return std::find(_supportedPixelDepths.begin(), _supportedPixelDepths.end(), bitDepth) != _supportedPixelDepths.end();
  }
  bool ImageEffectHostDescription::supportsContext(const ContextEnum context) const
  {
    return std::find(_supportedContexts.begin(), _supportedContexts.end(), context) != _supportedContexts.end();
  }
	
  /** @return default pixel depth supported by host application. */
  BitDepthEnum ImageEffectHostDescription::getDefaultPixelDepth() const
  {
    if(!_supportedPixelDepths.empty()) {
      return _supportedPixelDepths[0];
    } else {
      OFX::Log::warning(true, "The host doesn't define supported pixel depth. (size: %d)", (int)_supportedPixelDepths.size());
      return eBitDepthFloat;
    }
  }
	
  /** @return default pixel component supported by host application. */
  PixelComponentEnum ImageEffectHostDescription::getDefaultPixelComponent() const
  {
    if(! _supportedComponents.empty()) {
      return _supportedComponents[0];
    } else {
      OFX::Log::warning(true, "The host doesn't define supported pixel component. (size: %d)", (int)_supportedComponents.size());
      return ePixelComponentRGBA;
    }
  }

  ImageEffectHostDescription* getImageEffectHostDescription()
  {
    if(gHostDescriptionHasInit)
      return &gHostDescription;
    return NULL;
  }

  namespace Private {        
    // Suite and host pointers
    OfxHost               *gHost = 0;
    OfxImageEffectSuiteV1 *gEffectSuite = 0;
    OfxPropertySuiteV1    *gPropSuite = 0;
    OfxInteractSuiteV1    *gInteractSuite = 0;
    OfxDrawSuiteV1        *gDrawSuite = 0;
    OfxParameterSuiteV1   *gParamSuite = 0;
    OfxMemorySuiteV1      *gMemorySuite = 0;
    OfxMultiThreadSuiteV1 *gThreadSuite = 0;
    OfxMessageSuiteV1     *gMessageSuite = 0;
    OfxMessageSuiteV2     *gMessageSuiteV2 = 0;
    OfxProgressSuiteV1    *gProgressSuiteV1 = 0;
    OfxProgressSuiteV2    *gProgressSuiteV2 = 0;
#ifdef OFX_SUPPORTS_DIALOG
    OfxDialogSuiteV1      *gDialogSuiteV1 = 0;
    OfxDialogSuiteV2      *gDialogSuiteV2 = 0;
#endif
    OfxTimeLineSuiteV1    *gTimeLineSuite = 0;
    OfxParametricParameterSuiteV1 *gParametricParameterSuite = 0;
#ifdef OFX_SUPPORTS_OPENGLRENDER
    OfxImageEffectOpenGLRenderSuiteV1 *gOpenGLRenderSuite = 0;
#endif
    OfxOpenCLProgramSuiteV1 *gOpenCLProgramSuite = 0; // optional, OFX 1.5
#ifdef OFX_EXTENSIONS_NUKE
    NukeOfxCameraSuiteV1* gCameraSuite = 0;
    FnOfxImageEffectPlaneSuiteV1* gImageEffectPlaneSuiteV1 = 0;
    FnOfxImageEffectPlaneSuiteV2* gImageEffectPlaneSuiteV2 = 0;
#endif
#ifdef OFX_EXTENSIONS_VEGAS
#if defined(_WIN32) || defined(WIN32) || defined(WIN64)
    OfxHWNDInteractSuiteV1 *gHWNDInteractSuite = 0;
#endif // #if defined(_WIN32) || defined(WIN32) || defined(WIN64)
    OfxVegasProgressSuiteV1 *gVegasProgressSuite = 0;
    OfxVegasStereoscopicImageSuiteV1 *gVegasStereoscopicImageSuite = 0;
    OfxVegasKeyframeSuiteV1 *gVegasKeyframeSuite = 0;
#endif

    // @brief the set of descriptors, one per context used by kOfxActionDescribeInContext,
    //'eContextNone' is the one used by the kOfxActionDescribe
    static EffectDescriptorMap gEffectDescriptors;

    // Create the entries of a plug-in in gEffectDescriptors, one per context, with NULL
    // descriptors. Called from init(), before any action: afterwards, describe and unload only
    // assign the descriptors, so the structure of the maps doesn't change while other plug-ins
    // of the binary look them up on render threads (getEffectDescriptor, e.g. for the regions
    // of interest).
    void reserveEffectDescriptors(const std::string& id, unsigned int majorVersion, unsigned int minorVersion)
    {
      VersionIDKey key;
      key.id = id;
      key.majorVersion = majorVersion;
      key.minorVersion = minorVersion;
      EffectContextMap& contexts = gEffectDescriptors[key];
      static const ContextEnum all[] = {
        eContextNone, eContextGenerator, eContextFilter, eContextTransition, eContextPaint,
        eContextGeneral, eContextRetimer,
#ifdef OFX_EXTENSIONS_TUTTLE
        eContextReader, eContextWriter,
#endif
#ifdef OFX_EXTENSIONS_NATRON
        eContextTracker,
#endif
      };
      for (size_t i = 0; i < sizeof(all) / sizeof(all[0]); ++i) {
        if (contexts.find(all[i]) == contexts.end()) {
          contexts[all[i]] = NULL;
        }
      }
    }

    // Set the descriptor of a plug-in in a context, deleting the previous one. The entry
    // exists (reserveEffectDescriptors): find() and an assignment, not operator[], which may
    // insert, so the structure of the maps doesn't change under the render-thread lookups.
    void setEffectDescriptor(const VersionIDKey& key, ContextEnum context, ImageEffectDescriptor* desc)
    {
      EffectDescriptorMap::iterator it = gEffectDescriptors.find(key);
      EffectContextMap::iterator it2;
      if (it == gEffectDescriptors.end() || (it2 = it->second.find(context)) == it->second.end()) {
        OFX::Log::error(true, "No reserved descriptor entry for plugin '%s' %u.%u in context %d.",
                        key.id.c_str(), key.majorVersion, key.minorVersion, (int)context);
        delete desc;
        throw OFX::Exception::Suite(kOfxStatFailed);
      }
      delete it2->second;
      it2->second = desc;
    }
  }

  /** @brief map a std::string to a context */
  ContextEnum mapToContextEnum(const std::string &s)
  {
    if(s == kOfxImageEffectContextGenerator) return eContextGenerator;
    if(s == kOfxImageEffectContextFilter) return eContextFilter;
    if(s == kOfxImageEffectContextTransition) return eContextTransition;
    if(s == kOfxImageEffectContextPaint) return eContextPaint;
    if(s == kOfxImageEffectContextGeneral) return eContextGeneral;
    if(s == kOfxImageEffectContextRetimer) return eContextRetimer;
#ifdef OFX_EXTENSIONS_TUTTLE
    if(s == kOfxImageEffectContextReader) return eContextReader;
    if(s == kOfxImageEffectContextWriter) return eContextWriter;
#endif
#ifdef OFX_EXTENSIONS_NATRON
    if(s == kNatronOfxImageEffectContextTracker) return eContextTracker;
#endif
    OFX::Log::error(true, "Unknown image effect context '%s'", s.c_str());
    throw std::invalid_argument(s);
  }

  const char* mapContextEnumToStr(ContextEnum context)
  {
    switch (context) {
      case eContextGenerator:
        return kOfxImageEffectContextGenerator;
      case eContextFilter:
        return kOfxImageEffectContextFilter;
      case eContextTransition:
        return kOfxImageEffectContextTransition;
      case eContextPaint:
        return kOfxImageEffectContextPaint;
      case eContextGeneral:
        return kOfxImageEffectContextGeneral;
      case eContextRetimer:
        return kOfxImageEffectContextRetimer;
#ifdef OFX_EXTENSIONS_TUTTLE
      case eContextReader:
        return kOfxImageEffectContextReader;
      case eContextWriter:
        return kOfxImageEffectContextWriter;
#endif
#ifdef OFX_EXTENSIONS_NATRON
      case eContextTracker:
        return kNatronOfxImageEffectContextTracker;
#endif
      default:
        OFX::Log::error(true, "Unknown context enum '%d'", (int)context);
        throw std::invalid_argument("unknown ContextEnum");
    }
  }

  const char* mapMessageTypeEnumToStr(OFX::Message::MessageTypeEnum type)
  {
    if(type == OFX::Message::eMessageFatal)
      return kOfxMessageFatal;
    else if(type == OFX::Message::eMessageError)
      return kOfxMessageError;
    else if(type == OFX::Message::eMessageMessage)
      return kOfxMessageMessage;
    else if(type == OFX::Message::eMessageWarning)
      return kOfxMessageWarning;
    else if(type == OFX::Message::eMessageLog)
      return kOfxMessageLog;
    else if(type == OFX::Message::eMessageQuestion)
      return kOfxMessageQuestion;
    OFX::Log::error(true, "Unknown message type enum '%d'", type);
    return 0;
  }

  OFX::Message::MessageReplyEnum mapToMessageReplyEnum(OfxStatus stat)
  {
    if(stat == kOfxStatOK)
      return OFX::Message::eMessageReplyOK;
    else if(stat == kOfxStatReplyYes)
      return OFX::Message::eMessageReplyYes;
    else if(stat == kOfxStatReplyNo)
      return OFX::Message::eMessageReplyNo;
    else if(stat == kOfxStatFailed)
      return OFX::Message::eMessageReplyFailed;
    OFX::Log::error(true, "Unknown message reply status enum '%d'", stat);
    return OFX::Message::eMessageReplyFailed;
  }

  /** @brief map a std::string to a context */
  InstanceChangeReason mapToInstanceChangedReason(const std::string &s)
  {
    if(s == kOfxChangePluginEdited) return eChangePluginEdit;
    if(s == kOfxChangeUserEdited) return eChangeUserEdit;
    if(s == kOfxChangeTime) return eChangeTime;
    OFX::Log::error(true, "Unknown instance changed reason '%s'", s.c_str());
    throw std::invalid_argument(s);
  }

  /** @brief turns a bit depth string into and enum */
  BitDepthEnum mapStrToBitDepthEnum(const std::string &str)
  {
    if(str == kOfxBitDepthByte) {
      return eBitDepthUByte;
    }
    else if(str == kOfxBitDepthShort) {
      return eBitDepthUShort;
    }
    else if(str == kOfxBitDepthHalf) {
      return eBitDepthHalf;
    }
    else if(str == kOfxBitDepthFloat) {
      return eBitDepthFloat;
    }
#ifdef OFX_EXTENSIONS_VEGAS
    else if(str == kOfxBitDepthByteBGR) {
      return eBitDepthUByteBGRA;
    }
    else if(str == kOfxBitDepthShortBGR) {
      return eBitDepthUShortBGRA;
    }
    else if(str == kOfxBitDepthFloatBGR) {
      return eBitDepthFloatBGRA;
    }
#endif
    else if(str == kOfxBitDepthNone) {
      return eBitDepthNone;
    }
    else {
      return eBitDepthCustom;
    }
  }

  /** @brief turns a bit depth string into and enum */
  const char* mapBitDepthEnumToStr(BitDepthEnum bitDepth)
  {
    switch (bitDepth) {
      case eBitDepthUByte:
        return kOfxBitDepthByte;
      case eBitDepthUShort:
        return kOfxBitDepthShort;
      case eBitDepthHalf:
        return kOfxBitDepthHalf;
      case eBitDepthFloat:
        return kOfxBitDepthFloat;
#ifdef OFX_EXTENSIONS_VEGAS
      case eBitDepthUByteBGRA:
        return kOfxBitDepthByteBGR;
      case eBitDepthUShortBGRA:
        return kOfxBitDepthShortBGR;
      case eBitDepthFloatBGRA:
        return kOfxBitDepthFloatBGR;
#endif
      case eBitDepthNone:
        return kOfxBitDepthNone;
      case eBitDepthCustom:
        return "OfxBitDepthCustom";
      default:
        OFX::Log::error(true, "Unknown bit depth enum '%d'", (int)bitDepth);
        throw std::invalid_argument("unknown BitDepthEnum");
    }
  }

  /** @brief turns a pixel component string into and enum */
  PixelComponentEnum mapStrToPixelComponentEnum(const std::string &str)
  {
    if(str == kOfxImageComponentRGBA) {
      return ePixelComponentRGBA;
    }
    else if(str == kOfxImageComponentRGB) {
      return ePixelComponentRGB;
    }
    else if(str == kOfxImageComponentAlpha) {
      return ePixelComponentAlpha;
    }
    else if(str == kOfxImageComponentNone) {
      return ePixelComponentNone;
    }
#ifdef OFX_EXTENSIONS_NUKE
    else if(str == kFnOfxImageComponentMotionVectors) {
        return ePixelComponentMotionVectors;
    }
    else if(str == kFnOfxImageComponentStereoDisparity) {
        return ePixelComponentStereoDisparity;
    }
#endif
#ifdef OFX_EXTENSIONS_NATRON
    else if (str == kNatronOfxImageComponentXY) {
        return ePixelComponentXY;
    }
#endif
    else {
      return ePixelComponentCustom;
    }
  }

  /** @brief turns a pixel component string into and enum */
  const char* mapPixelComponentEnumToStr(PixelComponentEnum pixelComponent)
  {
    switch (pixelComponent) {
      case ePixelComponentRGBA:
        return kOfxImageComponentRGBA;
      case ePixelComponentRGB:
        return kOfxImageComponentRGB;
      case ePixelComponentAlpha:
        return kOfxImageComponentAlpha;
      case ePixelComponentNone:
        return kOfxImageComponentNone;
#ifdef OFX_EXTENSIONS_NUKE
      case ePixelComponentMotionVectors:
        return kFnOfxImageComponentMotionVectors;
      case ePixelComponentStereoDisparity:
        return kFnOfxImageComponentStereoDisparity;
#endif
#ifdef OFX_EXTENSIONS_NATRON
      case ePixelComponentXY:
        return kNatronOfxImageComponentXY;
#endif
      case ePixelComponentCustom:
        return "OfxImageComponentCustom";
      default:
        OFX::Log::error(true, "Unknown pixel component enum '%d'", (int)pixelComponent);
        throw std::invalid_argument("unknown PixelComponentEnum");
    }
  }

  /** @brief turns a premultiplication string into and enum */
  static PreMultiplicationEnum mapStrToPreMultiplicationEnum(const std::string &str)
  {
    if(str == kOfxImageOpaque) {
      return eImageOpaque;
    }
    else if(str == kOfxImagePreMultiplied) {
      return eImagePreMultiplied;
    }
    else if(str == kOfxImageUnPreMultiplied) {
      return eImageUnPreMultiplied;
    }
    else {
      throw std::invalid_argument("");
    }
  }

  /** @brief turns a field string into and enum */
  FieldEnum mapStrToFieldEnum(const std::string &str)
  {
    if(str == kOfxImageFieldNone) {
      return eFieldNone;
    }
    else if(str == kOfxImageFieldBoth) {
      return eFieldBoth;
    }
    else if(str == kOfxImageFieldLower) {
      return eFieldLower;
    }
    else if(str == kOfxImageFieldUpper) {
      return eFieldUpper;
    }
    else {
      throw std::invalid_argument("");
    }
  }

#ifdef OFX_EXTENSIONS_VEGAS
  /** @brief map a std::string to a RenderQuality */
  VegasRenderQualityEnum mapToVegasRenderQualityEnum(const std::string &s)
  {
    if(s == kOfxImageEffectPropRenderQualityDraft  )       return eVegasRenderQualityDraft;
    if(s == kOfxImageEffectPropRenderQualityPreview)       return eVegasRenderQualityPreview;
    if(s == kOfxImageEffectPropRenderQualityGood   )       return eVegasRenderQualityGood;
    if(s.empty() || s == kOfxImageEffectPropRenderQualityBest   )       return eVegasRenderQualityBest;
    OFX::Log::error(true, "Unknown Vegas RenderQuality '%s'", s.c_str());
    throw std::invalid_argument(s);
  }

  /** @brief map a std::string to a context */
  VegasContextEnum mapToVegasContextEnum(const std::string &s)
  {
    if(s.empty() || s == kOfxImageEffectPropVegasContextUnknown)       return eVegasContextUnknown;
    if(s == kOfxImageEffectPropVegasContextMedia)         return eVegasContextMedia;
    if(s == kOfxImageEffectPropVegasContextTrack)         return eVegasContextTrack;
    if(s == kOfxImageEffectPropVegasContextEvent)         return eVegasContextEvent;
    if(s == kOfxImageEffectPropVegasContextEventFadeIn)   return eVegasContextEventFadeIn;
    if(s == kOfxImageEffectPropVegasContextEventFadeOut)  return eVegasContextEventFadeOut;
    if(s == kOfxImageEffectPropVegasContextProject)       return eVegasContextProject;
    if(s == kOfxImageEffectPropVegasContextGenerator)     return eVegasContextGenerator;
    OFX::Log::error(true, "Unknown Vegas image effect context '%s'", s.c_str());
    throw std::invalid_argument(s);
  }
#endif

#if defined(OFX_EXTENSIONS_NATRON)
  /** @brief extract a custom Natron plane defined in the multi-plane extension from the kOfxImageEffectPropComponents property value, @see getPixelComponentsProperty() */
  bool extractCustomPlane(const std::string& comp, std::string* layerName, std::string* layerLabel, std::string* channelsLabel, std::vector<std::string>* channels)
  {

    // Find the plane unique identifier
    const std::size_t foundPlaneLen = std::strlen(kNatronOfxImageComponentsPlaneName);
    std::size_t foundPlane = comp.find(kNatronOfxImageComponentsPlaneName);
    if (foundPlane == std::string::npos) {
      return false;
    }

    const std::size_t planeNameStartIdx = foundPlane + foundPlaneLen;

    // Find the optionnal plane label
    // If planeLabelStartIdx = 0, there's no plane label.
    std::size_t planeLabelStartIdx = 0;


    const std::size_t foundPlaneLabelLen = std::strlen(kNatronOfxImageComponentsPlaneLabel);
    std::size_t foundPlaneLabel = comp.find(kNatronOfxImageComponentsPlaneLabel, planeNameStartIdx);
    if (foundPlaneLabel != std::string::npos) {
        planeLabelStartIdx = foundPlaneLabel + foundPlaneLabelLen;
    }



    // Find the optionnal channels label
    // If channelsLabelStartIdx = 0, there's no channels label.
    std::size_t channelsLabelStartIdx = 0;


    const std::size_t foundChannelsLabelLen = std::strlen(kNatronOfxImageComponentsPlaneChannelsLabel);

    // If there was a plane label before, pick from there otherwise pick from the name
    std::size_t findChannelsLabelStart = planeLabelStartIdx > 0 ? planeLabelStartIdx : planeNameStartIdx;
    std::size_t foundChannelsLabel = comp.find(kNatronOfxImageComponentsPlaneChannelsLabel, findChannelsLabelStart);
    if (foundChannelsLabel != std::string::npos) {
        channelsLabelStartIdx = foundChannelsLabel + foundChannelsLabelLen;
    }



    // Find the first channel
    // If there was a channels label before, find from there, otherwise if there was a plane label before
    // find from there, otherwise find from the name.
    std::size_t findChannelStart = 0;
    if (channelsLabelStartIdx > 0) {
        findChannelStart = channelsLabelStartIdx;
    } else if (planeLabelStartIdx > 0) {
        findChannelStart = planeLabelStartIdx;
    } else {
        findChannelStart = planeNameStartIdx;
    }

    const std::size_t foundChannelLen = std::strlen(kNatronOfxImageComponentsPlaneChannel);
    std::size_t foundChannel = comp.find(kNatronOfxImageComponentsPlaneChannel, findChannelStart);
    if (foundChannel == std::string::npos) {
      // There needs to be at least one channel.
      return false;
    }

    // Extract channels label
    if (channelsLabelStartIdx > 0) {
        *channelsLabel = comp.substr(channelsLabelStartIdx, foundChannel - channelsLabelStartIdx);
    }

    // Extract plane label
    if (planeLabelStartIdx > 0) {
        std::size_t endIndex = (foundChannelsLabel != std::string::npos) ? foundChannelsLabel : foundChannel;
        *layerLabel = comp.substr(planeLabelStartIdx, endIndex - planeLabelStartIdx);
    }

    // Extract plane name
    {
        std::size_t endIndex;
        if (foundPlaneLabel != std::string::npos) {
            // There's a plane label
            endIndex = foundPlaneLabel;
        } else if (foundChannelsLabel != std::string::npos) {
            // There's no plane label but a channels label
            endIndex = foundChannelsLabel;
        } else {
            // No plane label and no channels label
            endIndex = foundChannel;
        }
        *layerName = comp.substr(planeNameStartIdx, endIndex - planeNameStartIdx);
    }

    while (foundChannel != std::string::npos) {
        if (channels->size() >= 4) {
            // A plane must have between 1 and 4 channels.
            return false;
        }
      findChannelStart = foundChannel + foundChannelLen;
      std::size_t nextChannel = comp.find(kNatronOfxImageComponentsPlaneChannel, findChannelStart);
      std::string chan = comp.substr(findChannelStart, nextChannel - findChannelStart);
      channels->push_back(chan);
      foundChannel = nextChannel;
    }

    return true;
  } // extractCustomPlane
#endif // OFX_EXTENSIONS_NATRON


  ////////////////////////////////////////////////////////////////////////////////
  // clip descriptor

  /** @brief hidden constructor */
  ClipDescriptor::ClipDescriptor(const std::string &name, OfxPropertySetHandle props)
    : _clipName(name)
    , _clipProps(props)
  {
    OFX::Validation::validateClipDescriptorProperties(props);
  }

  /** @brief set the label properties */
  void ClipDescriptor::setLabel(const std::string &label)
  {
    _clipProps.propSetString(kOfxPropLabel, label);
  }

  /** @brief set the label properties */
  void ClipDescriptor::setLabels(const std::string &label, const std::string &shortLabel, const std::string &longLabel)
  {
    setLabel(label);
    _clipProps.propSetString(kOfxPropShortLabel, shortLabel, false);
    _clipProps.propSetString(kOfxPropLongLabel, longLabel, false);
  }

#ifdef OFX_EXTENSIONS_NATRON
  /** @brief set the secretness of the clip, defaults to false */
  void ClipDescriptor::setIsSecret(bool v)
  {
    _clipProps.propSetInt(kOfxParamPropSecret, v, false);
  }

  /** @brief set the clip hint */
  void 
    ClipDescriptor::setHint(const std::string &v)
  {
    _clipProps.propSetString(kOfxParamPropHint, v, false);
  }

  /** @brief set the clip label and hint */
  void 
    ClipDescriptor::setLabelAndHint(const std::string &label, const std::string &hint)
  {
    setLabel(label);
    setHint(hint);
  }
#endif

  /** @brief set how fielded images are extracted from the clip defaults to eFieldExtractDoubled */
  void ClipDescriptor::setFieldExtraction(FieldExtractionEnum v)
  {
    switch(v) 
    {
    case eFieldExtractBoth :
      OFX::Private::propSetStringOr(_clipProps, kOfxImageClipPropFieldExtraction, kOfxImageFieldBoth, kOfxImageFieldDoubled);
      break;

    case eFieldExtractSingle :
      OFX::Private::propSetStringOr(_clipProps, kOfxImageClipPropFieldExtraction, kOfxImageFieldSingle, kOfxImageFieldDoubled);
      break;

    case eFieldExtractDoubled :
      OFX::Private::propSetStringOr(_clipProps, kOfxImageClipPropFieldExtraction, kOfxImageFieldDoubled, kOfxImageFieldDoubled);
      break;
    }
  }

  /** @brief set which components are supported, defaults to none set, this must be called at least once! */
  void ClipDescriptor::addSupportedComponent(PixelComponentEnum v)
  {
    int n = _clipProps.propGetDimension(kOfxImageEffectPropSupportedComponents);
    switch(v) 
    {
    case ePixelComponentNone :
      _clipProps.propSetString(kOfxImageEffectPropSupportedComponents, kOfxImageComponentNone, n);
      break;

    case ePixelComponentRGBA :
      _clipProps.propSetString(kOfxImageEffectPropSupportedComponents, kOfxImageComponentRGBA, n);
      break;

    case ePixelComponentRGB :
      _clipProps.propSetString(kOfxImageEffectPropSupportedComponents, kOfxImageComponentRGB, n);
      break;

    case ePixelComponentAlpha :
      _clipProps.propSetString(kOfxImageEffectPropSupportedComponents, kOfxImageComponentAlpha, n);
      break;
#ifdef OFX_EXTENSIONS_NUKE
    case ePixelComponentMotionVectors :
      _clipProps.propSetString(kOfxImageEffectPropSupportedComponents, kFnOfxImageComponentMotionVectors, n, false); // an extension: a host may refuse it (e.g. OFX 1.4)
      break;

    case ePixelComponentStereoDisparity :
      _clipProps.propSetString(kOfxImageEffectPropSupportedComponents, kFnOfxImageComponentStereoDisparity, n, false); // an extension: a host may refuse it (e.g. OFX 1.4)
      break;
#endif
#ifdef OFX_EXTENSIONS_NATRON
    case ePixelComponentXY:
      _clipProps.propSetString(kOfxImageEffectPropSupportedComponents, kNatronOfxImageComponentXY, n, false); // an extension: a host may refuse it (e.g. OFX 1.4)
      break;
#endif
    case ePixelComponentCustom :
      break;
    }
  }

  /** @brief set which components are supported, defaults to none set, this must be called at least once! */
  void ClipDescriptor::addSupportedComponent(const std::string &comp)
  {
    int n = _clipProps.propGetDimension(kOfxImageEffectPropSupportedComponents);
    // custom or extension components (e.g. Nuke/Natron planes): a host may refuse them (e.g. OFX 1.4)
    _clipProps.propSetString(kOfxImageEffectPropSupportedComponents, comp, n, false);

  }

  /** @brief say whether we are going to do random temporal access on this clip, defaults to false */
  void ClipDescriptor::setTemporalClipAccess(bool v)
  {
    OFX::Private::propSetIntOr(_clipProps, kOfxImageEffectPropTemporalClipAccess, int(v), 0);
  }

  /** @brief say whether if the clip is optional, defaults to false */
  void ClipDescriptor::setOptional(bool v)
  {
    OFX::Private::propSetIntOr(_clipProps, kOfxImageClipPropOptional, int(v), 0);
  }

  /** @brief say whether this clip supports tiling, defaults to true */
  void ClipDescriptor::setSupportsTiles(bool v)
  {
    OFX::Private::propSetIntOr(_clipProps, kOfxImageEffectPropSupportsTiles, int(v), 1);
  }

  /** @brief say whether this clip is a 'mask', so the host can know to replace with a roto or similar, defaults to false */
  void ClipDescriptor::setIsMask(bool v)
  {
    OFX::Private::propSetIntOr(_clipProps, kOfxImageClipPropIsMask, int(v), 0);
  }

#ifdef OFX_EXTENSIONS_NATRON
  /** @brief say whether this clip may contain images with a distortion function attached */
  void ClipDescriptor::setCanDistort(bool v)
  {
    _clipProps.propSetInt(kOfxImageEffectPropCanDistort, int(v), false);
  }
#endif

#ifdef OFX_EXTENSIONS_NUKE
  /** @brief say whether this clip may contain images with a transform attached */
  void ClipDescriptor::setCanTransform(bool v)
  {
    _clipProps.propSetInt(kFnOfxImageEffectCanTransform, int(v), false);
  }
#endif

#ifdef OFX_EXTENSIONS_NUKE
  ////////////////////////////////////////////////////////////////////////////////
  // camera descriptor

  /** @brief hidden constructor */
  CameraDescriptor::CameraDescriptor(const std::string &name, OfxPropertySetHandle props)
    : _cameraName(name)
    , _cameraProps(props)
  {
    OFX::Validation::validateCameraDescriptorProperties(props);
  }

  /** @brief set the label properties */
  void CameraDescriptor::setLabel(const std::string &label)
  {
    _cameraProps.propSetString(kOfxPropLabel, label);
  }

  /** @brief set the label properties */
  void CameraDescriptor::setLabels(const std::string &label, const std::string &shortLabel, const std::string &longLabel)
  {
    setLabel(label);
    _cameraProps.propSetString(kOfxPropShortLabel, shortLabel, false);
    _cameraProps.propSetString(kOfxPropLongLabel, longLabel, false);
  }

#ifdef OFX_EXTENSIONS_NATRON
  /** @brief set the secretness of the camera, defaults to false */
  void CameraDescriptor::setIsSecret(bool v)
  {
    _cameraProps.propSetInt(kOfxParamPropSecret, v, false);
  }

  /** @brief set the camera hint */
  void 
    CameraDescriptor::setHint(const std::string &v)
  {
    _cameraProps.propSetString(kOfxParamPropHint, v, false);
  }

  /** @brief set the camera label and hint */
  void 
    CameraDescriptor::setLabelAndHint(const std::string &label, const std::string &hint)
  {
    setLabel(label);
    setHint(hint);
  }
#endif


  /** @brief say whether if the camera is optional, defaults to false */
  void CameraDescriptor::setOptional(bool v)
  {
    _cameraProps.propSetInt(kOfxImageClipPropOptional, int(v));
  }
#endif

  ////////////////////////////////////////////////////////////////////////////////
  // image effect descriptor

  /** @brief effect descriptor ctor */
  ImageEffectDescriptor::ImageEffectDescriptor(OfxImageEffectHandle handle)
    : _effectHandle(handle)
    , _shortAndLongLabelsSet(false)
  {
    // fetch the property set handle of the effect
    OfxPropertySetHandle props;
    OfxStatus stat = OFX::Private::gEffectSuite->getPropertySet(handle, &props);
    throwSuiteStatusException(stat);
    _effectProps.propSetHandle(props);

    // (the descriptor properties are validated by mainEntry: their defaults only in kOfxActionDescribe)

    // fetch the param set handle and set it in our ParamSetDescriptor base
    OfxParamSetHandle paramSetHandle;
    stat = OFX::Private::gEffectSuite->getParamSet(handle, &paramSetHandle);
    throwSuiteStatusException(stat);
    setParamSetHandle(paramSetHandle);
  }


  /** @brief dtor */
  ImageEffectDescriptor::~ImageEffectDescriptor()
  {
    // delete any clip descriptors we may have constructed
    std::map<std::string, ClipDescriptor *>::iterator iter;
    for(iter = _definedClips.begin(); iter != _definedClips.end(); ++iter) {
      if(iter->second) {
        delete iter->second;
        iter->second = NULL;
      }
    }
#ifdef OFX_EXTENSIONS_NUKE
    std::map<std::string, CameraDescriptor *>::iterator it;
    for(it = _definedCameras.begin(); it != _definedCameras.end(); ++it) {
      if(it->second) {
        delete it->second;
        it->second = NULL;
      }
    }
#endif
  }

  /** @brief, set the label properties in a plugin */
  void ImageEffectDescriptor::setLabel(const std::string &label)
  {
    validateXMLString(label, true);
    _effectProps.propSetString(kOfxPropLabel, label);
    // the short and long labels follow the label unless setLabels() set them, as OFX 1.4 ofxCore.h
    // says of kOfxPropShortLabel and kOfxPropLongLabel: "Default - initially kOfxPropName, but will
    // be reset if kOfxPropLabel is changed". Not all hosts do it: DaVinci Resolve 21.0.4's Cut page
    // shows only the long label (https://github.com/ntsc-rs/ntsc-rs/issues/875). Not every host has
    // them: no throw
    if (!_shortAndLongLabelsSet) {
      _effectProps.propSetString(kOfxPropShortLabel, label, false);
      _effectProps.propSetString(kOfxPropLongLabel, label, false);
    }
  }

  /** @brief, set the label properties in a plugin. A later setLabel() resets the short and long
      labels set here in a host that follows ofxCore.h ("Note that resetting this will also reset
      kOfxPropShortLabel and kOfxPropLongLabel"; HostSupport does), though Support itself doesn't
      set them again */
  void ImageEffectDescriptor::setLabels(const std::string &label, const std::string &shortLabel, const std::string &longLabel)
  {
    setLabel(label);
    _shortAndLongLabelsSet = true;
    validateXMLString(shortLabel, false);
    _effectProps.propSetString(kOfxPropShortLabel, shortLabel, false);
    validateXMLString(longLabel, false);
    _effectProps.propSetString(kOfxPropLongLabel, longLabel, false);
  }


  /** @brief, set the version properties in a plugin */
  void ImageEffectDescriptor::setVersion(int major, int minor, int micro, int build, const std::string &versionLabel)
  {
    _effectProps.propSetInt(kOfxPropVersion, major, 0, false); // introduced in OFX 1.2
    if (minor || micro || build) {
      _effectProps.propSetInt(kOfxPropVersion, minor, 1, false); // introduced in OFX 1.2
      if (micro || build) {
        _effectProps.propSetInt(kOfxPropVersion, micro, 2, false); // introduced in OFX 1.2
        if (build) {
          _effectProps.propSetInt(kOfxPropVersion, build, 3, false); // introduced in OFX 1.2
        }
      }
    }
    if (!versionLabel.empty()) {
      validateXMLString(versionLabel, false);
      _effectProps.propSetString(kOfxPropVersionLabel, versionLabel, false); // OFX 1.2
    }
  }

  /** @brief Set the plugin grouping */
  void ImageEffectDescriptor::setPluginGrouping(const std::string &group)
  {
    validateXMLString(group, true);
    OFX::Private::propSetStringOr(_effectProps, kOfxImageEffectPluginPropGrouping, group, "");
  }

  /** @brief Set the plugin description, defaults to "" */
  void ImageEffectDescriptor::setPluginDescription(const std::string &description, bool validate)
  {
    if (validate) {
      validateXMLString(description, false);
    }
    _effectProps.propSetString(kOfxPropPluginDescription, description, false); // introduced in OFX 1.2
  }

  /** @brief Add a context to those supported */
  void ImageEffectDescriptor::addSupportedContext(ContextEnum v)
  {
    int n = _effectProps.propGetDimension(kOfxImageEffectPropSupportedContexts);
    switch (v) 
    {
    case eContextNone :
      break;
    case eContextGenerator :
      _effectProps.propSetString(kOfxImageEffectPropSupportedContexts, kOfxImageEffectContextGenerator, n);
      break;
    case eContextFilter :
      _effectProps.propSetString(kOfxImageEffectPropSupportedContexts, kOfxImageEffectContextFilter, n);
      break;
    case eContextTransition :
      _effectProps.propSetString(kOfxImageEffectPropSupportedContexts, kOfxImageEffectContextTransition, n);
      break;
    case eContextPaint :
      _effectProps.propSetString(kOfxImageEffectPropSupportedContexts, kOfxImageEffectContextPaint, n);
      break;
    case eContextGeneral :
      _effectProps.propSetString(kOfxImageEffectPropSupportedContexts, kOfxImageEffectContextGeneral, n);
      break;
    case eContextRetimer :
      _effectProps.propSetString(kOfxImageEffectPropSupportedContexts, kOfxImageEffectContextRetimer, n);
      break;
#ifdef OFX_EXTENSIONS_TUTTLE
    case eContextReader :
      _effectProps.propSetString(kOfxImageEffectPropSupportedContexts, kOfxImageEffectContextReader, n);
      break;
    case eContextWriter :
      _effectProps.propSetString(kOfxImageEffectPropSupportedContexts, kOfxImageEffectContextWriter, n);
      break;
#endif
#ifdef OFX_EXTENSIONS_NATRON
    case eContextTracker:
      _effectProps.propSetString(kOfxImageEffectPropSupportedContexts, kNatronOfxImageEffectContextTracker, n);
      break;
#endif
    }
  }

  namespace Private {

    // The registry of the overlay main entries registered as kOfxImageEffectPluginPropOverlayInteractV1
    // and V2, for DrawArgs::getDrawContext() (ofxsDrawContextOpenGL.cpp), read by the interact
    // dispatcher (ofxsInteract.cpp). It is in this file, not in ofxsInteract.cpp, because
    // ImageEffectDescriptor writes it, and some plug-ins link without ofxsInteract.o (e.g. the
    // openfx-misc CImg plug-ins, whose SUPPORTOBJECTS have no ofxsInteract.o).
    // Written during describe and cleared at the last kOfxActionUnload; read by the interact
    // actions. A host may describe one plug-in of a binary while another one draws its overlay,
    // so the accesses are serialized with a mutex.
    namespace {
      struct OverlayEntryRecord {
        OfxPluginEntryPoint *mainEntry;
        bool v1;
        bool v2;
        bool warned; // the V1 + V2 warning was given
      };

      // heap-allocated and never deleted, so that they are still usable if a host unloads the
      // plug-ins from its exit-time destructors, after the static objects of this binary
      std::vector<OverlayEntryRecord> &overlayEntries()
      {
        static std::vector<OverlayEntryRecord> *entries = new std::vector<OverlayEntryRecord>;
        return *entries;
      }

      std::mutex &overlayEntriesMutex()
      {
        static std::mutex *m = new std::mutex;
        return *m;
      }

      void recordOverlayInteract(OfxPluginEntryPoint *mainEntry, bool v2)
      {
        if (!mainEntry) {
          return;
        }
        std::lock_guard<std::mutex> lock(overlayEntriesMutex());
        std::vector<OverlayEntryRecord> &entries = overlayEntries();
        OverlayEntryRecord *rec = NULL;
        for (size_t i = 0; i < entries.size(); ++i) {
          if (entries[i].mainEntry == mainEntry) {
            rec = &entries[i];
            break;
          }
        }
        if (!rec) {
          OverlayEntryRecord r = { mainEntry, false, false, false };
          entries.push_back(r);
          rec = &entries.back();
        }
        (v2 ? rec->v2 : rec->v1) = true;
        if (rec->v1 && rec->v2 && !rec->warned) {
          // e.g. a descriptor template shared by an overlay registered with
          // setOverlayInteractDescriptor() and one registered with setOverlayInteractDescriptorV2():
          // both draw with the DrawSuite (V2 wins, so that no V2 overlay draws with OpenGL).
          // A warning, not an assert: this runs in the host's describe action, and a debug
          // build must not abort the host's plug-in scan.
          rec->warned = true;
          static const char msg[] = "An overlay interact main entry (descriptor class) is registered both as "
                                    "OverlayInteractV1 and as OverlayInteractV2: DrawArgs::getDrawContext() "
                                    "uses the DrawSuite for both. Use a separate descriptor class for each.";
          OFX::Log::warning(true, "%s", msg);
#ifdef DEBUG
          // (Log only writes when its log file is open)
          std::cerr << "OFX Support warning: " << msg << std::endl;
#endif
        }
      }

      // the OpenGL V1 entry point of each InteractMainEntry<DESC> main entry (V2 entry, V1 entry)
      // (never cleared: they are functions of this binary)
      typedef std::pair<OfxPluginEntryPoint *, OfxPluginEntryPoint *> OverlayEntrySibling;
      std::vector<OverlayEntrySibling> &overlayEntrySiblings()
      {
        static std::vector<OverlayEntrySibling> *siblings = new std::vector<OverlayEntrySibling>;
        return *siblings;
      }
    } // namespace

    void setOverlayInteractV1Sibling(OfxPluginEntryPoint *mainEntry, OfxPluginEntryPoint *mainEntryV1)
    {
      if (!mainEntry || !mainEntryV1) {
        return;
      }
      std::lock_guard<std::mutex> lock(overlayEntriesMutex());
      std::vector<OverlayEntrySibling> &siblings = overlayEntrySiblings();
      for (size_t i = 0; i < siblings.size(); ++i) {
        if (siblings[i].first == mainEntry) {
          return; // (every descriptor object of the class calls this)
        }
      }
      siblings.push_back( OverlayEntrySibling(mainEntry, mainEntryV1) );
    }

    OfxPluginEntryPoint *getOverlayInteractV1Sibling(OfxPluginEntryPoint *mainEntry)
    {
      if (!mainEntry) {
        return NULL;
      }
      std::lock_guard<std::mutex> lock(overlayEntriesMutex());
      const std::vector<OverlayEntrySibling> &siblings = overlayEntrySiblings();
      for (size_t i = 0; i < siblings.size(); ++i) {
        if (siblings[i].first == mainEntry) {
          return siblings[i].second;
        }
      }
      return NULL;
    }

    void setOverlayInteractV1(OfxPluginEntryPoint *mainEntry)
    {
      recordOverlayInteract(mainEntry, false);
    }

    void setOverlayInteractV2(OfxPluginEntryPoint *mainEntry)
    {
      recordOverlayInteract(mainEntry, true);
    }

    bool isOverlayInteractV2(OfxPluginEntryPoint *mainEntry)
    {
      if (!mainEntry) {
        return false;
      }
      std::lock_guard<std::mutex> lock(overlayEntriesMutex());
      const std::vector<OverlayEntryRecord> &entries = overlayEntries();
      for (size_t i = 0; i < entries.size(); ++i) {
        if (entries[i].mainEntry == mainEntry) {
          return entries[i].v2;
        }
      }
      return false;
    }

    void clearOverlayInteractRegistrations()
    {
      std::lock_guard<std::mutex> lock(overlayEntriesMutex());
      overlayEntries().clear();
    }
  } // namespace Private

  void ImageEffectDescriptor::setOverlayInteractDescriptor(EffectOverlayDescriptor* desc)
  {
    _overlayDescriptor.reset(desc);
    if(OFX::gHostDescription.supportsOverlays && desc->getMainEntry()) {
      // On a DrawSuite host, register the V1 sibling entry of the descriptor class
      // (InteractMainEntry<DESC>::overlayInteractMainEntryV1) if it has one, so that the main
      // entry is only ever V2 there: a descriptor class also registered with
      // setOverlayInteractDescriptorV2() then still draws with OpenGL through V1 and with the
      // DrawSuite through V2. Without the DrawSuite, the main entry (V2 is never registered).
      OfxPluginEntryPoint *entry = desc->getMainEntry();
      if (OFX::gHostDescription.supportsDrawSuite) {
        OfxPluginEntryPoint *mainEntryV1 = OFX::Private::getOverlayInteractV1Sibling(entry);
        if (mainEntryV1) {
          entry = mainEntryV1;
        }
      }
      OFX::Private::propSetPointerOr(_effectProps, kOfxImageEffectPluginPropOverlayInteractV1, (void*)entry, NULL);
      OFX::Private::setOverlayInteractV1(entry);
    }
  }

  bool ImageEffectDescriptor::setOverlayInteractDescriptorV2(EffectOverlayDescriptor* desc, bool hasOpenGLDraw)
  {
    if (!OFX::gHostDescription.supportsDrawSuite) {
      // No DrawSuite (e.g. an OFX 1.4 host): the compatibility layer. Register the overlay as
      // V1: its draw() gets DrawArgs::drawContext == NULL, and getDrawContext() converts its
      // DrawSuite calls to OpenGL (ofxsDrawContextOpenGL.cpp).
      setOverlayInteractDescriptor(desc);
      return false;
    }
    if(!OFX::gHostDescription.supportsOverlays || !desc->getMainEntry()) {
      // nothing registered
      _overlayDescriptor.reset(desc);
      return false;
    }
    // record V2 only if the host accepted the property; if it refused it, register as V1
    OfxStatus stat = kOfxStatFailed;
    if (OFX::Private::gPropSuite && _effectProps.propSetHandle()) {
      stat = OFX::Private::gPropSuite->propSetPointer(_effectProps.propSetHandle(), kOfxImageEffectPluginPropOverlayInteractV2,
                                                      0, (void*)desc->getMainEntry());
    }
    if (stat != kOfxStatOK) {
      // A host that refuses V2 presumably calls V1 overlays, so register V1. But
      // kOfxImageEffectPropSupportsOverlays is not tied to OpenGL ("the host will allow a plugin
      // to draw a GUI over the output image"): on a DrawSuite host without OpenGL, this overlay
      // can never draw.
      static const char msg[] = "The host supports the DrawSuite but refused kOfxImageEffectPluginPropOverlayInteractV2: "
                                "the overlay is registered as OverlayInteractV1 only, and draws with OpenGL. "
                                "If the host has no OpenGL, this overlay cannot draw.";
      OFX::Log::warning(true, "%s", msg);
#ifdef DEBUG
      static bool printed = false; // (Log only writes when its log file is open)
      if (!printed) {
        printed = true;
        std::cerr << "OFX Support warning: " << msg << std::endl;
      }
#endif
      setOverlayInteractDescriptor(desc);
      return false;
    }
    _overlayDescriptor.reset(desc);
    // DrawArgs::getDrawContext() then uses the DrawSuite, never OpenGL, for this overlay
    OFX::Private::setOverlayInteractV2(desc->getMainEntry());
    if (!hasOpenGLDraw) {
      // the plug-in only draws with the DrawSuite: V2 only (a V1 draw uses only OpenGL)
      return true;
    }
    // The plug-in's draw() has its own OpenGL path: also register the V1 entry of the same
    // descriptor class, for the hosts that call kOfxImageEffectPluginPropOverlayInteractV1
    // ("If this is called via kOfxImageEffectPluginPropOverlayInteractV1, drawing SHOULD use
    // OpenGL"). It is a distinct entry point (InteractMainEntry<DESC>::overlayInteractMainEntryV1),
    // so the dispatcher knows that the host called it, and its draw actions use only OpenGL.
    // There is none if the descriptor's main entry is not an InteractMainEntry<DESC> one: then
    // V2 only.
    OfxPluginEntryPoint *mainEntryV1 = OFX::Private::getOverlayInteractV1Sibling(desc->getMainEntry());
    if (mainEntryV1 && mainEntryV1 != desc->getMainEntry()) {
      stat = OFX::Private::gPropSuite->propSetPointer(_effectProps.propSetHandle(), kOfxImageEffectPluginPropOverlayInteractV1,
                                                      0, (void*)mainEntryV1);
      if (stat == kOfxStatOK) {
        // a distinct entry: no V1 + V2 warning
        OFX::Private::setOverlayInteractV1(mainEntryV1);
      }
    }
    return true;
  }

#ifdef OFX_EXTENSIONS_VEGAS
#if defined(_WIN32) || defined(WIN32) || defined(WIN64)
  void ImageEffectDescriptor::setHWNDInteractDescriptor(HWNDInteractDescriptor* desc)
  {
    _hwndInteractDescriptor.reset(desc);
    if(desc->getMainEntry())
      _effectProps.propSetPointer(kOfxImageEffectPluginPropHWndInteractV1, (void*)desc->getMainEntry());
  }
#endif // #if defined(_WIN32) || defined(WIN32) || defined(WIN64)
#endif

  /** @brief Add a pixel depth to those supported */
  void ImageEffectDescriptor::addSupportedBitDepth(BitDepthEnum v)
  {
    int n = _effectProps.propGetDimension(kOfxImageEffectPropSupportedPixelDepths);
    switch(v) 
    {
    case eBitDepthNone :
      _effectProps.propSetString(kOfxImageEffectPropSupportedPixelDepths, kOfxBitDepthNone  , n);
      break;
    case eBitDepthUByte :
      _effectProps.propSetString(kOfxImageEffectPropSupportedPixelDepths, kOfxBitDepthByte  , n);
      break;
    case eBitDepthUShort :
      _effectProps.propSetString(kOfxImageEffectPropSupportedPixelDepths, kOfxBitDepthShort  , n);
      break;
    case eBitDepthHalf :
      _effectProps.propSetString(kOfxImageEffectPropSupportedPixelDepths, kOfxBitDepthHalf  , n);
      break;
    case eBitDepthFloat :
      _effectProps.propSetString(kOfxImageEffectPropSupportedPixelDepths, kOfxBitDepthFloat  , n);
      break;
#ifdef OFX_EXTENSIONS_VEGAS
    case eBitDepthUByteBGRA :
      _effectProps.propSetString(kOfxImageEffectPropSupportedPixelDepths, kOfxBitDepthByteBGR  , n);
      break;
    case eBitDepthUShortBGRA :
      _effectProps.propSetString(kOfxImageEffectPropSupportedPixelDepths, kOfxBitDepthShortBGR  , n);
      break;
    case eBitDepthFloatBGRA :
      _effectProps.propSetString(kOfxImageEffectPropSupportedPixelDepths, kOfxBitDepthFloatBGR  , n);
      break;
#endif
    case eBitDepthCustom :
      break;
    }
  }

#ifdef OFX_SUPPORTS_OPENGLRENDER
  /** @brief Add a pixel depth to those supported */
  void ImageEffectDescriptor::addSupportedOpenGLBitDepth(BitDepthEnum v)
  {
    if (!gHostDescription.supportsOpenGLRender) {
      return; // the host has no OpenGL render suite (e.g. OFX 1.4)
    }
    int n = _effectProps.propGetDimension(kOfxOpenGLPropPixelDepth, false);
    switch(v) 
    {
    case eBitDepthNone :
      _effectProps.propSetString(kOfxOpenGLPropPixelDepth, kOfxBitDepthNone  , n, false);
      break;
    case eBitDepthUByte :
      _effectProps.propSetString(kOfxOpenGLPropPixelDepth, kOfxBitDepthByte  , n, false);
      break;
    case eBitDepthUShort :
      _effectProps.propSetString(kOfxOpenGLPropPixelDepth, kOfxBitDepthShort  , n, false);
      break;
    case eBitDepthHalf :
      _effectProps.propSetString(kOfxOpenGLPropPixelDepth, kOfxBitDepthHalf  , n, false);
      break;
    case eBitDepthFloat :
      _effectProps.propSetString(kOfxOpenGLPropPixelDepth, kOfxBitDepthFloat  , n, false);
      break;
    default:
      break;
    }
  }
#endif

#ifdef OFX_EXTENSIONS_TUTTLE
  /** @brief Add a file extension to those supported */
  void ImageEffectDescriptor::addSupportedExtension(const std::string& extension)
  {
    validateXMLString(extension, false);
    // only Tuttle support this property ( out of standard )
    //if( OFX::Private::gHostDescription.hostName == "TuttleOfx" ) {
    const int n = _effectProps.propGetDimension(kTuttleOfxImageEffectPropSupportedExtensions, false);
    _effectProps.propSetString(kTuttleOfxImageEffectPropSupportedExtensions, extension, n, false);
  }

  void ImageEffectDescriptor::addSupportedExtensions(const std::vector<std::string>& extensions)
  {
    // only Tuttle support this property ( out of standard )
    //if( OFX::Private::gHostDescription.hostName == "TuttleOfx" ) {
    int n = _effectProps.propGetDimension(kTuttleOfxImageEffectPropSupportedExtensions, false);

    for (std::vector<std::string>::const_iterator it = extensions.begin(); it != extensions.end(); ++it, ++n) {
      validateXMLString(*it, false);
      _effectProps.propSetString(kTuttleOfxImageEffectPropSupportedExtensions, *it, n, false);
    }
  }

  void ImageEffectDescriptor::addSupportedExtensions(const char*extensions[])
  {
    // only Tuttle support this property ( out of standard )
    //if( OFX::Private::gHostDescription.hostName == "TuttleOfx" ) {
    int n = _effectProps.propGetDimension(kTuttleOfxImageEffectPropSupportedExtensions, false);

    while (*extensions) {
      validateXMLString(*extensions, false);
      _effectProps.propSetString(kTuttleOfxImageEffectPropSupportedExtensions, *extensions, n, false);
      ++extensions;
      ++n;
    }
  }

  void ImageEffectDescriptor::setPluginEvaluation(double evaluation)
  {
    // This property is an extension, so it's optional.
    _effectProps.propSetDouble(kTuttleOfxImageEffectPropEvaluation, evaluation, false);
  }
#endif

  /** @brief Is the plugin single instance only ? */
  void ImageEffectDescriptor::setSingleInstance(bool v)
  {
    OFX::Private::propSetIntOr(_effectProps, kOfxImageEffectPluginPropSingleInstance, int(v), 0);
  }

  /** @brief Does the plugin expect the host to perform per frame SMP threading */
  void ImageEffectDescriptor::setHostFrameThreading(bool v)
  {
    OFX::Private::propSetIntOr(_effectProps, kOfxImageEffectPluginPropHostFrameThreading, int(v), 1);
  }

  /** @brief Does the plugin support multi resolution images */
  void ImageEffectDescriptor::setSupportsMultiResolution(bool v)
  {
    OFX::Private::propSetIntOr(_effectProps, kOfxImageEffectPropSupportsMultiResolution, int(v), 1);
  }

  /** @brief kOfxImageEffectInstancePropSequentialRender's value as a SequentialRenderEnum: 0 is No,
      2 IfPossible, and any other value Yes (nonzero was true for the former bool getter, and for
      HostSupport's prefersSequentialRender()) */
  static SequentialRenderEnum mapToSequentialRenderEnum(int v)
  {
    switch (v) {
    case 0: return eSequentialRenderNo;
    case 2: return eSequentialRenderIfPossible;
    default: return eSequentialRenderYes;
    }
  }

  /** @brief set whether the plug-in needs to be rendered sequentially */
  void ImageEffectDescriptor::setSequentialRender(SequentialRenderEnum v)
  {
    _effectProps.propSetInt(kOfxImageEffectInstancePropSequentialRender, int(v), false); // missing in Resolve
  }

  /** @brief the value set by setSequentialRender() */
  SequentialRenderEnum ImageEffectDescriptor::getSequentialRender(void) const
  {
    return mapToSequentialRenderEnum(_effectProps.propGetInt(kOfxImageEffectInstancePropSequentialRender, false)); // missing in Resolve
  }

  /** @brief Does the plugin support image tiling */
  void ImageEffectDescriptor::setSupportsTiles(bool v)
  {
    OFX::Private::propSetIntOr(_effectProps, kOfxImageEffectPropSupportsTiles, int(v), 1);
  }

  /** @brief Does the plugin handles render quality */
  void ImageEffectDescriptor::setSupportsRenderQuality(bool v)
  {
    _effectProps.propSetInt(kOfxImageEffectPropRenderQualityDraft, int(v), false); // OFX 1.4+
  }

  /** @brief Does the plugin perform temporal clip access */
  void ImageEffectDescriptor::setTemporalClipAccess(bool v)
  {
    OFX::Private::propSetIntOr(_effectProps, kOfxImageEffectPropTemporalClipAccess, int(v), 0);
  }

  /** @brief Does the plugin want to have render called twice per frame in all circumanstances for fielded images ? */
  void ImageEffectDescriptor::setRenderTwiceAlways(bool v)
  {
    OFX::Private::propSetIntOr(_effectProps, kOfxImageEffectPluginPropFieldRenderTwiceAlways, int(v), 1);
  }

  /** @brief Does the plugin support inputs and output clips of differing depths */
  void ImageEffectDescriptor::setSupportsMultipleClipDepths(bool v)
  {
    OFX::Private::propSetIntOr(_effectProps, kOfxImageEffectPropSupportsMultipleClipDepths, int(v), 0);
  }

  /** @brief Does the plugin support inputs and output clips of pixel aspect ratios */
  void ImageEffectDescriptor::setSupportsMultipleClipPARs(bool v)
  {
    OFX::Private::propSetIntOr(_effectProps, kOfxImageEffectPropSupportsMultipleClipPARs, int(v), 0);
  }

  /** @brief What kind of thread safety does the plugin have */
  void ImageEffectDescriptor::setRenderThreadSafety(RenderSafetyEnum v)
  {
    switch(v) 
    {
    case eRenderUnsafe :
      OFX::Private::propSetStringOr(_effectProps, kOfxImageEffectPluginRenderThreadSafety, kOfxImageEffectRenderUnsafe, kOfxImageEffectRenderInstanceSafe);
      break;
    case eRenderInstanceSafe :
      OFX::Private::propSetStringOr(_effectProps, kOfxImageEffectPluginRenderThreadSafety, kOfxImageEffectRenderInstanceSafe, kOfxImageEffectRenderInstanceSafe);
      break;
    case eRenderFullySafe :
      OFX::Private::propSetStringOr(_effectProps, kOfxImageEffectPluginRenderThreadSafety, kOfxImageEffectRenderFullySafe, kOfxImageEffectRenderInstanceSafe);
      break;
    }
  }
    
#ifdef OFX_EXTENSIONS_NATRON

  void ImageEffectDescriptor::setUsesMultiThreading(bool isMultiThreaded)
  {
    _effectProps.propSetInt(kNatronOfxImageEffectPluginUsesMultipleThread, (int)isMultiThreaded, 0, false);
  }

    /*Indicates if the host may add a mask that will be handled automatically.*/
  void ImageEffectDescriptor::setHostMaskingEnabled(bool enabled)
  {
    _effectProps.propSetInt(kNatronOfxImageEffectPropHostMasking, (int)enabled, 0, false);
  }
    
    /*Indicates if the host may add a "Mix" double parameter that will dissolve
     between the source image at 0 and the full effect at 1.*/
  void ImageEffectDescriptor::setHostMixingEnabled(bool enabled)
  {
    _effectProps.propSetInt(kNatronOfxImageEffectPropHostMixing, (int)enabled, 0, false);
  }

  /*Indicates if the plug-in description is written in markdown or plain-text otherwise */
  void ImageEffectDescriptor::setDescriptionIsMarkdown(bool markdown)
  {
    _effectProps.propSetInt(kNatronOfxPropDescriptionIsMarkdown, (int)markdown, 0, false);
  }

  void ImageEffectDescriptor::addInViewportParam(const std::string& paramName)
  {
    int n = _effectProps.propGetDimension(kNatronOfxImageEffectPropInViewerContextParamsOrder, false);
    _effectProps.propSetString(kNatronOfxImageEffectPropInViewerContextParamsOrder, paramName, n, false);
  }

  void ImageEffectDescriptor::setDefaultParamInViewportShortcut(const std::string& paramName, int symbolKey, ShortcutModifierEnum modifiers)
  {
    int n = _effectProps.propGetDimension(kNatronOfxImageEffectPropInViewerContextDefaultShortcuts, false);
    _effectProps.propSetString(kNatronOfxImageEffectPropInViewerContextDefaultShortcuts, paramName, n, false);
    _effectProps.propSetInt(kNatronOfxImageEffectPropInViewerContextShortcutSymbol, symbolKey, n, false);
    _effectProps.propSetInt(kNatronOfxImageEffectPropInViewerContextShortcutHasControlModifier, (int)(modifiers & eShortcutModifierCtrl), n, false);
    _effectProps.propSetInt(kNatronOfxImageEffectPropInViewerContextShortcutHasShiftModifier, (int)(modifiers & eShortcutModifierShift), n, false);
    _effectProps.propSetInt(kNatronOfxImageEffectPropInViewerContextShortcutHasAltModifier, (int)(modifiers & eShortcutModifierAlt), n, false);
    _effectProps.propSetInt(kNatronOfxImageEffectPropInViewerContextShortcutHasMetaModifier, (int)(modifiers & eShortcutModifierMeta), n, false);
  }

  void
  ImageEffectDescriptor::addNativeOverlayInteractForParameters(const std::string& interactType, const std::list<ParamDescriptor*>& parameters)
  {
    std::stringstream ss;
    ss << kNatronNativeOverlayType << '_' << interactType;
    for (std::list<ParamDescriptor*>::const_iterator it = parameters.begin(); it != parameters.end(); ++it) {
      ss << '_' << kNatronNativeOverlayParameterName << '_';
      ss << (*it)->getName();
      (*it)->setUseHostNativeOverlayHandle(true); // also set the OFX 1.2 property
    }
    int n = _effectProps.propGetDimension(kNatronOfxPropNativeOverlays, false);
    _effectProps.propSetString(kNatronOfxPropNativeOverlays, ss.str(), n, false);
  }
#endif

#ifdef OFX_EXTENSIONS_VEGAS
  void ImageEffectDescriptor::setPresetThumbnailHint(VegasPresetThumbnailEnum v)
  {
    switch(v) 
    {
    case eVegasPresetThumbnailDefault :
      _effectProps.propSetString(kOfxProbPluginVegasPresetThumbnail, kOfxProbPluginVegasPresetThumbnailDefault, false);
      break;
    case eVegasPresetThumbnailSolidImage :
      _effectProps.propSetString(kOfxProbPluginVegasPresetThumbnail, kOfxProbPluginVegasPresetThumbnailSolidImage, false);
      break;
    case eVegasPresetThumbnailImageWithAlpha :
      _effectProps.propSetString(kOfxProbPluginVegasPresetThumbnail, kOfxProbPluginVegasPresetThumbnailImageWithAlpha, false);
      break;
    }
  }
#endif

  namespace OpenCL {
    bool isProgramSuiteAvailable()
    {
      return OFX::Private::gOpenCLProgramSuite != 0 && OFX::Private::gOpenCLProgramSuite->compileProgram != 0;
    }

    OfxStatus compileProgram(const char *programSource, bool optional, void *program)
    {
      if (!isProgramSuiteAvailable()) {
        return kOfxStatErrUnsupported;
      }
      return OFX::Private::gOpenCLProgramSuite->compileProgram(programSource, optional ? 1 : 0, program);
    }
  }

  /** @brief Does the plugin support OpenCL Buffers render */
  void ImageEffectDescriptor::setSupportsOpenCLBuffersRender(bool v)
  {
    // host may not know this property (OFX 1.5): don't throw
    _effectProps.propSetString(kOfxImageEffectPropOpenCLRenderSupported, (v ? "true" : "false"), false);
  }

  /** @brief Does the plugin support OpenCL Images render */
  void ImageEffectDescriptor::setSupportsOpenCLImagesRender(bool v)
  {
    // host may not know this property (OFX 1.5): don't throw
    _effectProps.propSetString(kOfxImageEffectPropOpenCLSupported, (v ? "true" : "false"), false);
  }

  /** @brief Does the plugin support OpenCL Render */
  void ImageEffectDescriptor::setSupportsOpenCLRender(bool v)
  {
      _effectProps.propSetString(kOfxImageEffectPropOpenCLRenderSupported, (v ? "true" : "false"), false);
  }

  /** @brief Does the plugin support CUDA Render */
  void ImageEffectDescriptor::setSupportsCudaRender(bool v)
  {
      _effectProps.propSetString(kOfxImageEffectPropCudaRenderSupported, (v ? "true" : "false"), false);
  }

  /** @brief Does the plugin support CUDA Stream */
  void ImageEffectDescriptor::setSupportsCudaStream(bool v)
  {
      _effectProps.propSetString(kOfxImageEffectPropCudaStreamSupported, (v ? "true" : "false"), false); // OFX 1.5: hosts may not know it
  }

  /** @brief Does the plugin support Metal Render */
  void ImageEffectDescriptor::setSupportsMetalRender(bool v)
  {
      _effectProps.propSetString(kOfxImageEffectPropMetalRenderSupported, (v ? "true" : "false"), false); // OFX 1.5: hosts may not know it
  }


  /** @brief Does the plugin have no spatial awareness (OFX 1.5.1, kOfxImageEffectPropNoSpatialAwareness) */
  void ImageEffectDescriptor::setNoSpatialAwareness(bool v)
  {
      // non-throwing: older hosts don't know this property
      _effectProps.propSetString(kOfxImageEffectPropNoSpatialAwareness, (v ? "true" : "false"), 0, false);
  }

#ifdef OFX_SUPPORTS_OPENGLRENDER
  /** @brief Does the plugin support OpenGL accelerated rendering (but is also capable of CPU rendering) ? */
  void ImageEffectDescriptor::setSupportsOpenGLRender(bool v) {
    if (gHostDescription.supportsOpenGLRender) {
      _effectProps.propSetString(kOfxImageEffectPropOpenGLRenderSupported, (v ? "true" : "false"));
    }
  }

  /** @brief Does the plugin require OpenGL accelerated rendering ? */
  void ImageEffectDescriptor::setNeedsOpenGLRender(bool v) {
    if (gHostDescription.supportsOpenGLRender) {
      _effectProps.propSetString(kOfxImageEffectPropOpenGLRenderSupported, (v ? "needed" : "false"));
    }
  }

  void ImageEffectDescriptor::addOpenGLBitDepth(BitDepthEnum v) {
    if (!gHostDescription.supportsOpenGLRender) {
      return; // the host has no OpenGL render suite (e.g. OFX 1.4)
    }
    // append to kOfxOpenGLPropPixelDepth (the index was the dimension of
    // kOfxImageEffectPropSupportedPixelDepths)
    int n = _effectProps.propGetDimension(kOfxOpenGLPropPixelDepth, false);
    std::string value = mapBitDepthEnumToStr(v);
    if (!value.empty()) {
      _effectProps.propSetString(kOfxOpenGLPropPixelDepth, value, n, false);
    }
  }
#endif

#ifdef OFX_EXTENSIONS_NUKE
  /** @brief indicate that a plugin or host can handle transform effects */
  void ImageEffectDescriptor::setCanTransform(bool v)
  {
    // the header says this property is on the effect instance, but on Nuke it only exists on the effect descriptor
    if (gHostDescription.canTransform) {
      _effectProps.propSetInt(kFnOfxImageEffectCanTransform, int(v), false);
    }
  }
    
  /** @brief Indicates that a host or plugin can fetch more than a type of image from a clip*/
  void ImageEffectDescriptor::setIsMultiPlanar(bool v)
  {
    if (gHostDescription.isMultiPlanar) {
      _effectProps.propSetInt(kFnOfxImageEffectPropMultiPlanar, int(v), false);
    }
  }
    
  void ImageEffectDescriptor::setPassThroughForNotProcessedPlanes(PassThroughLevelEnum v)
  {
    if (gHostDescription.isMultiPlanar) {
        _effectProps.propSetInt(kFnOfxImageEffectPropPassThroughComponents, int(v), false);
    }
  }
    
  /** @brief Indicates to the host that the plugin is view aware, in which case it will have to use the view calls*/
  void ImageEffectDescriptor::setIsViewAware(bool v)
  {
    if (OFX::Private::gImageEffectPlaneSuiteV2) {
      _effectProps.propSetInt(kFnOfxImageEffectPropViewAware, int(v), false);
    }
  }
    
  /** @brief Indicates to the host that a view aware plugin produces the same image independent of the view being rendered*/
  void ImageEffectDescriptor::setIsViewInvariant(ViewInvarianceLevelEnum v)
  {
    if (OFX::Private::gImageEffectPlaneSuiteV2) {
      _effectProps.propSetInt(kFnOfxImageEffectPropViewInvariance, int(v), false);
    }
  }
#endif

  /** @brief If the slave param changes the clip preferences need to be re-evaluated */
  void ImageEffectDescriptor::addClipPreferencesSlaveParam(ParamDescriptor &p)
  {
    int n = _effectProps.propGetDimension(kOfxImageEffectPropClipPreferencesSlaveParam, false);
    validateXMLString(p.getName(), false);
# ifdef DEBUG
    if (p.getPropertySet().propGetInt(kOfxParamPropAnimates, false)) {
      std::cout << "Warning: parameter " << p.getName() << " is a clip preferences slave param but is animated\n";
    }
# endif
    // (default: "none set")
    OFX::Private::propSetStringOr(_effectProps, kOfxImageEffectPropClipPreferencesSlaveParam, p.getName(), "", n);
  }

#ifdef OFX_EXTENSIONS_VEGAS
  /** @brief Add a guid to tell Vegas that this plug-in can uplift the guid of that older plug-in */
  void ImageEffectDescriptor::addVegasUpgradePath(const std::string &guidString)
  {
    int n = _effectProps.propGetDimension(kOfxImageEffectPropVegasUpliftGUID, false);
    validateXMLString(guidString, false);
    _effectProps.propSetString(kOfxImageEffectPropVegasUpliftGUID, guidString.c_str(), n, false);
  }

  /** @brief sets the path to a help file, defaults to none, must be called at least once */
  void ImageEffectDescriptor::setHelpPath(const std::string &helpPathString)
  {
    validateXMLString(helpPathString, false);
    _effectProps.propSetString(kOfxImageEffectPropHelpFile, helpPathString.c_str(), false);
  }

  /** @brief sets the context ID to a help file if it's a .chm file, defaults to none, must be called at least once */
  void ImageEffectDescriptor::setHelpContextID(int helpContextID)
  {
    _effectProps.propSetInt(kOfxImageEffectPropHelpContextID, helpContextID, false);
  }
#endif

  /** @brief Create a clip, only callable from describe in context */
  ClipDescriptor *ImageEffectDescriptor::defineClip(const std::string &name)
  {
    validateXMLString(name, false);
    // do we have the clip already
    std::map<std::string, ClipDescriptor *>::const_iterator search;
    search = _definedClips.find(name);
    if(search != _definedClips.end())
      return search->second;

    // no, so make it
    OfxPropertySetHandle propSet;
    OfxStatus stat = OFX::Private::gEffectSuite->clipDefine(_effectHandle, name.c_str(), &propSet);
    throwSuiteStatusException(stat);

    ClipDescriptor *clip = new ClipDescriptor(name, propSet);

    std::map<std::string, ClipDescriptor *>::iterator it = _definedClips.find(name);
    if (it != _definedClips.end()) {
      delete it->second;
      it->second = clip;
    } else {
      _definedClips[name] = clip;
    }
    _clipComponentsPropNames[name] = std::string("OfxImageClipPropComponents_") + name;
    _clipDepthPropNames[name] = std::string("OfxImageClipPropDepth_") + name;
    _clipPARPropNames[name] = std::string("OfxImageClipPropPAR_") + name;
    _clipROIPropNames[name] = std::string("OfxImageClipPropRoI_") + name;
    _clipFrameRangePropNames[name] = std::string("OfxImageClipPropFrameRange_") + name;
#ifdef OFX_EXTENSIONS_NUKE
    _clipPlanesPropNames[name] = std::string(kFnOfxImageEffectActionGetClipComponentsPropString) + name;
    _clipFrameViewsPropNames[name] = std::string("OfxImageClipPropFrameRangeView_") + name;
#endif
    return clip;
  }

#ifdef OFX_EXTENSIONS_NUKE
  /** @brief Create a camera, only callable from describe in context */
  CameraDescriptor *ImageEffectDescriptor::defineCamera(const std::string &name)
  {
    validateXMLString(name, false);
    if (OFX::Private::gCameraSuite == NULL) {
      throwHostMissingSuiteException(kNukeOfxCameraSuite);
    }
    // do we have the camera already
    std::map<std::string, CameraDescriptor *>::const_iterator search;
    search = _definedCameras.find(name);
    if(search != _definedCameras.end())
      return search->second;

    // no, so make it
    OfxPropertySetHandle propSet;
    OfxStatus stat = OFX::Private::gCameraSuite->cameraDefine(_effectHandle, name.c_str(), &propSet);
    throwSuiteStatusException(stat);

    CameraDescriptor *camera = new CameraDescriptor(name, propSet);

    std::map<std::string, CameraDescriptor *>::iterator it = _definedCameras.find(name);
    if (it != _definedCameras.end()) {
      delete it->second;
      it->second = camera;
    } else {
      _definedCameras[name] = camera;
    }

    return camera;
  }
#endif

#ifdef OFX_EXTENSIONS_NATRON
  /** @brief indicate that a plugin or host can handle distortion function effects */
  void ImageEffectDescriptor::setCanDistort(bool v)
  {
    // the header says this property is on the effect instance, but on Nuke it only exists on the effect descriptor
    if (gHostDescription.canDistort) {
      _effectProps.propSetInt(kOfxImageEffectPropCanDistort, int(v), false);
    }
  }

  /** @brief indicate if the host may add a channel selector */
  void ImageEffectDescriptor::setChannelSelector(PixelComponentEnum v)
  {
    if (gHostDescription.supportsChannelSelector) {
      _effectProps.propSetString(kNatronOfxImageEffectPropChannelSelector, mapPixelComponentEnumToStr(v), false);
    }
  }


  /** @brief say whether all the planes listed on the output clip in the getClipComponents action should preferably be rendered
   at once or not (e.g: optical flow plug-in that could produce bw/fw planes at once)*/
  void ImageEffectDescriptor::setRenderAllPlanes(bool enabled)
  {
    _effectProps.propSetInt(kOfxImageEffectPropRenderAllPlanes, (int)enabled, false);
  }
#endif

  /** @brief indicate that the plugin is obsolete (not in OFX 1.5.1): made obsolete by another version
   in the same bundle or, in this fork, superseded by another plugin or by a host-internal node (see the header) */
  void ImageEffectDescriptor::setIsObsolete(bool v)
  {
    // host may not know this property: don't throw
    _effectProps.propSetInt(kOfxImageEffectPluginPropObsolete, int(v), false);
  }

  /** @brief Does the plugin support Metal texture render (not in OFX 1.5.1) */
  void ImageEffectDescriptor::setSupportsMetalTextureRender(bool v)
  {
    // host may not know this property: don't throw
    _effectProps.propSetString(kOfxImageEffectPropMetalTextureSupported, (v ? "true" : "false"), false);
  }

  /** @brief Can the plugin render on the CPU (OFX 1.5.1) */
  void ImageEffectDescriptor::setSupportsCPURender(bool v)
  {
    // host may not know this property: don't throw
    _effectProps.propSetString(kOfxImageEffectPropCPURenderSupported, (v ? "true" : "false"), false);
  }

  ////////////////////////////////////////////////////////////////////////////////
  // wraps up an image  
  ImageBase::ImageBase(OfxPropertySetHandle props)
    : _imageProps(props)
  {
    OFX::Validation::validateImageBaseProperties(props);

    // and fetch all the properties
    // "the kOfxImagePropRowBytes property is not required to be set by the host" for OpenCL Images (ofxGPURender.h)
    const bool isOpenCLImage = _imageProps.propGetPointer(kOfxImageEffectPropOpenCLImage, false) != NULL;
    _rowBytes         = _imageProps.propGetInt(kOfxImagePropRowBytes, !isOpenCLImage);
    _pixelAspectRatio = _imageProps.propGetDouble(kOfxImagePropPixelAspectRatio);;
      
    std::string str  = _imageProps.propGetString(kOfxImageEffectPropComponents);
    _pixelComponents = mapStrToPixelComponentEnum(str);

    switch (_pixelComponents) {
      case ePixelComponentAlpha:
        _pixelComponentCount = 1;
        break;
      case ePixelComponentNone:
        _pixelComponentCount = 0;
        break;
#ifdef OFX_EXTENSIONS_NUKE
      case ePixelComponentMotionVectors:
      case ePixelComponentStereoDisparity:
        _pixelComponentCount = 2;
        break;
#endif
      case ePixelComponentRGB:
        _pixelComponentCount = 3;
        break;
      case ePixelComponentRGBA:
        _pixelComponentCount = 4;
        break;
#ifdef OFX_EXTENSIONS_NATRON
      case ePixelComponentXY:
        _pixelComponentCount = 2;
        break;
#endif
        case ePixelComponentCustom: {
#ifdef OFX_EXTENSIONS_NATRON

        std::string planeName, planeLabel, channelsLabel;
        std::vector<std::string> channels;
        extractCustomPlane(str, &planeName, &planeLabel, &channelsLabel, &channels);
        _pixelComponentCount = (int)channels.size();
#else
        _pixelComponentCount = 0;
#endif
        }   break;
      default:
        _pixelComponentCount = 0;
        break;
    }

    str = _imageProps.propGetString(kOfxImageEffectPropPixelDepth);
    _pixelDepth = mapStrToBitDepthEnum(str);

    // compute bytes per pixel
    _pixelBytes = _pixelComponentCount;

    switch(_pixelDepth) 
    {
    case eBitDepthNone   : _pixelBytes *= 0; break;
    case eBitDepthUByte  : _pixelBytes *= 1; break;
    case eBitDepthUShort : _pixelBytes *= 2; break;
    case eBitDepthHalf   : _pixelBytes *= 2; break;
    case eBitDepthFloat  : _pixelBytes *= 4; break;
#ifdef OFX_EXTENSIONS_VEGAS
    case eBitDepthUByteBGRA  : _pixelBytes *= 1; break;
    case eBitDepthUShortBGRA : _pixelBytes *= 2; break;
    case eBitDepthFloatBGRA  : _pixelBytes *= 4; break;
#endif
    case eBitDepthCustom : _pixelBytes *= 0; break;
    }

    str = _imageProps.propGetString(kOfxImageEffectPropPreMultiplication);
    _preMultiplication =  mapStrToPreMultiplicationEnum(str);

    _regionOfDefinition.x1 = _imageProps.propGetInt(kOfxImagePropRegionOfDefinition, 0);
    _regionOfDefinition.y1 = _imageProps.propGetInt(kOfxImagePropRegionOfDefinition, 1);
    _regionOfDefinition.x2 = _imageProps.propGetInt(kOfxImagePropRegionOfDefinition, 2);
    _regionOfDefinition.y2 = _imageProps.propGetInt(kOfxImagePropRegionOfDefinition, 3);

    _bounds.x1 = _imageProps.propGetInt(kOfxImagePropBounds, 0);
    _bounds.y1 = _imageProps.propGetInt(kOfxImagePropBounds, 1);
    _bounds.x2 = _imageProps.propGetInt(kOfxImagePropBounds, 2);
    _bounds.y2 = _imageProps.propGetInt(kOfxImagePropBounds, 3);

    str = _imageProps.propGetString(kOfxImagePropField);
    if(str == kOfxImageFieldNone) {
      _field = eFieldNone;
    }
    else if(str == kOfxImageFieldBoth) {
      _field = eFieldBoth;
    }
    else if(str == kOfxImageFieldLower) {
      _field = eFieldLower;
    }
    else if(str == kOfxImageFieldUpper) {
      _field = eFieldUpper;
    }
    else {
      OFX::Log::error(true, "Unknown field state '%s' reported on an image", str.c_str());
      _field = eFieldNone;
    }

    _uniqueID = _imageProps.propGetString(kOfxImagePropUniqueIdentifier);

    _renderScale.x = _renderScale.y = 1.;
    _imageProps.propGetDoubleN(kOfxImageEffectPropRenderScale, &_renderScale.x, 2, false);

#if defined(OFX_EXTENSIONS_NATRON) || defined(OFX_EXTENSIONS_NUKE)
    bool gotDistortion = false;
#endif
#ifdef OFX_EXTENSIONS_NUKE
    // no transform (a zero matrix is considered identity) unless the image has one below
    std::fill(_transform, _transform + 9, 0.);
    _transformIsIdentity = true;
#endif
#ifdef OFX_EXTENSIONS_NATRON
    // no folded edge handling unless the image has a kFnOfxPropMatrix2D below
    _transformEdges = eTransformEdgesNone;

    // Check for distortion function
    _inverseDistortionFunction = (OfxInverseDistortionFunctionV1)_imageProps.propGetPointer(kOfxPropInverseDistortionFunction, false);
    _inverseDistortionFunctionData = _imageProps.propGetPointer(kOfxPropInverseDistortionFunctionData, false);
    if (_inverseDistortionFunction) {
      gotDistortion = true;
    }

    if (!gotDistortion) {
      // Check for canonical transform matrix
      if (_imageProps.propGetDimension(kOfxPropMatrix3x3, false) != 0) {
        gotDistortion = true;

        std::fill(_transform, _transform + 9, 0.);
        _imageProps.propGetDoubleN(kOfxPropMatrix3x3, _transform, 9);
        // check if the transform is identity (a zero matrix is considered identity)
        _transformIsIdentity = (_transform[1] == 0. && _transform[2] == 0. &&
                                _transform[3] == 0. && _transform[5] == 0. &&
                                _transform[6] == 0. && _transform[7] == 0. &&
                                _transform[0] == _transform[4] && _transform[0] == _transform[8]);
      }
    }
#endif
#ifdef OFX_EXTENSIONS_NUKE
    if (!gotDistortion) {
      if (_imageProps.propGetDimension(kFnOfxPropMatrix2D, false) != 0) {
        // Check for deprecated pixel transform matrix

        std::fill(_transform, _transform + 9, 0.);
        _imageProps.propGetDoubleN(kFnOfxPropMatrix2D, _transform, 9);
        // check if the transform is identity (a zero matrix is considered identity)
        _transformIsIdentity = (_transform[1] == 0. && _transform[2] == 0. &&
                                _transform[3] == 0. && _transform[5] == 0. &&
                                _transform[6] == 0. && _transform[7] == 0. &&
                                _transform[0] == _transform[4] && _transform[0] == _transform[8]);
#     ifdef OFX_EXTENSIONS_NATRON
        // its folded edge handling (none if absent, or another value)
        switch (_imageProps.propGetInt(kNatronOfxImageEffectPropTransformEdges, false)) {
          case kNatronOfxImageEffectPropTransformEdgesBlackOutside: _transformEdges = eTransformEdgesBlackOutside; break;
          case kNatronOfxImageEffectPropTransformEdgesExtend: _transformEdges = eTransformEdgesExtend; break;
          default: _transformEdges = eTransformEdgesNone; break;
        }
#     endif
      }
    }
#endif
  }

  ImageBase::~ImageBase()
  {
  }

  ////////////////////////////////////////////////////////////////////////////////
  // wraps up an image  
  Image::Image(OfxPropertySetHandle props)
    : ImageBase(props)
  {
    OFX::Validation::validateImageProperties(props);

    // and fetch all the properties
    // OFX 1.5: images passed as OpenCL Images have kOfxImageEffectPropOpenCLImage instead of kOfxImagePropData
    _OpenCLImage = _imageProps.propGetPointer(kOfxImageEffectPropOpenCLImage, /*throwOnFailure*/false);
    // should throw if it is not an image
    _pixelData = _imageProps.propGetPointer(kOfxImagePropData, /*throwOnFailure*/!_OpenCLImage);
  }

  Image::~Image()
  {
    // error are ignored: don't throw in a destructor
    OFX::Private::gEffectSuite->clipReleaseImage(_imageProps.propSetHandle());
  }

#ifdef OFX_SUPPORTS_OPENGLRENDER
  ////////////////////////////////////////////////////////////////////////////////
  // wraps up an OpenGL texture
  Texture::Texture(OfxPropertySetHandle props)
    : ImageBase(props)
  {
    OFX::Validation::validateTextureProperties(props);

    // should throw if it is not a texture
    _index = _imageProps.propGetInt(kOfxImageEffectPropOpenGLTextureIndex);
    _target = _imageProps.propGetInt(kOfxImageEffectPropOpenGLTextureTarget);
  }

  Texture::~Texture()
  {
    OfxStatus stat = OFX::Private::gOpenGLRenderSuite->clipFreeTexture(_imageProps.propSetHandle());
    // ignore status code for exception purposes
    (void)stat;
  }
#endif

  // Image::getPixelAddress() and getPixelAddressNearest() are inline, in ofxsImageEffect.h

  ////////////////////////////////////////////////////////////////////////////////
  // clip instance

  /** @brief hidden constructor */
  Clip::Clip(ImageEffect *effect, const std::string &name, OfxImageClipHandle handle, OfxPropertySetHandle props)
    : _clipName(name)
    , _clipProps(props)
    , _clipHandle(handle)
    , _effect(effect)
#ifdef OFX_EXTENSIONS_VEGAS
    , _pixelOrder(ePixelOrderRGBA)
#endif
  {
    OFX::Validation::validateClipInstanceProperties(_clipProps);
  }

#ifdef OFX_EXTENSIONS_NATRON
  /** @brief set the label property */
  void 
    Clip::setLabel(const std::string &label)
  {
    _clipProps.propSetString(kOfxPropLabel, label, false);
  }

  /** @brief set the label properties */
  void 
    Clip::setLabels(const std::string &label, const std::string &shortLabel, const std::string &longLabel)
  {
    // the label first, as Param::setLabels(): a host may reset the short and long labels when the
    // label is set (ofxCore.h, kOfxPropLabel: "Note that resetting this will also reset
    // ::kOfxPropShortLabel and ::kOfxPropLongLabel"). HostSupport's clip instances don't (Natron
    // extension; it notifies the host of each of the three labels, #401)
    setLabel(label);
    _clipProps.propSetString(kOfxPropShortLabel, shortLabel, false);
    _clipProps.propSetString(kOfxPropLongLabel, longLabel, false);
  }

  /** @brief set the secretness of the param, defaults to false */
  void Clip::setIsSecret(bool v)
  {
    _clipProps.propSetInt(kOfxParamPropSecret, v, false);
  }

  /** @brief set the clip hint */
  void 
    Clip::setHint(const std::string &v)
  {
    _clipProps.propSetString(kOfxParamPropHint, v, false);
  }

  /** @brief set the clip label and hint */
  void 
    Clip::setLabelAndHint(const std::string &label, const std::string &hint)
  {
    setLabel(label);
    setHint(hint);
  }

  void
    Clip::getFormat(OfxRectI &format) const
  {
    format.x1 = format.y1 = format.x2 = format.y2 = 0; // default value
    _clipProps.propGetIntN(kOfxImageClipPropFormat, &format.x1, 4, false);
  }
#endif

  /** @brief fetch the label */
  void Clip::getLabel(std::string &label) const
  {
    label      = _clipProps.propGetString(kOfxPropLabel);
  }

  /** @brief fetch the labels */
  void Clip::getLabels(std::string &label, std::string &shortLabel, std::string &longLabel) const
  {
    getLabel(label);
    shortLabel = _clipProps.propGetString(kOfxPropShortLabel, false);
    longLabel  = _clipProps.propGetString(kOfxPropLongLabel, false);
  }

  /** @brief get the pixel depth */
  BitDepthEnum Clip::getPixelDepth(void) const
  {
    std::string str = _clipProps.propGetString(kOfxImageEffectPropPixelDepth);
    BitDepthEnum e;
    try {
      e = mapStrToBitDepthEnum(str);
      if(e == eBitDepthNone && isConnected()) {
        OFX::Log::error(true, "Clip %s is connected and has no pixel depth.", _clipName.c_str());
      }
    }
    // gone wrong ?
    catch (const std::invalid_argument&) {
      OFX::Log::error(true, "Unknown pixel depth property '%s' reported on clip '%s'", str.c_str(), _clipName.c_str());
      e = eBitDepthNone;
    }
    return e;
  }

  /** @brief get the components in the image */
  PixelComponentEnum Clip::getPixelComponents(void) const
  {
    std::string str = _clipProps.propGetString(kOfxImageEffectPropComponents);
    PixelComponentEnum e;
    try {
      e = mapStrToPixelComponentEnum(str);
      if(e == ePixelComponentNone && isConnected()) {
        OFX::Log::error(true, "Clip %s is connected and has no pixel component type!", _clipName.c_str());
      }
    }
    // gone wrong ?
    catch (const std::invalid_argument&) {
      OFX::Log::error(true, "Unknown  pixel component type '%s' reported on clip '%s'", str.c_str(), _clipName.c_str());
      e = ePixelComponentNone;
    }
    return e;
  }

  /** @brief get the number of components in the image */
  int Clip::getPixelComponentCount(void) const
  {
    std::string str = _clipProps.propGetString(kOfxImageEffectPropComponents);
    PixelComponentEnum e;
    try {
      e = mapStrToPixelComponentEnum(str);
      if(e == ePixelComponentNone && isConnected()) {
        OFX::Log::error(true, "Clip %s is connected and has no pixel component type!", _clipName.c_str());
      }
    }
    // gone wrong ?
    catch (const std::invalid_argument&) {
      OFX::Log::error(true, "Unknown  pixel component type '%s' reported on clip '%s'", str.c_str(), _clipName.c_str());
      e = ePixelComponentNone;
    }

    switch (e) {
      case ePixelComponentAlpha:
        return 1;
      case ePixelComponentNone:
        return 0;
#ifdef OFX_EXTENSIONS_NUKE
      case ePixelComponentMotionVectors:
      case ePixelComponentStereoDisparity:
        return 2;
#endif
      case ePixelComponentRGB:
        return 3;
      case ePixelComponentRGBA:
        return 4;
#ifdef OFX_EXTENSIONS_NATRON
      case ePixelComponentXY:
        return 2;
#endif
        case ePixelComponentCustom: {
#ifdef OFX_EXTENSIONS_NATRON
        std::string planeName, planeLabel, channelsLabel;
        std::vector<std::string> channels;
        extractCustomPlane(str, &planeName, &planeLabel, &channelsLabel, &channels);
        return (int)channels.size();
#else
        return 0;
#endif
        }
      default:
        return 0;
    }
  }

  /** @brief what is the actual pixel depth of the clip */
  BitDepthEnum Clip::getUnmappedPixelDepth(void) const
  {
    std::string str = _clipProps.propGetString(kOfxImageClipPropUnmappedPixelDepth);
    BitDepthEnum e;
    try {
      e = mapStrToBitDepthEnum(str);
      if(e == eBitDepthNone && !isConnected()) {
        OFX::Log::error(true, "Clip %s is connected and has no unmapped pixel depth.", _clipName.c_str());
      }
    }
    // gone wrong ?
    catch (const std::invalid_argument&) {
      OFX::Log::error(true, "Unknown unmapped pixel depth property '%s' reported on clip '%s'", str.c_str(), _clipName.c_str());
      e = eBitDepthNone;
    }
    return e;
  }

  /** @brief what is the component type of the clip */
  PixelComponentEnum Clip::getUnmappedPixelComponents(void) const
  {
    std::string str = _clipProps.propGetString(kOfxImageClipPropUnmappedComponents);
    PixelComponentEnum e;
    try {
      e = mapStrToPixelComponentEnum(str);
      if(e == ePixelComponentNone && !isConnected()) {
        OFX::Log::error(true, "Clip %s is connected and has no unmapped pixel component type!", _clipName.c_str());
      }
    }
    // gone wrong ?
    catch (const std::invalid_argument&) {
      OFX::Log::error(true, "Unknown unmapped pixel component type '%s' reported on clip '%s'", str.c_str(), _clipName.c_str());
      e = ePixelComponentNone;
    }
    return e;
  }

  /** @brief get the components in the image */
  PreMultiplicationEnum Clip::getPreMultiplication(void) const
  {
    std::string str = _clipProps.propGetString(kOfxImageEffectPropPreMultiplication);
    PreMultiplicationEnum e;
    try {
      e = mapStrToPreMultiplicationEnum(str);
    }
    // gone wrong ?
    catch (const std::invalid_argument&) {
      OFX::Log::error(true, "Unknown premultiplication type '%s' reported on clip %s!", str.c_str(), _clipName.c_str());
      e = eImageOpaque;
    }
    return e;
  }

  /** @brief which spatial field comes first temporally */
  FieldEnum Clip::getFieldOrder(void) const
  {
    std::string str = _clipProps.propGetString(kOfxImageClipPropFieldOrder);
    FieldEnum e;
    try {
      e = mapStrToFieldEnum(str);
      OFX::Log::error(e != eFieldNone && e != eFieldLower && e != eFieldUpper, 
        "Field order '%s' reported on a clip %s is invalid, it must be none, lower or upper.", str.c_str(), _clipName.c_str());
    }
    // gone wrong ?
    catch (const std::invalid_argument&) {
      OFX::Log::error(true, "Unknown field order '%s' reported on a clip %s.", str.c_str(), _clipName.c_str());
      e = eFieldNone;
    }
    return e;
  }

#ifdef OFX_EXTENSIONS_VEGAS
  /** @brief get the pixel order of this image */
  PixelOrderEnum Clip::getPixelOrder(void) const
  {
    // only vegas supports this so far, so ignore it if it doesn't work
    std::string str = _clipProps.propGetString(kOfxImagePropPixelOrder, false);
    PixelOrderEnum e;
    if(str == kOfxImagePixelOrderRGBA) {
      e = ePixelOrderRGBA;
    }
    else if(str == kOfxImagePixelOrderBGRA) {
      e = ePixelOrderBGRA;
    }
    else {
      e = ePixelOrderRGBA;
    }
    return e;
  }
#endif

  /** @brief is the clip connected */
  bool Clip::isConnected(void) const
  {
    return _clipProps.propGetInt(kOfxImageClipPropConnected) != 0;
  }

  /** @brief can the clip be continuously sampled */
  bool Clip::hasContinuousSamples(void) const
  {
    return OFX::Private::propGetIntOr(_clipProps, kOfxImageClipPropContinuousSamples, 0) != 0; // "Default - 0"
  }

  /** @brief get the scale factor that has been applied to this clip */
  double Clip::getPixelAspectRatio(void) const
  {
    double par = _clipProps.propGetDouble(kOfxImagePropPixelAspectRatio, false);
    if (par != 0.) {
      return par;
    }
    return 1.;  // This error could happen in Eyeon Fusion.
  }

  /** @brief get the frame rate, in frames per second on this clip, after any clip preferences have been applied */
  /** @brief kOfxImageClipPropDisplayTimeOffset (not in OFX 1.5.1), 0 if the host doesn't set it */
  double Clip::getDisplayTimeOffset(void) const
  {
    return _clipProps.propGetDouble(kOfxImageClipPropDisplayTimeOffset, false);
  }

  double Clip::getFrameRate(void) const
  {
    return _clipProps.propGetDouble(kOfxImageEffectPropFrameRate);
  }

  /** @brief return the range of frames over which this clip has images, after any clip preferences have been applied */
  OfxRangeD Clip::getFrameRange(void) const
  {
    OfxRangeD v = {0., 0.};
    _clipProps.propGetDoubleN(kOfxImageEffectPropFrameRange, &v.min, 2);
    return v;
  }

  /** @brief get the frame rate, in frames per second on this clip, before any clip preferences have been applied */
  double Clip::getUnmappedFrameRate(void) const
  {
    return _clipProps.propGetDouble(kOfxImageEffectPropUnmappedFrameRate);
  }

  /** @brief return the range of frames over which this clip has images, before any clip preferences have been applied */
  OfxRangeD Clip::getUnmappedFrameRange(void) const
  {
    OfxRangeD v = {0., 0.};
    _clipProps.propGetDoubleN(kOfxImageEffectPropUnmappedFrameRange, &v.min, 2);
    return v;
  }

  /** @brief get the RoD for this clip in the cannonical coordinate system */
  OfxRectD Clip::getRegionOfDefinition(double t) const
  {
#  ifndef NDEBUG
    if ( OFX::IsNaN(t) ) {
      throwSuiteStatusException(kOfxStatErrValue);
    }
#  endif
    OfxRectD bounds;
    OfxStatus stat = OFX::Private::gEffectSuite->clipGetRegionOfDefinition(_clipHandle, t, &bounds);
    if(stat == kOfxStatFailed) {
      bounds.x1 = bounds.x2 = bounds.y1 = bounds.y2 = 0;
    }
    throwSuiteStatusException(stat);
    return bounds;
  }

#ifdef OFX_EXTENSIONS_RESOLVE // kOfxImageClipPropThumbnail is Resolve-specific, not in OFX 1.5
  /** @brief is the clip for thumbnail */
  bool Clip::isForThumbnail(void) const
  {
      return (_clipProps.propGetInt(kOfxImageClipPropThumbnail, false) != 0);
  }
#endif

  /** @brief wrap an image handle fetched from the host in an Image.

      If the Image constructor throws (e.g. a mandatory image property is missing or invalid, or out
      of memory), the destructor is not run, so release the handle here: the spec requires the image
      handle to be disposed of by clipReleaseImage before the action returns. */
  static Image* newImageOrRelease(OfxPropertySetHandle imageHandle)
  {
    try {
      return new Image(imageHandle);
    } catch (...) {
      OFX::Private::gEffectSuite->clipReleaseImage(imageHandle);
      throw;
    }
  }

  /** @brief fetch an image */
  Image *Clip::fetchImage(double t)
  {
#  ifndef NDEBUG
    if ( OFX::IsNaN(t) ) {
      throwSuiteStatusException(kOfxStatErrValue);
    }
#  endif
    OfxPropertySetHandle imageHandle;
    OfxStatus stat = OFX::Private::gEffectSuite->clipGetImage(_clipHandle, t, NULL, &imageHandle);
    if(stat == kOfxStatFailed) {
      return NULL; // not an error, fetched images out of range/region, assume black and transparent
    }
    else
      throwSuiteStatusException(stat);

    return newImageOrRelease(imageHandle);
  }

  /** @brief fetch an image, with a specific region in cannonical coordinates */
  Image *Clip::fetchImage(double t, const OfxRectD &bounds)
  {
#  ifndef NDEBUG
    if ( OFX::IsNaN(t) ) {
      throwSuiteStatusException(kOfxStatErrValue);
    }
#  endif
    OfxPropertySetHandle imageHandle;
    OfxStatus stat = OFX::Private::gEffectSuite->clipGetImage(_clipHandle, t, &bounds, &imageHandle);
    if(stat == kOfxStatFailed) {
      return NULL; // not an error, fetched images out of range/region, assume black and transparent
    }
    else
      throwSuiteStatusException(stat);

    return newImageOrRelease(imageHandle);
  }
    
#ifdef OFX_EXTENSIONS_NUKE
  OfxRectD Clip::getRegionOfDefinition(double t, int view) const
  {
#  ifndef NDEBUG
    if ( OFX::IsNaN(t) ) {
      throwSuiteStatusException(kOfxStatErrValue);
    }
#  endif
    if (!OFX::Private::gImageEffectPlaneSuiteV2 || !OFX::Private::gImageEffectPlaneSuiteV2->clipGetRegionOfDefinition) {
      return getRegionOfDefinition(t);
    }
    OfxRectD bounds;
    OfxStatus stat = OFX::Private::gImageEffectPlaneSuiteV2->clipGetRegionOfDefinition(_clipHandle, t, view,  &bounds);
    if(stat == kOfxStatFailed) {
      bounds.x1 = bounds.x2 = bounds.y1 = bounds.y2 = 0;
    }
    throwSuiteStatusException(stat);
    return bounds;
  }

  Image* Clip::fetchImagePlane(double t, int view, const char* plane)
  {
#  ifndef NDEBUG
    if ( OFX::IsNaN(t) ) {
      throwSuiteStatusException(kOfxStatErrValue);
    }
#  endif
    if (!OFX::Private::gImageEffectPlaneSuiteV2 || !OFX::Private::gImageEffectPlaneSuiteV2->clipGetImagePlane) {
      // without the plane suite V2, view 0 (the only view of a host without views, e.g. OFX 1.4)
      // comes from the V1 suite, which itself falls back to fetchImage() for the colour plane; with
      // the Vegas stereoscopic suite, every view of a source clip's colour plane comes from it (the
      // output clip's comes from the V1 suite or fetchImage()); never return view 0 for another view
#ifdef OFX_EXTENSIONS_VEGAS
      if (std::string(plane) == kFnOfxImagePlaneColour && OFX::Private::gVegasStereoscopicImageSuite &&
          OFX::Private::gVegasStereoscopicImageSuite->clipGetStereoscopicImage) {
        // the output clip's image is the one being rendered, for the view being rendered (view must
        // be the render view): the V1 suite or fetchImage() gives it, and ofxSonyVegas.h doesn't say
        // the stereoscopic suite works on output clips
        if (_clipName == kOfxImageEffectOutputClipName) {
          return fetchImagePlane(t, plane);
        }
        // every view, view 0 included: on a stereoscopic Vegas host, fetchImage() returns the
        // view being rendered, not view 0
        return fetchStereoscopicImage(t, view);
      }
#endif
      if (view != 0) {
        if (std::string(plane) == kFnOfxImagePlaneColour) {
          return fetchStereoscopicImage(t, view); // an exception: no suite gives that view
        }
        throwHostMissingSuiteException(kFnOfxImageEffectPlaneSuite"V2");
      }
      return fetchImagePlane(t, plane);
    }
    OfxPropertySetHandle imageHandle;
    OfxStatus stat = OFX::Private::gImageEffectPlaneSuiteV2->clipGetImagePlane(_clipHandle, t, view, plane, NULL, &imageHandle);
    if(stat == kOfxStatFailed) {
      return NULL; // not an error, fetched images out of range/region, assume black and transparent
    }
    else
      throwSuiteStatusException(stat);
      
    return newImageOrRelease(imageHandle);
  }
    
  Image* Clip::fetchImagePlane(double t, const char* plane)
  {
#  ifndef NDEBUG
    if ( OFX::IsNaN(t) ) {
      throwSuiteStatusException(kOfxStatErrValue);
    }
#  endif
    if (!OFX::Private::gImageEffectPlaneSuiteV1 || !OFX::Private::gImageEffectPlaneSuiteV1->clipGetImagePlane) {
      if (std::string(plane) == kFnOfxImagePlaneColour) {
        return fetchImage(t);
      }
      throwHostMissingSuiteException(kFnOfxImageEffectPlaneSuite"V1");
      return NULL;
    }
    OfxPropertySetHandle imageHandle;
    OfxStatus stat = OFX::Private::gImageEffectPlaneSuiteV1->clipGetImagePlane(_clipHandle, t, plane, NULL, &imageHandle);
    if(stat == kOfxStatFailed) {
      return NULL; // not an error, fetched images out of range/region, assume black and transparent
    }
    else
      throwSuiteStatusException(stat);
      
    return newImageOrRelease(imageHandle);
  }
    
  Image* Clip::fetchImagePlane(double t, int view, const char* plane, const OfxRectD& bounds)
  {
#  ifndef NDEBUG
    if ( OFX::IsNaN(t) ) {
      throwSuiteStatusException(kOfxStatErrValue);
    }
#  endif
    if (!OFX::Private::gImageEffectPlaneSuiteV2 || !OFX::Private::gImageEffectPlaneSuiteV2->clipGetImagePlane) {
      // without the plane suite V2, view 0 (the only view of a host without views, e.g. OFX 1.4)
      // comes from the V1 suite, which itself falls back to fetchImage() for the colour plane; with
      // the Vegas stereoscopic suite, every view of a source clip's colour plane comes from it (the
      // output clip's comes from the V1 suite or fetchImage()); never return view 0 for another view
      {
#ifdef OFX_EXTENSIONS_VEGAS
        if (std::string(plane) == kFnOfxImagePlaneColour && OFX::Private::gVegasStereoscopicImageSuite &&
            OFX::Private::gVegasStereoscopicImageSuite->clipGetStereoscopicImage) {
          // the output clip's image is the one being rendered (see the overload above)
          if (_clipName == kOfxImageEffectOutputClipName) {
            return fetchImagePlane(t, plane, bounds);
          }
          // every view, view 0 included: on a stereoscopic Vegas host, fetchImage() returns the
          // view being rendered, not view 0
          OfxPropertySetHandle imageHandle;
          OfxRectD region = bounds; // the suite takes a non-const pointer
          OfxStatus stat = OFX::Private::gVegasStereoscopicImageSuite->clipGetStereoscopicImage(_clipHandle, t, view, &region, &imageHandle);
          if (stat == kOfxStatFailed) {
            return NULL; // not an error, fetched images out of range/region, assume black and transparent
          }
          throwSuiteStatusException(stat);
          return newImageOrRelease(imageHandle);
        }
#endif
      }
      if (view != 0) {
#ifdef OFX_EXTENSIONS_VEGAS
        throwHostMissingSuiteException(kFnOfxImageEffectPlaneSuite "V2 & " kOfxVegasStereoscopicImageEffectSuite);
#else
        throwHostMissingSuiteException(kFnOfxImageEffectPlaneSuite"V2");
#endif
      }
      return fetchImagePlane(t, plane, bounds);
    }
    OfxPropertySetHandle imageHandle;

    OfxStatus stat = OFX::Private::gImageEffectPlaneSuiteV2->clipGetImagePlane(_clipHandle, t, view, plane, &bounds, &imageHandle);
    if(stat == kOfxStatFailed) {
      return NULL; // not an error, fetched images out of range/region, assume black and transparent
    }
    else
      throwSuiteStatusException(stat);

    return newImageOrRelease(imageHandle);
  }
    
  Image* Clip::fetchImagePlane(double t, const char* plane, const OfxRectD& bounds)
  {
#  ifndef NDEBUG
    if ( OFX::IsNaN(t) ) {
      throwSuiteStatusException(kOfxStatErrValue);
    }
#  endif
    if (!OFX::Private::gImageEffectPlaneSuiteV1 || !OFX::Private::gImageEffectPlaneSuiteV1->clipGetImagePlane) {
      if (std::string(plane) == kFnOfxImagePlaneColour) {
        return fetchImage(t, bounds);
      }
      throwHostMissingSuiteException(kFnOfxImageEffectPlaneSuite"V1");
      return NULL;
    }
    OfxPropertySetHandle imageHandle;

    OfxStatus stat = OFX::Private::gImageEffectPlaneSuiteV1->clipGetImagePlane(_clipHandle, t, plane, &bounds, &imageHandle);
    if(stat == kOfxStatFailed) {
      return NULL; // not an error, fetched images out of range/region, assume black and transparent
    }
    else
      throwSuiteStatusException(stat);

    return newImageOrRelease(imageHandle);
  }
    
  void Clip::getPlanesPresent(std::vector<std::string>* components) const
  {
    _clipProps.propGetStringN(kFnOfxImageEffectPropComponentsPresent, components, false);
  }
#endif // OFX_EXTENSIONS_NUKE

#if defined(OFX_EXTENSIONS_VEGAS) || defined(OFX_EXTENSIONS_NUKE)
  /** @brief fetch an image */
  Image *Clip::fetchStereoscopicImage(double t, int view)
  {
#  ifndef NDEBUG
    if ( OFX::IsNaN(t) ) {
      throwSuiteStatusException(kOfxStatErrValue);
    }
#  endif
#ifdef OFX_EXTENSIONS_NUKE
    if (OFX::Private::gImageEffectPlaneSuiteV2 && OFX::Private::gImageEffectPlaneSuiteV2->clipGetImagePlane) {
      return fetchImagePlane(t, view, kFnOfxImagePlaneColour);
    }
    else
#endif
#ifdef OFX_EXTENSIONS_VEGAS
    if (OFX::Private::gVegasStereoscopicImageSuite && OFX::Private::gVegasStereoscopicImageSuite->clipGetStereoscopicImage) {
      if (_clipName == kOfxImageEffectOutputClipName) {
        return fetchImage(t); // the image being rendered, as in fetchImagePlane()
      }
      OfxPropertySetHandle imageHandle;
      OfxStatus stat = OFX::Private::gVegasStereoscopicImageSuite->clipGetStereoscopicImage(_clipHandle, t, view, NULL, &imageHandle);
      if (stat == kOfxStatFailed) {
        return NULL; // not an error, fetched images out of range/region, assume black and transparent
      } else {
        throwSuiteStatusException(stat);
      }
      return newImageOrRelease(imageHandle);
    }
    else
#endif
    {
      if (view == 0) {
        return fetchImage(t); // a host without views (e.g. OFX 1.4) has the main view only
      }
#if defined(OFX_EXTENSIONS_VEGAS) && defined(OFX_EXTENSIONS_NUKE)
      throwHostMissingSuiteException(kFnOfxImageEffectPlaneSuite "V2 & " kOfxVegasStereoscopicImageEffectSuite);
#else
#ifdef OFX_EXTENSIONS_VEGAS
      throwHostMissingSuiteException(kOfxVegasStereoscopicImageEffectSuite);
#else
      throwHostMissingSuiteException(kFnOfxImageEffectPlaneSuite"V2");
#endif
#endif
    }
    return NULL;
  }
#endif

#ifdef OFX_SUPPORTS_OPENGLRENDER
  Texture *Clip::loadTexture(double t, BitDepthEnum format, const OfxRectD *region)
  {
#  ifndef NDEBUG
    if ( OFX::IsNaN(t) ) {
      throwSuiteStatusException(kOfxStatErrValue);
    }
#  endif
    if (!gHostDescription.supportsOpenGLRender) {
      throwHostMissingSuiteException("loadTexture");
    }
    OfxPropertySetHandle hTex;
    OfxStatus stat = Private::gOpenGLRenderSuite->clipLoadTexture(_clipHandle, t, format == eBitDepthNone ? NULL : mapBitDepthEnumToStr(format), region, &hTex);
    if (stat != kOfxStatOK) {
      throwSuiteStatusException(stat);
    }
    try {
      return new Texture(hTex);
    } catch (...) {
      // the destructor is not run if the constructor throws: free the texture, as required by the spec
      Private::gOpenGLRenderSuite->clipFreeTexture(hTex);
      throw;
    }
  }
#endif

#ifdef OFX_EXTENSIONS_NUKE
  ////////////////////////////////////////////////////////////////////////////////
  // camera instance

  /** @brief hidden constructor */
  Camera::Camera(ImageEffect *effect, const std::string &name, NukeOfxCameraHandle handle, OfxPropertySetHandle props)
    : _cameraName(name)
    , _cameraProps(props)
    , _cameraHandle(handle)
    , _effect(effect)
  {
    OFX::Validation::validateCameraInstanceProperties(_cameraProps);
  }

#ifdef OFX_EXTENSIONS_NATRON
  /** @brief set the label property */
  void 
    Camera::setLabel(const std::string &label)
  {
    _cameraProps.propSetString(kOfxPropLabel, label, false);
  }

  /** @brief set the label properties */
  void 
    Camera::setLabels(const std::string &label, const std::string &shortLabel, const std::string &longLabel)
  {
    setLabel(label);
    _cameraProps.propSetString(kOfxPropShortLabel, shortLabel, false);
    _cameraProps.propSetString(kOfxPropLongLabel, longLabel, false);
  }

  /** @brief set the secretness of the param, defaults to false */
  void Camera::setIsSecret(bool v)
  {
    _cameraProps.propSetInt(kOfxParamPropSecret, v, false);
  }

  /** @brief set the camera hint */
  void 
    Camera::setHint(const std::string &v)
  {
    _cameraProps.propSetString(kOfxParamPropHint, v, false);
  }

  /** @brief set the camera label and hint */
  void 
    Camera::setLabelAndHint(const std::string &label, const std::string &hint)
  {
    setLabel(label);
    setHint(hint);
  }
#endif

  /** @brief fetch the label */
  void Camera::getLabel(std::string &label) const
  {
    label      = _cameraProps.propGetString(kOfxPropLabel);
  }

  /** @brief fetch the labels */
  void Camera::getLabels(std::string &label, std::string &shortLabel, std::string &longLabel) const
  {
    getLabel(label);
    shortLabel = _cameraProps.propGetString(kOfxPropShortLabel, false);
    longLabel  = _cameraProps.propGetString(kOfxPropLongLabel, false);
  }


  /** @brief is the camera connected */
  bool Camera::isConnected(void) const
  {
    return _cameraProps.propGetInt(kOfxImageClipPropConnected) != 0;
  }

  /** @brief Get an arbitrary camera parameter for a given time and view */
  void Camera::getParameter(const char* paramName, double time, int view, double* baseReturnAddress, int returnSize) const
  {
    OfxStatus stat = OFX::Private::gCameraSuite->cameraGetParameter(_cameraHandle, paramName, time, view, baseReturnAddress, returnSize);
    throwSuiteStatusException(stat);
  }

#endif // OFX_EXTENSIONS_NUKE


  ////////////////////////////////////////////////////////////////////////////////
  /// image effect 

  /** @brief ctor */
  ImageEffect::ImageEffect(OfxImageEffectHandle handle)
    : _effectHandle(handle)
    , _effectProps(NULL)
    , _context(eContextNone)
    , _progressStartSuccess(false)
#ifdef OFX_EXTENSIONS_NATRON
    , _modifierKeysDown(0)
#endif
  {
    // get the property handle
    _effectProps = OFX::Private::fetchEffectProps(handle);

    // Set this as the instance data pointer on the effect handle
    _effectProps.propSetPointer(kOfxPropInstanceData, this);

    // If one of the steps below throws, this object is never constructed (and the destructor,
    // which clears kOfxPropInstanceData, doesn't run): don't leave the host with a dangling
    // instance pointer. kOfxPropInstanceData is set first because the validation checks it.
    try {
      // validate the plugin instance
      OFX::Validation::validatePluginInstanceProperties(_effectProps);

      // fetch the context
      std::string ctxt = _effectProps.propGetString(kOfxImageEffectPropContext);
      _context = mapToContextEnum(ctxt);

      // the param set daddy-oh
      OfxParamSetHandle paramSet;
      OfxStatus stat = OFX::Private::gEffectSuite->getParamSet(handle, &paramSet);
      throwSuiteStatusException(stat);
      setParamSetHandle(paramSet);
    } catch (...) {
      try {
        _effectProps.propSetPointer(kOfxPropInstanceData, 0, false);
      } catch (...) {
        // keep the original exception
      }
      throw;
    }

    const ImageEffectHostDescription &hostDescription = *getImageEffectHostDescription();
    // kOfxImagePropField is always kOfxImageFieldNone on Resolve's images, whatever the clip properties
    const bool hostIsResolve = starts_with(hostDescription.hostName, "DaVinciResolve");
    // Fusion: kOfxImageEffectPropRenderScale is 1/3. in the render inArgs, but 3. on the images
    const bool hostIsFusion = (hostDescription.hostName == "com.eyeonline.Fusion") || (hostDescription.hostName == "com.blackmagicdesign.Fusion");
    // Vegas, and probably VegasMovieStudio, always use renderScale, and do not set it in the image props
    // (<1 in the inArgs of a downscaled render, 1. on the images), see https://github.com/NatronGitHub/openfx-misc/issues/66#issuecomment-562783481
    const bool hostIsVegas = starts_with(hostDescription.hostName, kOfxSonyVegasHostName) ||
                             starts_with(hostDescription.hostName, kOfxVegasProHostName);
    _ignoreImageRenderScale = hostIsFusion || hostIsVegas;
    _ignoreImageField = hostIsResolve;
  }

  /** @brief dtor */
  ImageEffect::~ImageEffect()
  {
    // clobber the instance data property on the effect handle
    try {
      _effectProps.propSetPointer(kOfxPropInstanceData, 0, false);
    } catch (const OFX::Exception::Suite&) {
      // ignore
    }

    // delete any clip instances we may have constructed
    std::map<std::string, Clip *>::iterator iter;
    for(iter = _fetchedClips.begin(); iter != _fetchedClips.end(); ++iter) {
      if(iter->second) {
        delete iter->second;
        iter->second = NULL;
      }
    }

#ifdef OFX_EXTENSIONS_NUKE
    // and the camera instances (fetchCamera())
    std::map<std::string, Camera *>::iterator camIter;
    for(camIter = _fetchedCameras.begin(); camIter != _fetchedCameras.end(); ++camIter) {
      delete camIter->second;
      camIter->second = NULL;
    }
#endif
  }

  /** @brief the context this effect was instantiate in */
  ContextEnum ImageEffect::getContext(void) const
  {
    return _context;
  }

#ifdef OFX_EXTENSIONS_VEGAS
  /** @brief the Vegas context this effect exists in */
  VegasContextEnum ImageEffect::getVegasContext(void) const
  {
    // fetch the context
    std::string ctxt = _effectProps.propGetString(kOfxImageEffectPropVegasContext, false);
    return mapToVegasContextEnum(ctxt);
  }
#endif

#ifdef OFX_EXTENSIONS_NATRON
  OfxRectD ImageEffect::getSelectionRectangle() const
  {
    OfxRectD bounds = { 0., 0., 0., 0. };
    _effectProps.propGetDoubleN(kNatronOfxImageEffectSelectionRectangle, &bounds.x1, 4, false);
    return bounds;
  }

  // Keyboard modifiers (extension 13 of ofxNatron.h). Main thread only, like the interact
  // actions and kOfxActionInstanceChanged that update them, so no locking.
  namespace {
    // the modifier key symbols, by kNatronOfxKeyModifier* bit (index 0: left, 1: right)
    struct ModifierKeys {
      int modifier;
      int keySym[2];
    };
    const ModifierKeys gModifierKeys[] = {
      { kNatronOfxKeyModifierShift,   { kOfxKey_Shift_L,   kOfxKey_Shift_R } },
      { kNatronOfxKeyModifierControl, { kOfxKey_Control_L, kOfxKey_Control_R } },
      { kNatronOfxKeyModifierAlt,     { kOfxKey_Alt_L,     kOfxKey_Alt_R } },
      { kNatronOfxKeyModifierMeta,    { kOfxKey_Meta_L,    kOfxKey_Meta_R } },
    };
    const int gNModifierKeys = (int)(sizeof(gModifierKeys) / sizeof(gModifierKeys[0]));
  }

  int ImageEffect::getKeyModifiers() const
  {
    int modifiers = 0;
    for (int i = 0; i < gNModifierKeys; ++i) {
      if ( _modifierKeysDown & (3 << (2 * i)) ) {
        modifiers |= gModifierKeys[i].modifier;
      }
    }
    return modifiers;
  }

  bool ImageEffect::updateKeyModifiers(const std::string &action, const PropertySet &props)
  {
    int modifiers = 0;
    if ( Private::fetchKeyModifiers(props, &modifiers) ) {
      // the state given by the host. Keep the keys that are down consistent with it, so that
      // tracking (if a later action doesn't carry the property) starts from it. The side of a
      // modifier that the host reports is unknown, so it is recorded as the left key: on a host
      // that passes the property in some actions but not in others, a later key up of the right
      // key without the property doesn't clear that modifier (the next action with the property,
      // or a kOfxInteractActionLoseFocus, does). That is acceptable for such mixed hosts.
      for (int i = 0; i < gNModifierKeys; ++i) {
        const int sides = 3 << (2 * i);
        if ( !(modifiers & gModifierKeys[i].modifier) ) {
          _modifierKeysDown &= ~sides;
        } else if ( !(_modifierKeysDown & sides) ) {
          _modifierKeysDown |= 1 << (2 * i); // the side is unknown: say left
        }
      }
      return true;
    }
    if (action == kOfxInteractActionLoseFocus) {
      // the key up events of the keys released after this are not sent to the interact
      _modifierKeysDown = 0;
    } else if (action == kOfxInteractActionKeyDown ||
               action == kOfxInteractActionKeyRepeat ||
               action == kOfxInteractActionKeyUp) {
      const bool down = (action != kOfxInteractActionKeyUp);
      const int keySym = props.propGetInt(kOfxPropKeySym, 0, false);
      for (int i = 0; i < gNModifierKeys; ++i) {
        for (int side = 0; side < 2; ++side) {
          if (keySym == gModifierKeys[i].keySym[side]) {
            const int bit = 1 << (2 * i + side);
            if (down) {
              _modifierKeysDown |= bit;
            } else {
              _modifierKeysDown &= ~bit;
            }
          }
        }
      }
    }
    return false;
  }

  namespace Private {
    bool updateKeyModifiers(ImageEffect &effect, const std::string &action, const PropertySet &props)
    {
      return effect.updateKeyModifiers(action, props);
    }

    bool fetchKeyModifiers(const PropertySet &props, int *modifiers)
    {
      // propGetInt directly: PropertySet logs an error for a missing property, which is normal here
      if ( !props.propSetHandle() || !gPropSuite ) {
        return false;
      }
      int value = 0;
      bool found = false;
#ifdef kOfxInteractPropKeyModifiers
      // OFX 1.6: same bits as the Natron extension
      found = gPropSuite->propGetInt(props.propSetHandle(), kOfxInteractPropKeyModifiers, 0, &value) == kOfxStatOK;
#endif
      if (!found) {
        found = gPropSuite->propGetInt(props.propSetHandle(), kNatronOfxInteractPropKeyModifiers, 0, &value) == kOfxStatOK;
      }
      if (!found) {
        return false;
      }
      *modifiers = value & (kNatronOfxKeyModifierShift | kNatronOfxKeyModifierControl |
                            kNatronOfxKeyModifierAlt | kNatronOfxKeyModifierMeta);
      return true;
    }
  }
#endif

  /** @brief size of the project */
  ////////////////////////////////////////////////////////////////////////////////
  // OFX 1.5 colour management (ofxColour.h)

  static const char *mapColourManagementStyleEnumToStr(ColourManagementStyleEnum v)
  {
    switch (v) {
    case eColourManagementStyleBasic: return kOfxImageEffectColourManagementBasic;
    case eColourManagementStyleCore: return kOfxImageEffectColourManagementCore;
    case eColourManagementStyleFull: return kOfxImageEffectColourManagementFull;
    case eColourManagementStyleOCIO: return kOfxImageEffectColourManagementOCIO;
    case eColourManagementStyleNone:
    default: return kOfxImageEffectColourManagementNone;
    }
  }

  static ColourManagementStyleEnum mapStrToColourManagementStyleEnum(const std::string &s)
  {
    if (s == kOfxImageEffectColourManagementBasic) return eColourManagementStyleBasic;
    if (s == kOfxImageEffectColourManagementCore) return eColourManagementStyleCore;
    if (s == kOfxImageEffectColourManagementFull) return eColourManagementStyleFull;
    if (s == kOfxImageEffectColourManagementOCIO) return eColourManagementStyleOCIO;
    return eColourManagementStyleNone; // absent, empty or unknown
  }

  bool ImageEffectDescriptor::setColourManagementStyle(ColourManagementStyleEnum v)
  {
    return OFX::Private::propSetStringIfSupported(_effectProps, kOfxImageEffectPropColourManagementStyle, mapColourManagementStyleEnumToStr(v));
  }

  bool ImageEffectDescriptor::setColourManagementAvailableConfigs(const std::vector<std::string> &configs)
  {
    for (std::size_t i = 0; i < configs.size(); ++i) {
      if (!OFX::Private::propSetStringIfSupported(_effectProps, kOfxImageEffectPropColourManagementAvailableConfigs, configs[i], (int)i)) {
        return false;
      }
    }
    return true;
  }

  std::string Clip::getColourspace(void) const
  {
    return _clipProps.propGetString(kOfxImageClipPropColourspace, false);
  }

  std::string Clip::getResolvedColourspace(void) const
  {
    const std::string cs = getColourspace();
    return _effect ? _effect->resolveColourspace(cs) : cs;
  }

  static const char kOfxColourspaceCrossReferencePrefix[] = "OfxColourspace_";

  std::string ImageEffect::resolveColourspace(const std::string &colourspace) const
  {
    const std::size_t prefixLen = sizeof(kOfxColourspaceCrossReferencePrefix) - 1;
    std::string cs = colourspace;
    std::set<std::string> visited; // cycle protection
    while (cs.compare(0, prefixLen, kOfxColourspaceCrossReferencePrefix) == 0) {
      const std::string clipName = cs.substr(prefixLen);
      if (!visited.insert(clipName).second) {
        return std::string(); // cycle
      }
      OfxImageClipHandle clipHandle = 0;
      OfxPropertySetHandle clipProps = 0;
      if (!OFX::Private::gEffectSuite ||
          OFX::Private::gEffectSuite->clipGetHandle(_effectHandle, clipName.c_str(), &clipHandle, &clipProps) != kOfxStatOK ||
          !clipProps) {
        return std::string(); // reference to an unknown clip
      }
      cs = PropertySet(clipProps).propGetString(kOfxImageClipPropColourspace, false);
    }
    return cs;
  }

  ColourManagementStyleEnum ImageEffect::getColourManagementStyle() const
  {
    return mapStrToColourManagementStyleEnum(_effectProps.propGetString(kOfxImageEffectPropColourManagementStyle, false));
  }

  std::string ImageEffect::getColourManagementConfig() const
  {
    return _effectProps.propGetString(kOfxImageEffectPropColourManagementConfig, false);
  }

  std::string ImageEffect::getOCIOConfig() const
  {
    return _effectProps.propGetString(kOfxImageEffectPropOCIOConfig, false);
  }

  std::string ImageEffect::getDisplayColourspace() const
  {
    return _effectProps.propGetString(kOfxImageEffectPropDisplayColourspace, false);
  }

  std::string ImageEffect::getOCIODisplay() const
  {
    return _effectProps.propGetString(kOfxImageEffectPropOCIODisplay, false);
  }

  std::string ImageEffect::getOCIOView() const
  {
    return _effectProps.propGetString(kOfxImageEffectPropOCIOView, false);
  }

  bool ImageEffect::getOutputColourspace(const GetOutputColourspaceArguments &/*args*/, std::string &/*colourspace*/)
  {
    // by default, do the default (the colourspace of the first input clip)
    return false;
  }

  bool ClipPreferencesSetter::setPreferredColourspaces(Clip &clip, const std::vector<std::string> &colourspaces)
  {
    const std::string propName = std::string(kOfxImageClipPropPreferredColourspaces) + "_" + clip.name();
    for (std::size_t i = 0; i < colourspaces.size(); ++i) {
      if (!OFX::Private::propSetStringIfSupported(outArgs_, propName.c_str(), colourspaces[i], (int)i)) {
        return false;
      }
    }
    if (!colourspaces.empty()) {
      doneSomething_ = true;
    }
    return true;
  }

  OfxPointD ImageEffect::getProjectSize(void) const
  {
    OfxPointD v = {0., 0.};
    _effectProps.propGetDoubleN(kOfxImageEffectPropProjectSize, &v.x, 2);
    return v;
  }

  /** @brief origin of the project */
  OfxPointD ImageEffect::getProjectOffset(void) const
  {
    OfxPointD v = {0., 0.};
    _effectProps.propGetDoubleN(kOfxImageEffectPropProjectOffset, &v.x, 2);
    return v;
  }

  /** @brief extent of the project */
  OfxPointD ImageEffect::getProjectExtent(void) const
  {
    OfxPointD v = {0., 0.};
    _effectProps.propGetDoubleN(kOfxImageEffectPropProjectExtent, &v.x, 2);
    return v;
  }

  /** @brief pixel aspect ratio of the project */
  double ImageEffect::getProjectPixelAspectRatio(void) const
  {
    return _effectProps.propGetDouble(kOfxImageEffectPropProjectPixelAspectRatio, 0);
  }

  /** @brief how long does the effect last */
  double ImageEffect::getEffectDuration(void) const
  {
    return _effectProps.propGetDouble(kOfxImageEffectInstancePropEffectDuration, 0);
  }

  /** @brief the frame rate of the project */
  double ImageEffect::getFrameRate(void) const
  {
    return _effectProps.propGetDouble(kOfxImageEffectPropFrameRate, 0);
  }

  /** @brief is the instance currently being interacted with */
  bool ImageEffect::isInteractive(void) const
  {
    return _effectProps.propGetInt(kOfxPropIsInteractive) != 0;
  }

  /** @brief set whether the instance needs to be rendered sequentially */
  void ImageEffect::setSequentialRender(SequentialRenderEnum v)
  {
    // as on the descriptor: missing on the effect descriptor in Resolve and Nuke (openfx-misc's
    // README-hosts.txt), and on the host descriptor before OFX 1.2. "Default - 0"
    OFX::Private::propSetIntOr(_effectProps, kOfxImageEffectInstancePropSequentialRender, int(v), 0);
  }

  /** @brief the value set by setSequentialRender() */
  SequentialRenderEnum ImageEffect::getSequentialRender(void) const
  {
    return mapToSequentialRenderEnum(OFX::Private::propGetIntOr(_effectProps, kOfxImageEffectInstancePropSequentialRender, 0));
  }

  /** @brief Does the plugin support image tiling ? Can only be called from changedParam or changedClip. */
  void ImageEffect::setSupportsTiles(bool v)
  {
    _effectProps.propSetInt(kOfxImageEffectPropSupportsTiles, int(v), false); // read/write from OFX 1.4
  }

  /** @brief Have we informed the host we support image tiling ? */
  bool ImageEffect::getSupportsTiles(void) const
  {
    return OFX::Private::propGetIntOr(_effectProps, kOfxImageEffectPropSupportsTiles, 1) != 0; // "Default - to 1 for a plugin"
  }

#ifdef OFX_EXTENSIONS_NATRON
  void
  ImageEffect::setCanDistort(bool v)
  {
    _effectProps.propSetInt(kOfxImageEffectPropCanDistort, int(v), false);
  }

  bool
  ImageEffect::getCanDistort() const
  {
    return _effectProps.propGetInt(kOfxImageEffectPropCanDistort, false) != 0;
  }

  void ImageEffect::getExtraneousPlanesCreated(std::vector<std::string>* planes) const
  {
      _effectProps.propGetStringN(kNatronOfxExtraCreatedPlanes, planes, false);
  }
#endif

#ifdef OFX_EXTENSIONS_NUKE
  void
  ImageEffect::setCanTransform(bool v)
  {
    _effectProps.propSetInt(kFnOfxImageEffectCanTransform, int(v), false);
  }
  
  bool
  ImageEffect::getCanTransform() const
  {
    return _effectProps.propGetInt(kFnOfxImageEffectCanTransform, false) != 0;
  }
#endif

  /** @brief Does this instance support Metal texture render (not in OFX 1.5.1) */
  void ImageEffect::setSupportsMetalTextureRender(bool v)
  {
    // host may not know this property: don't throw
    _effectProps.propSetString(kOfxImageEffectPropMetalTextureSupported, (v ? "true" : "false"), false);
  }

  /** @brief Can this instance render on the CPU (OFX 1.5.1) */
  void ImageEffect::setSupportsCPURender(bool v)
  {
    // host may not know this property: don't throw
    _effectProps.propSetString(kOfxImageEffectPropCPURenderSupported, (v ? "true" : "false"), false);
  }

#ifdef OFX_SUPPORTS_OPENGLRENDER
  /** @brief Does the plugin support OpenGL accelerated rendering (but is also capable of CPU rendering) ? Can only be called from changedParam or changedClip (OFX 1.4). */
  void ImageEffect::setSupportsOpenGLRender(bool v) {
    if (gHostDescription.supportsOpenGLRender) {
      _effectProps.propSetString(kOfxImageEffectPropOpenGLRenderSupported, (v ? "true" : "false"), false); // read/write from OFX 1.4
    }
  }

  /** @brief Does the plugin require OpenGL accelerated rendering ? Can only be called from changedParam or changedClip. */
  void ImageEffect::setNeedsOpenGLRender(bool v) {
    if (gHostDescription.supportsOpenGLRender) {
      _effectProps.propSetString(kOfxImageEffectPropOpenGLRenderSupported, (v ? "needed" : "false"), false); // read/write from OFX 1.4
    }
  }
#endif
    

  /** @brief notify host that the internal data structures need syncing back to parameters for persistence and so on.  This is reset by the host after calling SyncPrivateData. */
  void ImageEffect::setParamSetNeedsSyncing()
  {
    _effectProps.propSetInt(kOfxPropParamSetNeedsSyncing, 1, false); // introduced in OFX 1.2
  }

  OFX::Message::MessageReplyEnum ImageEffect::sendMessage(OFX::Message::MessageTypeEnum type, const std::string& id, const std::string& msg, bool throwIfMissing)
  {   
    if (!OFX::Private::gMessageSuite || !OFX::Private::gMessageSuite->message) {
      if (throwIfMissing) {
        OFX::Log::error(true, "OfxMessageSuiteV1::message() not available, could not send message \"%s\"/\"%s\"", id.c_str(), msg.c_str());
        throwHostMissingSuiteException("message");
      } else {
        OFX::Log::warning(true, "OfxMessageSuiteV1::message() not available, could not send message \"%s\"/\"%s\"", id.c_str(), msg.c_str());
      }
      return OFX::Message::eMessageReplyFailed;
    }
    // the message suite's last argument is a printf format: the message is passed as a "%s"
    // argument, so that a '%' in it (a file name, an error text) is shown as is
    OfxStatus stat = OFX::Private::gMessageSuite->message(_effectHandle, mapMessageTypeEnumToStr(type), id.c_str(), "%s", msg.c_str());
    return mapToMessageReplyEnum(stat);
  }

  OFX::Message::MessageReplyEnum ImageEffect::setPersistentMessage(OFX::Message::MessageTypeEnum type, const std::string& id, const std::string& msg, bool throwIfMissing)
  {   
    if (!OFX::Private::gMessageSuiteV2 || !OFX::Private::gMessageSuiteV2->setPersistentMessage) {
      if (throwIfMissing) {
        OFX::Log::error(true, "OfxMessageSuiteV2::setPersistentMessage() not available, could not set message \"%s\"/\"%s\"", id.c_str(), msg.c_str());
        throwHostMissingSuiteException("setPersistentMessage");
      } else {
        OFX::Log::warning(true, "OfxMessageSuiteV2::setPersistentMessage() not available, could not set message \"%s\"/\"%s\"", id.c_str(), msg.c_str());
      }
      return OFX::Message::eMessageReplyFailed;
    }
    // (a printf format, as for sendMessage)
    OfxStatus stat = OFX::Private::gMessageSuiteV2->setPersistentMessage(_effectHandle, mapMessageTypeEnumToStr(type), id.c_str(), "%s", msg.c_str());
    if (stat != kOfxStatOK) {
      // a host may refuse it (DaVinci Resolve and Fusion 2026: https://github.com/creativevideotips/cvt-ltx-alpha-gen,
      // src/ofx/src/plugin.cpp): not an error of the plug-in's action
      OFX::Log::warning(true, "OfxMessageSuiteV2::setPersistentMessage() refused the message \"%s\"/\"%s\" (%s)",
                        id.c_str(), msg.c_str(), OFX::mapStatusToString(stat));
      return OFX::Message::eMessageReplyFailed;
    }
    return OFX::Message::eMessageReplyOK;
  }

  OFX::Message::MessageReplyEnum ImageEffect::clearPersistentMessage(bool throwIfMissing)
  {
    // If there is no setPersistentMessage, clearPersistentMessage has no reason to exist.
    // (fixes crash on Resolve)
    if (!OFX::Private::gMessageSuiteV2 || !OFX::Private::gMessageSuiteV2->setPersistentMessage || !OFX::Private::gMessageSuiteV2->clearPersistentMessage) {
      if (throwIfMissing) {
        OFX::Log::error(true, "OfxMessageSuiteV2::clearPersistentMessage() not available");
        throwHostMissingSuiteException("clearPersistentMessage");
      } else {
        OFX::Log::warning(true, "OfxMessageSuiteV2::clearPersistentMessage() not available");
      }
      return OFX::Message::eMessageReplyFailed;
    }
    OfxStatus stat = OFX::Private::gMessageSuiteV2->clearPersistentMessage(_effectHandle);
    if (stat != kOfxStatOK) {
      // refused by DaVinci Resolve and Fusion 2026 (https://github.com/creativevideotips/cvt-ltx-alpha-gen,
      // src/ofx/src/plugin.cpp)
      OFX::Log::warning(true, "OfxMessageSuiteV2::clearPersistentMessage() refused (%s)", OFX::mapStatusToString(stat));
      return OFX::Message::eMessageReplyFailed;
    }
    return OFX::Message::eMessageReplyOK;
  }

#ifdef OFX_SUPPORTS_DIALOG
  void ImageEffect::requestDialog(OfxPropertySetHandle inArgs, void *instanceData)
  {
    if(!(OFX::Private::gDialogSuiteV1 && OFX::Private::gDialogSuiteV1->requestDialog) &&
       !(OFX::Private::gDialogSuiteV2 && OFX::Private::gDialogSuiteV2->requestDialog)){ throwHostMissingSuiteException("requestDialog"); }
    OfxStatus stat;
    if (OFX::Private::gDialogSuiteV2) {
      stat = OFX::Private::gDialogSuiteV2->requestDialog(_effectHandle, inArgs, instanceData);
    } else {
      stat = OFX::Private::gDialogSuiteV1->requestDialog(instanceData);
    }
    throwSuiteStatusException(stat);
  }

  void ImageEffect::notifyRedrawPending(OfxPropertySetHandle inArgs)
  {
    if(!(OFX::Private::gDialogSuiteV1 && OFX::Private::gDialogSuiteV1->notifyRedrawPending) &&
       !(OFX::Private::gDialogSuiteV2 && OFX::Private::gDialogSuiteV2->notifyRedrawPending))
      { throwHostMissingSuiteException("notifyRedrawPending"); }
    OfxStatus stat;
    if (OFX::Private::gDialogSuiteV2) {
      stat = OFX::Private::gDialogSuiteV2->notifyRedrawPending(_effectHandle, inArgs);
    } else {
      stat = OFX::Private::gDialogSuiteV1->notifyRedrawPending();
    }
    throwSuiteStatusException(stat);
  }
#endif

  /** @brief Fetch the named clip from this instance */
  Clip *ImageEffect::fetchClip(const std::string &name)
  {
    // do we have the clip already
    std::map<std::string, Clip *>::const_iterator search;
    search = _fetchedClips.find(name);
    if(search != _fetchedClips.end())
      return search->second;

    // fetch the property set handle of the effect
    OfxImageClipHandle clipHandle = 0;
    OfxPropertySetHandle propHandle = 0;
    OfxStatus stat = OFX::Private::gEffectSuite->clipGetHandle(_effectHandle, name.c_str(), &clipHandle, &propHandle);
    throwSuiteStatusException(stat);

    // and make one
    Clip *newClip = new Clip(this, name, clipHandle, propHandle);

    // add it in
    std::map<std::string, Clip *>::iterator it = _fetchedClips.find(name);
    if (it != _fetchedClips.end()) {
      delete it->second;
      it->second = newClip;
    } else {
      _fetchedClips[name] = newClip;
    }

    // return it
    return newClip;
  }

#ifdef OFX_EXTENSIONS_NUKE
  /** @brief Fetch the named camera from this instance */
  Camera* ImageEffect::fetchCamera(const std::string& name)
  {
    if (!OFX::Private::gCameraSuite) {
      throwHostMissingSuiteException(kNukeOfxCameraSuite);
    }
    // do we have the camera already
    std::map<std::string, Camera *>::const_iterator search;
    search = _fetchedCameras.find(name);
    if(search != _fetchedCameras.end())
      return search->second;

    // fetch the property set handle of the effect
    NukeOfxCameraHandle cameraHandle = 0;
    OfxPropertySetHandle propHandle = 0;
    OfxStatus stat = OFX::Private::gCameraSuite->cameraGetHandle(_effectHandle, name.c_str(), &cameraHandle, &propHandle);
    throwSuiteStatusException(stat);

    // and make one
    Camera *newCamera = new Camera(this, name, cameraHandle, propHandle);

    // add it in
    std::map<std::string, Camera *>::iterator it = _fetchedCameras.find(name);
    if (it != _fetchedCameras.end()) {
      delete it->second;
      it->second = newCamera;
    } else {
      _fetchedCameras[name] = newCamera;
    }

    // return it
    return newCamera;
  }
#endif

  /** @brief does the host want us to abort rendering? */
  bool ImageEffect::abort(void) const
  {
    return OFX::Private::gEffectSuite->abort(_effectHandle) != 0;
  }

  /** @brief adds a new interact to the set of interacts open on this effect */
  void ImageEffect::addOverlayInteract(OverlayInteract *interact)
  {
    // do we have it already ?
    std::list<OverlayInteract *>::iterator i;
    i = std::find(_overlayInteracts.begin(), _overlayInteracts.end(), interact);

    // we don't, put it in there
    if(i == _overlayInteracts.end()) {
      // we have a new one to add in here
      _overlayInteracts.push_back(interact);
    }
  }

  /** @brief removes an interact to the set of interacts open on this effect */
  void ImageEffect::removeOverlayInteract(OverlayInteract *interact)
  {
    // find it
    std::list<OverlayInteract *>::iterator i;
    i = std::find(_overlayInteracts.begin(), _overlayInteracts.end(), interact);

    // and remove it
    if(i != _overlayInteracts.end()) {
      _overlayInteracts.erase(i);
    }
  }

#ifdef OFX_SUPPORTS_OPENGLRENDER
    bool ImageEffect::flushOpenGLResources(void)
    {
      if (!gHostDescription.supportsOpenGLRender) {
        return false;
      }
      return Private::gOpenGLRenderSuite->flushResources() == kOfxStatOK;
    }
#endif

  ////////////////////////////////////////////////////////////////////////////////
  // below are the default members for the base image effect


  /** @brief client is identity function, returns the clip and time for the identity function 
  */
  bool ImageEffect::isIdentity(const IsIdentityArguments &/*args*/, Clip * &/*identityClip*/, double &/*identityTime*/
#ifdef OFX_EXTENSIONS_NUKE
                               , int& /*view*/
                               , std::string& /*plane*/
#endif
  )
  {
    return false; // by default, we are not an identity operation
  }

  /** @brief The get RoD action */
  bool ImageEffect::getRegionOfDefinition(const RegionOfDefinitionArguments &/*args*/, OfxRectD &/*rod*/)
  {
    return false; // by default, we are not setting the RoD
  }

  /** @brief the get RoI action */
  void ImageEffect::getRegionsOfInterest(const RegionsOfInterestArguments &/*args*/, RegionOfInterestSetter &/*rois*/)
  {
    // fa niente
  }

  /** @brief the get frames needed action */
  void ImageEffect::getFramesNeeded(const FramesNeededArguments &/*args*/, FramesNeededSetter &/*frames*/)
  {
    // fa niente
  }

  /** @brief client begin sequence render function */
  void ImageEffect::beginSequenceRender(const BeginSequenceRenderArguments &/*args*/)
  {
    // fa niente
  }

  /** @brief client end sequence render function, this is one of the few that must be set */
  void ImageEffect::endSequenceRender(const EndSequenceRenderArguments &/*args*/)
  {
    // fa niente
  }

  /** @brief The purge caches action, a request for an instance to free up as much memory as possible in low memory situations */
  void ImageEffect::purgeCaches(void)
  {
    // fa niente
  }

  /** @brief The sync private data action, called when the effect needs to sync any private data to persistent parameters */
  void ImageEffect::syncPrivateData(void)
  {
    // fa niente
  }

  /** @brief get the clip preferences */
  void ImageEffect::getClipPreferences(ClipPreferencesSetter &/*clipPreferences*/)
  {
    // fa niente
  }

  static bool isChromaticComponent(const std::string &str)
  {
    if(str == kOfxImageComponentRGBA)
      return true;
    if(str == kOfxImageComponentRGB)
      return true;
    if(str == kOfxImageComponentAlpha)
      return true;
#ifdef OFX_EXTENSIONS_NATRON
    if(str == kNatronOfxImageComponentXY)
      return true;
#endif
    return false;
  }

  static const std::string &findMostChromaticComponents(const std::string &a, const std::string &b)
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

  static void getSupportedComponents(const PropertySet& props, std::set<std::string>* supportedComponents)
  {
    int nDims = props.propGetDimension(kOfxImageEffectPropSupportedComponents);
    for (int i = 0; i < nDims; ++i) {
      supportedComponents->insert(props.propGetString(kOfxImageEffectPropSupportedComponents, i));
    }
  }

  static bool isSupportedComponent(const std::set<std::string>& supportedComponents, const std::string& p) {
    return supportedComponents.find(p) != supportedComponents.end();
  }

  static void getSupportedPixelDepths(const PropertySet& props, std::set<std::string>* supportedPixelDepths)
  {
    int nDims = props.propGetDimension(kOfxImageEffectPropSupportedPixelDepths);
    for (int i = 0; i < nDims; ++i) {
      supportedPixelDepths->insert(props.propGetString(kOfxImageEffectPropSupportedPixelDepths, i));
    }
  }

  static bool isSupportedPixelDepth(const std::set<std::string>& supportedPixelDepths, const std::string& p) {
    return supportedPixelDepths.find(p) != supportedPixelDepths.end();
  }

  static const std::string& findBestSupportedComponent(const  std::set<std::string>& supportedComponents, const std::string &s)
  {
    static const std::string none(kOfxImageComponentNone);
    static const std::string rgba(kOfxImageComponentRGBA);
    static const std::string rgb(kOfxImageComponentRGB);
    static const std::string alpha(kOfxImageComponentAlpha);
#ifdef OFX_EXTENSIONS_NATRON
    static const std::string xy(kNatronOfxImageComponentXY);
#endif
    /// is it there
    if(isSupportedComponent(supportedComponents, s))
      return s;

#ifdef OFX_EXTENSIONS_NATRON
    if (s == xy) {
      if (isSupportedComponent(supportedComponents, rgb)) {
        return rgb;
      } else if (isSupportedComponent(supportedComponents, rgba)) {
        return rgba;
      } else if (isSupportedComponent(supportedComponents, alpha)) {
        return alpha;
      }
    }
#endif

    /// were we fed some custom non chromatic component by getUnmappedComponents? Return it.
    /// we should never be here mind, so a bit weird
    if(!isChromaticComponent(s))
      return s;

    /// Means we have RGBA or Alpha being passed in and the clip
    /// only supports the other one, so return that
    if(s == rgba) {
      if(isSupportedComponent(supportedComponents, rgb))
        return rgb;
      if(isSupportedComponent(supportedComponents, alpha))
        return alpha;
    } else if(s == alpha) {
      if(isSupportedComponent(supportedComponents, rgba))
        return rgba;
      if(isSupportedComponent(supportedComponents, rgb))
        return rgb;
    }

    /// wierd, must be some custom bit , if only one, choose that, otherwise no idea
    /// how to map, you need to derive to do so.
    return none;
  }

  /// rank of a bit depth, from shallowest to deepest (-1 if unknown)
  static int BitDepthRank(const std::string &s)
  {
    if (s == kOfxBitDepthNone) return 0;
    if (s == kOfxBitDepthByte) return 1;
    if (s == kOfxBitDepthShort) return 2;
    if (s == kOfxBitDepthHalf) return 3;
    if (s == kOfxBitDepthFloat) return 4;
    return -1;
  }

  /// get me deepest bit depth (same as OFX::FindDeepestBitDepth in HostSupport)
  static std::string FindDeepestBitDepth(const std::string &s1, const std::string &s2)
  {
    const int r1 = BitDepthRank(s1);
    const int r2 = BitDepthRank(s2);
    if (r1 <= 0) {
      return s2; // none or unknown
    }
    if (r2 < 0) {
      return s1;
    }
    // Byte < Short < Half < Float
    return (r2 > r1) ? s2 : s1;
  }

  static const std::string& findBestSupportedPixelDepth(const std::set<std::string>& supportedPixelDepths, const std::string &depth)
  {
    static const std::string none(kOfxBitDepthNone);
    static const std::string bytes(kOfxBitDepthByte);
    static const std::string shorts(kOfxBitDepthShort);
    static const std::string halfs(kOfxBitDepthHalf);
    static const std::string floats(kOfxBitDepthFloat);

    if(depth == none)
      return none;

    if(isSupportedPixelDepth(supportedPixelDepths, depth))
      return depth;

    if(depth == floats) {
      if(isSupportedPixelDepth(supportedPixelDepths, halfs))
        return halfs;
      if(isSupportedPixelDepth(supportedPixelDepths, shorts))
        return shorts;
      if(isSupportedPixelDepth(supportedPixelDepths, bytes))
        return bytes;
    }

    if(depth == halfs) {
      if(isSupportedPixelDepth(supportedPixelDepths, floats))
        return floats;
      if(isSupportedPixelDepth(supportedPixelDepths, shorts))
        return shorts;
      if(isSupportedPixelDepth(supportedPixelDepths, bytes))
        return bytes;
    }

    if(depth == shorts) {
      if(isSupportedPixelDepth(supportedPixelDepths, floats))
        return floats;
      if(isSupportedPixelDepth(supportedPixelDepths, halfs))
        return halfs;
      if(isSupportedPixelDepth(supportedPixelDepths, bytes))
        return bytes;
    }

    if(depth == bytes) {
      if(isSupportedPixelDepth(supportedPixelDepths, shorts))
        return shorts;
      if(isSupportedPixelDepth(supportedPixelDepths, halfs))
        return halfs;
      if(isSupportedPixelDepth(supportedPixelDepths, floats))
        return floats;
    }

    return none;
  }

  PixelComponentEnum ImageEffect::getDefaultOutputClipComponents()
  {
    bool hasSetComps = false;
    std::string mostComponents  = kOfxImageComponentNone;
    std::string maskComponents  = kOfxImageComponentNone; // the masks' most chromatic (see below)

    Clip* outputClip = 0;
    for (std::map<std::string, Clip *>::const_iterator it = _fetchedClips.begin(); it != _fetchedClips.end(); ++it) {
      Clip *clip = it->second;

      if(clip->getName() == kOfxImageEffectOutputClipName) {
        outputClip = clip;
      } else {
        bool connected = clip->isConnected();

        if(connected) {
          std::string rawComp  = it->second->getUnmappedPixelComponentsProperty();
          std::set<std::string> supportedComponents;
          getSupportedComponents(clip->getPropertySet(), &supportedComponents);
          rawComp = findBestSupportedComponent(supportedComponents, rawComp); // turn that into a comp the plugin expects on that clip

          if(isChromaticComponent(rawComp)) {
            //Update deepest bitdepth and most components only if the infos are relevant, i.e: only if the clip is connected
            hasSetComps = true;
            // a mask ("will only ever have single channel alpha images fetched from it",
            // kOfxImageClipPropIsMask) stays out of the union, whatever the clips' order: an RGB
            // Source with a mask keeps an RGB default (Alpha and RGB would make RGBA), as
            // HostSupport and https://github.com/NatronGitHub/Natron/pull/2529 do
            if (clip->getPropertySet().propGetInt(kOfxImageClipPropIsMask, false) != 0) {
              maskComponents = findMostChromaticComponents(maskComponents, rawComp);
            } else {
              bool mostIsAlpha = (mostComponents == kOfxImageComponentAlpha);
              bool rawIsAlpha = (rawComp == kOfxImageComponentAlpha);
              if (mostIsAlpha != rawIsAlpha && mostComponents != kOfxImageComponentNone) {
                // one is alpha, the other is anything else than just alpha: the union is RGBA
                mostComponents = kOfxImageComponentRGBA;
              }
              mostComponents  = findMostChromaticComponents(mostComponents, rawComp);
            }
          }
        }
      }
    }
    // the masks only count as the most chromatic, after the union: with only masks connected,
    // Alpha ("otherwise A if the effect has any inputs", ofxClipPreferences.rst)
    mostComponents = findMostChromaticComponents(mostComponents, maskComponents);
    if (!outputClip) {
      return mapStrToPixelComponentEnum(mostComponents);
    }
    if (!hasSetComps) {
      mostComponents = kOfxImageComponentRGBA;
    }

    // "Optional input clips can always have their component types remapped"
    // http://openfx.sourceforge.net/Documentation/1.3/ofxProgrammingReference.html#id482755
    std::set<std::string> supportedComponents;
    getSupportedComponents(outputClip->getPropertySet(), &supportedComponents);
    std::string comp = findBestSupportedComponent(supportedComponents, mostComponents);
    return mapStrToPixelComponentEnum(comp);
  } // getDefaultOutputClipComponents

  BitDepthEnum ImageEffect::getDefaultBitdepth()
  {
    bool hasSetDepth = false;
    std::string deepestBitDepth = kOfxBitDepthNone;

    Clip* outputClip = 0;
    for (std::map<std::string, Clip *>::const_iterator it = _fetchedClips.begin(); it != _fetchedClips.end(); ++it) {
      Clip *clip = it->second;
      if(clip->getName() == kOfxImageEffectOutputClipName) {
        outputClip = clip;
      } else {
        bool connected = clip->isConnected();
        if(connected) {
          //Update deepest bitdepth and most components only if the infos are relevant, i.e: only if the clip is connected
          hasSetDepth = true;
          std::string rawDepth = clip->getPropertySet().propGetString(kOfxImageClipPropUnmappedPixelDepth, 0);

          std::set<std::string> supportedPixelDepths;
          getSupportedPixelDepths(clip->getPropertySet(), &supportedPixelDepths);
          rawDepth = findBestSupportedPixelDepth(supportedPixelDepths, rawDepth);
          deepestBitDepth = FindDeepestBitDepth(deepestBitDepth, rawDepth);
        }

      }
    }
    if (!outputClip) {
      return mapStrToBitDepthEnum(deepestBitDepth);
    }
    if (!hasSetDepth) {
      deepestBitDepth = kOfxBitDepthFloat;
    }

    std::set<std::string> supportedPixelDepths;
    getSupportedComponents(outputClip->getPropertySet(), &supportedPixelDepths);
    deepestBitDepth = findBestSupportedPixelDepth(supportedPixelDepths, deepestBitDepth);

    return mapStrToBitDepthEnum(deepestBitDepth);
  }

  /** @brief the effect is about to be actively edited by a user, called when the first user interface is opened on an instance */
  void ImageEffect::beginEdit(void)
  {
    // fa niente
  }

  /** @brief the effect is no longer being edited by a user, called when the last user interface is closed on an instance */
  void ImageEffect::endEdit(void)
  {
    // fa niente
  }

  /** @brief the effect is about to have some values changed */
  void ImageEffect::beginChanged(InstanceChangeReason /*reason*/)
  {
  }

  /** @brief called when a param has just had its value changed */
  void ImageEffect::changedParam(const InstanceChangedArgs &/*args*/, const std::string &/*paramName*/)
  {
  }

  /** @brief called when a clip has just been changed in some way (a rewire maybe) */
  void ImageEffect::changedClip(const InstanceChangedArgs &/*args*/, const std::string &/*clipName*/)
  {
  }

  /** @brief the effect has just had some values changed */
  void ImageEffect::endChanged(InstanceChangeReason /*reason*/)
  {
  }

#ifdef OFX_SUPPORTS_DIALOG
  /** @brief called in the host's UI thread after a plugin has requested a dialog @see requestDialog() */
  void ImageEffect::dialog(void */*instanceData*/)
  {
  }
#endif

  /** @brief get the time domain */
  bool ImageEffect::getTimeDomain(OfxRangeD &/*range*/)
  {
    // by default, do the default
    return false;
  }

#ifdef OFX_SUPPORTS_OPENGLRENDER
  /** @brief OpenGL context attached (returns context-specific data or NULL if the plugin does not support multiple contexts) */
  void* ImageEffect::contextAttached(bool)
  {
    // fa niente
    return NULL;
  }

  /** @brief OpenGL context detached */
  void ImageEffect::contextDetached(void*)
  {
    // fa niente
  }
#endif

#ifdef OFX_EXTENSIONS_VEGAS
  /** @brief Vegas requires conversion of keyframe data */
  void ImageEffect::upliftVegasKeyframes(const SonyVegasUpliftArguments &/*upliftInfo*/)
  {
    // fa niente
  }

  /** @brief Vegas requests custom about dialog */
  bool ImageEffect::invokeAbout()
  {
    // by default, do nothing
    return false;
  }

  /** @brief Vegas requests custom help dialog */
  bool ImageEffect::invokeHelp()
  {
    // by default, do nothing
    return false;
  }
#endif

#ifdef OFX_EXTENSIONS_NATRON
  /** @brief get the distortion function */
  bool ImageEffect::getInverseDistortion(const DistortionArguments &/*args*/, Clip * &/*transformClip*/, double /*transformMatrix*/[9],
                                  OfxInverseDistortionFunctionV1* /*distortionFunction*/,
                                  void** /*distortionFunctionData*/,
                                  int* /*distortionFunctionDataSizeHintInBytes*/,
                                  OfxInverseDistortionDataFreeFunctionV1* /*freeDataFunction*/)
  {
    // by default, do the default
    return false;
  }
#endif

#ifdef OFX_EXTENSIONS_NUKE
  OfxStatus ImageEffect::getClipComponents(const ClipComponentsArguments& /*args*/, ClipComponentsSetter& /*clipComponents*/)
  {
      return kOfxStatReplyDefault;
        // pass
  }
    
  void ImageEffect::getFrameViewsNeeded(const FrameViewsNeededArguments & /*args*/, FrameViewsNeededSetter & /*frameViews*/)
  {
        // pass
  }
    
  /** @brief recover a transform matrix from an effect */
  bool ImageEffect::getTransform(const TransformArguments &/*args*/, Clip * &/*transformClip*/, double /*transformMatrix*/[9])
  {
    // by default, do the default
    return false;
  }
    
    
  std::string ImageEffect::getViewName(int viewIndex) const
  {
      if (!OFX::Private::gImageEffectPlaneSuiteV2 || !OFX::Private::gImageEffectPlaneSuiteV2->getViewName) {
        // a host without the plane suite V2 (e.g. OFX 1.4) has a single view
        return viewIndex == 0 ? std::string("Main") : std::string();
      }
      const char* viewName = NULL;
      OfxStatus stat = OFX::Private::gImageEffectPlaneSuiteV2->getViewName(_effectHandle, viewIndex, &viewName);
      if(stat == kOfxStatFailed || !viewName) {
          return std::string();
      }
      throwSuiteStatusException(stat);
      return std::string(viewName);
  }
    
  int ImageEffect::getViewCount() const
  {
      if (!OFX::Private::gImageEffectPlaneSuiteV2 || !OFX::Private::gImageEffectPlaneSuiteV2->getViewCount) {
        return 1; // a host without the plane suite V2 (e.g. OFX 1.4) has a single view
      }
      int viewCount = 0;
      OfxStatus stat = OFX::Private::gImageEffectPlaneSuiteV2->getViewCount(_effectHandle, &viewCount);
      if(stat == kOfxStatFailed) {
          return 0;
      }
      throwSuiteStatusException(stat);
      return viewCount;
  }

#endif

  /** @brief called when a custom param needs to be interpolated */
  std::string ImageEffect::interpolateCustomParam(const InterpolateCustomArgs &args, const std::string &/*paramName*/)
  {
      return args.value1;
  }

  /// Start doing progress. 
  void ImageEffect::progressStart(const std::string &message, const std::string &messageid)
  {
    if(OFX::Private::gProgressSuiteV2) {
      OfxStatus stat = OFX::Private::gProgressSuiteV2->progressStart((void *) _effectHandle, message.c_str(), messageid.c_str());
      _progressStartSuccess = ( stat == kOfxStatOK );
#ifdef OFX_EXTENSIONS_VEGAS
    } else if(OFX::Private::gVegasProgressSuite) {
        OfxStatus stat = OFX::Private::gVegasProgressSuite->progressStart((void *) _effectHandle, message.c_str(), messageid.c_str());
        _progressStartSuccess = ( stat == kOfxStatOK );
#endif
    } else if(OFX::Private::gProgressSuiteV1) {
      OfxStatus stat = OFX::Private::gProgressSuiteV1->progressStart((void *) _effectHandle, message.c_str());
      _progressStartSuccess = ( stat == kOfxStatOK );
    }

  }

  /// finish yer progress
  void ImageEffect::progressEnd()
  {
    if(_progressStartSuccess) {
      if(OFX::Private::gProgressSuiteV2) {
        OFX::Private::gProgressSuiteV2->progressEnd((void *) _effectHandle);
#ifdef OFX_EXTENSIONS_VEGAS
      } else if(OFX::Private::gVegasProgressSuite) {
        OFX::Private::gVegasProgressSuite->progressEnd((void *) _effectHandle);
#endif
      } else if(OFX::Private::gProgressSuiteV1) {
        OFX::Private::gProgressSuiteV1->progressEnd((void *) _effectHandle);
      }
      // "\post - you can no longer call progressUpdate on the instance" (ofxProgress.h):
      // progressUpdate() and progressEnd() don't call the host again until the next progressStart()
      _progressStartSuccess = false;
    }
  }

  /// set the progress to some level of completion, returns
  /// false if you should abandon processing, true to continue
  bool ImageEffect::progressUpdate(double t)
  {
#  ifndef NDEBUG
    if ( OFX::IsNaN(t) ) {
      throwSuiteStatusException(kOfxStatErrValue);
    }
#  endif
    if(_progressStartSuccess) {
      if(OFX::Private::gProgressSuiteV2) {
        OfxStatus stat = OFX::Private::gProgressSuiteV2->progressUpdate((void *) _effectHandle, t);
        if(stat == kOfxStatReplyNo)
          return false;
#ifdef OFX_EXTENSIONS_VEGAS
      } else if(OFX::Private::gVegasProgressSuite) {
          OfxStatus stat = OFX::Private::gVegasProgressSuite->progressUpdate((void *) _effectHandle, t);
          if(stat == kOfxStatReplyNo)
              return false;
#endif
      } else if(OFX::Private::gProgressSuiteV1) {
        OfxStatus stat = OFX::Private::gProgressSuiteV1->progressUpdate((void *) _effectHandle, t);
        if(stat == kOfxStatReplyNo)
          return false;
      }
    }
    return true;
  }

  /// get the current time on the timeline. This is not necessarily the same
  /// time as being passed to an action (eg render)
  double ImageEffect::timeLineGetTime()
  {
    if(OFX::Private::gTimeLineSuite) {
      double time;
      if(OFX::Private::gTimeLineSuite->getTime((void *) _effectHandle, &time) == kOfxStatOK)
        return time;
    }
    return 0;
  }

  /// set the timeline to a specific time
  void ImageEffect::timeLineGotoTime(double t)
  {
#  ifndef NDEBUG
    if ( OFX::IsNaN(t) ) {
      throwSuiteStatusException(kOfxStatErrValue);
    }
#  endif
    if(OFX::Private::gTimeLineSuite) {
      OFX::Private::gTimeLineSuite->gotoTime((void *) _effectHandle, t);
    }
  }

  /// get the first and last times available on the effect's timeline
  void ImageEffect:: timeLineGetBounds(double &t1, double &t2)
  {
    if(OFX::Private::gTimeLineSuite) {
      OFX::Private::gTimeLineSuite->getTimeBounds((void *) _effectHandle, &t1, &t2);
      return;
    }
    t1 = t2 = 0;
  }

#ifdef OFX_EXTENSIONS_VEGAS
  ////////////////////////////////////////////////////////////////////////////////
  // Class used to uplift previous vegas keyframe data of the effect. */ 
  SonyVegasUpliftArguments::SonyVegasUpliftArguments(PropertySet args)
    : guidUplift()
    , keyframeCount(0)
    , commonData(NULL)
    , commonDataSize(0)
  {
      _argProps = args;
  }

  void*  SonyVegasUpliftArguments::getKeyframeData     (int keyframeIndex) const
  {
      return _argProps.propGetPointer(kOfxPropVegasUpliftKeyframeData, keyframeIndex);
  }

  int    SonyVegasUpliftArguments::getKeyframeDataSize (int keyframeIndex) const
  {
      return _argProps.propGetInt(kOfxPropVegasUpliftKeyframeDataLength, keyframeIndex);
  }

  double SonyVegasUpliftArguments::getKeyframeTime     (int keyframeIndex) const
  {
      return _argProps.propGetDouble(kOfxPropVegasUpliftKeyframeTime, keyframeIndex);
  }

  VegasInterpolationEnum SonyVegasUpliftArguments::getKeyframeInterpolation (int keyframeIndex) const
  {
      return mapToInterpolationEnum(_argProps.propGetString(kOfxPropVegasUpliftKeyframeInterpolation, keyframeIndex));
  }
#endif
    
#ifdef OFX_EXTENSIONS_NUKE
  const std::string& ClipComponentsSetter::extractValueForName(const StringStringMap& m, const std::string& name)
  {
      StringStringMap::const_iterator it = m.find(name);
      if(it==m.end())
          throw(Exception::PropertyUnknownToHost(name.c_str()));
      return it->second;
  }
  
  bool ClipComponentsSetter::setOutProperties()
  {
      for (std::map<std::string,std::vector<std::string> >::iterator it = _clipPlanes.begin(); it!=_clipPlanes.end(); ++it) {
          const std::string& propName = extractValueForName(_clipPlanesPropNames, it->first);
          for (std::size_t i = 0; i < it->second.size(); ++i) {
              _outArgs.propSetString(propName.c_str(), it->second[i], (int)i, true);
          }
      }
      return _doneSomething;
  }
    
  void ClipComponentsSetter::addClipPlane(Clip& clip, const std::string& comps)
  {
     _doneSomething = true;
     _clipPlanes[clip.name()].push_back(comps);
  }
    
  void ClipComponentsSetter::setPassThroughClip(const Clip* clip, double time, int view)
  {
#   ifndef NDEBUG
      if ( OFX::IsNaN(time) ) {
          throwSuiteStatusException(kOfxStatErrValue);
      }
#   endif
      _doneSomething = true;
      if (clip) {
        _outArgs.propSetString(kFnOfxImageEffectPropPassThroughClip, clip->name(), 0);
      } else {
        _outArgs.propSetString(kFnOfxImageEffectPropPassThroughClip, "", 0);
      }
      _outArgs.propSetDouble(kFnOfxImageEffectPropPassThroughTime, time, 0);
      _outArgs.propSetInt(kFnOfxImageEffectPropPassThroughView, view, 0);
  }

    
  const std::string& FrameViewsNeededSetter::extractValueForName(const StringStringMap& m, const std::string& name)
  {
        StringStringMap::const_iterator it = m.find(name);
        if(it==m.end())
            throw(Exception::PropertyUnknownToHost(name.c_str()));
        return it->second;
  }

  bool FrameViewsNeededSetter::setOutProperties()
  {
      for (std::map<std::string, std::map<int, std::vector<OfxRangeD> > >::iterator it = _frameViews.begin(); it!=_frameViews.end(); ++it) {
          int dimIndex = 0;
          const std::string& propName = extractValueForName(_clipFrameViewsPropnames, it->first);
          for (std::map<int, std::vector<OfxRangeD> >::iterator it2 = it->second.begin(); it2!=it->second.end(); ++it2) {
              for (std::vector<OfxRangeD>::iterator it3 = it2->second.begin(); it3 != it2->second.end(); ++it3, dimIndex += 3) {
                  _outArgs.propSetDouble(propName.c_str(), it3->min, dimIndex);
                  _outArgs.propSetDouble(propName.c_str(), it3->max, dimIndex + 1);
                  _outArgs.propSetDouble(propName.c_str(), it2->first, dimIndex + 2);
              }
          }
      }
      return _doneSomething;
  }

  void FrameViewsNeededSetter::addFrameViewsNeeded(const Clip& clip,const OfxRangeD &range, int view)
  {
      _doneSomething = true;
      std::map<int, std::vector<OfxRangeD> >& frameViews = _frameViews[clip.name()];
      std::vector<OfxRangeD>& ranges = frameViews[view];
      ranges.push_back(range);      
  }
#endif

  ////////////////////////////////////////////////////////////////////////////////
  // Class used to set the clip preferences of the effect. */ 

  const std::string& ClipPreferencesSetter::extractValueForName(const StringStringMap& m, const std::string& name)
  {
    StringStringMap::const_iterator it = m.find(name);
    if(it==m.end())
      throw(Exception::PropertyUnknownToHost(name.c_str()));
    return it->second;
  }

  /** @brief, force the host to set a clip's mapped component type to be \em comps.  */
  void ClipPreferencesSetter::setClipComponents(Clip &clip, PixelComponentEnum comps)
  {
    doneSomething_ = true;
    const std::string& propName = extractValueForName(clipComponentPropNames_, clip.name());

    switch(comps) 
    {
    case ePixelComponentNone :
      outArgs_.propSetString(propName.c_str(), kOfxImageComponentNone);
      break;
    case ePixelComponentRGBA : 
      outArgs_.propSetString(propName.c_str(), kOfxImageComponentRGBA); 
      break;
    case ePixelComponentRGB :
      outArgs_.propSetString(propName.c_str(), kOfxImageComponentRGB);
      break;
    case ePixelComponentAlpha : 
      outArgs_.propSetString(propName.c_str(), kOfxImageComponentAlpha); 
      break;
#ifdef OFX_EXTENSIONS_NUKE
    case ePixelComponentMotionVectors :
      outArgs_.propSetString(propName.c_str(), kFnOfxImageComponentMotionVectors);
      break;
    case ePixelComponentStereoDisparity :
      outArgs_.propSetString(propName.c_str(), kFnOfxImageComponentStereoDisparity);
      break;
#endif
#ifdef OFX_EXTENSIONS_NATRON
    case ePixelComponentXY:
      outArgs_.propSetString(propName.c_str(), kNatronOfxImageComponentXY);
      break;
#endif
    case ePixelComponentCustom :
      break;
    }
  }

  /** @brief, force the host to set a clip's mapped bit depth be \em bitDepth */
  void ClipPreferencesSetter::setClipBitDepth(Clip &clip, BitDepthEnum bitDepth)
  {
    doneSomething_ = true;
    const std::string& propName = extractValueForName(clipDepthPropNames_, clip.name());

    const char* depth = NULL;
    switch(bitDepth) 
    {
    case eBitDepthNone :
      depth = kOfxBitDepthNone;
      break;
    case eBitDepthUByte : 
      depth = kOfxBitDepthByte; 
      break;
    case eBitDepthUShort : 
      depth = kOfxBitDepthShort; 
      break;
    case eBitDepthHalf :
      depth = kOfxBitDepthHalf;
      break;
    case eBitDepthFloat :
      depth = kOfxBitDepthFloat; 
      break;
#ifdef OFX_EXTENSIONS_VEGAS
    case eBitDepthUByteBGRA : 
      depth = kOfxBitDepthByteBGR; 
      break;
    case eBitDepthUShortBGRA : 
      depth = kOfxBitDepthShortBGR; 
      break;
    case eBitDepthFloatBGRA : 
      depth = kOfxBitDepthFloatBGR; 
      break;
#endif
    case eBitDepthCustom :
      break;
    }
    if (!depth) {
      return;
    }
    // The plug-in may only set the clip depths if both the host and the plug-in support multiple clip
    // depths (ofxClipPreferences.rst: "this is the only case where a plugin may set the output depth").
    // Otherwise a conforming host makes the property read-only and refuses the write: ignore that
    // (the host maps all clips to a single depth itself) instead of failing the whole action.
    try {
      outArgs_.propSetString(propName.c_str(), depth);
    } catch (const OFX::Exception::PropertyValueIllegalToHost&) {
      // kOfxStatErrValue: the property is read-only
      OFX::Log::warning(true, "setClipBitDepth(%s, %s): the host refused to set %s: the plug-in may only "
                        "set clip depths if it and the host both support multiple clip depths, and not those of the "
                        "output and the mandated inputs in the paint, retimer and transition contexts",
                        clip.name().c_str(), depth, propName.c_str());
    } catch (const OFX::Exception::PropertyUnknownToHost&) {
      // kOfxStatErrUnknown / kOfxStatErrUnsupported: the host doesn't let the plug-in map clip depths
      OFX::Log::warning(true, "setClipBitDepth(%s, %s): the host does not support setting %s",
                        clip.name().c_str(), depth, propName.c_str());
    }
    // other failures (bad handle, bad index: OFX::Exception::Suite; kOfxStatErrMemory: std::bad_alloc) propagate
  }


  /** @brief, force the host to set a clip's mapped Pixel Aspect Ratio to be \em PAR */
  void ClipPreferencesSetter::setPixelAspectRatio(Clip &clip, double PAR)
  {
    const std::string& propName = extractValueForName(clipPARPropNames_, clip.name());
    doneSomething_ = true;
    // outArgs holds the host's PAR: writing the same one changes nothing and logs nothing (e.g. a
    // reader's 1 where the default is 1). A host lets a plug-in set clip PARs if both support
    // multiple clip PARs (if the host doesn't, "the plugin may not remap them",
    // ofxClipPreferences.rst), and some hosts (HostSupport) let a generator set its output PAR. A
    // different PAR is still written when the host reports 0, since some accept it. The raw suite
    // is used, so that a refused or unknown property logs one warning, not an error.
    OfxPropertySetHandle h = outArgs_.propSetHandle();
    double current = 0.;
    if (OFX::Private::gPropSuite->propGetDouble(h, propName.c_str(), 0, &current) == kOfxStatOK && current == PAR) {
      return;
    }
    const OfxStatus stat = OFX::Private::gPropSuite->propSetDouble(h, propName.c_str(), 0, PAR);
    if (stat == kOfxStatErrValue) { // read-only
      OFX::Log::warning(true, "setPixelAspectRatio(%s, %g): the host refused to set %s: a plug-in may set clip PARs only if "
                        "the host supports multiple clip PARs, and, but for a generator's output in some hosts, if the plug-in does too",
                        clip.name().c_str(), PAR, propName.c_str());
    } else if (stat == kOfxStatErrUnknown || stat == kOfxStatErrUnsupported) {
      OFX::Log::warning(true, "setPixelAspectRatio(%s, %g): the host does not support setting %s",
                        clip.name().c_str(), PAR, propName.c_str());
    } else if (stat != kOfxStatOK) {
      // other failures (bad handle, bad index: OFX::Exception::Suite; kOfxStatErrMemory: std::bad_alloc) propagate
      throwSuiteStatusException(stat);
    }
  }

  /** @brief Allows an effect to change the output frame rate */
  void ClipPreferencesSetter::setOutputFrameRate(double v)
  {
    doneSomething_ = true;
    outArgs_.propSetDouble(kOfxImageEffectPropFrameRate, v);
  }

  /** @brief Set the premultiplication state of the output clip. */
  void ClipPreferencesSetter::setOutputPremultiplication(PreMultiplicationEnum v)
  {
    doneSomething_ = true;
    switch(v) 
    {
    case eImageOpaque : 
      outArgs_.propSetString(kOfxImageEffectPropPreMultiplication, kOfxImageOpaque); 
      break;
    case eImagePreMultiplied: 
      outArgs_.propSetString(kOfxImageEffectPropPreMultiplication, kOfxImagePreMultiplied); 
      break;
    case eImageUnPreMultiplied:  
      outArgs_.propSetString(kOfxImageEffectPropPreMultiplication, kOfxImageUnPreMultiplied); 
      break;
    }
  }

  /** @brief Set whether the effect can be continuously sampled. */
  void ClipPreferencesSetter::setOutputHasContinuousSamples(bool v)
  {
    doneSomething_ = true;
    OFX::Private::propSetIntOr(outArgs_, kOfxImageClipPropContinuousSamples, int(v), 0); // default 0
  }

  /** @brief Sets whether the effect will produce different images in all frames, even if the no params or input images are varying (eg: a noise generator). */
  void ClipPreferencesSetter::setOutputFrameVarying(bool v)
  {
    doneSomething_ = true;
    OFX::Private::propSetIntOr(outArgs_, kOfxImageEffectFrameVarying, int(v), 0); // default 0
  }


  void  ClipPreferencesSetter::setOutputFielding(FieldEnum v)
  {
    doneSomething_ = true;
    switch(v) 
    {
    case eFieldNone : outArgs_.propSetString(kOfxImageClipPropFieldOrder, kOfxImageFieldNone, 0, false); break;
    case eFieldLower : outArgs_.propSetString(kOfxImageClipPropFieldOrder, kOfxImageFieldLower, 0, false); break;
    case eFieldUpper : outArgs_.propSetString(kOfxImageClipPropFieldOrder, kOfxImageFieldUpper, 0, false); break;
    case eFieldBoth : outArgs_.propSetString(kOfxImageClipPropFieldOrder, kOfxImageFieldBoth, 0, false); break;
    case eFieldSingle : outArgs_.propSetString(kOfxImageClipPropFieldOrder, kOfxImageFieldSingle, 0, false); break;
    case eFieldDoubled : outArgs_.propSetString(kOfxImageClipPropFieldOrder, kOfxImageFieldDoubled, 0, false); break;
    }
  }

#ifdef OFX_EXTENSIONS_NATRON
  /** @brief Sets the output format in pixel coordinates.
   Default to first non optional input clip format
   */
  void ClipPreferencesSetter::setOutputFormat(const OfxRectI& format)
  {
    doneSomething_ = true;
    std::vector<int> v(4);
    v[0] = format.x1;
    v[1] = format.y1;
    v[2] = format.x2;
    v[3] = format.y2;
    outArgs_.propSetIntN(kOfxImageClipPropFormat, v, false);
  }
#endif

  ////////////////////////////////////////////////////////////////////////////////
  /** @brief Class that skins image memory allocation */

  /** @brief ctor */
  ImageMemory::ImageMemory(size_t nBytes, ImageEffect *associatedEffect)
    : _handle(NULL)
  {
    OfxImageEffectHandle effectHandle = 0;
    if(associatedEffect != 0) {
      effectHandle = associatedEffect->_effectHandle;
    }

    OfxStatus stat = OFX::Private::gEffectSuite->imageMemoryAlloc(effectHandle, nBytes, &_handle);
    if(stat == kOfxStatErrMemory)
      throw std::bad_alloc();
    throwSuiteStatusException(stat);
  }

  /** @brief dtor */
  ImageMemory::~ImageMemory()
  {
    OfxStatus stat = OFX::Private::gEffectSuite->imageMemoryFree(_handle);
    // ignore status code for exception purposes
    (void)stat;
  }

  /** @brief lock the memory and return a pointer to it */
  void *ImageMemory::lock(void)
  {
    void *ptr;
    OfxStatus stat = OFX::Private::gEffectSuite->imageMemoryLock(_handle, &ptr);
    if(stat == kOfxStatErrMemory)
      throw std::bad_alloc();
    throwSuiteStatusException(stat);
    return ptr;
  }

  /** @brief unlock the memory */
  void ImageMemory::unlock(void)
  {
    OfxStatus stat = OFX::Private::gEffectSuite->imageMemoryUnlock(_handle);
    (void)stat;
  }



  /** @brief OFX::Private namespace, for things private to the support library code here generally calls image effect class members */
  namespace Private {

#ifdef OFX_EXTENSIONS_NATRON
    /** @brief Decodes a host's kNatronOfxPropNativeOverlays string (ofxNatron.h):
        kNatronNativeOverlayType + '_' + identifier, then for each parameter
        '_' + kNatronNativeOverlayParameterHint + '_' + hint + '_' + kNatronNativeOverlayParameterType + '_' + type.
        At least one parameter is required. Returns false, and leaves handle unchanged, if the string isn't of that form. */
    bool
    decodeNativeOverlayHandle(const std::string& str, ImageEffectHostDescription::NativeOverlayHandle& handle)
    {
      const std::string idToken = std::string(kNatronNativeOverlayType) + '_';
      const std::string paramHintToken = '_' + std::string(kNatronNativeOverlayParameterHint) + '_';
      const std::string paramTypeToken = '_' + std::string(kNatronNativeOverlayParameterType) + '_';
      if (str.compare(0, idToken.size(), idToken) != 0) {
        return false;
      }

      // the identifier, up to the first parameter
      const std::size_t identifierStart = idToken.size();
      std::size_t foundParamHint = str.find(paramHintToken, identifierStart);
      if (foundParamHint == std::string::npos || foundParamHint == identifierStart) {
        return false;
      }
      ImageEffectHostDescription::NativeOverlayHandle decoded;
      decoded.identifier = str.substr(identifierStart, foundParamHint - identifierStart);

      while (foundParamHint != std::string::npos) {
        const std::size_t paramHintStart = foundParamHint + paramHintToken.size();
        const std::size_t foundParamType = str.find(paramTypeToken, paramHintStart);
        if (foundParamType == std::string::npos || foundParamType == paramHintStart) {
          // badly encoded: no type, or no hint
          return false;
        }
        const std::string paramHint = str.substr(paramHintStart, foundParamType - paramHintStart);

        const std::size_t paramTypeStart = foundParamType + paramTypeToken.size();
        // the next parameter, if any, ends the type string
        foundParamHint = str.find(paramHintToken, paramTypeStart);
        const std::size_t paramTypeEnd = (foundParamHint == std::string::npos) ? str.size() : foundParamHint;
        if (paramTypeEnd <= paramTypeStart) {
          // no type
          return false;
        }
        decoded.parameters.push_back(std::make_pair(paramHint, str.substr(paramTypeStart, paramTypeEnd - paramTypeStart)));
      }

      handle = decoded;
      return true;
    }
#endif
    /** @brief Creates the global host description and sets its properties */
    static
    void
      fetchHostDescription(OfxHost *host)
    {
      OFX::Log::error(OFX::gHostDescriptionHasInit, "Tried to create host description when we already have one.");
      if(!OFX::gHostDescriptionHasInit) {
        OFX::gHostDescriptionHasInit = true;
        // wrap the property handle up with a property set
        PropertySet hostProps(host->host);

        // and get some properties
        // kOfxPropAPIVersion and kOfxPropVersion (OFX 1.2) may be absent or shorter than read here:
        // read only the indices the host has, so that an index past the end stays a logged error
        const int apiVersionDim = hostProps.propGetDimension(kOfxPropAPIVersion, false);
        const int versionDim = hostProps.propGetDimension(kOfxPropVersion, false);
        gHostDescription.APIVersionMajor            = apiVersionDim > 0 ? hostProps.propGetInt(kOfxPropAPIVersion, 0, false) : 0; // OFX 1.2
        if (gHostDescription.APIVersionMajor == 0) {
          // assume OFX 1.0
          gHostDescription.APIVersionMajor = 1;
        }
        gHostDescription.APIVersionMinor            = apiVersionDim > 1 ? hostProps.propGetInt(kOfxPropAPIVersion, 1, false) : 0; // OFX 1.2
        gHostDescription.hostName                   = hostProps.propGetString(kOfxPropName);
        gHostDescription.hostLabel                  = OFX::Private::propGetStringOr(hostProps, kOfxPropLabel, gHostDescription.hostName); // "Default - the kOfxPropName the object was created with"
        gHostDescription.versionMajor               = versionDim > 0 ? hostProps.propGetInt(kOfxPropVersion, 0, false) : 0; // OFX 1.2
        gHostDescription.versionMinor               = versionDim > 1 ? hostProps.propGetInt(kOfxPropVersion, 1, false) : 0; // OFX 1.2
        gHostDescription.versionMicro               = versionDim > 2 ? hostProps.propGetInt(kOfxPropVersion, 2, false) : 0; // OFX 1.2
        gHostDescription.versionLabel               = hostProps.propGetString(kOfxPropVersionLabel, false); // OFX 1.2
        gHostDescription.hostIsBackground           = hostProps.propGetInt(kOfxImageEffectHostPropIsBackground, false) != 0;
        gHostDescription.supportsOverlays           = hostProps.propGetInt(kOfxImageEffectPropSupportsOverlays, false) != 0;
        gHostDescription.supportsMultiResolution    = hostProps.propGetInt(kOfxImageEffectPropSupportsMultiResolution, false) != 0;
        gHostDescription.supportsTiles              = hostProps.propGetInt(kOfxImageEffectPropSupportsTiles, false) != 0;
        gHostDescription.temporalClipAccess         = hostProps.propGetInt(kOfxImageEffectPropTemporalClipAccess, false) != 0;
        gHostDescription.supportsMultipleClipDepths = hostProps.propGetInt(kOfxImageEffectPropSupportsMultipleClipDepths, false) != 0;
        gHostDescription.supportsMultipleClipPARs   = hostProps.propGetInt(kOfxImageEffectPropSupportsMultipleClipPARs, false) != 0;
        gHostDescription.supportsSetableFrameRate   = hostProps.propGetInt(kOfxImageEffectPropSetableFrameRate, false) != 0;
        gHostDescription.supportsSetableFielding    = hostProps.propGetInt(kOfxImageEffectPropSetableFielding, false) != 0;
        gHostDescription.sequentialRender           = hostProps.propGetInt(kOfxImageEffectInstancePropSequentialRender, false); // appeared in OFX 1.2
        gHostDescription.supportsStringAnimation    = hostProps.propGetInt(kOfxParamHostPropSupportsStringAnimation, false) != 0;
        gHostDescription.supportsCustomInteract     = hostProps.propGetInt(kOfxParamHostPropSupportsCustomInteract, false) != 0;
        gHostDescription.supportsChoiceAnimation    = hostProps.propGetInt(kOfxParamHostPropSupportsChoiceAnimation, false) != 0;
        gHostDescription.supportsStrChoiceAnimation = hostProps.propGetInt(kOfxParamHostPropSupportsStrChoiceAnimation, false) != 0;
        gHostDescription.supportsStrChoice          = hostProps.propGetInt(kOfxParamHostPropSupportsStrChoice, false) != 0;
        gHostDescription.supportsBooleanAnimation   = hostProps.propGetInt(kOfxParamHostPropSupportsBooleanAnimation, false) != 0;
        gHostDescription.supportsCustomAnimation    = hostProps.propGetInt(kOfxParamHostPropSupportsCustomAnimation, false) != 0;
        gHostDescription.osHandle                   = hostProps.propGetPointer(kOfxPropHostOSHandle, false);
        // Nuke 8 to 11.1 have the parametric parameter suite, but it doesn't work: report no
        // parametric parameters there (the test of openfx-misc's ColorCorrect.cpp, ColorLookup.cpp,
        // HueCorrect.cpp, HueCorrect1.cpp, Retime.cpp and TimeDissolve.cpp)
        gHostDescription.supportsParametricParameter = gParametricParameterSuite != 0 &&
          !(gHostDescription.hostName == "uk.co.thefoundry.nuke" &&
            8 <= gHostDescription.versionMajor && gHostDescription.versionMajor <= 11);
        gHostDescription.supportsParametricAnimation = hostProps.propGetInt(kOfxParamHostPropSupportsParametricAnimation, false) != 0;
        gHostDescription.supportsOpenCLRender        = hostProps.propGetString(kOfxImageEffectPropOpenCLRenderSupported, 0, false) == "true";
        gHostDescription.supportsCudaRender          = hostProps.propGetString(kOfxImageEffectPropCudaRenderSupported, 0, false) == "true";
        gHostDescription.supportsCudaStream          = hostProps.propGetString(kOfxImageEffectPropCudaStreamSupported, 0, false) == "true";
        gHostDescription.supportsMetalRender         = hostProps.propGetString(kOfxImageEffectPropMetalRenderSupported, 0, false) == "true";
        gHostDescription.supportsRenderQualityDraft = hostProps.propGetInt(kOfxImageEffectPropRenderQualityDraft, false) != 0; // appeared in OFX 1.4
        // OFX 1.5.1, host optional: absent means the host renders on the CPU, as always
        gHostDescription.supportsCPURender = hostProps.propGetString(kOfxImageEffectPropCPURenderSupported, 0, false) != "false";
        // OFX 1.5 colour management, host optional: absent means None
        gHostDescription.colourManagementStyle = mapStrToColourManagementStyleEnum(hostProps.propGetString(kOfxImageEffectPropColourManagementStyle, 0, false));
        gHostDescription.colourManagementAvailableConfigs.clear();
        {
          const int n = hostProps.propGetDimension(kOfxImageEffectPropColourManagementAvailableConfigs, false);
          for (int i = 0; i < n; ++i) {
            gHostDescription.colourManagementAvailableConfigs.push_back(hostProps.propGetString(kOfxImageEffectPropColourManagementAvailableConfigs, i, false));
          }
        }

        // not in OFX 1.5.1, host optional
        gHostDescription.supportsMetalTexture = hostProps.propGetString(kOfxImageEffectPropMetalTextureSupported, 0, false) == "true";
        {
            std::string originStr = hostProps.propGetString(kOfxImageEffectHostPropNativeOrigin, false); // appeared in OFX 1.4
          if (originStr.empty()) {
            // from http://openeffects.org/standard_changes/host-origin-hints :
            // "All this hint does is tell plugin that the host world is different
            // than OFX. Historically the first two hosts that exhibited this issue
            // could be Fusion (upper left is 0,0 natively) and Toxic (Center is 0,0)."
            if (gHostDescription.hostName == "com.eyeonline.Fusion" ||
                ends_with(gHostDescription.hostName, "Fusion")) {
              // if host is Fusion, set to TopLeft
              gHostDescription.nativeOrigin = eNativeOriginTopLeft;
            } else if (starts_with(gHostDescription.hostName, "Autodesk Toxik") ||
                       ends_with(gHostDescription.hostName, "Toxik")) {
              // if host is Toxic, set to Center
              gHostDescription.nativeOrigin = eNativeOriginCenter;
            } else {
              gHostDescription.nativeOrigin = eNativeOriginBottomLeft;
            }
          } else if (originStr == kOfxHostNativeOriginBottomLeft) {
            gHostDescription.nativeOrigin = eNativeOriginBottomLeft;
          } else if (originStr == kOfxHostNativeOriginTopLeft) {
            gHostDescription.nativeOrigin = eNativeOriginTopLeft;
          } else if (originStr == kOfxHostNativeOriginCenter) {
            gHostDescription.nativeOrigin = eNativeOriginCenter;
          }
        }
#ifdef OFX_SUPPORTS_OPENGLRENDER
        gHostDescription.supportsOpenGLRender = gOpenGLRenderSuite != 0 && hostProps.propGetString(kOfxImageEffectPropOpenGLRenderSupported, 0, false) == "true";
#endif
#ifdef OFX_EXTENSIONS_NUKE
        gHostDescription.supportsCamera    = gCameraSuite != 0;
        gHostDescription.canTransform               = hostProps.propGetInt(kFnOfxImageEffectCanTransform, false) != 0;
        gHostDescription.isMultiPlanar              = hostProps.propGetInt(kFnOfxImageEffectPropMultiPlanar, false) != 0;
#endif
        gHostDescription.maxParameters              = OFX::Private::propGetIntOr(hostProps, kOfxParamHostPropMaxParameters, -1); // -1: unlimited
        gHostDescription.maxPages                   = hostProps.propGetInt(kOfxParamHostPropMaxPages, false);
        gHostDescription.pageRowCount               = hostProps.propGetInt(kOfxParamHostPropPageRowColumnCount, 0, false);
        gHostDescription.pageColumnCount            = hostProps.propGetInt(kOfxParamHostPropPageRowColumnCount, 1, false);
#ifdef OFX_EXTENSIONS_NATRON
        gHostDescription.isNatron                   = hostProps.propGetInt(kNatronOfxHostIsNatron, false) != 0;
        gHostDescription.supportsDynamicChoices     = hostProps.propGetInt(kNatronOfxParamHostPropSupportsDynamicChoices, false) != 0;
        gHostDescription.supportsCascadingChoices   = hostProps.propGetInt(kNatronOfxParamPropChoiceCascading, false) != 0;
        gHostDescription.supportsChannelSelector    = hostProps.propGetString(kNatronOfxImageEffectPropChannelSelector, false) == kOfxImageComponentRGBA;
        gHostDescription.canDistort                 = hostProps.propGetInt(kOfxImageEffectPropCanDistort, false) != 0;
        gHostDescription.supportsInteractKeyModifiers = hostProps.propGetInt(kNatronOfxInteractHostPropSupportsKeyModifiers, false) != 0;
        gHostDescription.supportsTransformEdges     = hostProps.propGetInt(kNatronOfxImageEffectHostPropSupportsTransformEdges, false) != 0;
#  ifdef kOfxInteractHostPropSupportsKeyModifiers
        gHostDescription.supportsInteractKeyModifiers = gHostDescription.supportsInteractKeyModifiers ||
                                                        hostProps.propGetInt(kOfxInteractHostPropSupportsKeyModifiers, false) != 0;
#  endif

        int nOverlayHandles = hostProps.propGetDimension(kNatronOfxPropNativeOverlays, false);
        for (int i = 0; i < nOverlayHandles; ++i) {
          std::string overlayHandleEncoded = hostProps.propGetString(kNatronOfxPropNativeOverlays, i, false);
          ImageEffectHostDescription::NativeOverlayHandle h;
          if (decodeNativeOverlayHandle(overlayHandleEncoded, h)) {
            gHostDescription.nativeInteracts.push_back(h);
          }

        }

        gHostDescription.supportedCursors.clear();
        int nCursors = hostProps.propGetDimension(kOfxInteractHostPropSupportedCursors, false);
        for (int i = 0; i < nCursors; ++i) {
          gHostDescription.supportedCursors.push_back(hostProps.propGetString(kOfxInteractHostPropSupportedCursors, i, false));
        }

#endif

        int numComponents = hostProps.propGetDimension(kOfxImageEffectPropSupportedComponents);
        for(int i=0; i<numComponents; ++i)
          gHostDescription._supportedComponents.push_back(mapStrToPixelComponentEnum(hostProps.propGetString(kOfxImageEffectPropSupportedComponents, i)));

        int numContexts = hostProps.propGetDimension(kOfxImageEffectPropSupportedContexts);
        for(int i=0; i<numContexts; ++i)
          gHostDescription._supportedContexts.push_back(mapToContextEnum(hostProps.propGetString(kOfxImageEffectPropSupportedContexts, i)));

        int numPixelDepths = hostProps.propGetDimension(kOfxImageEffectPropSupportedPixelDepths);
        for(int i=0; i<numPixelDepths; ++i)
          gHostDescription._supportedPixelDepths.push_back(mapStrToBitDepthEnum(hostProps.propGetString(kOfxImageEffectPropSupportedPixelDepths, i)));
      }
        
    }

    /** @brief fetch the effect property set from the ImageEffectHandle */
    OFX::PropertySet
      fetchEffectProps(OfxImageEffectHandle handle)
    {
      // get the property handle
      OfxPropertySetHandle propHandle;
      OfxStatus stat = OFX::Private::gEffectSuite->getPropertySet(handle, &propHandle);
      throwSuiteStatusException(stat);
      return OFX::PropertySet(propHandle);
    }

    /** @brief Keeps count of how many times load/unload have been called.
        External linkage: SupportExt (ofxsThreadSuite.cpp) declares it. */
    int gLoadCount = 0;

    /** @brief Library side load action, this fetches all the suite pointers */
    void loadAction(void)
    {
      //OfxStatus status = kOfxStatOK;

      // fetch the suites
      OFX::Log::error(gHost == 0, "Host pointer has not been set.");
      if(!gHost) throw OFX::Exception::Suite(kOfxStatErrBadHandle);

      // Only count this load once it succeeded: if anything below throws (e.g. a
      // mandatory suite is missing), the host will not send kOfxActionUnload, and the
      // next plugin in this binary must fetch the suites again instead of assuming
      // they were fetched.
      if(gLoadCount == 0) {
        gEffectSuite    = (OfxImageEffectSuiteV1 *) fetchSuite(kOfxImageEffectSuite, 1);
        gPropSuite      = (OfxPropertySuiteV1 *)    fetchSuite(kOfxPropertySuite, 1);
        gParamSuite     = (OfxParameterSuiteV1 *)   fetchSuite(kOfxParameterSuite, 1);
        gMemorySuite    = (OfxMemorySuiteV1 *)      fetchSuite(kOfxMemorySuite, 1);
        gThreadSuite    = (OfxMultiThreadSuiteV1 *) fetchSuite(kOfxMultiThreadSuite, 1);
        gMessageSuite   = (OfxMessageSuiteV1 *)     fetchSuite(kOfxMessageSuite, 1);
        gMessageSuiteV2 = (OfxMessageSuiteV2 *)     fetchSuite(kOfxMessageSuite, 2, true);
        gProgressSuiteV1 = (OfxProgressSuiteV1 *)     fetchSuite(kOfxProgressSuite, 1, true);
        gProgressSuiteV2 = (OfxProgressSuiteV2 *)     fetchSuite(kOfxProgressSuite, 2, true);
        gTimeLineSuite   = (OfxTimeLineSuiteV1 *)     fetchSuite(kOfxTimeLineSuite, 1, true);
        gOpenCLProgramSuite = (OfxOpenCLProgramSuiteV1 *) fetchSuite(kOfxOpenCLProgramSuite, 1, true); // OFX 1.5, optional
        gParametricParameterSuite = (OfxParametricParameterSuiteV1*) fetchSuite(kOfxParametricParameterSuite, 1, true);
#ifdef OFX_SUPPORTS_OPENGLRENDER
        gOpenGLRenderSuite = (OfxImageEffectOpenGLRenderSuiteV1*) fetchSuite(kOfxOpenGLRenderSuite, 1, true);
#endif
#ifdef OFX_EXTENSIONS_NUKE
        gCameraSuite = (NukeOfxCameraSuiteV1*) fetchSuite(kNukeOfxCameraSuite, 1, true );
        gImageEffectPlaneSuiteV1 = (FnOfxImageEffectPlaneSuiteV1*) fetchSuite(kFnOfxImageEffectPlaneSuite, 1, true );
        gImageEffectPlaneSuiteV2 = (FnOfxImageEffectPlaneSuiteV2*) fetchSuite(kFnOfxImageEffectPlaneSuite, 2, true );
#endif
#ifdef OFX_EXTENSIONS_VEGAS
        gVegasProgressSuite   = (OfxVegasProgressSuiteV1 *)     fetchSuite(kOfxVegasProgressSuite, 1, true);
        gVegasStereoscopicImageSuite  = (OfxVegasStereoscopicImageSuiteV1 *) fetchSuite(kOfxVegasStereoscopicImageEffectSuite, 1, true);
        gVegasKeyframeSuite   = (OfxVegasKeyframeSuiteV1 *)     fetchSuite(kOfxVegasKeyframeSuite, 1, true);
#endif

        // OK check and fetch host information
        fetchHostDescription(gHost);

        /// and set some dendent flags
        OFX::gHostDescription.supportsMessageSuiteV2 = gMessageSuiteV2 != NULL;
#ifdef OFX_EXTENSIONS_VEGAS
        OFX::gHostDescription.supportsProgressSuite = (gProgressSuiteV1 != NULL || gProgressSuiteV2 != NULL || gVegasProgressSuite != NULL);
#else
        OFX::gHostDescription.supportsProgressSuite = (gProgressSuiteV1 != NULL || gProgressSuiteV2 != NULL);
#endif
        OFX::gHostDescription.supportsTimeLineSuite = gTimeLineSuite != NULL;

        // fetch the interact suite if the host supports interaction
        if(OFX::gHostDescription.supportsOverlays || OFX::gHostDescription.supportsCustomInteract)
          gInteractSuite  = (OfxInteractSuiteV1 *)    fetchSuite(kOfxInteractSuite, 1);

        // OFX 1.5 DrawSuite, optional: lets overlays draw without OpenGL (see
        // ImageEffectDescriptor::setOverlayInteractDescriptorV2() and DrawArgs::drawContext)
        gDrawSuite = OFX::gHostDescription.supportsOverlays ? (OfxDrawSuiteV1 *) fetchSuite(kOfxDrawSuite, 1, true) : NULL;
        OFX::gHostDescription.supportsDrawSuite = gDrawSuite != NULL;

#ifdef OFX_EXTENSIONS_VEGAS
#if defined(_WIN32) || defined(WIN32) || defined(WIN64)
        gHWNDInteractSuite  = (OfxHWNDInteractSuiteV1 *)    fetchSuite(kOfxHWndInteractSuite, 1, true);
#endif // #if defined(_WIN32) || defined(WIN32) || defined(WIN64)
#endif
      }

      // initialise the validation code
      OFX::Validation::initialise();

      // validate the host
      OFX::Validation::validateHostProperties(gHost);

      gLoadCount++;
    }

    /** @brief After the last plug-in of the binary was unloaded: forget the host and its suites */
    static
    void releaseLibraryState()
    {
      // the host description is fetched again at the next kOfxActionLoad (the binary may stay
      // in memory after it is unloaded, e.g. on macOS an image with thread-local variables)
      OFX::gHostDescription = OFX::ImageEffectHostDescription();
      OFX::gHostDescriptionHasInit = false;
      // force these to null
      gEffectSuite = 0;
      gPropSuite = 0;
      gParamSuite = 0;
      gMemorySuite = 0;
      gThreadSuite = 0;
      gMessageSuite = 0;
      gMessageSuiteV2 = 0;
      gInteractSuite = 0;
      gDrawSuite = 0;
      // the overlay registrations (the plug-ins are described again after the next load)
      clearOverlayInteractRegistrations();
      gParametricParameterSuite = 0;
      gOpenCLProgramSuite = 0;
#ifdef OFX_EXTENSIONS_NUKE
      gCameraSuite = 0;
      gImageEffectPlaneSuiteV1 = 0;
      gImageEffectPlaneSuiteV2 = 0;
#endif
#ifdef OFX_EXTENSIONS_VEGAS
#if defined(_WIN32) || defined(WIN32) || defined(WIN64)
      gHWNDInteractSuite  = 0;
#endif // #if defined(_WIN32) || defined(WIN32) || defined(WIN64)
      gVegasStereoscopicImageSuite  = 0;
      gVegasKeyframeSuite  = 0;
#endif
    }

    /** @brief kOfxActionLoad failed after loadAction() (the plug-in's load() threw): the host
        doesn't send kOfxActionUnload, so undo the count of loadAction() */
    static
    void loadActionFailed()
    {
      if (gLoadCount > 0) {
        gLoadCount--;
      }
      if (gLoadCount == 0) {
        releaseLibraryState();
      }
    }

    /** @brief Library side unload action, this fetches all the suite pointers */
    static
    void unloadAction(const char* id, unsigned int majorVersion, unsigned int minorVersion)
    {
      gLoadCount--;
      if (gLoadCount<0) {
        OFX::Log::warning(true, "OFX Plugin '%s' is already unloaded.", id);
        // e.g. a host that sends kOfxActionUnload after a failed kOfxActionLoad: keep the
        // count at 0, so that the next load fetches the suites again
        gLoadCount = 0;
        return;
      }

      if(gLoadCount==0) {
        releaseLibraryState();
      }

      {
        OFX::Private::VersionIDKey key;
        key.id = id;
        key.majorVersion = majorVersion;
        key.minorVersion = minorVersion;
        EffectDescriptorMap::iterator it = gEffectDescriptors.find(key);
        if ( it != gEffectDescriptors.end() ) {
          // the descriptors are deleted, but the entries are kept (with NULL descriptors), as
          // for plugInfoMap below: other plug-ins of this binary may be rendering
          EffectContextMap& toBeDeleted = it->second;
          for(EffectContextMap::iterator it2 = toBeDeleted.begin(); it2 != toBeDeleted.end(); ++it2) {
            delete it2->second;
            it2->second = NULL;
          }
        }
      }
      {
        // The entry is kept, with a NULL _plug, instead of being erased: the other plug-ins of
        // this binary may run actions on other threads (e.g. renders) while this one is
        // unloaded, and their mainEntryStr looks up plugInfoMap. Erasing would change the
        // map's structure under that lookup (a data race). The structure of plugInfoMap and of
        // gEffectDescriptors only changes in init(), before any action.
        OFX::OfxPlugInfoMap::iterator it = OFX::plugInfoMap.find(id);
        assert( it != OFX::plugInfoMap.end() );
        if (it != OFX::plugInfoMap.end() ) {
          OfxPlugin* plug = it->second._plug;
          OFX::OfxPluginArray::iterator it2 = std::find(ofxPlugs.begin(), ofxPlugs.end(), plug);
          if (it2 != ofxPlugs.end()) {
            (*it2) = 0;
          }
          delete plug;
          it->second._plug = NULL; // (unloaded: OfxGetPlugin makes a new one)
        }
      }
    }


    /** @brief fetches our pointer out of the props on the handle */
    ImageEffect *retrieveImageEffectPointer(OfxImageEffectHandle handle) 
    {
      ImageEffect *instance;

      // get the prop set on the handle
      OfxPropertySetHandle propHandle;
      OfxStatus stat = OFX::Private::gEffectSuite->getPropertySet(handle, &propHandle);
      throwSuiteStatusException(stat);

      // make our wrapper object
      PropertySet props(propHandle);

      // fetch the instance data out of the properties
      instance = (ImageEffect *) props.propGetPointer(kOfxPropInstanceData);

      OFX::Log::error(instance == 0, "Instance data handle in effect instance properties is NULL!");

      // need to throw something here
      if (!instance) {
        throwSuiteStatusException(kOfxStatErrBadHandle);
      }
      // and dance to the music
      return instance;
    }

    /** @brief Checks the handles passed into the plugin's main entry point */
    static
    void
      checkMainHandles(const std::string &action,  const void *handle, 
      OfxPropertySetHandle inArgsHandle,  OfxPropertySetHandle outArgsHandle,
      bool handleCanBeNull, bool inArgsCanBeNull, bool outArgsCanBeNull)
    {
      if(handleCanBeNull)
        OFX::Log::warning(handle != 0, "Handle passed to '%s' is not null.", action.c_str());
      else
        OFX::Log::error(handle == 0, "'Handle passed to '%s' is null.", action.c_str());

      if(inArgsCanBeNull)
        OFX::Log::warning(inArgsHandle != 0, "'inArgs' Handle passed to '%s' is not null.", action.c_str());
      else
        OFX::Log::error(inArgsHandle == 0, "'inArgs' handle passed to '%s' is null.", action.c_str());

      if(outArgsCanBeNull)
        OFX::Log::warning(outArgsHandle != 0, "'outArgs' Handle passed to '%s' is not null.", action.c_str());
      else
        OFX::Log::error(outArgsHandle == 0, "'outArgs' handle passed to '%s' is null.", action.c_str());

      // validate the property sets on the arguments
      OFX::Validation::validateActionArgumentsProperties(action, inArgsHandle, outArgsHandle);

      // throw exceptions if null when not meant to be null
      if(!handleCanBeNull && !handle)         throwSuiteStatusException(kOfxStatErrBadHandle);
      if(!inArgsCanBeNull && !inArgsHandle)   throwSuiteStatusException(kOfxStatErrBadHandle);
      if(!outArgsCanBeNull && !outArgsHandle) throwSuiteStatusException(kOfxStatErrBadHandle);
    }


    /** @brief kOfxImageEffectPropThumbnailRender (OFX 1.5.1, optional in the inArgs): false if absent */
    static bool
      getIsThumbnailRender(const OFX::PropertySet &inArgs)
    {
      return inArgs.propGetString(kOfxImageEffectPropThumbnailRender, 0, false) == "true";
    }

    /** @brief kOfxImageEffectPropNoSpatialAwareness (OFX 1.5.1) in the inArgs of Render and
        BeginSequenceRender: "The host will indicate this type of render by setting
        kOfxImageEffectPropNoSpatialAwareness to "true" in the arguments passed to
        kOfxImageEffectActionBeginSequenceRender and kOfxImageEffectActionRender". false if absent */
    static bool
      getIsNoSpatialAwareness(const OFX::PropertySet &inArgs)
    {
      return inArgs.propGetString(kOfxImageEffectPropNoSpatialAwareness, 0, false) == "true";
    }

    /** @brief kOfxImageEffectPropBehaviourWhenUnlicensed (not in OFX 1.5.1, optional in the inArgs) */
    static UnlicensedBehaviourEnum
      getBehaviourWhenUnlicensed(const OFX::PropertySet &inArgs)
    {
      const std::string str = inArgs.propGetString(kOfxImageEffectPropBehaviourWhenUnlicensed, 0, false);
      if (str == kOfxUnlicensedContinue) {
        return eUnlicensedBehaviourContinue;
      } else if (str == kOfxUnlicensedFail) {
        return eUnlicensedBehaviourFail;
      }
      return eUnlicensedBehaviourNotSet;
    }

    /** @brief Fetches the arguments used in a render action 'inargs' property set into a POD struct */
    static void
      getRenderActionArguments(RenderArguments &args,  OFX::PropertySet inArgs)
    {
      args.isThumbnailRender = getIsThumbnailRender(inArgs);
      args.isNoSpatialAwareness = getIsNoSpatialAwareness(inArgs);
      args.behaviourWhenUnlicensed = getBehaviourWhenUnlicensed(inArgs);
      // Metal textures (not in OFX 1.5.1): "This property is in the inArgs of kOfxImageEffectActionRender,
      // kOfxImageEffectActionBeginSequenceRender and kOfxImageEffectActionEndSequenceRender."
      args.isEnabledMetalTextureRender = inArgs.propGetInt(kOfxImageEffectPropMetalTextureEnabled, false) != 0;
      args.time = inArgs.propGetDouble(kOfxPropTime);

      args.renderScale.x = args.renderScale.y = 1.;
      inArgs.propGetDoubleN(kOfxImageEffectPropRenderScale, &args.renderScale.x, 2);

      args.renderWindow.x1 = args.renderWindow.y1 = args.renderWindow.x2 = args.renderWindow.y2 = 0;
      inArgs.propGetIntN(kOfxImageEffectPropRenderWindow, &args.renderWindow.x1, 4);

      args.isEnabledOpenCLRender = inArgs.propGetInt(kOfxImageEffectPropOpenCLEnabled, false) != 0;
      args.isEnabledCudaRender   = inArgs.propGetInt(kOfxImageEffectPropCudaEnabled, false) != 0;
      args.isEnabledMetalRender  = inArgs.propGetInt(kOfxImageEffectPropMetalEnabled, false) != 0;
      args.pOpenCLCmdQ           = inArgs.propGetPointer(kOfxImageEffectPropOpenCLCommandQueue, false);
      args.pCudaStream           = inArgs.propGetPointer(kOfxImageEffectPropCudaStream, false);
      args.pMetalCmdQ            = inArgs.propGetPointer(kOfxImageEffectPropMetalCommandQueue, false);

#ifdef OFX_SUPPORTS_OPENGLRENDER
      // Don't throw an exception if the following inArgs are not present.
      // OpenGL rendering appeared in OFX 1.3
      args.openGLEnabled = inArgs.propGetInt(kOfxImageEffectPropOpenGLEnabled, false) != 0;
#ifdef OFX_EXTENSIONS_NATRON
      args.openGLContextData = args.openGLEnabled ? inArgs.propGetPointer(kNatronOfxImageEffectPropOpenGLContextData, false) : NULL;
#endif
#endif

      // Don't throw an exception if the following inArgs are not present:
      // They appeared in OFX 1.2.
      args.sequentialRenderStatus = inArgs.propGetInt(kOfxImageEffectPropSequentialRenderStatus, false) != 0;
      args.interactiveRenderStatus = inArgs.propGetInt(kOfxImageEffectPropInteractiveRenderStatus, false) != 0;

      // kOfxImageEffectPropRenderQualityDraft appeared in OFX 1.4
      args.renderQualityDraft = inArgs.propGetInt(kOfxImageEffectPropRenderQualityDraft, false) != 0;

#ifdef OFX_EXTENSIONS_NUKE
      args.renderView = 0; // to support both Nuke and Vegas
#endif

#ifdef OFX_EXTENSIONS_VEGAS
      args.viewsToRender = inArgs.propGetInt(kOfxImageEffectPropViewsToRender, 0, false);
      args.renderView = inArgs.propGetInt(kOfxImageEffectPropRenderView, 0, false);
#endif
        
#ifdef OFX_EXTENSIONS_NUKE
      if (args.renderView == 0) {
        args.renderView = inArgs.propGetInt(kFnOfxImageEffectPropView, 0, false);
      }
      int numPlanes = inArgs.propGetDimension(kOfxImageEffectPropRenderPlanes, false);
      for (int i = 0; i < numPlanes; ++i) {
        args.planes.push_back(inArgs.propGetString(kOfxImageEffectPropRenderPlanes, i, false));
      }
      if (args.planes.empty()) {
        // a host without the multi-plane extension (e.g. OFX 1.4) renders the colour plane
        args.planes.push_back(kFnOfxImagePlaneColour);
      }
#endif

      args.fieldToRender = eFieldNone;
      std::string str = inArgs.propGetString(kOfxImageEffectPropFieldToRender);
      try {
        args.fieldToRender = mapStrToFieldEnum(str);
      }
      catch (const std::invalid_argument&) {
        OFX::Log::error(true, "Unknown field to render '%s'", str.c_str());
      }

#ifdef OFX_EXTENSIONS_VEGAS
      if (args.renderQualityDraft) { // OFX 1.4 property wins over Vegas extension
        args.renderQuality = eVegasRenderQualityDraft;
      } else {
        args.renderQuality = eVegasRenderQualityBest;
        std::string strQuality = inArgs.propGetString(kOfxImageEffectPropRenderQuality, /*throwOnFailure*/false);
        try {
          args.renderQuality = mapToVegasRenderQualityEnum(strQuality);
        } catch (const std::invalid_argument&) {
          // dud field?
          OFX::Log::error(true, "Unknown render quality '%s'", strQuality.c_str());
        }
      }
#endif
    }

    /** @brief Library side render action, fetches relevant properties and calls the client code */
    static
    void
      renderAction(OfxImageEffectHandle handle, OFX::PropertySet inArgs)
    {
      ImageEffect *effectInstance = retrieveImageEffectPointer(handle);
      RenderArguments args;

      // get the arguments 
      getRenderActionArguments(args, inArgs);

      // and call the plugin client render code
      effectInstance->render(args);
    }

    /** @brief Library side render begin sequence render action, fetches relevant properties and calls the client code */
    static
    void
      beginSequenceRenderAction(OfxImageEffectHandle handle, OFX::PropertySet inArgs)
    {
      ImageEffect *effectInstance = retrieveImageEffectPointer(handle);

      BeginSequenceRenderArguments args;
      args.isThumbnailRender = getIsThumbnailRender(inArgs);
      args.isNoSpatialAwareness = getIsNoSpatialAwareness(inArgs);
      args.behaviourWhenUnlicensed = getBehaviourWhenUnlicensed(inArgs);
      // Metal textures: as in the Render inArgs
      args.isEnabledMetalTextureRender = inArgs.propGetInt(kOfxImageEffectPropMetalTextureEnabled, false) != 0;

      args.frameRange.min = args.frameRange.max = 0.;
      inArgs.propGetDoubleN(kOfxImageEffectPropFrameRange, &args.frameRange.min, 2);

      args.frameStep      = inArgs.propGetDouble(kOfxImageEffectPropFrameStep, 0);

      args.renderScale.x = args.renderScale.y = 1.;
      inArgs.propGetDoubleN(kOfxImageEffectPropRenderScale, &args.renderScale.x, 2);

      args.isEnabledOpenCLRender = inArgs.propGetInt(kOfxImageEffectPropOpenCLEnabled, false) != 0;
      args.isEnabledCudaRender   = inArgs.propGetInt(kOfxImageEffectPropCudaEnabled, false) != 0;
      args.isEnabledMetalRender  = inArgs.propGetInt(kOfxImageEffectPropMetalEnabled, false) != 0;
      args.pOpenCLCmdQ           = inArgs.propGetPointer(kOfxImageEffectPropOpenCLCommandQueue, false);
      args.pCudaStream           = inArgs.propGetPointer(kOfxImageEffectPropCudaStream, false);
      args.pMetalCmdQ            = inArgs.propGetPointer(kOfxImageEffectPropMetalCommandQueue, false);

#ifdef OFX_SUPPORTS_OPENGLRENDER
      // Don't throw an exception if the following inArgs are not present.
      // OpenGL rendering appeared in OFX 1.3
      args.openGLEnabled = inArgs.propGetInt(kOfxImageEffectPropOpenGLEnabled, false) != 0;
#ifdef OFX_EXTENSIONS_NATRON
      args.openGLContextData = args.openGLEnabled ? inArgs.propGetPointer(kNatronOfxImageEffectPropOpenGLContextData, false) : NULL;
#endif
#endif
      args.isInteractive = inArgs.propGetInt(kOfxPropIsInteractive) != 0;
      // Don't throw an exception if the following inArgs are not present:
      // They appeared in OFX 1.2
      args.sequentialRenderStatus = inArgs.propGetInt(kOfxImageEffectPropSequentialRenderStatus, false) != 0;
      args.interactiveRenderStatus = inArgs.propGetInt(kOfxImageEffectPropInteractiveRenderStatus, false) != 0;

      // kOfxImageEffectPropRenderQualityDraft appeared in OFX 1.4
      args.renderQualityDraft = inArgs.propGetInt(kOfxImageEffectPropRenderQualityDraft, false) != 0;

#ifdef OFX_EXTENSIONS_NUKE
      args.view = inArgs.propGetInt(kFnOfxImageEffectPropView, 0, false);
#endif

      // and call the plugin client render code
      effectInstance->beginSequenceRender(args);
    }

    /** @brief Library side render begin sequence render action, fetches relevant properties and calls the client code */
    static
    void
      endSequenceRenderAction(OfxImageEffectHandle handle, OFX::PropertySet inArgs)
    {
      ImageEffect *effectInstance = retrieveImageEffectPointer(handle);

      EndSequenceRenderArguments args;
      // Metal textures: as in the Render inArgs
      args.isEnabledMetalTextureRender = inArgs.propGetInt(kOfxImageEffectPropMetalTextureEnabled, false) != 0;

      // as in beginSequenceRenderAction, but not thrown if absent: Support didn't read them before
      // (#443), so a host that omits them worked
      args.frameRange.min = args.frameRange.max = 0.;
      inArgs.propGetDoubleN(kOfxImageEffectPropFrameRange, &args.frameRange.min, 2, false);
      args.frameStep = inArgs.propGetDouble(kOfxImageEffectPropFrameStep, 0, false);

      args.isEnabledOpenCLRender = inArgs.propGetInt(kOfxImageEffectPropOpenCLEnabled, false) != 0;
      args.isEnabledCudaRender   = inArgs.propGetInt(kOfxImageEffectPropCudaEnabled, false) != 0;
      args.isEnabledMetalRender  = inArgs.propGetInt(kOfxImageEffectPropMetalEnabled, false) != 0;
      args.pOpenCLCmdQ           = inArgs.propGetPointer(kOfxImageEffectPropOpenCLCommandQueue, false);
      args.pCudaStream           = inArgs.propGetPointer(kOfxImageEffectPropCudaStream, false);
      args.pMetalCmdQ            = inArgs.propGetPointer(kOfxImageEffectPropMetalCommandQueue, false);
      args.renderScale.x = args.renderScale.y = 1.;
      inArgs.propGetDoubleN(kOfxImageEffectPropRenderScale, &args.renderScale.x, 2);

#ifdef OFX_SUPPORTS_OPENGLRENDER
      // Don't throw an exception if the following inArgs are not present.
      // OpenGL rendering appeared in OFX 1.3
      args.openGLEnabled = inArgs.propGetInt(kOfxImageEffectPropOpenGLEnabled, false) != 0;
#ifdef OFX_EXTENSIONS_NATRON
      args.openGLContextData = args.openGLEnabled ? inArgs.propGetPointer(kNatronOfxImageEffectPropOpenGLContextData, false) : NULL;
#endif
#endif
      args.isInteractive = inArgs.propGetInt(kOfxPropIsInteractive) != 0;
      // Don't throw an exception if the following inArgs are not present:
      // They appeared in OFX 1.2
      args.sequentialRenderStatus = inArgs.propGetInt(kOfxImageEffectPropSequentialRenderStatus, false) != 0;
      args.interactiveRenderStatus = inArgs.propGetInt(kOfxImageEffectPropInteractiveRenderStatus, false) != 0;

      // kOfxImageEffectPropRenderQualityDraft appeared in OFX 1.4
      args.renderQualityDraft = inArgs.propGetInt(kOfxImageEffectPropRenderQualityDraft, false) != 0;

#ifdef OFX_EXTENSIONS_NUKE
      args.view = inArgs.propGetInt(kFnOfxImageEffectPropView, 0, false);
#endif
        
      // and call the plugin client render code
      effectInstance->endSequenceRender(args);
    }


    /** @brief Fetches the arguments used in a isIdentity action 'inargs' property set into a POD struct */
    static void
      getIsIdentityActionArguments(IsIdentityArguments &args,  OFX::PropertySet inArgs)
    {
      args.isThumbnailRender = getIsThumbnailRender(inArgs);
      args.time = inArgs.propGetDouble(kOfxPropTime);

      args.renderScale.x = args.renderScale.y = 1.;
      inArgs.propGetDoubleN(kOfxImageEffectPropRenderScale, &args.renderScale.x, 2);

      args.renderWindow.x1 = args.renderWindow.y1 = args.renderWindow.x2 = args.renderWindow.y2 = 0;
      inArgs.propGetIntN(kOfxImageEffectPropRenderWindow, &args.renderWindow.x1, 4);

#ifdef OFX_EXTENSIONS_NUKE
      args.view = inArgs.propGetInt(kFnOfxImageEffectPropView, 0, false);
      args.plane = inArgs.propGetString(kOfxImageEffectPropIdentityPlane, 0, false);
#endif
        
      args.fieldToRender = eFieldNone; // the default if the host's value is invalid (ES.20)
      std::string str = inArgs.propGetString(kOfxImageEffectPropFieldToRender);
      try {
        args.fieldToRender = mapStrToFieldEnum(str);
      }
      catch (const std::invalid_argument&) {
        OFX::Log::error(true, "Unknown field to render '%s'", str.c_str());
      }
    }

    /** @brief Library side render begin sequence render action, fetches relevant properties and calls the client code */
    static
    bool
      isIdentityAction(OfxImageEffectHandle handle, OFX::PropertySet inArgs, OFX::PropertySet &outArgs)
    {
      ImageEffect *effectInstance = retrieveImageEffectPointer(handle);
      IsIdentityArguments args;

      // get the arguments 
      getIsIdentityActionArguments(args, inArgs);

      // and call the plugin client isIdentity code
      Clip *identityClip = 0;
      double identityTime = args.time;
#ifdef OFX_EXTENSIONS_NUKE
      int identityView = args.view;
      std::string identityPlane = args.plane;
#endif
      bool v = effectInstance->isIdentity(args, identityClip, identityTime
#ifdef OFX_EXTENSIONS_NUKE
                                          , identityView, identityPlane
#endif
                                          );

      if(v && identityClip) {
        outArgs.propSetString(kOfxPropName, identityClip->name());
        outArgs.propSetDouble(kOfxPropTime, identityTime);
#ifdef OFX_EXTENSIONS_NUKE
        outArgs.propSetInt(kFnOfxImageEffectPropView, identityView, 0, false);
        outArgs.propSetString(kOfxImageEffectPropIdentityPlane, identityPlane, 0, false);
#endif
        return true;
      }
      return false;
    }

    /** @brief Library side get region of definition function */
    static
    bool
      regionOfDefinitionAction(OfxImageEffectHandle handle, OFX::PropertySet inArgs, OFX::PropertySet &outArgs)
    {
      ImageEffect *effectInstance = retrieveImageEffectPointer(handle);
      RegionOfDefinitionArguments args;
      args.isThumbnailRender = getIsThumbnailRender(inArgs);

      args.renderScale.x = args.renderScale.y = 1.;
      inArgs.propGetDoubleN(kOfxImageEffectPropRenderScale, &args.renderScale.x, 2);

      args.time = inArgs.propGetDouble(kOfxPropTime);

#ifdef OFX_EXTENSIONS_NUKE
      args.view = inArgs.propGetInt(kFnOfxImageEffectPropView, 0, false);
#endif
        
      // and call the plugin client code
      OfxRectD rod;
      bool v = effectInstance->getRegionOfDefinition(args, rod);

      if(v) {
        outArgs.propSetDoubleN(kOfxImageEffectPropRegionOfDefinition, &rod.x1, 4);
        return true;
      }
      return false;
    }

    /** @brief find the descriptor stored by kOfxImageEffectActionDescribeInContext for this plugin and context.

        Uses find() rather than operator[], which would insert a NULL entry (and then crash) if the
        descriptor is missing. Lookups must not modify the map, since they happen on render threads. */
    static
    ImageEffectDescriptor*
      getEffectDescriptor(const char* plugname, unsigned int majorVersion, unsigned int minorVersion, ContextEnum context)
    {
      OFX::Private::VersionIDKey key;
      key.id = plugname;
      key.majorVersion = majorVersion;
      key.minorVersion = minorVersion;
      EffectDescriptorMap::const_iterator it = gEffectDescriptors.find(key);
      if (it != gEffectDescriptors.end()) {
        EffectContextMap::const_iterator it2 = it->second.find(context);
        if (it2 != it->second.end() && it2->second) {
          return it2->second;
        }
      }
      OFX::Log::error(true, "No descriptor for plugin '%s' %u.%u in context %d: kOfxImageEffectActionDescribeInContext was not called for this context.", plugname, majorVersion, minorVersion, (int)context);
      throw OFX::Exception::Suite(kOfxStatFailed);
    }

    /** @brief Library side get regions of interest function */
    static
    bool
      regionsOfInterestAction(OfxImageEffectHandle handle, OFX::PropertySet inArgs, OFX::PropertySet &outArgs, const char* plugname, unsigned int majorVersion, unsigned int minorVersion)
    {
      /** @brief local class to set the roi of a clip */
      class LOCAL ActualROISetter : public OFX::RegionOfInterestSetter {
        OFX::PropertySet &outArgs_;
        bool doneSomething_;
        const std::map<std::string, std::string>& clipROIPropNames_;
      public :
        /** @brief ctor */
        ActualROISetter(OFX::PropertySet &args, const std::map<std::string, std::string>& clipROIPropNames) 
          : outArgs_(args)
          , doneSomething_(false) 
          , clipROIPropNames_(clipROIPropNames)
        { }

        /** @brief did we set something ? */
        bool didSomething(void) const {return doneSomething_;}

        /** @brief set the RoI of the clip */
        virtual void setRegionOfInterest(const Clip &clip, const OfxRectD &roi)
        {
          std::map<std::string, std::string>::const_iterator it = clipROIPropNames_.find(clip.name());
          if(it==clipROIPropNames_.end())
            throw(Exception::PropertyUnknownToHost(clip.name().c_str()));

          // construct the name of the property
          const std::string& propName = it->second;

          // and set it
          outArgs_.propSetDoubleN(propName.c_str(), &roi.x1, 4);

          // and record the face we have done something
          doneSomething_ = true;
        }
      }; // end of local class

      // fetch our effect pointer 
      ImageEffect *effectInstance = retrieveImageEffectPointer(handle);
      RegionsOfInterestArguments args;
      args.isThumbnailRender = getIsThumbnailRender(inArgs);

      // fetch in arguments from the prop handle
      args.renderScale.x = args.renderScale.y = 1.;
      inArgs.propGetDoubleN(kOfxImageEffectPropRenderScale, &args.renderScale.x, 2);

      args.regionOfInterest.x1 = args.regionOfInterest.y1 = args.regionOfInterest.x2 = args.regionOfInterest.y2 = 0.;
      inArgs.propGetDoubleN(kOfxImageEffectPropRegionOfInterest, &args.regionOfInterest.x1, 4);

      args.time = inArgs.propGetDouble(kOfxPropTime);
        
#ifdef OFX_EXTENSIONS_NUKE
      args.view = inArgs.propGetInt(kFnOfxImageEffectPropView, 0, false);
#endif

      // make a roi setter object
      ActualROISetter setRoIs(outArgs, getEffectDescriptor(plugname, majorVersion, minorVersion, effectInstance->getContext())->getClipROIPropNames());

      // and call the plugin client code
      effectInstance->getRegionsOfInterest(args, setRoIs);

      // did we do anything ?
      if(setRoIs.didSomething()) 
        return true;
      return false;
    }

    /** @brief Library side frames needed action */
    static
    bool
      framesNeededAction(OfxImageEffectHandle handle, OFX::PropertySet inArgs, OFX::PropertySet &outArgs, const char* plugname,  unsigned int majorVersion, unsigned int minorVersion)
    {
      /** @brief local class to set the frames needed from a clip */
      class LOCAL ActualSetter : public OFX::FramesNeededSetter {
        OFX::PropertySet &outArgs_;                                  /**< @brief property set to set values in */
        std::map<std::string, std::vector<OfxRangeD> > frameRanges_;  /**< @brief map holding a bunch of frame ranges, one for each clip */
        const std::map<std::string, std::string>& _clipFrameRangePropNames;
      public :
        /** @brief ctor */
        ActualSetter(OFX::PropertySet &args, const std::map<std::string, std::string>& clipFrameRangePropNames) 
          : outArgs_(args), _clipFrameRangePropNames(clipFrameRangePropNames) 
        { }

        /** @brief set the RoI of the clip */
        virtual void setFramesNeeded(const Clip &clip, const OfxRangeD &range) 
        {
          // insert this into the vector which is in the map
          frameRanges_[clip.name()].push_back(range);
        }

        /** @brief write frameRanges_ back to the property set */
        bool setOutProperties(void) 
        {
          bool didSomething = false;

          std::map<std::string, std::vector<OfxRangeD> >::iterator i;

          for(i = frameRanges_.begin(); i != frameRanges_.end(); ++i) {
            if(i->first != kOfxImageEffectOutputClipName) {
              didSomething = true;

              // Make the property name we are setting
              const std::map<std::string, std::string>::const_iterator it = _clipFrameRangePropNames.find(i->first);
              if(it==_clipFrameRangePropNames.end())
                throw(Exception::PropertyUnknownToHost(i->first.c_str()));

              const std::string& propName = it->second;

              // fetch the list of frame ranges
              std::vector<OfxRangeD> &clipRange = i->second;
              std::vector<OfxRangeD>::iterator j;
              int n = 0;

              // The host may not have the property if the clip is not connected (Resolve).
              // Just proceed to the next clip.
              if (outArgs_.propExists(propName.c_str())) {
              // and set 'em
              for(j = clipRange.begin(); j < clipRange.end(); ++j) {
                outArgs_.propSetDouble(propName.c_str(), j->min, n++);
                outArgs_.propSetDouble(propName.c_str(), j->max, n++);
              }
              }
            }
          }

          return didSomething;
        }

      }; // end of local class

      // fetch our effect pointer 
      ImageEffect *effectInstance = retrieveImageEffectPointer(handle);
      FramesNeededArguments args;
      args.isThumbnailRender = getIsThumbnailRender(inArgs);

      // fetch in arguments from the prop handle
      args.time = inArgs.propGetDouble(kOfxPropTime);

      // make a roi setter object
      ActualSetter setFrames(outArgs, getEffectDescriptor(plugname, majorVersion, minorVersion, effectInstance->getContext())->getClipFrameRangePropNames());

      // and call the plugin client code
      effectInstance->getFramesNeeded(args, setFrames);

      // Write it back to the properties and see if we set anything
      if(setFrames.setOutProperties()) 
        return true;
      return false;
    }

    /** @brief Library side get regions of interest function */
    static
    bool
      getTimeDomainAction(OfxImageEffectHandle handle, OFX::PropertySet &outArgs)
    {
      // fetch our effect pointer 
      ImageEffect *effectInstance = retrieveImageEffectPointer(handle);

      // we can only be a general context effect, so check that this is true
#ifdef OFX_EXTENSIONS_TUTTLE
      OFX::Log::error(effectInstance->getContext() != eContextGeneral &&
                      effectInstance->getContext() != eContextReader &&
                      effectInstance->getContext() != eContextGenerator, "Calling kOfxImageEffectActionGetTimeDomain on an effect that is not a 'general', 'reader' or 'generator' context effect.");
#else
      OFX::Log::error(effectInstance->getContext() != eContextGeneral, "Calling kOfxImageEffectActionGetTimeDomain on an effect that is not a general context effect.");
#endif

      OfxRangeD timeDomain;

      // and call the plugin client code
      bool v = effectInstance->getTimeDomain(timeDomain);

      if(v) {
        outArgs.propSetDoubleN(kOfxImageEffectPropFrameRange, &timeDomain.min, 2);
      }

      return v;
    }

    /** @brief Library side kOfxImageEffectActionGetOutputColourspace function (OFX 1.5 colour management) */
    static
    bool
      getOutputColourspaceAction(OfxImageEffectHandle handle, OFX::PropertySet &inArgs, OFX::PropertySet &outArgs)
    {
      ImageEffect *effectInstance = retrieveImageEffectPointer(handle);

      GetOutputColourspaceArguments args;
      const int n = inArgs.propGetDimension(kOfxImageClipPropPreferredColourspaces, false);
      for (int i = 0; i < n; ++i) {
        args.preferredColourspaces.push_back(inArgs.propGetString(kOfxImageClipPropPreferredColourspaces, i, false));
      }

      std::string colourspace;
      if (!effectInstance->getOutputColourspace(args, colourspace)) {
        return false;
      }
      outArgs.propSetString(kOfxImageClipPropColourspace, colourspace);
      return true;
    }

#ifdef OFX_SUPPORTS_OPENGLRENDER
    /** @brief Library side context attached function */
    static
    void
      contextAttachedAction(OfxImageEffectHandle handle, [[maybe_unused]] OFX::PropertySet &outArgs)
    {
      // fetch our effect pointer 
      ImageEffect *effectInstance = retrieveImageEffectPointer(handle);

      bool createContextData = false;
#ifdef OFX_EXTENSIONS_NATRON
      createContextData = outArgs.propGetDimension(kNatronOfxImageEffectPropOpenGLContextData, false) > 0; // don't throw if the host does not support it
#endif

      // and call the plugin client code
      [[maybe_unused]] void* v = effectInstance->contextAttached(createContextData);

#ifdef OFX_EXTENSIONS_NATRON
      if(v) {
        outArgs.propSetPointer(kNatronOfxImageEffectPropOpenGLContextData, v, false); // don't throw if the host does not support it
      }
#endif
    }

    /** @brief Library side context attached function */
    static
    void
      contextDetachedAction(OfxImageEffectHandle handle, [[maybe_unused]] OFX::PropertySet inArgs)
    {
      ImageEffect *effectInstance = retrieveImageEffectPointer(handle);

#ifdef OFX_EXTENSIONS_NATRON
      void* contextData = inArgs.propGetPointer(kNatronOfxImageEffectPropOpenGLContextData, false);
#else
      void* contextData = NULL;
#endif

      // and call the plugin client code
      effectInstance->contextDetached(contextData);
    }
#endif

    /** @brief Library side get regions of interest function */
    static
    bool
      clipPreferencesAction(OfxImageEffectHandle handle, OFX::PropertySet &outArgs, const char* plugname, unsigned int majorVersion, unsigned int minorVersion)
    {
      // fetch our effect pointer 
      ImageEffect *effectInstance = retrieveImageEffectPointer(handle);

      // set up our clip preferences setter
      ImageEffectDescriptor* desc = getEffectDescriptor(plugname, majorVersion, minorVersion, effectInstance->getContext());
      ClipPreferencesSetter prefs(outArgs, desc->getClipDepthPropNames(), desc->getClipComponentPropNames(), desc->getClipPARPropNames());

      // and call the plug-in client code
      effectInstance->getClipPreferences(prefs);

      // did we do anything ?
      if(prefs.didSomething()) 
        return true;
      return false;
    }

    /** @brief Library side begin instance changed action */
    static
    void
      beginInstanceChangedAction(OfxImageEffectHandle handle, OFX::PropertySet inArgs)
    {
      ImageEffect *effectInstance = retrieveImageEffectPointer(handle);

      std::string reasonStr = inArgs.propGetString(kOfxPropChangeReason);
      InstanceChangeReason reason = mapToInstanceChangedReason(reasonStr);

      // and call the plugin client code
      effectInstance->beginChanged(reason);
    }

    /** @brief Library side instance changed action */
    static
    void
      instanceChangedAction(OfxImageEffectHandle handle, OFX::PropertySet inArgs)
    {
      ImageEffect *effectInstance = retrieveImageEffectPointer(handle);

      InstanceChangedArgs args;
      args.isThumbnailRender = getIsThumbnailRender(inArgs);

      // why did it change
      std::string reasonStr = inArgs.propGetString(kOfxPropChangeReason);
      args.reason = mapToInstanceChangedReason(reasonStr);
      args.time = inArgs.propGetDouble(kOfxPropTime);
      args.renderScale.x = args.renderScale.y = 1.;
      inArgs.propGetDoubleN(kOfxImageEffectPropRenderScale, &args.renderScale.x, 2);

      // what changed
      std::string changedType = inArgs.propGetString(kOfxPropType);
      std::string changedName = inArgs.propGetString(kOfxPropName);

      if(changedType == kOfxTypeParameter) {
        // and call the plugin client code
        effectInstance->changedParam(args, changedName);
      }
      else if(changedType == kOfxTypeClip) {
        // and call the plugin client code
        effectInstance->changedClip(args, changedName);
      }
      else {
        OFX::Log::error(true, "Instance Changed called with unknown type '%s' of object '%s'", changedType.c_str(), changedName.c_str());
      }
    }

    /** @brief Library side end instance changed action */
    static
    void
      endInstanceChangedAction(OfxImageEffectHandle handle, OFX::PropertySet inArgs)
    {
      ImageEffect *effectInstance = retrieveImageEffectPointer(handle);

      std::string reasonStr = inArgs.propGetString(kOfxPropChangeReason);
      InstanceChangeReason reason = mapToInstanceChangedReason(reasonStr);

      // and call the plugin client code
      effectInstance->endChanged(reason);
    }

#ifdef OFX_EXTENSIONS_VEGAS
    /** @brief Library side uplift vegas keyframe action */
    static
    void
      upliftVegasKeyframeAction(OfxImageEffectHandle handle, OFX::PropertySet inArgs)
    {
      ImageEffect *effectInstance = retrieveImageEffectPointer(handle);

      SonyVegasUpliftArguments upliftArgs(inArgs);

      upliftArgs.keyframeCount = inArgs.propGetDimension(kOfxPropVegasUpliftKeyframeData);
      upliftArgs.guidUplift = inArgs.propGetString(kOfxImageEffectPropVegasUpliftGUID);

      upliftArgs.commonData = inArgs.propGetPointer(kOfxPropVegasUpliftData, false);
      upliftArgs.commonDataSize = inArgs.propGetInt(kOfxPropVegasUpliftDataLength, false);

      // and call the plugin client code
      effectInstance->upliftVegasKeyframes(upliftArgs);
    }

    /** @brief Library side invoke About function */
    static
    bool
      invokeAbout(OfxImageEffectHandle handle, const char* /*plugname*/)
    {
      // fetch our effect pointer 
      ImageEffect *effectInstance = retrieveImageEffectPointer(handle);

      // and call the plug-in client code
      return effectInstance->invokeAbout();
    }

    /** @brief Library side invoke Help function */
    static
    bool
      invokeHelp(OfxImageEffectHandle handle, const char* /*plugname*/)
    {
      // fetch our effect pointer 
      ImageEffect *effectInstance = retrieveImageEffectPointer(handle);

      // and call the plug-in client code
      return effectInstance->invokeHelp();
    }
#endif
#ifdef OFX_EXTENSIONS_NUKE

    static
    bool
    getFrameViewsNeededAction(OfxImageEffectHandle handle, OFX::PropertySet inArgs, OFX::PropertySet &outArgs, const char* plugname, unsigned int majorVersion, unsigned int minorVersion)
    {
        ImageEffect *effectInstance = retrieveImageEffectPointer(handle);
        FrameViewsNeededArguments args;
        args.time = inArgs.propGetDouble(kOfxPropTime);
        args.view = inArgs.propGetInt(kFnOfxImageEffectPropView, 0, false);
        
        
        ImageEffectDescriptor* desc = getEffectDescriptor(plugname, majorVersion, minorVersion, effectInstance->getContext());
        FrameViewsNeededSetter setter(outArgs,desc->getClipFrameViewsPropNames());
        effectInstance->getFrameViewsNeeded(args,setter);
        if (setter.setOutProperties()) {
            return true;
        }
        return false;
    }
      
    static
    OfxStatus
    getClipComponentsAction(OfxImageEffectHandle handle, OFX::PropertySet inArgs, OFX::PropertySet &outArgs, const char* plugname, unsigned int majorVersion, unsigned int minorVersion)
    {
        ImageEffect *effectInstance = retrieveImageEffectPointer(handle);
        ClipComponentsArguments args;
        args.time = inArgs.propGetDouble(kOfxPropTime);
        args.view = inArgs.propGetInt(kFnOfxImageEffectPropView, 0, false);
        
        ImageEffectDescriptor* desc = getEffectDescriptor(plugname, majorVersion, minorVersion, effectInstance->getContext());
        ClipComponentsSetter setter(outArgs,desc->getClipPlanesPropNames());
        OfxStatus stat = effectInstance->getClipComponents(args,setter);
        if (!setter.setOutProperties()) {
            return kOfxStatReplyDefault;
        }
        return stat;
    }
      
    /** @brief Action called in place of a render to recover a transform matrix from an effect. */
    static
    bool
      getTransform(OfxImageEffectHandle handle, OFX::PropertySet inArgs, OFX::PropertySet &outArgs)
    {
      ImageEffect *effectInstance = retrieveImageEffectPointer(handle);
      TransformArguments args;

      // get the arguments 
      args.time = inArgs.propGetDouble(kOfxPropTime);

      args.renderScale.x = args.renderScale.y = 1.;
      inArgs.propGetDoubleN(kOfxImageEffectPropRenderScale, &args.renderScale.x, 2);

      // kOfxImageEffectPropRenderQualityDraft appeared in OFX 1.4
      args.renderQualityDraft = inArgs.propGetInt(kOfxImageEffectPropRenderQualityDraft, false) != 0;

      args.renderView = inArgs.propGetInt(kFnOfxImageEffectPropView, 0, false);

      std::string str = inArgs.propGetString(kOfxImageEffectPropFieldToRender);
      try {
        args.fieldToRender = eFieldBoth;
        args.fieldToRender = mapStrToFieldEnum(str);
      } catch (const std::invalid_argument&) {
        OFX::Log::error(true, "Unknown field to render '%s'", str.c_str());
      }

      // and call the plugin client getTransform code
      Clip *transformClip = 0;
      double transformMatrix[9];
      bool v = effectInstance->getTransform(args, transformClip, transformMatrix);

      if(v && transformClip) {
        outArgs.propSetString(kOfxPropName, transformClip->name());
        outArgs.propSetDoubleN(kFnOfxPropMatrix2D, transformMatrix, 9);
#ifdef OFX_EXTENSIONS_NATRON
        // only a host that reads it has the property in the out args
        if (gHostDescription.supportsTransformEdges) {
          outArgs.propSetInt(kNatronOfxImageEffectPropTransformEdges, static_cast<int>(args.transformEdges), false);
        }
#endif
        return true; // the transfrom and clip name were set and can be used to modify the named image appropriately
      }
      return false; // don't attempt to use the transform matrix, but render the image as per normal
    }
#endif

#ifdef OFX_EXTENSIONS_NATRON
    /** @brief Action called in place of a render to recover a distortion function from an effect. */
    static
    bool
      getInverseDistortion(OfxImageEffectHandle handle, OFX::PropertySet inArgs, OFX::PropertySet &outArgs)
    {
      ImageEffect *effectInstance = retrieveImageEffectPointer(handle);
      DistortionArguments args;

      // get the arguments 
      args.time = inArgs.propGetDouble(kOfxPropTime);

      args.renderScale.x = args.renderScale.y = 1.;
      inArgs.propGetDoubleN(kOfxImageEffectPropRenderScale, &args.renderScale.x, 2);

      // kOfxImageEffectPropRenderQualityDraft appeared in OFX 1.4
      args.renderQualityDraft = inArgs.propGetInt(kOfxImageEffectPropRenderQualityDraft, false) != 0;

      args.renderView = inArgs.propGetInt(kFnOfxImageEffectPropView, 0, false);

      std::string str = inArgs.propGetString(kOfxImageEffectPropFieldToRender);
      try {
        args.fieldToRender = eFieldBoth;
        args.fieldToRender = mapStrToFieldEnum(str);
      } catch (const std::invalid_argument&) {
        OFX::Log::error(true, "Unknown field to render '%s'", str.c_str());
      }

      // and call the plugin client getTransform code
      Clip *transformClip = 0;
      double transformMatrix[9] = {1, 0, 0, 0, 1, 0, 0, 0, 1};
      if ( effectInstance->getCanDistort() ) {
        OfxInverseDistortionFunctionV1 distortionFunc = NULL;
        void* distortionFunctionData = NULL;
        int distortionFunctionDataSize = 0;
        OfxInverseDistortionDataFreeFunctionV1 freeDataFunction = NULL;
        bool v = effectInstance->getInverseDistortion(args, transformClip, transformMatrix, &distortionFunc, &distortionFunctionData, &distortionFunctionDataSize, &freeDataFunction);

        if(v && transformClip) {
          outArgs.propSetString(kOfxPropName, transformClip->name());
          if (distortionFunc == NULL) {
            outArgs.propSetDoubleN(kOfxPropMatrix3x3, transformMatrix, 9);
          } else {
            outArgs.propSetPointer(kOfxPropInverseDistortionFunction, (void*)distortionFunc);
            outArgs.propSetPointer(kOfxPropInverseDistortionFunctionData, distortionFunctionData);
            outArgs.propSetInt(kOfxPropInverseDistortionFunctionDataSize, distortionFunctionDataSize);
            outArgs.propSetPointer(kOfxPropInverseDistortionDataFreeFunction, (void*)freeDataFunction);
          }
          return true; // the transfrom and clip name were set and can be used to modify the named image appropriately
        }
      } else {
        // effect can not distort, maybe it can transform?

        TransformArguments argsTransform = {
          args.time,
          args.renderScale,
          args.fieldToRender,
          args.renderQualityDraft,
          args.renderView
        };

        // get the transform in pixel coords using the legacy getTransform function, then convert it to canonical coords
        bool v = effectInstance->getTransform(argsTransform, transformClip, transformMatrix);

        // transform from pixel to canonical: this divides by the PAR and the render scale, which
        // the spec defines as positive. If they are not, the conversion would give infinities
        // and NaNs: don't use the transform, and render the image as per normal
        const double par = (v && transformClip) ? transformClip->getPixelAspectRatio() : 1.;
        if(v && transformClip && par > 0. && args.renderScale.x > 0. && args.renderScale.y > 0.) {
          outArgs.propSetString(kOfxPropName, transformClip->name());
          const bool fielded = args.fieldToRender == eFieldLower || args.fieldToRender == eFieldUpper;
          // FS = fielded ? 0.5 : 1.
          // canonical to pixel:
          // X' = (X * SX)/PAR -> multiply first column by SX/PAR
          // Y' = Y * SY * FS -> multiply second column by SY*FS
          // pixel to canonical:
          // X' = (X * PAR)/SX -> divide first line by SX/PAR
          // Y' = Y/(SY * FS) -> divide second line by SY*FS
          double fx = args.renderScale.x / par;
          double fy = args.renderScale.y * (fielded ? 0.5 : 1.);
          //transformMatrix[0] *= 1.;
          transformMatrix[1] *= fy/fx;
          transformMatrix[2] *= 1./fx;
          transformMatrix[3] *= fx/fy;
          //transformMatrix[4] *= 1.;
          transformMatrix[5] *= 1./fy;
          transformMatrix[6] *= fx;
          transformMatrix[7] *= fy;
          //transformMatrix[8] *= 1.;

          outArgs.propSetDoubleN(kOfxPropMatrix3x3, transformMatrix, 9);
          return true; // the transfrom and clip name were set and can be used to modify the named image appropriately
        }
      }
      return false; // don't attempt to use the distortion function, but render the image as per normal
    }
#endif

    /** @brief The main entry point for the plugin
    */
    OfxStatus mainEntryStr(const char    *actionRaw,
      const void    *handleRaw,
      OfxPropertySetHandle   inArgsRaw,
      OfxPropertySetHandle   outArgsRaw,
      const char* plugname)
    {
      if (!actionRaw) {
        // not an action (the spec's kOfxStatReplyDefault is for an action the plug-in doesn't
        // trap): a host error. Checked first: both Log::print("%s", NULL) and std::string(NULL)
        // are undefined behaviour.
        OFX::Log::error(true, "mainEntry: the requested action is a null pointer (plug-in '%s').", plugname ? plugname : "");
        return kOfxStatFailed;
      }
      OFX::Log::print("********************************************************************************");
      OFX::Log::print("START mainEntry (%s for %s)", actionRaw, plugname ? plugname : "");
      OFX::Log::indent();
      OfxStatus stat = kOfxStatReplyDefault;
      try {

        OfxPlugInfoMap::iterator it = plugInfoMap.find(plugname);
        if(it==plugInfoMap.end() || it->second._plug == NULL) {
          // e.g. an action was sent after kOfxActionUnload. Don't use a bare "throw;" here:
          // there is no active exception, so it would call std::terminate().
          OFX::Log::error(true, "Action '%s' sent to unknown or unloaded plugin '%s'.", actionRaw, plugname);
          throw OFX::Exception::Suite(kOfxStatFailed);
        }

        OFX::PluginFactory* factory = it->second._factory;

        // Cast the raw handle to be an image effect handle, because that is what it is
        OfxImageEffectHandle handle = (OfxImageEffectHandle) handleRaw;

        // Turn the arguments into wrapper objects to make our lives easier
        OFX::PropertySet inArgs(inArgsRaw);
        OFX::PropertySet outArgs(outArgsRaw);

        // turn the action into a std::string
        std::string action(actionRaw);

        // figure the actions
        if (action == kOfxActionLoad) {
          // call the support load function, param-less
          OFX::Private::loadAction(); 

          // call the plugin side load action, param-less
          try {
            factory->load();
          } catch (...) {
            try {
              OFX::Private::loadActionFailed();
            } catch (...) {
              // keep the original exception (and its status)
            }
            throw;
          }

          // got here, must be good
          stat = kOfxStatOK;
        }

        // figure the actions
        else if (action == kOfxActionUnload) {
          checkMainHandles(actionRaw, handleRaw, inArgsRaw, outArgsRaw, true, true, true);

          // call the plugin side unload action, param-less, should be called, eve if the stat above failed!
          factory->unload();

          // call the support unload function, param-less
          OFX::Private::unloadAction(plugname, it->second._plug->pluginVersionMajor, it->second._plug->pluginVersionMinor);

          // got here, must be good
          stat = kOfxStatOK;
        }

        else if(action == kOfxActionDescribe) {
          checkMainHandles(actionRaw, handleRaw, inArgsRaw, outArgsRaw, false, true, true);

          // make the plugin descriptor (owned here until it is stored, so that it doesn't leak if
          // the validation or the plug-in's describe throws)
          OFX::auto_ptr<ImageEffectDescriptor> desc(new ImageEffectDescriptor(handle));

          // validate the host
          OFX::Validation::validatePluginDescriptorProperties(fetchEffectProps(handle));

          //  and pass it to the plugin to do something with it

          factory->describe(*desc);

          // add it to our map
          OFX::Private::VersionIDKey key;
          key.id = it->first;
          key.majorVersion = it->second._plug->pluginVersionMajor;
          key.minorVersion = it->second._plug->pluginVersionMinor;
          setEffectDescriptor(key, eContextNone, desc.release());

          // got here, must be good
          stat = kOfxStatOK;
        }
        else if(action == kOfxImageEffectActionDescribeInContext) {
          checkMainHandles(actionRaw, handleRaw, inArgsRaw, outArgsRaw, false, false, true);

          // make the plugin descriptor and pass it to the plugin to do something with it (owned here
          // until it is stored, so that it doesn't leak if anything below throws)
          OFX::auto_ptr<ImageEffectDescriptor> desc(new ImageEffectDescriptor(handle));

          // figure the context and map it to an enum
          std::string contextStr = inArgs.propGetString(kOfxImageEffectPropContext);
          ContextEnum context = mapToContextEnum(contextStr);

          // validate the host. Not the defaults: "this may or may not be the same [handle] as passed
          // to kOfxActionDescribe", where the plug-in set the descriptor properties
          OFX::Validation::validatePluginDescriptorProperties(fetchEffectProps(handle), false);

          // call plugin describe in context
          factory->describeInContext(*desc, context);

          // add it to our map
          OFX::Private::VersionIDKey key;
          key.id = it->first;
          key.majorVersion = it->second._plug->pluginVersionMajor;
          key.minorVersion = it->second._plug->pluginVersionMinor;
          setEffectDescriptor(key, context, desc.release());

          // got here, must be good
          stat = kOfxStatOK;
        }
        else if(action == kOfxActionCreateInstance) {
          checkMainHandles(actionRaw, handleRaw, inArgsRaw, outArgsRaw, false, true, true);

          // fetch the effect props to figure the context
          PropertySet effectProps = fetchEffectProps(handle);

          // get the context and turn it into an enum
          std::string str = effectProps.propGetString(kOfxImageEffectPropContext);
          ContextEnum context = mapToContextEnum(str);

          // make the image effect instance for this context: from now on, the host's handle owns
          // it (kOfxPropInstanceData), until kOfxActionDestroyInstance
          ImageEffect *instance = factory->createInstance(handle, context);
          try {
            // validate the plugin handle's properties, set by the instance's constructor
            OFX::Validation::validatePluginInstanceProperties(fetchEffectProps(handle));
          } catch (...) {
            // the action fails: delete the instance, whose destructor clears kOfxPropInstanceData,
            // so that it neither leaks nor stays in the host's handle (E.6)
            delete instance;
            throw;
          }

          // got here, must be good
          stat = kOfxStatOK;
        }
        else if(action == kOfxActionDestroyInstance) {
          checkMainHandles(actionRaw, handleRaw, inArgsRaw, outArgsRaw, false, true, true);

          // fetch our pointer out of the props on the handle
          ImageEffect *instance = retrieveImageEffectPointer(handle);

          // kill it
          delete instance;

          // got here, must be good
          stat = kOfxStatOK;
        }
        else if(action == kOfxImageEffectActionRender) {
          checkMainHandles(actionRaw, handleRaw, inArgsRaw, outArgsRaw, false, false, true);

          // call the render action skin
          renderAction(handle, inArgs);

          // got here, must be good
          stat = kOfxStatOK;
        }
        else if(action == kOfxImageEffectActionBeginSequenceRender) {
          checkMainHandles(actionRaw, handleRaw, inArgsRaw, outArgsRaw, false, false, true);

          // call the begin render action skin
          beginSequenceRenderAction(handle, inArgs);
        }
        else if(action == kOfxImageEffectActionEndSequenceRender) {
          checkMainHandles(actionRaw, handleRaw, inArgsRaw, outArgsRaw, false, false, true);

          // call the begin render action skin
          endSequenceRenderAction(handle, inArgs);
        }
        else if(action == kOfxImageEffectActionIsIdentity) {
          checkMainHandles(actionRaw, handleRaw, inArgsRaw, outArgsRaw, false, false, false);

          // call the identity action, if it is, return OK
          if(isIdentityAction(handle, inArgs, outArgs))
            stat = kOfxStatOK;
        }
        else if(action == kOfxImageEffectActionGetRegionOfDefinition) {
          checkMainHandles(actionRaw, handleRaw, inArgsRaw, outArgsRaw, false, false, false);

          // call the rod action, return OK if it does something
          if(regionOfDefinitionAction(handle, inArgs, outArgs))
            stat = kOfxStatOK;
        }
        else if(action == kOfxImageEffectActionGetRegionsOfInterest) {
          checkMainHandles(actionRaw, handleRaw, inArgsRaw, outArgsRaw, false, false, false);

          // call the RoI action, return OK if it does something
          if(regionsOfInterestAction(handle, inArgs, outArgs, plugname, it->second._plug->pluginVersionMajor, it->second._plug->pluginVersionMinor))
            stat = kOfxStatOK;
        }
        else if(action == kOfxImageEffectActionGetFramesNeeded) {
          checkMainHandles(actionRaw, handleRaw, inArgsRaw, outArgsRaw, false, false, false);

          // call the frames needed action, return OK if it does something
          if(framesNeededAction(handle, inArgs, outArgs, plugname, it->second._plug->pluginVersionMajor, it->second._plug->pluginVersionMinor))
            stat = kOfxStatOK;
        }
        else if(action == kOfxImageEffectActionGetClipPreferences) {
          checkMainHandles(actionRaw, handleRaw, inArgsRaw, outArgsRaw, false, true, false);

          // call the frames needed action, return OK if it does something
          if(clipPreferencesAction(handle, outArgs, plugname, it->second._plug->pluginVersionMajor, it->second._plug->pluginVersionMinor))
            stat = kOfxStatOK;
        }
        else if(action == kOfxActionPurgeCaches) {
          checkMainHandles(actionRaw, handleRaw, inArgsRaw, outArgsRaw, false, true, true);

          // fetch our pointer out of the props on the handle
          ImageEffect *instance = retrieveImageEffectPointer(handle);

          // purge 'em
          instance->purgeCaches();
        }
        else if(action == kOfxActionSyncPrivateData) {
          checkMainHandles(actionRaw, handleRaw, inArgsRaw, outArgsRaw, false, true, true);

          // fetch our pointer out of the props on the handle
          ImageEffect *instance = retrieveImageEffectPointer(handle);

          // and sync it
          instance->syncPrivateData();
        }
        else if(action == kOfxImageEffectActionGetTimeDomain) {
          checkMainHandles(actionRaw, handleRaw, inArgsRaw, outArgsRaw, false, true, false);

          // call the get time domain action
          if(getTimeDomainAction(handle, outArgs))
            stat = kOfxStatOK;
        }
        else if(action == kOfxImageEffectActionGetOutputColourspace) {
          checkMainHandles(actionRaw, handleRaw, inArgsRaw, outArgsRaw, false, false, false);

          // OFX 1.5 colour management: ReplyDefault means "use the colourspace of the first input clip"
          if(getOutputColourspaceAction(handle, inArgs, outArgs))
            stat = kOfxStatOK;
        }
        else if(action == kOfxActionBeginInstanceChanged) {
          checkMainHandles(actionRaw, handleRaw, inArgsRaw, outArgsRaw, false, false, true);

          // call the begin instance changed action
          beginInstanceChangedAction(handle, inArgs);
        }
        else if(action == kOfxActionInstanceChanged) {
          checkMainHandles(actionRaw, handleRaw, inArgsRaw, outArgsRaw, false, false, true);

          // call the instance changed action
          instanceChangedAction(handle, inArgs);
        }
        else if(action == kOfxActionEndInstanceChanged) {
          checkMainHandles(actionRaw, handleRaw, inArgsRaw, outArgsRaw, false, false, true);

          // call the end instance changed action
          endInstanceChangedAction(handle, inArgs);
        }
        else if(action == kOfxActionBeginInstanceEdit) {
          checkMainHandles(actionRaw, handleRaw, inArgsRaw, outArgsRaw, false, true, true);

          // fetch our pointer out of the props on the handle
          ImageEffect *instance = retrieveImageEffectPointer(handle);

          // call the begin edit function
          instance->beginEdit();
        }
        else if(action == kOfxActionEndInstanceEdit) {
          checkMainHandles(actionRaw, handleRaw, inArgsRaw, outArgsRaw, false, true, true);

          // fetch our pointer out of the props on the handle
          ImageEffect *instance = retrieveImageEffectPointer(handle);

          // call the end edit function
          instance->endEdit();
        }
#ifdef OFX_SUPPORTS_OPENGLRENDER
        else if(action == kOfxActionOpenGLContextAttached) {
          checkMainHandles(actionRaw, handleRaw, inArgsRaw, outArgsRaw, false, true, true);

          // call the context attached action
          contextAttachedAction(handle, outArgs);
        }
        else if(action == kOfxActionOpenGLContextDetached) {
          checkMainHandles(actionRaw, handleRaw, inArgsRaw, outArgsRaw, false, true, true);

          // call the context detached action
          contextDetachedAction(handle, inArgs);
        }
#endif
#ifdef OFX_SUPPORTS_DIALOG
        else if(action == kOfxActionDialog) {
          checkMainHandles(actionRaw, handleRaw, inArgsRaw, outArgsRaw, false, false, true);

          // fetch our pointer out of the props on the handle
          ImageEffect *instance = retrieveImageEffectPointer(handle);

          void* instanceData = inArgs.propGetPointer(kOfxPropInstanceData);

          // need to throw something here
          if (!instanceData) {
            throwSuiteStatusException(kOfxStatErrBadHandle);
          }
          // call the dialog action (user_data is in the raw handle)
          instance->dialog(instanceData);
        }
#endif
#ifdef OFX_EXTENSIONS_VEGAS
        else if(action == kOfxImageEffectActionVegasKeyframeUplift) {
          checkMainHandles(actionRaw, handleRaw, inArgsRaw, outArgsRaw, false, false, true);

          // call the uplift vegas keyframes function
          upliftVegasKeyframeAction(handle, inArgs);
        }
        else if(action == kOfxImageEffectActionInvokeHelp) {
          checkMainHandles(actionRaw, handleRaw, inArgsRaw, outArgsRaw, false, true, true);

          // call the invoke help function
          if(invokeHelp(handle, plugname))
            stat = kOfxStatOK;
        }
        else if(action == kOfxImageEffectActionInvokeAbout) {
          checkMainHandles(actionRaw, handleRaw, inArgsRaw, outArgsRaw, false, true, true);

          // call the invoke help function
          if(invokeAbout(handle, plugname))
            stat = kOfxStatOK;
        }
#endif
#ifdef OFX_EXTENSIONS_NUKE
        else if(action == kFnOfxImageEffectActionGetClipComponents) {
          checkMainHandles(actionRaw, handleRaw, inArgsRaw, outArgsRaw, false, false, false);

          // call the clip components function, return OK if it does something
          // the spec is not clear as to whether it is allowed to do nothing but
          // this action should always be implemented for multi-planes effects.
          stat = getClipComponentsAction(handle, inArgs, outArgs, plugname, it->second._plug->pluginVersionMajor, it->second._plug->pluginVersionMinor);
        }
        else if(action == kFnOfxImageEffectActionGetFrameViewsNeeded) {
          checkMainHandles(actionRaw, handleRaw, inArgsRaw, outArgsRaw, false, false, false);

          // call the frames views needed action, return OK if it does something
          if (getFrameViewsNeededAction(handle, inArgs, outArgs, plugname, it->second._plug->pluginVersionMajor, it->second._plug->pluginVersionMinor)) {
              stat = kOfxStatOK;
          }
        }
        else if(action == kFnOfxImageEffectActionGetTransform) {
          checkMainHandles(actionRaw, handleRaw, inArgsRaw, outArgsRaw, false, false, false);

          // call the get transform function
          if(getTransform(handle, inArgs, outArgs))
            stat = kOfxStatOK;
        }
#endif
#ifdef OFX_EXTENSIONS_NATRON
        else if(action == kOfxImageEffectActionGetInverseDistortion) {
          checkMainHandles(actionRaw, handleRaw, inArgsRaw, outArgsRaw, false, false, false);

          // call the get transform function
          if(getInverseDistortion(handle, inArgs, outArgs))
            stat = kOfxStatOK;
        }
#endif

        else {
          // "the value kOfxStatReplyDefault is returned if the plug-in does not trap the action"
          OFX::Log::error(true, "Unknown action '%s'.", actionRaw);
        }
      }

      // catch suite exceptions
      catch (const OFX::Exception::Suite &ex)
      {
        OFX::Log::error(true, "Caught OFX::Exception::Suite: %s", ex.what());
#      ifdef DEBUG
        std::cout << "Caught OFX::Exception::Suite: " << ex.what() << std::endl;
#      endif
        stat = ex.status();
      }

      // catch host inadequate exceptions
      catch (const OFX::Exception::HostInadequate &e)
      {
        OFX::Log::error(true, "Caught OFX::Exception::HostInadequate: %s", e.what());
#      ifdef DEBUG
        std::cout << "Caught OFX::Exception::HostInadequate: " << e.what() << std::endl;
#      endif
        stat = kOfxStatErrMissingHostFeature;
      }

      // catch exception due to a property being unknown to the host, implies something wrong with host if not caught further down
      catch (const OFX::Exception::PropertyUnknownToHost &e)
      {
        OFX::Log::error(true, "Caught OFX::Exception::PropertyUnknownToHost: %s", e.what());
#      ifdef DEBUG
        std::cout << "Caught OFX::Exception::PropertyUnknownToHost: " << e.what() << std::endl;
#      endif
        stat = kOfxStatErrMissingHostFeature;
      }

      // catch memory
      catch (const std::bad_alloc&)
      {
        stat = kOfxStatErrMemory;
      }

      // catch a custom client exception, if defined
#ifdef OFX_CLIENT_EXCEPTION_TYPE
      catch (const OFX_CLIENT_EXCEPTION_TYPE &ex)
      {
        stat = OFX_CLIENT_EXCEPTION_HANDLER(ex, plugname);
      }
#endif
      // Catch anything else, unknown
      catch (const std::exception &e)
      {
        OFX::Log::error(true, "Caught std::exception: %s", e.what());
#      ifdef DEBUG
        std::cout << "Caught std::exception: " << e.what() << std::endl;
#      endif
        stat = kOfxStatFailed;
      }
      catch (...)
      {
        OFX::Log::error(true, "Caught unknown exception");
#      ifdef DEBUG
        std::cout << "Caught Unknown exception" << std::endl;
#      endif
        stat = kOfxStatFailed;
      }

      OFX::Log::outdent();
      OFX::Log::print("STOP mainEntry (%s for %s, returning %d=%s)\n", actionRaw, plugname ? plugname : "",
                      stat, mapStatusToString(stat));
      return stat;
    }      


    OfxStatus customParamInterpolationV1Entry(
      const void*            handleRaw,
      OfxPropertySetHandle   inArgsRaw,
      OfxPropertySetHandle   outArgsRaw)
    {
      OFX::Log::print("********************************************************************************");
      OFX::Log::print("START customParamInterpolationV1Entry");
      OFX::Log::indent();
      OfxStatus stat = kOfxStatReplyDefault;
#ifdef OFX_CLIENT_EXCEPTION_TYPE
      // the custom interpolation callback doesn't get the plug-in identifier (mainEntryStr's
      // plugname), so OFX_CLIENT_EXCEPTION_HANDLER gets an empty name here
      const char* plugname = "";
      (void)plugname; // OFX_CLIENT_EXCEPTION_HANDLER may not use it
#endif
      try {
        // Cast the raw handle to be an image effect handle, because that is what it is
        OfxImageEffectHandle handle = (OfxImageEffectHandle) handleRaw;

        // Turn the arguments into wrapper objects to make our lives easier
        OFX::PropertySet inArgs(inArgsRaw);
        OFX::PropertySet outArgs(outArgsRaw);

        ImageEffect *effectInstance = retrieveImageEffectPointer(handle);

        InterpolateCustomArgs interpArgs;

        interpArgs.time     = inArgs.propGetDouble(kOfxPropTime);
        interpArgs.value1   = inArgs.propGetString(kOfxParamPropCustomValue, 0);
        interpArgs.value2   = inArgs.propGetString(kOfxParamPropCustomValue, 1);
        interpArgs.keytime1 = inArgs.propGetDouble(kOfxParamPropInterpolationTime, 0);
        interpArgs.keytime2 = inArgs.propGetDouble(kOfxParamPropInterpolationTime, 1);
        interpArgs.amount   = inArgs.propGetDouble(kOfxParamPropInterpolationAmount);

        std::string paramName = inArgs.propGetString(kOfxPropName);

        // and call the plugin client code
        std::string output = effectInstance->interpolateCustomParam(interpArgs, paramName);

        outArgs.propSetString(kOfxParamPropCustomValue, output);

        // the value was interpolated and set: report success, not kOfxStatReplyDefault ("the action was ignored")
        stat = kOfxStatOK;
      }

      // catch suite exceptions
      catch (const OFX::Exception::Suite &ex)
      {
#      ifdef DEBUG
        std::cout << "Caught OFX::Exception::Suite" << std::endl;
#      endif
        stat = ex.status();
      }

      // catch host inadequate exceptions
      catch (const OFX::Exception::HostInadequate&)
      {
#      ifdef DEBUG
        std::cout << "Caught OFX::Exception::HostInadequate" << std::endl;
#      endif
        stat = kOfxStatErrMissingHostFeature;
      }

      // catch exception due to a property being unknown to the host, implies something wrong with host if not caught further down
      catch (const OFX::Exception::PropertyUnknownToHost&)
      {
#      ifdef DEBUG
        std::cout << "Caught OFX::Exception::PropertyUnknownToHost" << std::endl;
#      endif
        stat = kOfxStatErrMissingHostFeature;
      }

      // catch memory
      catch (const std::bad_alloc&)
      {
        stat = kOfxStatErrMemory;
      }

      // catch a custom client exception, if defined
#ifdef OFX_CLIENT_EXCEPTION_TYPE
      catch (const OFX_CLIENT_EXCEPTION_TYPE &ex)
      {
        stat = OFX_CLIENT_EXCEPTION_HANDLER(ex, plugname);
      }
#endif
      // Catch anything else, unknown
      catch (...)
      {
#      ifdef DEBUG
        std::cout << "Caught Unknown exception" << std::endl;
#      endif
        stat = kOfxStatFailed;
      }

      OFX::Log::outdent();
      OFX::Log::print("STOP customParamInterpolationV1Entry\n");
      return stat;
    }

    /** @brief The plugin function that gets passed the host structure. */
    void setHost(OfxHost *host)
    {
      gHost = host;
    }

  } // namespace Private

  /** @brief Fetch's a suite from the host and logs errors */
  const void * fetchSuite(const char *suiteName, int suiteVersion, bool optional)
  {
    const void *suite = Private::gHost->fetchSuite(Private::gHost->host, suiteName, suiteVersion);
    if(suite==0)
    {
      if(optional)
        OFX::Log::warning(suite == 0, "Could not fetch the optional suite '%s' version %d.", suiteName, suiteVersion);
      else
        OFX::Log::error(suite == 0, "Could not fetch the mandatory suite '%s' version %d.", suiteName, suiteVersion);
    }
    if(!optional && suite == 0) throw OFX::Exception::HostInadequate(suiteName);
    return suite;
  }

#ifndef OFXS_MANUAL_REGISTRATION
  ////////////////////////////////////////////////////////////////////////////////
  /** @brief The OFX::Plugin namespace. All the functions in here needs to be defined by each plugin that uses the support libs.
   */
  namespace Plugin {
    /** @brief Plugin side function used to identify the plugin to the support library.

     This was obsoleted by automatic plugin registration, using the macro mRegisterPluginFactoryInstance:
     static BasicExamplePluginFactory p("net.sf.openfx.basicPlugin", 1, 0);
     mRegisterPluginFactoryInstance(p)
     */
    void getPluginIDs(OFX::PluginFactoryArray &/*id*/)
    {
      // an empty definition is enough to prevent old code from compiling.
    }
  }
#endif // OFXS_MANUAL_REGISTRATION
} // namespace OFX

static
OFX::OfxPlugInfo generatePlugInfo(OFX::PluginFactory* factory, std::string& newID)
{
  validateXMLString(factory->getID(), true);
  newID = factory->getUID();
  OFX::auto_ptr<OfxPlugin> ofxPlugin(new OfxPlugin());
  ofxPlugin->pluginApi  = kOfxImageEffectPluginApi;
  ofxPlugin->apiVersion = 1;
  ofxPlugin->pluginIdentifier   = factory->getID().c_str();
  ofxPlugin->pluginVersionMajor = factory->getMajorVersion();
  ofxPlugin->pluginVersionMinor = factory->getMinorVersion();
  ofxPlugin->setHost    = OFX::Private::setHost;
  ofxPlugin->mainEntry  = factory->getMainEntry();
  return OFX::OfxPlugInfo(factory, ofxPlugin.release());
}

static bool gHasInit = false;
static bool gInitStarted = false;

static
void init()
{
  if(gHasInit)
    return;
  // a failed registration is not retried: the partly filled lists would make a retry register
  // the first plug-ins twice (and, with manual registration, overflow ofxPlugs), so the host
  // keeps getting 0 plug-ins / NULL
  if(gInitStarted)
    throw std::runtime_error("the plug-in registration failed earlier");
  gInitStarted = true;

#ifdef OFXS_MANUAL_REGISTRATION
  // Call OFX::Plugin::getPluginIDs if the plugin uses manual plugin registration.
  // Note that manual registration was obsoleted by automatic registration using mRegisterPluginFactoryInstance().
  OFX::Plugin::getPluginIDs(OFX::PluginFactories::plugIDs());
#endif // OFXS_MANUAL_REGISTRATION
  // lazy registration: the factories that are only known now (a static OFX::PluginFactories(f) object)
  if (OFX::PluginFactories::RegistrationFunction lazyRegistration = OFX::PluginFactories::lazyRegistration()) {
    lazyRegistration(OFX::PluginFactories::plugIDs());
  }
  const OFX::PluginFactoryArray& plugIDs = OFX::PluginFactories::plugIDs();
  if(OFX::ofxPlugs.empty())
    OFX::ofxPlugs.resize(plugIDs.size());

  int counter = 0;
  for (OFX::PluginFactoryArray::const_iterator it = plugIDs.begin(); it != plugIDs.end(); ++it, ++counter)
  {
    std::string newID;
    OFX::OfxPlugInfo info = generatePlugInfo(*it, newID);
    if (OFX::plugInfoMap.find(newID) != OFX::plugInfoMap.end()) {
      // two factories with the same identifier and version: the host can only load one of them.
      // The last one wins (both entry points then reach it), and the first OfxPlugin leaks.
      OFX::Log::error(true, "Plug-in '%s' is declared twice in this binary.", newID.c_str());
      assert(false && "a plug-in identifier and version are declared twice in this binary");
    }
    OFX::plugInfoMap[newID] = info;
    OFX::ofxPlugs[counter] = info._plug;
    OFX::Private::reserveEffectDescriptors(newID, (*it)->getMajorVersion(), (*it)->getMinorVersion());
  }
  gHasInit = true;
}

/** @brief, mandated function returning the number of plugins, which is always 1 */
int OfxGetNumberOfPlugins(void)
{
  // a C entry point: no exception may reach the host (E.12)
  try {
    init();
    return (int)OFX::PluginFactories::plugIDs().size();
  } catch (const std::exception& e) {
    OFX::Log::error(true, "OfxGetNumberOfPlugins: %s", e.what());
  } catch (...) {
    OFX::Log::error(true, "OfxGetNumberOfPlugins: unknown exception");
  }
  return 0;
}

/** @brief, mandated function returning the nth plugin 

We call the plugin side defined OFX::Plugin::getPluginIDs function to find out what to set.
*/

static OfxPlugin* getPlugin(int nth);

OfxPlugin* OfxGetPlugin(int nth)
{
  // a C entry point: no exception may reach the host (E.12)
  try {
    return getPlugin(nth);
  } catch (const std::exception& e) {
    OFX::Log::error(true, "OfxGetPlugin(%d): %s", nth, e.what());
  } catch (...) {
    OFX::Log::error(true, "OfxGetPlugin(%d): unknown exception", nth);
  }
  return NULL;
}

static OfxPlugin* getPlugin(int nth)
{
  init();
  // ofxPlugs has one entry per plugin returned by OfxGetNumberOfPlugins (an unloaded plugin's
  // entry is 0, and its plugInfoMap entry has a NULL _plug)
  int numPlugs = (int)OFX::ofxPlugs.size();
  if (nth < 0 || nth >= numPlugs) {
    OFX::Log::error(true, "Host attempted to get plugin %d, when there is only %d plugin(s).", nth, numPlugs);
    return NULL;
  }
  if(OFX::ofxPlugs[nth] == 0)
  {
    std::string newID;
    OFX::OfxPlugInfo info = generatePlugInfo(OFX::PluginFactories::plugIDs()[nth], newID);
    // (the entry exists since init(): find() and an assignment, not operator[], which may insert)
    OFX::OfxPlugInfoMap::iterator it = OFX::plugInfoMap.find(newID);
    if (it == OFX::plugInfoMap.end()) {
      OFX::Log::error(true, "Plugin %d ('%s') has no entry.", nth, newID.c_str());
      delete info._plug;
      return NULL;
    }
    it->second = info;
    OFX::ofxPlugs[nth] = info._plug;
  }
  return OFX::ofxPlugs[nth];
}
