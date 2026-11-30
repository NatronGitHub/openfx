#ifndef OFXH_GPU_SUPPORT_H
#define OFXH_GPU_SUPPORT_H

// Copyright OpenFX and contributors to the OpenFX project.
// SPDX-License-Identifier: BSD-3-Clause

// Internal to HostSupport (the GPU render arguments of ofxhImageEffect.cpp, and the GPU components
// openfx::HostSupportOpenGL, openfx::HostSupportOpenCL, openfx::HostSupportMetal and
// openfx::HostSupportCUDA), not installed:
// - pluginSupports(), hostSupports(), sessionRefusal(), connectedClipsAre(): the GPU renders the
//   plug-in, the host descriptor and the clips allow;
// - driverCall(): a call into a driver through the host's Hooks::driverCall;
// - intersect(): the intersection of two pixel rectangles.

#include "ofxCore.h"
#include "ofxhImageEffect.h"

#include <algorithm>
#include <functional>
#include <initializer_list>
#include <string>

namespace OFX {
  namespace Host {
    namespace GPU {

      /// the plug-in's prop (a render support property of ofxGPURender.h) is "true", or "needed".
      /// "needed" is defined for OpenGL ("this means that an plug-in has to have OpenGL support,
      /// without which it cannot work", kOfxImageEffectPropOpenGLRenderSupported); upstream main's
      /// @propdefs list it for CUDA, Metal and OpenCL Buffers (and CUDA streams) too, without
      /// prose. HostSupport's interpretation (#376, #418): the plug-in renders with the API, as
      /// with "true", and it can't render on the CPU (ImageEffect::canRenderOnCPU(): unless it set
      /// kOfxImageEffectPropCPURenderSupported to "true" itself, with a warning); for CUDA streams,
      /// "true" (cudaStreamsSupported())
      inline bool pluginSupports(const ImageEffect::Instance &effect, const char *prop)
      {
        const std::string &v = effect.getProps().getStringProperty(prop);
        return v == "true" || v == "needed";
      }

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

    } // GPU
  } // Host
} // OFX

#endif // OFXH_GPU_SUPPORT_H
