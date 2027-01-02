#ifndef OFXH_OPENGL_RENDER_H
#define OFXH_OPENGL_RENDER_H

// Copyright OpenFX and contributors to the OpenFX project.
// SPDX-License-Identifier: BSD-3-Clause

/** @file ofxhOpenGLRender.h

  OpenGL renders of HostSupport effect instances (ofxGPURender.h, OFX 1.5.1), on the contexts
  of ofxhOpenGLContext.h and the textures of ofxhOpenGLTexture.h. Part of
  openfx::HostSupportOpenGL; needs OFX_SUPPORTS_OPENGLRENDER.

  - chooseRenderMode(): CPU or OpenGL, from kOfxImageEffectPropOpenGLRenderSupported and
    kOfxImageEffectPropCPURenderSupported, and the CPU retry after a failed OpenGL render;
  - Attachment: the context an instance is attached to (kOfxActionOpenGLContextAttached and
    Detached), or the contexts, with their context data, of a plug-in that returns
    kNatronOfxImageEffectPropOpenGLContextData;
  - RenderSession: one OpenGL render (Begin/Render/EndSequenceRender with
    kOfxImageEffectPropOpenGLEnabled 1): it attaches the instance, provides the default
    ClipInstance::loadTexture() (input clips: the image uploaded to a texture; the output clip:
    the render target) for the host's override to call, deletes the textures the plug-in
    didn't free, and reads the output back.

  A host's render with OpenGL, one context per render tree and one render action at a time per
  context (renders on other threads that a fetch starts on demand and waits for use tryAcquire()
  with a key of their own, and the CPU if it gives nothing, inside a FetchRenderScope:
  `OpenGL::FetchRenderScope marked;` on the tile thread, in the task, before tryAcquire()):

    ContextPool::Lease lease(pool, tree);
    CurrentContext current(*lease.context());
    RenderSession session(attachmentOf(effect), current);
    if (session.ok()) {
      session.setOutput(*outputImage, renderWindow);  // the host's output image
      // the host's ClipInstance::loadTexture() override calls session.loadTexture() during:
      st = effect.renderAction(..., openGLRender = true, ...);
      if (st == kOfxStatOK && !session.inputFailed()) session.readOutput();
    }
    // the output can stay on the GPU for the next effect instead, on the same context
    // (ofxhGPUImage.h): keepOutput() instead of readOutput(), if canKeepOutput()
    // the mode of each render: chooseRenderMode(effect, hostHasGL && !attachment.failed());
    // after a failure, retry on the CPU if chooseRenderMode(effect, false) == RenderMode::CPU
*/

#ifdef OFX_SUPPORTS_OPENGLRENDER

#include "ofxhClip.h"
#include "ofxhGPUImage.h"
#include "ofxhImageEffect.h"
#include "ofxhOpenGLContext.h"
#include "ofxhOpenGLTexture.h"

#include <condition_variable>
#include <memory>
#include <mutex>
#include <set>
#include <vector>

namespace OFX {
  namespace Host {
    namespace OpenGL {

      /// how to render an instance
      enum class RenderMode {
        CPU,     ///< kOfxImageEffectPropOpenGLEnabled 0
        OpenGL,  ///< kOfxImageEffectPropOpenGLEnabled 1, in a RenderSession
        None     ///< the plug-in needs OpenGL, and the host has none
      };

      /// The mode of the next render of effect, with an OpenGL context (hostHasOpenGL) or not:
      /// OpenGL if both can; else the CPU if the plug-in can (ImageEffect::canRenderOnCPU(): its
      /// kOfxImageEffectPropCPURenderSupported isn't "false", and its
      /// kOfxImageEffectPropOpenGLRenderSupported isn't "needed" unless the plug-in set
      /// kOfxImageEffectPropCPURenderSupported to "true" itself, with a warning); else None. Also the retry
      /// after a failed OpenGL render: chooseRenderMode(effect, false).
      /// Reads the instance properties, which the plug-in may change in kOfxActionInstanceChanged.
      /// Pass hostHasOpenGL false for an instance whose Attachment::failed().
      RenderMode chooseRenderMode(const ImageEffect::Instance &effect, bool hostHasOpenGL);

