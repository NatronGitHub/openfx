"""render(..., isolate=True) and describe(..., isolate=True) give the results of a render in this process: the
same images and the same report. The isolated run is hostDemo's command line of these arguments (the arrays written
to PFM files), run by a worker of python -m ofxhost.hostdemo's batch mode (ofxhost._batch), so these cases check
the command line that render() builds against render() itself; HostSupport/examples/tests/functional/
test_hostdemo_renders.py runs the same cases with hostDemo and python -m ofxhost.hostdemo, which checks the
HostSupport bindings against hostDemo (#207, #449). Also: a crash and a timeout of the worker, the arguments that
only one mode takes, and the one host per process in this process. (The refused-image counts are in
regression/test_inprocess_regressions.py.)"""

import os
import sys

import numpy as np
import pytest

import ofxhost
from ofxhost import _batch
from ofxhost import constants as k
from ofxhost.testing import require_ofxh
from ofxhost_helpers import HOOK, compare_isolated, host_descriptor, random_rgba, same_json

require_ofxh()  # (the whole module: skipped, or failed with OFXH_REQUIRE=1)

INVERT = "net.sf.openfx.invertPlugin"
BASIC = "net.sf.openfx.basicPlugin"
NOISE = "net.sf.openfx.noisePlugin"
RETIMER = "net.sf.openfx.retimer"
DOT = "net.sf.openfx.dotexample"
CHOICES = "org.openeffects.support.choiceParamsPlugin"
TESTER = "net.sf.openfx.GenericTestPlugin"
GPUGAIN = "com.OpenFXSample.GPUGain"  # its clips support RGBA, RGB and Alpha


@pytest.mark.parametrize("depth", ["byte", "short", "float"])
def test_invert(sample_plugins, depth):
    """Invert on a random RGBA array at each depth: the same report, pixels and bounds in this process and isolated
    (#207)."""
    compare_isolated(sample_plugins, INVERT, inputs={"Source": random_rgba()}, depth=depth)


def test_default_pattern(sample_plugins):
    """hostDemo's default input (a grey level, and the time and view drawn), at several times, in this process and
    isolated (#207)."""
    compare_isolated(sample_plugins, INVERT, depth="byte", frames=[0, 0.5, 1, 12.3])


@pytest.mark.parametrize("spec", ["ramp", "checker:8", "solid:0.25,0.5,1.5,-1", "rod:10,20,300,200"])
def test_patterns(sample_plugins, spec):
    """hostDemo's input patterns (ramp, checker, solid, rod:) are the same in this process and isolated (#207)."""
    compare_isolated(sample_plugins, INVERT, inputs={"Source": spec}, depth="float", frames=[0])


def test_scale_and_window(sample_plugins):
    """A render scale and a render window, the scale also as a NumPy array and a NumPy scalar (f653cace, #297),
    give the same results in this process and isolated (#207)."""
    compare_isolated(sample_plugins, INVERT, inputs={"Source": "default"}, frames=[1], scale=(0.5, 0.25),
                     window=(10, 5, 200, 100))
    # a NumPy array, or scalar, as the scale
    compare_isolated(sample_plugins, INVERT, inputs={"Source": "ramp"}, frames=[0], scale=np.array([0.5, 0.25]),
                     window=(10, 5, 200, 100))
    compare_isolated(sample_plugins, INVERT, inputs={"Source": "ramp"}, frames=[0], scale=np.float32(0.5))


def test_image_inputs(sample_plugins, tmp_path):
    """Arrays at a position with a premultiplication, grey and RGB arrays, and PFM files (with an
    alpha file, a position and #unpremult; a Path) are the same inputs in this process and isolated (#207)."""
    image = ofxhost.Image(random_rgba(10, 12), (100, 50, 112, 60), k.kOfxImagePreMultiplied)
    compare_isolated(sample_plugins, INVERT, inputs={"Source": image}, frames=[0], window=(90, 40, 120, 70))
    compare_isolated(sample_plugins, INVERT, inputs={"Source": random_rgba()[..., 0]}, frames=[0])
    compare_isolated(sample_plugins, INVERT, inputs={"Source": random_rgba()[..., :3]}, frames=[0], scale=0.5)
    a = random_rgba(8, 9, seed=3)
    ofxhost.write_pfm(tmp_path / "c.pfm", a[..., :3])
    ofxhost.write_pfm(tmp_path / "a.pfm", a[..., 3])
    compare_isolated(sample_plugins, INVERT, frames=[0],
                     inputs={"Source": f"file:{tmp_path}/c.pfm+{tmp_path}/a.pfm@-3,4#unpremult"})
    compare_isolated(sample_plugins, INVERT, inputs={"Source": tmp_path / "a.pfm"}, frames=[0], depth="short")


