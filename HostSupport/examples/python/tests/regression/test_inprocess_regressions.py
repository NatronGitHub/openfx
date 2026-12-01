"""Regression tests of the in-process backend (ofxhost.inprocess) and of the sample host (ofxhost.graphhost):
each names the issue or the review that found the bug."""

import ctypes
import gc
import json
import os
import threading
import time as _time
import weakref

import numpy as np
import pytest

import ofxhost
from ofxhost.constants import kOfxImageEffectContextFilter, kOfxImageEffectOutputClipName
from ofxhost.graph import Graph, Node
from ofxhost.testing import assert_close, check_backend, suite_function, views
from ofxhost_helpers import (CLIP_GET_HANDLE, CLIP_GET_IMAGE, CLIP_GET_ROD, CLIP_HANDLE_FN, CLIP_RELEASE_IMAGE,
                             GET_IMAGE_FN, GET_POINTER_FN, IMAGE_EFFECT, PROP_GET_POINTER, PROPERTY, RELEASE_FN, ROD_FN,
                             compare_backends, hostdemo_ramp)

check_backend("inprocess")  # (the whole module: skipped, or failed with OFXH_REQUIRE=1)
from ofxhost import graphhost, inprocess  # noqa: E402

pytestmark = pytest.mark.usefixtures("tmp_cwd")

INVERT = "net.sf.openfx.invertPlugin"
TESTER = "net.sf.openfx.GenericTestPlugin"
GPUGAIN = "com.OpenFXSample.GPUGain"


@pytest.mark.parametrize("extra_args, refused, presses", [([], 25, 1), (["-s", "analyseButton"], 50, 2)],
                         ids=["one-press", "two-presses"])
def test_refused_images_are_all_counted(both, extra_args, refused, presses):
    """Each image too large for hostDemo (more than 2^28 pixels) is an image fetch error, with its message, as in
    hostDemo, on both backends: the Tester's analyse button fetches its Source at each frame of its range (0 to 24)
    outside a render, where the whole RoD is fetched: 25 errors for a press. The same refused fetch twice (the same
    bounds at the same time: the button pressed again, with -s in extra_args) is two errors: 50, not 25. That
    would have failed with the (bounds, time) de-duplication removed in #207 (7b2d5de9, #211). (During a render,
    the samples fetch within the render window, with the default RoI; a tiled plug-in with a large RoI, or
    explicit fetch bounds, could make several refused fetches in one render.)"""
    s, i = compare_backends(both, TESTER, inputs={"Source": "rod:0,0,40000,40000"}, params={"analyseButton": None},
                            extra_args=extra_args, frames=[0], query=True)
    for r in (s, i):
        assert r.stderr.count("too large (more than 268435456 pixels)") == refused, r.stderr
        pressed = [a for a in r.report["actions"] if a["action"] == "instanceChanged"]
        assert [a["param"] for a in pressed] == ["analyseButton"] * presses


def test_alpha_input_of_invert(sample_plugins):
    """Invert needs the same components on Source and Output. The render runs in the filter context,
    where the spec doesn't let the host remap the output, so it is the Source's Alpha; in the general
    context, the default output is "RGBA if any of the inputs is RGBA - otherwise A if the effect has
    any inputs" (ofxClipPreferences.rst). With an RGBA output, the render failed (#332)."""
    r = ofxhost.render(sample_plugins, INVERT, inputs={"Source": "ramp"}, components={"Source": "alpha"},
                       frames=[0], window=(0, 0, 8, 6), backend="inprocess")
    clips = r.report["clipPreferences"]["clips"]
    assert clips["Source"]["components"] == "OfxImageComponentAlpha"
    assert clips["Output"]["components"] == "OfxImageComponentAlpha"
    assert r.output.shape == (6, 8, 1)
    assert_close(r.output[..., 0], 1 - hostdemo_ramp(), atol=1e-6)


