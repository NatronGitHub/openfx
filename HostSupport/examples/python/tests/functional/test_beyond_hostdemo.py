"""The in-process host and the sample host beyond hostDemo (#212): per-input components, the output files
and report of extra_args (--format, -o, --report), the bounded planning of the sample host, ofxhost's own
--gpu-no-software in extra_args, and the in-process host's cache of the input images. (The worker threads that fetch
the output image first, the renders from several threads, an Alpha input of Invert and the non-finite statistics are
in regression/test_inprocess_regressions.py.)"""

import json

import numpy as np
import pytest

import ofxhost
from ofxhost.graph import Files, Graph, Node, load
from ofxhost.testing import assert_close, require_ofxh, views
from ofxhost_helpers import hostdemo_ramp, skip_or_fail

require_ofxh()  # (the whole module: skipped, or failed with OFXH_REQUIRE=1)
from ofxhost import graphhost, inprocess  # noqa: E402

pytestmark = pytest.mark.usefixtures("tmp_cwd")

INVERT = "net.sf.openfx.invertPlugin"
BASIC = "net.sf.openfx.basicPlugin"
GPUGAIN = "com.OpenFXSample.GPUGain"  # its clips support RGBA, RGB and Alpha
TESTER = "net.sf.openfx.GenericTestPlugin"


def _gains(value):
    """GPUGain's parameters for the gains (r, g, b, a)."""
    return dict(zip(("scaleR", "scaleG", "scaleB", "scaleA"), (float(v) for v in value)))


def _corner(out, h=6, w=8):
    """GPUGain doesn't support multiple resolutions: its output is the project frame, the input padded with
    zeros. The h x w corner at the origin, where the input is (the arrays are top row first), after checking
    that the padding is 0."""
    assert out.shape[:2] == (576, 720)
    padding = np.ones(out.shape[:2], bool)
    padding[-h:, :w] = False
    assert np.all(out[padding] == 0.)
    return out[-h:, :w]


# --- per-input components ---------------------------------------------------------------------

def test_rgb_input(sample_plugins):
    """An RGB input of a plug-in whose clips support RGB: the clip preferences keep RGB (HostSupport's
    default), the plug-in gets an RGB image, and renders an RGB output; the report says so (unmappedComponents,
    the spec with #rgb) (#212)."""
    k = np.arange(6 * 8 * 3).reshape(6, 8, 3) * 11 % 256
    src = (k / 255).astype(np.float32)
    value = np.array([0.5, 2.0, 0.25, 0.5])
    r = ofxhost.render(sample_plugins, GPUGAIN, inputs={"Source": src}, params=_gains(value),
                       components={"Source": "rgb"})
    assert r.report["inputs"]["Source"]["unmappedComponents"] == "OfxImageComponentRGB"
    assert r.report["inputs"]["Source"]["spec"] == "array:8x6x3#rgb"
    clips = r.report["clipPreferences"]["clips"]
    assert clips["Source"]["components"] == "OfxImageComponentRGB"
    assert clips["Output"]["components"] == "OfxImageComponentRGB"
    assert r.output.shape == (576, 720, 3)
    assert r.report["renders"][0]["output"]["comps"] == "RGB"
    assert_close(_corner(r.output), src * value[:3], atol=1e-6)
    # the default: RGBA, opaque (as hostDemo's PFM inputs)
    d = ofxhost.render(sample_plugins, GPUGAIN, inputs={"Source": src}, params=_gains(value))
    assert d.report["clipPreferences"]["clips"]["Source"]["components"] == "OfxImageComponentRGBA"
    assert d.output.shape == (576, 720, 4)


