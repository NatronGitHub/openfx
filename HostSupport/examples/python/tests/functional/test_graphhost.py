"""Tests of the sample host (ofxhost.graphhost): a graph over a frame sequence, in-process on ofxh,
with in-memory images between the nodes; the project load, time domains, image sequences and file
name patterns, push buttons, identities, and the JSON report (#123, #211). (The bugs found in the review of
#126 and later, the bounds, tiles, huge images, non-finite frames and sequence renders, are in
regression/test_graphhost_regressions.py; rects.to_pixels in regression/test_rects_nonfinite.py.)"""

import functools
import json
import math
import os
from types import SimpleNamespace

import numpy as np
import pytest

import ofxhost
from ofxhost import sequences
from ofxhost.graph import FilePath, Files, Graph, Keys, Node, Project, load, loads
from ofxhost.testing import assert_close, require_ofxh
from ofxhost_helpers import gradient_rgba, graph_output, run_graph, skip_or_fail, write_sequence

require_ofxh()  # (the whole module: skipped, or failed with OFXH_REQUIRE=1)
import ofxh  # noqa: E402
from ofxhost import graphhost  # noqa: E402

pytestmark = pytest.mark.usefixtures("tmp_cwd")

INVERT = "net.sf.openfx.invertPlugin"
BASIC = "net.sf.openfx.basicPlugin"
TESTER = "net.sf.openfx.GenericTestPlugin"
RETIMER = "net.sf.openfx.retimer"
NOISE = "net.sf.openfx.noisePlugin"
CHOICES = "org.openeffects.support.choiceParamsPlugin"
LOOKUP = "org.openeffects.support.lookupPlugin"  # a parametric param: red, green and blue curves


def test_chain(sample_plugins):
    """Invert(Invert(src)) is src, at a render scale and in a window, alpha included: each
    output is passed on with its bounds, alpha and premultiplication (#123)."""
    src = gradient_rgba(48, 64)
    inv2 = Node(INVERT, inputs={"Source": Node(INVERT, inputs={"Source": src})})
    for scale, window in ((1.0, None), (0.5, (10, 5, 40, 30))):
        g = Graph.of(inv2, frames=[0, 0.5], scale=scale, window=window)
        out = graph_output(run_graph(g, sample_plugins), g)
        assert sorted(out) == [0.0, 0.5]
        for t, img in out.items():
            x1, y1, x2, y2 = window or (0, 0, 64, 48)
            assert img.bounds == (x1, y1, x2, y2), (t, img.bounds)
            # top-down arrays: the window's rows, from the top of the 48-pixel source
            assert_close(img.pixels, src[48 - y2:48 - y1, x1:x2], atol=1e-6, msg=f"t={t}")


def test_parametric_curves(sample_plugins):
    """A parametric parameter's value in a JSON graph is its curves, one list of [key, value] control points per curve
    (ofxh's example suite, build_config OFX_HOSTSUPPORT_PARAMETRIC_EXAMPLE): Lookup maps red through 2x, green to
    0.5 and blue through the identity (no control points), and the report's params give the curves back."""
    if not ofxh.build_config["OFX_HOSTSUPPORT_PARAMETRIC_EXAMPLE"]:
        skip_or_fail("ofxh is built without OFX_HOSTSUPPORT_PARAMETRIC_EXAMPLE")
    curves = [[[0., 0.], [1., 2.]], [[0., 0.5]], []]
    node = Node(LOOKUP, params={"lookup": curves}, inputs={"Source": "solid:0.25,0.5,0.75,1"}, name="lut")
    g = loads(Graph.of(node, frames=[0]).dumps())
    r = run_graph(g, sample_plugins)
    assert r.report["nodes"]["lut"]["params"]["lookup"] == curves
    assert_close(graph_output(r, g)[0.].pixels, np.array([0.5, 0.5, 0.75, 1.], np.float32), atol=1e-6)


def test_dag(sample_plugins):
    """A node used by two inputs is rendered once per time. The basic plug-in scales its
    Source by scale where its Mask is 1: Mask = Source = Invert(solid 0.25) = 0.75 (#123)."""
    inv = Node(INVERT, inputs={"Source": "solid:0.25,0.25,0.25,0.25"}, name="inv")
    out = Node(BASIC, "general", {"scale": 2}, inputs={"Source": inv, "Mask": inv}, name="out")
    r = run_graph(Graph.of(out, frames=[0]), sample_plugins)
    renders = {n: [a["time"] for a in r.report["nodes"][n]["actions"] if a["action"] == "render"]
               for n in ("inv", "out")}
    assert renders == {"inv": [0.], "out": [0.]}
    img = r.images["out"][0.]
    # alpha 0.75 inverted from 0.25; the colour is scaled by 1 + (2 - 1) * mask alpha
    assert_close(img.pixels[..., 3], np.full(img.pixels.shape[:2], 0.75, np.float32), atol=1e-6)
    assert_close(img.pixels[..., 0], np.full(img.pixels.shape[:2], 0.75 * 1.75, np.float32), atol=1e-6)