@pytest.mark.parametrize("host", ["inprocess", "graphhost"])
def test_worker_threads_fetch_the_output_first(sample_plugins, monkeypatch, host):
    """Several worker threads of a plug-in (here Python threads that call the image effect suite through
    ctypes, started and joined in the first fetch of the output image, as a plug-in's OpenMP loop
    would) are the first to fetch the output image, concurrently (each one's get_image() sleeps, so
    that they all run it before one of them returns), and ask for the output's RoD. Each fetch works,
    without a RoD action on a worker (which ofxh refuses), and there is one output image in the render:
    the same image (handle and pixel data) for every fetch, the main thread's too. The arrays that the
    other get_image() calls made are dropped, not leaked: none is alive after the render. (Review round 1 of
    #212, 2381af31: lost pixels and a leaked image.)"""
    n = 4
    seen = {"images": [], "data": [], "rods": []}
    made = []  # weak references to the pixel arrays of the output's get_image() calls
    clip_class = inprocess._Clip if host == "inprocess" else graphhost.Clip
    original = clip_class.get_image

    def get_image(self, time, view, bounds, plane="Colour"):
        main = threading.current_thread() is threading.main_thread()
        if self.is_output and main and not seen["images"]:
            handle = ctypes.c_void_p()
            get_handle = suite_function(IMAGE_EFFECT, 1, CLIP_GET_HANDLE, CLIP_HANDLE_FN)
            st = get_handle(ctypes.c_void_p(self.instance.handle), b"Output", ctypes.byref(handle), None)
            assert st == 0

            def worker():
                img = ctypes.c_void_p()
                st = suite_function(IMAGE_EFFECT, 1, CLIP_GET_IMAGE, GET_IMAGE_FN)(handle, time, None,
                                                                                    ctypes.byref(img))
                data = ctypes.c_void_p()
                if st == 0:
                    get_pointer = suite_function(PROPERTY, 1, PROP_GET_POINTER, GET_POINTER_FN)
                    get_pointer(img, b"OfxImagePropData", 0, ctypes.byref(data))
                seen["images"].append((st, img.value))
                seen["data"].append(data.value)
                rod = (ctypes.c_double * 4)()
                get_rod = suite_function(IMAGE_EFFECT, 1, CLIP_GET_ROD, ROD_FN)
                seen["rods"].append((get_rod(handle, time, ctypes.byref(rod)), tuple(rod)))
                if st == 0:
                    suite_function(IMAGE_EFFECT, 1, CLIP_RELEASE_IMAGE, RELEASE_FN)(img)

            threads = [threading.Thread(target=worker) for _ in range(n)]
            for t in threads:
                t.start()
            for t in threads:
                t.join()
        elif self.is_output and not main:
            _time.sleep(0.05)  # (lets the other workers into get_image(): they race)
        r = original(self, time, view, bounds, plane)
        if self.is_output and r is not None:
            made.append(weakref.ref(r.pixels))
        return r

    monkeypatch.setattr(clip_class, "get_image", get_image)
    if host == "inprocess":
        r = ofxhost.render(sample_plugins, INVERT, inputs={"Source": "rod:0,0,768,576"}, frames=[0],
                           window=(0, 0, 8, 6), backend="inprocess")
        assert r.report["ok"]
        assert np.all(r.output == 1.)  # (Invert of transparent black: the plug-in rendered into the image)
    else:
        r = graphhost.run(Graph.of(Node(INVERT, inputs={"Source": "ramp"}), frames=[0], window=(0, 0, 8, 6)),
                          sample_plugins, write=False)
        assert r.ok, r.report["error"]
    assert [st for st, _ in seen["images"]] == [0] * n  # kOfxStatOK
    assert len({h for _, h in seen["images"]}) == 1  # one image
    assert len(set(seen["data"])) == 1 and seen["data"][0]
    assert seen["rods"] == [(0, (0., 0., 768., 576.))] * n
    # (each worker's get_image(), then the main thread's, and the main thread's in each other view)
    assert len(made) == n + (views().count if host == "inprocess" else 1)
    del r
    gc.collect()
    assert [w for w in made if w() is not None] == []  # (none leaked)


