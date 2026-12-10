"""The OFX 1.4 and 1.1 host profiles (ofxh.init(profile="ofx14") and "ofx11", as hostDemo --ofx14 and --ofx11), the
one host per process, PropertySet.__delitem__ on the host descriptor, default_output_depth, keep_loaded and a host
without normalised defaults (ofxh.init(normalised_defaults=False)). (The host's supported lists and a generator's
output PAR are regression tests: regression/test_host_descriptor.py, regression/test_output_par.py.)"""

import json
import os
import re

import pytest

ofxh = pytest.importorskip("ofxh")
from ofxh_helpers import REPO_ROOT, hostdemo_describe  # noqa: E402
from ofxhost import constants as k  # noqa: E402

CHOICES = "org.openeffects.support.choiceParamsPlugin"
BASIC = "net.sf.openfx.basicPlugin"
NOISE = "net.sf.openfx.noisePlugin"
HOST_POINTER = "sf.openfx.net.OfxHostSupportHostPointer"  # kOfxHostSupportHostPointer (ofxhHost.h)


def _hostdemo_lists(version="14"):
    """kOFX<version>HostProps and kOFX<version>Suites of hostDemo (hostDemoHostDescriptor.cpp), resolved with
    ofxhost.constants: ofxh's OFX 1.4 (1.1) profile must be the same."""
    src = (REPO_ROOT / "HostSupport" / "examples" / "hostDemoHostDescriptor.cpp").read_text()
    props_src = re.search(rf"kOFX{version}HostProps\[\] = \{{(.*?)\}};", src, re.S).group(1)
    props = set()
    for name in re.findall(r"\b(k\w+)\b", re.sub(r"//[^\n]*", "", props_src)):
        props.add(HOST_POINTER if name == "kOfxHostSupportHostPointer" else getattr(k, name))
    suites_src = re.search(rf"kOFX{version}Suites\[\] = \{{(.*?)\}};", src, re.S).group(1)
    suites = {(getattr(k, n), int(v)) for n, v in re.findall(r"\{\s*(k\w+),\s*(\d+)\s*\}", suites_src)}
    assert len(props) > 20 and len(suites) > 8
    return props, suites


def _suites():
    """Every suite name of include/ (the k...Suite constants), with versions 1 to 3."""
    names = {v for n, v in vars(k).items() if n.startswith("kOfx") and n.endswith("Suite") and isinstance(v, str)}
    return [(n, v) for n in sorted(names) for v in (1, 2, 3)]


def _host_state(plugin_dir, profile):
    ofxh.init(ofxh.Host(), [plugin_dir], use_env_path=False, profile=profile)
    try:
        assert ofxh.profile() == profile
        names = set(ofxh.host().props.names())
        suites = {s: ofxh.fetch_suite(*s) != 0 for s in _suites()}
        return names, suites
    finally:
        ofxh.shutdown()


def test_ofx14_profile_is_hostdemos(plugin_dir):
    """ofxh's OFX 1.4 profile has exactly hostDemo --ofx14's host properties and suites (kOFX14HostProps and
    kOFX14Suites, parsed from hostDemoHostDescriptor.cpp), among those of the default profile: no StrChoice support
    property, no DrawSuite; the C++ and Python hosts must offer plug-ins the same OFX 1.4 host. (#207)"""
    props14, suites14 = _hostdemo_lists()
    names, suites = _host_state(plugin_dir, "default")
    names14, s14 = _host_state(plugin_dir, "ofx14")
    assert ofxh.profile() is None  # (not initialized)
    # only the OFX 1.4 host properties remain (and those the default host has)
    assert names14 == names & props14
    assert k.kOfxParamHostPropSupportsStrChoice in names and k.kOfxParamHostPropSupportsStrChoice not in names14
    assert k.kOfxImageEffectPropSupportedContexts in names14
    # only the OFX 1.4 suites
    for s, ok in s14.items():
        assert ok == (suites[s] and s in suites14), s
    # (the DrawSuite, for one, is there with the extensions that build it, and hidden in OFX 1.4)
    assert not s14[(k.kOfxDrawSuite, 1)]
    assert s14[(k.kOfxParameterSuite, 1)] and s14[(k.kOfxMessageSuite, 2)]


