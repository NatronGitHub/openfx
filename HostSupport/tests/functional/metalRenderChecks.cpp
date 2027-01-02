// Copyright OpenFX and contributors to the OpenFX project.
// SPDX-License-Identifier: BSD-3-Clause

////////////////////////////////////////////////////////////////////////////////
/// metalRenderChecks: checks of openfx::HostSupportMetal (ofxhMetalDevice.h, ofxhMetalRender.h)
/// and of ImageEffect::GPURenderScope's Metal API, on hostDemo's host classes (openclRenderChecks
/// does the same for OpenCL):
/// - with a Metal device: the device list, createDevice() by index, the queues lent and given back;
/// - with Support/Plugins/GPUGain built with Metal (com.OpenFXSample.GPUGain, from OFX_PLUGIN_PATH):
///   chooseRenderMode(); the copies to Metal buffers and back (all depths and components, packed,
///   padded and negative rowBytes), and the render window only for the output; GPUGain rendered
///   with Metal compared with the expected pixels, with kOfxImageEffectPropMetalEnabled 1 and the
///   queue in the inArgs of BeginSequenceRender, Render and EndSequenceRender, and
///   kOfxImageEffectPropOpenCLEnabled and kOfxImageEffectPropMetalTextureEnabled 0 (and all 0 and NULL
///   on the CPU, and when the plug-in or the host descriptor doesn't support Metal); a stray "needed" ("true"); the
///   images the plug-in released; and the CPU retry after kOfxStatGPURenderFailed (GPUGain without
///   a source); the device's pool of idle buffers and textures (reused by the next sessions of their
///   size, within Hooks::bufferPoolBytes, released by trimBufferPool()); Hooks::floatOutputClearBits:
///   the outputs of devices whose float outputs start as a NaN (0x7fc00000, 0x7fc0cdcd), in
///   buffers and textures of every depth, and a render that leaves pixels unwritten.
/// And the images kept on the device between two renders, as buffers and as textures (checkChains()):
/// chains of GPUGain and of the checks' own kernels on one Queue, without a wait between them, in
/// order across command buffers, the memory used again, images of another Queue, and the errors.
/// GPURenderScope itself (another instance, nested scopes) is checked for every API by
/// suiteHandleChecks (checkGPURenderScope()), and the comparison's catch of unwritten (NaN)
/// output pixels on the CPU by cudaRenderChecks (in CI on Linux and Windows). All these checks are
/// functional (#379, part 3 of #361).
/// Without a Metal device or the plug-in, those checks are skipped, unless OFXH_REQUIRE=1.
/// Exits with 1 if a check fails.

#include <algorithm>
#include <chrono>
#include <cmath>
#include <cstdint>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <list>
#include <map>
#include <memory>
#include <string>
#include <thread>
#include <vector>

#include "ofxCore.h"
#include "ofxImageEffect.h"
#include "ofxGPURender.h"

#include "ofxhImageEffect.h"
#include "ofxhImageEffectAPI.h"
#include "ofxhMetalDevice.h"
#include "ofxhMetalRender.h"
#include "ofxhParam.h"
#include "ofxhPluginCache.h"
#include "ofxhUtilities.h"
#include "hostDemoEffectInstance.h"
#include "hostDemoClipInstance.h"
#include "hostDemoHostDescriptor.h"
#include "gpuRenderChecks.h"
#ifdef OFX_EXTENSIONS_NUKE
#include "nuke/fnOfxExtensions.h"
#endif

using namespace OFX::Host;
namespace MTL = OFX::Host::Metal;
using GPUChecks::check;
using GPUChecks::skip;
using GPUChecks::RenderResult;
using GPUChecks::TestImage;

// metalRenderChecksKernel.mm
std::string commitSlowScale(void *queue, void *input, void *output, unsigned count, float factor, unsigned spin,
                            void **commandBuffer);
std::string commitSlowTextureCopy(void *queue, void *input, void *output, unsigned width, unsigned height,
                                  unsigned spin, void **commandBuffer);
std::string commitTextureCoordinates(void *queue, void *output, unsigned width, unsigned height, void **commandBuffer);
bool textureInfo(void *texture, unsigned long *format, unsigned long *usage, unsigned long *width, unsigned long *height);
unsigned long pixelFormat(const char *name);
unsigned long usageRead();
unsigned long usageWrite();
bool commandBufferCompleted(void *commandBuffer);
void releaseCommandBuffer(void *commandBuffer);
void copyBufferContents(void *from, void *to, size_t bytes);
std::string commitTextureBlit(void *queue, void *from, void *to);
std::string commitNode(void *queue, void *from, void *to, bool textures, unsigned width, unsigned height, float value,
                       unsigned spin, void **commandBuffer);
void *enqueueCommandBuffer(void *queue);
void commitCommandBuffer(void *commandBuffer);
void recordMetal();
int watchCommandBuffers(const char *label);
int waitsFor(void *queue);
int committed(const char *label);
void failCommandBuffers(const char *label);
void failAllocations(int count, bool stagingOnly = false);
void *makeWeakBuffer(void *buffer);
void *makeAutoreleasedObject();
bool weakBufferAlive(void *weak);
void deleteWeakBuffer(void *weak);

namespace {


  class MetalTestInstance;

  /// hostDemo's clip; during a Metal render, getImage() returns the session's images
  class MetalTestClip : public MyHost::MyClipInstance {
  public:
    MetalTestClip(MetalTestInstance *effect, ImageEffect::ClipDescriptor *desc);
    ImageEffect::Image *getImage(OfxTime time, const OfxRectD *optionalBounds) override;
  private:
    MetalTestInstance *_metalEffect;
  };

  /// the GPU inArgs of an action
  struct GPUArgs {
    std::string action;
    int enabled = -1;        ///< kOfxImageEffectPropMetalEnabled
    void *queue = nullptr;   ///< kOfxImageEffectPropMetalCommandQueue
    int openCL = -1;         ///< kOfxImageEffectPropOpenCLEnabled
    int textures = -1;       ///< kOfxImageEffectPropMetalTextureEnabled
    bool operator==(const GPUArgs &o) const
    {
      return action == o.action && enabled == o.enabled && queue == o.queue && openCL == o.openCL && textures == o.textures;
    }
  };

  /// hostDemo's instance: records the GPU inArgs of Begin/Render/EndSequenceRender
  class MetalTestInstance : public MyHost::MyEffectInstance {
  public:
    MTL::RenderSession *session = nullptr;
    std::vector<GPUArgs> args;
    ImageEffect::GPUImagePtr keptInput;  ///< the source, in a session, instead of hostDemo's

    MetalTestInstance(ImageEffect::ImageEffectPlugin *plugin, ImageEffect::Descriptor &desc, const std::string &context)
      : MyHost::MyEffectInstance(plugin, desc, context) {}

    ImageEffect::ClipInstance *newClipInstance(ImageEffect::Instance *, ImageEffect::ClipDescriptor *descriptor, int) override
    {
      return new MetalTestClip(this, descriptor);
    }

    OfxStatus mainEntry(const char *action, const void *handle, Property::Set *inArgs, Property::Set *outArgs) override
    {
      if (inArgs && (std::strcmp(action, kOfxImageEffectActionBeginSequenceRender) == 0 ||
                     std::strcmp(action, kOfxImageEffectActionRender) == 0 ||
                     std::strcmp(action, kOfxImageEffectActionEndSequenceRender) == 0)) {
        GPUArgs a;
        a.action = action;
        a.enabled = inArgs->getIntProperty(kOfxImageEffectPropMetalEnabled);
        a.queue = inArgs->getPointerProperty(kOfxImageEffectPropMetalCommandQueue);
        a.openCL = inArgs->getIntProperty(kOfxImageEffectPropOpenCLEnabled);
        a.textures = inArgs->getIntProperty(kOfxImageEffectPropMetalTextureEnabled);
        args.push_back(a);
      }
      return MyHost::MyEffectInstance::mainEntry(action, handle, inArgs, outArgs);
    }
  };

  MetalTestClip::MetalTestClip(MetalTestInstance *effect, ImageEffect::ClipDescriptor *desc)
    : MyHost::MyClipInstance(effect, desc), _metalEffect(effect) {}

  /// an image of clip, float RGBA, whose pixels are in kept only, without host memory
  struct KeptInput : TestImage {
    KeptInput(ImageEffect::ClipInstance &clip, const ImageEffect::GPUImagePtr &kept, const OfxRectI &bounds)
      : TestImage(clip, kOfxBitDepthFloat, kOfxImageComponentRGBA, bounds, 0)
    {
      setPointerProperty(kOfxImagePropData, nullptr);
      setGPUImage(kept, ImageEffect::GPUImageUse::Last);
    }
  };

  ImageEffect::Image *MetalTestClip::getImage(OfxTime time, const OfxRectD *optionalBounds)
  {
    if (_metalEffect->session && _metalEffect->keptInput && !isOutput()) {
      ImageEffect::Image *image = new KeptInput(*this, _metalEffect->keptInput, _metalEffect->keptInput->bounds());
      ImageEffect::Image *given = _metalEffect->session->getImage(*this, image);
      image->releaseReference();
      return given;
    }
    ImageEffect::Image *image = MyHost::MyClipInstance::getImage(time, optionalBounds);
    if (!_metalEffect->session) {
      return image;
    }
    ImageEffect::Image *copy = _metalEffect->session->getImage(*this, image);
    if (image) {
      image->releaseReference();
    }
    return copy;
  }

  class MetalTestHost : public MyHost::Host {
  public:
    ImageEffect::Instance *newInstance(void *, ImageEffect::ImageEffectPlugin *plugin, ImageEffect::Descriptor &desc,
                                       const std::string &context) override
    {
      return new MetalTestInstance(plugin, desc, context);
    }
  };

  ////////////////////////////////////////////////////////////////////////////////
  // copies


  /// a queue of device and a Metal session on it (GPUChecks::checkCopies())
  struct MetalSession {
    MTL::Queue queue;
    MTL::RenderSession session;
    MetalSession(MTL::Device &device, ImageEffect::Instance &instance, MTL::RenderMode mode = MTL::RenderMode::Buffers)
      : queue(device), session(instance, queue, mode) {}

    /// GPUChecks::CopyChecks::deviceCopy, as a plug-in would: a buffer's contents copied on the CPU
    /// (shared storage, which nothing on the GPU writes then: the session cleared the output on the
    /// CPU); a texture's by a blit on the queue (bit for bit), not waited for: readOutput() waits for it
    static bool deviceCopy(MetalSession &f, ImageEffect::Image &from, ImageEffect::Image &to)
    {
      const OfxRectI b = from.getBounds();
      const int rowBytes = from.getIntProperty(kOfxImagePropRowBytes);
      void *src = from.getPointerProperty(kOfxImagePropData), *dst = to.getPointerProperty(kOfxImagePropData);
      if (rowBytes > 0) {
        copyBufferContents(src, dst, static_cast<size_t>(rowBytes) * static_cast<size_t>(b.y2 - b.y1));
        return true;
      }
      return commitTextureBlit(f.queue.native(), src, dst).empty();
    }
  };

  /// the device's pool of idle buffers and textures (GPUChecks::checkBufferReuse()), in both modes:
  /// with the default bound, a bound of one 64x48 float RGBA image, and none (Hooks::bufferPoolBytes)
  void checkBufferReuse(MTL::Device &device, ImageEffect::Instance &instance)
  {
    MTL::Hooks one, none;
    one.bufferPoolBytes = 60000;  // (one 64x48 float RGBA image: 49152 bytes, 49156 in a buffer)
    none.bufferPoolBytes = 0;
    std::unique_ptr<MTL::Device> small = MTL::createDevice(one, device.info().index);
    std::unique_ptr<MTL::Device> without = MTL::createDevice(none, device.info().index);
    check("devices with a pool of one image, and of none", small && without);
    ImageEffect::ClipInstance &output = *instance.getClip(kOfxImageEffectOutputClipName);
    ImageEffect::ClipInstance &source = *instance.getClip(kOfxImageEffectSimpleSourceClipName);
    for (MTL::RenderMode mode : { MTL::RenderMode::Buffers, MTL::RenderMode::Textures }) {
      GPUChecks::ReuseChecks<MTL::Device, MetalSession> c;
      c.what = mode == MTL::RenderMode::Buffers ? "Metal buffers" : "Metal textures";
      c.make = [&instance, mode](MTL::Device &d) { return std::make_unique<MetalSession>(d, instance, mode); };
      c.stats = [](MTL::Device &d) { return d.bufferPoolStats(); };
      c.trim = [](MTL::Device &d) { d.trimBufferPool(); };
      c.deviceCopy = &MetalSession::deviceCopy;
      GPUChecks::checkBufferReuse(c, device, 2, output, source);
      if (small && without) {
        GPUChecks::checkBufferReuse(c, *small, 1, output, source);
        GPUChecks::checkBufferReuse(c, *without, 0, output, source);
      }
    }
  }

