// Copyright OpenFX and contributors to the OpenFX project.
// SPDX-License-Identifier: BSD-3-Clause

////////////////////////////////////////////////////////////////////////////////
/// cudaRenderChecks: checks of openfx::HostSupportCUDA (ofxhCUDADevice.h, ofxhCUDARender.h) and of
/// ImageEffect::GPURenderScope's CUDA arguments, on hostDemo's host classes.
/// - The default loader: whatever this machine has (a CUDA driver, or the reason there is none).
/// - A fake CUDA driver (a function table given by Hooks::getProcAddress, so these checks run on
///   any machine): its device memory is CPU memory, it checks that each call has the context it
///   needs and that each copy stays in its allocation, and its streams run the work enqueued on
///   them only when they are synchronized. On it: the loader (a missing function, cuInit failing),
///   the device list, createDevice() by index, ContextScope, the streams lent, reused, and
///   destroyed when they fail; the copies to device memory and back (all depths and components,
///   packed, padded and negative rowBytes, the host rows copied in place unless they are top down;
///   the render window only; an empty image; out of memory,
///   from cuMemAlloc and cuMemAllocAsync); and, with Support/Plugins/GPUGain from OFX_PLUGIN_PATH (any build: its CUDA
///   support is set on the instance, and a "kernel" of these checks stands for the plug-in's on
///   the fake device memory): chooseRenderMode(), the inArgs of Begin/Render/EndSequenceRender
///   (kOfxImageEffectPropCudaEnabled 1, kOfxImageEffectPropCudaStream only when the plug-in and
///   the host both support streams, the primary context current), the host's waits for the
///   stream (before reading back and before freeing the memory of images the plug-in released),
///   the precondition (the plug-in's or the host descriptor's "false"), a stray "needed" ("true"), and the CPU
///   retry after kOfxStatGPURenderFailed, a failed stream or an allocation failure; and the
///   comparison of the renders catches unwritten (NaN) output pixels, on the CPU and with CUDA
///   (for every GPU component: they share it, gpuRenderChecks.h); and two renders on separate
///   streams: with memory pools, the memory of one is allocated and freed on its stream
///   (cuMemAllocAsync, cuMemFreeAsync) and its end doesn't wait for the other's work; without them
///   (a driver before 11.2, or a device without them), cuMemAlloc and cuMemFree; the Device's memory
///   pool (Hooks::bufferPoolBytes): the sessions with a stream allocate from it, its release
///   threshold keeps the memory for the next renders, trimBufferPool(), destroyed with the Device,
///   and none when it can't be made (then cuMemAllocAsync); Hooks::floatOutputClearBits: a device
///   whose float outputs start as the NaN 0x7fc0cdcd (cuMemsetD32Async, or uploaded without it),
///   the other depths 0, and a render that leaves pixels unwritten reads them back with those bits.
///   And the images kept on the device between two renders (checkChains(), with and without memory
///   pools): six GPUGain renders in a row without an upload, a readback or a wait between them;
///   which outputs can be kept; what the work uses kept until the next wait, and the memory used
///   again on the same stream; an image read on another stream, and refused while that one has an
///   open session; every error told once by wait(), readOutput() or readBack(), whichever wait
///   found it; plug-ins without streams.
///   Without the plug-in, the render checks are skipped, unless OFXH_REQUIRE=1 (CI).
/// - A real CUDA device, if there is one: the copies (also with Hooks::floatOutputClearBits), and
///   GPUGain's CUDA render if it was built with CUDA (OFX_SUPPORTS_CUDARENDER), compared with the
///   expected pixels (also with Hooks::floatOutputClearBits), and the six renders in a row. Without a device or that build,
///   skipped, unless OFXH_REQUIRE_CUDA=1.
/// GPURenderScope itself (another instance, nested scopes of every API) is checked by
/// suiteHandleChecks (checkGPURenderScope()). All these checks are functional (#388, part 4 of
/// #361).
/// Exits with 1 if a check fails.

#include <algorithm>
#include <cstdint>
#include <cstdio>
#include <cstring>
#include <functional>
#include <map>
#include <memory>
#include <mutex>
#include <set>
#include <stdexcept>
#include <string>
#include <thread>
#include <vector>

#include "ofxCore.h"
#include "ofxImageEffect.h"
#include "ofxGPURender.h"

#include "ofxhCUDADevice.h"
#include "ofxhCUDARender.h"
#include "ofxhImageEffect.h"
#include "ofxhImageEffectAPI.h"
#include "ofxhParam.h"
#include "ofxhPluginCache.h"
#include "ofxhUtilities.h"
#include "hostDemoEffectInstance.h"
#include "hostDemoClipInstance.h"
#include "hostDemoHostDescriptor.h"
#include "gpuRenderChecks.h"
#include "../../src/cuda/ofxhCUDAFunctions.h"  // (internal: CUDASession::deviceCopy())

using namespace OFX::Host;
namespace CU = OFX::Host::CUDA;
using GPUChecks::check;
using GPUChecks::skip;
using GPUChecks::RenderResult;
using GPUChecks::TestImage;

namespace {

  ////////////////////////////////////////////////////////////////////////////////
  // the fake CUDA driver (the CUDA driver API of cuda.h, 64-bit)

  namespace Fake {

#if defined(_WIN32)
#define FAKE_CUDAAPI __stdcall
#else
#define FAKE_CUDAAPI
#endif
    typedef unsigned long long Ptr;  ///< CUdeviceptr
    const int kSuccess = 0, kInvalidValue = 1, kOutOfMemory = 2, kNotInitialized = 3, kNoDevice = 100,
              kInvalidDevice = 101, kInvalidContext = 201, kLaunchOutOfResources = 701;
    const int kLaunchFailed = 719;  ///< a sticky error
    const int kHost = 1, kDevice = 2;  ///< CUmemorytype

    /// CUDA_MEMCPY2D (cuda.h)
    struct Copy2D {
      size_t srcXInBytes, srcY;
      int srcMemoryType;
      const void *srcHost;
      Ptr srcDevice;
      void *srcArray;
      size_t srcPitch;
      size_t dstXInBytes, dstY;
      int dstMemoryType;
      void *dstHost;
      Ptr dstDevice;
      void *dstArray;
      size_t dstPitch;
      size_t WidthInBytes, Height;
    };
    static_assert(sizeof(Copy2D) == 128, "CUDA_MEMCPY2D is 128 bytes on 64-bit platforms");

    struct Stream {
      std::vector<std::function<void()>> pending;  ///< the work enqueued, run by cuStreamSynchronize
    };

    /// a call of the memory functions or of cuStreamSynchronize, in the order of the calls
    struct Call {
      std::string name;  ///< "cuMemAlloc", "cuMemFree", "cuMemAllocAsync", "cuMemAllocFromPoolAsync", "cuMemFreeAsync", "cuStreamSynchronize"
      void *stream;      ///< the stream of the call (nullptr for cuMemAlloc and cuMemFree)
    };

    struct State {
      std::mutex mutex;
      int deviceCount = 2;
      int initResult = kSuccess;
      bool failAlloc = false;  ///< cuMemAlloc and cuMemAllocAsync: CUDA_ERROR_OUT_OF_MEMORY
      int failSync = kSuccess;  ///< what cuStreamSynchronize returns (and then the work is dropped)
      bool failAfterWork = false;  ///< failSync only for a stream with work pending (a failed kernel)
      std::function<void()> onFailedSync;  ///< called once, by the next cuStreamSynchronize that fails, before it returns
      int failFree = kSuccess;     ///< what cuMemFree and cuMemFreeAsync return (the memory is freed anyway)
      bool pools = true;           ///< CU_DEVICE_ATTRIBUTE_MEMORY_POOLS_SUPPORTED
      int nullSyncs = 0;        ///< cuStreamSynchronize of the legacy default stream
      std::map<Ptr, std::vector<char>> memory;  ///< the live allocations, by address
      std::set<Stream *> streams;               ///< the live streams
      int allocs = 0, frees = 0, streamsCreated = 0, streamsDestroyed = 0, syncs = 0, retains = 0, releases = 0;
      int freedWhileBusy = 0;  ///< cuMemFree while a stream had work pending (a real one waits for it)
      int freedBeforeOwnWork = 0;  ///< cuMemFreeAsync while its stream had work pending (the host didn't wait)
      std::vector<std::string> log;  ///< the library's messages (hooks())
      std::vector<Call> calls;  ///< the memory calls and the synchronizations
      /// the copies ("cuMemcpy2DAsync HtoD", "DtoH", "DtoD"), the clears ("cuMemsetD8Async",
      /// "cuMemsetD32Async") and the
      /// synchronizations ("cuStreamSynchronize", also of the legacy default stream), in order
      std::vector<Call> transfers;
      int badCalls = 0;        ///< calls without the context they need, copies out of their allocation
      std::string missing;     ///< a function the loader doesn't find
      bool uuidV2 = false;     ///< offer cuDeviceGetUuid_v2 (driver 11.4+)
      int poolCreateResult = kSuccess;  ///< what cuMemPoolCreate returns
      int poolSetAttributeResult = kSuccess;  ///< what cuMemPoolSetAttribute returns
      int failPushes = 0;                     ///< the next cuCtxPushCurrent calls that fail
      std::map<char *, int> livePools;  ///< the live memory pools (cuMemPoolCreate), with their device
      int poolsCreated = 0, poolsDestroyed = 0, trims = 0;
      unsigned long long releaseThreshold = 0;  ///< the last CU_MEMPOOL_ATTR_RELEASE_THRESHOLD set
      int poolDevice = -1;                       ///< the location id of the last pool created
    };
    State g;
    char gContexts[4];  ///< the primary context of device d: &gContexts[d]
    thread_local std::vector<void *> tCurrent;  ///< the context stack of the thread

    void *current() { return tCurrent.empty() ? nullptr : tCurrent.back(); }
    bool hasContext()
    {
      if (current()) {
        return true;
      }
      ++g.badCalls;
      return false;
    }

    /// the live allocation that has [p, p + n), else nullptr
    char *at(Ptr p, size_t n)
    {
      auto it = g.memory.upper_bound(p);
      if (it == g.memory.begin()) {
        return nullptr;
      }
      --it;
      if (p + n > it->first + it->second.size()) {
        return nullptr;
      }
      return it->second.data() + (p - it->first);
    }

    void reset()
    {
      std::lock_guard<std::mutex> lock(g.mutex);
      g.deviceCount = 2;
      g.initResult = kSuccess;
      g.failAlloc = false;
      g.failSync = kSuccess;
      g.failAfterWork = false;
      g.failFree = kSuccess;
      g.pools = true;
      g.uuidV2 = false;
      g.poolCreateResult = kSuccess;
      g.poolSetAttributeResult = kSuccess;
      g.failPushes = 0;
      g.missing.clear();
    }

    /// the work pending on the streams
    size_t pending()
    {
      std::lock_guard<std::mutex> lock(g.mutex);
      size_t n = 0;
      for (Stream *s : g.streams) {
        n += s->pending.size();
      }
      return n;
    }

    void enqueue(void *stream, std::function<void()> work)
    {
      std::lock_guard<std::mutex> lock(g.mutex);
      static_cast<Stream *>(stream)->pending.push_back(std::move(work));
    }

