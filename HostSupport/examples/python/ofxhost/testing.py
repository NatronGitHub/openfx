"""pytest helpers for ofxhost: assert_close(), require_ofxh(), the views of a render, and the GPU markers.

    from ofxhost.testing import assert_close, pytest_configure, require_ofxh   # in conftest.py

    def test_invert():
        require_ofxh()              # skipped without the ofxh module (failed with OFXH_REQUIRE=1, CI)
        r = ofxhost.render(bundles, "net.sf.openfx.invertPlugin", inputs={"Source": src})
        for out in r.outputs.values():     # keys: frames, or (frame, view) with Nuke or Vegas
            assert_close(out[..., :3], 1 - src, atol=1e-6)

The markers (opencl, metal, cuda) come with pytest_plugins = ["ofxhost.testing"] in the top-level conftest.py, or
the import above in any conftest.py (one with its own pytest_configure calls ofxhost.testing.pytest_configure()).
"""

from __future__ import annotations

import ctypes
import os
import re
from collections.abc import Sequence
from typing import NamedTuple

import numpy as np

from . import _output_key, _time_name

__all__ = ["assert_close", "suite_function", "require_ofxh", "pytest_configure", "Views", "views",
           "without_support_debug"]


def assert_close(actual, expected, atol: float = 0.0, rtol: float = 0.0, *,
                 equal_nan: bool = True, max_report: int = 5, msg: str = "") -> None:
    """Assert |actual - expected| <= atol + rtol * |expected| elementwise.

    NaN matches NaN if equal_nan (a NaN on one side only always fails). expected may be a
    scalar or broadcastable to actual's shape. On failure, the message gives the number
    of mismatching values, the largest difference and where it is, and the first few
    mismatches as (index): actual vs expected.
    """
    a = np.asarray(actual, dtype=np.float64)
    b = np.asarray(expected, dtype=np.float64)
    try:
        b = np.broadcast_to(b, a.shape)
    except ValueError:
        raise AssertionError(f"{msg + ': ' if msg else ''}shape mismatch: actual "
                             f"{a.shape}, expected {np.shape(expected)}") from None
    nan_a, nan_b = np.isnan(a), np.isnan(b)
    with np.errstate(invalid="ignore"):
        diff = np.abs(a - b)
        ok = diff <= atol + rtol * np.abs(b)
    ok |= (nan_a & nan_b) if equal_nan else False
    ok &= ~(nan_a ^ nan_b)
    if ok.all():
        return
    bad = np.argwhere(~ok)
    finite = np.where(np.isfinite(diff), diff, -1.0)
    worst = np.unravel_index(int(np.argmax(finite)), a.shape) if a.size else ()
    lines = [f"{msg + ': ' if msg else ''}{len(bad)} of {a.size} values differ "
             f"(atol={atol}, rtol={rtol}), shape {a.shape}"]
    if finite.max(initial=-1.0) >= 0:
        lines.append(f"max |difference| = {diff[worst]:.9g} at {tuple(int(i) for i in worst)}"
                     f": {a[worst]:.9g} vs {b[worst]:.9g}")
    if (nan_a ^ nan_b).any():
        lines.append(f"NaN in actual only: {int((nan_a & ~nan_b).sum())}, "
                     f"in expected only: {int((nan_b & ~nan_a).sum())}")
    for idx in bad[:max_report]:
        i = tuple(int(x) for x in idx)
        lines.append(f"  {i}: {a[i]:.9g} vs {b[i]:.9g}")
    if len(bad) > max_report:
        lines.append(f"  ... and {len(bad) - max_report} more")
    raise AssertionError("\n".join(lines))


def suite_function(name: str, version: int, index: int, prototype):
    """Function index of the host's suite (ofxh.fetch_suite(name, version)), as a ctypes prototype: to
    call it as a plug-in does."""
    import ofxh  # (not at the top: ofxhost.testing doesn't need ofxh)

    suite = ofxh.fetch_suite(name, version)
    assert suite, f"no suite {name} {version}"
    return prototype(ctypes.c_void_p.from_address(suite + index * ctypes.sizeof(ctypes.c_void_p)).value)


class Views(NamedTuple):
    """The views that ofxhost's host renders for each frame (see views())."""

    suffixes: tuple[str, ...]  # ("",) for one view, ("l", "r") for two (left and right)
    vegas: bool  # the Vegas extension: the "default" input is red in view 0 and cyan in view 1, not grey

    @property
    def count(self) -> int:
        return len(self.suffixes)

    def keys(self, t: float) -> list:
        """The keys of frame t in RenderResult.outputs, alpha and images, one per view: [t] or [(t, "l"), (t, "r")]."""
        return [_output_key(t, v) for v in self.suffixes]

    def stems(self, prefix: str, t: float) -> list[str]:
        """hostDemo's output file names of frame t without their extension, one per view: x.0, or x.0l and x.0r."""
        return [f"{prefix}.{_time_name(t)}{v}" for v in self.suffixes]


