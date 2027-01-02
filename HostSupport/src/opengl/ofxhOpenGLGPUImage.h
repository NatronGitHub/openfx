#ifndef OFXH_OPENGL_GPU_IMAGE_H
#define OFXH_OPENGL_GPU_IMAGE_H

// Copyright OpenFX and contributors to the OpenFX project.
// SPDX-License-Identifier: BSD-3-Clause

// Private to openfx::HostSupportOpenGL: the GPUImages (ofxhGPUImage.h) of a context.

#include "ofxhGPUImage.h"
#include "ofxhOpenGLFunctions.h"
#include "ofxhOpenGLTexture.h"

#include <atomic>
#include <cstddef>
#include <mutex>
#include <vector>

namespace OFX {
  namespace Host {
    namespace OpenGL {
      namespace Detail {

        /// What the GPUImages of a context share with it: they may outlive it, and be destroyed on
        /// any thread. Its mutex is the last one taken: nothing is called with it held.
        struct ContextImages {
          std::mutex mutex;
          Context *context = nullptr;        ///< nullptr once it is destroyed, with its textures
          int live = 0;                      ///< the images that still have their texture
          std::vector<GLuint> deferred;      ///< the textures to delete when the context is next current
          std::size_t deferredBytes = 0;     ///< Context::pendingDeletionBytes()
          std::atomic<bool> any{ false };    ///< deferred isn't empty (to be read without the mutex)
          /// the last make-current failed: the images can't be used until one works
          std::atomic<bool> lost{ false };
        };

        /// A texture that RenderSession::keepOutput() kept
        class TextureImage : public ImageEffect::GPUImage {
        public:
          /// takes texture's OpenGL texture (made complete by Texture::prepareToKeep())
          TextureImage(const std::shared_ptr<ContextImages> &images, const Context &context, OpenGL::Texture &texture);
          /// deletes the texture now if its context is current here, else when it next is
          ~TextureImage() override;

          bool available() const override;
          Context *context() const;
          PixelDepth pixelDepth() const { return _depth; }
          Components pixelComponents() const { return _components; }
          /// the texture, which stays this image's; 0 once it was taken
          GLuint name() const;
          /// the texture, which becomes the caller's: not available() any more; 0 if it was taken
          GLuint take();

        private:
          const std::shared_ptr<ContextImages> _images;
          const PixelDepth _depth;
          const Components _components;
          GLuint _name = 0;
        };

        /// A Texture on image's OpenGL texture, which stays image's (it must be available())
        class BorrowedTexture {
        public:
          BorrowedTexture(const Context &context, const TextureImage &image);
          ~BorrowedTexture();
          BorrowedTexture(const BorrowedTexture &) = delete;
          BorrowedTexture &operator=(const BorrowedTexture &) = delete;
          const OpenGL::Texture &texture() const { return _texture; }

        private:
          OpenGL::Texture _texture;
        };

      } // Detail
    } // OpenGL
  } // Host
} // OFX

#endif // OFXH_OPENGL_GPU_IMAGE_H
