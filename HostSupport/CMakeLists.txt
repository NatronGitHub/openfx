set(OFX_HOSTSUPPORT_HEADER_DIR "${CMAKE_CURRENT_SOURCE_DIR}/include")
set(OFX_HOSTSUPPORT_LIBRARY_DIR "${CMAKE_CURRENT_SOURCE_DIR}/src")

file(GLOB OFX_HOSTSUPPORT_HEADER_FILES "${OFX_HOSTSUPPORT_HEADER_DIR}/*.h")
file(GLOB OFX_HOSTSUPPORT_LIBRARY_FILES "${OFX_HOSTSUPPORT_LIBRARY_DIR}/*.cpp")

add_library(OfxHost STATIC
	${OFX_HEADER_FILES}
	${OFX_HOSTSUPPORT_HEADER_FILES}
	${OFX_HOSTSUPPORT_LIBRARY_FILES})

set_target_properties(OfxHost PROPERTIES
	LINKER_LANGUAGE CXX
	POSITION_INDEPENDENT_CODE ON
	EXPORT_NAME HostSupport)

# C++17 or later, as upstream, for the library and the hosts that use it.
target_compile_features(OfxHost PUBLIC cxx_std_17)
target_compile_definitions(OfxHost PUBLIC ${OFX_DEFINITIONS})
# expat.h is included by the public header ofxhPluginCache.h
target_link_libraries(OfxHost PUBLIC OfxApi expat::expat)
# the multi-thread suite's threads (ImageEffect::setNumThreads()): pthread_create (_beginthreadex
# on Windows), and std::thread only for the thread ids
find_package(Threads REQUIRED)
target_link_libraries(OfxHost PUBLIC Threads::Threads)
if(UNIX)
	target_link_libraries(OfxHost PUBLIC ${CMAKE_DL_LIBS})
endif()

target_include_directories(OfxHost PUBLIC
	$<BUILD_INTERFACE:${OFX_HOSTSUPPORT_HEADER_DIR}>
	$<INSTALL_INTERFACE:include/HostSupport>)

add_library(openfx::HostSupport ALIAS OfxHost)

# the example parametric parameter suite (OFX_HOSTSUPPORT_PARAMETRIC_EXAMPLE), with the
# ofxhParametricParam.h that OFX_SUPPORTS_PARAMETRIC includes: added as a host adds its own. Its
# directory, src/curves, also has the header-only curve math of the examples (ofxhCurveExample.h),
# which hostDemo and the Python bindings use for their animated parameters with or without this
# option (hostDemo includes it by its relative path)
if(OFX_HOSTSUPPORT_PARAMETRIC_EXAMPLE)
	target_sources(OfxHost PRIVATE "${OFX_HOSTSUPPORT_LIBRARY_DIR}/curves/ofxhParametricParamExample.cpp")
	target_include_directories(OfxHost PUBLIC $<BUILD_INTERFACE:${OFX_HOSTSUPPORT_LIBRARY_DIR}/curves>)
	# (for the code that uses it: ofxh, suiteHandleChecks)
	target_compile_definitions(OfxHost PUBLIC OFX_HOSTSUPPORT_PARAMETRIC_EXAMPLE)
endif()

# ofx_hostsupport_component(<target> <export name> <glob>...): the static library of a GPU
# component of HostSupport, openfx::<export name>, from the sources the globs find, on OfxHost (which
# links CMAKE_DL_LIBS for the drivers loaded at run time)
function(ofx_hostsupport_component target export_name)
	file(GLOB files ${ARGN})
	add_library(${target} STATIC ${files})
	set_target_properties(${target} PROPERTIES
		POSITION_INDEPENDENT_CODE ON
		EXPORT_NAME ${export_name})
	target_link_libraries(${target} PUBLIC OfxHost)
	add_library(openfx::${export_name} ALIAS ${target})
endfunction()

