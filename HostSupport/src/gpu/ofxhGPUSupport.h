#ifndef OFXH_GPU_SUPPORT_H
#define OFXH_GPU_SUPPORT_H

// Copyright OpenFX and contributors to the OpenFX project.
// SPDX-License-Identifier: BSD-3-Clause

// Internal to HostSupport (the GPU render arguments of ofxhImageEffect.cpp, and the GPU components
// openfx::HostSupportOpenGL, openfx::HostSupportOpenCL, openfx::HostSupportMetal and
// openfx::HostSupportCUDA), not installed:
// - pluginSupports(), hostSupports(), sessionRefusal(), connectedClipsAre(): the GPU renders the
//   plug-in, the host descriptor and the clips allow; warnStrayNeeded(): the warning about a
//   "needed" that only OpenGL has;
// - driverCall(): a call into a driver through the host's Hooks::driverCall;
// - intersect(): the intersection of two pixel rectangles;
// - copyAttachedTransform(): the transform attached to a host image, for its device copy;
// - fillPattern(): the output's clear pattern (Hooks::floatOutputClearBits);
// - ScopedTimer: the time of a copy, for the sessions' transfer times (ImageEffect::GPUTransferTimes).

#include "ofxCore.h"
#include "ofxGPURender.h" // kOfxImageEffectPropOpenGLRenderSupported
#include "ofxhImageEffect.h"
#ifdef OFX_EXTENSIONS_NATRON
#include "ofxNatron.h"
#endif
#ifdef OFX_EXTENSIONS_NUKE
#include "nuke/fnOfxExtensions.h"
#endif

#include <algorithm>
#include <chrono>
#include <cstddef>
#include <cstdint>
#include <cstring>
#include <functional>
#include <initializer_list>
#include <string>
#include <utility>

namespace OFX {
  namespace Host {
    namespace GPU {

      /// A Warning (logMessage()), once per plug-in (identifier and version) in the process, if
      /// one of the plug-in's kOfxImageEffectPropCudaRenderSupported,
      /// kOfxImageEffectPropCudaStreamSupported, kOfxImageEffectPropMetalRenderSupported and
      /// kOfxImageEffectPropOpenCLRenderSupported (props) is "needed": these properties have no
      /// "needed", and "A host treats a plug-in's "needed" as "true"" (ofxGPURender.h, #529).
      /// Called by the plug-in scan (ImageEffect::canRenderOnHost()) and pluginSupports().
      void warnStrayNeeded(const Property::Set &props, const Plugin *plugin);
      /// the same, for the properties and the plug-in of effect
      void warnStrayNeeded(const ImageEffect::Instance &effect);

      /// the plug-in's prop (a render support property of ofxGPURender.h) is "true", or "needed".
      /// "needed" is a value of kOfxImageEffectPropOpenGLRenderSupported only ("this means that an
      /// plug-in has to have OpenGL support, without which it cannot work", ofxGPURender.h): the
      /// plug-in renders with OpenGL, as with "true", and it can't render on the CPU
      /// (ImageEffect::canRenderOnCPU()). The other properties have no "needed": "A host treats a
      /// plug-in's "needed" as "true"", with a warning (warnStrayNeeded(); #529). props: the
      /// properties of plugin's descriptor or instance.
      inline bool pluginSupports(const Property::Set &props, const Plugin *plugin, const char *prop)
      {
        const std::string &v = props.getStringProperty(prop);
        if (v == "needed" && std::strcmp(prop, kOfxImageEffectPropOpenGLRenderSupported) != 0) {
          warnStrayNeeded(props, plugin);
        }
        return v == "true" || v == "needed";
      }
      /// the same, for the properties and the plug-in of effect (in ofxhImageEffect.cpp, where
      /// ImageEffectPlugin is complete)
      bool pluginSupports(const ImageEffect::Instance &effect, const char *prop);

      /// the host descriptor's (ImageEffect::gImageEffectHost) prop is "true"
      inline bool hostSupports(const char *prop)
      {
        return ImageEffect::gImageEffectHost && ImageEffect::gImageEffectHost->getProperties().getStringProperty(prop) == "true";
      }

      /// Why a RenderSession can't set the Enabled property of prop's render ("If a plug-in and host
      /// have both set <prop>="true" then the host MAY set this property", ofxGPURender.h): the
      /// plug-in's prop doesn't allow it (pluginSupported false), or the host descriptor's prop
      /// isn't "true"; "" if it can
      inline std::string sessionRefusal(const ImageEffect::Instance &effect, const char *prop, bool pluginSupported)
      {
        if (!pluginSupported) {
          return std::string("the plug-in's ") + prop + " is \"" + effect.getProps().getStringProperty(prop) + "\"";
        }
        if (!hostSupports(prop)) {
          return std::string("the host's ") + prop + " isn't \"true\"";
        }
        return std::string();
      }