  /// the shared staging buffers of the textures' copies (Device::stagingPoolStats()): a texture
  /// session of 64x48 float RGBA makes two (its input's upload, its readback); a second one of
  /// that size reuses both, with its own pixels; one of another size makes its own; a device with
  /// Hooks::bufferPoolBytes 0 keeps none; trimBufferPool() releases the idle ones. The buffers
  /// sessions don't touch the staging pool.
  void checkStagingReuse(MTL::Device &device, ImageEffect::Instance &instance)
  {
    ImageEffect::ClipInstance &output = *instance.getClip(kOfxImageEffectOutputClipName);
    ImageEffect::ClipInstance &source = *instance.getClip(kOfxImageEffectSimpleSourceClipName);
    int pattern = 0;
    // a texture (or buffer) session of bounds: an input of a new pattern copied to the output, read back
    auto session = [&](MTL::Device &d, const OfxRectI &bounds, MTL::RenderMode mode) {
      ++pattern;
      TestImage out(output, kOfxBitDepthFloat, kOfxImageComponentRGBA, bounds, 0);
      TestImage in(source, kOfxBitDepthFloat, kOfxImageComponentRGBA, bounds, 0);
      for (size_t k = 0; k < in.storage.size(); ++k) {
        in.storage[k] = static_cast<char>((k * 7 + static_cast<size_t>(pattern) * 31) & 0x7F);
      }
      const std::vector<char> before = in.pixels();
      MetalSession f(d, instance, mode);
      ImageEffect::Image *o = f.session.setOutput(output, out, bounds);
      ImageEffect::Image *i = o ? f.session.getImage(source, &in) : nullptr;
      const bool ok = i && MetalSession::deviceCopy(f, *i, *o) && f.session.readOutput() && !f.session.failed() &&
        out.pixels() == before;
      if (i) {
        i->releaseReference();
      }
      return ok;
    };
    MTL::Hooks none;
    none.bufferPoolBytes = 0;
    std::unique_ptr<MTL::Device> without = MTL::createDevice(none, device.info().index);
    const OfxRectI a = { 0, 0, 64, 48 }, b = { 3, 2, 43, 32 };
    device.trimBufferPool();
    const GPUBufferPoolStats s0 = device.stagingPoolStats();
    const bool ok1 = session(device, a, MTL::RenderMode::Textures);
    const GPUBufferPoolStats s1 = device.stagingPoolStats();
    const bool ok2 = session(device, a, MTL::RenderMode::Textures);
    const GPUBufferPoolStats s2 = device.stagingPoolStats();
    const bool ok3 = session(device, b, MTL::RenderMode::Textures);
    const GPUBufferPoolStats s3 = device.stagingPoolStats();
    const bool ok4 = session(device, a, MTL::RenderMode::Buffers);
    const GPUBufferPoolStats s4 = device.stagingPoolStats();
    check("Metal textures: a first session of 64x48 makes 2 staging buffers (upload, readback), kept idle after it",
          ok1 && s0.idle == 0 && s1.allocations - s0.allocations == 2 && s1.reuses == s0.reuses && s1.idle == 2);
    check("Metal textures: a second one of 64x48 reuses both, with its own pixels",
          ok2 && s2.allocations == s1.allocations && s2.reuses - s1.reuses == 2 && s2.idle == 2);
    check("Metal textures: one of 40x30 makes its own 2", ok3 && s3.allocations - s2.allocations == 2 && s3.reuses == s2.reuses);
    check("Metal buffers: a session doesn't use the staging pool", ok4 && s4.allocations == s3.allocations && s4.reuses == s3.reuses);
    device.trimBufferPool();
    check("Metal textures: trimBufferPool() releases the idle staging buffers", device.stagingPoolStats().idle == 0 &&
          device.stagingPoolStats().idleBytes == 0);
    if (without) {
      const bool ok5 = session(*without, a, MTL::RenderMode::Textures) && session(*without, a, MTL::RenderMode::Textures);
      const GPUBufferPoolStats s = without->stagingPoolStats();
      check("Metal textures, Hooks::bufferPoolBytes 0: each session makes its staging buffers, none kept",
            ok5 && s.allocations == 4 && s.reuses == 0 && s.idle == 0);
    } else {
      check("a device with Hooks::bufferPoolBytes 0", false);
    }
  }

  /// the copies to Metal buffers and back (GPUChecks::checkCopies()): an id<MTLBuffer> of its
  /// own, with packed rowBytes; an image of an unknown depth isn't copied
  /// #379 (part 3 of #361).
  void checkCopies(MTL::Device &device, ImageEffect::Instance &instance, ImageEffect::ClipInstance &clip)
  {
    GPUChecks::CopyChecks<MetalSession> c;
    c.prefix = "Metal buffer ";
    c.floatClearBits = device.hooks().floatOutputClearBits;
    if (c.floatClearBits) {
      c.suffix = " (float outputs cleared to " + GPUChecks::hexBits(c.floatClearBits) + ")";
    }
    c.make = [&] { return std::make_unique<MetalSession>(device, instance); };
    c.copiedWhat = "an id<MTLBuffer> with rowBytes packed";
    c.copied = [](ImageEffect::Image &out, const TestImage &image) {
      return out.getPointerProperty(kOfxImagePropData) != image.getPointerProperty(kOfxImagePropData) &&
        out.getIntProperty(kOfxImagePropRowBytes) == image.packed;
    };
    c.deviceCopy = &MetalSession::deviceCopy;
    GPUChecks::checkCopies(c, clip, *instance.getClip(kOfxImageEffectSimpleSourceClipName));
    {
      // an unknown depth: not copied
      TestImage image(clip, kOfxBitDepthFloat, kOfxImageComponentRGBA, { -3, 5, 14, 12 }, 0);
      image.setStringProperty(kOfxImageEffectPropPixelDepth, "OfxBitDepthUnknown");
      MetalSession f(device, instance);
      check("an image of an unknown depth: not copied, failed()", !f.session.getImage(clip, &image) && f.session.failed());
    }
  }

  /// The session's waits: a plug-in-like slow kernel (out = 2 * in), in a command buffer with
  /// unretained references, committed and not waited for, after which the "plug-in" releases its
  /// input image at once, while the kernel still runs: the session still keeps the input buffer
  /// (a weak reference to it isn't nil), readOutput() reads the kernel's results (it waited for
  /// the writes to the output buffer), and once the session ended the command buffer is complete.
  /// #379.
  void checkWaits(MTL::Device &device, ImageEffect::Instance &instance)
  {
    ImageEffect::ClipInstance &output = *instance.getClip(kOfxImageEffectOutputClipName);
    ImageEffect::ClipInstance &source = *instance.getClip(kOfxImageEffectSimpleSourceClipName);
    const OfxRectI bounds = { 0, 0, 64, 48 };
    TestImage in(source, kOfxBitDepthFloat, kOfxImageComponentRGBA, bounds, 0);
    TestImage out(output, kOfxBitDepthFloat, kOfxImageComponentRGBA, bounds, 0);
    const unsigned count = 64 * 48 * 4;
    float *pin = reinterpret_cast<float *>(in.getPointerProperty(kOfxImagePropData));
    for (unsigned i = 0; i < count; ++i) {
      pin[i] = static_cast<float>(i % 97) * 0.25f;
    }
    bool running = false, alive = false, read = false;
    void *commandBuffer = nullptr;
    void *weak = nullptr;
    std::string why = "no session images";
    {
      MTL::Queue queue(device);
      MTL::RenderSession session(instance, queue, MTL::RenderMode::Buffers);
      ImageEffect::Image *o = session.setOutput(output, out, bounds);
      ImageEffect::Image *i = session.getImage(source, &in);
      if (o && i) {
        weak = makeWeakBuffer(i->getPointerProperty(kOfxImagePropData));
        why = commitSlowScale(queue.native(), i->getPointerProperty(kOfxImagePropData),
                              o->getPointerProperty(kOfxImagePropData), count, 2.f, 200000, &commandBuffer);
        i->releaseReference(); // (as the plug-in does, before its work is done)
        running = commandBuffer && !commandBufferCompleted(commandBuffer);
        alive = weakBufferAlive(weak);
        read = why.empty() && session.readOutput();
      }
    }
    const bool completed = commandBuffer && commandBufferCompleted(commandBuffer);
    // the session gave its buffers back to the device's pool, which releases them on trimBufferPool()
    const bool pooled = weak && weakBufferAlive(weak) && device.bufferPoolStats().idle >= 2;
    device.trimBufferPool();
    // (this thread has no autorelease pool: an autoreleased buffer would stay alive)
    const bool released = weak && !weakBufferAlive(weak) && device.bufferPoolStats().idle == 0;
    const float *pout = reinterpret_cast<const float *>(out.getPointerProperty(kOfxImagePropData));
    bool equal = read;
    for (unsigned k = 0; equal && k < count; ++k) {
      equal = pout[k] == 2.f * pin[k];
    }
    if (commandBuffer) {
      releaseCommandBuffer(commandBuffer);
    }
    if (weak) {
      deleteWeakBuffer(weak);
    }
    const std::string note = why.empty() ? std::string() : " (" + why + ")";
    check("a slow kernel in an unretained command buffer: still running when the plug-in releases its input" + note,
          running);
    check("the released input's MTLBuffer: kept by the session while the kernel runs", alive);
    check("readOutput() reads the kernel's results", equal);
    check("after the session: the kernel's command buffer is complete (the session waited for its reads)", completed);
    check("after the session: the input MTLBuffer kept idle in the device's pool", pooled);
    check("after trimBufferPool(), on a thread without an autorelease pool: the input MTLBuffer is released", released);
  }

  /// a plug-in-like texture kernel's command buffer, released at the end of the scope
  struct CommandBuffer {
    void *cb = nullptr;
    ~CommandBuffer() { if (cb) { releaseCommandBuffer(cb); } }
    /// waits for it (a test's own wait, as the session's readOutput() would)
    bool completed() const { return cb && commandBufferCompleted(cb); }
  };

