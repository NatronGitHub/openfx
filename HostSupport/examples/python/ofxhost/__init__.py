"""ofxhost: render OFX plug-ins from Python, with hostDemo's test host in Python (ofxhost.inprocess).

The host runs on the HostSupport bindings (the ofxh module), in this process: images are NumPy arrays,
and the JSON report is hostDemo's. With isolate=True, render() and describe() run in a worker process
of ofxhost's own (the batch mode of ofxhost.hostdemo, ofxhost._batch), in a temporary directory, so
that a plug-in that crashes can't take down the interpreter: they raise RenderError. A hang raises it
only with a timeout (timeout=None, the default, waits). hostDemo itself is not used.

NumPy images are float32, H x W x C, top-down (row 0 is the top row); OFX images and PFM files
are bottom-up, and the wrapper flips them.

    import ofxhost, numpy as np
    r = ofxhost.render("Support/Plugins/Invert/Linux-64-release", "net.sf.openfx.invertPlugin",
                       inputs={"Source": src}, depth="float")
    out = r.output              # the first frame (and view): H x W x 4 (RGBA), top-down
"""

from __future__ import annotations

import dataclasses
import json
import os
import re
import sys
import tempfile
from collections.abc import Mapping, Sequence
from pathlib import Path
from typing import Any

import numpy as np

from .constants import kOfxImageComponentAlpha, kOfxImageComponentRGB, kOfxImageComponentRGBA
from .pfm import encode_pfm, merge_alpha, parse_pfm, read_pfm, write_pfm, write_pfm_files
from .pixels import check_array
from .rects import scale_pair

__all__ = [
    "render", "describe", "RenderResult", "Image", "RenderError", "COMPONENTS", "split_components",
    "plugin_dirs", "resolve_file_spec", "read_pfm", "write_pfm", "parse_pfm", "encode_pfm",
]

OUTPUT_PREFIX = "Output"
DEPTHS = ("byte", "short", "float")
# the components of an input (render(components=...), or a spec's "#rgb" suffix): short and OFX names
COMPONENTS = {"rgba": "rgba", "rgb": "rgb", "alpha": "alpha", kOfxImageComponentRGBA: "rgba",
              kOfxImageComponentRGB: "rgb", kOfxImageComponentAlpha: "alpha"}


def _ofxh_missing(e: ImportError) -> str:
    """The message of the command lines when the ofxh module can't be imported (e: the ImportError)."""
    return (f"the ofxh module (the HostSupport Python bindings) can't be imported ({e}): pip install "
            "./HostSupport/python, or set PYTHONPATH to <build>/HostSupport/python (cmake -DOFX_PYTHON_BINDINGS=ON)")


def split_components(spec: str) -> tuple[str, str | None]:
    """Split the components suffix off an input spec.

    Args:
        spec: an input spec, which may end with "#rgb", "#alpha" or "#rgba" (hostDemo's -i suffix,
            e.g. "ramp#rgb", "file:x.pfm#premult#alpha").

    Returns:
        (the spec without the suffix, the components or None).
    """
    head, sep, tail = spec.rpartition("#")
    return (head, tail) if sep and head and tail in ("rgb", "rgba", "alpha") else (spec, None)


class RenderError(RuntimeError):
    """A render or describe failed: a non-zero exit status (with check), a command-line error, an unreadable
    output, or, isolated, a crash or a timeout of the worker.

    returncode: the exit status (1 for a command-line error; None if the worker crashed or timed out);
    stdout, stderr: what the run printed; cmd: its command line (hostDemo's options); crashed, timed_out: the
    isolated run's worker died (a signal, exit()) or was killed after the timeout (the batch record's "crashed"
    and "timedOut").
    """

    def __init__(self, message: str, *, returncode: int | None = None, stdout: str = "", stderr: str = "",
                 cmd: Sequence[str] = (), crashed: bool = False, timed_out: bool = False):
        self.returncode = returncode
        self.stdout = stdout
        self.stderr = stderr
        self.cmd = list(cmd)
        self.crashed = crashed
        self.timed_out = timed_out
        full = message
        if self.cmd:
            full += "\ncommand: " + " ".join(self.cmd)
        if stderr.strip():
            full += "\nstderr:\n" + stderr.rstrip()
        if stdout.strip():
            full += "\nstdout:\n" + stdout.rstrip()
        super().__init__(full)


