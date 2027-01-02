"""python -m ofxhost.hostdemo, hostDemo's command line in Python (on the ofxh module), against the hostDemo binary:
the same command lines (those of the plug-in repositories' test scripts) give the same exit status, the same output
files (byte for byte), the same --report (but the host name) and --describe JSON, and the same error messages. Each
run is a process, as the repositories' scripts run hostDemo. This is the consumers' command-line contract (#207,
#212). CI selects its GPU tests by name (-k gpu: every GPU test has "gpu" in its name) and by marker (-m opencl,
-m metal; the cuda ones never run in CI)."""

import json
import re
import subprocess
import sys

import numpy as np
import pytest

from hostdemo_helpers import (BASIC, CHOICES, GPUGAIN, INVERT, LOOKUP, NOISE, OPENGL, PROPTESTER, PYDIR, Q, RETIMER,
                              TESTER, both, compare, compared_render, encode_pfm, errors, normalized, output_files,
                              random_rgba, read_pfm, run, same_json, set_lines, skip_or_fail, strict_json)

RGBA, RGB, ALPHA = "OfxImageComponentRGBA", "OfxImageComponentRGB", "OfxImageComponentAlpha"
COLOUR_PLANE = "uk.co.thefoundry.OfxImagePlaneColour"
BACK_MOTION_PLANE = "uk.co.thefoundry.OfxImagePlaneBackMotionVector"


@pytest.mark.parametrize("args", [
    # openfx-misc rendertest.sh / smoketest.sh
    [*Q, "-p", INVERT, "-c", "filter", "-d", "float", "--format", "pfm", "-o", "out", "--report", "r.json",
     "-i", "Source=ramp"],
    [*Q, "-p", BASIC, "-m", "1", "-c", "general", "-d", "short", "--format", "pfm", "-o", "out", "--report", "r.json",
     "-i", "Source=checker:16", "-i", "Mask=solid:0.25,0.5,0.75,1", "--frames", "0,0.5", "--scale", "0.5",
     "scale=2", "-s", "scaleComponents=1"],
    [*Q, "-p", INVERT, "-d", "byte", "--format", "pfm", "-o", "out", "--report", "r.json", "--frames", "0",
     "--window", "100,50,300,250", "-i", "Source=file:in.pfm@10,20"],
    [*Q, "-p", INVERT, "--format", "pfm", "-o", "out", "--report", "r.json", "--window", "-90,-90,-10,-10"],
    [*Q, "-p", RETIMER, "-c", "general", "-d", "float", "--format", "pfm", "-o", "out", "--report", "r.json",
     "--frames", "0,1,2", "-i", "Source=ramp", "-s", "Speed@0=0.5", "-s", "Speed@2=1.5"],
    [*Q, "-p", TESTER, "-d", "float", "--format", "pfm", "-o", "out", "--report", "r.json", "--frames", "0",
     "-i", "Source=ramp", "-s", "analyseButton"],
    [*Q, "-p", CHOICES, "--format", "pfm", "-o", "out", "--report", "r.json", "--frames", "0", "-d", "float"],
    # an output with infinite values: null statistics in both reports
    [*Q, "-p", GPUGAIN, "--format", "pfm", "-o", "out", "--report", "r.json", "--frames", "0", "-d", "float",
     "-i", "Source=solid:3e38,0.5,0.25,1", "--window", "0,0,4,4", "scaleR=10"],
    # openfx-gmic render_plugins.py (the host arguments first)
    ["--ofx14", *Q, "--allow-unwritten", "--format", "pfm", "-d", "float", "-p", INVERT, "-c", "filter", "--frames",
     "0", "-o", "out", "--report", "r.json", "-i", "Source=file:in.pfm"],
    # openfx-io tests/hostdemo/run.sh, openfx-arena run.cmake: the default PPM output, the default input
    [*Q, "-p", INVERT, "-c", "filter", "-o", "out", "--report", "r.json"],
    [*Q, "-p", INVERT, "-c", "filter", "--frames", "0", "-o", "out", "-d", "float", "--report", "r.json"],
    # --components: an RGB output (Noise's rgbOutput, in a host that supports RGB), as PFM and PPM
    [*Q, "--components", "rgba,rgb,alpha", "-p", NOISE, "-c", "general", "-d", "float", "--format", "pfm", "-o",
     "out", "--report", "r.json", "--frames", "0", "-i", "Source=none", "rgbOutput=1"],
    [*Q, "--components", "rgb,rgba", "-p", NOISE, "-c", "general", "-o", "out", "--report", "r.json", "--frames",
     "0", "-i", "Source=none", "rgbOutput=1"],
], ids=["misc-invert", "misc-basic", "misc-file-window", "misc-window-outside", "misc-keys", "misc-button",
        "misc-choices", "inf", "gmic-ofx14", "io-ppm", "arena-ppm", "rgb-output-pfm", "rgb-output-ppm"])
def test_same_as_hostdemo(tmp_path, hosts, args):
    """The plug-in repositories' command lines (openfx-misc, openfx-gmic, openfx-io, openfx-arena; the ids name
    them) give the same exit status 0, files byte for byte, report and stdout with hostDemo and with python -m
    ofxhost.hostdemo: the consumers' contract (#212; inf: 2381af31; rgb-output: #366)."""
    rgb = np.random.default_rng(0).random((24, 32, 3), dtype=np.float32)
    s, i, sd, idir = compare(tmp_path, hosts, args, files=[("in.pfm", encode_pfm(rgb))])
    assert s.returncode == 0, s.stderr
    assert output_files(sd)


SET_LINE_CASES = [
    # values as given, key times as C++ ostream writes a double (6 significant digits, no ".0", "-0", exponents)
    (["-p", RETIMER, "-c", "general", "-s", "Speed=1.0", "-s", "Speed@1=2", "-s", "Speed@-0=0.5", "-s", "Speed@0.25=1",
      "-s", "Speed@1234567=1", "-s", "Speed@1e-7=1", "-s", "Speed@-2.5e10=3"],
     ["Set parameter Speed = 1.0", "Set a key of parameter Speed at 1 = 2", "Set a key of parameter Speed at -0 = 0.5",
      "Set a key of parameter Speed at 0.25 = 1", "Set a key of parameter Speed at 1.23457e+06 = 1",
      "Set a key of parameter Speed at 1e-07 = 1", "Set a key of parameter Speed at -2.5e+10 = 3"]),
    (["-p", TESTER, "-s", "analyseButton", "-s", "messageText=a = b"],
     ["Pressed button analyseButton", "Set parameter messageText = a = b"]),
    # a choice by index and by label, as given; a string choice that isn't one of its enums: the value stored (the
    # default)
    (["-p", CHOICES, "-s", "red_choice=2", "-s", "red_choice=red: lots", "-s", "blue_choice=blue_2"],
     ["Set parameter red_choice = 2", "Set parameter red_choice = red: lots", "Set parameter blue_choice = blue_0.0"]),
    (["--strchoice", "-p", CHOICES, "-s", "byid_animated@1=red_0.5"],
     ["Set a key of parameter byid_animated at 1 = red_0.5"]),
    (["--parametric", "-p", LOOKUP, "-s", "lookup:0=0.5,0.8,0,0,1,1", "-s", "lookup:1="],
     ["Set curve 0 of parameter lookup = 0.5,0.8,0,0,1,1", "Set curve 1 of parameter lookup = "]),
]


@pytest.mark.parametrize("args, lines", SET_LINE_CASES, ids=["keys", "button-string", "choices", "strchoice-key",
                                                             "curves"])
def test_set_lines(tmp_path, hosts, facts, args, lines):
    """Without --quiet, both hosts log each -s param on stderr with the same line (#580); --quiet (compare(), every
    other test) logs none."""
    if "--strchoice" in args and not facts.natron:
        pytest.skip("--strchoice needs OFX_EXTENSIONS_NATRON")
    (s, _), (i, _) = both(tmp_path, hosts, ["--no-std-paths", "--no-cache", "--frames", "0", "--query", *args])
    if "--parametric" in args and "needs a hostDemo built with OFX_HOSTSUPPORT_PARAMETRIC_EXAMPLE" in s.stderr:
        skip_or_fail("hostDemo is built without OFX_HOSTSUPPORT_PARAMETRIC_EXAMPLE")
    assert s.returncode == i.returncode == 0, (s.stderr, i.stderr)
    assert set_lines(s.stderr) == set_lines(i.stderr) == lines, (s.stderr, i.stderr)


def test_non_ascii_paths(tmp_path, hosts):
    """UTF-8 paths with non-ASCII characters (as Natron passes them) for an input file, the outputs, the report
    and --describe: both hosts read and write them, with the same files. On Windows, hostDemo takes its command
    line and opens its files as UTF-16 (openfx-arena#352); CI checks that in windows-hostdemo-smoke.sh, as this
    suite doesn't run on Windows."""
    rgb = np.random.default_rng(0).random((24, 32, 3), dtype=np.float32)
    name = "entrée-日本"
    runs = both(tmp_path, hosts, [*Q, "-p", INVERT, "-d", "float", "--format", "pfm", "--frames", "0", "-o", name,
                                  "--report", f"{name}.json", "-i", f"Source=file:{name}.pfm"],
                files=[(f"{name}.pfm", encode_pfm(rgb))])
    (s, sd), (i, idir) = runs
    for p, d in runs:
        assert p.returncode == 0, p.stderr
        assert any(f.startswith(f"{name}.0") for f in output_files(d))  # <name>.0[l|r].pfm
        assert (d / f"{name}.json").is_file()
    assert output_files(sd) == output_files(idir)
    same_json(*[normalized(strict_json((d / f"{name}.json").read_text(encoding="utf-8"))) for _, d in runs])
    for p, d in both(tmp_path / "describe", hosts, [*Q, "-p", INVERT, "--describe", f"{name}.json"]):
        assert p.returncode == 0, p.stderr
        assert (d / f"{name}.json").is_file()


def test_describe(tmp_path, hosts):
    """--describe gives the same JSON with both hosts (Basic, -m 1) (#207)."""
    (s, sd), (i, idir) = both(tmp_path, hosts, [*Q, "-p", BASIC, "-m", "1", "--describe", "d.json"])
    assert s.returncode == i.returncode == 0, (s.stderr, i.stderr)
    same_json(strict_json((sd / "d.json").read_text()), strict_json((idir / "d.json").read_text()))


@pytest.mark.parametrize("profile", [[], ["--ofx14"], ["--ofx11"]], ids=["default", "ofx14", "ofx11"])
def test_describe_choice_enums(tmp_path, hosts, profile):
    """--describe of ChoiceParams gives the same JSON with both hosts, in each profile. With --ofx14 and --ofx11 its
    Choice params have no choiceEnums (kOfxParamPropChoiceEnum is a Natron extension on them, OFX 1.5 has it on
    StrChoice params only), in builds with the extension too (#511)."""
    (s, sd), (i, idir) = both(tmp_path, hosts, [*Q, *profile, "-p", CHOICES, "--describe", "d.json"])
    assert s.returncode == i.returncode == 0, (s.stderr, i.stderr)
    d = strict_json((sd / "d.json").read_text())
    same_json(d, strict_json((idir / "d.json").read_text()))
    choices = [p for p in d["contexts"]["OfxImageEffectContextFilter"]["params"] if p["type"] == "OfxParamTypeChoice"]
    assert len(choices) == 4
    if profile:
        assert all(p["choiceEnums"] is None for p in choices), choices


@pytest.mark.parametrize("profile", [[], ["--ofx14"]], ids=["default", "ofx14"])
def test_opengl_describe(tmp_path, hosts, profile):
    """--opengl-describe: the host's kOfxImageEffectPropOpenGLRenderSupported is "true", which the OpenGL
    example (Examples/OpenGL) prints in its describe action; the same describe JSON with both hosts (#312)."""
    if not any(p.glob("example-OpenGL.ofx.bundle") for p in hosts.plugins):
        skip_or_fail("the OpenGL example (Examples/OpenGL, CMake builds) is not in the plug-in directories")
    (s, sd), (i, idir) = both(tmp_path, hosts,
                              [*Q, *profile, "--opengl-describe", "-p", OPENGL, "--describe", "d.json"])
    assert s.returncode == i.returncode == 0, (s.stderr, i.stderr)
    same_json(strict_json((sd / "d.json").read_text()), strict_json((idir / "d.json").read_text()))
    for p in (s, i):
        assert "Host has OpenGL render support: true" in p.stderr
        assert "Host has OpenGL render support: false" not in p.stderr


@pytest.mark.parametrize("args", [
    [*Q, "-p", "no.such.plugin", "--report", "r.json"],                  # a run error: the report is written
    [*Q, "-p", INVERT, "-c", "general", "--report", "r.json"],           # no general context
    [*Q, "-p", INVERT, "-i", "Nope=ramp", "--report", "r.json"],         # no such clip
    [*Q, "-p", INVERT, "-s", "nope=1", "--report", "r.json"],            # no such parameter
], ids=["plugin", "context", "clip", "param"])
def test_run_errors(tmp_path, hosts, args):
    """Run errors (no such plug-in, context, clip or parameter): exit status 1, the same Error lines, and the
    report written by both (#212)."""
    s, i, _, _ = compare(tmp_path, hosts, args)
    assert s.returncode == 1
    assert [x for x in s.stderr.splitlines() if x.startswith("Error")] == \
        [x for x in i.stderr.splitlines() if x.startswith("Error")]


def test_no_generator_context(tmp_path, hosts):
    """-c generator on a plug-in without that context (Invert: filter only) is a run error in both hosts: exit status
    1, the same Error line, which names the context, and the report written."""
    s, i, _, _ = compare(tmp_path, hosts, [*Q, "-p", INVERT, "-c", "generator", "--report", "r.json"])
    assert s.returncode == 1
    for p in (s, i):
        assert errors(p) == [f'Error: plug-in "{INVERT}" does not support the OfxImageEffectContextGenerator context.']


