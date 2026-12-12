#!/bin/bash
# Build cmake/tests/plugin-project against an installed openfx, the way the plug-in repositories
# use cmake/OpenFX.cmake, and check the bundles it makes.
# usage: cmake-plugin-project.sh <openfx install prefix> <work dir> [package]
# package: only the builds against the installed package (find_package), not the one with
# add_subdirectory(openfx), whose openfx has its default options (it uses the prefix only for
# cacheDemo, which loads its plug-ins)
set -eo pipefail
prefix=$1 work=$2 only=${3:-}
case $only in ''|package) ;; *) echo "cmake-plugin-project.sh: unknown mode '$only' (expected package)"; exit 2 ;; esac
src="$(cd "$(dirname "$0")/../.." && pwd)"
os=$(uname -s)
deploy=OFF; osxtarget=""
# macOS: deploy, with a deployment target older than MacPorts' libomp (built for the runner's
# macOS): libomp must get the minos warning, the plug-in itself must not. (14.0, the plug-ins'
# target: VFX Reference Platform CY2027. The runner must be newer than macOS 14, so that MacPorts'
# libomp, built for the runner's macOS, is newer than the target). The explicit
# -DCMAKE_OSX_DEPLOYMENT_TARGET wins over the MACOSX_DEPLOYMENT_TARGET environment variable,
# which the CI jobs set to the runner's macOS for the other builds: the package mode then links
# an openfx::Support built for the runner's macOS, and ld warns about its objects)
[ "$os" = Darwin ] && deploy=ON osxtarget=-DCMAKE_OSX_DEPLOYMENT_TARGET=14.0
# OpenMP must be found: MacPorts libomp on macOS, gcc's libgomp on Linux and MSYS2 (the
# mingw-w64-ucrt-x86_64-libgomp package)
openmp=ON
rm -rf "$work"
# macOS: a library with an @rpath install name in an "SDK" prefix (as built by CMake's defaults)
sdkopt=()
if [ "$os" = Darwin ]; then
  mkdir -p "$work/sdk/lib"
  echo 'int ofx_test_sdk_dep(void) { return 1; }' > "$work/sdk/dep.c"
  cc -dynamiclib -mmacosx-version-min=14.0 -arch "$(uname -m)" -install_name @rpath/libsdkdep.dylib -o "$work/sdk/lib/libsdkdep.dylib" "$work/sdk/dep.c"
  sdkopt=(-DOFX_TEST_SDK_LIBRARY="$work/sdk/lib/libsdkdep.dylib")
