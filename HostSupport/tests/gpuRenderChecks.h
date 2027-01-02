#ifndef GPU_RENDER_CHECKS_H
#define GPU_RENDER_CHECKS_H

// Copyright OpenFX and contributors to the OpenFX project.
// SPDX-License-Identifier: BSD-3-Clause

// What the checks of the GPU components share (openglRenderChecks, openclRenderChecks,
// metalRenderChecks, cudaRenderChecks): the results, the rule tables (checkRules()), the CPU test
// images, the copies to a GPU session and back (checkCopies(); their host side: checkHostRows()), and the render of
// Support/Plugins/GPUGain compared with the expected pixels. They are functional checks (#361 and
// its parts: #362, #370, #379, #388); the GPURenderScope checks of every API are in
// suiteHandleChecks (checkGPURenderScope()), which runs without a device.

#include <algorithm>
#include <cmath>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <cstddef>
#include <cstdint>
#include <functional>
#include <iterator>
#include <list>
#include <map>
#include <memory>
#include <set>
#include <string>
#include <vector>

#include "ofxCore.h"
#include "ofxImageEffect.h"

#include "ofxhImageEffect.h"
#include "ofxhUtilities.h"
#include "hostDemoEffectInstance.h"
#include "hostDemoClipInstance.h"
#ifdef OFX_EXTENSIONS_NUKE
#include "nuke/fnOfxExtensions.h"
#endif
#ifdef OFX_EXTENSIONS_NATRON
#include "ofxNatron.h"
#endif

namespace GPUChecks {

  using namespace OFX::Host;

  /// the failed checks
  inline int gFailures = 0;

  inline void check(const std::string &what, bool ok)
  {
    std::printf("%s: %s\n", ok ? "ok" : "FAILED", what.c_str());
    gFailures += ok ? 0 : 1;
  }

  /// adds the error of a pixel component to maxError: a NaN (a pixel the plug-in didn't write,
  /// which keeps hostDemo's sentinel) makes it infinite (std::max would drop it)
  inline void addError(float &maxError, float value, float expected)
  {
    const float e = std::fabs(value - expected);
    if (OFX::IsNaN(e) || e > maxError) {
      maxError = OFX::IsNaN(e) ? INFINITY : e;
    }
  }

  /// the environment variable var is "1": the checks that need what's missing fail instead of being
  /// skipped
  inline bool required(const char *var = "OFXH_REQUIRE")
  {
    const char *r = std::getenv(var);
    return r && std::string(r) == "1";
  }

  inline void skip(const std::string &what, const char *var = "OFXH_REQUIRE")
  {
    if (required(var)) {
      check(what + " (" + var + "=1)", false);
    } else {
      std::printf("skipped: %s\n", what.c_str());
    }
  }

  /// a string property value of a rule table's row: set while the row is checked, then put back
  /// (by the host, which clears Property::isSetByPlugin()). byPlugin: set as the plug-in would,
  /// through the property suite, so that it is Property::isSetByPlugin() (e.g. an explicit
  /// kOfxImageEffectPropCPURenderSupported "true", ImageEffect::canRenderOnCPU())
  struct Setting {
    Property::Set *set;
    const char *name;
    std::string value;
    bool byPlugin = false;
  };

  /// a row of a rule table: its settings, and what must then hold
  struct Rule {
    std::string what;
    std::vector<Setting> settings;
    std::function<bool()> ok;
  };

  /// the rows of a rule table (the GPU components' chooseRenderMode(), their session
  /// preconditions, "needed", and the CPU retry), each with its settings applied, and then the
  /// previous values put back
  inline void checkRules(const std::vector<Rule> &rules)
  {
    /// applies a row's settings, and puts the previous values back when it ends, also if ok()
    /// throws
    class Applied {
    public:
      explicit Applied(const std::vector<Setting> &settings) : _settings(settings)
      {
        const auto *ps = static_cast<const OfxPropertySuiteV1 *>(Property::GetSuite(1));
        for (const Setting &s : _settings) {
          _saved.push_back(s.set->getStringProperty(s.name));
          if (s.byPlugin) {
            ps->propSetString(s.set->getHandle(), s.name, 0, s.value.c_str());
          } else {
            s.set->setStringProperty(s.name, s.value);
          }
        }
      }
      ~Applied()
      {
        for (size_t i = _saved.size(); i-- > 0;) {
          _settings[i].set->setStringProperty(_settings[i].name, _saved[i]);
        }
      }
      Applied(const Applied &) = delete;
      Applied &operator=(const Applied &) = delete;
    private:
      const std::vector<Setting> &_settings;
      std::vector<std::string> _saved;
    };
    for (const Rule &rule : rules) {
      Applied applied(rule.settings);
      check(rule.what, rule.ok());
    }
  }

