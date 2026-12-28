"""ofxh's OpenGL renders (ofxh.init(opengl=True), builds with OFX_HOSTSUPPORT_OPENGL): an action with
opengl=True is refused unless the instance renders with OpenGL. kOfxImageEffectPropOpenGLEnabled
means something only "When a plug-in and host have established they can both use OpenGL renders"
(ofxGPURender.h): a plug-in that says "false" would render on the CPU into an output that the
host then overwrites with its cleared texture.

A build without OFX_HOSTSUPPORT_OPENGL (the default, as extended.yml's pip-installed ofxh) skips the
OpenGL tests, and test_not_built checks its API. OFXH_REQUIRE_OPENGL=1 (build.yml, whose builds all have
OpenGL) makes a build without it fail; OFXH_REQUIRE=1 makes a missing context or renderer fail."""

import os
import sys

import numpy as np
import pytest

ofxh = pytest.importorskip("ofxh")
from ofxhost import minimal as minimal_host  # noqa: E402
from ofxh_helpers import TESTER, skip_or_fail  # noqa: E402

INVERT = "net.sf.openfx.invertPlugin"  # kOfxImageEffectPropOpenGLRenderSupported "false"


BUILT = bool(ofxh.build_config.get("OFX_HOSTSUPPORT_OPENGL"))


def _need_built():
    if not BUILT:
        skip_or_fail("ofxh was built without OFX_HOSTSUPPORT_OPENGL (test_not_built covers it)", "OFXH_REQUIRE_OPENGL")


@pytest.mark.skipif(BUILT, reason="ofxh was built with OFX_HOSTSUPPORT_OPENGL")
def test_not_built(plugin_dir):
    """A build without OFX_HOSTSUPPORT_OPENGL: no renderer, no context and no opengl option. (#390)"""
    assert ofxh.opengl_renderers() == [] and ofxh.opengl_context() is None
    with pytest.raises(ValueError, match="without OFX_HOSTSUPPORT_OPENGL"):
        ofxh.init(minimal_host.Host(), [plugin_dir], use_env_path=False, opengl=True)


def test_opengl_refused_for_a_cpu_plugin(plugin_dir):
    """Invert (kOfxImageEffectPropOpenGLRenderSupported "false") in a host with an OpenGL context: render_mode() is
    "cpu", and the render actions with opengl=True are refused before anything is sent
    (kOfxImageEffectPropOpenGLEnabled means something only "When a plug-in and host have established they can both
    use OpenGL renders", ofxGPURender.h); the render without OpenGL works. (#367)"""
    _need_built()
    ofxh.init(minimal_host.Host(), [plugin_dir], use_env_path=False, opengl=True)
    gl = ofxh.opengl_context()
    if not gl or "error" in gl:
        skip_or_fail(f"no OpenGL context: {(gl or {}).get('error')}")
    assert ofxh.host().props["OfxImageEffectPropOpenGLRenderSupported"][0] == "true"
    source = np.zeros((8, 8, 4), np.float32)
    inst = ofxh.create_instance(ofxh.get_plugin(INVERT), "filter", minimal_host.Instance({"Source": source}))
    OK = (ofxh.Stat.OK, ofxh.Stat.ReplyDefault)
    assert inst.create_instance_action() in OK
    assert inst.get_clip_preferences_action() in OK
    assert inst.render_mode() == "cpu" and inst.render_mode(False) == "cpu"
    for action, args in ((inst.begin_sequence_render_action, (0., 0.)), (inst.render_action, (0., (0, 0, 8, 8))),
                         (inst.end_sequence_render_action, (0., 0.))):
        with pytest.raises(ValueError, match="doesn't render with OpenGL"):
            action(*args, opengl=True)
    assert inst.opengl_result == ""  # nothing was sent with OpenGL
    stat, outputs = inst.render_action(0., (0, 0, 8, 8))
    assert stat == ofxh.Stat.OK and "Colour" in outputs  # without OpenGL: rendered


# --- renderer selection (ofxh.opengl_renderers(), init(opengl_backends=..., opengl_renderer=...)) --

GPUGAIN = "com.OpenFXSample.GPUGain"  # kOfxImageEffectPropOpenGLRenderSupported "true", with a CPU path
OK = (ofxh.Stat.OK, ofxh.Stat.ReplyDefault)
# the backends of these tests: OFXH_OPENGL_BACKENDS (comma-separated names, e.g. "glx" under Xvfb in
# CI), else the platform's default ones
BACKENDS = [b for b in os.environ.get("OFXH_OPENGL_BACKENDS", "").split(",") if b] or None