    int FAKE_CUDAAPI init(unsigned) { return g.initResult; }
    int FAKE_CUDAAPI driverGetVersion(int *v) { *v = 12040; return kSuccess; }
    int FAKE_CUDAAPI deviceGetCount(int *n) { *n = g.deviceCount; return g.initResult; }
    int FAKE_CUDAAPI deviceGet(int *d, int ordinal)
    {
      if (ordinal < 0 || ordinal >= g.deviceCount) {
        return kInvalidDevice;
      }
      *d = ordinal;
      return kSuccess;
    }
    int FAKE_CUDAAPI deviceGetName(char *name, int len, int d)
    {
      std::snprintf(name, static_cast<size_t>(len), "Fake CUDA device %d", d);
      return kSuccess;
    }
    int FAKE_CUDAAPI deviceTotalMem(size_t *bytes, int d) { *bytes = (size_t(1) << 30) * static_cast<size_t>(d + 1); return kSuccess; }
    int FAKE_CUDAAPI deviceGetAttribute(int *v, int attribute, int d)
    {
      switch (attribute) {
      case 75: *v = 8; break;      // CU_DEVICE_ATTRIBUTE_COMPUTE_CAPABILITY_MAJOR
      case 76: *v = 6; break;      // _MINOR
      case 33: *v = d + 1; break;  // CU_DEVICE_ATTRIBUTE_PCI_BUS_ID
      case 34: *v = 0; break;      // _PCI_DEVICE_ID
      case 50: *v = 0; break;      // _PCI_DOMAIN_ID
      case 115: *v = g.pools ? 1 : 0; break;  // _MEMORY_POOLS_SUPPORTED
      default: return kInvalidValue;
      }
      return kSuccess;
    }
    int FAKE_CUDAAPI deviceGetUuid(unsigned char *uuid, int d)
    {
      for (int i = 0; i < 16; ++i) {
        uuid[i] = static_cast<unsigned char>(i == 0 ? 0xA0 + d : i * 0x11);
      }
      return kSuccess;
    }
    /// (the MIG-aware v2: another UUID, to see which one the library takes)
    int FAKE_CUDAAPI deviceGetUuidV2(unsigned char *uuid, int d)
    {
      deviceGetUuid(uuid, d);
      uuid[0] = static_cast<unsigned char>(0xB0 + d);
      return kSuccess;
    }
    int FAKE_CUDAAPI primaryCtxRetain(void **ctx, int d)
    {
      *ctx = &gContexts[d];
      ++g.retains;
      return kSuccess;
    }
    int FAKE_CUDAAPI primaryCtxRelease(int) { ++g.releases; return kSuccess; }
    int FAKE_CUDAAPI ctxPushCurrent(void *ctx)
    {
      if (!ctx) {
        return kInvalidContext;
      }
      {
        std::lock_guard<std::mutex> lock(g.mutex);
        if (g.failPushes > 0) {
          --g.failPushes;
          return kInvalidContext;
        }
      }
      tCurrent.push_back(ctx);
      return kSuccess;
    }
    int FAKE_CUDAAPI ctxPopCurrent(void **ctx)
    {
      if (tCurrent.empty()) {
        return kInvalidContext;
      }
      if (ctx) {
        *ctx = tCurrent.back();
      }
      tCurrent.pop_back();
      return kSuccess;
    }
    int FAKE_CUDAAPI streamCreate(void **stream, unsigned flags)
    {
      std::lock_guard<std::mutex> lock(g.mutex);
      if (!hasContext() || flags != 1) {  // (CU_STREAM_NON_BLOCKING)
        ++g.badCalls;
        return kInvalidValue;
      }
      Stream *s = new Stream;
      g.streams.insert(s);
      ++g.streamsCreated;
      *stream = s;
      return kSuccess;
    }
    int FAKE_CUDAAPI streamSynchronize(void *stream)
    {
      std::vector<std::function<void()>> work;
      int failed = kSuccess;
      std::function<void()> onFailed;
      {
        std::lock_guard<std::mutex> lock(g.mutex);
        Stream *s = static_cast<Stream *>(stream);
        if (!hasContext()) {
          return kInvalidContext;
        }
        g.transfers.push_back({ "cuStreamSynchronize", s });
        if (!s) {
          ++g.nullSyncs;  // (the legacy default stream: its copies ran at once)
          return kSuccess;
        }
        if (!g.streams.count(s)) {
          ++g.badCalls;
          return kInvalidValue;
        }
        ++g.syncs;
        g.calls.push_back({ "cuStreamSynchronize", s });
        const bool busy = !s->pending.empty();
        work.swap(s->pending);
        if (g.failSync != kSuccess && (busy || !g.failAfterWork)) {
          failed = g.failSync;  // (the work is dropped, as after a failed launch)
          onFailed.swap(g.onFailedSync);
        }
      }
      if (failed != kSuccess) {
        if (onFailed) {
          onFailed();
        }
        return failed;
      }
      for (const auto &w : work) {
        w();
      }
      return kSuccess;
    }
    int FAKE_CUDAAPI streamDestroy(void *stream)
    {
      std::lock_guard<std::mutex> lock(g.mutex);
      Stream *s = static_cast<Stream *>(stream);
      if (!hasContext() || !g.streams.erase(s)) {
        return kInvalidValue;
      }
      delete s;
      ++g.streamsDestroyed;
      return kSuccess;
    }
    /// cuMemAlloc and cuMemAllocAsync, with g.mutex held
    int allocate(Ptr *p, size_t bytes)
    {
      if (bytes == 0) {
        return kInvalidValue;
      }
      if (g.failAlloc) {
        return kOutOfMemory;
      }
      std::vector<char> m(bytes, static_cast<char>(0xEE));
      const Ptr a = static_cast<Ptr>(reinterpret_cast<uintptr_t>(m.data()));
      g.memory[a].swap(m);
      ++g.allocs;
      *p = a;
      return kSuccess;
    }
    int FAKE_CUDAAPI memAlloc(Ptr *p, size_t bytes)
    {
      std::lock_guard<std::mutex> lock(g.mutex);
      if (!hasContext()) {
        return kInvalidContext;
      }
      g.calls.push_back({ "cuMemAlloc", nullptr });
      return allocate(p, bytes);
    }
    /// a real cuMemFree waits for the work of every stream of the device: freedWhileBusy counts the
    /// streams it would wait for
    int FAKE_CUDAAPI memFree(Ptr p)
    {
      std::lock_guard<std::mutex> lock(g.mutex);
      if (!hasContext() || !g.memory.erase(p)) {
        return kInvalidValue;
      }
      g.calls.push_back({ "cuMemFree", nullptr });
      for (Stream *s : g.streams) {
        g.freedWhileBusy += s->pending.empty() ? 0 : 1;
      }
      ++g.frees;
      return g.failFree;
    }
    /// the stream-ordered allocator (driver 11.2+), on a stream of the library (it passes no other)
    int FAKE_CUDAAPI memAllocAsync(Ptr *p, size_t bytes, void *stream)
    {
      std::lock_guard<std::mutex> lock(g.mutex);
      if (!hasContext()) {
        return kInvalidContext;
      }
      Stream *s = static_cast<Stream *>(stream);
      if (!g.pools || !g.streams.count(s)) {
        ++g.badCalls;
        return kInvalidValue;
      }
      g.calls.push_back({ "cuMemAllocAsync", s });
      return allocate(p, bytes);
    }
    /// freed after the work pending on stream, which it waits for alone (no other stream's)
    int FAKE_CUDAAPI memFreeAsync(Ptr p, void *stream)
    {
      std::lock_guard<std::mutex> lock(g.mutex);
      if (!hasContext()) {
        return kInvalidContext;
      }
      Stream *s = static_cast<Stream *>(stream);
      if (!g.pools || !g.streams.count(s) || !g.memory.count(p)) {
        ++g.badCalls;
        return kInvalidValue;
      }
      g.calls.push_back({ "cuMemFreeAsync", s });
      ++g.frees;
      g.freedBeforeOwnWork += s->pending.empty() ? 0 : 1;
      if (s->pending.empty()) {
        g.memory.erase(p);
      } else {
        s->pending.push_back([p] {
          std::lock_guard<std::mutex> l(g.mutex);
          g.memory.erase(p);
        });
      }
      return g.failFree;
    }
    /// CUmemPoolProps (cuda.h)
    struct PoolProps {
      int allocType, handleTypes, locationType, locationId;
      void *win32SecurityAttributes;
      unsigned char reserved[64];
    };
    static_assert(sizeof(PoolProps) == 88, "CUmemPoolProps is 88 bytes on 64-bit platforms");
    /// a memory pool of a device (pinned device memory, no export handles)
    int FAKE_CUDAAPI memPoolCreate(void **pool, const PoolProps *props)
    {
      std::lock_guard<std::mutex> lock(g.mutex);
      if (!hasContext() || !props || props->allocType != 1 || props->handleTypes != 0 || props->locationType != 1 ||
          props->locationId < 0 || props->locationId >= g.deviceCount) {
        ++g.badCalls;
        return kInvalidValue;
      }
      if (g.poolCreateResult != kSuccess) {
        return g.poolCreateResult;
      }
      char *p = new char;
      g.livePools[p] = props->locationId;
      ++g.poolsCreated;
      g.poolDevice = props->locationId;
      *pool = p;
      return kSuccess;
    }
    int FAKE_CUDAAPI memPoolDestroy(void *pool)
    {
      std::lock_guard<std::mutex> lock(g.mutex);
      if (!hasContext() || !g.livePools.erase(static_cast<char *>(pool))) {
        ++g.badCalls;
        return kInvalidValue;
      }
      delete static_cast<char *>(pool);
      ++g.poolsDestroyed;
      return kSuccess;
    }
    /// CU_MEMPOOL_ATTR_RELEASE_THRESHOLD (4) only, a cuuint64_t
    int FAKE_CUDAAPI memPoolSetAttribute(void *pool, int attribute, void *value)
    {
      std::lock_guard<std::mutex> lock(g.mutex);
      if (!hasContext() || !g.livePools.count(static_cast<char *>(pool)) || attribute != 4 || !value) {
        ++g.badCalls;
        return kInvalidValue;
      }
      if (g.poolSetAttributeResult != kSuccess) {
        return g.poolSetAttributeResult;
      }
      g.releaseThreshold = *static_cast<unsigned long long *>(value);
      return kSuccess;
    }
    int FAKE_CUDAAPI memPoolTrimTo(void *pool, size_t keep)
    {
      std::lock_guard<std::mutex> lock(g.mutex);
      if (!hasContext() || !g.livePools.count(static_cast<char *>(pool)) || keep != 0) {
        ++g.badCalls;
        return kInvalidValue;
      }
      ++g.trims;
      return kSuccess;
    }
    /// cuMemAllocAsync from a pool of cuMemPoolCreate
    int FAKE_CUDAAPI memAllocFromPoolAsync(Ptr *p, size_t bytes, void *pool, void *stream)
    {
      std::lock_guard<std::mutex> lock(g.mutex);
      if (!hasContext()) {
        return kInvalidContext;
      }
      Stream *s = static_cast<Stream *>(stream);
      const auto it = g.livePools.find(static_cast<char *>(pool));
      // (the pool of the current context's device: &gContexts[d])
      if (it == g.livePools.end() || !g.streams.count(s) || static_cast<char *>(current()) != &gContexts[it->second]) {
        ++g.badCalls;
        return kInvalidValue;
      }
      g.calls.push_back({ "cuMemAllocFromPoolAsync", s });
      return allocate(p, bytes);
    }
    int copy2D(const Copy2D *c);
    /// on stream, after the work pending there (a copy of the descriptor); at once on the legacy
    /// default stream
    int FAKE_CUDAAPI memcpy2DAsync(const Copy2D *c, void *stream)
    {
      {
        std::lock_guard<std::mutex> lock(g.mutex);
        if (!hasContext()) {
          return kInvalidContext;
        }
        Stream *s = static_cast<Stream *>(stream);
        if (s && !g.streams.count(s)) {
          ++g.badCalls;
          return kInvalidValue;
        }
        g.transfers.push_back({ c->srcMemoryType == kHost   ? "cuMemcpy2DAsync HtoD"
                                : c->dstMemoryType == kHost ? "cuMemcpy2DAsync DtoH"
                                                            : "cuMemcpy2DAsync DtoD",
                                s });
        // (the host side, for GPUChecks::checkHostRows())
        if (c->srcMemoryType == kHost) {
          GPUChecks::gUpload = { c->srcHost, c->srcPitch };
        }
        if (c->dstMemoryType == kHost) {
          GPUChecks::gReadback = { c->dstHost, c->dstPitch };
        }
        if (s && !s->pending.empty()) {
          const Copy2D copy = *c;
          s->pending.push_back([copy] { copy2D(&copy); });
          return kSuccess;
        }
      }
      return copy2D(c);
    }
    int copy2D(const Copy2D *c)
    {
      std::lock_guard<std::mutex> lock(g.mutex);
      for (size_t y = 0; y < c->Height; ++y) {
        const char *src = c->srcMemoryType == kHost
          ? static_cast<const char *>(c->srcHost) + (c->srcY + y) * c->srcPitch + c->srcXInBytes
          : c->srcMemoryType == kDevice ? at(c->srcDevice + (c->srcY + y) * c->srcPitch + c->srcXInBytes, c->WidthInBytes)
                                        : nullptr;
        char *dst = c->dstMemoryType == kHost
          ? static_cast<char *>(c->dstHost) + (c->dstY + y) * c->dstPitch + c->dstXInBytes
          : c->dstMemoryType == kDevice ? at(c->dstDevice + (c->dstY + y) * c->dstPitch + c->dstXInBytes, c->WidthInBytes)
                                        : nullptr;
        if (!src || !dst || (c->srcMemoryType == kHost && c->dstMemoryType == kHost)) {
          ++g.badCalls;
          return kInvalidValue;
        }
        std::memcpy(dst, src, c->WidthInBytes);
      }
      return kSuccess;
    }

    /// cuMemsetD8Async: on stream, after the work pending there; at once on the legacy default stream
    int FAKE_CUDAAPI memsetD8Async(Ptr p, unsigned char value, size_t n, void *stream)
    {
      std::lock_guard<std::mutex> lock(g.mutex);
      if (!hasContext()) {
        return kInvalidContext;
      }
      Stream *s = static_cast<Stream *>(stream);
      char *dst = at(p, n);
      if ((s && !g.streams.count(s)) || !dst) {
        ++g.badCalls;
        return kInvalidValue;
      }
      g.transfers.push_back({ "cuMemsetD8Async", s });
      if (s && !s->pending.empty()) {
        s->pending.push_back([dst, value, n] { std::memset(dst, value, n); });
      } else {
        std::memset(dst, value, n);
      }
      return kSuccess;
    }

    /// cuMemsetD32Async: n 32-bit elements of value (in memory order: the driver's little-endian
    /// devices), as cuMemsetD8Async
    int FAKE_CUDAAPI memsetD32Async(Ptr p, unsigned int value, size_t n, void *stream)
    {
      std::lock_guard<std::mutex> lock(g.mutex);
      if (!hasContext()) {
        return kInvalidContext;
      }
      Stream *s = static_cast<Stream *>(stream);
      char *dst = at(p, n * 4);
      if ((s && !g.streams.count(s)) || !dst || p % 4 != 0) {
        ++g.badCalls;
        return kInvalidValue;
      }
      g.transfers.push_back({ "cuMemsetD32Async", s });
      const auto set = [dst, value, n] {
        for (size_t i = 0; i < n; ++i) {
          std::memcpy(dst + 4 * i, &value, 4);
        }
      };
      if (s && !s->pending.empty()) {
        s->pending.push_back(set);
      } else {
        set();
      }
      return kSuccess;
    }

    /// Hooks::getProcAddress: the exported names of the driver (cuda.h maps cuMemAlloc to
    /// cuMemAlloc_v2...); nothing for the legacy ones
    void *getProcAddress(const char *name)
    {
      static const std::map<std::string, void *> functions = {
        { "cuInit", reinterpret_cast<void *>(&init) },
        { "cuDriverGetVersion", reinterpret_cast<void *>(&driverGetVersion) },
        { "cuDeviceGetCount", reinterpret_cast<void *>(&deviceGetCount) },
        { "cuDeviceGet", reinterpret_cast<void *>(&deviceGet) },
        { "cuDeviceGetName", reinterpret_cast<void *>(&deviceGetName) },
        { "cuDeviceTotalMem_v2", reinterpret_cast<void *>(&deviceTotalMem) },
        { "cuDeviceGetAttribute", reinterpret_cast<void *>(&deviceGetAttribute) },
        { "cuDeviceGetUuid", reinterpret_cast<void *>(&deviceGetUuid) },
        { "cuDevicePrimaryCtxRetain", reinterpret_cast<void *>(&primaryCtxRetain) },
        { "cuDevicePrimaryCtxRelease_v2", reinterpret_cast<void *>(&primaryCtxRelease) },
        { "cuCtxPushCurrent_v2", reinterpret_cast<void *>(&ctxPushCurrent) },
        { "cuCtxPopCurrent_v2", reinterpret_cast<void *>(&ctxPopCurrent) },
        { "cuStreamCreate", reinterpret_cast<void *>(&streamCreate) },
        { "cuStreamSynchronize", reinterpret_cast<void *>(&streamSynchronize) },
        { "cuStreamDestroy_v2", reinterpret_cast<void *>(&streamDestroy) },
        { "cuMemAlloc_v2", reinterpret_cast<void *>(&memAlloc) },
        { "cuMemFree_v2", reinterpret_cast<void *>(&memFree) },
        { "cuMemcpy2DAsync_v2", reinterpret_cast<void *>(&memcpy2DAsync) },
        { "cuMemsetD8Async", reinterpret_cast<void *>(&memsetD8Async) },
        { "cuMemsetD32Async", reinterpret_cast<void *>(&memsetD32Async) },
        { "cuMemAllocAsync", reinterpret_cast<void *>(&memAllocAsync) },
        { "cuMemFreeAsync", reinterpret_cast<void *>(&memFreeAsync) },
        { "cuMemPoolCreate", reinterpret_cast<void *>(&memPoolCreate) },
        { "cuMemPoolDestroy", reinterpret_cast<void *>(&memPoolDestroy) },
        { "cuMemPoolSetAttribute", reinterpret_cast<void *>(&memPoolSetAttribute) },
        { "cuMemPoolTrimTo", reinterpret_cast<void *>(&memPoolTrimTo) },
        { "cuMemAllocFromPoolAsync", reinterpret_cast<void *>(&memAllocFromPoolAsync) },
      };
      if (g.missing == name) {
        return nullptr;
      }
      if (std::strcmp(name, "cuDeviceGetUuid_v2") == 0) {
        return g.uuidV2 ? reinterpret_cast<void *>(&deviceGetUuidV2) : nullptr;
      }
      auto it = functions.find(name);
      return it == functions.end() ? nullptr : it->second;
    }

    CU::Hooks hooks()
    {
      CU::Hooks h;
      h.getProcAddress = &getProcAddress;
      h.log = [](LogLevel, const std::string &message) {
        std::printf("  %s\n", message.c_str());
        std::lock_guard<std::mutex> lock(g.mutex);
        g.log.push_back(message);
      };
      return h;
    }

    /// a device of the fake driver that reports no memory pools: cuMemAlloc and cuMemFree
    std::unique_ptr<CU::Device> deviceWithoutPools()
    {
      g.pools = false;
      std::unique_ptr<CU::Device> d = CU::createDevice(hooks(), 0);
      g.pools = true;
      return d;
    }

    /// device and noPools (deviceWithoutPools()), for the checks of both allocators; a failed
    /// check, and device alone, if noPools is null
    std::vector<CU::Device *> withAndWithoutPools(CU::Device &device, const std::unique_ptr<CU::Device> &noPools)
    {
      check("a device of the fake driver without memory pools", noPools != nullptr);
      std::vector<CU::Device *> v = { &device };
      if (noPools) {
        v.push_back(noPools.get());
      }
      return v;
    }

    /// the function that allocates the memory of a session with a stream on device: cuMemAlloc
    /// without the stream-ordered allocator, cuMemAllocFromPoolAsync with the Device's pool,
    /// cuMemAllocAsync without one
    std::string allocFunction(const CU::Device &device)
    {
      return !device.streamOrderedMemory() ? "cuMemAlloc" : device.memoryPool() ? "cuMemAllocFromPoolAsync" : "cuMemAllocAsync";
    }

    /// a message of the library since log was cleared starts with prefix
    bool logged(const std::string &prefix)
    {
      std::lock_guard<std::mutex> lock(g.mutex);
      for (const std::string &m : g.log) {
        if (m.compare(0, prefix.size(), prefix) == 0) {
          return true;
        }
      }
      return false;
    }

  } // Fake

  ////////////////////////////////////////////////////////////////////////////////
  // the host

  class CUDATestInstance;

  /// hostDemo's clip; during a CUDA render, getImage() returns the session's images
  class CUDATestClip : public MyHost::MyClipInstance {
  public:
    CUDATestClip(CUDATestInstance *effect, ImageEffect::ClipDescriptor *desc);
    ImageEffect::Image *getImage(OfxTime time, const OfxRectD *optionalBounds) override;
  private:
    CUDATestInstance *_cuEffect;
  };

  /// the CUDA inArgs of an action
  struct GPUArgs {
    std::string action;
    int enabled = -1;
    bool hasStream = false;  ///< kOfxImageEffectPropCudaStream is set
    void *stream = nullptr;
    void *context = nullptr; ///< the fake driver's current context during the action
    bool operator==(const GPUArgs &o) const
    {
      return action == o.action && enabled == o.enabled && hasStream == o.hasStream && stream == o.stream &&
        context == o.context;
    }
  };

  /// the expected inArgs of Begin, Render and EndSequenceRender
  std::vector<GPUArgs> expectedArgs(int enabled, bool hasStream, void *stream, void *context)
  {
    std::vector<GPUArgs> v(3);
    const char *actions[] = { kOfxImageEffectActionBeginSequenceRender, kOfxImageEffectActionRender,
                              kOfxImageEffectActionEndSequenceRender };
    for (int i = 0; i < 3; ++i) {
      v[i].action = actions[i];
      v[i].enabled = enabled;
      v[i].hasStream = hasStream;
      v[i].stream = stream;
      v[i].context = context;
    }
    return v;
  }

  /// what the actions with kOfxImageEffectPropCudaEnabled 1 do
  enum class Actions {
    Plugin,      ///< the plug-in's (a real device)
    FakeKernel   ///< the checks' "kernel" on the fake device memory, as a CUDA plug-in would
  };

  /// hostDemo's instance: records the CUDA inArgs of Begin/Render/EndSequenceRender
  class CUDATestInstance : public MyHost::MyEffectInstance {
  public:
    CU::RenderSession *session = nullptr;
    std::vector<GPUArgs> args;
    Actions cudaActions = Actions::Plugin;
    ImageEffect::GPUImagePtr keptInput;  ///< the source, in a session, instead of hostDemo's

