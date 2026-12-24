"""Helpers of the hostDemo tests (HostSupport/examples/tests): not a test module (the fixtures are in conftest.py).

The suite runs hostDemo and its drop-in, python -m ofxhost.hostdemo, as subprocesses, and imports neither ofxh nor the
hosts (only ofxhost.testing's helpers, through common_helpers.py): what both hosts can do is learned from their own
output (learn_facts()). conftest.py puts this directory on sys.path, so the test modules import it as hostdemo_helpers.
It has the two hosts and their runs, the comparison of two runs, hostDemo's runs alone (and cacheDemo's), PPM and PFM
files; and it re-exports the helpers of common_helpers.py (the OFXH_REQUIRE rule, the OFX_TEST_CHILD_WRAPPER hook, the
JSON comparisons, the random image, the lists of hostDemo's host descriptor, the log lines of the -s params).
"""

import dataclasses
import os
import re
import subprocess
import sys
from pathlib import Path

import numpy as np

# (conftest.py puts this directory on sys.path) the helpers of the three host suites, re-exported
from common_helpers import (HOST_DESCRIPTOR, child_cmd, random_rgba, same_json, set_lines,  # noqa: F401
                            skip_or_fail, strict_json, without_render_time)

ROOT = Path(__file__).resolve().parents[3]  # the openfx checkout (this file is HostSupport/examples/tests/...)
PYDIR = ROOT / "HostSupport" / "examples" / "python"  # the ofxhost package (python -m ofxhost.hostdemo)

INVERT = "net.sf.openfx.invertPlugin"
BASIC = "net.sf.openfx.basicPlugin"
TESTER = "net.sf.openfx.GenericTestPlugin"
CHOICES = "org.openeffects.support.choiceParamsPlugin"
RETIMER = "net.sf.openfx.retimer"
PROPTESTER = "net.sf.openfx.propertyTester"
OPENGL = "com.genarts:OpenGLSamplePlugin"
NOISE = "net.sf.openfx.noisePlugin"
GPUGAIN = "com.OpenFXSample.GPUGain"
DOT = "net.sf.openfx.dotexample"
LOOKUP = "org.openeffects.support.lookupPlugin"  # a parametric param (the example suite)
# hostDemo's options of the plug-in repositories' scripts: no standard plug-in paths, no plug-in cache, no
# progress output
Q = ["--no-std-paths", "--no-cache", "--quiet"]
GPU_API_NAMES = ("opengl", "opencl", "metal", "cuda")


# --- the two hosts ----------------------------------------------------------------------------------

@dataclasses.dataclass(frozen=True)
class Hosts:
    """hostDemo and python -m ofxhost.hostdemo, with the plug-in directories they load."""

    hostdemo: Path
    plugins: tuple

    def commands(self) -> tuple:
        """(name, command) of each host: hostDemo first."""
        return (("hostDemo", [str(self.hostdemo)]), ("python", [sys.executable, "-m", "ofxhost.hostdemo"]))

    def env(self, **more) -> dict:
        """The environment of a run: the plug-ins in OFX_PLUGIN_PATH, ofxhost first on PYTHONPATH (ofxh is found
        from PYTHONPATH, or installed), no kept plug-ins inherited; then more."""
        env = dict(os.environ)
        env["OFX_PLUGIN_PATH"] = os.pathsep.join(str(p) for p in self.plugins)
        env["PYTHONPATH"] = os.pathsep.join([str(PYDIR)] + ([env["PYTHONPATH"]] if env.get("PYTHONPATH") else []))
        env.pop("OFX_HOSTDEMO_KEEP_LOADED", None)
        env.update(more)
        return env