  /// a CPU image with its own pixels: rowBytes packed (0), padded by 12 * rows bytes (rows > 0) or
  /// negative (-1); its data starts offset bytes into its storage (rows >= 0)
  class TestImage : public ImageEffect::Image {
  public:
    TestImage(ImageEffect::ClipInstance &clip, const std::string &depth, const std::string &components,
              const OfxRectI &bounds, int rows, int offset = 0)
      : ImageEffect::Image(clip)
    {
      const int bytes = depth == kOfxBitDepthByte ? 1 : depth == kOfxBitDepthFloat ? 4 : 2;
      const int n = components == kOfxImageComponentRGBA ? 4 : components == kOfxImageComponentRGB ? 3 : 1;
      const int w = bounds.x2 - bounds.x1, h = bounds.y2 - bounds.y1;
      packed = w * n * bytes;
      const int stride = packed + (rows > 0 ? 12 * rows : 0);
      // (at least a byte: an empty image has pixel data too)
      storage.assign(std::max<size_t>(1, static_cast<size_t>(stride) * h + static_cast<size_t>(offset)), 0);
      // negative rowBytes: the rows top down in memory, the data pointer at the bottom row
      char *data = rows < 0 ? &storage[static_cast<size_t>(stride) * (h - 1)] : storage.data() + offset;
      rowBytes = rows < 0 ? -stride : stride;
      setStringProperty(kOfxImageEffectPropPixelDepth, depth);
      setStringProperty(kOfxImageEffectPropComponents, components);
      setPointerProperty(kOfxImagePropData, data);
      setIntPropertyN(kOfxImagePropBounds, &bounds.x1, 4);
      setIntPropertyN(kOfxImagePropRegionOfDefinition, &bounds.x1, 4);
      setIntProperty(kOfxImagePropRowBytes, rowBytes);
      this->h = h;
      for (int y = 0; y < h; ++y) {
        for (int i = 0; i < packed; ++i) {
          row(y)[i] = static_cast<char>((y * 31 + i * 7 + 1) & 0x7F);
        }
      }
    }
    char *row(int y) { return static_cast<char *>(getPointerProperty(kOfxImagePropData)) + static_cast<std::ptrdiff_t>(y) * rowBytes; }
    std::vector<char> pixels()
    {
      std::vector<char> p;
      for (int y = 0; y < h; ++y) {
        p.insert(p.end(), row(y), row(y) + packed);
      }
      return p;
    }
    /// every byte of the storage outside the pixels (the rows' padding, the bytes before the data)
    /// is value
    bool outsidePixelsAre(char value)
    {
      std::vector<bool> pixel(storage.size(), false);
      for (int y = 0; y < h; ++y) {
        const size_t start = static_cast<size_t>(row(y) - storage.data());
        std::fill(pixel.begin() + static_cast<std::ptrdiff_t>(start),
                  pixel.begin() + static_cast<std::ptrdiff_t>(start) + packed, true);
      }
      for (size_t i = 0; i < storage.size(); ++i) {
        if (!pixel[i] && storage[i] != value) {
          return false;
        }
      }
      return true;
    }
    std::vector<char> storage;
    int packed = 0, rowBytes = 0, h = 0;
  };

  /// the layouts of TestImage's rows (rows): 12 bytes of padding is less than a pixel for most
  /// depths and components, 48 a whole number of pixels for all of them
  inline const char *rowsWord(int rows)
  {
    return rows == 0 ? "packed" : rows == 1 ? "padded by 12 bytes" : rows > 0 ? "padded by 48 bytes" : "negative rowBytes";
  }

#ifdef OFX_EXTENSIONS_NATRON
  /// an image's kFnOfxPropMatrix2D and kNatronOfxImageEffectPropTransformEdges, as a host that
  /// attaches a transform to an input image adds them (HostSupport's images have neither)
  inline void attachTransform(Property::Set &image, const double (&matrix)[9], int edges)
  {
    static const Property::PropSpec specs[] = {
      { kFnOfxPropMatrix2D, Property::eDouble, 9, true, "0" },
      { kNatronOfxImageEffectPropTransformEdges, Property::eInt, 1, true, "0" },
      Property::propSpecEnd
    };
    image.addProperties(specs);
    image.setDoublePropertyN(kFnOfxPropMatrix2D, matrix, 9);
    image.setIntProperty(kNatronOfxImageEffectPropTransformEdges, edges);
  }
  /// image has that transform
  inline bool hasTransform(const Property::Set &image, const double (&matrix)[9], int edges)
  {
    if (!image.fetchProperty(kFnOfxPropMatrix2D) || !image.fetchProperty(kNatronOfxImageEffectPropTransformEdges)) {
      return false;
    }
    double m[9];
    image.getDoublePropertyN(kFnOfxPropMatrix2D, m, 9);
    return std::equal(m, m + 9, matrix) && image.getIntProperty(kNatronOfxImageEffectPropTransformEdges) == edges;
  }
  /// image has neither property: "no transform", which a plug-in tells from an identity
  inline bool hasNoTransform(const Property::Set &image)
  {
    return !image.fetchProperty(kFnOfxPropMatrix2D) && !image.fetchProperty(kNatronOfxImageEffectPropTransformEdges);
  }
#endif

  /// what checkCopies() needs of a GPU component. Fixture: a session of the component (and what
  /// it needs, e.g. its queue), as its member session, made by make().
  template <class Fixture>
  struct CopyChecks {
    std::string prefix;  ///< of the case names, e.g. "Buffers " (the mode)
    std::string suffix;  ///< e.g. " (fake driver)"
    std::function<std::unique_ptr<Fixture>()> make;
    std::string copiedWhat;  ///< what copied() checks, after ": copied, "
    /// the component's own properties of the device image out of image
    std::function<bool(ImageEffect::Image &out, const TestImage &image)> copied;
    /// the components the session doesn't copy (setOutput() gives NULL, and failed()), if any
    std::function<bool(const char *components)> refuses;
    std::string refusedWhat;
    /// more checks of a copied image (before: the CPU image's packed pixels), if any
    std::function<void(ImageEffect::Image &out, const std::vector<char> &before, const std::string &what)> afterCopy;
    /// checkHostRows(): the copies read and write the host rows in place only when every row starts
    /// at a multiple of the pixel size in memory (OpenCL Images)
    bool pixelAligned = false;
    /// the component uploads the clear's pattern to the output instead of clearing it on the
    /// device (a fallback: OpenCL without clEnqueueFill*, no cuMemsetD8Async or cuMemsetD32Async):
    /// the output still reads back cleared, and that upload never reads the host's output image
    /// (checkHostRows())
    bool uploadsClear = false;
    /// the Hooks::floatOutputClearBits of the sessions' device: a float output reads back with
    /// these bits in every component before the plug-in writes it, the other depths 0
    std::uint32_t floatClearBits = 0;
    /// what the plug-in would do: copies the device pixels of from (an input of f's session) to to
    /// (its output, of the same bounds, depth and components), ordered before readOutput() (on the
    /// session's queue or stream, or waited for); false if that fails
    std::function<bool(Fixture &f, ImageEffect::Image &from, ImageEffect::Image &to)> deviceCopy;
    /// checkHostRows(): the stagingPoolStats() of the sessions' device (the host buffers of the
    /// packed copies of the rows)
    std::function<GPUBufferPoolStats()> stagingStats;
  };