      class RenderSession;

      /// Marks the renders of the calling thread, for the lifetime of the scope, as renders that a
      /// fetch on another thread waits for: the tiles or thread work that a
      /// ClipInstance::getImage() of an OpenGL render starts on other threads. A host opens one
      /// around such work (scopes nest; a render nested in it is marked too), as a named local
      /// destroyed on the thread that made it (`FetchRenderScope marked;`: a temporary marks
      /// nothing). A pool whose threads steal tasks opens it inside each task, else the tasks a
      /// waiting thread runs meanwhile are marked too. A tile rendered nested on the fetching
      /// thread needs none. A marked RenderSession fails at once where it would wait for the
      /// fetching render: when it would switch its instance away from a context that another
      /// thread reserves, or while another thread's unmarked switch of the instance, or
      /// detach(), is detaching (see RenderSession()). It still waits for the instance's
      /// renders on other contexts, for another marked switch, and for a context that another
      /// thread holds without reserving it. Without the scope, a tile render could wait for the
      /// context the fetch reserves, or for a switch that waits for that context, while the
      /// fetch waits for it: a deadlock (see ContextPool::acquire(), lock order).
      class FetchRenderScope {
      public:
        FetchRenderScope();
        ~FetchRenderScope();
        FetchRenderScope(const FetchRenderScope &) = delete;
        FetchRenderScope &operator=(const FetchRenderScope &) = delete;
        /// a FetchRenderScope is open on the calling thread
        static bool active();
      };

      /// After an OpenGL action of session that returned st: whether OpenGL failed, in a way after
      /// which the host may render on the CPU: an input texture failed (RenderSession::inputFailed());
      /// kOfxStatGLRenderFailed, "the host should retry the render with OpenGL rendering disabled";
      /// kOfxStatGLOutOfMemory, after which "the host may choose to free resources on the GPU and
      /// retry the OpenGL render, rather than immediately falling back to CPU rendering";
      /// kOfxStatErrMemory from clipLoadTexture, "after which the host can decide to retry the
      /// operation with CPU based processing" (ofxGPURender.h). The statuses are
      /// ImageEffect::gpuRenderFailed() (ofxhImageEffect.h), shared with the other GPU components.
      /// After kOfxStatGLOutOfMemory, a host with a ContextPool may first release its idle contexts
      /// (flushResources(), ofxhOpenGLContext.h) and render with OpenGL again. Each GPU component
      /// has its gpuFailed() and cpuRetryAllowed(), which a host's code for all of them calls
      /// unqualified (argument-dependent lookup on the RenderSession).
      bool gpuFailed(const RenderSession &session, OfxStatus st);

      /// After an OpenGL action of effect in session that returned st: the host may render it again
      /// on the CPU. OpenGL failed (gpuFailed()), and the plug-in can render on the CPU
      /// (chooseRenderMode(effect, false) is RenderMode::CPU: ImageEffect::canRenderOnCPU())
      bool cpuRetryAllowed(const ImageEffect::Instance &effect, const RenderSession &session, OfxStatus st);

      /// The OpenGL contexts an instance is attached to. The host keeps one per instance, and
      /// destroys it before the instance (that sends kOfxActionOpenGLContextDetached) and before
      /// the contexts.
      ///
      /// OFX 1.5.1: "A host cannot call kOfxActionOpenGLContextAttached on the same instance without
      /// an intervening kOfxActionOpenGLContextDetached": one context at a time, renders of the
      /// instance on another one wait, and a switch detaches first. With OFX_EXTENSIONS_NATRON, a
      /// plug-in that returns kNatronOfxImageEffectPropOpenGLContextData from Attached is attached to
      /// several contexts at once, each with its data: "This permits running several parallel renders
      /// on different OpenGL contexts, but it violates the OpenFX spec [...] If the plugin returns
      /// NULL [...], it is supposed to follow the OpenFX spec" (ofxNatron.h).
      class Attachment {
      public:
        explicit Attachment(ImageEffect::Instance &effect) : _effect(effect) {}
        /// detach()
        ~Attachment();
        Attachment(const Attachment &) = delete;
        Attachment &operator=(const Attachment &) = delete;

