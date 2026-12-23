"""The OFX 1.4 and 1.1 host profiles (ofxh.init(profile="ofx14") and "ofx11", as hostDemo --ofx14 and --ofx11), the
one host per process, PropertySet.__delitem__ on the host descriptor, default_output_depth, keep_loaded and a host
without normalised defaults (ofxh.init(normalised_defaults=False)). (The host's supported lists and a generator's
output PAR are regression tests: regression/test_host_descriptor.py, regression/test_output_par.py.)"""

import json
import os

import pytest

ofxh = pytest.importorskip("ofxh")
from ofxh_helpers import hostdemo_describe  # noqa: E402
from ofxhost import constants as k  # noqa: E402

CHOICES = "org.openeffects.support.choiceParamsPlugin"
BASIC = "net.sf.openfx.basicPlugin"
NOISE = "net.sf.openfx.noisePlugin"
TESTER = "net.sf.openfx.GenericTestPlugin"
HOST_POINTER = "sf.openfx.net.OfxHostSupportHostPointer"  # kOfxHostSupportHostPointer (ofxhHost.h)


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


# The host properties that the default profile sets and that OFX 1.4 doesn't define: those of OFX 1.5.1
# (OFX_Release_1.5.1, not in OFX_Release_1_4_TAG): ofxParam.h's StrChoice support ("\since Version 1.5"),
# ofxGPURender.h's CPU, OpenCL, CUDA and Metal render support ("@version added in version 1.5.1", "CUDA rendering
# was added in version 1.5") and ofxColour.h's colour management (a new header in 1.5)
OFX15_HOST_PROPS = {
    k.kOfxParamHostPropSupportsStrChoice, k.kOfxParamHostPropSupportsStrChoiceAnimation,
    k.kOfxImageEffectPropCPURenderSupported, k.kOfxImageEffectPropOpenCLRenderSupported,
    k.kOfxImageEffectPropOpenCLSupported, k.kOfxImageEffectPropCudaRenderSupported,
    k.kOfxImageEffectPropCudaStreamSupported, k.kOfxImageEffectPropMetalRenderSupported,
    k.kOfxImageEffectPropColourManagementStyle, k.kOfxImageEffectPropColourManagementAvailableConfigs,
}
# ... and those whose names start with "Ofx" but aren't in OFX 1.5.1 either: Metal texture support (upstream main,
# after 1.5.1), the keyboard modifiers (proposed for OFX 1.6: "@version added in version 1.6", ofxInteract.h) and
# the cursors (a Natron extension: "extension: natron", ofxInteract.h). The other extensions' names don't start
# with "Ofx" (Natron's, Nuke's, HostSupport's).
LATER_OFX_HOST_PROPS = {
    k.kOfxImageEffectPropMetalTextureSupported, k.kOfxInteractHostPropSupportsKeyModifiers,
    k.kOfxInteractHostPropSupportedCursors,
}
# The suites of OFX 1.5: the DrawSuite ("@version Added in OpenFX 1.5", ofxDrawSuite.h) and the OpenCL program
# suite (ofxGPURender.h of OFX_Release_1.5.1, not of 1.4)
OFX15_SUITES = {(k.kOfxDrawSuite, 1), (k.kOfxOpenCLProgramSuite, 1)}
# The host descriptor properties of OFX 1.4 that OFX 1.1 doesn't have: in OFX_Release_1_4_TAG and not in
# OFX_Release_1_1_TAG, and kOfxImageEffectInstancePropSequentialRender, which OFX 1.1 defines on the plug-in
# descriptor and instance only, and OFX 1.2 also on the host descriptor ("and host descriptor (read only)")
OFX12_14_HOST_PROPS = {
    k.kOfxPropVersion, k.kOfxPropVersionLabel, k.kOfxPropHostOSHandle, k.kOfxImageEffectInstancePropSequentialRender,
    k.kOfxParamHostPropSupportsParametricAnimation, k.kOfxImageEffectPropOpenGLRenderSupported,
    k.kOfxImageEffectPropRenderQualityDraft, k.kOfxImageEffectHostPropNativeOrigin,
}


