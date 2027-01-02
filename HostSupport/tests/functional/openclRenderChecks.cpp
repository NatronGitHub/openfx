// Copyright OpenFX and contributors to the OpenFX project.
// SPDX-License-Identifier: BSD-3-Clause

////////////////////////////////////////////////////////////////////////////////
/// openclRenderChecks: checks of openfx::HostSupportOpenCL (ofxhOpenCLDevice.h,
/// ofxhOpenCLRender.h) and of ImageEffect::GPURenderScope, on hostDemo's host classes:
/// - without OpenCL: a loader that finds nothing;
/// - with an OpenCL device: the device list, the queues lent and given back, and released when
///   their clFinish fails (a loader with a failing clFinish); Device::usable(), false once a small
///   write on a new queue fails too;
/// - with Support/Plugins/GPUGain built with OpenCL (com.OpenFXSample.GPUGain, from
///   OFX_PLUGIN_PATH): chooseRenderMode(); the copies to OpenCL buffers and images and back (all
///   depths and components, packed, padded and negative rowBytes, the host rows copied in place
///   unless they are top down or, for Images, don't start at a multiple of the pixel size;
///   OpenCL Images: RGBA only);
///   GPUGain renders with OpenCL Buffers and Images compared with the expected pixels, with
///   kOfxImageEffectPropOpenCLEnabled 1 and the queue in the inArgs of BeginSequenceRender, Render
///   and EndSequenceRender (and 0 and NULL on the CPU, and when the plug-in or the host descriptor
///   doesn't support the session's mode); a stray "needed" for Buffers ("true"); the images the plug-in released;
///   the CPU retry after kOfxStatGPURenderFailed (GPUGain without a source); and the device's pool
///   of idle buffers and Images (reused by the next sessions of their size and format, within
///   Hooks::bufferPoolBytes, released by trimBufferPool()); Hooks::floatOutputClearBits: a device
///   whose float outputs start as the NaN 0x7fc0cdcd (filled on the device, or uploaded without
///   clEnqueueFill*), so that a render that leaves pixels unwritten reads them back with those bits.
/// And the images kept on the device between two renders, as Buffers and as Images (checkChains()):
/// chains of GPUGain and of the checks' own kernels on one Queue, without a wait between them, the
/// memory used again, images of another Queue, and the errors, each told once.
/// GPURenderScope itself (another instance, nested scopes) is checked for every API by
/// suiteHandleChecks (checkGPURenderScope()), and the comparison's catch of unwritten (NaN)
/// output pixels on the CPU by cudaRenderChecks (in CI on Linux and Windows). All these checks are
/// functional (#370, part 2 of #361).
/// Hooks::acceptSoftware false (#409): Detail::chooseDevice(), the device selection, on made-up device lists
/// (everywhere, also without OpenCL), and createDevice() on this machine's devices: the default takes a GPU
/// or none, a device that isn't a GPU is refused (with the error and a Warning), listDevices() still lists it.
/// Without an OpenCL device or the plug-in, those checks are skipped, unless OFXH_REQUIRE=1 (CI).
/// Exits with 1 if a check fails.

#include <algorithm>
#include <atomic>
#include <chrono>
#include <cmath>
#include <cstdio>
#include <cstdint>
#include <cstdlib>
#include <cstring>
#include <filesystem>
#include <functional>
#include <list>
#include <map>
#include <memory>
#include <mutex>
#include <stdexcept>
#include <string>
#include <thread>
#include <vector>

#include "ofxCore.h"
#include "ofxImageEffect.h"
#include "ofxGPURender.h"

#include "ofxhImageEffect.h"
#include "ofxhImageEffectAPI.h"
#include "ofxhOpenCLDevice.h"
#include "ofxhOpenCLRender.h"
#include "ofxhParam.h"
#include "ofxhPluginCache.h"
#include "ofxhUtilities.h"
#include "hostDemoEffectInstance.h"
#include "hostDemoClipInstance.h"
#include "hostDemoHostDescriptor.h"
#include "gpuRenderChecks.h"
#include "../../src/opencl/ofxhOpenCLFunctions.h"  // (internal: CLSession::deviceCopy())
#ifdef OFX_EXTENSIONS_NUKE
#include "nuke/fnOfxExtensions.h"
#endif
#if defined(_WIN32)
#ifndef NOMINMAX
#define NOMINMAX
#endif
#ifndef WIN32_LEAN_AND_MEAN
#define WIN32_LEAN_AND_MEAN
#endif
#include <windows.h>
#else
#include <dlfcn.h>
#endif

using namespace OFX::Host;
namespace CL = OFX::Host::OpenCL;
using GPUChecks::check;
using GPUChecks::skip;
using GPUChecks::RenderResult;
using GPUChecks::TestImage;

#if defined(_WIN32)
#define CHECKS_CLAPI __stdcall
#else
#define CHECKS_CLAPI
#endif

namespace {

  /// the OpenCL library's function name, as the library's default loader finds it
  void *openCLSymbol(const char *name);

  const char *modeName(CL::RenderMode m)
  {
    switch (m) {
    case CL::RenderMode::CPU: return "CPU";
    case CL::RenderMode::Buffers: return "Buffers";
    case CL::RenderMode::Images: return "Images";
    case CL::RenderMode::None: return "None";
    }
    return "?";
  }

  class CLTestInstance;

  /// hostDemo's clip; during an OpenCL render, getImage() returns the session's images
  class CLTestClip : public MyHost::MyClipInstance {
  public:
    CLTestClip(CLTestInstance *effect, ImageEffect::ClipDescriptor *desc);
    ImageEffect::Image *getImage(OfxTime time, const OfxRectD *optionalBounds) override;
  private:
    CLTestInstance *_clEffect;
  };

  /// the OpenCL inArgs of an action
  struct GPUArgs {
    std::string action;
    int enabled = -1;
    void *queue = nullptr;
    bool operator==(const GPUArgs &o) const { return action == o.action && enabled == o.enabled && queue == o.queue; }
  };

  /// hostDemo's instance: records the OpenCL inArgs of Begin/Render/EndSequenceRender
  class CLTestInstance : public MyHost::MyEffectInstance {
  public:
    CL::RenderSession *session = nullptr;
    std::vector<GPUArgs> args;
    ImageEffect::GPUImagePtr keptInput;  ///< the source, in a session, instead of hostDemo's

    CLTestInstance(ImageEffect::ImageEffectPlugin *plugin, ImageEffect::Descriptor &desc, const std::string &context)
      : MyHost::MyEffectInstance(plugin, desc, context) {}

    ImageEffect::ClipInstance *newClipInstance(ImageEffect::Instance *, ImageEffect::ClipDescriptor *descriptor, int) override
    {
      return new CLTestClip(this, descriptor);
    }

    OfxStatus mainEntry(const char *action, const void *handle, Property::Set *inArgs, Property::Set *outArgs) override
    {
      if (inArgs && (std::strcmp(action, kOfxImageEffectActionBeginSequenceRender) == 0 ||
                     std::strcmp(action, kOfxImageEffectActionRender) == 0 ||
                     std::strcmp(action, kOfxImageEffectActionEndSequenceRender) == 0)) {
        GPUArgs a;
        a.action = action;
        a.enabled = inArgs->getIntProperty(kOfxImageEffectPropOpenCLEnabled);
        a.queue = inArgs->getPointerProperty(kOfxImageEffectPropOpenCLCommandQueue);
        args.push_back(a);
      }
      return MyHost::MyEffectInstance::mainEntry(action, handle, inArgs, outArgs);
    }
  };

  CLTestClip::CLTestClip(CLTestInstance *effect, ImageEffect::ClipDescriptor *desc)
    : MyHost::MyClipInstance(effect, desc), _clEffect(effect) {}

  /// what a host's getImage() returns for an input whose pixels are in kept only, over bounds: no
  /// pixels in host memory
  struct KeptInput : ImageEffect::Image {
    KeptInput(ImageEffect::ClipInstance &clip, const ImageEffect::GPUImagePtr &kept, const OfxRectI &bounds)
      : ImageEffect::Image(clip)
    {
      setStringProperty(kOfxImageEffectPropPixelDepth, kept->depth());
      setStringProperty(kOfxImageEffectPropComponents, kept->components());
      setIntPropertyN(kOfxImagePropBounds, &bounds.x1, 4);
      setIntPropertyN(kOfxImagePropRegionOfDefinition, &bounds.x1, 4);
      setGPUImage(kept, ImageEffect::GPUImageUse::Last);
    }
  };

  ImageEffect::Image *CLTestClip::getImage(OfxTime time, const OfxRectD *optionalBounds)
  {
    if (_clEffect->session && _clEffect->keptInput && !isOutput()) {
      ImageEffect::Image *image = new KeptInput(*this, _clEffect->keptInput, _clEffect->keptInput->bounds());
      ImageEffect::Image *given = _clEffect->session->getImage(*this, image);
      image->releaseReference();
      return given;
    }
    ImageEffect::Image *image = MyHost::MyClipInstance::getImage(time, optionalBounds);
    if (!_clEffect->session) {
      return image;
    }
    ImageEffect::Image *copy = _clEffect->session->getImage(*this, image);
    if (image) {
      image->releaseReference();
    }
    return copy;
  }

  class CLTestHost : public MyHost::Host {
  public:
    ImageEffect::Instance *newInstance(void *, ImageEffect::ImageEffectPlugin *plugin, ImageEffect::Descriptor &desc,
                                       const std::string &context) override
    {
      return new CLTestInstance(plugin, desc, context);
    }
  };

  ////////////////////////////////////////////////////////////////////////////////
  // copies


  /// a queue of device and an OpenCL session on it, in mode (GPUChecks::checkCopies())
  struct CLSession {
    CL::Queue queue;
    CL::RenderSession session;
    CLSession(CL::Device &device, ImageEffect::Instance &instance, CL::RenderMode mode)
      : queue(device), session(instance, queue, mode) {}

    /// GPUChecks::CopyChecks::deviceCopy: from's pixels read and written to to on the session's queue
    /// (blocking clEnqueueReadBuffer and clEnqueueWriteBuffer, or the Image ones), as a plug-in's work there
    static bool deviceCopy(CLSession &f, ImageEffect::Image &from, ImageEffect::Image &to)
    {
      namespace D = CL::Detail;
      const D::CLFunctions &cl = f.queue.device().cl();
      D::cl_command_queue q = static_cast<D::cl_command_queue>(f.queue.native());
      D::cl_mem src = static_cast<D::cl_mem>(from.getPointerProperty(kOfxImagePropData));
      D::cl_mem dst = static_cast<D::cl_mem>(to.getPointerProperty(kOfxImagePropData));
      const OfxRectI b = from.getBounds();
      const size_t w = static_cast<size_t>(b.x2 - b.x1), h = static_cast<size_t>(b.y2 - b.y1);
      const bool images = from.getPointerProperty(kOfxImageEffectPropOpenCLImage) != nullptr;
      const std::string depth = from.getStringProperty(kOfxImageEffectPropPixelDepth);
      // (OpenCL Images are RGBA; buffers are packed: rowBytes per row)
      const size_t bytes = images ? w * h * 4 * (depth == kOfxBitDepthByte ? 1 : depth == kOfxBitDepthFloat ? 4 : 2)
                                  : static_cast<size_t>(from.getIntProperty(kOfxImagePropRowBytes)) * h;
      std::vector<char> pixels(bytes);
      const size_t origin[3] = { 0, 0, 0 }, region[3] = { w, h, 1 };
      D::cl_int e = images ? cl.EnqueueReadImage(q, src, D::kCLTrue, origin, region, 0, 0, pixels.data(), 0, nullptr, nullptr)
                           : cl.EnqueueReadBuffer(q, src, D::kCLTrue, 0, bytes, pixels.data(), 0, nullptr, nullptr);
      if (e == D::kCLSuccess) {
        e = images ? cl.EnqueueWriteImage(q, dst, D::kCLTrue, origin, region, 0, 0, pixels.data(), 0, nullptr, nullptr)
                   : cl.EnqueueWriteBuffer(q, dst, D::kCLTrue, 0, bytes, pixels.data(), 0, nullptr, nullptr);
      }
      return e == D::kCLSuccess;
    }
  };

  /// the device's pool of idle buffers and Images (GPUChecks::checkBufferReuse()), in both modes:
  /// with the default bound, a bound of one 64x48 float RGBA image, and none (Hooks::bufferPoolBytes)
  void checkBufferReuse(CL::Device &device, const CL::Hooks &hooks, ImageEffect::Instance &instance)
  {
    CL::Hooks one = hooks, none = hooks;
    one.bufferPoolBytes = 60000;  // (one 64x48 float RGBA image: 49152 bytes)
    none.bufferPoolBytes = 0;
    const int platform = device.info().platform, index = device.info().device;
    std::unique_ptr<CL::Device> onePool = CL::createDevice(one, platform, index);
    std::unique_ptr<CL::Device> without = CL::createDevice(none, platform, index);
    check("devices with a pool of one image, and of none", onePool && without);
    ImageEffect::ClipInstance &output = *instance.getClip(kOfxImageEffectOutputClipName);
    ImageEffect::ClipInstance &source = *instance.getClip(kOfxImageEffectSimpleSourceClipName);
    for (CL::RenderMode mode : { CL::RenderMode::Buffers, CL::RenderMode::Images }) {
      if (mode == CL::RenderMode::Images && !device.info().imageSupport) {
        skip("OpenCL Images: the device has no image support (CL_DEVICE_IMAGE_SUPPORT): their pool");
        continue;
      }
      GPUChecks::ReuseChecks<CL::Device, CLSession> c;
      c.what = std::string("OpenCL ") + modeName(mode);
      c.make = [&instance, mode](CL::Device &d) { return std::make_unique<CLSession>(d, instance, mode); };
      c.stats = [](CL::Device &d) { return d.bufferPoolStats(); };
      c.trim = [](CL::Device &d) { d.trimBufferPool(); };
      c.deviceCopy = &CLSession::deviceCopy;
      GPUChecks::checkBufferReuse(c, device, 2, output, source);
      if (onePool && without) {
        GPUChecks::checkBufferReuse(c, *onePool, 1, output, source);
        GPUChecks::checkBufferReuse(c, *without, 0, output, source);
      }
    }
  }

  void *openCLSymbol(const char *name);

