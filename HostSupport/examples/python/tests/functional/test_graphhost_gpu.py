"""Tests of the sample host's GPU render (ofxhost.graphhost with a graph's "gpu" and the command line's GPU
options, #452): OpenGL, OpenCL, Metal and CUDA renders give the CPU's pixels, the "needed" and CPU rules (#420), the
settings (the JSON and the command line over it), and their usage errors.

The renders run on what the machine has: OpenGL on CI's Mesa llvmpipe (EGL) and the macOS runners' CGL renderer,
OpenCL on PoCL (the opencl marker: CI's Linux OpenCL tree), Metal on macOS (the metal marker), CUDA where there is a
device (the cuda marker: CI has none). Without the API in the ofxh build, a device, or GPUGain built with the API,
they skip (fail with OFXH_REQUIRE=1, OFXH_REQUIRE_OPENGL=1 for the OpenGL build, OFXH_REQUIRE_CUDA=1 for CUDA).
"""

import json

import pytest

from ofxhost import constants
from ofxhost.graph import Gpu, Graph, Node, Project, loads
from ofxhost.testing import assert_close, require_ofxh
from ofxhost_helpers import GPUGAIN, require_gpu, run_graph

require_ofxh()  # (the whole module: skipped, or failed with OFXH_REQUIRE=1)
import ofxh  # noqa: E402
from ofxhost import cli, graphhost  # noqa: E402

pytestmark = pytest.mark.usefixtures("tmp_cwd")

INVERT = "net.sf.openfx.invertPlugin"
TESTER = "net.sf.openfx.GenericTestPlugin"
_APIS = [pytest.param("opengl", id="opengl"), pytest.param("opencl", marks=pytest.mark.opencl, id="opencl"),
         pytest.param("metal", marks=pytest.mark.metal, id="metal"),
         pytest.param("cuda", marks=pytest.mark.cuda, id="cuda")]


def _graph(scale_r: float = 0.5, **settings) -> Graph:
    """GPUGain (scale 0.5) on a checker, Invert (a CPU-only plug-in) on it, then GPUGain (per-component gains, red
    scale_r), over two frames, in a small project (GPUGain renders the whole project: it has no multiple
    resolutions)."""
    first = Node(GPUGAIN, params={"scale": 0.5}, inputs={"Source": "checker:5"}, name="first")
    inv = Node(INVERT, inputs={"Source": first}, name="inv")
    second = Node(GPUGAIN, params={"scaleR": scale_r, "scaleG": 0.25, "scaleB": 0.75, "scaleA": 1.},
                  inputs={"Source": inv}, name="second")
    return Graph.of(second, frames=[0, 1], project=Project(size=(40., 30.), pixel_aspect_ratio=1.), **settings)


@pytest.mark.parametrize("api", _APIS)
def test_gpu_render_matches_cpu(sample_plugins, api):
    """A graph rendered with a GPU API gives the CPU render's pixels (within the tolerance of ofxh's tests:
    1e-3 for OpenGL's float textures, test_opengl.py; 1e-6 otherwise), each render and sequence action of the
    GPUGain nodes is sent with the API (ofxGPURender.h: the plug-in "should check the property
    kOfxImageEffectPropOpenGLEnabled passed as an in argument to the following actions, kOfxImageEffectActionRender,
    kOfxImageEffectActionBeginSequenceRender, kOfxImageEffectActionEndSequenceRender"), with no CPU retry, those of
    the CPU-only Invert between them without it, and the report says what ofxh made (#452)."""
    require_gpu(sample_plugins, api)
    cpu = run_graph(_graph(), sample_plugins)
    gpu = run_graph(_graph(gpu=Gpu(api)), sample_plugins)
    assert gpu.report["host"]["gpu"]["api"] == api and "error" not in gpu.report["host"]["gpu"]["made"]
    assert cpu.report["host"]["gpu"] == {"api": "cpu", "device": None, "software": True, "made": None}
    for name, on in (("first", True), ("inv", False), ("second", True)):
        node = gpu.report["nodes"][name]
        assert {(x["gpu"], x["cpuRetry"], x["ok"]) for x in node["renders"]} == {(on, False, True)}, name
        for action in ("beginSequenceRender", "endSequenceRender"):
            assert [a["gpu"] for a in node["actions"] if a["action"] == action] == [on], (name, action)
        assert "gpu" not in cpu.report["nodes"][name]["renders"][0]
        assert all("gpu" not in a for a in cpu.report["nodes"][name]["actions"])
    for t in (0., 1.):
        assert gpu.images["second"][t].bounds == cpu.images["second"][t].bounds == (0, 0, 40, 30)
        assert_close(gpu.images["second"][t].pixels, cpu.images["second"][t].pixels,
                     atol=1e-3 if api == "opengl" else 1e-6, msg=f"t={t}")