    CUDATestInstance(ImageEffect::ImageEffectPlugin *plugin, ImageEffect::Descriptor &desc, const std::string &context)
      : MyHost::MyEffectInstance(plugin, desc, context) {}

    ImageEffect::ClipInstance *newClipInstance(ImageEffect::Instance *, ImageEffect::ClipDescriptor *descriptor, int) override
    {
      return new CUDATestClip(this, descriptor);
    }

    OfxStatus mainEntry(const char *action, const void *handle, Property::Set *inArgs, Property::Set *outArgs) override
    {
      if (inArgs && (std::strcmp(action, kOfxImageEffectActionBeginSequenceRender) == 0 ||
                     std::strcmp(action, kOfxImageEffectActionRender) == 0 ||
                     std::strcmp(action, kOfxImageEffectActionEndSequenceRender) == 0)) {
        GPUArgs a;
        a.action = action;
        a.enabled = inArgs->getIntProperty(kOfxImageEffectPropCudaEnabled);
        // "This property will only be set if the host and plug-in both support CUDA streams"
        a.hasStream = inArgs->fetchProperty(kOfxImageEffectPropCudaStream) != nullptr;
        a.stream = a.hasStream ? inArgs->getPointerProperty(kOfxImageEffectPropCudaStream) : nullptr;
        a.context = Fake::current();
        args.push_back(a);
        if (a.enabled == 1 && cudaActions == Actions::FakeKernel) {
          return std::strcmp(action, kOfxImageEffectActionRender) == 0 ? fakeKernel(*inArgs, a.stream) : kOfxStatOK;
        }
      }
      return MyHost::MyEffectInstance::mainEntry(action, handle, inArgs, outArgs);
    }

  private:
    /// GPUGain's render with scale 0.5, as its CUDA kernel: output = source times (0.5, 0.5, 0.5,
    /// 1) over the render window, float RGBA, on the device memory of the images (CPU memory of
    /// the fake driver). With a stream, the work is enqueued on it, and the action returns
    /// without waiting ("the plug-in SHOULD NOT wait for final asynchronous operations to
    /// complete before returning from the render action"); without one, it runs now ("the
    /// plug-in SHOULD ensure that any asynchronous operations it enqueues have completed before
    /// returning"). Either way the images are released before returning. Without a source:
    /// kOfxStatGPURenderFailed, as GPUGain's GPU paths.
    OfxStatus fakeKernel(Property::Set &inArgs, void *stream)
    {
      OfxRectI w;
      inArgs.getIntPropertyN(kOfxImageEffectPropRenderWindow, &w.x1, 4);
      ImageEffect::ClipInstance *sourceClip = getClip(kOfxImageEffectSimpleSourceClipName);
      ImageEffect::Image *out = getClip(kOfxImageEffectOutputClipName)->getImage(0., nullptr);
      ImageEffect::Image *in = sourceClip->getConnected() ? sourceClip->getImage(0., nullptr) : nullptr;
      OfxStatus st = kOfxStatOK;
      if (!out || !in) {
        st = out ? kOfxStatGPURenderFailed : kOfxStatFailed;
      } else if (out->getStringProperty(kOfxImageEffectPropPixelDepth) != kOfxBitDepthFloat ||
                 out->getStringProperty(kOfxImageEffectPropComponents) != kOfxImageComponentRGBA) {
        st = kOfxStatGPURenderFailed;
      } else {
        float *o = static_cast<float *>(out->getPointerProperty(kOfxImagePropData));
        const float *s = static_cast<const float *>(in->getPointerProperty(kOfxImagePropData));
        const OfxRectI ob = out->getBounds(), ib = in->getBounds();
        const int orow = out->getIntProperty(kOfxImagePropRowBytes) / 4, irow = in->getIntProperty(kOfxImagePropRowBytes) / 4;
        auto work = [o, s, ob, ib, orow, irow, w] {
          for (int y = w.y1; y < w.y2; ++y) {
            for (int x = w.x1; x < w.x2; ++x) {
              for (int c = 0; c < 4; ++c) {
                o[(y - ob.y1) * orow + (x - ob.x1) * 4 + c] = (c < 3 ? 0.5f : 1.f) * s[(y - ib.y1) * irow + (x - ib.x1) * 4 + c];
              }
            }
          }
        };
        if (stream) {
          Fake::enqueue(stream, work);
        } else {
          work();
        }
      }
      if (in) {
        in->releaseReference();
      }
      if (out) {
        out->releaseReference();
      }
      return st;
    }
  };

  CUDATestClip::CUDATestClip(CUDATestInstance *effect, ImageEffect::ClipDescriptor *desc)
    : MyHost::MyClipInstance(effect, desc), _cuEffect(effect) {}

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

  ImageEffect::Image *CUDATestClip::getImage(OfxTime time, const OfxRectD *optionalBounds)
  {
    if (_cuEffect->session && _cuEffect->keptInput && !isOutput()) {
      ImageEffect::Image *image = new KeptInput(*this, _cuEffect->keptInput, _cuEffect->keptInput->bounds());
      ImageEffect::Image *given = _cuEffect->session->getImage(*this, image);
      image->releaseReference();
      return given;
    }
    ImageEffect::Image *image = MyHost::MyClipInstance::getImage(time, optionalBounds);
    if (!_cuEffect->session) {
      return image;
    }
    ImageEffect::Image *copy = _cuEffect->session->getImage(*this, image);
    if (image) {
      image->releaseReference();
    }
    return copy;
  }

  class CUDATestHost : public MyHost::Host {
  public:
    ImageEffect::Instance *newInstance(void *, ImageEffect::ImageEffectPlugin *plugin, ImageEffect::Descriptor &desc,
                                       const std::string &context) override
    {
      return new CUDATestInstance(plugin, desc, context);
    }
  };

  /// a render of instance (GPUGain with scale 0.5, GPUChecks::renderGPUGain()) with source input:
  /// with CUDA on device if cuda, else on the CPU
  RenderResult render(CUDATestInstance &instance, CU::Device &device, bool cuda, const std::string &input,
                      bool halfWindow = false)
  {
    instance.args.clear();
    return GPUChecks::renderGPUGain(instance, input, halfWindow,
                                    [&](MyHost::MyClipInstance &output, ImageEffect::Image &outputImage, const OfxRectI &window,
                                        const std::function<OfxStatus()> &actions, RenderResult &result) {
      if (!cuda) {
        GPUChecks::runOnCPU(output, outputImage, window, actions, result);
        return;
      }
      CU::Stream stream(device);
      CU::RenderSession session(instance, stream);
      GPUChecks::runInSession(session, instance.session, instance, output, outputImage, window, actions, result,
                              &CU::gpuFailed, &CU::cpuRetryAllowed);
    }, device.hooks().floatOutputClearBits);
  }

  ////////////////////////////////////////////////////////////////////////////////
  // the checks

  /// the loader and the device list, on the fake driver
  /// #388 (part 4 of #361).
  void checkLoader()
  {
    {
      CU::Hooks none;
      none.getProcAddress = [](const char *) -> void * { return nullptr; };
      std::string error;
      const bool noDevice = !CU::createDevice(none, -1, &error);
      check("a loader that finds nothing: no device (" + error + ")", noDevice && error == "cuInit not found");
      check("a loader that finds nothing: no device listed", CU::listDevices(none).empty());
    }
    {
      Fake::g.missing = "cuMemcpy2DAsync_v2";
      std::string error;
      check("a driver without cuMemcpy2DAsync_v2: no device",
            !CU::createDevice(Fake::hooks(), -1, &error) && error == "cuMemcpy2DAsync_v2 not found");
      Fake::reset();
    }
    {
      // the stream-ordered allocator is optional: a driver without it (before 11.2), or a device
      // without memory pools, still gives a device, which uses cuMemAlloc and cuMemFree
      std::unique_ptr<CU::Device> pools = CU::createDevice(Fake::hooks());
      Fake::g.missing = "cuMemFreeAsync";
      std::unique_ptr<CU::Device> noAsync = CU::createDevice(Fake::hooks());
      Fake::reset();
      Fake::g.pools = false;
      std::unique_ptr<CU::Device> noPools = CU::createDevice(Fake::hooks());
      Fake::reset();
      check("the driver and the device have memory pools: streamOrderedMemory()", pools && pools->streamOrderedMemory());
      check("a driver without cuMemFreeAsync: a device, without streamOrderedMemory()",
            noAsync && !noAsync->streamOrderedMemory());
      check("a device without CU_DEVICE_ATTRIBUTE_MEMORY_POOLS_SUPPORTED: no streamOrderedMemory()",
            noPools && !noPools->streamOrderedMemory());
    }
    {
      Fake::g.initResult = Fake::kNoDevice;
      std::string error;
      const std::vector<CU::DeviceInfo> none = CU::listDevices(Fake::hooks(), &error);
      check("cuInit fails: no device listed, and why (" + error + ")",
            none.empty() && error == "cuInit: CUDA_ERROR_NO_DEVICE (100)");
      Fake::g.initResult = Fake::kNotInitialized;
      check("cuInit fails: no device created", !CU::createDevice(Fake::hooks()));
      Fake::reset();
      Fake::g.deviceCount = 0;
      check("no device: \"no CUDA device\"", [] {
        std::string e;
        return CU::listDevices(Fake::hooks(), &e).empty() && e == "no CUDA device";
      }());
      Fake::reset();
    }
    std::string error;
    const std::vector<CU::DeviceInfo> devices = CU::listDevices(Fake::hooks(), &error);
    check("listDevices: the fake driver's two devices", devices.size() == 2 && error.empty());
    if (devices.size() == 2) {
      const CU::DeviceInfo &d = devices[1];
      check("listDevices: device 1's info (" + d.name + ", " + d.pciBusId + ")",
            d.index == 1 && d.name == "Fake CUDA device 1" && d.computeMajor == 8 && d.computeMinor == 6 &&
            d.pciBusId == "0000:02:00" && d.totalMem == (2ull << 30) && d.driverVersion == 12040 &&
            d.uuid == "GPU-a1112233-4455-6677-8899-aabbccddeeff");
      std::unique_ptr<CU::Device> byUUID = CU::createDeviceWithUUID(Fake::hooks(), d.uuid);
      check("createDeviceWithUUID(" + d.uuid + "): device 1", byUUID && byUUID->info().index == 1);
      std::string why;
      check("createDeviceWithUUID() of an unknown UUID: nullptr, and why",
            !CU::createDeviceWithUUID(Fake::hooks(), "GPU-0", &why) && why == "no CUDA device GPU-0");
      Fake::g.uuidV2 = true;
      const std::vector<CU::DeviceInfo> v2 = CU::listDevices(Fake::hooks());
      Fake::reset();
      check("with cuDeviceGetUuid_v2 (MIG): its UUID (" + (v2.size() == 2 ? v2[1].uuid : std::string()) + ")",
            v2.size() == 2 && v2[1].uuid == "GPU-b1112233-4455-6677-8899-aabbccddeeff");
      Fake::g.uuidV2 = true;
      std::unique_ptr<CU::Device> mig = CU::createDeviceWithUUID(Fake::hooks(), "MIG-b1112233-4455-6677-8899-aabbccddeeff");
      Fake::reset();
      check("createDeviceWithUUID() of a \"MIG-\" UUID, as nvidia-smi -L prints it: that device", mig && mig->info().index == 1);
    }
    {
      const int retains = Fake::g.retains, releases = Fake::g.releases;
      std::unique_ptr<CU::Device> one = CU::createDevice(Fake::hooks(), 1);
      check("createDevice(1): device 1, its primary context retained",
            one && one->info().index == 1 && one->nativeDevice() == 1 && one->nativeContext() == &Fake::gContexts[1] &&
            Fake::g.retains == retains + 1);
      one.reset();
      check("~Device: the primary context released", Fake::g.releases == releases + 1);
      std::unique_ptr<CU::Device> first = CU::createDevice(Fake::hooks());
      check("createDevice(): the first device", first && first->info().index == 0);
      std::string why;
      check("createDevice(5): nullptr, and why", !CU::createDevice(Fake::hooks(), 5, &why) && why == "no CUDA device 5");
    }
  }

  /// the context and the streams, on the fake driver
  /// #388.
  void checkStreams(CU::Device &device)
  {
    check("no context current outside a ContextScope", Fake::current() == nullptr);
    {
      CU::ContextScope outer(device);
      CU::ContextScope inner(device);
      check("ContextScope: the primary context current, scopes nest",
            outer.ok() && inner.ok() && Fake::current() == device.nativeContext() && Fake::tCurrent.size() == 2);
    }
    check("ContextScope: popped at the end of the scope", Fake::tCurrent.empty());
    {
      // a host's multi-thread-suite thread: no context until the host opens a ContextScope there
      void *before = &before, *during = nullptr, *after = &after;
      std::thread t([&] {
        before = Fake::current();
        {
          CU::ContextScope scope(device);
          during = Fake::current();
        }
        after = Fake::current();
      });
      t.join();
      check("another thread: no context, the device's in a ContextScope there, none after",
            before == nullptr && during == device.nativeContext() && after == nullptr);
    }
    {
      // withContext() pops also when its call throws
      bool thrown = false;
      try {
        device.withContext([]() -> int { throw std::runtime_error("the host's call"); });
      } catch (const std::runtime_error &) {
        thrown = true;
      }
      check("withContext(): popped when the call throws", thrown && Fake::tCurrent.empty());
    }

    const int created = Fake::g.streamsCreated;
    {
      CU::Stream s(device);
      check("a Stream has no stream until open()", s.native() == nullptr && s.wait() == ImageEffect::GPUWaitResult::Done && device.streamCount() == 0 &&
            Fake::g.streamsCreated == created);
    }
    {
      CU::Stream a(device);
      CU::Stream b(device);
      check("two streams opened at once: two CUDA streams", a.open() && b.open() && a.native() != b.native() &&
            device.streamCount() == 2 && a.open());
    }
    {
      CU::Stream c(device);
      check("a stream after they were given back: an idle one", c.open() && device.streamCount() == 2 &&
            Fake::g.streamsCreated == created + 2 && c.wait() == ImageEffect::GPUWaitResult::Done);
    }
    {
      const int destroyed = Fake::g.streamsDestroyed;
      {
        CU::Stream f(device);
        f.open();
        Fake::g.failSync = Fake::kLaunchOutOfResources;
      }
      Fake::g.failSync = Fake::kSuccess;
      check("a stream whose cuStreamSynchronize failed: destroyed, not given back",
            device.streamCount() == 1 && Fake::g.streamsDestroyed == destroyed + 1);
    }
    check("a non-sticky error leaves the device usable", device.usable());
    check("the driver calls had the context they need", Fake::g.badCalls == 0 && Fake::tCurrent.empty());
  }

  /// a stream of device and a CUDA session on it (GPUChecks::checkCopies())
  struct CUDASession {
    CU::Stream stream;
    CU::RenderSession session;
    CUDASession(CU::Device &device, ImageEffect::Instance &instance) : stream(device), session(instance, stream) {}

    /// GPUChecks::CopyChecks::deviceCopy: a device-to-device copy (cuMemcpy2DAsync) of from's memory to to's, on
    /// the session's stream (the legacy default stream without one), as a plug-in's work there
    static bool deviceCopy(CUDASession &f, ImageEffect::Image &from, ImageEffect::Image &to)
    {
      namespace D = CU::Detail;
      const OfxRectI b = from.getBounds();
      D::CUDA_MEMCPY2D p = {};
      p.srcMemoryType = D::kCuMemoryTypeDevice;
      p.srcDevice = static_cast<D::CUdeviceptr>(reinterpret_cast<uintptr_t>(from.getPointerProperty(kOfxImagePropData)));
      p.srcPitch = static_cast<size_t>(from.getIntProperty(kOfxImagePropRowBytes));
      p.dstMemoryType = D::kCuMemoryTypeDevice;
      p.dstDevice = static_cast<D::CUdeviceptr>(reinterpret_cast<uintptr_t>(to.getPointerProperty(kOfxImagePropData)));
      p.dstPitch = static_cast<size_t>(to.getIntProperty(kOfxImagePropRowBytes));
      p.WidthInBytes = p.srcPitch;
      p.Height = static_cast<size_t>(b.y2 - b.y1);
      const CU::Device &d = f.stream.device();
      return d.withContext([&] { return d.cu().Memcpy2DAsync(&p, static_cast<D::CUstream>(f.stream.native())); }) ==
        D::kCudaSuccess;
    }
  };