        /// Sends kOfxActionOpenGLContextDetached on each context the instance is attached to, with
        /// that context current on this thread (waiting until no other thread holds it). Call it
        /// from a thread that holds no context: else (unless it holds the one attached context and
        /// no render of the instance runs) Detached isn't sent, the instance stays attached, and
        /// this returns kOfxStatFailed at once. kOfxStatErrMemory: still attached there.
        /// It waits for a context that a render of another thread reserves (in a fetch), until that
        /// render ends; meanwhile the instance's renders wait for it, except those in a
        /// FetchRenderScope, which fail while it detaches. So a fetch must not wait for it
        /// (ContextPool::acquire(), lock order).
        OfxStatus detach();
        /// Attached or Detached returned kOfxStatFailed (or another error but
        /// kOfxStatErrMemory): "the host should not attempt to run the plug-in in OpenGL render
        /// mode", so no RenderSession on this attachment is ok() any more
        bool failed() const;
        /// the contexts the instance is attached to (more than one only with context data)
        int contexts() const;
        /// the context it is attached to (OFX mode: the only one; with context data, the first),
        /// nullptr if none. A render's context data is RenderSession::contextData().
        Context *context() const;

      private:
        friend class RenderSession;
        struct Attached {
          Context *context;
          void *data;      ///< kNatronOfxImageEffectPropOpenGLContextData, or nullptr
          int renders;     ///< RenderSessions in progress on context
        };
        OfxStatus beginRender(CurrentContext &current, void *&data);
        void endRender(Context *context);
        Attached *find(const Context *context);
        /// Detached on context (attached), made current on this thread; erased if it was sent
        OfxStatus detachLocked(std::unique_lock<std::mutex> &lock, CurrentContext *current, Context *context);
        /// detachLocked() on every context but keep, until one isn't detached (then still
        /// attached there)
        OfxStatus detachAll(std::unique_lock<std::mutex> &lock, CurrentContext *current, Context *keep = nullptr);
        class Switch;

        ImageEffect::Instance &_effect;
        mutable std::mutex _mutex;
        std::condition_variable _changed;
        std::vector<Attached> _attached;
        bool _switching = false;   ///< a thread is detaching or attaching
        bool _attachOnly = false;  ///< ... only attaching, every attached context having context
                                   ///< data: renders on those contexts join (none during a detach)
        bool _unmarkedDetach = false; ///< ... an unmarked switch, or detach(), is detaching: it may
                                      ///< wait for a context another thread reserves, so the
                                      ///< renders in a FetchRenderScope don't wait for it
        bool _failed = false;      ///< see failed()
      };

      /// One OpenGL render of an instance, on the context current in current, for the duration
      /// of the render actions. Destroy it before the CurrentContext.
      class RenderSession {
      public:
        /// Attaches the instance to the context if it isn't (kOfxActionOpenGLContextAttached, after
        /// kOfxActionOpenGLContextDetached on its previous context). An instance renders on one
        /// context at a time: this waits for its renders on another context. While it waits or
        /// detaches, current is released (with its enclosing scopes on this thread), then made
        /// current again. It also waits for a context that a render of another thread reserves (in
        /// a fetch, see loadTexture()), until that render ends: a fetch must not wait for such a
        /// render (ContextPool::acquire(), lock order). A render that a fetch waits for (in a
        /// FetchRenderScope) doesn't wait for that: if it would switch the instance away from a
        /// context another thread reserves, or while another thread's unmarked switch of the
        /// instance, or detach(), is detaching, it fails at once (status() kOfxStatFailed, the
        /// instance still attached there, failed() unchanged), and the host renders that tile on
        /// the CPU if the plug-in can (chooseRenderMode(effect, false)). If it can't, the host must
        /// not just return no image from the fetch: clipLoadTexture would give the plug-in
        /// kOfxStatFailed, "the plug-in should continue operation, but assume the image was black
        /// and transparent" (ofxGPURender.h), so the fetching render would succeed with wrong
        /// pixels. It either renders that tile nested on the fetching thread instead (there the
        /// session uses the reserved context, so the instance doesn't switch), or fails the
        /// fetching render itself and discards its output, whatever its render action returns.
        RenderSession(Attachment &attachment, CurrentContext &current);
        /// deletes the textures the plug-in didn't free, ends the render
        ~RenderSession();
        RenderSession(const RenderSession &) = delete;
        RenderSession &operator=(const RenderSession &) = delete;