  /// the copy functions of the sessions, wrapped to record their host side (GPUChecks::gUpload,
  /// gReadback) for GPUChecks::checkHostRows()
  typedef int32_t (CHECKS_CLAPI *BufferRectFn)(void *, void *, uint32_t, const size_t *, const size_t *, const size_t *,
                                               size_t, size_t, size_t, size_t, void *, uint32_t, const void *, void *);
  typedef int32_t (CHECKS_CLAPI *ImageCopyFn)(void *, void *, uint32_t, const size_t *, const size_t *, size_t, size_t,
                                              void *, uint32_t, const void *, void *);
  typedef int32_t (CHECKS_CLAPI *FillBufferFn)(void *, void *, const void *, size_t, size_t, size_t, uint32_t, const void *,
                                               void *);
  typedef int32_t (CHECKS_CLAPI *FillImageFn)(void *, void *, const void *, const size_t *, const size_t *, uint32_t,
                                              const void *, void *);
  BufferRectFn gRealWriteBufferRect = nullptr, gRealReadBufferRect = nullptr;
  typedef int32_t (CHECKS_CLAPI *BufferCopyFn)(void *, void *, uint32_t, size_t, size_t, const void *, uint32_t,
                                               const void *, void *);
  BufferCopyFn gRealWriteBuffer = nullptr;
  ImageCopyFn gRealWriteImage = nullptr, gRealReadImage = nullptr;
  typedef int32_t (CHECKS_CLAPI *RecordedFinishFn)(void *);
  RecordedFinishFn gRecordedFinish = nullptr;
  FillBufferFn gRealFillBuffer = nullptr;
  FillImageFn gRealFillImage = nullptr;
  typedef int32_t (CHECKS_CLAPI *EventInfoFn)(void *, uint32_t, size_t, void *, size_t *);
  EventInfoFn gRealGetEventInfo = nullptr;
  /// what the recorded clGetEventInfo reports as every command's execution status, if not 0 (a
  /// negative error code: a write or fill that failed when it ran)
  int32_t gFailedStatus = 0;
  /// recordingDevice(): hide clEnqueueFillBuffer and clEnqueueFillImage from the device (an OpenCL
  /// 1.1 library), so that the output is uploaded
  bool gHideFills = false;
  /// the recorded calls of the sessions' copy functions, clFinish and the fills, in order: "write",
  /// "write blocking", "read", "read blocking", "clFinish", "fill" (with an output event), "fill
  /// without an event"; and "released", a host image's release (checkOneWait())
  std::vector<std::string> gCLCalls;
  std::mutex gCLCallsMutex;
  void called(const char *name)
  {
    std::lock_guard<std::mutex> lock(gCLCallsMutex);
    gCLCalls.push_back(name);
  }
  int32_t CHECKS_CLAPI getEventInfo(void *e, uint32_t what, size_t n, void *v, size_t *r)
  {
    const int32_t err = gRealGetEventInfo(e, what, n, v, r);
    if (err == 0 && gFailedStatus != 0 && what == 0x11D3 /* CL_EVENT_COMMAND_EXECUTION_STATUS */ && v &&
        n >= sizeof(int32_t)) {
      *static_cast<int32_t *>(v) = gFailedStatus;
    }
    return err;
  }
  /// how many of the next recorded clFinish calls report CL_OUT_OF_RESOURCES (after the real clFinish,
  /// which waits): a session's wait that fails (checkOneWait())
  int gFailedFinishes = 0;
  typedef int32_t (CHECKS_CLAPI *ReleaseFn)(void *);
  /// Keeps a queue busy for a while, and tells whether somebody waited for it since, with the recorded
  /// clFinish: the work enqueued after it is very likely pending when the next checks look (a slow
  /// kernel; not a user event, which would hold the queue for sure, but no OpenCL object may be
  /// released while commands wait for one, clSetUserEventStatus, and Apple's clFlush blocks)
  class Gate {
  public:
    /// before the first one: program has the kernel, and lives as long as the gates; queue is any
    static void setUp(CL::Queue &queue, void *program)
    {
      Gate::program() = program;
      // (the first launch of a kernel may include the driver's own work: not timed)
      iterations() = 1;
      bool ok = ran(queue);
      // on this device: about 50 ms
      auto time = std::chrono::steady_clock::duration::zero();
      for (iterations() = 1000; ok && iterations() < 1 << 30; iterations() *= 2) {
        const auto start = std::chrono::steady_clock::now();
        ok = ran(queue);
        time = std::chrono::steady_clock::now() - start;
        if (time > std::chrono::milliseconds(50)) {
          break;
        }
      }
      check("a slow kernel: " + std::to_string(iterations()) + " iterations, " +
              std::to_string(std::chrono::duration_cast<std::chrono::milliseconds>(time).count()) + " ms", ok);
    }
    Gate(CL::Queue &queue) : _queue(queue.native())
    {
      check("a slow kernel before the checks", slow(queue));
      std::lock_guard<std::mutex> lock(mutex());
      gates().push_back(this);
    }
    ~Gate()
    {
      std::lock_guard<std::mutex> lock(mutex());
      gates().remove(this);
    }
    Gate(const Gate &) = delete;
    Gate &operator=(const Gate &) = delete;
    /// somebody waited for the queue
    bool waitedFor() const
    {
      std::lock_guard<std::mutex> lock(mutex());
      return _waited;
    }
    /// a wait for queue starts
    static void waiting(void *queue)
    {
      std::lock_guard<std::mutex> lock(mutex());
      for (Gate *g : gates()) {
        g->_waited = g->_waited || g->_queue == queue;
      }
    }

  private:
    static bool slow(CL::Queue &queue);
    /// slow(), and its end
    static bool ran(CL::Queue &queue)
    {
      return slow(queue) && reinterpret_cast<ReleaseFn>(openCLSymbol("clFinish"))(queue.native()) == 0;
    }
    static void *&program() { static void *p = nullptr; return p; }
    static int32_t &iterations() { static int32_t n = 0; return n; }
    static std::mutex &mutex() { static std::mutex m; return m; }
    static std::list<Gate *> &gates() { static std::list<Gate *> l; return l; }
    void *const _queue;
    bool _waited = false;
  };

  int32_t CHECKS_CLAPI finish(void *q)
  {
    called("clFinish");
    Gate::waiting(q);
    const int32_t err = gRecordedFinish(q);
    if (gFailedFinishes > 0) {
      --gFailedFinishes;
      return -5;  // CL_OUT_OF_RESOURCES
    }
    return err;
  }
  int32_t CHECKS_CLAPI fillBuffer(void *q, void *m, const void *p, size_t ps, size_t o, size_t sz, uint32_t n, const void *w,
                                  void *e)
  {
    called(e ? "fill" : "fill without an event");
    return gRealFillBuffer(q, m, p, ps, o, sz, n, w, e);
  }
  int32_t CHECKS_CLAPI fillImage(void *q, void *m, const void *c, const size_t *o, const size_t *r, uint32_t n, const void *w,
                                 void *e)
  {
    called(e ? "fill" : "fill without an event");
    return gRealFillImage(q, m, c, o, r, n, w, e);
  }
  int32_t CHECKS_CLAPI writeBuffer(void *q, void *m, uint32_t b, size_t o, size_t n, const void *p, uint32_t k,
                                   const void *w, void *e)
  {
    called(b ? "write blocking" : "write");
    GPUChecks::gUpload = { p, n };
    return gRealWriteBuffer(q, m, b, o, n, p, k, w, e);
  }
  int32_t CHECKS_CLAPI writeBufferRect(void *q, void *m, uint32_t b, const size_t *bo, const size_t *ho, const size_t *r,
                                       size_t brp, size_t bsp, size_t hrp, size_t hsp, void *p, uint32_t n, const void *w,
                                       void *e)
  {
    called(b ? "write blocking" : "write");
    GPUChecks::gUpload = { p, hrp };
    return gRealWriteBufferRect(q, m, b, bo, ho, r, brp, bsp, hrp, hsp, p, n, w, e);
  }
  int32_t CHECKS_CLAPI readBufferRect(void *q, void *m, uint32_t b, const size_t *bo, const size_t *ho, const size_t *r,
                                      size_t brp, size_t bsp, size_t hrp, size_t hsp, void *p, uint32_t n, const void *w,
                                      void *e)
  {
    called(b ? "read blocking" : "read");
    GPUChecks::gReadback = { p, hrp };
    return gRealReadBufferRect(q, m, b, bo, ho, r, brp, bsp, hrp, hsp, p, n, w, e);
  }
  int32_t CHECKS_CLAPI writeImage(void *q, void *m, uint32_t b, const size_t *o, const size_t *r, size_t rp, size_t sp,
                                  void *p, uint32_t n, const void *w, void *e)
  {
    called(b ? "write blocking" : "write");
    GPUChecks::gUpload = { p, rp };
    return gRealWriteImage(q, m, b, o, r, rp, sp, p, n, w, e);
  }
  int32_t CHECKS_CLAPI readImage(void *q, void *m, uint32_t b, const size_t *o, const size_t *r, size_t rp, size_t sp,
                                 void *p, uint32_t n, const void *w, void *e)
  {
    called(b ? "read blocking" : "read");
    GPUChecks::gReadback = { p, rp };
    return gRealReadImage(q, m, b, o, r, rp, sp, p, n, w, e);
  }

  typedef int32_t (CHECKS_CLAPI *CopyBufferRectFn)(void *, void *, void *, const size_t *, const size_t *, const size_t *, size_t,
                                                   size_t, size_t, size_t, uint32_t, const void *, void *);
  typedef int32_t (CHECKS_CLAPI *CopyImageFn)(void *, void *, void *, const size_t *, const size_t *, const size_t *, uint32_t,
                                              const void *, void *);
  typedef void *(CHECKS_CLAPI *MakeBufferFn)(void *, uint64_t, size_t, void *, int32_t *);
  typedef void *(CHECKS_CLAPI *MakeImageFn)(void *, uint64_t, const void *, size_t, size_t, size_t, void *, int32_t *);
  CopyBufferRectFn gRealCopyBufferRect = nullptr;
  CopyImageFn gRealCopyImage = nullptr;
  RecordedFinishFn gRealFlush = nullptr;
  MakeBufferFn gRealMakeBuffer = nullptr;
  MakeImageFn gRealMakeImage = nullptr;
  ReleaseFn gRealReleaseMem = nullptr;
  /// the recorded device's buffers and Images made and released, and the error of the next ones
  std::atomic<int> gMade{ 0 }, gReleased{ 0 };
  int32_t gMakeError = 0;
  int32_t gFlushError = 0;  ///< the error of every recorded clFlush, if not 0
  int32_t CHECKS_CLAPI copyBufferRect(void *q, void *s, void *d, const size_t *so, const size_t *to, const size_t *r, size_t srp,
                                      size_t ssp, size_t drp, size_t dsp, uint32_t n, const void *w, void *e)
  {
    called("copy");
    return gRealCopyBufferRect(q, s, d, so, to, r, srp, ssp, drp, dsp, n, w, e);
  }
  int32_t CHECKS_CLAPI copyImage(void *q, void *s, void *d, const size_t *so, const size_t *to, const size_t *r, uint32_t n,
                                 const void *w, void *e)
  {
    called("copy");
    return gRealCopyImage(q, s, d, so, to, r, n, w, e);
  }
  int32_t CHECKS_CLAPI flush(void *q)
  {
    called("clFlush");
    return gFlushError ? gFlushError : gRealFlush(q);
  }
  void *CHECKS_CLAPI makeBuffer(void *c, uint64_t f, size_t n, void *h, int32_t *e)
  {
    if (gMakeError) {
      *e = gMakeError;
      return nullptr;
    }
    ++gMade;
    return gRealMakeBuffer(c, f, n, h, e);
  }
  void *CHECKS_CLAPI makeImage(void *c, uint64_t f, const void *m, size_t w, size_t h, size_t p, void *d, int32_t *e)
  {
    if (gMakeError) {
      *e = gMakeError;
      return nullptr;
    }
    ++gMade;
    return gRealMakeImage(c, f, m, w, h, p, d, e);
  }
  int32_t CHECKS_CLAPI releaseMem(void *m)
  {
    ++gReleased;
    return gRealReleaseMem(m);
  }

  /// device's device again, with its copy functions recorded; nullptr if it can't be made
  std::unique_ptr<CL::Device> recordingDevice(const CL::Device &device, const CL::Hooks &hooks, bool hideFills = false)
  {
    gHideFills = hideFills;  // (read by getProcAddress while the device is made)
    CL::Hooks recording = hooks;
    recording.getProcAddress = [](const char *name) -> void * {
      void *real = openCLSymbol(name);
      if (!real) {
        return nullptr;
      }
      if (std::strcmp(name, "clEnqueueWriteBuffer") == 0) {
        gRealWriteBuffer = reinterpret_cast<BufferCopyFn>(real);
        return reinterpret_cast<void *>(&writeBuffer);
      }
      if (std::strcmp(name, "clEnqueueWriteBufferRect") == 0) {
        gRealWriteBufferRect = reinterpret_cast<BufferRectFn>(real);
        return reinterpret_cast<void *>(&writeBufferRect);
      }
      if (std::strcmp(name, "clEnqueueReadBufferRect") == 0) {
        gRealReadBufferRect = reinterpret_cast<BufferRectFn>(real);
        return reinterpret_cast<void *>(&readBufferRect);
      }
      if (std::strcmp(name, "clEnqueueWriteImage") == 0) {
        gRealWriteImage = reinterpret_cast<ImageCopyFn>(real);
        return reinterpret_cast<void *>(&writeImage);
      }
      if (std::strcmp(name, "clEnqueueReadImage") == 0) {
        gRealReadImage = reinterpret_cast<ImageCopyFn>(real);
        return reinterpret_cast<void *>(&readImage);
      }
      if (std::strcmp(name, "clEnqueueCopyBufferRect") == 0) {
        gRealCopyBufferRect = reinterpret_cast<CopyBufferRectFn>(real);
        return reinterpret_cast<void *>(&copyBufferRect);
      }
      if (std::strcmp(name, "clEnqueueCopyImage") == 0) {
        gRealCopyImage = reinterpret_cast<CopyImageFn>(real);
        return reinterpret_cast<void *>(&copyImage);
      }
      if (std::strcmp(name, "clFlush") == 0) {
        gRealFlush = reinterpret_cast<RecordedFinishFn>(real);
        return reinterpret_cast<void *>(&flush);
      }
      if (std::strcmp(name, "clCreateBuffer") == 0) {
        gRealMakeBuffer = reinterpret_cast<MakeBufferFn>(real);
        return reinterpret_cast<void *>(&makeBuffer);
      }
      if (std::strcmp(name, "clCreateImage2D") == 0) {
        gRealMakeImage = reinterpret_cast<MakeImageFn>(real);
        return reinterpret_cast<void *>(&makeImage);
      }
      if (std::strcmp(name, "clReleaseMemObject") == 0) {
        gRealReleaseMem = reinterpret_cast<ReleaseFn>(real);
        return reinterpret_cast<void *>(&releaseMem);
      }
      if (std::strcmp(name, "clFinish") == 0) {
        gRecordedFinish = reinterpret_cast<RecordedFinishFn>(real);
        return reinterpret_cast<void *>(&finish);
      }
      if (std::strcmp(name, "clGetEventInfo") == 0) {
        gRealGetEventInfo = reinterpret_cast<EventInfoFn>(real);
        return reinterpret_cast<void *>(&getEventInfo);
      }
      if (gHideFills && (std::strcmp(name, "clEnqueueFillBuffer") == 0 || std::strcmp(name, "clEnqueueFillImage") == 0)) {
        return nullptr;
      }
      if (std::strcmp(name, "clEnqueueFillBuffer") == 0) {
        gRealFillBuffer = reinterpret_cast<FillBufferFn>(real);
        return reinterpret_cast<void *>(&fillBuffer);
      }
      if (std::strcmp(name, "clEnqueueFillImage") == 0) {
        gRealFillImage = reinterpret_cast<FillImageFn>(real);
        return reinterpret_cast<void *>(&fillImage);
      }
      return real;
    };
    std::unique_ptr<CL::Device> made = CL::createDevice(recording, device.info().platform, device.info().device);
    gHideFills = false;
    return made;
  }