USAGE_ERRORS = [
    ["--frames", "0,0"], ["--frames", "0,x"], ["--frames", "1e-400"], ["--scale", "0"], ["--scale", "1,2"],
    ["--window", "1,1,1,1"],
    ["--format", "png"], ["-d", "half"], ["-c", "paint"], ["-m", "-1"], ["-i", "Source=bogus"], ["-i", "=ramp"],
    ["-i", "Source=ramp#rg"], ["-i", "Source=#rgb"], ["-i", "Source=ramp#rgb#alpha"],
    ["-i", "Source=ramp", "-i", "Source=none"], ["--report", "a.json", "--describe", "b.json"], ["--bogus"],
    # -i Clip@Plane=spec (checked as hostDemo checks it; refused without --multiplane)
    ["-i", "Source@Nope=ramp"], ["-i", "@BackMotionVector=ramp"], ["-i", "Source@BackMotionVector=none"],
    ["-i", "Source@BackMotionVector=bogus"], ["-i", "Source@BackMotionVector=ramp"],
    ["-i", "Source@BackMotionVector=ramp#rgb"], ["-i", "Source@StereoDisparityLeft=file:in.pfm#premult#alpha"],
    ["-i", "Source@StereoDisparityLeft=ramp", "-i", "Source@StereoDisparityLeft=checker:4"],
    ["-p"], ["--opengl-describe"], ["--opengl-describe", "--report", "r.json"],
    ["--components", "rgba,bogus"], ["--components", "rgb,rgb"], ["--components", ""], ["--components"],
    ["--components", "OfxImageComponentRGB"],
]
# (args, a text that both hosts' messages must have, or None)
USAGE_ERROR_CASES = [(a, None) for a in USAGE_ERRORS] + [
    # a plane's components are the plane's: no suffix (#330)
    (["-i", "Source@BackMotionVector=ramp#alpha"], "(a plane has no #rgb/#alpha/#rgba suffix)"),
]


@pytest.mark.parametrize("args, message", USAGE_ERROR_CASES, ids=[" ".join(a) for a, _ in USAGE_ERROR_CASES])
def test_usage_errors(tmp_path, hosts, args, message):
    """Command-line errors: exit status 1, hostDemo's message (its first line), no report; where a message text
    is given, both hosts' messages have it (#207; cases from #330, #331, #312, #366)."""
    (s, _), (i, _) = both(tmp_path, hosts, [*Q, *args])
    assert s.returncode == i.returncode == 1
    first = [x for x in s.stderr.splitlines() if x.startswith("Error")][:1]
    assert first and first == [x for x in i.stderr.splitlines() if x.startswith("Error")][:1]
    if message is not None:
        for p in (s, i):
            assert message in p.stderr


def test_components_cache_file(tmp_path, hosts):
    """hostDemo --components: a list other than the default gets its own plug-in cache file (#366)."""
    for comps, cache in (("rgba,alpha", "hostDemoPluginCache.xml"),
                         ("rgba,rgb,alpha", "hostDemoPluginCache-components-rgba-rgb-alpha.xml")):
        d = tmp_path / comps.replace(",", "-")
        d.mkdir()
        p = run([str(hosts.hostdemo), "--no-std-paths", "--quiet", "--components", comps, "-p", INVERT, "--describe",
                 "d.json"], d, hosts.env())
        assert p.returncode == 0, p.stderr
        assert sorted(x.name for x in d.glob("hostDemoPluginCache*.xml")) == [cache]


def test_multiplane(tmp_path, hosts, facts):
    """--multiplane: a multi-plane host with the Nuke extension (README.md), in both hosts; without it,
    both refuse it, at the option, before the errors of the next options (#331)."""
    colour = [*Q, "-p", INVERT, "-i", "Source=ramp", "--frames", "0", "--format", "pfm", "-o", "out", "--report",
              "r.json"]
    args = colour + ["--multiplane", "-i", "Source@BackMotionVector=solid:0.5,0.25,0,1"]
    if not facts.nuke:
        (s, sd), (i, idir) = both(tmp_path, hosts, args)
        assert s.returncode == i.returncode == 1
        assert "Error: --multiplane needs a hostDemo built with OFX_EXTENSIONS_NUKE" in s.stderr
        assert "Error: --multiplane needs a hostDemo built with OFX_EXTENSIONS_NUKE" in i.stderr
        assert not (sd / "r.json").exists() and not (idir / "r.json").exists()
        # (refused at the option, before the errors of the next options)
        (s, _), (i, _) = both(tmp_path / "order", hosts, [*Q, "--multiplane", "--frames", "0,0"])
        assert s.returncode == i.returncode == 1
        first = [x for x in s.stderr.splitlines() if x.startswith("Error")][:1]
        assert first == ["Error: --multiplane needs a hostDemo built with OFX_EXTENSIONS_NUKE"]
        assert first == [x for x in i.stderr.splitlines() if x.startswith("Error")][:1]
        return
    s, _, sd, _ = compare(tmp_path, hosts, args)
    assert s.returncode == 0, s.stderr
    r = json.loads((sd / "r.json").read_text())
    assert r["inputs"]["Source"]["planes"] == {"BackMotionVector": "solid:0.5,0.25,0,1"}
    assert r["clipPreferences"]["clips"]["Source"]["planesPresent"] == [COLOUR_PLANE,
                                                                        BACK_MOTION_PLANE]
    assert r["clipPreferences"]["clips"]["Output"]["planesPresent"] == [COLOUR_PLANE]
    for x in r["renders"]:
        # (Invert isn't multi-plane: the Support library's default, kOfxStatReplyDefault)
        assert x["clipComponents"] == {"ok": True, "status": "kOfxStatReplyDefault", "clips": {},
                                       "passThroughClip": None, "passThroughTime": None, "passThroughView": None}
        assert x["isIdentity"]["identityPlane"] is None and x["render"]["ok"]
    # the same files as without --multiplane (the colour plane)
    (p, pd), _ = both(tmp_path / "colour", hosts, colour)
    assert p.returncode == 0, p.stderr
    assert output_files(sd) == output_files(pd)


@pytest.mark.parametrize("args", [
    # planes of each kind, a file plane, at a render scale, two frames (and views): the planes are in the
    # report only (no sample plug-in fetches them, so they change no output file)
    [*Q, "--multiplane", "-p", INVERT, "-d", "float", "--format", "pfm", "-o", "out", "--report", "r.json",
     "--scale", "0.5", "-i", "Source=checker:8", "-i", "Source@StereoDisparityRight=ramp",
     "-i", "Source@ForwardMotionVector=file:in.pfm@4,2", "-i", "Source@StereoDisparityLeft=default",
     "-i", "Source@BackMotionVector=solid:0.5,-0.25,0,1"],
    # an identity (Basic's scale 1), a disconnected optional input (no plane present), the queries only
    [*Q, "--multiplane", "-p", BASIC, "-m", "1", "-c", "general", "--report", "r.json", "--query", "--frames", "0",
     "-i", "Mask=none", "-i", "Source@BackMotionVector=ramp", "scale=1"],
    # a run error: no such clip (the report is written)
    [*Q, "--multiplane", "-p", INVERT, "--report", "r.json", "-i", "Nope@BackMotionVector=ramp"],
], ids=["planes", "identity-query", "no-clip"])
def test_multiplane_same_as_hostdemo(tmp_path, hosts, facts, args):
    """--multiplane runs give the same files, report (inputs.planes, planesPresent, identityPlane,
    clipComponents), stdout and exit status in both hosts (#350)."""
    if not facts.nuke:
        pytest.skip("--multiplane needs OFX_EXTENSIONS_NUKE")
    rgb = np.random.default_rng(1).random((12, 16, 3), dtype=np.float32)
    s, i, _, _ = compare(tmp_path, hosts, args, files=[("in.pfm", encode_pfm(rgb))])
    assert [x for x in s.stderr.splitlines() if x.startswith("Error")] == \
        [x for x in i.stderr.splitlines() if x.startswith("Error")]
    assert s.returncode == (1 if "Nope@BackMotionVector=ramp" in args else 0), s.stderr


def test_multiplane_describe_and_usage(tmp_path, hosts, facts):
    """--multiplane --describe (the plug-in may describe itself differently to a multi-plane host), and
    --multiplane --ofx14, refused by both with hostDemo's message (#350)."""
    if not facts.nuke:
        pytest.skip("--multiplane needs OFX_EXTENSIONS_NUKE")
    (s, sd), (i, idir) = both(tmp_path, hosts,
                              [*Q, "--multiplane", "-p", BASIC, "-m", "1", "--describe", "d.json"])
    assert s.returncode == i.returncode == 0, (s.stderr, i.stderr)
    same_json(strict_json((sd / "d.json").read_text()), strict_json((idir / "d.json").read_text()))
    (s, _), (i, _) = both(tmp_path / "ofx14", hosts, [*Q, "--multiplane", "--ofx14"])
    assert s.returncode == i.returncode == 1
    first = [x for x in s.stderr.splitlines() if x.startswith("Error")][:1]
    assert first == ["Error: --multiplane and --ofx14 can't be used together (OFX 1.4 has no plane suite)"]
    assert first == [x for x in i.stderr.splitlines() if x.startswith("Error")][:1]


def test_ofx11_usage(tmp_path, hosts, facts):
    """--ofx11: both hosts refuse -d short (the profile has byte and float depths only), another profile, --multiplane,
    --gpu=opengl and --gpu=opencl with it, with the same errors (#351; its renders: test_ofx11.py). A build without
    the Nuke extension refuses --multiplane first, at the option, in both. In a build without OpenGL, hostDemo
    refuses --gpu=opengl as not built before the conflict, and ofxhost gives the conflict (it checks its build after
    the command line: a difference listed in the ofxhost README)."""
    conflict = "Error: --ofx11 can't be used with --ofx14, --multiplane, --opengl-describe or --gpu=opengl"
    for args, msg in ((["-d", "short"], "Error: -d short: the --ofx11 host only supports byte and float depths"),
                      (["--ofx14"], conflict),
                      (["--multiplane"], conflict if facts.nuke else
                       "Error: --multiplane needs a hostDemo built with OFX_EXTENSIONS_NUKE"),
                      (["--gpu=opencl"], "Error: --gpu=opencl can't be used with --ofx14 or --ofx11 (OpenCL render is "
                                         "OFX 1.5)")):
        (s, _), (i, _) = both(tmp_path / args[0].lstrip("-"), hosts, [*Q, "--ofx11", *args])
        assert s.returncode == i.returncode == 1
        assert errors(s)[:1] == errors(i)[:1] == [msg]
    (s, _), (i, _) = both(tmp_path / "gpu-opengl", hosts, [*Q, "--ofx11", "--gpu=opengl"])
    assert s.returncode == i.returncode == 1
    assert errors(i)[:1] == [conflict]
    assert errors(s)[:1] == [conflict if "opengl" in facts.gpu else
                             "Error: --gpu=opengl: hostDemo was built without OFX_HOSTSUPPORT_OPENGL"]


def test_help(tmp_path, hosts):
    """-h lists the options in both hosts' usage (#212)."""
    (s, _), (i, _) = both(tmp_path, hosts, ["-h"])
    assert s.returncode == i.returncode == 0
    for opt in ("-p id", "--format ppm|pfm", "--report file.json", "--describe file.json", "--ofx14", "--ofx11",
                "--opengl-describe", "--quiet", "#rgb, #alpha or #rgba", "--no-normalised-defaults",
                "--multiplane", "-i Clip@Plane=spec", "--components c,...", "--keep-components=WHICH", "--parametric",
                "--view-params", "--transform-edges=N", "[%x1,y1,x2,y2]", "--strchoice", "[~first,last]",
                "--unconnected-frame-range=X1,X2", "--nonfinite-inputs", "--par=X", "--threads N",
                "--field-order Clip=none|lower|upper", "--field-to-render none|both|lower|upper", "--setable-fielding",
                "--gpu-preference", "-s name[:c]=x0,y0,x1,y1,..."):
        assert opt in s.stdout and opt in i.stdout


TRANSFORM_EDGES_CONFLICT = ("Error: --transform-edges can't be used with --ofx14 or --ofx11 (the transform edges are "
                            "an extension)")


def test_transform_edges(tmp_path, hosts):
    """--transform-edges=N, the test hook of the plug-ins that read the folded edge handling of transforms
    (https://github.com/NatronGitHub/openfx-misc/issues/539), in both hosts: with 0, 1 and 2, the same exit status 0,
    files, report and stdout as each other and as without the option (the two image properties are advisory, and go
    only on the clips that set kFnOfxImageEffectCanTransform, which Invert's Source doesn't), and hostDemo's own
    plug-in cache file. Another value, and the option with --ofx14 or --ofx11, are the same usage errors in both. A
    build without the Natron extension refuses the option, in both. That the properties reach a plug-in:
    HostSupport/python/tests/functional/test_image_transform.py (ofxh and ofxhost)."""
    args = [*Q, "-p", INVERT, "-d", "float", "--format", "pfm", "-o", "out", "--report", "r.json", "--frames", "0",
            "-i", "Source=checker:8"]
    (s, _), (i, _) = both(tmp_path / "probe", hosts, [*Q, "--transform-edges=1", "-p", INVERT, "--query"])
    if s.returncode:
        assert errors(s)[:1] == errors(i)[:1] == [
            "Error: --transform-edges needs a hostDemo built with OFX_EXTENSIONS_NATRON"]
        return
    assert i.returncode == 0, i.stderr
    _, _, sd, _ = compare(tmp_path / "none", hosts, args)
    for n in ("0", "1", "2"):
        s, _, d, _ = compare(tmp_path / n, hosts, [f"--transform-edges={n}", *args])
        assert s.returncode == 0, s.stderr
        assert output_files(d) == output_files(sd)
        same_json(normalized(strict_json((d / "r.json").read_text())),
                  normalized(strict_json((sd / "r.json").read_text())))
    d = tmp_path / "cache"
    d.mkdir()
    p = run([str(hosts.hostdemo), "--no-std-paths", "--quiet", "--transform-edges=2", "-p", INVERT, "--describe",
             "d.json"], d, hosts.env())
    assert p.returncode == 0, p.stderr
    assert sorted(x.name for x in d.glob("hostDemoPluginCache*.xml")) == ["hostDemoPluginCache-transform-edges.xml"]
    for args, msg in ((["--transform-edges=3"], "Error: invalid --transform-edges=3, expected --transform-edges=0, "
                                                "1 or 2"),
                      (["--transform-edges="], "Error: invalid --transform-edges=, expected --transform-edges=0, "
                                               "1 or 2"),
                      (["--transform-edges=01"], "Error: invalid --transform-edges=01, expected --transform-edges=0, "
                                                 "1 or 2"),
                      (["--ofx14", "--transform-edges=0"], TRANSFORM_EDGES_CONFLICT),
                      (["--transform-edges=1", "--ofx11"], TRANSFORM_EDGES_CONFLICT)):
        (s, _), (i, _) = both(tmp_path / "usage" / "_".join(args).strip("-"), hosts, [*Q, *args])
        assert s.returncode == i.returncode == 1
        assert errors(s)[:1] == errors(i)[:1] == [msg]


