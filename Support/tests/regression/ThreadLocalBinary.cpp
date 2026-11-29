// Copyright OpenFX and contributors to the OpenFX project.
// SPDX-License-Identifier: BSD-3-Clause

/*
  thread-local-test.ofx: a binary with no plug-in that has a thread-local variable, the negative
  control of plugin-unload-test's thread-local check (Support/tests/regression/PluginUnloadTest.cpp):
  ctest's cpp-plugin-unload-test-thread-local (cmake/OpenFXTests.cmake) passes only if
  plugin-unload-test reports it ("has thread-local variables": PT_TLS on ELF systems,
  MH_HAS_TLV_DESCRIPTORS on macOS; https://github.com/NatronGitHub/openfx/issues/385). Not a bundle
  and not installed.
*/

#include "ofxCore.h"

namespace {
thread_local volatile int gCalls = 0; // (volatile and used: the binary keeps it)
} // namespace

OfxExport int OfxGetNumberOfPlugins(void)
{
  gCalls = gCalls + 1; // (not ++: deprecated on a volatile in C++20)
  return gCalls > 0 ? 0 : -1;
}

OfxExport OfxPlugin* OfxGetPlugin(int)
{
  return nullptr;
}
