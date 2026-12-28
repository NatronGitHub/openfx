"""What ofxh's OpenCL, Metal and CUDA renders share (#370, #379, #388): a plug-in without the API renders on the CPU,
a failed GPU render is retried on the CPU only if the plug-in can render there, a stray "needed" (only OpenGL has
"needed") counts as "true" (#529), OpenGL "needed" refuses the CPU (#418; test_needed_cpu_rule and
test_needed_warning_once need no device), and the
RenderSession checks the host's support itself. Each other test runs once per API (the api fixture), with its API's
marker (opencl, metal, cuda), so that CI's -m opencl (PoCL step), -m metal (macOS job) and -m "not opencl and not
metal and not cuda" select them as they select the tests of test_opencl.py, test_metal.py and test_cuda.py: each case
needs a device of its API, and GPUGain built with it.
"""

import os
import subprocess
import sys

import numpy as np
import pytest

ofxh = pytest.importorskip("ofxh")
from ofxh_helpers import (EXPECTED, GPU_APIS, INVERT, OK, SOURCE, TESTER, WINDOW, child_cmd,  # noqa: E402
                          gpu_device, gpu_instance, instance, kCPU, render)

# the render support property whose "needed" refuses the CPU (ImageEffect::canRenderOnCPU())
NEEDED_PROPS = ("OfxImageEffectPropOpenGLRenderSupported",)
# the render support properties without "needed": "A host treats a plug-in's "needed" as "true"" (ofxGPURender.h)
STRAY_NEEDED_PROPS = ("OfxImageEffectPropCudaRenderSupported", "OfxImageEffectPropCudaStreamSupported",
                      "OfxImageEffectPropMetalRenderSupported", "OfxImageEffectPropOpenCLRenderSupported")


def _apis(*names):
    """The api fixture's parameters for these APIs, each with its marker."""
    return [pytest.param(n, marks=getattr(pytest.mark, n), id=n) for n in names]


@pytest.fixture
def api(request, plugin_dir):
    """ofxh initialized with a device of the API request.param (indirect parametrization); yields its GpuApi. Shut
    down after the test."""
    a = GPU_APIS[request.param]
    with gpu_device(a, plugin_dir):
        yield a


@pytest.mark.parametrize("api", _apis("opencl", "metal", "cuda"), indirect=True)
def test_cpu_plugin_stays_on_cpu(api):
    """Invert has no GPU render: render_mode() is "cpu", and each GPU mode is refused before anything is sent; the
    render then works on the CPU. "If a plug-in and host have both set" the API's support property to "true", "then
    the host MAY set" its Enabled property (ofxGPURender.h: kOfxImageEffectPropOpenCLEnabled,
    kOfxImageEffectPropMetalEnabled, kOfxImageEffectPropCudaEnabled): not for a plug-in that didn't. (#370, #379,
    #388)"""
    with instance(INVERT, {"Source": SOURCE}) as inst:
        assert inst.render_mode(**{api.name: True}) == "cpu"
        for mode in api.cpu_modes:
            with pytest.raises(ValueError, match=f"doesn't render with {api.label}"):
                inst.render_action(0., WINDOW, **api.kw(mode))
        assert api.result(inst) == ""  # nothing was sent with the API
        stat, out = render(inst)
        assert stat == ofxh.Stat.OK and out is not None


@pytest.mark.parametrize("cpu", ["true", "false"])
@pytest.mark.parametrize("api", _apis("opencl", "metal", "cuda"), indirect=True)
def test_cpu_retry(api, cpu):
    """GPUGain without a source returns kOfxStatGPURenderFailed with a GPU API ("the GPU kernels need a source
    image"): "retry" if the plug-in can render on the CPU ("If a call using OpenCL rendering fails, the host may
    re-attempt using CPU buffers instead", ofxGPURender.h; ofxh does the same for Metal and CUDA), "failed" if its
    kOfxImageEffectPropCPURenderSupported is "false". (#370, #379, #388)"""
    with gpu_instance(api, {}) as inst:
        inst.props[kCPU] = [cpu]
        assert inst.can_render_on_cpu() == (cpu == "true")
        assert inst.begin_sequence_render_action(0., 0., **api.kw()) in OK
        stat, _ = inst.render_action(0., WINDOW, **api.kw())
        assert stat == ofxh.Stat.GPURenderFailed
        assert api.result(inst) == ("retry" if cpu == "true" else "failed")  # (of the last action)
        assert inst.end_sequence_render_action(0., 0., **api.kw()) in OK