# what the Support library's debug builds print on stdout: where a plug-in's log is (ofxsLog.cpp), and the call stack
# after "Throwing suite exception! ..." (ofxsCore.cpp: backtrace_symbols() lines). (The plug-in messages that the
# hosts print have no newline: the text may start in a line.) The same as ofxhost.testing.without_support_debug().
_SUPPORT_DEBUG = re.compile(r'INFO: OFX Log is "[^\n]*", working directory is "[^\n]*"\n'
                            r'|(Throwing suite exception! [^\n]*\n)(?:(?:\d+ +[^\n]* 0x[0-9a-f]+ [^\n]*'
                            r'|[^\n]*\[0x[0-9a-f]+\])\n)+')


def _run_child(cmd, cwd, env, timeout=300, wrap=True, merge_stderr=False):
    """The CompletedProcess of cmd (with wrap, child_cmd(cmd)), without stdin; with merge_stderr, stdout has its stdout
    and stderr in the order it wrote them (stderr is None). A run killed by a signal fails the test."""
    p = subprocess.run(child_cmd(cmd) if wrap else cmd, cwd=cwd, env=env, stdout=subprocess.PIPE,
                       stderr=subprocess.STDOUT if merge_stderr else subprocess.PIPE, text=True, errors="replace",
                       timeout=timeout, stdin=subprocess.DEVNULL)
    assert p.returncode >= 0, f"{cmd}: killed by signal {-p.returncode}\n{p.stdout if merge_stderr else p.stderr}"
    return p


def run(cmd, cwd, env, timeout=300, wrap=True):
    """The CompletedProcess of cmd (_run_child()), without what Support's debug builds print on stdout (which
    differs between runs)."""
    p = _run_child(cmd, cwd, env, timeout, wrap)
    p.stdout = _SUPPORT_DEBUG.sub(r"\1", p.stdout)
    return p


def both(tmp_path, hosts, args, files=(), **env):
    """Run args with hostDemo and with python -m ofxhost.hostdemo, each in its own directory (with copies of files,
    (name, bytes) pairs); returns the two (CompletedProcess, directory), hostDemo's first."""
    out = []
    for name, cmd in hosts.commands():
        d = tmp_path / name
        d.mkdir(parents=True)
        for f, data in files:
            (d / f).write_bytes(data)
        out.append((run(cmd + list(args), d, hosts.env(**env)), d))
    return out


def normalized(report):
    """What differs by design in a --report file: the host name, the plug-in's file path (symbolic links), the
    means (rounded: summation order), the render times."""
    r = dict(report)
    r["host"] = dict(r["host"], name=None)
    if r.get("plugin", {}).get("filePath"):
        r["plugin"] = dict(r["plugin"], filePath=os.path.realpath(r["plugin"]["filePath"]))
    renders = []
    for x in r.get("renders") or []:
        x = dict(x)
        if x.get("output"):
            x["output"] = dict(x["output"], mean=[None if v is None else round(v, 9) for v in x["output"]["mean"]])
        if x.get("render"):
            x["render"] = without_render_time(x["render"])
        renders.append(x)
    r["renders"] = renders
    return r


def output_files(d: Path) -> dict:
    """The output images of a run directory: {file name: bytes}."""
    return {p.name: p.read_bytes() for p in sorted(d.iterdir()) if p.suffix in (".ppm", ".pfm")}


def compare(tmp_path, hosts, args, files=(), report=True, **env):
    """Run args with both hosts (both()): the same exit status, output files byte for byte, --report r.json (but the
    host name; when report), and stdout. Returns (hostDemo's process, the Python one, their directories)."""
    (s, sd), (i, idir) = both(tmp_path, hosts, args, files, **env)
    assert s.returncode == i.returncode, (s.stderr, i.stderr)
    assert output_files(sd) == output_files(idir)
    if report:
        same_json(normalized(strict_json((sd / "r.json").read_text())),
                  normalized(strict_json((idir / "r.json").read_text())))
    # the plug-ins' messages on stdout ("<type> <id> <text>"), with --quiet
    assert s.stdout == i.stdout
    # the log lines of the -s params (none with --quiet)
    assert set_lines(s.stderr) == set_lines(i.stderr), (s.stderr, i.stderr)
    return s, i, sd, idir