  /// changes image's pixels to others (an input of the copies' checks)
  inline void otherPixels(TestImage &image)
  {
    for (int y = 0; y < image.h; ++y) {
      for (int i = 0; i < image.packed; ++i) {
        image.row(y)[i] = static_cast<char>((image.row(y)[i] ^ 0x15) & 0x7F);
      }
    }
  }

  /// the bytes of n bytes of pixels of depth cleared by a session whose device has
  /// Hooks::floatOutputClearBits floatBits: those bits in each float component, else 0
  inline std::vector<char> clearedPixels(const std::string &depth, std::size_t n, std::uint32_t floatBits)
  {
    std::vector<char> v(n, 0);
    if (depth == kOfxBitDepthFloat) {
      for (std::size_t i = 0; i + sizeof floatBits <= n; i += sizeof floatBits) {
        std::memcpy(&v[i], &floatBits, sizeof floatBits);
      }
    }
    return v;
  }

  /// "0x7fc0cdcd"
  inline std::string hexBits(std::uint32_t bits)
  {
    char s[16];
    std::snprintf(s, sizeof s, "0x%08x", static_cast<unsigned>(bits));
    return s;
  }

  /// the copies of a GPU session (OpenCL, Metal, CUDA: ofxhGPUImages.h's copyRect() and HostRows,
  /// and the component's device calls), for every depth, components and rowBytes (packed, padded by
  /// 12 or 48 bytes, negative): setOutput() makes the device output, with the image's depth,
  /// components and bounds, cleared (to 0, a float one to c.floatClearBits), not uploaded:
  /// readOutput() gives the cleared pixels back over garbage;
  /// getImage() of an input copies its CPU image to the device, which c.deviceCopy() (the
  /// "plug-in") copies to the output, and readOutput() gives those pixels back; getImage() of the
  /// output clip is the output, another reference. A render window inside the bounds: only its
  /// pixels come back, and a host pixel outside it, and the rows' padding, keep the host's value. An
  /// empty image isn't copied (no device allocation of size 0). transferTimes(): 0 in a new
  /// session, setOutput()'s and getImage()'s time goes to upload only and readOutput()'s to
  /// readback only, and over all the copies both are > 0 (one copy may take less than the clock's
  /// tick). An input's attached transform is on its device copy (hasTransform()).
  template <class Fixture>
  void checkCopies(const CopyChecks<Fixture> &c, ImageEffect::ClipInstance &clip, ImageEffect::ClipInstance &source)
  {
    const char *depths[] = { kOfxBitDepthByte, kOfxBitDepthShort, kOfxBitDepthHalf, kOfxBitDepthFloat };
    const char *components[] = { kOfxImageComponentRGBA, kOfxImageComponentRGB, kOfxImageComponentAlpha };
    const OfxRectI bounds = { -3, 5, 14, 12 };
    double uploads = 0, readbacks = 0; // (transferTimes(), over the copies)
    for (const char *d : depths) {
      for (const char *comps : components) {
        for (int rows : { 0, 1, 4, -1 }) {
          const std::string what = c.prefix + d + " " + comps + " " + rowsWord(rows) + c.suffix;
          TestImage image(clip, d, comps, bounds, rows);
          TestImage input(source, d, comps, bounds, rows);
          otherPixels(input);
          const std::vector<char> before = input.pixels();
          std::unique_ptr<Fixture> f = c.make();
          const ImageEffect::GPUTransferTimes t0 = f->session.transferTimes();
          ImageEffect::Image *out = f->session.setOutput(clip, image, bounds);
          if (c.refuses && c.refuses(comps)) {
            check(what + ": " + c.refusedWhat, !out && f->session.failed());
            continue;
          }
          const ImageEffect::GPUTransferTimes t1 = f->session.transferTimes();
          check(what + ": the output made, " + c.copiedWhat,
                out && !f->session.failed() && out->getPointerProperty(kOfxImagePropData) != nullptr &&
                out->getStringProperty(kOfxImageEffectPropPixelDepth) == d &&
                out->getStringProperty(kOfxImageEffectPropComponents) == comps &&
                out->getBounds().x1 == bounds.x1 && out->getBounds().y2 == bounds.y2 && c.copied(*out, image));
          std::fill(image.storage.begin(), image.storage.end(), char(0x55));
          const std::uint32_t cleared = std::string(d) == kOfxBitDepthFloat ? c.floatClearBits : 0;
          check(what + (c.uploadsClear ? ": the clear's pattern uploaded to the output (not the host's pixels)"
                                       : ": the output not uploaded but cleared") +
                  ": read back as " + (cleared ? hexBits(cleared) : std::string("0")) +
                  ", the bytes outside the pixels untouched",
                f->session.readOutput() && image.pixels() == clearedPixels(d, before.size(), c.floatClearBits) &&
                  image.outsidePixelsAre(0x55));
          const ImageEffect::GPUTransferTimes t2 = f->session.transferTimes();
          ImageEffect::Image *in = f->session.getImage(source, &input);
          const ImageEffect::GPUTransferTimes t3 = f->session.transferTimes();
          if (in && c.afterCopy) {
            c.afterCopy(*in, before, what);
          }
          std::fill(image.storage.begin(), image.storage.end(), char(0x55));
          check(what + ": an input uploaded, copied to the output on the device, read back; the bytes outside the "
                "pixels (the rows' padding) untouched",
                in && out && c.deviceCopy(*f, *in, *out) && f->session.readOutput() && image.pixels() == before &&
                  image.outsidePixelsAre(0x55));
          const ImageEffect::GPUTransferTimes t4 = f->session.transferTimes();
          check(what + ": transferTimes(): 0 at first, setOutput() and getImage() in upload, readOutput() in readback",
                t0.upload == 0 && t0.readback == 0 && t1.upload >= 0 && t1.readback == 0 && t2.upload == t1.upload &&
                t2.readback >= 0 && t3.upload >= t2.upload && t3.readback == t2.readback && t4.upload == t3.upload &&
                t4.readback >= t3.readback);
          uploads += t3.upload;
          readbacks += t4.readback;
          if (in) {
            in->releaseReference();
          }
          if (out) {
            ImageEffect::Image *again = f->session.getImage(clip, nullptr);
            check(what + ": getImage() of the output clip is the output, another reference",
                  again == out && f->session.liveImages() == 1);
            if (again) {
              again->releaseReference();
            }
          }
        }
      }
    }
    check(c.prefix + "transferTimes(): the uploads and the readbacks took time" + c.suffix, uploads > 0 && readbacks > 0);
    for (int rows : { 0, 1, 4, -1 }) {
      const std::string what = c.prefix + rowsWord(rows) + c.suffix;
      TestImage image(clip, kOfxBitDepthFloat, kOfxImageComponentRGBA, bounds, rows);
      TestImage input(source, kOfxBitDepthFloat, kOfxImageComponentRGBA, bounds, rows);
      otherPixels(input);
      const OfxRectI inner = { 0, 7, 9, 11 };
      std::unique_ptr<Fixture> f = c.make();
      const std::vector<char> before = input.pixels();
      ImageEffect::Image *out = f->session.setOutput(clip, image, inner);
      ImageEffect::Image *in = f->session.getImage(source, &input);
      std::fill(image.storage.begin(), image.storage.end(), char(0x55));
      bool ok = out && in && c.deviceCopy(*f, *in, *out) && f->session.readOutput();
      const int px = 4 * 4; // float RGBA
      for (int y = bounds.y1; ok && y < bounds.y2; ++y) {
        for (int x = bounds.x1; ok && x < bounds.x2; ++x) {
          const bool inside = x >= inner.x1 && x < inner.x2 && y >= inner.y1 && y < inner.y2;
          const char *p = image.row(y - bounds.y1) + (x - bounds.x1) * px;
          const char *b = &before[(static_cast<size_t>(y - bounds.y1) * (bounds.x2 - bounds.x1) + (x - bounds.x1)) * px];
          for (int i = 0; ok && i < px; ++i) {
            ok = inside ? p[i] == b[i] : p[i] == 0x55;
          }
        }
      }
      check(what + ": readOutput() copies the render window back only; a pixel outside it, and the rows' padding, keep the host's value",
            ok && image.outsidePixelsAre(0x55));
      if (in) {
        in->releaseReference();
      }
    }
#ifdef OFX_EXTENSIONS_NATRON
    {
      // the transform a host attached to an input is on its device copy, and only then
      const double matrix[9] = { 1.5, 0.25, -3., 0.5, 2., 7., 0.001, 0.002, 1. };
      const OfxRectI corner = { 0, 0, 4, 4 };
      TestImage plain(source, kOfxBitDepthFloat, kOfxImageComponentRGBA, corner, 0);
      TestImage moved(source, kOfxBitDepthFloat, kOfxImageComponentRGBA, corner, 0);
      attachTransform(moved, matrix, 2);
      std::unique_ptr<Fixture> f = c.make();
      ImageEffect::Image *without = f->session.getImage(source, &plain);
      ImageEffect::Image *with = f->session.getImage(source, &moved);
      check(c.prefix + "an input's attached transform (kFnOfxPropMatrix2D, kNatronOfxImageEffectPropTransformEdges) is on "
              "its device copy; an input without one gives a copy without the properties" + c.suffix,
            without && with && hasNoTransform(*without) && hasTransform(*with, matrix, 2));
      for (ImageEffect::Image *i : { without, with }) {
        if (i) {
          i->releaseReference();
        }
      }
    }
#endif
    {
      // an empty image: no device allocation of size 0
      TestImage image(clip, kOfxBitDepthFloat, kOfxImageComponentRGBA, { 0, 0, 0, 4 }, 0);
      std::unique_ptr<Fixture> f = c.make();
      const std::string mode = c.prefix.empty() ? std::string() : " (" + c.prefix.substr(0, c.prefix.size() - 1) + ")";
      check("an empty image" + mode + ": not copied, failed()" + c.suffix, !f->session.getImage(clip, &image) && f->session.failed());
    }
  }

