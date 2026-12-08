"""pytest configuration of the hostDemo tests (HostSupport/examples/tests).

They run hostDemo ($OFX_TEST_HOSTDEMO) and its drop-in, python -m ofxhost.hostdemo (the ofxhost package of this
checkout, with the ofxh module of PYTHONPATH or installed), on the sample plug-ins ($OFX_TEST_PLUGIN_PATH,
os.pathsep-separated), as subprocesses, and compare them: the same command lines must give the same files, reports,
messages and exit statuses. The suite imports neither ofxhost nor ofxh: what the hosts were built with is learned
from hostDemo's own output (the facts fixture), and test_build_facts.py checks that the Python host says the same.
Without hostDemo or the plug-ins the tests are skipped, or fail with OFXH_REQUIRE=1 (CI). ctest runs them
(py-hostdemo-cli for functional/test_hostdemo_cli.py, py-hostdemo-functional for the other functional tests,
py-hostdemo-regression; cmake/OpenFXTests.cmake sets the variables).

functional/ has the tests of hostDemo's command-line contract, which both hosts follow; regression/ the tests of past
bugs, each naming its issue or pull request. Fixtures: hosts (the two hosts and the plug-ins) and facts (what
hostDemo was built with); the helpers are in hostdemo_helpers.py, next to this file. Markers: opencl, metal and cuda
(the tests that need that API's device, which CI selects with -m).
"""

import os
import sys
from pathlib import Path

import pytest

sys.path.insert(0, str(Path(__file__).resolve().parent))  # (hostdemo_helpers)

from hostdemo_helpers import Facts, Hosts, learn_facts, skip_or_fail  # noqa: E402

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
    plugins = tuple(Path(d) for d in os.environ.get("OFX_TEST_PLUGIN_PATH", "").split(os.pathsep)
                    if d and any(Path(d).glob("*.ofx.bundle")))
    if not plugins:
        skip_or_fail("no sample plug-in bundles: set OFX_TEST_PLUGIN_PATH to <build>/Plugins")
    return Hosts(Path(hostdemo), plugins)


@pytest.fixture(scope="session")
def facts(hosts, tmp_path_factory) -> Facts:
    """What hostDemo was built with, from its own output (hostdemo_helpers.learn_facts()); test_build_facts.py
    checks that the Python host was built with the same."""
    return learn_facts(hosts.commands()[0][1], hosts.env(), tmp_path_factory.mktemp("facts"))
