"""Helpers of the hostDemo tests (HostSupport/examples/tests): not a test module (the fixtures are in conftest.py).

The suite runs hostDemo and its drop-in, python -m ofxhost.hostdemo, as subprocesses, and imports neither ofxhost
nor ofxh: what both hosts can do is learned from their own output (learn_facts()). conftest.py puts this directory
on sys.path, so the test modules import it as hostdemo_helpers. It has the two hosts and their runs, the comparison
of two runs, the JSON comparisons, PFM files, and the lists of hostDemo's host descriptor.
"""

import dataclasses
import json
import os
import re
import subprocess
import sys
from pathlib import Path

import numpy as np
import pytest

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
# hostDemo's options of the plug-in repositories' scripts: no standard plug-in paths, no plug-in cache, no
# progress output
Q = ["--no-std-paths", "--no-cache", "--quiet"]
GPU_API_NAMES = ("opengl", "opencl", "metal", "cuda")
# the lists of hostDemo's host descriptor, which the Python hosts' tests read too (host_descriptor.json)
HOST_DESCRIPTOR = json.loads((Path(__file__).resolve().parent / "host_descriptor.json").read_text())


def skip_or_fail(why: str, var: str = "OFXH_REQUIRE") -> None:
    """Skip the test, or fail it if $var is 1: OFXH_REQUIRE in CI (a missing build fails the tests), or
    OFXH_REQUIRE_CUDA for a CUDA device (CI has none), OFXH_REQUIRE_OPENGL for an OpenGL build."""
    if os.environ.get(var) == "1":
        pytest.fail(f"{why} ({var}=1)")
    pytest.skip(why)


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


def child_cmd(cmd: list[str]) -> list[str]:
    """cmd prefixed with $OFX_TEST_CHILD_WRAPPER if it is set: a local hook (CI leaves it unset), e.g. a debugger
    wrapper; it must pass the stdin, stdout, stderr and exit status through (README.md, #472). As
    ofxhost.testing._child_cmd(), which this suite doesn't import."""
    wrapper = os.environ.get("OFX_TEST_CHILD_WRAPPER")
    return [wrapper, *cmd] if wrapper else list(cmd)


def run(cmd, cwd, env, timeout=300, wrap=True):
    """The CompletedProcess of cmd (with wrap, child_cmd(cmd)), without what Support's debug builds print on stdout
    (which differs between runs); a run killed by a signal fails the test."""
    p = subprocess.run(child_cmd(cmd) if wrap else cmd, cwd=cwd, env=env, capture_output=True, text=True,
                       errors="replace", timeout=timeout, stdin=subprocess.DEVNULL)
    assert p.returncode >= 0, f"{cmd}: killed by signal {-p.returncode}\n{p.stderr}"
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
    means (rounded: summation order)."""
    r = dict(report)
    r["host"] = dict(r["host"], name=None)
    if r.get("plugin", {}).get("filePath"):
        r["plugin"] = dict(r["plugin"], filePath=os.path.realpath(r["plugin"]["filePath"]))
    renders = []
    for x in r.get("renders") or []:
        x = dict(x)
        if x.get("output"):
            x["output"] = dict(x["output"], mean=[None if v is None else round(v, 9) for v in x["output"]["mean"]])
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
    return s, i, sd, idir


def errors(p) -> list:
    """The Error lines of a run's stderr."""
    return [x for x in p.stderr.splitlines() if x.startswith("Error")]


# --- what the hosts were built with -----------------------------------------------------------------

@dataclasses.dataclass(frozen=True)
class Facts:
    """What a host was built with, as it says itself (learn_facts()).

    views: the number of views it renders per frame (2 with the Nuke or Vegas extension, else 1). gpu: the GPU APIs
    it was built with (opengl, opencl, metal, cuda). nuke: it has the Nuke extension (--multiplane).
    """

    views: int
    gpu: frozenset
    nuke: bool

    def stems(self, prefix: str, t: int = 0) -> list:
        """The output file names of frame t (an integer) without their extension, one per view: x.0, or x.0l and
        x.0r."""
        return [f"{prefix}.{t}{v}" for v in (("l", "r") if self.views == 2 else ("",))]


def learn_facts(cmd, env, directory: Path) -> Facts:
    """What the host of command cmd was built with, from its own output, in directory: the views of its report's
    renders, the GPU APIs that --gpu=API doesn't refuse with "... was built without OFX_HOSTSUPPORT_<API>" (hostDemo
    says "hostDemo was built without", the Python host "ofxh was built without"), and the Nuke extension unless
    --multiplane is refused ("--multiplane needs a hostDemo built with OFX_EXTENSIONS_NUKE", from both). Each probe
    must succeed or fail with that message (an assertion error otherwise: a probe that fails for another reason
    says nothing about the build)."""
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
    return Facts(views, gpu, nuke)


# --- JSON -----------------------------------------------------------------------------------------

def same_json(a, b):
    """Equal JSON values: the same keys, ints and floats compared as numbers (1 == 1.0), None for NaN."""
    if isinstance(a, dict) and isinstance(b, dict):
        assert a.keys() == b.keys(), (sorted(a), sorted(b))
        for key in a:
            same_json(a[key], b[key])
    elif isinstance(a, (list, tuple)) and isinstance(b, (list, tuple)):
        assert len(a) == len(b), (a, b)
        for x, y in zip(a, b):
            same_json(x, y)
    elif isinstance(a, bool) or isinstance(b, bool):
        assert a is b, (a, b)
    else:
        assert a == b, (a, b)


def strict_json(text):
    """JSON text without NaN or Infinity (the hosts write them as null): ValueError if there is one."""
    def refuse(c):
        raise ValueError(f"non-finite JSON number {c}")
    return json.loads(text, parse_constant=refuse)


# --- PFM files ----------------------------------------------------------------------------------------

def random_rgba(h=24, w=32, seed=0):
    """A float RGBA array of uniform random values (top row first)."""
    return np.random.default_rng(seed).random((h, w, 4), dtype=np.float32)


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


# --- a hostDemo render with array inputs -------------------------------------------------------------------

def hostdemo_render(directory: Path, hosts, args, inputs=None):
    """Run hostDemo with args, --format pfm -o out --report r.json, in directory (made if needed), and inputs: clip -> a
    top-down array, or (array, (x1, y1)): its position in pixels (written by pfm_input()). Returns the
    CompletedProcess, the report and the output images, {file name stem: top-down array (RGBA: alpha merged)}."""
    directory.mkdir(parents=True, exist_ok=True)
    cmd = [str(hosts.hostdemo), *Q, "--format", "pfm", "-o", "out", "--report", "r.json", *args]
    for clip, value in (inputs or {}).items():
        a, at = value if isinstance(value, tuple) else (value, None)
        files, spec = pfm_input(clip, a, f"@{at[0]},{at[1]}" if at else "")
        for name, data in files:
            (directory / name).write_bytes(data)
        cmd += ["-i", f"{clip}={spec}"]
    p = run(cmd, directory, hosts.env())
    report = strict_json((directory / "r.json").read_text())
    stems = sorted(f.name[:-4] for f in directory.glob("out.*.pfm") if not f.name.endswith(".alpha.pfm"))
    return p, report, {s: read_output(directory, s) for s in stems}