  /// Metal textures (upstream main's kOfxImageEffectPropMetalTextureEnabled), with the plug-in's and
  /// the host's kOfxImageEffectPropMetalTextureSupported "true":
  /// - "for RGBA images ::kOfxBitDepthByte is MTLPixelFormatRGBA8Unorm, ::kOfxBitDepthShort is
  ///   MTLPixelFormatRGBA16Unorm, ::kOfxBitDepthHalf is MTLPixelFormatRGBA16Float and
  ///   ::kOfxBitDepthFloat is MTLPixelFormatRGBA32Float; alpha-only images use the single-channel R
  ///   formats", with "::kOfxImagePropRowBytes ... 0", the sources readable and the output writable
  ///   from shaders; a copy kernel gives the source's pixels back, for every rowBytes;
  /// - "a host MUST NOT pass ::kOfxImageComponentRGB images as textures";
  /// - "their origin is the bottom left with y increasing upwards": texel (i, j) is pixel (x1 + i, y1 + j);
  /// - the render window only is read back;
  /// - lifetime: "The host MUST keep them alive until the work the plug-in enqueued on the command
  ///   queue has completed", with a released input texture, a slow kernel and unretained references.
  /// #379.
  void checkTextures(MTL::Device &device, ImageEffect::Instance &instance)
  {
    ImageEffect::ClipInstance &output = *instance.getClip(kOfxImageEffectOutputClipName);
    ImageEffect::ClipInstance &source = *instance.getClip(kOfxImageEffectSimpleSourceClipName);
    const OfxRectI bounds = { -3, 5, 14, 12 };
    const unsigned w = 17, h = 7;
    struct Format { const char *depth, *components, *format; };
    const Format formats[] = {
      { kOfxBitDepthByte, kOfxImageComponentRGBA, "RGBA8Unorm" }, { kOfxBitDepthShort, kOfxImageComponentRGBA, "RGBA16Unorm" },
      { kOfxBitDepthHalf, kOfxImageComponentRGBA, "RGBA16Float" }, { kOfxBitDepthFloat, kOfxImageComponentRGBA, "RGBA32Float" },
      { kOfxBitDepthByte, kOfxImageComponentAlpha, "R8Unorm" }, { kOfxBitDepthShort, kOfxImageComponentAlpha, "R16Unorm" },
      { kOfxBitDepthHalf, kOfxImageComponentAlpha, "R16Float" }, { kOfxBitDepthFloat, kOfxImageComponentAlpha, "R32Float" },
    };
    for (const Format &f : formats) {
      for (int rows : { 0, 1, -1 }) {
        const std::string what = std::string("Metal texture ") + f.depth + " " + f.components +
          (rows == 0 ? " packed" : rows > 0 ? " padded" : " negative rowBytes");
        TestImage in(source, f.depth, f.components, bounds, rows);
        if (std::strcmp(f.depth, kOfxBitDepthHalf) == 0 || std::strcmp(f.depth, kOfxBitDepthFloat) == 0) {
          // (finite values: the test pattern's bytes may be NaNs, which a kernel needn't keep)
          const int n = std::strcmp(f.components, kOfxImageComponentRGBA) == 0 ? 4 : 1;
          for (int y = 0; y < static_cast<int>(h); ++y) {
            for (int i = 0; i < static_cast<int>(w) * n; ++i) {
              if (std::strcmp(f.depth, kOfxBitDepthFloat) == 0) {
                reinterpret_cast<float *>(in.row(y))[i] = static_cast<float>((y * 31 + i * 7) % 101) / 8.f;
              } else {
                reinterpret_cast<unsigned short *>(in.row(y))[i] = static_cast<unsigned short>(0x3C00 + (y * 31 + i * 7) % 900);
              }
            }
          }
        }
        TestImage out(output, f.depth, f.components, bounds, 0);
        bool ok = false;
        unsigned long format = 0, usageIn = 0, usageOut = 0, tw = 0, th = 0;
        std::string why;
        {
          MTL::Queue queue(device);
          MTL::RenderSession session(instance, queue, MTL::RenderMode::Textures);
          ImageEffect::Image *o = session.setOutput(output, out, bounds);
          ImageEffect::Image *i = session.getImage(source, &in);
          if (o && i && textureInfo(i->getPointerProperty(kOfxImagePropData), &format, &usageIn, &tw, &th) &&
              textureInfo(o->getPointerProperty(kOfxImagePropData), &format, &usageOut, &tw, &th)) {
            ok = i->getIntProperty(kOfxImagePropRowBytes) == 0 && o->getIntProperty(kOfxImagePropRowBytes) == 0 &&
              format == pixelFormat(f.format) && tw == w && th == h && (usageIn & usageRead()) && !(usageIn & usageWrite()) &&
              (usageOut & usageWrite());
            CommandBuffer cb;
            why = commitSlowTextureCopy(queue.native(), i->getPointerProperty(kOfxImagePropData),
                                        o->getPointerProperty(kOfxImagePropData), w, h, 0, &cb.cb);
            i->releaseReference();
            ok = ok && why.empty() && session.readOutput();
          }
        }
        check(what + ": " + f.format + ", rowBytes 0, sources ShaderRead, the output ShaderWrite; a copy kernel gives the "
              "source back" + (why.empty() ? std::string() : " (" + why + ")"), ok && out.pixels() == in.pixels());
      }
    }
    {
      // RGB: not a texture
      MTL::Queue queue(device);
      MTL::RenderSession session(instance, queue, MTL::RenderMode::Textures);
      TestImage in(source, kOfxBitDepthFloat, kOfxImageComponentRGB, bounds, 0);
      check("an RGB image: not a Metal texture, failed()", !session.getImage(source, &in) && session.failed());
    }
    {
      // larger than the Macs' 16384 x 16384 textures: refused before Metal sees it
      MTL::Queue queue(device);
      MTL::RenderSession session(instance, queue, MTL::RenderMode::Textures);
      TestImage in(source, kOfxBitDepthByte, kOfxImageComponentAlpha, { 0, 0, 16385, 1 }, 0);
      check("an image wider than 16384: not a Metal texture, failed()", !session.getImage(source, &in) && session.failed());
    }
    {
      // the orientation, and the render window only read back
      TestImage out(output, kOfxBitDepthFloat, kOfxImageComponentRGBA, bounds, 0);
      const OfxRectI inner = { 0, 7, 9, 11 };
      bool read = false;
      {
        MTL::Queue queue(device);
        MTL::RenderSession session(instance, queue, MTL::RenderMode::Textures);
        ImageEffect::Image *o = session.setOutput(output, out, inner);
        for (char &b : out.storage) {
          b = 0x55;
        }
        CommandBuffer cb;
        read = o && commitTextureCoordinates(queue.native(), o->getPointerProperty(kOfxImagePropData), w, h, &cb.cb).empty() &&
          session.readOutput();
      }
      bool coords = read, outside = read;
      for (int y = bounds.y1; y < bounds.y2; ++y) {
        for (int x = bounds.x1; x < bounds.x2; ++x) {
          const float *p = reinterpret_cast<const float *>(out.row(y - bounds.y1)) + (x - bounds.x1) * 4;
          if (x >= inner.x1 && x < inner.x2 && y >= inner.y1 && y < inner.y2) {
            coords = coords && p[0] == static_cast<float>(x - bounds.x1) && p[1] == static_cast<float>(y - bounds.y1) &&
              p[2] == 0.f && p[3] == 1.f;
          } else {
            const char *c = reinterpret_cast<const char *>(p);
            for (int k = 0; k < 16; ++k) {
              outside = outside && c[k] == 0x55;
            }
          }
        }
      }
      check("a Metal texture's texel (i, j) is the pixel (x1 + i, y1 + j): the bottom left origin, y up", coords);
      check("a Metal texture: readOutput() copies the render window back only", outside);
    }
    {
      // lifetime: a slow kernel, the input released at once
      TestImage in(source, kOfxBitDepthFloat, kOfxImageComponentRGBA, bounds, 0);
      for (int y = 0; y < static_cast<int>(h); ++y) {
        for (int i = 0; i < static_cast<int>(w) * 4; ++i) {
          reinterpret_cast<float *>(in.row(y))[i] = static_cast<float>(i % 13) + static_cast<float>(y);
        }
      }
      TestImage out(output, kOfxBitDepthFloat, kOfxImageComponentRGBA, bounds, 0);
      bool running = false, alive = false, read = false;
      void *weak = nullptr;
      CommandBuffer cb;
      std::string why = "no session images";
      {
        MTL::Queue queue(device);
        MTL::RenderSession session(instance, queue, MTL::RenderMode::Textures);
        ImageEffect::Image *o = session.setOutput(output, out, bounds);
        ImageEffect::Image *i = session.getImage(source, &in);
        if (o && i) {
          weak = makeWeakBuffer(i->getPointerProperty(kOfxImagePropData));
          why = commitSlowTextureCopy(queue.native(), i->getPointerProperty(kOfxImagePropData),
                                      o->getPointerProperty(kOfxImagePropData), w, h, 2000000, &cb.cb);
          i->releaseReference(); // (as the plug-in does, before its work is done)
          running = cb.cb && !cb.completed();
          alive = weakBufferAlive(weak);
          read = why.empty() && session.readOutput();
        }
      }
      const bool pooled = weak && weakBufferAlive(weak) && device.bufferPoolStats().idle >= 2;
      device.trimBufferPool();
      const bool released = weak && !weakBufferAlive(weak) && device.bufferPoolStats().idle == 0;
      if (weak) {
        deleteWeakBuffer(weak);
      }
      const std::string note = why.empty() ? std::string() : " (" + why + ")";
      check("after the session: the input MTLTexture kept idle in the device's pool", pooled);
      check("after trimBufferPool(), on a thread without an autorelease pool: the input MTLTexture is released", released);
      check("a slow texture kernel in an unretained command buffer: still running when the plug-in releases its input" + note,
            running);
      check("the released input's MTLTexture: kept by the session while the kernel runs", alive);
      check("readOutput() reads the texture kernel's results", read && out.pixels() == in.pixels());
      check("after the session: the texture kernel's command buffer is complete (the session waited for its reads)",
            cb.completed());
    }
  }

  /// The output's clear (Hooks::floatOutputClearBits), in buffers and textures of every depth and
  /// of the texture components (RGBA, Alpha), read back with nothing written: 0, or for float
  /// outputs exactly the device's bits: 0x7fc00000 and 0x7fc0cdcd, quiet NaNs, whose payload a
  /// texture's clear colour keeps.
  void checkOutputClears(MTL::Device &device, ImageEffect::Instance &instance)
  {
    ImageEffect::ClipInstance &output = *instance.getClip(kOfxImageEffectOutputClipName);
    const OfxRectI bounds = { -3, 5, 14, 12 };
    for (std::uint32_t bits : { 0U, 0x7fc00000U, MyHost::kNonFiniteUnwrittenBits }) {
      MTL::Hooks hooks;
      hooks.floatOutputClearBits = bits;
      std::unique_ptr<MTL::Device> d = MTL::createDevice(hooks, device.info().index);
      check("a device with Hooks::floatOutputClearBits " + GPUChecks::hexBits(bits), d != nullptr);
      if (!d) {
        continue;
      }
      for (MTL::RenderMode mode : { MTL::RenderMode::Buffers, MTL::RenderMode::Textures }) {
        for (const char *depth : { kOfxBitDepthByte, kOfxBitDepthShort, kOfxBitDepthHalf, kOfxBitDepthFloat }) {
          for (const char *comps : { kOfxImageComponentRGBA, kOfxImageComponentAlpha }) {
            TestImage out(output, depth, comps, bounds, 0);
            std::fill(out.storage.begin(), out.storage.end(), char(0x55));
            bool read = false;
            {
              MTL::Queue queue(*d);
              MTL::RenderSession session(instance, queue, mode);
              read = session.setOutput(output, out, bounds) && session.readOutput();
            }
            const bool cleared = std::strcmp(depth, kOfxBitDepthFloat) == 0 && bits != 0;
            check(std::string(mode == MTL::RenderMode::Buffers ? "Metal buffer " : "Metal texture ") + depth + " " + comps +
                    ", Hooks::floatOutputClearBits " + GPUChecks::hexBits(bits) + ": the output reads back as " +
                    (cleared ? GPUChecks::hexBits(bits) : std::string("0")),
                  read && out.pixels() == GPUChecks::clearedPixels(depth, out.pixels().size(), bits));
          }
        }
      }
    }
  }

  ////////////////////////////////////////////////////////////////////////////////
  // renders

  /// a render of instance (GPUGain with scale 0.5, GPUChecks::renderGPUGain()) with source input, in
  /// mode (with Metal in a RenderSession on device, if Buffers or Textures)
  RenderResult render(MetalTestInstance &instance, MTL::Device &device, MTL::RenderMode mode, const std::string &input,
                      bool halfWindow = false)
  {
    instance.args.clear();
    return GPUChecks::renderGPUGain(instance, input, halfWindow,
                                    [&](MyHost::MyClipInstance &output, ImageEffect::Image &outputImage, const OfxRectI &window,
                                        const std::function<OfxStatus()> &actions, RenderResult &result) {
      if (mode != MTL::RenderMode::Buffers && mode != MTL::RenderMode::Textures) {
        GPUChecks::runOnCPU(output, outputImage, window, actions, result);
        return;
      }
      MTL::Queue queue(device);
      MTL::RenderSession session(instance, queue, mode);
      GPUChecks::runInSession(session, instance.session, instance, output, outputImage, window, actions, result,
                              &MTL::gpuFailed, &MTL::cpuRetryAllowed);
    }, device.hooks().floatOutputClearBits);
  }

