"""hostDemo's command line on ofxhost's host (ofxhost.inprocess, on the ofxh module).

A drop-in for the hostDemo binary in test scripts.

    python -m ofxhost.hostdemo [hostDemo's options] [[-s] name=value]...
    HostSupport/examples/python/hostdemo-inprocess [hostDemo's options]...   (the same, as a sh script)
    ofxhost-hostdemo [hostDemo's options]...   (the same: the console script of the ofxhost wheel)
    python -m ofxhost.hostdemo --batch FILE|- [-j N] [--timeout S] [--reuse-host]...  (batch mode)

It takes hostDemo's options with the same meaning and the same errors (see -h), writes the same
files, the same --report and --describe JSON, prints the plug-ins' messages as hostDemo does, and
exits with the same status. As hostDemo, it reads the whole command line before it imports ofxh
(but at --multiplane, --views and --view-params, which need the Nuke extension, at --transform-edges,
--strchoice and --gpu-only-in-chain, which need the Natron extension, and at --parametric, which needs the example
parametric suite),
runs one command line per process, and unloads the plug-ins at the end. README.md lists the few
differences; the batch mode (ofxhost._batch) runs many command lines in one Python.
"""

from __future__ import annotations

import ctypes
import os
import sys
from collections.abc import Sequence
from types import ModuleType

from . import _ofxh_missing, specs, split_components, write_json
from .constants import kOfxBitDepthByte, kOfxBitDepthFloat, kOfxBitDepthShort, kOfxImageEffectContextFilter
from .specs import CLIP_LENGTH, parse_double, parse_int, parse_n

__all__ = ["main", "run", "run_batch", "is_batch", "scan_options", "host_components", "host_gpu",
           "host_keep_components", "USAGE"]

_DEFAULT_PLUGIN = "net.sf.openfx.invertPlugin"