fi
run() { # mode: package | subdirectory
  local mode=$1 w="$work/$1" via=OFF hosts=()
  # (BUILD_EXAMPLE_HOSTS is an option of openfx's CMakeLists.txt: add_subdirectory only)
  [ "$mode" = subdirectory ] && via=ON hosts=(-DBUILD_EXAMPLE_HOSTS=ON)
  cmake -S "$src/cmake/tests/plugin-project" -B "$w/build" -DCMAKE_BUILD_TYPE=Release \
    -DCMAKE_PREFIX_PATH="$prefix" -DOFX_SOURCE_DIR="$src" -DOFX_VIA_SUBDIRECTORY=$via "${hosts[@]}" -DOFX_TEST_REQUIRE_OPENMP=$openmp \
    -DCMAKE_INSTALL_PREFIX="$w/install" -DOFX_DEPLOY_BUNDLES=$deploy $osxtarget "${sdkopt[@]}" -G "${CMAKE_GENERATOR:-Ninja}"
  cmake --build "$w/build" --parallel ${CMAKE_BUILD_PARALLEL_LEVEL}
  if [ "$os" = Darwin ]; then
    # every build-tree bundle is sealed; a build that only copies an edited Info.plist (into a
    # bundle with libomp, TestOmpNoDeploy, and one without, TestPlist) doesn't relink: the bundle is
    # signed again, so that it still verifies
    for t in TestOmpNoDeploy TestPlist; do printf '\n' >> "$w/build/$t.Info.plist"; done
    cmake --build "$w/build" --parallel ${CMAKE_BUILD_PARALLEL_LEVEL}
    for t in TestOmpNoDeploy TestPlist; do
      b="$w/build/Plugins/$t.ofx.bundle"
      cmp -s "$w/build/$t.Info.plist" "$b/Contents/Info.plist" || fail "$b: Info.plist not copied"
    done
    for b in "$w/build/Plugins"/*.ofx.bundle; do
      codesign --verify --strict "$b" || fail "codesign --verify --strict $b (build tree)"
    done
  fi
  # with add_subdirectory(openfx), BUILD_EXAMPLE_HOSTS=ON still gives the hostDemo target
  if [ "$mode" = subdirectory ]; then cmake --build "$w/build" --parallel ${CMAKE_BUILD_PARALLEL_LEVEL} --target hostDemo; fi
  cmake --install "$w/build" 2>&1 | tee "$w/install.log"
  if [ "$os" = Darwin ]; then
    # every installed bundle is validly signed after the first install (the second one signs again)
    for b in "$w/install/OFX/Plugins"/*.ofx.bundle; do
      codesign --verify --strict "$b" || fail "codesign --verify --strict $b (first install)"
    done
    # installing again: the plug-in binaries are copied again (not "Up-to-date"), so that the
    # install rpaths aren't added twice (install_name_tool: "would duplicate path"). The race
    # (signed within the second of the link: the same mtime as the built file) is forced here.
    for f in "$w/install/OFX/Plugins"/*.ofx.bundle/Contents/MacOS/*.ofx; do
      touch -r "$w/build/Plugins/${f#"$w/install/OFX/Plugins/"}" "$f"
    done
    cmake --install "$w/build" > "$w/install2.log" 2>&1 || { cat "$w/install2.log"; fail "second install"; }
    if grep -E "Up-to-date: .*\.ofx$|would duplicate" "$w/install2.log"; then fail "second install: binaries not copied again"; fi
  fi
  if [ "$deploy" = ON ]; then
    warned=$(tr -s ' \n' ' ' < "$w/install.log" | grep -oE '[A-Za-z]+\.(ofx|dylib) \([a-z0-9_]+\) requires macOS' | sort -u | tr '\n' ' ' || true)
    echo "minos warnings: $warned"
    case $warned in *InvertBundle.ofx*) fail "minos warning on the plug-in itself: $warned" ;; esac
    case $warned in *libomp.dylib*) ;; *) fail "no minos warning on libomp: $warned" ;; esac
  fi
  # openfx's own libraries and headers aren't installed by a project that uses add_subdirectory
  # (nor the example hosts, nor expat)
  if [ "$mode" = subdirectory ] && [ "$(ls "$w/install")" != OFX ]; then fail "add_subdirectory(openfx) installed openfx itself: $(ls "$w/install")"; fi
  check "$w/build/Plugins" "$w/install/OFX/Plugins"
  check_groups COMBINED "$w/build" "$w/install/OFX/Plugins"
  # one group bundle's install component (its short target name) installs that bundle only
  rm -rf "$w/component"
  DESTDIR="$w/component" cmake --install "$w/build" --component TinyB > /dev/null
  bundles=$(find "$w/component" -name '*.ofx.bundle' -type d | sed 's|.*/||' | sort | tr '\n' ' ')
  [ "$bundles" = "org.example.tiny.TinyB.ofx.bundle " ] || fail "install --component TinyB installed: $bundles"
  # Linux: OFX_LINUX_CHECK_BUNDLE (the installed script with find_package, the source tree's with
  # add_subdirectory) passes on the installed bundles, with the build machine's limits
  if [ "$os" = Linux ]; then
    lcb=$(cat "$w/build/ofx_linux_check_bundle.txt")
    case $mode in
      package) [ "$lcb" = "$prefix/lib/cmake/openfx/linuxCheckBundle.sh" ] || fail "OFX_LINUX_CHECK_BUNDLE: $lcb" ;;
      subdirectory) [ "$lcb" = "$src/Support/include/linuxCheckBundle.sh" ] || fail "OFX_LINUX_CHECK_BUNDLE: $lcb" ;;
    esac
    # the test plug-ins have absolute RPATH entries on purpose (add_ofx_plugin(RPATH)): they must be
    # reported, and accepted once listed in OFX_ABI_RPATH_ALLOW
    local limits="OFX_ABI_GLIBC=99 OFX_ABI_GLIBCXX=99 OFX_ABI_CXXABI=99 OFX_ABI_GCC=99 OFX_ABI_GOMP=99 OFX_ABI_LIBATOMIC=99 OFX_ABI_ZLIB=99"
    local out
    out=$(env $limits "$lcb" "$w/install/OFX/Plugins") && fail "linuxCheckBundle.sh: absolute RPATH entries not reported"
    case "$out" in
      *"PATH entry /opt/ofx-test-rpath,"*"PATH entry /usr/local/ofx-test-keep,"*|*"PATH entry /usr/local/ofx-test-keep,"*"PATH entry /opt/ofx-test-rpath,"*) ;; # RUNPATH or RPATH
      *) echo "$out"; fail "linuxCheckBundle.sh: unexpected report" ;;
    esac
    env $limits OFX_ABI_RPATH_ALLOW="/opt/ofx-test-rpath /usr/local/ofx-test-keep /opt/ofx-test-group-rpath" \
      "$lcb" "$w/install/OFX/Plugins" || fail "linuxCheckBundle.sh"
  fi
}
fail() { echo "plugin-project: FAILED: $*"; exit 1; }
# check_libomp CONTENTS (macOS): the bundle's plug-in references @rpath/libomp.dylib, the first of
# its rpaths that has a libomp.dylib is the bundle's Libraries, whose copy has the id
# @rpath/libomp.dylib, and both, and the bundle, are validly signed
check_libomp() {
  local c=$1 bin lib p first=""
  lib="$c/Libraries/libomp.dylib"
  bin=$(ls "$c"/MacOS/*.ofx)
  [ -f "$lib" ] || fail "$c: no Libraries/libomp.dylib"
  [ "$(otool -D "$lib" | sed -n 2p)" = @rpath/libomp.dylib ] || fail "$lib: id $(otool -D "$lib" | sed -n 2p)"
  otool -L "$bin" | grep -q '^[[:space:]]*@rpath/libomp.dylib ' || fail "$bin doesn't reference @rpath/libomp.dylib"
  ! otool -L "$bin" | grep -E '^[[:space:]]+/[^ ]*/libomp[^/ ]*\.dylib ' || fail "$bin references libomp by absolute path"
  while IFS= read -r p; do
    p=${p/#@loader_path/$c/MacOS}
    if [ -f "$p/libomp.dylib" ]; then first=$p; break; fi
  done < <(otool -l "$bin" | sed -n 's/^ *path \(.*\) (offset [0-9]*)$/\1/p')
  [ "$first" = "$c/MacOS/../Libraries" ] || fail "$bin loads libomp from '$first'"
  codesign --verify --strict "$lib" || fail "codesign --verify --strict $lib"
  codesign --verify --strict "$bin" || fail "codesign --verify --strict $bin"
  codesign --verify --strict "$c/.." || fail "codesign --verify --strict $c/.."
}
check() {
built=$1 installed=$2
case $os in
  Darwin) arch=MacOS ;;
  *) arch=$(ls "$installed/InvertBundle.ofx.bundle/Contents" | grep -v -e Info.plist -e Resources | head -1)
     case $os in
       Linux) [ "$arch" = "Linux-$(uname -m | sed 's/^x86_64$/x86-64/')" ] || fail "arch folder $arch" ;;
       MINGW*|MSYS*) [ "$arch" = Win64 ] || fail "arch folder $arch" ;;
     esac ;;
