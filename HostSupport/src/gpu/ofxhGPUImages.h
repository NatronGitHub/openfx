#ifndef OFXH_GPU_IMAGES_H
#define OFXH_GPU_IMAGES_H

// Copyright OpenFX and contributors to the OpenFX project.
// SPDX-License-Identifier: BSD-3-Clause

// Internal to HostSupport's GPU components (openfx::HostSupportOpenCL, openfx::HostSupportMetal,
// openfx::HostSupportCUDA), not installed: what their RenderSessions share, apart from the device
// memory itself.
// - PixelLayout, copyRect() and HostRows: the CPU pixels of an image, the copy of a rectangle of
//   them to and from packed rows (bottom up), and the host side of a device copy (the image's own
//   rows, or a staging copy of them, in a reused host buffer, when its rows are top down, or when a
//   copy that needs pixel-aligned rows, an OpenCL Image's, doesn't get them);
// - SessionImages: the images a session gives the plug-in (SessionImage, the base of the API's
//   Image subclass, registers them), its output, its failure flag and log, and its transfer times.

#include "ofxhClip.h"
#include "ofxhGPUPool.h"
#include "ofxhGPUSupport.h"
#include "ofxhImageEffect.h"
#include "ofxhUtilities.h"

#include <cstddef>
#include <cstdint>
#include <cstring>
#include <functional>
#include <memory>
#include <mutex>
#include <set>
#include <string>
#include <vector>

namespace OFX {
  namespace Host {
    namespace GPU {

      /// the bytes of a component of depth, 0 if unknown
      inline int componentBytes(const std::string &depth)
      {
        if (depth == kOfxBitDepthByte) {
          return 1;
        }
        if (depth == kOfxBitDepthShort || depth == kOfxBitDepthHalf) {
          return 2;
        }
        if (depth == kOfxBitDepthFloat) {
          return 4;
        }
        return 0;
      }

      /// the number of components, 0 if unknown
      inline int componentCount(const std::string &components)
      {
        if (components == kOfxImageComponentRGBA) {
          return 4;
        }
        if (components == kOfxImageComponentRGB) {
          return 3;
        }
        if (components == kOfxImageComponentAlpha) {
          return 1;
        }
        return 0;
      }

      /// the pixel layout of an image: its bounds, pixel size and CPU pixels
      struct PixelLayout {
        OfxRectI bounds;
        int pixelBytes;  ///< 0: depth or components unknown
        int components;
        char *data;      ///< the pixel at (bounds.x1, bounds.y1)
        int rowBytes;    ///< may be negative
        std::string depth, componentsName;

        explicit PixelLayout(const ImageEffect::Image &image)
          : bounds(image.getBounds())
          , depth(image.getStringProperty(kOfxImageEffectPropPixelDepth))
          , componentsName(image.getStringProperty(kOfxImageEffectPropComponents))
        {
          components = componentCount(componentsName);
          pixelBytes = componentBytes(depth) * components;
          data = static_cast<char *>(image.getPointerProperty(kOfxImagePropData));
          rowBytes = image.getIntProperty(kOfxImagePropRowBytes);
        }
        int width() const { return bounds.x2 - bounds.x1; }
        int height() const { return bounds.y2 - bounds.y1; }
        /// the bytes of a packed row of the bounds
        size_t packedRow() const { return static_cast<size_t>(width()) * static_cast<size_t>(pixelBytes); }
        /// the CPU pixel at (x, y)
        char *at(int x, int y) const
        {
          return data + static_cast<std::ptrdiff_t>(y - bounds.y1) * rowBytes +
            static_cast<std::ptrdiff_t>(x - bounds.x1) * pixelBytes;
        }
      };

      /// the 32-bit pattern that an output of layout l starts with on the device: floatBits (the
      /// device's Hooks::floatOutputClearBits) for float components, else 0
      inline std::uint32_t outputClearBits(const PixelLayout &l, std::uint32_t floatBits)
      {
        return l.depth == kOfxBitDepthFloat ? floatBits : 0;
      }

