// Copyright OpenFX and contributors to the OpenFX project.
// SPDX-License-Identifier: BSD-3-Clause

// ofxhOpenGLRender.h: OpenGL renders of HostSupport effect instances (ofxGPURender.h).

#include "ofxhOpenGLRender.h"
#include "ofxhOpenGLFunctions.h"
#include "ofxhOpenGLGPUImage.h"

#ifdef OFX_SUPPORTS_OPENGLRENDER

#include "ofxGPURender.h"
#include "ofxOpenGLRender.h"

#include <algorithm>
#include <new>
#include <stdexcept>
#include <vector>

namespace OFX {
  namespace Host {
    namespace OpenGL {

      RenderMode chooseRenderMode(const ImageEffect::Instance &effect, bool hostHasOpenGL)
      {
        // kOfxImageEffectPropOpenGLRenderSupported: "true" - "a host or plug-in can support OpenGL
        // accelerated rendering, in the case of plug-ins this also means that it is capable of CPU
        // based rendering in the absence of a GPU, unless it sets kOfxImageEffectPropCPURenderSupported
        // to "false""; "needed" - "only for plug-ins, this means that
        // an plug-in has to have OpenGL support, without which it cannot work."
        // kOfxImageEffectPropCPURenderSupported: "false" - "the host or plug-in does not support CPU
        // rendering" (ofxGPURender.h, OFX 1.5.1): ImageEffect::canRenderOnCPU(), the rule of the
        // four GPU components (OpenGL "needed" refuses the CPU unless the plug-in set the CPU to
        // "true")
        const std::string &gl = effect.getProps().getStringProperty(kOfxImageEffectPropOpenGLRenderSupported);
        if (hostHasOpenGL && (gl == "needed" || gl == "true")) {
          return RenderMode::OpenGL;
        }
        return ImageEffect::canRenderOnCPU(effect) ? RenderMode::CPU : RenderMode::None;
      }

      bool gpuFailed(const RenderSession &session, OfxStatus st)
      {
        return session.inputFailed() || ImageEffect::gpuRenderFailed(st);
      }

      bool cpuRetryAllowed(const ImageEffect::Instance &effect, const RenderSession &session, OfxStatus st)
      {
        return gpuFailed(session, st) && chooseRenderMode(effect, false) == RenderMode::CPU;
      }

      ////////////////////////////////////////////////////////////////////////////////
      // FetchRenderScope

      /// the FetchRenderScopes open on this thread
      static thread_local int tFetchRenders = 0;

      FetchRenderScope::FetchRenderScope() { ++tFetchRenders; }
      FetchRenderScope::~FetchRenderScope() { --tFetchRenders; }
      bool FetchRenderScope::active() { return tFetchRenders > 0; }

      ////////////////////////////////////////////////////////////////////////////////
      // Attachment

      static OfxStatus attachedAction(ImageEffect::Instance &effect, void *&contextData)
      {
        contextData = nullptr;
#ifdef OFX_EXTENSIONS_NATRON
        return effect.contextAttachedAction(contextData);
#else
        return effect.contextAttachedAction();
#endif
      }

      static OfxStatus detachedAction(ImageEffect::Instance &effect, void *contextData)
      {
#ifdef OFX_EXTENSIONS_NATRON
        return effect.contextDetachedAction(contextData);
#else
        (void)contextData;
        return effect.contextDetachedAction();
#endif
      }

      Attachment::~Attachment()
      {
        try {
          detach();
        } catch (...) {
          // a destructor doesn't throw
        }
        // Detached couldn't be sent on some contexts: the instance is gone, so they no longer
        // count it (ContextPool::releaseIdle() may destroy them)
        std::lock_guard<std::mutex> lock(_mutex);
        for (const Attached &a : _attached) {
          a.context->attachmentChanged(-1);
        }
        _attached.clear();
      }

      Context *Attachment::context() const
      {
        std::lock_guard<std::mutex> lock(_mutex);
        return _attached.empty() ? nullptr : _attached.front().context;
      }

      int Attachment::contexts() const
      {
        std::lock_guard<std::mutex> lock(_mutex);
        return static_cast<int>(_attached.size());
      }