def test_renders_from_several_threads(sample_plugins):
    """Renders started at once from several Python threads run one after the other: each gets its own
    output, and the current directory and the file descriptors 1 and 2 (which each render changes until
    it returns) are the caller's again (#292, fixed in #341)."""
    # (the host, before the threads)
    ofxhost.render(sample_plugins, INVERT, inputs={"Source": "ramp"}, frames=[0], backend="inprocess")
    before = os.getcwd(), [(os.fstat(fd).st_dev, os.fstat(fd).st_ino) for fd in (1, 2)]
    n = 4
    start = threading.Barrier(n, timeout=60)
    results, errors = {}, []

    def one(k):
        try:
            start.wait()
            results[k] = ofxhost.render(sample_plugins, INVERT, inputs={"Source": f"solid:{k / 8},0,0,1"},
                                        frames=[0], backend="inprocess")
        except Exception as e:  # (reported by the assert below)
            errors.append(repr(e))

    threads = [threading.Thread(target=one, args=(k,)) for k in range(n)]
    for t in threads:
        t.start()
    for t in threads:
        t.join(60)
    assert not any(t.is_alive() for t in threads)
    assert not errors, errors
    assert sorted(results) == list(range(n))
    for k, r in results.items():
        assert_close(r.output[..., 0], 1 - k / 8, atol=1e-6)
    assert (os.getcwd(), [(os.fstat(fd).st_dev, os.fstat(fd).st_ino) for fd in (1, 2)]) == before


def test_non_finite_statistics_are_null(sample_plugins, tmp_path):
    """An output with infinite values (3e38 * 10 overflows float): its min, max and mean are null in
    the report, as hostDemo writes NaN and infinities (hostDemoJson.h), and the report, in memory and written
    with --report, is strict JSON (review round 1 of #212, 2381af31)."""
    r = ofxhost.render(sample_plugins, GPUGAIN, inputs={"Source": "solid:3e38,0.5,0.25,1"},
                       params={"scaleR": 10}, frames=[0], window=(0, 0, 4, 4), extra_args=["--report", "r.json"],
                       backend="inprocess")
    out = r.report["renders"][0]["output"]
    assert out["min"][0] is None and out["max"][0] is None and out["mean"][0] is None
    assert out["mean"][1] == 0.5
    json.dumps(r.report, allow_nan=False)

    def strict(c):
        raise ValueError(c)
    assert json.loads((tmp_path / "r.json").read_text(), parse_constant=strict) == json.loads(json.dumps(r.report))


class _StickyGPUInstance:
    """A stand-in for an ofxh instance in _render_sequence(): it renders with the API until a frame makes it
    unusable (render_mode() then says "cpu"), and its sequence actions refuse that API then, as ofxh's do
    (ValueError, before anything is sent)."""

    def __init__(self, api: str, mode: str):
        self.api, self.mode = api, mode  # e.g. ("cuda", "cuda"), ("opencl", "opencl-buffers")
        self.clips = {kOfxImageEffectOutputClipName: object()}
        self.sent: list = []  # (action, its GPU keyword arguments)
        self.opengl_result = self.opencl_result = self.metal_result = self.cuda_result = ""

    def render_mode(self, opencl=False, metal=False, cuda=False):
        uses = {"opengl": not (opencl or metal or cuda), "opencl": opencl, "metal": metal, "cuda": cuda}[self.api]
        return self.mode if uses else "cpu"

    def _action(self, name, first, last, opengl=False, opencl="", metal="", cuda=False, **seq):
        gpu = {k: v for k, v in dict(opengl=opengl, opencl=opencl, metal=metal, cuda=cuda).items() if v}
        if gpu and self.render_mode(**{k: True for k in gpu if k != "opengl"}) == "cpu":
            raise ValueError(f"{name}: the instance doesn't render with {self.api}")
        self.sent.append((name, gpu))
        setattr(self, f"{self.api}_result", "ok" if gpu else "")
        return inprocess.ofxh.Stat.OK

    def begin_sequence_render_action(self, *args, **kw):
        return self._action("begin", *args, **kw)

    def end_sequence_render_action(self, *args, **kw):
        return self._action("end", *args, **kw)


