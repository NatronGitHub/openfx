"""Parametric parameters (ofxParametricParam.h) with HostSupport's example suite (ofxhParametricParamExample.h,
build_config OFX_HOSTSUPPORT_PARAMETRIC_EXAMPLE), on the Support/Plugins Lookup sample: its red, green and blue curves
map its colours through parametricParamGetValue, and its default curves, set on the descriptor, invert them.
get_param(), set_param(), param_values() and param_template() give and take the curves: one list of (key, value)
control points per curve."""

import math

import numpy as np
import pytest

ofxh = pytest.importorskip("ofxh")
from ofxh_helpers import OK, SOURCE, skip_or_fail, instance, render  # noqa: E402

LOOKUP = "org.openeffects.support.lookupPlugin"
INVERT_CURVES = [[(0., 1.), (1., 0.)]] * 3


@pytest.fixture(autouse=True)
def _host(plugin_dir):
    """ofxh with the example suite (else skipped, or failed with OFXH_REQUIRE=1)."""
    if not ofxh.build_config["OFX_HOSTSUPPORT_PARAMETRIC_EXAMPLE"]:
        skip_or_fail("ofxh is built without OFX_HOSTSUPPORT_PARAMETRIC_EXAMPLE")
    from ofxhost import minimal as minimal_host

    ofxh.init(minimal_host.Host(), [plugin_dir], use_env_path=False)


def test_default_curves_come_from_the_descriptor():
    """The curves the plug-in set on the descriptor are the defaults (param_template(), the ParamDescriptor) and an
    instance's curves ("When a new instance is made, it will have these curve values as a default"), and the render
    evaluates them: the colours inverted, alpha copied."""
    plugin = ofxh.get_plugin(LOOKUP)
    assert plugin is not None
    assert ofxh.param_template(plugin, "filter")["lookup"] == [[list(p) for p in c] for c in INVERT_CURVES]
    (desc,) = [p for p in plugin.descriptor("filter").params if p.name == "lookup"]
    assert desc.default == INVERT_CURVES
    with instance(LOOKUP, {"Source": SOURCE}) as inst:
        assert inst.get_param("lookup") == INVERT_CURVES
        stat, out = render(inst)
        assert stat in OK
        np.testing.assert_allclose(out[..., :3], 1 - SOURCE[..., :3], atol=1e-6)
        np.testing.assert_array_equal(out[..., 3], SOURCE[..., 3])


def test_set_curves():
    """set_param() sets the curves (sorted by key), which param_values() gives as JSON lists: the line between two
    control points, constant outside them (a curve of one point is constant), the identity without any."""
    with instance(LOOKUP, {"Source": SOURCE}) as inst:
        curves = [[(1., 2.), (0., 0.)], [(0.3, 0.5)], []]
        assert inst.set_param("lookup", curves) == ofxh.Stat.OK
        assert inst.get_param("lookup") == [[(0., 0.), (1., 2.)], [(0.3, 0.5)], []]
        assert inst.param_initial("lookup") == INVERT_CURVES  # (the default, not the current curves)
        assert inst.param_values()["lookup"] == [[[0., 0.], [1., 2.]], [[0.3, 0.5]], []]
        stat, out = render(inst)
        assert stat in OK
        np.testing.assert_allclose(out[..., 0], 2 * SOURCE[..., 0], atol=1e-6)
        np.testing.assert_allclose(out[..., 1], 0.5, atol=1e-6)
        np.testing.assert_allclose(out[..., 2], SOURCE[..., 2], atol=1e-6)


def test_smooth_curves():
    """Between control points the curves are smooth (kOfxHostParametricInterpolationSmooth, ofxParametricParam.h):
    cubic Hermite segments whose slope at an inner control point is the Catmull-Rom one, (vnext - vprev) / (tnext -
    tprev), 0 at a local extremum, and shortened so that the curve stays between the values of the control points
    around it; at the first and last control points, the second derivative is 0. Hand-computed, on [0, 1] with
    segments of length h, where v(u) = (1 + 2u)(1 - u)^2 v0 + u(1 - u)^2 h m0 + u^2(3 - 2u) v1 + u^2(u - 1) h m1:
    - red (0, 0), (0.5, 0.8), (1, 1): slope 1 at 0.5, so 1.9 at 0 and 0.1 at 1: 0.45625 at 0.25, 0.95625 at 0.75
      (linear: 0.4 and 0.9);
    - green (0, 0), (0.5, 1), (1, 0): a maximum, slope 0 at 0.5, so 3 and -3 at the ends: 0.6875 at 0.25 and 0.75;
    - blue (0, 0), (0.1, 0.9), (1, 1): the Catmull-Rom slope 1 at 0.1 would overshoot 1 (1.1 at 0.55), so it is 1/3
      (the right handle at 1), and 40/3 at 0 and 0 at 1: 0.6125 at 0.05, 0.9875 at 0.55, never above 1."""
    x = np.array([0., 0.05, 0.25, 0.5, 0.55, 0.75, 1.], np.float32)
    src = np.zeros((16, 24, 4), np.float32)
    src[0, :len(x), :3] = x[:, None]
    src[1, :, :3] = np.linspace(0., 1., 24, dtype=np.float32)[:, None]
    src[..., 3] = 1.
    with instance(LOOKUP, {"Source": src}) as inst:
        curves = [[(0., 0.), (0.5, 0.8), (1., 1.)], [(0., 0.), (0.5, 1.), (1., 0.)], [(0., 0.), (0.1, 0.9), (1., 1.)]]
        assert inst.set_param("lookup", curves) == ofxh.Stat.OK
        stat, out = render(inst)
        assert stat in OK
    expected = {0: {0.: 0., 0.25: 0.45625, 0.5: 0.8, 0.75: 0.95625, 1.: 1.},
                1: {0.: 0., 0.25: 0.6875, 0.5: 1., 0.75: 0.6875, 1.: 0.},
                2: {0.: 0., 0.05: 0.6125, 0.55: 0.9875, 1.: 1.}}
    for c, values in expected.items():
        for xv, v in values.items():
            (i,) = np.flatnonzero(x == np.float32(xv))
            assert out[0, i, c] == pytest.approx(v, abs=1e-6), (c, xv)
    assert np.all(out[1, :, 2] <= 1.) and np.all(np.diff(out[1, :, 2]) >= 0)  # (blue: increasing, no overshoot)