      bool Attachment::failed() const
      {
        std::lock_guard<std::mutex> lock(_mutex);
        return _failed;
      }

      Attachment::Attached *Attachment::find(const Context *context)
      {
        for (Attached &a : _attached) {
          if (a.context == context) {
            return &a;
          }
        }
        return nullptr;
      }

      /// the status of Attached or Detached: kOfxStatFailed, "the host should not attempt to run
      /// the plug-in in OpenGL render mode" (other errors too); kOfxStatErrMemory, "this may be
      /// called again after a memory purge"
      static bool refusesOpenGL(OfxStatus st)
      {
        return st != kOfxStatOK && st != kOfxStatReplyDefault && st != kOfxStatErrMemory;
      }

      OfxStatus Attachment::detachLocked(std::unique_lock<std::mutex> &lock, CurrentContext *current, Context *context)
      {
        // "The host must call this with the same OpenGL context active as it called with the
        // corresponding kOfxActionOpenGLContextAttached." (kOfxActionOpenGLContextDetached).
        // The caller's context is released (with its enclosing scopes) while waiting for that
        // one: no thread holds a context while it waits for another, so two threads that swap
        // instances between the same two contexts don't deadlock (like the lock order of CP.21,
        // for contexts). A render that a fetch waits for (FetchRenderScope) doesn't wait for a
        // context that a suspended render of another thread reserves: that may be the fetching
        // render, so this one fails instead, still attached there (the host renders on the CPU if
        // the plug-in can, see RenderSession()). The other renders, and detach(), wait.
        void *data = find(context)->data;
        lock.unlock();
        if (current) {
          current->release();
        }
        bool sent = false;
        OfxStatus st = kOfxStatFailed;
        {
          // the caller's context is current again at the end, also if Detached throws (E.6)
          struct Reacquire {
            CurrentContext *c;
            ~Reacquire() { if (c) c->reacquire(); }
          } reacquire = { current };
          CurrentContext other(*context, /*waitIfReserved=*/!current || !FetchRenderScope::active());
          if (other.ok()) {
            st = detachedAction(_effect, data);
            sent = true;
          }
        }
        lock.lock();
        if (!sent || st == kOfxStatErrMemory) {
          // not sent (the thread holds another context, or the backend failed), or to be sent
          // again: still attached, so no Attached elsewhere
          return sent ? st : kOfxStatFailed;
        }
        _attached.erase(_attached.begin() + (find(context) - _attached.data()));
        context->attachmentChanged(-1);
        _failed = _failed || refusesOpenGL(st);
        return st;
      }

      /// sets _switching (and _attachOnly for a concurrent attach, _unmarkedDetach for the
      /// detach phase of an unmarked switch or of detach()) for its lifetime, and resets them
      /// (with the lock) and notifies the waiters at its end, also when an action throws (E.6)
      class Attachment::Switch {
      public:
        Switch(Attachment &a, std::unique_lock<std::mutex> &lock, bool attachOnly, bool unmarkedDetach)
          : _a(a), _lock(lock)
        {
          _a._switching = true;
          _a._attachOnly = attachOnly;
          _a._unmarkedDetach = unmarkedDetach;
          // a marked render (FetchRenderScope) waiting in beginRender() gives up on an unmarked
          // detach, which may wait for the context its fetch reserves
          _a._changed.notify_all();
        }
        /// the detach phase is over (the Attached phase waits for no context)
        void detached() { _a._unmarkedDetach = false; }
        ~Switch()
        {
          if (!_lock.owns_lock()) {
            _lock.lock();
          }
          _a._switching = false;
          _a._attachOnly = false;
          _a._unmarkedDetach = false;
          _a._changed.notify_all();
        }
      private:
        Attachment &_a;
        std::unique_lock<std::mutex> &_lock;
      };