@pytest.mark.parametrize("src, at", [(random_rgba(16, 24, seed=5), (100, 50)), (random_rgba(16, 24, seed=5), (-10, -5)),
                                     (random_rgba(40, 40, seed=6), (700, 560))],
                         ids=["offset", "negative-offset", "beyond-the-top-right"])
def test_non_multires_inputs(sample_plugins, src, at):
    """GPUGain (kOfxImageEffectPropSupportsMultiResolution 0) on an input at an offset, at a negative offset, and
    beyond the frame's top right: padded and cropped to the frame the same in this process and isolated, the
    output's bounds included (#359; test_multires.py checks the pixels; hostDemo against the command line:
    HostSupport/examples/tests/functional/test_hostdemo_renders.py, the multires cases)."""
    image = ofxhost.Image(src, (at[0], at[1], at[0] + src.shape[1], at[1] + src.shape[0]))
    compare_isolated(sample_plugins, GPUGAIN, inputs={"Source": image}, params={"scale": 0.5}, frames=[0])


def test_components(sample_plugins, tmp_path):
    """Per-input components (hostDemo's -i Clip=spec#rgb...): a suffix, components=, which overrides it, and
    arrays. (Alpha inputs: Invert renders an Alpha output, HostSupport's default.) The API path of the
    components (#330); the command line's is HostSupport/examples/tests/functional/test_hostdemo_cli.py::
    test_components_suffix."""
    ofxhost.write_pfm(tmp_path / "c.pfm", random_rgba(8, 9)[..., :3])
    for plugin, kw in ((INVERT, dict(inputs={"Source": "ramp#rgb"})), (GPUGAIN, dict(inputs={"Source": "ramp#rgb"})),
                       (INVERT, dict(inputs={"Source": f"file:{tmp_path}/c.pfm#premult#rgb"})),
                       (GPUGAIN, dict(inputs={"Source": random_rgba()[..., :3]}, components={"Source": "rgb"})),
                       (INVERT, dict(inputs={"Source": "ramp#rgb"}, components={"Source": "alpha"})),
                       (INVERT, dict(components={"Source": k.kOfxImageComponentAlpha}))):
        compare_isolated(sample_plugins, plugin, frames=[0], window=(0, 0, 40, 30), **kw)


def test_no_normalised_defaults(sample_plugins):
    """--no-normalised-defaults in extra_args gives the same report in this process and isolated: the in-process host
    parses extra_args itself (inprocess._extra()), not as hostDemo's command line (#330)."""
    compare_isolated(sample_plugins, TESTER, frames=[0], query=True, extra_args=["--no-normalised-defaults"])