def test_gpu_failure_renders_again_on_the_cpu(sample_plugins):
    """A GPU render that fails with kOfxStatGPURenderFailed is rendered again on the CPU (ofxGPURender.h: "If a
    plug-in returns kOfxStatGLRenderFailed, the host should retry the render with OpenGL rendering disabled"), and
    gives the CPU's pixels: GPUGain's OpenGL path fails for a scale above 1 (its vertex colours are clamped), its
    input node still renders with OpenGL (#452)."""
    require_gpu(sample_plugins, "opengl")
    cpu = run_graph(_graph(2.), sample_plugins)
    gpu = run_graph(_graph(2., gpu=Gpu("opengl")), sample_plugins)
    assert {(x["gpu"], x["cpuRetry"]) for x in gpu.report["nodes"]["first"]["renders"]} == {(True, False)}
    assert {(x["gpu"], x["cpuRetry"]) for x in gpu.report["nodes"]["inv"]["renders"]} == {(False, False)}
    assert {(x["gpu"], x["cpuRetry"]) for x in gpu.report["nodes"]["second"]["renders"]} == {(False, True)}
    for t in (0., 1.):
        assert_close(gpu.images["second"][t].pixels, cpu.images["second"][t].pixels, atol=1e-3, msg=f"t={t}")


@pytest.mark.parametrize("prop, value", [(constants.kOfxImageEffectPropCPURenderSupported, "false"),
                                         (constants.kOfxImageEffectPropOpenGLRenderSupported, "needed")],
                         ids=["cpu-false", "opengl-needed"])
def test_no_cpu_plugin_renders_on_its_gpu(sample_plugins, monkeypatch, prop, value):
    """A plug-in that can't render on the CPU (ImageEffect::canRenderOnCPU(), #420:
    kOfxImageEffectPropCPURenderSupported "false", or OpenGL "needed": "this means that an plug-in has to have
    OpenGL support, without which it cannot work", ofxGPURender.h) renders with OpenGL when the graph has it,
    without a CPU retry; without a GPU API it is an error (test_graphhost_regressions.py::
    test_no_render_of_a_plugin_that_cannot_render_on_the_cpu). GPUGain, with the property set as the plug-in's
    in createInstance (#452)."""
    require_gpu(sample_plugins, "opengl")

    class NoCPU(graphhost.Instance):
        def create_instance_action(self):
            st = super().create_instance_action()
            self.props.set_as_plugin(prop, value)
            return st

    monkeypatch.setattr(graphhost, "Instance", NoCPU)
    node = Node(GPUGAIN, params={"scale": 0.5}, inputs={"Source": "ramp"}, name="gain")
    g = Graph.of(node, frames=[0], project=Project(size=(16., 8.), pixel_aspect_ratio=1.), gpu=Gpu("opengl"))
    r = run_graph(g, sample_plugins)
    assert [(x["gpu"], x["cpuRetry"]) for x in r.report["nodes"]["gain"]["renders"]] == [(True, False)]