def test_round_trip_renders_the_same(sample_plugins, tmp_path):
    """A graph built in Python renders the same images as the graph saved and loaded, in its
    directory and in another one (its paths rewritten): with keys, a plug-in version, a file
    sequence and the render settings (#211)."""
    src = gradient_rgba(48, 64)
    for f in (0, 1):
        ofxhost.write_pfm(tmp_path / f"in.{f:04d}.pfm", src[..., :3] * (1 + f) / 2)
    inv = Node(INVERT, inputs={"Source": Files("in.####.pfm")}, version=(1, 0))
    out = Node(BASIC, "general", {"scale": Keys({0: 1., 1: 3.}), "scaleComponents": False},
               inputs={"Source": inv, "Mask": "none"})
    g = Graph.of(out, frames=[0, 1], window=(0, 0, 40, 30), base=str(tmp_path))
    g.save(tmp_path / "g.json")
    h = load(tmp_path / "g.json")
    (tmp_path / "elsewhere").mkdir()
    g.save(tmp_path / "elsewhere" / "g.json")
    e = load(tmp_path / "elsewhere" / "g.json")
    assert e.nodes["invertPlugin"].inputs["Source"] == Files("../in.####.pfm")
    a = graph_output(run_graph(g, sample_plugins), g)
    for other in (h, e):
        b = graph_output(run_graph(other, sample_plugins), other)
        assert sorted(a) == sorted(b) == [0., 1.]
        for t in a:
            assert a[t].bounds == b[t].bounds == (0, 0, 40, 30)
            assert np.array_equal(a[t].pixels, b[t].pixels)
            # Invert of the frame's file, scaled by the key value (1 at t=0, 3 at t=1)
            x = (1 - src[48 - 30:, :40, :3] * (1 + t) / 2) * (1 + 2 * t)
            assert_close(a[t].pixels[..., :3], x, atol=1e-5, msg=f"t={t}")


def test_report(sample_plugins, tmp_path):
    """The graphReport JSON, as written with report_path and in memory: the schema, the host, each node's
    plug-in, context, actions in order, time domain, renders and params, the outputs with their statistics; the
    report's params are a graph's, which renders the same (#211)."""
    g = Graph.of(Node(BASIC, "general", {"scale": 0.5}, inputs={"Source": "ramp", "Mask": "none"}, name="b"),
                 frames=[0, 1])
    r = run_graph(g, sample_plugins, report_path=tmp_path / "r.json")
    j = json.loads((tmp_path / "r.json").read_text())
    assert j == json.loads(json.dumps(r.report))
    assert j["schema"] == "ofxhost.graphReport" and j["schemaVersion"] == 1 and j["ok"] and j["error"] is None
    assert j["frames"] == [0., 1.] and j["project"]["size"] == [768., 576.]
    assert j["host"]["name"] == "net.sf.openfx.ofxh"
    n = j["nodes"]["b"]
    assert n["plugin"]["id"] == BASIC and n["context"] == "general" and n["paramChangedCount"] == 0
    assert [a["action"] for a in n["actions"]] == ["createInstance", "getClipPreferences", "beginSequenceRender",
                                                   "render", "render", "endSequenceRender"]
    assert n["timeDomain"] == {"action": "kOfxStatReplyDefault", "range": [0., 24.]}  # (the Source's: the project's)
    assert [x["time"] for x in n["renders"]] == [0., 1.] and all(x["ok"] for x in n["renders"])
    assert n["renders"][0]["renderWindow"] == [0, 0, 720, 576]
    assert n["params"]["scale"] == 0.5 and n["clipPreferences"]["clips"]["Mask"]["connected"] is False
    out = j["outputs"]["b"]
    assert [o["time"] for o in out] == [0., 1.] and out[0]["files"] == []
    assert out[0]["output"]["w"] == 720 and out[0]["output"]["comps"] == "RGBA" and len(out[0]["output"]["crc32"]) == 8
    # the report's params are a graph's: they render the same
    g2 = Graph.of(Node(BASIC, "general", n["params"], inputs={"Source": "ramp", "Mask": "none"}, name="b"),
                  frames=[0, 1])
    assert run_graph(g2, sample_plugins).report["outputs"] == r.report["outputs"]