  /// the copies to device memory and back (GPUChecks::checkCopies()), on the fake driver (fake) or
  /// on a CUDA device: packed rowBytes; on the fake driver, whose device memory is the CPU's, the
  /// device rows are bottom up and packed, the copies read and write the host image's rows in
  /// place unless its rowBytes are negative (GPUChecks::checkHostRows()), and cuMemAlloc out of
  /// memory fails the session. The float outputs read back with the device's
  /// Hooks::floatOutputClearBits; uploadsClear: the device uploads it (no cuMemsetD32Async)
  /// #388.
  void checkCopies(CU::Device &device, ImageEffect::Instance &instance, ImageEffect::ClipInstance &clip, bool fake,
                   bool uploadsClear = false)
  {
    ImageEffect::ClipInstance &source = *instance.getClip(kOfxImageEffectSimpleSourceClipName);
    GPUChecks::CopyChecks<CUDASession> c;
    c.deviceCopy = &CUDASession::deviceCopy;
    c.suffix = fake ? " (fake driver)" : " (CUDA device)";
    c.floatClearBits = device.hooks().floatOutputClearBits;
    c.uploadsClear = uploadsClear;
    if (c.floatClearBits) {
      c.suffix += " (float outputs cleared to " + GPUChecks::hexBits(c.floatClearBits) + ")";
    }
    c.make = [&] { return std::make_unique<CUDASession>(device, instance); };
    c.stagingStats = [&device] { return device.stagingPoolStats(); };
    c.copiedWhat = "with packed rowBytes and the CPU image's depth, components and bounds";
    c.copied = [](ImageEffect::Image &out, const TestImage &image) { return out.getIntProperty(kOfxImagePropRowBytes) == image.packed; };
    if (fake) {
      c.afterCopy = [](ImageEffect::Image &out, const std::vector<char> &before, const std::string &what) {
        const char *mem = static_cast<const char *>(out.getPointerProperty(kOfxImagePropData));
        check(what + ": the device rows are bottom up and packed", std::vector<char>(mem, mem + before.size()) == before);
      };
    }
    GPUChecks::checkCopies(c, clip, source);
    if (fake) {
      GPUChecks::checkHostRows(c, clip, source);
      // out of memory: the session failed, the CPU retry is allowed; with memory pools from
      // cuMemAllocAsync, without them from cuMemAlloc
      std::unique_ptr<CU::Device> noPools = Fake::deviceWithoutPools();
      for (CU::Device *d : Fake::withAndWithoutPools(device, noPools)) {
        const std::string alloc = Fake::allocFunction(*d);
        TestImage image(clip, kOfxBitDepthFloat, kOfxImageComponentRGBA, { -3, 5, 14, 12 }, 0);
        CUDASession f(*d, instance);
        Fake::g.log.clear();
        Fake::g.failAlloc = true;
        const bool none = !f.session.setOutput(clip, image, { -3, 5, 14, 12 });
        Fake::g.failAlloc = false;
        check(alloc + " out of memory: no output, failed(), the CPU retry allowed, \"" + alloc + " of ...\" logged",
              none && f.session.failed() && CU::gpuFailed(f.session, kOfxStatOK) &&
              CU::cpuRetryAllowed(instance, f.session, kOfxStatOK) && Fake::logged("CUDA: " + alloc + " of "));
      }
    }
  }

  /// The Device's memory pool (Hooks::bufferPoolBytes) on the fake driver: with the stream-ordered
  /// allocator, a pool of the device's own (pinned device memory, on its device) whose release
  /// threshold is the bound (512 MiB by default), so that the memory freed on a stream stays
  /// reserved for the next renders; the sessions with a stream allocate from it only
  /// (cuMemAllocFromPoolAsync, no cuMemAllocAsync), two renders in a row of different sizes both
  /// give the expected pixels; trimBufferPool() is cuMemPoolTrimTo(0), and the pool is destroyed
  /// with the Device. No pool with bufferPoolBytes 0, a driver without the pool functions, a device
  /// without memory pools, or a cuMemPoolCreate, cuMemPoolSetAttribute or cuCtxPushCurrent that
  /// fails (a Warning; the pool destroyed if it was made): then cuMemAllocAsync, as before, with
  /// the expected pixels. (The fake driver also checks that a pool serves its own device only.)
  void checkMemoryPool(CUDATestInstance &instance)
  {
    instance.cudaActions = Actions::FakeKernel;
    const int created = Fake::g.poolsCreated, destroyed = Fake::g.poolsDestroyed;
    const size_t live = Fake::g.livePools.size();  // (the pools of the devices of the other checks)
    {
      std::unique_ptr<CU::Device> d = CU::createDevice(Fake::hooks(), 1);
      check("a device with the stream-ordered allocator: a memory pool of its own, on its device, whose release "
            "threshold is 512 MiB (the default Hooks::bufferPoolBytes)",
            d && d->streamOrderedMemory() && d->memoryPool() && Fake::g.poolsCreated == created + 1 &&
            Fake::g.poolDevice == 1 && Fake::g.releaseThreshold == 512ull << 20 && CU::Hooks().bufferPoolBytes == 512ull << 20);
      if (!d) {
        return;
      }
      Fake::g.calls.clear();
      const RenderResult a = render(instance, *d, true, "ramp");
      const RenderResult b = render(instance, *d, true, "rod:-8,4,90,70");  // (another size)
      const RenderResult c = render(instance, *d, true, "ramp");
      int fromPool = 0, other = 0;
      for (const Fake::Call &call : Fake::g.calls) {
        fromPool += call.name == "cuMemAllocFromPoolAsync" ? 1 : 0;
        other += call.name == "cuMemAllocAsync" || call.name == "cuMemAlloc" || call.name == "cuMemFree" ? 1 : 0;
      }
      check("three renders on it, of two sizes: the expected pixels, all their memory from the pool "
            "(cuMemAllocFromPoolAsync), freed on their streams",
            a.status == kOfxStatOK && a.readBack && a.maxError <= 1e-6f && b.status == kOfxStatOK && b.readBack &&
            b.maxError <= 1e-6f && c.status == kOfxStatOK && c.maxError <= 1e-6f && fromPool >= 6 && other == 0 &&
            Fake::g.memory.empty());
      const int trims = Fake::g.trims;
      d->trimBufferPool();
      check("trimBufferPool(): cuMemPoolTrimTo(pool, 0)", Fake::g.trims == trims + 1);
    }
    check("the Device destroyed: its pool destroyed", Fake::g.poolsDestroyed == destroyed + 1 && Fake::g.livePools.size() == live);

    // no pool of its own: cuMemAllocAsync from the device's default pool, as before
    CU::Hooks none = Fake::hooks();
    none.bufferPoolBytes = 0;
    std::vector<std::pair<std::string, std::unique_ptr<CU::Device>>> without;
    without.emplace_back("Hooks::bufferPoolBytes 0", CU::createDevice(none, 0));
    Fake::g.missing = "cuMemAllocFromPoolAsync";
    without.emplace_back("a driver without cuMemAllocFromPoolAsync", CU::createDevice(Fake::hooks(), 0));
    Fake::reset();
    Fake::g.log.clear();
    Fake::g.poolCreateResult = Fake::kOutOfMemory;
    without.emplace_back("cuMemPoolCreate fails", CU::createDevice(Fake::hooks(), 0));
    Fake::reset();
    check("cuMemPoolCreate fails: a Warning, \"CUDA: no memory pool of the device's own (cuMemPoolCreate: "
          "CUDA_ERROR_OUT_OF_MEMORY (2)): ...\"",
          Fake::logged("CUDA: no memory pool of the device's own (cuMemPoolCreate: CUDA_ERROR_OUT_OF_MEMORY (2))"));
    Fake::g.log.clear();
    const int beforeSet = Fake::g.poolsDestroyed;
    Fake::g.poolSetAttributeResult = Fake::kOutOfMemory;
    without.emplace_back("cuMemPoolSetAttribute fails", CU::createDevice(Fake::hooks(), 0));
    Fake::reset();
    check("cuMemPoolSetAttribute(CU_MEMPOOL_ATTR_RELEASE_THRESHOLD) fails: the pool destroyed, a Warning",
          Fake::g.poolsDestroyed == beforeSet + 1 &&
            Fake::logged("CUDA: no memory pool of the device's own (cuMemPoolSetAttribute(CU_MEMPOOL_ATTR_RELEASE_THRESHOLD): "
                         "CUDA_ERROR_OUT_OF_MEMORY (2))"));
    Fake::g.log.clear();
    Fake::g.failPushes = 1;
    without.emplace_back("cuCtxPushCurrent fails at the pool's creation", CU::createDevice(Fake::hooks(), 0));
    Fake::reset();
    check("cuCtxPushCurrent fails at the pool's creation: a Warning",
          Fake::logged("CUDA: no memory pool of the device's own (cuCtxPushCurrent: "));
    for (const auto &w : without) {
      if (!w.second) {
        check(w.first + ": a device", false);
        continue;
      }
      Fake::g.calls.clear();
      const RenderResult r = render(instance, *w.second, true, "ramp");
      bool async = false;
      for (const Fake::Call &call : Fake::g.calls) {
        async = async || call.name == "cuMemAllocAsync";
      }
      check(w.first + ": stream-ordered memory, no pool of its own, cuMemAllocAsync, the expected pixels",
            w.second->streamOrderedMemory() && !w.second->memoryPool() && async && r.status == kOfxStatOK && r.readBack &&
            r.maxError <= 1e-6f && Fake::g.memory.empty());
    }
    std::unique_ptr<CU::Device> noPools = Fake::deviceWithoutPools();
    check("a device without memory pools: no pool of its own", noPools && !noPools->memoryPool());
    if (noPools) {
      noPools->trimBufferPool();  // (nothing to trim)
    }
    without.clear();
    noPools.reset();
    check("the devices destroyed: every pool made here destroyed",
          Fake::g.livePools.size() == live && Fake::g.poolsCreated - created == Fake::g.poolsDestroyed - destroyed);
    instance.cudaActions = Actions::Plugin;
  }

  /// the renders of GPUGain on the fake driver (the checks' "kernel" for its CUDA one)
  /// #388.
  /// the transfers of a render (Fake::g.transfers), as "name@s" with s "stream" (the session's), "null" (the
  /// legacy default stream) or "other", for the messages
  std::string transferTrace(void *stream)
  {
    std::string t;
    for (const Fake::Call &c : Fake::g.transfers) {
      t += (t.empty() ? "" : ", ") + c.name + (!c.stream ? "@null" : c.stream == stream ? "@stream" : "@other");
    }
    return t;
  }

  /// One wait per session with the plug-in's stream (the fake GPUGain "kernel", which the host's
  /// synchronization runs): the output cleared on the stream (cuMemsetD8Async), not uploaded; the input
  /// uploaded on the stream (cuMemcpy2DAsync HtoD), neither waited for; the readback (DtoH) on the stream,
  /// then one cuStreamSynchronize; the session's end synchronizes once more, before it frees (and the
  /// Stream once more, when it gives its stream back to the device). Without the
  /// plug-in's stream, every upload and the clear are waited for, as before. An upload whose copy is still
  /// pending keeps its host image alive until the session's wait, also when the session ends without a
  /// readback (an error path): the host releases its image when getImage() returns. The pixels are the
  /// expected ones either way.
  void checkOneWait(CUDATestInstance &instance, CU::Device &device)
  {
    Fake::g.transfers.clear();
    RenderResult r = render(instance, device, true, "ramp");
    void *stream = instance.args.size() == 3 ? instance.args[1].stream : nullptr;
    const std::string trace = transferTrace(stream);
    const std::string expected = "cuMemsetD8Async@stream, cuMemcpy2DAsync HtoD@stream, cuMemcpy2DAsync DtoH@stream, "
                                 "cuStreamSynchronize@stream, cuStreamSynchronize@stream, cuStreamSynchronize@stream";
    check("a CUDA render with the plug-in's stream: the output cleared, not uploaded, the input uploaded, both on the "
          "stream and not waited for, then the readback and one wait, and the session's end (" + trace + ")",
          r.status == kOfxStatOK && r.readBack && r.maxError <= 1e-6f && stream && trace == expected);

    Property::Set &props = instance.getProps();
    props.setStringProperty(kOfxImageEffectPropCudaStreamSupported, "false");
    Fake::g.transfers.clear();
    r = render(instance, device, true, "ramp");
    props.setStringProperty(kOfxImageEffectPropCudaStreamSupported, "true");
    const std::string plain = transferTrace(nullptr);
    check("without the plug-in's stream: the clear and the upload each waited for, on the legacy default stream (" +
          plain + ")",
          r.status == kOfxStatOK && r.maxError <= 1e-6f &&
          plain == "cuMemsetD8Async@null, cuStreamSynchronize@null, cuMemcpy2DAsync HtoD@null, cuStreamSynchronize@null, "
                   "cuMemcpy2DAsync DtoH@null, cuStreamSynchronize@null");

    // a host image that the host releases once getImage() returns, while its copy is pending on the
    // stream (behind earlier work there): kept until the session's wait, here the end of a session that
    // didn't read back
    // (its release recorded in Fake::g.transfers, as "released", to check that it comes after the wait)
    struct Watched : TestImage {
      Watched(ImageEffect::ClipInstance &clip, bool &gone)
        : TestImage(clip, kOfxBitDepthFloat, kOfxImageComponentRGBA, { 0, 0, 8, 4 }, 0), _gone(gone) {}
      ~Watched() override
      {
        _gone = true;
        std::lock_guard<std::mutex> lock(Fake::g.mutex);
        Fake::g.transfers.push_back({ "released", nullptr });
      }
      bool &_gone;
    };
    ImageEffect::ClipInstance &source = *instance.getClip(kOfxImageEffectSimpleSourceClipName);
    bool gone = false, keptWhilePending = false, ran = false;
    void *sessionStream = nullptr;
    Fake::g.transfers.clear();
    {
      CUDASession f(device, instance);
      if (f.session.ok() && f.stream.native()) {
        sessionStream = f.stream.native();
        Fake::enqueue(f.stream.native(), [&ran] { ran = true; });
        Watched *image = new Watched(source, gone);
        ImageEffect::Image *in = f.session.getImage(source, image);
        image->releaseReference();  // (as the host does)
        keptWhilePending = in && !gone && !ran;
        if (in) {
          in->releaseReference();
        }
      }
    }
    const std::string ended = transferTrace(sessionStream);
    check("an upload still pending on the stream keeps its host image after the host released it; the session's end "
          "waits for the stream, then releases it (" + ended + ")",
          keptWhilePending && ran && gone &&
            ended.find("cuMemcpy2DAsync HtoD@stream, cuStreamSynchronize@stream, released") != std::string::npos);

    // the session's wait fails (an error of the work on the stream, which the fake then drops): a copy
    // may still read the host image of the pending upload, so it is kept until a wait that works, the
    // Stream's last one; if that fails too, it is leaked, not released
    for (const bool lastFails : { false, true }) {
      gone = false;
      bool goneAfterSession = false;
      Watched *kept = nullptr;
      {
        CU::Stream s(device);
        {
          CU::RenderSession session(instance, s);
          if (session.ok() && s.native()) {
            Fake::enqueue(s.native(), [] {});
            kept = new Watched(source, gone);
            ImageEffect::Image *in = session.getImage(source, kept);
            kept->releaseReference();
            if (in) {
              in->releaseReference();
            }
            Fake::g.failSync = Fake::kLaunchOutOfResources;
          }
        }
        goneAfterSession = gone;
        if (!lastFails) {
          Fake::g.failSync = Fake::kSuccess;
        }
      }
      Fake::g.failSync = Fake::kSuccess;
      check(std::string("the session's wait fails: the pending upload's host image is kept, then ") +
            (lastFails ? "leaked, since the Stream's last wait fails too" : "released by the Stream's last wait"),
            kept && !goneAfterSession && gone == !lastFails);
      if (kept && !gone) {
        kept->releaseReference();  // (the checks' own clean-up of what was leaked)
      }
    }
  }

  /// a driver without cuMemsetD8Async (as Natron's fake driver, Tests/FakeCUDA): zeros are uploaded to
  /// the output instead of a clear, on the stream, not waited for, never the host's output pixels (a
  /// render that leaves half the output unwritten gets 0 there); the pixels are the expected ones.
  /// The same for a float output with Hooks::floatOutputClearBits and a driver without
  /// cuMemsetD32Async: the bits uploaded (the unwritten half has them).
  void checkNoMemset(CUDATestInstance &instance)
  {
    for (const char *missing : { "cuMemsetD8Async", "cuMemsetD32Async" }) {
      const bool d32 = std::strcmp(missing, "cuMemsetD32Async") == 0;
      CU::Hooks hooks = Fake::hooks();
      if (d32) {
        hooks.floatOutputClearBits = MyHost::kNonFiniteUnwrittenBits;
      }
      Fake::g.missing = missing;
      std::unique_ptr<CU::Device> device = CU::createDevice(hooks);
      Fake::g.missing.clear();
      const std::string without = std::string("without ") + missing + (d32 ? ", float outputs cleared to 0x7fc0cdcd" : "");
      check(std::string("a driver without ") + missing + ": a device", device != nullptr);
      if (!device) {
        continue;
      }
      Fake::g.transfers.clear();
      RenderResult r = render(instance, *device, true, "ramp");
      void *stream = instance.args.size() == 3 ? instance.args[1].stream : nullptr;
      const std::string trace = transferTrace(stream);
      check(without + ": " + (d32 ? "the bits" : "zeros") + " uploaded to the output, then the input, both on the stream "
            "and not waited for, the readback and one wait; the pixels right (" + trace + ")",
            r.status == kOfxStatOK && r.readBack && r.maxError <= 1e-6f &&
              trace.rfind("cuMemcpy2DAsync HtoD@stream, cuMemcpy2DAsync HtoD@stream, cuMemcpy2DAsync DtoH@stream, "
                          "cuStreamSynchronize@stream", 0) == 0);
      r = render(instance, *device, true, "ramp", /*halfWindow=*/true);
      check(without + ", a render that leaves half the output unwritten: that half is " +
              (d32 ? "0x7fc0cdcd (uploaded), an infinite error" : "0 (the zeros uploaded, not the host's NaN), a finite error"),
            r.status == kOfxStatOK && r.unwrittenCleared && r.maxError > 0.f &&
              (d32 ? r.maxError == INFINITY : r.maxError < INFINITY));
      if (d32) {
        checkCopies(*device, instance, *instance.getClip(kOfxImageEffectOutputClipName), true, /*uploadsClear=*/true);
      }
    }
  }

