"""ofxh.set_log_hook() (#427): HostSupport's own messages (OFX::Host::setLogHook()) go to a Python function, called
on the main thread with the GIL, in order, whatever thread logged them; an exception of the hook goes to
sys.unraisablehook; the hook is reset at exit. The message logged is the warning of can_render_on_cpu() for a "needed"
plug-in whose own kOfxImageEffectPropCPURenderSupported is "true" (test_gpu_apis.py), which HostSupport gives once per
process: each case runs in a Python process of its own. The plug-in scan logs too (the sample plug-ins that need a
host with OpenGL fail their describe action), on the main thread without the GIL."""

import ast
import os
import subprocess
import sys

import pytest

ofxh = pytest.importorskip("ofxh")
from ofxh_helpers import _child_cmd  # noqa: E402

INVERT = "net.sf.openfx.invertPlugin"
GPUGAIN = "com.OpenFXSample.GPUGain"

# argv[1]: the plug-in directory; argv[2]: "collect" (the hook records the messages), "raise" (it raises) or "swap"
# (on Invert's warning, it makes GPUGain log the same warning, then replaces itself with hook2)
_SCRIPT = """
import sys
import threading
from ofxhost import minimal as minimal_host
import ofxh

plugin_dir, mode = sys.argv[1:]
got, got2, unraisable = [], [], []


def hook(level, message):
    got.append((level, message, threading.current_thread() is threading.main_thread()))
    if mode == "raise":
        raise ValueError("the hook failed")
    if mode == "swap" and %r in message:
        with ofxh.create_instance(ofxh.get_plugin(%r), "filter", minimal_host.Instance({})) as other:
            warn(other)  # (logged now, delivered after this message)
        ofxh.set_log_hook(hook2)


def hook2(level, message):
    got2.append((level, message, threading.current_thread() is threading.main_thread()))


def warn(inst):
    # HostSupport's warning (once per plug-in): "needed", and the plug-in's own CPU "true"
    inst.props["OfxImageEffectPropOpenGLRenderSupported"] = ["needed"]
    inst.props.set_as_plugin("OfxImageEffectPropCPURenderSupported", ["true"])
    assert inst.can_render_on_cpu()


sys.unraisablehook = lambda u: unraisable.append(str(u.exc_value))
ofxh.set_log_hook(hook)
ofxh.init(minimal_host.Host(), [plugin_dir], use_env_path=False)
inst = ofxh.create_instance(ofxh.get_plugin(%r), "filter", minimal_host.Instance({}))
# logged on another thread (with the GIL); then again on this one, where HostSupport doesn't log it twice
t = threading.Thread(target=warn, args=(inst,))
t.start()
t.join()
assert inst.can_render_on_cpu()
inst.close()
# the messages logged until now go to the previous hook: None (stderr again), or the same hook (kept until the exit)
ofxh.set_log_hook(hook if mode == "raise" else None)
print(repr((got, got2, unraisable)))
"""


def _run(plugin_dir, mode):
    """Run _SCRIPT; returns (got, got2, unraisable, stderr)."""
    from ofxhost import minimal as minimal_host  # (conftest.py puts ofxhost on sys.path)

    env = dict(os.environ)
    examples = os.path.dirname(os.path.dirname(minimal_host.__file__))  # (the ofxhost package's directory)
    paths = [os.path.dirname(ofxh.__file__), examples, env.get("PYTHONPATH", "")]
    env["PYTHONPATH"] = os.pathsep.join(p for p in paths if p)
    script = _SCRIPT % (INVERT, GPUGAIN, INVERT)
    # (the script on stdin, not -c: a wrapper may not take an argument with newlines, lldb doesn't, #472)
    r = subprocess.run(_child_cmd([sys.executable, "-", plugin_dir, mode]), input=script, env=env,
                       capture_output=True, text=True, timeout=120, check=False)
    assert r.returncode == 0, r.stderr
    got, got2, unraisable = ast.literal_eval(r.stdout.strip().splitlines()[-1])
    return got, got2, unraisable, r.stderr


def test_messages_go_to_the_hook(plugin_dir):
    """The warning, logged on a Python thread other than the main one, reaches the hook once, as ("warning", the
    line), after the scan's messages; all on the main thread, none on stderr; set_log_hook(None) delivers them before
    it returns."""
    got, _, unraisable, stderr = _run(plugin_dir, "collect")
    warnings = [g for g in got if INVERT in g[1]]
    assert len(warnings) == 1 and not unraisable, got
    level, message, _ = warnings[0]
    assert level == "warning" and message.startswith(f"OFX: warning: {INVERT} "), got
    assert 'kOfxImageEffectPropOpenGLRenderSupported is "needed"' in message, message
    assert all(on_main_thread for _, _, on_main_thread in got), got
    assert got.index(warnings[0]) == len(got) - 1, got  # (in order: the scan's messages first)
    assert "OFX:" not in stderr, stderr


def test_an_exception_of_the_hook_is_unraisable(plugin_dir):
    """A hook that raises: its exception goes to sys.unraisablehook, the bindings go on, and the message isn't
    printed elsewhere. The hook stays installed until the exit, where it is reset after shutdown() (status 0)."""
    got, _, unraisable, stderr = _run(plugin_dir, "raise")
    assert len([g for g in got if INVERT in g[1]]) == 1, got
    assert unraisable == ["the hook failed"] * len(got), (got, unraisable)
    assert "OFX:" not in stderr, stderr


def test_a_hook_that_replaces_itself(plugin_dir):
    """A hook that, on Invert's warning, makes GPUGain log the same warning, then calls set_log_hook(hook2): GPUGain's
    warning goes to hook2, after Invert's. The delivery that is running goes on with hook2: the nested set_log_hook()
    doesn't deliver the newer message first (to the old hook, inside its own call)."""
    got, got2, unraisable, stderr = _run(plugin_dir, "swap")
    assert not unraisable, unraisable
    assert INVERT in got[-1][1] and not any(GPUGAIN in g[1] for g in got), got
    assert len(got2) == 1 and got2[0][1].startswith(f"OFX: warning: {GPUGAIN} ") and got2[0][2], got2
    assert "OFX:" not in stderr, stderr


def test_the_hook_must_be_callable():
    """set_log_hook() takes a callable or None."""
    with pytest.raises(TypeError, match="callable or None"):
        ofxh.set_log_hook(42)
