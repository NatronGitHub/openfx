"""A minimal OFX host in Python, on the HostSupport bindings (the ofxh module).

It renders one frame of one plug-in, in the filter context, on one input image. Use it as a
template: subclass ofxh.Host, ofxh.ImageEffectInstance and ofxh.ClipInstance, and override the
callbacks your host needs. The others keep hostDemo's defaults (a 768x576 project with the PAL
pixel aspect ratio 768/720, 25 frames at 25 fps, one view), which a real host overrides with its
project's: here, the project is the input image, with square pixels.

    ofxhost-minimal <plugin dir> <plugin id> in.npy out.npy        (the console script of the ofxhost wheel)
    PYTHONPATH=<build>/HostSupport/python:HostSupport/examples/python python -m ofxhost.minimal ...   (the same)

This file imports only ofxh and NumPy, not the rest of ofxhost: copy it to start a host.

Images are NumPy arrays (height, width, components), bottom-up (row 0 is the bottom row, as in
OFX images), with 4 (RGBA), 3 (RGB) or 1 (Alpha) components, of dtype uint8, uint16, float16 or
float32 (the clip depth). The input is at pixels (0, 0); the output covers the render window.
"""

import sys
import threading

import numpy as np

import ofxh

DEPTHS = {"uint8": "byte", "uint16": "short", "float16": "half", "float32": "float"}
COMPONENTS = {4: "rgba", 3: "rgb", 1: "alpha"}
# the stack of the thread that runs main(): 8 MB, Natron's render threads (0 on macOS: the caller's thread, with 16 MB)
STACK_SIZE = 0 if sys.platform == "darwin" else 8 << 20
OK = (ofxh.Stat.OK, ofxh.Stat.ReplyDefault)  # an action that the plug-in doesn't trap replies default


class Host(ofxh.Host):
    """The host (one per process, see ofxh.init()): it shows the plug-ins' messages."""

    def message(self, message_type, message_id, text):
        """A message of the message suite: message_type is "error", "warning", "message", "log", "question"..."""
        print(f"{message_type}: {text}", file=sys.stderr)
        # (return a Stat to answer a question, e.g. ofxh.Stat.ReplyYes; None is Stat.OK)


class Clip(ofxh.ClipInstance):
    """A clip: an input gives its image to the plug-in, the output keeps the default.

    The default output image is a new image over the render window, filled with a sentinel (NaN or
    0xCD) to show unwritten pixels.
    """

    def __init__(self, image=None):
        super().__init__()  # required: it makes the C++ part of the object
        self.image = image  # for an input: the pixels, or None (disconnected)
        if image is not None:  # the depth and components of the input before the clip preferences
            self.unmapped_bit_depth = DEPTHS[image.dtype.name]
            self.unmapped_components = COMPONENTS[image.shape[2]]

    @property
    def connected(self):
        return self.is_output or self.image is not None

    def region_of_definition(self, time, view):
        """The RoD, in canonical coordinates (x is in pixels times the pixel aspect ratio)."""
        if self.is_output or self.image is None:
            return super().region_of_definition(time, view)  # output: the plug-in's RoD
        h, w = self.image.shape[:2]
        return ofxh.pixel_to_canonical((0, 0, w, h), (1., 1.), self.aspect_ratio)

    def get_image(self, time, view, bounds, plane="Colour"):
        """The image for the plug-in's fetch.

        bounds (canonical, or None) is what it needs: this host always gives the whole input. plane is "Colour"
        (keep the keyword: a build of ofxh with more planes passes others).
        """
        if self.is_output or self.image is None:
            return super().get_image(time, view, bounds, plane)
        h, w = self.image.shape[:2]
        return ofxh.ImageData(self.image, (0, 0, w, h))


class Instance(ofxh.ImageEffectInstance):
    """The effect instance: the project, and the clips.

    The parameters keep the default of new_param(): ofxh's C++ parameters, which store their values and keys (return
    an ofxh.Param subclass instead to hold one in Python).
    """

    def __init__(self, inputs):
        super().__init__()
        self.inputs = inputs  # clip name -> image
        source = inputs.get("Source")
        if source is not None:  # the project is the input image, with square pixels
            h, w = source.shape[:2]
            self.project_size = self.project_extent = (w, h)
            self.project_pixel_aspect_ratio = 1.

    def new_clip_instance(self, desc, index):
        return Clip(self.inputs.get(desc.name))


def _check(what, stat):
    if stat not in OK:
        raise RuntimeError(f"{what} failed: {stat!r}")