  std::vector<GPUArgs> expectedArgs(int enabled, void *queue)
  {
    std::vector<GPUArgs> v(3);
    const char *actions[] = { kOfxImageEffectActionBeginSequenceRender, kOfxImageEffectActionRender,
                              kOfxImageEffectActionEndSequenceRender };
    for (int i = 0; i < 3; ++i) {
      v[i].action = actions[i];
      v[i].enabled = enabled;
      v[i].queue = queue;
      v[i].openCL = 0;
      v[i].textures = 0;
    }
    return v;
  }

  /// the inArgs of a Metal texture render: kOfxImageEffectPropMetalTextureEnabled 1, and "a host
  /// MUST NOT set both properties to 1": kOfxImageEffectPropMetalEnabled 0; the queue
  std::vector<GPUArgs> expectedTextureArgs(void *queue)
  {
    std::vector<GPUArgs> v = expectedArgs(0, queue);
    for (GPUArgs &a : v) {
      a.textures = 1;
    }
    return v;
  }

  ////////////////////////////////////////////////////////////////////////////////
  // images kept on the device between renders (ofxhGPUImage.h)

  typedef ImageEffect::GPUWaitResult Wait;

  /// A chain of nodes on float RGBA images of bounds, made of sessions of instance and of the
  /// checks' own kernels, each committed in its own command buffer
  struct ChainChecks {
    MetalTestInstance &instance;
    MTL::Device &device;
    const MTL::RenderMode mode;
    const bool textures;
    const std::string suffix;
    ImageEffect::ClipInstance &source, &output;
    const OfxRectI bounds = { -2, 3, 6, 7 };
    unsigned slow = 0;    ///< the iterations of a slow node: about 50 ms
    CommandBuffer node;   ///< the last node's command buffer

    ChainChecks(MetalTestInstance &i, MTL::Device &d, MTL::RenderMode m, unsigned s)
      : instance(i), device(d), mode(m), textures(m == MTL::RenderMode::Textures)
      , suffix(textures ? " (textures)" : " (buffers)")
      , source(*i.getClip(kOfxImageEffectSimpleSourceClipName)), output(*i.getClip(kOfxImageEffectOutputClipName)), slow(s)
    {
    }
    ChainChecks(MetalTestInstance &i, MTL::Device &d, MTL::RenderMode m) : ChainChecks(i, d, m, 0)
    {
      MTL::Queue queue(device);
      fill(queue, 1);
      bool ok = queue.wait() == Wait::Done;  // (the pipelines: not timed)
      auto time = std::chrono::steady_clock::duration::zero();
      for (slow = 10000; ok && slow < 1u << 30; slow *= 2) {
        const auto start = std::chrono::steady_clock::now();
        ok = fill(queue, 1, slow) && queue.wait() == Wait::Done;
        time = std::chrono::steady_clock::now() - start;
        if (time > std::chrono::milliseconds(50)) {
          break;
        }
      }
      check("a slow kernel: " + std::to_string(slow) + " iterations, " +
              std::to_string(std::chrono::duration_cast<std::chrono::milliseconds>(time).count()) + " ms" + suffix, ok);
    }

    static void *memory(ImageEffect::Image &image) { return image.getPointerProperty(kOfxImagePropData); }

    /// commits on queue: to = value, or from + value
    bool run(MTL::Queue &queue, ImageEffect::Image &to, float value, ImageEffect::Image *from = nullptr, unsigned spin = 0)
    {
      if (node.cb) {
        releaseCommandBuffer(node.cb);
      }
      const OfxRectI b = to.getBounds();
      return commitNode(queue.native(), from ? memory(*from) : nullptr, memory(to), textures,
                        static_cast<unsigned>(b.x2 - b.x1), static_cast<unsigned>(b.y2 - b.y1), value, spin, &node.cb).empty();
    }

    /// a node that fills its output with value, and keeps it
    ImageEffect::GPUImagePtr fill(MTL::Queue &queue, float value, unsigned spin = 0)
    {
      TestImage image(output, kOfxBitDepthFloat, kOfxImageComponentRGBA, bounds, 0);
      MTL::RenderSession session(instance, queue, mode);
      ImageEffect::Image *out = session.setOutput(output, image, bounds);
      return out && run(queue, *out, value, nullptr, spin) && session.canKeepOutput() ? session.keepOutput() : nullptr;
    }

    /// what session gives for the source clip, kept in kept only
    ImageEffect::Image *given(MTL::RenderSession &session, const ImageEffect::GPUImagePtr &kept) const
    {
      return given(session, kept, bounds);
    }
    ImageEffect::Image *given(MTL::RenderSession &session, const ImageEffect::GPUImagePtr &kept, const OfxRectI &b) const
    {
      ImageEffect::Image *image = new KeptInput(source, kept, b);
      ImageEffect::Image *in = session.getImage(source, image);
      image->releaseReference();
      return in;
    }
    static void release(std::initializer_list<ImageEffect::Image *> images)
    {
      for (ImageEffect::Image *i : images) {
        if (i) {
          i->releaseReference();
        }
      }
    }

    /// a node that adds 1 to from, and keeps its output
    ImageEffect::GPUImagePtr addOne(MTL::Queue &queue, const ImageEffect::GPUImagePtr &from, unsigned spin = 0)
    {
      TestImage image(output, kOfxBitDepthFloat, kOfxImageComponentRGBA, bounds, 0);
      MTL::RenderSession session(instance, queue, mode);
      ImageEffect::Image *out = session.setOutput(output, image, bounds);
      ImageEffect::Image *in = given(session, from);
      const bool ok = out && in && run(queue, *out, 1, in, spin);
      release({ in });
      return ok ? session.keepOutput() : nullptr;
    }

    /// a session on queue that copies a part of from: the label of its command buffer is copyLabel()
    bool copyPart(MTL::Queue &queue, const ImageEffect::GPUImagePtr &from)
    {
      OfxRectI part = bounds;
      part.x1 += 1;
      TestImage image(output, kOfxBitDepthFloat, kOfxImageComponentRGBA, part, 0);
      MTL::RenderSession session(instance, queue, mode);
      ImageEffect::Image *out = session.setOutput(output, image, part);
      ImageEffect::Image *in = given(session, from, part);
      const bool ok = out && in && run(queue, *out, 0, in);
      release({ in });
      return ok && session.keepOutput();
    }
    const char *copyLabel() const { return textures ? "OFX HostSupport copy" : "OFX HostSupport copyPart"; }

    /// kept's pixels are all value (MTL::readBack())
    bool all(const ImageEffect::GPUImagePtr &kept, float value)
    {
      TestImage to(output, kOfxBitDepthFloat, kOfxImageComponentRGBA, bounds, 0);
      return kept && MTL::readBack(*kept, to, bounds) == Wait::Done && allPixels(to, value);
    }
    static bool allPixels(TestImage &image, float value)
    {
      const std::vector<char> bytes = image.pixels();
      std::vector<float> p(bytes.size() / sizeof(float));
      std::memcpy(p.data(), bytes.data(), bytes.size());
      return std::all_of(p.begin(), p.end(), [value](float v) { return v == value; });
    }
  };

  const char *const kWaitLabel = "OFX HostSupport wait";

  /// Six renders of GPUGain in a row on one Queue, each reading the output of the one before on the
  /// device, which the host then drops: nothing is uploaded, read back nor waited for between them,
  /// and the pixels are those of the same chain through host memory (a gain of 0.5 is exact).
  /// (GPUGain has no texture render)
  void checkGainChain(ChainChecks &c)
  {
    std::vector<float> first, last;
    ImageEffect::GPUImagePtr kept, firstKept;
    MTL::Queue queue(c.device);
    const auto pixelsOf = [](ImageEffect::Image &image) {
      const OfxRectI b = image.getBounds();
      const float *p = static_cast<const float *>(image.getPointerProperty(kOfxImagePropData));
      return std::vector<float>(p, p + static_cast<size_t>(b.x2 - b.x1) * static_cast<size_t>(b.y2 - b.y1) * 4);
    };
    const auto node = [&](bool keep, ImageEffect::GPUTransferCounts &counts) {
      c.instance.keptInput = kept;
      const RenderResult r = GPUChecks::renderGPUGain(c.instance, "ramp", false,
                                                      [&](MyHost::MyClipInstance &output, ImageEffect::Image &outputImage,
                                                          const OfxRectI &window, const std::function<OfxStatus()> &actions,
                                                          RenderResult &result) {
        MTL::RenderSession session(c.instance, queue, c.mode);
        session.setOutput(output, outputImage, window);
        c.instance.session = &session;
        result.status = actions();
        c.instance.session = nullptr;
        if (keep) {
          kept = session.canKeepOutput() ? session.keepOutput() : nullptr;
        } else {
          kept.reset();
          result.readBack = session.readOutput();
          last = pixelsOf(outputImage);
        }
        result.failed = session.failed();
        counts = session.transferCounts();
      });
      c.instance.keptInput = nullptr;
      return r.status == kOfxStatOK && !r.failed && (keep ? kept != nullptr : r.readBack);
    };
    c.device.trimBufferPool();
    const int made = c.device.bufferPoolStats().allocations, waits = waitsFor(queue.native());
    ImageEffect::GPUTransferCounts a, b, d;
    bool ok = node(true, a);
    firstKept = kept;
    for (int i = 0; ok && i < 4; ++i) {
      ok = node(true, b);
    }
    const bool waited = waitsFor(queue.native()) != waits;
    ok = ok && node(false, d);
    check("a chain of six renders of GPUGain: kept, then read back" + c.suffix, ok);
    if (!ok) {
      return;
    }
    check("... no wait before the last one's readOutput()" + c.suffix, !waited && waitsFor(queue.native()) > waits);
    check("... transferCounts()" + c.suffix, a.uploads == 1 && a.kept == 1 && a.readbacks == 0 && a.reused == 0 && a.waits == 0 &&
          b.uploads == 0 && b.kept == 1 && b.readbacks == 0 && b.reused == 1 && b.copies == 0 && b.waits == 0 &&
          d.uploads == 0 && d.kept == 0 && d.readbacks == 1 && d.reused == 1 && d.copies == 0 && d.waits == 0);
    const int images = c.device.bufferPoolStats().allocations - made;
    check("... memory for four images at most: " + std::to_string(images) + c.suffix, images <= 4);
    const RenderResult back = GPUChecks::renderGPUGain(c.instance, "ramp", false,
                                                       [&](MyHost::MyClipInstance &, ImageEffect::Image &outputImage, const OfxRectI &window,
                                                           const std::function<OfxStatus()> &, RenderResult &result) {
      result.status = kOfxStatOK;
      result.readBack = MTL::readBack(*firstKept, outputImage, window) == Wait::Done;
      first = pixelsOf(outputImage);
    });
    check("... readBack() gives the first render's expected pixels" + c.suffix, back.readBack && back.maxError <= 1e-6f);
    bool same = !first.empty() && first.size() == last.size();
    for (size_t i = 0; same && i < first.size(); ++i) {
      same = last[i] == first[i] * (i % 4 == 3 ? 1.f : 0.03125f);
    }
    check("... the last render's pixels are the first one's times 0.5 five times" + c.suffix, same);
  }