def test_support_change_in_begin_sequence(sample_plugins, monkeypatch):
    """A plug-in may change its GPU support on the instance ("the plug-in can during instance change switch from true
    to false and false to true", kOfxImageEffectPropOpenGLRenderSupported, ofxGPURender.h): GPUGain sets OpenGL
    "false" in its beginSequenceRender. The render after it is on the CPU, without OpenGL (gpu false): the GPU
    option of the render is that of the instance after its begin, not before (ofxh refuses a stale opengl=True with
    ValueError). The renders here are the [t, t] ones of the Tester's analyse, whose begin comes between the inputs
    and the render (review of #452)."""
    require_gpu(sample_plugins, "opengl")

    class Switch(graphhost.Instance):
        def begin_sequence_render_action(self, *args, **kw):
            st = super().begin_sequence_render_action(*args, **kw)
            if self.node.name == "gain":
                self.props.set_as_plugin(constants.kOfxImageEffectPropOpenGLRenderSupported, "false")
            return st

    monkeypatch.setattr(graphhost, "Instance", Switch)
    gain = Node(GPUGAIN, params={"scale": 0.5}, inputs={"Source": "ramp"}, name="gain")
    tester = Node(TESTER, params={"analyseButton": None}, inputs={"Source": gain}, name="t")
    g = Graph(nodes={"gain": gain, "t": tester}, outputs={"t": None}, frames=[0],
              project=Project(size=(16., 8.), pixel_aspect_ratio=1., frame_range=(0., 2.)), gpu=Gpu("opengl"))
    r = run_graph(g, sample_plugins)
    renders = r.report["nodes"]["gain"]["renders"]
    assert len(renders) >= 3 and {(x["gpu"], x["cpuRetry"], x["ok"]) for x in renders} == {(False, False, True)}


def test_gpu_json_and_overrides():
    """The graph's "gpu" object, {api, device, software}: saved and loaded with the values of ofxhost.hostdemo's
    options ("cpu" for none; device: OpenGL's BACKEND:ID, OpenCL's PLATFORM:DEVICE, Metal's and CUDA's INDEX, null
    for the default), absent when the graph has none; the command line's settings override it,
    key by key, and an API other than the graph's replaces all its settings (its device and software are that
    API's) (#452)."""
    g = Graph.of(Node(INVERT, inputs={"Source": "ramp"}), gpu=Gpu("opencl", device="0:1", software=False))
    doc = g.to_json()
    assert doc["gpu"] == {"api": "opencl", "device": "0:1", "software": False}
    assert list(doc) == ["schema", "schemaVersion", "render", "gpu", "outputs", "nodes"]
    assert loads(g.dumps()).gpu == g.gpu
    assert "gpu" not in Graph.of(Node(INVERT)).to_json() and loads(Graph.of(Node(INVERT)).dumps()).gpu is None
    assert loads(json.dumps(dict(doc, gpu={"api": "cpu"}))).gpu == Gpu()
    assert g.gpu.merged({"device": "1:0"}) == Gpu("opencl", device="1:0", software=False)
    assert g.gpu.merged({"api": "opencl", "software": True}) == Gpu("opencl", device="0:1")
    assert g.gpu.merged({"api": "metal"}) == Gpu("metal")
    assert g.gpu.merged({"api": ""}) == Gpu()
    # --gpu's values: "cpu" is no API; anything else, and an unknown key, is a ValueError (review of #452)
    assert g.gpu.merged({"api": "cpu"}) == Gpu() and Gpu().merged({"api": "opengl"}) == Gpu("opengl")
    for bad in ({"api": "vulkan"}, {"api": 1}, {"api": None}, {"gpus": "opengl"}, {"renderer": "cgl:0"},
                {"software": "no"}, {"device": 0}):
        with pytest.raises(ValueError):
            g.gpu.merged(bad)
    assert "cpu" not in Gpu("vulkan").error() and "Gpu()" in Gpu("cpu").error() and not Gpu("metal").error()
    # one device key: OpenGL's renderer (BACKEND:ID), else the API's device id (D1 of #452's review)
    assert not Gpu("opengl", "egl-device:0").error() and not Gpu("metal", "1").error()
    assert Gpu("opengl", "0").error() == "GPU device '0': OpenGL's is BACKEND:ID (see --gpu-renderers)"
    assert Gpu("opencl", "egl-device:0").error() == \
        "GPU device 'egl-device:0': OpenCL's is PLATFORM:DEVICE (see --gpu-devices)"
    assert Gpu("cuda", "0:1").error() == "GPU device '0:1': CUDA's is INDEX (see --gpu-devices)"
    assert "needs a GPU API" in Gpu("", "0").error()


