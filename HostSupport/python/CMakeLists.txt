# Python bindings of HostSupport (nanobind): the ofxh module.
# Two ways to build it:
# - in the openfx tree, with -DOFX_PYTHON_BINDINGS=ON (the top-level CMakeLists.txt adds this
#   directory): the module is <build>/HostSupport/python/ofxh.*;
# - as its own project, which adds the openfx tree (../..) with the options it needs: this is
#   what pyproject.toml does (scikit-build-core: pip install ./HostSupport/python), and the
#   module is installed at the top of the ofxhost wheel, next to the ofxhost package. The other
#   openfx options (the extensions...) keep their defaults; set them with
#   -C cmake.define.OFX_EXTENSIONS_VEGAS=OFF, for example.
# Needs Python >= 3.10 (Interpreter and Development.Module) and nanobind, found from the Python
# interpreter (pip install nanobind; or set nanobind_DIR). The module links OfxHost, so it is
# compiled with the same OFX_* definitions (PUBLIC usage requirements of OfxHost).
if(CMAKE_SOURCE_DIR STREQUAL CMAKE_CURRENT_SOURCE_DIR)
  # (the policies and the minimum of the openfx tree)
  cmake_minimum_required(VERSION 3.21...3.31)
  # macOS 14.0 (VFX Reference Platform CY2027) as the openfx tree's rule, which must come before the
  # first project(): after it, CMake's Darwin initialisation has defined CMAKE_OSX_DEPLOYMENT_TARGET
  # (empty), and the tree's rule no longer applies. MACOSX_DEPLOYMENT_TARGET (which pip or
  # scikit-build-core may set) wins.
  if(CMAKE_HOST_APPLE AND NOT CMAKE_TOOLCHAIN_FILE AND (NOT CMAKE_SYSTEM_NAME OR CMAKE_SYSTEM_NAME STREQUAL "Darwin")
     AND NOT DEFINED CMAKE_OSX_DEPLOYMENT_TARGET AND "$ENV{MACOSX_DEPLOYMENT_TARGET}" STREQUAL "")
    set(CMAKE_OSX_DEPLOYMENT_TARGET 14.0 CACHE STRING "Minimum macOS version")
  endif()
  project(ofxh LANGUAGES C CXX)
  set(_ofxh_standalone ON)
  # HostSupport only: no examples, no install of openfx, and not this directory again
  set(OFX_BUILD_HOSTSUPPORT ON CACHE BOOL "" FORCE)
  set(OFX_PYTHON_BINDINGS OFF CACHE BOOL "" FORCE)
  set(OFX_INSTALL OFF CACHE BOOL "" FORCE)
  set(BUILD_EXAMPLE_PLUGINS OFF CACHE BOOL "" FORCE)
  set(BUILD_EXAMPLE_HOSTS OFF CACHE BOOL "" FORCE)
  # the example parametric parameter suite, which the module uses (the openfx tree's default with
  # OFX_PYTHON_BINDINGS, which is off here)
  option(OFX_HOSTSUPPORT_PARAMETRIC_EXAMPLE "HostSupport: the example parametric parameter suite" ON)
  # OFX_PYTHON_EXPAT_STATIC (on in pyproject.toml, so in every wheel): a pinned expat release, built
  # here and linked statically into the module, its symbols hidden (expat's CMake compiles its
  # static library with -fvisibility=hidden, and the module exports only PyInit_ofxh, below): the
  # wheel then bundles no expat library, and the module never binds to another expat loaded in the
  # process. OFF: the system's expat (ofx_find_expat()), as the openfx tree's own build.
  # After an expat security release, bump the version and the SHA256 below: the tarball of
  # https://github.com/libexpat/libexpat/releases, its .asc signature checked, then shasum -a 256;
  # and re-copy its COPYING to licenses/expat-COPYING (the wheel's copy: configure checks it).
  # Offline: -DFETCHCONTENT_SOURCE_DIR_EXPAT=<the extracted tarball>.
  option(OFX_PYTHON_EXPAT_STATIC "ofxh: link a pinned expat release statically (the wheels)" OFF)
  if(OFX_PYTHON_EXPAT_STATIC)
    include(FetchContent)
    FetchContent_Declare(expat
      URL https://github.com/libexpat/libexpat/releases/download/R_2_11_0/expat-2.11.0.tar.xz
      URL_HASH SHA256=61e7614b602201c28a189dafee78f5bceaee192bbde46a930752ff09cf5542fa)
    # the static library only, not installed (into the wheel)
    foreach(_opt SHARED_LIBS ENABLE_INSTALL BUILD_TOOLS BUILD_EXAMPLES BUILD_TESTS BUILD_DOCS BUILD_PKGCONFIG)
      set(EXPAT_${_opt} OFF CACHE BOOL "" FORCE)
    endforeach()
    # (linked into a shared module: position-independent code)
    set(CMAKE_POSITION_INDEPENDENT_CODE ON)
    # (its target expat::expat: ofx_find_expat() in the openfx tree then keeps it)
    FetchContent_MakeAvailable(expat)
    # the wheel's copy of expat's licence (pyproject.toml's license-files) is this release's. The text
    # is compared, not the bytes: .gitattributes keeps the copy LF (so every wheel ships the same
    # file), but a checkout made without that rule (core.autocrlf on Windows) may have CRLF
    file(READ "${expat_SOURCE_DIR}/COPYING" _ofx_expat_copying)
    file(READ "${CMAKE_CURRENT_SOURCE_DIR}/licenses/expat-COPYING" _ofx_expat_copying_copy)
    string(REPLACE "\r\n" "\n" _ofx_expat_copying "${_ofx_expat_copying}")
    string(REPLACE "\r\n" "\n" _ofx_expat_copying_copy "${_ofx_expat_copying_copy}")
    if(NOT _ofx_expat_copying STREQUAL _ofx_expat_copying_copy)
      message(FATAL_ERROR "HostSupport/python/licenses/expat-COPYING differs from the COPYING of the expat "
        "release being built (${expat_SOURCE_DIR}): copy it there")
    endif()
  endif()
  add_subdirectory("${CMAKE_CURRENT_SOURCE_DIR}/../.." openfx EXCLUDE_FROM_ALL)