def test_set_curves_errors():
    """set_param() refuses another number of curves and control points that aren't pairs (ValueError), and a key or
    a value that isn't finite is Stat.ErrValue (a NaN has no place in the order, an infinite key makes NaNs), on any
    curve: the curves stay as they were, all of them."""
    with instance(LOOKUP, {"Source": SOURCE}) as inst:
        with pytest.raises(ValueError, match="3 curves"):
            inst.set_param("lookup", [[(0., 1.)]])
        with pytest.raises(ValueError):
            inst.set_param("lookup", [[(0., 1., 2.)], [], []])
        for bad in [(math.nan, 1.), (-math.inf, 0.), (0., math.nan), (0., math.inf)]:
            assert inst.set_param("lookup", [[(0., 0.)], [(0., 0.)], [bad]]) == ofxh.Stat.ErrValue, bad
            assert inst.get_param("lookup") == INVERT_CURVES, bad


def test_new_param_returns_none_for_parametric():
    """A parametric parameter is a C++ parameter: a Python host whose new_param() returns an ofxh.Param for it gets a
    NotImplementedError (the create_instance CallbackError's cause) that says to return None."""
    from ofxhost import minimal as minimal_host

    class PythonParams(minimal_host.Instance):
        def new_param(self, desc):
            return ofxh.Param()

    with pytest.raises(ofxh.CallbackError) as e:
        ofxh.create_instance(ofxh.get_plugin(LOOKUP), "filter", PythonParams({"Source": SOURCE}))
    assert isinstance(e.value.__cause__, NotImplementedError)
    assert "returns None for a parametric parameter" in str(e.value.__cause__)


def test_ofx11_profile_has_no_parametric_params(plugin_dir):
    """Under the OFX 1.1 profile (as hostDemo --ofx11), the host offers no parametric suite: Lookup defines no
    parametric param and copies its input. (The paramDefine() gate itself is checked by suiteHandleChecks:
    kOfxStatErrUnknown on an OFX 1.1 host, kOfxStatErrUnsupported on a host that knows the type but hides the suite.)"""
    from ofxhost import minimal as minimal_host

    ofxh.shutdown()  # (the fixture's default profile; conftest.py shuts this one down)
    ofxh.init(minimal_host.Host(), [plugin_dir], use_env_path=False, profile="ofx11")
    plugin = ofxh.get_plugin(LOOKUP)
    assert plugin is not None
    assert [p.name for p in plugin.descriptor("filter").params if p.type == "parametric"] == []
    with instance(LOOKUP, {"Source": SOURCE}) as inst:
        stat, out = render(inst)
        assert stat in OK
        np.testing.assert_array_equal(out, SOURCE)


@pytest.mark.parametrize("profile", ["default", "ofx14"])
def test_init_without_parametric(plugin_dir, profile):
    """ofxh.init(parametric=False), as hostDemo without --parametric: the host offers no parametric suite (in any
    profile), so Lookup defines no parametric param and copies its input."""
    from ofxhost import minimal as minimal_host

    ofxh.shutdown()  # (the fixture's host; conftest.py shuts this one down)
    ofxh.init(minimal_host.Host(), [plugin_dir], use_env_path=False, profile=profile, parametric=False)
    plugin = ofxh.get_plugin(LOOKUP)
    assert plugin is not None
    assert [p.name for p in plugin.descriptor("filter").params if p.type == "parametric"] == []
    with instance(LOOKUP, {"Source": SOURCE}) as inst:
        stat, out = render(inst)
        assert stat in OK
        np.testing.assert_array_equal(out, SOURCE)