  /// the host side of the last copy to the device (gUpload) and from it (gReadback): its host
  /// pointer and host row pitch, recorded where the checks see the driver's calls (the fake CUDA
  /// driver, OpenCL functions wrapped through Hooks::getProcAddress)
  struct HostCopy {
    const void *host = nullptr;
    size_t pitch = 0;
  };
  inline HostCopy gUpload, gReadback;

  /// The host side of the copies of a GPU session (ofxhGPUImages.h's HostRows), as gUpload and
  /// gReadback record it, for float RGBA images (16-byte pixels), an input uploaded whole and the
  /// output's render window inside its bounds read back: setOutput() uploads nothing (gUpload stays
  /// empty: the output is cleared on the device). With packed rowBytes, padded by 12 bytes (less
  /// than a pixel) or by 48 (3 pixels), or packed with its data 4 bytes into an aligned allocation,
  /// the device copies read and write the host images' own rows in place (from the input's first
  /// pixel, and the output's pixel at the window's bottom left corner, with their rowBytes as the
  /// pitch); with negative rowBytes (top-down rows, which device memory can't mirror), or, if
  /// c.pixelAligned, with rows that don't all start at a multiple of 16 bytes (the 12-byte padding,
  /// the 4-byte offset), a packed copy of the rows, outside the images' memory. In every layout,
  /// the readback writes the window's pixels as the input had them (c.deviceCopy() copies the input
  /// to the output on the device) and no other byte of the storage (the rows' padding, the pixels
  /// outside the window, the bytes before the data). The packed copies are made in host buffers
  /// that the device keeps (c.stagingStats()): a second session's upload and readback reuse the
  /// ones that the first session's copies gave back (none made), with the second session's pixels.
  template <class Fixture>
  void checkHostRows(const CopyChecks<Fixture> &c, ImageEffect::ClipInstance &clip, ImageEffect::ClipInstance &source)
  {
    const OfxRectI bounds = { -3, 5, 14, 12 }, inner = { 0, 7, 9, 11 };
    const int px = 4 * 4;  // float RGBA
    const size_t windowRow = static_cast<size_t>(inner.x2 - inner.x1) * px;
    const size_t boundsRow = static_cast<size_t>(bounds.x2 - bounds.x1) * px;
    struct Layout {
      int rows, offset;
    };
    for (const Layout layout : { Layout{ 0, 0 }, Layout{ 1, 0 }, Layout{ 4, 0 }, Layout{ -1, 0 }, Layout{ 0, 4 } }) {
      TestImage image(clip, kOfxBitDepthFloat, kOfxImageComponentRGBA, bounds, layout.rows, layout.offset);
      TestImage input(source, kOfxBitDepthFloat, kOfxImageComponentRGBA, bounds, layout.rows, layout.offset);
      otherPixels(input);
      const char *corner = image.row(inner.y1 - bounds.y1) + (inner.x1 - bounds.x1) * px;
      const char *first = input.row(0);
      // (std::less: pointers into other objects may be compared with it)
      auto inStorage = [](const TestImage &t, const void *p) {
        const std::less<const char *> lt;
        const char *q = static_cast<const char *>(p), *begin = t.storage.data(), *end = begin + t.storage.size();
        return !lt(q, begin) && lt(q, end);
      };
      gUpload = HostCopy();
      gReadback = HostCopy();
      // every byte of the output's storage is set to 0x55: the readback must give back the window's
      // pixels, as the input has them, and leave every other byte alone
      std::vector<char> expected(image.storage.size(), 0x55);
      for (int y = inner.y1; y < inner.y2; ++y) {
        const char *p = image.row(y - bounds.y1) + (inner.x1 - bounds.x1) * px;
        const char *q = input.row(y - bounds.y1) + (inner.x1 - bounds.x1) * px;
        std::copy(q, q + windowRow, expected.begin() + (p - image.storage.data()));
      }
      bool ok = false, outputUploaded = true, fromOutput = true;
      HostCopy up;
      {
        std::unique_ptr<Fixture> f = c.make();
        ImageEffect::Image *out = f->session.setOutput(clip, image, inner);
        outputUploaded = gUpload.host != nullptr;
        // (the upload's host memory: never within the host's output image)
        const char *h = static_cast<const char *>(gUpload.host);
        fromOutput = h && h >= image.storage.data() && h < image.storage.data() + image.storage.size();
        ImageEffect::Image *in = out ? f->session.getImage(source, &input) : nullptr;
        up = gUpload;
        if (in) {
          std::fill(image.storage.begin(), image.storage.end(), char(0x55));
          ok = c.deviceCopy(*f, *in, *out) && f->session.readOutput() && !f->session.failed() && image.storage == expected;
          in->releaseReference();
        }
      }
      const HostCopy back = gReadback;
      // (the copies that go through a packed copy of the rows)
      const bool staged = layout.rows < 0 || (c.pixelAligned && !(reinterpret_cast<std::uintptr_t>(corner) % px == 0 &&
                                                                    image.rowBytes % px == 0));
      bool reused = false, ok2 = false;
      if (staged) {
        // a second session, with other input pixels: its upload's staging copy is in the buffer
        // that the first session's copies gave back to the device's staging (HostStaging)
        otherPixels(input);
        for (int y = inner.y1; y < inner.y2; ++y) {
          const char *p = image.row(y - bounds.y1) + (inner.x1 - bounds.x1) * px;
          const char *q = input.row(y - bounds.y1) + (inner.x1 - bounds.x1) * px;
          std::copy(q, q + windowRow, expected.begin() + (p - image.storage.data()));
        }
        gUpload = HostCopy();
        const GPUBufferPoolStats s0 = c.stagingStats();
        {
          std::unique_ptr<Fixture> f = c.make();
          ImageEffect::Image *out = f->session.setOutput(clip, image, inner);
          ImageEffect::Image *in = out ? f->session.getImage(source, &input) : nullptr;
          if (in) {
            std::fill(image.storage.begin(), image.storage.end(), char(0x55));
            ok2 = c.deviceCopy(*f, *in, *out) && f->session.readOutput() && !f->session.failed() && image.storage == expected;
            in->releaseReference();
          }
        }
        const GPUBufferPoolStats s1 = c.stagingStats();
        // (its upload and its readback: idle buffers given again, none made)
        reused = gUpload.host && s1.allocations == s0.allocations && s1.reuses - s0.reuses == 2 && s1.idle >= 1;
      }
      // (every row starts at a multiple of a pixel; with a std::vector's storage, aligned to 16
      // bytes, that is all but the 12-byte padding and the 4-byte offset)
      const bool aligned = reinterpret_cast<std::uintptr_t>(corner) % px == 0 && image.rowBytes % px == 0;
      const std::string what = c.prefix + rowsWord(layout.rows) +
        (layout.offset ? ", the data 4 bytes into its allocation" : "") + ": the device copies ";
      check(c.prefix + rowsWord(layout.rows) + (layout.offset ? ", the data 4 bytes into its allocation" : "") +
              (c.uploadsClear ? ": setOutput() uploads the clear's pattern, never the host's output image"
                              : ": setOutput() uploads nothing (the output is cleared on the device)") + c.suffix,
            c.uploadsClear ? outputUploaded && !fromOutput : !outputUploaded);
      if (layout.offset) {
        check(what + "start at a corner that isn't pixel-aligned (the case this layout is for)" + c.suffix, !aligned);
      }
      if (layout.rows >= 0 && (aligned || !c.pixelAligned)) {
        check(what + "read and write the host images' rows in place (their rowBytes as the pitch)" + c.suffix,
              ok && up.host == first && up.pitch == static_cast<size_t>(input.rowBytes) && back.host == corner &&
                back.pitch == static_cast<size_t>(image.rowBytes));
      } else {
        check(what + "go through a packed copy of the rows" + c.suffix,
              ok && up.host && !inStorage(input, up.host) && up.pitch == boundsRow && back.host &&
                !inStorage(image, back.host) && back.pitch == windowRow);
        check(what + "of a second session reuse the first's staging buffers, with the second's pixels" + c.suffix,
              staged && reused && ok2);
      }
    }
  }