def errors(p) -> list:
    """The Error lines of a run's stderr."""
    return [x for x in p.stderr.splitlines() if x.startswith("Error")]


# --- hostDemo alone ---------------------------------------------------------------------------------

def hostdemo(hosts, cwd, *args, options=None, env=None):
    """Run hostDemo alone (no Python host) with options (default Q) and args in cwd: its CompletedProcess, whose
    stdout has its stdout and stderr in the order it wrote them (as a log; stderr is empty). env: more environment
    variables. For the tests of hostDemo's own answers (test_hostdemo_alone.py), which need neither ofxh nor
    ofxhost."""
    cmd = [str(hosts.hostdemo), *(Q if options is None else options), *args]
    return _run_child(cmd, cwd, hosts.env(**(env or {})), merge_stderr=True)


def hostdemo_ok(hosts, cwd, *args, **kw):
    """hostdemo(), which must succeed: its log (stdout and stderr)."""
    p = hostdemo(hosts, cwd, *args, **kw)
    assert p.returncode == 0, f"hostDemo {' '.join(args)}: exit status {p.returncode}\n{p.stdout}"
    return p.stdout


def hostdemo_fails(hosts, cwd, message, *args, **kw):
    """hostdemo(), which must fail (exit status 1) with a message that matches the regular expression message: its
    log."""
    p = hostdemo(hosts, cwd, *args, **kw)
    assert p.returncode == 1, f"hostDemo {' '.join(args)}: exit status {p.returncode}, expected 1\n{p.stdout}"
    assert re.search(message, p.stdout), f"hostDemo {' '.join(args)}: no message {message!r}\n{p.stdout}"
    return p.stdout


def read_json(path):
    """A JSON file that a host wrote (strict_json(): no NaN or Infinity)."""
    return strict_json(Path(path).read_text(encoding="utf-8"))


def read_ppm(path) -> np.ndarray:
    """A plain PPM file (P3, maxval 255, as hostDemo writes them: comments in the header) as a top-down H x W x 3
    int array."""
    tokens = []
    for line in Path(path).read_text().splitlines():
        tokens += line.split("#", 1)[0].split()
    assert tokens[:1] == ["P3"] and tokens[3:4] == ["255"], (path, tokens[:4])
    w, h = int(tokens[1]), int(tokens[2])
    a = np.array(tokens[4:], int)
    assert a.size == w * h * 3, (path, w, h, a.size)
    return a.reshape(h, w, 3)


def ppm_header(path) -> str:
    """The comment lines of a PPM header that hostDemo wrote: its depth and components, and its bounds."""
    with open(path) as f:
        return "".join(line for _, line in zip(range(4), f) if line.startswith("#"))


def pixel(a, x, y) -> tuple:
    """The pixel (x, y) of a top-down image array, in OFX pixel coordinates (from the bottom-left corner, y up)."""
    return tuple(a[a.shape[0] - 1 - y, x].tolist())


def histogram(a) -> dict:
    """{pixel value (a tuple): count} of a top-down H x W x C image array."""
    values, counts = np.unique(a.reshape(-1, a.shape[-1]), axis=0, return_counts=True)
    return {tuple(v.tolist()): int(n) for v, n in zip(values, counts)}


def cachedemo(hosts, cwd) -> str:
    """cacheDemo's output (stdout and stderr) on the plug-ins (cacheDemo is next to hostDemo, as the CMake and
    Makefile builds put it); it must succeed."""
    exe = hosts.hostdemo.with_name("cacheDemo" + hosts.hostdemo.suffix)
    if not os.access(exe, os.X_OK):
        skip_or_fail(f"no cacheDemo next to hostDemo ({exe})")
    p = _run_child([str(exe)], cwd, hosts.env(), merge_stderr=True)
    assert p.returncode == 0, f"cacheDemo: exit status {p.returncode}\n{p.stdout}"
    return p.stdout


