#!/bin/bash
# Windows (MSYS2) smoke test of ofxhost.hostdemo, hostDemo's command line in-process, against
# hostDemo.exe: one --describe and one small render of Invert, with hostDemo.exe, with
# python -m ofxhost.hostdemo, and with the hostdemo-inprocess script (which converts its path for
# the native python.exe), then the same runs in the batch mode, with a worker killed by the test
# hook, then renders with non-ASCII UTF-8 paths (files, and a plug-in directory) with both. All must
# give the same exit status, describe JSON, files and crc32. Last, the stack of the thread on which
# ofxhost's command lines and workers run their work (ofxhost._stack): at least 8 MB.
# usage: windows-hostdemo-smoke.sh <CMake build directory>; the outputs are written in the current
# directory (ctest's script-windows-hostdemo-smoke: cmake/OpenFXTests.cmake).
set -eo pipefail
root=$(cd "$(dirname "$0")/../.." && pwd)
build=$(cd "$1" && pwd)
work=$PWD
hd=$(find "$build" -name hostDemo.exe -type f | head -1)
test -n "$hd" || { echo "hostDemo.exe was not built"; exit 1; }
export OFX_PLUGIN_PATH="$(cygpath -w "$build/Plugins")"
export PYTHONPATH="$(cygpath -w "$build/HostSupport/python")"
args=(--no-std-paths --no-cache --quiet -p net.sf.openfx.invertPlugin -d float --frames 0
      --window 0,0,16,8 -i Source=ramp --format pfm -o out --report r.json)
for h in hd py sh; do
  mkdir -p "smoke/$h" && cd "smoke/$h"
  case $h in
    hd) run=("$hd") ;;
    py) run=(python -m ofxhost.hostdemo) ;;
    sh) run=(env OFXHOST_PYTHON=python "$root/HostSupport/examples/python/hostdemo-inprocess") ;;
  esac
  [ $h = hd ] || export PYTHONPATH="$PYTHONPATH;$(cygpath -w "$root/HostSupport/examples/python")"
  "${run[@]}" --no-std-paths --no-cache --quiet -p net.sf.openfx.invertPlugin --describe d.json
  "${run[@]}" "${args[@]}"
  ls out.0*.pfm
  cd "$work"
done
# UTF-8 paths with characters outside the ANSI code page (openfx-arena#352): an input file, the
# outputs and the report, with hostDemo.exe (its UTF-16 command line) and with ofxhost.hostdemo
u="entrée-日本"
for h in hd py; do
  mkdir -p "smoke/u$h" && cd "smoke/u$h"
  cp "$(ls ../hd/out.0*.pfm | grep -v alpha | head -1)" "$u.pfm"
  case $h in
    hd) run=("$hd") ;;
    py) run=(python -m ofxhost.hostdemo) ;;
  esac
  "${run[@]}" --no-std-paths --no-cache --quiet -p net.sf.openfx.invertPlugin -d float --frames 0 \
    -i "Source=file:$u.pfm" --format pfm -o "$u" --report "$u.json"
  ls "$u".0*.pfm "$u.json"
  cd "$work"
done
# ... and a plug-in directory in OFX_PLUGIN_PATH (HostSupport reads it in UTF-16): Invert's bundle in
# smoke/<u>-plugins, the first render again with both
mkdir -p "smoke/$u-plugins"
cp -r "$build"/Plugins/example-Invert-support.ofx.bundle "smoke/$u-plugins/"
for h in hd py; do
  mkdir -p "smoke/p$h" && cd "smoke/p$h"
  case $h in
    hd) run=("$hd") ;;
    py) run=(python -m ofxhost.hostdemo) ;;
  esac
  OFX_PLUGIN_PATH="$(cygpath -w "$work/smoke/$u-plugins")" "${run[@]}" "${args[@]}"
  ls out.0*.pfm
  cd "$work"