STRCHOICE_CONFLICT = "Error: --strchoice can't be used with --ofx14 or --ofx11 (StrChoice params are OFX 1.5)"
# ChoiceParams' params of defineChoiceParamByID(): their option IDs (byid_animated animates)
BYID = {"byid_static": ["alpha_1", "alpha_0", "alpha: half"], "byid_animated": ["red_1", "red_0.5"]}


def test_strchoice(tmp_path, hosts):
    """--strchoice, the test hook of the plug-ins' choice params identified by option ID (#530), in both hosts:
    ChoiceParams' defineChoiceParamByID() params are StrChoice params with it (byid_animated, which animates, too) and
    Choice params without it, with the same describe JSON in both hosts. Set by option ID, they render the same files
    as the Choice params set by index, with the same report in both hosts, which gives their values as option IDs.
    byid_animated's keys (-s NAME@T=ID) render as the Choice param's keys by index, the report gives them (and the
    keyed values of each render) as option IDs, and the plug-in's own keys (byid_keys_test) are read back the same in
    both types (#513); byid_static, which doesn't animate, takes no key.
    hostDemo has its own plug-in cache file. --ofx14, --ofx11 and a build without the Natron extension refuse the
    option, with the same errors in both."""
    (s, _), (i, _) = both(tmp_path / "probe", hosts, [*Q, "--strchoice", "-p", CHOICES, "--query"])
    if s.returncode:
        assert errors(s)[:1] == errors(i)[:1] == [
            "Error: --strchoice needs a hostDemo built with OFX_EXTENSIONS_NATRON"]
        return
    assert i.returncode == 0, i.stderr
    for flag, type_ in (([], "OfxParamTypeChoice"), (["--strchoice"], "OfxParamTypeStrChoice")):
        (s, sd), (i, idir) = both(tmp_path / ("describe" + "".join(flag)), hosts,
                                  [*Q, *flag, "-p", CHOICES, "--describe", "d.json"])
        assert s.returncode == i.returncode == 0, (s.stderr, i.stderr)
        d = strict_json((sd / "d.json").read_text())
        same_json(d, strict_json((idir / "d.json").read_text()))
        params = {p["name"]: p for p in d["contexts"]["OfxImageEffectContextFilter"]["params"]}
        for name, ids in BYID.items():
            assert params[name]["type"] == type_, params[name]
            assert params[name]["choiceEnums"] == ids, params[name]
    args = [*Q, "-p", CHOICES, "-d", "float", "--format", "pfm", "-o", "out", "--report", "r.json", "--frames", "0",
            "-i", "Source=checker:8", "-s", "red_choice=2"]
    s, _, cd, _ = compare(tmp_path / "choice", hosts, [*args, "-s", "byid_static=2", "-s", "byid_animated=1"])
    assert s.returncode == 0, s.stderr
    s, _, sd, _ = compare(tmp_path / "strchoice", hosts,
                          ["--strchoice", *args, "-s", "byid_static=alpha: half", "-s", "byid_animated=red_0.5"])
    assert s.returncode == 0, s.stderr
    assert output_files(sd) == output_files(cd)
    report = strict_json((sd / "r.json").read_text())["params"]
    assert {n: (report[n]["type"], report[n]["value"]) for n in BYID} == {
        "byid_static": ("OfxParamTypeStrChoice", "alpha: half"), "byid_animated": ("OfxParamTypeStrChoice", "red_0.5")}
    # keys at 0 and 1 (frames 0 and 1): the same files as the Choice param's keys, by index
    keys = [*args, "--frames", "0,1"]
    s, _, cd, _ = compare(tmp_path / "choice-keys", hosts,
                          [*keys, "-s", "byid_animated@0=1", "-s", "byid_animated@1=0"])
    assert s.returncode == 0, s.stderr
    s, _, sd, _ = compare(tmp_path / "strchoice-keys", hosts,
                          ["--strchoice", *keys, "-s", "byid_animated@0=red_0.5", "-s", "byid_animated@1=red_1"])
    assert s.returncode == 0, s.stderr
    files = output_files(sd)
    assert files == output_files(cd)
    frame = {t: {f[len(f"out.{t}"):]: b for f, b in files.items() if f.startswith(f"out.{t}")} for t in (0, 1)}
    assert frame[0].keys() == frame[1].keys() and frame[0] != frame[1]  # (red half at 0, unchanged at 1)
    # the report (the same in both hosts, compare()) lists the keys as option IDs, where the Choice param's are
    # indices, and the keyed values of each render; byid_static, which doesn't animate, has no keys
    choice, strchoice = (strict_json((d / "r.json").read_text()) for d in (cd, sd))
    assert choice["params"]["byid_animated"]["keys"] == [[0, 1], [1, 0]]
    assert strchoice["params"]["byid_animated"]["keys"] == [[0, "red_0.5"], [1, "red_1"]]
    assert "keys" not in strchoice["params"]["byid_static"]
    assert {r["time"]: r["params"]["byid_animated"] for r in choice["renders"]} == {0: 1, 1: 0}
    assert {r["time"]: r["params"]["byid_animated"] for r in strchoice["renders"]} == {0: "red_0.5", 1: "red_1"}
    # the plug-in's keys (byid_keys_test), read back through the parameter suite: the same in both types
    for flag in ([], ["--strchoice"]):
        s, *_ = compare(tmp_path / ("plugin-keys" + "".join(flag)), hosts, [*flag, *args, "-s", "byid_keys_test"])
        assert s.returncode == 0, s.stderr
        assert "byid_animated: 2 keys; at -1, 0, 1, 2: 1, 1, 1, 0" in s.stdout
    # a StrChoice param that doesn't animate takes no key
    (s, _), (i, _) = both(tmp_path / "key", hosts, ["--strchoice", *args, "-s", "byid_static@0=alpha_0"])
    assert s.returncode == i.returncode == 1
    assert errors(s)[:1] == errors(i)[:1] == [
        'Error: parameter "byid_static" doesn\'t animate (OfxParamTypeStrChoice): no key at a time']
    d = tmp_path / "cache"
    d.mkdir()
    p = run([str(hosts.hostdemo), "--no-std-paths", "--quiet", "--strchoice", "-p", CHOICES, "--describe", "d.json"],
            d, hosts.env())
    assert p.returncode == 0, p.stderr
    assert sorted(x.name for x in d.glob("hostDemoPluginCache*.xml")) == ["hostDemoPluginCache-strchoice.xml"]
    for usage in (["--ofx14", "--strchoice"], ["--strchoice", "--ofx11"]):
        (s, _), (i, _) = both(tmp_path / "usage" / "_".join(usage).strip("-"), hosts, [*Q, *usage])
        assert s.returncode == i.returncode == 1
        assert errors(s)[:1] == errors(i)[:1] == [STRCHOICE_CONFLICT]


GPU_PREFERENCE_CONFLICT = ("Error: --gpu-preference can't be used with --ofx14 or --ofx11 (the property is an "
                           "extension)")


def _gpu_preference(path):
    """The gpuPreference flag of each context of a describe JSON (None: it has none)."""
    return {c["flags"].get("gpuPreference") for c in strict_json(path.read_text())["contexts"].values()}


def test_gpu_preference(tmp_path, hosts, facts):
    """--gpu-preference, the test hook of the plug-ins that have a GPU render only in a host that uses
    kNatronOfxImageEffectPropGPUPreference (ofxNatron.h), in both hosts: with it, the effects have the property,
    which the describe JSON gives as the plug-in set it (Tester: 2; Invert, which doesn't set it: 0); by default they
    don't, Tester's set fails, and the JSON has no such flag. The rest of the JSON is the same. --ofx14, --ofx11 and a
    build without the Natron extension refuse the option, with the same errors in both."""
    if not facts.natron:
        (s, _), (i, _) = both(tmp_path, hosts, [*Q, "--gpu-preference", "-p", TESTER, "--query"])
        assert s.returncode == i.returncode == 1
        assert errors(s)[:1] == errors(i)[:1] == [
            "Error: --gpu-preference needs a hostDemo built with OFX_EXTENSIONS_NATRON"]
        return
    for plugin, value in ((TESTER, 2), (INVERT, 0)):
        described = []
        for flag, expected in (([], None), (["--gpu-preference"], value)):
            (s, sd), (i, idir) = both(tmp_path / f"{plugin}{''.join(flag)}", hosts,
                                      [*Q, *flag, "-p", plugin, "--describe", "d.json"])
            assert s.returncode == i.returncode == 0, (s.stderr, i.stderr)
            for d in (sd, idir):
                assert _gpu_preference(d / "d.json") == {expected}, d
            described.append(strict_json((sd / "d.json").read_text()))
            same_json(described[-1], strict_json((idir / "d.json").read_text()))
        for c in described[1]["contexts"].values():
            del c["flags"]["gpuPreference"]
        same_json(*described)
    for usage in (["--ofx14", "--gpu-preference"], ["--gpu-preference", "--ofx11"]):
        (s, _), (i, _) = both(tmp_path / "usage" / "_".join(usage).strip("-"), hosts, [*Q, *usage])
        assert s.returncode == i.returncode == 1
        assert errors(s)[:1] == errors(i)[:1] == [GPU_PREFERENCE_CONFLICT]


def test_gpu_preference_cache_file(tmp_path, hosts, facts):
    """hostDemo --gpu-preference has its own plug-in cache file: runs with it, without it and with it again, in the
    same directory, each describe Tester as its host makes it, and only the option's cache has the property. (The
    Python host has no cache file.)"""
    if not facts.natron:
        pytest.skip("hostDemo was built without OFX_EXTENSIONS_NATRON (test_gpu_preference tests its refusal)")
    for flag, expected in ((["--gpu-preference"], 2), ([], None), (["--gpu-preference"], 2)):
        p = run([str(hosts.hostdemo), "--no-std-paths", "--quiet", *flag, "-p", TESTER, "--describe", "d.json"],
                tmp_path, hosts.env())
        assert p.returncode == 0, p.stderr
        assert _gpu_preference(tmp_path / "d.json") == {expected}, flag
    assert {x.name: "NatronOfxImageEffectPropGPUPreference" in x.read_text()
            for x in tmp_path.glob("hostDemoPluginCache*.xml")} == {
                "hostDemoPluginCache.xml": False, "hostDemoPluginCache-gpu-preference.xml": True}


FORMAT_CONFLICT = ("Error: a file input's %x1,y1,x2,y2 format can't be used with --ofx14 or --ofx11 (the clip format "
                   "is an extension)")


def test_file_format(tmp_path, hosts, facts):
    """file:in.pfm%x1,y1,x2,y2, the test hook that sets a file input's kOfxImageClipPropFormat (openfx-misc's tests
    of inputs whose format isn't their bounds), in both hosts: the same files, report (the spec as given) and stdout
    as each other, and the same files as without it (Invert doesn't read the format). The option with --ofx14 or
    --ofx11, an empty or out-of-range format, a "%..." before "@x1,y1" (then part of the file name) and a format on a
    plane are the same errors in both; a build without the Natron extension refuses it, in both (and the facts
    fixture, from --strchoice, not this option's answers, says which). That the Python host's value reaches HostSupport:
    HostSupport/python/tests/functional/test_image_transform.py; the output's, which follows it (#519), in both:
    test_hostdemo_renders.py's test_output_format."""
    files = [("in.pfm", encode_pfm(np.random.default_rng(0).random((24, 32, 3), dtype=np.float32)))]
    args = [*Q, "-p", INVERT, "-d", "float", "--format", "pfm", "-o", "out", "--report", "r.json", "--frames", "0",
            "--scale", "0.5"]
    (s, _), (i, _) = both(tmp_path / "probe", hosts, [*Q, "-p", INVERT, "--query", "-i", "Source=file:in.pfm%0,0,8,8"],
                          files)
    assert bool(s.returncode) == (not facts.natron), (s.stderr, facts)
    if s.returncode:
        assert errors(s)[:1] == errors(i)[:1] == [
            "Error: a file input's %x1,y1,x2,y2 format needs a hostDemo built with OFX_EXTENSIONS_NATRON"]
    else:
        assert i.returncode == 0, i.stderr
        _, _, sd, _ = compare(tmp_path / "none", hosts, [*args, "-i", "Source=file:in.pfm@3,4"], files)
        s, _, d, _ = compare(tmp_path / "format", hosts, [*args, "-i", "Source=file:in.pfm@3,4%-10,-20,300,200"], files)
        assert s.returncode == 0, s.stderr
        assert output_files(d) == output_files(sd)
        assert json.loads((d / "r.json").read_text())["inputs"]["Source"]["spec"] == "file:in.pfm@3,4%-10,-20,300,200"
        for p in ("--ofx14", "--ofx11"):
            (s, _), (i, _) = both(tmp_path / p.strip("-"), hosts, [*Q, p, "-i", "Source=file:in.pfm%0,0,8,8"], files)
            assert s.returncode == i.returncode == 1
            assert errors(s)[:1] == errors(i)[:1] == [FORMAT_CONFLICT]
    for k, spec in enumerate(("Source=file:in.pfm%0,0,0,8", "Source=file:in.pfm%0,0,1000001,8",
                              "Source=file:in.pfm%0,0,8,8@3,4", "Source@BackMotionVector=file:in.pfm%0,0,8,8")):
        (s, _), (i, _) = both(tmp_path / "errors" / str(k), hosts, [*Q, "-i", spec], files)
        assert s.returncode == i.returncode == 1
        assert errors(s)[:1] == errors(i)[:1] and errors(s), (s.stderr, i.stderr)
        assert ("invalid format" if k < 2 else "cannot open in.pfm%0,0,8,8" if k == 2 else
                "a plane has no %x1,y1,x2,y2 format") in errors(s)[0]