        /// the context data of the instance on this session's context (pass it as
        /// kNatronOfxImageEffectPropOpenGLContextData to the render actions), nullptr if none
        void *contextData() const { return _contextData; }
        /// the kOfxActionOpenGLContextAttached status (kOfxStatOK if attached already)
        OfxStatus status() const { return _status; }
        /// render with OpenGL: attached (kOfxStatOK or kOfxStatReplyDefault)
        bool ok() const { return _status == kOfxStatOK || _status == kOfxStatReplyDefault; }
        Context &context() const { return _current.context(); }

        /// Sets the output of the render: a texture of renderWindow (within image's bounds) with
        /// image's depth and components, cleared (Texture::clear(), with the context's
        /// Hooks::floatOutputClearBits if image is float), bound as the render target, with the
        /// viewport on it (the matrices are left to the plug-in); readOutput() copies it to image.
        /// image must outlive the session. Throws std::bad_alloc if OpenGL is out of memory
        /// (Texture::TooLarge for a render window larger than GL_MAX_TEXTURE_SIZE), and
        /// std::runtime_error for the other errors (Texture's): the render wasn't started, and the
        /// session hasn't failed (failure()). image's kOfxImagePropData may be null, for an output
        /// to keep (keepOutput()): then readOutput() throws std::runtime_error, and the output
        /// clip's getImage(), for a plug-in that calls clipGetImage on it, mustn't return it.
        Texture &setOutput(ImageEffect::Image &image, const OfxRectI &renderWindow);
        /// the output texture, nullptr before setOutput()
        Texture *output() const { return _output.get(); }
        /// waits for OpenGL to finish, and copies the output texture to the output image
        void readOutput();
        /// The output can be kept: the render window is all of its image's bounds, and its texture
        /// has the image's depth (it may have another: kOfxOpenGLPropPixelDepth). No GPU work
        bool canKeepOutput() const;
        /// Instead of readOutput(), at the same point: checks what readOutput() checks, and gives
        /// the output away (output() is then nullptr), without waiting for OpenGL: a later command
        /// of the context comes after the render. The channels that the image's components lack
        /// are set as in an input (Alpha: r, g and b 0; RGB: a 1). nullptr only on an error, and
        /// then the session failed (inputFailed(), failure()). Once per setOutput()
        ImageEffect::GPUImagePtr keepOutput();