      OfxStatus Attachment::detach()
      {
        Context *const held = heldContext();
        std::unique_lock<std::mutex> lock(_mutex);
        // a thread that holds a context waits for nothing: it can send Detached only on that
        // context, and only if no render of the instance runs
        const bool onlyHeld = _attached.size() == 1 && _attached.front().context == held &&
          _attached.front().renders == 0 && !_switching;
        if ((held && !_attached.empty() && !onlyHeld) || (!held && reservedContext())) {
          return _attached.empty() ? kOfxStatReplyDefault : kOfxStatFailed;
        }
        const auto idle = [&] {
          if (_switching) {
            return false;
          }
          for (const Attached &a : _attached) {
            if (a.renders > 0) {
              return false;
            }
          }
          return true;
        };
        _changed.wait(lock, idle);
        if (_attached.empty()) {
          return kOfxStatReplyDefault;
        }
        Switch guard(*this, lock, /*attachOnly=*/false, /*unmarkedDetach=*/true);
        return detachAll(lock, nullptr);
      }

      OfxStatus Attachment::detachAll(std::unique_lock<std::mutex> &lock, CurrentContext *current, Context *keep)
      {
        OfxStatus result = kOfxStatOK;
        for (;;) {
          // the last attached context other than keep
          Context *c = nullptr;
          for (auto a = _attached.rbegin(); a != _attached.rend() && !c; ++a) {
            c = a->context != keep ? a->context : nullptr;
          }
          if (!c) {
            return result;
          }
          const OfxStatus st = detachLocked(lock, current, c);
          if (find(c)) {
            return st == kOfxStatOK || st == kOfxStatReplyDefault ? kOfxStatFailed : st; // still attached there
          }
          if (current && !current->ok()) {
            return kOfxStatFailed; // the caller's context is lost
          }
          if (st != kOfxStatOK && st != kOfxStatReplyDefault) {
            result = st;
          }
        }
      }

      OfxStatus Attachment::beginRender(CurrentContext &current, void *&data)
      {
        data = nullptr;
        if (!current.ok()) {
          return kOfxStatFailed;
        }
        Context *const target = &current.context();
        std::unique_lock<std::mutex> lock(_mutex);
        // Three outcomes:
        // - join: the instance is attached to this context, and to no other or only to contexts
        //   with context data (also while another thread only attaches it elsewhere: its renders
        //   here don't wait for that; never during a detach, which would send Detached under them);
        // - attach concurrently: every context it is attached to has context data (Natron), so it
        //   is attached here too, after another thread's Attached or Detached;
        // - switch (OFX 1.5.1, or a plug-in that returned NULL on one of its contexts): wait for
        //   its renders on the other contexts, without holding this one, detach from all of them,
        //   then attach here, unless it is attached here already (then it stays, and the render
        //   joins: no Detached and Attached on this context).
        const auto concurrent = [&] {
          if (_attached.empty()) {
            return false;
          }
          for (const Attached &a : _attached) {
            if (!a.data) {
              return false;
            }
          }
          return true;
        };
        // ("If the plugin returns NULL as outArgs of kOfxActionOpenGLContextAttached, it is
        // supposed to follow the OpenFX spec": attached to one context, or the renders wait)
        const auto joins = [&] {
          return find(target) && (_attached.size() == 1 || concurrent()) && (!_switching || _attachOnly);
        };
        const auto mustWait = [&] {
          if (joins()) {
            return false;
          }
          if (_switching) {
            return true;
          }
          if (concurrent()) {
            return false;
          }
          for (const Attached &a : _attached) {
            if (a.context != target && a.renders > 0) {
              return true;
            }
          }
          return false;
        };
        // A render that a fetch waits for (FetchRenderScope) doesn't wait for the detach phase of
        // another thread's unmarked switch of the instance, or of detach(): it may wait for the
        // context the fetch reserves (detachLocked()). It waits for the rest: marked switches,
        // first attaches and Attached phases wait for no reserved context.
        const bool marked = FetchRenderScope::active();
        const auto unmarkedDetach = [&] { return marked && _unmarkedDetach; };
        while (!_failed && mustWait()) {
          if (reservedContext() || unmarkedDetach()) {
            // a render of this thread reserves a context, or a fetch waits for this render: no
            // waiting
            return kOfxStatFailed;
          }
          lock.unlock();
          current.release();
          lock.lock();
          // (unmarkedDetach(): fails at the next turn, with current made current again)
          _changed.wait(lock, [&] { return _failed || !mustWait() || unmarkedDetach(); });
          lock.unlock();
          const bool ok = current.reacquire();
          lock.lock();
          if (!ok) {
            return kOfxStatFailed;
          }
        }
        if (_failed) {
          return kOfxStatFailed; // a kOfxStatFailed from Attached or Detached: no OpenGL any more
        }
        if (joins()) {
          Attached *a = find(target);
          ++a->renders;
          data = a->data;
          return kOfxStatOK;
        }
        // "A host cannot call kOfxActionOpenGLContextAttached on the same instance without an
        // intervening kOfxActionOpenGLContextDetached. A host can have a plug-in swap OpenGL
        // contexts by issuing a attach/detach for the first context then another attach for the
        // next context." (kOfxActionOpenGLContextAttached): detached from every other context
        // first, unless all of them have context data
        const bool attachOnly = concurrent();
        const bool detaching = !attachOnly && _attached.size() > (find(target) ? 1u : 0u);
        Switch guard(*this, lock, attachOnly, /*unmarkedDetach=*/detaching && !marked);
        OfxStatus st = kOfxStatOK;
        if (!attachOnly) {
          st = detachAll(lock, &current, target);
          if (_attached.size() > (find(target) ? 1u : 0u) || !current.ok()) {
            // Detached wasn't sent, or must be sent again, or this context is lost
            return st == kOfxStatOK || st == kOfxStatReplyDefault ? kOfxStatFailed : st;
          }
          guard.detached();
        }
        if (_failed) {
          return kOfxStatFailed;
        }
        if (Attached *a = find(target)) {
          // attached here already: it stays (an Attached here would need a Detached first)
          ++a->renders;
          data = a->data;
          return kOfxStatOK;
        }
        lock.unlock();
        void *attachedData = nullptr;
        st = attachedAction(_effect, attachedData);
        lock.lock();
        if (st == kOfxStatOK || st == kOfxStatReplyDefault) {
          _attached.push_back(Attached{ target, attachedData, 1 });
          target->attachmentChanged(+1);
          data = attachedData;
        }
        _failed = refusesOpenGL(st);
        return st;
      }

