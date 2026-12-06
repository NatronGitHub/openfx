"""Regression tests of the sample host (ofxhost.graphhost): image bounds outside or larger than the project,
nodes without tiles, images too large for the host, non-finite frames and times, and the sequences it renders.
Each names the review or the issue that found the bug."""

import math
import os
import threading

import numpy as np
import pytest

import ofxhost
from ofxhost.graph import Files, Gpu, Graph, Node, Project
from ofxhost.testing import assert_close, require_ofxh
from ofxhost_helpers import GPUGAIN, gradient_rgba, graph_output, require_gpu, run_graph, write_sequence

require_ofxh()  # (the whole module: skipped, or failed with OFXH_REQUIRE=1)
import ofxh  # noqa: E402
from ofxhost import graphhost  # noqa: E402

pytestmark = pytest.mark.usefixtures("tmp_cwd")

INVERT = "net.sf.openfx.invertPlugin"
TESTER = "net.sf.openfx.GenericTestPlugin"
MULTITHREAD = "net.sf.openfx.MultiThreadTestPlugin"


def _large(h=1500, w=3000):
    """A float RGBA image larger than the project (3000x1500: more pixels than a 2048x2048 image)."""
    y, x = np.mgrid[0:h, 0:w].astype(np.float32)
    return np.dstack([x / w, y / h, np.full_like(x, 0.25), np.ones_like(x)]).astype(np.float32)


@pytest.mark.parametrize("source, bounds, window", [
    (lambda: gradient_rgba(10, 12), (1000, 0, 1012, 10), (1000, 0, 1012, 10)),
    (lambda: gradient_rgba(10, 12), (710, 0, 722, 10), (705, 0, 722, 10)),
    (_large, (0, 0, 3000, 1500), (0, 0, 3000, 1500)),
    (_large, (0, 0, 3000, 1500), (1000, 1000, 1100, 1100)),
], ids=["outside-the-project", "across-the-project-edge", "larger-than-the-project", "window-outside-the-project"])
def test_invert_twice_keeps_the_bounds(sample_plugins, source, bounds, window):
    """Invert(Invert(img)) gives img back with all its bounds, within the render window: an image outside the
    project, across its edge, larger than the project (more pixels than a 2048x2048 image), and a window outside
    the project. The sample host cropped them to the project (review fixes of #126: cf8bbe4f, 3bd67299)."""
    src = source()
    inv2 = Node(INVERT, inputs={"Source": Node(INVERT, inputs={"Source": ofxhost.Image(src, bounds)})})
    g = Graph.of(inv2, frames=[0], window=window)
    out = graph_output(run_graph(g, sample_plugins), g)[0]
    x1, y1 = max(bounds[0], window[0]), max(bounds[1], window[1])
    x2, y2 = min(bounds[2], window[2]), min(bounds[3], window[3])
    assert out.bounds == (x1, y1, x2, y2), (bounds, window, out.bounds)
    # top-down arrays: the rows from the top of the image
    assert_close(out.pixels, src[bounds[3] - y2:bounds[3] - y1, x1 - bounds[0]:x2 - bounds[0]], atol=1e-6)


def test_nothing_to_render(sample_plugins):
    """An output whose RoD doesn't meet the window renders nothing: no image, a null output (review fixes of
    #126, cf8bbe4f)."""
    r = run_graph(Graph.of(Node(INVERT, inputs={"Source": "ramp"}, name="inv"), frames=[0],
                           window=(5000, 5000, 5010, 5010)), sample_plugins)
    assert "inv" not in r.images and r.report["outputs"]["inv"] == [{"time": 0., "output": None, "files": []}]