  /// Hooks::floatOutputClearBits 0x7fc0cdcd on the fake driver: the float output cleared on the
  /// stream with cuMemsetD32Async, not uploaded; the copies (the other depths 0); a render that leaves
  /// half the output unwritten has those bits there (an infinite error, as on the CPU); a whole
  /// render gives the expected pixels
  void checkClearBits(CUDATestInstance &instance)
  {
    CU::Hooks hooks = Fake::hooks();
    hooks.floatOutputClearBits = MyHost::kNonFiniteUnwrittenBits;
    std::unique_ptr<CU::Device> device = CU::createDevice(hooks);
    check("a device with Hooks::floatOutputClearBits 0x7fc0cdcd", device != nullptr);
    if (!device) {
      return;
    }
    checkCopies(*device, instance, *instance.getClip(kOfxImageEffectOutputClipName), true);
    Fake::g.transfers.clear();
    RenderResult r = render(instance, *device, true, "ramp");
    void *stream = instance.args.size() == 3 ? instance.args[1].stream : nullptr;
    const std::string trace = transferTrace(stream);
    check("float outputs cleared to 0x7fc0cdcd: cuMemsetD32Async on the stream, not uploaded; the pixels right (" +
            trace + ")",
          r.status == kOfxStatOK && r.readBack && r.maxError <= 1e-6f &&
            trace.rfind("cuMemsetD32Async@stream, cuMemcpy2DAsync HtoD@stream, cuMemcpy2DAsync DtoH@stream", 0) == 0);
    r = render(instance, *device, true, "ramp", /*halfWindow=*/true);
    check("float outputs cleared to 0x7fc0cdcd, a render that leaves half the output unwritten: that half has those "
          "bits, an infinite error",
          r.status == kOfxStatOK && r.readBack && r.unwrittenCleared && r.maxError == INFINITY);
  }

  void checkFakeRenders(MyHost::Host &host, CUDATestInstance &instance, CU::Device &device)
  {
    Property::Set &props = instance.getProps();
    Property::Set &hostProps = host.getProperties();
    void *ctx = device.nativeContext();
    // GPUGain's CUDA support, whatever its build: its "kernel" is the checks'
    props.setStringProperty(kOfxImageEffectPropCudaRenderSupported, "true");
    props.setStringProperty(kOfxImageEffectPropCudaStreamSupported, "true");
    props.setStringProperty(kOfxImageEffectPropCPURenderSupported, "true");

    // chooseRenderMode(): CUDA if the plug-in and the host have it, else the CPU, or None if the
    // plug-in can't render on the CPU either
    const char *const cuda = kOfxImageEffectPropCudaRenderSupported, *const cpu = kOfxImageEffectPropCPURenderSupported;
    GPUChecks::checkRules({
      { "chooseRenderMode(CUDA) = CUDA", {}, [&] { return CU::chooseRenderMode(instance, true) == CU::RenderMode::CUDA; } },
      { "chooseRenderMode(no CUDA) = CPU", {}, [&] { return CU::chooseRenderMode(instance, false) == CU::RenderMode::CPU; } },
      { "chooseRenderMode(no CUDA, plug-in CPU \"false\") = None", { { &props, cpu, "false" } },
        [&] { return CU::chooseRenderMode(instance, false) == CU::RenderMode::None; } },
      { "chooseRenderMode(CUDA, plug-in \"false\") = CPU", { { &props, cuda, "false" } },
        [&] { return CU::chooseRenderMode(instance, true) == CU::RenderMode::CPU; } },
    });
    check("cudaStreamsSupported(): the plug-in and the host say \"true\"", ImageEffect::cudaStreamsSupported(instance));

    checkCopies(device, instance, *instance.getClip(kOfxImageEffectOutputClipName), true);

    instance.cudaActions = Actions::FakeKernel;
    RenderResult r = render(instance, device, false, "ramp");
    check("CPU render: kOfxStatOK, the source's r, g and b times 0.5 (max error " + std::to_string(r.maxError) + ")",
          r.status == kOfxStatOK && r.maxError <= 1e-6f);
    check("CPU render: kOfxImageEffectPropCudaEnabled 0 and no kOfxImageEffectPropCudaStream in the inArgs",
          instance.args == expectedArgs(0, false, nullptr, nullptr));
    // the comparison of every GPU component's checks (GPUChecks::renderGPUGain()) catches the pixels
    // a render leaves unwritten: hostDemo's NaN sentinel on the CPU here; with CUDA below, 0 (the
    // session's cleared output)
    r = render(instance, device, false, "ramp", /*halfWindow=*/true);
    check("a CPU render that leaves half the output unwritten (NaN): an infinite error", r.status == kOfxStatOK && r.maxError == INFINITY);

    // with a stream: the "kernel" runs when the host synchronizes the stream, after the plug-in
    // released its images
    int syncs = Fake::g.syncs, freedWhileBusy = Fake::g.freedWhileBusy;
    r = render(instance, device, true, "ramp");
    check("CUDA render with a stream: kOfxStatOK, read back after the stream's work, the expected pixels (max error " +
          std::to_string(r.maxError) + ")", r.status == kOfxStatOK && r.readBack && !r.failed && r.maxError <= 1e-6f);
    check("CUDA render with a stream: kOfxImageEffectPropCudaEnabled 1, the same stream in the inArgs of the 3 actions, "
          "the primary context current",
          instance.args.size() == 3 && instance.args[0].stream != nullptr &&
          instance.args == expectedArgs(1, true, instance.args[0].stream, ctx));
    check("CUDA render with a stream: the host waited for it (cuStreamSynchronize), and freed no memory before",
          Fake::g.syncs > syncs && Fake::g.freedWhileBusy == freedWhileBusy);
    check("CUDA render: the plug-in released its images (the output is left)", r.liveImages == 1);
    check("CUDA render: the session freed all its device memory, the stream given back",
          Fake::g.memory.empty() && device.streamCount() >= 1 && Fake::tCurrent.empty());
    r = render(instance, device, true, "ramp", /*halfWindow=*/true);
    check("a CUDA render that leaves half the output unwritten: that half is 0 (the cleared output, not the host's NaN), "
          "a finite error", r.status == kOfxStatOK && r.unwrittenCleared && r.maxError > 0.f && r.maxError < INFINITY);
    checkOneWait(instance, device);
    checkNoMemset(instance);
    checkClearBits(instance);

    // no stream unless both support streams: "This property will only be set if the host and
    // plug-in both support CUDA streams"; then the plug-in waits for its work itself
    const int streams = Fake::g.streamsCreated + device.streamCount();
    props.setStringProperty(kOfxImageEffectPropCudaStreamSupported, "false");
    r = render(instance, device, true, "ramp");
    check("the plug-in's kOfxImageEffectPropCudaStreamSupported \"false\": CUDA, no kOfxImageEffectPropCudaStream, the "
          "expected pixels", r.status == kOfxStatOK && r.readBack && r.maxError <= 1e-6f &&
          instance.args == expectedArgs(1, false, nullptr, ctx));
    check("... and no stream taken", Fake::g.streamsCreated + device.streamCount() == streams);
    props.setStringProperty(kOfxImageEffectPropCudaStreamSupported, "true");
    hostProps.setStringProperty(kOfxImageEffectPropCudaStreamSupported, "false");
    r = render(instance, device, true, "ramp");
    check("the host's kOfxImageEffectPropCudaStreamSupported \"false\": CUDA, no kOfxImageEffectPropCudaStream",
          r.status == kOfxStatOK && r.maxError <= 1e-6f && instance.args == expectedArgs(1, false, nullptr, ctx) &&
          !ImageEffect::cudaStreamsSupported(instance));
    hostProps.setStringProperty(kOfxImageEffectPropCudaStreamSupported, "true");
    props.setStringProperty(kOfxImageEffectPropCudaStreamSupported, "needed");
    r = render(instance, device, true, "ramp");
    check("the plug-in's kOfxImageEffectPropCudaStreamSupported \"needed\" (a stray value: \"true\"): a stream",
          r.status == kOfxStatOK && r.maxError <= 1e-6f && instance.args.size() == 3 && instance.args[0].hasStream);
    props.setStringProperty(kOfxImageEffectPropCudaStreamSupported, "true");

    // the session's precondition: "If a plug-in and host have both set
    // kOfxImageEffectPropCudaRenderSupported="true"" (else 0 and no stream in the inArgs); a stray
    // "needed" of kOfxImageEffectPropCudaRenderSupported, which "A host treats [...] as "true""
    // (ofxGPURender.h, #529): CUDA, and the CPU render and retry as with "true"; and the CPU
    // retry: kOfxStatGPURenderFailed (GPUGain without a source), unless the plug-in can't render
    // on the CPU
    GPUChecks::checkRules({
      { "a session for a plug-in without CUDA: not CUDA (0 and no stream in the inArgs), nothing copied", { { &props, cuda, "false" } },
        [&] {
          const RenderResult n = render(instance, device, true, "ramp");
          return instance.args == expectedArgs(0, false, nullptr, ctx) && n.failed;
        } },
      { "a session while the host's kOfxImageEffectPropCudaRenderSupported is \"false\": not CUDA", { { &hostProps, cuda, "false" } },
        [&] { render(instance, device, true, "ramp"); return instance.args == expectedArgs(0, false, nullptr, ctx); } },
      { "chooseRenderMode(plug-in \"needed\", a stray value: \"true\") = CUDA", { { &props, cuda, "needed" } },
        [&] { return CU::chooseRenderMode(instance, true) == CU::RenderMode::CUDA; } },
      { "chooseRenderMode(plug-in \"needed\", no CUDA) = CPU (as \"true\")",
        { { &props, cuda, "needed" } }, [&] { return CU::chooseRenderMode(instance, false) == CU::RenderMode::CPU; } },
      // no CPU render: CUDA when the host can, else nothing (no CPU fallback, #376)
      { "chooseRenderMode(plug-in \"true\", kOfxImageEffectPropCPURenderSupported \"false\") = CUDA",
        { { &props, cuda, "true" }, { &props, cpu, "false" } },
        [&] { return CU::chooseRenderMode(instance, true) == CU::RenderMode::CUDA; } },
      { "the same without CUDA = None (no CPU fallback)", { { &props, cuda, "true" }, { &props, cpu, "false" } },
        [&] { return CU::chooseRenderMode(instance, false) == CU::RenderMode::None; } },
      { "a CUDA render of a plug-in that says \"needed\": CUDA, the expected pixels", { { &props, cuda, "needed" } },
        [&] {
          const RenderResult n = render(instance, device, true, "ramp");
          return n.status == kOfxStatOK && n.readBack && instance.args.size() == 3 && instance.args[0].enabled == 1 &&
            n.maxError <= 1e-6f;
        } },
      { "CUDA render without a source: kOfxStatGPURenderFailed, the CPU retry allowed", {},
        [&] {
          const RenderResult n = render(instance, device, true, "none");
          return n.status == kOfxStatGPURenderFailed && n.failed && n.cpuRetry;
        } },
      { "the same, with kOfxImageEffectPropCPURenderSupported \"false\": no CPU retry", { { &props, cpu, "false" } },
        [&] {
          const RenderResult n = render(instance, device, true, "none");
          return n.failed && !n.cpuRetry;
        } },
      { "the same, with \"needed\" (\"true\"): the CPU retry allowed", { { &props, cuda, "needed" } },
        [&] {
          const RenderResult n = render(instance, device, true, "none");
          return n.failed && n.cpuRetry;
        } },
    });
    // the CPU retry after a failed stream or an allocation failure
    {
      // the plug-in's kernel fails: the next cuStreamSynchronize reports it (a non-sticky error, once)
      const int frees = Fake::g.frees, allocs = Fake::g.allocs;
      Fake::g.failSync = Fake::kLaunchOutOfResources;
      Fake::g.failAfterWork = true;
      r = render(instance, device, true, "ramp");
      Fake::reset();
      check("the plug-in's work fails (CUDA_ERROR_LAUNCH_OUT_OF_RESOURCES on the stream): not read back, the CPU retry "
            "allowed", r.status == kOfxStatOK && !r.readBack && r.failed && r.cpuRetry);
      check("... the memory freed anyway, the device still usable",
            Fake::g.frees - frees == Fake::g.allocs - allocs && Fake::g.memory.empty() && device.usable());
    }
    std::unique_ptr<CU::Device> noPools = Fake::deviceWithoutPools();
    for (CU::Device *d : Fake::withAndWithoutPools(device, noPools)) {
      Fake::g.failAlloc = true;
      r = render(instance, *d, true, "ramp");
      Fake::g.failAlloc = false;
      check(Fake::allocFunction(*d) +
            " out of memory: failed, the CPU retry allowed", r.failed && r.cpuRetry && !r.readBack);
    }

    for (CU::Device *d : Fake::withAndWithoutPools(device, noPools)) {
      // a session that ends with the plug-in's work still pending on its stream (no readOutput():
      // e.g. a failed or aborted render): ~RenderSession waits for the stream before freeing, with
      // cuMemFreeAsync or cuMemFree
      instance.cudaActions = Actions::FakeKernel;
      const int freedWhileBusy = Fake::g.freedWhileBusy, freedBeforeOwnWork = Fake::g.freedBeforeOwnWork;
      size_t pendingAtEnd = 0;
      instance.args.clear();
      GPUChecks::renderGPUGain(instance, "ramp", false,
                               [&](MyHost::MyClipInstance &output, ImageEffect::Image &outputImage, const OfxRectI &window,
                                   const std::function<OfxStatus()> &actions, RenderResult &result) {
        CU::Stream stream(*d);
        CU::RenderSession session(instance, stream);
        session.setOutput(output, outputImage, window);
        instance.session = &session;
        result.status = actions();
        instance.session = nullptr;
        pendingAtEnd = Fake::pending();
      });
      const char *free = d->streamOrderedMemory() ? "cuMemFreeAsync" : "cuMemFree";
      check(std::string("a session ending with the plug-in's work pending (no readOutput()): the work was pending, no "
            "memory freed while it was, all of it freed (") + free + ")",
            pendingAtEnd > 0 && Fake::g.freedWhileBusy == freedWhileBusy &&
            Fake::g.freedBeforeOwnWork == freedBeforeOwnWork && Fake::g.memory.empty() && Fake::pending() == 0);
    }

    {
      // one Stream for a frame's tree: two sessions on it, nested (a node's input rendered from its
      // clipGetImage): the same stream for both, and the work ordered on it
      instance.cudaActions = Actions::FakeKernel;
      CU::Stream frame(device);
      {
        CU::RenderSession outer(instance, frame);
        CU::RenderSession inner(instance, frame);
        check("two sessions on one Stream: the same stream", outer.ok() && inner.ok() && frame.native() != nullptr);
      }
      const int created = Fake::g.streamsCreated, nulls = Fake::g.nullSyncs;
      instance.args.clear();
      RenderResult a = GPUChecks::renderGPUGain(instance, "ramp", false,
                                                [&](MyHost::MyClipInstance &output, ImageEffect::Image &outputImage,
                                                    const OfxRectI &window, const std::function<OfxStatus()> &actions,
                                                    RenderResult &result) {
        CU::RenderSession session(instance, frame);
        GPUChecks::runInSession(session, instance.session, instance, output, outputImage, window, actions, result,
                                &CU::gpuFailed, &CU::cpuRetryAllowed);
      });
      check("a render on the frame's Stream: the expected pixels, its stream in the inArgs, no other stream taken, "
            "the copies on it (none on the legacy default stream)",
            a.status == kOfxStatOK && a.readBack && a.maxError <= 1e-6f && instance.args.size() == 3 &&
            instance.args[1].stream == frame.native() && Fake::g.streamsCreated == created && Fake::g.nullSyncs == nulls);
    }

    // the sticky errors, after which "any further CUDA work will return the same error" (or "The
    // context cannot be used anymore"), each on a device of its own: the device becomes unusable,
    // its sessions refuse CUDA, and the host's chooseRenderMode(effect, device.usable()) gives the
    // CPU. A non-sticky error leaves it usable.
    instance.cudaActions = Actions::FakeKernel;
    const int sticky[] = { 214, 700, 702, 710, 714, 715, 716, 717, 718, 719, 810, 911 };
    for (int code : sticky) {
      std::unique_ptr<CU::Device> d = CU::createDevice(Fake::hooks(), 0);
      if (!d) {
        check("a device for the sticky error " + std::to_string(code), false);
        continue;
      }
      Fake::g.failSync = code;
      Fake::g.failAfterWork = true;
      r = render(instance, *d, true, "ramp");
      Fake::reset();
      const bool unusable = !d->usable() && CU::chooseRenderMode(instance, d->usable()) == CU::RenderMode::CPU;
      RenderResult again = render(instance, *d, true, "ramp");
      check("sticky error " + std::to_string(code) + ": failed, the CPU retry allowed, the device unusable, the CPU "
            "chosen next, and a session on it refuses CUDA",
            r.failed && r.cpuRetry && !r.readBack && unusable && again.failed &&
            instance.args == expectedArgs(0, false, nullptr, d->nativeContext()));
    }
    for (const char *streams : { "true", "false" }) {
      // a sticky error seen only when ~RenderSession frees its memory: the device becomes unusable
      // too; with a stream (cuMemFreeAsync), and for a plug-in without streams (cuMemFree, no stream
      // to synchronize)
      const bool ordered = std::strcmp(streams, "true") == 0;
      props.setStringProperty(kOfxImageEffectPropCudaStreamSupported, streams);
      std::unique_ptr<CU::Device> d = CU::createDevice(Fake::hooks(), 0);
      Fake::g.calls.clear();
      {
        TestImage image(*instance.getClip(kOfxImageEffectOutputClipName), kOfxBitDepthFloat, kOfxImageComponentRGBA,
                        { 0, 0, 4, 4 }, 0);  // (outlives the session)
        CU::Stream s(*d);
        CU::RenderSession session(instance, s);
        session.setOutput(*instance.getClip(kOfxImageEffectOutputClipName), image, { 0, 0, 4, 4 });
        Fake::g.failFree = 700;
      }
      Fake::reset();
      props.setStringProperty(kOfxImageEffectPropCudaStreamSupported, "true");
      const std::string free = ordered ? "cuMemFreeAsync" : "cuMemFree";
      bool freedThatWay = false;
      for (const Fake::Call &c : Fake::g.calls) {
        freedThatWay = freedThatWay || c.name == free;
      }
      check("a sticky error from " + free + " in ~RenderSession: the device unusable, the memory freed",
            freedThatWay && !d->usable() && Fake::g.memory.empty());
    }
    instance.cudaActions = Actions::Plugin;
    check("the driver calls had the context they need, no context left current", Fake::g.badCalls == 0 && Fake::tCurrent.empty());
    check("all the device memory freed", Fake::g.memory.empty() && Fake::g.allocs == Fake::g.frees);
  }