      void Attachment::endRender(Context *context)
      {
        std::lock_guard<std::mutex> lock(_mutex);
        if (Attached *a = find(context)) {
          --a->renders;
        }
        _changed.notify_all();
      }

      ////////////////////////////////////////////////////////////////////////////////
      // RenderSession

      /// A texture handle (clipLoadTexture). It owns the texture of an input clip: "For input
      /// clips, this also deletes the texture from OpenGL. [...] for the Output clip, it just
      /// releases the handle but does not delete the texture (since the host will need to read
      /// it)." (clipFreeTexture). So an input texture that the plug-in frees is deleted; the
      /// output's, and the inputs' that it didn't free, which the session disposes of when it
      /// ends, go back to the context's idle textures (Hooks::bufferPoolBytes).
      class RenderSession::Handle : public ImageEffect::Texture {
      public:
        Handle(RenderSession &session, ImageEffect::ClipInstance &clip, const ImageEffect::ImageBase &image,
               OpenGL::Texture &texture, std::unique_ptr<OpenGL::Texture> owned)
          : ImageEffect::Texture(clip,
                                 image.getDoubleProperty(kOfxImageEffectPropRenderScale, 0),
                                 image.getDoubleProperty(kOfxImageEffectPropRenderScale, 1),
                                 static_cast<int>(texture.index()), texture.target(), texture.bounds(), image.getROD(),
                                 texture.rowBytes(), image.getStringProperty(kOfxImagePropField),
                                 image.getStringProperty(kOfxImagePropUniqueIdentifier))
          , _session(session)
          , _owned(std::move(owned))
        {
          // the texture's, which may differ from the clip's ("because the image is being directly
          // loaded into a texture by the host it need not obey the Clip Preferences action to remap
          // the image to the pixel depth the effect requested", ofxGPURender.h)
          setStringProperty(kOfxImageEffectPropPixelDepth, pixelDepthToOfx(texture.depth()));
          setStringProperty(kOfxImageEffectPropComponents, componentsToOfx(texture.components()));
          setStringProperty(kOfxImageEffectPropPreMultiplication, image.getStringProperty(kOfxImageEffectPropPreMultiplication));
          setDoubleProperty(kOfxImagePropPixelAspectRatio, image.getDoubleProperty(kOfxImagePropPixelAspectRatio));
          GPU::copyAttachedTransform(image, *this);
          _session._handles.insert(this);
        }

