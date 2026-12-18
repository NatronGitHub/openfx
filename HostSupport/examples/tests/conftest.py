"""pytest configuration of the hostDemo tests (HostSupport/examples/tests).

They run hostDemo ($OFX_TEST_HOSTDEMO) and its drop-in, python -m ofxhost.hostdemo (the ofxhost package of this
checkout, with the ofxh module of PYTHONPATH or installed), on the sample plug-ins ($OFX_TEST_PLUGIN_PATH,
os.pathsep-separated), as subprocesses, and compare them: the same command lines must give the same files, reports,
messages and exit statuses. The suite imports neither ofxh nor the hosts (only ofxhost.testing's test helpers): what the
hosts were built with is learned from hostDemo's own output (the facts fixture), and test_build_facts.py checks that the
Python host says the same.
Without hostDemo or the plug-ins the tests are skipped, or fail with OFXH_REQUIRE=1 (CI). ctest runs them
(py-hostdemo-cli for functional/test_hostdemo_cli.py, py-hostdemo-alone for the *_alone files below, which it also
registers without the ofxh module, py-hostdemo-functional and py-hostdemo-regression for the others;
cmake/OpenFXTests.cmake sets the variables).

functional/ has the tests of hostDemo's command-line contract, which both hosts follow; regression/ the tests of past
bugs, each naming its issue or pull request. The *_alone tests (functional/test_hostdemo_alone.py and
regression/test_hostdemo_alone_regressions.py) run hostDemo and cacheDemo only, with neither ofxh nor ofxhost: they
check hostDemo's own answers, and the Makefile builds run them too (.github/scripts/make-build-test.sh). Fixtures:
hosts (the two hosts and the plug-ins), facts (what hostDemo was built with), and for the *_alone tests views (the
views and the default pattern of hostDemo's renders) and plugin_ids (the plug-ins that cacheDemo loads); the helpers
are in hostdemo_helpers.py, next to this file. Markers: opencl, metal and cuda (the tests that need that API's
device, which CI selects with -m).
"""

import os
import sys
from pathlib import Path

import pytest

sys.path.insert(0, str(Path(__file__).resolve().parent))  # (hostdemo_helpers)

from hostdemo_helpers import (Facts, Hosts, Views, cachedemo, hostdemo_ok, learn_facts, pixel, read_ppm,  # noqa: E402
                              skip_or_fail, strict_json)

# OFX_TEST_CHILD_WRAPPER (#472, README.md): natron-lldb.sh passes the children's stdin, stdout and stderr through
if os.environ.get("OFX_TEST_CHILD_WRAPPER"):
    os.environ.setdefault("NATRON_LLDB_PASSTHROUGH", "1")


def pytest_configure(config):
    """The opencl, metal and cuda markers (as ofxhost.testing's, which the other suites use)."""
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


@pytest.fixture(scope="session")
def hosts() -> Hosts:
    """hostDemo ($OFX_TEST_HOSTDEMO) and the sample plug-ins' directories that hold bundles
    ($OFX_TEST_PLUGIN_PATH); skips the test without them, or fails with OFXH_REQUIRE=1."""
    hostdemo = os.environ.get("OFX_TEST_HOSTDEMO")
    if not hostdemo or not os.access(hostdemo, os.X_OK):
        skip_or_fail(f"no hostDemo binary: set OFX_TEST_HOSTDEMO (it is {hostdemo!r})")
    plugins = tuple(Path(d).resolve() for d in os.environ.get("OFX_TEST_PLUGIN_PATH", "").split(os.pathsep)
                    if d and any(Path(d).glob("*.ofx.bundle")))
    if not plugins:
        skip_or_fail("no sample plug-in bundles: set OFX_TEST_PLUGIN_PATH to <build>/Plugins")
    return Hosts(Path(hostdemo).resolve(), plugins)


@pytest.fixture(scope="session")
def facts(hosts, tmp_path_factory) -> Facts:
    """What hostDemo was built with, from its own output (hostdemo_helpers.learn_facts()); test_build_facts.py
    checks that the Python host was built with the same."""
    return learn_facts(hosts.commands()[0][1], hosts.env(), tmp_path_factory.mktemp("facts"))


@pytest.fixture(scope="session")
def views(hosts, tmp_path_factory) -> Views:
    """The views of each frame, read from what hostDemo renders (Invert of the default input pattern at t=1, white
    with black digits: at (0,0), 255 minus the pattern's colour): two with the Nuke or Vegas extension (files X.1l.ppm
    and X.1r.ppm), else one (X.1.ppm); the pattern is white, or with the Vegas extension red and cyan. Fails if
    hostDemo renders something else. test_hostdemo_alone.py's test_views checks the files and the report."""
    d = tmp_path_factory.mktemp("views")
    hostdemo_ok(hosts, d, "--frames", "1", "-o", "Views", "--report", "views.json")
    n = len(strict_json((d / "views.json").read_text())["renders"])
    sfx = ("l", "r") if n == 2 else ("",)
    corners = [pixel(read_ppm(d / f"Views.1{s}.ppm"), 0, 0) for s in sfx]
    if all(c == (0, 0, 0) for c in corners):
        return Views(sfx, ((1, 1, 1),) * len(sfx))
    if corners == [(0, 255, 255), (255, 0, 0)]:
        return Views(sfx, ((1, 0, 0), (0, 1, 1)))
    pytest.fail(f"Invert of the default pattern at t=1 is neither black nor the inverse of the Vegas red and cyan: "
                f"{corners}")


@pytest.fixture(scope="session")
def plugin_ids(hosts, tmp_path_factory) -> tuple:
    """The identifiers of the plug-ins that cacheDemo loads ("Plug-in:<id>" lines) from the test plug-in directories
    (hosts.plugins: its "Filepath:" line is in one of them), sorted, without duplicates. cacheDemo also scans the
    standard plug-in paths, which the tests' hostDemo runs (--no-std-paths) don't: the plug-ins installed on the
    machine are left out."""
    out = cachedemo(hosts, tmp_path_factory.mktemp("cachedemo"))
    ids, plugin = set(), None
    for line in out.splitlines():
        if line.startswith("Plug-in:"):
            plugin = line[len("Plug-in:"):]
        elif plugin is not None and line.strip().startswith("Filepath:"):
            # "Filepath: <binary>(<index in the binary>)", under the OFX_PLUGIN_PATH directories of hosts.env(), which
            # are hosts.plugins (resolved already): the path isn't resolved, so a symbolic link to a bundle stays in
            path = Path(line.strip()[len("Filepath:"):].strip().rpartition("(")[0])
            if any(d in path.parents for d in hosts.plugins):
                ids.add(plugin)
            plugin = None
    return tuple(sorted(ids))