def test_ofx11_profile_is_hostdemos(plugin_dir):
    """ofxh's OFX 1.1 profile has exactly hostDemo --ofx11's host properties and suites (kOFX11HostProps and
    kOFX11Suites), among those of the default profile, and VEGAS Pro 12's values: API version 1.1, no tiles, no
    multi-resolution, no overlays, no custom interacts, one clip PAR, byte and float depths. (The renders:
    HostSupport/examples/tests/functional/test_ofx11.py.)"""
    props11, suites11 = _hostdemo_lists("11")
    names, suites = _host_state(plugin_dir, "default")
    names11, s11 = _host_state(plugin_dir, "ofx11")
    assert names11 == names & props11
    for s, ok in s11.items():
        assert ok == (suites[s] and s in suites11), s
    assert not s11[(k.kOfxInteractSuite, 1)] and s11[(k.kOfxMessageSuite, 2)]
    ofxh.init(ofxh.Host(), [plugin_dir], use_env_path=False, profile="ofx11")
    try:
        props = ofxh.host().props
        assert props[k.kOfxPropAPIVersion] == (1, 1)
        assert props[k.kOfxImageEffectPropSupportsTiles] == (0,)
        assert props[k.kOfxImageEffectPropSupportsMultiResolution] == (0,)
        assert props[k.kOfxImageEffectPropSupportsOverlays] == (0,)
        assert props[k.kOfxParamHostPropSupportsCustomInteract] == (0,)
        assert props[k.kOfxImageEffectPropSupportsMultipleClipPARs] == (0,)
        assert props[k.kOfxImageEffectPropSupportedPixelDepths] == (k.kOfxBitDepthByte, k.kOfxBitDepthFloat)
    finally:
        ofxh.shutdown()


def test_ofx14_describe_equals_hostdemo(plugin_dir, hostdemo, tmp_path):
    """The ChoiceParams sample doesn't define its StrChoice parameter in an OFX 1.4 host (paramDefine
    fails), as in hostDemo --ofx14. (#207)"""
    ofxh.init(ofxh.Host(), [plugin_dir], use_env_path=False, profile="ofx14")
    d = ofxh.describe(ofxh.get_plugin(CHOICES))
    params = [p["name"] for p in d["contexts"]["OfxImageEffectContextFilter"]["params"]]
    assert "blue_choice" not in params and "red_choice" in params

    def normalized(d):
        d = json.loads(json.dumps(d))
        d["plugin"]["filePath"] = os.path.realpath(d["plugin"]["filePath"])
        return d

    assert normalized(d) == normalized(hostdemo_describe(hostdemo, plugin_dir, CHOICES, tmp_path, "--ofx14"))
    ofxh.shutdown()
    ofxh.init(ofxh.Host(), [plugin_dir], use_env_path=False)
    d = ofxh.describe(ofxh.get_plugin(CHOICES))
    assert "blue_choice" in [p["name"] for p in d["contexts"]["OfxImageEffectContextFilter"]["params"]]


@pytest.mark.parametrize("profile", ["default", "ofx14", "ofx11"])
def test_choice_enums(plugin_dir, profile):
    """kOfxParamPropChoiceEnum on a Choice param is a Natron extension: OFX 1.5 defines it for StrChoice params only
    ("Set a enumeration string in a StrChoice (string-valued choice) parameter", ofxParam.h). The ChoiceParams
    sample's Choice params have it, on their descriptors and instances, in the default profile of a build with the
    extension, and nowhere else: not in the "ofx14" and "ofx11" profiles, as an OFX 1.4 or 1.1 host (hostDemo
    --ofx14 and --ofx11, whose describe is the same: test_ofx14_describe_equals_hostdemo). Its StrChoice param, in
    the default profile only, has its enums. (#511)"""
    enums = bool(ofxh.build_config["OFX_EXTENSIONS_NATRON"]) and profile == "default"
    ofxh.init(ofxh.Host(), [plugin_dir], use_env_path=False, profile=profile)
    try:
        plugin = ofxh.get_plugin(CHOICES)
        d = plugin.descriptor("filter")
        assert d.param("red_choice").choice_enums == (("red: none", "red: some", "red: lots") if enums else None)
        choices = [p for p in d.params if p.type == "choice"]
        assert len(choices) == 4 and all((p.choice_enums is not None) == enums for p in choices)
        assert all((k.kOfxParamPropChoiceEnum in p.props) == enums for p in choices)
        strchoices = [p for p in d.params if p.type == "strchoice"]
        assert ("blue_choice" in {p.name for p in strchoices}) == (profile == "default")
        assert all(p.choice_enums for p in strchoices)
        inst = ofxh.create_instance(plugin, "filter", ofxh.ImageEffectInstance())
        with inst:
            for p in choices:
                assert (k.kOfxParamPropChoiceEnum in inst.param_props(p.name)) == enums, p.name
    finally:
        ofxh.shutdown()


