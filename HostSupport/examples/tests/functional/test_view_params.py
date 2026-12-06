"""--view-params: the view params of the Nuke extension (nuke/fnOfxExtensions.h), kFnOfxParamTypeViewChooser (a "1D
int param") and kFnOfxParamTypeViewPair (a "2D int param"), which hostDemo and python -m ofxhost.hostdemo have only
with this option ("The View Parameters" in Documentation/sources/Guide/ofxDemoHosts.rst). Tester defines a view
chooser and a view pair with the Support library's defineViewChooserParam() and defineViewPairParam(), or, on a host
without them, an Int and an Int2D param of the same names. Both hosts give the same describe JSON, files, report and
stdout. It lets the plug-ins that use the view params be tested on them, not only on their fallback (#479;
https://github.com/NatronGitHub/openfx-misc/pull/512).
"""

import pytest

from hostdemo_helpers import INVERT, Q, TESTER, both, compare, errors, same_json, strict_json

VIEW_CHOOSER = "uk.co.thefoundry.OfxParamTypeViewChooser"  # kFnOfxParamTypeViewChooser
VIEW_PAIR = "uk.co.thefoundry.OfxParamTypeViewPair"  # kFnOfxParamTypeViewPair


def _need_nuke(facts):
    """The view params are those of the Nuke extension."""
    if not facts.nuke:
        pytest.skip("--view-params needs OFX_EXTENSIONS_NUKE")


@pytest.mark.parametrize("view_params, types", [([], ("OfxParamTypeInteger", "OfxParamTypeInteger2D")),
                                                (["--view-params"], (VIEW_CHOOSER, VIEW_PAIR)),
                                                (["--view-params", "--ofx14"], (VIEW_CHOOSER, VIEW_PAIR))],
                         ids=["default", "view-params", "view-params-ofx14"])
def test_tester_describe(tmp_path, hosts, facts, view_params, types):
    """Tester's viewChooser and viewPair describe as the view types with --view-params, also with --ofx14 (the view
    params are param types of the extension, not OFX 1.5 host properties or suites), and as its fallback, an Integer
    and an Integer2D param, without it; the same dimensions and defaults either way, and the same JSON with both
    hosts."""
    _need_nuke(facts)
    (s, sd), (i, idir) = both(tmp_path, hosts, [*Q, "-p", TESTER, *view_params, "--describe", "d.json"])
    assert s.returncode == i.returncode == 0, (s.stderr, i.stderr)
    describe = strict_json((sd / "d.json").read_text())
    same_json(describe, strict_json((idir / "d.json").read_text()))
    params = {q["name"]: q for q in describe["contexts"]["OfxImageEffectContextFilter"]["params"]}
    chooser, pair = params["viewChooser"], params["viewPair"]
    assert (chooser["type"], chooser["dimension"], chooser["default"]) == (types[0], 1, 1), chooser
    assert (pair["type"], pair["dimension"], pair["default"]) == (types[1], 2, [1, 0]), pair


def test_tester_render_with_view_params_set(tmp_path, hosts, facts):
    """With --view-params, Tester gets a view chooser and a view pair instance (Integer and Integer2D instances),
    which -s sets as integers, and renders; the report has their types and values; the same with both hosts."""
    _need_nuke(facts)
    s, _, sd, _ = compare(tmp_path, hosts, [*Q, "-p", TESTER, "--view-params", "-d", "float", "--frames", "0",
                                            "--report", "r.json", "-o", "out", "-s", "viewChooser=0",
                                            "-s", "viewPair=0,1"])
    assert s.returncode == 0, s.stderr
    r = strict_json((sd / "r.json").read_text())
    assert r["ok"] is True
    params = r["params"]
    assert (params["viewChooser"]["type"], params["viewChooser"]["value"]) == (VIEW_CHOOSER, 0)
    assert (params["viewPair"]["type"], params["viewPair"]["value"]) == (VIEW_PAIR, [0, 1])
    assert r["renders"] and all(x["output"] for x in r["renders"])


def test_tester_with_views(tmp_path, hosts, facts):
    """With --views=a,b,c (#480) and --view-params, a view chooser and a view pair hold indices into those three views:
    -s sets view 2 (the third view, c), which the hosts store as it is (the plug-ins clamp), and each view renders;
    the same with both hosts."""
    _need_nuke(facts)
    s, _, sd, _ = compare(tmp_path, hosts, [*Q, "-p", TESTER, "--views=a,b,c", "--view-params", "-d", "float",
                                            "--frames", "0", "--format", "pfm", "--report", "r.json", "-o", "out",
                                            "-s", "viewChooser=2", "-s", "viewPair=2,0"])
    assert s.returncode == 0, s.stderr
    r = strict_json((sd / "r.json").read_text())
    assert (r["params"]["viewChooser"]["value"], r["params"]["viewPair"]["value"]) == (2, [2, 0])
    assert [x["view"] for x in r["renders"]] == [0, 1, 2]
    assert sorted(f.name for f in sd.glob("out.0?.pfm")) == ["out.0a.pfm", "out.0b.pfm", "out.0c.pfm"]


def test_usage(tmp_path, hosts, facts):
    """Both hosts take --view-params only with the Nuke extension (as --multiplane), with the same error otherwise.
    (-h: test_hostdemo_cli.py::test_help.)"""
    (s, _), (i, _) = both(tmp_path, hosts, [*Q, "--view-params", "-p", INVERT, "--frames", "0", "--query"])
    if facts.nuke:
        assert s.returncode == i.returncode == 0, (s.stderr, i.stderr)
    else:
        assert s.returncode == i.returncode == 1
        refused = "Error: --view-params needs a hostDemo built with OFX_EXTENSIONS_NUKE"
        assert errors(s)[:1] == errors(i)[:1] == [refused]