USAGE = """\
Usage: {prog} [options] [[-s] name=value[,value...]]...
Render an OFX plug-in found in OFX_PLUGIN_PATH (default: at t=0 and 1, on PAL SD inputs), with
hostDemo's command line, in-process on the HostSupport Python bindings (ofxhost.hostdemo).
  -h                 print this help and exit
  -p id              plug-in identifier (default: net.sf.openfx.invertPlugin)
  -m major           plug-in major version (default: the highest one)
  -c filter|general|generator  context (default: filter); a generator has no mandated input,
                     only its Output clip, whose RoD defaults to the project extent
  -o prefix          write <prefix>.<t>[l|r].ppm|pfm (default: Output; <prefix>.<t><view>.ppm|pfm
                     with --views)
  --format ppm|pfm   output format: plain 8-bit PPM (default), or float PFM
  -d byte|short|float  input depth before clip preferences (default: byte)
  -i Clip=spec       input: default|solid:r,g,b,a|ramp|checker:N|rod:x1,y1,x2,y2|none (each but none
                     optionally followed by ~first,last), or
                     file:rgb.pfm[+alpha.pfm][@x1,y1][%x1,y1,x2,y2][~first,last]
                     [#premult|#unpremult|#opaque] (one word); then optionally
                     #rgb, #alpha or #rgba: the components of the input (default RGBA). %x1,y1,x2,y2
                     is a test hook (Natron-extension builds, not with --ofx14 or --ofx11): the
                     clip's format (kOfxImageClipPropFormat), in pixels at render scale 1 (default:
                     the file's bounds). ~first,last is a test hook: the clip's frame range
                     (kOfxImageEffectPropFrameRange and ...UnmappedFrameRange, finite, first<=last;
                     default: 0,25), with the same images: a file is the same at every time; the
                     default input draws the time (use -d float to read it)
  -i Clip@Plane=spec an extra plane of an input (with --multiplane): Plane is ForwardMotionVector,
                     BackMotionVector, StereoDisparityLeft or StereoDisparityRight, and its two
                     components are the first two of spec (any -i spec but none)
  --frames t,...     render (or query) at these times (default: 0,1)
  --scale s[,sy]     render scale, in (0,1] (default: 1)
  --window x1,y1,x2,y2  render window, in pixels at the render scale, clipped to the RoD
                     (default: the RoD clipped to the project). A plug-in or output clip
                     without tiles (kOfxImageEffectPropSupportsTiles=0) renders its whole RoD,
                     and gets whole-RoD input images
  --query            only call the query actions (RoD, identity, frames needed, RoI)
  -s name=value      set a parameter after createInstance, with instanceChanged (at time 0)
  -s name@t=value    set a key at time t (numeric parameters that animate: linear
                     interpolation, rounded for integers, stepped for booleans and choices),
                     with instanceChanged at time t
  -s button[@t]      press a push button (instanceChanged, at time t)
  -s name[:c]=x0,y0,x1,y1,...  with --parametric: set the control points (x, y) of curve c
                     (from 0) of a parametric parameter (no c: its only curve); no points: none
                     (the identity)
  -s @begin-edit     a test hook: send kOfxActionBeginInstanceEdit at that point of the -s sequence
                     (an editor opens; one at a time); -s @end-edit sends kOfxActionEndInstanceEdit
                     (it closes). An edit still open at the end gets kOfxActionEndInstanceEdit
                     before the instance is destroyed
  -s @dump-params    a test hook: the --report's paramCheckpoints get the enabled and secret
                     states of every parameter at that point of the -s sequence (and
                     kOfxPropIsInteractive, 1 while an edit is open)
  --report file.json write a JSON report of the run (even if it failed)
  --describe file.json  describe the plug-in as JSON (no instance, no render)
  --ofx14            be an OFX 1.4 host: only the OFX 1.4 host properties and suites,
                     no OfxSetHost, no StrChoice or Bytes params, no Choice param enums or clip
                     format, no isIdentity plane, one view
  --ofx11            be an OFX 1.1 host such as VEGAS Pro: only the OFX 1.1 host properties
                     (API version 1.1) and suites, no interact suite, message suite V2 that refuses
                     persistent messages, no tiles, no multi-resolution,
                     no overlays, byte and float depths, a single clip PAR, no OfxSetHost, no
                     kOfxImageEffectInstancePropSequentialRender, as --no-normalised-defaults,
                     no Choice param enums or clip format, no isIdentity plane, one view
  --opengl-describe  with --describe only: say the host supports OpenGL render
                     (kOfxImageEffectPropOpenGLRenderSupported "true"), to describe OpenGL-only plug-ins
  --components c,... the host's supported components (kOfxImageEffectPropSupportedComponents):
                     distinct rgba, rgb or alpha, in order (default: rgba,alpha)
  --gpu=MODE         cpu (the default) or opengl: render with OpenGL the plug-ins that can (an
                     offscreen context: EGL or GLX on Linux, CGL on macOS, WGL on Windows), on the CPU
                     without a context, or if the OpenGL render fails (kOfxStatGPURenderFailed...)
                     and the plug-in can; the --report renders get "openGL" and "cpuRetry".
                     opencl: the same with OpenCL (the first GPU device, else the first device;
                     OpenCL Buffers, or Images for a plug-in with Images only and RGBA clips);
                     the --report renders get "openCL" and "cpuRetry".
                     metal (macOS): the same with Metal (the system default device; Metal buffers,
                     or textures for a plug-in with textures only and RGBA or Alpha clips);
                     the --report renders get "metal" and "cpuRetry".
                     cuda (Linux, Windows): the same with CUDA device memory (the first CUDA
                     device), and a CUDA stream for the plug-ins that support streams;
                     the --report renders get "cuda" and "cpuRetry". With any of them, a frame
                     that the GPU rendered also gets "phases" (upload, render, readback seconds)
  --gpu-no-software  (ofxhost only, not in hostDemo) with --gpu=opengl or opencl: refuse the
                     software renderers (e.g. llvmpipe) and the OpenCL devices that aren't GPUs
                     (e.g. PoCL's): without a hardware one, no context or device, the CPU renders
  --gpu-renderer=BACKEND:ID  with --gpu=opengl: the renderer of the context, one of --gpu-renderers
                     (e.g. egl-device:0, glx:-1, cgl:<renderer ID>); no context on it is an error
  --gpu-renderers    list the OpenGL renderers as BACKEND:ID and their names, and exit
  --gpu-devices      list the GPU renderers and devices of the APIs of this build, under a heading
                     per API, and exit: the OpenGL renderers (as --gpu-renderers), the OpenCL
                     devices as PLATFORM:DEVICE, the Metal (macOS) and CUDA (not macOS) devices as
                     their index (the ids of the ofxh module's init(): --gpu=opencl, metal and cuda
                     take the default device); "(none)" under an empty heading, and why on stderr
  --views=name[:WxH],...  render these views instead of left and right (Nuke-extension
                     builds, not with --ofx14 or --ofx11): 1 to 7 distinct names of letters,
                     digits and _, starting with a letter. WxH: the canonical size of the
                     inputs' RoD in that view (W and H in [1,1000000]; default 768x576), but
                     for rod: and file: inputs and for plug-ins without multi-resolution. The
                     default pattern gets the colour of its view: red, cyan, green, magenta,
                     blue, yellow and white
  --multiplane       be a multi-plane host (kFnOfxImageEffectPropMultiPlanar, the plane suites,
                     the GetClipComponents action; Nuke-extension builds only)
  --view-params      have the view params of the Nuke extension (kFnOfxParamTypeViewChooser and
                     kFnOfxParamTypeViewPair, integer params whose values are views); without it
                     paramDefine refuses them (kOfxStatErrUnknown); Nuke-extension builds only
  --parametric       offer the parametric parameter suite (HostSupport's example suite, version 1:
                     curves smooth between their control points, that don't animate), with the
                     curves the plug-in set on the descriptor; without it paramDefine refuses
                     parametric params (kOfxStatErrUnsupported, kOfxStatErrUnknown with --ofx11).
                     Also with --ofx14, not with --ofx11 (OFX 1.1 has no parametric parameters);
                     CMake builds only
  --transform-edges=N  a test hook (Natron-extension builds, not with --ofx14 or --ofx11): say the
                     host folds the edge handling of transforms
                     (kNatronOfxImageEffectHostPropSupportsTransformEdges 1), and give every input
                     image that accepts a transform (kFnOfxImageEffectCanTransform on its clip) an
                     identity kFnOfxPropMatrix2D and kNatronOfxImageEffectPropTransformEdges N: 0
                     (none), 1 (black outside) or 2 (extend edges). A real host folds transforms
                     and their edge handling; hostDemo folds nothing. With 2, render full frames:
                     the plug-ins' regions of interest may not include the edge strip, so a
                     render of a --window can differ from a host that folds transforms
  --strchoice        a test hook (Natron-extension builds, not with --ofx14 or --ofx11): say the
                     host restores a saved Choice param as a StrChoice param and animates
                     StrChoice params (kNatronOfxParamHostPropRestoresChoiceAsStrChoice and
                     kOfxParamHostPropSupportsStrChoiceAnimation 1), so that the Support
                     library's choice params identified by option ID are StrChoice params, whose
                     values are option IDs (-s name=id, or a key: -s name@t=id; an index or a
                     label gives the default, with a warning)
  --unconnected-frame-range=X1,X2  a test hook: the frame range of the disconnected input
                     clips (-i Clip=none; default: 0,25, as the others). The specification says
                     nothing about it: 1,0 is an empty range, 0,0 HostSupport's default property
                     value, the project's range (0,25 here) what Natron gives. X1>X2 is allowed
  --no-normalised-defaults  be a host without normalised parameter defaults: double params
                     have no kOfxParamPropDefaultCoordinateSystem, their defaults are canonical
  --keep-components=WHICH  be a host that ignores the components the plug-in requests in
                     getClipPreferences: output (the output keeps HostSupport's default), inputs
                     (the inputs keep their source's: no remap, not even the default one of an
                     optional input) or all (both)
  --no-std-paths     only look for plug-ins in OFX_PLUGIN_PATH
  --no-cache         (no-op: ofxh has no plug-in cache file)
  --quiet            print only the plug-in's messages on stdout
  --allow-unwritten  don't fail on unwritten (NaN) output pixels (float only)
  --nonfinite-inputs a test hook: accept inf and NaN in the input files (use -d float: byte
                     and short inputs clamp them). The float output images are then filled with
                     the NaN 0x7fc0cdcd, whose payload no input NaN may have, and only it marks
                     unwritten pixels: a NaN the plug-in wrote is a value
  --par=X            a test hook: the pixel aspect ratio of the project, which every clip and
                     image has (no multiple clip PARs); 0.01<=X<=100, default 768/720 (PAL's)
  --threads N        a test hook: the number of threads of the multi-thread suite
                     (multiThreadNumCPUs; 1 during a GPU render); N>=1, default 1; at most
                     1024 are used
  --field-order Clip=none|lower|upper  a test hook: the field order of an input clip
                     (kOfxImageClipPropFieldOrder; repeatable, one per clip; default: none). The
                     output's default fielding is that of the first fielded connected input, by
                     clip name. The images of a fielded clip have kOfxImagePropField the field to
                     render (none included), the others none; hostDemo extracts no field:
                     the images stay full frames, whatever kOfxImageClipPropFieldExtraction
  --field-to-render none|both|lower|upper  a test hook: kOfxImageEffectPropFieldToRender of the
                     isIdentity and render actions (default: none), at every --frames time:
                     hostDemo doesn't render each field (t and t+0.5) by itself, whatever
                     kOfxImageEffectPluginPropFieldRenderTwiceAlways
  --setable-fielding a test hook: say the host lets the plug-ins set the output fielding in
                     getClipPreferences (kOfxImageEffectPropSetableFielding 1; default 0, when
                     HostSupport ignores what they set, with a warning)
  --gpu-only-in-chain  a test hook (Natron-extension builds, not with --ofx14 or --ofx11): say the
                     host applies the rule of kNatronOfxImageEffectPropGPUOnlyInChain (1 on the
                     host descriptor), so that the plug-ins can set it, and those that have a GPU
                     render only in such a host declare it. With --gpu=MODE the effect renders on
                     the GPU as any other, although it is in no chain: the rule doesn't apply
                     where the user chose the GPU API
Environment: OFX_HOSTDEMO_KEEP_LOADED=1 keeps the scanned plug-ins loaded (by default they
are unloaded after the scan, and loaded again at their first use). OFXHOST_PRELOAD: libraries
to load first (os.pathsep-separated).
Batch mode: --batch FILE|- [-j N] [--timeout SECONDS] [--reuse-host|--fresh-host-per-plugin]
[--batch-report FILE] runs many command lines (one per line) in one Python ({prog} --batch - -h).
Formats and JSON schemas: HostSupport/examples/python/README.md. Exit status: 0 on success.
"""