@pytest.mark.parametrize("api, mode, option", [("cuda", "cuda", {"cuda": True}),
                                               ("opengl", "opengl", {"opengl": True}),
                                               ("opencl", "opencl-buffers", {"opencl": "buffers"}),
                                               ("metal", "metal-textures", {"metal": "textures"})],
                         ids=["cuda", "opengl", "opencl", "metal"])
def test_gpu_end_sequence_after_the_api_failed(monkeypatch, api, mode, option):
    """A sticky CUDA error during a frame makes the CUDA device unusable (Device::usable() false): the instance
    no longer renders with CUDA (render_mode(cuda=True) is "cpu"), and ofxh refuses
    end_sequence_render_action(cuda=True) with ValueError. The in-process backend sent End with CUDA because
    Begin had it, and the ValueError came out as a traceback with no report; hostDemo's session refuses End,
    which then runs on the CPU. End now goes with Begin's API only if the instance still renders with it (week
    review #395). Only CUDA can change during a sequence (an OpenGL attachment that fails at Begin gives
    "not_sent", and End already ran on the CPU; the OpenCL and Metal modes don't change): the other three cases
    guard the code that is the same for every API. The fake CUDA driver of cudaRenderChecks can't be given to
    ofxh: the instance here is a stand-in, and the frames only make the API unusable."""
    inst = _StickyGPUInstance(api, mode)

    def frames(run, inst_, out_clip, sequential, renders):
        inst.mode = "cpu"

    monkeypatch.setattr(inprocess, "_render_frames", frames)
    job = inprocess.Job(GPUGAIN, kOfxImageEffectContextFilter, [], [], "float", [0.], gpu=api)
    inprocess._render_sequence(inprocess._Run(job), inst, {"actions": [], "renders": []})
    assert inst.sent == [("begin", option), ("end", {})]


@pytest.mark.parametrize("gpu", ["cpu", "vulkan"])
def test_gpu_job_without_an_api(sample_plugins, tmp_cwd, gpu):
    """A Job whose gpu isn't one of the four APIs ("cpu": hostDemo's --gpu=cpu, or any other value) renders on
    the CPU, with status 0 and no GPU flag in the report, as before the de-duplication of #398, which looked up
    an ofxh.cpu_device() (AttributeError) and gave render_mode() a cpu= argument (TypeError) (week review
    #395)."""
    job = inprocess.Job(INVERT, kOfxImageEffectContextFilter, [], [], "float", [0.], gpu=gpu)
    ret, report, outputs = inprocess.run_job(tuple(str(p) for p in sample_plugins), job)
    assert ret == 0 and list(outputs) == views().keys(0.), report
    assert all(not {"openGL", "openCL", "metal", "cuda"} & set(r["render"]) for r in report["renders"])


@pytest.mark.parametrize("gpu", ["opengl", "opencl", "metal", "cuda"])
def test_gpu_extra_args(both, gpu):
    """README.md's extra_args=["--gpu=opengl"], ["--gpu=opencl"]... render GPUGain as hostDemo does on both
    backends: the same report (its render flags included: with the API if there is a context or device, else on
    the CPU, with the same warning) and pixels; where ofxh and hostDemo were built without the API, the same
    error (status 1). The in-process backend refused them with ValueError (week review #395)."""
    kw = dict(inputs={"Source": "checker:5"}, params={"scale": 0.5}, frames=[0], window=(0, 0, 64, 48),
              extra_args=[f"--gpu={gpu}"])
    if inprocess.ofxh.build_config.get(f"OFX_HOSTSUPPORT_{gpu.upper()}"):
        s, i = compare_backends(both, GPUGAIN, **kw)
        assert s.returncode == i.returncode == 0, (s.stderr, i.stderr)
        assert s.stderr.count("rendering on the CPU") == i.stderr.count("rendering on the CPU")
        return
    for backend in ofxhost.BACKENDS:
        with pytest.raises(ofxhost.HostDemoError) as e:
            ofxhost.render(both, GPUGAIN, backend=backend, **kw)
        assert e.value.returncode == 1 and f"--gpu={gpu}: " in e.value.stderr, (backend, e.value.stderr)


