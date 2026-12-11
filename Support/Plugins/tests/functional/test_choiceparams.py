"""ChoiceParams: Choice params whose UI order differs from the index, a StrChoice param, and two params of
defineChoiceParamByID().

Pattern: a Choice param's value is the option index, whatever its kOfxParamPropChoiceOrder (UI
order, OFX 1.5): green's options are appended as none, lots, some, so index 1 is "lots" (1.0)
and index 2 "some" (0.5). A StrChoice param's value is the option enum ("blue_0.5"). hostDemo
supports StrChoice; on hosts without it, the plug-in doesn't define blue_choice and the blue
scale is 1. byid_static (alpha) and byid_animated (a factor on red) are StrChoice params only on a
host that restores a saved Choice param as a StrChoice (kNatronOfxParamHostPropRestoresChoiceAsStrChoice;
byid_animated also needs kOfxParamHostPropSupportsStrChoiceAnimation), Choice params elsewhere; the
plug-in reads both by index, and their defaults leave the image unchanged. Those tests run ofxh with
host properties of their own (a Host whose init_properties() sets them), instead of ofxhost's host, but for the
--strchoice ones: ofxhost's host with hostDemo's --strchoice, which sets both properties.
"""

import numpy as np
import pytest

from ofxhost import RenderError, inprocess, minimal
from ofxhost.testing import assert_close

PLUGIN = "org.openeffects.support.choiceParamsPlugin"
FILTER = "OfxImageEffectContextFilter"

SRC = np.random.default_rng(2).random((16, 24, 4), dtype=np.float32)
RED = [0.0, 0.5, 1.0]  # red_choice index -> scale
GREEN = [0.0, 1.0, 0.5]  # green_choice index -> scale (appended out of UI order)
BLUE = {"blue_0.0": 0.0, "blue_0.5": 0.5, "blue_1.0": 1.0}


def test_describe(describe):
    """describe(): the Choice options in definition order (green's appended out of UI order), the StrChoice
    parameter with its default enum, and the option ids (kOfxParamPropChoiceEnum), which a Choice param has only
    with OFX_EXTENSIONS_NATRON. (#167)"""
    ofxh = pytest.importorskip("ofxh")
    params = {p["name"]: p for p in describe(PLUGIN)["contexts"][FILTER]["params"]}
    assert params["red_choice"]["choiceOptions"] == ["red: none", "red: some", "red: lots"]
    assert params["green_choice"]["choiceOptions"] == ["green: none", "green: lots", "green: some"]
    blue = params["blue_choice"]
    assert blue["type"] == "OfxParamTypeStrChoice" and blue["default"] == "blue_0.0"
    # the option ids: a StrChoice's enums; a Choice's ids in definition order (not UI order), the label for an
    # option without one, and None on a host without the extension (the Choice param has no such property)
    assert blue["choiceEnums"] == ["blue_0.0", "blue_0.5", "blue_1.0"]
    natron = ofxh.build_config["OFX_EXTENSIONS_NATRON"]
    assert params["red_choice"]["choiceEnums"] == (params["red_choice"]["choiceOptions"] if natron else None)
    for name, enums in BYID_ENUMS.items():
        assert params[name]["choiceEnums"] == (list(enums) if natron else None), name


def test_defaults(render):
    # every choice defaults to its first option, scale 0
    """Every choice defaults to its first option, scale 0: only alpha is kept. (#167)"""
    r = render(PLUGIN, inputs={"Source": SRC}, depth="float")
    assert_close(r.output, SRC * np.array([0, 0, 0, 1], np.float32), atol=1e-6)


@pytest.mark.parametrize("ri, gi, bi", [(1, 1, "blue_0.5"), (2, 2, "blue_1.0"), (0, 1, "blue_0.0")],
                         ids=["some-lots-half", "lots-some-one", "none-lots-zero"])
def test_choices(render, ri, gi, bi):
    """A Choice value is the option index whatever the UI order (green's options are appended out of order), and a
    StrChoice value is its enum: each choice scales its component. (#167)"""
    r = render(PLUGIN, inputs={"Source": SRC}, depth="float",
               params={"red_choice": ri, "green_choice": gi, "blue_choice": bi})
    scales = np.array([RED[ri], GREEN[gi], BLUE[bi], 1.0], np.float32)
    assert_close(r.output, SRC * scales, atol=1e-6)