        ~Handle() override
        {
          _session._handles.erase(this);
          if (_owned && !_session._ending) {
            _owned->deleteWhenDestroyed(); // (clipFreeTexture)
          }
        }
        /// leaves its texture (the context is lost: no OpenGL call)
        void abandon()
        {
          if (_owned) {
            _owned->abandon();
          }
        }

      private:
        RenderSession &_session;
        std::unique_ptr<OpenGL::Texture> _owned;
      };

      RenderSession::RenderSession(Attachment &attachment, CurrentContext &current)
        : _attachment(attachment)
        , _current(current)
        , _status(attachment.beginRender(current, _contextData))
      {
      }

      RenderSession::~RenderSession()
      {
        // "texture handle to be disposed of by clipFreeTexture before the action returns"
        // (clipLoadTexture): the handles left are the plug-in's leaks
        if (!_handles.empty() && context().hooks().log) {
          context().hooks().log(LogLevel::Warning, "OpenGL: the plug-in didn't free " + std::to_string(_handles.size()) +
                                " texture(s) with clipFreeTexture");
        }
        const std::vector<Handle *> left(_handles.begin(), _handles.end());
        const bool lost = !_current.ok(); // no GL call without the context: the GL names are left
        _ending = true;
        for (Handle *h : left) {
          if (lost) {
            h->abandon();
          }
          delete h;
        }
        if (lost && _output) {
          _output->abandon();
        }
        _output.reset();
        if (ok()) {
          _attachment.endRender(&_current.context());
        }
      }

      /// the image rectangle of an image handle; false if its depth or components aren't a
      /// texture's
      static bool imageRect(const ImageEffect::Image &image, ImageRect &rect)
      {
        rect.data = image.getPointerProperty(kOfxImagePropData);
        rect.bounds = image.getBounds();
        rect.rowBytes = image.getIntProperty(kOfxImagePropRowBytes);
        return pixelDepthFromOfx(image.getStringProperty(kOfxImageEffectPropPixelDepth), rect.depth) &&
          componentsFromOfx(image.getStringProperty(kOfxImageEffectPropComponents), rect.components);
      }

      /// the message of a clipLoadTexture format that isn't a texture depth
      static std::string formatError(const char *format)
      {
        return std::string("OpenGL: clipLoadTexture: format \"") + format + "\" isn't a texture depth (" kOfxBitDepthByte
          ", " kOfxBitDepthShort ", " kOfxBitDepthHalf " or " kOfxBitDepthFloat ")";
      }

      /// the depth of the texture of an image of depth imageDepth: "When a specific format is
      /// requested, the host ensures it gives the requested format." "When set to NULL, the host
      /// decides the format based on the plug-in's kOfxOpenGLPropPixelDepth setting."
      /// (clipLoadTexture): the image's depth if listed (or the list is empty), else the deepest
      /// one listed. requested: the depth of a requested format, which loadTexture() parsed
      /// before fetching the image (it refuses a format that isn't a texture depth), nullptr if none
      static PixelDepth textureDepth(const ImageEffect::Instance &effect, const PixelDepth *requested, PixelDepth imageDepth)
      {
        if (requested) {
          return *requested;
        }
        if (effect.isOpenGLPixelDepthSupported(pixelDepthToOfx(imageDepth))) {
          return imageDepth;
        }
        for (PixelDepth d : { PixelDepth::Float, PixelDepth::Half, PixelDepth::Short, PixelDepth::Byte }) {
          if (effect.isOpenGLPixelDepthSupported(pixelDepthToOfx(d))) {
            return d;
          }
        }
        return imageDepth;
      }