def test_project_load_and_push_buttons(sample_plugins, tmp_path):
    """The values and keys are set before createInstance, without instanceChanged; then the buttons
    are pressed (instanceChanged). Invert reads supportsTiles in its createInstance: loaded as
    false, it renders its whole RoD, whatever the window. The project load of a host (ofxCore.h: the values set
    before kOfxActionCreateInstance send no instanceChanged; #211)."""
    g = Graph.of(Node(INVERT, params={"supportsTiles": False}, inputs={"Source": gradient_rgba()}, name="inv"),
                 frames=[0], window=(2, 2, 6, 6))
    r = run_graph(g, sample_plugins)
    assert r.report["nodes"]["inv"]["paramChangedCount"] == 0
    assert r.images["inv"][0].bounds == (0, 0, 32, 24)  # (the whole RoD)
    seq = write_sequence(tmp_path, range(1, 6))
    tester = Node(TESTER, params={"keysDouble": Keys({0: 1., 10: 3.}), "keysChoice": "c", "messageText": "hi",
                                  "analyseButton": None, "pbButton": None},
                  inputs={"Source": Files(seq)}, name="t")
    r = run_graph(Graph.of(tester, frames=[2]), sample_plugins)
    n = r.report["nodes"]["t"]
    assert n["paramChangedCount"] == 0
    presses = [a for a in n["actions"] if a["action"] == "instanceChanged"]
    assert [(a["param"], a["time"], a["ok"]) for a in presses] == [("analyseButton", 0., True), ("pbButton", 0., True)]
    assert [m["text"] for m in n["messages"]] == ["Push Button Pressed - TestPassed!"]
    p = n["params"]
    assert p["keysDouble"] == {"keys": [[0., 1.], [10., 3.]]}
    assert p["keysChoice"] == 2 and p["messageText"] == "hi"
    # the analyse button fetched the Source at the frames of its range, the sequence's (1 to 5: the
    # Tester's loop stops before the last)
    assert p["analysisParam"] == {"keys": [[f, f] for f in (1., 2., 3., 4.)]}


def test_project_load_of_a_removed_strchoice_enum(sample_plugins, caplog):
    """A project value of a StrChoice param that isn't one of its enums (an enum the plug-in has removed since) loads
    as the default, with one warning per node and per load on the ofxhost logger, naming the node and the parameter.
    OFX 1.5, String-Valued Choice Parameters: "it is recommended that the host use the default value in that case"
    (https://openfx.readthedocs.io/en/main/Reference/ofxParameter.html#string-valued-choice-parameters; #393)."""
    a = Node(CHOICES, params={"blue_choice": "blue_2"}, inputs={"Source": gradient_rgba()}, name="a")
    g = Graph.of(Node(CHOICES, params={"blue_choice": "blue_2"}, inputs={"Source": a}, name="b"), frames=[0])
    text = '"blue_2" is not one of its enums, using its default "blue_0.0"'
    for _ in range(2):  # (twice in one process: not once per call site, as Python's default warnings filter)
        caplog.clear()
        with caplog.at_level("WARNING", logger="ofxhost"):
            r = run_graph(g, sample_plugins)
        assert [x.getMessage() for x in caplog.records if x.name == "ofxhost"] == [
            f'{n}.blue_choice: parameter "blue_choice": {text}' for n in ("a", "b")]
        assert [r.report["nodes"][n]["params"]["blue_choice"] for n in ("a", "b")] == ["blue_0.0", "blue_0.0"]


def test_time_domains_and_sequences(sample_plugins, tmp_path):
    """The frames: those of the outputs' time domains. Retimer (general) gives its own (0 to the
    Source's last frame times Duration); Basic replies default: the union of its non-optional
    inputs' ranges, the sequence's; Noise has no non-optional input: the project's frame range.
    The Retimer blends the files of the frames it needs (rendered from the in-memory input node),
    the first one held before the sequence (#211)."""
    seq = write_sequence(tmp_path, range(1, 6))
    project = Project(size=(8., 6.), pixel_aspect_ratio=1., frame_range=(1., 5.))
    src = Node(INVERT, inputs={"Source": Files(seq)}, name="src")
    ret = Node(RETIMER, "general", {"Speed": 0.5, "Duration": 2.}, inputs={"Source": src}, name="ret")
    r = run_graph(Graph(nodes={"src": src, "ret": ret}, outputs={"ret": None}, project=project), sample_plugins)
    assert r.report["nodes"]["ret"]["timeDomain"] == {"action": "kOfxStatOK", "range": [0., 10.]}
    assert r.report["nodes"]["src"]["timeDomain"]["range"] == [1., 5.]
    assert r.report["frames"] == [float(t) for t in range(11)]
    for t, v in ((0, 0.1), (2, 0.1), (3, 0.15), (6, 0.3), (9, 0.45)):  # source time t / 2, then inverted
        assert_close(r.images["ret"][float(t)].pixels[..., :3], 1 - v, atol=1e-6, msg=f"t={t}")
    # Retimer asked for its two frames: the input node rendered them (frames 1 and 2 for t=3)
    times = [x["time"] for x in r.report["nodes"]["src"]["renders"]]
    assert 1. in times and 2. in times
    basic = Node(BASIC, "general", {"scale": 2.}, inputs={"Source": Files(seq), "Mask": "none"}, name="b")
    r = run_graph(Graph(nodes={"b": basic}, outputs={"b": None}, project=project), sample_plugins)
    assert r.report["nodes"]["b"]["timeDomain"] == {"action": "kOfxStatReplyDefault", "range": [1., 5.]}
    assert r.report["frames"] == [1., 2., 3., 4., 5.]
    assert_close(r.images["b"][4.].pixels[..., :3], 0.8, atol=1e-6)
    noise = Node(NOISE, "general", name="n", inputs={"Source": "none"})
    r = run_graph(Graph(nodes={"n": noise}, outputs={"n": None}, project=project), sample_plugins)
    assert r.report["nodes"]["n"]["timeDomain"]["range"] is None and r.report["frames"] == [1., 2., 3., 4., 5.]