  /// One wait per session, on device (whose calls are recorded, gCLCalls): setOutput() clears the output
  /// (clEnqueueFillBuffer or clEnqueueFillImage, with an output event: Apple's OpenCL ignores the pattern of
  /// a clEnqueueFillBuffer enqueued without one), not uploaded; getImage() uploads an input without blocking;
  /// readOutput() is one clFinish, then a blocking read; the session's end, one more clFinish. The input's
  /// host image is kept until that clFinish: a TestImage released by its host right after getImage() (as
  /// hostDemo does) is gone only after it. The pixels come back.
  void checkOneWait(CL::Device &device, ImageEffect::Instance &instance, ImageEffect::ClipInstance &clip,
                    ImageEffect::ClipInstance &source, CL::RenderMode mode, bool fills)
  {
    struct Watched : TestImage {
      Watched(ImageEffect::ClipInstance &c, bool &gone)
        : TestImage(c, kOfxBitDepthFloat, kOfxImageComponentRGBA, { -3, 5, 14, 12 }, 0), _gone(gone) {}
      ~Watched() override
      {
        _gone = true;
        called("released");
      }
      bool &_gone;
    };
    const OfxRectI bounds = { -3, 5, 14, 12 };
    TestImage image(clip, kOfxBitDepthFloat, kOfxImageComponentRGBA, bounds, 0);
    bool gone = false, keptUntilWait = false, ok = false;
    std::vector<char> before;
    std::vector<std::string> beforeReadback, readback;
    gCLCalls.clear();
    {
      CLSession f(device, instance, mode);
      ImageEffect::Image *out = f.session.setOutput(clip, image, bounds);
      Watched *input = new Watched(source, gone);
      before = input->pixels();
      ImageEffect::Image *in = out ? f.session.getImage(source, input) : nullptr;
      input->releaseReference();  // (as the host does)
      keptUntilWait = in && !gone;
      beforeReadback = gCLCalls;
      gCLCalls.clear();
      ok = in && CLSession::deviceCopy(f, *in, *out);
      gCLCalls.clear();
      if (in) {
        in->releaseReference();
      }
      ok = ok && f.session.readOutput() && image.pixels() == before;
      readback = gCLCalls;
      keptUntilWait = keptUntilWait && gone;  // (released after readOutput()'s clFinish)
      gCLCalls.clear();
    }
    const std::string what = std::string(modeName(mode)) + (fills ? "" : " (zeros uploaded)") + ": ";
    auto join = [](const std::vector<std::string> &v) {
      std::string t;
      for (const std::string &x : v) {
        t += (t.empty() ? "" : ", ") + x;
      }
      return t;
    };
    check(what + "setOutput() " +
            (fills ? "clears the output (a fill with an output event, no write)" : "uploads zeros to the output, without blocking") +
          ", getImage() uploads without blocking (" + join(beforeReadback) + ")",
          beforeReadback == std::vector<std::string>{ fills ? "fill" : "write", "write" });
    check(what + "readOutput(): one clFinish, the input's host image released, then a blocking read, the input's "
          "pixels (" + join(readback) + ")",
          ok && readback == std::vector<std::string>{ "clFinish", "released", "read blocking" });
    check(what + "the end of the session: one clFinish, and its queue's (" + join(gCLCalls) + ")",
          gCLCalls == std::vector<std::string>{ "clFinish", "clFinish" });
    check(what + "the input's host image kept after its host released it, until readOutput()'s clFinish", keptUntilWait);
    // an error path: a session that ends without readOutput() waits (clFinish) before it releases the host image
    gone = false;
    gCLCalls.clear();
    bool keptToEnd = false;
    {
      CLSession f(device, instance, mode);
      Watched *input = new Watched(source, gone);
      ImageEffect::Image *in = f.session.getImage(source, input);
      input->releaseReference();
      if (in) {
        in->releaseReference();
      }
      keptToEnd = in && !gone;
    }
    check(what + "a session that ends without readOutput(): clFinish, then the host image released (" + join(gCLCalls) +
          ")", keptToEnd && gone && gCLCalls == std::vector<std::string>{ "write", "clFinish", "released", "clFinish" });
    // the same session whose wait fails (its clFinish reports an error): the pending upload's host image is
    // kept, since the write may still read it, until a later wait works, here the Queue's last one
    gone = false;
    gCLCalls.clear();
    bool keptByFailure = false;
    const auto upload = [&](CLSession &f) {
      Watched *input = new Watched(source, gone);
      if (ImageEffect::Image *in = f.session.getImage(source, input)) {
        in->releaseReference();
      }
      input->releaseReference();
      keptByFailure = !gone;
    };
    {
      CLSession f(device, instance, mode);
      upload(f);
      gFailedFinishes = 1;
    }
    gFailedFinishes = 0;
    check(what + "a session whose wait fails: the pending upload's host image released by the Queue's last wait only (" +
          join(gCLCalls) + "); the device checked with a small write on a new queue, and still usable",
          keptByFailure && gone && device.usable() &&
          gCLCalls == std::vector<std::string>{ "write", "clFinish", "write", "clFinish", "clFinish", "released" });
    // both fail: leaked, not released
    gone = false;
    gCLCalls.clear();
    ImageEffect::Image *leaked = nullptr;
    {
      CL::Queue queue(device);
      {
        CL::RenderSession session(instance, queue, mode);
        leaked = new Watched(source, gone);
        if (ImageEffect::Image *in = session.getImage(source, leaked)) {
          in->releaseReference();
          leaked->releaseReference();
        }
      }  // (waits, and releases it)
      gone = false;
      {
        CL::RenderSession session(instance, queue, mode);
        TestImage o(clip, kOfxBitDepthFloat, kOfxImageComponentRGBA, bounds, 0);
        session.setOutput(clip, o, bounds);
        leaked = new Watched(source, gone);
        if (ImageEffect::Image *in = session.getImage(source, leaked)) {
          in->releaseReference();
        }
        leaked->releaseReference();
        session.keepOutput();  // (so that only the Queue's end waits)
      }
      gFailedFinishes = 1;
    }
    gFailedFinishes = 0;
    check(what + "a Queue whose last wait fails: the host image of an upload leaked, not released", !gone && device.usable());
    if (!gone) {
      leaked->releaseReference();  // (the checks' own clean-up of what was leaked)
    }
    // an upload that fails when it runs (its event's CL_EVENT_COMMAND_EXECUTION_STATUS negative: clFinish
    // doesn't report it): readOutput() fails the render
    gCLCalls.clear();
    bool failedRender = false;
    {
      CLSession f(device, instance, mode);
      TestImage in(source, kOfxBitDepthFloat, kOfxImageComponentRGBA, bounds, 0);
      ImageEffect::Image *out = f.session.setOutput(clip, image, bounds);
      ImageEffect::Image *dev = out ? f.session.getImage(source, &in) : nullptr;
      if (dev) {
        dev->releaseReference();
      }
      gFailedStatus = -5;  // CL_OUT_OF_RESOURCES
      failedRender = out && dev && !f.session.readOutput() && f.session.failed();
      gFailedStatus = 0;
    }
    check(what + "an upload whose event reports CL_OUT_OF_RESOURCES: readOutput() fails, failed()", failedRender);
  }

  /// the copies to OpenCL buffers and images and back (GPUChecks::checkCopies()): OpenCL Images
  /// are RGBA only (CL_RGBA), with kOfxImageEffectPropOpenCLImage set and rowBytes 0; buffers
  /// have it NULL, and packed rowBytes; the copies read and write the host image's rows in place
  /// unless its rowBytes are negative or, for Images, a row doesn't start at a multiple of the
  /// pixel size (GPUChecks::checkHostRows(), on device again with its copy functions recorded); a
  /// session in RenderMode::CPU copies nothing
  /// #370 (part 2 of #361).
  /// With hooks.floatOutputClearBits set (clearBits), the device again with it: the float outputs
  /// read back with those bits before the plug-in writes them, filled on the device or uploaded
  /// (without clEnqueueFill*), the other depths 0.
  void checkCopies(CL::Device &device, const CL::Hooks &hooks, ImageEffect::Instance &instance,
                   ImageEffect::ClipInstance &clip, std::uint32_t clearBits = 0)
  {
    std::unique_ptr<CL::Device> cleared;
    CL::Hooks clearHooks = hooks;
    if (clearBits != 0) {
      clearHooks.floatOutputClearBits = clearBits;
      cleared = CL::createDevice(clearHooks, device.info().platform, device.info().device);
      check("the device again, with Hooks::floatOutputClearBits " + GPUChecks::hexBits(clearBits), cleared != nullptr);
      if (!cleared) {
        return;
      }
    }
    CL::Device &d = cleared ? *cleared : device;
    const std::string bitsWord = clearBits ? " (float outputs cleared to " + GPUChecks::hexBits(clearBits) + ")" : "";
    std::unique_ptr<CL::Device> recording = clearBits ? nullptr : recordingDevice(device, hooks);
    if (!clearBits) {
      check("the device again, with its copy functions recorded", recording != nullptr);
    }
    for (CL::RenderMode mode : { CL::RenderMode::Buffers, CL::RenderMode::Images }) {
      if (mode == CL::RenderMode::Images && !device.info().imageSupport) {
        skip("OpenCL Images: the device has no image support (CL_DEVICE_IMAGE_SUPPORT)");
        continue;
      }
      const bool images = mode == CL::RenderMode::Images;
      GPUChecks::CopyChecks<CLSession> c;
      c.prefix = std::string(modeName(mode)) + " ";
      c.suffix = bitsWord;
      c.floatClearBits = clearBits;
      c.make = [&] { return std::make_unique<CLSession>(d, instance, mode); };
      c.copiedWhat = std::string("with kOfxImageEffectPropOpenCLImage ") + (images ? "set" : "NULL") + " and rowBytes " +
        (images ? "0" : "packed");
      c.copied = [images](ImageEffect::Image &out, const TestImage &image) {
        return (out.getPointerProperty(kOfxImageEffectPropOpenCLImage) != nullptr) == images &&
          out.getIntProperty(kOfxImagePropRowBytes) == (images ? 0 : image.packed);
      };
      if (images) {
        c.refuses = [](const char *components) { return std::strcmp(components, kOfxImageComponentRGBA) != 0; };
        c.refusedWhat = "not an OpenCL Image, failed()";
      }
      c.deviceCopy = &CLSession::deviceCopy;
      ImageEffect::ClipInstance &source = *instance.getClip(kOfxImageEffectSimpleSourceClipName);
      GPUChecks::checkCopies(c, clip, source);
      if (recording) {
        c.make = [&] { return std::make_unique<CLSession>(*recording, instance, mode); };
        c.stagingStats = [&recording] { return recording->stagingPoolStats(); };
        c.pixelAligned = images;
        GPUChecks::checkHostRows(c, clip, source);
        checkOneWait(*recording, instance, clip, source, mode, /*fills=*/true);
      }
      // a library without clEnqueueFillBuffer and clEnqueueFillImage (OpenCL 1.1): the output uploaded
      // instead, its pixels right
      std::unique_ptr<CL::Device> noFill = recordingDevice(device, clearHooks, /*hideFills=*/true);
      check(c.prefix + "the device again, without clEnqueueFill*" + bitsWord, noFill != nullptr);
      if (noFill) {
        c.make = [&] { return std::make_unique<CLSession>(*noFill, instance, mode); };
        c.prefix = std::string(modeName(mode)) + " without clEnqueueFill*: ";
        c.uploadsClear = true;
        GPUChecks::checkCopies(c, clip, source);
        if (!clearBits) {
          checkOneWait(*noFill, instance, clip, source, mode, false);
        }
      }
    }
    if (clearBits) {
      return;
    }
    {
      CL::Queue queue(device);
      CL::RenderSession session(instance, queue, CL::RenderMode::CPU);
      TestImage image(clip, kOfxBitDepthFloat, kOfxImageComponentRGBA, { -3, 5, 14, 12 }, 0);
      check("a session in RenderMode::CPU: not ok(), copies nothing", !session.ok() && !session.getImage(clip, &image));
    }
  }

  ////////////////////////////////////////////////////////////////////////////////
  // renders