done
# the batch mode: the same two runs in two workers, then a worker killed by the test hook
# (the command is crashed, the worker replaced: the next command runs)
mkdir -p smoke/bt && cd smoke/bt
{ echo "--no-std-paths --no-cache --quiet -p net.sf.openfx.invertPlugin --describe d.json"
  echo "${args[*]}"
  echo "--env OFXHOST_BATCH_TEST_HOOK=kill --no-std-paths --no-cache --quiet --describe k.json"
  echo "--no-std-paths --no-cache --quiet --describe k2.json"; } > cmds.txt
st=0
python -m ofxhost.hostdemo --batch cmds.txt -j 2 --batch-report recs.jsonl || st=$?
test $st = 1
cd "$work"
python - <<'PY'
import glob, json, os
# the output files, byte for byte (MSYS2 has no cmp without diffutils)
files = sorted(glob.glob("smoke/hd/out.0*.pfm"))
assert files
for h in ("py", "sh", "bt"):
    for f in files:
        g = f"smoke/{h}/{os.path.basename(f)}"
        assert open(f, "rb").read() == open(g, "rb").read(), g
def load(p):
    return json.load(open(p, encoding="utf-8"), parse_constant=lambda c: (_ for _ in ()).throw(ValueError(c)))
def nopath(d):  # plugin.filePath: as found by hostDemo, absolute in ofxh (a documented difference)
    if isinstance(d, dict):
        return {k: nopath(v) for k, v in d.items() if k != "filePath"}
    return [nopath(v) for v in d] if isinstance(d, list) else d
for h in ("py", "sh", "bt"):
    assert nopath(load(f"smoke/{h}/d.json")) == nopath(load("smoke/hd/d.json")), h
    crc = lambda p: [r["output"]["crc32"] for r in load(p)["renders"]]
    assert crc(f"smoke/{h}/r.json") == crc("smoke/hd/r.json"), h
# the non-ASCII paths: the same files and crc32 (the names are found by glob: this script is ASCII)
files = sorted(glob.glob("smoke/uhd/*.0*.pfm"))
assert files
for f in files:
    g = f"smoke/upy/{os.path.basename(f)}"
    assert open(f, "rb").read() == open(g, "rb").read(), g
report = os.path.basename(glob.glob("smoke/uhd/*.json")[0])
assert crc(f"smoke/upy/{report}") == crc(f"smoke/uhd/{report}")
# the non-ASCII plug-in directory: the same files and crc32 as the first render
for h in ("phd", "ppy"):
    for f in sorted(glob.glob("smoke/hd/out.0*.pfm")):
        g = f"smoke/{h}/{os.path.basename(f)}"
        assert open(f, "rb").read() == open(g, "rb").read(), g
    assert crc(f"smoke/{h}/r.json") == crc("smoke/hd/r.json"), h
recs = [json.loads(x) for x in open("smoke/bt/recs.jsonl")]
assert [(r["ok"], r["crashed"]) for r in recs] == [(True, False)] * 2 + [(False, True), (True, False)], recs
assert "batch test hook: kill" in recs[2]["stdout"], recs[2]
print("ofxhost.hostdemo: same as hostDemo (also --batch)")
PY
# ofxhost's command lines and workers run their work on a thread with an 8 MB stack, where
# python.exe's main thread has about 2 MB (ofxhost._stack): the thread's reserve, from
# GetCurrentThreadStackLimits
python - <<'PY'
import ctypes, threading
from ofxhost._stack import HOST_STACK_SIZE, call_with_host_stack
def probe():
    low, high = ctypes.c_size_t(), ctypes.c_size_t()
    ctypes.windll.kernel32.GetCurrentThreadStackLimits(ctypes.byref(low), ctypes.byref(high))
    return threading.current_thread() is threading.main_thread(), high.value - low.value
on_main, size = call_with_host_stack(probe)
assert HOST_STACK_SIZE == 8 << 20 and not on_main and size >= 8 << 20, (HOST_STACK_SIZE, on_main, size)
print(f"ofxhost: the work thread has a stack of {size} bytes")
PY