@pytest.mark.parametrize("api", _apis("opencl", "metal"), indirect=True)
def test_needed(api):
    """A stray "needed" on the buffers support property (kOfxImageEffectPropOpenCLRenderSupported,
    kOfxImageEffectPropMetalRenderSupported: only kOfxImageEffectPropOpenGLRenderSupported has "needed", and "A host
    treats a plug-in's "needed" as "true"", ofxGPURender.h, #529) counts as support, also when the other path (OpenCL
    Images, Metal textures) is preferred but not supported, whatever kOfxImageEffectPropCPURenderSupported says; and,
    as "true", it keeps the CPU: a failed render is retried on the CPU. (#370, #379, #376)"""
    with gpu_instance(api, {}) as inst:
        inst.props[api.support] = ["needed"]
        inst.props[api.other] = ["false"]
        assert inst.render_mode(**{api.name: True, api.prefer: True}) == f"{api.name}-buffers"
        inst.props[kCPU] = ["false"]
        assert inst.render_mode(**{api.name: True}) == f"{api.name}-buffers"
        inst.props[kCPU] = ["true"]
        assert inst.can_render_on_cpu()
        # GPUGain without a source: kOfxStatGPURenderFailed, and the CPU retry
        assert inst.begin_sequence_render_action(0., 0., **api.kw()) in OK
        stat, _ = inst.render_action(0., WINDOW, **api.kw())
        assert stat == ofxh.Stat.GPURenderFailed and api.result(inst) == "retry"
        assert inst.end_sequence_render_action(0., 0., **api.kw()) in OK
    with gpu_instance(api, {"Source": SOURCE}) as inst:
        inst.props[api.support] = ["needed"]
        stat, gpu = render(inst, **api.kw())
        assert stat == ofxh.Stat.OK and api.result(inst) == "ok"
        np.testing.assert_allclose(gpu, EXPECTED, atol=1e-6)


def test_needed_cpu_rule(plugin_dir):
    """The CPU rule of "needed" (#418): kOfxImageEffectPropOpenGLRenderSupported "needed" means that the
    plug-in "has to have OpenGL support, without which it cannot work" (ofxGPURender.h):
    can_render_on_cpu() is false, and render_mode() without a GPU "none", with the default or the host's
    kOfxImageEffectPropCPURenderSupported "true" and with the plug-in's "false"; with the plug-in's own "true"
    (PropertySet.set_as_plugin(), as its propSetString), the CPU. "true" keeps the CPU, and so does the stray "needed"
    of the other render support properties, which is "true" (#529). No device: Invert, with the properties set on
    its instance. (The warning: test_needed_warning_once.)"""
    from ofxhost import minimal as minimal_host  # (conftest.py puts ofxhost on sys.path)

    ofxh.init(minimal_host.Host(), [plugin_dir], use_env_path=False)
    with instance(INVERT, {"Source": SOURCE}) as inst:
        for prop in NEEDED_PROPS:
            inst.props[prop] = ["needed"]
            assert not inst.can_render_on_cpu(), prop
            assert inst.render_mode(opengl=False) == "none", prop
            inst.props.set_as_plugin(kCPU, ["false"])
            assert not inst.can_render_on_cpu(), prop
            inst.props.set_as_plugin(kCPU, "true")
            assert inst.can_render_on_cpu() and inst.render_mode(opengl=False) == "cpu", prop
            inst.props[kCPU] = ["true"]  # the host's write: no longer the plug-in's value
            assert not inst.can_render_on_cpu(), prop
            inst.props[prop] = ["true"]
            assert inst.can_render_on_cpu() and inst.render_mode(opengl=False) == "cpu", prop
            inst.props[prop] = ["false"]
        for prop in STRAY_NEEDED_PROPS:
            inst.props[prop] = ["needed"]
            assert inst.can_render_on_cpu() and inst.render_mode(opengl=False) == "cpu", prop
            inst.props[prop] = ["false"]


# (run by test_needed_warning_once in a Python of its own: argv[1] is the plug-in directory)
_WARNING_SCRIPT = """
import sys
from ofxhost import minimal as minimal_host
import ofxh
ofxh.init(minimal_host.Host(), [sys.argv[1]], use_env_path=False)
inst = ofxh.create_instance(ofxh.get_plugin(%r), "filter", minimal_host.Instance({}))
for prop in %r:
    inst.props[prop] = ["needed"]
    inst.props.set_as_plugin(%r, ["true"])
    assert inst.can_render_on_cpu() and inst.can_render_on_cpu()
    inst.props[prop] = ["false"]
inst.close()
ofxh.shutdown()
"""