# test_frame_range*: spec~first,last and --unconnected-frame-range=X1,X2, the test hooks that set an input clip's frame
# range (kOfxImageEffectPropFrameRange; openfx-misc's tests of the plug-ins whose time domain depends on their inputs:
# https://github.com/NatronGitHub/openfx/issues/590), in both hosts: the Tester plug-in's time domain in the general
# context is the frame range of its optional Extra clip, connected or not, so the report shows it. Each case is one run
# of both hosts.
FRAME_RANGE_ARGS = [*Q, "-p", TESTER, "-c", "general", "-d", "float", "--format", "pfm", "-o", "out", "--report",
                    "r.json", "--frames", "0"]
# (spec of the Extra clip, its time domain, the extension it needs or None)
FRAME_RANGE_CASES = [("file:in.pfm", [0, 25], None), ("none", [0, 25], None), ("file:in.pfm~4,4", [4, 4], None),
                     ("file:in.pfm@3,4~-2.5,7", [-2.5, 7], None), ("ramp~2,9", [2, 9], None),
                     ("default~-1,1#rgb", [-1, 1], None), ("solid:1,0,0,1~0,3", [0, 3], None),
                     ("checker:4~1,2#alpha", [1, 2], None), ("rod:0,0,10,10~5,6", [5, 6], None),
                     ("file:in.pfm@1,1%0,0,40,30~1,2#premult", [1, 2], "natron")]
FRAME_RANGE_ERROR_CASES = [
    (["-i", "Extra=file:in.pfm~3,2"], "invalid frame range, expected ~first,last with first<=last", None),
    (["-i", "Extra=file:in.pfm~1,2,3"], "cannot open in.pfm~1,2,3", None),
    (["-i", "Extra=file:in.pfm~2,3@3,4"], "cannot open in.pfm~2,3", None),
    (["-i", "Extra=ramp~3,2"], "invalid frame range, expected ~first,last with first<=last", None),
    (["-i", "Extra=ramp~1,x"], "unknown input type", None),
    (["-i", "Extra=ramp#rgb~1,2"], "unknown input type", None),
    (["-i", "Extra=none~1,2"], "none has no ~first,last frame range (see --unconnected-frame-range)", None),
    (["--unconnected-frame-range=1"], "expected --unconnected-frame-range=X1,X2 (two finite numbers)", None),
    (["--unconnected-frame-range=0,nan"], "expected --unconnected-frame-range=X1,X2 (two finite numbers)", None),
    (["--multiplane", "-i", "Source@BackMotionVector=file:in.pfm~0,1"],
     "a plane has no ~first,last frame range (it has the frame range of its clip)", "nuke"),
    (["--multiplane", "-i", "Source@BackMotionVector=ramp~0,1"],
     "a plane has no ~first,last frame range (it has the frame range of its clip)", "nuke")]


def frame_range_files():
    """The input file of the test_frame_range* runs, (name, bytes) pairs."""
    return [("in.pfm", encode_pfm(np.random.default_rng(0).random((24, 32, 3), dtype=np.float32)))]


def time_domain(tmp_path, hosts, *more):
    """Run FRAME_RANGE_ARGS and more with both hosts (compare()), which must succeed: hostDemo's report and output
    files."""
    s, _, d, _ = compare(tmp_path, hosts, [*FRAME_RANGE_ARGS, *more], frame_range_files())
    assert s.returncode == 0, s.stderr
    return json.loads((d / "r.json").read_text()), output_files(d)


def skip_without(facts, extension):
    """Skip the test if the hosts were built without the extension it needs ("natron", "nuke" or None)."""
    if extension == "natron" and not facts.natron:
        pytest.skip("%x1,y1,x2,y2 needs OFX_EXTENSIONS_NATRON")
    if extension == "nuke" and not facts.nuke:
        pytest.skip("--multiplane needs OFX_EXTENSIONS_NUKE")


@pytest.mark.parametrize("spec, expected, extension", FRAME_RANGE_CASES, ids=[c[0] for c in FRAME_RANGE_CASES])
def test_frame_range(tmp_path, hosts, facts, spec, expected, extension):
    """The time domain with each input spec: by default 0 to 25; every spec but none takes a range (a file's before
    #premult, with %x1,y1,x2,y2 before it; the others' before #rgb). The report has the spec as given."""
    skip_without(facts, extension)
    r, _ = time_domain(tmp_path, hosts, "-i", f"Extra={spec}")
    assert r["timeDomain"]["range"] == expected
    assert r["inputs"]["Extra"]["spec"] == spec


def test_frame_range_same_renders(tmp_path, hosts):
    """A range changes no render: the file is the image at every time."""
    assert (time_domain(tmp_path / "range", hosts, "-i", "Extra=file:in.pfm@3,4~-2.5,7")[1]
            == time_domain(tmp_path / "shifted", hosts, "-i", "Extra=file:in.pfm@3,4")[1])


@pytest.mark.parametrize("connected", [False, True], ids=["unconnected", "connected"])
@pytest.mark.parametrize("value, expected", [("1,0", [1, 0]), ("0,0", [0, 0]), ("-10,1e3", [-10, 1000])],
                         ids=["1,0", "0,0", "-10,1e3"])
def test_unconnected_frame_range(tmp_path, hosts, value, expected, connected):
    """--unconnected-frame-range=X1,X2 sets an unconnected clip's range (X1>X2 is accepted: an empty range); a
    connected clip keeps its own."""
    r, _ = time_domain(tmp_path, hosts, "-i", "Extra=file:in.pfm~2,3" if connected else "Extra=none",
                       f"--unconnected-frame-range={value}")
    assert r["timeDomain"]["range"] == ([2, 3] if connected else expected)


@pytest.mark.parametrize("spec, expected", [("file:in.pfm~1,2", [1, 2]), ("none", [1, 0])], ids=["file", "none"])
@pytest.mark.parametrize("profile", ["--ofx14", "--ofx11"])
def test_frame_range_ofx14(tmp_path, hosts, profile, spec, expected):
    """--ofx14 and --ofx11 take both hooks (the frame range is core OFX)."""
    (s, sd), (i, idir) = both(tmp_path, hosts, [profile, *FRAME_RANGE_ARGS, "-i", f"Extra={spec}",
                                                "--unconnected-frame-range=1,0"], frame_range_files())
    assert s.returncode == i.returncode == 0, (s.stderr, i.stderr)
    for d in (sd, idir):
        assert json.loads((d / "r.json").read_text())["timeDomain"]["range"] == expected


@pytest.mark.parametrize("args, message, extension", FRAME_RANGE_ERROR_CASES,
                         ids=[" ".join(c[0]) for c in FRAME_RANGE_ERROR_CASES])
def test_frame_range_errors(tmp_path, hosts, facts, args, message, extension):
    """A range with first>last, on none or on a plane, a "~..." that isn't two numbers (part of a file name, or a bad
    spec) and a bad --unconnected-frame-range are the same errors in both."""
    skip_without(facts, extension)
    (s, _), (i, _) = both(tmp_path, hosts, [*Q, "-c", "general", *args], frame_range_files())
    assert s.returncode == i.returncode == 1
    assert errors(s)[:1] == errors(i)[:1] and errors(s), (s.stderr, i.stderr)
    assert message in errors(s)[0], errors(s)


def test_nonfinite_inputs(tmp_path, hosts, facts):
    """--nonfinite-inputs, the test hook that accepts inf and NaN in the input files (openfx-misc's tests of Merge on
    non-finite inputs: https://github.com/NatronGitHub/openfx/issues/591), in both hosts, with the same files,
    reports and errors. Without it such a file is refused. With it (wherever it is on the command line), Invert
    passes a NaN through and turns inf into -inf: the run succeeds, since only the output's own NaN, 0x7fc0cdcd,
    marks unwritten pixels. A file that holds a NaN with its payload, whatever the sign and the quiet bit, is
    refused (the input path's float to double to float conversion quiets a signalling NaN, a negation changes the
    sign: the plug-in would write the sentinel); another payload, quiet or signalling, is a value, with no warning
    from the Python host. A plug-in that writes nothing (propTester) still fails, with the sentinel named in
    the error, and with --allow-unwritten its pixels hold 0x7fc0cdcd."""
    a = np.random.default_rng(0).random((24, 32, 3), dtype=np.float32)
    a[0, 0, 0], a[5, 7, 1], a[10, 3, 2] = np.nan, np.inf, -np.inf
    files = [("in.pfm", encode_pfm(a))]
    args = [*Q, "-p", INVERT, "-d", "float", "--format", "pfm", "-o", "out", "--report", "r.json", "--frames", "0"]
    (s, _), (i, _) = both(tmp_path / "refused", hosts, [*args, "-i", "Source=file:in.pfm"], files)
    assert s.returncode == i.returncode == 1
    assert errors(s)[:1] == errors(i)[:1] and "is not finite" in errors(s)[0], (s.stderr, i.stderr)
    s, _, d, _ = compare(tmp_path / "accepted", hosts, [*args, "-i", "Source=file:in.pfm", "--nonfinite-inputs"], files)
    assert s.returncode == 0, s.stderr
    out = read_pfm(d / f"{facts.stems('out')[0]}.pfm")  # (top-down, as a)
    assert np.isnan(out[0, 0, 0]) and out[5, 7, 1] == -np.inf and out[10, 3, 2] == np.inf
    assert np.isnan(out).sum() == 1
    assert json.loads((d / "r.json").read_text())["renders"][0]["output"]["nan"] == 1
    nonfinite = [*args, "--nonfinite-inputs", "-i", "Source=file:in.pfm"]
    for bits in (0x7FC0CDCD, 0x7F80CDCD, 0xFFC0CDCD, 0xFF80CDCD):
        sentinel = a.copy()
        sentinel.view(np.uint32)[2, 1, 0] = bits
        (s, _), (i, _) = both(tmp_path / f"sentinel{bits:x}", hosts, nonfinite, [("in.pfm", encode_pfm(sentinel))])
        assert s.returncode == i.returncode == 1, hex(bits)
        assert errors(s)[:1] == errors(i)[:1], (s.stderr, i.stderr)
        assert ("is a NaN with the payload of the unwritten output pixels' NaN 0x7fc0cdcd (--nonfinite-inputs)"
                in errors(s)[0])
    for bits in (0x7FC0CDCC, 0x7F80CDCC):  # (another payload, quiet or signalling: a value)
        other = a.copy()
        other.view(np.uint32)[2, 1, 0] = bits
        s, i, d, _ = compare(tmp_path / f"other{bits:x}", hosts, nonfinite, [("in.pfm", encode_pfm(other))])
        assert s.returncode == 0, s.stderr
        assert "Warning" not in i.stderr, i.stderr  # (no numpy RuntimeWarning when a signalling NaN is quieted)
        assert errors(s) == errors(i), (s.stderr, i.stderr)
        assert json.loads((d / "r.json").read_text())["renders"][0]["output"]["nan"] == 2
    unwritten = [*Q, "-p", PROPTESTER, "-d", "float", "--format", "pfm", "-o", "p", "--frames", "0",
                 "--nonfinite-inputs"]
    (s, _), (i, _) = both(tmp_path / "unwritten", hosts, unwritten)
    assert s.returncode == i.returncode == 1
    assert errors(s) == errors(i), (s.stderr, i.stderr)
    assert "pixels were not written by the plug-in (they hold the NaN 0x7fc0cdcd)" in errors(s)[0]
    _, _, d, _ = compare(tmp_path / "allowed", hosts, [*unwritten, "--allow-unwritten"], report=False)
    data = (d / f"{facts.stems('p')[0]}.pfm").read_bytes()
    assert set(np.frombuffer(data[-4096:], "<u4")) == {0x7FC0CDCD}