def test_byte(render):
    # integer depths: the scaled value is truncated, and clamped to [0, 255]
    """At byte depth, the scaled value is truncated, and clamped to [0, 255]. (#167)"""
    src = (np.arange(16 * 24 * 3).reshape(16, 24, 3) * 7 % 256 / 255).astype(np.float32)
    r = render(PLUGIN, inputs={"Source": src}, depth="byte",
               params={"red_choice": 1, "green_choice": 1, "blue_choice": "blue_0.5"})
    expected = np.dstack([np.floor(src * 255 * np.array([0.5, 1.0, 0.5])) / 255,
                          np.ones(src.shape[:2])])
    assert_close(r.output, expected, atol=1e-6)


# the host properties of the modes of the defineChoiceParamByID() tests
STR_CHOICE = "OfxParamHostPropSupportsStrChoice"  # kOfxParamHostPropSupportsStrChoice
STR_CHOICE_ANIMATION = "OfxParamHostPropSupportsStrChoiceAnimation"  # kOfxParamHostPropSupportsStrChoiceAnimation
RESTORES = "NatronOfxParamHostPropRestoresChoiceAsStrChoice"  # kNatronOfxParamHostPropRestoresChoiceAsStrChoice
STRCHOICE, CHOICE = "OfxParamTypeStrChoice", "OfxParamTypeChoice"
# mode: (host properties, the types of byid_static and byid_animated)
MODES = {
    "no-restore": ({RESTORES: 0, STR_CHOICE_ANIMATION: 1}, (CHOICE, CHOICE)),
    "restores": ({RESTORES: 1, STR_CHOICE_ANIMATION: 0}, (STRCHOICE, CHOICE)),
    "restores-animates": ({RESTORES: 1, STR_CHOICE_ANIMATION: 1}, (STRCHOICE, STRCHOICE)),
    "no-strchoice": ({RESTORES: 1, STR_CHOICE_ANIMATION: 1, STR_CHOICE: 0}, (CHOICE, CHOICE)),
}
BYID_ENUMS = {"byid_static": ("alpha_1", "alpha_0", "alpha: half"), "byid_animated": ("red_1", "red_0.5")}
ALPHA = [1.0, 0.0, 0.5]  # byid_static index -> alpha scale
RED_FACTOR = [1.0, 0.5]  # byid_animated index -> factor on the red scale


@pytest.fixture
def host_with(bundles):
    """host_with(props): ofxh initialized with a host that sets these host properties (the in-process ofxhost host is
    shut down first, and this one after the test). Needs OFX_EXTENSIONS_NATRON (the property of the mode)."""
    ofxh = pytest.importorskip("ofxh")
    if not ofxh.build_config["OFX_EXTENSIONS_NATRON"]:
        pytest.skip("kNatronOfxParamHostPropRestoresChoiceAsStrChoice needs OFX_EXTENSIONS_NATRON")

    def init(props):
        inprocess.shutdown()

        class Host(minimal.Host):
            def init_properties(self, host_props):
                for name, value in props.items():
                    host_props[name] = value

        ofxh.init(Host(), [str(d) for d in bundles], use_env_path=False)
        return ofxh

    yield init
    if ofxh.initialized():
        ofxh.shutdown()


def _check(what, stat):
    assert stat in minimal.OK, f"{what}: {stat!r}"


class _Recorder(minimal.Instance):
    """minimal.Instance, with the plug-in's messages."""

    def __init__(self, inputs):
        super().__init__(inputs)
        self.messages = []

    def message(self, message_type, message_id, text):
        import ofxh  # (the fixture skipped the test without it)
        self.messages.append(text)
        return ofxh.Stat.OK


def _render(ofxh, params, time=0.):
    """Render SRC at time (a frame) with these parameter values; a value {time: value} sets keys."""
    plugin = ofxh.get_plugin(PLUGIN)
    with ofxh.create_instance(plugin, "filter", minimal.Instance({"Source": SRC})) as inst:
        for name, value in params.items():
            for t, v in (value.items() if isinstance(value, dict) else [(None, value)]):
                _check(f"set_param({name})", inst.set_param(name, v, time=t))
        _check("createInstance", inst.create_instance_action())
        _check("getClipPreferences", inst.get_clip_preferences_action())
        stat, rod = inst.get_region_of_definition_action(time)
        _check("getRegionOfDefinition", stat)
        window = ofxh.canonical_to_pixel(rod, (1., 1.), inst.clip("Output").aspect_ratio)
        _check("beginSequenceRender", inst.begin_sequence_render_action(time, time))
        stat, outputs = inst.render_action(time, window)
        _check("render", stat)
        _check("endSequenceRender", inst.end_sequence_render_action(time, time))
        return outputs["Colour"].pixels