@pytest.mark.parametrize("extra_args", [["--gpu-renderer=cgl:0"], ["--gpu=opengl", "--gpu-renderer=nocolon"],
                                        ["--ofx14", "--gpu=opencl"], ["--ofx14", "--gpu=metal"],
                                        ["--ofx14", "--gpu=cuda"]],
                         ids=["renderer-without-opengl", "renderer-malformed", "ofx14-opencl", "ofx14-metal",
                              "ofx14-cuda"])
def test_gpu_extra_args_usage_errors(both, extra_args):
    """The GPU options of extra_args that hostDemo refuses (--gpu-renderer without --gpu=opengl, or not
    BACKEND:ID; an OFX 1.5 GPU API with --ofx14) give its message and status 1 on both backends, before any
    render (week review #395).

    Where hostDemo and ofxh were built without OFX_HOSTSUPPORT_OPENGL (the pip-install weekly job), hostDemo
    refuses --gpu=opengl before it reads --gpu-renderer, and the in-process backend checks the options before
    the build: renderer-malformed then gives each backend's own first error, which the test checks instead
    of comparing them (#444)."""
    lines = {}
    for backend in ofxhost.BACKENDS:
        with pytest.raises(ofxhost.HostDemoError) as e:
            ofxhost.render(both, GPUGAIN, frames=[0], extra_args=extra_args, backend=backend)
        assert e.value.returncode == 1, (backend, e.value.stderr)
        lines[backend] = [x for x in e.value.stderr.splitlines() if x.startswith("Error: ")][:1]
    if "--gpu=opengl" in extra_args and not inprocess.ofxh.build_config.get("OFX_HOSTSUPPORT_OPENGL"):
        assert lines == {
            "subprocess": ["Error: --gpu=opengl: hostDemo was built without OFX_HOSTSUPPORT_OPENGL"],
            "inprocess": ["Error: --gpu-renderer: 'nocolon': expected BACKEND:ID (see --gpu-renderers)"],
        }, lines
        return
    assert lines["subprocess"] == lines["inprocess"] and lines["subprocess"], lines


@pytest.mark.parametrize("prop, value", [("OfxImageEffectPropCPURenderSupported", "false"),
                                         ("OfxImageEffectPropOpenGLRenderSupported", "needed")],
                         ids=["cpu-false", "opengl-needed"])
def test_no_cpu_render_without_gpu(sample_plugins, monkeypatch, prop, value):
    """Without --gpu, a plug-in whose kOfxImageEffectPropCPURenderSupported is "false", or that "needs" a GPU render
    (ImageEffect::canRenderOnCPU()), isn't rendered: hostDemo's error, and status 1; it was rendered on the CPU
    (#426). In-process only: the property is set as the plug-in's in createInstance (no sample plug-in says so and
    describes itself to a host without OpenGL); hostDemo prints the same error."""
    class NoCPU(inprocess._Instance):
        def create_instance_action(self):
            st = super().create_instance_action()
            self.props.set_as_plugin(prop, value)
            return st

    monkeypatch.setattr(inprocess, "_Instance", NoCPU)
    with pytest.raises(ofxhost.HostDemoError) as e:
        ofxhost.render(sample_plugins, INVERT, inputs={"Source": "ramp"}, frames=[0], backend="inprocess")
    assert e.value.returncode == 1, e.value.stderr
    assert ('Error: the plug-in can\'t render on the CPU (kOfxImageEffectPropCPURenderSupported "false", or a GPU '
            'render "needed"), and hostDemo renders on the CPU (--gpu=cpu, the default)') in e.value.stderr