def _renderers():
    """The renderers of BACKENDS; skips if ofxh has no OpenGL (OFXH_REQUIRE_OPENGL=1: fails) or there is no
    renderer (OFXH_REQUIRE=1: fails)."""
    _need_built()
    renderers = ofxh.opengl_renderers(BACKENDS)
    if not renderers:
        skip_or_fail(f"no OpenGL renderer (backends: {BACKENDS or 'the default ones'})")
    return renderers


def _gpugain(opengl):
    """GPUGain's output (scale 0.5) for a float checker, rendered with OpenGL or on the CPU."""
    source = np.zeros((48, 64, 4), np.float32)
    source[::2, ::2] = (1., 0.5, 0.25, 1.)
    plugin = ofxh.get_plugin(GPUGAIN)
    if plugin is None:
        skip_or_fail(f"{GPUGAIN} is not built (example-GPUGain-support)")
    inst = ofxh.create_instance(plugin, "filter", minimal_host.Instance({"Source": source}))
    with inst:
        assert inst.create_instance_action() in OK
        assert inst.set_param("scale", 0.5) in OK
        assert inst.get_clip_preferences_action() in OK
        window = (0, 0, 64, 48)
        if opengl:
            assert inst.render_mode() == "opengl"
        assert inst.begin_sequence_render_action(0., 0., opengl=opengl) in OK
        stat, outputs = inst.render_action(0., window, opengl=opengl)
        assert stat == ofxh.Stat.OK, (stat, inst.opengl_error)
        if opengl:
            assert inst.opengl_result == "ok", inst.opengl_error
        assert inst.end_sequence_render_action(0., 0., opengl=opengl) in OK
        return np.array(outputs["Colour"].pixels)


def test_renderers_listed():
    """opengl_renderers() gives at least the default renderer, with its id and strings. (#369)"""
    for r in _renderers():
        assert set(r) >= {"backend", "id", "renderer", "vendor", "version", "glsl", "video_memory", "software",
                          "max_texture_size"}
        assert isinstance(r["id"], int) and r["renderer"] and r["max_texture_size"] > 0 and r["video_memory"] >= 0
        # EGL's only source is GL_NVX_gpu_memory_info, not asked of a software rasterizer (Context::initialize())
        if r["software"] and r["backend"].startswith("egl"):
            assert r["video_memory"] == 0, r


def test_each_renderer_renders_gpugain(plugin_dir):
    """A context on each listed renderer, chosen by its id, renders GPUGain with OpenGL as the CPU does. (#369)"""
    for r in _renderers():
        ofxh.init(minimal_host.Host(), [plugin_dir], use_env_path=False, opengl=True,
                  opengl_backends=[r["backend"]], opengl_renderer=r["id"])
        try:
            gl = ofxh.opengl_context()
            assert gl and "error" not in gl, gl
            assert (gl["backend"], gl["id"], gl["renderer"]) == (r["backend"], r["id"], r["renderer"])
            assert ofxh.host().props["OfxImageEffectPropOpenGLRenderSupported"][0] == "true"
            np.testing.assert_allclose(_gpugain(True), _gpugain(False), atol=1e-3,
                                       err_msg=f"{r['backend']}:{r['id']} {r['renderer']}")
        finally:
            ofxh.shutdown()


def test_bad_renderer_refused(plugin_dir):
    """An unknown renderer id is refused cleanly: a ValueError that says why, and no host is left
    initialized; so is an unknown backend, or a choice without opengl=True; backends that aren't a list
    of names are a TypeError. (#369)"""
    renderers = _renderers()
    backend = renderers[0]["backend"]
    # a listed backend with an unknown id, and a backend with no renderer here (wgl outside Windows,
    # e.g.) with its default id
    unlisted = [b for b in ("wgl", "cgl", "glx", "egl-surfaceless", "egl-device")
                if b not in {r["backend"] for r in renderers}][0]
    for backends, renderer in (([backend], 1 << 30), ([unlisted], -1)):
        try:
            with pytest.raises(ValueError, match=r"no OpenGL context on the chosen backends or renderer") as e:
                ofxh.init(minimal_host.Host(), [plugin_dir], use_env_path=False, opengl=True,
                          opengl_backends=backends, opengl_renderer=renderer)
            assert e.value.opengl_error, (backends, renderer)
            assert not ofxh.initialized()
        finally:
            ofxh.shutdown()
    with pytest.raises(ValueError, match="unknown OpenGL backend"):
        ofxh.init(minimal_host.Host(), [plugin_dir], use_env_path=False, opengl=True, opengl_backends=["vulkan"])
    with pytest.raises(ValueError, match="need opengl=True"):
        ofxh.init(minimal_host.Host(), [plugin_dir], use_env_path=False, opengl_renderer=0)
    with pytest.raises(ValueError, match="unknown OpenGL backend"):
        ofxh.opengl_renderers(["vulkan"])
    with pytest.raises(TypeError, match="not a str"):
        ofxh.opengl_renderers(backend)  # (a name, not a list of names)
    with pytest.raises(TypeError, match="must be a str"):
        ofxh.opengl_renderers([0])


