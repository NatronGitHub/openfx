"""Regressions of the host descriptor (#213): the host's supported depths, components and contexts were empty
(openfx-misc#222), and setting a variable-size host property to fewer values left the others."""

import pytest

ofxh = pytest.importorskip("ofxh")
from ofxh_helpers import host_descriptor  # noqa: E402
from ofxhost import constants as k  # noqa: E402


@pytest.mark.parametrize("profile", ["default", "ofx14"])
def test_host_supported_depths_components_contexts(plugin_dir, profile):
    """The host lists the depths, components and contexts it supports (openfx-misc#222: HostSupport
    left them empty; fixed in #213), in both profiles (they are OFX 1.4 host properties): the depths of PyImage
    (byte, short, half and float), hostDemo's components and contexts, and hostDemo's depths plus
    half. hostDemo's lists are in HostSupport/examples/tests/host_descriptor.json, which
    HostSupport/examples/tests/functional/test_hostdemo_host_descriptor.py checks hostDemo's source against (#449).
    (ofxhost's in-process host, which has no half, is checked in HostSupport/examples/python/tests:
    test_isolate.py::test_inprocess_host_lists_hostdemos_depths.)"""
    ofxh.init(ofxh.Host(), [plugin_dir], use_env_path=False, profile=profile)
    props = ofxh.host().props
    depths = props[k.kOfxImageEffectPropSupportedPixelDepths]
    assert depths == (k.kOfxBitDepthByte, k.kOfxBitDepthShort, k.kOfxBitDepthHalf, k.kOfxBitDepthFloat)
    lists = host_descriptor()
    # (hostDemo's depths, with half where PyImage puts it, before float)
    assert tuple(d for d in depths if d != k.kOfxBitDepthHalf) == lists.pop(k.kOfxImageEffectPropSupportedPixelDepths)
    for prop, values in lists.items():
        assert props[prop] == values, prop
    assert [ofxh.short_name("depth", d) for d in depths] == ["byte", "short", "half", "float"]


def test_set_variable_size_host_property(plugin_dir):
    """props[name] = values gives a variable-size property exactly these values (fewer drop the
    others), e.g. a host whose images have no half (ofxhost.inprocess). Before #213, fewer values than the property
    had left the others."""

    class Host(ofxh.Host):
        def init_properties(self, props):
            props[k.kOfxImageEffectPropSupportedPixelDepths] = (k.kOfxBitDepthByte, k.kOfxBitDepthFloat)

    ofxh.init(Host(), [plugin_dir], use_env_path=False, profile="ofx14")
    assert ofxh.host().props[k.kOfxImageEffectPropSupportedPixelDepths] == (k.kOfxBitDepthByte, k.kOfxBitDepthFloat)
