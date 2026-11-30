"""ClipInstance.changed(prop_name): the Python host is told of the plug-in's writes of a clip instance's labels,
secretness and hint (Natron extension: Support's Clip::setLabels, setIsSecret and setHint; "clip instance (read
only)" in standard OFX), as Param.changed() tells it of a parameter's. The plug-in's calls are made through ctypes,
as a plug-in makes them (OfxImageEffectSuiteV1.clipGetHandle, OfxPropertySuiteV1.propSetString and propSetInt).
It needs OFX_EXTENSIONS_NATRON (skipped without it): in CI, build.yml's extensions-on step runs it (the
build-ci-natron tree, ctest -L python); the default CI trees have the extensions off. (#415)"""

import ctypes

import pytest

from ofxhost.testing import suite_function

ofxh = pytest.importorskip("ofxh")

INVERT = "net.sf.openfx.invertPlugin"
OK = (ofxh.Stat.OK, ofxh.Stat.ReplyDefault)

pytestmark = pytest.mark.skipif(not ofxh.build_config["OFX_EXTENSIONS_NATRON"],
                                reason="a plug-in may write a clip instance's labels with OFX_EXTENSIONS_NATRON only")

# the indexes of the suite functions
CLIP_GET_HANDLE = 3  # OfxImageEffectSuiteV1.clipGetHandle
PROP_SET_STRING = 1  # OfxPropertySuiteV1.propSetString
PROP_SET_INT = 3  # OfxPropertySuiteV1.propSetInt

_CLIP_GET_HANDLE = ctypes.CFUNCTYPE(ctypes.c_int, ctypes.c_void_p, ctypes.c_char_p, ctypes.POINTER(ctypes.c_void_p),
                                    ctypes.POINTER(ctypes.c_void_p))
_PROP_SET_STRING = ctypes.CFUNCTYPE(ctypes.c_int, ctypes.c_void_p, ctypes.c_char_p, ctypes.c_int, ctypes.c_char_p)
_PROP_SET_INT = ctypes.CFUNCTYPE(ctypes.c_int, ctypes.c_void_p, ctypes.c_char_p, ctypes.c_int, ctypes.c_int)


class Clip(ofxh.ClipInstance):
    """Logs changed(): the clip, the property and its value when the host is told."""

    def __init__(self, log):
        super().__init__()
        self.log = log

    def changed(self, prop_name):
        self.log.append((self.name, prop_name, self.props[prop_name]))


class Instance(ofxh.ImageEffectInstance):
    def __init__(self):
        super().__init__()
        self.log = []

    def new_clip_instance(self, desc, index):
        return Clip(self.log)


def _clip_props(inst, clip):
    """The property set handle of a clip, from clipGetHandle, as a plug-in gets it."""
    handle, props = ctypes.c_void_p(), ctypes.c_void_p()
    get_handle = suite_function("OfxImageEffectSuite", 1, CLIP_GET_HANDLE, _CLIP_GET_HANDLE)
    assert get_handle(inst.handle, clip.encode(), ctypes.byref(handle), ctypes.byref(props)) == ofxh.Stat.OK
    return props


def test_clip_changed(plugin_dir, monkeypatch):
    """Each write of the plug-in calls changed() once with the property's name, after the value is stored, in the
    order of Support's Clip::setLabels() (the label first, #414), then setIsSecret() and setHint(). The host's own
    write (props[name] = ...) calls it too (ofxhClip.h, ClipInstance::setLabel()). A plain ClipInstance has a
    default changed(), which does nothing (no AttributeError reported with sys.unraisablehook)."""
    ofxh.init(ofxh.Host(), [plugin_dir], use_env_path=False)
    obj = Instance()
    with ofxh.create_instance(ofxh.get_plugin(INVERT), "filter", obj) as inst:
        assert inst.create_instance_action() in OK
        assert obj.log == []  # (the instance's creation writes none of them)
        props = _clip_props(inst, "Source")
        set_string = suite_function("OfxPropertySuite", 1, PROP_SET_STRING, _PROP_SET_STRING)
        set_int = suite_function("OfxPropertySuite", 1, PROP_SET_INT, _PROP_SET_INT)
        assert set_string(props, b"OfxPropLabel", 0, b"Src") == ofxh.Stat.OK
        assert set_string(props, b"OfxPropShortLabel", 0, b"S") == ofxh.Stat.OK
        assert set_string(props, b"OfxPropLongLabel", 0, b"The source") == ofxh.Stat.OK
        assert set_int(props, b"OfxParamPropSecret", 0, 1) == ofxh.Stat.OK
        assert set_string(props, b"OfxParamPropHint", 0, b"the image to invert") == ofxh.Stat.OK
        assert obj.log == [("Source", "OfxPropLabel", ("Src",)),
                           ("Source", "OfxPropShortLabel", ("S",)),
                           ("Source", "OfxPropLongLabel", ("The source",)),
                           ("Source", "OfxParamPropSecret", (1,)),
                           ("Source", "OfxParamPropHint", ("the image to invert",))]
        del obj.log[:]
        inst.clip("Output").props["OfxPropLabel"] = "Out"
        assert obj.log == [("Output", "OfxPropLabel", ("Out",))]
    # the default changed()
    reported = []
    monkeypatch.setattr("sys.unraisablehook", lambda u: reported.append(u.exc_value))
    ofxh.shutdown()
    ofxh.init(ofxh.Host(), [plugin_dir], use_env_path=False)
    with ofxh.create_instance(ofxh.get_plugin(INVERT), "filter", ofxh.ImageEffectInstance()) as inst:
        assert inst.create_instance_action() in OK
        props = _clip_props(inst, "Source")
        set_string = suite_function("OfxPropertySuite", 1, PROP_SET_STRING, _PROP_SET_STRING)
        assert set_string(props, b"OfxPropLabel", 0, b"Src") == ofxh.Stat.OK
        assert inst.clip("Source").props["OfxPropLabel"] == ("Src",)
    assert reported == []