def test_input_frame_range(sample_plugins, tmp_path):
    """A spec input's "~first,last" (a file's, or another spec's) is its clip's frame range, as in hostDemo: Basic
    replies default, so its time domain is the union of its non-optional inputs' ranges, and the frames are those
    (https://github.com/NatronGitHub/openfx/issues/590)."""
    write_sequence(tmp_path, [1])
    project = Project(size=(8., 6.), pixel_aspect_ratio=1., frame_range=(1., 5.))
    for spec, expected in ((f"file:{tmp_path / 'in.0001.pfm'}~2,4", [2., 4.]), ("ramp~-1,1", [-1., 1.])):
        basic = Node(BASIC, "general", inputs={"Source": spec, "Mask": "none"}, name="b")
        r = run_graph(Graph(nodes={"b": basic}, outputs={"b": None}, project=project), sample_plugins)
        assert r.report["nodes"]["b"]["timeDomain"] == {"action": "kOfxStatReplyDefault", "range": expected}, spec
        assert r.report["frames"] == [float(t) for t in range(int(expected[0]), int(expected[1]) + 1)]


def test_output_files(sample_plugins, tmp_path):
    """The outputs are written to their patterns, over the project, relative to the graph file; a
    still image input is the same at all frames; PFM outputs are RGB and an alpha file, as hostDemo's (#211)."""
    still = tmp_path / "in.npy"
    np.save(still, gradient_rgba())
    (tmp_path / "sub").mkdir()
    g = Graph.of(Node(INVERT, inputs={"Source": Files("../in.npy")}, name="inv"), frames=[3, 4],
                 project=Project(size=(40., 30.), pixel_aspect_ratio=1.), base=str(tmp_path / "sub"))
    g.outputs["inv"] = "out/inv.%03d.npy"
    g.save(tmp_path / "sub" / "g.json")
    r = run_graph(load(tmp_path / "sub" / "g.json"), sample_plugins)
    assert r.files == [str(tmp_path / "sub" / "out" / f"inv.{f:03d}.npy") for f in (3, 4)]
    a = np.load(r.files[1])
    assert a.shape == (30, 40, 4)
    assert_close(a[30 - 24:, :32], 1 - gradient_rgba(), atol=1e-6)  # (the image at the bottom left of the project)
    assert np.all(a[:30 - 24] == 0) and np.all(a[:, 32:] == 0)
    # PFM: an RGBA image is written as RGB and an alpha file, as hostDemo
    g.outputs["inv"] = "o.####.pfm"
    r = run_graph(load_and_save(g, tmp_path), sample_plugins)
    assert [f.rsplit("/", 1)[1] for f in r.files] == \
        ["o.0003.pfm", "o.0003.alpha.pfm", "o.0004.pfm", "o.0004.alpha.pfm"]
    assert_close(ofxhost.imageio.read_image(r.files[2]), a, atol=1e-6)


def load_and_save(g, tmp_path):
    g.save(tmp_path / "sub" / "g.json")
    return load(tmp_path / "sub" / "g.json")


def test_identity(sample_plugins):
    """Basic with all its scales at 1 is an identity: not rendered, its output is its Source's image (#211)."""
    src = Node(INVERT, inputs={"Source": gradient_rgba()}, name="src")
    b = Node(BASIC, "general", {"scale": 1.}, inputs={"Source": src, "Mask": "none"}, name="b")
    r = run_graph(Graph.of(b, frames=[0]), sample_plugins)
    rec = r.report["nodes"]["b"]["renders"]
    assert rec == [{"time": 0., "renderWindow": [0, 0, 32, 24], "identity": {"clip": "Source", "time": 0.}}]
    assert_close(r.images["b"][0].pixels, 1 - gradient_rgba(), atol=1e-6)


