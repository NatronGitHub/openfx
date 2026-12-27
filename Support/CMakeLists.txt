set(OFX_SUPPORT_HEADER_DIR "${CMAKE_CURRENT_SOURCE_DIR}/include")
file(GLOB OFX_SUPPORT_HEADER_FILES "${OFX_SUPPORT_HEADER_DIR}/*.h")

add_subdirectory(Library)
# plugin-unload-test BINARY...: each plug-in binary is really unloaded by dlclose(), and has no
# thread-local variables (Support/tests/regression/PluginUnloadTest.cpp: a regression test of
# #385, as a whole). Not installed or exported. openfx's ctest runs it on the example plug-ins
# (cmake/OpenFXTests.cmake). It is also defined without them, for the plug-in repositories that
# add openfx with add_subdirectory(openfx EXCLUDE_FROM_ALL): a test does not make the build build
# it, a dependency of one of their plug-ins does (the binary twice: it must load again):
#   if(TARGET plugin-unload-test) # (not on Windows)
#     add_dependencies(MyPlugin plugin-unload-test)
#     add_test(NAME plugin_unload COMMAND plugin-unload-test $<TARGET_FILE:MyPlugin> $<TARGET_FILE:MyPlugin>)
#     set_tests_properties(plugin_unload PROPERTIES FAIL_REGULAR_EXPRESSION "unload not checked:")
#   endif()
if(NOT WIN32)
  add_executable(plugin-unload-test tests/regression/PluginUnloadTest.cpp)
  target_include_directories(plugin-unload-test PRIVATE "${CMAKE_CURRENT_SOURCE_DIR}/../include")
  target_link_libraries(plugin-unload-test PRIVATE ${CMAKE_DL_LIBS})