def test_par(tmp_path, hosts):
    """--par=X, the test hook that sets the pixel aspect ratio of the project and of every clip and image (openfx-misc's
    tests of ScreenKeyer at a PAR of 2: https://github.com/NatronGitHub/openfx/issues/591), in both hosts, with the
    same files and reports: every clip gets it in the clip preferences, a file input's RoD is its pixels at that PAR,
    the renders are in pixels at that PAR, and the default input's format is 768/X pixels wide. Also with --ofx14 and
    --ofx11 (one PAR for all clips is core OFX). The bounds 0.01 and 100 are accepted; X out of them (so that the
    default format's width stays an int), or not a number, are the same errors in both."""
    files = [("in.pfm", encode_pfm(np.random.default_rng(0).random((24, 32, 3), dtype=np.float32)))]
    args = [*Q, "-p", TESTER, "-d", "float", "--format", "pfm", "-o", "out", "--report", "r.json", "--frames", "0",
            "-i", "Source=file:in.pfm@3,4", "--par=2"]
    s, _, d, _ = compare(tmp_path / "par", hosts, args, files)
    assert s.returncode == 0, s.stderr
    r = json.loads((d / "r.json").read_text())
    clips = r["clipPreferences"]["clips"]
    assert {c["pixelAspectRatio"] for c in clips.values()} == {2}, clips
    if clips["Extra"]["format"] is not None:  # (the Natron extension)
        assert clips["Extra"]["format"] == [0, 0, 384, 576]
    for x in r["renders"]:
        assert x["inputs"]["Source"]["regionOfDefinition"] == [6, 4, 70, 28]
        assert x["renderWindow"] == x["output"]["bounds"] == [3, 4, 35, 28]
    for p in ("--ofx14", "--ofx11"):
        s, _, d, _ = compare(tmp_path / p.strip("-"), hosts, [p, *args], files)
        assert s.returncode == 0, s.stderr
        assert json.loads((d / "r.json").read_text())["clipPreferences"]["clips"]["Source"]["pixelAspectRatio"] == 2
    for value, width in (("0.01", 76800), ("100", 8)):
        s, _, d, _ = compare(tmp_path / f"bound{value}", hosts,
                             [*Q, "-p", TESTER, "-c", "general", "--report", "r.json", "--query", f"--par={value}"])
        assert s.returncode == 0, s.stderr
        extra = json.loads((d / "r.json").read_text())["clipPreferences"]["clips"]["Extra"]
        assert extra["pixelAspectRatio"] == float(value)
        if extra["format"] is not None:  # (the Natron extension)
            assert extra["format"] == [0, 0, width, 576]
    for k, value in enumerate(("0", "-1", "0.0099", "100.01", "1e-9", "1e300", "nan", "x", "")):
        (s, _), (i, _) = both(tmp_path / "errors" / str(k), hosts, [*Q, f"--par={value}"])
        assert s.returncode == i.returncode == 1
        assert errors(s)[:1] == errors(i)[:1] == [f"Error: invalid --par={value}, expected --par=X with 0.01<=X<=100"]


MULTITHREAD = "net.sf.openfx.MultiThreadTestPlugin"  # (Support/Plugins/MultiThread)


def test_threads(tmp_path, hosts):
    """--threads N, the test hook that sets the thread count of the multi-thread suite (default 1), in both hosts:
    MultiThreadTest sees N CPUs (multiThreadNumCPUs(), its BeginSequenceRender log) and renders on N threads
    through the Support library's OFX::MultiThread::Processor (its render log), and its image is the same with 1 and
    4 threads; a value that isn't an integer from 1 to the largest unsigned int is a usage error."""
    source = random_rgba(16, 24)
    images = {}
    for n in (1, 4):
        p, r, images[n] = compared_render(tmp_path / f"threads{n}", hosts,
                                          ["-p", MULTITHREAD, "--frames", "0", "-s", "supportProcessor=1",
                                           "--threads", str(n)], {"Source": source})
        assert p.returncode == 0, p.stderr
        texts = [m["text"] for m in r["messages"]]
        assert f"MultiThreadTest: BeginSequenceRender: {n} CPUs" in texts, texts
        assert f"MultiThreadTest: {n} threads" in texts, texts
    assert images[1].keys() == images[4].keys() and images[1]
    for stem, image in images[1].items():
        assert np.array_equal(image, images[4][stem]), stem
    for k, value in enumerate(("0", "-1", "+2", "1.5", "x", "", "4294967296", "99999999999")):
        (s, _), (i, _) = both(tmp_path / "errors" / str(k), hosts, [*Q, "--threads", value])
        assert s.returncode == i.returncode == 1
        assert errors(s)[:1] == errors(i)[:1] == \
            [f'Error: invalid thread count "{value}", expected --threads N with 1<=N<=4294967295']


def test_threads_clamped(tmp_path, hosts):
    """--threads 4294967295, the largest count, gives 1024 threads in both hosts (MultiThreadTest sees 1024 CPUs),
    and the render finishes: the suite allocated memory for every thread first, until the machine swapped. (It
    starts 1024 threads in each host: a few seconds.)"""
    p, r, _ = compared_render(tmp_path / "threadsmax", hosts,
                              ["-p", MULTITHREAD, "--frames", "0", "--threads", "4294967295"],
                              {"Source": random_rgba(16, 24)})
    assert p.returncode == 0, p.stderr
    assert "MultiThreadTest: BeginSequenceRender: 1024 CPUs" in [m["text"] for m in r["messages"]]


@pytest.mark.parametrize("keep", ["0", "1"])
def test_keep_loaded(tmp_path, hosts, keep):
    """OFX_HOSTDEMO_KEEP_LOADED=1 (ofxh.init(keep_loaded=True)): the scanned plug-in stays loaded, so its
    first use sends no second Load and Describe, as hostDemo (with the plug-in cache: test_hostdemo_alone.py's
    test_load_describe_unload) (#212)."""
    (s, _), (i, _) = both(tmp_path, hosts, [*Q, "-p", PROPTESTER, "--describe", "d.json"],
                          OFX_PROPTESTER_TRACE="1", OFX_HOSTDEMO_KEEP_LOADED=keep)
    assert s.returncode == i.returncode == 0, (s.stderr, i.stderr)

    def trace(p):
        return re.findall(r"propTester: OfxAction([A-Za-z]*)", p.stdout + p.stderr)
    expected = ["Load", "Describe", "Unload"] if keep == "1" else ["Load", "Describe", "Unload"] * 2
    assert trace(s) == expected
    assert trace(i) == expected


@pytest.mark.parametrize("plugin, spec", [(INVERT, "ramp#rgb"), (GPUGAIN, "ramp#rgb"),
                                          (INVERT, "file:in.pfm#premult#rgb"), (INVERT, "ramp#rgba"),
                                          (INVERT, "checker:8#alpha"), (INVERT, "file:in.pfm#alpha")])
def test_components_suffix(tmp_path, hosts, plugin, spec):
    """-i Clip=spec#rgb|#alpha|#rgba: the input's unmapped components; the clip preferences map them to the
    clip's (Invert: RGBA or Alpha; GPUGain also RGB). With an Alpha input, HostSupport's default output is
    Alpha (#332), so Invert renders it. The command-line path of the components (#212; cases from #332, #371)."""
    rgb = np.random.default_rng(0).random((24, 32, 3), dtype=np.float32)
    args = [*Q, "-p", plugin, "-i", f"Source={spec}", "--frames", "0", "-d", "float", "--format", "pfm", "-o", "out",
            "--report", "r.json"]
    s, _, sd, _ = compare(tmp_path, hosts, args, files=[("in.pfm", encode_pfm(rgb))])
    alpha = spec.endswith("#alpha")
    assert s.returncode == 0, s.stderr
    r = json.loads((sd / "r.json").read_text())
    if alpha:
        assert r["clipPreferences"]["clips"]["Output"]["components"] == ALPHA
    comps = {"rgb": RGB, "alpha": ALPHA}.get(spec.rpartition("#")[2],
                                                                                      RGBA)
    assert r["inputs"]["Source"] == dict(r["inputs"]["Source"], spec=spec, unmappedComponents=comps)
    if (plugin, spec) == (INVERT, "ramp#rgb"):  # (an RGBA clip, opaque input: the inverted alpha is 0)
        alphas = sorted(sd.glob("out.0*.alpha.pfm"))  # (out.0l and out.0r: two views)
        assert alphas and all(np.all(read_pfm(a) == 0.) for a in alphas)


@pytest.mark.parametrize("extra", [[], ["--ofx14"]])
def test_no_normalised_defaults(tmp_path, hosts, extra):
    """--no-normalised-defaults: the Tester's widgetPos (normalised default 0.5, 0.5) keeps its default as is,
    in canonical coordinates; without it, the default is the middle of the project; with --ofx14 too (#330)."""
    args = [*Q, *extra, "-p", TESTER, "--query", "--frames", "0", "--report", "r.json"]
    values = []
    for opts in ([], ["--no-normalised-defaults"]):
        s, _, sd, _ = compare(tmp_path / str(len(opts)), hosts, args + opts)
        assert s.returncode == 0, s.stderr
        values.append(json.loads((sd / "r.json").read_text())["params"]["widgetPos"]["value"])
    assert values == [[384., 288.], [0.5, 0.5]]


@pytest.mark.parametrize("keep, output", [(None, RGB), ("output", RGBA), ("all", RGBA), ("inputs", RGB)])
def test_keep_components(tmp_path, hosts, keep, output):
    """--keep-components=output|inputs|all (a host that ignores the components a plug-in requests,
    openfx-misc#487): Noise asks for an RGB output (rgbOutput, in a host that supports RGB); with output or all, the
    output keeps HostSupport's default, RGBA (no connected input), and the rendered image and the report say so;
    inputs leaves the output's request applied. The same files, report and stdout with both hosts."""
    args = [*Q, "--components", "rgba,rgb,alpha", "-p", NOISE, "-c", "general", "-d", "float", "--format", "pfm",
            "-o", "out", "--report", "r.json", "--frames", "0", "-i", "Source=none", "rgbOutput=1"]
    p, _, sd, _ = compare(tmp_path, hosts, [*([f"--keep-components={keep}"] if keep else []), *args])
    assert p.returncode == 0, p.stderr
    r = json.loads((sd / "r.json").read_text())
    assert r["clipPreferences"]["clips"]["Output"]["components"] == output
    assert {render["output"]["comps"] for render in r["renders"]} == {"RGBA" if output == RGBA else "RGB"}


@pytest.mark.parametrize("keep, source, output, status", [(None, RGBA, RGBA, 0), ("inputs", ALPHA, RGBA, 1),
                                                           ("all", ALPHA, ALPHA, 0), ("output", RGBA, ALPHA, 1)])
def test_keep_input_components(tmp_path, hosts, keep, source, output, status):
    """--keep-components and the inputs (openfx-misc#487), the same with both hosts: Basic's rgbaSource asks for its
    Alpha Source and its output to be mapped to RGBA. With inputs or all, the Source keeps its Alpha; with output or
    all, the output keeps HostSupport's default, Alpha. The report gives the components the plug-in got; where they
    differ, Basic, which checks that its Source image matches its output, fails its render, as the plug-ins of
    openfx-misc#487.
    (Source is mandated, so HostSupport's default is already its source's components: the branch for an optional
    input next to inputs of other components is covered by openfx-misc's Merge test, openfx-misc#487.)"""
    args = [*Q, "-p", BASIC, "-m", "1", "-c", "general", "-d", "float", "--format", "pfm", "-o", "out", "--report",
            "r.json", "--frames", "0", "-i", "Source=ramp#alpha", "-i", "Mask=none", "rgbaSource=1", "scale=0.5"]
    p, _, sd, _ = compare(tmp_path, hosts, [*([f"--keep-components={keep}"] if keep else []), *args])
    assert p.returncode == status, p.stderr
    r = json.loads((sd / "r.json").read_text())
    clips = r["clipPreferences"]["clips"]
    assert (clips["Source"]["components"], clips["Output"]["components"]) == (source, output)
    assert [m["text"] for m in r["messages"]] == (["The source and output images differ in depth or components"]
                                                  if status else [])


def _clip_preferences_warnings(p: subprocess.CompletedProcess) -> list[str]:
    """HostSupport's warnings about the ignored clip preferences requests, in a run's stderr."""
    return [x for x in p.stderr.splitlines() if "kOfxImageEffectActionGetClipPreferences in" in x]


def test_output_frame_rate_needs_setable_frame_rate(tmp_path, hosts):
    """hostDemo's kOfxImageEffectPropSetableFrameRate is 0, "in which case the plugin may not change the frame rate of
    the output clip" (ofxImageEffect.h): Tester's forceOutputFrameRateTest sets 50, HostSupport keeps the default, 25,
    and prints one warning, the same in both hosts (with 1: HostSupport/python/tests/regression/
    test_output_frame_rate.py)."""
    s, i, sd, _ = compare(tmp_path, hosts, [*Q, "-p", TESTER, "--frames", "0", "--report", "r.json", "-o", "out",
                                            "-s", "forceOutputFrameRateTest=50"])
    assert s.returncode == 0, s.stderr
    assert json.loads((sd / "r.json").read_text())["clipPreferences"]["outputFrameRate"] == 25
    warning = (f"OFX: warning: {TESTER} 1.0: kOfxImageEffectActionGetClipPreferences: the host's "
               'kOfxImageEffectPropSetableFrameRate is 0, "the plugin may not change the frame rate of the output '
               'clip" (ofxImageEffect.h), ignored: kOfxImageEffectPropFrameRate 50')
    warnings = [[x for x in p.stderr.splitlines() if "kOfxImageEffectPropSetableFrameRate" in x] for p in (s, i)]
    assert warnings[0] == warnings[1] == [warning], (s.stderr, i.stderr)


@pytest.mark.parametrize("requested", [False, True], ids=["default", "requested"])
@pytest.mark.parametrize("source, extra, output", [("ramp#alpha", "ramp", ALPHA), ("ramp#alpha", "none", ALPHA),
                                                   ("ramp", "ramp#alpha", RGBA)])