def test_ofx14_profile(plugin_dir):
    """ofxh's OFX 1.4 profile (the tables of HostSupport/src/ofxhHostProfiles.h, which hostDemo --ofx14 uses too:
    #562) keeps some of the default profile's host properties and suites, and none of the OFX 1.5 ones: no StrChoice,
    CPU, OpenCL, CUDA or Metal render support or colour management property, no later or extension property (but
    HostSupport's host pointer, which it needs), no DrawSuite or OpenCL program suite. (#207)"""
    names, suites = _host_state(plugin_dir, "default")
    names14, s14 = _host_state(plugin_dir, "ofx14")
    assert ofxh.profile() is None  # (not initialized)
    assert names14 < names
    # (what the check below removes; HostSupport sets the cursors only with OFX_EXTENSIONS_NATRON)
    later = LATER_OFX_HOST_PROPS
    if not ofxh.build_config["OFX_EXTENSIONS_NATRON"]:
        later = later - {k.kOfxInteractHostPropSupportedCursors}
    assert OFX15_HOST_PROPS | later <= names
    assert not (OFX15_HOST_PROPS | LATER_OFX_HOST_PROPS) & names14
    assert {p for p in names14 if not p.startswith("Ofx")} == {HOST_POINTER}
    assert {k.kOfxImageEffectPropSupportedContexts} | OFX12_14_HOST_PROPS <= names14
    # only some of the default profile's suites: the OFX 1.4 ones. ofxh offers no DrawSuite (its host has no draw
    # hooks) and the OpenCL program suite only with init(opencl=True), so with the extensions off both profiles
    # have the same suites; with OFX_EXTENSIONS_VEGAS, OFX 1.4 hides the Vegas ones.
    assert {s for s, ok in s14.items() if ok} <= {s for s, ok in suites.items() if ok}
    assert not {s for s in OFX15_SUITES if s14[s]}
    if ofxh.build_config["OFX_EXTENSIONS_VEGAS"]:
        vegas = ("OfxVegasProgressSuite", 1)  # kOfxVegasProgressSuite (ofxSonyVegas.h)
        assert suites[vegas] and not s14[vegas]
    assert {(k.kOfxParameterSuite, 1), (k.kOfxMessageSuite, 2), (k.kOfxInteractSuite, 1)} <= {
        s for s, ok in s14.items() if ok}


def test_ofx11_profile(plugin_dir):
    """ofxh's OFX 1.1 profile (ofxhHostProfiles.h, as hostDemo --ofx11) has the OFX 1.4 profile's host properties
    but the eight that OFX 1.2 to 1.4 added to the host descriptor, the OFX 1.4 profile's suites but the interact
    suite, and VEGAS Pro 12's values: API version 1.1, no tiles, no multi-resolution, no overlays, no custom
    interacts, one clip PAR, byte and float depths. (The renders: HostSupport/examples/tests/functional/test_ofx11.py.)
    """
    names14, s14 = _host_state(plugin_dir, "ofx14")
    names11, s11 = _host_state(plugin_dir, "ofx11")
    assert names14 - names11 == OFX12_14_HOST_PROPS and names11 < names14
    assert {k.kOfxImageEffectPropSupportedContexts, HOST_POINTER} <= names11
    assert {s for s, ok in s11.items() if ok} < {s for s, ok in s14.items() if ok}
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


def _normalized(d):
    """A describe JSON, with the plug-in's real path (hostDemo's and ofxh's paths may differ by a symlink)."""
    d = json.loads(json.dumps(d))
    d["plugin"]["filePath"] = os.path.realpath(d["plugin"]["filePath"])
    return d


