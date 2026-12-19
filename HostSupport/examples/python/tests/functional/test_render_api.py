"""ofxhost's render API (ofxhost.render, the RenderResult), in this process and isolated, its PFM reader and writer,
and the assert_close helper of ofxhost.testing, which the plug-in repositories' tests use."""

import numpy as np
import pytest

import ofxhost
from ofxhost.testing import assert_close, views

INVERT = "net.sf.openfx.invertPlugin"
TESTER = "net.sf.openfx.GenericTestPlugin"
MULTITHREAD = "net.sf.openfx.MultiThreadTestPlugin"
# each render test in this process and isolated (render(..., isolate=True))
ISOLATE = pytest.mark.parametrize("isolate", [False, True], ids=["inprocess", "isolated"])


def gradient(h=48, w=64):
    """An RGB gradient: r varies along x, g along y (top row 0), b constant."""
    y, x = np.mgrid[0:h, 0:w].astype(np.float32)
    return np.dstack([x / (w - 1), y / (h - 1), np.full_like(x, 0.25)]).astype(np.float32)


def test_pfm_round_trip(tmp_path):
    """ofxhost's PFM files (write_pfm, read_pfm, encode_pfm, parse_pfm): RGB and grey round trips, rows
    bottom-up in the file, big-endian files and NaN read, both refused in strict mode (hostDemo's rules), and
    truncated or trailing data refused. The consumers' tests read and write hostDemo's images with it (#118)."""
    rgb = np.random.default_rng(0).random((5, 7, 3), dtype=np.float32)
    grey = rgb[..., 0].copy()
    ofxhost.write_pfm(tmp_path / "rgb.pfm", rgb)
    ofxhost.write_pfm(tmp_path / "grey.pfm", grey)
    assert np.array_equal(ofxhost.read_pfm(tmp_path / "rgb.pfm"), rgb)
    assert np.array_equal(ofxhost.read_pfm(tmp_path / "grey.pfm"), grey)
    data = (tmp_path / "rgb.pfm").read_bytes()
    assert data.startswith(b"PF\n7 5\n-1.0\n")
    # rows are bottom-up in the file: the first pixel is the bottom-left one
    first = np.frombuffer(data, dtype="<f4", count=3, offset=len(b"PF\n7 5\n-1.0\n"))
    assert np.array_equal(first, rgb[-1, 0])
    # big-endian (positive scale) files are read too, and NaN; not with hostDemo's rules (strict)
    be = b"Pf\n7 5\n1.0\n" + np.ascontiguousarray(grey[::-1], dtype=">f4").tobytes()
    assert np.array_equal(ofxhost.parse_pfm(be), grey)
    with pytest.raises(ValueError, match="only little-endian"):
        ofxhost.parse_pfm(be, strict=True)
    nan = ofxhost.encode_pfm(np.full((2, 3), np.nan, np.float32))
    assert np.isnan(ofxhost.parse_pfm(nan)).all()
    with pytest.raises(ValueError, match=r"pixel \(0,0\).*is not finite"):
        ofxhost.parse_pfm(nan, strict=True)
    with pytest.raises(ValueError):
        ofxhost.parse_pfm(data[:-1])  # truncated
    with pytest.raises(ValueError):
        ofxhost.parse_pfm(data + b"\0")  # trailing data


def test_assert_close_message():
    """ofxhost.testing.assert_close's failure message: the number of values that differ, where the worst one
    is, and NaN on one side only, so that a consumer's failing test says what differs (#118)."""
    a = np.zeros((2, 3, 4), np.float32)
    b = a.copy()
    b[1, 2, 3] = 0.5
    assert_close(a, a)
    with pytest.raises(AssertionError, match=r"(?s)1 of 24 values differ.*at \(1, 2, 3\)"):
        assert_close(a, b, atol=0.1)
    b[0, 0, 0] = np.nan
    with pytest.raises(AssertionError, match="NaN in actual only: 0, in expected only: 1"):
        assert_close(a, b, atol=1)