def test_filter_output_components(tmp_path, hosts, source, extra, output, requested):
    """In the filter context, the Output components are the Source's, whatever the other (optional) inputs ("a
    plugin cannot change the component type of the *Output* clip, it will always be the same as the *Source* clip",
    ofxImageEffectContexts.rst): the Tester's optional Extra, RGBA, leaves an Alpha Source's Output Alpha. When
    requested (Tester's clipPreferencesRequest, which asks for Alpha on Source, Extra and Output), the Source and the
    Output keep their components ("mandated input clips cannot have their component types remapped, nor can the
    output", ofxClipPreferences.rst), and an RGBA Source gives one warning that names the two ignored requests;
    the optional Extra gets Alpha. Before #568, the Output and the Source got Alpha. The same in both hosts
    (HostSupport's setDefaultClipPreferences() and getClipPreferences())."""
    args = [*Q, "-p", TESTER, "-c", "filter", "--query", "--frames", "0", "--report", "r.json",
            "-i", f"Source={source}", "-i", f"Extra={extra}", *(["clipPreferencesRequest=1"] if requested else [])]
    s, i, sd, _ = compare(tmp_path, hosts, args)
    assert s.returncode == 0, s.stderr
    clips = json.loads((sd / "r.json").read_text())["clipPreferences"]["clips"]
    assert clips["Output"]["components"] == output
    assert clips["Source"]["components"] == output  # (the Source's own components)
    if requested and extra != "none":
        assert clips["Extra"]["components"] == ALPHA
    warnings = _clip_preferences_warnings(s)
    assert warnings == _clip_preferences_warnings(i)
    if requested and output != ALPHA:
        assert len(warnings) == 1 and " in OfxImageEffectContextFilter: " in warnings[0], s.stderr
        assert warnings[0].endswith(f"ignored: OfxImageClipPropComponents_Output {ALPHA}; "
                                    f"OfxImageClipPropComponents_Source {ALPHA};"), warnings[0]
    else:
        assert not warnings, s.stderr


@pytest.mark.parametrize("context, output", [("generator", RGBA), ("general", RGB)])
def test_generator_output_components(tmp_path, hosts, context, output):
    """In the generator context, "a plugin cannot change the component type of the *Output* clip"
    (ofxImageEffectContexts.rst): Noise's rgbOutput asks for an RGB Output, in a host that supports RGB; the Output
    keeps HostSupport's default, RGBA (no connected input), the rendered image too, and one warning names the
    ignored request. In the general context ("no constraints"), the Output gets RGB, with no warning. Before #568,
    the generator context gave RGB too. The same files, report and warnings with both hosts."""
    args = [*Q, "--components", "rgba,rgb,alpha", "-p", NOISE, "-c", context, "-d", "float", "--format", "pfm",
            "-o", "out", "--report", "r.json", "--frames", "0", "-i", "Source=none", "rgbOutput=1"]
    s, i, sd, _ = compare(tmp_path, hosts, args)
    assert s.returncode == 0, s.stderr
    r = json.loads((sd / "r.json").read_text())
    assert r["clipPreferences"]["clips"]["Output"]["components"] == output
    assert {render["output"]["comps"] for render in r["renders"]} == {"RGBA" if output == RGBA else "RGB"}
    warnings = _clip_preferences_warnings(s)
    assert warnings == _clip_preferences_warnings(i)
    if context == "generator":
        assert len(warnings) == 1 and " in OfxImageEffectContextGenerator: " in warnings[0], s.stderr
        assert warnings[0].endswith(f"ignored: OfxImageClipPropComponents_Output {RGB};"), warnings[0]
    else:
        assert not warnings, s.stderr


def test_keep_components_usage(tmp_path, hosts):
    """--keep-components: both hosts refuse a value other than output, inputs or all with the same error (test_help
    checks the -h lines)."""
    for bad in ("--keep-components=", "--keep-components=Output"):
        (s, _), (i, _) = both(tmp_path / bad.replace("=", "-"), hosts, [*Q, bad, "-p", NOISE])
        assert s.returncode == i.returncode == 1
        assert errors(s)[:1] == errors(i)[:1] == [
            f"Error: invalid {bad}, expected --keep-components=output, inputs or all"]


def test_entry_points(tmp_path, hosts):
    """python -m ofxhost.hostdemo ... and the hostdemo-inprocess script are the same: the consumers' entry points
    (#212)."""
    env = hosts.env(OFXHOST_PYTHON=sys.executable)
    # (the script isn't wrapped: OFX_TEST_CHILD_WRAPPER's lldb runs binaries, not shell scripts, #472)
    for cmd, wrap in (([sys.executable, "-m", "ofxhost.hostdemo"], True), ([str(PYDIR / "hostdemo-inprocess")], False)):
        p = run(cmd + [*Q, "-p", INVERT, "--frames", "0", "-o", "e", "--report", "r.json"], tmp_path, env, wrap=wrap)
        assert p.returncode == 0, p.stderr
        files = sorted(tmp_path.glob("e.0*.ppm"))  # (e.0.ppm, or e.0l.ppm and e.0r.ppm with two views)
        assert files and all(f.stat().st_size > 0 for f in files)
        assert json.loads((tmp_path / "r.json").read_text())["ok"] is True
        for f in files:
            f.unlink()


# --- --gpu: the helpers -----------------------------------------------------------------------

def _renders(d):
    return [r["render"] for r in strict_json((d / "r.json").read_text())["renders"]]


def _flags(d, key):
    """The (key, cpuRetry, ok) of the renders (one per view: two in Nuke or Vegas builds); key: the GPU API's
    flag in the report's render records ("openGL", "openCL", "metal", "cuda")."""
    return {(r[key], r["cpuRetry"], r["ok"]) for r in _renders(d)}


def _sections(stdout):
    """--gpu-devices' output: {heading: its lines} (KeyError None if a line comes before the first heading)."""
    sections: dict = {}
    heading = None
    for line in stdout.splitlines():
        if line.startswith(" ") or "\t" in line:
            sections[heading].append(line)
        else:
            heading = line
            sections[heading] = []
    return sections


def _gpu_devices(tmp_path, hosts, cmd):
    """The --gpu-devices sections (_sections()) of one host's command cmd."""
    d = tmp_path / "devices"
    d.mkdir()
    p = run(cmd + ["--gpu-devices"], d, hosts.env())
    assert p.returncode == 0, p.stderr
    return _sections(p.stdout)


def _first_pfm(d):
    """The first output's colour file (out.0.pfm, or out.0l.pfm with two views)."""
    return sorted(p for p in d.glob("out.0*.pfm") if ".alpha." not in p.name)[0]


# --- --gpu=opengl ------------------------------------------------------------------------------

def _need_opengl(tmp_path, hosts, facts):
    """--gpu=opengl renders with OpenGL here: hostDemo was built with OFX_HOSTSUPPORT_OPENGL (else skip;
    OFXH_REQUIRE_OPENGL=1, which build.yml sets: fail; test_build_facts.py checks that the Python host was too), the
    GPUGain and OpenGL examples are built, and hostDemo gets an OpenGL context (else skip; OFXH_REQUIRE=1: fail)."""
    why = None
    var = "OFXH_REQUIRE"
    if "opengl" not in facts.gpu:
        why, var = "hostDemo was built without OFX_HOSTSUPPORT_OPENGL", "OFXH_REQUIRE_OPENGL"
    elif not any(p.glob("example-OpenGL.ofx.bundle") for p in hosts.plugins):
        why = "the OpenGL example (Examples/OpenGL, CMake builds) is not in the plug-in directories"
    else:
        probe = tmp_path / "probe"
        probe.mkdir()
        p = run([str(hosts.hostdemo), *Q, "--gpu=opengl", "-p", INVERT, "--frames", "0", "-o", "probe"], probe,
                hosts.env())
        if p.returncode != 0 or "no OpenGL context" in p.stderr:
            why = (p.stderr.strip().splitlines() or ["hostDemo --gpu=opengl failed"])[0]
    if why:
        skip_or_fail(why, var)


@pytest.mark.parametrize("source,scale,gl", [("checker:5", "0.5", True), ("solid:4,3,0.25,1", "0.5", True),
                                             ("checker:5", "2", False)], ids=["opengl", "above-1", "cpu-retry"])
def test_gpu_gpugain(tmp_path, hosts, facts, source, scale, gl):
    """--gpu=opengl with GPUGain ("true": OpenGL with a CPU path): with a scale in [0, 1], its
    fixed-function OpenGL render gives the CPU render's pixels; with scale 2 it returns
    kOfxStatGPURenderFailed, and the host renders again on the CPU ("the host should retry the render
    with OpenGL rendering disabled", ofxGPURender.h). Values above 1 aren't clamped, in the source or
    after the modulation (float targets: (4, 3) times 0.5 is (2, 1.5)). Both hosts give the same
    report and files (#367)."""
    _need_opengl(tmp_path, hosts, facts)
    args = ["-p", GPUGAIN, "-d", "float", "-i", f"Source={source}", f"scale={scale}", "--frames", "0",
            "--window", "0,0,64,48", "--format", "pfm", "-o", "out", "--report", "r.json"]
    _, _, sd, idir = compare(tmp_path / "gpu", hosts, [*Q, "--gpu=opengl", *args])
    assert _flags(sd, "openGL") == {(gl, not gl, True)}
    _, _, cd, _ = compare(tmp_path / "cpu", hosts, [*Q, *args])
    assert "openGL" not in _renders(cd)[0]
    assert output_files(sd) == output_files(cd)  # the OpenGL render's pixels are the CPU render's


@pytest.mark.parametrize("depth", ["byte", "short", "float"])
@pytest.mark.parametrize("spec", ["ramp", "ramp#alpha"], ids=["rgba", "alpha"])
def test_gpu_gpugain_formats(tmp_path, hosts, facts, depth, spec):
    """--gpu=opengl with GPUGain at each depth, RGBA and Alpha (the OpenGL textures of HostSupport): the
    OpenGL render gives the CPU render's pixels, to a step of the depth. GPUGain's kOfxOpenGLPropPixelDepth
    is float, so the host loads the source as a float texture and converts the float output texture to the
    image depth, rounding as the OpenGL implementation does; the CPU render rounds halves up. An Alpha
    image is scaled by scaleA (#371)."""
    _need_opengl(tmp_path, hosts, facts)
    args = ["-p", GPUGAIN, "-d", depth, "-i", f"Source={spec}", "scale=0.5", "scaleA=0.75", "--frames", "0",
            "--window", "0,0,64,48", "--format", "pfm", "-o", "out", "--report", "r.json"]
    _, _, sd, _ = compare(tmp_path / "gpu", hosts, [*Q, "--gpu=opengl", *args])
    assert _flags(sd, "openGL") == {(True, False, True)}
    _, _, cd, _ = compare(tmp_path / "cpu", hosts, [*Q, *args])
    assert {r["output"]["depth"] for r in strict_json((sd / "r.json").read_text())["renders"]} == {depth}
    step = {"byte": 1 / 255, "short": 1 / 65535, "float": 0.}[depth]
    gpu, cpu = output_files(sd), output_files(cd)
    assert gpu.keys() == cpu.keys()
    for name in gpu:
        np.testing.assert_allclose(read_pfm(sd / name), read_pfm(cd / name), rtol=0, atol=step * 1.01, err_msg=name)