  /// which outputs can be kept, and what a session gives of a kept image
  void checkKeptOutputs(ChainChecks &c)
  {
    const std::string &suffix = c.suffix;
    MTL::Queue queue(c.device);
    {
      TestImage image(c.output, kOfxBitDepthFloat, kOfxImageComponentRGBA, c.bounds, 0);
      MTL::RenderSession session(c.instance, queue, c.mode);
      check("canKeepOutput(): not without an output" + suffix, !session.canKeepOutput());
      OfxRectI part = c.bounds;
      part.x2 -= 1;
      session.setOutput(c.output, image, part);
      check("... nor with a render window smaller than the image" + suffix, !session.canKeepOutput());
      session.setOutput(c.output, image, c.bounds);
      const bool can = session.canKeepOutput();
      const ImageEffect::GPUImagePtr kept = session.keepOutput();
      check("... once per setOutput()" + suffix, can && kept && !session.canKeepOutput() && !session.failed());
      session.setOutput(c.output, image, c.bounds);
      check("... again after the next one" + suffix, session.canKeepOutput());
      check("the kept image's properties" + suffix, kept &&
            kept->api() == (c.textures ? ImageEffect::GPUImage::API::MetalTexture : ImageEffect::GPUImage::API::MetalBuffer) &&
            kept->device() == &c.device && kept->available() && kept->depth() == kOfxBitDepthFloat &&
            kept->components() == kOfxImageComponentRGBA && kept->rowBytes() == (c.textures ? 0 : 8 * 16) &&
            kept->bytes() == 8 * 16 * 4 + (c.textures ? 0 : 4) && kept->bounds().x1 == c.bounds.x1 &&
            kept->bounds().y1 == c.bounds.y1 && kept->bounds().x2 == c.bounds.x2 && kept->bounds().y2 == c.bounds.y2);
      session.keepOutput();
      check("keepOutput() twice: failed(), and failure() says why" + suffix,
            !session.keepOutput() && session.failed() && session.failure().find("can't be kept") != std::string::npos &&
            !session.outOfMemory() && !session.refused());
    }
    {
      // an output without host memory: kept, not read back
      TestImage image(c.output, kOfxBitDepthFloat, kOfxImageComponentRGBA, c.bounds, 0);
      image.setPointerProperty(kOfxImagePropData, nullptr);
      MTL::RenderSession session(c.instance, queue, c.mode);
      check("an output without host memory can be kept" + suffix,
            session.setOutput(c.output, image, c.bounds) && session.canKeepOutput() && session.keepOutput());
      check("... and isn't read back" + suffix, !session.readOutput() && session.failed());
    }
    {
      MTL::RenderSession session(c.instance, queue, c.mode);
      TestImage image(c.source, kOfxBitDepthFloat, kOfxImageComponentRGBA, { 0, 0, 9, 9 }, 0);  // (no idle memory of that size)
      failAllocations(2);  // (the pool tries again after it releases its idle memory)
      const bool none = !session.getImage(c.source, &image);
      failAllocations(0);
      check("no memory for an input: outOfMemory(), with the reason (" + session.failure() + ")" + suffix,
            none && session.outOfMemory() && !session.refused() && !session.failure().empty());
    }
    if (c.textures) {
      // the staging buffer of an upload, and of readOutput()
      for (const bool reads : { false, true }) {
        c.device.trimBufferPool();
        TestImage in(c.source, kOfxBitDepthFloat, kOfxImageComponentRGBA, c.bounds, 0);
        TestImage out(c.output, kOfxBitDepthFloat, kOfxImageComponentRGBA, c.bounds, 0);
        MTL::RenderSession session(c.instance, queue, c.mode);
        const bool made = session.setOutput(c.output, out, c.bounds) != nullptr;
        failAllocations(2, /*stagingOnly=*/true);
        const bool none = reads ? !session.readOutput() : !session.getImage(c.source, &in);
        failAllocations(0);
        check(std::string("no memory for the staging buffer of ") + (reads ? "readOutput()" : "an upload") + ": outOfMemory() (" +
                session.failure() + ")" + suffix,
              made && none && session.outOfMemory());
      }
    }

    const ImageEffect::GPUImagePtr kept = c.addOne(queue, c.fill(queue, 2));
    if (!kept) {
      check("an image to read" + suffix, false);
      return;
    }
    {
      MTL::RenderSession session(c.instance, queue, c.mode);
      ImageEffect::Image *one = c.given(session, kept), *two = c.given(session, kept);
      check("a kept image given twice in one session: the same Metal object" + suffix, one && two &&
            c.memory(*one) == c.memory(*two) && one->getIntProperty(kOfxImagePropRowBytes) == (c.textures ? 0 : 8 * 16) &&
            session.transferCounts().reused == 2 && session.transferCounts().copies == 0);
      c.release({ one, two });
      OfxRectI larger = c.bounds;
      larger.x2 += 1;
      check("a kept image that lacks some of the pixels, without host memory: the session fails" + suffix,
            !c.given(session, kept, larger) && session.failed() && !session.refused());
    }
    // another Device, or the other kind of memory: its host pixels are uploaded, if it has any
    const std::unique_ptr<MTL::Device> other = MTL::createDevice(c.device.hooks(), c.device.info().index);
    for (const bool otherKind : { false, true }) {
      if (!other) {
        check("the device again" + suffix, false);
        continue;
      }
      MTL::Queue q(otherKind ? c.device : *other);
      const MTL::RenderMode mode = !otherKind ? c.mode : c.textures ? MTL::RenderMode::Buffers : MTL::RenderMode::Textures;
      TestImage image(c.source, kOfxBitDepthFloat, kOfxImageComponentRGBA, c.bounds, 0);  // (outlives the session)
      MTL::RenderSession session(c.instance, q, mode);
      image.setGPUImage(kept, ImageEffect::GPUImageUse::Last);
      ImageEffect::Image *in = session.getImage(c.source, &image);
      const std::string what = otherKind ? "an image kept in the other kind of memory" : "an image kept on another device";
      check(what + ": its host pixels are uploaded" + suffix,
            in && session.transferCounts().uploads == 1 && session.transferCounts().reused == 0);
      c.release({ in });
      check("... and without any, the session fails" + suffix, !c.given(session, kept) && session.failed());
    }

    // readBack(): a part, also to top-down rows; the other pixels stay
    for (const int rows : { 0, 1, -1 }) {
      TestImage to(c.output, kOfxBitDepthFloat, kOfxImageComponentRGBA, c.bounds, rows);
      const std::vector<char> before = to.pixels();
      const OfxRectI part = { c.bounds.x1 + 1, c.bounds.y1 + 2, c.bounds.x1 + 3, c.bounds.y1 + 3 };
      bool right = MTL::readBack(*kept, to, part) == Wait::Done;
      for (int y = 0; y < 4; ++y) {
        for (int x = 0; x < 8; ++x) {
          const float *p = reinterpret_cast<const float *>(to.row(y)) + x * 4;
          right = right && (y == 2 && x >= 1 && x < 3 ? p[0] == 3 && p[3] == 3
                                                     : std::memcmp(p, &before[static_cast<size_t>(y * to.packed + x * 16)], 16) == 0);
        }
      }
      check(std::string("readBack() of a part, ") + GPUChecks::rowsWord(rows) + suffix, right);
    }
    std::string error;
    TestImage bytes(c.output, kOfxBitDepthByte, kOfxImageComponentRGBA, c.bounds, 0);
    check("readBack() to another depth: Failed, with the reason" + suffix,
          MTL::readBack(*kept, bytes, c.bounds, &error) == Wait::Failed && !error.empty());
  }

  /// A part of a kept image: a copy made on the device, of the right pixels, at any byte offset (RGB
  /// and Alpha bytes and shorts: the copies of a Metal blit are multiples of 4 bytes), from the same
  /// queue and from another
  void checkParts(ChainChecks &c)
  {
    const OfxRectI bounds = { -3, 5, 14, 12 }, part = { -2, 6, 13, 11 };
    MTL::Queue queue(c.device), other(c.device);
    for (const char *depth : { kOfxBitDepthByte, kOfxBitDepthShort, kOfxBitDepthHalf, kOfxBitDepthFloat }) {
      for (const char *components : { kOfxImageComponentRGBA, kOfxImageComponentRGB, kOfxImageComponentAlpha }) {
        if (c.textures && std::strcmp(components, kOfxImageComponentRGB) == 0) {
          continue;
        }
        // (not more idle images than the pool keeps: when it releases one right after a render, Metal may
        // free it on its own thread, without an autorelease pool, which the CI run of these checks refuses)
        c.device.trimBufferPool();
        TestImage whole(c.source, depth, components, bounds, 0);
        const int pixel = whole.packed / (bounds.x2 - bounds.x1);
        for (size_t k = 0; k < whole.storage.size(); ++k) {
          whole.storage[k] = static_cast<char>((k * 7 + k / 131) & 0x3F);  // (finite, also as half and float)
        }
        ImageEffect::GPUImagePtr kept;
        {
          TestImage image(c.output, depth, components, bounds, 0);
          MTL::RenderSession session(c.instance, queue, c.mode);
          ImageEffect::Image *o = session.setOutput(c.output, image, bounds), *i = session.getImage(c.source, &whole);
          const bool ok = o && i && (c.textures ? commitTextureBlit(queue.native(), c.memory(*i), c.memory(*o)).empty() : true);
          if (ok && !c.textures) {
            copyBufferContents(c.memory(*i), c.memory(*o), static_cast<size_t>(whole.packed) * 7);
          }
          kept = ok ? session.keepOutput() : nullptr;
          c.release({ i });
        }
        for (const bool elsewhere : { false, true }) {
          MTL::Queue &q = elsewhere ? other : queue;
          TestImage cropped(c.output, depth, components, part, 0);
          MTL::RenderSession session(c.instance, q, c.mode);
          ImageEffect::Image *o = session.setOutput(c.output, cropped, part);
          ImageEffect::Image *image = new TestImage(c.source, depth, components, part, 0);
          image->setPointerProperty(kOfxImagePropData, nullptr);
          image->setGPUImage(kept, ImageEffect::GPUImageUse::Shared);
          ImageEffect::Image *crop = kept ? session.getImage(c.source, image) : nullptr;
          image->releaseReference();
          bool right = o && crop;
          if (right && c.textures) {
            right = commitTextureBlit(q.native(), c.memory(*crop), c.memory(*o)).empty();
          } else if (right) {
            // (the copy is a GPU command of this queue: waited for before the CPU reads it)
            TestImage nestedOut(c.output, kOfxBitDepthFloat, kOfxImageComponentRGBA, c.bounds, 0);
            MTL::RenderSession nested(c.instance, q, c.mode);
            right = nested.setOutput(c.output, nestedOut, c.bounds) && nested.readOutput();
            copyBufferContents(c.memory(*crop), c.memory(*o), static_cast<size_t>(cropped.packed) * 5);
          }
          c.release({ crop });
          right = right && session.readOutput();
          for (int y = 0; right && y < 5; ++y) {
            right = std::memcmp(cropped.row(y), whole.row(y + 1) + pixel, static_cast<size_t>(cropped.packed)) == 0;
          }
          const ImageEffect::GPUTransferCounts counts = session.transferCounts();
          check(std::string("a part of a kept image, ") + depth + " " + components + (elsewhere ? ", of another queue" : "") +
                  ": its pixels, copied on the device" + c.suffix,
                right && counts.reused == 1 && counts.copies == 1 && counts.uploads == 0 && (elsewhere || counts.waits == 0));
        }
      }
    }
  }