@ISOLATE
def test_invert_float(sample_plugins, isolate):
    """The RenderResult contract in this process and isolated: outputs keyed by the views of frames 0 and 1, the alpha
    dict, the report's renders (one per view and frame) and their output records; Invert's pixels are 1 - src
    and alpha 0 (#118)."""
    src = gradient()
    r = ofxhost.render(sample_plugins, INVERT, inputs={"Source": src}, depth="float", isolate=isolate)
    v = views()
    assert list(r.outputs) == v.keys(0) + v.keys(1)
    for t, out in r.outputs.items():
        assert out.shape == (48, 64, 4)
        assert_close(out[..., :3], 1 - src, atol=1e-6, msg=f"frame {t}")
        # the sample Invert inverts every component, alpha included: a PF input has
        # alpha 1, so the output alpha is 0
        assert_close(out[..., 3], 0.0, msg=f"alpha, frame {t}")
        assert np.array_equal(r.alpha[t], out[..., 3])
    assert len(r.report["renders"]) == 2 * v.count
    for x in r.report["renders"]:
        o = x["output"]
        assert (o["w"], o["h"], o["depth"], o["comps"], o["nan"]) == (64, 48, "float", "RGBA", 0)


@ISOLATE
def test_orientation(sample_plugins, isolate):
    """Arrays are top row first through a render, in this process and isolated (the input written to PFM bottom-up by
    ofxhost, the output read back): a marked top row stays the top row (#118)."""
    # a gradient with a marked (white) top row: inverted, the top row is black
    src = gradient() * 0.5
    src[0] = 1.0
    r = ofxhost.render(sample_plugins, INVERT, inputs={"Source": src}, isolate=isolate)
    for key in views().keys(0):
        out = r.outputs[key]
        assert_close(out[0, :, :3], 0.0, atol=1e-6, msg="top row")
        assert out[1:, :, :3].min() >= 0.5 - 1e-6
        assert_close(out[..., :3], 1 - src, atol=1e-6)
        # g grows downwards in the input, so 1-g decreases downwards (below the marked row)
        assert out[1, 0, 1] > out[-1, 0, 1]


@ISOLATE
def test_keys(sample_plugins, isolate):
    """Keys ({time: value}) are interpolated linearly by the host: scale 1 at t=0 and 1.5 at t=5, in the report
    (keys and the value of each render) and in the pixels (#132). (A push button, params={name: None}, is
    test_isolate.py::test_buttons_and_messages.)"""
    src = np.full((8, 8, 4), 0.5, np.float32)
    src[..., 3] = 1
    r = ofxhost.render(sample_plugins, "net.sf.openfx.basicPlugin", "general",
                       inputs={"Source": src, "Mask": "none"}, params={"scale": {0: 1., 10: 2.}},
                       frames=[0, 5], isolate=isolate)
    assert r.report["params"]["scale"]["keys"] == [[0, 1], [10, 2]]
    v = views()
    assert [x["params"]["scale"] for x in r.report["renders"]] == [1] * v.count + [1.5] * v.count
    for key in v.keys(5):
        assert_close(r.images[key].pixels[..., 0], np.full((8, 8), 0.75, np.float32), atol=1e-6)


@pytest.mark.parametrize("ofx14", [False, True])
@ISOLATE
def test_views_reported(sample_plugins, ofx14, isolate):
    """The views the host reports to the plug-in (the Nuke extension's getViewCount and getViewName, which Tester's
    viewsTest sends) are the views it renders: left and right in Nuke builds; the name of the view after the last is
    kOfxStatErrBadIndex (which Support throws). With --ofx14 the host has no plane suite, and Support's fallback is a
    single view, "Main" (and "" for another index). (#372, fixed in #377.)"""
    import ofxh
    if not ofxh.build_config.get("OFX_EXTENSIONS_NUKE"):
        pytest.skip("getViewCount and getViewName are in the plane suite of the Nuke extension (OFX_EXTENSIONS_NUKE)")
    r = ofxhost.render(sample_plugins, "net.sf.openfx.GenericTestPlugin", params={"viewsTest": None}, frames=[0],
                       isolate=isolate, extra_args=["--ofx14"] if ofx14 else [])
    assert list(r.outputs) == views(ofx14).keys(0) == ([0] if ofx14 else [(0, "l"), (0, "r")])
    assert [m["text"] for m in r.report["messages"]] == \
        ['views: Main; view 1: ""' if ofx14 else "views: left, right; view 2: kOfxStatErrBadIndex"]


