#!/bin/bash
# Build everything with CMake (what the plug-in repositories use, Natron#1181), run the C++ checks
# and the hostDemo checks on the built plug-ins with ctest, install it, and build a plug-in project
# against the installed package and with add_subdirectory (cmake/tests/plugin-project), and a host
# project with add_subdirectory (cmake/tests/host-project). Used by the Linux and macOS jobs (build.yml,
# and extended.yml's CMake jobs).
# The extensions are off, as in the Makefile build, in build-ci. OFX_CI_EXTENSIONS=on builds them on
# instead (Natron, Nuke, Vegas, TuttleOFX and Resolve, as Natron does), in build-ci-natron: the
# extensions-on step of the Linux job. The hostDemo checks follow the views hostDemo renders (two per
# frame with OFX_EXTENSIONS_NUKE or _VEGAS). The Windows job builds them on too. The extensions-on
# run builds the plug-in project against its installed package only. The add_subdirectory builds
# (the plug-in project's other mode, and the host project) give openfx its default options whatever
# this tree's, so the extensions-off run has them.
# OFX_EXT_CMAKE: the CMake options that turn the extensions on (build.yml defines it for all jobs;
# the default is the same list), turned off with OFX_CI_EXTENSIONS=off.
# OFX_CMAKE_EXTRA_ARGS: more (space-separated) arguments for the configure step, e.g.
# -DOFX_PYTHON_BINDINGS=ON (the Linux and macOS jobs).
# OFX_CI_BUILD_TYPE: CMAKE_BUILD_TYPE (default Release; extended.yml's Debug job).
# CMAKE_GENERATOR: the generator of every configure here and in the project scripts (default Ninja;
# single-config only: ctest and the installs pass no configuration). A build-ci or build-ci-natron
# tree configured with another generator must be deleted first.
set -eo pipefail
cd "$(dirname "$0")/../.."
root=$PWD
ext_on=${OFX_EXT_CMAKE:--DOFX_EXTENSIONS_NATRON=ON -DOFX_EXTENSIONS_NUKE=ON -DOFX_EXTENSIONS_VEGAS=ON -DOFX_EXTENSIONS_TUTTLE=ON -DOFX_EXTENSIONS_RESOLVE=ON}
case "${OFX_CI_EXTENSIONS:-off}" in
  off) build=$root/build-ci ext=${ext_on//=ON/=OFF} projects=all ;;
  on) build=$root/build-ci-natron ext=$ext_on projects=package ;;
  *) echo "OFX_CI_EXTENSIONS=$OFX_CI_EXTENSIONS: expected on or off"; exit 2 ;;
esac
# macOS has the OpenCL framework: build the OpenCL examples there (Examples/OpenCL and GPUGain's
# OpenCL render; Metal is built on macOS anyway). Not on Linux: they would link the OpenCL ICD
# loader, libOpenCL.so.1, which is not a system library for linuxCheckBundle.sh's full check of
# the installed examples below (not in a default EL9 or Ubuntu install); build.yml builds them in
# a tree of their own and runs them on PoCL.
# openfx::HostSupportMetal is macOS only; openfx::HostSupportCUDA is built everywhere (it loads the
# CUDA driver at run time, and its checks run on a fake driver).
opencl=OFF
metal=OFF
if [ "$(uname -s)" = Darwin ]; then opencl=ON; metal=ON; fi
cmake -S . -B "$build" -DCMAKE_BUILD_TYPE="${OFX_CI_BUILD_TYPE:-Release}" \
  -DBUILD_EXAMPLE_PLUGINS=ON -DBUILD_EXAMPLE_HOSTS=ON -DOFX_SUPPORTS_OPENCLRENDER=$opencl \
  -DOFX_HOSTSUPPORT_OPENGL=ON -DOFX_HOSTSUPPORT_OPENCL=ON -DOFX_HOSTSUPPORT_METAL=$metal -DOFX_HOSTSUPPORT_CUDA=ON \
  $ext \
  -DPLUGIN_INSTALLDIR="$build/install/OFX/Plugins" -G "${CMAKE_GENERATOR:-Ninja}" \
  ${OFX_CMAKE_EXTRA_ARGS}
# --parallel alone is the build tool's default (Ninja: the CPUs plus 2); CMAKE_BUILD_PARALLEL_LEVEL, if set, sets it
# (CMake reads the variable only without --parallel)
cmake --build "$build" --parallel ${CMAKE_BUILD_PARALLEL_LEVEL}
# the tests (ctest; cmake/OpenFXTests.cmake): the C++ check programs (the Support self-tests, the
# plug-in unload test of #385, HostSupport's suiteHandleChecks and the checks of its OpenGL and CUDA
# components) and the hostDemo checks (hostdemo-checks.sh, in $build/checks). openglRenderChecks:
# Linux with EGL (Mesa llvmpipe in CI), macOS with CGL; cudaRenderChecks on its fake CUDA driver
# (CI has no CUDA device). OFXH_REQUIRE=1, which build.yml sets for all jobs, makes the checks that
# lack a plug-in, an OpenGL context or a device fail instead of skipping. build.yml runs the other
# labels: python (in its own steps), glx (the extensions-on tree), opencl (a tree of its own, on
# PoCL) and metal (the macOS job). extended.yml's Linux and macOS CMake jobs run this script and the
# same steps (opencl in its Linux Debug job only).
# (-O: this run's log, which extended.yml's failure summary reads and uploads; CTEST_PARALLEL_LEVEL,
# which ctest reads, runs that many tests at a time: build.yml's jobs set it)
ctest --test-dir "$build" -V --no-tests=error -L 'cpp|script' -LE 'opencl|metal|glx' -O "$build/Testing/ctest-cpp-script.log"
cmake --install "$build" --prefix "$build/install"
# Linux: linuxCheckBundle.sh on the installed examples. They need only system libraries, so the
# full check (no system library bundled, no other library needed) applies; the symbol-version
# limits are disabled (99): the Ubuntu builder is newer than the release baseline, EL9, which is
# checked where the releases are built. Finding no bundle fails.
if [ "$(uname -s)" = Linux ]; then
  OFX_ABI_GLIBC=99 OFX_ABI_GLIBCXX=99 OFX_ABI_CXXABI=99 OFX_ABI_GCC=99 OFX_ABI_GOMP=99 \
    OFX_ABI_LIBATOMIC=99 OFX_ABI_ZLIB=99 \
    "$root/Support/include/linuxCheckBundle.sh" "$build/install/OFX/Plugins"
  "$root/.github/scripts/check-build-rpath.sh" "$build/Plugins" "$build/install/OFX/Plugins" cmake-build-test
fi
# one plug-in's install component installs that bundle only (cmake/OpenFX.cmake)
rm -rf "$build/component"
DESTDIR="$build/component" cmake --install "$build" --component example-Basic > /dev/null
bundles=$(find "$build/component" -name '*.ofx.bundle' -type d | sed 's|.*/||' | sort | tr '\n' ' ')
test "$bundles" = "example-Basic.ofx.bundle " || { echo "install --component example-Basic installed: $bundles"; exit 1; }

# (a space in the work directory: osxDeploy.sh and the helpers quote paths)
if [ "$projects" = package ]; then
  "$root/.github/scripts/cmake-plugin-project.sh" "$build/install" "$build/plugin project" package
else
  "$root/.github/scripts/cmake-plugin-project.sh" "$build/install" "$build/plugin project"
  "$root/.github/scripts/cmake-host-project.sh" "$build/host project"
fi
