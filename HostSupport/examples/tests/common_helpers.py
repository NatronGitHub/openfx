"""Helpers of the three host test suites: not a test module.

The hostDemo suite (this directory, through hostdemo_helpers), the ofxhost suite (HostSupport/examples/python/tests,
through ofxhost_helpers) and the ofxh suite (HostSupport/python/tests, through ofxh_helpers) import it: each of those
helper modules puts this directory on sys.path, and re-exports these names. It imports neither ofxhost nor ofxh at
import time (the hostDemo suite imports neither): the JSON comparisons, the random test image, and the lists of
hostDemo's host descriptor.
"""

import json
from pathlib import Path

import numpy as np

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