@pytest.mark.parametrize("spec", ["ramp#rgb", "ramp"])
def test_rgb_input_to_an_rgba_clip(sample_plugins, spec):
    """Invert's clips support RGBA and Alpha: an RGB input gets RGBA (the closest supported
    components), opaque: alpha 1, which Invert inverts to 0. RGBA ramps have alpha = the ramp (#212)."""
    r = ofxhost.render(sample_plugins, INVERT, inputs={"Source": spec}, frames=[0], window=(0, 0, 8, 6))
    src = r.report["inputs"]["Source"]
    assert src["spec"] == spec
    assert src["unmappedComponents"] == ("OfxImageComponentRGB" if spec.endswith("#rgb") else "OfxImageComponentRGBA")
    assert r.report["clipPreferences"]["clips"]["Source"]["components"] == "OfxImageComponentRGBA"
    out = r.output
    assert_close(out[..., 0], 1 - hostdemo_ramp(), atol=1e-6)
    assert_close(out[..., 3], 0. if spec.endswith("#rgb") else 1 - hostdemo_ramp(), atol=1e-6)


def test_alpha_input(sample_plugins):
    """An Alpha input of GPUGain (Alpha supported): the plug-in gets an Alpha image of the ramp's
    alpha, and the output is Alpha (HostSupport's default, as the spec says: no input is RGBA); components=
    overrides a spec's suffix (#212)."""
    r = ofxhost.render(sample_plugins, GPUGAIN, inputs={"Source": "ramp"},
                       components={"Source": "OfxImageComponentAlpha"},
                       params=_gains([1, 1, 1, 0.5]), frames=[0], window=(0, 0, 8, 6))
    clips = r.report["clipPreferences"]["clips"]
    assert clips["Source"]["components"] == "OfxImageComponentAlpha"
    assert clips["Output"]["components"] == "OfxImageComponentAlpha"
    assert r.report["inputs"]["Source"]["spec"] == "ramp#alpha"
    assert r.output.shape == (576, 720, 1)
    assert_close(r.output[..., 0], 0.5 * hostdemo_ramp(576, 720), atol=1e-6)  # (the ramp covers the frame)
    # components= overrides a spec's suffix, and the report says so
    r = ofxhost.render(sample_plugins, GPUGAIN, inputs={"Source": "ramp#rgb"}, components={"Source": "alpha"},
                       frames=[0], window=(0, 0, 8, 6))
    assert r.report["inputs"]["Source"]["spec"] == "ramp#alpha"
    r = ofxhost.render(sample_plugins, GPUGAIN, inputs={"Source": "ramp#rgb"}, components={"Source": "rgba"},
                       frames=[0], window=(0, 0, 8, 6))
    assert r.report["inputs"]["Source"]["spec"] == "ramp"
    assert r.report["inputs"]["Source"]["unmappedComponents"] == "OfxImageComponentRGBA"
    assert r.report["clipPreferences"]["clips"]["Output"]["components"] == "OfxImageComponentRGBA"
    assert r.output.shape == (576, 720, 4)


def test_components_errors(sample_plugins):
    """Bad components are refused (ValueError), in this process and isolated (#212)."""
    for isolate in (False, True):
        with pytest.raises(ValueError, match="expected rgba, rgb or alpha"):
            ofxhost.render(sample_plugins, INVERT, components={"Source": "rg"}, isolate=isolate)


def test_split_components():
    """ofxhost.split_components() splits a spec's #rgb/#alpha/#rgba suffix, and only that (#212)."""
    assert ofxhost.split_components("ramp#rgb") == ("ramp", "rgb")
    assert ofxhost.split_components("file:x.pfm#premult#alpha") == ("file:x.pfm#premult", "alpha")
    assert ofxhost.split_components("file:x.pfm#premult") == ("file:x.pfm#premult", None)
    assert ofxhost.split_components("#rgb") == ("#rgb", None)


