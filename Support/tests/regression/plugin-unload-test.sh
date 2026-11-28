#!/bin/bash
# ctest's cpp-plugin-unload-test (cmake/OpenFXTests.cmake): runs plugin-unload-test on every plug-in
# binary of the bundles in a directory, found when the test runs, then on a binary that uses
# ThreadScope twice (unloaded, then loaded again with new keys), built with hidden visibility as the
# plug-ins and with default visibility.
# usage: plugin-unload-test.sh <plugin-unload-test> <bundle directory> <thread-scope-test.ofx> <thread-scope-test-default.ofx>
set -eo pipefail
plugins=()
while IFS= read -r f; do plugins+=("$f"); done < <(find "$2" -path '*.ofx.bundle/Contents/*' -name '*.ofx' -type f | sort)
test ${#plugins[@]} -gt 0 || { echo "no plug-in binary found in $2"; exit 1; }
exec "$1" "${plugins[@]}" "$3" "$3" "$4" "$4"