      /// Copies the pixels of r (within l's bounds) between l's CPU pixels and rows, packed bottom
      /// up memory whose pixel (x, y) is at rows + (y - originY) * rowsBytes + (x - originX) *
      /// l.pixelBytes: toRows from the CPU image to rows, else back.
      inline void copyRect(const PixelLayout &l, const OfxRectI &r, char *rows, size_t rowsBytes, int originX,
                           int originY, bool toRows)
      {
        const size_t rowSize = static_cast<size_t>(r.x2 - r.x1) * static_cast<size_t>(l.pixelBytes);
        for (int y = r.y1; y < r.y2; ++y) {
          char *p = rows + static_cast<size_t>(y - originY) * rowsBytes +
            static_cast<size_t>(r.x1 - originX) * static_cast<size_t>(l.pixelBytes);
          if (toRows) {
            std::memcpy(p, l.at(r.x1, y), rowSize);
          } else {
            std::memcpy(l.at(r.x1, y), p, rowSize);
          }
        }
      }

      /// The host side of a copy of the pixels of rect (within l's bounds) between l's CPU pixels and
      /// device memory, whose rows are bottom up with positive row bytes (packed or padded):
      /// - l's own rows when its rowBytes is positive (at least a packed row of the bounds, as
      ///   kOfxImagePropRowBytes says; padded rows included) and, if pixelAligned, every row of r
      ///   starts at a multiple of the pixel size in memory (the corner pixel's address and rowBytes
      ///   are): data() is l's pixel (r.x1, r.y1) and pitch() its rowBytes, and the device copy
      ///   reads or writes them in place, with no staging copy;
      /// - else (negative rowBytes, top-down rows, which only CPU images may have; or rows that
      ///   aren't pixel-aligned when the copy needs them), a packed bottom-up copy of them in a
      ///   buffer of the device's staging (HostStaging, reused across copies), aligned for any pixel
      ///   (operator new aligns it to __STDCPP_DEFAULT_NEW_ALIGNMENT__, 16 bytes on 64-bit targets,
      ///   the largest pixel's size; pitch() the bytes of a row of r): toDevice, filled from l; else
      ///   filled by the copy from the device, then given back to l with unstage().
      /// pixelAligned: for OpenCL Image copies, whose host data "must follow the same alignment
      /// rules" as image data, "aligned to the granularity of the data representing a single
      /// pixel" (OpenCL 3.0 API specification, Appendix C, Alignment of Application Data Types).
      /// The device copy must be complete before it ends (or before unstage()), unless the staging
      /// copy is taken over (takeStaging()).
      class HostRows {
      public:
        HostRows(const PixelLayout &l, const OfxRectI &rect, bool toDevice, HostStaging &staging,
                 bool pixelAligned = false)
          : r(intersect(rect, l.bounds))
          , rowSize(static_cast<size_t>(r.x2 - r.x1) * static_cast<size_t>(l.pixelBytes))
        {
          if (empty()) {
            return;
          }
          char *corner = l.at(r.x1, r.y1);
          if (l.rowBytes > 0 && static_cast<size_t>(l.rowBytes) >= l.packedRow() &&
              (!pixelAligned || (l.pixelBytes > 0 && l.rowBytes % l.pixelBytes == 0 &&
                                 reinterpret_cast<std::uintptr_t>(corner) % static_cast<unsigned>(l.pixelBytes) == 0))) {
            _data = corner;
            _pitch = static_cast<size_t>(l.rowBytes);
            return;
          }
          _staging = staging.get(rowSize * static_cast<size_t>(height()));
          _data = _staging.get();
          _pitch = rowSize;
          if (toDevice) {
            copyRect(l, r, _data, rowSize, r.x1, r.y1, /*toRows=*/true);
          }
        }
        HostRows(const HostRows &) = delete;
        HostRows &operator=(const HostRows &) = delete;