@pytest.mark.parametrize("gpu, error", [({"api": "cpu"}, None), ({"device": "0:0", "bogus": 1}, "unknown key 'bogus'"),
                                        ({"api": "vulkan"}, "unknown api 'vulkan'")],
                         ids=["cpu", "unknown-key", "unknown-api"])
def test_run_gpu_overrides(sample_plugins, gpu, error):
    """graphhost.run(gpu=...) takes --gpu's values ("cpu": no API, not an API "cpu" the build lacks), and refuses an
    unknown key or API as a failed run (the report's error), not a TypeError out of run() (review of #452)."""
    r = graphhost.run(Graph.of(Node(INVERT, inputs={"Source": "ramp"}), frames=[0]), sample_plugins, gpu=gpu)
    if error is None:
        assert r.ok and r.report["host"]["gpu"]["api"] == "cpu", r.report["error"]
    else:
        assert not r.ok and error in r.report["error"], r.report["error"]


def _cli(sample_plugins, capsys, gpu, *args):
    """python -m ofxhost render of an Invert graph whose "gpu" is gpu (None: none), with args: (exit status,
    stderr, the report or None)."""
    g = Graph.of(Node(INVERT, inputs={"Source": "ramp"}, name="inv"), frames=[0],
                 project=Project(size=(8., 6.), pixel_aspect_ratio=1.))
    doc = g.to_json()
    if gpu is not None:
        doc["gpu"] = gpu
    with open("g.json", "w") as f:
        json.dump(doc, f)
    try:
        status = cli.main([a for d in sample_plugins for a in ("-b", str(d))] +
                          ["render", "g.json", "--report", "r.json", *args])
    except SystemExit as e:  # (argparse's usage errors)
        status = e.code
    err = capsys.readouterr().err
    try:
        with open("r.json") as f:
            report = json.load(f)
    except OSError:
        report = None
    return status, err, report


def test_command_line_over_json(sample_plugins, capsys, monkeypatch):
    """--gpu=cpu over a graph's Metal render with a device: the command line replaces the graph's settings, and the
    run renders on the CPU, whatever the build (#452)."""
    monkeypatch.delenv("OFX_PLUGIN_PATH", raising=False)
    status, err, report = _cli(sample_plugins, capsys, {"api": "metal", "device": "0"}, "--gpu=cpu")
    assert status == 0, err
    assert report["host"]["gpu"] == {"api": "cpu", "device": None, "software": True, "made": None}
    assert "gpu" not in report["nodes"]["inv"]["renders"][0]


def test_filter_gpu_save_graph(sample_plugins, capsys, monkeypatch):
    """python -m ofxhost filter --gpu=opengl: the scan and the run share one host (one context), the render is on
    OpenGL, and --save-graph saves the GPU settings with the graph (review of #452)."""
    import numpy as np
    import ofxhost
    require_gpu(sample_plugins, "opengl")
    monkeypatch.delenv("OFX_PLUGIN_PATH", raising=False)
    ofxhost.write_pfm("in.pfm", np.full((6, 8, 3), 0.5, np.float32))
    status = cli.main([a for d in sample_plugins for a in ("-b", str(d))] +
                      ["filter", GPUGAIN, "in.pfm", "out.pfm", "-s", "scale=0.5", "--gpu=opengl", "--save-graph",
                       "g.json", "--report", "r.json"])
    assert status == 0, capsys.readouterr().err
    with open("g.json") as f:
        assert json.load(f)["gpu"] == {"api": "opengl", "device": None, "software": True}
    with open("r.json") as f:
        report = json.load(f)
    assert [(x["gpu"], x["cpuRetry"]) for x in report["nodes"]["GPUGain"]["renders"]] == [(True, False)]