        /// ClipInstance::loadTexture() for a clip of this render: the output clip's texture,
        /// bound as the render target, or the image of an input clip (clip.getImage()) in a new
        /// texture, in the format the plug-in asked for (format, else kOfxOpenGLPropPixelDepth): a
        /// format that isn't kOfxBitDepthByte, Short, Half or Float, or a texture of that format
        /// that OpenGL can't create, is an input failure (inputFailed()), never another format.
        /// One render action at a time per context: during clip.getImage() the context is
        /// suspended but stays reserved to this render (CurrentContext::suspend(): the session's
        /// scope must be the innermost one of the thread), so the plug-in's GL state persists
        /// across its render action. Renders on other threads that the fetch waits for take
        /// another context (ContextPool::tryAcquire()) or render on the CPU, inside a
        /// FetchRenderScope, and never wait for this one (a RenderSession that would switch an
        /// instance away from it fails instead); what they and this thread may wait for meanwhile
        /// is ContextPool::acquire()'s lock order.
        /// A render nested on this thread may use this context (a new scope on it): its GL
        /// state changes (bound textures, program, enables, matrices) are the nested plug-in's,
        /// and only the framebuffer and the viewport are restored after it.
        /// An image that has an available() gpuImage() (ofxhGPUImage.h) of this context and of its
        /// components isn't uploaded: the plug-in gets that texture (GPUImageUse::Last, the same
        /// bounds and depth), or a copy of it made on the GPU. Otherwise its host pixels are
        /// uploaded; without any (kOfxImagePropData is null), it is an input failure.
        /// nullptr if there is no image or no output (clipLoadTexture: kOfxStatFailed); throws
        /// std::bad_alloc if OpenGL is out of memory, or the image is larger than the context's
        /// GL_MAX_TEXTURE_SIZE (kOfxStatErrMemory: the plug-in "should abort the GL render", and
        /// the host may retry on the CPU), also an input failure (inputFailed()).
        ImageEffect::Texture *loadTexture(ImageEffect::ClipInstance &clip, OfxTime time, const char *format,
                                          const OfxRectD *region);
        /// The render's output is wrong: a clip had an image that couldn't be given as a texture (an
        /// OpenGL error, out of OpenGL memory, no texture format), or the context was lost (it
        /// couldn't be made current again after getImage(): the rest of the plug-in's render ran
        /// without a current context, and the session leaves their OpenGL names undeleted):
        /// loadTexture() returned nullptr, so the plug-in rendered with a black input
        /// (clipLoadTexture's kOfxStatFailed), or threw std::bad_alloc (kOfxStatErrMemory), for a
        /// plug-in that renders anyway; or keepOutput() failed. Drop this output, or render it
        /// again on the CPU. (Unlike Attachment::failed(), it concerns this render only.)
        bool inputFailed() const { return _failed; }
        /// Why inputFailed() is true (the first reason), for the host's log; empty if it isn't
        const std::string &failure() const { return _failure; }
        /// The first failure is an allocation that the session made and couldn't get, in OpenGL
        /// memory: the host may free its GPUImages (after this session) and render once more. false
        /// for an image larger than GL_MAX_TEXTURE_SIZE, which that doesn't help
        bool outOfMemory() const { return _outOfMemory; }
        /// the texture handles not freed (clipFreeTexture) yet (a diagnostic, for tests)
        int liveTextures() const { return static_cast<int>(_handles.size()); }
        /// the time this session's copies took so far (ImageEffect::GPUTransferTimes): setOutput()
        /// (the output texture, made and cleared), the input textures of loadTexture() (made and
        /// uploaded, or copied from a GPUImage, after the fetch of their images) and readOutput();
        /// not keepOutput(), which waits for nothing
        ImageEffect::GPUTransferTimes transferTimes() const { return _times; }
        /// what it did with its images so far
        ImageEffect::GPUTransferCounts transferCounts() const { return _counts; }

      private:
        class Handle;
        friend class Handle;
        /// the session failed (inputFailed()), because of why; the first reason stays
        void fail(const std::string &why, bool outOfMemory = false);
        /// the texture of an input whose pixels are in from: from's, or a copy of it
        std::unique_ptr<Texture> textureOf(const ImageEffect::GPUImagePtr &from, ImageEffect::GPUImageUse use,
                                           const OfxRectI &bounds, PixelDepth depth);
        Attachment &_attachment;
        CurrentContext &_current;
        void *_contextData = nullptr;
        OfxStatus _status;
        std::unique_ptr<Texture> _output;
        ImageEffect::Image *_outputImage = nullptr;
        std::set<Handle *> _handles;
        bool _failed = false;
        std::string _failure;
        bool _outOfMemory = false;
        /// the session ends: the handles left are the host's to dispose of (their textures may be
        /// reused), not the plug-in's clipFreeTexture (which deletes an input's)
        bool _ending = false;
        ImageEffect::GPUTransferTimes _times;
        ImageEffect::GPUTransferCounts _counts;
      };

      /// Outside any session, with image's context current in current: copies the pixels of r (in
      /// image's bounds and to's) from image to to's host memory, and waits for them. false, with
      /// the reason in *error if not null: to's pixels of r are then undefined. image stays
      /// available()
      bool readBack(CurrentContext &current, const ImageEffect::GPUImage &image, ImageEffect::Image &to,
                    const OfxRectI &r, std::string *error = nullptr);

    } // OpenGL
  } // Host
} // OFX

#endif // OFX_SUPPORTS_OPENGLRENDER

#endif // OFXH_OPENGL_RENDER_H