        bool empty() const { return r.x2 <= r.x1 || r.y2 <= r.y1; }
        int width() const { return r.x2 - r.x1; }
        int height() const { return r.y2 - r.y1; }
        /// the host pixel (r.x1, r.y1), and the bytes from a row to the next one up (>= rowSize)
        char *data() const { return _data; }
        size_t pitch() const { return _pitch; }
        /// the rows, read back from the device, to l's CPU pixels (nothing to do for l's own rows)
        void unstage(const PixelLayout &l)
        {
          if (staged()) {
            copyRect(l, r, _data, rowSize, r.x1, r.y1, /*toRows=*/false);
          }
        }
        /// the staging copy (null for l's own rows), for a device copy that may still read it
        /// after this ends (SessionImages::keepUntilFence()); data() then points into it
        std::shared_ptr<char> takeStaging() { return std::move(_staging); }

        const OfxRectI r;
        const size_t rowSize;  ///< the bytes of a row of r

      private:
        /// the rows are a staging copy, not l's own
        bool staged() const { return _staging != nullptr; }

        char *_data = nullptr;
        size_t _pitch = 0;
        std::shared_ptr<char> _staging;  ///< (back to the device's staging when the last copy goes)
      };

      /// The image bookkeeping of a GPU RenderSession: the images it gave out and the plug-in hasn't
      /// released yet (SessionImage registers itself), the output, whether a copy failed, and the
      /// time the copies took. Thread-safe, except setOutput().
      class SessionImages {
      public:
        typedef std::function<void(LogLevel level, const std::string &message)> Log;
        /// api: "OpenCL", "Metal" or "CUDA", the prefix of the messages, which go to log
        SessionImages(const char *api, Log log) : _api(api), _log(std::move(log)) {}
        /// releases the output, and deletes the images the plug-in didn't release; releases what
        /// keepUntilFence() kept (the session waited for its copies first)
        ~SessionImages()
        {
          fenced();
          if (_output) {
            _output->releaseReference();
          }
          std::vector<ImageEffect::Image *> left;
          {
            std::lock_guard<std::mutex> lock(_mutex);
            left.assign(_images.begin(), _images.end());
          }
          // "image handle to be disposed of by clipReleaseImage before the action returns"
          // (clipGetImage): the handles left are the plug-in's leaks
          if (!left.empty()) {
            try {
              log(LogLevel::Warning, "the plug-in didn't release " + std::to_string(left.size()) +
                  " image(s) with clipReleaseImage");
            } catch (...) {
              // (the host's logger threw: dropped, in a destructor; C.36)
            }
          }
          for (ImageEffect::Image *i : left) {
            delete i;
          }
        }
        SessionImages(const SessionImages &) = delete;
        SessionImages &operator=(const SessionImages &) = delete;

        /// (the API's Image subclass, constructed and destroyed)
        void add(ImageEffect::Image *image)
        {
          std::lock_guard<std::mutex> lock(_mutex);
          _images.insert(image);
        }
        void remove(ImageEffect::Image *image)
        {
          std::lock_guard<std::mutex> lock(_mutex);
          _images.erase(image);
        }