# --- the default backend order, and software renderers refused (init(opengl_accept_software=False)) ---------


def test_renderers_in_default_order():
    """opengl_renderers() lists the default backends in their order: on Linux and BSD the EGL devices, then
    surfaceless EGL, then GLX (under Wayland, without DISPLAY, the context comes from EGL: GLX needs an X
    server); the default context is on the first listed backend, and on EGL devices a hardware one if any (CI
    lists Mesa's llvmpipe only; with an NVIDIA device and llvmpipe, NVIDIA's), whose "id" is the listed one.
    (Natron#1984)"""
    _need_built()
    order = {"darwin": ["cgl"], "win32": ["wgl"]}.get(sys.platform, ["egl-device", "egl-surfaceless", "glx"])
    renderers = ofxh.opengl_renderers()
    backends = [r["backend"] for r in renderers]
    assert all(b in order for b in backends), backends
    assert backends == sorted(backends, key=order.index), backends
    if not renderers:
        skip_or_fail("no OpenGL renderer on the default backends")
    # the default context: on the first listed backend, a hardware renderer of it if it lists one (the default
    # EGL device: the first hardware one, e.g. NVIDIA's before Mesa's llvmpipe)
    first = [r for r in renderers if r["backend"] == backends[0]]
    try:
        ofxh.init(minimal_host.Host(), opengl=True, use_env_path=False)
        gl = ofxh.opengl_context()
        assert "error" not in gl and gl["backend"] == backends[0], gl
        if backends[0] == "egl-device":
            assert gl["software"] == all(r["software"] for r in first), (gl, first)
        # the renderer the default chose, by its listed id (EGL devices and CGL resolve it; WGL may say -1)
        if backends[0] in ("egl-device", "cgl"):
            assert gl["id"] >= 0, gl
        if backends[0] != "wgl":
            assert gl["id"] in [r["id"] for r in first], (gl, first)
    finally:
        ofxh.shutdown()


def test_software_refused(plugin_dir):
    """opengl_accept_software=False (GL::Hooks::acceptSoftware, a GUI host's choice of GPU rendering): a software
    renderer ("software" in opengl_renderers(), e.g. llvmpipe), chosen by its id, is a ValueError that says so; a
    hardware one gives its context. The option needs opengl=True. (Natron#1984)"""
    for r in _renderers():
        try:
            if r["software"]:
                with pytest.raises(ValueError, match="software renderer") as e:
                    ofxh.init(minimal_host.Host(), [plugin_dir], use_env_path=False, opengl=True,
                              opengl_backends=[r["backend"]], opengl_renderer=r["id"], opengl_accept_software=False)
                assert "software renderer" in e.value.opengl_error and not ofxh.initialized()
            else:
                ofxh.init(minimal_host.Host(), [plugin_dir], use_env_path=False, opengl=True,
                          opengl_backends=[r["backend"]], opengl_renderer=r["id"], opengl_accept_software=False)
                gl = ofxh.opengl_context()
                assert gl and "error" not in gl and not gl["software"], gl
        finally:
            ofxh.shutdown()
    with pytest.raises(ValueError, match="need opengl=True"):
        ofxh.init(minimal_host.Host(), [plugin_dir], use_env_path=False, opengl_accept_software=False)