def test_file_params(sample_plugins, monkeypatch):
    """A file parameter holds the pattern; the plug-in's paramGetValue gets the file name of the
    current frame, paramGetValueAtTime that of its time (the Tester's messageText, made a file
    parameter here: it sends its value as a message in instanceChanged); is_file_param() says which string
    parameters are file parameters; the report keeps the pattern (#211)."""
    class Instance(ofxh.ImageEffectInstance):
        def __init__(self):
            super().__init__()
            self.messages = []

        def new_param(self, desc):
            return graphhost.FileParam() if desc.name == "messageText" else None

        def message(self, message_type, message_id, text):
            self.messages.append(text)

    with graphhost.host(ofxhost.plugin_dirs(sample_plugins)):
        with ofxh.create_instance(ofxh.get_plugin(TESTER), "filter", Instance()) as inst:
            assert inst.set_param("messageText", "shot.####.%V_%v.%03d.100%%.pfm") == ofxh.Stat.OK
            assert inst.create_instance_action() == ofxh.Stat.OK
            here = os.getcwd()  # (no base: relative to the current directory)
            assert inst.get_param("messageText", 6.6) == os.path.join(here, "shot.0007.main_M.007.100%.pfm")
            inst.param_changed_action("messageText", "user", 12.)
            assert inst.messages[0] == os.path.join(here, "shot.0012.main_M.012.100%.pfm")
            assert inst.param("messageText").pattern == "shot.####.%V_%v.%03d.100%%.pfm"
    # which parameters: output file paths, and a reader's or writer's filename and proxy

    class Desc:
        def __init__(self, name, exists, mode="OfxParamStringIsFilePath", param_type="string"):
            self.name, self.type = name, param_type
            self.props = {"OfxParamPropStringMode": (mode,), "OfxParamPropStringFilePathExists": (exists,)}

    assert graphhost.is_file_param(Desc("out", 0), ["general"])
    assert not graphhost.is_file_param(Desc("lut", 1), ["general", "reader"])
    assert graphhost.is_file_param(Desc("filename", 1), ["general", "reader"])
    assert graphhost.is_file_param(Desc("proxy", 1), ["writer"])
    assert not graphhost.is_file_param(Desc("filename", 1), ["general"])
    assert not graphhost.is_file_param(Desc("filename", 0, "OfxParamStringIsSingleLine"), ["reader"])
    # in a run, the report keeps the pattern
    monkeypatch.setattr(graphhost, "is_file_param", lambda desc, contexts: desc.name == "messageText")
    r = run_graph(Graph.of(Node(TESTER, params={"messageText": FilePath("a.####.pfm")},
                                inputs={"Source": gradient_rgba()}, name="t"),
                           frames=[0]), sample_plugins)
    assert r.report["nodes"]["t"]["params"]["messageText"] == {"file": "a.####.pfm"}


def test_file_params_are_relative_to_the_graph(sample_plugins, tmp_path, monkeypatch):
    """A file parameter's relative value is relative to the graph's directory, wherever the current
    directory is (as Natron resolves file parameters against the project's path; #211, review round 1)."""
    base = tmp_path / "project"
    (tmp_path / "elsewhere").mkdir()
    monkeypatch.chdir(tmp_path / "elsewhere")

    class Instance(ofxh.ImageEffectInstance):
        def new_param(self, desc):
            return graphhost.FileParam(str(base)) if desc.name == "messageText" else None

    with graphhost.host(ofxhost.plugin_dirs(sample_plugins)):
        with ofxh.create_instance(ofxh.get_plugin(TESTER), "filter", Instance()) as inst:
            inst.set_param("messageText", "renders/out.####.pfm")
            assert inst.get_param("messageText", 3.) == str(base / "renders" / "out.0003.pfm")
            inst.set_param("messageText", "/abs/%d.pfm")
            assert inst.get_param("messageText", 3.) == "/abs/3.pfm"
            inst.set_param("messageText", "")
            assert inst.get_param("messageText", 3.) == ""
    # in a run, the instances' file parameters get the graph's base
    seen = []
    orig = graphhost.FileParam.get

    def get(self, time):
        v = orig(self, time)
        seen.append(v)
        return v
    monkeypatch.setattr(graphhost, "is_file_param", lambda desc, contexts: desc.name == "messageText")
    monkeypatch.setattr(graphhost.FileParam, "get", get)
    g = Graph.of(Node(TESTER, params={"messageText": FilePath("x.####.pfm"), "pbButton": None},
                      inputs={"Source": gradient_rgba()}, name="t"), frames=[0], base=str(base))
    r = run_graph(g, sample_plugins)
    assert str(base / "x.0000.pfm") in seen  # (the report reads the values at the current time, 0)
    assert r.report["nodes"]["t"]["params"]["messageText"] == {"file": "x.####.pfm"}


