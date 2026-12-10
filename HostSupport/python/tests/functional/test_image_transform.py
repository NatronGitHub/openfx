"""ofxh.ImageData's transform and transform_edges: an input image's kFnOfxPropMatrix2D (nuke/fnOfxExtensions.h) and
kNatronOfxImageEffectPropTransformEdges (ofxNatron.h), as a plug-in reads them through the property suite (called
through ctypes, as a plug-in does), and the values ofxh refuses. Also python -m ofxhost.hostdemo --transform-edges=N,
hostDemo's test hook, which gives them to every input image whose clip sets kFnOfxImageEffectCanTransform
(openfx-misc#539), and its other Natron-extension test hook, a file input's "%x1,y1,x2,y2" format."""

import ctypes
import sys

import numpy as np
import pytest

from ofxhost.testing import suite_function

ofxh = pytest.importorskip("ofxh")
pytestmark = pytest.mark.skipif(not ofxh.build_config["OFX_EXTENSIONS_NATRON"],
                                reason="the transform edges and the clip format need OFX_EXTENSIONS_NATRON")

INVERT = "net.sf.openfx.invertPlugin"
OK = (ofxh.Stat.OK, ofxh.Stat.ReplyDefault)
MATRIX = "FnOfxPropMatrix2D"  # kFnOfxPropMatrix2D
EDGES = "NatronOfxImageEffectPropTransformEdges"  # kNatronOfxImageEffectPropTransformEdges
HOST_EDGES = "NatronOfxImageEffectHostPropSupportsTransformEdges"
CAN_TRANSFORM = "FnOfxImageEffectCanTransform"  # kFnOfxImageEffectCanTransform
IDENTITY = (1., 0., 0., 0., 1., 0., 0., 0., 1.)
SHIFT = (1., 0., 2., 0., 1., 3., 0., 0., 1.)  # (a translation by (2, 3))

# the indexes of the suite functions (OfxImageEffectSuiteV1, OfxPropertySuiteV1), and their prototypes
CLIP_GET_HANDLE, CLIP_GET_IMAGE, CLIP_RELEASE_IMAGE = 3, 5, 6
PROP_GET_INT, PROP_GET_DOUBLE_N = 11, 14
_CLIP_GET_HANDLE = ctypes.CFUNCTYPE(ctypes.c_int, ctypes.c_void_p, ctypes.c_char_p, ctypes.POINTER(ctypes.c_void_p),
                                    ctypes.c_void_p)
_CLIP_GET_IMAGE = ctypes.CFUNCTYPE(ctypes.c_int, ctypes.c_void_p, ctypes.c_double, ctypes.c_void_p,
                                   ctypes.POINTER(ctypes.c_void_p))
_CLIP_RELEASE_IMAGE = ctypes.CFUNCTYPE(ctypes.c_int, ctypes.c_void_p)
_PROP_GET_INT = ctypes.CFUNCTYPE(ctypes.c_int, ctypes.c_void_p, ctypes.c_char_p, ctypes.c_int,
                                 ctypes.POINTER(ctypes.c_int))
_PROP_GET_DOUBLE_N = ctypes.CFUNCTYPE(ctypes.c_int, ctypes.c_void_p, ctypes.c_char_p, ctypes.c_int,
                                      ctypes.POINTER(ctypes.c_double * 9))


class Clip(ofxh.ClipInstance):
    """A clip whose images get the ImageData keyword arguments of self.extra."""
    unmapped_bit_depth = "float"

    def __init__(self):
        super().__init__()
        self.extra = {}

    def get_image(self, time, view, bounds, plane="Colour"):
        if self.is_output:
            d = super().get_image(time, view, bounds, plane)
            for k, v in self.extra.items():
                setattr(d, k, v)
            return d
        return ofxh.ImageData(np.zeros((4, 4, 4), np.float32), (0, 0, 4, 4), **self.extra)


class Instance(ofxh.ImageEffectInstance):
    def new_clip_instance(self, desc, index):
        return Clip()