def test_params_mask_keys(sample_plugins):
    """Basic with keys, a checker mask and scaleComponents off, and with a disconnected Mask: the same
    parameter values per frame and pixels in this process and isolated (#207)."""
    y, x = np.mgrid[0:16, 0:24]
    mask = ((x // 4 + y // 4) % 2).astype(np.float32)
    compare_isolated(sample_plugins, BASIC, "general", inputs={"Source": random_rgba(16, 24), "Mask": mask},
                     params={"scale": {0: 1., 10: 2.}, "scaleComponents": False, "scaleR": 3}, frames=[0, 5, 10])
    compare_isolated(sample_plugins, BASIC, "general", inputs={"Source": random_rgba(16, 24), "Mask": "none"},
                     params={"scale": 0.25})


def test_generator(sample_plugins):
    """No input: the output gets the -d depth (default_output_depth); an infinite RoD; the same in this process
    and isolated (#207)."""
    compare_isolated(sample_plugins, NOISE, "general", inputs={"Source": "none"}, depth="byte", frames=[0, 1])
    compare_isolated(sample_plugins, NOISE, "general", inputs={"Source": "none"}, depth="float", frames=[0], query=True)


def test_temporal(sample_plugins):
    """Retimer's frames needed (filter context) and time domain (general context) are the same in this process and
    isolated (#207)."""
    compare_isolated(sample_plugins, RETIMER, inputs={"Source": "default"}, params={"Speed": 0.5}, frames=[0, 1, 3])
    compare_isolated(sample_plugins, RETIMER, "general", inputs={"Source": "default"}, params={"Duration": 2},
                     frames=[0])


def test_rod_and_choices(sample_plugins):
    """The dot example's RoD (not its input's), and Choice and StrChoice params set by label or enum, are the
    same in this process and isolated (#207)."""
    compare_isolated(sample_plugins, DOT, "general", inputs={"Source": np.zeros((48, 64, 3), np.float32)},
                     params={"radius": 10.0, "position": (100.0, 50.0)}, frames=[0])
    compare_isolated(sample_plugins, CHOICES, inputs={"Source": random_rgba()},
                     params={"red_choice": "red: lots", "blue_choice": "blue_0.5"},
                     frames=[0])


def test_ofx14(sample_plugins):
    """--ofx14 (the OFX 1.4 host profile) renders the same in this process and isolated, and neither describes
    ChoiceParams' StrChoice param there (#207)."""
    compare_isolated(sample_plugins, CHOICES, inputs={"Source": random_rgba()}, params={"red_choice": 2}, frames=[0],
                     extra_args=["--ofx14"])
    for isolate in (False, True):
        params = ofxhost.describe(sample_plugins, CHOICES, extra_args=["--ofx14"], isolate=isolate)["contexts"][
            "OfxImageEffectContextFilter"]["params"]
        assert "blue_choice" not in [p["name"] for p in params], isolate


def test_buttons_and_messages(sample_plugins):
    """A push button (params={name: None}) runs Tester's keysTest in this process and isolated: the same messages, "Keys
    test passed" (#207)."""
    s, i = compare_isolated(sample_plugins, TESTER, params={"keysTest": None}, frames=[0], query=True)
    assert [m["text"] for m in i.report["messages"]] == ["Keys test passed"]


def test_progress(sample_plugins):
    """The progress records (each field: the report comparison checks the keys too): Tester calls
    progressStart, progressUpdate and progressEnd in each render. The same records in this process and isolated (#207,
    after #206)."""
    s, i = compare_isolated(sample_plugins, TESTER, inputs={"Source": random_rgba(8, 8)}, frames=[0, 1, 2])
    assert len(i.report["progress"]) == len(i.report["renders"]) >= 2
    assert i.report["progress"] == s.report["progress"]


def test_describe(sample_plugins):
    """describe() gives the same JSON in this process and isolated for Basic, Tester and ChoiceParams (#207; hostDemo
    against the command line: HostSupport/examples/tests/functional/test_hostdemo_renders.py::test_describe)."""
    for plugin in (BASIC, TESTER, CHOICES):
        s = ofxhost.describe(sample_plugins, plugin, isolate=True)
        i = ofxhost.describe(sample_plugins, plugin)
        for d in (s, i):
            d["plugin"]["filePath"] = os.path.realpath(d["plugin"]["filePath"])
        same_json(s, i)


@pytest.mark.parametrize("plugin, kw, message", [
    (INVERT, dict(inputs={"Source": "none"}), "not optional"),
    (BASIC, dict(inputs={"Source": "none"}), "not optional"),
    (BASIC, dict(params={"nope": 1}), 'no parameter named "nope"'),
    (BASIC, dict(params={"scale": "x"}), 'invalid value "x"'),
    (CHOICES, dict(params={"blue_choice": {0: "blue_0.5"}}), "doesn't animate"),
    (BASIC, dict(inputs={"Nope": "ramp"}), 'no input clip named "Nope"'),
], ids=["invert-source-none", "basic-source-none", "unknown-param", "bad-value", "choice-keys", "unknown-clip"])
def test_errors(sample_plugins, plugin, kw, message):
    """The same failures in this process and isolated: with check=False, exit status 1, hostDemo's message and the
    report so far; with check=True (the default), RenderError with the message and a non-zero returncode, in each mode.
    (#118, #207)"""
    s, i = compare_isolated(sample_plugins, plugin, check=False, **kw)
    assert s.returncode == 1 and message in s.stderr and message in i.stderr
    for isolate in (False, True):
        with pytest.raises(ofxhost.RenderError, match=message) as e:
            ofxhost.render(sample_plugins, plugin, isolate=isolate, **kw)
        assert e.value.returncode != 0 and not e.value.crashed and not e.value.timed_out, isolate


def test_strchoice_value_outside_the_enums(sample_plugins):
    """A StrChoice value that isn't one of the parameter's enums (as a project saved with an enum the plug-in has
    removed since) gives its default, with a warning that names the parameter, the value and the default, in this
    process and isolated. OFX 1.5, String-Valued Choice Parameters: "it is recommended that the host use the default
    value in that case" (https://openfx.readthedocs.io/en/main/Reference/ofxParameter.html#string-valued-choice-
    parameters; #207, #393)."""
    s, i = compare_isolated(sample_plugins, CHOICES, inputs={"Source": random_rgba()}, params={"blue_choice": "blue_2"},
                            frames=[0])
    for r in (s, i):
        assert r.returncode == 0 and r.report["params"]["blue_choice"]["value"] == "blue_0.0"
        assert 'Warning: parameter "blue_choice": "blue_2" is not one of its enums, using its default "blue_0.0"' \
            in r.stderr


def test_plugin_set_of_a_strchoice_value_outside_the_enums(sample_plugins):
    """A plug-in's own paramSetValue of a StrChoice value that isn't one of the parameter's enums (ChoiceParams'
    blue_set_test button sets blue_choice to "blue_2") fails with kOfxStatErrValue and keeps the value, in this process
    and isolated. The spec defines no status for it (paramSetValue returns kOfxStatOK or kOfxStatErrBadHandle,
    https://openfx.readthedocs.io/en/main/Reference/suites/ofxParametersSuiteReference.html); kOfxStatErrValue is "an
    illegal value" (ofxCore.h), and only the host's own values (a project load, -s) fall back to the default
    (test_strchoice_value_outside_the_enums, #393)."""
    s, i = compare_isolated(sample_plugins, CHOICES, params={"blue_set_test": None}, frames=[0], query=True)
    for r in (s, i):
        assert [m["text"] for m in r.report["messages"]] == \
            ['blue_choice = "blue_2": kOfxStatErrValue; blue_choice is "blue_0.0"']
        assert r.report["params"]["blue_choice"]["value"] == "blue_0.0"


@pytest.mark.parametrize("kw", [dict(context="paint"), dict(inputs={"Source": "solid:1"}), dict(frames=[0, 0]),
                                dict(scale=2), dict(window=(5, 5, 5, 6)),
                                dict(inputs={"Source": "file:/nonexistent.pfm"})],
                         ids=["paint-context", "bad-pattern", "frame-twice", "scale-above-1", "empty-window",
                              "missing-file"])
def test_usage_errors(sample_plugins, kw):
    """A command-line error ends the run before it starts (no report): RenderError in this process and isolated,
    even with check=False (#207)."""
    for isolate in (False, True):
        with pytest.raises(ofxhost.RenderError):
            ofxhost.render(sample_plugins, BASIC, isolate=isolate, check=False, **kw)


def test_file_format_refused(sample_plugins, tmp_path, monkeypatch):
    """A file input's "%x1,y1,x2,y2" format (hostDemo's test hook, kOfxImageClipPropFormat) with --ofx14 is hostDemo's
    usage error, in this process and isolated alike, with the same message; where ofxh was built without
    OFX_EXTENSIONS_NATRON, so is any use of it."""
    import ofxh
    from ofxhost.pfm import encode_pfm
    from ofxhost.specs import FORMAT_CONFLICT, FORMAT_NEEDS_NATRON

    monkeypatch.chdir(tmp_path)
    (tmp_path / "in.pfm").write_bytes(encode_pfm(np.zeros((12, 16, 3), np.float32)))
    natron = ofxh.build_config["OFX_EXTENSIONS_NATRON"]
    for isolate in (False, True):
        with pytest.raises(ofxhost.RenderError) as e:
            ofxhost.render(sample_plugins, INVERT, inputs={"Source": "file:in.pfm%0,0,8,8"}, frames=[0], query=True,
                           extra_args=["--ofx14"], isolate=isolate, check=False)
        assert e.value.returncode == 1
        assert (FORMAT_CONFLICT if natron else FORMAT_NEEDS_NATRON) in e.value.stderr.splitlines(), e.value.stderr


def test_isolate_arguments(sample_plugins):
    """A timeout needs isolate=True (a render in this process can't be stopped); an isolated render refuses
    --format, -o and --report in extra_args, as it writes its own files and report (#207, #449)."""
    for f in (ofxhost.render, ofxhost.describe):
        with pytest.raises(ValueError, match="timeout needs isolate=True"):
            f(sample_plugins, INVERT, timeout=10)
    for a in ("--format", "-o", "--report"):
        with pytest.raises(ValueError, match="writes its own --format pfm"):
            ofxhost.render(sample_plugins, INVERT, extra_args=[a, "x"], isolate=True)


@pytest.mark.parametrize("f", [ofxhost.render, ofxhost.describe], ids=["render", "describe"])
@pytest.mark.parametrize("isolate", [False, True], ids=["inprocess", "isolated"])
@pytest.mark.parametrize("extra", [["--describe", "d.json"], ["--frames", "3"], ["-i", "Mask=ramp"], ["-p", INVERT],
                                   ["--multiplane"], ["--bogus"], ["-m"]],
                         ids=["describe", "frames", "input", "plugin", "multiplane", "unknown", "no-value"])
def test_extra_args_refused(sample_plugins, f, isolate, extra):
    """The extra_args that ofxhost doesn't take (its own arguments' options, the command-line-only ones, unknown
    ones, an option without its value) are a ValueError, in this process and isolated alike, before anything runs:
    isolated, they used to reach the command line, and render other frames, inputs or plug-ins (review of #449)."""
    with pytest.raises(ValueError, match="not supported by ofxhost.render"):
        f(sample_plugins, INVERT, extra_args=extra, isolate=isolate)


def _hooked(monkeypatch, hook):
    """Make the isolated runs' command run the batch workers' test hook (ofxhost._batch: OFXHOST_BATCH_TEST_HOOK in
    the Command's own environment)."""
    run_batch = _batch.run_batch

    def hooked(commands, **kw):
        for c in commands:
            c.env[HOOK] = hook
        return run_batch(commands, **kw)

    monkeypatch.setattr(_batch, "run_batch", hooked)


@pytest.mark.parametrize("f", [ofxhost.render, ofxhost.describe], ids=["render", "describe"])
def test_isolated_crash(sample_plugins, monkeypatch, f):
    """A worker that crashes (the test hook's SIGSEGV after the command, SIGKILL on macOS) is a RenderError with
    crashed, and what the command printed, also with check=False; this process goes on (#449).

    No SIGSEGV on macOS: it would make a system crash report (#464); SIGKILL kills the worker as well, as in
    test_hostdemo_batch.py's test_crash_and_timeout."""
    hook = "kill" if sys.platform == "darwin" else "segv"
    _hooked(monkeypatch, hook)
    kw = dict(check=False) if f is ofxhost.render else {}
    with pytest.raises(ofxhost.RenderError, match="the worker crashed") as e:
        f(sample_plugins, INVERT, isolate=True, **kw)
    assert e.value.crashed and not e.value.timed_out and e.value.returncode is None
    assert f"batch test hook: {hook}" in e.value.stdout
    # (the worker's exit status in the message: the signal on POSIX; the command line as an argv)
    assert "the worker crashed (exit status " in str(e.value)
    assert e.value.cmd[:3] == [sys.executable, "-m", "ofxhost.hostdemo"] and "-p" in e.value.cmd


@pytest.mark.parametrize("timed_out", [False, True], ids=["start-crash", "start-timeout"])
def test_isolated_worker_that_never_starts(sample_plugins, monkeypatch, timed_out):
    """A worker that dies or hangs before the command (the batch's record "no worker could run the command", then
    its "start" events): a RenderError with timed_out for a hang, crashed otherwise (with the events' exit status),
    whose stderr has the events' stderr (the worker's own traceback, e.g. a failed import), not just the record's
    (review of #449). The batch is replaced by its records, as _batch.run_batch() gives them."""
    def run_batch(commands, **kw):
        rec = _batch._record(commands[0], commands[0].cwd, crashed=True,
                             stderr="Error: no worker could run the command (see the worker events)\n")
        events = [dict(_batch._record(_batch.Command([]), commands[0].cwd), event="start", exitStatus=None if
                       timed_out else 1, crashed=not timed_out, timedOut=timed_out,
                       stderr=f"Traceback: worker start {n}\n") for n in (1, 2)]
        return [rec, *events]

    monkeypatch.setattr(_batch, "run_batch", run_batch)
    # (the events' own status in the message, not the record's default; a start timeout is the start's, not t's)
    message = "timed out before the command started" if timed_out else \
        r"crashed before the command started \(exit status 1\)"
    with pytest.raises(ofxhost.RenderError, match=message) as e:
        ofxhost.render(sample_plugins, INVERT, isolate=True, timeout=3 if timed_out else None)
    assert (e.value.timed_out, e.value.crashed) == (timed_out, not timed_out)
    assert "no worker could run the command" in e.value.stderr
    assert "Traceback: worker start 1" in e.value.stderr and "Traceback: worker start 2" in e.value.stderr


@pytest.mark.parametrize("f", [ofxhost.render, ofxhost.describe], ids=["render", "describe"])
def test_isolated_timeout(sample_plugins, monkeypatch, f):
    """A worker that runs past the timeout (the test hook hangs after the command) is killed: a RenderError with
    timed_out, also with check=False (#449)."""
    _hooked(monkeypatch, "hang")
    kw = dict(check=False) if f is ofxhost.render else {}
    with pytest.raises(ofxhost.RenderError, match="the worker timed out after 3 s") as e:
        f(sample_plugins, INVERT, isolate=True, timeout=3, **kw)
    assert e.value.timed_out and not e.value.crashed and e.value.returncode is None


def test_inprocess_one_host_per_process(sample_plugins):
    """ofxhost's host in this process is ofxh's one host: it refuses to replace another one; it keeps its own for the
    same plug-ins and profile, and replaces it for another profile (#207)."""
    import ofxh
    from ofxhost import inprocess
    inprocess.shutdown()
    ofxh.init(ofxh.Host(), [str(d) for d in sample_plugins], use_env_path=False)
    try:
        with pytest.raises(RuntimeError, match="one host per process"):
            ofxhost.render(sample_plugins, INVERT, frames=[0])
    finally:
        ofxh.shutdown()
    r = ofxhost.render(sample_plugins, INVERT, frames=[0], query=True)
    host = ofxh.host()
    assert host is not None and r.report["host"]["profile"] == "default"
    # kept for the next render with the same plug-ins and profile, replaced for another profile
    ofxhost.render(sample_plugins, INVERT, frames=[0], query=True)
    assert ofxh.host() is host
    assert ofxhost.render(sample_plugins, INVERT, frames=[0], query=True,
                          extra_args=["--ofx14"]).report["host"]["profile"] == "ofx14"
    assert ofxh.host() is not host and ofxh.profile() == "ofx14"
    inprocess.shutdown()
    assert not ofxh.initialized()


@pytest.mark.parametrize("ofx14", [False, True])
def test_inprocess_host_lists_hostdemos_depths(sample_plugins, ofx14):
    """The in-process host lists hostDemo's supported depths, components and contexts, in both
    profiles: byte, short and float (its image code, as hostDemo's, makes no half; ofxh's own host
    lists half), so that a plug-in that builds its describe from the host's list sees the same host
    (openfx-misc#222, #213). The lists are those of HostSupport/examples/tests/host_descriptor.json, which
    HostSupport/examples/tests/functional/test_hostdemo_host_descriptor.py checks hostDemo's source against (#449)."""
    import ofxh
    from ofxhost import inprocess
    r = ofxhost.render(sample_plugins, INVERT, frames=[0], query=True,
                       extra_args=["--ofx14"] if ofx14 else [])
    assert r.report["host"]["profile"] == ("ofx14" if ofx14 else "default")
    props = ofxh.host().props
    try:
        for prop, values in host_descriptor().items():
            assert props[prop] == values, prop
        depths = props[k.kOfxImageEffectPropSupportedPixelDepths]
        assert tuple(ofxh.short_name("depth", d) for d in depths) == ofxhost.DEPTHS
    finally:
        inprocess.shutdown()