def test_graph_components(sample_plugins, tmp_path):
    """The sample host: an image file input with a "#rgb" suffix gives the clip RGB, and a test
    pattern with "#alpha" Alpha; a saved graph keeps the suffixes (#212)."""
    src = np.random.default_rng(1).random((6, 8, 3), dtype=np.float32)
    ofxhost.write_pfm(tmp_path / "in.pfm", src)
    value = [0.5, 2.0, 0.25, 0.5]
    m = Node(GPUGAIN, params=_gains(value), inputs={"Source": Files("in.pfm#rgb")}, name="m")
    a = Node(GPUGAIN, inputs={"Source": "ramp#alpha"}, name="a")
    g = Graph(nodes={"m": m, "a": a}, outputs={"m": None, "a": None}, frames=[0], window=(0, 0, 8, 6))
    g.save(tmp_path / "g.json")
    doc = json.loads((tmp_path / "g.json").read_text())
    assert doc["nodes"]["m"]["inputs"]["Source"] == {"file": "in.pfm#rgb"}
    assert doc["nodes"]["a"]["inputs"]["Source"] == "ramp#alpha"
    r = graphhost.run(load(tmp_path / "g.json"), sample_plugins, write=False)
    assert r.ok, r.report["error"]
    assert r.report["nodes"]["m"]["clipPreferences"]["clips"]["Source"]["components"] == "rgb"
    assert r.report["nodes"]["a"]["clipPreferences"]["clips"]["Source"]["components"] == "alpha"
    out = r.images["m"][0.].pixels
    assert out.shape == (576, 720, 3)
    assert_close(_corner(out), src * np.array(value[:3], np.float32), atol=1e-6)
    assert r.report["nodes"]["a"]["clipPreferences"]["clips"]["Output"]["components"] == "alpha"
    assert r.images["a"][0.].pixels.shape == (576, 720, 1)


# --- the output files and the report of extra_args --------------------------------------------

@pytest.mark.parametrize("fmt", ["pfm", "ppm"])
def test_output_files_and_report(sample_plugins, tmp_path, fmt):
    """--format, -o and --report in extra_args: hostDemo's files, relative to the caller's current
    directory, listed in the report, which is also written (#212)."""
    (tmp_path / "out").mkdir()  # (as hostDemo, -o doesn't make directories)
    r = ofxhost.render(sample_plugins, INVERT, inputs={"Source": "ramp"}, depth="byte", frames=[0, 1],
                       window=(0, 0, 8, 6), extra_args=["--format", fmt, "-o", "out/x", "--report", "r.json"])
    files = [x["output"]["files"] for x in r.report["renders"]]
    v = views()
    stems = v.stems("out/x", 0) + v.stems("out/x", 1)
    if fmt == "pfm":
        assert files == [[f"{x}.pfm", f"{x}.alpha.pfm"] for x in stems]
        for x, key in zip(stems, v.keys(0)):
            rgb = ofxhost.read_pfm(tmp_path / f"{x}.pfm")
            alpha = ofxhost.read_pfm(tmp_path / f"{x}.alpha.pfm")
            assert np.array_equal(np.dstack([rgb, alpha]), r.outputs[key])
    else:
        assert files == [[f"{x}.ppm"] for x in stems]
        for x, key in zip(stems, v.keys(0)):
            text = (tmp_path / f"{x}.ppm").read_text().split("\n")
            assert text[:5] == ["P3", "# OfxBitDepthByte OfxImageComponentRGBA, converted to 8 bits",
                                "# bounds 0 0 8 6", "8 6", "255"]
            p = np.array([[int(c) for c in line.split()] for line in text[5:] if line]).reshape(6, 8, 3)
            assert np.array_equal(p, np.round(r.outputs[key][..., :3] * 255).astype(int))
    assert json.loads((tmp_path / "r.json").read_text()) == json.loads(json.dumps(r.report))


@pytest.mark.parametrize("isolate", [False, True], ids=["in-process", "isolated"])
def test_field_hooks_in_extra_args(sample_plugins, isolate):
    """hostDemo's --field-order and --field-to-render in extra_args, in this process and isolated: Tester (fieldTest)
    gets the Source's field order and the field to render, the output's default fielding is the Source's, and the
    report has them (the two hosts' runs: HostSupport/examples/tests/functional/test_field_order.py)."""
    r = ofxhost.render(sample_plugins, TESTER, params={"fieldTest": True}, frames=[0], isolate=isolate,
                       extra_args=["--field-order", "Source=upper", "--field-to-render", "upper"])
    assert r.report["clipPreferences"]["outputFielding"] == "OfxFieldUpper"
    assert r.report["inputs"]["Source"]["fieldOrder"] == "OfxFieldUpper"
    assert {x["fieldToRender"] for x in r.report["renders"]} == {"OfxFieldUpper"}
    assert ("render field: upper; field order: Source upper, Extra none, Output upper; Source image field: upper"
            in [m["text"] for m in r.report["messages"]])
    with pytest.raises(ofxhost.RenderError) as e:
        ofxhost.render(sample_plugins, TESTER, frames=[0], isolate=isolate, extra_args=["--field-to-render", "odd"])
    assert 'Error: invalid field to render "odd", expected none, both, lower or upper' in e.value.stderr