@pytest.mark.parametrize("mode", MODES)
def test_byid_types(host_with, mode):
    """defineChoiceParamByID(): a StrChoice param exactly on a host with StrChoice params that restores a saved Choice
    param as a StrChoice (and, for byid_animated, eChoiceAnimationYes, animates StrChoice params); else a Choice param.
    In both types, the options are the same, the enums are the IDs (the name, else the label: "alpha: half"), the
    default is the first option, and kOfxParamPropAnimates is the plug-in's."""
    props, types = MODES[mode]
    ofxh = host_with(props)
    params = {p.name: p.props for p in ofxh.get_plugin(PLUGIN).descriptor("filter").params}
    for name, type_ in zip(("byid_static", "byid_animated"), types):
        p = params[name]
        assert p["OfxParamPropType"] == (type_,), name
        assert p["OfxParamPropChoiceEnum"] == BYID_ENUMS[name], name  # (a Choice param's: the Natron extension)
        assert len(p["OfxParamPropChoiceOption"]) == len(BYID_ENUMS[name])
        assert p["OfxParamPropDefault"] == ((BYID_ENUMS[name][0],) if type_ == STRCHOICE else (0,)), name
        assert p["OfxParamPropAnimates"] == ((1,) if name == "byid_animated" else (0,)), name
    assert params["byid_static"]["OfxParamPropChoiceOrder"] == (0, 2, 1)
    if ofxh.build_config.get("OFX_EXTENSIONS_TUTTLE", False):
        # the option hints: in kOfxParamPropChoiceLabelOption, which HostSupport's StrChoice params also have
        assert params["byid_animated"]["OfxParamPropChoiceLabelOption"] == (
            "the red of red_choice", "half the red of red_choice")
        assert params["byid_animated"]["OfxParamPropHint"] == ("",)
    assert ("blue_choice" in params) == (props.get(STR_CHOICE, 1) == 1)


@pytest.mark.parametrize("mode", MODES)
@pytest.mark.parametrize("si, ai", [(0, 0), (1, 1), (2, 0)], ids=["unchanged", "none-half", "half-unchanged"])
def test_byid_render(host_with, mode, si, ai):
    """The same index renders the same in every mode: the plug-in reads byid_static and byid_animated by index,
    whether they are Choice or StrChoice params (set by their enum then, as a host loading a project; byid_animated as
    a key where it is an animated StrChoice)."""
    props, types = MODES[mode]
    ofxh = host_with(props)
    values = {name: (BYID_ENUMS[name][i] if type_ == STRCHOICE else i)
              for name, type_, i in zip(("byid_static", "byid_animated"), types, (si, ai))}
    if types[1] == STRCHOICE:
        values["byid_animated"] = {0.: values["byid_animated"]}  # (a key)
    out = _render(ofxh, {"red_choice": 2, **values})
    blue = 0.0 if props.get(STR_CHOICE, 1) else 1.0  # (blue_choice's default, or no blue_choice)
    assert_close(out, SRC * np.array([RED[2] * RED_FACTOR[ai], GREEN[0], blue, ALPHA[si]], np.float32), atol=1e-6)