@pytest.mark.parametrize("profile", ["default", "ofx14", "ofx11"])
def test_clip_format(plugin_dir, profile):
    """kOfxImageClipPropFormat is a Natron extension (ofxNatron.h; OFX 1.5 has no clip format): the clips have it in
    the default profile of a build with the extension, and not in the "ofx14" and "ofx11" profiles, as an OFX 1.4 or
    1.1 host (hostDemo --ofx14 and --ofx11); the clip preferences action succeeds in each. (#518)"""
    natron = bool(ofxh.build_config["OFX_EXTENSIONS_NATRON"])
    ofxh.init(ofxh.Host(), [plugin_dir], use_env_path=False, profile=profile)
    try:
        inst = ofxh.create_instance(ofxh.get_plugin(BASIC), "filter", ofxh.ImageEffectInstance())
        with inst:
            for name in ("Source", "Output"):
                props = inst.clip(name).props
                assert (k.kOfxImageClipPropFormat in props) == (natron and profile == "default"), name
            assert inst.create_instance_action() in (ofxh.Stat.OK, ofxh.Stat.ReplyDefault)
            assert inst.get_clip_preferences_action() == ofxh.Stat.OK
    finally:
        ofxh.shutdown()


def test_one_host_per_process(plugin_dir):
    """init() refuses an unknown profile (ValueError, no host left), and a second host while one is initialized
    (RuntimeError "one host per process", the first host and its profile stay); after shutdown() another host may
    have another profile. (#207)"""
    with pytest.raises(ValueError, match="profile"):
        ofxh.init(ofxh.Host(), [plugin_dir], use_env_path=False, profile="ofx15")
    assert not ofxh.initialized()
    ofxh.init(ofxh.Host(), [plugin_dir], use_env_path=False)
    with pytest.raises(RuntimeError, match="one host per process"):
        ofxh.init(ofxh.Host(), [plugin_dir], use_env_path=False, profile="ofx14")
    assert ofxh.profile() == "default"
    ofxh.shutdown()
    # another host, another profile
    ofxh.init(ofxh.Host(), [plugin_dir], use_env_path=False, profile="ofx14")
    assert ofxh.profile() == "ofx14" and ofxh.get_plugin(BASIC) is not None


def test_delete_host_property(plugin_dir):
    """del on the host descriptor's properties in init_properties() (as an OFX 1.4 host without StrChoice: ChoiceParams
    then doesn't define blue_choice): an unknown property is a KeyError, the host pointer (which HostSupport needs) a
    ValueError; the instance's and clip's properties refuse del (TypeError: only the host's). (#207)"""
    class Host(ofxh.Host):
        def init_properties(self, props):
            # (as an OFX 1.4 host: the ChoiceParams sample then has no StrChoice parameter)
            del props[k.kOfxParamHostPropSupportsStrChoice]
            with pytest.raises(KeyError):
                del props["NoSuchProperty"]
            with pytest.raises(ValueError, match="needs"):
                del props[HOST_POINTER]

    ofxh.init(Host(), [plugin_dir], use_env_path=False)
    props = ofxh.host().props
    assert k.kOfxParamHostPropSupportsStrChoice not in props and k.kOfxImageEffectPropSupportsTiles in props
    d = ofxh.describe(ofxh.get_plugin(CHOICES))["contexts"]["OfxImageEffectContextFilter"]
    assert "blue_choice" not in [p["name"] for p in d["params"]]
    inst = ofxh.create_instance(ofxh.get_plugin(BASIC), "filter", ofxh.ImageEffectInstance())
    with inst:
        with pytest.raises(TypeError, match="only the host"):
            del inst.props[k.kOfxImageEffectPropContext]
        with pytest.raises(TypeError, match="only the host"):
            del inst.clip("Source").props[k.kOfxImageClipPropOptional]


