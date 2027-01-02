#ifndef OFXH_OPENGL_TEXTURE_H
#define OFXH_OPENGL_TEXTURE_H

// Copyright OpenFX and contributors to the OpenFX project.
// SPDX-License-Identifier: BSD-3-Clause

/** @file ofxhOpenGLTexture.h

  OpenGL textures of OFX image rectangles, for the OpenGL render suite (ofxGPURender.h):
  upload of an image (bounds, rowBytes, components, depth) to a texture, readback of a texture
  to an image, and a texture as the render target. The texture target and index are those of
  the kOfxImageEffectPropOpenGLTextureTarget and kOfxImageEffectPropOpenGLTextureIndex
  properties. Part of openfx::HostSupportOpenGL (see ofxhOpenGLContext.h).

  Pixels are copied as they are: no colour, premultiplication or orientation change (OFX images
  and OpenGL textures both start at the bottom row). A depth change between the image and the
  texture is OpenGL's normalized conversion (byte 255 and short 65535 are 1.0).
  Textures are GL_RGBA8, GL_RGBA16, GL_RGBA16F or GL_RGBA32F, also for Alpha and RGB images,
  which are uploaded and read back with the client format GL_ALPHA or GL_RGB: an Alpha texture
  samples as (0, 0, 0, alpha) and an RGB one as (r, g, b, 1) on every context, and a plug-in
  rendering to one writes alpha to .a (as in Natron and the openfx-misc OpenGL plug-ins), or
  r, g and b to .rgb. The transfers save and restore the pixel-store state and the pixel buffer
  bindings they change.

  Create, use and destroy a Texture with its context current (CurrentContext). Errors throw:
  std::bad_alloc when OpenGL is out of memory (GL_OUT_OF_MEMORY, or Texture::TooLarge for a texture
  larger than the context's GL_MAX_TEXTURE_SIZE), std::runtime_error otherwise.
*/

#include "ofxCore.h"
#include "ofxhOpenGLContext.h"

#include <cstdint>
#include <new>
#include <string>

namespace OFX {
  namespace Host {
    namespace OpenGL {

      /// the OFX pixel depths a texture can have (kOfxBitDepthByte, Short, Half, Float)
      enum class PixelDepth { Byte, Short, Half, Float };
      /// the OFX components a texture can have (kOfxImageComponentRGBA, RGB, Alpha)
      enum class Components { RGBA, RGB, Alpha };

      /// from and to the OFX strings; false if s isn't one
      bool pixelDepthFromOfx(const std::string &s, PixelDepth &depth);
      const char *pixelDepthToOfx(PixelDepth depth);
      bool componentsFromOfx(const std::string &s, Components &components);
      const char *componentsToOfx(Components components);
      /// the number of components (4, 3, 1), and the size of a pixel
      int componentCount(Components components);
      int bytesPerPixel(PixelDepth depth, Components components);

      /// An OFX image rectangle in memory, as in an image handle (kOfxImagePropData,
      /// kOfxImagePropBounds, kOfxImagePropRowBytes, which may be negative)
      struct ImageRect {
        void *data = nullptr;           ///< the pixel at (bounds.x1, bounds.y1)
        OfxRectI bounds = { 0, 0, 0, 0 };
        int rowBytes = 0;
        PixelDepth depth = PixelDepth::Float;
        Components components = Components::RGBA;
      };

      namespace Detail {
        class BorrowedTexture;
        class TextureImage;
      }

      /// A GL_TEXTURE_2D texture of an OFX pixel rectangle: texel (0, 0) is pixel
      /// (bounds.x1, bounds.y1). Its contents are undefined until uploaded, cleared or rendered.
      /// It may be one that an earlier Texture of the same size and depth on the context gave
      /// back (Hooks::bufferPoolBytes): with the sampling parameters of a new one that a plug-in
      /// uses on a colour texture (GL_NEAREST filters, GL_CLAMP_TO_EDGE wrap modes, OpenGL's
      /// defaults for the levels, LOD, swizzle, border colour, comparison mode and anisotropy),
      /// one level, bound to no texture unit, and the previous pixels.
      class Texture {
      public:
        /// thrown for a texture larger than the context's GL_MAX_TEXTURE_SIZE: out of OpenGL
        /// memory for the spec (clipLoadTexture's kOfxStatErrMemory), so a std::bad_alloc, whose
        /// what() is "OpenGL: no texture of size WxH (GL_MAX_TEXTURE_SIZE n)" (a fixed buffer:
        /// copying the exception can't throw)
        class TooLarge : public std::bad_alloc {
        public:
          TooLarge(int width, int height, int maxSize) noexcept;
          const char *what() const noexcept override { return _what; }

