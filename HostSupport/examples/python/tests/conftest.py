"""pytest configuration of the ofxhost tests (HostSupport/examples/python/tests).

functional/ has the tests of ofxhost's contracts (its API, in this process and isolated, the hostDemo command line
of python -m ofxhost.hostdemo, its batch mode, the sample host); regression/ the tests of past bugs, each naming its
issue or PR. The helpers that both use are in ofxhost_helpers.py, next to this file. Fixtures: sample_plugins (the
Support/Plugins sample bundles: skipped if they aren't built, failed with OFXH_REQUIRE=1), tmp_cwd, ofxh_dir and
env (the batch commands'), and ofxhost.testing's markers. The suite doesn't run hostDemo:
HostSupport/examples/tests compares hostDemo with python -m ofxhost.hostdemo.

The suite runs on the ofxhost package of this checkout, and on the ofxh module of PYTHONPATH (or installed), else of
this checkout's only CMake build tree that has one, or the one that holds $OFX_TEST_PLUGIN_PATH (_find_ofxh()).
"""

import os
import sys
from pathlib import Path

import pytest

# no configuration file of the ofxhost command line (a developer's user file) in the tests, also when they aren't run
# by ctest (which sets it too); the tests of the file set their own
os.environ["OFXHOST_CONFIG"] = "none"

# OFX_TEST_CHILD_WRAPPER (#472, README.md): natron-lldb.sh passes the children's stdin, stdout and stderr through
if os.environ.get("OFX_TEST_CHILD_WRAPPER"):
    os.environ.setdefault("NATRON_LLDB_PASSTHROUGH", "1")

_REPO_ROOT = Path(__file__).resolve().parents[4]  # (this file is HostSupport/examples/python/tests/conftest.py)


def _within(path: Path, root: Path) -> bool:
    try:
        path.relative_to(root)
        return True
    except ValueError:
        return False


def _find_ofxh() -> None:
    """Put the ofxh module of a CMake build tree of this checkout (build*/HostSupport/python, built with
    -DOFX_PYTHON_BINDINGS=ON) on sys.path if it isn't importable: the one that holds the $OFX_TEST_PLUGIN_PATH
    directories, so that the module and the plug-ins come from the same configuration, else the only one there is.
    Several and none holding the plug-ins: none (the tests that need ofxh skip, or fail with OFXH_REQUIRE=1)."""
    try:
        import ofxh  # noqa: F401
        return
    except ImportError:
        pass
    trees = [d.resolve() for d in sorted(_REPO_ROOT.glob("build*/HostSupport/python"))
             if any(d.glob("ofxh*.so")) or any(d.glob("ofxh*.pyd"))]
    plugins = [Path(p).resolve() for p in os.environ.get("OFX_TEST_PLUGIN_PATH", "").split(os.pathsep) if p]
    matching = [d for d in trees if any(_within(p, d.parents[1]) for p in plugins)]
    if matching or len(trees) == 1:
        sys.path.insert(0, str((matching or trees)[0]))


def sample_plugin_dirs() -> list[Path]:
    """The directories of the Support/Plugins samples: $OFX_TEST_PLUGIN_PATH (os.pathsep-separated), else the
    Makefile build (make -C Support/Plugins CONFIG=release), else the CMake build trees' (build*/Plugins). They may
    hold no bundle yet."""
    env = os.environ.get("OFX_TEST_PLUGIN_PATH")
    if env:
        return [Path(d) for d in env.split(os.pathsep) if d]
    return sorted((_REPO_ROOT / "Support" / "Plugins").glob("*/*-release")) or sorted(_REPO_ROOT.glob("build*/Plugins"))


# the ofxhost package of this checkout (not an installed one), the shared helpers (ofxhost_helpers), and ofxh
sys.path.insert(0, str(Path(__file__).resolve().parents[1]))
sys.path.insert(0, str(Path(__file__).resolve().parent))
_find_ofxh()

from ofxhost.testing import _skip_or_fail, pytest_configure, require_ofxh  # noqa: E402,F401
from ofxhost_helpers import HOOK, PYDIR  # noqa: E402


@pytest.fixture(scope="session")
def sample_plugins():
    """The Support/Plugins sample bundles (sample_plugin_dirs()); skips the test if none is built,
    or fails with OFXH_REQUIRE=1 (CI), as Support/Plugins/tests' bundles fixture."""
    dirs = [p for p in sample_plugin_dirs() if any(p.glob("*.ofx.bundle"))]
    if not dirs:
        _skip_or_fail("Support/Plugins samples not built (make -C Support/Plugins CONFIG=release)")
    return dirs


@pytest.fixture
def tmp_cwd(tmp_path, monkeypatch):
    """Runs the test in a temporary directory, and shuts the ofxh host down after it.

    The plug-in scan makes PropTester write ofxPluginLog.txt in the current directory, and the
    in-process tests' modules use the ofxh host.
    """
    monkeypatch.chdir(tmp_path)
    yield tmp_path
    import ofxh
    from ofxhost import inprocess
    inprocess.shutdown()
    ofxh.shutdown()


@pytest.fixture(scope="module")
def ofxh_dir(sample_plugins):
    """The directory of the ofxh module (it must be importable)."""
    require_ofxh()
    import ofxh
    return Path(ofxh.__file__).resolve().parent


@pytest.fixture(scope="module")
def env(sample_plugins, ofxh_dir):
    """The environment of the batch commands: the sample plug-ins, ofxhost and ofxh on PYTHONPATH, no test hook,
    no kept host and no capture setting inherited."""
    e = dict(os.environ)
    e["OFX_PLUGIN_PATH"] = os.pathsep.join(str(p) for p in sample_plugins)
    e["PYTHONPATH"] = os.pathsep.join([str(PYDIR), str(ofxh_dir)])
    for k in ("OFX_HOSTDEMO_KEEP_LOADED", HOOK, "OFXHOST_CAPTURE"):
        e.pop(k, None)
    return e