  /// a render of instance (GPUGain with scale 0.5, GPUChecks::renderGPUGain()) with source input, in
  /// mode (with OpenCL in a RenderSession on device, if Buffers or Images)
  RenderResult render(CLTestInstance &instance, CL::Device &device, CL::RenderMode mode, const std::string &input,
                      bool halfWindow = false)
  {
    instance.args.clear();
    return GPUChecks::renderGPUGain(instance, input, halfWindow,
                                    [&](MyHost::MyClipInstance &output, ImageEffect::Image &outputImage, const OfxRectI &window,
                                        const std::function<OfxStatus()> &actions, RenderResult &result) {
      if (mode != CL::RenderMode::Buffers && mode != CL::RenderMode::Images) {
        GPUChecks::runOnCPU(output, outputImage, window, actions, result);
        return;
      }
      CL::Queue queue(device);
      CL::RenderSession session(instance, queue, mode);
      GPUChecks::runInSession(session, instance.session, instance, output, outputImage, window, actions, result,
                              &CL::gpuFailed, &CL::cpuRetryAllowed);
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
    }
    return v;
  }

  ////////////////////////////////////////////////////////////////////////////////
  // the OpenCL program suite

  typedef void *(CHECKS_CLAPI *CreateKernelFn)(void *, const char *, int32_t *);
  typedef int32_t (CHECKS_CLAPI *SetKernelArgFn)(void *, uint32_t, size_t, const void *);
  typedef int32_t (CHECKS_CLAPI *EnqueueNDRangeKernelFn)(void *, void *, uint32_t, const size_t *, const size_t *,
                                                         const size_t *, uint32_t, const void *, void *);
  typedef void *(CHECKS_CLAPI *CreateBufferFn)(void *, uint64_t, size_t, void *, int32_t *);
  typedef int32_t (CHECKS_CLAPI *EnqueueReadBufferFn)(void *, void *, uint32_t, size_t, size_t, void *, uint32_t,
                                                      const void *, void *);

  /// the test kernel: out[i] = v * OFXH_GAIN, a macro of the host's build options
  const char kFillSource[] =
    "__kernel void fill(__global float *out, float v) { out[get_global_id(0)] = v * OFXH_GAIN; }\n";

  /// runs kernel "fill" of program on queue (of device) over 4 items with v, and releases program:
  /// out[3], NaN if something failed
  float runFill(CL::Device &device, void *queue, void *program, float v)
  {
    const CreateKernelFn createKernel = reinterpret_cast<CreateKernelFn>(openCLSymbol("clCreateKernel"));
    const SetKernelArgFn setArg = reinterpret_cast<SetKernelArgFn>(openCLSymbol("clSetKernelArg"));
    const EnqueueNDRangeKernelFn enqueue = reinterpret_cast<EnqueueNDRangeKernelFn>(openCLSymbol("clEnqueueNDRangeKernel"));
    const CreateBufferFn createBuffer = reinterpret_cast<CreateBufferFn>(openCLSymbol("clCreateBuffer"));
    const EnqueueReadBufferFn readBuffer = reinterpret_cast<EnqueueReadBufferFn>(openCLSymbol("clEnqueueReadBuffer"));
    const ReleaseFn releaseKernel = reinterpret_cast<ReleaseFn>(openCLSymbol("clReleaseKernel"));
    const ReleaseFn releaseMem = reinterpret_cast<ReleaseFn>(openCLSymbol("clReleaseMemObject"));
    const ReleaseFn releaseProgram = reinterpret_cast<ReleaseFn>(openCLSymbol("clReleaseProgram"));
    if (!createKernel || !setArg || !enqueue || !createBuffer || !readBuffer || !releaseKernel || !releaseMem ||
        !releaseProgram || !program || !queue) {
      return NAN;
    }
    float out[4] = { NAN, NAN, NAN, NAN };
    int32_t err = 0;
    void *kernel = createKernel(program, "fill", &err);
    void *buffer = createBuffer(device.nativeContext(), 1 /* CL_MEM_READ_WRITE */, sizeof(out), nullptr, &err);
    if (kernel && buffer && setArg(kernel, 0, sizeof(buffer), &buffer) == 0 && setArg(kernel, 1, sizeof(v), &v) == 0) {
      const size_t global = 4;
      if (enqueue(queue, kernel, 1, nullptr, &global, nullptr, 0, nullptr, nullptr) == 0) {
        readBuffer(queue, buffer, 1 /* blocking */, 0, sizeof(out), out, 0, nullptr, nullptr);
      }
    }
    if (buffer) {
      releaseMem(buffer);
    }
    if (kernel) {
      releaseKernel(kernel);
    }
    releaseProgram(program);
    return out[3];
  }

  /// OfxOpenCLProgramSuiteV1 through hostDemo's host (setOpenCLProgramCompiler()) and
  /// Device::compileProgram(): the context of the render's queue, the host's build options, the
  /// binary cache (in memory, in a directory, keyed on the source, options and environment), and
  /// fOptional
  /// #387.
  void checkPrograms(CLTestHost &host, ImageEffect::Instance &instance, const CL::Hooks &baseHooks)
  {
    typedef ImageEffect::GPURenderScope Scope;
    check("no compiler: no OpenCL program suite", host.fetchSuite(kOfxOpenCLProgramSuite, 1) == nullptr);
    std::error_code ec;
    const std::filesystem::path dir = std::filesystem::temp_directory_path(ec) /
      ("openclRenderChecks-" + std::to_string(std::chrono::steady_clock::now().time_since_epoch().count()));
    std::filesystem::create_directories(dir, ec);
    // private to the user, whatever the umask (Hooks::programCacheDirectory)
    std::filesystem::permissions(dir, std::filesystem::perms::owner_all, std::filesystem::perm_options::replace, ec);
    check("a cache directory " + dir.string(), !ec);
    CL::Hooks hooks = baseHooks;
    // "The host can add flags (such as -cl-denorms-are-zero) to the build call"
    hooks.buildOptions = "-cl-denorms-are-zero -DOFXH_GAIN=3";
    hooks.programCacheDirectory = dir.string();
    std::unique_ptr<CL::Device> device = CL::createDevice(hooks);
    check("a device with build options and a cache directory", device != nullptr);
    if (!device) {
      return;
    }
    CL::Device *dev = device.get();
    host.setOpenCLProgramCompiler([&dev](const char *source, int fOptional, void *result) {
      return dev->compileProgram(CL::currentQueue(), source, fOptional, result);
    });
    const OfxOpenCLProgramSuiteV1 *suite = static_cast<const OfxOpenCLProgramSuiteV1 *>(host.fetchSuite(kOfxOpenCLProgramSuite, 1));
    check("the OpenCL program suite", suite && suite->compileProgram);
    if (!suite || !suite->compileProgram) {
      return;
    }
    int notNull = 0;
    void *program = &notNull;
    check("compileProgram outside an OpenCL render, fOptional 1: kOfxStatReplyDefault (\"host may skip compiling on "
          "this call\"), no program", suite->compileProgram(kFillSource, 1, &program) == kOfxStatReplyDefault && !program);
    program = &notNull;
    check("compileProgram outside an OpenCL render, fOptional 0: kOfxStatFailed (no context to build for), no program",
          suite->compileProgram(kFillSource, 0, &program) == kOfxStatFailed && !program);
    check("compileProgram(NULL source): kOfxStatErrBadHandle", suite->compileProgram(nullptr, 0, &program) == kOfxStatErrBadHandle);
    {
      CL::Queue queue(*dev);
      Scope scope(instance, Scope::API::OpenCL, queue.native());
      OfxStatus st = suite->compileProgram(kFillSource, 0, &program);
      check("compileProgram in an OpenCL render: kOfxStatOK, built from the source with the host's options (3 v)",
            st == kOfxStatOK && runFill(*dev, queue.native(), program, 2.f) == 6.f && dev->programCacheStats().builds == 1);
      st = suite->compileProgram(kFillSource, 0, &program);
      check("the same source again: the binary kept in memory",
            st == kOfxStatOK && runFill(*dev, queue.native(), program, 2.f) == 6.f &&
            dev->programCacheStats().builds == 1 && dev->programCacheStats().memoryHits == 1);
      st = suite->compileProgram(kFillSource, 1, &program);
      check("fOptional 1 in a render: compiled", st == kOfxStatOK && runFill(*dev, queue.native(), program, 1.f) == 3.f);
      const std::string changed = std::string(kFillSource) + "// changed\n";
      st = suite->compileProgram(changed.c_str(), 0, &program);
      check("a changed source: built again (\"if the source of the program [...] changes, the host must recompile\")",
            st == kOfxStatOK && runFill(*dev, queue.native(), program, 2.f) == 6.f && dev->programCacheStats().builds == 2);
      program = &notNull;
      st = suite->compileProgram("__kernel void broken(", 0, &program);
      check("a source that doesn't build: kOfxStatFailed, no program", st == kOfxStatFailed && !program);

      // the plug-in's threads (multi-thread suite): the scope is per thread, the host passes it on
      OfxStatus other = kOfxStatOK, passed = kOfxStatFailed;
      void *otherProgram = &notNull, *passedProgram = nullptr;
      std::thread([&] { other = suite->compileProgram(kFillSource, 1, &otherProgram); }).join();
      check("another thread without the render's scope, fOptional 1: kOfxStatReplyDefault", other == kOfxStatReplyDefault && !otherProgram);
      const Scope *s = Scope::current();
      check("GPURenderScope::current(): the render's scope", s == &scope && &s->effect() == &instance);
      std::thread([&] {
        Scope passedOn(s->effect(), s->api(), s->queue());
        passed = suite->compileProgram(kFillSource, 0, &passedProgram);
      }).join();
      check("another thread with the render's scope passed on: kOfxStatOK",
            passed == kOfxStatOK && runFill(*dev, queue.native(), passedProgram, 2.f) == 6.f);

      // the program is built for the context of the render's queue: a queue of another context
      std::unique_ptr<CL::Device> otherDevice = CL::createDevice(baseHooks);
      if (otherDevice) {
        CL::Queue otherQueue(*otherDevice);
        Scope inner(instance, Scope::API::OpenCL, otherQueue.native());
        program = &notNull;
        check("a render on a queue of another context: kOfxStatFailed (not this device's context)",
              suite->compileProgram(kFillSource, 0, &program) == kOfxStatFailed && !program);
      }
    }
    // the binaries in the directory: another device (another context) with the same environment
    {
      std::unique_ptr<CL::Device> again = CL::createDevice(hooks);
      dev = again.get();
      CL::Queue queue(*dev);
      Scope scope(instance, Scope::API::OpenCL, queue.native());
      const OfxStatus st = suite->compileProgram(kFillSource, 0, &program);
      check("a new device, the same directory: built from the cached binary",
            st == kOfxStatOK && runFill(*dev, queue.native(), program, 2.f) == 6.f &&
            dev->programCacheStats().fileHits == 1 && dev->programCacheStats().builds == 0);
    }
    // the options are in the key
    {
      CL::Hooks five = hooks;
      five.buildOptions = "-DOFXH_GAIN=5";
      std::unique_ptr<CL::Device> optioned = CL::createDevice(five);
      dev = optioned.get();
      CL::Queue queue(*dev);
      Scope scope(instance, Scope::API::OpenCL, queue.native());
      const OfxStatus st = suite->compileProgram(kFillSource, 0, &program);
      check("other build options: built again with them (5 v)",
            st == kOfxStatOK && runFill(*dev, queue.native(), program, 2.f) == 10.f && dev->programCacheStats().builds == 1 &&
            dev->programCacheStats().fileHits == 0);
    }
#if !defined(_WIN32)
    // the files are the user's only (mode 0600)
    {
      bool private600 = false;
      for (const auto &entry : std::filesystem::directory_iterator(dir, ec)) {
        const auto perms = std::filesystem::status(entry.path(), ec).permissions();
        private600 = perms == (std::filesystem::perms::owner_read | std::filesystem::perms::owner_write);
        if (!private600) {
          break;
        }
      }
      check("the cache files have mode 0600", private600);
    }
#endif
    // damaged cache files: ignored, built again. Never given to the driver: a binary cut inside, or
    // with a changed byte (a torn write), may crash a driver rather than give CL_INVALID_BINARY
    // each cache file as written, restored before each damage
    std::map<std::filesystem::path, std::vector<char>> originals;
    for (const auto &entry : std::filesystem::directory_iterator(dir, ec)) {
      if (entry.path().extension() == ".clbin") {
        std::vector<char> &bytes = originals[entry.path()];
        if (FILE *fp = std::fopen(entry.path().string().c_str(), "rb")) {
          int ch = 0;
          while ((ch = std::fgetc(fp)) != EOF) {
            bytes.push_back(static_cast<char>(ch));
          }
          std::fclose(fp);
        }
      }
    }
    check("the cache files (3 sources and options)", originals.size() == 3);
    struct Damage { const char *what; std::function<void(const std::filesystem::path &, size_t)> apply; };
    const Damage damages[] = {
      { "a cache file cut inside its header", [](const std::filesystem::path &f, size_t) {
          std::error_code e;
          std::filesystem::resize_file(f, 10, e);
        } },
      { "a cache file cut inside its binary", [](const std::filesystem::path &f, size_t size) {
          std::error_code e;
          std::filesystem::resize_file(f, size - 16, e);
        } },
      { "a cache file with a changed byte in its binary", [](const std::filesystem::path &f, size_t size) {
          if (FILE *fp = std::fopen(f.string().c_str(), "r+b")) {
            std::fseek(fp, static_cast<long>(size - 1), SEEK_SET);
            const int ch = std::fgetc(fp);
            std::fseek(fp, static_cast<long>(size - 1), SEEK_SET);
            std::fputc(ch ^ 0x5A, fp);
            std::fclose(fp);
          }
        } },
    };
    for (const Damage &d : damages) {
      for (const auto &o : originals) {
        if (FILE *fp = std::fopen(o.first.string().c_str(), "wb")) {
          std::fwrite(o.second.data(), 1, o.second.size(), fp);
          std::fclose(fp);
        }
        d.apply(o.first, o.second.size());
      }
      // the damage is caught before the driver: no binary the driver refused (a driver may also
      // crash on one, or accept it)
      CL::Hooks damageHooks = hooks;
      bool refused = false;
      damageHooks.log = [&refused, log = hooks.log](OFX::Host::LogLevel level, const std::string &message) {
        refused = refused || message.find("a cached binary was refused") != std::string::npos;
        if (log) {
          log(level, message);
        }
      };
      std::unique_ptr<CL::Device> fresh = CL::createDevice(damageHooks);
      dev = fresh.get();
      CL::Queue queue(*dev);
      Scope scope(instance, Scope::API::OpenCL, queue.native());
      const OfxStatus st = suite->compileProgram(kFillSource, 0, &program);
      check(std::string(d.what) + ": ignored before the driver sees it, built from the source",
            st == kOfxStatOK && runFill(*dev, queue.native(), program, 2.f) == 6.f && !refused &&
            dev->programCacheStats().builds == 1 && dev->programCacheStats().fileHits == 0);
    }
#if !defined(_WIN32)
    // a directory other users can write to: not used ("a binary can carry native code")
    {
      const std::filesystem::path shared = dir / "shared";
      std::filesystem::create_directories(shared, ec);
      std::filesystem::permissions(shared, std::filesystem::perms::owner_all | std::filesystem::perms::group_all,
                                   std::filesystem::perm_options::replace, ec);
      CL::Hooks sharedHooks = hooks;
      sharedHooks.programCacheDirectory = shared.string();
      bool warned = false;
      const auto log = hooks.log;
      sharedHooks.log = [&warned, log](OFX::Host::LogLevel level, const std::string &message) {
        warned = warned || (level == OFX::Host::LogLevel::Warning && message.find("writable by other users") != std::string::npos);
        if (log) {
          log(level, message);
        }
      };
      std::unique_ptr<CL::Device> unsafe = CL::createDevice(sharedHooks);
      dev = unsafe.get();
      CL::Queue queue(*dev);
      Scope scope(instance, Scope::API::OpenCL, queue.native());
      const OfxStatus first = suite->compileProgram(kFillSource, 0, &program);
      const bool ran = first == kOfxStatOK && runFill(*dev, queue.native(), program, 2.f) == 6.f;
      check("a group-writable cache directory: a Warning, the memory cache only (nothing written there)",
            ran && warned && std::filesystem::is_empty(shared, ec));
    }
    // a symbolic link to a private directory: refused (it could be repointed after the check),
    // also written "link/" or "link/." (lstat() would follow the link then)
    {
      const std::filesystem::path target = dir / "target", link = dir / "link";
      std::filesystem::create_directories(target, ec);
      std::filesystem::permissions(target, std::filesystem::perms::owner_all, std::filesystem::perm_options::replace, ec);
      std::filesystem::create_directory_symlink(target, link, ec);
      check("a symbolic link to a private directory", !ec);
      for (const char *suffix : { "", "/", "//", "/." }) {
        CL::Hooks linkHooks = hooks;
        linkHooks.programCacheDirectory = link.string() + suffix;
        bool warned = false;
        linkHooks.log = [&warned, log = hooks.log](OFX::Host::LogLevel level, const std::string &message) {
          warned = warned || (level == OFX::Host::LogLevel::Warning && message.find("program cache directory") != std::string::npos);
          if (log) {
            log(level, message);
          }
        };
        std::unique_ptr<CL::Device> linked = CL::createDevice(linkHooks);
        dev = linked.get();
        CL::Queue queue(*dev);
        Scope scope(instance, Scope::API::OpenCL, queue.native());
        const OfxStatus first = suite->compileProgram(kFillSource, 0, &program);
        const bool ran = first == kOfxStatOK && runFill(*dev, queue.native(), program, 2.f) == 6.f;
        check(std::string("a cache directory \"link") + suffix + "\" (a symbolic link): a Warning, the memory cache only "
              "(nothing written there)", ran && warned && std::filesystem::is_empty(target, ec));
      }
      // the same directory, without the link and with a trailing "/": used
      CL::Hooks slashHooks = hooks;
      slashHooks.programCacheDirectory = target.string() + "/";
      std::unique_ptr<CL::Device> direct = CL::createDevice(slashHooks);
      dev = direct.get();
      CL::Queue queue(*dev);
      Scope scope(instance, Scope::API::OpenCL, queue.native());
      const OfxStatus st = suite->compileProgram(kFillSource, 0, &program);
      check("a private cache directory written with a trailing \"/\": used",
            st == kOfxStatOK && runFill(*dev, queue.native(), program, 2.f) == 6.f && !std::filesystem::is_empty(target, ec));
    }
#endif
    dev = nullptr;
    host.setOpenCLProgramCompiler(MyHost::Host::OpenCLProgramCompiler());
    check("the compiler removed: no OpenCL program suite", host.fetchSuite(kOfxOpenCLProgramSuite, 1) == nullptr);
    std::filesystem::remove_all(dir, ec);
  }

  void checkChains(CLTestInstance &instance, CL::Device &device, const CL::Hooks &hooks);

  /// #370.
  void checkRenders(CLTestHost &host, CL::Device &device, const CL::Hooks &hooks)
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
    std::unique_ptr<CLTestInstance> instance(dynamic_cast<CLTestInstance *>(plugin->createInstance(kOfxImageEffectContextFilter, NULL)));
    check("createInstance", instance != nullptr);
    if (!instance) {
      return;
    }
    const OfxStatus created = instance->createInstanceAction();
    check("createInstanceAction", created == kOfxStatOK || created == kOfxStatReplyDefault);
    // (with any build of the plug-in: only its instance is needed)
    checkPrograms(host, *instance, hooks);
    Property::Set &props = instance->getProps();
    if (props.getStringProperty(kOfxImageEffectPropOpenCLRenderSupported) != "true" ||
        props.getStringProperty(kOfxImageEffectPropOpenCLSupported) != "true") {
      skip(std::string(pluginId) + " was built without OpenCL (OFX_SUPPORTS_OPENCLRENDER): the render checks");
      instance->destroyInstanceAction();
      return;
    }

    // chooseRenderMode() (GPUGain: Buffers and Images "true", the CPU "true"): Buffers by default,
    // Images if preferred, what the plug-in and the host both have, else the CPU, or None if the
    // plug-in can't render on the CPU either
    const char *const buffers = kOfxImageEffectPropOpenCLRenderSupported, *const clImages = kOfxImageEffectPropOpenCLSupported;
    const char *const cpu = kOfxImageEffectPropCPURenderSupported;
    CLTestInstance &in = *instance;
    GPUChecks::checkRules({
      { "chooseRenderMode(Buffers and Images) = Buffers", {},
        [&] { return CL::chooseRenderMode(in, true, true) == CL::RenderMode::Buffers; } },
      { "chooseRenderMode(Buffers and Images, preferImages) = Images", {},
        [&] { return CL::chooseRenderMode(in, true, true, true) == CL::RenderMode::Images; } },
      { "chooseRenderMode(Images only) = Images", {},
        [&] { return CL::chooseRenderMode(in, false, true) == CL::RenderMode::Images; } },
      { "chooseRenderMode(no OpenCL) = CPU", {},
        [&] { return CL::chooseRenderMode(in, false, false) == CL::RenderMode::CPU; } },
      // no CPU render: OpenCL when the host can, else nothing (no CPU fallback, #376)
      { "chooseRenderMode(plug-in Buffers only, kOfxImageEffectPropCPURenderSupported \"false\") = Buffers",
        { { &props, clImages, "false" }, { &props, cpu, "false" } },
        [&] { return CL::chooseRenderMode(in, true, false) == CL::RenderMode::Buffers; } },
      { "the same without OpenCL = None (no CPU fallback)", { { &props, clImages, "false" }, { &props, cpu, "false" } },
        [&] { return CL::chooseRenderMode(in, false, false) == CL::RenderMode::None; } },
      { "chooseRenderMode(plug-in Buffers only, preferImages) = Buffers", { { &props, clImages, "false" } },
        [&] { return CL::chooseRenderMode(in, true, true, true) == CL::RenderMode::Buffers; } },
      { "chooseRenderMode(plug-in Buffers only, host Images only) = CPU", { { &props, clImages, "false" } },
        [&] { return CL::chooseRenderMode(in, false, true) == CL::RenderMode::CPU; } },
      { "chooseRenderMode(plug-in Buffers only and no CPU, host Images only) = None",
        { { &props, clImages, "false" }, { &props, cpu, "false" } },
        [&] { return CL::chooseRenderMode(in, false, true) == CL::RenderMode::None; } },
    });
    {
      // OpenCL Images only for RGBA clips (the session's are CL_RGBA): a connected Alpha or RGB
      // input, or output, gets Buffers, or the CPU without them
      MyHost::InputSpec spec;
      std::string error;
      MyHost::parseInputSpec("ramp", spec, error);
      ImageEffect::ClipInstance *source = instance->getClip(kOfxImageEffectSimpleSourceClipName);
      ImageEffect::ClipInstance *output = instance->getClip(kOfxImageEffectOutputClipName);
      dynamic_cast<MyHost::MyClipInstance *>(source)->setInput(spec);
      instance->getClipPreferences();
      check("RGBA clips: chooseRenderMode(Buffers and Images, preferImages) = Images",
            CL::chooseRenderMode(*instance, true, true, true) == CL::RenderMode::Images);
      for (const char *c : { kOfxImageComponentAlpha, kOfxImageComponentRGB }) {
        for (ImageEffect::ClipInstance *clip : { source, output }) {
          const std::string what = std::string(clip == source ? "an input" : "the output") + " of " + c;
          clip->setComponents(c);
          check(what + ": chooseRenderMode(Buffers and Images, preferImages) = Buffers",
                CL::chooseRenderMode(*instance, true, true, true) == CL::RenderMode::Buffers);
          check(what + ": chooseRenderMode(Images only) = CPU", CL::chooseRenderMode(*instance, false, true) == CL::RenderMode::CPU);
          clip->setComponents(kOfxImageComponentRGBA);
        }
      }
      instance->getClipPreferences();
    }

    checkCopies(device, hooks, *instance, *instance->getClip(kOfxImageEffectOutputClipName));
    checkCopies(device, hooks, *instance, *instance->getClip(kOfxImageEffectOutputClipName), MyHost::kNonFiniteUnwrittenBits);
    checkBufferReuse(device, hooks, *instance);

    if (Param::DoubleInstance *scale = dynamic_cast<Param::DoubleInstance *>(instance->getParam("scale"))) {
      scale->set(0.5);
    }
    check("GPUGain's scale param set to 0.5", dynamic_cast<Param::DoubleInstance *>(instance->getParam("scale")) != nullptr);

    RenderResult r = render(*instance, device, CL::RenderMode::CPU, "ramp");
    check("CPU render: kOfxStatOK, the source's r, g and b times 0.5 (max error " + std::to_string(r.maxError) + ")",
          r.status == kOfxStatOK && r.maxError <= 1e-6f);
    check("CPU render: kOfxImageEffectPropOpenCLEnabled 0 and no queue in the inArgs", instance->args == expectedArgs(0, nullptr));

    for (CL::RenderMode mode : { CL::RenderMode::Buffers, CL::RenderMode::Images }) {
      const std::string name = modeName(mode);
      if (mode == CL::RenderMode::Images && !device.info().imageSupport) {
        skip("OpenCL Images render: the device has no image support");
        continue;
      }
      r = render(*instance, device, mode, "ramp");
      check(name + " render: kOfxStatOK, read back, the source's r, g and b times 0.5 (max error " + std::to_string(r.maxError) + ")",
            r.status == kOfxStatOK && r.readBack && !r.failed && r.maxError <= 1e-6f);
      check(name + " render: kOfxImageEffectPropOpenCLEnabled 1 and the queue in the inArgs",
            instance->args.size() == 3 && instance->args[0].queue != nullptr &&
            instance->args == expectedArgs(1, instance->args[0].queue));
      check(name + " render: the plug-in released its images (the output is left)", r.liveImages == 1);
      {
        // a reused input carries the new render's pixels: GPUGain on checker:4, then on ramp,
        // whose buffers are the first render's
        device.trimBufferPool();
        const RenderResult first = render(*instance, device, mode, "checker:4");
        const GPUBufferPoolStats before = device.bufferPoolStats();
        const RenderResult second = render(*instance, device, mode, "ramp");
        const GPUBufferPoolStats after = device.bufferPoolStats();
        check(name + " renders of GPUGain on checker:4, then on ramp: the second reuses the first's buffers, and reads " +
                "the ramp (max errors " + std::to_string(first.maxError) + ", " + std::to_string(second.maxError) + ")",
              first.status == kOfxStatOK && first.readBack && first.maxError <= 1e-6f && second.status == kOfxStatOK &&
                second.readBack && second.maxError <= 1e-6f && after.reuses - before.reuses >= 2 &&
                after.allocations == before.allocations);
      }
    }
    checkChains(*instance, device, hooks);
    if (std::unique_ptr<CL::Device> lost = recordingDevice(device, hooks)) {
      // OpenCL broken during a render (every clFinish fails from then on, as after a faulty kernel)
      gFailedFinishes = 1000;
      r = render(in, *lost, CL::RenderMode::Buffers, "ramp");
      check("OpenCL broken during a render: failed, the CPU retry allowed, the device unusable",
            r.failed && r.cpuRetry && !r.readBack && !lost->usable());
      check("chooseRenderMode() with its usable(), now false = CPU",
            CL::chooseRenderMode(in, lost->usable(), lost->usable()) == CL::RenderMode::CPU);
      r = render(in, *lost, CL::RenderMode::Buffers, "ramp");
      gFailedFinishes = 0;
      check("the next session on the unusable device refuses OpenCL", r.failed && in.args == expectedArgs(0, nullptr));
    } else {
      check("a recording device", false);
    }

    // renders on a device whose float outputs start as the NaN 0x7fc0cdcd (Hooks::floatOutputClearBits),
    // filled on the device or uploaded without clEnqueueFill*: GPUGain writes them whole, the expected
    // pixels (the pixels a plug-in leaves unwritten: checkCopies(); test_hostdemo_cli.py's
    // test_gpu_unwritten, with Tester)
    {
      CL::Hooks nanHooks = hooks;
      nanHooks.floatOutputClearBits = MyHost::kNonFiniteUnwrittenBits;
      std::unique_ptr<CL::Device> nanDevice = CL::createDevice(nanHooks, device.info().platform, device.info().device);
      std::unique_ptr<CL::Device> nanNoFill = recordingDevice(device, nanHooks, /*hideFills=*/true);
      check("the device again with Hooks::floatOutputClearBits 0x7fc0cdcd, and without clEnqueueFill*",
            nanDevice && nanNoFill);
      for (CL::RenderMode mode : { CL::RenderMode::Buffers, CL::RenderMode::Images }) {
        const std::string name = modeName(mode);
        if ((mode == CL::RenderMode::Images && !device.info().imageSupport) || !nanDevice || !nanNoFill) {
          continue;
        }
        r = render(*instance, *nanDevice, mode, "ramp");
        check(name + " render, float outputs cleared to 0x7fc0cdcd: the expected pixels",
              r.status == kOfxStatOK && r.readBack && r.maxError <= 1e-6f);
        r = render(*instance, *nanNoFill, mode, "ramp");
        check(name + " render, float outputs cleared to 0x7fc0cdcd without clEnqueueFill*: the expected pixels",
              r.status == kOfxStatOK && r.readBack && r.maxError <= 1e-6f);
      }
    }

    // the session's precondition, kOfxImageEffectPropOpenCLEnabled only "If a plug-in and host
    // have both set kOfxImageEffectPropOpenCLRenderSupported="true" or have both set
    // kOfxImageEffectPropOpenCLSupported="true"": a session for a mode one of them doesn't support
    // isn't ok(), and the actions get 0 and no queue; a stray "needed" of
    // kOfxImageEffectPropOpenCLRenderSupported, which "A host treats [...] as "true""
    // (ofxGPURender.h, #529): Buffers, and the CPU render and retry as with "true"; and
    // GPUGain without a source: kOfxStatGPURenderFailed with OpenCL ("the GPU kernels need a
    // source image: let the host render on the CPU"), then the CPU retry, unless the plug-in
    // can't render on the CPU
    Property::Set &hostProps = host.getProperties();
    GPUChecks::checkRules({
      { "an Images session for a plug-in without Images: not OpenCL (0 and no queue in the inArgs)",
        { { &props, clImages, "false" } },
        [&] { render(in, device, CL::RenderMode::Images, "ramp"); return in.args == expectedArgs(0, nullptr); } },
      { "a Buffers session while the host's kOfxImageEffectPropOpenCLRenderSupported is \"false\": not OpenCL",
        { { &hostProps, buffers, "false" } },
        [&] { render(in, device, CL::RenderMode::Buffers, "ramp"); return in.args == expectedArgs(0, nullptr); } },
      { "chooseRenderMode(plug-in Buffers \"needed\", a stray value: \"true\") = Buffers", { { &props, buffers, "needed" } },
        [&] { return CL::chooseRenderMode(in, true, false) == CL::RenderMode::Buffers; } },
      { "chooseRenderMode(plug-in Buffers \"needed\", no OpenCL) = CPU (as \"true\")",
        { { &props, buffers, "needed" } },
        [&] { return CL::chooseRenderMode(in, false, false) == CL::RenderMode::CPU; } },
      { "chooseRenderMode(plug-in Buffers \"needed\", host Images only) = Images (Images \"true\")",
        { { &props, buffers, "needed" } },
        [&] { return CL::chooseRenderMode(in, false, true) == CL::RenderMode::Images; } },
      { "a Buffers render of a plug-in that says \"needed\": OpenCL, the expected pixels", { { &props, buffers, "needed" } },
        [&] {
          const RenderResult n = render(in, device, CL::RenderMode::Buffers, "ramp");
          return n.status == kOfxStatOK && n.readBack && in.args.size() == 3 && in.args[0].enabled == 1 && n.maxError <= 1e-6f;
        } },
      { "Buffers render without a source: kOfxStatGPURenderFailed, the CPU retry allowed", {},
        [&] {
          const RenderResult n = render(in, device, CL::RenderMode::Buffers, "none");
          return n.status == kOfxStatGPURenderFailed && n.failed && n.cpuRetry;
        } },
      { "the same, with kOfxImageEffectPropCPURenderSupported \"false\": no CPU retry", { { &props, cpu, "false" } },
        [&] {
          const RenderResult n = render(in, device, CL::RenderMode::Buffers, "none");
          return n.failed && !n.cpuRetry;
        } },
      { "the same, with Buffers \"needed\" (\"true\"): the CPU retry allowed", { { &props, buffers, "needed" } },
        [&] {
          const RenderResult n = render(in, device, CL::RenderMode::Buffers, "none");
          return n.failed && n.cpuRetry;
        } },
    });
    instance->destroyInstanceAction();
  }

