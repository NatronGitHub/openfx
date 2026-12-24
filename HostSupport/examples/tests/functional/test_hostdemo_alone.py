"""hostDemo alone: its own answers on the sample plug-ins, with no Python host. The other tests of this directory
compare hostDemo with python -m ofxhost.hostdemo; these check the expected values of hostDemo's output files, --report
and --describe JSON, messages and exit statuses, and cacheDemo's scan. They need neither the ofxh module nor ofxhost,
so the Makefile builds run them too (.github/scripts/make-build-test.sh), with
regression/test_hostdemo_alone_regressions.py. hostDemo runs with --no-std-paths --no-cache --quiet (Q) unless a test
says otherwise. Every check that reads output files reads each view's (the views fixture). (Moved from
.github/scripts/hostdemo-checks.sh, https://github.com/NatronGitHub/openfx/issues/563.)"""

import math
import re
import shutil
import warnings

import numpy as np
import pytest

from hostdemo_helpers import (BASIC, CHOICES, DOT, INVERT, PROPTESTER, Q, TESTER, encode_pfm, histogram, hostdemo,
                              hostdemo_fails, hostdemo_ok, pixel, ppm_header, read_json, read_pfm, read_ppm, run,
                              without_render_time)

COLOURSPACE_CORE = "io.aswf.openfx.example.ColourspacePluginCore"
PAR = 768. / 720.  # hostDemo's pixel aspect ratio


def _at(a, x, y) -> list:
    """The pixel (x, y) of a top-down float image array (read_pfm()), in OFX pixel coordinates (y up), as floats."""
    return [float(v) for v in np.atleast_1d(a[a.shape[0] - 1 - y, x])]


def test_cachedemo(plugin_ids):
    """cacheDemo scans the plug-ins of OFX_PLUGIN_PATH and loads at least the five sample plug-ins of the smallest
    build (the Makefile build's Support/Plugins and PropTester)."""
    assert len(plugin_ids) >= 5, plugin_ids


def test_views(tmp_path, hosts, views):
    """The views of each frame: two with the Nuke or Vegas extension (files X.0l.ppm and X.0r.ppm, report entries with
    view 0 and 1), else one (X.0.ppm). With --ofx14 or --ofx11, one, as view 0 of the default host, since views are an
    extension (ofxSonyVegas.h, kOfxImageEffectPropViewsToRender: "1 for a single view, 2 for stereo")."""
    hostdemo_ok(hosts, tmp_path, "--frames", "1", "-o", "Views", "--report", "views.json")
    assert [(x["view"], x["output"]["files"][0]) for x in read_json(tmp_path / "views.json")["renders"]] == \
        [(k, f"Views.1{s}.ppm") for k, s in enumerate(views.sfx)]
    for p in ("ofx14", "ofx11"):
        hostdemo_ok(hosts, tmp_path, f"--{p}", "--frames", "1", "-o", f"Views-{p}", "--report", f"views-{p}.json")
        assert [(x["view"], x["output"]["files"][0]) for x in read_json(tmp_path / f"views-{p}.json")["renders"]] == \
            [(0, f"Views-{p}.1.ppm")]
        assert pixel(read_ppm(tmp_path / f"Views-{p}.1.ppm"), 0, 0) == views.inverted(0)


def test_invert_default_pattern(tmp_path, hosts, views):
    """hostDemo's defaults (Invert, frames 0 and 1, output Output): the input frames are black (t=0) and white (t=1),
    with digits drawn in the other colour from (50,50), y up; inverted, nearly every pixel of frame 0 is white and of
    frame 1 is black (with Vegas: the inverse of the view's colour). The pixel (57,52) is in the first digit, so it
    checks that the PPM rows are written top row first."""
    hostdemo_ok(hosts, tmp_path)
    white = (255, 255, 255)
    for k, s in enumerate(views.sfx):
        for t, background, digit in ((0, white, views.inverted(k)), (1, views.inverted(k), white)):
            a = read_ppm(tmp_path / f"Output.{t}{s}.ppm")
            h = histogram(a)
            top = max(h, key=h.get)
            assert top == background and h[top] >= 400000, (t, s, top, h[top])
            assert pixel(a, 57, 52) == digit, (t, s)


@pytest.mark.parametrize("depth, expected", [("float", (191, 128, 0)), ("byte", (191, 127, 0))])
def test_invert_solid(tmp_path, hosts, views, depth, expected):
    """Invert on a solid RGBA input at float and byte depths: (0.25, 0.5, 1) gives (0.75, 0.5, 0), i.e. (191, 128, 0)
    in the 8-bit PPM for float; in bytes, 64 and 128 invert to 191 and 127. The PPM header says the image's depth and
    components."""
    hostdemo_ok(hosts, tmp_path, "-d", depth, "-i", "Source=solid:0.25,0.5,1,1", "-o", f"Invert-{depth}")
    for s in views.sfx:
        path = tmp_path / f"Invert-{depth}.0{s}.ppm"
        assert f"OfxBitDepth{depth.capitalize()} OfxImageComponentRGBA" in ppm_header(path), ppm_header(path)
        a = read_ppm(path)
        assert a.shape[:2] == (576, 720) and histogram(a) == {expected: 414720}, histogram(a)


def test_alpha_clip_and_quiet(tmp_path, hosts, views):
    """An Alpha clip: the basic plug-in (general context) scales the Source by scale=2, modulated by its Mask, an Alpha
    clip. A Mask whose alpha is 0 (and RGB is 1: the Alpha image must take the alpha) scales no pixel. --quiet prints
    nothing on stdout (but what the Support library's debug builds print, which it can't silence)."""
    p = run([str(hosts.hostdemo), *Q, "-p", BASIC, "-c", "general", "-d", "float", "-i",
             "Source=solid:0.5,0.25,0.125,1", "scale=2", "-i", "Mask=solid:1,1,1,0", "-o", "BasicMask0"],
            tmp_path, hosts.env())
    assert p.returncode == 0, p.stderr
    # (run() keeps the "Throwing suite exception! ..." lines of the debug builds, without their call stacks)
    assert [x for x in p.stdout.splitlines() if not x.startswith("Throwing suite exception! ")] == [], p.stdout
    for s in views.sfx:
        assert histogram(read_ppm(tmp_path / f"BasicMask0.0{s}.ppm")) == {(128, 64, 32): 414720}