def _image(inst, clip):
    """A plug-in's clipGetImage of clip at time 0: (status, the image's kFnOfxPropMatrix2D or the status of its
    propGetDoubleN, its kNatronOfxImageEffectPropTransformEdges or the status of its propGetInt), or (status, None,
    None) without an image."""
    handle = ctypes.c_void_p()
    get_handle = suite_function("OfxImageEffectSuite", 1, CLIP_GET_HANDLE, _CLIP_GET_HANDLE)
    assert get_handle(inst.handle, clip.encode(), ctypes.byref(handle), None) == ofxh.Stat.OK
    image = ctypes.c_void_p()
    st = suite_function("OfxImageEffectSuite", 1, CLIP_GET_IMAGE, _CLIP_GET_IMAGE)(handle, 0., None,
                                                                                    ctypes.byref(image))
    if st != ofxh.Stat.OK:
        return st, None, None
    m, e = (ctypes.c_double * 9)(), ctypes.c_int()
    st_m = suite_function("OfxPropertySuite", 1, PROP_GET_DOUBLE_N, _PROP_GET_DOUBLE_N)(image, MATRIX.encode(), 9,
                                                                                         ctypes.byref(m))
    st_e = suite_function("OfxPropertySuite", 1, PROP_GET_INT, _PROP_GET_INT)(image, EDGES.encode(), 0,
                                                                              ctypes.byref(e))
    assert suite_function("OfxImageEffectSuite", 1, CLIP_RELEASE_IMAGE, _CLIP_RELEASE_IMAGE)(image) == ofxh.Stat.OK
    return st, tuple(m) if st_m == ofxh.Stat.OK else st_m, e.value if st_e == ofxh.Stat.OK else st_e


def test_image_transform(plugin_dir, monkeypatch):
    """An input image has kFnOfxPropMatrix2D and kNatronOfxImageEffectPropTransformEdges only when its ImageData
    gives them (else kOfxStatErrUnknown, as for any missing property), with their values, on a clip that sets
    kFnOfxImageEffectCanTransform ("the clip can return images with a transform attached", fnOfxExtensions.h; here
    set as the plug-in's clip descriptor would, Invert's doesn't). transform_edges other than 0, 1 and 2 is a
    ValueError; a transform on a clip without the flag, transform_edges without a transform, or either on the output
    image fails the fetch with the error."""
    with pytest.raises(ValueError, match="transform_edges must be None, 0, 1 or 2, not 3"):
        ofxh.ImageData(np.zeros((1, 1, 4), np.float32), (0, 0, 1, 1), transform=IDENTITY, transform_edges=3)
    d = ofxh.ImageData(np.zeros((1, 1, 4), np.float32), (0, 0, 1, 1))
    assert (d.transform, d.transform_edges) == (None, None)
    with pytest.raises(ValueError, match="not -1"):
        d.transform_edges = -1
    ofxh.init(ofxh.Host(), [plugin_dir], use_env_path=False)
    with ofxh.create_instance(ofxh.get_plugin(INVERT), "filter", Instance()) as inst:
        assert inst.create_instance_action() in OK
        assert inst.get_clip_preferences_action() == ofxh.Stat.OK
        source = inst.clip("Source")
        unknown = ofxh.Stat.ErrUnknown
        assert _image(inst, "Source") == (ofxh.Stat.OK, unknown, unknown)
        # (outside an action, a callback's error goes to sys.unraisablehook)
        errors = []
        monkeypatch.setattr(sys, "unraisablehook", lambda u: errors.append(u.exc_value))
        source.extra = {"transform": SHIFT}
        assert source.props[CAN_TRANSFORM] == (0,)
        assert _image(inst, "Source") == (ofxh.Stat.Failed, None, None)
        source.props[CAN_TRANSFORM] = 1
        source.extra = {}
        assert _image(inst, "Source") == (ofxh.Stat.OK, unknown, unknown)
        source.extra = {"transform": SHIFT}
        assert _image(inst, "Source") == (ofxh.Stat.OK, SHIFT, unknown)
        for n in (0, 1, 2):
            source.extra = {"transform": IDENTITY, "transform_edges": n}
            assert _image(inst, "Source") == (ofxh.Stat.OK, IDENTITY, n)
        source.extra = {"transform_edges": 1}
        assert _image(inst, "Source") == (ofxh.Stat.Failed, None, None)
        inst.clip("Output").extra = {"transform": IDENTITY}
        assert _image(inst, "Output") == (ofxh.Stat.Failed, None, None)
        assert [str(e).split(": get_image(): ")[-1] for e in errors] == [
            "transform: the clip doesn't set kFnOfxImageEffectCanTransform", "transform_edges needs a transform",
            "transform and transform_edges are for input images, not the output"]