  ////////////////////////////////////////////////////////////////////////////////
  // images kept on the device (RenderSession::keepOutput(), ofxhGPUImage.h)

  typedef ImageEffect::GPUWaitResult Wait;

  /// the checks' own nodes, on float RGBA: buffers and Images
  const char kNodeSource[] =
    "__constant sampler_t s = CLK_NORMALIZED_COORDS_FALSE | CLK_ADDRESS_CLAMP_TO_EDGE | CLK_FILTER_NEAREST;\n"
    "__kernel void fillBuffer(__global float4 *o, int w, float v) { o[get_global_id(1) * w + get_global_id(0)] = (float4)(v); }\n"
    "__kernel void fillImage(__write_only image2d_t o, int w, float v)\n"
    "{ write_imagef(o, (int2)(get_global_id(0), get_global_id(1)), (float4)(v)); }\n"
    "__kernel void addBuffer(__global float4 *o, int w, float v, __global const float4 *i)\n"
    "{ size_t k = get_global_id(1) * w + get_global_id(0); o[k] = i[k] + v; }\n"
    "__kernel void addImage(__write_only image2d_t o, int w, float v, __read_only image2d_t i)\n"
    "{ int2 p = (int2)(get_global_id(0), get_global_id(1)); write_imagef(o, p, read_imagef(i, s, p) + v); }\n"
    "__kernel void slow(__global float *o, int n)\n"
    "{ float v = 0.f; for (int i = 0; i < n; ++i) { v = sin(v) + 0.5f; } o[0] = v; }\n";

  bool Gate::slow(CL::Queue &queue)
  {
    static const CreateKernelFn create = reinterpret_cast<CreateKernelFn>(openCLSymbol("clCreateKernel"));
    static const SetKernelArgFn arg = reinterpret_cast<SetKernelArgFn>(openCLSymbol("clSetKernelArg"));
    static const EnqueueNDRangeKernelFn enqueue = reinterpret_cast<EnqueueNDRangeKernelFn>(openCLSymbol("clEnqueueNDRangeKernel"));
    static const ReleaseFn release = reinterpret_cast<ReleaseFn>(openCLSymbol("clReleaseKernel"));
    int32_t err = 0;
    void *kernel = program() ? create(program(), "slow", &err) : nullptr;
    void *memory = kernel ? gRealMakeBuffer(queue.device().nativeContext(), 1 /* CL_MEM_READ_WRITE */, sizeof(float), nullptr, &err) : nullptr;
    const int32_t n = iterations();
    const size_t one = 1;
    const bool ok = memory && arg(kernel, 0, sizeof memory, &memory) == 0 && arg(kernel, 1, sizeof n, &n) == 0 &&
      enqueue(queue.native(), kernel, 1, nullptr, &one, nullptr, 0, nullptr, nullptr) == 0;
    // (released once the kernel ran)
    if (memory) {
      gRealReleaseMem(memory);
    }
    if (kernel) {
      release(kernel);
    }
    return ok;
  }

  /// A chain of nodes on float RGBA images of bounds, made of sessions of instance and of the
  /// checks' own kernels, enqueued on the queues of a recording device
  struct ChainChecks {
    CLTestInstance &instance;
    CL::Device &device;
    const CL::RenderMode mode;
    const std::string suffix;
    ImageEffect::ClipInstance &source, &output;
    const OfxRectI bounds = { -2, 3, 6, 7 };
    void *program = nullptr;

    ChainChecks(CLTestInstance &i, CL::Device &d, CL::RenderMode m)
      : instance(i), device(d), mode(m), suffix(std::string(" (") + modeName(m) + ")")
      , source(*i.getClip(kOfxImageEffectSimpleSourceClipName)), output(*i.getClip(kOfxImageEffectOutputClipName))
    {
      CL::Queue queue(device);
      check("the chains' kernels" + suffix, device.compileProgram(queue.native(), kNodeSource, 0, &program) == kOfxStatOK && program);
      Gate::setUp(queue, program);
    }
    ~ChainChecks()
    {
      if (program) {
        reinterpret_cast<ReleaseFn>(openCLSymbol("clReleaseProgram"))(program);
      }
    }
    ChainChecks(const ChainChecks &) = delete;
    ChainChecks &operator=(const ChainChecks &) = delete;

    static void *memory(ImageEffect::Image &image) { return image.getPointerProperty(kOfxImagePropData); }