ERRORS = [
    # a mandatory clip can't be disconnected ("Any clip that is not optional will *always* be connected during a render
    # action", ofxImageEffect.h, kOfxImageClipPropConnected)
    ("source-none", "not optional.*Source", ["-i", "Source=none"]),
    # numbers must be finite decimals
    ("nan", "invalid input", ["-i", "Source=solid:nan,0,0,1"]),
    # only little-endian PFM files (a negative scale) are read
    ("pfm-big-endian", "only little-endian", ["-i", "Source=file:big-endian.pfm"]),
    ("pfm-alpha-not-pf", "the alpha file must be a Pf file", ["-i", "Source=file:rgb.pfm+rgb.pfm"]),
    ("frames", "invalid frames", ["--frames", "0,0"]),
    ("scale", "invalid render scale", ["--scale", "1.5"]),
    ("window", "invalid render window", ["--window", "5,5,5,9"]),
    ("rod", "invalid RoD", ["-i", "Source=rod:1,0,0,1"]),
    # a file input's %x1,y1,x2,y2 format: empty, out of range; the suffixes in their order only (after @x1,y1, "%..."
    # is part of the file name); none on a plane
    ("format-empty", "invalid format, expected %x1,y1,x2,y2 with x1<x2 and y1<y2",
     ["-i", "Source=file:rgb.pfm%0,0,0,10"]),
    ("format-range", "invalid format", ["-i", "Source=file:rgb.pfm%0,0,1000001,10"]),
    ("format-order", "cannot open rgb.pfm%0,0,10,10", ["-i", "Source=file:rgb.pfm%0,0,10,10@10,20"]),
    ("format-plane", "a plane has no %x1,y1,x2,y2 format", ["-i", "Source@ForwardMotionVector=file:rgb.pfm%0,0,10,10"]),
    # --opengl-describe is for --describe only (rendering with OpenGL is --gpu=opengl: test_hostdemo_cli.py)
    ("opengl-describe", "needs --describe", ["--opengl-describe", "-p", INVERT]),
    ("key-no-animation", "doesn't animate", ["-p", TESTER, "-s", "animateDbl@1=2"]),
    ("key-time", "invalid key time", ["-s", "supportsTiles@x=1"]),
    # a push button takes no value, and other parameters need one
    ("no-value", "invalid parameter assignment", ["-s", "supportsTiles"]),
]


@pytest.mark.parametrize("message, args", [pytest.param(m, a, id=i) for i, m, a in ERRORS])
def test_errors(tmp_path, hosts, message, args):
    """Invalid inputs, options and parameter assignments: exit status 1 and hostDemo's message (test_hostdemo_cli.py's
    test_usage_errors and test_file_format compare the hosts' first Error lines, and check a part of their texts at
    most)."""
    (tmp_path / "big-endian.pfm").write_bytes(b"Pf\n1 1\n1.0\n\0\0\0\0")
    (tmp_path / "rgb.pfm").write_bytes(encode_pfm(np.zeros((2, 2, 3))))
    hostdemo_fails(hosts, tmp_path, message, *args)


def test_pfm_round_trip(tmp_path, hosts, views):
    """--format pfm: RT1 = Invert(default pattern), in float, is white with the time drawn in black (with Vegas: the
    view's inverted colour) from (50,50). The pixel (57,52) is in the first digit, and the pixel at the same place from
    the top (57,523) is white: PFM rows are bottom to top (http://www.pauldebevec.com/Research/HDR/PFM/). The alpha of
    the RGBA output (1 inverted: 0) goes to a separate Pf file. RT2 = Invert(RT1's view 0) is the original pattern of
    view 0, in every view (a file input is the same in every view)."""
    hostdemo_ok(hosts, tmp_path, "-d", "float", "--format", "pfm", "-o", "RT1")
    for k, s in enumerate(views.sfx):
        colour, alpha = tmp_path / f"RT1.0{s}.pfm", tmp_path / f"RT1.0{s}.alpha.pfm"
        assert colour.read_bytes()[:16] == b"PF\n720 576\n-1.0\n"
        assert colour.stat().st_size == 16 + 720 * 576 * 12
        a = read_pfm(colour)
        assert (_at(a, 57, 52), _at(a, 57, 523)) == ([c / 255 for c in views.inverted(k)], [1, 1, 1])
        assert alpha.read_bytes()[:16] == b"Pf\n720 576\n-1.0\n"
        assert (alpha.stat().st_size, _at(read_pfm(alpha), 57, 52)) == (16 + 720 * 576 * 4, [0])
    hostdemo_ok(hosts, tmp_path, "-d", "float", "-i", f"Source=file:RT1.0{views.sfx[0]}.pfm", "--format", "pfm",
                "-o", "RT2")
    for s in views.sfx:
        a = read_pfm(tmp_path / f"RT2.0{s}.pfm")
        assert (_at(a, 57, 52), _at(a, 57, 523)) == (list(views.pattern[0]), [0, 0, 0])


