"""hostDemo --views=name[:WxH],... (Nuke-extension builds): N views with their names, a colour per view in the default
pattern, an optional size of the inputs' RoD per view, and an output file per view, <prefix>.<t><name>. Both hosts
(hostDemo and python -m ofxhost.hostdemo) give the same files, report, messages and exit status. Without --views the
views stay left and right (test_hostdemo_cli.py and the facts fixture check those)."""

import json

import numpy as np
import pytest

from hostdemo_helpers import BASIC, INVERT, Q, TESTER, both, compare, errors, output_files, read_pfm

NUKE_ONLY = "Error: --views needs a hostDemo built with OFX_EXTENSIONS_NUKE"
# the default pattern's colour of views 0, 1 and 2: red, cyan and green
COLOURS = {"left": (1., 0., 0.), "right": (0., 1., 1.), "center": (0., 1., 0.)}


def _invert(*more):
    """Invert on the default pattern at t=0.5 (grey level 0.5, times the colour of the view), as PFM files."""
    return [*Q, "-p", INVERT, "-d", "float", "--format", "pfm", "-o", "out", "--report", "r.json", "--frames", "0.5",
            *more]


def _stems(d):
    """The output files of a run directory without their extensions (x.pfm and x.alpha.pfm: x)."""
    return sorted({n.removesuffix(".pfm").removesuffix(".alpha") for n in output_files(d)})


def test_views(tmp_path, hosts, facts):
    """Three views, the last with its own size: an output file per view, named after it, each with the colour of its
    view (inverted), the size of its view, and the view's RoD in the report; the same in both hosts. Without the Nuke
    extension, both refuse --views at the option."""
    args = _invert("--views=left,right,center:400x300")
    if not facts.nuke:
        (s, _), (i, _) = both(tmp_path, hosts, args)
        assert s.returncode == i.returncode == 1
        assert errors(s)[:1] == errors(i)[:1] == [NUKE_ONLY]
        return
    s, _, sd, _ = compare(tmp_path, hosts, args)
    assert s.returncode == 0, s.stderr
    assert _stems(sd) == ["out.0.5center", "out.0.5left", "out.0.5right"]
    r = json.loads((sd / "r.json").read_text())
    assert [x["view"] for x in r["renders"]] == [0, 1, 2]
    assert [x["inputs"]["Source"]["regionOfDefinition"] for x in r["renders"]] == \
        [[0, 0, 768, 576], [0, 0, 768, 576], [0, 0, 400, 300]]
    for name, colour in COLOURS.items():
        a = read_pfm(sd / f"out.0.5{name}.pfm")
        # (the PAR is 768/720: 400 canonical units are 375 pixels)
        assert a.shape[:2] == ((300, 375) if name == "center" else (576, 720))
        # a pixel away from the time and view numbers: 1 - 0.5 * colour (and the alpha, 1 - 1)
        np.testing.assert_allclose(a[200, 300], [1. - 0.5 * c for c in colour])
        assert read_pfm(sd / f"out.0.5{name}.alpha.pfm")[200, 300] == 0.


def test_view_rod_in_actions(tmp_path, hosts, facts):
    """The plug-in's clipGetRegionOfDefinition without a view answers for the view in every action of that view, not
    only in the render: Basic's RoD action (the RoD of its input) gives view 1's size, and so does its output."""
    if not facts.nuke:
        pytest.skip("--views needs OFX_EXTENSIONS_NUKE")
    args = _invert("--views=left,center:400x300")
    args[args.index(INVERT)] = BASIC
    s, _, sd, _ = compare(tmp_path, hosts, [*args, "-m", "1", "-c", "general", "scale=2"])
    assert s.returncode == 0, s.stderr
    r = json.loads((sd / "r.json").read_text())
    assert [x["regionOfDefinition"]["rod"] for x in r["renders"]] == [[0, 0, 768, 576], [0, 0, 400, 300]]
    assert read_pfm(sd / "out.0.5center.pfm").shape[:2] == (300, 375)


def test_view_names(tmp_path, hosts, facts):
    """The plug-in gets the names of --views (getViewCount and getViewName, which Tester's viewsTest sends, and
    kOfxStatErrBadIndex after the last), in both hosts; a single view gets its name as the file suffix."""
    if not facts.nuke:
        pytest.skip("--views needs OFX_EXTENSIONS_NUKE")
    args = [*Q, "-p", TESTER, "--format", "pfm", "-o", "out", "--report", "r.json", "--frames", "0", "-s", "viewsTest"]
    for views, text, files in (("a,B_2,c3", "views: a, B_2, c3; view 3: kOfxStatErrBadIndex",
                                ["out.0B_2", "out.0a", "out.0c3"]),
                               ("main", "views: main; view 1: kOfxStatErrBadIndex", ["out.0main"])):
        s, _, sd, _ = compare(tmp_path / views, hosts, [*args, f"--views={views}"])
        assert s.returncode == 0, s.stderr
        assert [m["text"] for m in json.loads((sd / "r.json").read_text())["messages"]] == [text]
        assert _stems(sd) == files


@pytest.mark.parametrize("value", ["", "1a", "a-b", "a,A", "a,,b", "a:", "a:5", "a:0x5", "a:5x1000001", "a:5x5x5",
                                   "a:-5x5", "a,b,c,d,e,f,g,h"])
def test_views_usage_errors(tmp_path, hosts, facts, value):
    """An invalid --views (a name that isn't letters, digits and _ starting with a letter, names equal but for the
    case, a size that isn't WxH in [1,1000000], more than 7 views): exit status 1 and hostDemo's message in both
    hosts, no report."""
    (s, sd), (i, idir) = both(tmp_path, hosts, _invert(f"--views={value}"))
    assert s.returncode == i.returncode == 1
    expected = [f'Error: invalid views "{value}", expected name[:WxH],...: 1 to 7 distinct names of letters, '
                "digits and _, starting with a letter, W and H in [1,1000000]"] if facts.nuke else [NUKE_ONLY]
    assert errors(s)[:1] == errors(i)[:1] == expected
    assert not (sd / "r.json").exists() and not (idir / "r.json").exists()


def test_views_profiles(tmp_path, hosts, facts):
    """--views with --ofx14 (or hostDemo's --ofx11), whose hosts have one view: refused (the Python host refuses
    --ofx11 itself)."""
    if not facts.nuke:
        pytest.skip("--views needs OFX_EXTENSIONS_NUKE")
    message = "Error: --views can't be used with --ofx14 or --ofx11 (they have one view: views are an extension)"
    (s, _), (i, _) = both(tmp_path / "ofx14", hosts, _invert("--views=a,b", "--ofx14"))
    assert s.returncode == i.returncode == 1
    assert errors(s)[:1] == errors(i)[:1] == [message]
    (s, _), (i, _) = both(tmp_path / "ofx11", hosts, _invert("--views=a,b", "--ofx11"))
    assert s.returncode == i.returncode == 1
    assert errors(s)[:1] == [message]
    assert errors(i)[:1] == ["Error: --ofx11: the Python host has no OFX 1.1 host profile: use hostDemo"]


def test_views_help(tmp_path, hosts):
    """-h lists --views in both hosts' usage."""
    (s, _), (i, _) = both(tmp_path, hosts, ["-h"])
    assert s.returncode == i.returncode == 0
    assert "--views=name[:WxH],..." in s.stdout and "--views=name[:WxH],..." in i.stdout