_VALUE_OPTIONS = ("-p", "-m", "-c", "-o", "-s", "-d", "-i", "--format", "--report", "--describe", "--components",
                  "--frames", "--scale", "--window", "--threads", "--field-order", "--field-to-render")
# the options without a value: (the key in _parse()'s result, its value); --no-cache is a no-op
_FLAGS = {"--no-std-paths": ("std_paths", False), "--quiet": ("quiet", True),
          "--allow-unwritten": ("allow_unwritten", True), "--query": ("query", True), "--ofx14": ("ofx14", True),
          "--opengl-describe": ("opengl_describe", True), "--no-normalised-defaults": ("normalised_defaults", False),
          "--multiplane": ("multiplane", True), "--no-cache": (None, None),
          "--gpu-no-software": ("gpu_accept_software", False), "--view-params": ("view_params", True),
          "--parametric": ("parametric", True), "--nonfinite-inputs": ("nonfinite_inputs", True),
          "--setable-fielding": ("setable_fielding", True)}
# -i Clip@Plane=spec: the short plane names (the kPlanes table of hostDemo's parseInputPlaneArg())
_PLANES = ("ForwardMotionVector", "BackMotionVector", "StereoDisparityLeft", "StereoDisparityRight")
_DEPTHS = {"byte": "byte", "short": "short", "float": "float", kOfxBitDepthByte: "byte", kOfxBitDepthShort: "short",
           kOfxBitDepthFloat: "float"}


class _Exit(Exception):
    def __init__(self, status: int):
        super().__init__(status)
        self.status = status


def _err(text: str) -> None:
    sys.stdout.flush()
    sys.stderr.write(text + "\n")
    sys.stderr.flush()


def _fail(text: str) -> None:
    """A usage error: hostDemo's message, and exit status 1."""
    _err(text)
    raise _Exit(1)


def _write_json(path: str, doc: dict) -> bool:
    """writeJson: False (after an error message) if it couldn't be written."""
    try:
        write_json(path, doc)
        return True
    except (OSError, ValueError):
        _err(f"Error: cannot write {path}")
        return False


def _preload() -> None:
    for lib in os.environ.get("OFXHOST_PRELOAD", "").split(os.pathsep):
        if lib:
            try:
                ctypes.CDLL(lib, mode=getattr(ctypes, "RTLD_GLOBAL", 0))
            except OSError as e:
                _err(f"Warning: OFXHOST_PRELOAD: cannot load {lib} ({e})")