def test_no_tiles(sample_plugins):
    """A node without tiles (Invert with supportsTiles off) renders its whole RoD from whole-RoD
    inputs, so its input node is rendered on its whole RoD too, whatever the window and the RoI
    (testSmallRoI: Invert asks for the centre of the region it needs only). openfx-io's hostDemo tests found
    it (openfx-io#114, fixed in #128)."""
    src = gradient_rgba(40, 60)
    inner = Node(INVERT, inputs={"Source": ofxhost.Image(src, (100, 50, 160, 90))})
    outer = Node(INVERT, inputs={"Source": inner}, params={"supportsTiles": False, "testSmallRoI": True})
    g = Graph.of(outer, frames=[0], window=(120, 60, 130, 70))
    out = graph_output(run_graph(g, sample_plugins), g)[0]
    assert out.bounds == (100, 50, 160, 90), out.bounds
    assert_close(out.pixels, src, atol=1e-6)
    # with tiles: the window
    outer.params["supportsTiles"] = True
    assert graph_output(run_graph(g, sample_plugins), g)[0].bounds == (120, 60, 130, 70)


@pytest.mark.parametrize("whole_input", [False, True], ids=["plugin-roi", "whole-input-roi"])
def test_no_tiles_huge_rod(sample_plugins, monkeypatch, whole_input):
    """A node without tiles whose input's RoD is too large for an image renders the render window, as hostDemo,
    and its input node renders the window only: with the RoI that the plug-in gives, and when the plug-in asks for
    the whole of the input (its RoI forced to 40000x40000). The sample host failed, or rendered the whole RoD
    (78a9d63b, #128; f653cace, #297)."""
    if whole_input:
        original = graphhost.Instance.get_regions_of_interest_action

        def rois(self, time, roi, render_scale=(1., 1.), view=0):
            if self.node.name != "outer":
                return original(self, time, roi, render_scale, view)
            return ofxh.Stat.OK, {"Source": (0., 0., 40000., 40000.)}

        monkeypatch.setattr(graphhost.Instance, "get_regions_of_interest_action", rois)
    inner = Node(INVERT, inputs={"Source": "rod:0,0,40000,40000"}, name="inner")
    outer = Node(INVERT, inputs={"Source": inner}, params={"supportsTiles": False}, name="outer")
    g = Graph.of(outer, frames=[0], window=(0, 0, 64, 64))
    r = run_graph(g, sample_plugins)
    assert graph_output(r, g)[0].bounds == (0, 0, 64, 64)
    assert [x["renderWindow"] for x in r.report["nodes"]["inner"]["renders"]] == [[0, 0, 64, 64]]


def test_input_too_large(sample_plugins, monkeypatch):
    """An input image too large for the host (a region of interest of 40000x40000 pixels) fails the
    run instead of being left out (f653cace, #297)."""
    def rois(self, time, roi, render_scale=(1., 1.), view=0):
        return ofxh.Stat.OK, {"Source": (0., 0., 40000., 40000.)}

    monkeypatch.setattr(graphhost.Instance, "get_regions_of_interest_action", rois)
    r = graphhost.run(Graph.of(Node(INVERT, inputs={"Source": "rod:0,0,40000,40000"}), frames=[0],
                               window=(0, 0, 64, 64)), sample_plugins)
    assert not r.ok and "is too large" in r.report["error"], r.report["error"]


def test_infinite_frames_needed(sample_plugins, monkeypatch):
    """Frames needed with an infinite or NaN bound fail the run (instead of a loop without end), and so do finite
    ones that would make huge lists, or no progress (f653cace, #297)."""
    inner = Node(INVERT, inputs={"Source": "ramp"})
    for bound in (math.inf, math.nan, 1e9, 2.**53):
        def frames_needed(self, time, bound=bound):
            return ofxh.Stat.OK, {"Source": [(time, bound)]}

        monkeypatch.setattr(graphhost.Instance, "get_frames_needed_action", frames_needed)
        r = graphhost.run(Graph.of(Node(INVERT, inputs={"Source": inner}), frames=[0]), sample_plugins)
        assert not r.ok and "the bounds must be finite, within +-1e+07" in r.report["error"], r.report["error"]