def test_report_invert(tmp_path, hosts, views):
    """--report on Invert (filter context): the RoD is the input RoD, Invert is not an identity, the frames needed are
    [t,t], the clip preferences map both clips to float RGBA, and the output numbers are exact (Invert also inverts
    alpha)."""
    hostdemo_ok(hosts, tmp_path, "-d", "float", "-i", "Source=solid:0.25,0.5,1,1", "-o", "Report", "--report",
                "report.json")
    r = read_json(tmp_path / "report.json")
    assert r["schema"] == "hostDemo.report" and r["schemaVersion"] == 1
    assert r["ok"] is True and r["exitStatus"] == 0
    assert r["plugin"]["id"] == INVERT and r["context"] == "OfxImageEffectContextFilter"
    assert r["depth"] == "OfxBitDepthFloat" and r["inputs"]["Source"]["spec"] == "solid:0.25,0.5,1,1"
    assert [a["action"] for a in r["actions"]] == ["createInstance", "getClipPreferences", "beginSequenceRender",
                                                   "endSequenceRender"]
    assert all(a["ok"] for a in r["actions"])
    cp = r["clipPreferences"]
    for c in ("Source", "Output"):
        assert (cp["clips"][c]["depth"], cp["clips"][c]["components"]) == ("OfxBitDepthFloat",
                                                                           "OfxImageComponentRGBA"), c
        assert abs(cp["clips"][c]["pixelAspectRatio"] - PAR) < 1e-12
    assert cp["outputPremultiplication"] == "OfxImageAlphaUnPremultiplied" and cp["outputFrameRate"] == 25
    assert cp["outputFielding"] == "OfxFieldNone" and cp["frameVarying"] is False
    assert cp["continuousSamples"] is False
    assert r["timeDomain"] is None  # (only called in the general context)
    assert [(x["time"], x["view"]) for x in r["renders"]] == [(t, v) for t in (0, 1) for v in range(views.count)]
    for x in r["renders"]:
        t = x["time"]
        assert x["regionOfDefinition"]["ok"]
        assert x["regionOfDefinition"]["rod"] == x["inputs"]["Source"]["regionOfDefinition"] == [0, 0, 768, 576]
        assert x["renderWindow"] == [0, 0, 720, 576]
        assert x["isIdentity"]["ok"] and x["isIdentity"]["identity"] is False and x["isIdentity"]["clip"] is None
        assert x["framesNeeded"]["ok"] and x["framesNeeded"]["clips"] == {"Source": [[t, t]]}
        assert x["regionsOfInterest"]["clips"]["Source"] == [0, 0, 768, 576]
        assert without_render_time(x["render"]) == {"ok": True, "status": "kOfxStatOK", "imageFetchErrors": 0,
                                                     "seconds": None}
        o = x["output"]
        assert (o["w"], o["h"], o["bounds"], o["depth"], o["comps"]) == (720, 576, [0, 0, 720, 576], "float", "RGBA")
        assert o["min"] == o["max"] == o["mean"] == [0.75, 0.5, 0, 0] and o["nan"] == 0
        assert o["files"] == [f"Report.{t}{views.sfx[x['view']]}.ppm"] and len(o["crc32"]) == 8
    assert r["messages"] == [] and r["progress"] == []


def test_describe_basic(tmp_path, hosts):
    """--describe on the basic plug-in: no instance, no render; the clips, flags and params of the general context,
    the GPU flags (OpenCL Images, and the OpenGL texture depths: none set, null without OFX_SUPPORTS_OPENGLRENDER), the
    pixel depths described once (no duplicates)."""
    hostdemo_ok(hosts, tmp_path, "-p", BASIC, "-o", "Describe", "--describe", "describe.json")
    assert not list(tmp_path.glob("Describe.*"))
    r = read_json(tmp_path / "describe.json")
    assert r["schema"] == "hostDemo.describe" and r["ok"] is True
    assert r["plugin"]["id"] == BASIC and r["plugin"]["versionMajor"] == 1
    assert {"OfxImageEffectContextFilter", "OfxImageEffectContextGeneral"} <= set(r["contexts"])
    g = r["contexts"]["OfxImageEffectContextGeneral"]
    assert g["ok"] and [c["name"] for c in g["clips"]] == ["Source", "Mask", "Output"]
    mask = g["clips"][1]
    assert mask["optional"] is True and mask["isMask"] is True
    assert mask["supportedComponents"] == ["OfxImageComponentAlpha"]
    assert g["clips"][0]["optional"] is False and "OfxImageComponentRGBA" in g["clips"][0]["supportedComponents"]
    f = g["flags"]
    assert set(f["supportedPixelDepths"]) == {"OfxBitDepthByte", "OfxBitDepthShort", "OfxBitDepthFloat"}
    assert len(f["supportedPixelDepths"]) == 3, f["supportedPixelDepths"]
    assert f["supportsTiles"] is True and f["renderThreadSafety"] == "OfxImageEffectRenderInstanceSafe"
    assert f["openCLSupported"] == "false" and f["openCLRenderSupported"] == "false", f
    assert f["openGLPixelDepths"] in ([], None), f["openGLPixelDepths"]
    p = {q["name"]: q for q in g["params"]}
    assert [q["name"] for q in g["params"]] == ["Controls", "componentScales", "scale", "scaleComponents", "scaleR",
                                               "scaleG", "scaleB", "scaleA", "rgbaSource"]
    s = p["scale"]
    assert (s["type"], s["dimension"], s["default"], s["min"], s["max"], s["displayMin"], s["displayMax"]) == \
        ("OfxParamTypeDouble", 1, 1, 0, 10, 0, 10)
    assert s["page"] == "Controls" and s["parent"] == "" and s["hint"] == "Scales all component in the image"
    assert p["scaleComponents"]["type"] == "OfxParamTypeBoolean" and p["scaleComponents"]["default"] == 1
    assert p["scaleR"]["parent"] == "componentScales" and p["scaleR"]["label"] == "red"
    assert p["Controls"]["type"] == "OfxParamTypePage" and p["Controls"]["children"][0] == "scale"
    assert [c["name"] for c in r["contexts"]["OfxImageEffectContextFilter"]["clips"]] == ["Source", "Output"]


def test_describe_tester_without_view_params(tmp_path, hosts):
    """--describe on Tester: without the view params of the Nuke extension (kFnOfxParamTypeViewChooser,
    kFnOfxParamTypeViewPair; paramDefine returns kOfxStatErrUnknown), the Support library's defineViewChooserParam()
    and defineViewPairParam() return NULL and Tester defines its fallback, an Int and an Int2D param, with the Nuke
    extension only (as viewsTest): without it, neither. (test_view_params.py's test_tester_describe also checks the
    view types with --view-params.)"""
    hostdemo_ok(hosts, tmp_path, "-p", TESTER, "--describe", "d.json")
    r = read_json(tmp_path / "d.json")
    assert r["ok"] is True
    p = {q["name"]: q for q in r["contexts"]["OfxImageEffectContextFilter"]["params"]}
    if "viewsTest" in p:
        c, v = p["viewChooser"], p["viewPair"]
        assert (c["type"], c["dimension"], c["default"]) == ("OfxParamTypeInteger", 1, 1), c
        assert (v["type"], v["dimension"], v["default"]) == ("OfxParamTypeInteger2D", 2, [1, 0]), v
    else:
        assert "viewChooser" not in p and "viewPair" not in p


