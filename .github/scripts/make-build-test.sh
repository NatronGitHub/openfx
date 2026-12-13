#!/bin/bash
# Build everything with the Makefiles (upstream's; Natron and its plug-in repositories use CMake)
# and test the Makefile-built hostDemo and cacheDemo on the sample plug-ins. Used by the weekly Makefile
# jobs (extended.yml); the per-PR jobs use cmake-build-test.sh. The Makefiles have no ctest: the checks
# run from here. OFX_TEST_PYTHON: the Python of the pytest tests, which needs pytest and NumPy (default
# python3).
set -eo pipefail
cd "$(dirname "$0")/../.."

make -C Support/Library
make -C HostSupport
make -C HostSupport/examples
make -C Support/Plugins CONFIG=debug
make -C Support/Plugins CONFIG=release
make -C Support/PropTester CONFIG=release
# macOS: also the OpenCL example (the OpenCL framework; Metal is built there by default)
if [ "$(uname -s)" = Darwin ]; then make -C Examples CONFIG=release HAVE_OPENCL=1; else make -C Examples CONFIG=release; fi

dirs=$(find "$PWD/Support/Plugins" "$PWD/Support/PropTester" "$PWD/Examples" -maxdepth 2 -type d -name '*-release' | tr '\n' ':')
bin=$(echo "$PWD"/HostSupport/examples/*-release)
root=$PWD
cd "$bin"
# HostSupport's unit checks (suiteHandleChecks, built next to hostDemo; the CMake build's ctest test
# cpp-suiteHandleChecks): the checks on an effect instance need the Invert plug-in; a failed
# regression check prints "suiteHandleChecks: regression: ..."
OFXH_REQUIRE=1 OFX_PLUGIN_PATH="$dirs" ./suiteHandleChecks > suitehandlechecks.log 2>&1 || { cat suitehandlechecks.log; exit 1; }
tail -3 suitehandlechecks.log
# the hostdemo suite's tests of hostDemo and cacheDemo alone (HostSupport/examples/tests: the others
# compare hostDemo with python -m ofxhost.hostdemo, which needs the ofxh module of a CMake build), as
# ctest's py-hostdemo-* tests run them (cmake/OpenFXTests.cmake); OFXH_REQUIRE=1: a missing hostDemo
# or plug-in fails them; -rs: the reasons of the skips (the tests of what the Makefiles don't build)
cd "$root"
OFXH_REQUIRE=1 OFXHOST_CONFIG=none OFX_TEST_HOSTDEMO="$bin/hostDemo" OFX_TEST_PLUGIN_PATH="$dirs" \
  "${OFX_TEST_PYTHON:-python3}" -m pytest -p no:cacheprovider -rs \
  HostSupport/examples/tests/functional/test_hostdemo_alone.py \
  HostSupport/examples/tests/regression/test_hostdemo_alone_regressions.py
