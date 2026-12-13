"""HostSupport's default clip preferences (Instance::setDefaultClipPreferences()) follow the rules of each context
(ofxImageEffectContexts.rst, OFX 1.5.1): the Output has the Source's components in the paint and retimer contexts,
and SourceFrom, SourceTo and the Output have the same components in the transition context; the clips of these
contexts have the same pixel depth. In these three contexts, HostSupport ignores the components and depths that the
plug-in requests on the mandated clips ("a plugin cannot change any of the pixel preferences of any of the clips"),
with a warning; in the filter and generator contexts, only their components ("mandated input clips cannot have their
component types remapped, nor can the output", ofxClipPreferences.rst; #568). The general context keeps its union of
the inputs (Alpha and colour give RGBA), except the masks' (#496).
The filter and generator contexts' rules are also checked in both hosts by HostSupport/examples/tests:
test_hostdemo_cli.py::test_filter_output_components and test_generator_output_components. Instances of
Support/Plugins samples (Tester, Basic, Cross Fade, Retimer, Noise), on clips that only say their components and
depths: no render. (#488)"""

import pytest

ofxh = pytest.importorskip("ofxh")
from ofxh_helpers import OK  # noqa: E402
from ofxhost import constants as k  # noqa: E402

# Source, an Alpha Brush (paint), optional Alpha masks Mask and Weight (general, before and after the Source, with an
# RGB Source and Output), an optional Extra (RGBA or Alpha); clipPreferencesRequest: it requests Alpha float on Source,
# Extra and Output, and an Output PAR of 2; defaultOutputComponents: it sets the Output components to the Support
# library's getDefaultOutputClipComponents()
TESTER = "net.sf.openfx.GenericTestPlugin"
BASIC = "net.sf.openfx.basicPlugin"  # Source and an Alpha Brush (paint), or an optional Alpha Mask (general)
# SourceFrom, SourceTo (RGBA or Alpha); clipPreferencesRequest (transition): it requests Alpha float on all the clips
CROSSFADE = "net.sf.openfx.crossFade"
RETIMER = "net.sf.openfx.retimer"  # Source (RGBA or Alpha)
# an optional Source; rgbOutput: it requests an RGB Output if the host supports RGB, in every context
NOISE = "net.sf.openfx.noisePlugin"


class Host(ofxh.Host):
    """A host with every context (the ofxh default has neither paint nor retimer), with multiple clip depths and
    PARs if multiple, and RGB among its components if rgb (the ofxh default has RGBA and Alpha)."""

    def __init__(self, multiple=False, rgb=False):
        super().__init__()
        self.multiple = multiple
        self.rgb = rgb

    def init_properties(self, props):
        props[k.kOfxImageEffectPropSupportedContexts] = (
            k.kOfxImageEffectContextGenerator, k.kOfxImageEffectContextFilter, k.kOfxImageEffectContextGeneral,
            k.kOfxImageEffectContextTransition, k.kOfxImageEffectContextPaint, k.kOfxImageEffectContextRetimer)
        props[k.kOfxImageEffectPropSupportsMultipleClipDepths] = int(self.multiple)
        props[k.kOfxImageEffectPropSupportsMultipleClipPARs] = int(self.multiple)
        if self.rgb:
            props[k.kOfxImageEffectPropSupportedComponents] = (
                k.kOfxImageComponentRGBA, k.kOfxImageComponentRGB, k.kOfxImageComponentAlpha)