def test_instance_changed(tmp_path, hosts):
    """Command-line parameters are set after createInstance, each followed by instanceChanged (kOfxChangeUserEdited):
    the basic plug-in disables the component scales when scaleComponents is off (in its changedParam), so the report
    shows them disabled."""
    hostdemo_ok(hosts, tmp_path, "-p", BASIC, "-c", "general", "-i", "Mask=none", "scaleComponents=0", "--report",
                "changed.json")
    r = read_json(tmp_path / "changed.json")
    a = [(x["action"], x.get("param")) for x in r["actions"]]
    assert a[:5] == [("createInstance", None), ("getClipPreferences", None),
                     ("beginInstanceChanged", "scaleComponents"), ("instanceChanged", "scaleComponents"),
                     ("endInstanceChanged", "scaleComponents")], a
    assert all(x["ok"] for x in r["actions"])
    assert r["params"]["scaleComponents"]["value"] is False and r["params"]["scale"]["value"] == 1
    assert [r["params"][n]["enabled"] for n in ("scale", "scaleR", "scaleG", "scaleB", "scaleA")] == \
        [True, False, False, False, False]
    assert r["timeDomain"]["ok"] and r["inputs"]["Mask"]["connected"] is False


def test_rod_from_plugin(tmp_path, hosts, views):
    """The output RoD comes from the plug-in: the dot example's RoD is position +- radius, in canonical coordinates,
    and the output covers it in pixels (PAR 768/720). A disconnected clip has no RoD."""
    hostdemo_ok(hosts, tmp_path, "-p", DOT, "-c", "general", "-i", "Source=none", "radius=50", "position=100,100", "-o",
                "DotReport", "--report", "dot.json")
    r = read_json(tmp_path / "dot.json")
    for x in r["renders"]:
        rod = x["regionOfDefinition"]["rod"]
        assert x["regionOfDefinition"]["status"] == "kOfxStatOK" and rod == [50, 50, 150, 150], rod
        o = x["output"]
        px = [math.floor(rod[0] / PAR), math.floor(rod[1]), math.ceil(rod[2] / PAR), math.ceil(rod[3])]
        assert o["bounds"] == x["renderWindow"] == px, (o["bounds"], px)
        assert (o["w"], o["h"]) == (px[2] - px[0], px[3] - px[1]) == (95, 100)
        assert x["inputs"]["Source"] == {"connected": False, "regionOfDefinition": None}
    assert len(r["renders"]) == 2 * views.count


def test_unwritten_pixels(tmp_path, hosts):
    """Unwritten float pixels fail the run: the property tester fetches its output image, but doesn't write it. The
    report is still written, with ok false and the exit status. --allow-unwritten turns the failure into a
    warning."""
    hostdemo_fails(hosts, tmp_path, "414720 of 414720 pixels were not written", "-p", PROPTESTER, "-d", "float", "-o",
                   "PropTester", "--report", "fail.json")
    r = read_json(tmp_path / "fail.json")
    assert r["ok"] is False and r["exitStatus"] == 1 and r["renders"][0]["render"]["ok"] is True
    hostdemo_ok(hosts, tmp_path, "-p", PROPTESTER, "-d", "float", "-o", "PropTester", "--allow-unwritten")


def test_string_escaping(tmp_path, hosts):
    """Strings are escaped in the report: a file name with a quote, a backslash, a tab and a non-ASCII (UTF-8)
    letter."""
    name = 'esc"a\\b\tcé.pfm'
    (tmp_path / name).write_bytes(encode_pfm(np.zeros((576, 720))))
    hostdemo_ok(hosts, tmp_path, "-d", "float", "-i", f"Source=file:{name}", "-o", "Escape", "--report",
                "escape.json")
    r = read_json(tmp_path / "escape.json")
    assert r["inputs"]["Source"]["spec"] == f"file:{name}", r["inputs"]["Source"]["spec"]
    assert r["renders"][0]["output"]["w"] == 720


@pytest.fixture(scope="module")
def node1(hosts, views, tmp_path_factory):
    """Node primitives, for a Python graph executor: Invert of the default pattern at times 0.5 and 2, a render scale
    and a render window (pixels at that scale), as PFM files. Returns (its directory, the stem of view 0's output at
    t=0.5: 1 - 0.5 pattern outside the digits, alpha 0)."""
    d = tmp_path_factory.mktemp("node1")
    hostdemo_ok(hosts, d, "-d", "float", "--format", "pfm", "--frames", "0.5,2", "--scale", "0.5", "--window",
                "10,20,110,70", "-o", "Node1", "--report", "node1.json")
    return d, f"Node1.0.5{views.sfx[0]}"


def test_node_primitives(tmp_path, hosts, views, node1):
    """Node primitives, for a Python graph executor: any times, a render scale and a render window (pixels at that
    scale). Invert of the default pattern at t=0.5 is 0.5 (and alpha 0) outside the digits (with Vegas: 1 - 0.5 of the
    view's colour). Then the output of view 0, positioned with its bounds (file:...@x1,y1, pixels at the render
    scale), is an input with the same RoD, and Invert gives back the pattern of view 0 in every view; with its alpha
    file and premultiplication state, Invert gives alpha 1. --query renders nothing."""
    d, stem = node1
    r = read_json(d / "node1.json")
    assert r["frames"] == [0.5, 2] and r["renderScale"] == [0.5, 0.5] and r["window"] == [10, 20, 110, 70]
    assert [(x["time"], x["view"]) for x in r["renders"]] == [(t, v) for t in (0.5, 2) for v in range(views.count)]
    for x in r["renders"]:
        assert x["renderScale"] == [0.5, 0.5] and x["renderWindow"] == x["output"]["bounds"] == [10, 20, 110, 70]
        assert x["regionsOfInterest"]["clips"]["Source"] == [10 / 0.5 * PAR, 40, 110 / 0.5 * PAR, 140]
    for x in r["renders"][:views.count]:
        o = x["output"]
        assert o["min"] == o["max"] == [1 - 0.5 * c for c in views.pattern[x["view"]]] + [0], o
        assert o["files"][0] == f"Node1.0.5{views.sfx[x['view']]}.pfm"
    for f in (f"{stem}.pfm", f"{stem}.alpha.pfm"):
        shutil.copy(d / f, tmp_path / f)
    hostdemo_ok(hosts, tmp_path, "-d", "float", "--format", "pfm", "--frames", "0.5", "--scale", "0.5", "-i",
                f"Source=file:{stem}.pfm@10,20", "-o", "Node2", "--report", "node2.json")
    r = read_json(tmp_path / "node2.json")
    assert len(r["renders"]) == views.count
    for x in r["renders"]:
        assert x["inputs"]["Source"]["regionOfDefinition"] == [10 / 0.5 * PAR, 40, 110 / 0.5 * PAR, 140]
        assert x["renderWindow"] == x["output"]["bounds"] == [10, 20, 110, 70]
        assert x["output"]["min"][:3] == x["output"]["max"][:3] == [0.5 * c for c in views.pattern[0]], x["output"]
    hostdemo_ok(hosts, tmp_path, "-d", "float", "--format", "pfm", "--frames", "0.5", "--scale", "0.5", "-i",
                f"Source=file:{stem}.pfm+{stem}.alpha.pfm@10,20#premult", "-o", "Node3", "--report", "node3.json")
    r = read_json(tmp_path / "node3.json")
    for x in r["renders"]:
        assert x["output"]["min"] == x["output"]["max"] == [0.5 * c for c in views.pattern[0]] + [1], x["output"]
    assert r["inputs"]["Source"]["spec"].endswith("#premult")
    hostdemo_ok(hosts, tmp_path, "-d", "float", "--frames", "3", "--query", "-o", "Query", "--report", "query.json")
    assert not list(tmp_path.glob("Query.*"))
    r = read_json(tmp_path / "query.json")
    assert r["query"] is True and [a["action"] for a in r["actions"]] == ["createInstance", "getClipPreferences"]
    x = r["renders"][0]
    assert x["time"] == 3 and x["render"] is None and x["output"] is None
    assert x["regionOfDefinition"]["rod"] == [0, 0, 768, 576] and x["framesNeeded"]["status"]