esac
for root in "$built" "$installed"; do
  b="$root/InvertBundle.ofx.bundle/Contents"
  test -f "$b/$arch/InvertBundle.ofx" || fail "no $b/$arch/InvertBundle.ofx"
  grep -q '<string>org.example.InvertBundle</string>' "$b/Info.plist" || fail "$b/Info.plist: identifier"
  grep -q '<string>2.3.4</string>' "$b/Info.plist" || fail "$b/Info.plist: version"
  grep -q '<string>InvertBundle.ofx</string>' "$b/Info.plist" || fail "$b/Info.plist: executable"
  test -f "$b/Resources/icon.txt" -a -f "$b/Resources/presets/preset.txt" -a -f "$b/Resources/shaders/a.glsl" || fail "$b/Resources"
  p="$root/TestPlist.ofx.bundle/Contents/Info.plist"
  grep -q '<string>TestPlist.ofx</string>' "$p" || fail "$p: @PLUGIN_EXE@ not substituted"
  grep -q 'org.example.OwnPlist' "$p" && grep -qF '${NOT_EXPANDED}' "$p" || fail "$p: not used as-is"
done
ofx="$installed/InvertBundle.ofx.bundle/Contents/$arch/InvertBundle.ofx"
case $os in
  Darwin) exports=$(nm -gU "$ofx" | awk '$2 == "T" { print $3 }' | sort -u | tr '\n' ' ')
          rpath=$(otool -l "$ofx" | awk '/cmd LC_RPATH/ { getline; getline; print $2 }' | sort -u | tr '\n' ' ') ;;
  MINGW*|MSYS*|CYGWIN*)
     # the export table of the DLL: "[ordinal] name" lines
     # ("[   0] +base[   1]  0000 OfxGetNumberOfPlugins" with recent binutils): the last field
     exports=$(objdump -p "$ofx" | sed -n '/\[Ordinal\/Name Pointer\] Table/,/^$/p' | awk '/^[[:space:]]*\[ *[0-9]+\]/ { print $NF }' | sort -u | tr '\n' ' ')
     rpath="" ;;
  # binutils >= 2.42 prints versioned names (OfxGetPlugin@@OFX_1.0)
  *) exports=$(nm -D --defined-only "$ofx" | awk '$2 == "T" { print $3 }' | sed 's/@.*//' | sort -u | tr '\n' ' ')
     rpath=$(readelf -d "$ofx" | sed -n 's/.*R.*PATH.*\[\(.*\)\]/\1/p' | tr '\n' ' ') ;;
