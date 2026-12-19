"""Regression (#604): HostSupport took the output frame rate that a plug-in set in getClipPreferences even when the
host's kOfxImageEffectPropSetableFrameRate is 0, "in which case the plugin may not change the frame rate of the
output clip" (ofxImageEffect.h). It now keeps the default, the rate that the plug-in was given (the first connected
input's, else the instance's), with a warning (the hostDemo side, in both hosts:
HostSupport/examples/tests/functional/test_hostdemo_cli.py::test_output_frame_rate_needs_setable_frame_rate)."""

import pytest

ofxh = pytest.importorskip("ofxh")
from ofxhost import constants as k  # noqa: E402

TESTER = "net.sf.openfx.GenericTestPlugin"  # forceOutputFrameRateTest: the output frame rate it sets (0: none)


@pytest.mark.parametrize("setable, source_rate, force, expected", [
    (0, None, 50., 30.),
    (1, None, 50., 50.),
    # a connected input slower than the instance: its rate is the default the plug-in gets and keeps
    (0, 24., 0., 24.),
    (0, 25., 0., 25.),
], ids=["not-setable", "setable", "input-24", "input-25"])
def test_output_frame_rate_needs_setable_frame_rate(plugin_dir, setable, source_rate, force, expected):
    """Tester, on an instance at 30, with its Source disconnected or connected at a slower rate: a plug-in that sets
    50 in a host with kOfxImageEffectPropSetableFrameRate 0 gets the default and one warning, in a host with 1 gets
    50; a plug-in that sets nothing keeps the default, the input's rate, without a warning."""

    class Host(ofxh.Host):
        def init_properties(self, props):
            props[k.kOfxImageEffectPropSetableFrameRate] = setable

    class Source(ofxh.ClipInstance):
        connected = True
        frame_rate = source_rate
        unmapped_components = "rgba"
        unmapped_bit_depth = "float"

    class Disconnected(ofxh.ClipInstance):
        connected = False

    class Instance(ofxh.ImageEffectInstance):
        frame_rate = 30.

        def new_clip_instance(self, desc, index):
            # (HostSupport throws on connected inputs at different rates: Extra stays disconnected)
            if desc.is_output:
                return ofxh.ClipInstance()
            return Source() if desc.name == "Source" and source_rate else Disconnected()

    ofxh.init(Host(), [plugin_dir], use_env_path=False)
    logs = []
    with ofxh.create_instance(ofxh.get_plugin(TESTER), "filter", Instance()) as inst:
        assert inst.set_param("forceOutputFrameRateTest", force) in (ofxh.Stat.OK, ofxh.Stat.ReplyDefault)
        assert inst.create_instance_action() in (ofxh.Stat.OK, ofxh.Stat.ReplyDefault)
        ofxh.set_log_hook(lambda level, message: logs.append(message))
        try:
            assert inst.get_clip_preferences_action() == ofxh.Stat.OK
        finally:
            ofxh.set_log_hook(None)
        assert inst.output_frame_rate == expected
    warnings = [m for m in logs if "kOfxImageEffectPropSetableFrameRate" in m]
    assert warnings == ([f"OFX: warning: {TESTER} 1.0: kOfxImageEffectActionGetClipPreferences: the host's "
                         'kOfxImageEffectPropSetableFrameRate is 0, "the plugin may not change the frame rate of the '
                         'output clip" (ofxImageEffect.h), ignored: kOfxImageEffectPropFrameRate 50']
                        if setable == 0 and force else []), logs