  /// what checkBufferReuse() needs of a GPU component with a pool of idle buffers (OpenCL, Metal):
  /// make(device) a Fixture (as CopyChecks') on a device, and that device's pool
  template <class Device, class Fixture>
  struct ReuseChecks {
    std::string what;  ///< the mode, e.g. "OpenCL Buffers"
    std::function<std::unique_ptr<Fixture>(Device &)> make;
    std::function<GPUBufferPoolStats(Device &)> stats;
    std::function<void(Device &)> trim;
    /// as CopyChecks::deviceCopy
    std::function<bool(Fixture &f, ImageEffect::Image &from, ImageEffect::Image &to)> deviceCopy;
  };

  /// The pool of device (Hooks::bufferPoolBytes) through sessions of output and source images of
  /// float RGBA: each session sets an output and fetches an input of a new pattern, of the same
  /// size, and reads the output back: 0 (cleared: an output reused from an earlier session keeps
  /// none of its pixels), then, once c.deviceCopy() copied the input to it, the input's pixels (an
  /// input reused from an earlier session gets the new pixels). keeps: how many 64x48 images the pool keeps (2: the default bound; 1: a bound of one
  /// image, which releases the older of the two; 0: none, as without a pool). A first session of
  /// 64x48 makes 2; a second one reuses keeps of them (the same device handles, kOfxImagePropData)
  /// and makes the others; a 40x30 one in between (another size) makes its own, and doesn't take
  /// the other size's; two sessions alive at once never get the same buffer; trim() releases what
  /// is idle.
  template <class Device, class Fixture>
  void checkBufferReuse(const ReuseChecks<Device, Fixture> &c, Device &device, int keeps, ImageEffect::ClipInstance &output,
                        ImageEffect::ClipInstance &source)
  {
    const std::string suffix = " (" + c.what + ", the pool keeps " + std::to_string(keeps) + ")";
    c.trim(device);
    int pattern = 0;
    // a session of bounds: its output and an input, the output read back; their device handles in
    // handles; the pool's stats after it
    auto session = [&](const OfxRectI &bounds, bool &ok, std::set<void *> &handles) {
      ++pattern;
      TestImage out(output, kOfxBitDepthFloat, kOfxImageComponentRGBA, bounds, 0);
      TestImage in(source, kOfxBitDepthFloat, kOfxImageComponentRGBA, bounds, 0);
      for (size_t k = 0; k < in.storage.size(); ++k) {
        in.storage[k] = static_cast<char>((k * 13 + static_cast<size_t>(pattern) * 29) & 0x7F);
      }
      const std::vector<char> before = in.pixels();
      {
        std::unique_ptr<Fixture> f = c.make(device);
        ImageEffect::Image *o = f->session.setOutput(output, out, bounds);
        ImageEffect::Image *i = f->session.getImage(source, &in);
        for (ImageEffect::Image *image : { o, i }) {
          if (image) {
            handles.insert(image->getPointerProperty(kOfxImagePropData));
          }
        }
        std::fill(out.storage.begin(), out.storage.end(), char(0x55));
        ok = o && i && !f->session.failed() && f->session.readOutput() &&
          out.pixels() == std::vector<char>(before.size(), 0);
        ok = ok && c.deviceCopy(*f, *i, *o) && f->session.readOutput() && out.pixels() == before;
        if (i) {
          i->releaseReference();
        }
      }
      return c.stats(device);
    };
    const OfxRectI a = { 0, 0, 64, 48 }, b = { 3, 2, 43, 32 };
    bool ok1 = false, ok2 = false, ok3 = false, ok4 = false;
    std::set<void *> h1, h2, h3, h4;
    const GPUBufferPoolStats s0 = c.stats(device);
    const GPUBufferPoolStats s1 = session(a, ok1, h1);
    const GPUBufferPoolStats s2 = session(a, ok2, h2);
    const GPUBufferPoolStats s3 = session(b, ok3, h3);
    const GPUBufferPoolStats s4 = session(a, ok4, h4);
    std::vector<void *> shared;
    std::set_intersection(h1.begin(), h1.end(), h2.begin(), h2.end(), std::back_inserter(shared));
    check("the pool, after trimBufferPool(): no idle buffer" + suffix, s0.idle == 0 && s0.idleBytes == 0);
    check("a first session of 64x48: its output cleared, its input's pixels, 2 buffers made, " + std::to_string(keeps) + " kept idle after it" + suffix,
          ok1 && h1.size() == 2 && s1.allocations - s0.allocations == 2 && s1.reuses == s0.reuses && s1.idle == keeps);
    check("a second one: its output cleared, its input's pixels (not the first's), " + std::to_string(keeps) + " reused, " + std::to_string(2 - keeps) +
          " made" + suffix,
          ok2 && s2.reuses - s1.reuses == keeps && s2.allocations - s1.allocations == 2 - keeps && s2.idle == keeps);
    // (a new buffer may get a released one's handle: at least keeps are the same)
    check("the second one's device handles: " + std::to_string(keeps) + " of the first's" + suffix,
          h2.size() == 2 && static_cast<int>(shared.size()) >= keeps);
    check("a session of another size (40x30): its pixels, its own 2 buffers made" + suffix,
          ok3 && s3.allocations - s2.allocations == 2 && s3.reuses == s2.reuses);
    check("64x48 again: its pixels" + suffix, ok4 && (keeps < 2 || (s4.reuses - s3.reuses == 2 && h4 == h2)));
    {
      // two sessions alive at once: the idle ones go to the first, the second makes its own
      TestImage out1(output, kOfxBitDepthFloat, kOfxImageComponentRGBA, a, 0);
      TestImage in1(source, kOfxBitDepthFloat, kOfxImageComponentRGBA, a, 0);
      TestImage out2(output, kOfxBitDepthFloat, kOfxImageComponentRGBA, a, 0);
      TestImage in2(source, kOfxBitDepthFloat, kOfxImageComponentRGBA, a, 0);
      std::unique_ptr<Fixture> f1 = c.make(device);
      std::unique_ptr<Fixture> f2 = c.make(device);
      std::set<void *> handles;
      int images = 0;
      for (ImageEffect::Image *image : { f1->session.setOutput(output, out1, a), f1->session.getImage(source, &in1),
                                         f2->session.setOutput(output, out2, a), f2->session.getImage(source, &in2) }) {
        if (image) {
          ++images;
          handles.insert(image->getPointerProperty(kOfxImagePropData));
        }
      }
      const GPUBufferPoolStats s = c.stats(device);
      check("two sessions of 64x48 alive at once: 4 different device buffers, " + std::to_string(keeps) + " reused" + suffix,
            images == 4 && handles.size() == 4 && !f1->session.failed() && !f2->session.failed() &&
              s.reuses - s4.reuses == keeps && s.allocations - s4.allocations == 4 - keeps);
      // (the inputs: released with their sessions)
    }
    c.trim(device);
    const GPUBufferPoolStats s5 = c.stats(device);
    check("trimBufferPool(): the idle buffers released" + suffix, s5.idle == 0 && s5.idleBytes == 0);
  }