def test_sequences(tmp_path):
    """ofxhost.sequences: expand() of #### and %d patterns and views, has_pattern(), frame_of() rounding, and
    frames() of the files on disk (only the pattern's widths; no pattern in a directory) (#211)."""
    assert sequences.expand("a.####.b", 7) == "a.0007.b" and sequences.expand("a.##.b", 123) == "a.123.b"
    assert sequences.expand("a.%04d.%d", -7) == "a.-007.-7" and sequences.expand("%V-%v", 0, "left") == "left-L"
    assert sequences.expand("100%%%d %x", 5) == "100%5 %x"
    assert sequences.has_pattern("a.%d") and not sequences.has_pattern("a.%%d.pfm") and not sequences.has_pattern("a")
    assert sequences.frame_of(2.5) == 3 and sequences.frame_of(2.49) == 2 and sequences.frame_of(-0.5) == 0
    for n in ("in.0001.pfm", "in.0010.pfm", "in.12345.pfm", "in.001.pfm", "in.0002.alpha.pfm", "in.x.pfm"):
        (tmp_path / n).write_bytes(b"")
    assert sequences.frames(str(tmp_path / "in.####.pfm")) == [1, 10, 12345]  # (not 001: not ####)
    assert sequences.frames(str(tmp_path / "in.%d.pfm")) == [12345]  # (the others have leading zeros)
    assert sequences.frames(str(tmp_path / "in.0001.pfm")) == [0] and sequences.frames(str(tmp_path / "no.pfm")) == []
    with pytest.raises(ValueError, match="directory"):
        sequences.frames(str(tmp_path / "d.####" / "a.####.pfm"))


def test_errors(sample_plugins, tmp_path):
    """A failed run ends with ok False and the error in the report (written with report_path), and closes its
    instances: 13 node and 12 graph cases, a bad graph file and a missing plug-in directory (#211)."""
    ramp = {"Source": "ramp"}
    (tmp_path / "bad.0001.pfm").write_bytes(b"PF\n2 2\n-1\n" + b"\0" * 5)  # (truncated)
    np.save(tmp_path / "bad.npy", np.zeros((2, 2, 2)))
    cases = [(Node("no.such.plugin"), "not found"),
             (Node(INVERT, params={"nope": 1}, inputs=ramp), "no parameter 'nope'"),
             (Node(INVERT, inputs={"Nope": "ramp"}), "no input clip 'Nope'"),
             (Node(INVERT), "not optional"),  # (an input left out is disconnected)
             (Node(INVERT, inputs={"Source": "none"}), "not optional"),
             (Node(INVERT, inputs={"Source": Files("missing.####.pfm")}), "no files"),
             (Node(INVERT, inputs={"Source": Files("bad.####.pfm")}), "bytes of pixel data"),
             (Node(INVERT, inputs={"Source": Files("bad.npy")}), "shape"),
             (Node(INVERT, inputs={"Source": Files("d.####/a.####.pfm")}), "directory"),
             (Node(INVERT, inputs={"Source": 42}), "invalid input"),
             (Node(INVERT, params={"supportsTiles": None}, inputs=ramp), "push button"),
             (Node(INVERT, "general", inputs=ramp), "no general context"),
             (Node(TESTER, params={"keysChoice": "z"}, inputs=ramp), 'no option "z"')]
    for node, message in cases:
        r = graphhost.run(Graph.of(node, frames=[0]), sample_plugins, report_path=tmp_path / "r.json")
        assert not r.ok and message in r.report["error"], (message, r.report["error"])
        assert json.loads((tmp_path / "r.json").read_text())["error"] == r.report["error"]  # (written)
    a = Node(INVERT, name="a")
    b = Node(INVERT, inputs={"Source": a}, name="b")
    a.inputs["Source"] = b
    graphs = [(Graph({"a": a, "b": b}, {"b": None}, frames=[0]), "cycle"),
              (Graph({"i": Node(INVERT, inputs=ramp)}, {"i": "out.png"}, frames=[0]), "unsupported image format"),
              (Graph({"i": Node(INVERT, inputs=ramp)}, {"x": None}, frames=[0]), "'x' is not a node"),
              (Graph({"i": Node(INVERT, inputs=ramp)}, {"i": "o.pfm"}, frames=[0, 1]), "no frame number"),
              (Graph({"i": Node(INVERT, inputs=ramp)}, {"i": "o.####.pfm"}, frames=[0, 0.25]),
               "the times 0 and 0.25 would both write o.0000.pfm"),
              (Graph({"i": Node(INVERT, inputs=ramp)}, {"i": "o.%V.pfm"}, frames=[0, 1]),
               "the times 0 and 1 would both write o.main.pfm"),
              (Graph.of(Node(INVERT, inputs=ramp), frames=[0], scale=0.), "render scale"),
              (Graph.of(Node(INVERT, inputs=ramp), frames=[math.nan]), "finite"),
              (Graph.of(Node(INVERT, inputs=ramp), frames=[0], project=Project(pixel_aspect_ratio=0.)),
               "pixel aspect ratio"),
              (Graph.of(Node(INVERT, inputs=ramp), frames=[0], scale=(0.5,)), "render scale"),
              (Graph.of(Node(INVERT, inputs=ramp), frames=[0], scale=(0.5, 0.5, 0.5)), "render scale"),
              (Graph.of(Node(INVERT, inputs=ramp), frames=[0], scale="half"), "render scale")]
    for g, message in graphs:
        r = graphhost.run(g, sample_plugins)
        assert not r.ok and message in r.report["error"], (message, r.report["error"])
    # a 0-d array is a scale too
    assert run_graph(Graph.of(Node(INVERT, inputs=ramp), frames=[0], scale=np.array(0.5)), sample_plugins).report[
        "renderScale"] == [0.5, 0.5]
    for path, message in ((tmp_path / "missing.json", "No such file"), (tmp_path / "bad.npy", "not a JSON graph")):
        r = graphhost.run(path, sample_plugins)
        assert not r.ok and message in r.report["error"], (message, r.report["error"])
    r = graphhost.run(Graph.of(Node(INVERT, inputs=ramp), frames=[0]), [tmp_path / "no-such-dir"])
    assert not r.ok and "no such directory" in r.report["error"]
    assert not ofxh.initialized()