def test_needed_warning_once(plugin_dir):
    """The exception of test_needed_cpu_rule (a "needed" plug-in whose own kOfxImageEffectPropCPURenderSupported is
    "true") warns on stderr once per plug-in (identifier and version), whatever the number of calls and properties,
    naming both properties and the outcome. In a Python process of its own: the warning is once per process, so the
    count doesn't depend on the other tests."""
    from ofxhost import minimal as minimal_host  # (conftest.py puts ofxhost on sys.path)

    env = dict(os.environ)
    examples = os.path.dirname(os.path.dirname(minimal_host.__file__))  # (the ofxhost package's directory)
    paths = [os.path.dirname(ofxh.__file__), examples, env.get("PYTHONPATH", "")]
    env["PYTHONPATH"] = os.pathsep.join(p for p in paths if p)
    script = _WARNING_SCRIPT % (INVERT, NEEDED_PROPS, kCPU)
    # (the script on stdin, not -c: a wrapper may not take an argument with newlines, lldb doesn't, #472)
    r = subprocess.run(child_cmd([sys.executable, "-", plugin_dir]), input=script, env=env, capture_output=True,
                       text=True, timeout=120, check=False)
    assert r.returncode == 0, r.stderr
    assert r.stderr.count(f"OFX: warning: {INVERT} ") == 1, r.stderr
    assert ('kOfxImageEffectPropOpenGLRenderSupported is "needed"' in r.stderr and
            'kOfxImageEffectPropCPURenderSupported to "true": CPU renders are allowed' in r.stderr), r.stderr


@pytest.mark.parametrize("api, mode", [
    pytest.param("opencl", "buffers", marks=pytest.mark.opencl, id="opencl-buffers"),
    pytest.param("metal", "buffers", marks=pytest.mark.metal, id="metal-buffers"),
    pytest.param("metal", "textures", marks=pytest.mark.metal, id="metal-textures"),
    pytest.param("cuda", True, marks=pytest.mark.cuda, id="cuda"),
], indirect=["api"])
def test_session_refuses_without_host_support(api, mode):
    """The RenderSession checks the precondition itself: with the host descriptor's support property of the path
    "false" (kOfxImageEffectPropOpenCLRenderSupported, kOfxImageEffectPropMetalRenderSupported,
    kOfxImageEffectPropMetalTextureSupported for a plug-in that supports textures: "only for a path that both host
    and plug-in declared as supported", kOfxImageEffectPropCudaRenderSupported), it refuses the path and the action
    isn't sent ("not_sent"); the render then works on the CPU. (#370, #379, #388)"""
    with gpu_instance(api, {"Source": SOURCE}) as inst:
        host_prop = api.support
        if mode == "textures":
            inst.props[api.other] = ["true"]
            inst.props[api.support] = ["false"]
            host_prop = api.other
        ofxh.host().props[host_prop] = ["false"]
        stat, out = inst.render_action(0., WINDOW, **api.kw(mode))
        assert stat == ofxh.Stat.Failed and api.result(inst) == "not_sent" and "Colour" not in out
        stat, cpu = render(inst)
        assert stat == ofxh.Stat.OK
        np.testing.assert_allclose(cpu, EXPECTED, atol=1e-6)


@pytest.mark.parametrize("bits", [None, 0x7FC00000, 0x7FC0CDCD], ids=["default", "nan", "nan-payload"])
@pytest.mark.parametrize("name", [pytest.param(n, marks=getattr(pytest.mark, n), id=n)
                                  for n in ("opencl", "metal", "cuda")])
def test_float_output_clear_bits(plugin_dir, name, bits):
    """init(gpu_float_output_clear_bits=...) (the devices' Hooks::floatOutputClearBits): a GPU render that writes
    nothing (Tester's gpuRenderWritesNothing: kOfxStatOK) reads its float output back with exactly those bits in
    every component, on each of the API's paths (OpenCL Buffers and Images, Metal buffers and textures, CUDA), so
    that the pixels a plug-in leaves unwritten show, as the CPU renders' NaN does; by default 0 (transparent black).
    A NaN's payload survives the clear."""
    api = GPU_APIS[name]
    options = {} if bits is None else {"gpu_float_output_clear_bits": bits}
    with gpu_device(api, plugin_dir, **options) as device:
        with instance(TESTER, {"Source": SOURCE}) as inst:
            assert inst.set_param("gpuRenderWritesNothing", True) in OK
            inst.props[api.support] = ["true"]
            if api.other:
                inst.props[api.other] = ["true"]
            for mode in api.cpu_modes:
                if mode == "images" and not device.get("images"):
                    continue
                stat, out = render(inst, **api.kw(mode))
                assert stat == ofxh.Stat.OK and api.result(inst) == "ok", mode
                assert out.dtype == np.float32 and out.shape == SOURCE.shape, mode
                assert set(np.ascontiguousarray(out).view(np.uint32).ravel()) == {bits or 0}, mode
