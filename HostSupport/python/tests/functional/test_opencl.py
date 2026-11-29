"""ofxh's OpenCL renders (ofxh.init(opencl=True), builds with OFX_HOSTSUPPORT_OPENCL), with GPUGain built
with its OpenCL kernels (OFX_SUPPORTS_OPENCLRENDER) and an OpenCL device (#370, #371), and the devices that aren't
GPUs refused (init(opencl_accept_software=False), #409).

The tests are marked opencl: CI runs them (-m opencl, OFXH_REQUIRE=1) in the Linux job's PoCL step, which
has a device and GPUGain's kernels, and deselects them in the other runs. The tests that OpenCL shares with Metal
and CUDA (a CPU plug-in, the CPU retry, "needed", the session's own check) are in test_gpu_apis.py.
"""

import numpy as np
import pytest

ofxh = pytest.importorskip("ofxh")
from ofxh_helpers import EXPECTED, GPU_APIS, GPUGAIN, OK, SOURCE, gpu_device, gpu_instance, instance, render  # noqa: E402
from ofxhost.testing import _skip_or_fail  # noqa: E402

pytestmark = pytest.mark.opencl

OPENCL = GPU_APIS["opencl"]  # its support is Buffers (kOfxImageEffectPropOpenCLRenderSupported), other Images


@pytest.fixture
def device(plugin_dir):
    """ofxh initialized with an OpenCL device; yields opencl_device(). Shut down after the test."""
    with gpu_device(OPENCL, plugin_dir) as d:
        yield d


def test_devices_and_host_properties(device):
    """opencl_devices() lists the device of init(opencl=True), and the host descriptor says what it can do: "a
    host indicates it supports OpenCL acceleration by setting kOfxImageEffectPropOpenCLSupported (Images) and/or
    kOfxImageEffectPropOpenCLRenderSupported (Buffers) on it's descriptor" (ofxGPURender.h). (#370)"""
    assert any(d["platform"] == device["platform"] and d["device"] == device["device"] for d in ofxh.opencl_devices())
    props = ofxh.host().props
    assert props[OPENCL.support][0] == "true"
    assert props[OPENCL.other][0] == ("true" if device["images"] else "false")


@pytest.mark.parametrize("dtype", ["uint8", "uint16", "float32"])
@pytest.mark.parametrize("mode, comps", [("buffers", 4), ("buffers", 3), ("buffers", 1), ("images", 4)],
                         ids=["buffers-rgba", "buffers-rgb", "buffers-alpha", "images-rgba"])
def test_gpugain_formats_match_cpu(device, mode, comps, dtype):
    """GPUGain at each depth, RGBA, RGB and Alpha: OpenCL Buffers give the CPU render's pixels (the same
    rounding, halves up). OpenCL Images (RGBA clips only: the session's images are CL_RGBA) give them exactly at
    float depth (no conversion), and to a step of the integer depths: read_imagef and write_imagef normalize the
    integer channels, and write_imagef's conversion may round halves to even, or approximate, with an error of at
    most 0.6 of a step (OpenCL 1.1 section 8.3.1.2). With both Buffers and Images, render_mode() gives Buffers
    unless prefer_images (the host's choice). (#370, #371)"""
    if mode == "images" and not device["images"]:
        _skip_or_fail("the OpenCL device has no image support")
    m = {"uint8": 255, "uint16": 65535, "float32": 1}[dtype]
    src = np.random.default_rng(2).random((16, 24, comps), dtype=np.float32) * 1.25
    src = src if m == 1 else np.round(np.clip(src, 0, 1) * m).astype(dtype)
    with gpu_instance(OPENCL, {"Source": src}) as inst:
        assert inst.set_param("scaleA", 0.75) in OK
        assert inst.render_mode(opencl=True) == "opencl-buffers"  # (Buffers when both: the host's choice)
        if mode == "images":
            assert inst.render_mode(opencl=True, prefer_images=True) == "opencl-images"
        stat, cpu = render(inst)
        assert stat == ofxh.Stat.OK and cpu.dtype == np.dtype(dtype) and cpu.shape == src.shape
        gains = np.array([0.75] if comps == 1 else [0.5, 0.5, 0.5, 0.75][:comps], np.float32)
        expected = src * gains if m == 1 else np.floor(np.clip(src * gains, 0, m) + 0.5)
        np.testing.assert_array_equal(cpu, expected.astype(dtype))
        stat, gpu = render(inst, opencl=mode)
        assert stat == ofxh.Stat.OK and inst.opencl_result == "ok" and inst.opencl_error == ""
        if mode == "buffers" or m == 1:
            np.testing.assert_array_equal(gpu, cpu)
        else:
            np.testing.assert_allclose(gpu.astype(np.float64), cpu.astype(np.float64), rtol=0, atol=1)