def _noise_without_input(plugin_dir, depth):
    """Noise in the general context, its optional Source disconnected, in an instance whose default_output_depth is
    depth."""

    class Clip(ofxh.ClipInstance):
        connected = False

    class Instance(ofxh.ImageEffectInstance):
        default_output_depth = depth

        def new_clip_instance(self, desc, index):
            return ofxh.ClipInstance() if desc.is_output else Clip()

    ofxh.init(ofxh.Host(), [plugin_dir], use_env_path=False)
    return ofxh.create_instance(ofxh.get_plugin(NOISE), "general", Instance())


@pytest.mark.parametrize("depth, expected", [(None, "float"), ("byte", "byte"), ("OfxBitDepthShort", "short")],
                         ids=["default", "byte", "ofx-name"])
def test_default_output_depth(plugin_dir, depth, expected):
    """Without a connected input, the output gets default_output_depth (None: HostSupport's float; a short name or
    an OFX name), as hostDemo's -d depth. (#207)"""
    with _noise_without_input(plugin_dir, depth) as inst:
        assert inst.create_instance_action() in (ofxh.Stat.OK, ofxh.Stat.ReplyDefault)
        assert inst.get_clip_preferences_action() == ofxh.Stat.OK
        assert inst.clip("Output").pixel_depth == expected


def test_default_output_depth_invalid(plugin_dir):
    """A default_output_depth that isn't a depth ("double") makes the create instance action fail (before the clip
    preferences): a CallbackError whose cause is a ValueError naming default_output_depth. (#207)"""
    with _noise_without_input(plugin_dir, "double") as inst:
        with pytest.raises(ofxh.CallbackError) as e:
            inst.create_instance_action()
        assert isinstance(e.value.__cause__, ValueError) and "default_output_depth" in str(e.value.__cause__)


def test_keep_loaded(plugin_dir):
    """ofxh.init(keep_loaded=True): Host::keepPluginsLoadedAfterScan() (hostDemo's
    OFX_HOSTDEMO_KEEP_LOADED=1); ofxh.keep_loaded() says which mode the host is in. (The actions it
    sends are checked against hostDemo's in HostSupport/examples/tests/functional/test_hostdemo_cli.py.)
    (#212)"""
    assert ofxh.keep_loaded() is None  # (not initialized)
    for keep in (True, False):
        ofxh.init(ofxh.Host(), [plugin_dir], use_env_path=False, keep_loaded=keep)
        try:
            assert ofxh.keep_loaded() is keep
            assert ofxh.describe(ofxh.get_plugin(BASIC))["ok"]  # (its first use)
        finally:
            ofxh.shutdown()
        assert ofxh.keep_loaded() is None


def test_normalised_defaults(plugin_dir):
    """ofxh.init(normalised_defaults=False), as hostDemo --no-normalised-defaults: the double param
    descriptors have no kOfxParamPropDefaultCoordinateSystem, so the Tester's widgetPos (normalised
    0.5, 0.5) has none. (The values it gives are checked against hostDemo's in
    HostSupport/examples/tests/functional/test_hostdemo_cli.py.) (#330)"""
    tester = "net.sf.openfx.GenericTestPlugin"
    for normalised, system in ((True, k.kOfxParamCoordinatesNormalised), (False, "")):
        ofxh.init(ofxh.Host(), [plugin_dir], use_env_path=False, normalised_defaults=normalised)
        try:
            p = ofxh.get_plugin(tester).descriptor("filter").param("widgetPos")
            assert p.default_coordinate_system == system
            assert (k.kOfxParamPropDefaultCoordinateSystem in p.props) is normalised
        finally:
            ofxh.shutdown()