def test_output_format(sample_plugins, tmp_path):
    """The output clip's format (kOfxImageClipPropFormat, a Natron extension), as Tester's outputFormatTest sends it at
    each render (#519): the plug-in's, else the first connected non-optional input's, else the first connected optional
    input's, else the project's. Here it is the Source's, which is another node's output format (a generator's: the
    project, in pixels), an image sequence's size, or the plug-in's of the node before (2: -10,-20,300,200); before
    #519, the project's whatever the plug-in and the inputs."""
    if not ofxh.build_config["OFX_EXTENSIONS_NATRON"]:
        pytest.skip("the clip format needs OFX_EXTENSIONS_NATRON")
    seq = write_sequence(tmp_path, [1], h=6, w=8)
    project = Project(size=(80., 30.), pixel_aspect_ratio=2.)
    for source, expected in ((Node(NOISE, "generator"), "0,0,40,30"), (Files(seq), "0,0,8,6"),
                             (Node(TESTER, params={"outputFormatTest": 2}, inputs={"Source": "ramp"}),
                              "-10,-20,300,200")):
        tester = Node(TESTER, params={"outputFormatTest": 1}, inputs={"Source": source}, name="t")
        r = run_graph(Graph.of(tester, frames=[1.], project=project), sample_plugins)
        assert {m["text"] for m in r.report["nodes"]["t"]["messages"]} == {f"output format: {expected}"}, expected


def test_disconnected_by_default(sample_plugins):
    """An input clip that the graph doesn't give is disconnected (the test patterns are asked for) (#211)."""
    r = run_graph(Graph.of(Node(BASIC, "general", {"scale": 2.}, inputs={"Source": "ramp"}, name="b"), frames=[0]),
            sample_plugins)
    clips = r.report["nodes"]["b"]["clipPreferences"]["clips"]
    assert clips["Mask"]["connected"] is False and clips["Source"]["connected"] is True


def test_sequence_renders(sample_plugins, tmp_path):
    """beginSequenceRender gets the frames each node renders (the Retimer's input: those it needs);
    a render is sequential if its node's sequence is and it comes after the node's last render (#211)."""
    seq = write_sequence(tmp_path, range(1, 6))
    src = Node(INVERT, inputs={"Source": Files(seq)}, name="src")
    ret = Node(RETIMER, "general", {"Speed": 0.5, "Duration": 2.}, inputs={"Source": src}, name="ret")
    g = Graph(nodes={"src": src, "ret": ret}, outputs={"ret": None}, frames=[3., 4., 5.],
              project=Project(size=(8., 6.), pixel_aspect_ratio=1., frame_range=(1., 5.)))
    r = run_graph(g, sample_plugins)
    begin = {n: [a for a in r.report["nodes"][n]["actions"] if a["action"] == "beginSequenceRender"][0]
             for n in ("src", "ret")}
    assert (begin["ret"]["first"], begin["ret"]["last"], begin["ret"]["step"], begin["ret"]["sequential"]) == \
        (3., 5., 1., True)
    # source times 1.5, 2, 2.5: frames 1 to 3
    assert (begin["src"]["first"], begin["src"]["last"], begin["src"]["sequential"]) == (1., 3., True)
    assert all(x["sequential"] for x in r.report["nodes"]["ret"]["renders"])
    src_renders = [(x["time"], x["sequential"]) for x in r.report["nodes"]["src"]["renders"]]
    assert src_renders[0] == (1., True) and (2., False) in src_renders  # (2 again for t=4: not in sequence)
    ends = [a for n in ("src", "ret") for a in r.report["nodes"][n]["actions"] if a["action"] == "endSequenceRender"]
    assert len(ends) == 2