  struct RenderResult {
    OfxStatus status = kOfxStatFailed;
    bool readBack = false;
    bool failed = true;
    bool cpuRetry = false;
    int liveImages = -1;      ///< after the actions
    float maxError = INFINITY; ///< vs the expected pixels
    /// with halfWindow, every component of the half the action didn't get has the bits of
    /// renderGPUGain()'s clearBits (a GPU session's cleared output: 0, or the device's
    /// Hooks::floatOutputClearBits), not the host's NaN sentinel
    bool unwrittenCleared = false;
  };

  /// runs actions() (Begin/Render/EndSequenceRender: the first failure), with output's image
  /// outputImage over window, in a GPU session or not, and fills result's status, readBack,
  /// failed, cpuRetry and liveImages
  typedef std::function<void(MyHost::MyClipInstance &output, ImageEffect::Image &outputImage, const OfxRectI &window,
                             const std::function<OfxStatus()> &actions, RenderResult &result)>
    RunActions;

  /// Begin/Render/EndSequenceRender of the whole RoD at time 0 of instance, GPUGain with scale 0.5
  /// (r, g and b times 0.5), with source input (a hostDemo input spec; "none": not connected),
  /// sent by run; then result.maxError compares the output with the expected pixels.
  /// halfWindow: the render action gets the left half of the output's window only, so that the
  /// other half stays unwritten, which the comparison must catch: hostDemo's NaN sentinel on the
  /// CPU (an infinite error), with a GPU session clearBits, its device's Hooks::floatOutputClearBits
  /// (the output is float; unwrittenCleared: 0 by default, a finite error)
  inline RenderResult renderGPUGain(MyHost::MyEffectInstance &instance, const std::string &input, bool halfWindow,
                                    const RunActions &run, std::uint32_t clearBits = 0)
  {
    RenderResult result;
    MyHost::MyClipInstance *output = dynamic_cast<MyHost::MyClipInstance *>(instance.getClip(kOfxImageEffectOutputClipName));
    MyHost::MyClipInstance *source = dynamic_cast<MyHost::MyClipInstance *>(instance.getClip(kOfxImageEffectSimpleSourceClipName));
    MyHost::InputSpec spec;
    std::string error;
    MyHost::parseInputSpec(input, spec, error);
    source->setInput(spec);
    source->setUnmappedBitDepth(kOfxBitDepthFloat);
    instance.getClipPreferences();
    const OfxPointD scale = { 1., 1. };
    OfxRectD rod = { 0., 0., 0., 0. };
    instance.getRegionOfDefinitionAction(0., scale,
#ifdef OFX_EXTENSIONS_NUKE
                                         0,
#endif
                                         rod);
    const OfxRectI window = MyHost::canonicalToPixelEnclosing(rod, scale, instance.getProjectPixelAspectRatio());
    std::map<ImageEffect::ClipInstance *, OfxRectD> rois;
    instance.getRegionOfInterestAction(0., scale,
#ifdef OFX_EXTENSIONS_NUKE
                                       0,
#endif
                                       rod, rois);
    instance.setRenderState(scale, window, rois);
    output->releaseOutputImage();
    ImageEffect::Image *outputImage = output->MyHost::MyClipInstance::getImage(0., nullptr);
#ifdef OFX_EXTENSIONS_NUKE
    std::list<std::string> planes(1, kFnOfxImagePlaneColour);
#endif
    auto actions = [&]() {
      OfxStatus st = instance.beginRenderAction(0., 0., 1., false, scale, false, false,
#ifdef OFX_SUPPORTS_OPENGLRENDER
                                                false,
#ifdef OFX_EXTENSIONS_NATRON
                                                nullptr,
#endif
#endif
                                                false
#ifdef OFX_EXTENSIONS_NUKE
                                                , 0
#endif
                                                );
      if (st != kOfxStatOK && st != kOfxStatReplyDefault) {
        return st;
      }
      OfxRectI actionWindow = window;
      if (halfWindow) {
        actionWindow.x2 = window.x1 + (window.x2 - window.x1) / 2;
      }
      st = instance.renderAction(0., kOfxImageFieldNone, actionWindow, scale, false, false,
#ifdef OFX_SUPPORTS_OPENGLRENDER
                                 false,
#ifdef OFX_EXTENSIONS_NATRON
                                 nullptr,
#endif
#endif
                                 false
#if defined(OFX_EXTENSIONS_VEGAS) || defined(OFX_EXTENSIONS_NUKE)
                                 , 0
#endif
#ifdef OFX_EXTENSIONS_VEGAS
                                 , 1
#endif
#ifdef OFX_EXTENSIONS_NUKE
                                 , planes
#endif
                                 );
      const OfxStatus end = instance.endRenderAction(0., 0., 1., false, scale, false, false,
#ifdef OFX_SUPPORTS_OPENGLRENDER
                                                     false,
#ifdef OFX_EXTENSIONS_NATRON
                                                     nullptr,
#endif
#endif
                                                     false
#ifdef OFX_EXTENSIONS_NUKE
                                                     , 0
#endif
                                                     );
      return st == kOfxStatOK && end != kOfxStatOK && end != kOfxStatReplyDefault ? end : st;
    };
    run(*output, *outputImage, window, actions, result);
    MyHost::MyImage *out = dynamic_cast<MyHost::MyImage *>(outputImage);
    if (result.readBack && out) {
      ImageEffect::Image *in = source->getConnected() ? source->MyHost::MyClipInstance::getImage(0., nullptr) : nullptr;
      MyHost::MyImage *src = dynamic_cast<MyHost::MyImage *>(in);
      if (src) {
        result.maxError = 0.f;
        result.unwrittenCleared = halfWindow;
        const int half = window.x1 + (window.x2 - window.x1) / 2;
        for (int y = window.y1; y < window.y2; ++y) {
          for (int x = window.x1; x < window.x2; ++x) {
            for (int c = 0; c < 4; ++c) {
              // (GPUGain's scale is on r, g and b; its alpha is scaled by scaleA, 1)
              const float expected = (c < 3 ? 0.5f : 1.f) * src->getComponentFloat(x, y, c);
              const float value = out->getComponentFloat(x, y, c);
              addError(result.maxError, value, expected);
              std::uint32_t bits = 0;
              std::memcpy(&bits, &value, sizeof bits);
              if (halfWindow && x >= half && bits != clearBits) {
                result.unwrittenCleared = false;
              }
            }
          }
        }
      }
      if (in) {
        in->releaseReference();
      }
    }
    instance.clearRenderState();
    outputImage->releaseReference();
    return result;
  }