@pytest.mark.parametrize("isolate", [False, True], ids=["in-process", "isolated"])
def test_setable_fielding_in_extra_args(sample_plugins, isolate):
    """hostDemo's --setable-fielding in extra_args, in this process and isolated: describe() lists Tester's
    outputFieldingTest only with it (kOfxImageEffectPropSetableFielding 1), and render() gets the output fielding that
    the plug-in sets (the two hosts' runs: HostSupport/examples/tests/functional/test_field_order.py)."""
    def params(extra_args):
        d = ofxhost.describe(sample_plugins, TESTER, extra_args=extra_args, isolate=isolate)
        return [p["name"] for p in d["contexts"]["OfxImageEffectContextFilter"]["params"]]
    assert "outputFieldingTest" not in params([])
    assert "outputFieldingTest" in params(["--setable-fielding"])
    r = ofxhost.render(sample_plugins, TESTER, params={"outputFieldingTest": 2}, frames=[0], isolate=isolate,
                       extra_args=["--setable-fielding", "--field-order", "Source=lower", "--field-to-render", "lower"])
    assert r.report["clipPreferences"]["outputFielding"] == "OfxFieldUpper"


@pytest.mark.parametrize("isolate", [False, True], ids=["in-process", "isolated"])
def test_gpu_only_in_chain_in_extra_args(sample_plugins, isolate):
    """hostDemo's --gpu-only-in-chain in extra_args, in this process and isolated: only with it, describe() has Tester's
    gpuOnlyInChain flag and the host of render() takes the property (the message of Tester's gpuOnlyInChainTest), also
    after a run with it (the in-process host is made again). It is refused with --ofx14, and without the Natron
    extension. (The GPU renders: HostSupport/examples/tests/functional/test_hostdemo_cli.py.)"""
    import ofxh

    def refused(*extra_args):
        with pytest.raises(ofxhost.RenderError) as e:
            ofxhost.render(sample_plugins, TESTER, frames=[0], isolate=isolate, extra_args=extra_args)
        return e.value.stderr

    if not ofxh.build_config.get("OFX_EXTENSIONS_NATRON"):
        assert "Error: --gpu-only-in-chain needs a hostDemo built with OFX_EXTENSIONS_NATRON" in \
            refused("--gpu-only-in-chain")
        return
    for extra_args, flag, message in (([], None, "refused"), (["--gpu-only-in-chain"], True, "taken"),
                                      ([], None, "refused")):
        d = ofxhost.describe(sample_plugins, TESTER, extra_args=extra_args, isolate=isolate)
        assert d["contexts"]["OfxImageEffectContextFilter"]["flags"].get("gpuOnlyInChain") is flag, extra_args
        r = ofxhost.render(sample_plugins, TESTER, params={"gpuOnlyInChainTest": True}, frames=[0], isolate=isolate,
                           extra_args=extra_args)
        assert f"GPU only in chain: {message}" in [m["text"] for m in r.report["messages"]], extra_args
    assert "Error: --gpu-only-in-chain can't be used with --ofx14 or --ofx11" in \
        refused("--ofx14", "--gpu-only-in-chain")


def test_output_files_failure(sample_plugins, tmp_path):
    """A failed run still writes the report (hostDemo's --report), on the in-process host (#212)."""
    r = ofxhost.render(sample_plugins, "no.such.plugin", extra_args=["--report", "r.json"], check=False)
    assert r.returncode == 1
    j = json.loads((tmp_path / "r.json").read_text())
    assert j["ok"] is False and j["exitStatus"] == 1


# --- the sample host's planning -----------------------------------------------------------------