  /// The nodes of a queue run in order, though each has its own command buffer and nobody waits; a
  /// dropped image's memory is used again on the queue at once, after the work that reads it
  void checkChainMemory(ChainChecks &c)
  {
    const std::string &suffix = c.suffix;
    c.device.trimBufferPool();
    {
      MTL::Queue queue(c.device);
      const int made = c.device.bufferPoolStats().allocations, waits = waitsFor(queue.native());
      ImageEffect::GPUImagePtr last = c.fill(queue, 1, c.slow);
      for (int node = 1; last && node < 6; ++node) {
        last = c.addOne(queue, last, node == 3 ? c.slow : 0);  // (the image before is dropped while its work is pending)
      }
      const bool pending = !c.node.completed();
      const int images = c.device.bufferPoolStats().allocations - made;
      check("six nodes in a row, the first and the fourth slow: no wait, and they are pending" + suffix,
            last && waitsFor(queue.native()) == waits && pending);
      check("... the dropped images' memory used again: " + std::to_string(images) + " made for 6 images" + suffix, images == 2);
      check("... the expected pixels" + suffix, c.all(last, 6));
      {
        // the memory of an image dropped while a slow node reads it: cleared and written after
        TestImage out(c.output, kOfxBitDepthFloat, kOfxImageComponentRGBA, c.bounds, 0);
        ImageEffect::GPUImagePtr a = c.fill(queue, 5), reader;
        void *memory = nullptr;
        {
          MTL::RenderSession session(c.instance, queue, c.mode);
          ImageEffect::Image *o = session.setOutput(c.output, out, c.bounds), *i = c.given(session, a);
          memory = i ? c.memory(*i) : nullptr;
          if (o && i && c.run(queue, *o, 1, i, c.slow)) {
            reader = session.keepOutput();
          }
          c.release({ i });
        }
        a.reset();
        const int clears = committed(c.textures ? "OFX HostSupport clear" : "OFX HostSupport fill");
        bool cleared = false, same = false;
        {
          MTL::RenderSession session(c.instance, queue, c.mode);
          ImageEffect::Image *o = session.setOutput(c.output, out, c.bounds);
          same = o && c.memory(*o) == memory && !c.node.completed();
          cleared = session.readOutput() && ChainChecks::allPixels(out, 0);
        }
        check("an output in the memory of an image that a slow node reads: cleared, by a command of the queue" + suffix,
              same && cleared && committed(c.textures ? "OFX HostSupport clear" : "OFX HostSupport fill") == clears + 1);
        check("... after that node read it" + suffix, c.all(reader, 6));
      }
      {
        // an upload isn't written by the CPU to memory that pending work uses
        ImageEffect::GPUImagePtr a = c.fill(queue, 5), reader = c.addOne(queue, a, c.slow);
        a.reset();
        TestImage in(c.source, kOfxBitDepthFloat, kOfxImageComponentRGBA, c.bounds, 0);
        TestImage out(c.output, kOfxBitDepthFloat, kOfxImageComponentRGBA, c.bounds, 0);
        for (int y = 0; y < 4; ++y) {
          std::fill_n(reinterpret_cast<float *>(in.row(y)), 32, 20.f);
        }
        {
          MTL::RenderSession session(c.instance, queue, c.mode);
          ImageEffect::Image *i = session.getImage(c.source, &in), *o = session.setOutput(c.output, out, c.bounds);
          const bool read = o && i && c.run(queue, *o, 1, i) && session.readOutput();
          c.release({ i });
          check("an upload while a slow node reads a dropped image: its own pixels" + suffix, read && ChainChecks::allPixels(out, 21));
        }
        check("... and that node's" + suffix, c.all(reader, 6));
      }
      last.reset();
      check("wait(): Done" + suffix, queue.wait() == Wait::Done);
    }
    {
      // dropped on another thread; and after its Queue
      ImageEffect::GPUImagePtr a, b;
      {
        MTL::Queue queue(c.device);
        a = c.fill(queue, 1);
        b = c.fill(queue, 2);
        std::thread([&a] { a.reset(); }).join();
      }
      check("an image after its Queue's end: available(), its pixels" + suffix, b && b->available() && c.all(b, 2));
      const int idle = c.device.bufferPoolStats().idle;
      std::thread([&b] { b.reset(); }).join();
      check("... dropped on another thread: its memory goes to the device's pool" + suffix, c.device.bufferPoolStats().idle == idle + 1);
      // (the same when the pool keeps nothing: freed there, on a thread without an autorelease pool)
      MTL::Hooks none;
      none.bufferPoolBytes = 0;
      const std::unique_ptr<MTL::Device> without = MTL::createDevice(none, c.device.info().index);
      if (!without) {
        check("the device again, without a pool" + suffix, false);
        return;
      }
      ChainChecks d(c.instance, *without, c.mode, c.slow);
      {
        MTL::Queue queue(*without);
        a = d.fill(queue, 1);
      }
      std::thread([&a] { a.reset(); }).join();
      check("... or is released, without a pool" + suffix, without->bufferPoolStats().idle == 0);
    }
    {
      // two threads that wait at once, and a third that drops images
      MTL::Queue queue(c.device);
      bool done = true;
      for (int i = 0; i < 50; ++i) {
        ImageEffect::GPUImagePtr a = c.fill(queue, 1), b = c.fill(queue, 2);
        bool one = false, two = false;
        std::thread t1([&] { one = queue.wait() == Wait::Done; }), t2([&] { two = queue.wait() == Wait::Done; });
        std::thread t3([&] { a.reset(); });
        t1.join();
        t2.join();
        t3.join();
        done = done && one && two && c.node.completed() && c.all(b, 2);
      }
      check("wait() on two threads at once: Done for both, and the work is" + suffix, done);
    }
    {
      // the host drops an image, and a nested session renders and waits, between the fetch of the
      // image and the work on it
      MTL::Queue queue(c.device);
      ImageEffect::GPUImagePtr a = c.fill(queue, 1);
      ImageEffect::GPUImagePtr b;
      {
        TestImage out(c.output, kOfxBitDepthFloat, kOfxImageComponentRGBA, c.bounds, 0);
        TestImage nestedOut(c.output, kOfxBitDepthFloat, kOfxImageComponentRGBA, c.bounds, 0);
        MTL::RenderSession session(c.instance, queue, c.mode);
        ImageEffect::Image *o = session.setOutput(c.output, out, c.bounds), *i = c.given(session, a);
        a.reset();
        {
          MTL::RenderSession nested(c.instance, queue, c.mode);
          ImageEffect::Image *n = nested.setOutput(c.output, nestedOut, c.bounds);
          check("a nested session doesn't get the memory of an image that the outer one fetched" + suffix,
                n && i && c.memory(*n) != c.memory(*i) && c.run(queue, *n, 30));
          check("... and reads its output back" + suffix, nested.readOutput() && ChainChecks::allPixels(nestedOut, 30));
        }
        if (o && i && c.run(queue, *o, 1, i, c.slow)) {
          b = session.keepOutput();
        }
        c.release({ i });
      }
      check("... and the outer one's work after it is waited for" + suffix,
            b && !c.node.completed() && queue.wait() == Wait::Done && c.node.completed() && c.all(b, 2));
    }
  }

  /// An image kept on one Queue and read by a render on another
  void checkOtherQueue(ChainChecks &c)
  {
    const std::string &suffix = c.suffix;
    MTL::Queue producer(c.device), reader(c.device);
    void *const native = producer.native();
    ImageEffect::GPUImagePtr kept = c.fill(producer, 5, c.slow), result;
    {
      // the producer's queue has an open session: refused, not waited for
      const int waits = waitsFor(native);
      MTL::RenderSession open(c.instance, producer, c.mode);
      MTL::RenderSession session(c.instance, reader, c.mode);
      check("an image whose queue has an open session: refused(), nothing waited for" + suffix,
            kept && !c.given(session, kept) && session.failed() && session.refused() && !session.outOfMemory() &&
            !session.failure().empty() && waitsFor(native) == waits);
      std::string error;
      check("... wait(): Refused" + suffix, producer.wait(&error) == Wait::Refused && !error.empty() && waitsFor(native) == waits);
      TestImage to(c.output, kOfxBitDepthFloat, kOfxImageComponentRGBA, c.bounds, 0);
      check("... readBack(): Refused" + suffix, MTL::readBack(*kept, to, c.bounds) == Wait::Refused && waitsFor(native) == waits);
      session.keepOutput();
      check("... refused() is false after another failure" + suffix, !session.refused() && session.failed());
    }
    {
      kept = c.fill(producer, 5, c.slow);
      TestImage out(c.output, kOfxBitDepthFloat, kOfxImageComponentRGBA, c.bounds, 0);
      const int waits = waitsFor(reader.native());
      // (the plug-in may hold a place in its queue before it fetches another input: a wait for the
      // reader's queue would never end)
      CommandBuffer held;
      held.cb = enqueueCommandBuffer(reader.native());
      {
        MTL::RenderSession session(c.instance, reader, c.mode);
        ImageEffect::Image *i = c.given(session, kept), *again = c.given(session, kept);
        const bool done = c.node.completed();
        const ImageEffect::GPUTransferCounts counts = session.transferCounts();
        check("an image of another queue: that queue is waited for, once, and the image copied" + suffix,
              i && again && done && counts.waits == 1 && counts.reused == 2 && counts.copies == 2);
        check("... the reader's queue isn't waited for" + suffix, waitsFor(reader.native()) == waits);
        commitCommandBuffer(held.cb);
        ImageEffect::Image *o = session.setOutput(c.output, out, c.bounds);
        if (o && i) {
          c.run(reader, *o, 1, i, c.slow);
        }
        c.release({ i, again });
        result = session.keepOutput();
      }
      // the host drops it, and a render on the producer's queue overwrites its memory
      kept.reset();
      const ImageEffect::GPUImagePtr next = c.fill(producer, 9);
      check("... its memory used again on its queue while the reader's work is pending: the reader gets the old pixels" + suffix,
            producer.wait() == Wait::Done && c.all(result, 6) && c.all(next, 9));
    }
    {
      // two threads that each need the same other queue's work
      bool right = true;
      for (int k = 0; k < 50; ++k) {
        const ImageEffect::GPUImagePtr a = c.fill(producer, 8), b = c.fill(producer, 9);
        MTL::RenderSession session(c.instance, reader, c.mode);
        ImageEffect::Image *i = nullptr, *j = nullptr;
        std::thread t1([&] { i = c.given(session, a); }), t2([&] { j = c.given(session, b); });
        t1.join();
        t2.join();
        right = right && i && j && !session.failed() && session.transferCounts().waits >= 1;
        c.release({ i, j });
      }
      check("getImage() on two threads at once, for images of the same other queue: both complete" + suffix, right);
    }
    {
      // an image copied for another queue while renders of its own are waited for (they write a byte or
      // a texel of what they used)
      const ImageEffect::GPUImagePtr a = c.fill(producer, 8);
      producer.wait();
      watchCommandBuffers(c.copyLabel());
      bool right = true;
      int copies = 0;
      std::thread renders([&] {
        ChainChecks other(c.instance, c.device, c.mode, c.slow);
        for (int k = 0; k < 30; ++k) {
          right = other.fill(producer, 9) != nullptr && producer.wait() == Wait::Done && right;
        }
      });
      for (int k = 0; k < 30 || (copies == 0 && k < 10000); ++k) {
        MTL::RenderSession session(c.instance, reader, c.mode);
        ImageEffect::Image *i = c.given(session, a);  // (or refused: a render is open on the other queue)
        copies += i ? 1 : 0;
        c.release({ i });
      }
      renders.join();
      const int meanwhile = watchCommandBuffers("");
      check("an image copied for another queue (" + std::to_string(copies) + " times) while a thread renders on its own: " +
              "no wait writes to it meanwhile" + suffix, right && copies > 0 && meanwhile == 0 && c.all(a, 8));
    }
  }