@dataclasses.dataclass
class Image:
    """An image with its position: what a render outputs, and what an input can be.

    pixels: float32, H x W x C (C = 1, 3 or 4), top-down.
    bounds: (x1, y1, x2, y2), in pixels at the render scale (OFX pixel coordinates, y up).
    premult: the OFX premultiplication state (kOfxImagePreMultiplied...), or None for the
        default (unpremultiplied, opaque for RGB).
    """
    pixels: np.ndarray
    bounds: tuple = (0, 0, 0, 0)
    premult: str | None = None


@dataclasses.dataclass
class RenderResult:
    """The result of a render (hostDemo's test host in Python).

    outputs: frame -> float32 array, H x W x C, top-down. C is the number of components of
        the output image (4 for RGBA: the separate alpha file is merged in, 3 for RGB,
        1 for Alpha). With stereo views (Nuke/Vegas extension builds), the key is
        (frame, "l") or (frame, "r").
    alpha: frame -> H x W alpha, for RGBA outputs (the separate .alpha.pfm file) and Alpha
        outputs.
    report: the --report JSON (renders[i].output has the size, min, max, mean, nan count
        and crc32 of each output image).
    images: the same keys as outputs -> Image, with the bounds and the output
        premultiplication: pass one as an input of another render at the same scale.
    """
    outputs: dict
    alpha: dict
    report: dict
    returncode: int
    stdout: str
    stderr: str
    cmd: list
    images: dict = dataclasses.field(default_factory=dict)

    @property
    def output(self) -> np.ndarray:
        """The output image of the first rendered frame."""
        if not self.outputs:
            raise RenderError("the render wrote no output image",
                              returncode=self.returncode, stdout=self.stdout,
                              stderr=self.stderr, cmd=self.cmd)
        return next(iter(self.outputs.values()))


# --- the command line (isolated runs) ------------------------------------------------------------------

def plugin_dirs(bundle_paths) -> list[str]:
    """The plug-in directories of render()'s bundle_paths (OFX_PLUGIN_PATH entries).

    Args:
        bundle_paths: a directory, a *.bundle path (which stands for its parent directory), or a
            list of these.

    Returns:
        The absolute directories, in order, without duplicates.

    Raises:
        FileNotFoundError: one isn't a directory.
    """
    if isinstance(bundle_paths, (str, os.PathLike)):
        bundle_paths = [bundle_paths]
    dirs: list[str] = []
    for b in bundle_paths:
        p = Path(b).resolve()
        if p.suffix == ".bundle":
            p = p.parent
        if not p.is_dir():
            raise FileNotFoundError(f"plug-in path {b}: no such directory")
        if str(p) not in dirs:
            dirs.append(str(p))
    return dirs


def _param_args(name: str, value: Any) -> list[str]:
    """The hostDemo -s arguments of a parameter value, keys ({time: value}) or a button press (None)."""
    if value is None:
        return ["-s", name]
    if isinstance(value, Mapping):
        if not value:
            raise ValueError(f"parameter {name!r}: no keys")
        return [a for t, v in sorted(value.items(), key=lambda kv: float(kv[0]))
                for a in ("-s", f"{name}@{_format_value(float(t))}={_format_value(v)}")]
    return ["-s", f"{name}={_format_value(value)}"]


def _format_value(v: Any) -> str:
    if isinstance(v, str):
        return v
    if isinstance(v, (bool, np.bool_)):
        return "1" if v else "0"
    if isinstance(v, (int, np.integer)):
        return str(int(v))
    if isinstance(v, (float, np.floating)):
        f = float(v)
        if not np.isfinite(f):
            raise ValueError(f"parameter value {v!r} is not finite")
        return repr(f)
    if isinstance(v, (Sequence, np.ndarray)):
        return ",".join(_format_value(x) for x in v)
    raise TypeError(f"unsupported parameter value {v!r}")


