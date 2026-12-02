"""pytest fixtures for the plug-in tests: where ofxhost and the plug-in bundles are.

This is the file to adapt when copying the tests to a plug-in repo: set OPENFX (the openfx
checkout, usually a submodule) and BUNDLE_DIRS (the directories holding your .ofx.bundle
directories). The tests are skipped if the bundles or the ofxh module aren't built, or fail
with OFXH_REQUIRE=1 (CI).

The render and describe fixtures render with ofxhost, in-process on the HostSupport Python bindings (the ofxh
module: PYTHONPATH=<openfx build>/HostSupport/python, or pip install ./HostSupport/python).
"""

import functools
import os
import sys
from pathlib import Path

import pytest

# --- adapt these to your repo ----------------------------------------------------------------
REPO = Path(__file__).resolve().parents[3]  # the repo root (these tests are in Support/Plugins/tests)
OPENFX = REPO  # the openfx checkout; in a plug-in repo: REPO / "openfx"
# the directories that contain the .ofx.bundle directories: $OFX_TEST_PLUGIN_PATH, else the Make
# build (make -C Support/Plugins CONFIG=release), else a CMake build tree (build*/Plugins)
BUNDLE_DIRS = ([Path(d) for d in os.environ["OFX_TEST_PLUGIN_PATH"].split(os.pathsep) if d]
               if os.environ.get("OFX_TEST_PLUGIN_PATH") else
               sorted(REPO.glob("Support/Plugins/*/*-release")) or sorted(REPO.glob("build*/Plugins")))
# ---------------------------------------------------------------------------------------------

# this checkout's ofxhost package, first (not an installed ofxhost wheel)
sys.path.insert(0, str(OPENFX / "HostSupport" / "examples" / "python"))

import ofxhost  # noqa: E402
from ofxhost.testing import pytest_configure, require_ofxh  # noqa: E402,F401  (the markers)

# OFX_TEST_CHILD_WRAPPER (#472, README.md): natron-lldb.sh passes the children's stdin, stdout and stderr through
if os.environ.get("OFX_TEST_CHILD_WRAPPER"):
    os.environ.setdefault("NATRON_LLDB_PASSTHROUGH", "1")


@pytest.fixture(scope="session")
def bundles():
    """The plug-in directories (OFX_PLUGIN_PATH); skips the test if no bundle or no ofxh module is built (fails
    with OFXH_REQUIRE=1)."""
    require_ofxh()
    dirs = [d for d in BUNDLE_DIRS if any(d.glob("*.ofx.bundle"))]
    if not dirs:
        why = (f"no .ofx.bundle in {REPO}/Support/Plugins/*/*-release or {REPO}/build*/Plugins: "
               "build them with make -C Support/Plugins CONFIG=release, or CMake, or set OFX_TEST_PLUGIN_PATH")
        if os.environ.get("OFXH_REQUIRE") == "1":  # (CI: a missing build fails the tests)
            pytest.fail(why + " (OFXH_REQUIRE=1)")
        pytest.skip(why)
    return dirs


@pytest.fixture(scope="session")
def render(bundles):
    """ofxhost.render with our bundles: render(plugin_id, inputs=..., params=...)."""
    # for plug-ins that may crash or hang, a worker process per render (a crash or a hang fails that test only):
    # return functools.partial(ofxhost.render, bundles, isolate=True, timeout=120)
    return functools.partial(ofxhost.render, bundles)


@pytest.fixture(scope="session")
def describe(bundles):
    """ofxhost.describe with our bundles: describe(plugin_id)."""
    return functools.partial(ofxhost.describe, bundles)