def _clip_preferences(plugin_dir, plugin_id, context, inputs, request=False, logs=None, pars=None, params=None,
                      rgb=False):
    """The clip preferences of an instance of plugin_id in context, whose inputs are {clip name: (components,
    depth)} (the other inputs are disconnected): {clip name: (components, depth)} of every clip.

    request: the plug-in's clipPreferencesRequest is on, and the host and the plug-in support multiple clip depths
    and PARs (so that the plug-in may set them where the context allows it). logs: a list that gets HostSupport's
    messages of the clip preferences action. pars: a list that gets the Output PAR before and after the action.
    params: {param name: value} set before the action. rgb: the host supports RGB."""

    class Clip(ofxh.ClipInstance):
        def __init__(self, spec):
            super().__init__()
            self.spec = spec

        @property
        def connected(self):
            return self.is_output or self.spec is not None

        @property
        def unmapped_components(self):
            return self.spec[0] if self.spec else "rgba"

        @property
        def unmapped_bit_depth(self):
            return self.spec[1] if self.spec else "byte"

    class Instance(ofxh.ImageEffectInstance):
        def new_clip_instance(self, desc, index):
            return Clip(None if desc.is_output else inputs.get(desc.name))

    ofxh.init(Host(multiple=request, rgb=rgb), [plugin_dir], use_env_path=False)
    plugin = ofxh.get_plugin(plugin_id)
    assert plugin is not None and context in plugin.contexts, (plugin_id, context)
    with ofxh.create_instance(plugin, context, Instance()) as inst:
        assert inst.create_instance_action() in OK
        if request:
            assert inst.set_param("clipPreferencesRequest", True) in OK
            inst.props.set_as_plugin(k.kOfxImageEffectPropSupportsMultipleClipDepths, [1])
            inst.props.set_as_plugin(k.kOfxImageEffectPropSupportsMultipleClipPARs, [1])
        for name, value in (params or {}).items():
            assert inst.set_param(name, value) in OK
        if pars is not None:
            pars.append(inst.output_pixel_aspect_ratio)
        if logs is not None:
            ofxh.set_log_hook(lambda level, message: logs.append(message))
        try:
            assert inst.get_clip_preferences_action() in OK
        finally:
            ofxh.set_log_hook(None)
        if pars is not None:
            pars.append(inst.output_pixel_aspect_ratio)
        return {name: (clip.components, clip.pixel_depth) for name, clip in inst.clips.items()}


@pytest.mark.parametrize("source, extra, output", [("alpha", "rgba", "alpha"), ("alpha", None, "alpha"),
                                                   ("rgba", "alpha", "rgba")])
def test_paint_output_has_the_source_components(plugin_dir, source, extra, output):
    """Paint: "the component type of *Source* and *Output* will always be the same", whatever the optional inputs
    (Tester's Extra, RGBA, left an Alpha Source's Output RGBA before #488); the Brush stays Alpha; "the pixel depths
    of the *Source*, *Brush* and *Output* clips will always be the same" (the deepest: a float Brush makes them all
    float)."""
    inputs = {"Source": (source, "byte"), "Brush": ("alpha", "float")}
    if extra:
        inputs["Extra"] = (extra, "byte")
    clips = _clip_preferences(plugin_dir, TESTER, "paint", inputs)
    assert clips["Output"] == (output, "float")
    assert clips["Source"] == (source, "float") and clips["Brush"] == ("alpha", "float")


@pytest.mark.parametrize("source, output", [("alpha", "alpha"), ("rgba", "rgba")])
def test_paint_brush_does_not_change_the_output(plugin_dir, source, output):
    """Paint, Basic (Source and an Alpha Brush, no other input): the Output has the Source's components."""
    clips = _clip_preferences(plugin_dir, BASIC, "paint", {"Source": (source, "short"), "Brush": ("alpha", "short")})
    assert clips["Output"] == (output, "short") and clips["Brush"] == ("alpha", "short")


@pytest.mark.parametrize("source_from, source_to, components",
                         [("alpha", "rgba", "rgba"), ("rgba", "alpha", "rgba"), ("alpha", "alpha", "alpha"),
                          ("rgba", "rgba", "rgba"), ("alpha", None, "alpha"), (None, "rgba", "rgba")])
def test_transition_clips_have_the_same_components(plugin_dir, source_from, source_to, components):
    """Transition: "the component types of the "SourceFrom", "SourceTo" and *Output* clips will always be the same":
    the union of the connected sources' (an Alpha and an RGBA source give RGBA; before #488, the Alpha source stayed
    Alpha); "the pixel depths of the "SourceFrom", "SourceTo" and *Output* clips will always be the same" (the
    deepest connected one). A disconnected source reports no components and no depth."""
    inputs = {}
    if source_from:
        inputs["SourceFrom"] = (source_from, "byte")
    if source_to:
        inputs["SourceTo"] = (source_to, "float")
    depth = "float" if source_to else "byte"
    clips = _clip_preferences(plugin_dir, CROSSFADE, "transition", inputs)
    assert clips == {name: (components, depth) if name in inputs or name == "Output" else ("none", "none")
                     for name in ("SourceFrom", "SourceTo", "Output")}


@pytest.mark.parametrize("source", ["alpha", "rgba"])
def test_retimer_output_has_the_source_components(plugin_dir, source):
    """Retimer: "the component type of *Source* and *Output* will always be the same", and their pixel depths."""
    clips = _clip_preferences(plugin_dir, RETIMER, "retimer", {"Source": (source, "short")})
    assert clips == {"Source": (source, "short"), "Output": (source, "short")}


@pytest.mark.parametrize("source, mask, output", [("alpha", "alpha", "alpha"), ("rgba", "alpha", "rgba"),
                                                  ("alpha", None, "alpha")])