@ISOLATE
def test_instance_edit_tokens(sample_plugins, isolate):
    """hostDemo's -s @begin-edit and @dump-params through render(), in this process and isolated: in extra_args (whose
    -s come before those of params) and as params keys (a None value gives "-s KEY"); the checkpoint and the actions
    are those of hostDemo's report (HostSupport/examples/tests/functional/test_instance_edit.py compares the two
    command lines)."""
    r = ofxhost.render(sample_plugins, TESTER, frames=[0], query=True, isolate=isolate,
                       extra_args=["-s", "@begin-edit"], params={"@dump-params": None, "enableTest": 1})
    assert [a["action"] for a in r.report["actions"] if "InstanceEdit" in a["action"]] == \
        ["beginInstanceEdit", "endInstanceEdit"]
    (cp,) = r.report["paramCheckpoints"]
    assert cp["position"] == 1 and cp["interactive"] is True
    assert cp["params"]["editTest"] == {"enabled": True, "secret": False}
    assert cp["params"]["enableDbl"]["enabled"] is True  # (enableTest is set after the checkpoint)
    assert r.report["params"]["editTest"]["secret"] is True  # (the edit was closed at the end of the run)


@ISOLATE
@pytest.mark.parametrize("extra_args, params, message", [
    ([], {"@end-edit": None}, "Error: -s @end-edit: no instance edit is open"),
    (["-s", "@begin-edit"], {"@begin-edit": None}, "Error: -s @begin-edit: an instance edit is already open"),
    (["-s", "@bogus"], {}, 'Error: unknown -s token "@bogus"'),
    ([], {"@bogus": 1}, 'Error: unknown -s token "@bogus=1"'),
], ids=["end-in-params", "begin-twice-across", "unknown-in-extra-args", "unknown-in-params"])
def test_instance_edit_token_errors(sample_plugins, isolate, extra_args, params, message):
    """The token errors of render(), in extra_args, in params, and across both (one -s sequence, as hostDemo's): a
    command-line error (RenderError, returncode 1, hostDemo's message), in this process as isolated."""
    with pytest.raises(ofxhost.RenderError) as e:
        ofxhost.render(sample_plugins, TESTER, frames=[0], query=True, isolate=isolate, extra_args=extra_args,
                       params=params)
    assert e.value.returncode == 1
    assert message in e.value.stderr, e.value.stderr


@ISOLATE
def test_threads(sample_plugins, isolate):
    """extra_args --threads N, as hostDemo's, in this process and isolated: MultiThreadTest sees N CPUs during the
    render (isolated: the option reaches the worker). In this process, a render without it runs at the process's
    count (ofxh.num_threads()), and one with it leaves that count as it was. An invalid N is a command-line
    error."""
    ofxh = pytest.importorskip("ofxh")

    def cpus(extra_args):
        r = ofxhost.render(sample_plugins, MULTITHREAD, inputs={"Source": gradient()}, frames=[0], isolate=isolate,
                           extra_args=extra_args)
        return [m["text"] for m in r.report["messages"] if "BeginSequenceRender" in m["text"]]

    if isolate:
        assert cpus(["--threads", "3"]) == ["MultiThreadTest: BeginSequenceRender: 3 CPUs"]
    else:
        # (in this process: without --threads, the process's count; with it, N, and the process's count after it)
        before = ofxh.num_threads()
        ofxh.set_num_threads(2)
        try:
            assert cpus([]) == ["MultiThreadTest: BeginSequenceRender: 2 CPUs"]
            assert cpus(["--threads", "3"]) == ["MultiThreadTest: BeginSequenceRender: 3 CPUs"]
            assert ofxh.num_threads() == 2
        finally:
            ofxh.set_num_threads(before)
    with pytest.raises(ofxhost.RenderError) as e:
        ofxhost.render(sample_plugins, MULTITHREAD, frames=[0], isolate=isolate, extra_args=["--threads", "0"])
    assert e.value.returncode == 1
    assert 'Error: invalid thread count "0", expected --threads N with 1<=N<=4294967295' in e.value.stderr