# as hostDemo parses it (hostDemoClipInstance.cpp): "#premult|#unpremult|#opaque" at the end,
# then "~first,last", then "%x1,y1,x2,y2", then "@x1,y1", then the alpha file after the last ".pfm+"
_FILE_SPEC = re.compile(r"(?P<rest>.*?)(?P<pos>@-?\d+,-?\d+)?(?P<format>%-?\d+(?:,-?\d+){3})?"
                        r"(?P<range>~[-+.\deE]+,[-+.\deE]+)?(?P<premult>#(?:premult|unpremult|opaque))?$")


def resolve_file_spec(spec: str, base: str | os.PathLike | None = None) -> str:
    """Make the paths of a hostDemo input spec absolute.

    Args:
        spec: "file:rgb.pfm[+alpha.pfm][@x1,y1][%x1,y1,x2,y2][~first,last][#premult|#unpremult|#opaque]".
        base: the directory the paths are relative to (None: the current directory).

    Returns:
        The spec with absolute paths and the same suffixes.
    """
    body = spec[5:] if spec.startswith("file:") else spec
    base = Path(base) if base is not None else Path.cwd()
    m = _FILE_SPEC.match(body)
    rest = m["rest"]
    rgb, sep, alpha = rest.rpartition(".pfm+")
    if sep:
        out = "file:" + str((base / (rgb + ".pfm")).resolve()) + "+" + str((base / alpha).resolve())
    else:
        out = "file:" + str((base / rest).resolve())
    return out + (m["pos"] or "") + (m["format"] or "") + (m["range"] or "") + (m["premult"] or "")


def _hostdemo_input(clip: str, value: Any, workdir: Path, index: int) -> str:
    """hostDemo's -i spec of an input of render(), for an isolated run.

    An array or an Image is written to PFM files in workdir, input<index>.pfm (and input<index>.alpha.pfm).
    """
    if isinstance(value, os.PathLike):
        return "file:" + str(Path(value).resolve())
    if isinstance(value, str):
        if value.startswith("file:"):
            return resolve_file_spec(value)
        return value
    bounds = premult = None
    if isinstance(value, Image):
        value, bounds, premult = value.pixels, value.bounds, value.premult
    a, origin, p = check_array(clip, value, bounds, premult)
    # (hostDemo reads the alpha of a PF file from a separate Pf file: "file:x.pfm+x.alpha.pfm")
    spec = "file:" + "+".join(write_pfm_files(workdir / f"input{index}.pfm", a))
    if origin is not None:
        spec += f"@{origin[0]},{origin[1]}"
    if p is not None:
        spec += "#" + p
    return spec


_OUTPUT_RE = re.compile(re.escape(OUTPUT_PREFIX) + r"\.(-?\d+(?:\.\d+)?(?:e[-+]\d+)?)([lr]?)(\.alpha)?\.pfm$")


def _output_key(t: float, view: str = ""):
    """The key of an output image in RenderResult.outputs: the time (an int if it is one), or (time, "l" or "r")."""
    key = int(t) if float(t).is_integer() else t
    return (key, view) if view else key


def _key_order(key) -> tuple:
    """The sort key of _output_key()'s keys: by time, then view."""
    return key if isinstance(key, tuple) else (key, "")


def _read_outputs(workdir: Path) -> tuple[dict, dict]:
    colour: dict = {}
    alpha: dict = {}
    for p in sorted(workdir.iterdir()):
        m = _OUTPUT_RE.match(p.name)
        if not m:
            continue
        key = _output_key(float(m.group(1)), m.group(2))
        (alpha if m.group(3) else colour)[key] = read_pfm(p)
    outputs: dict = {}
    alphas: dict = {}
    for key in sorted(colour, key=_key_order):
        img = colour[key]
        outputs[key] = merge_alpha(img, alpha.get(key))
        if img.ndim == 2:  # (Pf: an Alpha image)
            alphas[key] = img
        elif key in alpha:
            alphas[key] = alpha[key]
    return outputs, alphas


