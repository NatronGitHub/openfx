"""Regression (Natron#2863): a plug-in binary reached through two paths is scanned once.

HostSupport identified a binary by its path. The same directory given twice on the plug-in path under two
spellings (on macOS, Natron adds its bundled directory from its resolved path, /private/tmp/..., next to
OFX_PLUGIN_PATH's /tmp/...) gave two binaries for one library, which the system loader maps once. Each
plug-in was loaded and described twice through the same OfxPlugin structure, and unloaded twice at exit;
the Support library deletes its OfxPlugin in kOfxActionUnload, so the second unload crashed Natron at exit. Here
the directory is given as itself and as "<dir>/.", which works on every platform: before the fix, the Python host
listed every plug-in of the directory twice."""

import ast
import os
import subprocess
import sys
import tempfile

import pytest

ofxh = pytest.importorskip("ofxh")
from ofxh_helpers import child_cmd  # noqa: E402

INVERT = "net.sf.openfx.invertPlugin"  # a Support library plug-in: deletes its OfxPlugin on unload

_SCRIPT = r"""
import sys
import ofxh
dirs = sys.argv[1:]
ofxh.init(ofxh.Host(), dirs, use_env_path=False)
ids = [p.id for p in ofxh.plugins()]
inst = ofxh.create_instance(ofxh.get_plugin("%s"), "filter", ofxh.ImageEffectInstance())
assert inst is not None
inst.close()
ofxh.shutdown()  # unloads the binaries: crashed on the second unload before the fix
print(repr(ids))
"""


def _plugin_ids(dirs):
    env = dict(os.environ, PYTHONPATH=os.pathsep.join(
        p for p in (os.path.dirname(ofxh.__file__), os.environ.get("PYTHONPATH", "")) if p))
    # (the script on stdin, not -c: a wrapper may not take an argument with newlines, #472)
    r = subprocess.run(child_cmd([sys.executable, "-", *dirs]), input=_SCRIPT % INVERT, env=env,
                       capture_output=True, text=True, timeout=120, check=False)
    assert r.returncode == 0, r.stderr
    return ast.literal_eval(r.stdout.strip().splitlines()[-1])


def test_directory_given_twice(plugin_dir):
    """The directory and "<dir>/." give the plug-ins of the directory alone, each once, and the process
    loads, unloads and exits cleanly."""
    once = _plugin_ids([plugin_dir])
    twice = _plugin_ids([plugin_dir, os.path.join(plugin_dir, ".")])
    assert INVERT in once
    assert sorted(twice) == sorted(once), (twice, once)
    assert len(twice) == len(set(twice)), twice


def test_directory_and_symlink(plugin_dir):
    """The directory and a symbolic link to it give the plug-ins of the directory alone, each once."""
    once = _plugin_ids([plugin_dir])
    with tempfile.TemporaryDirectory() as tmp:
        link = os.path.join(tmp, "link")
        try:
            os.symlink(plugin_dir, link, target_is_directory=True)
        except OSError as e:  # (on Windows, without the privilege or Developer Mode)
            pytest.skip(f"no symbolic link: {e}")
        twice = _plugin_ids([plugin_dir, link])
    assert sorted(twice) == sorted(once), (twice, once)
    assert len(twice) == len(set(twice)), twice
