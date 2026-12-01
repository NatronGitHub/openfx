"""Regression tests of the two hosts' agreement (hostDemo and python -m ofxhost.hostdemo): each names the issue or the
review that found the bug. (Moved from HostSupport/examples/python/tests/regression/test_inprocess_regressions.py,
#449, where they compared ofxhost.render() on hostDemo and in-process.)"""

import pytest

from hostdemo_helpers import GPUGAIN, Q, TESTER, both, compare, errors, strict_json


@pytest.mark.parametrize("presses, refused", [(1, 25), (2, 50)], ids=["one-press", "two-presses"])
def test_refused_images_are_all_counted(tmp_path, hosts, presses, refused):
    """Each image too large for hostDemo (more than 2^28 pixels) is an image fetch error, with its message, in both
    hosts: the Tester's analyse button fetches its Source at each frame of its range (0 to 24) outside a render,
    where the whole RoD is fetched: 25 errors for a press. The same refused fetch twice (the same bounds at the same
    time: the button pressed again) is two errors: 50, not 25. That would have failed with the (bounds, time)
    de-duplication removed in #207 (7b2d5de9, #211). (During a render, the samples fetch within the render window,
    with the default RoI; a tiled plug-in with a large RoI, or explicit fetch bounds, could make several refused
    fetches in one render.)"""
    args = [*Q, "-p", TESTER, "-i", "Source=rod:0,0,40000,40000", "--frames", "0", "--query", "--report", "r.json",
            *["-s", "analyseButton"] * presses]
    s, i, sd, idir = compare(tmp_path, hosts, args)
    for p, d in ((s, sd), (i, idir)):
        assert p.stderr.count("too large (more than 268435456 pixels)") == refused, p.stderr
        pressed = [a for a in strict_json((d / "r.json").read_text())["actions"] if a["action"] == "instanceChanged"]
        assert [a["param"] for a in pressed] == ["analyseButton"] * presses


@pytest.mark.parametrize("gpu", ["opengl", "opencl", "metal", "cuda"])
def test_gpu_options(tmp_path, hosts, facts, gpu):
    """--gpu=opengl, opencl, metal or cuda render GPUGain the same in both hosts: the same report (its render flags
    included: with the API if there is a context or device, else on the CPU, with the same warning) and files; where
    the hosts were built without the API (as hostDemo says, the facts fixture), the same error (status 1). The
    Python host's render() refused them with ValueError (week review #395)."""
    args = [*Q, "-p", GPUGAIN, "-d", "float", "-i", "Source=checker:5", "scale=0.5", "--frames", "0", "--window",
            "0,0,64,48", "--format", "pfm", "-o", "out", f"--gpu={gpu}"]
    if gpu in facts.gpu:
        s, i, _, _ = compare(tmp_path, hosts, args + ["--report", "r.json"])
        assert s.returncode == i.returncode == 0, (s.stderr, i.stderr)
        assert s.stderr.count("rendering on the CPU") == i.stderr.count("rendering on the CPU")
        return
    for p, _ in both(tmp_path, hosts, args):
        assert p.returncode == 1 and f"--gpu={gpu}: " in p.stderr, p.stderr


@pytest.mark.parametrize("args", [["--gpu-renderer=cgl:0"], ["--gpu=opengl", "--gpu-renderer=nocolon"],
                                  ["--ofx14", "--gpu=opencl"], ["--ofx14", "--gpu=metal"], ["--ofx14", "--gpu=cuda"]],
                         ids=["renderer-without-opengl", "renderer-malformed", "ofx14-opencl", "ofx14-metal",
                              "ofx14-cuda"])
def test_gpu_option_usage_errors(tmp_path, hosts, facts, args):
    """The GPU options that hostDemo refuses (--gpu-renderer without --gpu=opengl, or not BACKEND:ID; an OFX 1.5 GPU
    API with --ofx14) give its message and status 1 in both hosts, before any render (week review #395).

    Where the hosts were built without OFX_HOSTSUPPORT_OPENGL (the pip-install weekly job), hostDemo refuses
    --gpu=opengl before it reads --gpu-renderer, and the Python host checks the options before the build:
    renderer-malformed then gives each host's own first error, which the test checks instead of comparing them
    (#444). The build is hostDemo's own answer (the facts fixture), not ofxh's (#449)."""
    (s, _), (i, _) = both(tmp_path, hosts, [*Q, "-p", GPUGAIN, "--frames", "0", *args])
    assert s.returncode == i.returncode == 1, (s.stderr, i.stderr)
    lines = [errors(p)[:1] for p in (s, i)]
    if "--gpu=opengl" in args and "opengl" not in facts.gpu:
        assert lines == [["Error: --gpu=opengl: hostDemo was built without OFX_HOSTSUPPORT_OPENGL"],
                         ["Error: --gpu-renderer: 'nocolon': expected BACKEND:ID (see --gpu-renderers)"]], lines
        return
    assert lines[0] == lines[1] and lines[0], lines