def _isolated(args: list[str], bundle_paths, workdir: Path, timeout: float | None, what: str) -> dict:
    """Run hostDemo's command line args in a worker process (a one-command batch of ofxhost._batch) in workdir,
    with the plug-ins of bundle_paths; returns its record.

    Raises RenderError if the worker crashed or timed out, during the command or before it (a worker that failed to
    start, or hung: the batch's worker events, whose stderr and the worker's own stderr go in the error's stderr).
    """
    from . import _batch
    env = {"OFX_PLUGIN_PATH": os.pathsep.join(plugin_dirs(bundle_paths))}
    rec, *events = _batch.run_batch([_batch.Command(args, cwd=str(workdir), env=env)], timeout=timeout)
    if rec["worker"] is None:  # (no worker ran the command: why is in the events of the workers that didn't)
        starts = [e for e in events if e.get("event") in ("start", "died")]
        timed_out = any(e["timedOut"] for e in starts)
        last = starts[-1]["exitStatus"] if starts else None
        why = "timed out before the command started (the worker's own start limit)" if timed_out else \
            "crashed before the command started" + (f" (exit status {last})" if last is not None else "")
    else:
        timed_out = rec["timedOut"]
        why = f"timed out after {timeout} s" if timed_out else f"crashed (exit status {rec['exitStatus']})"
    if rec["crashed"] or rec["timedOut"]:
        stderr = "".join([rec["stderr"], rec.get("workerStderr", "")] +
                         [f"[worker {e['event']} event, exit status {e['exitStatus']}]\n{e['stderr']}" for e in events])
        raise RenderError(f"{what}: the worker {why}", stdout=rec["stdout"], stderr=stderr, cmd=_python_cmd(args),
                          crashed=not timed_out, timed_out=timed_out)
    return rec


def _python_cmd(args: Sequence[str]) -> list[str]:
    """The argv of an isolated run's command line (what the worker runs, as python -m ofxhost.hostdemo would)."""
    return [sys.executable, "-m", "ofxhost.hostdemo", *args]