  /// Two renders on separate streams of device: A's work (a long kernel) is pending on its stream
  /// while B renders and its session ends. With Device::streamOrderedMemory(), B's memory is
  /// allocated and freed on B's stream only (cuMemAllocAsync, cuMemFreeAsync), its frees after B's
  /// work, and nobody waits for A's; without it, cuMemFree runs while A is busy (a real one waits
  /// for A's work: the renders are serialized). A plug-in without streams gets cuMemAlloc and
  /// cuMemFree either way: the host doesn't know which streams its work used.
  void checkParallelSessions(CUDATestInstance &instance, CU::Device &device)
  {
    const bool ordered = device.streamOrderedMemory();
    const std::string suffix = ordered ? " (stream-ordered memory)" : " (no memory pools)";
    instance.cudaActions = Actions::FakeKernel;
    CU::Stream a(device);
    bool aRan = false;
    check("A's stream" + suffix, a.open());
    Fake::enqueue(a.native(), [&aRan] { aRan = true; });
    const int busyFrees = Fake::g.freedWhileBusy, earlyFrees = Fake::g.freedBeforeOwnWork;
    Fake::g.calls.clear();
    const RenderResult r = render(instance, device, true, "ramp");
    void *b = instance.args.size() == 3 ? instance.args[1].stream : nullptr;
    check("B's render on its own stream while A's work is pending: the expected pixels" + suffix,
          r.status == kOfxStatOK && r.readBack && r.maxError <= 1e-6f && b && b != a.native() &&
          Fake::g.memory.empty());
    int allocs = 0, frees = 0, otherCalls = 0;
    for (const Fake::Call &c : Fake::g.calls) {
      if (c.name == "cuStreamSynchronize") {
        continue;
      } else if (c.name == Fake::allocFunction(device) && c.stream == (ordered ? b : nullptr)) {
        ++allocs;
      } else if (c.name == (ordered ? "cuMemFreeAsync" : "cuMemFree") && c.stream == (ordered ? b : nullptr)) {
        ++frees;
      } else {
        ++otherCalls;
      }
    }
    if (ordered) {
      check("... its memory allocated and freed on its stream only (" + Fake::allocFunction(device) +
            ", cuMemFreeAsync, no cuMemFree), freed once its own work was done",
            allocs >= 2 && frees == allocs && otherCalls == 0 && Fake::g.freedBeforeOwnWork == earlyFrees);
    } else {
      check("... cuMemAlloc and cuMemFree, which ran while A was busy (a real cuMemFree waits for A's work)",
            allocs >= 2 && frees == allocs && otherCalls == 0 && Fake::g.freedWhileBusy > busyFrees);
    }
    check("... A's work still pending: nobody waited for it" + suffix, !aRan);

    Property::Set &props = instance.getProps();
    props.setStringProperty(kOfxImageEffectPropCudaStreamSupported, "false");
    Fake::g.calls.clear();
    const RenderResult n = render(instance, device, true, "ramp");
    props.setStringProperty(kOfxImageEffectPropCudaStreamSupported, "true");
    bool plain = !Fake::g.calls.empty();
    for (const Fake::Call &c : Fake::g.calls) {
      plain = plain && (c.name == "cuMemAlloc" || c.name == "cuMemFree" || c.name == "cuStreamSynchronize");
    }
    check("a plug-in without streams: cuMemAlloc and cuMemFree" + suffix,
          n.status == kOfxStatOK && n.maxError <= 1e-6f && plain && Fake::g.memory.empty());
    {
      // the same on a frame's Stream that another session opened: the plug-in doesn't get it
      CU::Stream frame(device);
      frame.open();
      props.setStringProperty(kOfxImageEffectPropCudaStreamSupported, "false");
      Fake::g.calls.clear();
      instance.args.clear();
      const RenderResult f = GPUChecks::renderGPUGain(instance, "ramp", false,
                                                      [&](MyHost::MyClipInstance &output, ImageEffect::Image &outputImage,
                                                          const OfxRectI &window, const std::function<OfxStatus()> &actions,
                                                          RenderResult &result) {
        CU::RenderSession session(instance, frame);
        GPUChecks::runInSession(session, instance.session, instance, output, outputImage, window, actions, result,
                                &CU::gpuFailed, &CU::cpuRetryAllowed);
      });
      props.setStringProperty(kOfxImageEffectPropCudaStreamSupported, "true");
      bool unordered = !Fake::g.calls.empty();
      for (const Fake::Call &c : Fake::g.calls) {
        unordered = unordered && c.name != "cuMemAllocAsync" && c.name != "cuMemAllocFromPoolAsync" &&
          c.name != "cuMemFreeAsync";
      }
      check("a plug-in without streams, on a frame's opened Stream: no stream in the inArgs, cuMemAlloc and cuMemFree" +
            suffix, f.status == kOfxStatOK && f.maxError <= 1e-6f && instance.args == expectedArgs(1, false, nullptr,
            device.nativeContext()) && unordered && Fake::g.memory.empty());
    }

    check("A's work runs when A's stream is synchronized" + suffix, a.wait() == ImageEffect::GPUWaitResult::Done && aRan);
    instance.cudaActions = Actions::Plugin;
  }

  ////////////////////////////////////////////////////////////////////////////////
  // images kept on the device between two renders (RenderSession::keepOutput())

  typedef ImageEffect::GPUWaitResult Wait;

  /// A chain of nodes on float RGBA images of bounds, made of sessions of instance and of the
  /// checks' own "kernels", enqueued on the streams
  struct ChainChecks {
    CUDATestInstance &instance;
    CU::Device &device;
    ImageEffect::ClipInstance &source, &output;
    const OfxRectI bounds = { -2, 3, 6, 7 };
    const size_t components = 8 * 4 * 4;

    ChainChecks(CUDATestInstance &i, CU::Device &d)
      : instance(i), device(d), source(*i.getClip(kOfxImageEffectSimpleSourceClipName))
      , output(*i.getClip(kOfxImageEffectOutputClipName)) {}

    static float *pixels(ImageEffect::Image &image) { return static_cast<float *>(image.getPointerProperty(kOfxImagePropData)); }

    /// a node that fills its output with value, and keeps it
    ImageEffect::GPUImagePtr fill(CU::Stream &stream, float value, bool *ran = nullptr)
    {
      TestImage image(output, kOfxBitDepthFloat, kOfxImageComponentRGBA, bounds, 0);
      CU::RenderSession session(instance, stream);
      ImageEffect::Image *out = session.setOutput(output, image, bounds);
      if (!out) {
        return nullptr;
      }
      float *o = pixels(*out);
      const size_t n = components;
      Fake::enqueue(stream.native(), [=] {
        std::fill(o, o + n, value);
        if (ran) {
          *ran = true;
        }
      });
      return session.canKeepOutput() ? session.keepOutput() : nullptr;
    }

    /// enqueues on stream: to = from + 1
    void addOne(CU::Stream &stream, ImageEffect::Image &from, ImageEffect::Image &to) const
    {
      const float *i = pixels(from);
      float *o = pixels(to);
      const size_t n = components;
      Fake::enqueue(stream.native(), [=] {
        for (size_t k = 0; k < n; ++k) {
          o[k] = i[k] + 1;
        }
      });
    }

    /// what session gives for the source clip, kept in kept only
    ImageEffect::Image *given(CU::RenderSession &session, const ImageEffect::GPUImagePtr &kept) const
    {
      return given(session, kept, bounds);
    }
    ImageEffect::Image *given(CU::RenderSession &session, const ImageEffect::GPUImagePtr &kept, const OfxRectI &b) const
    {
      ImageEffect::Image *image = new KeptInput(source, kept, b);
      ImageEffect::Image *in = session.getImage(source, image);
      image->releaseReference();
      return in;
    }

    /// kept's pixels are all value (CU::readBack())
    bool all(const ImageEffect::GPUImagePtr &kept, float value)
    {
      TestImage to(output, kOfxBitDepthFloat, kOfxImageComponentRGBA, bounds, 0);
      return kept && CU::readBack(*kept, to, bounds) == Wait::Done && allPixels(to, value);
    }
    bool allPixels(ImageEffect::Image &image, float value) const
    {
      const float *p = pixels(image);
      return std::all_of(p, p + components, [value](float v) { return v == value; });
    }
  };