def _list_gpus(ip: ModuleType, all_apis: bool) -> None:
    """Prints what --gpu-renderers or --gpu-devices prints, as hostDemo (on stdout).

    Args:
        ip: the ofxhost.inprocess module.
        all_apis: False for --gpu-renderers (the OpenGL renderers, no heading), True for --gpu-devices.
    """
    built = ip.ofxh.build_config

    def heading(title, entries, api="", why=""):
        """Prints title, and "(none)" if entries is empty (and why, on stderr); returns entries."""
        if all_apis:
            print(title)
            if not entries:
                print("  (none)")
                if why:
                    _err(f"Warning: --gpu-devices: no {api} device ({why})")
        return entries

    if built.get("OFX_HOSTSUPPORT_OPENGL"):
        for r in heading("OpenGL renderers:", ip.gpu_renderers()):
            software = ", software" if r["software"] else ""
            memory = f"{r['video_memory'] >> 20} MiB" if r["video_memory"] > 0 else "Unknown"
            print(f"{r['name']}\t{r['renderer']} ({r['vendor']}, {r['version']}, GLSL {r['glsl'] or '-'}, "
                  f"{memory}{software})")
    if all_apis and built.get("OFX_HOSTSUPPORT_OPENCL"):
        found, why = ip.ofxh.opencl_devices(with_error=True)
        for d in heading("OpenCL devices:", found, "OpenCL", why):
            flags = (", GPU" if d["gpu"] else "") + (", images" if d["images"] else "")
            print(f"{d['platform']}:{d['device']}\t{d['name']} ({d['vendor']}, {d['platform_name']}, {d['version']}, "
                  f"driver {d['driver_version']}, {d['global_mem_size'] >> 20} MiB{flags})")
    if all_apis and built.get("OFX_HOSTSUPPORT_METAL"):  # (macOS builds only)
        found, why = ip.ofxh.metal_devices(with_error=True)
        for d in heading("Metal devices:", found, "Metal", why):
            flags = ((", unified memory" if d["unified_memory"] else "")
                     + (", system default" if d["system_default"] else ""))
            print(f"{d['index']}\t{d['name']} ({d['recommended_max_working_set_size'] >> 20} MiB working set{flags})")
    # (macOS has no CUDA driver: HostSupportCUDA builds there only for its checks on a fake driver)
    if all_apis and built.get("OFX_HOSTSUPPORT_CUDA") and sys.platform != "darwin":
        found, why = ip.ofxh.cuda_devices(with_error=True)
        for d in heading("CUDA devices:", found, "CUDA", why):
            major, minor = d["compute_capability"]
            v = d["driver_version"]
            print(f"{d['index']}\t{d['name']} ({d['uuid']}, compute {major}.{minor}, PCI {d['pci_bus_id']}, "
                  f"{d['total_mem'] >> 20} MiB, driver {v // 1000}.{v % 1000 // 10})")
    sys.stdout.flush()


def host_dirs() -> tuple:
    """The plug-in directories of $OFX_PLUGIN_PATH that exist (hostDemo ignores the others), absolute."""
    dirs = [d for d in os.environ.get("OFX_PLUGIN_PATH", "").split(os.pathsep) if d]
    return tuple(dict.fromkeys(os.path.abspath(d) for d in dirs if os.path.isdir(d)))


def _scan(args: Sequence[str]) -> tuple[list, dict]:
    """A hostDemo command line, without parsing the values.

    Returns:
        (the options that aren't values of another option, in order, e.g. not the "--batch" of "-o --batch";
        {option: its last value} of the options with a value).
    """
    flags: list = []
    values: dict = {}
    i = 0
    while i < len(args):
        if args[i] in _VALUE_OPTIONS:
            if i + 1 < len(args):
                values[args[i]] = args[i + 1]
            i += 1  # (a value, which may be "-p")
        elif args[i].startswith("-"):
            flags.append(args[i])
        i += 1
    return flags, values


def scan_options(args: Sequence[str]) -> tuple[str, set]:
    """A hostDemo command line, without parsing the values.

    Returns:
        (its plug-in: the last -p, as hostDemo's parsing keeps, or hostDemo's default; the options
        that aren't values of another option, e.g. not the "--batch" of "-o --batch").
    """
    flags, values = _scan(args)
    return values.get("-p", _DEFAULT_PLUGIN), set(flags)


def host_components(args: Sequence[str]) -> tuple[str, ...]:
    """The host's supported components that a command line gives (OFX names).

    Its last --components that isn't the value of another option, else the default (also for an
    invalid value: the command then fails).
    """
    value = _scan(args)[1].get("--components")
    return (specs.parse_host_components(value) if value is not None else None) or specs.HOST_COMPONENTS


def host_gpu(args: Sequence[str]) -> tuple[str, str]:
    """The host's GPU render that a command line gives: (gpu, gpu_renderer), as _parse() takes them.

    gpu: its last --gpu=opengl, --gpu=opencl, --gpu=metal, --gpu=cuda or --gpu=cpu that isn't the value of another
    option: "opengl", "opencl", "metal", "cuda", or "" (--gpu=cpu, or none); gpu_renderer: the value of its last
    --gpu-renderer=, or "".
    """
    gpu = renderer = ""
    for a in _scan(args)[0]:
        if specs.parse_gpu_flag(a) is not None:
            gpu = specs.parse_gpu_flag(a)
        elif a.startswith("--gpu-renderer="):
            renderer = a[len("--gpu-renderer="):]
    return gpu, renderer


def host_keep_components(args: Sequence[str]) -> str:
    """The host's --keep-components that a command line gives, as _parse() takes it.

    The value of its last --keep-components= that isn't the value of another option ("output", "inputs" or "all"),
    or "" without one.
    """
    keep = ""
    for a in _scan(args)[0]:
        if a.startswith("--keep-components="):
            keep = a[len("--keep-components="):]
    return keep