def test_rod_input(tmp_path, hosts):
    """rod:x1,y1,x2,y2: a transparent placeholder input with a given RoD (used by ofxhost.graph), which Invert's RoD
    follows."""
    hostdemo_ok(hosts, tmp_path, "-d", "float", "--frames", "0", "-i", "Source=rod:-100.5,0,2000,300", "--query",
                "--report", "rod.json")
    x = read_json(tmp_path / "rod.json")["renders"][0]
    assert x["inputs"]["Source"]["regionOfDefinition"] == [-100.5, 0, 2000, 300], x["inputs"]
    assert x["regionOfDefinition"]["rod"] == [-100.5, 0, 2000, 300]


@pytest.fixture(scope="module")
def natron(hosts, tmp_path_factory) -> bool:
    """hostDemo has the Natron extension (OFX_EXTENSIONS_NATRON): it accepts a file input's %x1,y1,x2,y2 format, and
    refuses it with its message otherwise."""
    d = tmp_path_factory.mktemp("natron")
    (d / "in.pfm").write_bytes(encode_pfm(np.zeros((8, 8, 3))))
    p = hostdemo(hosts, d, "-p", INVERT, "--frames", "0", "--query", "-i", "Source=file:in.pfm%0,0,8,8")
    if p.returncode:
        assert "format needs a hostDemo built with OFX_EXTENSIONS_NATRON" in p.stdout, p.stdout
    return p.returncode == 0


def test_file_input_format(tmp_path, hosts, views, node1, natron):
    """%x1,y1,x2,y2: the format of a file input (kOfxImageClipPropFormat, a Natron extension), a test hook for the
    plug-ins that read it: the input's RoD and pixels stay the file's, the report has the spec as given, and its clip
    preferences give the Source's format, which the output's follows (Tester's outputFormatTest reports it). A
    hostDemo without the extension refuses it (the natron fixture), and so do --ofx14 and --ofx11 (an OFX 1.4 or 1.1
    host has no clip format; test_errors: an empty or out-of-range format, a "%..." after "@x1,y1", a format on a
    plane)."""
    if not natron:
        pytest.skip("hostDemo is built without OFX_EXTENSIONS_NATRON: it refuses the format (the natron fixture)")
    d, stem = node1
    shutil.copy(d / f"{stem}.pfm", tmp_path / f"{stem}.pfm")
    hostdemo_ok(hosts, tmp_path, "-d", "float", "--format", "pfm", "--frames", "0.5", "--scale", "0.5", "-i",
                f"Source=file:{stem}.pfm@10,20%-8,-4,300,200", "-o", "Format", "--report", "format.json")
    r = read_json(tmp_path / "format.json")
    assert r["inputs"]["Source"]["spec"].endswith(".pfm@10,20%-8,-4,300,200"), r["inputs"]
    assert len(r["renders"]) == views.count
    for x in r["renders"]:
        assert x["inputs"]["Source"]["regionOfDefinition"] == [10 / 0.5 * PAR, 40, 110 / 0.5 * PAR, 140]
        assert x["renderWindow"] == x["output"]["bounds"] == [10, 20, 110, 70]
        assert x["output"]["min"][:3] == x["output"]["max"][:3] == [0.5 * c for c in views.pattern[0]], x["output"]
    assert r["clipPreferences"]["clips"]["Source"]["format"] == [-8, -4, 300, 200], r["clipPreferences"]
    for profile in ("--ofx14", "--ofx11"):
        hostdemo_fails(hosts, tmp_path, "format can't be used with --ofx14 or --ofx11", profile, "-i",
                       f"Source=file:{stem}.pfm@10,20%-8,-4,300,200")
    # the output clip's format, as Tester's outputFormatTest sends it at each render
    # (https://github.com/NatronGitHub/openfx/issues/519): the plug-in's (2: -10,-20,300,200), else HostSupport's
    # default (Instance::getOutputFormat()), here the Source's, the only connected input
    for value, expected in ((1, "-8,-4,300,200"), (2, "-10,-20,300,200")):
        hostdemo_ok(hosts, tmp_path, "-p", TESTER, "-d", "float", "--frames", "0", "-i",
                    f"Source=file:{stem}.pfm@10,20%-8,-4,300,200", "-s", f"outputFormatTest={value}", "--report",
                    f"outformat{value}.json")
        assert {m["text"] for m in read_json(tmp_path / f"outformat{value}.json")["messages"]} == \
            {f"output format: {expected}"}


def test_ofx11_output_is_the_project_frame(tmp_path, hosts, node1):
    """--ofx11 (an OFX 1.1 host: no multi-resolution): the output is the project frame, 720x576 pixels with the RoD
    0,0,768,576, whatever the input's bounds, and so is the render window (what openfx-gmic's user-filter tests
    expect). (test_ofx11.py compares the --ofx11 renders with the Python host.)"""
    d, stem = node1
    shutil.copy(d / f"{stem}.pfm", tmp_path / f"{stem}.pfm")
    hostdemo_ok(hosts, tmp_path, "--ofx11", "-d", "float", "--format", "pfm", "--frames", "0.5", "-i",
                f"Source=file:{stem}.pfm@10,20", "-o", "Ofx11Frame", "--report", "r.json")
    for x in read_json(tmp_path / "r.json")["renders"]:
        assert x["regionOfDefinition"]["rod"] == [0, 0, 768, 576], x["regionOfDefinition"]
        assert x["renderWindow"] == x["output"]["bounds"] == [0, 0, 720, 576], (x["renderWindow"], x["output"])


