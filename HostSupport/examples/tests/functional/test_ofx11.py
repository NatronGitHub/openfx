"""--ofx11, an OFX 1.1 host such as VEGAS Pro ("An OFX 1.1 Host" in Documentation/sources/Guide/ofxDemoHosts.rst):
the Support library works without the OFX 1.2+ properties, and the host reports no multi-resolution
(kOfxImageEffectPropSupportsMultiResolution 0), so every plug-in gets every image in one frame, the project extent
rooted at the origin, each input cropped or padded with black and transparent pixels (ofxProcessingArch.rst: "pad
images with an appropriate amount of black/transparent pixels to enable them to work"). Every run is compared with
python -m ofxhost.hostdemo --ofx11 (ofxh.init(profile="ofx11")): the same files, report and stdout. (#351, #359)
"""

import numpy as np
import pytest

from hostdemo_helpers import BASIC, INVERT, Q, TESTER, both, compared_render, same_json, strict_json

OFX11 = ["--ofx11"]
TWICE = ["-s", "messageText=hi", "-s", "messageText=hi"]
SRC = np.random.default_rng(11).random((16, 24, 4), dtype=np.float32)  # top-down, at the origin
FRAME = [0., 0., 768., 576.]  # hostDemo's project extent (canonical)
FRAME_PX = [0, 0, 720, 576]  # in pixels (PAR 768/720)
SRC_AT = np.random.default_rng(5).random((16, 24, 4), dtype=np.float32)
AT = (100, 50, 124, 66)  # SRC_AT's pixel bounds: offset from the origin
MASK = np.random.default_rng(7).random((30, 10, 4), dtype=np.float32)


def _same_with_padding(ofx11, default):
    """--ofx11 reports no multi-resolution: the output is the project frame, the input padded with transparent black,
    which these inverts turn to 1. Its corner is the default host's output."""
    out = ofx11[::-1]  # bottom-up: the input is at the origin
    padding = np.ones(out.shape[:2], bool)
    padding[:16, :24] = False
    assert out.shape[:2] == (576, 720) and np.all(out[padding] == 1.)
    np.testing.assert_array_equal(out[:16, :24][::-1], default)


@pytest.mark.parametrize("plugin, depth", [(TESTER, "float"), (INVERT, "byte")], ids=["tester", "invert"])
def test_same_in_ofx11_host(tmp_path, hosts, facts, plugin, depth):
    """Tester (which uses what an OFX 1.1 host lacks: Tester.cpp says where) and Invert render with --ofx11 as in the
    default host: the host keeps its single PAR on the clips, and the --ofx11 output is the default one,
    padded (#351). (Moved from Support/Plugins/tests, #449.)"""
    args = ["-p", plugin, "-d", depth, "--frames", "0"]
    runs = [compared_render(tmp_path / name, hosts, args + extra, {"Source": SRC})
            for name, extra in (("default", []), ("ofx11", OFX11))]
    for (p, report, _), profile in zip(runs, ("default", "ofx11")):
        assert p.returncode == 0, p.stderr
        assert report["host"]["profile"] == profile
        # the host kept its single PAR (Tester's render is an invert)
        clips = report["clipPreferences"]["clips"]
        assert clips["Output"]["pixelAspectRatio"] == clips["Source"]["pixelAspectRatio"]
    # (one view with --ofx11: the views are an extension)
    _same_with_padding(runs[1][2]["out.0"], runs[0][2][facts.stems("out")[0]])


def test_tester_refused_persistent_messages(tmp_path, hosts):
    """The profile refuses persistent messages, as DaVinci Resolve and Fusion 2026 do: Tester's messageText, set
    twice, sends two plain messages and no persistent one. (#351; moved from Support/Plugins/tests, #449.)"""
    p, report, _ = compared_render(tmp_path, hosts, ["-p", TESTER, "-d", "float", "--frames", "0", *OFX11, *TWICE],
                                   {"Source": SRC})
    assert p.returncode == 0, p.stderr
    kinds = [m["kind"] for m in report["messages"]]
    assert kinds.count("message") == 2 and "persistentMessage" not in kinds


def test_host_reporting_0_pads_every_plugin(tmp_path, hosts):
    """--ofx11 reports 0: Invert, which supports multiple resolutions, gets the frame, its input padded
    (the transparent black padding inverted to 1); a tile in the padding matches the full render (#359; moved from
    HostSupport/examples/python/tests/functional/test_multires.py, #449, where the Python host that reports 0 stays
    tested)."""
    args = ["-p", INVERT, "-d", "float", "--frames", "0", *OFX11]
    p, r, outputs = compared_render(tmp_path / "full", hosts, args, {"Source": (SRC_AT, AT[:2])})
    assert p.returncode == 0, p.stderr
    assert r["host"]["profile"] == "ofx11" and list(outputs) == ["out.0"]
    assert r["renders"][0]["output"]["bounds"] == FRAME_PX
    out = outputs["out.0"][::-1]  # bottom-up
    inside = np.zeros(out.shape[:2], bool)
    inside[AT[1]:AT[3], AT[0]:AT[2]] = True
    assert np.all(out[~inside] == 1.)
    np.testing.assert_allclose(out[inside].reshape(16, 24, 4)[..., :3], 1. - SRC_AT[::-1][..., :3], atol=1e-6)
    p, w, tile = compared_render(tmp_path / "tile", hosts, args + ["--window", "0,0,50,30"],
                                 {"Source": (SRC_AT, AT[:2])})
    assert p.returncode == 0, p.stderr
    assert w["renders"][0]["output"]["bounds"] == [0, 0, 50, 30]
    np.testing.assert_array_equal(tile["out.0"][::-1], out[0:30, 0:50])


def test_ofx11_two_inputs_get_the_frame(tmp_path, hosts):
    """Basic (general context) with --ofx11 (reports 0): Source and Mask, of different sizes and offsets, both
    get the frame as their RoI (no tiles), and so do the output's RoD and image (#359; moved from
    HostSupport/examples/python/tests/functional/test_multires.py, #449)."""
    p, r, _ = compared_render(tmp_path, hosts, ["-p", BASIC, "-c", "general", "-d", "float", "--frames", "0", *OFX11],
                              {"Source": (SRC_AT, AT[:2]), "Mask": (MASK, (300, 7))})
    assert p.returncode == 0, p.stderr
    x = r["renders"][0]
    assert x["regionOfDefinition"]["rod"] == FRAME
    assert x["regionsOfInterest"]["clips"] == {"Source": FRAME, "Mask": FRAME}
    assert x["output"]["bounds"] == FRAME_PX


def test_describe(tmp_path, hosts):
    """--ofx11 --describe: the same JSON with both hosts, and the descriptors of every context have no
    kOfxImageEffectInstancePropSequentialRender (as Resolve and Nuke; the default host has it)."""
    for profile in ([], OFX11):
        (s, sd), (i, idir) = both(tmp_path / (profile[0][2:] if profile else "default"), hosts,
                                  [*Q, *profile, "-p", TESTER, "--describe", "d.json"])
        assert s.returncode == i.returncode == 0, (s.stderr, i.stderr)
        d = strict_json((sd / "d.json").read_text())
        same_json(d, strict_json((idir / "d.json").read_text()))
        flags = [c["flags"]["sequentialRender"] for c in d["contexts"].values()]
        assert flags
        if profile:
            assert all(f is None for f in flags)
        else:
            assert None not in flags