def test_software_refused_renders_on_the_cpu(plugin_dir):
    """opengl_accept_software=False on the default backends, with GPUGain unchanged: with a hardware renderer, its
    context renders GPUGain with OpenGL as the CPU does; without one (CI's llvmpipe), there is no context
    (opengl_context() says the software renderers were refused), the host doesn't say it supports OpenGL
    (kOfxImageEffectPropOpenGLRenderSupported "false"), so GPUGain renders on its CPU path, rgb * 0.5: nothing a
    plug-in with a CPU path has to handle (one without fails Describe with kOfxStatErrMissingHostFeature). With
    the default (True), there is a context, on a software renderer if there is no hardware one, as before.
    (Natron#1984)"""
    _need_built()
    renderers = ofxh.opengl_renderers()  # (the default backends, as init() below)
    if not renderers:
        skip_or_fail("no OpenGL renderer on the default backends")
    hardware = [r for r in renderers if not r["software"]]
    source = np.zeros((48, 64, 4), np.float32)
    source[::2, ::2] = (1., 0.5, 0.25, 1.)
    expected = source * np.array([0.5, 0.5, 0.5, 1.], np.float32)  # GPUGain's scale is on r, g and b
    try:
        ofxh.init(minimal_host.Host(), [plugin_dir], use_env_path=False, opengl=True, opengl_accept_software=False)
        gl = ofxh.opengl_context()
        if hardware:
            assert "error" not in gl and not gl["software"], gl
            np.testing.assert_allclose(_gpugain(True), expected, atol=1e-3)
        else:
            assert "software renderer" in gl["error"], gl
            assert ofxh.host().props["OfxImageEffectPropOpenGLRenderSupported"][0] == "false"
            plugin = ofxh.get_plugin(GPUGAIN)
            if plugin is None:
                skip_or_fail(f"{GPUGAIN} is not built (example-GPUGain-support)")
            inst = ofxh.create_instance(plugin, "filter", minimal_host.Instance({"Source": source}))
            with inst:
                assert inst.create_instance_action() in OK and inst.get_clip_preferences_action() in OK
                assert inst.render_mode() == "cpu"
        np.testing.assert_allclose(_gpugain(False), expected, atol=1e-3)
    finally:
        ofxh.shutdown()
    try:
        ofxh.init(minimal_host.Host(), [plugin_dir], use_env_path=False, opengl=True)
        gl = ofxh.opengl_context()
        assert "error" not in gl, gl  # (a software renderer if there is no hardware one)
        assert hardware or gl["software"], gl
    finally:
        ofxh.shutdown()


@pytest.mark.parametrize("bits", [None, 0x7FC00000, 0x7FC0CDCD], ids=["default", "nan", "nan-payload"])
def test_float_output_clear_bits(plugin_dir, bits):
    """init(gpu_float_output_clear_bits=...) (the OpenGL context's Hooks::floatOutputClearBits): an OpenGL render
    that writes nothing (Tester's gpuRenderWritesNothing, with OpenGL render on: kOfxStatOK) reads its float output
    back with exactly those bits in every component, so that the pixels a plug-in leaves unwritten show; by default
    0 (transparent black). (The other APIs: test_gpu_apis.py.)"""
    _need_built()
    options = {} if bits is None else {"gpu_float_output_clear_bits": bits}
    if BACKENDS:
        options["opengl_backends"] = BACKENDS
    ofxh.init(minimal_host.Host(), [plugin_dir], use_env_path=False, opengl=True, **options)
    try:
        gl = ofxh.opengl_context()
        if not gl or "error" in gl:
            skip_or_fail(f"no OpenGL context: {(gl or {}).get('error')}")
        plugin = ofxh.get_plugin(TESTER)
        if plugin is None:
            skip_or_fail(f"{TESTER} is not built")
        source = np.zeros((24, 32, 4), np.float32)
        inst = ofxh.create_instance(plugin, "filter", minimal_host.Instance({"Source": source}))
        with inst:
            assert inst.create_instance_action() in OK
            assert inst.set_param("gpuRenderWritesNothing", True) in OK
            # (what Tester's gpuRenderTest sets: set_param sends no instance changed action)
            inst.props["OfxImageEffectPropOpenGLRenderSupported"] = ["true"]
            assert inst.get_clip_preferences_action() in OK
            assert inst.render_mode() == "opengl"
            assert inst.begin_sequence_render_action(0., 0., opengl=True) in OK
            stat, outputs = inst.render_action(0., (0, 0, 32, 24), opengl=True)
            assert stat == ofxh.Stat.OK and inst.opengl_result == "ok", (stat, inst.opengl_error)
            assert inst.end_sequence_render_action(0., 0., opengl=True) in OK
            out = np.array(outputs["Colour"].pixels)
            assert out.dtype == np.float32 and out.shape == source.shape
            assert set(np.ascontiguousarray(out).view(np.uint32).ravel()) == {bits or 0}
    finally:
        ofxh.shutdown()