@dataclasses.dataclass(frozen=True)
class Views:
    """The views hostDemo renders per frame, and its default input pattern in each (the views fixture).

    sfx: the file suffix of each view ("" for one view; "l" and "r" with the Nuke or Vegas extension). pattern: the
    colour of the default pattern at value 1 in each view, in [0, 1]: white, or with the Vegas extension red in view
    0 and cyan in view 1 (hostDemoClipInstance.cpp).
    """

    sfx: tuple
    pattern: tuple

    @property
    def count(self) -> int:
        """The number of views."""
        return len(self.sfx)

    def inverted(self, k) -> tuple:
        """The 8-bit Invert of the pattern's colour at value 1 in view k."""
        return tuple(round(255 * (1 - c)) for c in self.pattern[k])


# --- what the hosts were built with -----------------------------------------------------------------

@dataclasses.dataclass(frozen=True)
class Facts:
    """What a host was built with, as it says itself (learn_facts()).

    views: the number of views it renders per frame (2 with the Nuke or Vegas extension, else 1). gpu: the GPU APIs
    it was built with (opengl, opencl, metal, cuda). nuke: it has the Nuke extension (--multiplane). natron: it has
    the Natron extension (--strchoice).
    """

    views: int
    gpu: frozenset
    nuke: bool
    natron: bool

    def stems(self, prefix: str, t: int = 0) -> list:
        """The output file names of frame t (an integer) without their extension, one per view: x.0, or x.0l and
        x.0r."""
        return [f"{prefix}.{t}{v}" for v in (("l", "r") if self.views == 2 else ("",))]


def learn_facts(cmd, env, directory: Path) -> Facts:
    """What the host of command cmd was built with, from its own output, in directory: the views of its report's
    renders, the GPU APIs that --gpu=API doesn't refuse with "... was built without OFX_HOSTSUPPORT_<API>" (hostDemo
    says "hostDemo was built without", the Python host "ofxh was built without"), the Nuke extension unless
    --multiplane is refused ("--multiplane needs a hostDemo built with OFX_EXTENSIONS_NUKE", from both), and the
    Natron extension unless --strchoice is refused ("--strchoice needs a hostDemo built with OFX_EXTENSIONS_NATRON",
    from both). Each probe must succeed or fail with that message (an assertion error otherwise: a probe that fails for
    another reason says nothing about the build)."""
    directory.mkdir(parents=True, exist_ok=True)
    query = [*Q, "-p", INVERT, "--frames", "0", "--query"]
    p = run(cmd + query + ["--report", "views.json"], directory, env)
    assert p.returncode == 0, p.stderr
    views = len({r["view"] for r in strict_json((directory / "views.json").read_text())["renders"]})

    def built(option, message):
        p = run(cmd + [option] + query, directory, env)
        refused = message in p.stderr
        assert p.returncode == (1 if refused else 0), f"{cmd} {option}: exit status {p.returncode}\n{p.stderr}"
        return not refused

    gpu = frozenset(api for api in GPU_API_NAMES
                    if built(f"--gpu={api}", f"was built without OFX_HOSTSUPPORT_{api.upper()}"))
    nuke = built("--multiplane", "--multiplane needs a hostDemo built with OFX_EXTENSIONS_NUKE")
    natron = built("--strchoice", "--strchoice needs a hostDemo built with OFX_EXTENSIONS_NATRON")
    return Facts(views, gpu, nuke, natron)


# --- PFM files ----------------------------------------------------------------------------------------

def encode_pfm(a) -> bytes:
    """A PFM file of a top-down float array: PF for H x W x 3, Pf for H x W (little-endian, bottom row first)."""
    a = np.asarray(a, np.float32)
    kind = {2: "Pf", 3: "PF"}[a.ndim]
    return f"{kind}\n{a.shape[1]} {a.shape[0]}\n-1\n".encode() + np.ascontiguousarray(a[::-1], "<f4").tobytes()