      Texture &RenderSession::setOutput(ImageEffect::Image &image, const OfxRectI &renderWindow)
      {
        GPU::ScopedTimer timer([this](double seconds) { _times.upload += seconds; });
        ImageRect rect;
        if (!imageRect(image, rect)) {
          throw std::runtime_error("OpenGL: the output image has no texture format");
        }
        // the render window within the image. kOfxOpenGLPropPixelDepth: "the target buffers where
        // the plug-in renders to will be set to one of the supported formats" (readOutput()
        // converts to the image's depth)
        const OfxRectI bounds = GPU::intersect(rect.bounds, renderWindow);
        _output.reset(new Texture(context(), bounds, textureDepth(_attachment._effect, nullptr, rect.depth),
                                  rect.components));
        _outputImage = &image;
        // (Hooks::floatOutputClearBits for a float output only: a float texture of a byte, short or
        // half output starts at 0, as the other APIs' outputs of those depths do)
        _output->clear(rect.depth == PixelDepth::Float ? context().hooks().floatOutputClearBits : 0);
        // "Prior to calling the render action the host may also choose to bind the output texture
        // as the current color buffer (render target)"; "The host will create a default OpenGL
        // viewport that is the size of the render window passed to the render action. [...]
        // After this, it is completely up to the effect to choose what OpenGL operations to render
        // with, including projections and so on." So the viewport only: the matrices are the
        // plug-in's.
        _output->bindAsRenderTarget();
        const int w = bounds.x2 - bounds.x1, h = bounds.y2 - bounds.y1;
        context().driverCall([&] { context().gl().Viewport(0, 0, w, h); });
        return *_output;
      }

      void RenderSession::readOutput()
      {
        GPU::ScopedTimer timer([this](double seconds) { _times.readback += seconds; });
        if (!_output || !_outputImage) {
          return;
        }
        ImageRect rect;
        imageRect(*_outputImage, rect);
        if (!rect.data) {
          throw std::runtime_error("OpenGL: the output image has no host memory to read the output back to");
        }
        _output->readback(rect); // glReadPixels waits for the rendering
        ++_counts.readbacks;
      }

      bool RenderSession::canKeepOutput() const
      {
        ImageRect rect;
        if (!_output || !_outputImage || !imageRect(*_outputImage, rect)) {
          return false;
        }
        const OfxRectI &b = _output->bounds();
        return b.x1 == rect.bounds.x1 && b.y1 == rect.bounds.y1 && b.x2 == rect.bounds.x2 && b.y2 == rect.bounds.y2 &&
          b.x1 < b.x2 && b.y1 < b.y2 && _output->depth() == rect.depth;
      }

      ImageEffect::GPUImagePtr RenderSession::keepOutput()
      {
        if (!canKeepOutput()) {
          fail("OpenGL: the output can't be kept (see canKeepOutput())");
          return nullptr;
        }
        if (!_current.ok()) {
          fail("OpenGL: the context was lost");
          return nullptr;
        }
        try {
          _output->prepareToKeep();
          ImageEffect::GPUImagePtr kept = std::make_shared<Detail::TextureImage>(context()._images, context(), *_output);
          _output.reset();
          ++_counts.kept;
          return kept;
        } catch (const std::bad_alloc &) {
          fail("OpenGL: out of memory when the output was kept", true);
        } catch (const std::exception &e) { // (also what Hooks::driverCall throws)
          fail(e.what());
        }
        return nullptr;
      }

      void RenderSession::fail(const std::string &why, bool outOfMemory)
      {
        if (!_failed) {
          _failure = why;
          _outOfMemory = outOfMemory;
        }
        _failed = true;
      }

      std::unique_ptr<Texture> RenderSession::textureOf(const ImageEffect::GPUImagePtr &from, ImageEffect::GPUImageUse use,
                                                        const OfxRectI &bounds, PixelDepth depth)
      {
        auto &image = dynamic_cast<Detail::TextureImage &>(*from);
        const OfxRectI &b = image.bounds();
        if (use == ImageEffect::GPUImageUse::Last && depth == image.pixelDepth() && b.x1 == bounds.x1 && b.y1 == bounds.y1 &&
            b.x2 == bounds.x2 && b.y2 == bounds.y2) {
          std::unique_ptr<Texture> texture(new Texture(context(), bounds, depth, image.pixelComponents(), 0));
          // (once it is taken, the Texture deletes it)
          texture->adopt(image.take());
          ++_counts.reused;
          return texture;
        }
        std::unique_ptr<Texture> texture(new Texture(context(), bounds, depth, image.pixelComponents()));
        const Detail::BorrowedTexture source(context(), image);
        texture->copyFrom(source.texture());
        ++_counts.reused;
        ++_counts.copies;
        return texture;
      }