    /// enqueues on queue: to = value, or from + value
    bool run(CL::Queue &queue, ImageEffect::Image &to, float value, ImageEffect::Image *from = nullptr) const
    {
      static const CreateKernelFn create = reinterpret_cast<CreateKernelFn>(openCLSymbol("clCreateKernel"));
      static const SetKernelArgFn arg = reinterpret_cast<SetKernelArgFn>(openCLSymbol("clSetKernelArg"));
      static const EnqueueNDRangeKernelFn enqueue = reinterpret_cast<EnqueueNDRangeKernelFn>(openCLSymbol("clEnqueueNDRangeKernel"));
      static const ReleaseFn release = reinterpret_cast<ReleaseFn>(openCLSymbol("clReleaseKernel"));
      int32_t err = 0;
      const std::string name = std::string(from ? "add" : "fill") + (mode == CL::RenderMode::Images ? "Image" : "Buffer");
      void *kernel = program ? create(program, name.c_str(), &err) : nullptr;
      if (!kernel) {
        return false;
      }
      const OfxRectI b = to.getBounds();
      const size_t size[2] = { static_cast<size_t>(b.x2 - b.x1), static_cast<size_t>(b.y2 - b.y1) };
      const int32_t w = b.x2 - b.x1;
      void *o = memory(to), *i = from ? memory(*from) : nullptr;
      const bool ok = arg(kernel, 0, sizeof o, &o) == 0 && arg(kernel, 1, sizeof w, &w) == 0 &&
        arg(kernel, 2, sizeof value, &value) == 0 && (!from || arg(kernel, 3, sizeof i, &i) == 0) &&
        enqueue(queue.native(), kernel, 2, nullptr, size, nullptr, 0, nullptr, nullptr) == 0;
      release(kernel);
      return ok;
    }

    /// a node that fills its output with value, and keeps it
    ImageEffect::GPUImagePtr fill(CL::Queue &queue, float value)
    {
      TestImage image(output, kOfxBitDepthFloat, kOfxImageComponentRGBA, bounds, 0);
      CL::RenderSession session(instance, queue, mode);
      ImageEffect::Image *out = session.setOutput(output, image, bounds);
      return out && run(queue, *out, value) && session.canKeepOutput() ? session.keepOutput() : nullptr;
    }

    /// what session gives for the source clip, kept in kept only
    ImageEffect::Image *given(CL::RenderSession &session, const ImageEffect::GPUImagePtr &kept) const
    {
      return given(session, kept, bounds);
    }
    ImageEffect::Image *given(CL::RenderSession &session, const ImageEffect::GPUImagePtr &kept, const OfxRectI &b) const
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
    ImageEffect::GPUImagePtr addOne(CL::Queue &queue, const ImageEffect::GPUImagePtr &from, void **memoryRead = nullptr)
    {
      TestImage image(output, kOfxBitDepthFloat, kOfxImageComponentRGBA, bounds, 0);
      CL::RenderSession session(instance, queue, mode);
      ImageEffect::Image *out = session.setOutput(output, image, bounds);
      ImageEffect::Image *in = given(session, from);
      const bool ok = out && in && run(queue, *out, 1, in);
      if (memoryRead) {
        *memoryRead = in ? memory(*in) : nullptr;
      }
      release({ in });
      return ok ? session.keepOutput() : nullptr;
    }

    /// kept's pixels are all value (CL::readBack())
    bool all(const ImageEffect::GPUImagePtr &kept, float value)
    {
      TestImage to(output, kOfxBitDepthFloat, kOfxImageComponentRGBA, bounds, 0);
      return kept && CL::readBack(*kept, to, bounds) == Wait::Done && allPixels(to, value);
    }
    static bool allPixels(TestImage &image, float value)
    {
      const std::vector<char> bytes = image.pixels();
      std::vector<float> p(bytes.size() / sizeof(float));
      std::memcpy(p.data(), bytes.data(), bytes.size());
      return std::all_of(p.begin(), p.end(), [value](float v) { return v == value; });
    }
  };

  /// Six renders of GPUGain in a row on one Queue, each reading the output of the one before on the
  /// device, which the host then drops: nothing is uploaded, read back nor waited for between them,
  /// and the pixels are those of the same chain through host memory (a gain of 0.5 is exact)
  void checkGainChain(ChainChecks &c)
  {
    std::vector<float> first, last;
    ImageEffect::GPUImagePtr kept, firstKept;
    std::vector<std::string> calls;
    float firstError = INFINITY;
    const int made = gMade;
    {
      CL::Queue queue(c.device);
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
          CL::RenderSession session(c.instance, queue, c.mode);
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
      gCLCalls.clear();
      Gate gate(queue);
      ImageEffect::GPUTransferCounts a, b, d;
      bool ok = node(true, a);
      firstKept = kept;
      for (int i = 0; ok && i < 4; ++i) {
        ok = node(true, b);
      }
      const bool waited = gate.waitedFor();
      ok = ok && node(false, d);
      calls = gCLCalls;
      check("a chain of six renders of GPUGain: kept, then read back" + c.suffix, ok);
      if (!ok) {
        return;
      }
      check("... no wait before the last one's readOutput()" + c.suffix,
            !waited && std::count(calls.begin(), calls.end(), "clFinish") >= 1 &&
            std::find(calls.begin(), calls.end(), "clFinish") > std::find(calls.rbegin(), calls.rend(), "clFlush").base() - 1);
      check("... one upload, and a clFlush for each image kept" + c.suffix,
            std::count(calls.begin(), calls.end(), "write") == 1 && std::count(calls.begin(), calls.end(), "clFlush") == 5 &&
            std::count(calls.begin(), calls.end(), "copy") == 0);
      check("... transferCounts()" + c.suffix, a.uploads == 1 && a.kept == 1 && a.readbacks == 0 && a.reused == 0 && a.waits == 0 &&
            b.uploads == 0 && b.kept == 1 && b.readbacks == 0 && b.reused == 1 && b.copies == 0 && b.waits == 0 &&
            d.uploads == 0 && d.kept == 0 && d.readbacks == 1 && d.reused == 1 && d.copies == 0 && d.waits == 0);
      check("... memory for four images at most: " + std::to_string(gMade - made) + c.suffix, gMade - made <= 4);
      const RenderResult back = GPUChecks::renderGPUGain(c.instance, "ramp", false,
                                                         [&](MyHost::MyClipInstance &, ImageEffect::Image &outputImage, const OfxRectI &window,
                                                             const std::function<OfxStatus()> &, RenderResult &result) {
        result.status = kOfxStatOK;
        result.readBack = CL::readBack(*firstKept, outputImage, window) == Wait::Done;
        first = pixelsOf(outputImage);
      });
      firstError = back.readBack ? back.maxError : INFINITY;
    }
    check("... readBack() gives the first render's expected pixels" + c.suffix, firstError <= 1e-6f);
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
    const bool images = c.mode == CL::RenderMode::Images;
    CL::Queue queue(c.device);
    {
      TestImage image(c.output, kOfxBitDepthFloat, kOfxImageComponentRGBA, c.bounds, 0);
      CL::RenderSession session(c.instance, queue, c.mode);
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
            kept->api() == (images ? ImageEffect::GPUImage::API::OpenCLImage : ImageEffect::GPUImage::API::OpenCLBuffer) &&
            kept->device() == &c.device && kept->available() && kept->depth() == kOfxBitDepthFloat &&
            kept->components() == kOfxImageComponentRGBA && kept->rowBytes() == (images ? 0 : 8 * 16) && kept->bytes() == 8 * 16 * 4 &&
            kept->bounds().x1 == c.bounds.x1 && kept->bounds().y1 == c.bounds.y1 && kept->bounds().x2 == c.bounds.x2 &&
            kept->bounds().y2 == c.bounds.y2);
      session.keepOutput();
      check("keepOutput() twice: failed(), and failure() says why" + suffix,
            !session.keepOutput() && session.failed() && session.failure().find("can't be kept") != std::string::npos &&
            !session.outOfMemory() && !session.refused());
    }
    {
      // an output without host memory: kept, not read back
      TestImage image(c.output, kOfxBitDepthFloat, kOfxImageComponentRGBA, c.bounds, 0);
      image.setPointerProperty(kOfxImagePropData, nullptr);
      CL::RenderSession session(c.instance, queue, c.mode);
      check("an output without host memory can be kept" + suffix,
            session.setOutput(c.output, image, c.bounds) && session.canKeepOutput() && session.keepOutput());
      check("... and isn't read back" + suffix, !session.readOutput() && session.failed());
    }
    for (const int32_t error : { -4, -5, -6, -30 }) {
      // CL_MEM_OBJECT_ALLOCATION_FAILURE, CL_OUT_OF_RESOURCES, CL_OUT_OF_HOST_MEMORY; CL_INVALID_VALUE
      CL::RenderSession session(c.instance, queue, c.mode);
      gMakeError = error;
      TestImage image(c.source, kOfxBitDepthFloat, kOfxImageComponentRGBA, { 0, 0, 9, 9 }, 0);  // (no idle memory of that size)
      const bool none = !session.getImage(c.source, &image);
      gMakeError = 0;
      check("no memory for an input (" + std::to_string(error) + "): outOfMemory() " + (error == -30 ? "false" : "true") +
              ", with the reason (" + session.failure() + ")" + suffix,
            none && session.outOfMemory() == (error != -30) && !session.refused() && !session.failure().empty());
    }
    for (const int32_t error : { -36, -5 }) {  // CL_INVALID_COMMAND_QUEUE, CL_OUT_OF_RESOURCES
      gFlushError = error;
      TestImage image(c.output, kOfxBitDepthFloat, kOfxImageComponentRGBA, c.bounds, 0);
      CL::RenderSession session(c.instance, queue, c.mode);
      const bool none = session.setOutput(c.output, image, c.bounds) && !session.keepOutput();
      gFlushError = 0;
      check("a clFlush that fails (" + std::to_string(error) + "): the output isn't kept, failed(), not outOfMemory()" + suffix,
            none && session.failed() && !session.outOfMemory() && session.failure().find("clFlush") != std::string::npos);
    }

