#ifndef OFXH_GPU_IMAGE_H
#define OFXH_GPU_IMAGE_H

// Copyright OpenFX and contributors to the OpenFX project.
// SPDX-License-Identifier: BSD-3-Clause

/** @file ofxhGPUImage.h

  An image in GPU memory that outlives the RenderSession that rendered it, so that the next effect
  reads it there, without a copy to the host and back. Part of HostSupport (no GPU library or header is
  needed). The OpenGL (ofxhOpenGLRender.h), CUDA (ofxhCUDARender.h), OpenCL (ofxhOpenCLRender.h) and
  Metal (ofxhMetalRender.h) components make and use them.

  A host's chain of two renders, within one API and device (OpenGL: one Context; CUDA: best on
  one Stream; OpenCL: best on one Queue, in one mode, Buffers or Images; Metal: the same, Buffers
  or Textures):

    producer: session.setOutput(image, window);  ... render ...
              // (only an output that readOutput() would read: kOfxStatOK, and no inputFailed())
              GPUImagePtr kept = session.canKeepOutput() ? session.keepOutput() : nullptr;
              // (null: readOutput() if it can't be kept; if keepOutput() failed, inputFailed(), the others: failed())
    consumer: input->setGPUImage(kept, GPUImageUse::Last);  // on what ClipInstance::getImage() returns
              ... render: the session gives it to the plug-in, with no upload ...
    later:    readBack(...)  // for a consumer on the CPU (the component's Render header)
*/

#include "ofxCore.h"

#include <cstddef>
#include <memory>
#include <string>
#include <utility>

namespace OFX {
  namespace Host {
    namespace ImageEffect {

      /// Made by RenderSession::keepOutput(). The work that writes it may still be running: it is
      /// ordered, and a later command on the same queue (OpenGL: of the same context) comes after
      /// it. Its pixels don't change while it is available(). One session at a time uses it, and
      /// one thread at a time (the host's duty).
      class GPUImage {
      public:
        /// the API, and the kind of memory: a plug-in gets one kind only
        enum class API { OpenGL, CUDA, MetalBuffer, MetalTexture, OpenCLBuffer, OpenCLImage };

        /// Gives the memory back, on any thread, without waiting for the image's work. OpenGL: the
        /// texture is deleted now if its context is current here, else when it is next current
        /// (Context::pendingDeletionBytes()); the context may be destroyed before the image.
        /// CUDA: the next render on the same Stream can use the memory at once; the Stream may be
        /// destroyed before the image, its Device not. OpenCL, Metal: the same, with its Queue. The
        /// component's Hooks::driverCall runs on this thread
        virtual ~GPUImage() = default;
        GPUImage(const GPUImage &) = delete;
        GPUImage &operator=(const GPUImage &) = delete;

        API api() const { return _api; }
        /// where it can be used: the component's Device, or the OpenGL Context. To compare only
        const void *device() const { return _device; }
        /// its pixels, all valid: the first one is (x1, y1), and the rows go up
        const OfxRectI &bounds() const { return _bounds; }
        const std::string &depth() const { return _depth; }            ///< kOfxBitDepthFloat...
        const std::string &components() const { return _components; }  ///< kOfxImageComponentRGBA...
        int rowBytes() const { return _rowBytes; }                     ///< 0: a texture or an OpenCL Image
        std::size_t bytes() const { return _bytes; }                   ///< on the device, for a host's budget
        /// It still has its pixels. false after a GPUImageUse::Last reader took the texture
        /// (OpenGL), after its context was destroyed, or while the context can't be made current
        /// (until it can again). CUDA: false when its Device isn't usable(), or after the last wait of
        /// its Stream failed, as the Stream ended; OpenCL: the same, with its Queue.
        /// Metal: false after the last wait of its Queue failed. Render the image again then
        virtual bool available() const = 0;

      protected:
        GPUImage(API api, const void *device, const OfxRectI &bounds, std::string depth, std::string components,
                 int rowBytes, std::size_t bytes)
          : _api(api), _device(device), _bounds(bounds), _depth(std::move(depth))
          , _components(std::move(components)), _rowBytes(rowBytes), _bytes(bytes) {}

      private:
        const API _api;
        const void *const _device;
        const OfxRectI _bounds;
        const std::string _depth, _components;
        const int _rowBytes;
        const std::size_t _bytes;
      };
      typedef std::shared_ptr<GPUImage> GPUImagePtr;

      /// Who reads a GPUImage after this clip. In OpenGL, "For input clips, this also deletes the
      /// texture from OpenGL" (clipFreeTexture, ofxGPURender.h), so only the last reader gets the
      /// texture itself. An image given twice to one session, for two clips: say Last only for the
      /// fetch after which no other comes, so decide when the clip is fetched, since the plug-in
      /// chooses the order. Shared for both is always right, and costs a copy. The same holds for
      /// a clip that the plug-in fetches again: after Last, the image isn't available(), and the
      /// host renders it again or gives the pixels in host memory.
      /// In CUDA both are the same: every reader gets the image's own memory, or a part of it, with
      /// no copy, and it stays available(). In OpenCL and Metal too, but a part is a copy,
      /// and in Metal an image of another Queue as well.
      enum class GPUImageUse {
        Shared,  ///< others read it later: the plug-in gets a copy, made on the GPU
        Last     ///< nobody does: the plug-in gets the texture, and available() becomes false
                 ///< (a copy, for a part of the image or another depth: then it stays)
      };

      /// What a RenderSession did with its images, next to its transferTimes()
      struct GPUTransferCounts {
        int uploads = 0;    ///< inputs copied from host memory
        int readbacks = 0;  ///< outputs copied to host memory (readOutput())
        int reused = 0;     ///< inputs given from a GPUImage, with or without a copy
        int kept = 0;       ///< outputs kept (keepOutput())
        int copies = 0;     ///< of the reused ones, those copied within the device (Shared, a part, another depth)
        /// CUDA, OpenCL, Metal: the waits for earlier work, for an input whose image is on another Stream or
        /// Queue; CUDA: also before the render of a plug-in without streams
        int waits = 0;
      };

      /// What a wait for the work of a CUDA Stream or an OpenCL or Metal Queue says (wait(), readBack())
      enum class GPUWaitResult {
        Done,     ///< all the work is done, without an error
        Refused,  ///< a RenderSession is open on it: nothing was waited for, and nothing is
                  ///< lost; ask again after it
        Failed    ///< the wait failed, or some work since the last one did
      };

    } // ImageEffect
  } // Host
} // OFX

#endif // OFXH_GPU_IMAGE_H
