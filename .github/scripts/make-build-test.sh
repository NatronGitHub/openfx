#!/bin/bash
# Build everything with the Makefiles (upstream's; Natron and its plug-in repositories use CMake)
# and check that the sample plug-ins load (cacheDemo). Used by the weekly Makefile jobs (extended.yml); the
# per-PR jobs use cmake-build-test.sh. The Makefiles have no ctest: the checks run from here.
set -eo pipefail
cd "$(dirname "$0")/../.."

make -C Support/Library
make -C HostSupport
make -C HostSupport/examples
make -C Support/Plugins CONFIG=debug
make -C Support/Plugins CONFIG=release
make -C Support/PropTester CONFIG=release
# macOS: also the OpenCL example (the OpenCL framework; Metal is built there by default)
if [ "$(uname -s)" = Darwin ]; then make -C Examples HAVE_OPENCL=1; else make -C Examples; fi

dirs=$(find "$PWD/Support/Plugins" "$PWD/Support/PropTester" -maxdepth 2 -type d -name '*-release' | tr '\n' ':')
bin=$(echo "$PWD"/HostSupport/examples/*-release)
root=$PWD
cd "$bin"
# HostSupport's unit checks (suiteHandleChecks, built next to hostDemo; the CMake build's ctest test
# cpp-suiteHandleChecks): the checks on an effect instance need the Invert plug-in; a failed
# regression check prints "suiteHandleChecks: regression: ..."
OFXH_REQUIRE=1 OFX_PLUGIN_PATH="$dirs" ./suiteHandleChecks > suitehandlechecks.log 2>&1 || { cat suitehandlechecks.log; exit 1; }
tail -3 suitehandlechecks.log
"$root/.github/scripts/hostdemo-checks.sh" "$bin" "$dirs"