    const ImageEffect::GPUImagePtr kept = c.addOne(queue, c.fill(queue, 2));
    if (!kept) {
      check("an image to read" + suffix, false);
      return;
    }
    {
      // a part: a copy made on the device, of the right pixels
      TestImage whole(c.source, kOfxBitDepthFloat, kOfxImageComponentRGBA, c.bounds, 0);
      for (int y = 0; y < 4; ++y) {
        for (int x = 0; x < 32; ++x) {
          reinterpret_cast<float *>(whole.row(y))[x] = static_cast<float>(y * 100 + x);
        }
      }
      ImageEffect::GPUImagePtr pattern;
      {
        TestImage image(c.output, kOfxBitDepthFloat, kOfxImageComponentRGBA, c.bounds, 0);
        CL::RenderSession session(c.instance, queue, c.mode);
        ImageEffect::Image *o = session.setOutput(c.output, image, c.bounds);
        ImageEffect::Image *i = session.getImage(c.source, &whole);
        if (o && i && c.run(queue, *o, 0, i)) {
          pattern = session.keepOutput();
        }
        c.release({ i });
      }
      const OfxRectI part = { c.bounds.x1 + 2, c.bounds.y1 + 1, c.bounds.x2 - 1, c.bounds.y2 };
      TestImage cropped(c.output, kOfxBitDepthFloat, kOfxImageComponentRGBA, part, 0);
      CL::RenderSession session(c.instance, queue, c.mode);
      ImageEffect::Image *o = session.setOutput(c.output, cropped, part);
      ImageEffect::Image *crop = pattern ? c.given(session, pattern, part) : nullptr;
      const ImageEffect::GPUTransferCounts counts = session.transferCounts();
      bool right = o && crop && crop->getBounds().x1 == part.x1 && crop->getBounds().y2 == part.y2 && c.run(queue, *o, 0, crop);
      c.release({ crop });
      right = session.readOutput() && right;
      for (int y = 0; y < 3; ++y) {
        for (int x = 0; x < 20; ++x) {
          right = right && reinterpret_cast<const float *>(cropped.row(y))[x] == static_cast<float>((y + 1) * 100 + x + 8);
        }
      }
      check("a part of a kept image: its pixels, copied on the device" + suffix,
            right && counts.reused == 1 && counts.copies == 1 && counts.uploads == 0 && counts.waits == 0);
    }
    {
      CL::RenderSession session(c.instance, queue, c.mode);
      ImageEffect::Image *one = c.given(session, kept), *two = c.given(session, kept);
      check("a kept image given twice in one session: the same cl_mem" + suffix, one && two && c.memory(*one) == c.memory(*two) &&
            (one->getPointerProperty(kOfxImageEffectPropOpenCLImage) != nullptr) == images && session.transferCounts().reused == 2 &&
            session.transferCounts().copies == 0);
      c.release({ one, two });
      OfxRectI larger = c.bounds;
      larger.x2 += 1;
      check("a kept image that lacks some of the pixels, without host memory: the session fails" + suffix,
            !c.given(session, kept, larger) && session.failed() && !session.refused());
    }
    // another Device, or the other kind of memory: its host pixels are uploaded, if it has any
    const std::unique_ptr<CL::Device> other = CL::createDevice(c.device.hooks(), c.device.info().platform, c.device.info().device);
    for (const bool otherKind : { false, true }) {
      if (!other || (otherKind && !c.device.info().imageSupport)) {
        continue;
      }
      CL::Queue q(otherKind ? c.device : *other);
      const CL::RenderMode mode = !otherKind ? c.mode : images ? CL::RenderMode::Buffers : CL::RenderMode::Images;
      TestImage image(c.source, kOfxBitDepthFloat, kOfxImageComponentRGBA, c.bounds, 0);  // (outlives the session)
      CL::RenderSession session(c.instance, q, mode);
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
      bool right = CL::readBack(*kept, to, part) == Wait::Done;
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
          CL::readBack(*kept, bytes, c.bounds, &error) == Wait::Failed && !error.empty());
  }

  /// What the work uses stays until the next wait, and a dropped image's memory can be used again on
  /// the same queue at once.
  void checkChainMemory(ChainChecks &c)
  {
    const std::string &suffix = c.suffix;
    c.device.trimBufferPool();
    const int before = gMade - gReleased;
    {
      // the host image of an upload, and a long chain
      struct Watched : TestImage {
        Watched(ImageEffect::ClipInstance &clip, const OfxRectI &b, bool &gone)
          : TestImage(clip, kOfxBitDepthFloat, kOfxImageComponentRGBA, b, 0), _gone(gone) {}
        ~Watched() override { _gone = true; }
        bool &_gone;
      };
      CL::Queue queue(c.device);
      Gate gate(queue);
      bool gone = false;
      const int made = gMade;
      ImageEffect::GPUImagePtr last;
      {
        Watched *image = new Watched(c.source, c.bounds, gone);
        for (int y = 0; y < 4; ++y) {
          std::fill_n(reinterpret_cast<float *>(image->row(y)), 32, 1.f);
        }
        TestImage out(c.output, kOfxBitDepthFloat, kOfxImageComponentRGBA, c.bounds, 0);
        CL::RenderSession session(c.instance, queue, c.mode);
        ImageEffect::Image *o = session.setOutput(c.output, out, c.bounds);
        ImageEffect::Image *i = session.getImage(c.source, image);
        image->releaseReference();
        if (o && i && c.run(queue, *o, 1, i)) {
          last = session.keepOutput();
        }
        c.release({ i });
      }
      for (int node = 1; last && node < 6; ++node) {
        last = c.addOne(queue, last);  // (the image before is dropped while the work that reads it is pending)
      }
      check("six nodes in a row: no wait, and the uploaded host image still held" + suffix, last && !gate.waitedFor() && !gone);
      check("... the dropped images' memory used again: " + std::to_string(gMade - made) + " made for 7 images" + suffix,
            gMade - made == 2);
      check("... the expected pixels" + suffix, c.all(last, 7));
      check("... and the host image released by the wait" + suffix, gone && gate.waitedFor());
      {
        // no memory but the queue's idle ones, of another size
        Gate second(queue);
        ImageEffect::GPUImagePtr a = c.fill(queue, 1), b = c.fill(queue, 2);
        a.reset();
        const int released = gReleased;
        CL::RenderSession session(c.instance, queue, c.mode);
        gMakeError = -4;
        TestImage image(c.source, kOfxBitDepthFloat, kOfxImageComponentRGBA, { 0, 0, 9, 9 }, 0);
        const bool none = !session.getImage(c.source, &image);
        gMakeError = 0;
        check("no device memory: the queue's idle memory is released, without a wait" + suffix,
              none && session.outOfMemory() && gReleased > released && !second.waitedFor());
      }
      last.reset();
      check("wait(): Done" + suffix, queue.wait() == Wait::Done);
    }
    {
      // dropped on another thread; and after its Queue
      ImageEffect::GPUImagePtr a, b;
      {
        CL::Queue queue(c.device);
        a = c.fill(queue, 1);
        b = c.fill(queue, 2);
        std::thread([&a] { a.reset(); }).join();
      }
      check("an image after its Queue's end: available(), its pixels" + suffix, b && b->available() && c.all(b, 2));
      const int idle = c.device.bufferPoolStats().idle;
      std::thread([&b] { b.reset(); }).join();
      check("... dropped on another thread: its memory goes to the device's pool" + suffix, c.device.bufferPoolStats().idle == idle + 1);
    }
    {
      // the native queue of an image's ended Queue is another Queue's: not the image's any more
      ImageEffect::GPUImagePtr a;
      void *native = nullptr;
      {
        CL::Queue queue(c.device);
        native = queue.native();
        a = c.fill(queue, 3);
      }
      CL::Queue next(c.device);
      Gate gate(next);
      TestImage to(c.output, kOfxBitDepthFloat, kOfxImageComponentRGBA, c.bounds, 0);
      std::string error;
      gFailedStatus = -5;  // (of the other Queue's work)
      const Wait wait = CL::readBack(*a, to, c.bounds, &error);
      gFailedStatus = 0;
      check("an image whose Queue ended, and whose native queue another Queue has: read back without a wait for that one (" +
              error + ")" + suffix,
            next.native() == native && wait == Wait::Done && reinterpret_cast<const float *>(to.row(0))[0] == 3.f &&
            !gate.waitedFor());
    }
    c.device.trimBufferPool();
    check("... nothing left on the device" + suffix, gMade - gReleased == before);
    {
      // two threads that wait at once, and a third that drops images
      CL::Queue queue(c.device);
      bool done = true;
      for (int i = 0; i < 50; ++i) {
        ImageEffect::GPUImagePtr a = c.fill(queue, 1), b = c.fill(queue, 2);
        bool one = false, two = false;
        std::thread t1([&] { one = queue.wait() == Wait::Done; }), t2([&] { two = queue.wait() == Wait::Done; });
        std::thread t3([&] { a.reset(); });
        t1.join();
        t2.join();
        t3.join();
        done = done && one && two && c.all(b, 2);
      }
      check("wait() on two threads at once: Done for both" + suffix, done);
    }
  }

  /// An image kept on one Queue and read by a render on another
  void checkOtherQueue(ChainChecks &c)
  {
    const std::string &suffix = c.suffix;
    CL::Queue producer(c.device), reader(c.device);
    ImageEffect::GPUImagePtr kept, result;
    {
      Gate gate(producer);
      kept = c.fill(producer, 5);
      if (!kept) {
        check("an image on another queue" + suffix, false);
        return;
      }
      {
        // the producer's queue has an open session: refused, not waited for
        CL::RenderSession open(c.instance, producer, c.mode);
        CL::RenderSession session(c.instance, reader, c.mode);
        check("an image whose queue has an open session: refused(), nothing waited for" + suffix,
              !c.given(session, kept) && session.failed() && session.refused() && !session.outOfMemory() &&
              !session.failure().empty() && !gate.waitedFor());
        std::string error;
        check("... wait(): Refused" + suffix, producer.wait(&error) == Wait::Refused && !error.empty() && !gate.waitedFor());
        TestImage to(c.output, kOfxBitDepthFloat, kOfxImageComponentRGBA, c.bounds, 0);
        check("... readBack(): Refused" + suffix, CL::readBack(*kept, to, c.bounds) == Wait::Refused && !gate.waitedFor());
        session.keepOutput();
        check("... refused() is false after another failure" + suffix, !session.refused() && session.failed());
      }
    }
    void *memory = nullptr;
    {
      kept.reset();
      Gate gate(producer);
      kept = c.fill(producer, 5);
      Gate late(reader);
      TestImage out(c.output, kOfxBitDepthFloat, kOfxImageComponentRGBA, c.bounds, 0);
      {
        CL::RenderSession session(c.instance, reader, c.mode);
        ImageEffect::Image *o = session.setOutput(c.output, out, c.bounds);
        ImageEffect::Image *i = c.given(session, kept), *again = c.given(session, kept);
        check("an image of another queue: that queue is waited for, once" + suffix,
              o && i && again && gate.waitedFor() && session.transferCounts().waits == 1 && session.transferCounts().reused == 2);
        if (o && i) {
          memory = c.memory(*i);
          c.run(reader, *o, 1, i);
        }
        c.release({ i, again });
        result = session.keepOutput();
      }
      // the host drops it, and a render on the producer's queue overwrites the memory it gets
      kept.reset();
      bool reused = false;
      {
        CL::RenderSession session(c.instance, producer, c.mode);
        ImageEffect::Image *o = session.setOutput(c.output, out, c.bounds);
        reused = !o || c.memory(*o) == memory;
        session.readOutput();
      }
      check("... its memory isn't used again while the reader's work is pending" + suffix, !reused && !late.waitedFor());
      check("... and the reader gets the old pixels" + suffix, c.all(result, 6));
    }
    {
      // the same, but a session nested in the reader's waits for the queue between the fetch of the
      // image and the work that reads it
      kept = c.fill(producer, 5);
      std::unique_ptr<Gate> late;
      TestImage out(c.output, kOfxBitDepthFloat, kOfxImageComponentRGBA, c.bounds, 0);
      {
        CL::RenderSession session(c.instance, reader, c.mode);
        ImageEffect::Image *o = session.setOutput(c.output, out, c.bounds);
        ImageEffect::Image *i = c.given(session, kept);
        memory = i ? c.memory(*i) : nullptr;
        {
          TestImage nestedOut(c.output, kOfxBitDepthFloat, kOfxImageComponentRGBA, c.bounds, 0);
          CL::RenderSession nested(c.instance, reader, c.mode);
          nested.setOutput(c.output, nestedOut, c.bounds);
          check("a session nested in another one's reads its output back" + suffix, nested.readOutput());
        }
        late = std::make_unique<Gate>(reader);
        if (o && i) {
          c.run(reader, *o, 1, i);
        }
        c.release({ i });
        result = session.keepOutput();
      }
      kept.reset();
      bool reused = false;
      {
        CL::RenderSession session(c.instance, producer, c.mode);
        ImageEffect::Image *o = session.setOutput(c.output, out, c.bounds);
        reused = !o || c.memory(*o) == memory;
        session.readOutput();
      }
      check("... the image of another queue that the outer one fetched before isn't used again while its work is pending" + suffix,
            !reused && !late->waitedFor());
      check("... and the outer one gets its pixels" + suffix, c.all(result, 6));
    }
    {
      // two threads that each need the same other queue's work
      bool right = true;
      for (int k = 0; k < 50; ++k) {
        const ImageEffect::GPUImagePtr a = c.fill(producer, 8), b = c.fill(producer, 9);
        CL::RenderSession session(c.instance, reader, c.mode);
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
      // a session of two frames: the first is read back, the second kept, and read elsewhere while the session is open
      std::unique_ptr<Gate> gate;
      {
        TestImage out(c.output, kOfxBitDepthFloat, kOfxImageComponentRGBA, c.bounds, 0);
        CL::RenderSession session(c.instance, producer, c.mode);
        session.setOutput(c.output, out, c.bounds);
        const bool read = session.readOutput();
        gate = std::make_unique<Gate>(producer);
        session.setOutput(c.output, out, c.bounds);
        kept = session.keepOutput();
        CL::RenderSession other(c.instance, reader, c.mode);
        check("an image kept by a session still open, after a wait: refused() on another queue, not given unfinished" + suffix,
              read && kept && !c.given(other, kept) && other.refused() && !gate->waitedFor());
      }
      check("... and given once that session ended" + suffix, c.all(kept, 0) && gate->waitedFor());
    }
  }

  /// No error of a kept image's work is lost, whichever wait finds it, and each is told once
  void checkChainErrors(ChainChecks &c, const CL::Hooks &hooks)
  {
    const std::string &suffix = c.suffix;
    const std::string launch = "CL_OUT_OF_RESOURCES";
    /// how a wait finds an error: clFinish fails, or a command's event does
    for (const bool finishFails : { true, false }) {
      const std::string how = (finishFails ? ", clFinish" : ", an event") + suffix;
      const auto fails = [finishFails](const std::function<void()> &f) {
        (finishFails ? gFailedFinishes : gFailedStatus) = finishFails ? 1 : -5;
        f();
        gFailedFinishes = 0;
        gFailedStatus = 0;
      };
      /// a session on queue that fails for a reason of its own, and so waits as it ends
      const auto failedSession = [&c](CL::Queue &queue) {
        CL::RenderSession session(c.instance, queue, c.mode);
        session.keepOutput();
      };
      for (const bool useReadBack : { false, true }) {
        CL::Queue queue(c.device);
        const ImageEffect::GPUImagePtr a = c.fill(queue, 1);
        fails([&] { failedSession(queue); });
        {
          CL::RenderSession session(c.instance, queue, c.mode);
          check("a node fails, and the next session's own wait finds it: the image isn't given" + how,
                !c.given(session, a) && session.failure().find(launch) != std::string::npos && !session.outOfMemory());
        }
        std::string error;
        TestImage to(c.output, kOfxBitDepthFloat, kOfxImageComponentRGBA, c.bounds, 0);
        const Wait first = useReadBack ? CL::readBack(*a, to, c.bounds, &error) : queue.wait(&error);
        check(std::string("... the next ") + (useReadBack ? "readBack()" : "wait()") + ": Failed, with the error" + how,
              first == Wait::Failed && error.find(launch) != std::string::npos);
        check("... and the one after it: Done" + how, queue.wait(&error) == Wait::Done && error.empty());
      }
      {
        // readOutput() tells it too
        CL::Queue queue(c.device);
        const ImageEffect::GPUImagePtr a = c.fill(queue, 1);
        fails([&] { failedSession(queue); });
        TestImage out(c.output, kOfxBitDepthFloat, kOfxImageComponentRGBA, c.bounds, 0);
        {
          CL::RenderSession session(c.instance, queue, c.mode);
          session.setOutput(c.output, out, c.bounds);
          const bool read = session.readOutput();
          check("... readOutput() of a later render: false, with the error" + how,
                !read && session.failure().find(launch) != std::string::npos);
        }
        check("... then wait(): Done" + how, queue.wait() == Wait::Done);
      }
      {
        // nothing kept: the error is that session's only
        CL::Queue queue(c.device);
        const auto unkept = [&] {
          TestImage out(c.output, kOfxBitDepthFloat, kOfxImageComponentRGBA, c.bounds, 0);
          CL::RenderSession session(c.instance, queue, c.mode);
          session.setOutput(c.output, out, c.bounds);
        };
        fails(unkept);
        check("without a kept image, an error of a render doesn't fail the next wait()" + how, queue.wait() == Wait::Done);
        const ImageEffect::GPUImagePtr a = c.fill(queue, 1);
        check("... nor the next render" + how, queue.wait() == Wait::Done);
        fails(unkept);
        check("... nor an image whose work was waited for before" + how, c.all(a, 1));
      }
      {
        // found by a reader on another queue: it fails, the error stays with the producer, for all its images
        CL::Queue producer(c.device), reader(c.device);
        const ImageEffect::GPUImagePtr a = c.fill(producer, 1), b = c.fill(producer, 2);
        {
          CL::RenderSession session(c.instance, reader, c.mode);
          fails([&] {
            check("an image of another queue whose work failed: the session fails, with the error" + how,
                  !c.given(session, a) && session.failure().find(launch) != std::string::npos && !session.refused());
          });
        }
        {
          CL::RenderSession session(c.instance, reader, c.mode);
          check("... as with any other image of that queue" + how, !c.given(session, b) && session.failed());
        }
        check("... the reader's queue has no error" + how, reader.wait() == Wait::Done);
        check("... the producer's wait() tells it, once" + how, producer.wait() == Wait::Failed && producer.wait() == Wait::Done);
      }
      for (const bool innerReads : { false, true }) {
        for (const bool keep : { false, true }) {
          // a nested session's wait finds the error of the outer one's work
          CL::Queue queue(c.device);
          TestImage out(c.output, kOfxBitDepthFloat, kOfxImageComponentRGBA, c.bounds, 0);
          CL::RenderSession outer(c.instance, queue, c.mode);
          outer.setOutput(c.output, out, c.bounds);
          fails([&] {
            TestImage innerOut(c.output, kOfxBitDepthFloat, kOfxImageComponentRGBA, c.bounds, 0);
            CL::RenderSession inner(c.instance, queue, c.mode);
            inner.setOutput(c.output, innerOut, c.bounds);
            if (innerReads) {
              inner.readOutput();
            }
          });
          const bool none = keep ? !outer.keepOutput() : !outer.readOutput();
          check(std::string("an error found by a nested session's ") + (innerReads ? "readOutput()" : "end") + ": the outer one's " +
                (keep ? "keepOutput()" : "readOutput()") + " fails, with the error" + how,
                none && outer.failed() && outer.failure().find(launch) != std::string::npos);
        }
      }
    }
    {
      // on a device of its own: Hooks::driverCall throws in a Queue's wait
      int throwAt = 0;  ///< the call that throws, from 1
      std::vector<std::string> log;
      CL::Hooks own = hooks;
      own.log = [&log](LogLevel, const std::string &message) { log.push_back(message); };
      const auto logged = [&log](const std::string &what) {
        return std::any_of(log.begin(), log.end(), [&what](const std::string &m) { return m.find(what) != std::string::npos; });
      };
      own.driverCall = [&throwAt](const std::function<void()> &call) {
        if (throwAt > 0 && --throwAt == 0) {
          throw std::runtime_error("the host's hook");
        }
        call();
      };
      const std::unique_ptr<CL::Device> device = recordingDevice(c.device, own);
      if (!device) {
        check("a device with a hook that throws" + suffix, false);
        return;
      }
      ChainChecks d(c.instance, *device, c.mode);
      for (const bool hookThrows : { true, false }) {
        ImageEffect::GPUImagePtr a;
        {
          CL::Queue queue(*device);
          a = d.fill(queue, 1);
          (hookThrows ? throwAt : gFailedFinishes) = 1;
        }
        gFailedFinishes = 0;
        const std::string what = hookThrows ? "the hook throws in a Queue's last wait" : "a Queue's last wait fails";
        CL::Queue other(*device);
        TestImage to(c.output, kOfxBitDepthFloat, kOfxImageComponentRGBA, c.bounds, 0);
        check(what + ": its image isn't available(), nor read back" + suffix,
              a && !a->available() && device->usable() && CL::readBack(*a, to, c.bounds) == Wait::Failed);
        {
          CL::RenderSession session(c.instance, other, c.mode);
          check("... nor given to a render" + suffix, !d.given(session, a) && session.failed());
        }
        const int released = gReleased;
        a.reset();
        check("... its memory is released, not given to the pool" + suffix, gReleased == released + 1);
      }
      for (const bool finishFails : { true, false }) {
        // in Queue::wait(): before the wait, or after a clFinish that failed (the small write of Device::usable())
        CL::Queue queue(*device);
        const ImageEffect::GPUImagePtr a = d.fill(queue, 1);
        (finishFails ? gFailedFinishes : gFailedStatus) = finishFails ? 1 : -5;
        throwAt = finishFails ? 2 : 1;
        bool thrown = false;
        try {
          queue.wait();
        } catch (const std::runtime_error &) {
          thrown = true;
        }
        std::string error;
        const Wait wait = queue.wait(&error);
        gFailedStatus = 0;
        check(std::string("the hook throws in wait(), ") + (finishFails ? "after clFinish failed" : "before a failed event is seen") +
                ": the next wait() has the error" + suffix,
              thrown && throwAt == 0 && wait == Wait::Failed && error.find(launch) != std::string::npos && queue.wait() == Wait::Done);
      }
      {
        log.clear();
        ImageEffect::GPUImagePtr a;
        {
          CL::Queue queue(*device);
          a = d.fill(queue, 1);
          gFailedStatus = -5;
          {
            CL::RenderSession session(c.instance, queue, c.mode);
            session.keepOutput();
          }
          gFailedStatus = 0;
          log.clear();
        }
        check("a Queue that ends with an error that nobody was told: logged" + suffix, logged(launch));
        CL::Queue other(*device);
        CL::RenderSession session(c.instance, other, c.mode);
        check("... and its images aren't given" + suffix, !d.given(session, a) && session.failed());
      }
      {
        CL::Queue queue(*device);
        const ImageEffect::GPUImagePtr a = d.fill(queue, 1);
        gFailedFinishes = 2;  // (the wait, and the small write on a new queue)
        const Wait wait = queue.wait();
        gFailedFinishes = 0;
        TestImage to(c.output, kOfxBitDepthFloat, kOfxImageComponentRGBA, c.bounds, 0);
        check("a broken device: wait() Failed, the image isn't available() nor read back" + suffix,
              wait == Wait::Failed && a && !a->available() && !device->usable() && CL::readBack(*a, to, c.bounds) == Wait::Failed);
      }
    }
  }

  /// the images kept on the device between renders, as Buffers and as Images, on device with its
  /// calls recorded
  void checkChains(CLTestInstance &instance, CL::Device &device, const CL::Hooks &hooks)
  {
    const int made = gMade, released = gReleased;
    const std::unique_ptr<CL::Device> recording = recordingDevice(device, hooks);
    check("the device again, with its calls recorded, for the chains", recording != nullptr);
    for (CL::RenderMode mode : { CL::RenderMode::Buffers, CL::RenderMode::Images }) {
      if (!recording || (mode == CL::RenderMode::Images && !device.info().imageSupport)) {
        skip(std::string("chains of OpenCL ") + modeName(mode));
        continue;
      }
      ChainChecks c(instance, *recording, mode);
      if (!c.program) {
        continue;
      }
      checkGainChain(c);
      checkKeptOutputs(c);
      checkChainMemory(c);
      checkOtherQueue(c);
      checkChainErrors(c, hooks);
    }
    if (recording) {
      recording->trimBufferPool();
      check("the chains: all the device memory released (" + std::to_string((gMade - made) - (gReleased - released)) + " left)",
            gMade - made == gReleased - released);
    }
  }

  ////////////////////////////////////////////////////////////////////////////////
  // Hooks::acceptSoftware (#409)

  /// Detail::chooseDevice() on made-up lists (no OpenCL needed): by default the first GPU, else the first
  /// device, or none if the devices that aren't GPUs are refused; an explicit device is that one, refused if
  /// it isn't a GPU and acceptSoftware is false.
  void checkChooseDevice()
  {
    auto info = [](int platform, int device, bool gpu) {
      CL::DeviceInfo d;
      d.platform = platform;
      d.device = device;
      d.gpu = gpu;
      d.name = gpu ? "gpu" : "cpu";
      return d;
    };
    const std::vector<CL::DeviceInfo> cpuThenGpu = { info(0, 0, false), info(1, 0, true), info(1, 1, true) };
    const std::vector<CL::DeviceInfo> cpuOnly = { info(0, 0, false), info(0, 1, false) };
    const std::size_t kNone = ~std::size_t(0);  // (the list's size: no device)
    // (not static: the cases point to the lists above)
    const struct {
      const char *what;
      const std::vector<CL::DeviceInfo> *devices;
      int platform, device;
      bool accept;
      std::size_t expected;
      bool refused;     ///< none because acceptSoftware refused a device that exists
      const char *why;  ///< in the reason when none
    } kCases[] = {
      { "default, a CPU then GPUs: the first GPU", &cpuThenGpu, -1, -1, true, 1, false, "" },
      { "default, a CPU then GPUs, acceptSoftware false: the first GPU", &cpuThenGpu, -1, -1, false, 1, false, "" },
      { "default, CPUs only: the first device", &cpuOnly, -1, -1, true, 0, false, "" },
      { "default, CPUs only, acceptSoftware false: none", &cpuOnly, -1, -1, false, kNone, true, "no GPU device" },
      { "the CPU (0, 0): that device", &cpuThenGpu, 0, 0, true, 0, false, "" },
      { "the CPU (0, 0), acceptSoftware false: refused", &cpuThenGpu, 0, 0, false, kNone, true,
        "is not a GPU, refused" },
      { "the GPU (1, 1), acceptSoftware false: that device", &cpuThenGpu, 1, 1, false, 2, false, "" },
      { "a device that doesn't exist (2, 0): none", &cpuThenGpu, 2, 0, false, kNone, false,
        "no OpenCL device 0 on platform 2" },
    };
    for (const auto &c : kCases) {
      const CL::Detail::DeviceChoice got = CL::Detail::chooseDevice(*c.devices, c.platform, c.device, c.accept);
      const std::size_t expected = c.expected == kNone ? c.devices->size() : c.expected;
      check(std::string("chooseDevice: ") + c.what,
            got.index == expected && got.refused == c.refused &&
            (c.expected != kNone || got.why.find(c.why) != std::string::npos));
    }
    const CL::Detail::DeviceChoice none = CL::Detail::chooseDevice({}, -1, -1, true);
    check("chooseDevice: no device: none", none.index == 0 && !none.refused && none.why == "no OpenCL device");
  }

  /// createDevice() with acceptSoftware false on this machine's devices: the default is a GPU, or none (the
  /// reason in *error, and a Warning through Hooks::log); each listed device that isn't a GPU is refused, each
  /// GPU is made; listDevices() lists the same devices.
  void checkAcceptSoftware(const std::vector<CL::DeviceInfo> &devices)
  {
    std::vector<std::pair<OFX::Host::LogLevel, std::string>> logged;
    CL::Hooks hooks;
    hooks.acceptSoftware = false;
    hooks.log = [&logged](OFX::Host::LogLevel level, const std::string &message) { logged.emplace_back(level, message); };
    check("acceptSoftware false: listDevices() lists the devices that aren't GPUs too",
          CL::listDevices(hooks).size() == devices.size());
    const bool anyGpu = std::any_of(devices.begin(), devices.end(), [](const CL::DeviceInfo &d) { return d.gpu; });
    std::string error;
    std::unique_ptr<CL::Device> device = CL::createDevice(hooks, -1, -1, &error);
    if (anyGpu) {
      check("acceptSoftware false, the default: a GPU device", device && device->info().gpu && error.empty());
    } else {
      check("acceptSoftware false, the default, no GPU device: none (" + error + "), a Warning",
            !device && error.find("no GPU device") != std::string::npos && !logged.empty() &&
            logged.back().first == OFX::Host::LogLevel::Warning && logged.back().second == "OpenCL: " + error);
    }
    device.reset();
    for (const CL::DeviceInfo &d : devices) {
      logged.clear();
      error.clear();
      std::unique_ptr<CL::Device> one = CL::createDevice(hooks, d.platform, d.device, &error);
      const std::string what = "acceptSoftware false, " + d.name + " (" + std::to_string(d.platform) + ", " +
                               std::to_string(d.device) + ")";
      if (d.gpu) {
        check(what + ", a GPU: made", one && one->info().name == d.name);
      } else {
        check(what + ", not a GPU: refused (" + error + "), a Warning",
              !one && error.find("is not a GPU, refused") != std::string::npos && !logged.empty() &&
              logged.back().first == OFX::Host::LogLevel::Warning);
      }
    }
  }

  ////////////////////////////////////////////////////////////////////////////////
  // a queue whose clFinish fails

  typedef int32_t (CHECKS_CLAPI *FinishFn)(void *);
  FinishFn gRealFinish = nullptr;
  int gFailFinishes = 0;  ///< how many of the next clFinish calls fail
  int32_t CHECKS_CLAPI failingFinish(void *queue)
  {
    if (gFailFinishes == 0) {
      return gRealFinish(queue);
    }
    --gFailFinishes;
    return -5;  // CL_OUT_OF_RESOURCES
  }

  typedef void *(CHECKS_CLAPI *CreateBufferFn)(void *, uint64_t, size_t, void *, int32_t *);
  CreateBufferFn gRealCreateBuffer = nullptr;
  int32_t gCreateBufferError = 0;  ///< the error of every clCreateBuffer, if not 0
  void *CHECKS_CLAPI failingCreateBuffer(void *context, uint64_t flags, size_t size, void *host, int32_t *error)
  {
    if (gCreateBufferError == 0) {
      return gRealCreateBuffer(context, flags, size, host, error);
    }
    *error = gCreateBufferError;
    return nullptr;
  }

  BufferCopyFn gRealSmallWrite = nullptr;
  int32_t gWriteBufferError = 0;  ///< the error of every clEnqueueWriteBuffer, if not 0
  int32_t CHECKS_CLAPI failingWriteBuffer(void *queue, void *mem, uint32_t blocking, size_t offset, size_t size,
                                          const void *data, uint32_t waits, const void *waitList, void *event)
  {
    return gWriteBufferError ? gWriteBufferError
                             : gRealSmallWrite(queue, mem, blocking, offset, size, data, waits, waitList, event);
  }

  void *openCLSymbol(const char *name)
  {
#if defined(_WIN32)
    HMODULE h = LoadLibraryA("OpenCL.dll");
    return h ? reinterpret_cast<void *>(GetProcAddress(h, name)) : nullptr;
#else
#if defined(__APPLE__)
    void *h = dlopen("/System/Library/Frameworks/OpenCL.framework/OpenCL", RTLD_NOW | RTLD_LOCAL);
#else
    void *h = dlopen("libOpenCL.so.1", RTLD_NOW | RTLD_LOCAL);
    if (!h) {
      h = dlopen("libOpenCL.so", RTLD_NOW | RTLD_LOCAL);
    }
#endif
    return h ? dlsym(h, name) : nullptr; // (left loaded)
#endif
  }

  /// ~Queue releases a queue whose clFinish failed instead of lending it again; the device stays usable()
  /// when only that clFinish fails (a passing shortage), and not when the small write on a new queue fails too
  /// #370.
  void checkFailedQueue()
  {
    CL::Hooks hooks;
    hooks.getProcAddress = [](const char *name) -> void * {
      if (std::strcmp(name, "clFinish") == 0) {
        gRealFinish = reinterpret_cast<FinishFn>(openCLSymbol(name));
        return gRealFinish ? reinterpret_cast<void *>(&failingFinish) : nullptr;
      }
      if (std::strcmp(name, "clCreateBuffer") == 0) {
        gRealCreateBuffer = reinterpret_cast<CreateBufferFn>(openCLSymbol(name));
        return gRealCreateBuffer ? reinterpret_cast<void *>(&failingCreateBuffer) : nullptr;
      }
      if (std::strcmp(name, "clEnqueueWriteBuffer") == 0) {
        gRealSmallWrite = reinterpret_cast<BufferCopyFn>(openCLSymbol(name));
        return gRealSmallWrite ? reinterpret_cast<void *>(&failingWriteBuffer) : nullptr;
      }
      return openCLSymbol(name);
    };
    int unusable = 0;  // (the log's messages)
    hooks.log = [&unusable](OFX::Host::LogLevel, const std::string &message) {
      unusable += message.find("unusable from now on") != std::string::npos;
    };
    std::unique_ptr<CL::Device> device = CL::createDevice(hooks);
    check("a device with a clFinish that can fail", device != nullptr);
    if (!device) {
      return;
    }
    void *failed = nullptr;
    {
      CL::Queue q(*device);
      failed = q.native();
      gFailFinishes = 1;
    }
    check("a queue whose clFinish failed: released, not given back", failed && device->queueCount() == 0);
    check("one clFinish that fails: the device still usable", device->usable() && unusable == 0);
    {
      CL::Queue q(*device);
      check("the next queue: a new one", q.native() && device->queueCount() == 1);
    }
    check("a queue whose clFinish worked: given back", device->queueCount() == 1);
    // CL_MEM_OBJECT_ALLOCATION_FAILURE, CL_OUT_OF_RESOURCES (which clFinish gives for a broken device)
    for (int32_t shortage : { -4, -5 }) {
      for (int32_t *error : { &gCreateBufferError, &gWriteBufferError }) {
        gFailFinishes = 2;  // (q.wait(), then ~Queue)
        *error = shortage;
        {
          CL::Queue q(*device);
          check("a clFinish that fails, then " + std::to_string(shortage) + " from " +
                  (error == &gCreateBufferError ? "clCreateBuffer" : "clEnqueueWriteBuffer") +
                  " in the small write: the device still usable",
                q.wait() == ImageEffect::GPUWaitResult::Failed && device->usable() && unusable == 0);
        }
        *error = 0;
      }
    }
    check("those queues released", gFailFinishes == 0 && device->queueCount() == 0);
    {
      CL::Queue q(*device);
      gFailFinishes = 2;
      check("a clFinish that fails on a new queue too: the device unusable", q.wait() == ImageEffect::GPUWaitResult::Failed && !device->usable());
      gFailFinishes = 1;
    }
    check("the device stays unusable, and is checked and logged once",
          !device->usable() && unusable == 1 && gFailFinishes == 0 && device->queueCount() == 0);
  }

} // namespace