esac
case $os in Darwin) want="_OfxGetNumberOfPlugins _OfxGetPlugin " ;; *) want="OfxGetNumberOfPlugins OfxGetPlugin " ;; esac
[ "$exports" = "$want" ] || fail "exported: '$exports', expected '$want'"
case $os in
  Darwin) [ "$rpath" = "@loader_path/../Frameworks @loader_path/../Libraries " ] || fail "rpath: '$rpath'" ;;
  Linux|FreeBSD) [ "$rpath" = '$ORIGIN/../../Libraries ' ] || fail "rpath: '$rpath'"
     # every build-tree plug-in, the group bundles and the ones with absolute RPATH entries too
     "$src/.github/scripts/check-build-rpath.sh" "$built" "$installed" plugin-project ;;
esac
# the installed binaries are executable (Debian's CMake strips the execute bit of modules; the CI
# runners have Kitware's CMake, so this only guards against regressions)
for f in "$installed"/*.ofx.bundle/Contents/"$arch"/*.ofx; do
  [ -x "$f" ] || fail "$f is not executable"
done
# the extra rpath of the non-deployed TestPlist
tp="$installed/TestPlist.ofx.bundle/Contents/$arch/TestPlist.ofx"
case $os in
  Darwin) otool -l "$tp" | grep -q ' path /opt/ofx-test-rpath ' || fail "TestPlist: no RPATH /opt/ofx-test-rpath"
          # a non-deployed plug-in with OpenMP and an @rpath library of an SDK prefix: Makefile.master's
          # two, the SDK's lib and its explicit RPATH (no libomp directory: the bundle has its own
          # copy of libomp, see check_libomp)
          # (one per line: the work directory may contain spaces)
          op=$(otool -l "$installed/TestOmpNoDeploy.ofx.bundle/Contents/MacOS/TestOmpNoDeploy.ofx" | sed -n 's/^ *path \(.*\) (offset [0-9]*)$/\1/p' | LC_ALL=C sort)
          [ "$op" = "$(printf '%s\n' "$work/sdk/lib" @loader_path/../Frameworks @loader_path/../Libraries /usr/local/ofx-test-keep | LC_ALL=C sort)" ] || fail "TestOmpNoDeploy rpath: '$op'" ;;
  Linux|FreeBSD) readelf -d "$tp" | grep -q '/opt/ofx-test-rpath' || fail "TestPlist: no RPATH /opt/ofx-test-rpath" ;;
esac
if [ "$os" = Darwin ]; then
  # a bundle that isn't deployed, with resources: its signature is valid too
  codesign --verify --strict "$installed/TestPlist.ofx.bundle" || fail "codesign --verify --strict TestPlist (not deployed)"
  # libomp (MacPorts, OFX_TEST_REQUIRE_OPENMP) is in the build-tree bundles, and in the installed
  # non-deployed one: the plug-in loads that copy, so that a host has one OpenMP runtime with
  # deployed bundles (NatronGitHub/openfx-gmic#369)
  for c in "$built/InvertBundle.ofx.bundle/Contents" "$built/TestOmpNoDeploy.ofx.bundle/Contents" \
           "$installed/TestOmpNoDeploy.ofx.bundle/Contents"; do
    check_libomp "$c"
  done
fi
if [ "$deploy" = ON ]; then
  b="$installed/InvertBundle.ofx.bundle"
  codesign --verify --strict "$b" || fail "codesign --verify --strict $b"
  otool -L "$ofx" | grep -q '@rpath/libomp' || fail "the plug-in doesn't link the bundled libomp"
  ls "$b/Contents/Libraries/" | grep -q libomp || fail "libomp not bundled"
  ! otool -L "$ofx" "$b"/Contents/Libraries/* 2>/dev/null | grep -E '^\s+/(opt/local|usr/local|opt/homebrew)/' || fail "references outside the bundle"
fi
echo "plugin-project ($installed): OK (exports: $exports; rpath: $rpath)"
}
# expected bundles of cmake/tests/plugin-project/bundle-group, one per line:
#   <target = install component>|<bundle>|<plug-in identifiers>|<resources>|<Info.plist strings>
# (TinyReg's mode is the opposite of OFX_PLUGIN_BUNDLES)
groups_expected() {
  case $1 in
    COMBINED) cat <<'EOT'
TinyGroup|TinyGroup|org.example.tiny.TinyAPlugin org.example.tiny.TinyBPlugin org.example.tiny.ExplicitC|org.example.tiny.TinyAPlugin.png shared-icon.txt presets/default/b.frag.glsl shaders/c/c.txt combined.txt|TinyGroup.ofx combined-plist 3.2.1
TinyB|org.example.tiny.TinyB|org.example.tiny.TinyBPlugin|presets/default/b.frag.glsl shared-icon.txt|org.example.tiny.TinyB.ofx org.example.tiny.TinyB 3.2.1
TinyReg|TinyReg|org.example.reg.R1Plugin|LICENSE-generated.txt|TinyReg.ofx org.openeffects.plugins.TinyReg 1.0.0
R2|org.example.reg.R2|org.example.reg.R2Plugin org.example.reg.R2bPlugin|LICENSE-generated.txt|org.example.reg.R2.ofx org.example.reg.R2
R3|org.example.reg.R3|org.example.reg.R3Plugin|LICENSE-generated.txt|org.example.reg.R3.ofx org.example.reg.R3
EOT
    ;;
    SEPARATE) cat <<'EOT'
TinyA|org.example.tiny.TinyA|org.example.tiny.TinyAPlugin|org.example.tiny.TinyAPlugin.png shared-icon.txt|org.example.tiny.TinyA.ofx org.example.tiny.TinyA 3.2.1
TinyB|org.example.tiny.TinyB|org.example.tiny.TinyBPlugin|presets/default/b.frag.glsl shared-icon.txt|org.example.tiny.TinyB.ofx org.example.tiny.TinyB 3.2.1
ExplicitC|org.example.tiny.ExplicitC|org.example.tiny.ExplicitC|shaders/c/c.txt|org.example.tiny.ExplicitC.ofx org.example.tiny.ExplicitC explicit-plist 3.2.1
TinyReg|TinyReg|org.example.reg.R1Plugin org.example.reg.R3Plugin|LICENSE-generated.txt|TinyReg.ofx org.openeffects.plugins.TinyReg
R2|org.example.reg.R2|org.example.reg.R2Plugin org.example.reg.R2bPlugin|LICENSE-generated.txt|org.example.reg.R2.ofx org.example.reg.R2
EOT
    ;;
  esac
}
# check_groups MODE BUILD INSTALLED: the bundles of the groups, built and installed, and (Linux,
# macOS) cacheDemo loads every plug-in from the expected bundle
check_groups() {
  local mode=$1 build=$2 installed=$3 line t b ids res strs got want f id arch
  case $os in
    Darwin) arch=MacOS ;;
    *) arch=$(ls "$installed/TinyReg.ofx.bundle/Contents" | grep -v -e Info.plist -e Resources | head -1) ;;
  esac
  want=$(groups_expected "$mode" | awk -F'|' '{ print $1 " " $2 }' | LC_ALL=C sort)
  got=$(awk '{ print $1 " " $2 }' "$build/ofx_bundle_groups.txt" | LC_ALL=C sort)
  [ "$got" = "$want" ] || fail "$mode: the group targets and bundles are:\n$got\nexpected:\n$want"
  while IFS='|' read -r t b ids res strs; do
    for root in "$build/Plugins" "$installed"; do
      c="$root/$b.ofx.bundle/Contents"
      [ -f "$c/$arch/$b.ofx" ] || fail "$mode: no $c/$arch/$b.ofx"
      for f in $res; do [ -f "$c/Resources/$f" ] || fail "$mode: no $c/Resources/$f"; done
      n=$(cd "$c/Resources" && find . -type f | wc -l)
      [ "$n" -eq "$(echo $res | wc -w)" ] || fail "$mode: $c/Resources has $n files, expected: $res"
      for f in $strs; do grep -q "<string>$f</string>" "$c/Info.plist" || fail "$mode: $c/Info.plist: no $f"; done
    done
    if [ "$os" = Darwin ] && [ "$deploy" = ON ]; then
      codesign --verify --strict "$installed/$b.ofx.bundle" || fail "$mode: codesign --verify --strict $b"
    fi
    # TinyReg: COMMON_RPATH and COMMON_EXPORT_SYMBOLS
    f="$installed/$b.ofx.bundle/Contents/$arch/$b.ofx"
    case $b in TinyReg|org.example.reg.*) local reg=1 ;; *) local reg=0 ;; esac
    case $os in
      Darwin) exp=$(nm -gU "$f" | awk '$2 == "T" { print $3 }' | grep -c '^_OfxTestGroupSymbol$' || true)
              rp=$(otool -l "$f" | grep -c ' path /opt/ofx-test-group-rpath ' || true) ;;
      Linux|FreeBSD) exp=$(nm -D --defined-only "$f" | awk '$2 == "T" { print $3 }' | sed 's/@.*//' | grep -c '^OfxTestGroupSymbol$' || true)
              rp=$(readelf -d "$f" | grep -c '/opt/ofx-test-group-rpath' || true) ;;
      *) exp=$reg rp=$reg ;;
    esac
    [ "$exp" = "$reg" ] && [ "$rp" = "$reg" ] || fail "$mode: $b: OfxTestGroupSymbol exported $exp, rpath /opt/ofx-test-group-rpath $rp, expected $reg"
  done < <(groups_expected "$mode")
  # cacheDemo loads every plug-in from its bundle (the plug-in cache it writes lists each bundle's
  # plug-ins; its dump, once per identifier, has the described contexts). Not on Windows: the
  # example hosts are only compiled there.
  case $os in MINGW*|MSYS*|CYGWIN*) return ;; esac
  local cachedemo="$prefix/bin/cacheDemo" dir
  [ -x "$cachedemo" ] || fail "no $cachedemo"
  dir=$(mktemp -d "$work/cachedemo.XXXXXX")
  (cd "$dir" && OFX_PLUGIN_PATH="$installed" "$cachedemo" > cachedemo.log 2>&1) || { cat "$dir/cachedemo.log"; fail "$mode: cacheDemo"; }
  got=$(awk 'match($0, /bundle_path="[^"]*"/) { b = substr($0, RSTART, RLENGTH); sub(/\.ofx\.bundle"$/, "", b); sub(/.*\//, "", b) }
             match($0, /<plugin name="[^"]*"/) { print substr($0, RSTART + 14, RLENGTH - 15) " " b }' "$dir/newCache.xml" |
        grep -E '^org\.example\.(tiny|reg)\.' | LC_ALL=C sort)
  want=$(groups_expected "$mode" | awk -F'|' '{ n = split($3, ids, " "); for (i = 1; i <= n; i++) print ids[i] " " $2 }' | LC_ALL=C sort)
  [ "$got" = "$want" ] || { cat "$dir/cachedemo.log"; fail "$mode: cacheDemo loaded:\n$got\nexpected:\n$want"; }
  got=$(awk '/^Plug-in:/ { id = substr($0, 9) } /\* OfxImageEffectContextFilter/ { print id }' "$dir/cachedemo.log" | grep -E '^org\.example\.(tiny|reg)\.' | LC_ALL=C sort)
  want=$(echo "$want" | awk '{ print $1 }' | LC_ALL=C sort -u)
  [ "$got" = "$want" ] || { cat "$dir/cachedemo.log"; fail "$mode: cacheDemo described:\n$got\nexpected:\n$want"; }
  echo "bundle groups ($mode): OK ($(echo "$want" | wc -l | tr -d ' ') plug-ins loaded)"
  rm -rf "$dir"
}
# the configure-time errors and warnings of ofx_plugin_bundle_group() (one build directory,
# configured again for each case)
check_group_errors() {
  local w="$work/errors" c msg log prev=""
  mkdir -p "$w"
  # <case>|<message>: the configure fails with the message, except the warnings and ok-* cases,
  # configured once, whose lines check that the message is there, or not (!<message>)
  while IFS='|' read -r c msg; do
    log="$w/$c.log"
    if [ "$c" != "$prev" ]; then
      prev=$c
      if cmake -S "$src/cmake/tests/bundle-group-errors" -B "$w/build" -DCMAKE_PREFIX_PATH="$prefix" \
           -DOFX_TEST_CASE="$c" $osxtarget -G "${CMAKE_GENERATOR:-Ninja}" > "$log" 2>&1; then
        case $c in warnings|ok-*) ;; *) cat "$log"; fail "bundle group error case $c: configured" ;; esac
      else
        case $c in warnings|ok-*) cat "$log"; fail "bundle group case $c: configure failed" ;; esac
      fi
    fi
    case $msg in
      '!'*) if tr -s ' \n' ' ' < "$log" | grep -qF "${msg#!}"; then cat "$log"; fail "bundle group case $c: '${msg#!}'"; fi ;;
      *) tr -s ' \n' ' ' < "$log" | grep -qF "$msg" || { cat "$log"; fail "bundle group case $c: no '$msg'"; } ;;
    esac
  done <<'EOT'