def test_threads(sample_plugins):
    """graphhost.run(threads=4) gives the plug-ins' multi-thread suite 4 threads during the run, then restores the
    count: Invert(Invert(src)), which renders through the Support library's Processor, renders the same as with 1
    thread (#454). An out-of-range or non-integer count fails the run (from 2**63 on:
    regression/test_graphhost_regressions.py::test_threads_beyond_long_long)."""
    saved = ofxh.num_threads()
    src = gradient_rgba(48, 64)
    g = Graph.of(Node(INVERT, inputs={"Source": Node(INVERT, inputs={"Source": src})}), frames=[0, 1])
    one = graph_output(run_graph(g, sample_plugins, threads=1), g)
    four = graph_output(run_graph(g, sample_plugins, threads=4), g)
    numpy_four = graph_output(run_graph(g, sample_plugins, threads=np.int64(4)), g)  # (a NumPy integer)
    assert ofxh.num_threads() == saved
    assert sorted(one) == sorted(four) == sorted(numpy_four) == [0., 1.]
    for t in one:
        assert one[t].bounds == four[t].bounds and np.array_equal(one[t].pixels, four[t].pixels), t
        assert np.array_equal(four[t].pixels, numpy_four[t].pixels), t
    for bad, why in ((0, "between 1 and 4294967295"), (-1, "between 1 and 4294967295"),
                     (2**32, "between 1 and 4294967295"), ("4", "must be an int"), (2.5, "must be an int"),
                     (True, "must be an int")):
        r = graphhost.run(g, sample_plugins, threads=bad)
        assert not r.ok and why in r.report["error"], (bad, r.report["error"])
        assert ofxh.num_threads() == saved


def test_threads_are_restored_after_a_failure(sample_plugins, monkeypatch):
    """graphhost.run(threads=4) restores the thread count it found (2) when the run fails after a render: the
    plug-in had 4 threads meanwhile (MultiThreadTest logs them) (#454)."""
    saved = ofxh.num_threads()
    ofxh.set_num_threads(2)
    try:
        def fail(*args, **kw):
            raise graphhost.GraphError("the output fails")

        monkeypatch.setattr(graphhost, "_output", fail)
        g = Graph.of(Node("net.sf.openfx.MultiThreadTestPlugin", inputs={"Source": gradient_rgba(16, 16)},
                          name="mt"), frames=[0])
        r = graphhost.run(g, sample_plugins, threads=4)
        assert not r.ok and r.report["error"] == "the output fails", r.report["error"]
        assert "MultiThreadTest: 4 threads" in [m["text"] for m in r.report["nodes"]["mt"]["messages"]]
        assert ofxh.num_threads() == 2
    finally:
        ofxh.set_num_threads(saved)


def test_time_domain_clamp():
    """_Run.clamp() clamps a time domain to the project's frame range (infinite bounds included) (#211)."""
    r = graphhost._Run(Graph({}, {}, project=Project(frame_range=(1., 50.))), None, None)
    assert r.clamp((-math.inf, math.inf)) == (1., 50.) and r.clamp((-1e12, 7.)) == (1., 7.)
    assert r.clamp((3., 4.)) == (3., 4.)


def test_one_host(sample_plugins):
    """The sample host takes ofxh's host from the in-process host, and refuses another one (one host per
    process, #211)."""
    ofxhost.render(sample_plugins, INVERT, inputs={"Source": gradient_rgba()}, frames=[0])
    run_graph(Graph.of(Node(INVERT, inputs={"Source": gradient_rgba()}), frames=[0]), sample_plugins)
    ofxh.init(ofxh.Host(), [], use_env_path=False)
    with pytest.raises(RuntimeError, match="one host per process"):
        graphhost.run(Graph.of(Node(INVERT)), sample_plugins)


def test_input_rod_fails_with_upstream():
    """An input's region_of_definition(), what the plug-in's clipGetRegionOfDefinition gets: the RoD of the node
    upstream, or ofxh.OfxError(Stat.Failed) when that node's RoD action failed ("kOfxStatFailed - the region could
    not be determined", ofxImageEffect.h), not an empty RoD."""
    for st, expected in ((ofxh.Stat.OK, (0., 0., 4., 4.)), (ofxh.Stat.Failed, None)):
        run = SimpleNamespace(region_of_definition=lambda child, t, rs, view, st=st: (st, (0., 0., 4., 4.)))
        inst = SimpleNamespace(render_scale=(1., 1.))
        clip = SimpleNamespace(is_output=False, instance=inst, child=object(), run=run)
        clip._rod = functools.partial(graphhost.Clip._rod, clip)
        if expected is None:
            with pytest.raises(ofxh.OfxError) as e:
                graphhost.Clip.region_of_definition(clip, 0., 0)
            assert e.value.status == ofxh.Stat.Failed
        else:
            assert graphhost.Clip.region_of_definition(clip, 0., 0) == expected