@pytest.mark.parametrize("profile", ["default", "ofx14", "ofx11"])
@pytest.mark.parametrize("plugin", [CHOICES, BASIC, TESTER], ids=["choices", "basic", "tester"])
def test_describe_equals_hostdemo(plugin_dir, hostdemo, tmp_path, profile, plugin):
    """ofxh describes a plug-in as hostDemo does in each profile (hostDemo --ofx14, --ofx11): both hosts offer
    plug-ins the same host, from the same tables (ofxhHostProfiles.h, #562). In an OFX 1.4 or 1.1 host the
    ChoiceParams sample doesn't define its StrChoice parameter (paramDefine fails). (#207)"""
    extra = [] if profile == "default" else [f"--{profile}"]
    ofxh.init(ofxh.Host(), [plugin_dir], use_env_path=False, profile=profile)
    try:
        d = ofxh.describe(ofxh.get_plugin(plugin))
    finally:
        ofxh.shutdown()
    assert _normalized(d) == _normalized(hostdemo_describe(hostdemo, plugin_dir, plugin, tmp_path, *extra))
    if plugin == CHOICES:
        params = [p["name"] for p in d["contexts"]["OfxImageEffectContextFilter"]["params"]]
        assert "red_choice" in params and ("blue_choice" in params) == (profile == "default")


@pytest.mark.parametrize("profile", ["default", "ofx14", "ofx11"])
def test_choice_enums(plugin_dir, profile):
    """kOfxParamPropChoiceEnum on a Choice param is a Natron extension: OFX 1.5 defines it for StrChoice params only
    ("Set a enumeration string in a StrChoice (string-valued choice) parameter", ofxParam.h). The ChoiceParams
    sample's Choice params have it, on their descriptors and instances, in the default profile of a build with the
    extension, and nowhere else: not in the "ofx14" and "ofx11" profiles, as an OFX 1.4 or 1.1 host (hostDemo
    --ofx14 and --ofx11, whose describe is the same: test_describe_equals_hostdemo). Its StrChoice param, in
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


@pytest.mark.parametrize("profile", ["default", "ofx14", "ofx11"])
def test_identity_plane(plugin_dir, profile):
    """is_identity_action()'s default plane: the colour plane where the host offers the image-plane extension's plane
    suite V2 (the default profile of a build with the Nuke extension), else none (no
    kOfxImageEffectPropIdentityPlane, and the plane stays ""), as an OFX 1.4 host and hostDemo --ofx14 and --ofx11.
    Basic at its defaults is an identity on Source, also without a plane. (#599)"""
    nuke = bool(ofxh.build_config["OFX_EXTENSIONS_NUKE"])
    ofxh.init(ofxh.Host(), [plugin_dir], use_env_path=False, profile=profile)
    try:
        inst = ofxh.create_instance(ofxh.get_plugin(BASIC), "filter", ofxh.ImageEffectInstance())
        with inst:
            assert inst.create_instance_action() in (ofxh.Stat.OK, ofxh.Stat.ReplyDefault)
            stat, r = inst.is_identity_action(0.0, (0, 0, 64, 48))
            assert stat == ofxh.Stat.OK and r["clip"] == "Source"
            if nuke:
                assert r["plane"] == ("Colour" if profile == "default" else "")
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


@pytest.mark.parametrize("depth, supported, expected", [
    (None, (k.kOfxBitDepthByte, k.kOfxBitDepthHalf), "half"),
    ("byte", (k.kOfxBitDepthHalf, k.kOfxBitDepthFloat), "half"),
    ("short", (k.kOfxBitDepthByte, k.kOfxBitDepthHalf), "half"),
    (None, (k.kOfxBitDepthHalf, k.kOfxBitDepthShort), "half"),
], ids=["float", "byte", "short", "float-half-short"])
def test_default_output_depth_fallback(plugin_dir, depth, supported, expected):
    """A default depth that the plug-in doesn't support maps to the nearest one it supports, as Support's
    getDefaultBitdepth() does (Support/tests/functional/SupportLibraryTest.cpp, testDefaultBitdepth): float
    to half before short and byte (it gave byte here), byte to half before float, short to half before byte. Only
    the depths that the host supports too are candidates: ofxh's host has half, so a plug-in with half and short
    gets half (hostDemo's host has no half: suiteHandleChecks' hostDepths regression gives short there)."""
    with _noise_without_input(plugin_dir, depth) as inst:
        inst.props[k.kOfxImageEffectPropSupportedPixelDepths] = supported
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