      /// r is inside b
      static bool inside(const OfxRectI &r, const OfxRectI &b)
      {
        return r.x1 >= b.x1 && r.y1 >= b.y1 && r.x2 <= b.x2 && r.y2 <= b.y2;
      }

      bool readBack(CurrentContext &current, const ImageEffect::GPUImage &image, ImageEffect::Image &to,
                    const OfxRectI &r, std::string *error)
      {
        std::string why;
        const auto *source = dynamic_cast<const Detail::TextureImage *>(&image);
        ImageRect rect;
        if (!current.ok() || !source || source->context() != &current.context()) {
          why = "OpenGL: the image isn't available on the current context";
        } else if (!imageRect(to, rect) || !rect.data || rect.components != source->pixelComponents() ||
                   !inside(r, rect.bounds) || !inside(r, image.bounds())) {
          why = "OpenGL: no such pixels to read back, or no memory for them";
        } else if (r.x1 < r.x2 && r.y1 < r.y2) {
          // (only r: the other pixels of to stay)
          rect.data = static_cast<char *>(rect.data) + static_cast<std::ptrdiff_t>(r.y1 - rect.bounds.y1) * rect.rowBytes +
            static_cast<std::ptrdiff_t>(r.x1 - rect.bounds.x1) * bytesPerPixel(rect.depth, rect.components);
          rect.bounds = r;
          try {
            const Detail::BorrowedTexture texture(current.context(), *source);
            texture.texture().readback(rect);
          } catch (const std::exception &e) {
            why = e.what();
          }
        }
        if (error) {
          *error = why;
        }
        return why.empty();
      }

