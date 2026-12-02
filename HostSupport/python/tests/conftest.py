"""pytest configuration of the ofxh tests (HostSupport/python/tests).

The ofxh module must be importable: set PYTHONPATH to the directory of the built module
(<build>/HostSupport/python); without it, the tests are skipped, unless OFXH_REQUIRE=1 (CI),
which makes them fail. The sample plug-ins and hostDemo
(to compare with) come from the same build directory as the module: <build>/Plugins and
<build>/HostSupport/examples/hostDemo, unless $OFX_TEST_PLUGIN_PATH or $OFX_TEST_HOSTDEMO are set.
The tests don't read OFX_PLUGIN_PATH (ofxh.init(..., use_env_path=False)), and hostDemo gets the
same plug-in directory, so that both load the same binaries.

functional/ has the tests of the module's API and of its contracts (the OFX specification, hostDemo's behaviour);
regression/ the tests of past bugs, each naming its issue or pull request. Both use these fixtures, and the helpers of
ofxh_helpers.py. No __init__.py: the test modules' basenames are unique in this directory.
"""

import os
import sys
from pathlib import Path

import pytest

# (pytest puts this directory on sys.path: the shared helpers; they put the ofxhost package on it)
from ofxh_helpers import ofxh
from ofxhost.testing import _skip_or_fail, pytest_configure  # noqa: F401  (the markers: opencl, metal, cuda)

# OFX_TEST_CHILD_WRAPPER (#472, README.md): natron-lldb.sh passes the children's stdin, stdout and stderr through
if os.environ.get("OFX_TEST_CHILD_WRAPPER"):
    os.environ.setdefault("NATRON_LLDB_PASSTHROUGH", "1")


def _build_dir():
    if ofxh is None:
        _skip_or_fail("the ofxh module is not built or not on PYTHONPATH (-DOFX_PYTHON_BINDINGS=ON)")
    # <build>/HostSupport/python/ofxh.*.so, possibly in a configuration directory
    here = Path(ofxh.__file__).resolve().parent
    for d in (here, *here.parents):
        if (d / "CMakeCache.txt").is_file():
            return d
    return here.parents[1]


@pytest.fixture(scope="session")
def plugin_dir():
    """The directory of the sample bundles of the module's build (with the Support/Plugins Invert)."""
    env = os.environ.get("OFX_TEST_PLUGIN_PATH")
    cands = [Path(d) for d in env.split(os.pathsep) if d] if env else [_build_dir() / "Plugins"]
    for d in cands:
        if (d / "example-Invert-support.ofx.bundle").is_dir():
            return str(d)
    _skip_or_fail("the sample plug-ins are not built (cmake -DBUILD_EXAMPLE_PLUGINS=ON), or set OFX_TEST_PLUGIN_PATH")


@pytest.fixture(scope="session")
def hostdemo():
    """hostDemo ($OFX_TEST_HOSTDEMO, else the module's build's), for the tests that compare with it: skips the test
    without it, or fails it with OFXH_REQUIRE=1."""
    env = os.environ.get("OFX_TEST_HOSTDEMO")
    if env:
        if os.path.isfile(env) and os.access(env, os.X_OK):
            return Path(env)
        _skip_or_fail(f"OFX_TEST_HOSTDEMO={env}: no such program")
    exe = "hostDemo.exe" if sys.platform == "win32" else "hostDemo"
    examples = _build_dir() / "HostSupport" / "examples"
    for p in [examples / exe, *sorted(examples.glob(f"*/{exe}"))]:
        if p.is_file() and os.access(p, os.X_OK):
            return p
    _skip_or_fail("hostDemo is not built in the module's build directory (cmake -DBUILD_EXAMPLE_HOSTS=ON)")


@pytest.fixture(autouse=True)
def _shutdown():
    """Each test starts and ends without a host."""
    if ofxh is not None:
        ofxh.shutdown()
    yield
    if ofxh is not None:
        ofxh.shutdown()
