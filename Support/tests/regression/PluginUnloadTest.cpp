// Copyright OpenFX and contributors to the OpenFX project.
// SPDX-License-Identifier: BSD-3-Clause

/*
  A regression test of #385 (#386), as a whole: plug-ins built with the Support library could
  not be unloaded on macOS (thread-local variables), and kept their static state.

  plugin-unload-test BINARY...: checks that each plug-in binary (the .ofx file in a bundle) is
  really unloaded by dlclose(), so that a host that unloads a plug-in and loads it again gets a new
  copy of its static state.

  Each binary is loaded, its OfxGetNumberOfPlugins() and OfxGetPlugin() are called (no host:
  setHost() and the actions are not), it is closed, and it must then be gone: dlopen() with
  RTLD_NOLOAD doesn't find it. OfxGetNumberOfPlugins() must not be negative (thread-scope-test.ofx,
  Support/tests/regression/ThreadScopeBundle.cpp, returns -1 if its ThreadScope checks fail). A binary may
  be given twice, to check that it works again when it is loaded again.

  The binary must also have no thread-local variables: macOS's dyld never unloads an image that
  has them (MH_HAS_TLV_DESCRIPTORS: MachOAnalyzer::neverUnload(),
  https://github.com/apple-oss-distributions/dyld/blob/fd8d0c4d52320ebf64db34f3cb280310d905c5ae/common/MachOAnalyzer.cpp#L2840),
  and the Support library used to give one to every plug-in (#385). On macOS the check is that
  header flag; on ELF systems (Linux, the BSDs) it is a PT_TLS program header, found with
  dl_iterate_phdr(): glibc does unload such a binary, but the check there catches on Linux CI
  what would pin the plug-in on macOS. A plug-in binary with Objective-C metadata (the Metal
  examples) is checked as any other: dyld's policy is that an image with Objective-C or Swift
  metadata is never unloaded, except an MH_BUNDLE (what add_ofx_plugin() and CMake MODULE
  libraries build) without Swift (MachOAnalyzer::neverUnload(),
  https://github.com/apple-oss-distributions/dyld/blob/fd8d0c4d52320ebf64db34f3cb280310d905c5ae/common/MachOAnalyzer.cpp#L2829-L2838).
  Measured on macOS 27 (bundles with their own Objective-C class, a category, a +load method or
  Metal are unloaded; an MH_DYLIB with Objective-C metadata and a bundle with Swift metadata stay
  loaded) and on macOS 15 (Objective-C++ Metal bundles are unloaded), not on older versions. For
  the dylib and the Swift bundle, the unload check is skipped. objc-bundle-test.ofx and
  objc-dylib-test.dylib (Support/tests/regression/ObjCBinary.mm) test the bundle and the dylib.

  Prints one line per binary, and exits with 0 if all passed. A failure is a line
  "FAILED regression: ...", a thread-local variable "FAILED regression: BINARY has thread-local
  variables (...)". A binary whose unload is not checked (it is loaded, called and closed only)
  gets a line "BINARY: unload not checked: REASON": a caller that requires the unload check can
  fail on "unload not checked:" (ctest's FAIL_REGULAR_EXPRESSION).

  A program of its own (not installed): plug-in repositories that use openfx with
  add_subdirectory() can run the target plugin-unload-test on their binaries (the CMake lines
  are in Support/CMakeLists.txt).
*/

#include <cstdint>
#include <cstdio>
#include <cstring>
#include <initializer_list>

#include <dlfcn.h>

#ifdef __APPLE__
#include <mach-o/getsect.h>
#include <mach-o/loader.h>
#elif defined(__linux__) || defined(__FreeBSD__) || defined(__NetBSD__) || defined(__OpenBSD__) || \
    defined(__DragonFly__)
#include <link.h> // dl_iterate_phdr()
#define OFX_UNLOAD_TEST_ELF 1
#endif

#include "ofxCore.h"