def test_general_output_is_the_union(plugin_dir, source, mask, output):
    """General ("no constraints on its input clips, nor on the pixel preferences actions"): the union of the
    connected inputs except the masks; Basic's Mask is a mask, so it stays out of the union (#496), and Basic's Source
    keeps its components: Alpha gives Alpha, RGBA gives RGBA."""
    inputs = {"Source": (source, "byte")}
    if mask:
        inputs["Mask"] = (mask, "byte")
    assert _clip_preferences(plugin_dir, BASIC, "general", inputs)["Output"] == (output, "byte")


@pytest.mark.parametrize("support", [False, True], ids=["hostsupport", "support"])
@pytest.mark.parametrize("mask", ["Mask", "Weight"])
def test_general_masks_stay_out_of_the_union(plugin_dir, mask, support):
    """General: a connected Alpha mask doesn't count in the union of the inputs' components, whatever its order
    (Tester's Mask is described and named before the Source, Weight after it): an RGB Source keeps an RGB Output,
    in HostSupport's default and in the Support library's getDefaultOutputClipComponents() (Tester's
    defaultOutputComponents); before #496, both gave RGBA. The mask still counts for the depth (float here)."""
    clips = _clip_preferences(plugin_dir, TESTER, "general", {"Source": ("rgb", "byte"), mask: ("alpha", "float")},
                              params={"defaultOutputComponents": support})
    assert clips["Output"] == ("rgb", "float")
    assert clips["Source"] == ("rgb", "float") and clips[mask] == ("alpha", "float")


@pytest.mark.parametrize("support", [False, True], ids=["hostsupport", "support"])
def test_general_masks_alone_give_alpha(plugin_dir, support):
    """General, only masks connected: an Alpha Output ("otherwise A if the effect has any inputs",
    ofxClipPreferences.rst), in both libraries (#496)."""
    clips = _clip_preferences(plugin_dir, TESTER, "general", {"Mask": ("alpha", "byte"), "Weight": ("alpha", "byte")},
                              params={"defaultOutputComponents": support})
    assert clips["Output"] == ("alpha", "byte")


def test_general_alpha_and_colour_give_rgba(plugin_dir):
    """General: an Alpha input and a colour input give an RGBA Output (Cross Fade's SourceFrom and SourceTo, which
    keep their own components in this context)."""
    clips = _clip_preferences(plugin_dir, CROSSFADE, "general",
                              {"SourceFrom": ("alpha", "byte"), "SourceTo": ("rgba", "byte")})
    assert clips == {"SourceFrom": ("alpha", "byte"), "SourceTo": ("rgba", "byte"), "Output": ("rgba", "byte")}


ALL_FIXED = "a plugin cannot change any of the pixel preferences of any of the clips"  # paint, retimer, transition
COMPONENTS_FIXED = "mandated input clips cannot have their component types remapped, nor can the output"


def _ignored(logs, context, requests, rule=ALL_FIXED):
    """The one warning of the action, which quotes the rule and names the ignored requests ("<property>_<clip>
    <value>;")."""
    warnings = [m for m in logs if "kOfxImageEffectActionGetClipPreferences in" in m]
    assert len(warnings) == 1, logs
    assert f" in {context}: \"{rule}\"" in warnings[0], warnings[0]
    for r in requests:
        assert f" {r};" in warnings[0], (r, warnings[0])
    return warnings[0]


def test_paint_ignores_the_plugin_requests(plugin_dir):
    """Paint: "a plugin cannot change any of the pixel preferences of any of the clips". Tester requests Alpha float
    on Source, Extra and Output, and an Output PAR of 2, in a host and a plug-in with multiple clip depths and PARs
    (ofxClipPreferences.rst lists "the depth of a clip's pixels", "the components of a clip's pixels" and "the pixel
    aspect ratio of a clip"): the mandated Source and Output keep the host's RGBA short and the Output its PAR, with
    one warning that names the components and the PAR ignored (the depth properties are read-only on the mandated
    clips, so their writes are refused); the optional Extra gets Alpha float ("optional input clips do not have any
    context specific restrictions on plugin set preferences")."""
    logs, pars = [], []
    clips = _clip_preferences(plugin_dir, TESTER, "paint", {"Source": ("rgba", "short"), "Brush": ("alpha", "short"),
                                                            "Extra": ("rgba", "short")}, request=True, logs=logs,
                              pars=pars)
    assert clips == {"Source": ("rgba", "short"), "Brush": ("alpha", "short"), "Extra": ("alpha", "float"),
                     "Output": ("rgba", "short")}
    assert pars[1] == pars[0] != 2.
    warning = _ignored(logs, k.kOfxImageEffectContextPaint,
                       ["OfxImageClipPropComponents_Source OfxImageComponentAlpha",
                        "OfxImageClipPropComponents_Output OfxImageComponentAlpha", "OfxImageClipPropPAR_Output 2"])
    assert "Extra" not in warning