  /// Six renders of GPUGain in a row on one Stream, each reading the output of the one before on the
  /// device, which the host then drops: nothing is uploaded, read back nor waited for between them,
  /// and the pixels are those of the same chain through host memory (a gain of 0.5 is exact). On the
  /// fake driver with the checks' "kernel", and on a real device.
  void checkGainChain(CUDATestInstance &instance, CU::Device &device, const std::string &suffix, bool fake)
  {
    std::vector<float> first, last;
    ImageEffect::GPUImagePtr kept, firstKept;
    std::string trace;
    float firstError = INFINITY;
    {
      CU::Stream stream(device);
      const auto pixelsOf = [](ImageEffect::Image &image) {
        const OfxRectI b = image.getBounds();
        const float *p = static_cast<const float *>(image.getPointerProperty(kOfxImagePropData));
        return std::vector<float>(p, p + static_cast<size_t>(b.x2 - b.x1) * static_cast<size_t>(b.y2 - b.y1) * 4);
      };
      const auto node = [&](bool keep, ImageEffect::GPUTransferCounts &counts) {
        instance.keptInput = kept;
        const RenderResult r = GPUChecks::renderGPUGain(instance, "ramp", false,
                                                        [&](MyHost::MyClipInstance &output, ImageEffect::Image &outputImage,
                                                            const OfxRectI &window, const std::function<OfxStatus()> &actions,
                                                            RenderResult &result) {
          CU::RenderSession session(instance, stream);
          session.setOutput(output, outputImage, window);
          instance.session = &session;
          result.status = actions();
          instance.session = nullptr;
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
        instance.keptInput = nullptr;
        return r.status == kOfxStatOK && !r.failed && (keep ? kept != nullptr : r.readBack);
      };
      Fake::g.transfers.clear();
      ImageEffect::GPUTransferCounts a, b, c;
      bool ok = node(true, a);
      firstKept = kept;
      for (int i = 0; ok && i < 4; ++i) {
        ok = node(true, b);
      }
      ok = ok && node(false, c);
      trace = transferTrace(stream.native());
      check("a chain of six renders: kept, then read back" + suffix, ok);
      if (!ok) {
        return;
      }
      check("... transferCounts()" + suffix, a.uploads == 1 && a.kept == 1 && a.readbacks == 0 && a.reused == 0 && a.waits == 0 &&
            b.uploads == 0 && b.kept == 1 && b.readbacks == 0 && b.reused == 1 && b.copies == 0 && b.waits == 0 &&
            c.uploads == 0 && c.kept == 0 && c.readbacks == 1 && c.reused == 1 && c.copies == 0 && c.waits == 0);
      const RenderResult back = GPUChecks::renderGPUGain(instance, "ramp", false,
                                                         [&](MyHost::MyClipInstance &, ImageEffect::Image &outputImage, const OfxRectI &window,
                                                             const std::function<OfxStatus()> &, RenderResult &result) {
        result.status = kOfxStatOK;
        result.readBack = CU::readBack(*firstKept, outputImage, window) == Wait::Done;
        first = pixelsOf(outputImage);
      });
      firstError = back.readBack ? back.maxError : INFINITY;
    }
    check("... readBack() gives the first render's expected pixels" + suffix, firstError <= 1e-6f);
    bool same = !first.empty() && first.size() == last.size();
    for (size_t i = 0; same && i < first.size(); ++i) {
      same = last[i] == first[i] * (i % 4 == 3 ? 1.f : 0.03125f);
    }
    check("... the last render's pixels are the first one's times 0.5 five times" + suffix, same);
    firstKept.reset();
    if (fake) {
      const std::string clear = ", cuMemsetD8Async@stream";
      check("... one upload, no wait before the last render's readback (" + trace + ")" + suffix,
            trace.find("cuMemsetD8Async@stream, cuMemcpy2DAsync HtoD@stream" + clear + clear + clear + clear + clear +
                       ", cuMemcpy2DAsync DtoH@stream, cuStreamSynchronize@stream") == 0);
      check("... all the memory freed with the images, after their Stream" + suffix, Fake::g.memory.empty());
    }
  }

  /// which outputs can be kept, and what a session gives of a kept image
  void checkKeptOutputs(ChainChecks &c, const std::string &suffix)
  {
    CU::Stream stream(c.device);
    {
      TestImage image(c.output, kOfxBitDepthFloat, kOfxImageComponentRGBA, c.bounds, 0);
      CU::RenderSession session(c.instance, stream);
      check("canKeepOutput(): not without an output", !session.canKeepOutput());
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
      check("the kept image's properties" + suffix,
            kept->api() == ImageEffect::GPUImage::API::CUDA && kept->device() == &c.device && kept->available() &&
            kept->depth() == kOfxBitDepthFloat && kept->components() == kOfxImageComponentRGBA &&
            kept->rowBytes() == 8 * 16 && kept->bytes() == 8 * 16 * 4 && kept->bounds().x1 == c.bounds.x1 &&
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
      CU::RenderSession session(c.instance, stream);
      check("an output without host memory can be kept" + suffix,
            session.setOutput(c.output, image, c.bounds) && session.canKeepOutput() && session.keepOutput());
      check("... and isn't read back" + suffix, !session.readOutput() && session.failed());
    }
    {
      CU::RenderSession session(c.instance, stream);
      Fake::g.failAlloc = true;
      TestImage image(c.source, kOfxBitDepthFloat, kOfxImageComponentRGBA, { 0, 0, 9, 9 }, 0);  // (no idle memory of that size)
      const bool none = !session.getImage(c.source, &image);
      Fake::g.failAlloc = false;
      check("no memory for an input: outOfMemory(), with the reason" + suffix,
            none && session.outOfMemory() && !session.refused() && session.failure().find("OUT_OF_MEMORY") != std::string::npos);
    }

    const ImageEffect::GPUImagePtr kept = c.fill(stream, 3);
    if (!kept) {
      check("an image to read" + suffix, false);
      return;
    }
    {
      CU::RenderSession session(c.instance, stream);
      ImageEffect::Image *whole = c.given(session, kept);
      const OfxRectI part = { c.bounds.x1 + 2, c.bounds.y1 + 1, c.bounds.x2 - 1, c.bounds.y2 };
      ImageEffect::Image *crop = c.given(session, kept, part);
      const bool ok = whole && crop;
      check("a part of a kept image: its own rows, no copy, twice in one session" + suffix,
            ok && c.pixels(*crop) == c.pixels(*whole) + (1 * 8 + 2) * 4 && crop->getIntProperty(kOfxImagePropRowBytes) == 8 * 16 &&
            crop->getBounds().x1 == part.x1 && crop->getBounds().y2 == part.y2 && session.transferCounts().reused == 2 &&
            session.transferCounts().uploads == 0);
      for (ImageEffect::Image *i : { whole, crop }) {
        if (i) {
          i->releaseReference();
        }
      }
      OfxRectI larger = c.bounds;
      larger.x2 += 1;
      check("a kept image that lacks some of the pixels, without host memory: the session fails" + suffix,
            !c.given(session, kept, larger) && session.failed() && !session.refused());
    }
    {
      // on another Device: its host pixels are uploaded, if it has any
      std::unique_ptr<CU::Device> other = CU::createDevice(Fake::hooks(), 1);
      CU::Stream s(*other);
      TestImage image(c.source, kOfxBitDepthFloat, kOfxImageComponentRGBA, c.bounds, 0);  // (outlives the session)
      CU::RenderSession session(c.instance, s);
      image.setGPUImage(kept, ImageEffect::GPUImageUse::Last);
      ImageEffect::Image *in = session.getImage(c.source, &image);
      check("an image kept on another device: its host pixels are uploaded" + suffix,
            in && session.transferCounts().uploads == 1 && session.transferCounts().reused == 0);
      if (in) {
        in->releaseReference();
      }
      check("... and without any, the session fails" + suffix, !c.given(session, kept) && session.failed());
    }

    // readBack(): a part, also to top-down rows; the other pixels stay
    for (const int rows : { 0, 1, -1 }) {
      TestImage to(c.output, kOfxBitDepthFloat, kOfxImageComponentRGBA, c.bounds, rows);
      const std::vector<char> before = to.pixels();
      const OfxRectI part = { c.bounds.x1 + 1, c.bounds.y1 + 2, c.bounds.x1 + 3, c.bounds.y1 + 3 };
      const bool done = CU::readBack(*kept, to, part) == Wait::Done;
      bool right = done;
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
          CU::readBack(*kept, bytes, c.bounds, &error) == Wait::Failed && !error.empty());
  }

  /// What the work uses stays until the next wait, and a dropped image's memory can be used again on
  /// the same stream at once.
  void checkChainMemory(ChainChecks &c, const std::string &suffix)
  {
    const bool ordered = c.device.streamOrderedMemory();
    {
      // the host image of an upload, and a long chain
      struct Watched : TestImage {
        Watched(ImageEffect::ClipInstance &clip, const OfxRectI &b, bool &gone)
          : TestImage(clip, kOfxBitDepthFloat, kOfxImageComponentRGBA, b, 0), _gone(gone) {}
        ~Watched() override { _gone = true; }
        bool &_gone;
      };
      CU::Stream stream(c.device);
      bool gone = false;
      const int allocs = Fake::g.allocs, freedWhileBusy = Fake::g.freedWhileBusy, syncs = Fake::g.syncs;
      ImageEffect::GPUImagePtr last;
      for (int node = 0; node < 6; ++node) {
        TestImage out(c.output, kOfxBitDepthFloat, kOfxImageComponentRGBA, c.bounds, 0);
        CU::RenderSession session(c.instance, stream);
        ImageEffect::Image *o = session.setOutput(c.output, out, c.bounds);
        ImageEffect::Image *i = nullptr;
        if (node == 0) {
          Fake::enqueue(stream.native(), [] {});  // (so that the upload is pending)
          Watched *image = new Watched(c.source, c.bounds, gone);
          std::fill(c.pixels(*image), c.pixels(*image) + c.components, 1.f);
          i = session.getImage(c.source, image);
          image->releaseReference();
        } else {
          i = c.given(session, last);
        }
        if (!o || !i) {
          check("a node of a long chain" + suffix, false);
          return;
        }
        c.addOne(stream, *i, *o);
        i->releaseReference();
        last = session.keepOutput();  // (the image before is dropped while the work that reads it is pending)
      }
      check("six nodes in a row: no wait, the uploaded host image still held, no memory freed under the work" + suffix,
            Fake::g.syncs == syncs && !gone && Fake::g.freedWhileBusy == freedWhileBusy && Fake::pending() > 0);
      if (!ordered) {
        check("... the dropped images' memory used again: " + std::to_string(Fake::g.allocs - allocs) + " allocations for 7 images" + suffix,
              Fake::g.allocs - allocs == 2);
      }
      check("... the expected pixels" + suffix, c.all(last, 7));
      check("... and the host image released by the wait" + suffix, gone);
      last.reset();
      check("wait(): Done" + suffix, stream.wait() == Wait::Done);
      check("... nothing left on the device" + suffix, Fake::g.memory.empty());
    }
    {
      // dropped on another thread, without a current context; and after its Stream
      ImageEffect::GPUImagePtr a, b;
      {
        CU::Stream stream(c.device);
        a = c.fill(stream, 1);
        b = c.fill(stream, 2);
        std::thread([&a] { a.reset(); }).join();
      }
      check("an image after its Stream's end: its pixels" + suffix, Fake::g.memory.size() == 1 && c.all(b, 2));
      std::thread([&b] { b.reset(); }).join();
      check("images dropped on another thread, before and after their Stream's end: freed" + suffix, Fake::g.memory.empty());
    }
    {
      // two threads that wait at once, and a third that drops images
      CU::Stream stream(c.device);
      bool done = true;
      for (int i = 0; i < 50; ++i) {
        ImageEffect::GPUImagePtr a = c.fill(stream, 1), b = c.fill(stream, 2);
        bool one = false, two = false;
        std::thread t1([&] { one = stream.wait() == Wait::Done; }), t2([&] { two = stream.wait() == Wait::Done; });
        std::thread t3([&] { a.reset(); });
        t1.join();
        t2.join();
        t3.join();
        done = done && one && two && c.all(b, 2);
      }
      check("wait() on two threads at once: Done for both" + suffix, done);
    }
  }

  /// An image kept on one Stream and read by a render on another
  void checkOtherStream(ChainChecks &c, const std::string &suffix)
  {
    CU::Stream producer(c.device), reader(c.device);
    bool ran = false;
    ImageEffect::GPUImagePtr kept = c.fill(producer, 5, &ran);
    if (!kept) {
      check("an image on another stream" + suffix, false);
      return;
    }
    const float *memory = nullptr;
    ImageEffect::GPUImagePtr result;
    {
      // the producer's stream has an open session: refused, not waited for
      CU::RenderSession open(c.instance, producer);
      CU::RenderSession session(c.instance, reader);
      const int syncs = Fake::g.syncs;
      Fake::g.log.clear();
      check("an image whose stream has an open session: refused(), nothing waited for" + suffix,
            !c.given(session, kept) && session.failed() && session.refused() && !session.outOfMemory() &&
            !session.failure().empty() && Fake::g.syncs == syncs && !ran);
      std::string error;
      check("... wait(): Refused" + suffix, producer.wait(&error) == Wait::Refused && !error.empty() && !ran);
      TestImage to(c.output, kOfxBitDepthFloat, kOfxImageComponentRGBA, c.bounds, 0);
      check("... readBack(): Refused" + suffix, CU::readBack(*kept, to, c.bounds) == Wait::Refused && !ran);
      check("... the device stays usable()" + suffix, c.device.usable());
      // another failure of the same session: not only refused
      session.keepOutput();
      check("... refused() is false after another failure" + suffix, !session.refused() && session.failed());
    }
    ran = false;
    kept = c.fill(producer, 5, &ran);
    {
      TestImage out(c.output, kOfxBitDepthFloat, kOfxImageComponentRGBA, c.bounds, 0);
      CU::RenderSession session(c.instance, reader);
      ImageEffect::Image *o = session.setOutput(c.output, out, c.bounds);
      ImageEffect::Image *i = c.given(session, kept);
      ImageEffect::Image *again = c.given(session, kept);
      check("an image of another stream: that stream is waited for, once" + suffix,
            o && i && again && ran && session.transferCounts().waits == 1 && session.transferCounts().reused == 2);
      for (ImageEffect::Image *image : { i, again }) {
        if (image) {
          image->releaseReference();
        }
      }
    }
    {
      // two threads that each need the same other stream's work
      bool right = true;
      for (int k = 0; k < 50; ++k) {
        const ImageEffect::GPUImagePtr a = c.fill(producer, 8), b = c.fill(producer, 9);
        CU::RenderSession session(c.instance, reader);
        ImageEffect::Image *i = nullptr, *j = nullptr;
        std::thread t1([&] { i = c.given(session, a); }), t2([&] { j = c.given(session, b); });
        t1.join();
        t2.join();
        right = right && i && j && c.allPixels(*i, 8) && c.allPixels(*j, 9) && session.transferCounts().waits >= 1;
        for (ImageEffect::Image *image : { i, j }) {
          if (image) {
            image->releaseReference();
          }
        }
      }
      check("getImage() on two threads at once, for images of the same other stream: both complete" + suffix, right);
    }
    {
      TestImage out(c.output, kOfxBitDepthFloat, kOfxImageComponentRGBA, c.bounds, 0);
      kept = c.fill(producer, 5);
      CU::RenderSession session(c.instance, reader);
      ImageEffect::Image *o = session.setOutput(c.output, out, c.bounds);
      ImageEffect::Image *i = c.given(session, kept);
      if (!o || !i) {
        check("an image of another stream, again" + suffix, false);
        return;
      }
      memory = c.pixels(*i);
      c.addOne(reader, *i, *o);
      i->releaseReference();
      result = session.keepOutput();
    }
    // the host drops it, and a render on the producer's stream overwrites the memory it gets
    kept.reset();
    bool reused = false;
    {
      TestImage out(c.output, kOfxBitDepthFloat, kOfxImageComponentRGBA, c.bounds, 0);
      CU::RenderSession session(c.instance, producer);
      ImageEffect::Image *o = session.setOutput(c.output, out, c.bounds);
      reused = o && c.pixels(*o) == memory;
      session.readOutput();
    }
    check("... its memory isn't used again while the reader's work is pending" + suffix, !reused);
    check("... and the reader gets the old pixels" + suffix, c.all(result, 6));
    result.reset();
    reader.wait();
    producer.wait();
    check("... all freed once the reader was waited for" + suffix, Fake::g.memory.empty());

    // the same, but a session nested in the reader's waits for the stream between the fetch of the
    // image and the work that reads it
    kept = c.fill(producer, 5);
    {
      TestImage out(c.output, kOfxBitDepthFloat, kOfxImageComponentRGBA, c.bounds, 0);
      CU::RenderSession session(c.instance, reader);
      ImageEffect::Image *o = session.setOutput(c.output, out, c.bounds);
      ImageEffect::Image *i = c.given(session, kept);
      if (!o || !i) {
        check("an image of another stream, with a nested session" + suffix, false);
        return;
      }
      memory = c.pixels(*i);
      {
        TestImage nestedOut(c.output, kOfxBitDepthFloat, kOfxImageComponentRGBA, c.bounds, 0);
        CU::RenderSession nested(c.instance, reader);
        nested.setOutput(c.output, nestedOut, c.bounds);
        check("a session nested in another one's reads its output back" + suffix, nested.readOutput());
      }
      c.addOne(reader, *i, *o);
      i->releaseReference();
      result = session.keepOutput();
    }
    kept.reset();
    check("... the image of another stream that the outer one fetched before stays on the device while its work is pending" + suffix,
          Fake::g.memory.count(static_cast<Fake::Ptr>(reinterpret_cast<uintptr_t>(memory))) == 1 && Fake::pending() > 0);
    c.fill(producer, 9);
    producer.wait();
    check("... and the outer one gets its pixels" + suffix, c.all(result, 6));
    result.reset();

    // a session of two frames: the first is read back, the second kept, and read elsewhere while the session is open
    {
      TestImage out(c.output, kOfxBitDepthFloat, kOfxImageComponentRGBA, c.bounds, 0);
      CU::RenderSession session(c.instance, producer);
      session.setOutput(c.output, out, c.bounds);
      const bool read = session.readOutput();
      ran = false;
      session.setOutput(c.output, out, c.bounds);
      Fake::enqueue(producer.native(), [&ran] { ran = true; });
      kept = session.keepOutput();
      CU::RenderSession other(c.instance, reader);
      check("an image kept by a session still open, after a wait: refused() on another stream, not given unfinished" + suffix,
            read && kept && !c.given(other, kept) && other.refused() && !ran);
    }
    check("... and given once that session ended" + suffix, c.all(kept, 0) && ran);
    kept.reset();
    reader.wait();
    producer.wait();
    check("... all freed" + suffix, Fake::g.memory.empty());
  }

  /// No error of a kept image's work is lost, whichever wait finds it, and each is told once
  void checkChainErrors(ChainChecks &c, const std::string &suffix)
  {
    const std::string launch = "CUDA_ERROR_LAUNCH_OUT_OF_RESOURCES";
    const auto fails = [](const std::function<void()> &f) {
      Fake::g.failSync = Fake::kLaunchOutOfResources;
      Fake::g.failAfterWork = true;
      f();
      Fake::g.failSync = Fake::kSuccess;
      Fake::g.failAfterWork = false;
    };
    /// a session on stream that fails for a reason of its own, and so waits as it ends
    const auto failedSession = [&c](CU::Stream &stream) {
      CU::RenderSession session(c.instance, stream);
      session.keepOutput();
    };
    for (const bool useReadBack : { false, true }) {
      CU::Stream stream(c.device);
      const ImageEffect::GPUImagePtr a = c.fill(stream, 1);
      fails([&] { failedSession(stream); });
      {
        CU::RenderSession session(c.instance, stream);
        check("a node fails, and the next session's own wait finds it: the image isn't given" + suffix,
              !c.given(session, a) && session.failure().find(launch) != std::string::npos && !session.outOfMemory());
      }
      std::string error;
      TestImage to(c.output, kOfxBitDepthFloat, kOfxImageComponentRGBA, c.bounds, 0);
      const Wait first = useReadBack ? CU::readBack(*a, to, c.bounds, &error) : stream.wait(&error);
      check(std::string("... the next ") + (useReadBack ? "readBack()" : "wait()") + ": Failed, with the error" + suffix,
            first == Wait::Failed && error.find(launch) != std::string::npos);
      check("... and the one after it: Done" + suffix, stream.wait(&error) == Wait::Done && error.empty());
    }
    {
      // readOutput() tells it too
      CU::Stream stream(c.device);
      const ImageEffect::GPUImagePtr a = c.fill(stream, 1);
      fails([&] { failedSession(stream); });
      TestImage out(c.output, kOfxBitDepthFloat, kOfxImageComponentRGBA, c.bounds, 0);
      bool read = true;
      {
        CU::RenderSession session(c.instance, stream);
        session.setOutput(c.output, out, c.bounds);
        read = session.readOutput();
        check("... readOutput() of a later render: false, with the error" + suffix,
              !read && session.failure().find(launch) != std::string::npos);
      }
      check("... then wait(): Done" + suffix, stream.wait() == Wait::Done);
    }
    {
      // nothing kept: the error is that session's only
      CU::Stream stream(c.device);
      fails([&] {
        CU::RenderSession session(c.instance, stream);
        Fake::enqueue(stream.native(), [] {});
      });
      check("without a kept image, an error of a render doesn't fail the next wait()" + suffix, stream.wait() == Wait::Done);
      const ImageEffect::GPUImagePtr a = c.fill(stream, 1);
      check("... nor the next render" + suffix, stream.wait() == Wait::Done);
      fails([&] {
        CU::RenderSession session(c.instance, stream);
        Fake::enqueue(stream.native(), [] {});
      });
      check("... nor an image whose work was waited for before" + suffix, c.all(a, 1));
    }
    {
      // found by a reader on another stream: it fails, the error stays with the producer, for all its images
      CU::Stream producer(c.device), reader(c.device);
      const ImageEffect::GPUImagePtr a = c.fill(producer, 1), b = c.fill(producer, 2);
      fails([&] {
        CU::RenderSession session(c.instance, reader);
        check("an image of another stream whose work failed: the session fails, with the error" + suffix,
              !c.given(session, a) && session.failure().find(launch) != std::string::npos && !session.refused());
      });
      {
        CU::RenderSession session(c.instance, reader);
        check("... as with any other image of that stream" + suffix, !c.given(session, b) && session.failed());
      }
      check("... the reader's stream has no error" + suffix, reader.wait() == Wait::Done);
      check("... the producer's wait() tells it, once" + suffix, producer.wait() == Wait::Failed && producer.wait() == Wait::Done);
    }
    for (const bool innerReads : { false, true }) {
      for (const bool keep : { false, true }) {
        // a nested session's wait finds the error of the outer one's work
        CU::Stream stream(c.device);
        TestImage out(c.output, kOfxBitDepthFloat, kOfxImageComponentRGBA, c.bounds, 0);
        CU::RenderSession outer(c.instance, stream);
        outer.setOutput(c.output, out, c.bounds);
        Fake::enqueue(stream.native(), [] {});
        fails([&] {
          TestImage innerOut(c.output, kOfxBitDepthFloat, kOfxImageComponentRGBA, c.bounds, 0);
          CU::RenderSession inner(c.instance, stream);
          inner.setOutput(c.output, innerOut, c.bounds);
          if (innerReads) {
            inner.readOutput();
          }
        });
        const bool none = keep ? !outer.keepOutput() : !outer.readOutput();
        check(std::string("an error found by a nested session's ") + (innerReads ? "readOutput()" : "end") + ": the outer one's " +
              (keep ? "keepOutput()" : "readOutput()") + " fails, with the error" + suffix,
              none && outer.failed() && outer.failure().find(launch) != std::string::npos);
      }
    }
    {
      // on a device of its own: Hooks::driverCall throws in the Stream's last wait; and a sticky error
      const bool ordered = c.device.streamOrderedMemory();
      bool throws = false;
      CU::Hooks hooks = Fake::hooks();
      hooks.driverCall = [&throws](const std::function<void()> &call) {
        if (throws) {
          throws = false;
          throw std::runtime_error("the host's hook");
        }
        call();
      };
      Fake::g.pools = ordered;
      const std::unique_ptr<CU::Device> device = CU::createDevice(hooks, 0);
      Fake::g.pools = true;
      if (!device) {
        check("a device with a hook that throws" + suffix, false);
        return;
      }
      ChainChecks d(c.instance, *device);
      void *leakedStream = nullptr;
      ImageEffect::GPUImagePtr a;
      {
        CU::Stream stream(*device);
        a = d.fill(stream, 1);
        leakedStream = stream.native();
        throws = true;
      }
      CU::Stream other(*device);
      TestImage to(c.output, kOfxBitDepthFloat, kOfxImageComponentRGBA, c.bounds, 0);
      check("the hook throws in a Stream's last wait: its image isn't available(), nor read back" + suffix,
            a && !a->available() && CU::readBack(*a, to, c.bounds) == Wait::Failed);
      {
        CU::RenderSession session(c.instance, other);
        check("... nor given to a render" + suffix, !d.given(session, a) && session.failed());
      }
      const int frees = Fake::g.frees;
      a.reset();
      check(std::string("... its memory is ") + (ordered ? "leaked" : "freed (cuMemFree)") + suffix,
            Fake::g.frees == frees + (ordered ? 0 : 1) && Fake::g.memory.size() == (ordered ? 1u : 0u));
      // (the leaks, for the checks that come after)
      Fake::g.memory.clear();
      Fake::g.frees += ordered ? 1 : 0;
      check("... and so is the stream" + suffix, Fake::g.streams.erase(static_cast<Fake::Stream *>(leakedStream)) == 1);
      delete static_cast<Fake::Stream *>(leakedStream);
      CU::Stream stream(*device);
      a = d.fill(stream, 1);
      Fake::g.failSync = Fake::kLaunchFailed;
      Fake::g.failAfterWork = true;
      const Wait wait = stream.wait();
      Fake::g.failSync = Fake::kSuccess;
      Fake::g.failAfterWork = false;
      check("a sticky error: wait() Failed, the image isn't available() nor read back" + suffix,
            wait == Wait::Failed && a && !a->available() && CU::readBack(*a, to, c.bounds) == Wait::Failed);
    }
    {
      // two waits at once, and the driver gives the error to the reader's only, which records it last
      CU::Stream producer(c.device), reader(c.device);
      const ImageEffect::GPUImagePtr a = c.fill(producer, 1);
      Wait during = Wait::Refused;
      Fake::g.onFailedSync = [&] { during = producer.wait(); };
      fails([&] {
        CU::RenderSession session(c.instance, reader);
        check("a wait() that ends Done while the reader's finds an error: the reader fails" + suffix,
              !c.given(session, a) && session.failed() && during == Wait::Done);
      });
      check("... and the next wait() tells the error, once" + suffix,
            producer.wait() == Wait::Failed && producer.wait() == Wait::Done);
    }
    {
      Fake::g.log.clear();
      ImageEffect::GPUImagePtr a;
      {
        CU::Stream stream(c.device);
        a = c.fill(stream, 1);
        fails([&] { failedSession(stream); });
        Fake::g.log.clear();
      }
      check("a Stream that ends with an error that nobody was told: logged" + suffix, Fake::logged("CUDA: cuStreamSynchronize: " + launch));
      CU::Stream other(c.device);
      CU::RenderSession session(c.instance, other);
      check("... and its images aren't given" + suffix, !c.given(session, a) && session.failed());
    }
    {
      // the Stream's last wait fails: its stream is destroyed, and the image left is freed without
      // it (cuMemFree), or leaked if it is stream-ordered, which cuMemFree doesn't synchronize
      const int destroyed = Fake::g.streamsDestroyed;
      ImageEffect::GPUImagePtr a;
      fails([&] {
        CU::Stream stream(c.device);
        a = c.fill(stream, 1);
      });
      const int frees = Fake::g.frees;
      Fake::g.log.clear();
      a.reset();
      const bool ordered = c.device.streamOrderedMemory();
      check("an image dropped after its stream was destroyed with its work unfinished: " +
            std::string(ordered ? "leaked, with a warning" : "freed") + suffix,
            Fake::g.streamsDestroyed == destroyed + 1 && Fake::g.badCalls == 0 && Fake::g.frees == frees + (ordered ? 0 : 1) &&
            Fake::g.memory.size() == (ordered ? 1u : 0u) && Fake::logged("CUDA: the last wait for the stream failed") == ordered);
      // (the leak, for the checks that come after)
      Fake::g.memory.clear();
      Fake::g.frees += ordered ? 1 : 0;
    }
  }

  /// A plug-in without streams after renders whose work is pending on the Stream
  void checkChainWithoutStream(ChainChecks &c, const std::string &suffix)
  {
    Property::Set &props = c.instance.getProps();
    const auto withoutStreams = [&props](const std::function<void()> &f) {
      props.setStringProperty(kOfxImageEffectPropCudaStreamSupported, "false");
      f();
      props.setStringProperty(kOfxImageEffectPropCudaStreamSupported, "true");
    };
    CU::Stream stream(c.device);
    bool ran = false;
    ImageEffect::GPUImagePtr a = c.fill(stream, 4, &ran), b;
    withoutStreams([&] {
      TestImage out(c.output, kOfxBitDepthFloat, kOfxImageComponentRGBA, c.bounds, 0);
      CU::RenderSession session(c.instance, stream);
      check("a plug-in without streams: the work before is waited for before its render" + suffix, session.ok() && ran && session.transferCounts().waits == 1);
      ImageEffect::Image *o = session.setOutput(c.output, out, c.bounds);
      ImageEffect::Image *i = c.given(session, a);
      check("... it gets the kept image" + suffix, o && i && *c.pixels(*i) == 4);
      if (o && i) {
        std::transform(c.pixels(*i), c.pixels(*i) + c.components, c.pixels(*o), [](float v) { return v + 1; });
      }
      if (i) {
        i->releaseReference();
      }
      b = session.keepOutput();
    });
    check("... and its output can be kept" + suffix, c.all(b, 5));
    a.reset();
    stream.wait();  // (the fake driver drops the pending frees too when a wait fails)
    a = c.fill(stream, 4);
    Fake::g.failSync = Fake::kLaunchOutOfResources;
    Fake::g.failAfterWork = true;
    withoutStreams([&] {
      CU::RenderSession session(c.instance, stream);
      check("the work before a plug-in without streams failed: the session isn't ok(), and failed()" + suffix,
            !session.ok() && session.failed() && !session.failure().empty() && CU::cpuRetryAllowed(c.instance, session, kOfxStatOK));
    });
    Fake::g.failSync = Fake::kSuccess;
    Fake::g.failAfterWork = false;
    check("... wait() tells the error" + suffix, stream.wait() == Wait::Failed);
    {
      // nested in a session that waited before it kept its output
      TestImage out(c.output, kOfxBitDepthFloat, kOfxImageComponentRGBA, c.bounds, 0);
      CU::RenderSession session(c.instance, stream);
      session.setOutput(c.output, out, c.bounds);
      session.readOutput();
      ran = false;
      session.setOutput(c.output, out, c.bounds);
      Fake::enqueue(stream.native(), [&ran] { ran = true; });
      a = session.keepOutput();
      withoutStreams([&] {
        CU::RenderSession nested(c.instance, stream);
        check("an image kept by a session still open: waited for before the render of a plug-in without streams" + suffix,
              a && nested.ok() && ran && nested.transferCounts().waits == 1);
      });
    }
  }

  void checkChains(CUDATestInstance &instance, CU::Device &device)
  {
    const std::string suffix = device.streamOrderedMemory() ? " (stream-ordered memory)" : " (no memory pools)";
    instance.cudaActions = Actions::FakeKernel;
    checkGainChain(instance, device, suffix, true);
    instance.cudaActions = Actions::Plugin;
    ChainChecks c(instance, device);
    checkKeptOutputs(c, suffix);
    checkChainMemory(c, suffix);
    checkOtherStream(c, suffix);
    checkChainErrors(c, suffix);
    checkChainWithoutStream(c, suffix);
    check("the chains: all the device memory freed (" + std::to_string(Fake::g.memory.size()) +
          " left), the driver calls had the context they need (" + std::to_string(Fake::g.badCalls) + " without)" + suffix,
          Fake::g.memory.empty() && Fake::g.badCalls == 0 && Fake::tCurrent.empty());
  }

  /// the renders of GPUGain built with CUDA on a real device (never run in CI)
  /// #388.
  void checkDeviceRenders(CUDATestInstance &instance, CU::Device &device)
  {
    // (the copies need a CUDA session, not GPUGain's kernel, which they don't run: a GPUGain built
    // without CUDA says it has it for them, as on the fake driver, and only its render is skipped)
    Property::Set &props = instance.getProps();
    const std::string built = props.getStringProperty(kOfxImageEffectPropCudaRenderSupported);
    props.setStringProperty(kOfxImageEffectPropCudaRenderSupported, "true");
    checkCopies(device, instance, *instance.getClip(kOfxImageEffectOutputClipName), false);
    props.setStringProperty(kOfxImageEffectPropCudaRenderSupported, built);
    if (built != "true") {
      skip("GPUGain was built without CUDA (OFX_SUPPORTS_CUDARENDER): its CUDA render", "OFXH_REQUIRE_CUDA");
      return;
    }
    RenderResult cpu = render(instance, device, false, "ramp");
    check("CPU render on the CUDA device's host: the expected pixels", cpu.status == kOfxStatOK && cpu.maxError <= 1e-6f);
    RenderResult r = render(instance, device, true, "ramp");
    check("GPUGain's CUDA render: kOfxStatOK, read back, the expected pixels (max error " + std::to_string(r.maxError) + ")",
          r.status == kOfxStatOK && r.readBack && !r.failed && r.maxError <= 1e-6f);
    check("GPUGain's CUDA render: kOfxImageEffectPropCudaEnabled 1 and a stream in the inArgs",
          instance.args.size() == 3 && instance.args[1].enabled == 1 && instance.args[1].hasStream && instance.args[1].stream);
    checkGainChain(instance, device, " (GPUGain, CUDA device)", false);
    r = render(instance, device, true, "none");
    check("GPUGain's CUDA render without a source: kOfxStatGPURenderFailed, the CPU retry allowed",
          r.status == kOfxStatGPURenderFailed && r.cpuRetry);
    // (GPUGain's CUDA kernel writes the whole output, so a render can't leave pixels unwritten on a
    // device: the fake driver's checks and the hosts' tests with Tester cover that)
    CU::Hooks hooks = device.hooks();
    hooks.floatOutputClearBits = MyHost::kNonFiniteUnwrittenBits;
    std::unique_ptr<CU::Device> nanDevice = CU::createDevice(hooks, device.info().index);
    check("the CUDA device again, with Hooks::floatOutputClearBits 0x7fc0cdcd", nanDevice != nullptr);
    if (nanDevice) {
      checkCopies(*nanDevice, instance, *instance.getClip(kOfxImageEffectOutputClipName), false);
      r = render(instance, *nanDevice, true, "ramp");
      check("GPUGain's CUDA render of the whole output, float outputs cleared to 0x7fc0cdcd: the expected pixels",
            r.status == kOfxStatOK && r.readBack && r.maxError <= 1e-6f);
    }
  }

  std::unique_ptr<CUDATestInstance> createGPUGain(ImageEffect::ImageEffectPlugin &plugin)
  {
    std::unique_ptr<CUDATestInstance> instance(dynamic_cast<CUDATestInstance *>(plugin.createInstance(kOfxImageEffectContextFilter, NULL)));
    check("createInstance", instance != nullptr);
    if (!instance) {
      return instance;
    }
    const OfxStatus created = instance->createInstanceAction();
    check("createInstanceAction", created == kOfxStatOK || created == kOfxStatReplyDefault);
    Param::DoubleInstance *scale = dynamic_cast<Param::DoubleInstance *>(instance->getParam("scale"));
    check("GPUGain's scale param set to 0.5", scale != nullptr);
    if (scale) {
      scale->set(0.5);
    }
    return instance;
  }

} // namespace

int main()
{
  {
    // the default loader: whatever this machine has
    std::string error;
    const std::vector<CU::DeviceInfo> devices = CU::listDevices(CU::Hooks(), &error);
    for (const CU::DeviceInfo &d : devices) {
      std::printf("  CUDA device %d: %s (compute capability %d.%d, PCI %s, %llu MB, driver %d)\n", d.index, d.name.c_str(),
                  d.computeMajor, d.computeMinor, d.pciBusId.c_str(), d.totalMem >> 20, d.driverVersion);
    }
    check("the default loader: CUDA devices, or the reason there are none (" + error + ")",
          !devices.empty() == error.empty());
  }

  checkLoader();
  std::unique_ptr<CU::Device> fake = CU::createDevice(Fake::hooks(), 0);
  check("a device of the fake driver", fake != nullptr);
  if (!fake) {
    std::printf("cudaRenderChecks: %d failure(s)\n", GPUChecks::gFailures);
    return 1;
  }
  checkStreams(*fake);

  PluginCache::useStdOFXPluginsLocation(false); // only OFX_PLUGIN_PATH
  CUDATestHost host;
  ImageEffect::gImageEffectHost = &host;
  // the host can pass CUDA memory and streams (a plug-in reads it in kOfxActionDescribe)
  host.getProperties().setStringProperty(kOfxImageEffectPropCudaRenderSupported, "true");
  host.getProperties().setStringProperty(kOfxImageEffectPropCudaStreamSupported, "true");
  const char *path = std::getenv("OFX_PLUGIN_PATH");
  const char *pluginId = "com.OpenFXSample.GPUGain"; // Support/Plugins/GPUGain
  ImageEffect::PluginCache imageEffectPluginCache(&host);
  ImageEffect::ImageEffectPlugin *plugin = nullptr;
  if (!path || !*path) {
    skip("OFX_PLUGIN_PATH is not set: the render checks");
  } else {
    imageEffectPluginCache.registerInCache(*PluginCache::getPluginCache());
    PluginCache::getPluginCache()->scanPluginFiles();
    plugin = imageEffectPluginCache.getPluginById(pluginId);
    if (!plugin) {
      skip(std::string("plug-in ") + pluginId + " in OFX_PLUGIN_PATH: the render checks");
    }
  }
  if (plugin) {
    std::unique_ptr<CUDATestInstance> instance = createGPUGain(*plugin);
    if (instance) {
      checkFakeRenders(host, *instance, *fake);
      checkParallelSessions(*instance, *fake);
      checkMemoryPool(*instance);
      std::unique_ptr<CU::Device> noPools = Fake::deviceWithoutPools();
      if (noPools) {
        checkParallelSessions(*instance, *noPools);
        checkChains(*instance, *noPools);
      }
      checkChains(*instance, *fake);
      check("the parallel sessions: the driver calls had the context they need, all the device memory freed",
            Fake::g.badCalls == 0 && Fake::g.memory.empty() && Fake::g.allocs == Fake::g.frees);
      instance->destroyInstanceAction();
    }
  }
  fake.reset();
  check("the fake device's streams and memory pool destroyed, its context released",
        Fake::g.streams.empty() && Fake::g.livePools.empty() && Fake::g.retains == Fake::g.releases);

  // a real CUDA device, if any (none in CI)
  std::string error;
  CU::Hooks hooks;
  hooks.log = [](LogLevel, const std::string &message) { std::printf("  %s\n", message.c_str()); };
  std::unique_ptr<CU::Device> device = CU::createDevice(hooks, -1, &error);
  if (!device) {
    skip("no CUDA device (" + error + "): the checks on a CUDA device", "OFXH_REQUIRE_CUDA");
  } else if (plugin) {
    std::unique_ptr<CUDATestInstance> instance = createGPUGain(*plugin);
    if (instance) {
      checkDeviceRenders(*instance, *device);
      instance->destroyInstanceAction();
    }
  } else {
    skip("the checks on a CUDA device need GPUGain", "OFXH_REQUIRE_CUDA");
  }
  std::printf("cudaRenderChecks: %d failure(s)\n", GPUChecks::gFailures);
  return GPUChecks::gFailures ? 1 : 0;
}