        bool failed() const
        {
          std::lock_guard<std::mutex> lock(_mutex);
          return _failed;
        }
        int liveImages() const
        {
          std::lock_guard<std::mutex> lock(_mutex);
          return static_cast<int>(_images.size());
        }
        void fail(const std::string &why)
        {
          {
            std::lock_guard<std::mutex> lock(_mutex);
            _failed = true;
          }
          log(LogLevel::Error, why);
        }
        /// RenderSession::transferTimes()
        ImageEffect::GPUTransferTimes transferTimes() const
        {
          std::lock_guard<std::mutex> lock(_mutex);
          return _times;
        }
        /// A ScopedTimer whose time goes to phase of transferTimes() (&GPUTransferTimes::upload or
        /// readback): auto timer = images.timer(...), around a copy
        auto timer(double ImageEffect::GPUTransferTimes::*phase)
        {
          return ScopedTimer([this, phase](double seconds) {
            std::lock_guard<std::mutex> lock(_mutex);
            _times.*phase += seconds;
          });
        }
        /// The host memory of an upload that the device may still read after the call that made it
        /// returns (a non-blocking OpenCL write, a stream-ordered CUDA copy): a reference to image,
        /// the host's CPU image, which the host releases once getImage() returns, and staging, the
        /// packed copy of its rows, if any (HostRows::takeStaging()); both kept until fenced().
        /// OpenCL: "The memory pointed to by ptr cannot be reused by the application after the call
        /// returns" when blocking_write is CL_FALSE (clEnqueueWriteBuffer). The image's reference
        /// count is atomic: any thread may call this.
        void keepUntilFence(ImageEffect::Image &image, std::shared_ptr<char> staging)
        {
          image.addReference();
          std::lock_guard<std::mutex> lock(_mutex);
          _pending.push_back(&image);
          if (staging) {
            _pendingStaging.push_back(std::move(staging));
          }
        }
        /// the host memory of an output's upload (HostFill::get()) that the device may still read
        /// after the call returns: kept until fenced(), as keepUntilFence(image, staging)'s
        void keepUntilFence(std::shared_ptr<const char> fill)
        {
          std::lock_guard<std::mutex> lock(_mutex);
          _pendingFills.push_back(std::move(fill));
        }
        /// after a wait for every copy enqueued before it (a stream synchronization, clFinish):
        /// releases what keepUntilFence() kept for them. The session's destructor calls it after its
        /// own wait, and ~SessionImages releases what is left.
        void fenced()
        {
          std::vector<ImageEffect::Image *> images;
          std::vector<std::shared_ptr<char>> staging;
          std::vector<std::shared_ptr<const char>> fills;
          {
            std::lock_guard<std::mutex> lock(_mutex);
            images.swap(_pending);
            staging.swap(_pendingStaging);
            fills.swap(_pendingFills);
          }
          for (ImageEffect::Image *i : images) {
            i->releaseReference();
          }
        }
        /// when the session's wait failed or couldn't be made (a driver error, a hook that threw):
        /// the copies may still read the host memory that keepUntilFence() kept, so it is leaked,
        /// not released, as a Metal session leaks what nothing waited for
        /// (ofxhMetalRender.mm, Ending::Leak): "The memory pointed to by ptr cannot be reused by the
        /// application after the call returns" (clEnqueueWriteBuffer) until the command completes.
        /// Logs a warning with the counts, whenever anything is leaked.
        void abandonPending()
        {
          size_t images = 0, staging = 0, fills = 0;
          {
            std::lock_guard<std::mutex> lock(_mutex);
            images = _pending.size();
            staging = _pendingStaging.size();
            fills = _pendingFills.size();
            _pending.clear();
            for (std::shared_ptr<char> &v : _pendingStaging) {
              new std::shared_ptr<char>(std::move(v));  // (leaked on purpose: a copy may still read it)
            }
            _pendingStaging.clear();
            for (std::shared_ptr<const char> &f : _pendingFills) {
              new std::shared_ptr<const char>(std::move(f));  // (leaked on purpose, as the staging)
            }
            _pendingFills.clear();
          }
          if (images + staging + fills > 0) {
            log(LogLevel::Warning, "the wait for the copies failed: the host memory that they may still read is "
                "leaked, not released: " + std::to_string(images) + " host image(s), " + std::to_string(staging) +
                " staging copy(ies), " + std::to_string(fills) + " fill buffer(s)");
          }
        }
        /// the message to the session's log, prefixed with "<api>: "
        void log(LogLevel level, const std::string &message) const
        {
          if (_log) {
            _log(level, _api + ": " + message);
          }
        }

        /// whether image can be copied to device memory; fails if not. a ends the message of an empty
        /// image, "an empty image can't be <a>": what the image would become ("an OpenCL buffer or
        /// image", "a Metal texture"), or the copy ("copied to CUDA memory")
        bool copyable(const PixelLayout &l, const char *a)
        {
          if (l.pixelBytes == 0) {
            fail("an image of depth " + l.depth + " and components " + l.componentsName + " can't be copied");
            return false;
          }
          if (l.width() <= 0 || l.height() <= 0 || !l.data) {
            fail(!l.data ? std::string("an image without pixel data") : std::string("an empty image can't be ") + a);
            return false;
          }
          return true;
        }