def test_plan_bounded(sample_plugins, monkeypatch):
    """A diamond whose paths ask a node for different windows: x0 is reached through A (an Invert, the
    whole window) and through B (a Basic, whose RoD is its small Source, so its Mask region of
    interest is small). The second window is inside the first: x0 is planned once, not once per
    path (#212)."""
    planned = []
    original = graphhost._plan_window

    def spy(r, ns, t, window, seen):
        planned.append((ns.name, t, tuple(window)))
        return original(r, ns, t, window, seen)

    monkeypatch.setattr(graphhost, "_plan_window", spy)
    x0 = Node(INVERT, inputs={"Source": "ramp"}, name="x0")
    a = Node(INVERT, inputs={"Source": x0}, name="a")
    b = Node(BASIC, "general", inputs={"Source": "rod:0,0,100,100", "Mask": x0}, name="b")
    top = Node(BASIC, "general", inputs={"Source": a, "Mask": b}, name="top")
    r = graphhost.run(Graph(nodes={"x0": x0, "a": a, "b": b, "top": top}, outputs={"top": None}, frames=[0]),
                      sample_plugins, write=False)
    assert r.ok, r.report["error"]
    assert [p for p in planned if p[0] == "x0"] == [("x0", 0., (0, 0, 720, 576))]


def test_plan_union(monkeypatch):
    """_plan() plans a window inside the union of those planned at a (node, time) once, and the union
    when a window grows it; an empty window plans nothing and doesn't grow the union (#212)."""
    calls = []

    class Ns:
        name = "n"

    def spy(r, ns, t, window, seen):
        calls.append(window)

    monkeypatch.setattr(graphhost, "_plan_window", spy)
    seen = {}
    for w in [(5, 5, 5, 9), (0, 0, 10, 10), (2, 2, 8, 8), (30, 30, 30, 30), (5, 5, 20, 12), (0, 0, 20, 12)]:
        graphhost._plan(None, Ns(), 0., w, seen)
    assert calls == [(0, 0, 10, 10), (0, 0, 20, 12)]
    assert seen == {("n", 0.): (0, 0, 20, 12)}


# --- --gpu-no-software in extra_args (ofxhost's own option: hostDemo has none) -------------------------------------

@pytest.mark.parametrize("api", ["opengl", pytest.param("opencl", marks=pytest.mark.opencl)])
def test_gpu_no_software_extra_args(sample_plugins, api):
    """render(extra_args=["--gpu=opengl" or "--gpu=opencl", "--gpu-no-software"]) refuses the software renderers and
    the OpenCL devices that aren't GPUs: without a hardware one (CI's llvmpipe and PoCL) GPUGain renders on the CPU
    ("openGL"/"openCL" false in the report), with one on it; either way the pixels are the CPU render's, in this
    process and isolated. (#409; the command line, against hostDemo's CPU render:
    HostSupport/examples/tests/functional/test_hostdemo_cli.py::
    test_gpu_no_software.)"""
    import ofxh
    if api == "opengl":
        if not ofxh.build_config.get("OFX_HOSTSUPPORT_OPENGL"):
            skip_or_fail("ofxh was built without OFX_HOSTSUPPORT_OPENGL", "OFXH_REQUIRE_OPENGL")
        renderers = ofxh.opengl_renderers()
        if not renderers:
            skip_or_fail("no OpenGL renderer")
        hardware = any(not r["software"] for r in renderers)
        flag = "openGL"
    else:
        if not ofxh.build_config.get("OFX_HOSTSUPPORT_OPENCL"):
            skip_or_fail("ofxh was built without OFX_HOSTSUPPORT_OPENCL")
        devices = ofxh.opencl_devices()
        flags = ofxhost.describe(sample_plugins, GPUGAIN, extra_args=["--gpu=opencl"])[
            "contexts"]["OfxImageEffectContextFilter"]["flags"]
        if not devices or flags.get("openCLRenderSupported") != "true":
            skip_or_fail("no OpenCL device, or GPUGain was built without OpenCL (OFX_SUPPORTS_OPENCLRENDER)")
        hardware = any(d["gpu"] for d in devices)
        flag = "openCL"
    kw = dict(inputs={"Source": "checker:5"}, params={"scale": 0.5}, depth="float", frames=[0], window=(0, 0, 64, 48))
    cpu = ofxhost.render(sample_plugins, GPUGAIN, **kw).output
    for isolate in (False, True):  # (isolated: the worker's command line takes it too)
        r = ofxhost.render(sample_plugins, GPUGAIN, extra_args=[f"--gpu={api}", "--gpu-no-software"], isolate=isolate,
                           **kw)
        assert {(x["render"][flag], x["render"]["cpuRetry"], x["render"]["ok"]) for x in r.report["renders"]} == \
            {(hardware, False, True)}, isolate
        np.testing.assert_array_equal(r.output, cpu)