duplicate-plugin|PLUGIN A is declared twice
no-sources|PLUGIN A has no SOURCES
no-id|PLUGIN A has no ID
resource-clash|two resources go to Contents/Resources/x.txt
resource-clash-case|two resources go to Contents/Resources/
destination-outside|must be a relative subdirectory
destination-missing|DESTINATION without a subdirectory
target-exists|the target A already exists
bundle-name-case|the bundle t.a.ofx.bundle is already made by another group
settings-conflict|with different COMPILE_DEFINITIONS
also-separate-unknown|ALSO_SEPARATE C: no such PLUGIN
also-separate-combined-only|the plug-in is COMBINED_ONLY
combined-and-separate-only|COMBINED_ONLY and SEPARATE_ONLY
combined-plist|CFBundleExecutable is 'Other.ofx', not G.ofx
combined-name-clash|is also the target of PLUGIN G's separate bundle
register-invalid|is not a C++ function name
register-getpluginids|the Support library defines OFX::Plugin::getPluginIDs
property-reserved|PROPERTIES SUPPORTEXT_COMPONENTS: a keyword
property-set|already has this property
ok-same-name|!CMake Error
warnings|warn.cpp seems to define OFX::Plugin::getPluginIDs
warnings|!warn3.cpp seems to define
warnings|starts with the ID "t.NotInTheSources"
warnings|!starts with the ID "t.B"
warnings|!starts with the ID "t.NoCheck"
warnings|!starts with the ID "t.InHeader"
warnings|A.plist is not used
warnings|is a generator expression
EOT
  echo "bundle group errors and warnings: OK"
}

run package
# the same project with OFX_PLUGIN_BUNDLES=SEPARATE: the group bundles only (a second, small build),
# each installed through its install component
w="$work/separate"
cmake -S "$src/cmake/tests/plugin-project" -B "$w/build" -DCMAKE_BUILD_TYPE=Release \
  -DCMAKE_PREFIX_PATH="$prefix" -DOFX_SOURCE_DIR="$src" -DOFX_PLUGIN_BUNDLES=SEPARATE -DOFX_TEST_REQUIRE_OPENMP=$openmp \
  -DCMAKE_INSTALL_PREFIX="$w/install" -DOFX_DEPLOY_BUNDLES=$deploy $osxtarget "${sdkopt[@]}" -G "${CMAKE_GENERATOR:-Ninja}"
targets=$(awk '{ print $1 }' "$w/build/ofx_bundle_groups.txt" | tr '\n' ' ')
cmake --build "$w/build" --parallel ${CMAKE_BUILD_PARALLEL_LEVEL} --target $targets
for t in $targets; do cmake --install "$w/build" --component "$t" > /dev/null; done
check_groups SEPARATE "$w/build" "$w/install/OFX/Plugins"
check_group_errors
[ "$only" = package ] || run subdirectory