def test_infinite_identity_time(sample_plugins, tmp_path, monkeypatch):
    """An identity at an infinite time (of an image sequence input) fails the run, without an
    OverflowError (f653cace, #297)."""
    seq = write_sequence(tmp_path, [1, 2])

    def is_identity(self, time, window, render_scale=(1., 1.), field="none", view=0, plane="Colour"):
        return ofxh.Stat.OK, {"clip": "Source", "time": math.inf, "view": 0, "plane": "Colour"}

    monkeypatch.setattr(graphhost.Instance, "is_identity_action", is_identity)
    r = graphhost.run(Graph.of(Node(INVERT, inputs={"Source": Files(seq)}), frames=[1]), sample_plugins)
    assert not r.ok and "isIdentity gave the time inf" in r.report["error"], r.report["error"]


def test_sequence_frames_are_not_kept(sample_plugins, tmp_path, monkeypatch):
    """The frames read from a sequence are kept for the current frame only: each one is read twice, to plan
    the renders (its region of definition) and to render (the first one also when the sequence is opened). The
    sample host kept them until the end of the run (#357, 86a71041)."""
    seq = write_sequence(tmp_path, range(1, 6))
    sizes = []
    reads = []
    spec, read = graphhost._Files.spec, graphhost._Files._read

    def spy(self, time):
        s = spec(self, time)
        sizes.append(len(self._specs))
        return s

    def counted(path):
        reads.append(os.path.basename(path))
        return read(path)

    monkeypatch.setattr(graphhost._Files, "spec", spy)
    monkeypatch.setattr(graphhost._Files, "_read", staticmethod(counted))
    run_graph(Graph.of(Node(INVERT, inputs={"Source": Files(seq)}), frames=[1, 2, 3, 4, 5]), sample_plugins)
    assert sizes and max(sizes) == 1
    assert {f: reads.count(f) for f in set(reads)} == {f"in.{f:04d}.pfm": 3 if f == 1 else 2 for f in range(1, 6)}


@pytest.mark.parametrize("gpu", [None, "opengl"], ids=["cpu", "opengl"])
def test_renders_outside_the_sequence(sample_plugins, gpu):
    """A render outside a begun sequence (here, for a push button pressed during the setup: the
    Tester's analyse fetches its Source, an Invert node, at each frame of its range) gets its own
    sequence: beginSequenceRender [t, t] (not sequential), the render, endSequenceRender, as
    kOfxImageEffectActionRender requires ("kOfxImageEffectActionBeginSequenceRender has been called
    on the instance"). Review round 2 of #211 (af675639). With OpenGL (review of #452) the Source is
    GPUGain (scale 0.5: not an identity), and its begin, render and end all get OpenGL. These fetches
    don't nest in a GPU render: they come from the Tester's instanceChanged, not from inside another
    render action (one nested in an OpenGL render: test_unplanned_fetch_in_an_opengl_render)."""
    if gpu:
        require_gpu(sample_plugins, gpu)
        src = Node(GPUGAIN, params={"scale": 0.5}, inputs={"Source": "ramp"}, name="inv")
    else:
        src = Node(INVERT, inputs={"Source": "ramp"}, name="inv")
    tester = Node(TESTER, params={"analyseButton": None}, inputs={"Source": src}, name="t")
    r = run_graph(Graph(nodes={"inv": src, "t": tester}, outputs={"t": None}, frames=[0],
                        gpu=Gpu(gpu) if gpu else None), sample_plugins)
    acts = r.report["nodes"]["inv"]["actions"]
    names = [a["action"] for a in acts]
    assert names[:2] == ["createInstance", "getClipPreferences"]
    # the analyse renders: 24 frames, 0 to 23 (the Tester's loop over its range), each in its own sequence
    wrapped = acts[2:2 + 3 * 24]
    assert [a["action"] for a in wrapped] == ["beginSequenceRender", "render", "endSequenceRender"] * 24
    assert [(a["first"], a["last"], a["sequential"]) for a in wrapped[::3]] == [(float(f), float(f), False)
                                                                              for f in range(24)]
    assert all(a["ok"] for a in wrapped)
    # then the planned sequence of the output's frame
    assert names[2 + 3 * 24:] == ["beginSequenceRender", "render", "endSequenceRender"]
    assert acts[2 + 3 * 24]["first"] == 0. and acts[2 + 3 * 24 + 1]["sequential"] is True
    seqs = [a for a in acts if a["action"] in ("beginSequenceRender", "endSequenceRender")]
    renders = r.report["nodes"]["inv"]["renders"]
    if gpu:
        assert len(seqs) == 2 * 25 and all(a["gpu"] for a in seqs)
        assert len(renders) == 25 and all(x["gpu"] and not x["cpuRetry"] for x in renders)
    else:
        assert not any("gpu" in a for a in seqs) and not any("gpu" in x for x in renders)