def _caches(monkeypatch, max_bytes=None):
    """The image caches of the in-process runs that follow (one per run), each with max_bytes if given."""
    made = []
    original = inprocess._ImageCache.__init__

    def init(self, *args):
        original(self, *([max_bytes] if max_bytes is not None else args))
        made.append(self)

    monkeypatch.setattr(inprocess._ImageCache, "__init__", init)
    return made


@pytest.mark.parametrize("spec", ["file", "ramp", "default"])
def test_input_image_cache(sample_plugins, monkeypatch, tmp_path, spec):
    """The in-process host makes each input image once (hostDemo makes it again at each fetch): GPUGain fetches its
    Source once for each view of each of 5 frames, so a file or a ramp, which don't change with time, is made at the
    first fetch and copied at the others, and the default pattern, drawn with the time and the view, is made at each
    fetch. The outputs are those of renders without the cache (a cache of 0 bytes, which keeps nothing)."""
    if spec == "file":
        ofxhost.write_pfm(tmp_path / "in.pfm", np.random.default_rng(3).random((40, 50, 3), np.float32))
        spec = f"file:{tmp_path / 'in.pfm'}"
    frames = [0, 1, 2, 3, 4]
    fetches = len(frames) * views().count
    misses = fetches if spec == "default" else 1
    caches = _caches(monkeypatch)
    r = ofxhost.render(sample_plugins, GPUGAIN, inputs={"Source": spec}, params=_gains((2, 0.5, 1, 1)), frames=frames)
    (cache,) = caches
    assert (cache.misses, cache.hits) == (misses, fetches - misses)
    monkeypatch.undo()
    caches = _caches(monkeypatch, max_bytes=0)
    d = ofxhost.render(sample_plugins, GPUGAIN, inputs={"Source": spec}, params=_gains((2, 0.5, 1, 1)), frames=frames)
    assert (caches[0].misses, caches[0].hits) == (fetches, 0)
    assert len(r.outputs) == fetches and r.outputs.keys() == d.outputs.keys()
    for k, out in r.outputs.items():
        assert np.array_equal(out, d.outputs[k]), k


def test_input_image_cache_copies_and_bound():
    """Each fetch gets its own copy of a kept image (a plug-in that writes into an input doesn't change the next
    fetch's); the least recently used images are dropped beyond the bound, and one larger than the bound isn't
    kept."""
    cache = inprocess._ImageCache(max_bytes=3 * 400)
    made = []

    def make(v):
        def f():
            made.append(v)
            return np.full((10, 10), v, np.float32)  # (400 bytes)
        return f

    first = cache.get(("a",), make(1.))
    first[:] = 7.
    again = cache.get(("a",), make(1.))
    assert made == [1.] and np.all(again == 1.) and again is not first
    again[:] = 8.
    assert np.all(cache.get(("a",), make(1.)) == 1.)
    for k in "bcd":  # (a is the least recently used when d comes: dropped)
        cache.get((k,), make(2.))
    assert cache.get(("a",), make(3.))[0, 0] == 3. and made[-1] == 3.
    assert (cache.hits, cache.misses) == (2, 5)
    large = inprocess._ImageCache(max_bytes=100)
    large.get(("a",), make(4.))
    large.get(("a",), make(5.))
    assert made[-2:] == [4., 5.] and large.hits == 0