int main()
{
  checkChooseDevice();
  {
    CL::Hooks none;
    none.getProcAddress = [](const char *) -> void * { return nullptr; };
    std::string error;
    const bool noDevice = !CL::createDevice(none, -1, -1, &error);
    check("a loader that finds nothing: no device (" + error + ")", noDevice && !error.empty());
    check("a loader that finds nothing: no device listed", CL::listDevices(none).empty());
  }

  CL::Hooks hooks;
  hooks.log = [](OFX::Host::LogLevel, const std::string &message) { std::printf("  %s\n", message.c_str()); };
  std::string error;
  const std::vector<CL::DeviceInfo> devices = CL::listDevices(hooks, &error);
  for (const CL::DeviceInfo &d : devices) {
    std::printf("  device %d.%d: %s (%s, %s, driver %s)%s%s, on %s (%s)\n", d.platform, d.device, d.name.c_str(),
                d.vendor.c_str(), d.version.c_str(), d.driverVersion.c_str(), d.gpu ? ", GPU" : "",
                d.imageSupport ? ", images" : "", d.platformName.c_str(), d.platformVersion.c_str());
  }
  std::unique_ptr<CL::Device> device = CL::createDevice(hooks, -1, -1, &error);
  if (!device) {
    skip("no OpenCL device (" + error + "): the device, copy and render checks");
  } else {
    check("listDevices: the device is listed", !devices.empty());
    checkAcceptSoftware(devices);
    check("createDevice(" + std::to_string(devices.back().platform) + ", " + std::to_string(devices.back().device) +
          "): that device", [&] {
            std::unique_ptr<CL::Device> last = CL::createDevice(hooks, devices.back().platform, devices.back().device);
            return last && last->info().name == devices.back().name;
          }());
    check("createDevice() of a device that doesn't exist: nullptr", !CL::createDevice(hooks, 99, 0));
    {
      CL::Queue a(*device);
      CL::Queue b(*device);
      check("two queues at once: two command queues", a.native() && b.native() && a.native() != b.native() &&
            device->queueCount() == 2);
    }
    {
      CL::Queue c(*device);
      check("a queue after they were given back: an idle one", c.native() && device->queueCount() == 2 && c.wait() == ImageEffect::GPUWaitResult::Done);
    }
    checkFailedQueue();
    PluginCache::useStdOFXPluginsLocation(false); // only OFX_PLUGIN_PATH
    CLTestHost host;
    ImageEffect::gImageEffectHost = &host;
    // the host can pass OpenCL Buffers and, if the device can, Images (a plug-in reads it in
    // kOfxActionDescribe)
    host.getProperties().setStringProperty(kOfxImageEffectPropOpenCLRenderSupported, "true");
    host.getProperties().setStringProperty(kOfxImageEffectPropOpenCLSupported, device->info().imageSupport ? "true" : "false");
    checkRenders(host, *device, hooks);
  }
  std::printf("openclRenderChecks: %d failure(s)\n", GPUChecks::gFailures);
  return GPUChecks::gFailures ? 1 : 0;
}