def _parse_input_plane(o: dict, v: str) -> None:
    """-i Clip@Plane=spec, checked as hostDemo checks it: into o["planes"], (clip, plane, specs.Spec)."""
    at, eq = v.find("@"), v.find("=")
    clip, plane = v[:at], v[at + 1:eq]
    error = "no clip name"
    spec = None
    if at > 0:
        error = ""
        if plane not in _PLANES:
            error = f'unknown plane "{plane}"'
        elif split_components(v[eq + 1:])[1] is not None:  # (the plane's components are its own)
            error = "a plane has no #rgb/#alpha/#rgba suffix"
        else:
            try:
                spec = specs.parse_spec(v[eq + 1:], o["nonfinite_inputs"])
                if spec.type == "none":
                    error = "a plane can't be none"
                elif spec.format is not None:
                    error = "a plane has no %x1,y1,x2,y2 format (it has the format of its clip)"
                elif spec.frame_range is not None:
                    error = "a plane has no ~first,last frame range (it has the frame range of its clip)"
            except specs.SpecError as e:
                error = str(e)
    if error:
        _fail(f'Error: invalid input plane "{v}" ({error}), expected '
              "Clip@ForwardMotionVector|BackMotionVector|StereoDisparityLeft|StereoDisparityRight=spec")
    if any((c, p) == (clip, plane) for c, p, _ in o["planes"]):
        _fail(f'Error: input plane "{clip}@{plane}" given twice (-i)')
    o["planes"].append((clip, plane, spec))


def _parse_input(o: dict, v: str, seen: set) -> None:
    """-i Clip=spec"""
    if "=" in v and v.find("@") != -1 and v.find("@") < v.find("="):
        _parse_input_plane(o, v)
        return
    eq = v.find("=")
    error = "no clip name"
    spec = None
    if eq > 0:
        try:
            spec = specs.input_spec(v[:eq], v[eq + 1:], resolve=False, nonfinite=o["nonfinite_inputs"])
        except specs.SpecError as e:
            error = str(e)
    if spec is None:
        _fail(f'Error: invalid input "{v}" ({error}), expected {specs.INPUT_FORMS}, '
              'then optionally ~first,last (the others but none) and #rgb|#alpha|#rgba')
    if v[:eq] in seen:
        _fail(f'Error: input clip "{v[:eq]}" given twice (-i)')
    seen.add(v[:eq])
    o["inputs"].append((v[:eq], spec))


def _parse_frames(v: str) -> list[float]:
    """--frames t0,t1,...: distinct times, also in the output file names (12 significant digits)."""
    frames: list[float] = []
    for x in v.split(","):
        f = parse_double(x)
        if f is None or f in frames:
            _fail(f'Error: invalid frames "{v}", expected distinct times t0,t1,...')
        frames.append(f)
    n = specs.frame_named_twice(frames)
    if n is not None:
        _fail(f'Error: invalid frames "{v}": {n} is given twice to 12 significant digits (the output file names)')
    return frames


def _parse_scale(v: str) -> tuple:
    """--scale s[,sy], in (0,1]"""
    s = parse_n(v, 1, parse_double)
    s = s * 2 if s else parse_n(v, 2, parse_double)
    if not s or not specs.valid_scale(s):
        _fail(f'Error: invalid render scale "{v}", {specs.SCALE_EXPECTED}')
    return (s[0], s[1])


def _parse_window(v: str) -> tuple:
    """--window x1,y1,x2,y2"""
    w = parse_n(v, 4, parse_int)
    if not specs.valid_window(w):
        _fail(f'Error: invalid render window "{v}", {specs.WINDOW_EXPECTED}')
    return tuple(w)


def _parse_value(o: dict, arg: str, v: str, seen: set) -> None:
    """The value v of the option arg (one of _VALUE_OPTIONS), into o."""
    if arg in ("-p", "-o", "--report", "--describe"):
        o[{"-p": "plugin", "-o": "prefix", "--report": "report", "--describe": "describe"}[arg]] = v
    elif arg == "-s":
        o["assignments"].append(v)
    elif arg == "--threads":
        o["threads"] = specs.parse_threads(v)
        if o["threads"] is None:
            _fail(specs.threads_error(v))
    elif arg == "-m":
        m = parse_int(v)
        if m is None or m < 0:
            _fail(f'Error: invalid major version "{v}"')
        o["major"] = m
    elif arg == "-c":
        if v not in specs.CONTEXTS:
            _fail(f'Error: unsupported context "{v}", {specs.CONTEXTS_EXPECTED}')
        o["context"] = specs.CONTEXTS[v]
    elif arg == "--format":
        if v not in ("ppm", "pfm"):
            _fail(f'Error: unsupported format "{v}", expected ppm or pfm')
        o["format"] = v
    elif arg == "-d":
        if v not in _DEPTHS:
            _fail(f'Error: unsupported depth "{v}", expected byte, short or float')
        o["depth"] = _DEPTHS[v]
    elif arg == "--components":
        comps = specs.parse_host_components(v)
        if comps is None:
            _fail(f'Error: invalid components "{v}", {specs.COMPONENTS_EXPECTED}')
        o["components"] = comps
    elif arg == "-i":
        _parse_input(o, v, seen)
    elif arg == "--frames":
        o["frames"] = _parse_frames(v)
    elif arg == "--scale":
        o["scale"] = _parse_scale(v)
    elif arg == "--field-order":
        error = specs.field_order_arg(v, o["field_orders"])
        if error:
            _fail(error)
    elif arg == "--field-to-render":
        error = specs.field_to_render_error(v)
        if error:
            _fail(error)
        o["field_to_render"] = v
    else:  # --window
        o["window"] = _parse_window(v)