        private:
          char _what[96];
        };

        /// throws TooLarge for bounds larger than GL_MAX_TEXTURE_SIZE, std::bad_alloc if OpenGL
        /// is out of memory, std::runtime_error for other errors
        Texture(const Context &context, const OfxRectI &bounds, PixelDepth depth, Components components);
        /// gives the texture back to the context's idle textures, or deletes it if it isn't one
        /// the next Texture can be given: the plug-in re-specified it or made mipmap levels, it is
        /// attached to a framebuffer bound now, the pool keeps none, or deleteWhenDestroyed() (it
        /// is unbound from the texture units either way, as glDeleteTextures does; not from the
        /// image units, nor from a framebuffer that isn't bound). Deletes its framebuffer. Never
        /// throws.
        ~Texture();
        Texture(const Texture &) = delete;
        Texture &operator=(const Texture &) = delete;

        /// kOfxImageEffectPropOpenGLTextureIndex (a GLuint) and Target (a GLenum)
        unsigned int index() const { return _index; }
        int target() const;
        const OfxRectI &bounds() const { return _bounds; }
        PixelDepth depth() const { return _depth; }
        Components components() const { return _components; }
        /// the rowBytes of an image of the texture, as in the texture handle (kOfxImagePropRowBytes)
        int rowBytes() const;

        /// copies the pixels of image inside the texture bounds to the texture (the other
        /// texels are unchanged); the components must be the texture's, the depth may differ
        void upload(const ImageRect &image);
        /// copies the texels inside image.bounds to the image (its other pixels are unchanged)
        void readback(const ImageRect &image) const;
        /// sets all texels to transparent black, or those of a float texture to floatBits (the bits
        /// of every component, as a float: std::memcpy(); Hooks::floatOutputClearBits), whatever
        /// the scissor and the colour mask (the clear colour is restored)
        void clear(std::uint32_t floatBits = 0);
        /// makes the texture the color buffer (render target): binds a framebuffer with it as
        /// color attachment 0 (the viewport is unchanged)
        void bindAsRenderTarget();
        /// After a lost context: forgets the texture and framebuffer names, so that the
        /// destructor makes no OpenGL call
        void abandon() { _index = 0; _framebuffer = 0; }
        /// the destructor deletes the texture, instead of giving it back to the context: for an
        /// input texture that the plug-in frees, which clipFreeTexture deletes ("the OpenGL
        /// texture it referred to has been deleted (for source clips)", ofxGPURender.h)
        void deleteWhenDestroyed() { _reuse = false; }

      private:
        // For the images that stay on the GPU between two renders (ofxhGPUImage.h)
        friend class RenderSession;
        friend class Detail::TextureImage;
        friend class Detail::BorrowedTexture;

        /// An existing OpenGL texture of the context, of that size, depth and components: index,
        /// which release() of another Texture gave, or 0: then adopt() one
        Texture(const Context &context, const OfxRectI &bounds, PixelDepth depth, Components components,
                unsigned int index);
        void adopt(unsigned int index) { _index = index; }
        /// Gives the OpenGL texture away: returns its index, and deletes the framebuffer. This
        /// Texture has none any more
        unsigned int release();
        /// Once it is rendered: makes the texture one that another render reads as if it came from
        /// host memory. Sets the channels that its components lack, where the plug-in may have left
        /// anything (Alpha: r, g and b 0; RGB: a 1), puts back the sampling parameters of a new
        /// texture, unbinds it from the texture units, and flushes OpenGL. Throws on an OpenGL
        /// error, and if the plug-in changed the texture's size or format.
        void prepareToKeep();
        /// copies the texels of from, a texture of the same context and components, that are inside
        /// this texture's bounds; the depths may differ
        void copyFrom(const Texture &from);

        void bindFramebuffer() const;
        const Context &_context;
        OfxRectI _bounds;
        PixelDepth _depth;
        Components _components;
        unsigned int _index = 0;
        mutable unsigned int _framebuffer = 0;   ///< created by the first bindFramebuffer()
        bool _reuse = true;                      ///< (deleteWhenDestroyed())
      };

    } // OpenGL
  } // Host
} // OFX

#endif // OFXH_OPENGL_TEXTURE_H