@pytest.mark.parametrize("mode", MODES)
def test_byid_keys(host_with, mode):
    """byid_animated keeps keys in every mode, held until the next key: as a Choice param, and as a StrChoice param
    on a host that animates StrChoice params (kOfxParamHostPropSupportsStrChoiceAnimation, #513), keyed by option
    ID. Keys at t = 0 and t = 2, set by the host, render the value of each key at those times and the first key's
    before it; the plug-in's own keys (byid_keys_test: keys at 0 and 2, then what it reads back through the
    parameter suite) are read back. byid_static doesn't animate: set at a time, it keeps one value, and no key, as
    before (in the restores mode, a StrChoice param on a host that doesn't animate them)."""
    props, types = MODES[mode]
    ofxh = host_with(props)
    keyed = {0.: 1, 2.: 0}  # time -> byid_animated index (red half, then unchanged)
    if types[1] == STRCHOICE:
        keyed = {t: BYID_ENUMS["byid_animated"][i] for t, i in keyed.items()}
    blue = 0.0 if props.get(STR_CHOICE, 1) else 1.0
    for t, ai in ((-1., 1), (0., 1), (1., 1), (2., 0), (3., 0)):
        out = _render(ofxh, {"red_choice": 2, "byid_animated": keyed}, time=t)
        assert_close(out, SRC * np.array([RED[2] * RED_FACTOR[ai], GREEN[0], blue, 1.0], np.float32), atol=1e-6)
    plugin = ofxh.get_plugin(PLUGIN)
    with ofxh.create_instance(plugin, "filter", _Recorder({"Source": SRC})) as inst:
        _check("createInstance", inst.create_instance_action())
        assert inst.press("byid_keys_test") in minimal.OK
        assert inst.messages == ["byid_animated: 2 keys; at -1, 0, 1, 2: 1, 1, 1, 0"]
        assert inst.param_keys("byid_animated") == [0., 2.]
        assert inst.get_param("byid_animated", 1.) == keyed[0.]
        static = BYID_ENUMS["byid_static"] if types[0] == STRCHOICE else range(3)
        _check("set_param(byid_static)", inst.set_param("byid_static", static[2], time=3.))
        assert inst.param_keys("byid_static") == [] and inst.get_param("byid_static", 0.) == static[2]


STRCHOICE_HOOK = ["--strchoice"]  # hostDemo's and ofxhost's test hook: the host restores Choice params as StrChoice


@pytest.mark.parametrize("extra_args", [[], STRCHOICE_HOOK], ids=["choice", "strchoice"])
def test_byid_strchoice_hook(describe, render, extra_args):
    """ofxhost with --strchoice (extra_args; #530): byid_static and byid_animated are StrChoice params, set by option
    ID, and Choice params without it, set by index; the same option renders the same in both. The CLI hosts' check:
    HostSupport/examples/tests/functional/test_hostdemo_cli.py's test_strchoice."""
    ofxh = pytest.importorskip("ofxh")
    if not ofxh.build_config["OFX_EXTENSIONS_NATRON"]:
        pytest.skip("--strchoice needs OFX_EXTENSIONS_NATRON")
    type_ = STRCHOICE if extra_args else CHOICE
    params = {p["name"]: p for p in describe(PLUGIN, extra_args=extra_args)["contexts"][FILTER]["params"]}
    for name, enums in BYID_ENUMS.items():
        assert params[name]["type"] == type_, name
        assert params[name]["default"] == (enums[0] if extra_args else 0), name
    si, ai = 2, 1  # (alpha half, red half)
    values = ({"byid_static": BYID_ENUMS["byid_static"][si], "byid_animated": BYID_ENUMS["byid_animated"][ai]}
              if extra_args else {"byid_static": si, "byid_animated": ai})
    r = render(PLUGIN, inputs={"Source": SRC}, depth="float", params={"red_choice": 2, **values},
               extra_args=extra_args)
    assert {n: r.report["params"][n]["value"] for n in BYID_ENUMS} == values
    assert_close(r.output, SRC * np.array([RED[2] * RED_FACTOR[ai], GREEN[0], 0.0, ALPHA[si]], np.float32),
                 atol=1e-6)


def test_strchoice_hook_refusals(describe, render):
    """ofxhost refuses --strchoice in extra_args as hostDemo refuses it: with --ofx14 (an OFX 1.4 host has no
    StrChoice params), and in an ofxh built without the Natron extension (#530)."""
    ofxh = pytest.importorskip("ofxh")
    natron = ofxh.build_config["OFX_EXTENSIONS_NATRON"]
    for extra_args in (["--ofx14", "--strchoice"], ["--strchoice"]):
        if natron and len(extra_args) == 1:
            continue  # (accepted: test_byid_strchoice_hook)
        message = ("Error: --strchoice can't be used with --ofx14 or --ofx11 (StrChoice params are OFX 1.5)" if natron
                   else "Error: --strchoice needs a hostDemo built with OFX_EXTENSIONS_NATRON")
        for call in (lambda: describe(PLUGIN, extra_args=extra_args),
                     lambda: render(PLUGIN, inputs={"Source": SRC}, extra_args=extra_args)):
            with pytest.raises(RenderError) as e:
                call()
            assert message in e.value.stderr, e.value.stderr