@pytest.mark.parametrize("prop, value", [("OfxImageEffectPropCPURenderSupported", "false"),
                                         ("OfxImageEffectPropOpenGLRenderSupported", "needed")],
                         ids=["cpu-false", "opengl-needed"])
def test_no_render_of_a_plugin_that_cannot_render_on_the_cpu(sample_plugins, monkeypatch, prop, value):
    """graphhost renders on the CPU without a GPU API (with one: test_graphhost_gpu.py): a plug-in whose
    kOfxImageEffectPropCPURenderSupported is "false", or that
    "needs" a GPU render, isn't rendered, it is an error (ImageEffect::canRenderOnCPU()); it was rendered on the CPU
    (#426). Invert, with the property set as the plug-in's in createInstance (no sample plug-in says so and
    describes itself to a host without OpenGL)."""
    class NoCPU(graphhost.Instance):
        def create_instance_action(self):
            st = super().create_instance_action()
            self.props.set_as_plugin(prop, value)
            return st

    monkeypatch.setattr(graphhost, "Instance", NoCPU)
    r = graphhost.run(Graph.of(Node(INVERT, inputs={"Source": "ramp"}), frames=[0]), sample_plugins)
    assert not r.ok and "can't render on the CPU" in r.report["error"], r.report["error"]


_SEQ_ACTIONS = ("beginSequenceRender", "render", "endSequenceRender")


@pytest.mark.parametrize("case", ["own-sequence", "covered", "opengl-needed"])
def test_unplanned_fetch_in_an_opengl_render(sample_plugins, monkeypatch, caplog, case):
    """An input node that an OpenGL render fetches, and that the host didn't render before it (not planned: here
    the outer GPUGain's frames needed give no frame of its Source), renders on the CPU. It rendered with OpenGL,
    nested in the outer render, whose GL state HostSupport doesn't restore after it (#457). The pixels are the CPU
    run's.

    own-sequence: the input has no sequence render, so it gets its own [t, t] begin and end, without OpenGL.
    covered: the input is also an output, so its sequence render began with OpenGL before the outer render fetched
    it: it renders on the CPU inside it, and the begin and end keep OpenGL (the flags of one sequence may differ,
    #460). opengl-needed: the input can't render on the CPU (OpenGL "needed"): it renders with OpenGL, nested, as
    before, with its own [t, t] begin and end with OpenGL, and one warning that names it.
    """
    require_gpu(sample_plugins, "opengl")
    needed = case == "opengl-needed"

    class Unplanned(graphhost.Instance):
        def create_instance_action(self):
            st = super().create_instance_action()
            if needed and self.run.gpu.api and self.node.name == "inner":
                self.props.set_as_plugin("OfxImageEffectPropOpenGLRenderSupported", "needed")
            return st

        def get_frames_needed_action(self, time):
            st, ranges = super().get_frames_needed_action(time)
            return st, ({**ranges, "Source": []} if self.node.name == "outer" else ranges)

    monkeypatch.setattr(graphhost, "Instance", Unplanned)
    outputs = ("outer", "inner") if case == "covered" else ("outer",)

    def run(gpu):
        inner = Node(GPUGAIN, params={"scale": 0.5}, inputs={"Source": "ramp"}, name="inner")
        outer = Node(GPUGAIN, params={"scale": 0.5}, inputs={"Source": inner}, name="outer")
        return graphhost.run(Graph(nodes={"inner": inner, "outer": outer}, outputs=dict.fromkeys(outputs),
                                   frames=[0], project=Project(size=(16., 8.), pixel_aspect_ratio=1.), gpu=gpu),
                             sample_plugins)

    with caplog.at_level("WARNING", logger="ofxhost"):
        r = run(Gpu("opengl"))
    assert r.ok, r.report["error"]
    warned = [x.getMessage() for x in caplog.records if "inside another node's OpenGL render" in x.getMessage()]
    assert warned == (["inner: renders with OpenGL inside another node's OpenGL render (it can't render on the "
                       "CPU, and the host didn't render it before): the nested render may change the outer render's "
                       "GL state"] if needed else []), warned
    assert [(x["gpu"], x["cpuRetry"]) for x in r.report["nodes"]["outer"]["renders"]] == [(True, False)]
    assert [(x["gpu"], x["cpuRetry"]) for x in r.report["nodes"]["inner"]["renders"]] == [(needed, False)]
    acts = [(a["action"], a.get("first"), a.get("gpu")) for a in r.report["nodes"]["inner"]["actions"]
            if a["action"] in _SEQ_ACTIONS]
    on = case != "own-sequence"
    assert acts == [("beginSequenceRender", 0., on), ("render", None, None), ("endSequenceRender", None, on)]
    cpu = run(None)
    assert cpu.ok, cpu.report["error"]
    for name in outputs:
        assert_close(r.images[name][0.].pixels, cpu.images[name][0.].pixels, atol=1e-3, msg=name)