def read_pfm(path) -> np.ndarray:
    """A little-endian PFM file (the hosts' outputs) as a top-down float32 array: H x W x 3 (PF) or H x W (Pf)."""
    data = Path(path).read_bytes()
    kind, w, h, scale, _ = data.split(maxsplit=4)
    assert kind in (b"PF", b"Pf") and float(scale) < 0, path
    shape = (int(h), int(w), 3) if kind == b"PF" else (int(h), int(w))
    return np.frombuffer(data[-int(np.prod(shape)) * 4:], "<f4").reshape(shape)[::-1]


def pfm_input(name: str, a, suffix: str = "") -> tuple:
    """An array as the hosts' -i spec reads it (hostDemo keeps the alpha of RGBA in a separate Pf file): the
    files ([(name, bytes)], in.<name>.pfm and in.<name>.alpha.pfm for RGBA) and the spec "file:...[suffix]".
    H x W x 1 is grey (Pf)."""
    a = np.asarray(a, np.float32)
    if a.ndim == 3 and a.shape[2] == 1:
        a = a[..., 0]
    colour = f"in.{name}.pfm"
    if a.ndim == 3 and a.shape[2] == 4:
        alpha = f"in.{name}.alpha.pfm"
        return [(colour, encode_pfm(a[..., :3])), (alpha, encode_pfm(a[..., 3]))], f"file:{colour}+{alpha}{suffix}"
    return [(colour, encode_pfm(a))], f"file:{colour}{suffix}"


def read_output(d: Path, stem: str) -> np.ndarray:
    """An output image of a run (--format pfm), top-down: its colour file, with the alpha file merged in (RGBA)."""
    colour = read_pfm(d / f"{stem}.pfm")
    alpha = d / f"{stem}.alpha.pfm"
    return np.dstack([colour, read_pfm(alpha)]) if alpha.exists() else colour


# --- hostDemo's host descriptor -------------------------------------------------------------------------

def hostdemo_host_strings(prop: str) -> tuple:
    """The values that hostDemo's Host constructor (HostSupport/examples/hostDemoHostDescriptor.cpp) sets on the
    string property prop (a constant name, e.g. "kOfxImageEffectPropSupportedPixelDepths"), in index order, as
    the constants' names (e.g. "kOfxBitDepthByte"). It reads the C++ source, so it works only in an openfx source
    checkout."""
    src = (ROOT / "HostSupport" / "examples" / "hostDemoHostDescriptor.cpp").read_text()
    src = re.sub(r"//[^\n]*", "", src)
    calls = re.findall(r"setStringProperty\(\s*" + prop + r",\s*(k\w+),\s*(\d+)\s*\)", src)
    return tuple(v for v, _ in sorted(calls, key=lambda c: int(c[1])))


# --- a compared render with array inputs -------------------------------------------------------------------

def compared_render(directory: Path, hosts, args, inputs=None):
    """Run hostDemo and python -m ofxhost.hostdemo with args, --format pfm -o out --report r.json, and inputs: clip
    -> a top-down array, or (array, (x1, y1)): its position in pixels (written by pfm_input()), and compare their
    files, reports and stdout (compare()). Returns hostDemo's CompletedProcess, report and output images, {file name
    stem: top-down array (RGBA: alpha merged)}."""
    files, cmd = [], [*Q, "--format", "pfm", "-o", "out", "--report", "r.json", *args]
    for clip, value in (inputs or {}).items():
        a, at = value if isinstance(value, tuple) else (value, None)
        clip_files, spec = pfm_input(clip, a, f"@{at[0]},{at[1]}" if at else "")
        files += clip_files
        cmd += ["-i", f"{clip}={spec}"]
    p, _, d, _ = compare(directory, hosts, cmd, files)
    stems = sorted(f.name[:-4] for f in d.glob("out.*.pfm") if not f.name.endswith(".alpha.pfm"))
    return p, strict_json((d / "r.json").read_text()), {s: read_output(d, s) for s in stems}
