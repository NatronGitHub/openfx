"""The renders and errors of ofxhost.render()'s contract give the same results in hostDemo and in python -m
ofxhost.hostdemo: the same files, report, messages and exit status. This checks the HostSupport bindings, on which
the Python host runs, against hostDemo (#207). (Moved from HostSupport/examples/python/tests/functional/
test_backends.py, #449, where each case compared ofxhost.render() on hostDemo and in-process: the arrays are now PFM
files, and each case id names the test it was. That file is now test_isolate.py, which compares ofxhost.render() in
its process with its isolated run, the command line of these cases in a worker.)"""

import os

import numpy as np
import pytest

from hostdemo_helpers import (BASIC, CHOICES, DOT, GPUGAIN, INVERT, LOOKUP, NOISE, Q, RETIMER, TESTER, both, compare,
                              compared_render, errors, pfm_input, random_rgba, same_json, skip_or_fail,
                              strict_json)

_Y, _X = np.mgrid[0:16, 0:24]
MASK = ((_X // 4 + _Y // 4) % 2).astype(np.float32)  # a checker, grey (a Pf file)


def _args(plugin, *more, context="filter", depth="float"):
    """A render's command line, as ofxhost.render() builds it: PFM outputs out.*, the report r.json."""
    return [*Q, "--format", "pfm", "-o", "out", "--report", "r.json", "-p", plugin, "-c", context, "-d", depth, *more]


def _input(clip, a, suffix=""):
    """(the -i argument, the files) of an array input (hostdemo_helpers.pfm_input())."""
    files, spec = pfm_input(clip, a, suffix)
    return ["-i", f"{clip}={spec}"], files


def _case(id_, plugin, *more, inputs=(), **kw):
    """A pytest case: the arguments and the files; inputs: (clip, array[, suffix]) written as PFM files."""
    args, files = [], []
    for clip, a, *suffix in inputs:
        i, f = _input(clip, a, *suffix)
        args += i
        files += f
    return pytest.param(_args(plugin, *args, *more, **kw), files, id=id_)


RGBA = random_rgba()
IMAGE = random_rgba(10, 12)
C_A = random_rgba(8, 9, seed=3)
RENDERS = [
    # test_invert: a random RGBA array at each depth
    *[_case(f"invert-{d}", INVERT, inputs=[("Source", RGBA)], depth=d) for d in ("byte", "short", "float")],
    # test_default_pattern: the default input (a grey level, the time and view drawn), at several times
    _case("default-pattern", INVERT, "--frames", "0,0.5,1,12.3", depth="byte"),
    # test_patterns: the input patterns
    *[_case(f"pattern-{spec}", INVERT, "-i", f"Source={spec}", "--frames", "0")
      for spec in ("ramp", "checker:8", "solid:0.25,0.5,1.5,-1", "rod:10,20,300,200")],
    # test_scale_and_window: a render scale (two values, or one) and a render window
    _case("scale-window-default", INVERT, "-i", "Source=default", "--frames", "1", "--scale", "0.5,0.25",
          "--window", "10,5,200,100"),
    _case("scale-window-ramp", INVERT, "-i", "Source=ramp", "--frames", "0", "--scale", "0.5,0.25",
          "--window", "10,5,200,100"),
    _case("scale-one-value", INVERT, "-i", "Source=ramp", "--frames", "0", "--scale", "0.5"),
    # test_image_inputs: an array at a position with a premultiplication, grey and RGB arrays, and PFM files with
    # an alpha file, a position and #unpremult
    _case("image-at-premult", INVERT, "--frames", "0", "--window", "90,40,120,70",
          inputs=[("Source", IMAGE, "@100,50#premult")]),
    _case("image-grey", INVERT, "--frames", "0", inputs=[("Source", RGBA[..., 0])]),
    _case("image-rgb-scale", INVERT, "--frames", "0", "--scale", "0.5", inputs=[("Source", RGBA[..., :3])]),
    _case("image-alpha-file-unpremult", INVERT, "--frames", "0", inputs=[("Source", C_A, "@-3,4#unpremult")]),
    _case("image-pf-short", INVERT, "--frames", "0", inputs=[("Source", C_A[..., 3])], depth="short"),
    # test_components: per-input components (Alpha inputs: Invert renders an Alpha output, HostSupport's default)
    *[_case(f"components-{name}", plugin, "--frames", "0", "--window", "0,0,40,30", *more, inputs=inputs)
      for name, plugin, more, inputs in (
          ("invert-ramp-rgb", INVERT, ["-i", "Source=ramp#rgb"], ()),
          ("gpugain-ramp-rgb", GPUGAIN, ["-i", "Source=ramp#rgb"], ()),
          ("invert-file-premult-rgb", INVERT, [], [("Source", C_A[..., :3], "#premult#rgb")]),
          ("gpugain-array-rgb", GPUGAIN, [], [("Source", RGBA[..., :3], "#rgb")]),
          ("invert-ramp-alpha", INVERT, ["-i", "Source=ramp#alpha"], ()),
          ("invert-default-alpha", INVERT, ["-i", "Source=default#alpha"], ()))],
    # test_no_normalised_defaults
    _case("no-normalised-defaults", TESTER, "--frames", "0", "--query", "--no-normalised-defaults"),
    # test_params_mask_keys: keys, a checker mask, scaleComponents off; a disconnected Mask
    _case("params-mask-keys", BASIC, "--frames", "0,5,10", "-s", "scale@0.0=1.0", "-s", "scale@10.0=2.0", "-s",
          "scaleComponents=0", "-s", "scaleR=3", inputs=[("Source", random_rgba(16, 24)), ("Mask", MASK)],
          context="general"),
    _case("params-mask-none", BASIC, "-i", "Mask=none", "-s", "scale=0.25", inputs=[("Source", random_rgba(16, 24))],
          context="general"),
    # test_generator: no input (the output gets the -d depth), an infinite RoD
    _case("generator-byte", NOISE, "-i", "Source=none", "--frames", "0,1", context="general", depth="byte"),
    _case("generator-float-query", NOISE, "-i", "Source=none", "--frames", "0", "--query", context="general"),
    # ... and in the generator context (-c generator: only the Output clip is mandated; Noise's Source is optional)
    _case("generator-context", NOISE, "-i", "Source=none", "--frames", "0,1", context="generator", depth="byte"),
    # ... with its optional Source left to the default input, as a host may connect it
    _case("generator-context-source", NOISE, "--frames", "0", context="generator"),
    # test_temporal: Retimer's frames needed (filter) and time domain (general)
    _case("temporal-filter", RETIMER, "-i", "Source=default", "--frames", "0,1,3", "-s", "Speed=0.5"),
    _case("temporal-general", RETIMER, "-i", "Source=default", "--frames", "0", "-s", "Duration=2",
          context="general"),
    # test_rod_and_choices: the dot example's RoD (not its input's); Choice and StrChoice params by label or enum
    _case("rod", DOT, "--frames", "0", "-s", "radius=10.0", "-s", "position=100.0,50.0",
          inputs=[("Source", np.zeros((48, 64, 3), np.float32))], context="general"),
    _case("choices", CHOICES, "--frames", "0", "-s", "red_choice=red: lots", "-s", "blue_choice=blue_0.5",
          inputs=[("Source", RGBA)]),
    # test_multires.py's GPUGain cases (kOfxImageEffectPropSupportsMultiResolution 0): an input at an offset, at a
    # negative offset, and beyond the frame's top right, padded and cropped to the frame (#359)
    *[_case(f"multires-gpugain-{name}", GPUGAIN, "--frames", "0", "-s", "scale=0.5", inputs=[("Source", a, at)])
      for name, a, at in (("offset", random_rgba(16, 24, seed=5), "@100,50"),
                          ("negative-offset", random_rgba(16, 24, seed=5), "@-10,-5"),
                          ("beyond-the-top-right", random_rgba(40, 40, seed=6), "@700,560"))],
    # test_ofx14: the OFX 1.4 host profile
    _case("ofx14", CHOICES, "--frames", "0", "--ofx14", "-s", "red_choice=2", inputs=[("Source", RGBA)]),
]


@pytest.mark.parametrize("args, files", RENDERS)
def test_same_render(tmp_path, hosts, args, files):
    """Each case renders in both hosts with exit status 0, the same files byte for byte, the same report (but the
    host name) and stdout (#207; the case ids say what each covers: the inputs and patterns, scales and windows,
    components (#330), parameters and keys, generators, temporal effects, RoDs, choices, the OFX 1.4 profile)."""
    s, _, _, _ = compare(tmp_path, hosts, args, files)
    assert s.returncode == 0, s.stderr


def test_generator_regions_of_interest(tmp_path, hosts):
    """In the generator context, the regions of interest are those of the input clips only ("one for each of the
    input clips", kOfxImageEffectActionGetRegionsOfInterest), in both hosts: Noise's connected Source, not its
    Output."""
    s, _, sd, _ = compare(tmp_path, hosts, _args(NOISE, "--frames", "0", "--query", context="generator"))
    assert s.returncode == 0, s.stderr
    for r in strict_json((sd / "r.json").read_text())["renders"]:
        assert sorted(r["regionsOfInterest"]["clips"]) == ["Source"]


def test_ofx14_describe(tmp_path, hosts):
    """With --ofx14, neither host describes ChoiceParams' StrChoice param (OFX 1.5), and both give the same describe
    JSON (#207)."""
    descs = []
    for p, d in both(tmp_path, hosts, [*Q, "--ofx14", "-p", CHOICES, "--describe", "d.json"]):
        assert p.returncode == 0, p.stderr
        descs.append(strict_json((d / "d.json").read_text()))
    for desc in descs:
        assert "blue_choice" not in [x["name"] for x in desc["contexts"]["OfxImageEffectContextFilter"]["params"]]
    same_json(*[dict(x, plugin=dict(x["plugin"], filePath=os.path.realpath(x["plugin"]["filePath"]))) for x in descs])


def _messages(d):
    return [m["text"] for m in strict_json((d / "r.json").read_text())["messages"]]


def test_buttons_and_messages(tmp_path, hosts):
    """A push button (-s name) runs Tester's keysTest in both: the same messages, "Keys test passed" (#207)."""
    s, _, sd, idir = compare(tmp_path, hosts, _args(TESTER, "-s", "keysTest", "--frames", "0", "--query"))
    assert s.returncode == 0, s.stderr
    assert _messages(sd) == _messages(idir) == ["Keys test passed"]


@pytest.mark.parametrize("value, clip, suffix, expected",
                         [(1, None, None, "0,0,720,576"), (1, "Source", "%-8,-4,300,200", "-8,-4,300,200"),
                          (1, "Extra", "%-8,-4,300,200", "0,0,720,576"),
                          (2, "Source", "%-8,-4,300,200", "-10,-20,300,200")],
                         ids=["default input", "file format", "optional input", "plug-in format"])
def test_output_format(tmp_path, hosts, facts, value, clip, suffix, expected):
    """The output clip's format (kOfxImageClipPropFormat, a Natron extension), as Tester's outputFormatTest sends it at
    each render, in both: the plug-in's (2: -10,-20,300,200), else the first connected non-optional input's, the
    Source (a file input's %x1,y1,x2,y2, a default input's 720x576), even with a formatted optional Extra; before
    #519, 720x576 whatever the plug-in and the inputs. HostSupport's other defaults (only optional inputs, a
    generator): HostSupport/python/tests/regression/test_output_format.py."""
    if not facts.natron:
        pytest.skip("built without OFX_EXTENSIONS_NATRON (no clip format)")
    i, files = _input(clip, random_rgba(8, 8), suffix) if clip else ([], [])
    s, _, sd, idir = compare(tmp_path, hosts, _args(TESTER, *i, "-s", f"outputFormatTest={value}", "--frames", "0"),
                             files)
    assert s.returncode == 0, s.stderr
    assert set(_messages(sd)) == set(_messages(idir)) == {f"output format: {expected}"}


@pytest.mark.parametrize("profile, plane", [([], "uk.co.thefoundry.OfxImagePlaneColour"), (["--ofx14"], "none"),
                                            (["--ofx11"], "none")], ids=["default", "ofx14", "ofx11"])
def test_identity_plane(tmp_path, hosts, facts, profile, plane):
    """The plane that isIdentity gets (kOfxImageEffectPropIdentityPlane, the image-plane extension's), as Tester's
    identityPlaneTest sends it, in both: the colour plane, and none with --ofx14 and --ofx11, as in an OFX 1.4 host,
    which has no image-plane extension (before #599, the colour plane in every profile). (It can't tell an absent
    plane from an empty one: the Support library reads both as "".)"""
    if not facts.nuke:
        pytest.skip("built without OFX_EXTENSIONS_NUKE (no identity plane)")
    s, _, sd, idir = compare(tmp_path, hosts, _args(TESTER, *profile, "-s", "identityPlaneTest=1", "--frames", "0",
                                                    "--query"))
    assert s.returncode == 0, s.stderr
    assert set(_messages(sd)) == set(_messages(idir)) == {f"identity plane: {plane}"}


@pytest.mark.parametrize("mode, status", [(0, "kOfxStatReplyDefault"), (1, "kOfxStatFailed"), (2, "kOfxStatOK"),
                                          (3, "kOfxStatReplyDefault"), (4, "kOfxStatFailed")],
                         ids=["default", "failed", "planes", "nothing-set", "planes-then-failed"])
def test_clip_components_status(tmp_path, hosts, facts, mode, status):
    """The status of the GetClipComponents action (the Nuke multi-plane extension, --multiplane), as Tester's
    clipComponentsTest makes the Support library reply, in both: the plug-in's error as it is, when it set nothing
    (1) and after it set planes (4), with the same Error line and exit status 1; kOfxStatReplyDefault only when it
    succeeded without setting anything (0, the default implementation, and 3); kOfxStatOK with the planes it asked
    for (2). OFX 1.5.1 ofxImageEffect.h, on the actions with outArgs: "kOfxStatReplyDefault, the action was not
    trapped and the host should use the default values", "kOfxStatFailed, something wrong". Before the fix, Support
    replied kOfxStatReplyDefault to a plug-in that failed before setting anything (openfx-misc Shuffle with a
    missing output layer), and the host took the failure for the default planes."""
    if not facts.nuke:
        pytest.skip("built without OFX_EXTENSIONS_NUKE (no --multiplane)")
    s, i, sd, _ = compare(tmp_path, hosts, _args(TESTER, "--multiplane", "-s", f"clipComponentsTest={mode}",
                                                 "--frames", "0", "--query"))
    cc = strict_json((sd / "r.json").read_text())["renders"][0]["clipComponents"]
    failed = status == "kOfxStatFailed"
    assert (cc["status"], cc["ok"], s.returncode) == (status, not failed, 1 if failed else 0), s.stderr
    if failed:
        for p in (s, i):
            assert any("get clip components action failed at time 0" in e for e in errors(p)), p.stderr
    if mode == 2:
        colour = ["uk.co.thefoundry.OfxImagePlaneColour"]
        assert (cc["clips"], cc["passThroughClip"]) == ({"Extra": [], "Output": colour, "Source": colour}, "Source"), cc


def test_identity_without_plane(tmp_path, hosts):
    """An identity without a plane: Basic at its defaults is an identity on Source, also with --ofx14 (no
    kOfxImageEffectPropIdentityPlane in inArgs or outArgs), in both hosts (the reports are compared)."""
    s, _, sd, _ = compare(tmp_path, hosts, _args(BASIC, "--ofx14", "--frames", "0", "--query"))
    assert s.returncode == 0, s.stderr
    identity = strict_json((sd / "r.json").read_text())["renders"][0]["isIdentity"]
    assert identity["identity"] is True and identity["clip"] == "Source", identity


def test_progress(tmp_path, hosts):
    """The progress records (the report comparison checks each field): Tester calls progressStart, progressUpdate
    and progressEnd in each render; the same records in both (#207, after #206)."""
    i, files = _input("Source", random_rgba(8, 8))
    s, _, sd, _ = compare(tmp_path, hosts, _args(TESTER, *i, "--frames", "0,1,2"), files)
    r = strict_json((sd / "r.json").read_text())
    assert s.returncode == 0 and len(r["progress"]) == len(r["renders"]) >= 2, s.stderr


@pytest.mark.parametrize("plugin", [BASIC, TESTER, CHOICES], ids=["basic", "tester", "choices"])
def test_describe(tmp_path, hosts, plugin):
    """--describe gives the same JSON in both for Basic, Tester and ChoiceParams (#207; the plug-in's file path
    compared without symbolic links)."""
    descs = []
    for p, d in both(tmp_path, hosts, [*Q, "-p", plugin, "--describe", "d.json"]):
        assert p.returncode == 0, p.stderr
        x = strict_json((d / "d.json").read_text())
        descs.append(dict(x, plugin=dict(x["plugin"], filePath=os.path.realpath(x["plugin"]["filePath"]))))
    same_json(*descs)


@pytest.mark.parametrize("plugin, more, message", [
    (INVERT, ["-i", "Source=none"], "not optional"),
    (BASIC, ["-i", "Source=none"], "not optional"),
    (BASIC, ["-s", "nope=1"], 'no parameter named "nope"'),
    (BASIC, ["-s", "scale=x"], 'invalid value "x"'),
    (CHOICES, ["-s", "blue_choice@0.0=blue_0.5"], "doesn't animate"),
    (BASIC, ["-i", "Nope=ramp"], 'no input clip named "Nope"'),
], ids=["invert-source-none", "basic-source-none", "unknown-param", "bad-value", "choice-keys", "unknown-clip"])
def test_errors(tmp_path, hosts, plugin, more, message):
    """The same run failures in both: exit status 1, hostDemo's message, the same report so far (#118, #207)."""
    s, i, _, _ = compare(tmp_path, hosts, _args(plugin, *more))
    assert s.returncode == 1 and message in s.stderr and message in i.stderr, (s.stderr, i.stderr)


def test_strchoice_value_outside_the_enums(tmp_path, hosts):
    """A StrChoice value that isn't one of the parameter's enums (as a project saved with an enum the plug-in has
    removed since) gives its default, with a warning that names the parameter, the value and the default, in both.
    OFX 1.5, String-Valued Choice Parameters: "it is recommended that the host use the default value in that case"
    (https://openfx.readthedocs.io/en/main/Reference/ofxParameter.html#string-valued-choice-parameters; #207,
    #393)."""
    i, files = _input("Source", RGBA)
    s, py, sd, _ = compare(tmp_path, hosts, _args(CHOICES, *i, "--frames", "0", "-s", "blue_choice=blue_2"), files)
    assert s.returncode == 0 and strict_json((sd / "r.json").read_text())["params"]["blue_choice"]["value"] == \
        "blue_0.0", s.stderr
    for p in (s, py):
        assert 'Warning: parameter "blue_choice": "blue_2" is not one of its enums, using its default "blue_0.0"' \
            in p.stderr


def test_plugin_set_of_a_strchoice_value_outside_the_enums(tmp_path, hosts):
    """A plug-in's own paramSetValue of a StrChoice value that isn't one of the parameter's enums (ChoiceParams'
    blue_set_test button sets blue_choice to "blue_2") fails with kOfxStatErrValue and keeps the value, in both.
    The spec defines no status for it (paramSetValue returns kOfxStatOK or kOfxStatErrBadHandle,
    https://openfx.readthedocs.io/en/main/Reference/suites/ofxParametersSuiteReference.html); kOfxStatErrValue is "an
    illegal value" (ofxCore.h), and only the host's own values (a project load, -s) fall back to the default
    (test_strchoice_value_outside_the_enums, #393)."""
    s, _, sd, _ = compare(tmp_path, hosts, _args(CHOICES, "-s", "blue_set_test", "--frames", "0", "--query"))
    assert s.returncode == 0, s.stderr
    assert _messages(sd) == ['blue_choice = "blue_2": kOfxStatErrValue; blue_choice is "blue_0.0"']
    assert strict_json((sd / "r.json").read_text())["params"]["blue_choice"]["value"] == "blue_0.0"


@pytest.mark.parametrize("more, context", [([], "paint"), (["-i", "Source=solid:1"], "filter"),
                                           (["--frames", "0,0"], "filter"), (["--scale", "2"], "filter"),
                                           (["--window", "5,5,5,6"], "filter"),
                                           (["-i", "Source=file:/nonexistent.pfm"], "filter")],
                         ids=["paint-context", "bad-pattern", "frame-twice", "scale-above-1", "empty-window",
                              "missing-file"])
def test_usage_errors(tmp_path, hosts, more, context):
    """Command-line errors before the run, in both: exit status 1, the same first Error line, no report (#207)."""
    (s, sd), (i, idir) = both(tmp_path, hosts, _args(BASIC, *more, context=context))
    assert s.returncode == i.returncode == 1, (s.stderr, i.stderr)
    assert errors(s)[:1] == errors(i)[:1] and errors(s), (s.stderr, i.stderr)
    assert not (sd / "r.json").exists() and not (idir / "r.json").exists()


_PARAMETRIC_MODES = [[], ["--parametric"], ["--ofx14"], ["--ofx14", "--parametric"], ["--ofx11"]]


@pytest.mark.parametrize("args", _PARAMETRIC_MODES, ids=["-".join(a).replace("--", "") or "default"
                                                         for a in _PARAMETRIC_MODES])
def test_parametric_lookup(tmp_path, hosts, facts, args):
    """--parametric: both hosts offer HostSupport's example parametric suite (#490), also with --ofx14 (OFX 1.4 has
    the suite): Lookup's describe lists its parametric param, the same in both hosts, and the default curves it set
    on the descriptor invert the colours ("When a new instance is made, it will have these curve values as a
    default", ofxParametricParam.h), alpha copied. The report lists the param, with a null value (hostDemo reports
    no curves). Without --parametric (as before #490), and with --ofx11 (OFX 1.1 has no parametric suite), Lookup
    has no param and copies its input."""
    parametric = "--parametric" in args
    descs = []
    for d_p, d in both(tmp_path / "describe", hosts, [*Q, *args, "-p", LOOKUP, "--describe", "d.json"]):
        if parametric and "needs a hostDemo built with OFX_HOSTSUPPORT_PARAMETRIC_EXAMPLE" in d_p.stderr:
            skip_or_fail("hostDemo is built without OFX_HOSTSUPPORT_PARAMETRIC_EXAMPLE")
        assert d_p.returncode == 0, d_p.stderr
        descs.append(strict_json((d / "d.json").read_text()))
    same_json(*[dict(x, plugin=dict(x["plugin"], filePath=os.path.realpath(x["plugin"]["filePath"]))) for x in descs])
    params = {x["name"]: x for x in descs[0]["contexts"]["OfxImageEffectContextFilter"]["params"]}
    p, report, outputs = compared_render(tmp_path / "render", hosts,
                                         ["-p", LOOKUP, "-d", "float", "--frames", "0", *args], {"Source": RGBA})
    assert p.returncode == 0, p.stderr
    one_view = "--ofx14" in args or "--ofx11" in args  # (one view: the views are an extension)
    out = outputs["out.0" if one_view else facts.stems("out")[0]]
    if not parametric:
        assert "lookup" not in params and "lookup" not in report["params"]
        if "--ofx11" in args:
            # (the input padded to the frame: no multi-resolution, test_ofx11.py)
            out = out[::-1][:RGBA.shape[0], :RGBA.shape[1]][::-1]  # bottom-up: the input is at the origin
        np.testing.assert_array_equal(out, RGBA)
        return
    assert params["lookup"]["type"] == "OfxParamTypeParametric"
    assert report["params"]["lookup"]["type"] == "OfxParamTypeParametric"
    assert report["params"]["lookup"]["value"] is None
    np.testing.assert_allclose(out[..., :3], 1. - RGBA[..., :3], atol=1e-6)
    np.testing.assert_array_equal(out[..., 3], RGBA[..., 3])


def test_parametric_ofx11_usage(tmp_path, hosts):
    """--parametric with --ofx11 (OFX 1.1 has no parametric parameters) is a usage error in both hosts, with the same
    message (#490)."""
    (s, _), (i, _) = both(tmp_path, hosts, [*Q, "--parametric", "--ofx11", "-p", LOOKUP])
    assert s.returncode == i.returncode == 1
    if "needs a hostDemo built with OFX_HOSTSUPPORT_PARAMETRIC_EXAMPLE" in s.stderr:
        skip_or_fail("hostDemo is built without OFX_HOSTSUPPORT_PARAMETRIC_EXAMPLE")
    assert errors(s)[:1] == errors(i)[:1] == [
        "Error: --parametric and --ofx11 can't be used together (OFX 1.1 has no parametric parameter suite)"]


def test_parametric_set_curves(tmp_path, hosts, facts):
    """-s name:c=x0,y0,... with --parametric sets the control points of curve c of a parametric param, in both hosts,
    with the same files, report and stdout: Lookup's red curve smooth through (0, 0), (0.5, 0.8), (1, 1) (0.45625 at
    0.25 and 0.95625 at 0.75, see HostSupport/python/tests/functional/test_parametric.py), green without points (the
    identity), blue one point (constant 0.25); alpha copied. Each assignment is followed by instanceChanged, whose
    report value is the points as given."""
    x = np.array([0., 0.25, 0.5, 0.75, 1.], np.float32)
    src = np.ones((2, len(x), 4), np.float32)
    src[..., :3] = x[None, :, None]
    sets = ["lookup:0=0.5,0.8,0,0,1,1", "lookup:1=", "lookup:2=0.3,0.25"]
    probe = both(tmp_path / "probe", hosts, [*Q, "--parametric", "-p", LOOKUP, "--query"])
    if "needs a hostDemo built with OFX_HOSTSUPPORT_PARAMETRIC_EXAMPLE" in probe[0][0].stderr:
        skip_or_fail("hostDemo is built without OFX_HOSTSUPPORT_PARAMETRIC_EXAMPLE")
    p, report, outputs = compared_render(tmp_path / "render", hosts,
                                         ["-p", LOOKUP, "-d", "float", "--frames", "0", "--parametric",
                                          *[a for v in sets for a in ("-s", v)]], {"Source": src})
    assert p.returncode == 0, p.stderr
    out = outputs[facts.stems("out")[0]]
    np.testing.assert_allclose(out[..., 0], np.broadcast_to([0., 0.45625, 0.8, 0.95625, 1.], (2, len(x))), atol=1e-6)
    np.testing.assert_array_equal(out[..., 1], src[..., 1])
    np.testing.assert_array_equal(out[..., 2], np.float32(0.25))
    np.testing.assert_array_equal(out[..., 3], src[..., 3])
    changed = [a for a in report["actions"] if a["action"] == "instanceChanged"]
    assert [(a["param"], a["value"]) for a in changed] == [("lookup", v.partition("=")[2]) for v in sets]


@pytest.mark.parametrize("assignment, message", [
    ("lookup=0,0,1,1", 'Error: parameter "lookup" has 3 curves: set one with lookup:CURVE=key,value,... (CURVE from 0 '
                       "to 2)"),
    ("lookup:3=0,0", 'Error: invalid curve in "lookup:3=0,0": parameter "lookup" has curves 0 to 2'),
    ("lookup:x=0,0", 'Error: invalid curve in "lookup:x=0,0": parameter "lookup" has curves 0 to 2'),
    ("lookup:0=0,0,1", 'Error: invalid value "0,0,1" for parameter "lookup" of type OfxParamTypeParametric'),
    ("lookup:0=0,nan", 'Error: invalid value "0,nan" for parameter "lookup" of type OfxParamTypeParametric'),
    ("lookup:0@1=0,0", 'Error: parameter "lookup" doesn\'t animate (OfxParamTypeParametric): no key at a time'),
], ids=["no-curve", "curve-out-of-range", "curve-not-a-number", "odd-values", "nan", "time"])
def test_parametric_set_curves_errors(tmp_path, hosts, assignment, message):
    """The errors of -s on a parametric param are the same in both hosts: a param of several curves needs one, the
    curve is an index from 0, the values are (x, y) pairs of finite decimals, and the curves don't animate."""
    (s, _), (i, _) = both(tmp_path, hosts, [*Q, "--parametric", "-p", LOOKUP, "--query", "-s", assignment])
    if "needs a hostDemo built with OFX_HOSTSUPPORT_PARAMETRIC_EXAMPLE" in s.stderr:
        skip_or_fail("hostDemo is built without OFX_HOSTSUPPORT_PARAMETRIC_EXAMPLE")
    assert s.returncode == i.returncode == 1, (s.stderr, i.stderr)
    assert errors(s)[:1] == errors(i)[:1] == [message]