endif()
if(BUILD_EXAMPLE_PLUGINS)
  add_subdirectory(Plugins)
  add_subdirectory(PropTester)
  # self-test of the OpenGL DrawSuite core (include/ofxDrawSuiteOpenGL.h) and of HostSupport's
  # helper (HostSupport/include/ofxhDrawSuiteOpenGL.h, header-only) with a recording fake OpenGL
  # table: no OpenGL header or library, built and run on every platform
  # (ctest: cmake/OpenFXTests.cmake)
  add_executable(drawsuite-opengl-test tests/functional/DrawSuiteOpenGLTest.cpp)
  target_include_directories(drawsuite-opengl-test PRIVATE "${CMAKE_CURRENT_SOURCE_DIR}/../include"
                             "${CMAKE_CURRENT_SOURCE_DIR}/../HostSupport/include")
  # self-test of Support code that needs no host (the list is at the top of
  # tests/functional/SupportLibraryTest.cpp). Exits with 0 if all passed (ctest: cmake/OpenFXTests.cmake).
  # OfxSupport is built without OFX_USE_MULTITHREAD_MUTEX: the test compiles its own
  # Library/ofxsMultiThread.cpp with it, which the linker takes instead of OfxSupport's (a static
  # library), to test OFX::MultiThread::Mutex without the host's mutex functions.
  # The functional tests are tests/functional/SupportLibraryTest.cpp, the regression tests (each for a fixed
  # bug) tests/regression/SupportLibraryRegressions.cpp, in one program.
  add_executable(support-library-test tests/functional/SupportLibraryTest.cpp tests/regression/SupportLibraryRegressions.cpp
                 Library/ofxsMultiThread.cpp)
  target_compile_definitions(support-library-test PRIVATE OFX_USE_MULTITHREAD_MUTEX)
  target_include_directories(support-library-test PRIVATE "${CMAKE_CURRENT_SOURCE_DIR}/Library")
  find_package(Threads REQUIRED) # (the Mutex test runs a second thread)
  target_link_libraries(support-library-test PRIVATE OfxSupport Threads::Threads)
  # (it runs actions of its plug-in through the entry point: the 8 MB main-thread stack of the
  # hosts on Windows, ofx_host_stack() in ../CMakeLists.txt)
  ofx_host_stack(support-library-test)
  # the binaries that ctest gives to plugin-unload-test (defined above) besides the example plug-ins
  if(NOT WIN32)
    # thread-scope-test.ofx and thread-scope-test-default.ofx (tests/regression/ThreadScopeBundle.cpp):
    # binaries that use ThreadScope, not bundles and not installed: ctest's cpp-plugin-unload-test
    # gives each to plugin-unload-test twice. thread-scope-test is built and exported as add_ofx_plugin does
    # (hidden visibility, the OFX entry points only); thread-scope-test-default with default
    # visibility and no export list: ThreadScope's statics must still stay in the binary (not
    # STB_GNU_UNIQUE with GCC on Linux, which would pin it in memory)
    foreach(_tgt thread-scope-test thread-scope-test-default)
      add_library(${_tgt} MODULE tests/regression/ThreadScopeBundle.cpp)
      set_target_properties(${_tgt} PROPERTIES PREFIX "" SUFFIX ".ofx")
      target_include_directories(${_tgt} PRIVATE "${OFX_SUPPORT_HEADER_DIR}")
      target_link_libraries(${_tgt} PRIVATE openfx::Api)
      target_compile_features(${_tgt} PRIVATE cxx_std_17) # (as OfxSupport)
    endforeach()
    # thread-local-test.ofx (tests/regression/ThreadLocalBinary.cpp): a binary with a thread-local
    # variable, which plugin-unload-test must report (ctest's cpp-plugin-unload-test-thread-local)
    add_library(thread-local-test MODULE tests/regression/ThreadLocalBinary.cpp)
    set_target_properties(thread-local-test PROPERTIES PREFIX "" SUFFIX ".ofx")
    target_link_libraries(thread-local-test PRIVATE openfx::Api)
    set_target_properties(thread-scope-test PROPERTIES CXX_VISIBILITY_PRESET hidden VISIBILITY_INLINES_HIDDEN ON)
    if(APPLE)
      target_link_options(thread-scope-test PRIVATE "LINKER:-exported_symbols_list,${OFX_SUPPORT_HEADER_DIR}/osxSymbols")
    else()
      target_link_options(thread-scope-test PRIVATE "LINKER:--version-script=${OFX_SUPPORT_HEADER_DIR}/linuxSymbols")
    endif()
    # objc-bundle-test.ofx and objc-dylib-test.dylib (tests/regression/ObjCBinary.mm, macOS): a
    # binary with an Objective-C class, as a bundle, which plugin-unload-test must check and find
    # unloaded, and as a dylib, which dyld never unloads and plugin-unload-test must not check
    # (ctest's cpp-plugin-unload-test-objc-bundle and cpp-plugin-unload-test-objc-dylib)
    if(APPLE)
      add_library(objc-bundle-test MODULE tests/regression/ObjCBinary.mm)
      set_target_properties(objc-bundle-test PROPERTIES PREFIX "" SUFFIX ".ofx")
      add_library(objc-dylib-test SHARED tests/regression/ObjCBinary.mm)
      set_target_properties(objc-dylib-test PROPERTIES PREFIX "")
      foreach(_tgt objc-bundle-test objc-dylib-test)
        target_link_libraries(${_tgt} PRIVATE openfx::Api "-framework Foundation")
      endforeach()
    endif()
  endif()
  # self-test of DrawArgs::getDrawContext() and its OpenGL backend: on macOS in an offscreen CGL
  # context (it links OpenGL for CGL); elsewhere without a context, and without linking OpenGL,
  # to test the run-time loading (not on Windows). It prints the failed checks and exits with 0
  # if all passed (ctest: cmake/OpenFXTests.cmake).
  if(NOT WIN32)
    add_executable(drawcontext-opengl-test tests/functional/DrawContextOpenGLTest.cpp)
    target_include_directories(drawcontext-opengl-test PRIVATE "${CMAKE_CURRENT_SOURCE_DIR}/Library")
    target_link_libraries(drawcontext-opengl-test PRIVATE OfxSupport)
    if(APPLE)
      target_link_libraries(drawcontext-opengl-test PRIVATE OpenGL::GL)
    endif()
    if(TARGET OpenGL::GL AND OFX_SUPPORT_DRAWCONTEXT_OPENGL)
      # OpenGL is installed: the backend must load it
      target_compile_definitions(drawcontext-opengl-test PRIVATE OFXS_DRAWCONTEXT_TEST_EXPECT_OPENGL)
    endif()
  endif()
endif()