def render(bundle_paths, plugin_id: str, context: str = "filter",
           inputs: Mapping[str, Any] | None = None,
           params: Mapping[str, Any] | None = None,
           depth: str = "float",
           frames: Sequence[float] | None = None, scale: float | Sequence[float] | None = None,
           window: Sequence[int] | None = None, query: bool = False,
           extra_args: Sequence[str] = (), check: bool = True,
           components: Mapping[str, str] | None = None, isolate: bool = False,
           timeout: float | None = None) -> RenderResult:
    """Render a plug-in with hostDemo's test host in Python (by default at frames 0 and 1).

    Args:
        bundle_paths: a directory containing .ofx.bundle directories, a bundle path (its parent
            directory is used), or a list of these. They become OFX_PLUGIN_PATH; the standard
            plug-in locations and the plug-in cache are not used.
        plugin_id: the plug-in identifier.
        context: "filter", "general" or "generator" (or their kOfxImageEffectContext* names).
        inputs: clip name -> a NumPy array (H x W, H x W x 1, H x W x 3 or H x W x 4; top-down; at
            pixel 0,0), an Image (positioned at its bounds, with its premultiplication), a
            pathlib.Path or "file:path.pfm", or a hostDemo spec string: "none" (disconnected),
            "default", "solid:r,g,b,a", "ramp", "checker:N", "rod:x1,y1,x2,y2".
        params: parameter name -> value (number, bool, string, or a sequence for multi-dimensional
            parameters), passed as -s name=value; or keys, a mapping {time: value} (numeric
            parameters that animate; hostDemo interpolates linearly), passed as -s name@time=value
            in time order; or None to press a push button (-s name). In order: each one is followed
            by the instance changed action (at the key's time for a key).
        depth: the input clips' depth before the clip preferences: "byte", "short" or "float".
        frames: the times to render (hostDemo's --frames; default 0 and 1).
        scale: the render scale, s or (sx, sy) (a sequence or a NumPy array), in (0,1] (--scale).
            Image inputs are at that scale.
        window: the render window (x1, y1, x2, y2), in pixels at the render scale (--window).
        query: only run the query actions (--query): no output, see .report["renders"].
        extra_args: hostDemo options (inprocess.py's _extra() lists those it takes), and ofxhost's own
            --gpu-no-software (with --gpu=opengl or opencl: no software renderer or OpenCL device that isn't a GPU).
            In this process, also --format ppm|pfm, -o PREFIX and --report FILE (the outputs and the report
            written as hostDemo writes them, relative to the current directory); an isolated run refuses them
            (ValueError): it writes its own.
        check: raise RenderError on a non-zero exit status.
        components: clip name -> "rgb", "alpha" or "rgba" (or the kOfxImageComponent* names): the
            components of that input (its unmapped components; default RGBA; a spec string may also
            end with "#rgb", "#alpha" or "#rgba", as hostDemo's -i, which this overrides); a clip not
            in inputs gets the default pattern.
        isolate: run in a worker process of ofxhost's own (a one-command batch of ofxhost._batch: hostDemo's
            command line of these arguments, in a temporary directory, the images in PFM files), so that a crash
            of the plug-in is a RenderError (and a hang, with a timeout); the result is the same as in this process.
        timeout: with isolate, the command's timeout in seconds (RenderError with timed_out after it); None: no
            timeout, a hang waits forever. It bounds the command: the worker's start and exit have the batch's own
            limits (at least 60 s each), and the stack dump of a timed-out worker takes up to 2 s more.

    Returns:
        The RenderResult: the output images and the report.

    Raises:
        ValueError: a bad argument (a timeout without isolate).
        RenderError: the render failed (with check), its command line is wrong (returncode 1, with hostDemo's
            message in stderr), or, isolated, the worker crashed, timed out or wrote no readable output.
        RuntimeError: in this process, another ofxh host is initialized.
    """
    if timeout is not None and not isolate:
        raise ValueError("timeout needs isolate=True: a render in this process can't be stopped")
    comps = _render_components(depth, components)
    if not isolate:
        from . import inprocess
        return inprocess.render(bundle_paths, plugin_id, context=context, inputs=inputs, params=params, depth=depth,
                                frames=frames, scale=scale, window=window, query=query, extra_args=extra_args,
                                check=check, components=components)
    from .specs import check_extra_args
    check_extra_args(extra_args)  # (ValueError, as in this process)
    own = [a for a in extra_args if a in ("--format", "-o", "--report")]
    if own:
        raise ValueError(f"extra_args {own}: an isolated render writes its own --format pfm, -o and --report "
                         "(render in this process to write the files)")
    given = _given_inputs(inputs, comps)
    with tempfile.TemporaryDirectory(prefix="ofxhost-") as tmp:
        workdir = Path(tmp)
        report_path = workdir / "report.json"
        cmd = ["--no-std-paths", "--no-cache", "--quiet", "--format", "pfm", "--report", str(report_path),
               "-p", plugin_id, "-c", context, "-d", depth, "-o", OUTPUT_PREFIX]
        for i, (clip, value) in enumerate(given.items()):
            # (hostDemo's "#rgb", "#alpha" or "#rgba" suffix; components= overrides the spec's)
            body, suffix = split_components(value) if isinstance(value, str) else (value, None)
            if clip in comps:
                suffix = None if comps[clip] == "rgba" else comps[clip]
            cmd += ["-i", f"{clip}={_hostdemo_input(clip, body, workdir, i)}" + (f"#{suffix}" if suffix else "")]
        cmd += _hostdemo_options(frames, scale, window, query)
        cmd += list(extra_args)
        for name, value in (params or {}).items():
            cmd += _param_args(name, value)

        rec = _isolated(cmd, bundle_paths, workdir, timeout, "the isolated render")
        status, out, err = rec["exitStatus"], rec["stdout"], rec["stderr"]
        cmd = _python_cmd(cmd)
        if check and status != 0:
            raise RenderError(f"the isolated render failed with exit status {status}", returncode=status,
                              stdout=out, stderr=err, cmd=cmd)
        try:
            with open(report_path, encoding="utf-8") as f:
                report = json.load(f)
            outputs, alpha = _read_outputs(workdir)
        except (ValueError, OSError) as e:
            raise RenderError(f"can't read the isolated render's output: {e}", returncode=status, stdout=out,
                              stderr=err, cmd=cmd) from None

    return RenderResult(outputs=outputs, alpha=alpha, report=report, returncode=status, stdout=out, stderr=err,
                        cmd=cmd, images=_images(outputs, report))