  /// No error of a kept image's work is lost, whichever wait finds it, and each is told once. how: the
  /// blit of the wait fails, so that nothing was waited for, or a copy made on the device does
  void checkChainErrors(ChainChecks &c)
  {
    const std::string &suffix = c.suffix;
    for (const bool waitFails : { true, false }) {
      const std::string label = waitFails ? kWaitLabel : c.copyLabel(), how = (waitFails ? ", the wait" : ", a copy") + suffix;
      /// a session on queue whose wait finds an error
      const auto failedWork = [&](MTL::Queue &queue, const ImageEffect::GPUImagePtr &a) {
        bool ok = c.copyPart(queue, a);
        failCommandBuffers(label.c_str());
        {
          MTL::RenderSession session(c.instance, queue, c.mode);
          session.keepOutput();  // (fails: no output. So it waits as it ends)
        }
        failCommandBuffers("");
        return ok;
      };
      for (const bool useReadBack : { false, true }) {
        MTL::Queue queue(c.device);
        const ImageEffect::GPUImagePtr a = c.fill(queue, 1);
        const bool ok = failedWork(queue, a);
        {
          MTL::RenderSession session(c.instance, queue, c.mode);
          check("a node fails, and the next session's own wait finds it: the image isn't given" + how,
                ok && !c.given(session, a) && session.failure().find(label) != std::string::npos && !session.outOfMemory());
        }
        std::string error;
        TestImage to(c.output, kOfxBitDepthFloat, kOfxImageComponentRGBA, c.bounds, 0);
        const Wait first = useReadBack ? MTL::readBack(*a, to, c.bounds, &error) : queue.wait(&error);
        check(std::string("... the next ") + (useReadBack ? "readBack()" : "wait()") + ": Failed, with the error" + how,
              first == Wait::Failed && error.find(label) != std::string::npos);
        check("... and the one after it: Done" + how, queue.wait(&error) == Wait::Done && error.empty());
      }
      {
        // readOutput() tells it too
        MTL::Queue queue(c.device);
        const ImageEffect::GPUImagePtr a = c.fill(queue, 1);
        failedWork(queue, a);
        TestImage out(c.output, kOfxBitDepthFloat, kOfxImageComponentRGBA, c.bounds, 0);
        {
          MTL::RenderSession session(c.instance, queue, c.mode);
          session.setOutput(c.output, out, c.bounds);
          const bool read = session.readOutput();
          check("... readOutput() of a later render: false, with the error" + how,
                !read && session.failure().find(label) != std::string::npos);
        }
        check("... then wait(): Done" + how, queue.wait() == Wait::Done);
      }
      {
        // found by a reader on another queue: it fails, the error stays with the producer, for all its images
        MTL::Queue producer(c.device), reader(c.device);
        const ImageEffect::GPUImagePtr a = c.fill(producer, 1), b = c.fill(producer, 2);
        c.copyPart(producer, a);
        {
          MTL::RenderSession session(c.instance, reader, c.mode);
          failCommandBuffers(label.c_str());
          const bool none = !c.given(session, a);
          failCommandBuffers("");
          check("an image of another queue whose work failed: the session fails, with the error" + how,
                none && session.failure().find(label) != std::string::npos && !session.refused());
        }
        {
          MTL::RenderSession session(c.instance, reader, c.mode);
          check("... as with any other image of that queue" + how, !c.given(session, b) && session.failed());
        }
        check("... the reader's queue has no error" + how, reader.wait() == Wait::Done);
        check("... the producer's wait() tells it, once" + how, producer.wait() == Wait::Failed && producer.wait() == Wait::Done);
      }
      for (const bool keep : { false, true }) {
        // a nested session's wait finds the error of the outer one's work
        MTL::Queue queue(c.device);
        const ImageEffect::GPUImagePtr a = c.fill(queue, 1);
        queue.wait();  // (so that no kept image is left whose next wait tells the error)
        TestImage out(c.output, kOfxBitDepthFloat, kOfxImageComponentRGBA, c.bounds, 0);
        OfxRectI part = c.bounds;
        part.x2 -= 1;
        MTL::RenderSession outer(c.instance, queue, c.mode);
        outer.setOutput(c.output, out, c.bounds);
        c.release({ c.given(outer, a, part) });
        failCommandBuffers(label.c_str());
        {
          TestImage innerOut(c.output, kOfxBitDepthFloat, kOfxImageComponentRGBA, c.bounds, 0);
          MTL::RenderSession inner(c.instance, queue, c.mode);
          inner.setOutput(c.output, innerOut, c.bounds);
        }
        failCommandBuffers("");
        const bool none = keep ? !outer.keepOutput() : !outer.readOutput();
        check(std::string("an error found by a nested session's end: the outer one's ") + (keep ? "keepOutput()" : "readOutput()") +
                " fails, with the error" + how,
              none && outer.failed() && outer.failure().find(label) != std::string::npos);
      }
    }
    {
      // the copy of an image of another queue fails: only this session
      MTL::Queue producer(c.device), reader(c.device);
      const ImageEffect::GPUImagePtr a = c.fill(producer, 1);
      producer.wait();
      {
        MTL::RenderSession session(c.instance, reader, c.mode);
        failCommandBuffers(c.copyLabel());
        const bool none = !c.given(session, a);
        failCommandBuffers("");
        check("an image of another queue whose copy fails: the session fails" + suffix, none && session.failed() && !session.refused());
      }
      check("... and neither queue has an error" + suffix, producer.wait() == Wait::Done && reader.wait() == Wait::Done && c.all(a, 1));
    }
    {
      // a failed wait keeps what the work may still use; the next one that works gives it back
      MTL::Queue queue(c.device);
      c.device.trimBufferPool();
      c.fill(queue, 1, c.slow);
      failCommandBuffers(kWaitLabel);
      const Wait failed = queue.wait();
      failCommandBuffers("");
      const int idle = c.device.bufferPoolStats().idle;
      const Wait wait = queue.wait();
      check("a wait that fails gives no memory to the pool, and the next one does" + suffix,
            failed == Wait::Failed && idle == 0 && wait == Wait::Done && c.node.completed() && c.device.bufferPoolStats().idle == 1);
    }
    {
      // a Queue's last wait fails
      ImageEffect::GPUImagePtr a;
      {
        MTL::Queue queue(c.device);
        a = c.fill(queue, 1);
        failCommandBuffers(kWaitLabel);
      }
      failCommandBuffers("");
      TestImage to(c.output, kOfxBitDepthFloat, kOfxImageComponentRGBA, c.bounds, 0);
      check("a Queue's last wait fails: its image isn't available(), nor read back" + suffix,
            a && !a->available() && MTL::readBack(*a, to, c.bounds) == Wait::Failed);
      MTL::Queue other(c.device);
      {
        MTL::RenderSession session(c.instance, other, c.mode);
        check("... nor given to a render" + suffix, !c.given(session, a) && session.failed());
      }
      const int idle = c.device.bufferPoolStats().idle;
      a.reset();
      check("... and its memory doesn't go to the pool" + suffix, c.device.bufferPoolStats().idle == idle);
    }
  }

  /// the images kept on the device between renders, as buffers and as textures
  void checkChains(MetalTestInstance &instance, MTL::Device &device)
  {
    recordMetal();
    for (MTL::RenderMode mode : { MTL::RenderMode::Buffers, MTL::RenderMode::Textures }) {
      ChainChecks c(instance, device, mode);
      if (mode == MTL::RenderMode::Buffers) {
        checkGainChain(c);
      }
      checkKeptOutputs(c);
      checkParts(c);
      checkChainMemory(c);
      checkOtherQueue(c);
      checkChainErrors(c);
    }
  }