@pytest.mark.parametrize("profile", ["ofx14", "ofx11"])
def test_no_choice_enums_in_old_profiles(tmp_path, hosts, profile):
    """kOfxParamPropChoiceEnum on a Choice param is a Natron extension: OFX 1.5 defines it for StrChoice params only
    ("Set a enumeration string in a StrChoice (string-valued choice) parameter", ofxParam.h). With --ofx14 and
    --ofx11, as in an OFX 1.4 or 1.1 host, no Choice param of ChoiceParams has it, with the extension too
    (https://github.com/NatronGitHub/openfx/issues/511). (test_hostdemo_cli.py's test_describe_choice_enums compares
    the describe JSON with the Python host.)"""
    hostdemo_ok(hosts, tmp_path, f"--{profile}", "-p", CHOICES, "--describe", "d.json")
    ps = [q for q in read_json(tmp_path / "d.json")["contexts"]["OfxImageEffectContextFilter"]["params"]
          if q["type"] == "OfxParamTypeChoice"]
    assert len(ps) == 4 and all(q["choiceEnums"] is None for q in ps), ps


@pytest.mark.parametrize("profile", ["ofx14", "ofx11"])
def test_output_format_old_profiles(tmp_path, hosts, natron, profile):
    """With --ofx14 and --ofx11 the clips have no format (an OFX 1.4 or 1.1 host has no kOfxImageClipPropFormat,
    https://github.com/NatronGitHub/openfx/issues/518): Support's Clip::getFormat() gives 0,0,0,0, the fallback of the
    plug-ins that read it, which Tester's outputFormatTest sends at each render. (The default profile:
    test_file_input_format.)"""
    if not natron:
        pytest.skip("hostDemo is built without OFX_EXTENSIONS_NATRON (no clip format in any profile)")
    hostdemo_ok(hosts, tmp_path, f"--{profile}", "-p", TESTER, "-d", "float", "--frames", "0", "-s",
                "outputFormatTest=1", "--report", "r.json")
    assert {m["text"] for m in read_json(tmp_path / "r.json")["messages"]} == {"output format: 0,0,0,0"}


@pytest.mark.parametrize("profile", ["default", "ofx14", "ofx11"])
def test_clip_format_in_report(tmp_path, hosts, natron, profile):
    """kOfxImageClipPropFormat is a Natron extension (ofxNatron.h; OFX 1.5 has no clip format): the report's clip
    preferences give each clip's format as a plug-in reads it, hostDemo's PAL frame with the extension, and null
    without it and with --ofx14 and --ofx11 (https://github.com/NatronGitHub/openfx/issues/518)."""
    hostdemo_ok(hosts, tmp_path, *([] if profile == "default" else [f"--{profile}"]), "-p", INVERT, "--frames", "0",
                "--query", "--report", "r.json")
    fmt = [0, 0, 720, 576] if natron and profile == "default" else None
    c = read_json(tmp_path / "r.json")["clipPreferences"]["clips"]
    assert sorted(c) == ["Output", "Source"] and all(x["format"] == fmt for x in c.values()), c


def test_choice_option_ids(tmp_path, hosts, natron):
    """--describe lists the option ids (kOfxParamPropChoiceEnum) beside the labels: a StrChoice's enums, and for a
    Choice the ids that the Support library sets, in definition order (the label when the plug-in gives none). A
    Choice param has the property only with OFX_EXTENSIONS_NATRON: else the Choice params' ids are all null. (With
    --ofx14 and --ofx11, never: test_hostdemo_cli.py's test_describe_choice_enums.)"""
    hostdemo_ok(hosts, tmp_path, "-p", CHOICES, "--describe", "d.json")
    p = {q["name"]: q for q in read_json(tmp_path / "d.json")["contexts"]["OfxImageEffectContextFilter"]["params"]}
    assert p["red_choice"]["choiceOptions"] == ["red: none", "red: some", "red: lots"], p["red_choice"]
    ids = {"red_choice": ["red: none", "red: some", "red: lots"],
           "byid_static": ["alpha_1", "alpha_0", "alpha: half"], "byid_animated": ["red_1", "red_0.5"]}
    got = {n: p[n]["choiceEnums"] for n in ids}
    assert got == (ids if natron else dict.fromkeys(ids)), got
    assert p["blue_choice"]["choiceEnums"] == ["blue_0.0", "blue_0.5", "blue_1.0"], p["blue_choice"]
    assert p["blue_choice"]["choiceOptions"] == ["blue: none", "blue: some", "blue: lots"], p["blue_choice"]


def test_supports_tiles(tmp_path, hosts):
    """kOfxImageEffectPropSupportsTiles: "If a clip or plugin does not support tiled images, then the host should
    supply full RoD images to the effect whenever it fetches one". Invert's supportsTiles parameter sets it on the
    instance (OFX 1.4); setting it also calls paramGetNumKeys and paramDeleteAllKeys, which must succeed on a
    parameter without keys. Without tiles, the whole RoD is rendered instead of --window, with a warning."""
    common = ["-d", "float", "--frames", "0", "-i", "Source=solid:0.25,0.5,0,1", "--window", "100,100,164,148"]
    hostdemo_ok(hosts, tmp_path, *common, "-s", "supportsTiles=1", "--report", "tiles.json", "-o", "Tiles")
    log = hostdemo_ok(hosts, tmp_path, *common, "-s", "supportsTiles=0", "--report", "notiles.json", "-o", "NoTiles")
    x = read_json(tmp_path / "tiles.json")["renders"][0]
    assert x["supportsTiles"] == {"effect": True, "clips": {"Output": True, "Source": True}}, x["supportsTiles"]
    assert x["renderWindow"] == [100, 100, 164, 148], x["renderWindow"]
    x = read_json(tmp_path / "notiles.json")["renders"][0]
    assert x["supportsTiles"]["effect"] is False, x["supportsTiles"]
    assert x["renderWindow"] == x["output"]["bounds"] == [0, 0, 720, 576], (x["renderWindow"], x["output"])
    assert re.search("doesn.t support tiles: rendering the whole RoD", log), log


