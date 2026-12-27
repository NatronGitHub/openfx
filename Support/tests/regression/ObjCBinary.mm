// Copyright OpenFX and contributors to the OpenFX project.
// SPDX-License-Identifier: BSD-3-Clause

/*
  objc-bundle-test.ofx and objc-dylib-test.dylib (macOS): a binary with no plug-in that defines
  an Objective-C class and uses it, built as an MH_BUNDLE (a CMake MODULE library, as the plug-ins)
  and as an MH_DYLIB. dyld unloads the bundle, and never unloads the dylib (an image with
  Objective-C metadata that is not a bundle): ctest's cpp-plugin-unload-test-objc-bundle
  (cmake/OpenFXTests.cmake) passes only if plugin-unload-test (PluginUnloadTest.cpp) checks that
  the bundle is unloaded, and cpp-plugin-unload-test-objc-dylib only if it reports that the
  dylib's unload is not checked. Not in .ofx.bundle directories, and not installed.
*/

#import <Foundation/Foundation.h>

#include "ofxCore.h"

@interface OfxUnloadTestObject : NSObject
- (int)count;
@end

@implementation OfxUnloadTestObject
- (int)count
{
  return 0;
}
@end

OfxExport int OfxGetNumberOfPlugins(void)
{
  // (the class is used: the runtime realizes it)
  OfxUnloadTestObject* object = [[OfxUnloadTestObject alloc] init];
  const int n = [object count];
  [object release];
  return n;
}

OfxExport OfxPlugin* OfxGetPlugin(int)
{
  return nullptr;
}