# --- the devices that aren't GPUs refused (init(opencl_accept_software=False)) -------------------------------------


def test_non_gpu_devices_refused(device, plugin_dir):
    """opencl_accept_software=False (CL::Hooks::acceptSoftware, a GUI host's choice of GPU rendering): each listed
    device that isn't a GPU ("gpu" False, e.g. PoCL's CPU device), chosen by opencl_device, gives no device
    (opencl_device() says it was refused) and the host's OpenCL properties stay "false"; a GPU gives its device.
    opencl_devices() still lists them all. The option needs opencl=True. (#409)"""
    import minimal_host  # (HostSupport/examples/python, which conftest.py puts on sys.path)

    devices = ofxh.opencl_devices()
    ofxh.shutdown()  # (the fixture's host: each init() below makes its own)
    for d in devices:
        try:
            ofxh.init(minimal_host.Host(), [plugin_dir], use_env_path=False, opencl=True,
                      opencl_device=(d["platform"], d["device"]), opencl_accept_software=False)
            made = ofxh.opencl_device()
            if d["gpu"]:
                assert "error" not in made and made["gpu"] and made["name"] == d["name"], made
            else:
                assert "is not a GPU, refused" in made["error"], made
                assert ofxh.host().props[OPENCL.support][0] == "false"
                assert ofxh.host().props[OPENCL.other][0] == "false"
            assert len(ofxh.opencl_devices()) == len(devices)
        finally:
            ofxh.shutdown()
    with pytest.raises(ValueError, match="opencl_accept_software needs opencl=True"):
        ofxh.init(minimal_host.Host(), [plugin_dir], use_env_path=False, opencl_accept_software=False)
    assert not ofxh.initialized()


def test_non_gpu_devices_refused_renders_on_the_cpu(device, plugin_dir):
    """opencl_accept_software=False with the default device, with GPUGain unchanged: with a GPU device, its device
    renders GPUGain with OpenCL Buffers as the CPU does; without one (CI's PoCL), there is no device
    (opencl_device() says why), the host doesn't say it supports OpenCL, so GPUGain renders on its CPU path, rgb *
    0.5: nothing a plug-in with a CPU path has to handle (one without, kOfxImageEffectPropCPURenderSupported
    "false", fails Describe with kOfxStatErrMissingHostFeature). opencl_accept_software's default (True) takes the
    first GPU, else the first device, as before. (#409)"""
    import minimal_host  # (HostSupport/examples/python, which conftest.py puts on sys.path)

    gpus = [d for d in ofxh.opencl_devices() if d["gpu"]]
    assert device["gpu"] == bool(gpus)  # (the default: the first GPU, else the first device)
    ofxh.shutdown()
    try:
        ofxh.init(minimal_host.Host(), [plugin_dir], use_env_path=False, opencl=True, opencl_accept_software=False)
        made = ofxh.opencl_device()
        if gpus:
            assert "error" not in made and made["gpu"], made
            with gpu_instance(OPENCL, {"Source": SOURCE}) as inst:
                assert inst.render_mode(opencl=True) == "opencl-buffers"
                stat, out = render(inst, opencl="buffers")
                assert stat == ofxh.Stat.OK and inst.opencl_result == "ok"
                np.testing.assert_allclose(out, EXPECTED, atol=1e-6)
        else:
            assert "no GPU device" in made["error"], made
            assert ofxh.host().props[OPENCL.support][0] == "false"
            with instance(GPUGAIN, {"Source": SOURCE}) as inst:
                assert inst.render_mode(opencl=True) == "cpu"
                stat, out = render(inst)
                assert stat == ofxh.Stat.OK
                np.testing.assert_allclose(out, EXPECTED, atol=1e-6)
    finally:
        ofxh.shutdown()