      /// Gives to, the device copy (or texture) of the host image from, the transform that the host
      /// attached to from: its kFnOfxPropMatrix2D (nuke/fnOfxExtensions.h) and
      /// kNatronOfxImageEffectPropTransformEdges (ofxNatron.h), each only if from has it, since
      /// HostSupport's images don't have them (ofxhClip.cpp). A plug-in then applies the same
      /// transform on the GPU as on the CPU.
      inline void copyAttachedTransform([[maybe_unused]] const Property::Set &from, [[maybe_unused]] Property::Set &to)
      {
#ifdef OFX_EXTENSIONS_NUKE
        if (from.fetchProperty(kFnOfxPropMatrix2D)) {
          static const Property::PropSpec spec[] = {
            { kFnOfxPropMatrix2D, Property::eDouble, 9, true, "0" },
            Property::propSpecEnd
          };
          double matrix[9] = {};
          from.getDoublePropertyN(kFnOfxPropMatrix2D, matrix, 9);
          to.addProperties(spec);
          to.setDoublePropertyN(kFnOfxPropMatrix2D, matrix, 9);
        }
#endif
#ifdef OFX_EXTENSIONS_NATRON
        if (from.fetchProperty(kNatronOfxImageEffectPropTransformEdges)) {
          static const Property::PropSpec spec[] = {
            { kNatronOfxImageEffectPropTransformEdges, Property::eInt, 1, true, "0" },
            Property::propSpecEnd
          };
          to.addProperties(spec);
          to.setIntProperty(kNatronOfxImageEffectPropTransformEdges,
                            from.getIntProperty(kNatronOfxImageEffectPropTransformEdges));
        }
#endif
      }

      /// the output and the connected inputs of effect have one of components (e.g.
      /// kOfxImageComponentRGBA)
      inline bool connectedClipsAre(const ImageEffect::Instance &effect, std::initializer_list<const char *> components)
      {
        for (const auto &c : effect.getDescriptor().getClips()) {
          const ImageEffect::ClipInstance *clip = effect.getClip(c.first);
          if (clip && (clip->isOutput() || clip->getConnected()) &&
              std::find(components.begin(), components.end(), clip->getComponents()) == components.end()) {
            return false;
          }
        }
        return true;
      }

      /// runs call through hook (a Hooks::driverCall of the GPU components), or directly if the host
      /// gave none
      inline void driverCall(const std::function<void(const std::function<void()> &)> &hook,
                             const std::function<void()> &call)
      {
        if (hook) {
          hook(call);
        } else {
          call();
        }
      }

      /// fills the n bytes at p with pattern's bytes in memory order, repeated (a partial last one
      /// if n isn't a multiple of 4): a memset when its 4 bytes are equal (0 included), else whole
      /// words (a loop that the compiler vectorizes), then the tail
      inline void fillPattern(char *p, std::size_t n, std::uint32_t pattern)
      {
        unsigned char bytes[sizeof pattern];
        std::memcpy(bytes, &pattern, sizeof pattern);
        if (bytes[0] == bytes[1] && bytes[0] == bytes[2] && bytes[0] == bytes[3]) {
          std::memset(p, bytes[0], n);
          return;
        }
        std::size_t i = 0;
        for (; i + sizeof pattern <= n; i += sizeof pattern) {
          std::memcpy(p + i, &pattern, sizeof pattern);
        }
        std::memcpy(p + i, bytes, n - i);
      }

      /// r within b, empty (x1 == x2, y1 == y2) if they don't overlap
      inline OfxRectI intersect(const OfxRectI &r, const OfxRectI &b)
      {
        OfxRectI i = { std::max(r.x1, b.x1), std::max(r.y1, b.y1), std::min(r.x2, b.x2), std::min(r.y2, b.y2) };
        if (i.x2 <= i.x1 || i.y2 <= i.y1) {
          i.x2 = i.x1;
          i.y2 = i.y1;
        }
        return i;
      }

      /// Calls add(seconds) when it ends, with the wall-clock seconds of its lifetime
      /// (std::chrono::steady_clock: monotonic), also on an early return or a throw: the time of a
      /// copy, added to a session's ImageEffect::GPUTransferTimes
      template <class Add>
      class ScopedTimer {
      public:
        explicit ScopedTimer(Add add) : _add(std::move(add)) {}
        ~ScopedTimer() { _add(std::chrono::duration<double>(std::chrono::steady_clock::now() - _start).count()); }
        ScopedTimer(const ScopedTimer &) = delete;
        ScopedTimer &operator=(const ScopedTimer &) = delete;

      private:
        Add _add;
        std::chrono::steady_clock::time_point _start = std::chrono::steady_clock::now();
      };

    } // GPU
  } // Host
} // OFX

#endif // OFXH_GPU_SUPPORT_H