  /// #379.
  void checkRenders(MyHost::Host &host, MTL::Device &device)
  {
    const char *path = std::getenv("OFX_PLUGIN_PATH");
    if (!path || !*path) {
      skip("OFX_PLUGIN_PATH is not set: the copy and render checks");
      return;
    }
    const char *pluginId = "com.OpenFXSample.GPUGain"; // Support/Plugins/GPUGain
    ImageEffect::PluginCache imageEffectPluginCache(&host);
    imageEffectPluginCache.registerInCache(*PluginCache::getPluginCache());
    PluginCache::getPluginCache()->scanPluginFiles();
    ImageEffect::ImageEffectPlugin *plugin = imageEffectPluginCache.getPluginById(pluginId);
    if (!plugin) {
      skip(std::string("plug-in ") + pluginId + " in OFX_PLUGIN_PATH: the copy and render checks");
      return;
    }
    std::unique_ptr<MetalTestInstance> instance(dynamic_cast<MetalTestInstance *>(plugin->createInstance(kOfxImageEffectContextFilter, NULL)));
    check("createInstance", instance != nullptr);
    if (!instance) {
      return;
    }
    const OfxStatus created = instance->createInstanceAction();
    check("createInstanceAction", created == kOfxStatOK || created == kOfxStatReplyDefault);
    Property::Set &props = instance->getProps();
    if (props.getStringProperty(kOfxImageEffectPropMetalRenderSupported) != "true") {
      skip(std::string(pluginId) + " was built without Metal (OFX_EXAMPLE_GPUGAIN_METAL): the render checks");
      instance->destroyInstanceAction();
      return;
    }

    // chooseRenderMode() (GPUGain: Metal "true", the CPU "true"): Metal buffers if the plug-in and
    // the host have them, else the CPU, or None if the plug-in can't render on the CPU either
    const char *const metal = kOfxImageEffectPropMetalRenderSupported, *const textures = kOfxImageEffectPropMetalTextureSupported;
    const char *const cpu = kOfxImageEffectPropCPURenderSupported;
    MetalTestInstance &in = *instance;
    GPUChecks::checkRules({
      { "chooseRenderMode(Metal) = Buffers", {}, [&] { return MTL::chooseRenderMode(in, true, false) == MTL::RenderMode::Buffers; } },
      { "chooseRenderMode(no Metal) = CPU", {}, [&] { return MTL::chooseRenderMode(in, false, false) == MTL::RenderMode::CPU; } },
      { "chooseRenderMode(Metal, plug-in \"false\") = CPU", { { &props, metal, "false" } },
        [&] { return MTL::chooseRenderMode(in, true, false) == MTL::RenderMode::CPU; } },
      { "chooseRenderMode(Metal, plug-in without Metal or CPU) = None", { { &props, metal, "false" }, { &props, cpu, "false" } },
        [&] { return MTL::chooseRenderMode(in, true, false) == MTL::RenderMode::None; } },
    });

    checkCopies(device, *instance, *instance->getClip(kOfxImageEffectOutputClipName));
    MTL::Hooks nanHooks;
    nanHooks.floatOutputClearBits = MyHost::kNonFiniteUnwrittenBits;
    std::unique_ptr<MTL::Device> nanDevice = MTL::createDevice(nanHooks, device.info().index);
    check("the device again, with Hooks::floatOutputClearBits 0x7fc0cdcd", nanDevice != nullptr);
    if (nanDevice) {
      checkCopies(*nanDevice, *instance, *instance->getClip(kOfxImageEffectOutputClipName));
    }
    checkWaits(device, *instance);

    // Metal textures: GPUGain has none, so its instance declares them here for the session checks
    // (no texture render is sent to GPUGain: it would read the textures as CPU memory)
    props.setStringProperty(textures, "true");
    GPUChecks::checkRules({
      { "chooseRenderMode(buffers and textures) = Buffers (the host's default)", {},
        [&] { return MTL::chooseRenderMode(in, true, true) == MTL::RenderMode::Buffers; } },
      { "chooseRenderMode(buffers and textures, preferTextures) = Textures", {},
        [&] { return MTL::chooseRenderMode(in, true, true, true) == MTL::RenderMode::Textures; } },
      { "chooseRenderMode(textures only) = Textures", {},
        [&] { return MTL::chooseRenderMode(in, false, true) == MTL::RenderMode::Textures; } },
    });
    {
      // "a host MUST NOT pass ::kOfxImageComponentRGB images as textures": an RGB input or output
      // gets buffers, or the CPU without them; Alpha is a texture
      ImageEffect::ClipInstance *source = instance->getClip(kOfxImageEffectSimpleSourceClipName);
      ImageEffect::ClipInstance *output = instance->getClip(kOfxImageEffectOutputClipName);
      MyHost::InputSpec spec;
      std::string error;
      MyHost::parseInputSpec("ramp", spec, error);
      dynamic_cast<MyHost::MyClipInstance *>(source)->setInput(spec);
      instance->getClipPreferences();
      for (ImageEffect::ClipInstance *clip : { source, output }) {
        const std::string what = clip == source ? "an input" : "the output";
        clip->setComponents(kOfxImageComponentRGB);
        check(what + " of RGB: chooseRenderMode(buffers and textures, preferTextures) = Buffers",
              MTL::chooseRenderMode(*instance, true, true, true) == MTL::RenderMode::Buffers);
        check(what + " of RGB: chooseRenderMode(textures only) = CPU", MTL::chooseRenderMode(*instance, false, true) == MTL::RenderMode::CPU);
        clip->setComponents(kOfxImageComponentAlpha);
        check(what + " of Alpha: chooseRenderMode(textures only) = Textures",
              MTL::chooseRenderMode(*instance, false, true) == MTL::RenderMode::Textures);
        clip->setComponents(kOfxImageComponentRGBA);
      }
      instance->getClipPreferences();
    }
    GPUChecks::checkRules({
      { "chooseRenderMode(plug-in textures \"needed\", not one of its values) = CPU", { { &props, textures, "needed" } },
        [&] { return MTL::chooseRenderMode(in, false, true) == MTL::RenderMode::CPU; } },
    });
    Property::Set &hostProperties = host.getProperties();
    checkTextures(device, *instance);
    checkOutputClears(device, *instance);
    checkBufferReuse(device, *instance);
    checkStagingReuse(device, *instance);
    {
      // the inArgs of a texture render, through the core's scope (on the CPU: GPUGain has no texture path)
      int queueTag = 0;
      ImageEffect::GPURenderScope scope(*instance, ImageEffect::GPURenderScope::API::MetalTextures, &queueTag);
      render(*instance, device, MTL::RenderMode::CPU, "ramp");
      check("GPURenderScope API MetalTextures: kOfxImageEffectPropMetalTextureEnabled 1, kOfxImageEffectPropMetalEnabled 0, "
            "the queue", instance->args == expectedTextureArgs(&queueTag));
    }
    // "only for a path that both host and plug-in declared as supported": a texture session isn't
    // ok() when the plug-in or the host descriptor says "false" (the actions get all 0 and no queue)
    GPUChecks::checkRules({
      { "a texture session for a plug-in without textures: not Metal (0 and no queue in the inArgs)",
        { { &props, textures, "false" } },
        [&] { render(in, device, MTL::RenderMode::Textures, "ramp"); return in.args == expectedArgs(0, nullptr); } },
      { "a texture session while the host's kOfxImageEffectPropMetalTextureSupported is \"false\": not Metal",
        { { &hostProperties, textures, "false" } },
        [&] { render(in, device, MTL::RenderMode::Textures, "ramp"); return in.args == expectedArgs(0, nullptr); } },
    });
    props.setStringProperty(textures, "false");

    if (Param::DoubleInstance *scale = dynamic_cast<Param::DoubleInstance *>(instance->getParam("scale"))) {
      scale->set(0.5);
    }
    check("GPUGain's scale param set to 0.5", dynamic_cast<Param::DoubleInstance *>(instance->getParam("scale")) != nullptr);

    RenderResult r = render(*instance, device, MTL::RenderMode::CPU, "ramp");
    check("CPU render: kOfxStatOK, the source's r, g and b times 0.5 (max error " + std::to_string(r.maxError) + ")",
          r.status == kOfxStatOK && r.maxError <= 1e-6f);
    check("CPU render: kOfxImageEffectPropMetalEnabled 0 and no queue in the inArgs", instance->args == expectedArgs(0, nullptr));

    r = render(*instance, device, MTL::RenderMode::Buffers, "ramp");
    check("Metal render: kOfxStatOK, read back, the source's r, g and b times 0.5 (max error " + std::to_string(r.maxError) + ")",
          r.status == kOfxStatOK && r.readBack && !r.failed && r.maxError <= 1e-6f);
    check("Metal render: kOfxImageEffectPropMetalEnabled 1 and the queue in the inArgs, OpenCL and Metal textures 0",
          instance->args.size() == 3 && instance->args[0].queue != nullptr &&
          instance->args == expectedArgs(1, instance->args[0].queue));
    check("Metal render: the plug-in released its images (the output is left)", r.liveImages == 1);
    // a render on a device whose float outputs start as the NaN 0x7fc0cdcd (Hooks::floatOutputClearBits):
    // GPUGain writes them whole, the expected pixels (the pixels a plug-in leaves unwritten:
    // checkCopies(), checkOutputClears(); test_hostdemo_cli.py's test_gpu_unwritten, with Tester)
    if (nanDevice) {
      r = render(*instance, *nanDevice, MTL::RenderMode::Buffers, "ramp");
      check("Metal render, float outputs cleared to 0x7fc0cdcd: the expected pixels",
            r.status == kOfxStatOK && r.readBack && r.maxError <= 1e-6f);
    }

    {
      // a reused input carries the new render's pixels: GPUGain on checker:4, then on ramp, whose
      // buffers are the first render's
      device.trimBufferPool();
      const RenderResult first = render(*instance, device, MTL::RenderMode::Buffers, "checker:4");
      const GPUBufferPoolStats before = device.bufferPoolStats();
      const RenderResult second = render(*instance, device, MTL::RenderMode::Buffers, "ramp");
      const GPUBufferPoolStats after = device.bufferPoolStats();
      check(std::string("Metal renders of GPUGain on checker:4, then on ramp: the second reuses the first's buffers, and ") +
              "reads the ramp (max errors " + std::to_string(first.maxError) + ", " + std::to_string(second.maxError) + ")",
            first.status == kOfxStatOK && first.readBack && first.maxError <= 1e-6f && second.status == kOfxStatOK &&
              second.readBack && second.maxError <= 1e-6f && after.reuses - before.reuses >= 2 &&
              after.allocations == before.allocations);
    }

    // the session's precondition, kOfxImageEffectPropMetalEnabled only "If a plug-in and host have
    // both set kOfxImageEffectPropMetalRenderSupported="true"": a session that one of them doesn't
    // support isn't ok(), and the actions get 0 and no queue; a stray "needed" of
    // kOfxImageEffectPropMetalRenderSupported, which "A host treats [...] as "true""
    // (ofxGPURender.h, #529): Metal, and the CPU render and retry as with "true"; and
    // GPUGain without a source: kOfxStatGPURenderFailed with Metal ("the GPU kernels need a source
    // image: let the host render on the CPU"), then the CPU retry, unless the plug-in can't render
    // on the CPU
    Property::Set &hostProps = host.getProperties();
    GPUChecks::checkRules({
      { "a session for a plug-in without Metal: not Metal (0 and no queue in the inArgs)", { { &props, metal, "false" } },
        [&] { render(in, device, MTL::RenderMode::Buffers, "ramp"); return in.args == expectedArgs(0, nullptr); } },
      { "a session while the host's kOfxImageEffectPropMetalRenderSupported is \"false\": not Metal",
        { { &hostProps, metal, "false" } },
        [&] { render(in, device, MTL::RenderMode::Buffers, "ramp"); return in.args == expectedArgs(0, nullptr); } },
      { "chooseRenderMode(plug-in \"needed\", a stray value: \"true\") = Buffers", { { &props, metal, "needed" } },
        [&] { return MTL::chooseRenderMode(in, true, false) == MTL::RenderMode::Buffers; } },
      { "chooseRenderMode(plug-in \"needed\", no Metal) = CPU (as \"true\")",
        { { &props, metal, "needed" } },
        [&] { return MTL::chooseRenderMode(in, false, false) == MTL::RenderMode::CPU; } },
      // no CPU render: Metal when the host can, else nothing (no CPU fallback, #376)
      { "chooseRenderMode(plug-in \"true\", kOfxImageEffectPropCPURenderSupported \"false\") = Buffers",
        { { &props, cpu, "false" } },
        [&] { return MTL::chooseRenderMode(in, true, false) == MTL::RenderMode::Buffers; } },
      { "the same without Metal = None (no CPU fallback)", { { &props, cpu, "false" } },
        [&] { return MTL::chooseRenderMode(in, false, false) == MTL::RenderMode::None; } },
      { "a Metal render of a plug-in that says \"needed\": Metal, the expected pixels", { { &props, metal, "needed" } },
        [&] {
          const RenderResult n = render(in, device, MTL::RenderMode::Buffers, "ramp");
          return n.status == kOfxStatOK && n.readBack && in.args.size() == 3 && in.args[0].enabled == 1 && n.maxError <= 1e-6f;
        } },
      { "Metal render without a source: kOfxStatGPURenderFailed, the CPU retry allowed", {},
        [&] {
          const RenderResult n = render(in, device, MTL::RenderMode::Buffers, "none");
          return n.status == kOfxStatGPURenderFailed && n.failed && n.cpuRetry;
        } },
      { "the same, with kOfxImageEffectPropCPURenderSupported \"false\": no CPU retry", { { &props, cpu, "false" } },
        [&] {
          const RenderResult n = render(in, device, MTL::RenderMode::Buffers, "none");
          return n.failed && !n.cpuRetry;
        } },
      { "the same, with \"needed\" (\"true\"): the CPU retry allowed", { { &props, metal, "needed" } },
        [&] {
          const RenderResult n = render(in, device, MTL::RenderMode::Buffers, "none");
          return n.failed && n.cpuRetry;
        } },
    });
    props.setStringProperty(textures, "true");
    checkChains(*instance, device);
    props.setStringProperty(textures, "false");
    instance->destroyInstanceAction();
  }

} // namespace

int main()
{
  MTL::Hooks hooks;
  hooks.log = [](OFX::Host::LogLevel, const std::string &message) { std::printf("  %s\n", message.c_str()); };
  std::string error;
  const std::vector<MTL::DeviceInfo> devices = MTL::listDevices(hooks, &error);
  for (const MTL::DeviceInfo &d : devices) {
    std::printf("  device %d: %s%s%s, max buffer %llu bytes\n", d.index, d.name.c_str(),
                d.systemDefault ? ", system default" : "", d.unifiedMemory ? ", unified memory" : "", d.maxBufferLength);
  }
  std::unique_ptr<MTL::Device> device = MTL::createDevice(hooks, -1, &error);
  if (!device) {
    skip("no Metal device (" + error + "): the device, copy and render checks");
  } else {
    check("listDevices: the device is listed, as the system default", !devices.empty() &&
          devices[static_cast<size_t>(device->info().index)].registryID == device->info().registryID &&
          (device->info().systemDefault || device->info().index == 0));
    check("createDevice(" + std::to_string(devices.back().index) + "): that device", [&] {
            std::unique_ptr<MTL::Device> last = MTL::createDevice(hooks, devices.back().index);
            return last && last->info().registryID == devices.back().registryID && last->nativeDevice() != nullptr;
          }());
    check("createDeviceWithRegistryID() of the default device: that device", [&] {
            std::unique_ptr<MTL::Device> d = MTL::createDeviceWithRegistryID(hooks, device->info().registryID);
            return d && d->info().index == device->info().index && d->info().registryID == device->info().registryID;
          }());
    check("createDeviceWithRegistryID() of an unknown registry ID: nullptr, with the reason", [&] {
            std::string why;
            return !MTL::createDeviceWithRegistryID(hooks, 0, &why) && !why.empty();
          }());
    {
      // MTL::AutoreleasePool (ofxhMetalDevice.h, for threads without a pool): an object autoreleased
      // in the inner of two nested pools lives until that pool ends, and is released then, before
      // the outer one ends. (The macOS CI step also fails if the checks autorelease with no pool
      // in place: Objective-C's OBJC_DEBUG_MISSING_POOLS message.)
      void *weak = nullptr;
      bool aliveInInner = false, aliveAfterInner = true;
      {
        MTL::AutoreleasePool outer;
        {
          MTL::AutoreleasePool inner;
          weak = makeAutoreleasedObject();
          aliveInInner = weakBufferAlive(weak);
        }
        aliveAfterInner = weakBufferAlive(weak);
      }
      deleteWeakBuffer(weak);
      check("AutoreleasePool: nested pools; an object autoreleased in the inner one lives until it ends, and is released then",
            aliveInInner && !aliveAfterInner);
    }
    check("createDevice() of a device that doesn't exist: nullptr, with the reason", [&] {
            std::string why;
            return !MTL::createDevice(hooks, 99, &why) && !why.empty();
          }());
    {
      MTL::Queue a(*device);
      MTL::Queue b(*device);
      check("two queues at once: two command queues", a.native() && b.native() && a.native() != b.native() &&
            device->queueCount() == 2);
    }
    {
      MTL::Queue c(*device);
      check("a queue after they were given back: an idle one", c.native() && device->queueCount() == 2);
    }
    PluginCache::useStdOFXPluginsLocation(false); // only OFX_PLUGIN_PATH
    MetalTestHost host;
    ImageEffect::gImageEffectHost = &host;
    // the host can pass Metal buffers (a plug-in reads it in kOfxActionDescribe)
    host.getProperties().setStringProperty(kOfxImageEffectPropMetalRenderSupported, "true");
    host.getProperties().setStringProperty(kOfxImageEffectPropMetalTextureSupported, "true");
    checkRenders(host, *device);
  }
  std::printf("metalRenderChecks: %d failure(s)\n", GPUChecks::gFailures);
  return GPUChecks::gFailures ? 1 : 0;
}