def views(ofx14: bool = False) -> Views:
    """The views of a render, from ofxh.build_config.

    With the Nuke or Vegas extension, ofxhost's host renders two views for each frame, but one with --ofx14 (the
    views are an extension). Skips the test if the ofxh module can't be imported (fails with OFXH_REQUIRE=1).
    """
    require_ofxh()
    import ofxh  # (not at the top: ofxhost.testing doesn't need ofxh)

    vegas = bool(ofxh.build_config.get("OFX_EXTENSIONS_VEGAS"))
    stereo = not ofx14 and (vegas or bool(ofxh.build_config.get("OFX_EXTENSIONS_NUKE")))
    return Views(("l", "r") if stereo else ("",), vegas)


# what the Support library's debug builds print on stdout: where a plug-in's log is (ofxsLog.cpp), and the call stack
# after "Throwing suite exception! ..." (ofxsCore.cpp: backtrace_symbols() lines). (The plug-in messages that hostDemo
# prints have no newline: the text may start in a line.)
_SUPPORT_DEBUG = re.compile(r'INFO: OFX Log is "[^\n]*", working directory is "[^\n]*"\n'
                            r'|(Throwing suite exception! [^\n]*\n)(?:(?:\d+ +[^\n]* 0x[0-9a-f]+ [^\n]*'
                            r'|[^\n]*\[0x[0-9a-f]+\])\n)+')


def without_support_debug(stdout: str) -> str:
    """A run's stdout without what differs between runs in the Support library's debug builds.

    That is the line where a plug-in's log is (it names the current directory, and a plug-in prints it once in each
    process: once for a kept host), and the call stack of a suite exception (its addresses and the host's frames;
    the "Throwing suite exception! ..." line stays). Release builds print neither.
    """
    return _SUPPORT_DEBUG.sub(r"\1", stdout)


def require_ofxh() -> None:
    """Skip a test, or a whole test module (at its top level), if the ofxh module can't be imported (ofxhost renders
    on it); fail it instead with OFXH_REQUIRE=1 (CI)."""
    try:
        from . import inprocess  # noqa: F401  (imports ofxh)
    except ImportError as e:
        import pytest  # (here, not at the top: the module imports without pytest, which the wheel doesn't need)
        if os.environ.get("OFXH_REQUIRE") == "1":
            pytest.fail(f"the ofxh module: {e} (OFXH_REQUIRE=1)", pytrace=False)
        pytest.skip(f"the ofxh module: {e}", allow_module_level=True)


# --- internal to openfx's own test suites (HostSupport/python/tests, HostSupport/examples/python/tests,
# Support/Plugins/tests): not API ---

def _child_cmd(cmd: Sequence[str]) -> list[str]:
    """cmd, a process that a test starts, prefixed with $OFX_TEST_CHILD_WRAPPER if it is set (#472).

    A local hook, which CI leaves unset: e.g. a debugger wrapper, so that a crash of the child gives a backtrace. The
    wrapper runs its arguments as a command, and must pass the stdin, stdout, stderr and exit status through. The
    batch workers of ofxhost._batch (isolate=True included) get it too. The suites' conftest.py set
    NATRON_LLDB_PASSTHROUGH=1 with it (natron-lldb.sh's pass-through mode).
    """
    wrapper = os.environ.get("OFX_TEST_CHILD_WRAPPER")
    return [wrapper, *cmd] if wrapper else list(cmd)


def _skip_or_fail(why: str, var: str = "OFXH_REQUIRE") -> None:
    """Skip the test, or fail it if $var is 1: OFXH_REQUIRE in CI (a missing build fails the tests), or
    OFXH_REQUIRE_CUDA for a CUDA device (CI has none)."""
    import pytest
    if os.environ.get(var) == "1":
        pytest.fail(f"{why} ({var}=1)")
    pytest.skip(why)


def pytest_configure(config):
    """Registers the opencl, metal and cuda markers (import it in conftest.py)."""
    config.addinivalue_line(
        "markers", "opencl: the test needs an OpenCL device and the sample plug-ins built with OpenCL "
        "(OFX_SUPPORTS_OPENCLRENDER); CI selects them (-m opencl) where it has both, and deselects them "
        "(-m 'not opencl') elsewhere")
    config.addinivalue_line(
        "markers", "metal: the test needs a Metal device (macOS) and the sample plug-ins built with Metal "
        "(GPUGain's OFX_EXAMPLE_GPUGAIN_METAL); CI selects them (-m metal) in the macOS job, and deselects them "
        "(-m 'not metal') elsewhere")
    config.addinivalue_line(
        "markers", "cuda: the test needs a CUDA device and the sample plug-ins built with CUDA "
        "(OFX_SUPPORTS_CUDARENDER); CI has neither, so it deselects them (-m 'not cuda')")