      ImageEffect::Texture *RenderSession::loadTexture(ImageEffect::ClipInstance &clip, OfxTime time,
                                                       const char *format, const OfxRectD *region)
      {
        if (!ok()) {
          return nullptr;
        }
        try {
          if (clip.isOutput()) {
            // "When the clip specified is the "Output" clip, the format is ignored and the host
            // must bind the resulting texture as the current color buffer (render target)."
            if (!_output) {
              return nullptr;
            }
            _output->bindAsRenderTarget();
            return new Handle(*this, clip, *_outputImage, *_output, nullptr);
          }
          // a format that can't be given fails before the input is fetched (or rendered)
          PixelDepth requested = PixelDepth::Float;
          if (format && !pixelDepthFromOfx(format, requested)) {
            throw std::runtime_error(formatError(format));
          }
          const PixelDepth *const requestedDepth = format ? &requested : nullptr;
          // the region semantics are clipGetImage's ("If the region parameter is set to non-NULL,
          // then it will be clipped to the clip's Region of Definition [...]")
          // A host that renders inputs on demand may run renders in getImage(). "Effects can use
          // the graphics context as they see fit. They may be doing several render passes with
          // fetch back from the card to main memory via 'render to texture' mechanisms
          // interleaved with passes performed on the CPU." (ofxGPURender.h), and the context is
          // current for the whole render action: the plug-in's GL state must persist across
          // clipLoadTexture. So the context stays reserved to this render (suspend()): renders
          // on other threads that this thread waits for get another context
          // (ContextPool::tryAcquire()) or the CPU, and don't wait for it (it holds no current
          // context meanwhile): in their FetchRenderScope, a switch of an instance away from it,
          // or one that would wait for another thread's unmarked detach, fails instead
          // (Attachment); the host's side is ContextPool::acquire()'s lock order. A render
          // nested on this thread may use it (the thread is serial): it binds its own framebuffer
          // and viewport, which are restored after, also on a throw.
          Detail::GLint framebuffer = 0, viewport[4] = { 0, 0, 0, 0 };
          context().driverCall([&] {
            context().gl().GetIntegerv(Detail::kGLFramebufferBinding, &framebuffer);
            context().gl().GetIntegerv(Detail::kGLViewport, viewport);
          });
          auto restore = [&] {
            context().driverCall([&] {
              context().gl().BindFramebuffer(Detail::kGLFramebuffer, static_cast<Detail::GLuint>(framebuffer));
              context().gl().Viewport(viewport[0], viewport[1], viewport[2], viewport[3]);
            });
          };
          _current.suspend();
          ImageEffect::Image *image = nullptr;
          try {
            image = clip.getImage(time, region);
          } catch (...) {
            if (_current.resume()) {
              restore();
            }
            throw;
          }
          if (!_current.resume()) {
            fail("OpenGL: the context was lost"); // no OpenGL for the rest of this render
            if (image) {
              image->releaseReference();
            }
            return nullptr;
          }
          restore();
          if (!image) {
            return nullptr; // no image in the clip: "assume the image was black and transparent"
          }
          std::unique_ptr<ImageEffect::Image, void (*)(ImageEffect::Image *)> release(
            image, [](ImageEffect::Image *i) { i->releaseReference(); });
          ImageRect rect;
          if (!imageRect(*image, rect)) {
            fail("OpenGL: clip " + clip.getName() + ": an image that a texture can't have");
            return nullptr;
          }
          std::unique_ptr<Texture> texture;
          // (the input's upload: its texture and the copy, not its fetch above)
          GPU::ScopedTimer timer([this](double seconds) { _times.upload += seconds; });
          try {
            const PixelDepth depth = textureDepth(_attachment._effect, requestedDepth, rect.depth);
            const ImageEffect::GPUImagePtr &kept = image->gpuImage();
            if (kept && contextOf(*kept) == &context() && inside(rect.bounds, kept->bounds()) &&
                kept->components() == componentsToOfx(rect.components)) {
              // on the GPU already, from a render on this context
              texture = textureOf(kept, image->gpuImageUse(), rect.bounds, depth);
            } else if (!rect.data && (kept || (rect.bounds.x1 < rect.bounds.x2 && rect.bounds.y1 < rect.bounds.y2))) {
              // (never a black input)
              throw std::runtime_error("OpenGL: clip " + clip.getName() + ": its image is neither on this context nor in host memory");
            } else {
              texture.reset(new Texture(context(), rect.bounds, depth, rect.components));
              texture->upload(rect);
              ++_counts.uploads;
            }
            Texture &t = *texture;
            return new Handle(*this, clip, *image, t, std::move(texture));
          } catch (const std::bad_alloc &e) {
            // out of OpenGL or host memory, or larger than GL_MAX_TEXTURE_SIZE (Texture::TooLarge):
            // clipLoadTexture's "kOfxStatErrMemory - not enough OpenGL memory was available for the
            // effect to load the texture. The plug-in should abort the GL render and return
            // kOfxStatErrMemory, after which the host can decide to retry the operation with CPU
            // based processing." (ofxGPURender.h; #430). An input failure too, for a plug-in that
            // renders anyway
            // (freeing GPU memory doesn't help an image that is too large)
            fail(std::string(e.what()) + " (clip " + clip.getName() + ")", !dynamic_cast<const Texture::TooLarge *>(&e));
            if (context().hooks().log) {
              // (TooLarge's what() has the size and the limit; a plain std::bad_alloc's, nothing)
              context().hooks().log(LogLevel::Error, std::string(e.what()) + " (clip " + clip.getName() +
                                    ": out of OpenGL or host memory, or larger than GL_MAX_TEXTURE_SIZE)");
            }
            throw;
          }
        } catch (const std::runtime_error &e) {
          // kOfxStatFailed: "the image could not be fetched because it does not exist in the clip
          // at the indicated time and/or region, the plug-in should continue operation, but assume
          // the image was black and transparent" (clipLoadTexture). The image exists here, so the
          // render is wrong: inputFailed() tells the host
          fail(e.what());
          if (context().hooks().log) {
            context().hooks().log(LogLevel::Error, e.what());
          }
          return nullptr;
        }
      }

    } // OpenGL
  } // Host
} // OFX

#endif // OFX_SUPPORTS_OPENGLRENDER