def test_whole_rod_inputs(tmp_path, hosts, views):
    """Whole-RoD input images without tiles: Invert's testSmallRoI asks for the centre of the region it needs only, so
    a solid input gives a solid output only if hostDemo fetches the whole RoD; with tiles, the output has other values
    outside the small RoI. Two frames: the --window warning is printed once."""
    log = hostdemo_ok(hosts, tmp_path, "--frames", "0,1", "-i", "Source=solid:0.25,0.5,0,1", "-s", "supportsTiles=0",
                      "-s", "testSmallRoI=1", "--window", "100,100,164,148", "-o", "SmallRoI")
    for s in views.sfx:
        assert histogram(read_ppm(tmp_path / f"SmallRoI.0{s}.ppm")) == {(191, 127, 255): 414720}
    assert sum("rendering the whole RoD" in x for x in log.splitlines()) == 1, log
    hostdemo_ok(hosts, tmp_path, "--frames", "0", "-i", "Source=solid:0.25,0.5,0,1", "-s", "testSmallRoI=1", "-o",
                "SmallRoITiles")
    for s in views.sfx:
        assert len(histogram(read_ppm(tmp_path / f"SmallRoITiles.0{s}.ppm"))) > 1


def test_huge_input_rod_without_tiles(tmp_path, hosts):
    """An input RoD too large for hostDemo, for an effect without tiles: --window is rendered and the region of
    interest is fetched instead of the whole RoD, each with a warning."""
    log = hostdemo_ok(hosts, tmp_path, "-d", "float", "--frames", "0", "-i", "Source=rod:0,0,40000,40000", "-s",
                      "supportsTiles=0", "--window", "0,0,64,64", "-o", "HugeRoD")
    assert "is too large for hostDemo: rendering --window" in log, log
    assert "is too large for hostDemo: fetching the region of interest" in log, log


def test_animation_keys(tmp_path, hosts, views):
    """Animation keys (-s name@t=value): linear interpolation, the values at each render, instanceChanged at the key's
    time, the keys and the value at time 0 in the report."""
    hostdemo_ok(hosts, tmp_path, "-p", BASIC, "-c", "general", "-i", "Source=solid:0.5,0.5,0.5,1", "-i", "Mask=none",
                "-d", "float", "-s", "scale@0=1", "-s", "scale@10=2", "-s", "scale@4=1.2", "--frames", "0,5,10,12",
                "--report", "keys.json", "-o", "Keys")
    r = read_json(tmp_path / "keys.json")
    p = r["params"]["scale"]
    assert p["keys"] == [[0, 1], [4, 1.2], [10, 2]] and p["value"] == 1, p
    assert [x["view"] for x in r["renders"]] == list(range(views.count)) * 4
    for k in range(views.count):
        v = [x["params"]["scale"] for x in r["renders"] if x["view"] == k]
        assert v[0] == 1 and abs(v[1] - 4 / 3) < 1e-12 and v[2] == 2 and v[3] == 2, v
        m = [x["output"]["mean"][0] for x in r["renders"] if x["view"] == k]
        assert abs(m[1] - 0.5 * 4 / 3) < 1e-6 and abs(m[2] - 1) < 1e-6, m
    assert [a["time"] for a in r["actions"] if a.get("param") == "scale" and a["action"] == "instanceChanged"] == \
        [0, 10, 4]


def test_buttons_and_plugin_keys(tmp_path, hosts):
    """Push buttons (-s name), paramSetValueAtTime from instanceChanged (Tester's analyseButton keys analysisParam at
    each frame of its range, 0 to 24), and the keyframe functions (Tester's keysTest checks them all), pressed at 0 and
    at 3.5: the plug-in checks the time it gets and the timeline."""
    hostdemo_ok(hosts, tmp_path, "-p", TESTER, "-s", "pbButton", "-s", "analyseButton", "-s", "keysTest", "-s",
                "keysTest@3.5", "--frames", "0", "--query", "--report", "buttons.json")
    r = read_json(tmp_path / "buttons.json")
    assert [m["text"] for m in r["messages"]] == ["Push Button Pressed - TestPassed!", "Keys test passed",
                                                  "Keys test passed"], r["messages"]
    k = r["params"]["analysisParam"]["keys"]
    assert len(k) == 25 and all(t == v for t, v in k), k


def test_param_value_in_render(tmp_path, hosts, views):
    """paramGetValue during a render is the value at the render's time (Tester checks it, with an error message
    otherwise), and the report gives the keyed values of each render."""
    hostdemo_ok(hosts, tmp_path, "-p", TESTER, "-s", "keysDouble@0=1", "-s", "keysDouble@10=3", "--frames", "5,10",
                "-d", "float", "--report", "render-keys.json", "-o", "RenderKeys")
    r = read_json(tmp_path / "render-keys.json")
    assert r["ok"] and r["messages"] == [], r["messages"]
    assert [(x["view"], x["params"]["keysDouble"]) for x in r["renders"]] == \
        [(k, v) for v in (2, 3) for k in range(views.count)]


def test_load_describe_unload(tmp_path, hosts):
    """kOfxActionLoad and kOfxActionDescribe once per load of the binary (ofxCore.h: Load "will not be called again
    while the binary containing the plug-in remains loaded"), and kOfxActionUnload before the binary is unloaded (the
    property tester prints these actions with OFX_PROPTESTER_TRACE=1). By default the scan sends Load, Describe and
    Unload and unloads the binary, and the first use (--describe) loads it again; with OFX_HOSTDEMO_KEEP_LOADED=1
    (Host::keepPluginsLoadedAfterScan()) the scanned plug-in stays loaded: its first use sends no second Load or
    Describe, and Unload comes once, at exit. A run that uses the plug-in cache loads the binary only at the first
    use, in both modes. (test_hostdemo_cli.py's test_keep_loaded compares the runs without the cache with the
    Python host.)"""
    cache = tmp_path / "cache"

    def trace(keep, use_cache=True):
        d = cache if use_cache else tmp_path
        d.mkdir(exist_ok=True)
        log = hostdemo_ok(hosts, d, "-p", PROPTESTER, "--describe", "lifecycle.json",
                          options=["--no-std-paths", "--quiet"] if use_cache else Q,
                          env={"OFX_PROPTESTER_TRACE": "1", "OFX_HOSTDEMO_KEEP_LOADED": keep})
        return re.findall(r"propTester: OfxAction([A-Za-z]*)", log)

    once, twice = ["Load", "Describe", "Unload"], ["Load", "Describe", "Unload"] * 2
    assert trace("0", use_cache=False) == twice  # the scan, then the first use
    assert trace("1", use_cache=False) == once  # the scan, kept loaded
    assert trace("0") == twice  # the scan that writes the cache
    assert trace("0") == once  # from the cache
    assert trace("1") == once  # from the cache, kept loaded
    shutil.rmtree(cache)
    assert trace("1") == once  # the scan that writes the cache, kept loaded