def _parse(argv: list[str], prog: str) -> dict:
    """hostDemo's command line (run() in hostDemo.cpp), parsed as hostDemo parses it.

    Raises _Exit (after the help, or a usage error).
    """
    o = {"plugin": _DEFAULT_PLUGIN, "major": -1, "context": kOfxImageEffectContextFilter, "prefix": "Output",
         "depth": "byte", "assignments": [], "inputs": [], "report": "", "describe": "", "std_paths": True,
         "planes": [], "multiplane": False, "quiet": False, "ofx14": False, "opengl_describe": False, "gpu": "",
         "normalised_defaults": True, "allow_unwritten": False, "format": "ppm", "frames": None, "scale": (1., 1.),
         "window": None, "query": False, "components": specs.HOST_COMPONENTS, "gpu_renderer": "",
         "list_renderers": False, "list_devices": False, "ofx11": False, "view_params": False, "parametric": False,
         "gpu_accept_software": True, "views": None, "keep_components": "", "transform_edges": None,
         "strchoice": False, "unconnected_frame_range": None, "par": None, "threads": 1, "field_orders": {},
         "field_to_render": "none", "setable_fielding": False, "gpu_only_in_chain": False,
         # (--nonfinite-inputs, wherever it is: the -i files are read when they are parsed)
         "nonfinite_inputs": "--nonfinite-inputs" in argv}
    seen: set = set()
    a = 0
    while a < len(argv):
        arg = argv[a]
        if arg in ("-h", "--help"):
            sys.stdout.write(USAGE.format(prog=prog))
            raise _Exit(0)
        if arg in ("--multiplane", "--view-params"):
            _check_extension(arg, "OFX_EXTENSIONS_NUKE")
        if arg == "--parametric":
            _check_parametric()
        if arg == "--ofx11":
            o["ofx11"] = True
        elif arg.startswith("--keep-components="):
            if arg[len("--keep-components="):] not in ("output", "inputs", "all"):
                _fail(f"Error: invalid {arg}, expected --keep-components=output, inputs or all")
            o["keep_components"] = arg[len("--keep-components="):]
        elif specs.parse_gpu_flag(arg) is not None:
            o["gpu"] = specs.parse_gpu_flag(arg)
        elif arg.startswith("--gpu-renderer="):
            o["gpu_renderer"] = arg[len("--gpu-renderer="):]
        elif arg.startswith("--transform-edges="):
            _check_extension("--transform-edges", "OFX_EXTENSIONS_NATRON")
            if arg[len("--transform-edges="):] not in ("0", "1", "2"):
                _fail(f"Error: invalid {arg}, expected --transform-edges=0, 1 or 2")
            o["transform_edges"] = int(arg[len("--transform-edges="):])
        elif arg.startswith("--par="):
            par = parse_double(arg[len("--par="):])
            # (bounded: the default input's format is 768/X pixels wide)
            if par is None or not 0.01 <= par <= 100:
                _fail(f"Error: invalid {arg}, expected --par=X with 0.01<=X<=100")
            o["par"] = par
        elif arg.startswith("--unconnected-frame-range="):
            # (any two finite numbers: X1>X2 is the empty range that a test may want)
            r = parse_n(arg[len("--unconnected-frame-range="):], 2, parse_double)
            if not r:
                _fail(f"Error: invalid {arg}, expected --unconnected-frame-range=X1,X2 (two finite numbers)")
            o["unconnected_frame_range"] = (r[0], r[1])
        elif arg == "--strchoice":
            _check_extension(arg, "OFX_EXTENSIONS_NATRON")
            o["strchoice"] = True
        elif arg == "--gpu-only-in-chain":
            _check_extension(arg, "OFX_EXTENSIONS_NATRON")
            o["gpu_only_in_chain"] = True
        elif arg.startswith("--views="):
            _check_extension("--views", "OFX_EXTENSIONS_NUKE")
            o["views"] = specs.parse_views(arg[len("--views="):])
            if o["views"] is None:
                _fail(f'Error: invalid views "{arg[len("--views="):]}", {specs.VIEWS_EXPECTED}')
        elif arg == "--gpu-renderers":
            o["list_renderers"] = True
        elif arg == "--gpu-devices":
            o["list_devices"] = True
        elif arg in _FLAGS:
            key, value = _FLAGS[arg]
            if key is not None:
                o[key] = value
        elif arg in _VALUE_OPTIONS:
            if a + 1 >= len(argv):
                _err(f"Error: option {arg} requires an argument")
                sys.stdout.write(USAGE.format(prog=prog))
                raise _Exit(1)
            a += 1
            _parse_value(o, arg, argv[a], seen)
        elif arg and arg[0] != "-" and "=" in arg:
            o["assignments"].append(arg)
        else:
            _err(f'Error: unknown argument "{arg}"')
            sys.stdout.write(USAGE.format(prog=prog))
            raise _Exit(1)
        a += 1
    if o["frames"] is None:
        o["frames"] = [0., CLIP_LENGTH]
    for spec in [spec for _, spec in o["inputs"]] + [spec for _, _, spec in o["planes"]]:
        spec.scale = o["scale"]  # (the pixels of a file input are pixels at the render scale)
    error = specs.set_token_error(o["assignments"])
    if error:
        _fail(error)
    if o["report"] and o["describe"]:
        _fail("Error: --report and --describe can't be used together (--describe creates no instance)")
    if o["opengl_describe"] and not o["describe"]:
        _fail("Error: --opengl-describe needs --describe (to render with OpenGL: --gpu=opengl)")
    error = specs.gpu_option_error(o["gpu"], o["gpu_renderer"], accept_software=o["gpu_accept_software"])
    if error:
        _fail(error)
    if o["list_renderers"] or o["list_devices"]:
        return o  # (as hostDemo: the listings come before the other checks, and exit)
    if o["planes"] and not o["multiplane"]:
        _fail("Error: -i Clip@Plane=spec needs --multiplane")
    if o["multiplane"] and o["ofx14"]:
        _fail("Error: --multiplane and --ofx14 can't be used together (OFX 1.4 has no plane suite)")
    if o["ofx11"] and (o["ofx14"] or o["multiplane"] or o["opengl_describe"] or o["gpu"] == "opengl"):
        _fail("Error: --ofx11 can't be used with --ofx14, --multiplane, --opengl-describe or --gpu=opengl")
    if o["parametric"] and o["ofx11"]:
        _fail("Error: --parametric and --ofx11 can't be used together (OFX 1.1 has no parametric parameter suite)")
    if o["views"] and (o["ofx14"] or o["ofx11"]):
        _fail("Error: --views can't be used with --ofx14 or --ofx11 (they have one view: views are an extension)")
    if o["transform_edges"] is not None and (o["ofx14"] or o["ofx11"]):
        _fail("Error: --transform-edges can't be used with --ofx14 or --ofx11 (the transform edges are an extension)")
    if o["strchoice"] and (o["ofx14"] or o["ofx11"]):
        _fail(specs.STRCHOICE_CONFLICT)
    if o["gpu_only_in_chain"] and (o["ofx14"] or o["ofx11"]):
        _fail(specs.GPU_ONLY_IN_CHAIN_CONFLICT)
    # "%x1,y1,x2,y2" sets kOfxImageClipPropFormat, a Natron extension: an OFX 1.4 or 1.1 host has none
    if any(spec.format is not None for _, spec in o["inputs"]):
        _check_extension("a file input's %x1,y1,x2,y2 format", "OFX_EXTENSIONS_NATRON")
        if o["ofx14"] or o["ofx11"]:
            _fail(specs.FORMAT_CONFLICT)
    error = specs.gpu_option_error(o["gpu"], ofx14=o["ofx14"] or o["ofx11"])
    if error:
        _fail(error)
    if o["ofx11"] and o["depth"] == "short":
        _fail("Error: -d short: the --ofx11 host only supports byte and float depths")
    return o