def test_filter_ignores_the_component_requests(plugin_dir):
    """Filter: "a plugin cannot change the component type of the *Output* clip, it will always be the same as the
    *Source* clip" (ofxImageEffectContexts.rst), and "mandated input clips cannot have their component types
    remapped, nor can the output" (ofxClipPreferences.rst). Tester requests Alpha float on Source, Extra and Output,
    and an Output PAR of 2, in a host and a plug-in with multiple clip depths and PARs: the Source and the Output keep
    their RGBA, with one warning that names these two requests only; the depths and the Output PAR, which this
    context leaves to the plug-in, are applied, and the optional Extra gets Alpha float. Before #568, HostSupport
    applied the components too."""
    logs, pars = [], []
    clips = _clip_preferences(plugin_dir, TESTER, "filter", {"Source": ("rgba", "short"), "Extra": ("rgba", "short")},
                              request=True, logs=logs, pars=pars)
    assert clips == {"Source": ("rgba", "float"), "Extra": ("alpha", "float"), "Output": ("rgba", "float")}
    assert pars[1] == 2.
    warning = _ignored(logs, k.kOfxImageEffectContextFilter,
                       ["OfxImageClipPropComponents_Source OfxImageComponentAlpha",
                        "OfxImageClipPropComponents_Output OfxImageComponentAlpha"], COMPONENTS_FIXED)
    assert "Extra" not in warning and "Depth" not in warning and "PAR" not in warning


@pytest.mark.parametrize("context, source, output, warned", [("generator", None, "rgba", True),
                                                           ("generator", "alpha", "alpha", None),
                                                           ("general", None, "rgb", False)])
def test_generator_ignores_the_output_components(plugin_dir, context, source, output, warned):
    """Generator: "a plugin cannot change the component type of the *Output* clip" (ofxImageEffectContexts.rst).
    Noise's rgbOutput requests an RGB Output in a host that supports RGB, with no input connected: in the generator
    context, the Output keeps HostSupport's default, RGBA, with a warning; with Noise's optional Source connected,
    Alpha, the default is the union of the connected inputs, Alpha, which the Output keeps too; in the general context,
    which has "no constraints", it gets RGB. Before #568, the generator context gave RGB too. (warned None: not checked,
    the warning of the same ignored request is once per process.)"""
    logs = []
    inputs = {"Source": (source, "byte")} if source else {}
    clips = _clip_preferences(plugin_dir, NOISE, context, inputs, logs=logs, params={"rgbOutput": True}, rgb=True)
    assert clips["Output"][0] == output
    if warned:
        _ignored(logs, k.kOfxImageEffectContextGenerator, ["OfxImageClipPropComponents_Output OfxImageComponentRGB"],
                 COMPONENTS_FIXED)
    elif warned is False:
        assert not [m for m in logs if "kOfxImageEffectActionGetClipPreferences in" in m], logs


def test_transition_ignores_the_plugin_requests(plugin_dir):
    """Transition: "a plugin cannot change any of the pixel preferences of any of the clips". Cross Fade requests
    Alpha float on SourceFrom, SourceTo and Output: they keep the host's RGBA short, with one warning, which names
    the plug-in and its version. The warning is once per plug-in, context and set of ignored requests in the process
    (a host may run the action at each param change): the same requests again log nothing."""
    inputs = {"SourceFrom": ("rgba", "short"), "SourceTo": ("alpha", "short")}
    logs = []
    clips = _clip_preferences(plugin_dir, CROSSFADE, "transition", inputs, request=True, logs=logs)
    assert clips == {"SourceFrom": ("rgba", "short"), "SourceTo": ("rgba", "short"), "Output": ("rgba", "short")}
    warning = _ignored(logs, k.kOfxImageEffectContextTransition,
                       [f"OfxImageClipPropComponents_{c} OfxImageComponentAlpha"
                        for c in ("SourceFrom", "SourceTo", "Output")])
    assert f"{CROSSFADE} 1.0:" in warning, warning
    ofxh.shutdown()  # (one host at a time; the warnings already logged are the process's)
    logs = []
    assert _clip_preferences(plugin_dir, CROSSFADE, "transition", inputs, request=True, logs=logs) == clips
    assert not [m for m in logs if "pixel preferences" in m], logs