def test_worker_threads_fetch_a_rendered_input(sample_plugins):
    """With 4 threads, MultiThreadTest's thread functions (fetchInThreads) fetch its Source, an Invert node, on the
    plug-in's worker threads. The host rendered it before the render action, and its RoD comes from then: no action
    runs on a worker thread, which ofxh refuses (the RoD action did, and the render failed, #454). The output is
    gain * Invert(src) (alpha: Invert's), and the plug-in's checks of the suite pass."""
    src = gradient_rgba(48, 64)
    g = Graph.of(Node(MULTITHREAD, params={"gain": 0.25, "fetchInThreads": True},
                      inputs={"Source": Node(INVERT, inputs={"Source": src})}, name="mt"), frames=[0])
    r = run_graph(g, sample_plugins, threads=4)
    texts = [m["text"] for m in r.report["nodes"]["mt"]["messages"]]
    assert "MultiThreadTest: 4 threads" in texts, texts
    inv = Graph.of(Node(INVERT, inputs={"Source": src}), frames=[0])
    expected = graph_output(run_graph(inv, sample_plugins), inv)[0.].pixels
    img = graph_output(r, g)[0.]
    assert_close(img.pixels[..., :3], 0.25 * expected[..., :3], atol=1e-6)
    assert_close(img.pixels[..., 3], expected[..., 3], atol=1e-6)


def test_worker_thread_miss_is_an_error():
    """A plug-in's worker thread that asks for an input node's RoD or image that wasn't rendered before the render
    action gets a GraphError that says so, before any action runs (ofxh would refuse it, #454)."""
    r = graphhost._Run(Graph({}, {}), [0.], None)
    ns = graphhost._NodeState("inv", Node(INVERT))  # (no instance: an action would raise AttributeError)
    errors = []

    def worker():
        for ask in (lambda: r.region_of_definition(ns, 0., (1., 1.), 0), lambda: r.render(ns, 0., (0, 0, 8, 8),
                                                                                        (1., 1.))):
            try:
                ask()
            except graphhost.GraphError as e:
                errors.append(str(e))

    t = threading.Thread(target=worker)
    t.start()
    t.join()
    assert len(errors) == 2 and all("inv: a plug-in's worker thread asked for" in e for e in errors), errors


def test_threads_beyond_long_long(sample_plugins):
    """graphhost.run(threads=2**63) fails the run with the range's error, and restores the count: ofxh.set_num_threads()
    raised nanobind's TypeError from 2**63 on, which run() let out, although a failed run doesn't raise (#470,
    4eb036c8)."""
    saved = ofxh.num_threads()
    g = Graph.of(Node(INVERT, inputs={"Source": gradient_rgba(16, 16)}), frames=[0])
    r = graphhost.run(g, sample_plugins, threads=2**63)
    assert not r.ok and "between 1 and 4294967295" in r.report["error"], r.report["error"]
    assert ofxh.num_threads() == saved