def _check_extension(option: str, macro: str) -> None:
    """Refuses option without the extension of macro (OFX_EXTENSIONS_NUKE: --multiplane, --views and --view-params;
    OFX_EXTENSIONS_NATRON: --transform-edges, --strchoice, --gpu-only-in-chain, a file input's %x1,y1,x2,y2).

    Checked at the option, as hostDemo checks it (this imports ofxh).
    """
    try:
        import ofxh
    except ImportError as e:
        _fail(f"Error: {_ofxh_missing(e)}")
    if not ofxh.build_config.get(macro):
        _fail(f"Error: {option} needs a hostDemo built with {macro}")


def _check_parametric() -> None:
    """Refuses --parametric without HostSupport's example parametric suite, at the option, as hostDemo does."""
    try:
        import ofxh
    except ImportError as e:
        _fail(f"Error: {_ofxh_missing(e)}")
    if not ofxh.build_config.get("OFX_HOSTSUPPORT_PARAMETRIC_EXAMPLE"):
        _fail("Error: --parametric needs a hostDemo built with OFX_HOSTSUPPORT_PARAMETRIC_EXAMPLE (its CMake build)")


def _dump(ofxh) -> None:
    """A short PluginCache::dumpToStdOut(): the plug-ins and their contexts."""
    plugins = sorted(ofxh.plugins(), key=lambda p: (p.id, tuple(p.version)))
    if not plugins:
        print("No Plug-ins Found.")
    for p in plugins:
        print(f"Plug-in:{p.id}")
        print("Contexts:")
        for c in sorted(ofxh.ofx_name("context", c) for c in p.contexts):
            print(f"\t* {c}")
    sys.stdout.flush()


def run(argv: list[str], prog: str = "hostdemo", shutdown: bool = True) -> int:
    """Run hostDemo's command line in-process.

    Args:
        argv: the command line, without the program name. With --batch, the batch mode's options
            (ofxhost._batch).
        prog: the program name, for the help.
        shutdown: shut the in-process host's ofxh host down at the end (the plug-ins' unload
            action), as at the end of hostDemo; False keeps it for the next run in this process (the
            batch mode).

    Returns:
        The exit status.
    """
    if is_batch(argv):
        from ._batch import main as batch_main
        return batch_main(argv)
    try:
        o = _parse(argv, prog)  # (-h and the usage errors without ofxh, as hostDemo's)
    except _Exit as e:
        return e.status
    try:
        import ofxh  # noqa: F401  (before inprocess: the message of an ofxh that can't be imported)
    except ImportError as e:
        _err(f"Error: {_ofxh_missing(e)}")
        return 1
    _preload()
    from . import inprocess as ip
    listing = o["list_renderers"] or o["list_devices"]
    if o["list_renderers"] and not ip.ofxh.build_config.get("OFX_HOSTSUPPORT_OPENGL"):
        _err("Error: --gpu-renderers: ofxh was built without OFX_HOSTSUPPORT_OPENGL")
        return 1
    # (as hostDemo: OpenGL's build before the listings, the other APIs' after)
    error = specs.gpu_build_error(o["gpu"], ip.ofxh.build_config) if o["gpu"] == "opengl" or not listing else ""
    if error:
        _err(error)
        return 1
    if listing:
        _list_gpus(ip, o["list_devices"])
        return 0
    keep = os.environ.get("OFX_HOSTDEMO_KEEP_LOADED") == "1"
    dirs = host_dirs()
    profile = "ofx11" if o["ofx11"] else "ofx14" if o["ofx14"] else "default"
    if o["gpu_renderer"]:
        # (as hostDemo: a renderer the user chose and can't be used is an error before the run)
        # (ofxh.init() refuses it before the scan, so no plug-in is loaded, as in hostDemo)
        try:
            ip.ensure_host(dirs, profile, keep, o["std_paths"], normalised_defaults=o["normalised_defaults"],
                           multiplane=o["multiplane"], components=o["components"], gpu="opengl",
                           gpu_renderer=o["gpu_renderer"], gpu_accept_software=o["gpu_accept_software"],
                           keep_components=o["keep_components"], view_params=o["view_params"],
                           parametric=o["parametric"],
                           transform_edges=o["transform_edges"] is not None, strchoice=o["strchoice"],
                           setable_fielding=o["setable_fielding"], gpu_only_in_chain=o["gpu_only_in_chain"],
                           nonfinite_inputs=o["nonfinite_inputs"])
        except ip.OpenGLRendererError as e:
            _err(f"Error: --gpu-renderer={e}")
            return 1
    try:
        if o["describe"]:
            return _describe(ip, o, dirs, profile, keep)
        if not o["quiet"]:
            ip.ensure_host(dirs, profile, keep, o["std_paths"], normalised_defaults=o["normalised_defaults"],
                           multiplane=o["multiplane"], components=o["components"], gpu=o["gpu"],
                           gpu_renderer=o["gpu_renderer"], gpu_accept_software=o["gpu_accept_software"],
                           keep_components=o["keep_components"], view_params=o["view_params"],
                           parametric=o["parametric"],
                           transform_edges=o["transform_edges"] is not None, strchoice=o["strchoice"],
                           setable_fielding=o["setable_fielding"], gpu_only_in_chain=o["gpu_only_in_chain"],
                           nonfinite_inputs=o["nonfinite_inputs"])
            _dump(ip.ofxh)
        job = ip.Job(o["plugin"], o["context"], o["inputs"], o["assignments"], o["depth"], o["frames"], o["scale"],
                     o["window"], query=o["query"], ofx14=o["ofx14"], ofx11=o["ofx11"],
                     allow_unwritten=o["allow_unwritten"], major=o["major"], fmt=o["format"], prefix=o["prefix"],
                     keep_loaded=keep,
                     use_std_paths=o["std_paths"], normalised_defaults=o["normalised_defaults"],
                     multiplane=o["multiplane"], planes=o["planes"], components=o["components"], gpu=o["gpu"],
                     gpu_renderer=o["gpu_renderer"], gpu_accept_software=o["gpu_accept_software"],
                     views=o["views"], keep_components=o["keep_components"], view_params=o["view_params"],
                     parametric=o["parametric"], transform_edges=o["transform_edges"],
                     strchoice=o["strchoice"], setable_fielding=o["setable_fielding"],
                     gpu_only_in_chain=o["gpu_only_in_chain"],
                     unconnected_frame_range=o["unconnected_frame_range"], par=o["par"],
                     field_orders=o["field_orders"], field_to_render=o["field_to_render"],
                     nonfinite_inputs=o["nonfinite_inputs"], quiet=o["quiet"], threads=o["threads"])
        ret, report, _ = ip.run_job(dirs, job)
        if o["report"] and not _write_json(o["report"], report):
            ret = 1
        return ret
    finally:
        # (as hostDemo's clearPluginCache(): the plug-ins are unloaded after the report is written)
        sys.stdout.flush()
        if shutdown:
            ip.shutdown()


