"""Helpers of the three host test suites: not a test module.

The hostDemo suite (this directory, through hostdemo_helpers), the ofxhost suite (HostSupport/examples/python/tests,
through ofxhost_helpers) and the ofxh suite (HostSupport/python/tests, through ofxh_helpers) import it: each of those
helper modules puts this directory on sys.path, and re-exports these names: the OFXH_REQUIRE rule (skip_or_fail())
and the OFX_TEST_CHILD_WRAPPER hook (child_cmd()) of this checkout's ofxhost.testing, the JSON comparisons, the random
test image, the lists of hostDemo's host descriptor, the log lines of the -s params, and the check of the --report
render times and GPU phases. It doesn't import ofxh, and of ofxhost only ofxhost.testing (pure Python), at import time.
"""

import json
import sys
from pathlib import Path

import numpy as np

# this checkout's ofxhost package (not an installed one), for its test helpers
_PYDIR = str(Path(__file__).resolve().parents[1] / "python")
if _PYDIR not in sys.path:
    sys.path.insert(0, _PYDIR)
from ofxhost.testing import child_cmd, skip_or_fail  # noqa: E402,F401  (re-exported)

# the lists of hostDemo's host descriptor: the hostDemo suite checks hostDemo's source against them, and the Python
# hosts' suites check their hosts' descriptors against them
HOST_DESCRIPTOR = json.loads((Path(__file__).resolve().parent / "host_descriptor.json").read_text())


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


RENDER_PHASES = ("upload", "render", "readback")  # the keys of a --report render item's "phases"


def _seconds(x) -> bool:
    """x is a time in seconds: a number >= 0 (hostDemo writes an int 0 as 0)."""
    return isinstance(x, (int, float)) and not isinstance(x, bool) and x >= 0


def without_render_time(render: dict) -> dict:
    """A --report render item, its render time (seconds) and, for a frame rendered on a GPU, its phases set to None
    for a comparison: the time must be there, a number >= 0; the phases, when there are any, a dict of RENDER_PHASES,
    each a number >= 0, render and readback within seconds. (Not upload, nor their sum: the uploads are summed over
    the copies, so with inputs fetched on several threads at once they can add up to more than the wall-clock time.
    1e-6 s: the rounding of nested intervals on one monotonic clock, steady_clock and time.perf_counter.)"""
    s = render.get("seconds")
    assert _seconds(s), f"render time: {render}"
    if "phases" not in render:
        return dict(render, seconds=None)
    p = render["phases"]
    assert isinstance(p, dict) and tuple(sorted(p)) == tuple(sorted(RENDER_PHASES)), f"render phases: {render}"
    assert all(_seconds(v) for v in p.values()), f"render phases: {render}"
    assert p["render"] <= s + 1e-6 and p["readback"] <= s + 1e-6, f"render phases: {render}"
    return dict(render, seconds=None, phases=None)


def without_render_times(report: dict) -> dict:
    """A copy of a whole --report, each renders[i].render passed through without_render_time(); its render items,
    when there are any, are copies too, so a caller may change them."""
    r = dict(report)
    if r.get("renders"):
        r["renders"] = [dict(x, render=without_render_time(x["render"])) if x.get("render") else dict(x)
                        for x in r["renders"]]
    return r


def strict_json(text):
    """JSON text without NaN or Infinity (the hosts write them as null): ValueError if there is one."""
    def refuse(c):
        raise ValueError(f"non-finite JSON number {c}")
    return json.loads(text, parse_constant=refuse)


def random_rgba(h=24, w=32, seed=0):
    """A float RGBA array of uniform random values (top row first)."""
    return np.random.default_rng(seed).random((h, w, 4), dtype=np.float32)


def host_descriptor() -> dict:
    """HOST_DESCRIPTOR as the OFX names that a Python host's descriptor must give: {property: the values}.

    For the Python hosts' suites only: it imports ofxhost (its constants).
    """
    from ofxhost import constants as k
    return {getattr(k, p): tuple(getattr(k, v) for v in values)
            for p, values in HOST_DESCRIPTOR.items() if p != "comment"}


def set_lines(stderr: str) -> list[str]:
    """The lines of a run's stderr that log its -s params, without --quiet (hostDemo's setParamFromString: "Set
    parameter ...", "Set a key of parameter ...", "Set curve ...", "Pressed button ...")."""
    return [x for x in stderr.splitlines() if x.startswith(("Set ", "Pressed button "))]