  /// runs actions() without a GPU session (a CPU render)
  inline void runOnCPU(MyHost::MyClipInstance &, ImageEffect::Image &, const OfxRectI &,
                       const std::function<OfxStatus()> &actions, RenderResult &result)
  {
    result.status = actions();
    result.readBack = result.status == kOfxStatOK;
    result.failed = false;
  }

  /// runs actions() in session (of a GPU component: setOutput(), readOutput(), liveImages()), which
  /// slot points to meanwhile (the test clips' getImage() returns its images); failed and retry:
  /// the component's failure and CPU retry predicates
  template <class Session>
  void runInSession(Session &session, Session *&slot, MyHost::MyEffectInstance &instance, MyHost::MyClipInstance &output,
                    ImageEffect::Image &outputImage, const OfxRectI &window, const std::function<OfxStatus()> &actions,
                    RenderResult &result, bool (*failed)(const Session &, OfxStatus),
                    bool (*retry)(const ImageEffect::Instance &, const Session &, OfxStatus))
  {
    session.setOutput(output, outputImage, window);
    slot = &session;
    result.status = actions();
    slot = nullptr;
    result.liveImages = session.liveImages();
    result.readBack = result.status == kOfxStatOK && session.readOutput();
    result.failed = failed(session, result.status);
    result.cpuRetry = retry(instance, session, result.status);
  }

} // GPUChecks

#endif // GPU_RENDER_CHECKS_H