def _describe(ip, o: dict, dirs: tuple, profile: str, keep: bool) -> int:
    """--describe FILE: the exit status."""
    if o["opengl_describe"] and not ip.ofxh.build_config.get("OFX_SUPPORTS_OPENGLRENDER"):
        _err("Error: --opengl-describe: ofxh was built without OFX_SUPPORTS_OPENGLRENDER (no OpenGL render suite)")
        return 1
    ip.ensure_host(dirs, profile, keep, o["std_paths"], opengl_render=o["opengl_describe"],
                   normalised_defaults=o["normalised_defaults"], multiplane=o["multiplane"],
                   components=o["components"], gpu=o["gpu"], gpu_renderer=o["gpu_renderer"],
                   gpu_accept_software=o["gpu_accept_software"], keep_components=o["keep_components"],
                   view_params=o["view_params"], parametric=o["parametric"],
                   transform_edges=o["transform_edges"] is not None, strchoice=o["strchoice"],
                   setable_fielding=o["setable_fielding"], gpu_only_in_chain=o["gpu_only_in_chain"],
                   nonfinite_inputs=o["nonfinite_inputs"])
    if not o["quiet"]:
        _dump(ip.ofxh)
    plugin = ip.ofxh.get_plugin(o["plugin"], o["major"])
    if plugin is None:
        _err(specs.not_found(o["plugin"], o["major"]))
        return 1
    d = ip.ofxh.describe(plugin, None)
    ret = 0 if d.get("ok") else 1
    if not _write_json(o["describe"], ip.json_safe(d)):
        ret = 1
    return ret


def is_batch(argv: Sequence[str]) -> bool:
    """Is --batch an option of the command line (not the value of another option, as in "-o --batch")?"""
    flags = scan_options(argv)[1]
    return any(a == "--batch" or a.startswith("--batch=") for a in flags)


def run_batch(commands, jobs: int = 1, timeout: float | None = None, host: str = "fresh", **kwargs):
    """Run many hostDemo command lines in a pool of worker processes.

    Args:
        commands, jobs, timeout, host, **kwargs: see ofxhost._batch.run_batch(); host: "fresh" (a
            new OFX host for each command, the default), "per-plugin" or "reuse" (README.md has the
            trade-offs).

    Returns:
        The records: one dict per command, in order, then those of the worker events.
    """
    from ._batch import run_batch as rb
    return rb(commands, jobs=jobs, timeout=timeout, host=host, **kwargs)


def main(argv: list[str] | None = None) -> int:
    """python -m ofxhost.hostdemo: run(argv, default sys.argv[1:]); the exit status.

    A command runs on a thread with at least 8 MB of stack, as hostDemo's main thread (ofxhost._stack); the batch mode's
    parent stays on this thread (its signal handlers), and its workers do the same.
    """
    prog = os.path.basename(sys.argv[0]) if argv is None and sys.argv and sys.argv[0] else "hostdemo"
    if prog == "hostdemo.py":
        prog = "python -m ofxhost.hostdemo"
    args = sys.argv[1:] if argv is None else list(argv)
    if is_batch(args):
        return run(args, prog)
    from ._stack import call_with_host_stack
    return call_with_host_stack(run, args, prog)


if __name__ == "__main__":
    sys.exit(main())