def render(plugin_dirs, plugin_id, inputs, time=0., use_env_path=True):
    """Render one frame of a plug-in, in the filter context.

    Args:
        plugin_dirs: the plug-in directories.
        plugin_id: the plug-in identifier.
        inputs: {clip name: image}, bottom-up arrays (see the module docstring).
        time: the frame.
        use_env_path: also the plug-ins of $OFX_PLUGIN_PATH.

    Returns:
        The output image, an ofxh.ImageData (.pixels, .bounds).
    """
    ofxh.init(Host(), plugin_dirs, use_env_path=use_env_path)  # load the plug-ins
    try:
        plugin = ofxh.get_plugin(plugin_id)
        if plugin is None:
            raise LookupError(f"plug-in {plugin_id} not found in {plugin_dirs}")
        inst = ofxh.create_instance(plugin, "filter", Instance(inputs))  # the clips and params
        if inst is None:
            raise RuntimeError(f"can't create an instance of {plugin_id}")
        with inst:  # close(): kOfxActionDestroyInstance, then the instance is deleted
            # (a host that loads a project sets the parameters here, with inst.set_param())
            _check("createInstance", inst.create_instance_action())
            _check("getClipPreferences", inst.get_clip_preferences_action())
            for clip in inst.clips.values():
                # (a real host converts the input when the plug-in remaps its depth or components)
                if clip.image is not None and clip.image.dtype.name != clip.dtype:
                    raise ValueError(f"clip {clip.name}: the plug-in wants {clip.pixel_depth} images")
            stat, rod = inst.get_region_of_definition_action(time)
            _check("getRegionOfDefinition", stat)
            # the render window: the RoD in pixels (at the output clip's PAR), clipped to the project
            r = ofxh.canonical_to_pixel(rod, (1., 1.), inst.clip("Output").aspect_ratio)
            p = inst.project_pixel_rect()
            window = (max(r[0], p[0]), max(r[1], p[1]), min(r[2], p[2]), min(r[3], p[3]))
            # this host renders on the CPU: not a plug-in whose kOfxImageEffectPropCPURenderSupported is
            # "false", or that "needs" a GPU render (ImageEffect::canRenderOnCPU())
            if not inst.can_render_on_cpu():
                raise RuntimeError(f"{plugin_id}: the plug-in can't render on the CPU "
                                   '(kOfxImageEffectPropCPURenderSupported "false", or a GPU render "needed"), '
                                   "and this host renders on the CPU only")
            _check("beginSequenceRender", inst.begin_sequence_render_action(time, time))
            stat, outputs = inst.render_action(time, window)  # {plane: image}
            _check("render", stat)
            _check("endSequenceRender", inst.end_sequence_render_action(time, time))
            return outputs["Colour"]
    finally:
        ofxh.shutdown()  # unload the plug-ins (also done at exit)


def main(argv=None):
    """The ofxhost-minimal command line: <plugin dir> <plugin id> in.npy out.npy, or -h/--help.

    It runs on a new thread with an 8 MB stack (STACK_SIZE), but on macOS. HostSupport runs the actions on the thread
    that calls ofxh, and Natron gives its render threads 8 MB; python.exe's main thread has less on Windows (about
    2 MB), and a thread of Python's default size may have less on Linux, which a plug-in with large stack buffers
    can overflow. On macOS, Python's threads and the main thread have 16 MB, so it runs on the caller's thread. A
    host of your own can do the same: call ofxh from one thread that it starts after threading.stack_size(8 << 20).

    Args:
        argv: the arguments (default: sys.argv[1:]).

    Returns:
        The exit status: 0 (also for -h/--help, the usage on stdout), or 2 and the usage on stderr for other
        arguments.
    """
    if not STACK_SIZE:
        return _main(argv)
    result = {}

    def target():
        try:
            result["value"] = _main(argv)
        except BaseException as e:  # (re-raised by the caller's thread, SystemExit with its code)
            result["error"] = e

    old = threading.stack_size(STACK_SIZE)  # (process-wide, until it's restored)
    try:
        thread = threading.Thread(target=target, name="ofxhost-minimal", daemon=True)
        thread.start()
    finally:
        threading.stack_size(old)
    # (a join with a timeout, so that Ctrl-C reaches this thread on Windows too: then the work thread is abandoned,
    # its finally blocks don't run, and the process usually exits with the usual status)
    while thread.is_alive():
        thread.join(0.2)
    if "error" in result:
        raise result["error"]
    return result["value"]


def _main(argv):
    """main()'s work, on its thread."""
    argv = sys.argv[1:] if argv is None else argv
    if argv in (["-h"], ["--help"]):
        print(__doc__)
        return 0
    if len(argv) != 4:
        print(__doc__, file=sys.stderr)
        return 2
    plugin_dir, plugin_id, input_path, output_path = argv
    out = render([plugin_dir], plugin_id, {"Source": np.load(input_path)})
    np.save(output_path, out.pixels)
    print(f"{output_path}: {out.pixels.shape} {out.pixels.dtype}, bounds {out.bounds}")
    return 0


if __name__ == "__main__":
    sys.exit(main())