def test_ofx14_colourspace_example(tmp_path, hosts, plugin_ids):
    """hostDemo --ofx14 has only the OFX 1.4 host properties (a plug-in reading another one gets kOfxStatErrUnknown):
    the ColourSpace example (Examples/ColourSpace) reads the OFX 1.5 colour management style and
    the StrChoice support, and logs that the host has neither."""
    if COLOURSPACE_CORE not in plugin_ids:
        pytest.skip("no ColourSpace example (Examples/ColourSpace) on OFX_TEST_PLUGIN_PATH")
    log = hostdemo_ok(hosts, tmp_path, "--ofx14", "-p", COLOURSPACE_CORE, "--describe", "d.json",
                      env={"OFX_COLOURSPACE_EXAMPLE_VERBOSE": "1"})
    assert "host does not support colour management (err=ErrUnknown)" in log, log
    assert "host does not support StrChoice params" in log, log


# The plug-ins that need a feature hostDemo doesn't have, and fail in both hosts: an overlay host (the Overlay and
# Custom examples: describe fails), OpenGL (the OpenGL example, without --gpu=opengl: describe fails), the effect's
# identity (the DrawSuite example's render writes nothing: it relies on isIdentity), an output clip in the filter
# context (the Test example).
NEEDS_MORE = {"uk.co.thefoundry.BasicOverlayPlugin", "uk.co.thefoundry.CustomParamPlugin",
              "com.genarts:OpenGLSamplePlugin", "uk.co.thefoundry.BasicDrawSuitePlugin",
              "net.sf.openfx:PropertyTestPlugin"}
# the plug-ins whose OFX 1.4 fallback changes the output (ChoiceParams: no StrChoice param, blue scale 1)
DIFFERS = {CHOICES}


def _describe_summary(path) -> tuple:
    """(the number of contexts that work, the context to render: filter, else general, else None) of a --describe
    file; (None, None) if it is missing or unreadable."""
    try:
        r = read_json(path)
        ok = [k for k, v in r["contexts"].items() if v["ok"]]
    except (OSError, ValueError, KeyError, AttributeError):
        return None, None
    return len(ok), ("filter" if "OfxImageEffectContextFilter" in ok else
                     "general" if "OfxImageEffectContextGeneral" in ok else None)


def _report_summary(path) -> tuple:
    """(the host profile, the crc32 of the first render's output: view 0, None if none) of a --report file; (None,
    None) if it is missing or unreadable."""
    try:
        r = read_json(path)
        o = r["renders"][0]["output"] if r["renders"] else None
        return r["host"]["profile"], (o["crc32"] if o else None)
    except (OSError, ValueError, KeyError, IndexError, TypeError):
        return None, None


def test_every_plugin_in_the_ofx14_host(tmp_path, hosts, plugin_ids):
    """OFX 1.4 hosts: every plug-in must keep working in a host that implements only OFX 1.4. hostDemo --ofx14 has only
    the OFX 1.4 host properties and suites (no DrawSuite, OpenCL program, plane or Vegas suites), doesn't call
    OfxSetHost, refuses StrChoice and Bytes params (kOfxStatErrUnknown) and renders one view. Every plug-in that
    cacheDemo loads is described by the default host, then rendered at t=0 in the filter context (else the general
    one) by the default host and by the OFX 1.4 host: both must give the same render status and crc32 of the output,
    but the plug-ins of DIFFERS (their documented fallback output). A plug-in with no context to render is described
    by both hosts instead. All must succeed but those of NEEDS_MORE, which fail in both; one of them that works is a
    warning (remove it from NEEDS_MORE)."""
    failures = []
    for k, plugin in enumerate(plugin_ids):
        d = tmp_path / str(k)
        d.mkdir()
        ds = hostdemo(hosts, d, "-p", plugin, "--describe", "describe.json").returncode
        nctx, ctx = _describe_summary(d / "describe.json")
        logs = []
        if ctx is None:
            # nothing to render: the OFX 1.4 host must describe it the same way
            p14 = hostdemo(hosts, d, "--ofx14", "-p", plugin, "--describe", "describe14.json")
            default = (ds, nctx)
            ofx14 = (p14.returncode, _describe_summary(d / "describe14.json")[0])
            logs.append(p14.stdout)
            works = False
        else:
            runs = []
            for mode, extra in (("default", []), ("ofx14", ["--ofx14"])):
                p = hostdemo(hosts, d, *extra, "-p", plugin, "-c", ctx, "--frames", "0", "-o", f"Sweep-{mode}",
                             "--report", f"sweep-{mode}.json")
                runs.append((p.returncode, *_report_summary(d / f"sweep-{mode}.json")))
                logs.append(p.stdout)
            (rs, _, crc), (rs14, profile14, crc14) = runs
            if plugin in DIFFERS:
                crc14 = crc  # (the documented fallback output)
            if rs14 == 0 and profile14 != "ofx14":
                rs14 = f"0 (profile {profile14})"
            default = (ds, nctx, rs, crc)
            ofx14 = (ds, nctx, rs14, crc14)
            works = ds == 0 and nctx >= 1 and rs == 0 and bool(crc and re.fullmatch("[0-9a-f]+", crc))
        if ofx14 != default:
            failures.append(f"{plugin}: {ofx14} in the OFX 1.4 host, {default} in the default host\n" + "\n".join(logs))
        elif plugin not in NEEDS_MORE and not works:
            failures.append(f"{plugin}: {default}\n" + "\n".join(logs))
        elif plugin in NEEDS_MORE and works:
            warnings.warn(f"{plugin} now works in hostDemo: remove it from NEEDS_MORE")
    assert not failures, "\n".join(failures)