namespace {

typedef int (*GetNumberOfPlugins)(void);
typedef OfxPlugin* (*GetPlugin)(int);

#ifdef __APPLE__
// the Swift version in the flags of __objc_imageinfo (dyld's MachOAnalyzer::hasSwiftOrObjC())
constexpr std::uint32_t kSwiftVersionShift = 8;
constexpr std::uint32_t kSwiftVersionMask = 0xFF;

// why dyld never unloads the image, for its Objective-C or Swift metadata (its __objc_imageinfo
// section, in a __DATA, __DATA_CONST or __DATA_DIRTY segment: dyld looks in every segment whose
// name starts with __DATA, MachOAnalyzer.cpp#L2534 at the commit above), or nullptr: an MH_BUNDLE
// with Objective-C but no Swift is unloaded (dyld's MachOAnalyzer::hasSwiftOrObjC() and
// neverUnload(), above; measured on macOS 15 and 27)
const char* objcNeverUnloadReason(const struct mach_header_64* h)
{
  const std::uint8_t* info = nullptr;
  unsigned long size = 0;
  for (const char* segment : {"__DATA", "__DATA_CONST", "__DATA_DIRTY"}) {
    info = getsectiondata(h, segment, "__objc_imageinfo", &size);
    if (info) {
      break;
    }
  }
  if (!info) {
    return nullptr;
  }
  std::uint32_t flags = 0; // (struct objc_image_info { uint32_t version; uint32_t flags; })
  if (size >= 2 * sizeof(flags)) {
    std::memcpy(&flags, info + sizeof(flags), sizeof(flags));
  }
  if ((flags >> kSwiftVersionShift) & kSwiftVersionMask) {
    return "Swift metadata, which dyld never unloads";
  }
  if (h->filetype != MH_BUNDLE) {
    return "Objective-C metadata and not an MH_BUNDLE, which dyld never unloads";
  }
  return nullptr;
}
#elif defined(OFX_UNLOAD_TEST_ELF)
struct TLSSearch {
  std::uintptr_t addr; // an address in the object
  bool found;          // whether a loaded object contains addr
  bool tls;            // whether that object has a PT_TLS program header (thread-local variables)
};

// finds the loaded ELF object that contains addr
TLSSearch findTLS(const void* addr)
{
  TLSSearch search = {reinterpret_cast<std::uintptr_t>(addr), false, false};
  dl_iterate_phdr(
      [](struct dl_phdr_info* info, size_t, void* data) -> int {
        TLSSearch* s = static_cast<TLSSearch*>(data);
        bool contains = false;
        bool tls = false;
        for (int i = 0; i < info->dlpi_phnum; ++i) {
          const auto& ph = info->dlpi_phdr[i];
          const std::uintptr_t start = info->dlpi_addr + ph.p_vaddr;
          if (ph.p_type == PT_LOAD && s->addr >= start && s->addr < start + ph.p_memsz) {
            contains = true;
          }
          if (ph.p_type == PT_TLS) {
            tls = true;
          }
        }
        if (!contains) {
          return 0; // next object
        }
        s->found = true;
        s->tls = tls;
        return 1;
      },
      &search);
  return search;
}
#endif

// returns whether the checks passed
bool checkUnload(const char* path)
{
  void* handle = dlopen(path, RTLD_NOW | RTLD_LOCAL);
  if (!handle) {
    std::printf("FAILED regression: %s: dlopen: %s\n", path, dlerror());
    return false;
  }
  GetNumberOfPlugins getNumberOfPlugins = reinterpret_cast<GetNumberOfPlugins>(dlsym(handle, "OfxGetNumberOfPlugins"));
  GetPlugin getPlugin = reinterpret_cast<GetPlugin>(dlsym(handle, "OfxGetPlugin"));
  if (!getNumberOfPlugins || !getPlugin) {
    std::printf("FAILED regression: %s: no OfxGetNumberOfPlugins or OfxGetPlugin\n", path);
    dlclose(handle);
    return false;
  }
  const int n = getNumberOfPlugins();
  for (int i = 0; i < n; ++i) {
    getPlugin(i);
  }

  // (a negative number: thread-scope-test.ofx's checks of ThreadScope failed)
  bool ok = n >= 0;
  if (!ok) {
    std::printf("FAILED regression: %s: OfxGetNumberOfPlugins() returned %d\n", path, n);
  }
  bool checkUnloaded = true;
#ifdef __APPLE__
  Dl_info info;
  if (!dladdr(reinterpret_cast<void*>(getNumberOfPlugins), &info) || !info.dli_fbase) {
    std::printf("FAILED regression: %s: dladdr\n", path);
    dlclose(handle);
    return false;
  }
  const struct mach_header_64* h = static_cast<const struct mach_header_64*>(info.dli_fbase);
  if (h->flags & MH_HAS_TLV_DESCRIPTORS) {
    std::printf("FAILED regression: %s has thread-local variables (MH_HAS_TLV_DESCRIPTORS): macOS never unloads it\n", path);
    ok = false;
  }
  if (const char* reason = objcNeverUnloadReason(h)) {
    std::printf("%s: unload not checked: %s\n", path, reason);
    checkUnloaded = false;
  }
#elif defined(OFX_UNLOAD_TEST_ELF)
  const TLSSearch tls = findTLS(reinterpret_cast<void*>(getNumberOfPlugins));
  if (!tls.found) {
    std::printf("FAILED regression: %s: not found by dl_iterate_phdr()\n", path);
    dlclose(handle);
    return false;
  }
  if (tls.tls) {
    std::printf("FAILED regression: %s has thread-local variables (PT_TLS): macOS would never unload it\n", path);
    ok = false;
  }
#endif

  if (dlclose(handle) != 0) {
    std::printf("FAILED regression: %s: dlclose: %s\n", path, dlerror());
    return false;
  }
  if (checkUnloaded) {
    if (void* again = dlopen(path, RTLD_LAZY | RTLD_LOCAL | RTLD_NOLOAD)) {
      std::printf("FAILED regression: %s is still loaded after dlclose()\n", path);
      dlclose(again);
      ok = false;
    } else if (ok) {
      std::printf("%s: %d plug-in(s), unloaded\n", path, n);
    }
  }
  return ok;
}

} // namespace

int main(int argc, char* argv[])
{
  if (argc < 2) {
    std::printf("usage: %s BINARY...\n", argv[0]);
    return 2;
  }
  int failures = 0;
  for (int i = 1; i < argc; ++i) {
    if (!checkUnload(argv[i])) {
      ++failures;
    }
  }
  if (failures) {
    std::printf("plugin-unload-test: %d of %d binaries failed\n", failures, argc - 1);
    return 1;
  }
  std::printf("plugin-unload-test: all %d binaries passed\n", argc - 1);
  return 0;
}