def test_gpu_opengl_example(tmp_path, hosts, facts):
    """--gpu=opengl with the OpenGL example ("needed"): the source, with a red rectangle from (10, 10)
    in the render window (pixels of the window). Without --gpu=opengl, the host doesn't support OpenGL
    render, and the plug-in's describe fails with kOfxStatErrMissingHostFeature: no render (#367)."""
    _need_opengl(tmp_path, hosts, facts)
    args = ["-p", OPENGL, "-d", "float", "-i", "Source=checker:5", "--frames", "0", "--window", "16,8,80,40",
            "--format", "pfm", "-o", "out", "--report", "r.json"]
    _, _, sd, _ = compare(tmp_path / "gpu", hosts, [*Q, "--gpu=opengl", *args])
    assert _flags(sd, "openGL") == {(True, False, True)}
    out = read_pfm(_first_pfm(sd))
    # the source, in the render window (16, 8, 80, 40): checker:5, squares of 5 pixels alternating 0
    # and 1 from 0 at the origin (hostDemo's InputSpec), top row first
    ys = np.arange(40 - 1, 8 - 1, -1)[:, None]
    xs = np.arange(16, 80)[None, :]
    source = np.repeat((((xs // 5) + (ys // 5)) % 2).astype(np.float32)[..., None], 3, axis=2)
    h, w = out.shape[:2]
    rows = np.arange(h)[::-1][:, None]  # (PFM: bottom row first; the arrays are top row first)
    cols = np.arange(w)[None, :]
    red = (rows >= 10) & (cols >= 10)
    expected = np.where(red[..., None], np.array([1., 0., 0.], np.float32), source)
    np.testing.assert_allclose(out[..., :3], expected, atol=1e-6)
    (s, _), (i, _) = both(tmp_path / "nogl", hosts, [*Q, "-p", OPENGL, "--frames", "0", "-o", "x"])
    assert s.returncode == i.returncode == 1, (s.stderr, i.stderr)


def test_gpu_renderers(tmp_path, hosts, facts):
    """--gpu-renderers lists the same renderers (BACKEND:ID and names) in both; --gpu-renderer=BACKEND:ID
    renders GPUGain with OpenGL on each, as on the CPU; an unknown id, a backend with no renderer here
    (also with its default id, -1), a malformed one (no colon, an unknown backend, an id outside int),
    or one without --gpu=opengl (no --gpu, or --gpu=opencl) is the same error in both
    (status 1, the same message, no report) (#369)."""
    _need_opengl(tmp_path, hosts, facts)
    s, i, _, _ = compare(tmp_path / "list", hosts, ["--gpu-renderers"], report=False)
    assert s.returncode == 0, s.stderr
    names = [line.split("\t")[0] for line in s.stdout.splitlines()]
    assert names, "no renderer listed"
    args = ["-p", GPUGAIN, "-d", "float", "-i", "Source=checker:5", "scale=0.5", "--frames", "0",
            "--window", "0,0,64,48", "--format", "pfm", "-o", "out", "--report", "r.json"]
    _, _, cd, _ = compare(tmp_path / "cpu", hosts, [*Q, *args])
    for n, name in enumerate(names):
        _, _, sd, _ = compare(tmp_path / f"gpu{n}", hosts,
                               [*Q, "--gpu=opengl", f"--gpu-renderer={name}", *args])
        assert _flags(sd, "openGL") == {(True, False, True)}, name
        assert output_files(sd) == output_files(cd), name
    backend = names[0].rpartition(":")[0]
    # (and a backend with no renderer here, with its default id: wgl outside Windows, e.g.)
    unlisted = [b for b in ("wgl", "cgl", "glx", "egl-surfaceless", "egl-device")
                if b not in {n.rpartition(":")[0] for n in names}][0]
    bads = [f"--gpu-renderer={backend}:{1 << 30}", f"--gpu-renderer={unlisted}:-1", "--gpu-renderer=nocolon",
            "--gpu-renderer=vulkan:0",
            f"--gpu-renderer={backend}:{1 << 32}", f"--gpu-renderer={backend}:0x1"]
    for n, (bad, gpu) in enumerate([(b, g) for b in bads for g in (["--gpu=opengl"], [], ["--gpu=opencl"])]):
        (s, sd), (i, idir) = both(tmp_path / f"bad{n}", hosts, [*Q, *gpu, bad, *args])
        assert s.returncode == i.returncode == 1, (bad, gpu, s.stderr, i.stderr)
        assert s.stderr.splitlines()[:1] == i.stderr.splitlines()[:1], (bad, gpu)
        assert not (sd / "r.json").exists() and not (idir / "r.json").exists(), (bad, gpu)


def test_gpu_devices(tmp_path, hosts, facts):
    """--gpu-devices prints the same lists in both, under a heading per API of the build and the platform
    (no Metal off macOS, no CUDA on macOS), "(none)" under an empty one (and the same reason on stderr),
    the OpenGL renderers as --gpu-renderers prints them, and exits 0 (#389)."""
    s, i, _, _ = compare(tmp_path / "devices", hosts, ["--gpu-devices"], report=False)
    assert s.returncode == 0, s.stderr
    # (why a list is empty, on stderr: the same in both)
    warnings = [[x for x in p.stderr.splitlines() if x.startswith("Warning: --gpu-devices: ")] for p in (s, i)]
    assert warnings[0] == warnings[1]
    sections = _sections(s.stdout)
    apis = [("OpenGL", "renderers"), ("OpenCL", "devices"),
            ("Metal" if sys.platform == "darwin" else "CUDA", "devices")]
    assert list(sections) == [f"{api} {kind}:" for api, kind in apis if api.lower() in facts.gpu]
    for heading, lines in sections.items():
        assert lines == ["  (none)"] or (lines and all("\t" in x for x in lines)), (heading, lines)
    # (a warning for each empty list but OpenGL's: the others always give a reason)
    assert len(warnings[0]) == sum(lines == ["  (none)"] for heading, lines in sections.items()
                                   if heading != "OpenGL renderers:"), (warnings[0], sections)
    if "opengl" in facts.gpu:
        r, _, _, _ = compare(tmp_path / "renderers", hosts, ["--gpu-renderers"], report=False)
        assert r.returncode == 0, r.stderr
        assert r.stdout.splitlines() == [x for x in sections["OpenGL renderers:"] if x != "  (none)"]


@pytest.mark.parametrize("args", [["-i", "Source@BackMotionVector=ramp"], ["--ofx14", "--gpu=opencl"],
                                  ["--ofx14", "--gpu=metal"], ["--ofx14", "--gpu=cuda"], ["--ofx11", "--ofx14"]],
                         ids=["plane-without-multiplane", "ofx14-opencl", "ofx14-metal", "ofx14-cuda", "ofx11-ofx14"])
def test_gpu_devices_before_conflicts(tmp_path, hosts, args):
    """--gpu-devices lists and exits 0 in both before the conflicts of the other options and the builds of the
    APIs but OpenGL's are checked, as hostDemo does (a plane without --multiplane, an OFX 1.5 GPU API with
    --ofx14, an API the build doesn't have, --ofx11 with --ofx14); the Python host refused them first (week review
    #395)."""
    s, _, _, _ = compare(tmp_path, hosts, ["--gpu-devices", *args], report=False)
    assert s.returncode == 0, s.stderr


# --- --gpu=opencl, --gpu=metal, --gpu=cuda -----------------------------------------------------

# what differs between the APIs: the report's render flag, the describe JSON's flag of GPUGain's support, the
# build option of the hosts and of GPUGain's kernels, the API's name in hostDemo's messages, and the variable that
# makes a missing device fail instead of skip (CUDA: OFXH_REQUIRE_CUDA, as CI has no CUDA device)
GPU_APIS = {
    "opencl": dict(flag="openCL", describe="openCLRenderSupported", host="OFX_HOSTSUPPORT_OPENCL",
                   plugin="OFX_SUPPORTS_OPENCLRENDER", name="OpenCL", require="OFXH_REQUIRE"),
    "metal": dict(flag="metal", describe="metalRenderSupported", host="OFX_HOSTSUPPORT_METAL",
                  plugin="OFX_EXAMPLE_GPUGAIN_METAL", name="Metal", require="OFXH_REQUIRE"),
    "cuda": dict(flag="cuda", describe="cudaRenderSupported", host="OFX_HOSTSUPPORT_CUDA",
                 plugin="OFX_SUPPORTS_CUDARENDER", name="CUDA", require="OFXH_REQUIRE_CUDA"),
}
# the APIs as parameters, each with its marker: CI selects the opencl ones in the PoCL step (-m opencl) and the
# metal ones in the macOS job (-m metal), deselects both elsewhere, and deselects the cuda ones everywhere
GPU_DEVICE_APIS = [pytest.param(api, marks=getattr(pytest.mark, api), id=api) for api in GPU_APIS]


def _need_gpu(api, tmp_path, hosts, facts):
    """--gpu=<api> renders with that API here: hostDemo was built with it (and so was the Python host:
    test_build_facts.py), GPUGain with its kernels, and hostDemo gets a device; else fail (OFXH_REQUIRE=1,
    OFXH_REQUIRE_CUDA=1 for CUDA) or skip (the tests are marked with the API: CI runs them only where it has all
    three, and deselects them elsewhere)."""
    a = GPU_APIS[api]
    why = None
    if api not in facts.gpu:
        why = f"hostDemo was built without {a['host']}"
    else:
        probe = tmp_path / "probe"
        probe.mkdir()
        p = run([str(hosts.hostdemo), *Q, "-p", GPUGAIN, "--describe", "d.json", f"--gpu={api}"], probe,
                hosts.env())
        flags = strict_json((probe / "d.json").read_text())["contexts"]["OfxImageEffectContextFilter"]["flags"] \
            if p.returncode == 0 else {}
        if p.returncode != 0 or f"no {a['name']} device" in p.stderr:
            why = (p.stderr.strip().splitlines() or [f"hostDemo --gpu={api} failed"])[0]
        elif flags.get(a["describe"]) != "true":
            why = f"GPUGain was built without {a['name']} ({a['plugin']})"
    if why:
        skip_or_fail(why, a["require"])


@pytest.mark.parametrize("api", GPU_DEVICE_APIS)
def test_gpu_gpugain_matches_cpu(tmp_path, hosts, facts, api):
    """--gpu=opencl, metal or cuda with GPUGain (OpenCL Buffers and Images, Metal buffers, CUDA with a stream;
    and a CPU path): the GPU render gives the CPU render's pixels, and both hosts give the same report and
    files. With Metal, both describe GPUGain with Metal buffers and no Metal textures. (The CPU retry after a GPU
    failure is tested on the ofxh module and in the C++ render checks, without a source: hostDemo refuses to
    disconnect GPUGain's mandatory Source.) OpenCL: #370; Metal: #379; CUDA: #388."""
    _need_gpu(api, tmp_path, hosts, facts)
    flag = GPU_APIS[api]["flag"]
    if api == "metal":
        # the describe JSON of both: GPUGain has Metal buffers, and no Metal textures
        (s, sd), (i, idir) = both(tmp_path / "describe", hosts,
                                  [*Q, "-p", GPUGAIN, "--describe", "d.json", "--gpu=metal"])
        assert s.returncode == i.returncode == 0, (s.stderr, i.stderr)
        flags = [strict_json((d / "d.json").read_text())["contexts"]["OfxImageEffectContextFilter"]["flags"]
                 for d in (sd, idir)]
        assert [(f["metalRenderSupported"], f["metalTextureSupported"]) for f in flags] == [("true", "false")] * 2
    args = ["-p", GPUGAIN, "-d", "float", "-i", "Source=checker:5", "scale=0.5", "--frames", "0",
            "--format", "pfm", "-o", "out", "--report", "r.json"]
    _, _, sd, _ = compare(tmp_path / "gpu", hosts, [*Q, f"--gpu={api}", *args])
    assert _flags(sd, flag) == {(True, False, True)}
    _, _, cd, _ = compare(tmp_path / "cpu", hosts, [*Q, *args])
    assert flag not in _renders(cd)[0]
    assert output_files(sd) == output_files(cd)  # the GPU render's pixels are the CPU render's


# the options of the test_gpu_phases renders but the plug-in and the GPU (float output: GPUGain's OpenGL path)
PHASES_ARGS = ["-d", "float", "--frames", "0", "--window", "0,0,64,48", "-o", "out", "--report", "r.json"]


@pytest.mark.parametrize("api", [pytest.param("opengl", id="opengl"), *GPU_DEVICE_APIS])
def test_gpu_phases(tmp_path, hosts, facts, api):
    """The --report render record's "phases" in both hosts: a frame that the GPU rendered (GPUGain, with --gpu=opengl,
    opencl, metal or cuda) has its upload, render and readback seconds, each > 0 and within the render's seconds (the
    shape and the bound: without_render_time(), which the report comparison runs); a frame that the CPU rendered with
    --gpu has none: after a CPU retry (GPUGain's OpenGL path with a scale above 1, Tester's GPU render, which fails),
    and with a plug-in without a GPU render (Invert). (Without --gpu: test_gpu_phases_cpu.)"""
    if api == "opengl":
        _need_opengl(tmp_path, hosts, facts)
        flag, retry = "openGL", ["-p", GPUGAIN, "-i", "Source=checker:5", "scale=2"]
    else:
        _need_gpu(api, tmp_path, hosts, facts)
        flag, retry = GPU_APIS[api]["flag"], ["-p", TESTER, "-i", "Source=ramp", "-s", "gpuRenderTest=1"]
    _, _, sd, idir = compare(tmp_path / "gpu", hosts,
                             [*Q, f"--gpu={api}", "-p", GPUGAIN, "-i", "Source=checker:5", "scale=0.5", *PHASES_ARGS])
    for d in (sd, idir):
        assert _flags(d, flag) == {(True, False, True)}
        for r in _renders(d):
            assert all(v > 0 for v in r["phases"].values()), r
    cpu = [([*retry], (False, True, True)), (["-p", INVERT, "-i", "Source=ramp"], (False, False, True))]
    for n, (args, flags) in enumerate(cpu):
        _, _, cd, cidir = compare(tmp_path / f"cpu{n}", hosts, [*Q, f"--gpu={api}", *args, *PHASES_ARGS])
        for d in (cd, cidir):
            assert _flags(d, flag) == {flags}, args
            assert all("phases" not in r for r in _renders(d)), args


def test_gpu_phases_cpu(tmp_path, hosts):
    """Without --gpu, a frame has no "phases" in either host: CPU reports have no GPU keys (test_gpu_phases)."""
    _, _, cd, cidir = compare(tmp_path, hosts, [*Q, "-p", GPUGAIN, "-i", "Source=checker:5", "scale=0.5", *PHASES_ARGS])
    assert all("phases" not in r for d in (cd, cidir) for r in _renders(d))


@pytest.mark.opencl
@pytest.mark.parametrize("depth", ["byte", "short", "float"])
@pytest.mark.parametrize("spec", ["ramp", "ramp#rgb", "ramp#alpha"], ids=["rgba", "rgb", "alpha"])
def test_gpu_opencl_gpugain_formats(tmp_path, hosts, facts, depth, spec):
    """--gpu=opencl with GPUGain at each depth, RGBA, RGB and Alpha (hostDemo uses OpenCL Buffers): its kernels
    give the CPU render's pixels, with the same rounding (#371)."""
    _need_gpu("opencl", tmp_path, hosts, facts)
    args = ["--components", "rgba,rgb,alpha", "-p", GPUGAIN, "-d", depth, "-i", f"Source={spec}", "scale=0.5",
            "scaleA=0.75", "--frames", "0", "--window", "0,0,64,48", "--format", "pfm", "-o", "out", "--report",
            "r.json"]
    _, _, sd, _ = compare(tmp_path / "gpu", hosts, [*Q, "--gpu=opencl", *args])
    assert _flags(sd, "openCL") == {(True, False, True)}
    _, _, cd, _ = compare(tmp_path / "cpu", hosts, [*Q, *args])
    assert output_files(sd) == output_files(cd)


@pytest.mark.parametrize("api", GPU_DEVICE_APIS)
def test_gpu_cpu_plugin(tmp_path, hosts, facts, api):
    """--gpu=opencl, metal or cuda with Invert, which has no GPU render: it renders on the CPU, as without --gpu
    (kOfxImageEffectPropOpenCLEnabled and kOfxImageEffectPropMetalEnabled are only for plug-ins that "have both
    set" the API's render support to "true", ofxGPURender.h). OpenCL: #370; Metal: #379; CUDA: #388."""
    _need_gpu(api, tmp_path, hosts, facts)
    args = ["-p", INVERT, "-i", "Source=ramp", "--frames", "0", "-o", "out", "--report", "r.json"]
    _, _, sd, _ = compare(tmp_path / "gpu", hosts, [*Q, f"--gpu={api}", *args])
    assert _flags(sd, GPU_APIS[api]["flag"]) == {(False, False, True)}
    _, _, cd, _ = compare(tmp_path / "cpu", hosts, [*Q, *args])
    assert output_files(sd) == output_files(cd)


@pytest.mark.parametrize("api", GPU_DEVICE_APIS)
def test_gpu_instance_support(tmp_path, hosts, facts, api):
    """--gpu=opencl, metal or cuda with Tester, whose descriptor declares OpenCL (Buffers and Images), Metal
    (buffers and textures) and CUDA render, and whose instance sets them "false" (the Support library's
    ImageEffect::setSupportsOpenCLRender(), setSupportsOpenCLImagesRender() and the others) unless gpuRenderTest is
    checked: both hosts follow the instance ("An instance inherits the value set on the plug-in descriptor until
    the plug-in sets this property on the instance; a host must not substitute its own default at the instance
    level", ofxGPURender.h). Unchecked, Tester renders on the CPU; checked (changedParam sets "true"), on the GPU,
    which Tester fails with kOfxStatGPURenderFailed, and the host retries on the CPU (the report's render record:
    the API's flag false, cpuRetry true). Both give the CPU render's files. (The CUDA stream setter has no effect
    that the report shows.)"""
    _need_gpu(api, tmp_path, hosts, facts)
    flag = GPU_APIS[api]["flag"]
    args = ["-p", TESTER, "-i", "Source=ramp", "--frames", "0", "-o", "out", "--report", "r.json"]
    s, _, cd, _ = compare(tmp_path / "cpu", hosts, [*Q, f"--gpu={api}", *args])
    assert s.returncode == 0, s.stderr
    assert _flags(cd, flag) == {(False, False, True)}
    s, _, gd, _ = compare(tmp_path / "gpu", hosts, [*Q, f"--gpu={api}", *args, "-s", "gpuRenderTest=1"])
    assert s.returncode == 0, s.stderr
    assert _flags(gd, flag) == {(False, True, True)}
    assert output_files(gd) == output_files(cd)


@pytest.mark.parametrize("api", [pytest.param("opengl", id="opengl"), *GPU_DEVICE_APIS])
def test_gpu_preference_render(tmp_path, hosts, facts, api):
    """--gpu-preference with --gpu=opengl, opencl, metal or cuda: Tester with gpuPreferenceTest, which has a GPU render
    only if the host takes kNatronOfxImageEffectPropGPUPreference, goes to the GPU with the option only, in both hosts,
    whatever its value, 1 or without gpuPreferenceTest its descriptor's 2: "the choice of its user, if it offers one,
    wins over the hint" (ofxNatron.h), here --gpu. (Tester fails its GPU render, and the host retries on the CPU:
    test_gpu_instance_support.) With the option and without --gpu, it renders on the CPU. All give the same files."""
    if api == "opengl":
        _need_opengl(tmp_path, hosts, facts)
        flag = "openGL"
    else:
        _need_gpu(api, tmp_path, hosts, facts)
        flag = GPU_APIS[api]["flag"]
    if not facts.natron:
        pytest.skip("hostDemo was built without OFX_EXTENSIONS_NATRON (test_gpu_preference tests its refusal)")
    args = [*Q, "-p", TESTER, "-i", "Source=ramp", "-s", "gpuRenderTest=1", "-d", "float", "--frames", "0",
            "--format", "pfm", "-o", "out", "--report", "r.json"]
    taken = ["-s", "gpuPreferenceTest=1"]
    files = []
    for name, options, flags in (("default", [f"--gpu={api}", *taken], (False, False, True)),
                                 ("1", [f"--gpu={api}", "--gpu-preference", *taken], (False, True, True)),
                                 ("2", [f"--gpu={api}", "--gpu-preference"], (False, True, True)),
                                 ("cpu", ["--gpu-preference", *taken], None)):
        s, _, d, _ = compare(tmp_path / name, hosts, [*args, *options])
        assert s.returncode == 0, s.stderr
        if flags:
            assert _flags(d, flag) == {flags}, name
        else:
            assert flag not in _renders(d)[0]
        files.append(output_files(d))
    assert all(f == files[0] for f in files)


@pytest.mark.parametrize("api", [pytest.param("opengl", id="opengl"), *GPU_DEVICE_APIS])
def test_gpu_unwritten(tmp_path, hosts, facts, api):
    """--gpu=opengl, opencl, metal or cuda with a GPU render that writes nothing (Tester's gpuRenderTest with
    gpuRenderWritesNothing: kOfxStatOK, no pixel written): both hosts fail it as on the CPU, with the unwritten
    pixels' error, since the GPU output starts as the NaN that fills the CPU output images (the OpenGL context's
    and the devices' Hooks::floatOutputClearBits; 0 would hide them). With --nonfinite-inputs, that NaN is
    0x7fc0cdcd, which alone marks unwritten pixels, so its payload must survive the device's clear and the readback;
    with --allow-unwritten the files hold exactly those bits (0x7fc00000 without --nonfinite-inputs)."""
    if api == "opengl":
        _need_opengl(tmp_path, hosts, facts)
        flag = "openGL"
    else:
        _need_gpu(api, tmp_path, hosts, facts)
        flag = GPU_APIS[api]["flag"]
    args = [*Q, f"--gpu={api}", "-p", TESTER, "-i", "Source=ramp", "-s", "gpuRenderTest=1", "-s",
            "gpuRenderWritesNothing=1", "-d", "float", "--window", "0,0,32,24", "--format", "pfm", "-o", "out",
            "--report", "r.json", "--frames", "0"]
    for extra, nan, bits in (([], "NaN", 0x7FC00000), (["--nonfinite-inputs"], "the NaN 0x7fc0cdcd", 0x7FC0CDCD)):
        name = "nonfinite" if extra else "default"
        (s, sd), (i, idir) = both(tmp_path / name, hosts, [*args, *extra])
        assert s.returncode == i.returncode == 1, (s.stderr, i.stderr)
        assert errors(s) == errors(i), (s.stderr, i.stderr)
        assert errors(s) and f"pixels were not written by the plug-in (they hold {nan})" in errors(s)[0], s.stderr
        _, _, d, _ = compare(tmp_path / f"{name}-allowed", hosts, [*args, *extra, "--allow-unwritten"])
        assert _flags(d, flag) == {(True, False, True)}  # (rendered on the GPU, no CPU retry)
        for f in output_files(d):
            pixels = read_pfm(d / f).view(np.uint32)  # (every component of every pixel: 3 in a PF, 1 in a Pf)
            assert pixels.shape[:2] == (24, 32) and set(pixels.ravel()) == {bits}, f


@pytest.mark.parametrize("api", list(GPU_APIS))
def test_gpu_ofx14_refused(tmp_path, hosts, api):
    """--gpu=opencl, metal or cuda with --ofx14 is refused by both, with hostDemo's message (GPU render is OFX
    1.5). No device needed: these run everywhere. OpenCL: #370; Metal: #379; CUDA: #388."""
    (s, _), (i, _) = both(tmp_path, hosts, [*Q, f"--gpu={api}", "--ofx14", "-p", INVERT])
    assert s.returncode == i.returncode == 1
    first = [x for x in s.stderr.splitlines() if x.startswith("Error")][:1]
    name = GPU_APIS[api]["name"]
    assert first == [f"Error: --gpu={api} can't be used with --ofx14 or --ofx11 ({name} render is OFX 1.5)"]
    assert first == [x for x in i.stderr.splitlines() if x.startswith("Error")][:1]


def test_gpu_cuda_no_device(tmp_path, hosts, facts):
    """--gpu=cuda on a machine without a CUDA device (CI has none): both hosts warn with the same reason and render
    on the CPU, the CPU render's files, with "cuda": false in the report; the host doesn't say it supports CUDA, so
    GPUGain describes itself as on a host without it (#388). (No CUDA device: hostDemo --gpu-devices lists none;
    macOS has no CUDA heading, no CUDA driver.)"""
    if "cuda" not in facts.gpu:
        pytest.skip("hostDemo was built without OFX_HOSTSUPPORT_CUDA")
    if _gpu_devices(tmp_path, hosts, [str(hosts.hostdemo)]).get("CUDA devices:", ["  (none)"]) != ["  (none)"]:
        pytest.skip("this machine has a CUDA device: the tests marked cuda cover it")
    args = ["-p", GPUGAIN, "-d", "float", "-i", "Source=checker:5", "scale=0.5", "--frames", "0",
            "--format", "pfm", "-o", "out", "--report", "r.json"]
    s, i, sd, _ = compare(tmp_path / "gpu", hosts, [*Q, "--gpu=cuda", *args])
    warning = [x for x in s.stderr.splitlines() if x.startswith("Warning: --gpu=cuda")]
    assert len(warning) == 1 and warning[0].startswith("Warning: --gpu=cuda: no CUDA device (")
    assert warning == [x for x in i.stderr.splitlines() if x.startswith("Warning: --gpu=cuda")]
    assert _flags(sd, "cuda") == {(False, False, True)}
    _, _, cd, _ = compare(tmp_path / "cpu", hosts, [*Q, *args])
    assert output_files(sd) == output_files(cd)


# --- --gpu-no-software (the Python host's own: hostDemo has no such option) -------------------------------------


@pytest.mark.parametrize("api", ["opengl", pytest.param("opencl", marks=pytest.mark.opencl)])
def test_gpu_no_software(tmp_path, hosts, facts, api):
    """--gpu-no-software with --gpu=opengl or opencl and GPUGain, in python -m ofxhost.hostdemo (hostDemo has no
    such option, the difference README.md lists): the software renderers and the OpenCL devices that aren't GPUs
    are refused (ofxh.init(opengl_accept_software=False), opencl_accept_software=False). Without a hardware one
    (CI's llvmpipe and PoCL; the Python host's --gpu-devices says which are) it warns that it was refused and
    renders on the CPU ("openGL"/"openCL" false in the report); with one, on it. Either way the files are
    hostDemo's CPU render's. (#409; ofxhost.render()'s extra_args: HostSupport/examples/python/tests,
    test_beyond_hostdemo.py::test_gpu_no_software_extra_args.)"""
    python = hosts.commands()[1][1]
    if api == "opengl":
        _need_opengl(tmp_path, hosts, facts)
        lines = _gpu_devices(tmp_path, hosts, python)["OpenGL renderers:"]
        hardware = any(x != "  (none)" and not x.endswith(", software)") for x in lines)
        flag, refused = "openGL", "software renderer"
    else:
        _need_gpu(api, tmp_path, hosts, facts)
        hardware = any(", GPU" in x for x in _gpu_devices(tmp_path, hosts, python)["OpenCL devices:"])
        flag, refused = "openCL", "no GPU device"
    args = ["-p", GPUGAIN, "-d", "float", "-i", "Source=checker:5", "scale=0.5", "--frames", "0",
            "--window", "0,0,64,48", "--format", "pfm", "-o", "out", "--report", "r.json"]
    d = tmp_path / "gpu"
    d.mkdir()
    p = run(python + [*Q, f"--gpu={api}", "--gpu-no-software", *args], d, hosts.env())
    assert p.returncode == 0, p.stderr
    warning = [x for x in p.stderr.splitlines() if x.startswith(f"Warning: --gpu={api}: no ")]
    assert _flags(d, flag) == {(hardware, False, True)}
    assert (not warning) if hardware else (len(warning) == 1 and refused in warning[0]), p.stderr
    _, _, cd, _ = compare(tmp_path / "cpu", hosts, [*Q, *args])
    assert output_files(d) == output_files(cd)


def test_gpu_no_software_software_renderer(tmp_path, hosts, facts):
    """--gpu=opengl --gpu-renderer=<a software renderer> --gpu-no-software, in python -m ofxhost.hostdemo: the
    renderer the user chose is refused, an error as for any --gpu-renderer without a context (status 1, no report,
    README.md); a hardware renderer with --gpu-no-software renders. The renderers are those of its --gpu-renderers
    (BACKEND:ID, then ", software)" at the end for a software one). (#409)"""
    _need_opengl(tmp_path, hosts, facts)
    python = hosts.commands()[1][1]
    listed = run(python + ["--gpu-renderers"], tmp_path, hosts.env())
    assert listed.returncode == 0, listed.stderr
    renderers = [(line.split("\t")[0], line.endswith(", software)")) for line in listed.stdout.splitlines()]
    software = [r for r in renderers if r[1]]
    if not software:
        pytest.skip("no software OpenGL renderer here (CI's llvmpipe has one)")
    args = [*Q, "-p", INVERT, "--frames", "0", "-o", "out", "--report", "r.json", "--gpu=opengl", "--gpu-no-software"]
    for name, is_software in software + [r for r in renderers if not r[1]][:1]:
        d = tmp_path / name.replace(":", "_")
        d.mkdir()
        p = run(python + [*args, f"--gpu-renderer={name}"], d, hosts.env())
        if is_software:
            assert p.returncode == 1 and not (d / "r.json").exists(), p.stderr
            assert errors(p)[:1] and errors(p)[0].startswith(f"Error: --gpu-renderer={name}: no OpenGL context (") \
                and "software renderer" in errors(p)[0], p.stderr
        else:
            assert p.returncode == 0 and (d / "r.json").exists(), p.stderr


@pytest.mark.parametrize("args", [[], ["--gpu=cpu"], ["--gpu=metal"], ["--gpu=cuda"]],
                         ids=["no-gpu", "cpu", "metal", "cuda"])
def test_gpu_no_software_needs_opengl_or_opencl(tmp_path, hosts, args):
    """--gpu-no-software without --gpu=opengl or opencl is a usage error of the Python host (status 1, before
    the run: Metal and CUDA devices are GPUs), and hostDemo doesn't know it (status 1, "unknown argument"). No
    device needed. (#409)"""
    (s, _), (i, _) = both(tmp_path, hosts, [*Q, *args, "--gpu-no-software", "-p", INVERT])
    assert s.returncode == i.returncode == 1
    assert 'Error: unknown argument "--gpu-no-software"' in s.stderr, s.stderr
    assert errors(i)[:1] == [
        "Error: --gpu-no-software needs --gpu=opengl or --gpu=opencl (Metal and CUDA devices are GPUs)"], i.stderr