        /// RenderSession::setOutput(): replaces the output by copy(clip, image, renderWindow), the
        /// device output (whose pixels the session chooses: see the components)
        template <class Copy>
        ImageEffect::Image *setOutput(ImageEffect::ClipInstance &clip, ImageEffect::Image &image,
                                      const OfxRectI &renderWindow, Copy copy)
        {
          if (_output) {
            _output->releaseReference();
            _output = nullptr;
          }
          _outputClip = &clip;
          _outputImage = &image;
          _renderWindow = renderWindow;
          _output = copy(clip, image, renderWindow);
          return _output;
        }
        /// RenderSession::getImage(): the output (another reference) for the output clip, else
        /// copy(clip, *image, its bounds)
        template <class Copy>
        ImageEffect::Image *getImage(ImageEffect::ClipInstance &clip, ImageEffect::Image *image, Copy copy)
        {
          if (&clip == _outputClip) {
            std::lock_guard<std::mutex> lock(_mutex);
            if (_output) {
              _output->addReference();
            }
            return _output;
          }
          return image ? copy(clip, *image, image->getBounds()) : nullptr;
        }
        /// RenderSession::readOutput()'s precondition: there is an output; fails if not
        bool hasOutput()
        {
          if (!_output || !_outputImage) {
            fail("no output to read back");
            return false;
          }
          return true;
        }

        ImageEffect::Image *output() const { return _output; }
        ImageEffect::Image *outputImage() const { return _outputImage; }
        const OfxRectI &renderWindow() const { return _renderWindow; }

      private:
        std::string _api;
        Log _log;
        ImageEffect::ClipInstance *_outputClip = nullptr;
        ImageEffect::Image *_outputImage = nullptr; ///< the host's
        OfxRectI _renderWindow = { 0, 0, 0, 0 };   ///< of setOutput()
        ImageEffect::Image *_output = nullptr;      ///< (the session's reference)
        mutable std::mutex _mutex;
        std::set<ImageEffect::Image *> _images;
        std::vector<ImageEffect::Image *> _pending;          ///< keepUntilFence()'s host images
        std::vector<std::shared_ptr<char>> _pendingStaging;  ///< and their staging copies
        std::vector<std::shared_ptr<const char>> _pendingFills;  ///< the fills of the outputs' uploads
        bool _failed = false;
        ImageEffect::GPUTransferTimes _times;
      };

      /// An image of a GPU RenderSession (the API's Handle derives from it): data (the device
      /// memory, a pointer or an object of the API) and rowBytes, with image's clip, render scale,
      /// bounds, RoD, field and identifier, and the properties a GPU copy keeps from it: its depth,
      /// components, premultiplication, pixel aspect ratio and attached transform (the Image
      /// constructor sets the others). Registered with images (SessionImages::add()) while it lives.
      class SessionImage : public ImageEffect::Image {
      public:
        SessionImage(SessionImages &images, ImageEffect::ClipInstance &clip, const ImageEffect::Image &image, void *data,
                     int rowBytes)
          : ImageEffect::Image(clip,
                               image.getDoubleProperty(kOfxImageEffectPropRenderScale, 0),
                               image.getDoubleProperty(kOfxImageEffectPropRenderScale, 1),
                               data, image.getBounds(), image.getROD(), rowBytes,
                               image.getStringProperty(kOfxImagePropField),
                               image.getStringProperty(kOfxImagePropUniqueIdentifier))
          , _images(images)
        {
          setStringProperty(kOfxImageEffectPropPixelDepth, image.getStringProperty(kOfxImageEffectPropPixelDepth));
          setStringProperty(kOfxImageEffectPropComponents, image.getStringProperty(kOfxImageEffectPropComponents));
          setStringProperty(kOfxImageEffectPropPreMultiplication, image.getStringProperty(kOfxImageEffectPropPreMultiplication));
          setDoubleProperty(kOfxImagePropPixelAspectRatio, image.getDoubleProperty(kOfxImagePropPixelAspectRatio));
          copyAttachedTransform(image, *this);
          _images.add(this);
        }
        ~SessionImage() override { _images.remove(this); }
        SessionImage(const SessionImage &) = delete;
        SessionImage &operator=(const SessionImage &) = delete;

      private:
        /// (not through the session: its unique_ptr is null while ~SessionImages deletes the images left)
        SessionImages &_images;
      };

    } // GPU
  } // Host
} // OFX

#endif // OFXH_GPU_IMAGES_H