def _missing_api():
    """A GPU API this ofxh build lacks, or None."""
    return next((a for a in ("opengl", "opencl", "metal", "cuda")
                 if not ofxh.build_config.get(f"OFX_HOSTSUPPORT_{a.upper()}")), None)


def _device_api():
    """An API with devices (OpenCL, Metal, CUDA) of this ofxh build, or None."""
    return next((a for a in ("opencl", "metal", "cuda") if ofxh.build_config.get(f"OFX_HOSTSUPPORT_{a.upper()}")),
                None)


# (case id: the graph's "gpu" or None, the command line's GPU options, the exit status, the message; "missing" and
# "no-device" are filled in by the test, from the build)
_USAGE_ERRORS = [
    ("unknown-api", None, ["--gpu=vulkan"], 2, "invalid GPU API 'vulkan'"),
    ("unknown-api-json", {"api": "vulkan"}, [], 1, '"api" is opengl, opencl, metal, cuda or cpu'),
    ("bad-renderer", None, ["--gpu=opengl", "--gpu-renderer=egl:x"], 2, "expected BACKEND:ID"),
    ("bad-device-json", {"api": "opencl", "device": "0"}, [], 1, "GPU device '0': OpenCL's is PLATFORM:DEVICE"),
    ("renderer-key-json", {"api": "opengl", "renderer": "cgl:0"}, [], 1, "an object with some of api, device"),
    ("opengl-device-not-renderer", {"api": "opengl"}, ["--gpu-device=0"], 1, "GPU device '0': OpenGL's is BACKEND:ID"),
    ("device-without-api", None, ["--gpu-device=0"], 1, "a GPU device needs a GPU API"),
    ("renderer-without-api", None, ["--gpu-renderer=cgl:0"], 1, "a GPU device needs a GPU API"),
    ("renderer-and-device", None, ["--gpu=opengl", "--gpu-renderer=cgl:0", "--gpu-device=0"], 2, "not allowed with"),
    ("no-software-metal", None, ["--gpu=metal", "--gpu-no-software"], 1, "--gpu-no-software needs --gpu=opengl"),
    ("missing-api", None, "missing", 1, "ofxh was built without OFX_HOSTSUPPORT_"),
    ("no-such-device", None, "no-device", 1, "no "),
]


@pytest.mark.parametrize("json_gpu, args, status_, message", [pytest.param(*c[1:], id=c[0]) for c in _USAGE_ERRORS])
def test_usage_errors(sample_plugins, capsys, monkeypatch, json_gpu, args, status_, message):
    """The errors of the GPU settings, as ofxhost.hostdemo's of its options: an unknown API or key, a device that
    isn't the API's BACKEND:ID (OpenGL), PLATFORM:DEVICE or INDEX, a device without an API, both --gpu-renderer and
    --gpu-device (the same device key), --gpu-no-software with Metal (its devices are GPUs), an API the ofxh build
    lacks, and a chosen device that doesn't exist (an error, as hostDemo's --gpu-renderer, not a CPU render). A
    command-line value that isn't one (--gpu, --gpu-renderer), or both device options, is an argparse usage error:
    status 2, no report. The others, in the graph or in the command line's settings over it, fail the run: status
    1 and the report's error (#452)."""
    monkeypatch.delenv("OFX_PLUGIN_PATH", raising=False)
    if args == "missing":
        api = _missing_api()
        if api is None:
            pytest.skip("ofxh was built with all the GPU APIs (the macOS builds): no API it lacks")
        args = [f"--gpu={api}"]
    elif args == "no-device":
        api = _device_api()
        if api is None:
            pytest.skip("ofxh was built without OpenCL, Metal and CUDA")
        device = "99:99" if api == "opencl" else "99"
        args, message = [f"--gpu={api}", f"--gpu-device={device}"], f"--gpu-device={device}: no "
    status, err, report = _cli(sample_plugins, capsys, json_gpu, *args)
    assert status == status_ and message in err, err
    if status == 1:
        assert not report["ok"] and message in report["error"]
    else:
        assert report is None