# openfx::HostSupportOpenGL: offscreen OpenGL contexts, textures and renders (ofxhOpenGLContext.h,
# ofxhOpenGLTexture.h, ofxhOpenGLRender.h). Backends: EGL and GLX on Linux and BSD (libEGL, and
# for GLX libGL and libX11, are loaded at run time: no build dependency), CGL on macOS, WGL on
# Windows (opengl32, gdi32 and user32, system libraries).
if(OFX_HOSTSUPPORT_OPENGL)
	if(NOT OFX_SUPPORTS_OPENGLRENDER)
		message(FATAL_ERROR "OFX_HOSTSUPPORT_OPENGL needs OFX_SUPPORTS_OPENGLRENDER")
	endif()
	ofx_hostsupport_component(OfxHostOpenGL HostSupportOpenGL
		"${OFX_HOSTSUPPORT_LIBRARY_DIR}/opengl/*.cpp" "${OFX_HOSTSUPPORT_LIBRARY_DIR}/opengl/*.h")
	target_link_libraries(OfxHostOpenGL PUBLIC Threads::Threads)
	if(APPLE)
		target_link_libraries(OfxHostOpenGL PRIVATE "-framework OpenGL")
	elseif(WIN32)
		target_link_libraries(OfxHostOpenGL PRIVATE opengl32 gdi32 user32)
	endif()
endif()

# openfx::HostSupportOpenCL: OpenCL devices, command queues and renders (ofxhOpenCLDevice.h,
# ofxhOpenCLRender.h). OpenCL (the ICD loader, or the macOS framework) is loaded at run time: no
# build dependency.
if(OFX_HOSTSUPPORT_OPENCL)
	ofx_hostsupport_component(OfxHostOpenCL HostSupportOpenCL
		"${OFX_HOSTSUPPORT_LIBRARY_DIR}/opencl/*.cpp" "${OFX_HOSTSUPPORT_LIBRARY_DIR}/opencl/*.h")
endif()

# openfx::HostSupportMetal: Metal devices, command queues and renders (ofxhMetalDevice.h,
# ofxhMetalRender.h), macOS only. Objective-C++ with ARC (the .mm files, compiled by the C++
# compiler); its headers are plain C++. Links the Metal and Foundation frameworks of the SDK.
if(OFX_HOSTSUPPORT_METAL)
	if(NOT APPLE)
		message(FATAL_ERROR "OFX_HOSTSUPPORT_METAL is for macOS only")
	endif()
	ofx_hostsupport_component(OfxHostMetal HostSupportMetal "${OFX_HOSTSUPPORT_LIBRARY_DIR}/metal/*.mm")
	target_compile_options(OfxHostMetal PRIVATE -fobjc-arc)
	target_link_libraries(OfxHostMetal PUBLIC "-framework Metal" "-framework Foundation")
endif()

# openfx::HostSupportCUDA: CUDA devices, streams and renders (ofxhCUDADevice.h, ofxhCUDARender.h).
# The CUDA driver API (libcuda.so.1, nvcuda.dll) is loaded at run time: no build dependency.
if(OFX_HOSTSUPPORT_CUDA)
	ofx_hostsupport_component(OfxHostCUDA HostSupportCUDA
		"${OFX_HOSTSUPPORT_LIBRARY_DIR}/cuda/*.cpp" "${OFX_HOSTSUPPORT_LIBRARY_DIR}/cuda/*.h")
endif()

# ofx_host_stack(<target>...): an example host or a check program runs every action, and thread 0
# of the multi-thread suite, on its main thread. On Windows, it reserves 8 MB for that thread's
# stack, as Natron.exe does: Windows' default is 1 MB (MSVC) or 2 MB (MinGW), too small for the
# stack buffers of plug-ins written for Natron; macOS gives the main thread 8 MB, Linux `ulimit -s`
# (usually 8 MB) (#469). The targets are in the OFX_HOST_STACK_TARGETS global property, which
# script-stack-reserve checks (cmake/OpenFXTests.cmake).
function(ofx_host_stack)
	foreach(target IN LISTS ARGN)
		# (LINKER: reaches the linker through any driver: -Wl, for GCC, -Xlinker for clang, as is for cl and clang-cl)
		if(MINGW)
			target_link_options(${target} PRIVATE "LINKER:--stack,8388608")
		elseif(WIN32)
			target_link_options(${target} PRIVATE "LINKER:/STACK:8388608")
		endif()
	endforeach()
	set_property(GLOBAL APPEND PROPERTY OFX_HOST_STACK_TARGETS ${ARGN})
endfunction()

if(BUILD_EXAMPLE_HOSTS)
	if(OFX_SUPPORTS_MULTITHREAD)
		# hostDemo and cacheDemo don't implement the multi-thread suite functions that
		# OFX_SUPPORTS_MULTITHREAD makes pure virtual in OFX::Host::ImageEffect::Host.
		message(STATUS "BUILD_EXAMPLE_HOSTS: skipped, the example hosts don't support OFX_SUPPORTS_MULTITHREAD")
	else()
		add_subdirectory(examples)
		add_subdirectory(tests) # (the check programs, on hostDemo's host classes)
	endif()
endif()