else()
  # (a subdirectory of the openfx tree: no cmake_minimum_required, which would reset the policies
  # of the top level; the top level's minimum version is enough for nanobind)
  set(_ofxh_standalone OFF)
endif()

# the host functions that these options make pure virtual are not implemented
if(OFX_SUPPORTS_MULTITHREAD OR OFX_SUPPORTS_DIALOG)
  message(FATAL_ERROR "OFX_PYTHON_BINDINGS: the ofxh module doesn't implement the host functions of "
    "OFX_SUPPORTS_MULTITHREAD and OFX_SUPPORTS_DIALOG: turn them off")
endif()

find_package(Python 3.10 COMPONENTS Interpreter Development.Module REQUIRED)
if(NOT _ofxh_standalone)
  # the interpreter of the pytest tests (cmake/OpenFXTests.cmake)
  set(OFX_PYTHON_EXECUTABLE "${Python_EXECUTABLE}" PARENT_SCOPE)
endif()
if(NOT nanobind_DIR)
  execute_process(COMMAND "${Python_EXECUTABLE}" -m nanobind --cmake_dir
                  OUTPUT_VARIABLE _ofx_nanobind_dir OUTPUT_STRIP_TRAILING_WHITESPACE
                  RESULT_VARIABLE _ofx_nanobind_result)
  if(_ofx_nanobind_result EQUAL 0)
    set(nanobind_DIR "${_ofx_nanobind_dir}" CACHE PATH "nanobind's CMake directory")
  endif()
endif()
find_package(nanobind CONFIG REQUIRED)

nanobind_add_module(ofxh NB_STATIC
  src/ofxhPython.h
  src/ofxhPythonAdapters.cpp
  src/ofxhPythonDescribe.cpp
  src/ofxhPythonModule.cpp
  src/ofxhPythonParams.cpp)
target_link_libraries(ofxh PRIVATE OfxHost)
# the curve math of HostSupport's examples (ofxhCurveExample.h, header-only: the animated parameters),
# also without OFX_HOSTSUPPORT_PARAMETRIC_EXAMPLE
target_include_directories(ofxh PRIVATE "${CMAKE_CURRENT_SOURCE_DIR}/../src/curves")
if(TARGET OfxHostOpenGL)
  # OpenGL renders (ofxh.init(opengl=True)): openfx::HostSupportOpenGL (OFX_HOSTSUPPORT_OPENGL)
  target_link_libraries(ofxh PRIVATE OfxHostOpenGL)
  target_compile_definitions(ofxh PRIVATE OFXH_OPENGL)
endif()
if(TARGET OfxHostOpenCL)
  # OpenCL renders (ofxh.init(opencl=True)): openfx::HostSupportOpenCL (OFX_HOSTSUPPORT_OPENCL)
  target_link_libraries(ofxh PRIVATE OfxHostOpenCL)
  target_compile_definitions(ofxh PRIVATE OFXH_OPENCL)
endif()
if(TARGET OfxHostMetal)
  # Metal renders (ofxh.init(metal=True)): openfx::HostSupportMetal (OFX_HOSTSUPPORT_METAL, macOS)
  target_link_libraries(ofxh PRIVATE OfxHostMetal)
  target_compile_definitions(ofxh PRIVATE OFXH_METAL)
endif()
if(TARGET OfxHostCUDA)
  # CUDA renders (ofxh.init(cuda=True)): openfx::HostSupportCUDA (OFX_HOSTSUPPORT_CUDA)
  target_link_libraries(ofxh PRIVATE OfxHostCUDA)
  target_compile_definitions(ofxh PRIVATE OFXH_CUDA)
endif()
target_compile_features(ofxh PRIVATE cxx_std_17)
set_target_properties(ofxh PROPERTIES
  CXX_VISIBILITY_PRESET hidden
  VISIBILITY_INLINES_HIDDEN ON)
# export only the module's init function, not the symbols of the static libraries (HostSupport,
# expat, nanobind)
if(APPLE)
  target_link_options(ofxh PRIVATE "LINKER:-exported_symbol,_PyInit_ofxh")
elseif(NOT WIN32)
  target_link_options(ofxh PRIVATE "LINKER:--exclude-libs,ALL")
  if(OFX_PYTHON_EXPAT_STATIC)
    # (the wheels: the module's own references bind inside it, never to another library's symbols)
    target_link_options(ofxh PRIVATE "LINKER:-Bsymbolic")
  endif()
endif()

if(_ofxh_standalone)
  # the ofxhost wheel (scikit-build-core): the module at its top (pyproject.toml adds the package)
  install(TARGETS ofxh LIBRARY DESTINATION .)
endif()
