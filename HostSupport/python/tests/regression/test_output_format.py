"""Regression (#519): the output clip's format (kOfxImageClipPropFormat, a Natron extension, include/ofxNatron.h) is
what the plug-in sets in its clip preferences; by default, as in Natron, the format of the first connected
non-optional input in the order of declaration, else of the first connected optional input, else the project (a
generator). HostSupport didn't read the plug-in's value back, and its default was the first connected non-optional
input in alphabetical order (a paint context's Brush, before the Source), else the project. Instance.output_format,
and the default format of ofxh's output clip."""

import pytest

ofxh = pytest.importorskip("ofxh")
from ofxh_helpers import OK  # noqa: E402
from ofxhost import constants as k  # noqa: E402

pytestmark = pytest.mark.skipif(not ofxh.build_config["OFX_EXTENSIONS_NATRON"],
                                reason="the clip format needs OFX_EXTENSIONS_NATRON")

# in the order of declaration: an optional Mask (general), the Source, a paint Brush (before the Source in
# alphabetical order), an optional Weight (general), an optional Extra; outputFormatTest 2: it sets the output
# format to -10,-20,300,200 in its clip preferences
TESTER = "net.sf.openfx.GenericTestPlugin"
CROSSFADE = "net.sf.openfx.crossFade"  # SourceFrom, SourceTo (transition)
NOISE = "net.sf.openfx.noisePlugin"  # a generator


class Host(ofxh.Host):
    def init_properties(self, props):
        props[k.kOfxImageEffectPropSupportedContexts] = (
            k.kOfxImageEffectContextGenerator, k.kOfxImageEffectContextFilter, k.kOfxImageEffectContextGeneral,
            k.kOfxImageEffectContextTransition, k.kOfxImageEffectContextPaint)


def _output_format(plugin_dir, plugin_id, context, formats, params=None, project=((400., 100.), 2.)):
    """The output format of an instance of plugin_id in context after its clip preferences, and its output clip's,
    whose connected inputs have formats ({clip name: (x1, y1, x2, y2)}), in a project of (size, PAR) (default: 400x100
    with the PAR 2; None: ofxh's default, hostDemo's 768x576 with the PAR 768/720)."""
    class Clip(ofxh.ClipInstance):
        def __init__(self, fmt):
            super().__init__()
            self.fmt = fmt

        @property
        def connected(self):
            return self.is_output or self.fmt is not None

        @property
        def format(self):
            return super().format if self.is_output else self.fmt

    class Instance(ofxh.ImageEffectInstance):
        if project is not None:
            project_size = project_extent = project[0]
            project_pixel_aspect_ratio = project[1]

        def new_clip_instance(self, desc, index):
            return Clip(None if desc.is_output else formats.get(desc.name))

    ofxh.init(Host(), [plugin_dir], use_env_path=False)
    with ofxh.create_instance(ofxh.get_plugin(plugin_id), context, Instance()) as inst:
        assert inst.create_instance_action() in OK
        for name, value in (params or {}).items():
            assert inst.set_param(name, value) in OK
        assert inst.get_clip_preferences_action() in OK
        return inst.output_format, tuple(inst.clips["Output"].format)


SOURCE, OTHER, MASK = (1, 2, 101, 52), (0, 0, 10, 10), (5, 5, 50, 50)


@pytest.mark.parametrize("plugin_id, context, formats, expected", [
    (TESTER, "filter", {"Source": SOURCE, "Extra": OTHER}, SOURCE),
    (TESTER, "paint", {"Source": SOURCE, "Brush": OTHER}, SOURCE),
    (TESTER, "general", {"Mask": MASK, "Source": SOURCE, "Extra": OTHER}, SOURCE),
    (TESTER, "general", {"Weight": OTHER, "Mask": MASK, "Extra": OTHER}, MASK),
    (CROSSFADE, "transition", {"SourceFrom": SOURCE, "SourceTo": OTHER}, SOURCE),
    (CROSSFADE, "transition", {"SourceTo": OTHER}, OTHER),
    (NOISE, "generator", {}, (0, 0, 200, 100)),
], ids=["non-optional, not optional", "declaration, not alphabetical", "non-optional after an optional",
        "only optional inputs: the first", "transition: the first", "transition: the connected one",
        "generator: the project"])
def test_default_output_format(plugin_dir, plugin_id, context, formats, expected):
    """The default output format: the first connected non-optional input's, in the order of declaration (paint: the
    Source, not the Brush after it; before #519, the Brush's, first in alphabetical order), even after an optional
    one; with only optional inputs connected, the first one's (before #519, the project); without inputs, the
    project, in pixels (400x100 canonical with the PAR 2)."""
    assert _output_format(plugin_dir, plugin_id, context, formats) == (expected, expected)


def test_generator_output_format_in_hostdemo_project(plugin_dir):
    """A generator's default output format in hostDemo's project (768x576, the PAR 768/720) is 0,0,720,576, as
    before #519: what openfx-arena's TextOFX sizes its canvas from when the plug-in sets no format."""
    expected = (0, 0, 720, 576)
    assert _output_format(plugin_dir, NOISE, "generator", {}, project=None) == (expected, expected)


def test_plugin_output_format(plugin_dir):
    """The plug-in's output format (Tester's outputFormatTest 2), not the Source's (before #519, the default)."""
    expected = (-10, -20, 300, 200)
    assert _output_format(plugin_dir, TESTER, "filter", {"Source": SOURCE}, {"outputFormatTest": 2}) == \
        (expected, expected)