def _render_components(depth: str, components: Mapping[str, str] | None) -> dict:
    """render()'s depth and components checked (ValueError): {clip: "rgba", "rgb" or "alpha"}."""
    if depth not in DEPTHS:
        raise ValueError(f"depth {depth!r}: expected one of {DEPTHS}")
    comps = {}
    for clip, c in (components or {}).items():
        if c not in COMPONENTS:
            raise ValueError(f"components of input {clip!r}: {c!r}, expected rgba, rgb or alpha")
        comps[clip] = COMPONENTS[c]
    return comps


def _given_inputs(inputs: Mapping | None, comps: Mapping) -> dict:
    """render()'s inputs, with the default pattern for the clips that only have components."""
    given = dict(inputs or {})
    for clip in comps:
        given.setdefault(clip, "default")
    return given


def _hostdemo_options(frames, scale, window, query: bool) -> list[str]:
    """hostDemo's --frames, --scale, --window and --query options for render()'s arguments."""
    cmd = []
    if frames is not None:
        cmd += ["--frames", ",".join(_format_value(float(f)) for f in frames)]
    if scale is not None:
        cmd += ["--scale", ",".join(_format_value(s) for s in scale_pair(scale))]
    if window is not None:
        cmd += ["--window", ",".join(str(int(v)) for v in window)]
    if query:
        cmd += ["--query"]
    return cmd


def _images(outputs: dict, report: dict) -> dict:
    """outputs -> Image, with the bounds from the report (matched by file name)."""
    bounds = {}
    for r in report.get("renders") or []:
        o = r.get("output")
        if o and o.get("files"):
            bounds[Path(o["files"][0]).name] = tuple(o["bounds"])
    premult = (report.get("clipPreferences") or {}).get("outputPremultiplication")
    images = {}
    for key, pixels in outputs.items():
        t, view = key if isinstance(key, tuple) else (key, "")
        name = f"{OUTPUT_PREFIX}.{_time_name(t)}{view}.pfm"
        images[key] = Image(pixels, bounds.get(name, (0, 0, pixels.shape[1], pixels.shape[0])), premult)
    return images


def write_json(path, doc) -> None:
    """Write a report as hostDemo does (indented, no NaN, a final newline); raises OSError or ValueError."""
    with open(path, "w", encoding="utf-8") as f:
        json.dump(doc, f, indent=2, allow_nan=False)
        f.write("\n")


def _time_name(t: float) -> str:
    """The time as hostDemo writes it in file names (C++ ostream, precision 12)."""
    return f"{float(t):.12g}"


def describe(bundle_paths, plugin_id: str, context: str | None = None, extra_args: Sequence[str] = (),
             isolate: bool = False, timeout: float | None = None) -> dict:
    """hostDemo's --describe JSON of a plug-in: its contexts, clips, parameters and flags.

    Args:
        bundle_paths, plugin_id, extra_args, isolate, timeout: as render().
        context: hostDemo's -c (hostDemo describes every context anyway), or None.

    Returns:
        The JSON, as a dict.

    Raises:
        ValueError: a timeout without isolate.
        RenderError: the description failed (e.g. the plug-in isn't found), or, isolated, the worker crashed or
            timed out.
    """
    if timeout is not None and not isolate:
        raise ValueError("timeout needs isolate=True: a describe in this process can't be stopped")
    if not isolate:
        from . import inprocess
        return inprocess.describe(bundle_paths, plugin_id, context=context, extra_args=extra_args)
    from .specs import check_extra_args
    check_extra_args(extra_args)  # (ValueError, as in this process)
    with tempfile.TemporaryDirectory(prefix="ofxhost-") as tmp:
        workdir = Path(tmp)
        out = workdir / "describe.json"
        cmd = ["--no-std-paths", "--no-cache", "--quiet", "-p", plugin_id]
        if context:
            cmd += ["-c", context]
        cmd += ["--describe", str(out), *extra_args]
        rec = _isolated(cmd, bundle_paths, workdir, timeout, "the isolated describe")
        if rec["exitStatus"] != 0 or not out.is_file():
            raise RenderError(f"the isolated describe failed with exit status {rec['exitStatus']}",
                              returncode=rec["exitStatus"], stdout=rec["stdout"], stderr=rec["stderr"],
                              cmd=_python_cmd(cmd))
        with open(out, encoding="utf-8") as f:
            return json.load(f)