@pytest.mark.parametrize("can", [False, True], ids=["source-without-flag", "source-with-flag"])
@pytest.mark.parametrize("edges", [None, "0", "2"])
def test_hostdemo_transform_edges(plugin_dir, monkeypatch, tmp_path, edges, can):
    """python -m ofxhost.hostdemo --transform-edges=N: the host's kNatronOfxImageEffectHostPropSupportsTransformEdges
    is 1, and every input image whose clip sets kFnOfxImageEffectCanTransform (here Invert's Source, given the flag
    as its descriptor would) has an identity transform and N; the images of the other inputs and of the output have
    neither. Without the option, the host property is 0, and no image has them. (Both hosts' command lines:
    HostSupport/examples/tests, test_hostdemo_cli.py's test_transform_edges.)"""
    from ofxhost import hostdemo, inprocess

    seen = []
    original = inprocess._Clip.get_image

    def get_image(self, time, view, bounds, plane="Colour"):
        if can and not self.is_output:
            self.props[CAN_TRANSFORM] = 1
        d = original(self, time, view, bounds, plane)
        seen.append((self.is_output, None if d.transform is None else tuple(d.transform), d.transform_edges))
        return d

    monkeypatch.setattr(inprocess._Clip, "get_image", get_image)
    monkeypatch.chdir(tmp_path)
    monkeypatch.setenv("OFX_PLUGIN_PATH", plugin_dir)
    args = ["--no-std-paths", "--quiet", "-p", INVERT, "--frames", "0", "-o", "out"]
    try:
        assert hostdemo.run(args + ([f"--transform-edges={edges}"] if edges else []), shutdown=False) == 0
        assert ofxh.host().props[HOST_EDGES] == (1 if edges else 0,)
    finally:
        inprocess.shutdown()
    inputs = {x for x in seen if not x[0]}
    assert inputs == {(False, IDENTITY, int(edges)) if edges and can else (False, None, None)}
    assert {x for x in seen if x[0]} == {(True, None, None)}


@pytest.mark.parametrize("spec, expected", [("file:in.pfm@3,4", (6, 8, 38, 32)),
                                            ("file:in.pfm@3,4%-10,-20,300,200", (-10, -20, 300, 200))])
def test_hostdemo_file_format(plugin_dir, monkeypatch, tmp_path, spec, expected):
    """python -m ofxhost.hostdemo -i Source=file:in.pfm%x1,y1,x2,y2: the Source clip's kOfxImageClipPropFormat, as
    HostSupport reads it for the clip preferences, is x1,y1,x2,y2 (pixels at scale 1, whatever --scale and @x1,y1);
    without it, the file's bounds at scale 1. The output's follows it (#519, regression/test_output_format.py): the
    output format is the plug-in's, else the first connected non-optional input's, else the first connected optional
    input's, else the project's.
    (Both hosts' command lines: HostSupport/examples/tests, test_hostdemo_cli.py's test_file_format.)"""
    from ofxhost import hostdemo, inprocess
    from ofxhost.pfm import encode_pfm

    seen = set()
    original = inprocess._Clip.format

    def fmt(self):
        v = original.fget(self)
        seen.add((self.name, tuple(v)))
        return v

    monkeypatch.setattr(inprocess._Clip, "format", property(fmt))
    monkeypatch.chdir(tmp_path)
    monkeypatch.setenv("OFX_PLUGIN_PATH", plugin_dir)
    (tmp_path / "in.pfm").write_bytes(encode_pfm(np.zeros((12, 16, 3), np.float32)))
    args = ["--no-std-paths", "--quiet", "-p", INVERT, "-d", "float", "--frames", "0", "--scale", "0.5", "--query",
            "-i", f"Source={spec}"]
    try:
        assert hostdemo.run(args, shutdown=False) == 0
    finally:
        inprocess.shutdown()
    assert ("Source", expected) in seen and {v for c, v in seen if c == "Source"} == {expected}
