"""hostDemo's input specs, its number parsing, and the pixels of its test patterns, without ofxh.

The specs are those of its -i option: "ramp", "file:x.pfm@10,20#premult"...

ofxhost.hostdemo parses its command line with them before it imports ofxh, as hostDemo parses its
own before it loads plug-ins; ofxhost.inprocess and ofxhost.graphhost make their input images with
them. A spec may end with a components suffix, "#rgb", "#alpha" or "#rgba" (split_components()).
"""

from __future__ import annotations

import dataclasses
import math
import os
import re
import sys
from collections.abc import Callable, Sequence
from pathlib import Path
from typing import Any, NamedTuple

import numpy as np

from . import Image, _time_name, resolve_file_spec, split_components
from .constants import (kOfxImageComponentAlpha, kOfxImageComponentRGB, kOfxImageComponentRGBA,
                        kOfxImageEffectContextFilter, kOfxImageEffectContextGeneral, kOfxImageEffectContextGenerator)
from .pfm import NONFINITE_UNWRITTEN_BITS, UNWRITTEN_BITS, merge_alpha, read_pfm
from .pixels import check_array, to_rgba
from .rects import INT_MAX, INT_MIN, MAX_IMAGE_PIXELS

__all__ = ["CLIP_LENGTH", "COMPONENTS_EXPECTED", "CONTEXTS", "CONTEXTS_EXPECTED", "HOST_COMPONENTS", "INPUT_FORMS",
           "SCALE_EXPECTED", "WINDOW_EXPECTED", "not_found", "valid_scale", "valid_window", "frame_named_twice", "Spec",
           "SpecError",
           "parse_double", "parse_int", "parse_bool", "parse_n", "parse_host_components", "parse_spec", "array_spec",
           "input_spec", "resolve_spec", "read_file", "pattern", "from_components", "OPENGL_BACKENDS",
           "parse_gpu_renderer", "gpu_renderer_error", "check_extra_args", "EXTRA_VALUE_OPTIONS", "MAX_VIEWS",
           "MAX_VIEW_SIZE", "VIEWS_EXPECTED", "View", "parse_views", "BEGIN_EDIT", "END_EDIT", "DUMP_PARAMS",
           "set_token_error", "THREADS_MAX", "parse_threads", "threads_error"]

CLIP_LENGTH = 1.0  # (hostDemo's OFXHOSTDEMOCLIPLENGTH: the default input is black at t=0, white at t=1)
_MAX_FLOAT32 = 3.4028234663852886e38


# --- numbers, as hostDemo parses them ----------------------------------------------------------

def parse_double(s: str) -> float | None:
    """A finite decimal number, else None, as hostDemo's parseFiniteDouble.

    Only decimal notation (no "nan", "inf", hexadecimal or spaces), and not a number that strtod
    can't represent (ERANGE: an overflow, a subnormal, or an underflow to 0 such as "1e-400").
    """
    if not s or any(c not in "0123456789+-.eE" for c in s):
        return None
    try:
        v = float(s)
    except ValueError:
        return None
    if not math.isfinite(v) or (v != 0 and abs(v) < sys.float_info.min):
        return None
    mantissa = s.lower().partition("e")[0]
    if v == 0 and any(c in "123456789" for c in mantissa):
        return None  # (underflow)
    return v


def parse_int(s: str) -> int | None:
    """A decimal int (32 bits), with an optional sign, else None, as hostDemo's parseInteger."""
    digits = s[1:] if s[:1] in ("+", "-") else s
    if not digits or not (digits.isascii() and digits.isdigit()):
        return None
    v = int(s)
    return v if INT_MIN <= v <= INT_MAX else None


THREADS_MAX = 2**32 - 1  # (the largest unsigned int: setNumThreads()'s argument, ofxh.set_num_threads()'s limit)


def parse_threads(s: str) -> int | None:
    """--threads N: decimal digits, 1 <= N <= THREADS_MAX, else None, as hostDemo."""
    if not s or len(s) > 10 or not (s.isascii() and s.isdigit()):
        return None
    n = int(s)
    return n if 1 <= n <= THREADS_MAX else None


def threads_error(s: str) -> str:
    """hostDemo's message for an invalid --threads value s."""
    return f'Error: invalid thread count "{s}", expected --threads N with 1<=N<={THREADS_MAX}'


def parse_bool(s: str) -> bool | None:
    if s in ("1", "true", "yes", "on"):
        return True
    if s in ("0", "false", "no", "off"):
        return False
    return None


def parse_n(s: str, n: int, parse: Callable[[str], Any]) -> list | None:
    """n comma-separated values, each parsed by parse, else None."""
    v = s.split(",")
    if len(v) != n:
        return None
    r = [parse(x) for x in v]
    return None if any(x is None for x in r) else r


# --- hostDemo's checks of its options (the messages end with these) ---------------------------

# -c: the short and the OFX names of the contexts
CONTEXTS = {"filter": kOfxImageEffectContextFilter, kOfxImageEffectContextFilter: kOfxImageEffectContextFilter,
            "general": kOfxImageEffectContextGeneral, kOfxImageEffectContextGeneral: kOfxImageEffectContextGeneral,
            "generator": kOfxImageEffectContextGenerator,
            kOfxImageEffectContextGenerator: kOfxImageEffectContextGenerator}
CONTEXTS_EXPECTED = "expected filter, general or generator"
SCALE_EXPECTED = "expected s or sx,sy in (0,1]"
# --components: the host's kOfxImageEffectPropSupportedComponents by default (hostDemoHostDescriptor.cpp)
HOST_COMPONENTS = (kOfxImageComponentRGBA, kOfxImageComponentAlpha)
_HOST_COMPONENT_NAMES = {"rgba": kOfxImageComponentRGBA, "rgb": kOfxImageComponentRGB, "alpha": kOfxImageComponentAlpha}
COMPONENTS_EXPECTED = "expected distinct rgba, rgb or alpha, comma-separated"
# -i: the forms of an input spec
INPUT_FORMS = ("Clip=default|solid:r,g,b,a|ramp|checker:N|rod:x1,y1,x2,y2|none|file:rgb.pfm[+alpha.pfm][@x1,y1]"
               "[%x1,y1,x2,y2][~first,last][#premult|#unpremult|#opaque]")
# a file input's "%x1,y1,x2,y2" (kOfxImageClipPropFormat, a Natron extension): hostDemo's refusals
FORMAT_NEEDS_NATRON = "Error: a file input's %x1,y1,x2,y2 format needs a hostDemo built with OFX_EXTENSIONS_NATRON"
FORMAT_CONFLICT = ("Error: a file input's %x1,y1,x2,y2 format can't be used with --ofx14 or --ofx11 (the clip format "
                   "is an extension)")
# hostDemo's --strchoice: its refusals (without the Natron extension, with --ofx14 or --ofx11)
STRCHOICE_NEEDS_NATRON = "Error: --strchoice needs a hostDemo built with OFX_EXTENSIONS_NATRON"
STRCHOICE_CONFLICT = "Error: --strchoice can't be used with --ofx14 or --ofx11 (StrChoice params are OFX 1.5)"
# hostDemo's --gpu-only-in-chain: the same refusals
GPU_ONLY_IN_CHAIN_NEEDS_NATRON = "Error: --gpu-only-in-chain needs a hostDemo built with OFX_EXTENSIONS_NATRON"
GPU_ONLY_IN_CHAIN_CONFLICT = ("Error: --gpu-only-in-chain can't be used with --ofx14 or --ofx11 (the property is an "
                              "extension)")
WINDOW_EXPECTED = ("expected x1,y1,x2,y2 with x1<x2 and y1<y2, at most 1000000 pixels wide or high and 2^28 "
                   "pixels in all")


# --views: the most views (each has its own colour in the default pattern: _VIEW_COLOURS), and the largest W and H
MAX_VIEWS = 7
MAX_VIEW_SIZE = 1000000
VIEWS_EXPECTED = (f"expected name[:WxH],...: 1 to {MAX_VIEWS} distinct names of letters, digits and _, starting with "
                  f"a letter, W and H in [1,{MAX_VIEW_SIZE}]")
_VIEW_NAME = re.compile(r"[A-Za-z][A-Za-z0-9_]*")
# the default pattern's colour in each view with --views (hostDemo's kViewColours): red and cyan (as the
# Vegas builds' default views), then green, magenta, blue, yellow and white
_VIEW_COLOURS = ((1., 0., 0.), (0., 1., 1.), (0., 1., 0.), (1., 0., 1.), (0., 0., 1.), (1., 1., 0.), (1., 1., 1.))


class View(NamedTuple):
    """A view of --views.

    name: its name, also the suffix of the output files after the time. width, height: the canonical size of the
    inputs' RoD in it (0, 0: hostDemo's 768x576).
    """
    name: str
    width: int = 0
    height: int = 0


def parse_views(s: str) -> list[View] | None:
    """--views=name[:WxH],..., as hostDemo's parseViews; None if invalid.

    1 to MAX_VIEWS views with distinct names (ignoring the case: they name the output files), W and H in
    [1, MAX_VIEW_SIZE].
    """
    views: list[View] = []
    for item in s.split(","):
        name, colon, size = item.partition(":")
        if not _VIEW_NAME.fullmatch(name) or name.lower() in (v.name.lower() for v in views):
            return None
        w = h = 0
        if colon:
            ws, x, hs = size.partition("x")
            w, h = parse_int(ws), parse_int(hs)
            if not x or w is None or h is None or not (1 <= w <= MAX_VIEW_SIZE and 1 <= h <= MAX_VIEW_SIZE):
                return None
        views.append(View(name, w, h))
    return views if len(views) <= MAX_VIEWS else None


def parse_host_components(s: str) -> tuple[str, ...] | None:
    """--components c,...: distinct rgba, rgb or alpha, as OFX names in order; None if invalid."""
    comps = tuple(_HOST_COMPONENT_NAMES.get(c) for c in s.split(","))
    return comps if None not in comps and len(set(comps)) == len(comps) else None


def not_found(plugin: str, major: int = -1) -> str:
    """hostDemo's message for a plug-in it doesn't find (major: -1 for any version)."""
    return (f'Error: plug-in "{plugin}"' + (f" with major version {major}" if major >= 0 else "") +
            " not found. Check that OFX_PLUGIN_PATH contains the folder of its .ofx.bundle.")


# hostDemo's -s tokens (a parameter name doesn't start with "@"): the instance edit actions, and a checkpoint of the
# parameter states in the report
BEGIN_EDIT, END_EDIT, DUMP_PARAMS = "@begin-edit", "@end-edit", "@dump-params"


def set_token_error(assignments: Sequence[str]) -> str:
    """hostDemo's checkSetTokens(): the -s tokens of assignments, checked as hostDemo checks them.

    Args:
        assignments: the -s values, in order (those that don't start with "@" are parameters).

    Returns:
        hostDemo's message for the first token that is unknown, or opens an edit while one is open, or closes one
        without one (hostDemo has one editor); "" if there is none.
    """
    editing = False
    for a in assignments:
        if not a.startswith("@"):
            continue
        if a == BEGIN_EDIT:
            if editing:
                return "Error: -s @begin-edit: an instance edit is already open (hostDemo has one editor)"
            editing = True
        elif a == END_EDIT:
            if not editing:
                return "Error: -s @end-edit: no instance edit is open (-s @begin-edit opens one)"
            editing = False
        elif a != DUMP_PARAMS:
            return f'Error: unknown -s token "{a}", expected @begin-edit, @end-edit or @dump-params'
    return ""


def valid_scale(s: Sequence[float]) -> bool:
    """--scale sx,sy: both in (0,1]."""
    return all(0. < x <= 1. for x in s)


def valid_window(w: Sequence[int] | None) -> bool:
    """--window x1,y1,x2,y2: not empty, and at most 1000000 pixels wide or high and MAX_IMAGE_PIXELS in all."""
    return bool(w) and len(w) == 4 and w[0] < w[2] and w[1] < w[3] and w[2] - w[0] <= 1000000 and \
        w[3] - w[1] <= 1000000 and (w[2] - w[0]) * (w[3] - w[1]) <= MAX_IMAGE_PIXELS


def frame_named_twice(frames: Sequence[float]) -> str | None:
    """The first time of frames that another one has to 12 significant digits (the output file names)."""
    names: set = set()
    for f in frames:
        n = _time_name(f)
        if n in names:
            return n
        names.add(n)
    return None


# --- the input specs ---------------------------------------------------------------------------

class SpecError(ValueError):
    """An input spec that hostDemo refuses, with hostDemo's message."""


@dataclasses.dataclass
class Spec:
    """What an input clip contains (hostDemo's InputSpec).

    type: default, none, ramp, checker, solid, file or rod. text: the spec, for the report.
    data (file): H x W x 4 RGBA, bottom-up, float (PF: alpha 1 or the alpha file's; Pf: v, v, v, v).
    file_x, file_y: the file's position, in pixels at the render scale. format (file): the clip's format
    ("%x1,y1,x2,y2", in pixels at scale 1; None: the file's bounds, file_format()). frame_range (any type but
    none): the clip's frame range ("~first,last"; None: hostDemo's, 0 to 25). premult (file): premult,
    unpremult, opaque or None. scale: the render scale. components: what is connected to the clip
    (rgba, rgb or alpha: a "#rgb" suffix...).
    """
    type: str = "default"
    text: str = "default"
    colour: tuple = (0., 0., 0., 0.)
    rod: tuple = (0., 0., 0., 0.)
    checker: int = 16
    data: Any = None
    file_x: int = 0
    file_y: int = 0
    format: tuple[int, int, int, int] | None = None
    frame_range: tuple[float, float] | None = None
    premult: str | None = None
    scale: tuple = (1., 1.)
    components: str = "rgba"

    def file_format(self) -> tuple:
        """A file input's format: its "%x1,y1,x2,y2", else its pixel bounds at scale 1."""
        if self.format is not None:
            return self.format
        h, w = self.data.shape[:2]
        return (math.floor(self.file_x / self.scale[0]), math.floor(self.file_y / self.scale[1]),
                math.ceil((self.file_x + w) / self.scale[0]), math.ceil((self.file_y + h) / self.scale[1]))

    def file_rod(self, par: float) -> tuple:
        """A file input's RoD, in canonical coordinates (par: the clip's pixel aspect ratio)."""
        h, w = self.data.shape[:2]
        return (self.file_x / self.scale[0] * par, self.file_y / self.scale[1],
                (self.file_x + w) / self.scale[0] * par, (self.file_y + h) / self.scale[1])


def read_file(path: str, nonfinite: bool = False) -> np.ndarray:
    """hostDemo's readPFM.

    A little-endian PFM with finite values (nonfinite, hostDemo --nonfinite-inputs: inf and NaN too, see
    pfm.parse_pfm()), as a bottom-up float32 array (H x W x 3, or H x W for Pf). Raises SpecError with hostDemo's
    message.
    """
    try:
        return read_pfm(path, strict=True, nonfinite=nonfinite)[::-1]
    except OSError:
        raise SpecError(f"cannot open {path}") from None
    except ValueError as e:
        raise SpecError(str(e)) from None


def _split_frame_range(s: str) -> tuple[str, tuple[float, float] | None]:
    """hostDemo's parseFrameRange: a trailing "~first,last" of s, if what follows the last "~" is two finite numbers.

    Returns s without it and the range, or s and None. Raises SpecError if first>last.
    """
    tilde = s.rfind("~")
    r = parse_n(s[tilde + 1:], 2, parse_double) if tilde >= 0 else None
    if not r:
        return s, None
    if r[1] < r[0]:
        raise SpecError("invalid frame range, expected ~first,last with first<=last")
    return s[:tilde], (r[0], r[1])


def _file_spec(s: str, nonfinite: bool) -> Spec:
    """A "file:rgb.pfm[+alpha.pfm][@x1,y1][%x1,y1,x2,y2][~first,last][#premult|#unpremult|#opaque]" spec."""
    path = s[5:]
    premult = None
    hash_ = path.rfind("#")
    if hash_ >= 0 and path[hash_ + 1:] in ("premult", "unpremult", "opaque"):
        premult = path[hash_ + 1:]
        path = path[:hash_]
    # "~first,last": the frame range (as for "@x1,y1", anything else is part of the file name)
    path, frame_range = _split_frame_range(path)
    # "%x1,y1,x2,y2": the format, if what follows the last "%" is four integers (else part of the file name)
    fmt = None
    pct = path.rfind("%")
    if pct >= 0:
        v = [parse_int(x) for x in path[pct + 1:].split(",")]
        if len(v) == 4 and None not in v:
            if (v[2] <= v[0] or v[3] <= v[1] or v[0] < -1000000 or v[1] < -1000000 or v[2] > 1000000
                    or v[3] > 1000000):
                raise SpecError("invalid format, expected %x1,y1,x2,y2 with x1<x2 and y1<y2, within [-1000000,1000000]")
            fmt = tuple(v)
            path = path[:pct]
    fx = fy = 0
    at = path.rfind("@")
    if at >= 0:
        x1, comma, y1 = path[at + 1:].partition(",")
        px, py = (parse_int(x1), parse_int(y1)) if comma else (None, None)
        if px is not None and py is not None:
            fx, fy = px, py
            if not (-1000000 <= fx <= 1000000 and -1000000 <= fy <= 1000000):
                raise SpecError("file position out of range")
            path = path[:at]
    alpha_path = ""
    plus = path.rfind(".pfm+")
    if plus >= 0:
        alpha_path = path[plus + 5:]
        path = path[:plus + 4]
    if not path:
        raise SpecError("no file name")
    rgb = read_file(path, nonfinite)
    alpha = None
    if alpha_path:
        alpha = read_file(alpha_path, nonfinite)
        if rgb.ndim != 3 or alpha.ndim != 2 or alpha.shape != rgb.shape[:2]:
            raise SpecError(f"{alpha_path}: the alpha file must be a Pf file of the size of a PF file")
    return Spec(type="file", text=s, data=to_rgba(merge_alpha(rgb, alpha)), file_x=fx, file_y=fy, format=fmt,
                frame_range=frame_range, premult=premult)


def parse_spec(s: str, nonfinite: bool = False) -> Spec:
    """hostDemo's parseInputSpec, without the components suffix. Raises SpecError.

    nonfinite: hostDemo --nonfinite-inputs (the files may hold inf and NaN values, see read_file()).
    """
    if s.startswith("file:"):
        return _file_spec(s, nonfinite)
    # "~first,last" after the other specs (a file: spec parses its own, before "#premult")
    body, frame_range = _split_frame_range(s)
    spec = _parse_spec_body(body)
    if frame_range is not None:
        if spec.type == "none":
            raise SpecError("none has no ~first,last frame range (see --unconnected-frame-range)")
        spec.text, spec.frame_range = s, frame_range
    return spec


def _parse_spec_body(s: str) -> Spec:
    """parse_spec() of a spec other than file:, without its frame range."""
    if s in ("default", "none", "ramp"):
        return Spec(type=s, text=s)
    if s.startswith("rod:"):
        v = [parse_double(x) for x in s[4:].split(",")]
        if len(v) != 4 or any(x is None for x in v) or v[2] < v[0] or v[3] < v[1]:
            raise SpecError("invalid RoD, expected rod:x1,y1,x2,y2 with x1<=x2 and y1<=y2")
        return Spec(type="rod", text=s, rod=tuple(v))
    if s.startswith("checker:"):
        n = parse_int(s[8:])
        if n is None or n < 1 or n > 1000000:
            raise SpecError("invalid checker size")
        return Spec(type="checker", text=s, checker=n)
    if s.startswith("solid:"):
        v = s[6:].split(",")
        if len(v) != 4:
            raise SpecError("solid takes 4 values")
        c = [parse_double(x) for x in v]
        if any(x is None or abs(x) > _MAX_FLOAT32 for x in c):
            raise SpecError("invalid number")
        return Spec(type="solid", text=s, colour=tuple(c))
    raise SpecError("unknown input type")


def array_spec(clip: str, value: Any) -> Spec:
    """An array or an ofxhost.Image input.

    What an isolated render writes to PFM files, with the same checks and errors (ValueError).
    """
    bounds = premult = None
    if isinstance(value, Image):
        value, bounds, premult = value.pixels, value.bounds, value.premult
    a, origin, p = check_array(clip, value, bounds, premult)
    h, w = a.shape[:2]
    text = f"array:{w}x{h}x{1 if a.ndim == 2 else a.shape[2]}"
    fx, fy = origin or (0, 0)
    if origin is not None:
        text += f"@{fx},{fy}"
    if p is not None:
        text += "#" + p
    return Spec(type="file", text=text, data=to_rgba(np.ascontiguousarray(a[::-1])), file_x=fx, file_y=fy, premult=p)


def input_spec(clip: str, value: Any, components: str | None = None, resolve: bool = True,
               base: str | os.PathLike | None = None, nonfinite: bool = False) -> Spec:
    """An input of ofxhost.render().

    Args:
        clip: the clip name.
        value: an array, an ofxhost.Image, a path, or a hostDemo spec string, with an optional
            components suffix ("ramp#rgb").
        components: "rgba", "rgb" or "alpha" (render(components=...)): overrides the suffix.
        resolve: make a "file:" spec's paths absolute (False: relative to the current directory,
            as hostDemo reads them).
        base: the directory that relative paths are relative to (None: the current directory).
        nonfinite: hostDemo --nonfinite-inputs (see parse_spec()).

    Returns:
        The Spec. Raises SpecError for a bad spec string, ValueError for a bad array.
    """
    suffix = None
    if isinstance(value, os.PathLike):
        spec = parse_spec("file:" + str((Path(base if base is not None else os.getcwd()) / value).resolve()))
    elif isinstance(value, str):
        text = value
        value, suffix = split_components(value)
        spec = parse_spec(resolve_file_spec(value, base) if resolve and value.startswith("file:") else value, nonfinite)
        spec.text = text
    else:
        spec = array_spec(clip, value)
    spec.components = components or suffix or "rgba"
    return spec


def resolve_spec(spec: str, base: str | os.PathLike | None = None) -> str:
    """resolve_file_spec() of a "file:" spec, keeping a components suffix.

    base: the directory the paths are relative to (default: the current directory).
    """
    body, comps = split_components(spec)
    return resolve_file_spec(body, base) + ("#" + comps if comps else "")


# --- the pixels of the inputs ------------------------------------------------------------------

# 5x3 bitmaps of the digits 0..9 and the period (hostDemoClipInstance.cpp)
_DIGITS = np.array([
    [[0, 1, 0], [1, 0, 1], [1, 0, 1], [1, 0, 1], [0, 1, 0]],
    [[0, 1, 0], [1, 1, 0], [0, 1, 0], [0, 1, 0], [0, 1, 0]],
    [[0, 1, 0], [1, 0, 1], [0, 0, 1], [0, 1, 0], [1, 1, 1]],
    [[1, 1, 0], [0, 0, 1], [0, 1, 1], [0, 0, 1], [1, 1, 0]],
    [[0, 1, 0], [1, 0, 0], [1, 0, 1], [1, 1, 1], [0, 0, 1]],
    [[1, 1, 1], [1, 0, 0], [1, 1, 0], [0, 0, 1], [1, 1, 0]],
    [[0, 1, 1], [1, 0, 0], [1, 1, 0], [1, 0, 1], [0, 1, 0]],
    [[1, 1, 1], [0, 0, 1], [0, 1, 0], [0, 1, 1], [0, 1, 0]],
    [[0, 1, 0], [1, 0, 1], [0, 1, 0], [1, 0, 1], [0, 1, 0]],
    [[0, 1, 0], [1, 0, 1], [0, 1, 1], [0, 0, 1], [1, 1, 0]],
    [[0, 0, 0], [0, 0, 0], [0, 0, 0], [0, 0, 0], [0, 1, 0]]], dtype=bool)


def _text_mask(time: float, view: int, px: np.ndarray, py: np.ndarray) -> np.ndarray:
    """textPixel: the pixels (h, w) of the time and view drawn by the default pattern."""
    at = abs(time)
    s = 5
    glyphs = (((int(at) // 10) % 10, 50, 50), (int(at) % 10, 70, 50), (10, 90, 50),
              (int(at * 10) % 10, 110, 50), (abs(view) % 10, 50, 90))
    m = np.zeros((py.size, px.size), bool)
    for d, x0, y0 in glyphs:
        i = (px - x0) // s
        j = (py - y0) // s
        vx = (px >= x0) & (i < 3)
        vy = (py >= y0) & (j < 5)
        if vx.any() and vy.any():
            m[np.ix_(vy, vx)] |= _DIGITS[d][j[vy]][:, i[vx]]
    return m


def pattern(spec: Spec, time: float, view: int, b: Sequence[int], rod_px: Sequence[int], rs: Sequence[float], *,
            vegas: bool = False, view_count: int = 0) -> np.ndarray:
    """An input's pixels, as hostDemo's evalPattern at the pixel centres.

    Args:
        spec: the input.
        time, view: what the plug-in fetches.
        b: the pixel bounds of the image, at the render scale rs.
        rod_px: the input's RoD in pixels (the ramp spans its width).
        rs: the render scale (sx, sy).
        vegas: the Vegas extension's default pattern (view 0 red, view 1 cyan).
        view_count: with --views, the number of views: the default pattern has the colour of its view
            (_VIEW_COLOURS), black for an index that isn't one of them (0: no view colours).

    Returns:
        H x W x 4, float64, unpremultiplied RGBA, bottom-up (may be read-only).
    """
    X = (np.arange(b[0], b[2], dtype=np.float64) + 0.5) / rs[0]
    Y = (np.arange(b[1], b[3], dtype=np.float64) + 0.5) / rs[1]
    h, w = Y.size, X.size
    t = spec.type
    if t == "solid":
        return np.broadcast_to(np.array(spec.colour, np.float64), (h, w, 4))
    if t == "ramp":
        W = (rod_px[2] - rod_px[0]) / rs[0]
        v = X / W if W > 0 else np.zeros_like(X)
        return np.broadcast_to(v[None, :, None], (h, w, 4))
    if t == "checker":
        i = np.floor(X / spec.checker).astype(np.int64)
        j = np.floor(Y / spec.checker).astype(np.int64)
        v = ((i[None, :] + j[:, None]) % 2 != 0).astype(np.float64)
        return np.broadcast_to(v[:, :, None], (h, w, 4))
    if t == "file":
        fh, fw = spec.data.shape[:2]
        fx = np.floor(X * spec.scale[0]) - spec.file_x
        fy = np.floor(Y * spec.scale[1]) - spec.file_y
        vx = (fx >= 0) & (fx < fw)
        vy = (fy >= 0) & (fy < fh)
        out = np.zeros((h, w, 4), np.float64)
        if vx.any() and vy.any():
            # (quietly: with --nonfinite-inputs, numpy warns when it quiets a signalling NaN, as C++'s cast does)
            with np.errstate(invalid="ignore"):
                out[np.ix_(vy, vx)] = spec.data[fy[vy].astype(np.intp)][:, fx[vx].astype(np.intp)]
        return out
    if t == "rod":
        return np.zeros((h, w, 4), np.float64)
    # the default pattern: the value grows with time (clamped only in integer images), the time and
    # the view drawn in the reverse colour
    v = np.full((h, w), time / CLIP_LENGTH, np.float64)
    m = _text_mask(time, view, np.floor(X).astype(np.int64), np.floor(Y).astype(np.int64))
    v0 = time / CLIP_LENGTH
    v[m] = 1. - v0 if v0 <= 1. else 0.
    out = np.empty((h, w, 4), np.float64)
    if view_count:
        colour = _VIEW_COLOURS[view] if 0 <= view < view_count else (0., 0., 0.)
        for c in range(3):
            out[..., c] = v * colour[c]
    elif vegas:
        out[..., 0] = v if view == 0 else 0.
        out[..., 1] = v if view == 1 else 0.
        out[..., 2] = v if view == 1 else 0.
    else:
        out[..., 0] = out[..., 1] = out[..., 2] = v
    out[..., 3] = 1.
    return out


def from_components(rgba: np.ndarray, components: str) -> np.ndarray:
    """An RGBA pattern as an input of these components gives it, as RGBA.

    RGB is opaque (alpha 1), Alpha is (a, a, a, a), as hostDemo's Pf files; RGBA unchanged.
    """
    if components == "rgb":
        out = np.array(rgba, np.float64)
        out[..., 3] = 1.
        return out
    if components == "alpha":
        return np.repeat(np.asarray(rgba, np.float64)[..., 3:4], 4, axis=2)
    return rgba


# the OpenGL backends of openfx::HostSupportOpenGL (GL::backendName()), on every platform
OPENGL_BACKENDS = ("egl-surfaceless", "egl-device", "cgl", "wgl", "glx")


def parse_gpu_renderer(text: str) -> tuple[str, int] | None:
    """A renderer as BACKEND:ID (e.g. "egl-device:0", "cgl:16940800", "glx:-1"): (backend, id).

    As hostDemo's --gpu-renderer: BACKEND is one of OPENGL_BACKENDS, ID a decimal int (optional sign).

    Returns:
        (backend, id), or None if text isn't BACKEND:ID (gpu_renderer_error() is the message).
    """
    backend, sep, renderer_id = text.rpartition(":")
    digits = renderer_id[1:] if renderer_id[:1] in ("+", "-") else renderer_id
    if not sep or backend not in OPENGL_BACKENDS or not (digits.isascii() and digits.isdigit()):
        return None
    value = int(renderer_id)
    if not INT_MIN <= value <= INT_MAX:
        return None
    return backend, value


def gpu_renderer_error(text: str) -> str:
    """The message of a --gpu-renderer that isn't BACKEND:ID (hostDemo's)."""
    return f"'{text}': expected BACKEND:ID (see --gpu-renderers)"


# (GPU_NAMES, gpu_float_output_clear_bits(), parse_gpu_flag(), parse_gpu_device(), gpu_device_error(),
# gpu_option_error(), gpu_build_error() and gpu_init_options(), gpu_made() and gpu_option(): ofxhost's own, not in
# __all__)

# the APIs of --gpu besides OpenGL, with their names in hostDemo's messages: OFX 1.5 render, not with --ofx14 or --ofx11
GPU_NAMES = {"opencl": "OpenCL", "metal": "Metal", "cuda": "CUDA"}


def gpu_float_output_clear_bits(gpu: str, nonfinite_inputs: bool) -> int:
    """The bits that the float outputs of the GPU renders start with (ofxh.init(gpu_float_output_clear_bits=...)).

    With a GPU (gpu "opengl" or one of GPU_NAMES), the NaN that the CPU renders' outputs are filled with, so that the
    pixels a GPU render leaves unwritten show too: NONFINITE_UNWRITTEN_BITS with hostDemo's --nonfinite-inputs, else
    UNWRITTEN_BITS. 0 without a GPU (the value is then unused).
    """
    if gpu != "opengl" and gpu not in GPU_NAMES:
        return 0
    return NONFINITE_UNWRITTEN_BITS if nonfinite_inputs else UNWRITTEN_BITS


def parse_gpu_flag(arg: str) -> str | None:
    """hostDemo's --gpu=MODE: "opengl", "opencl", "metal" or "cuda", "" for --gpu=cpu, None if arg isn't one."""
    if arg not in ("--gpu=opengl", "--gpu=opencl", "--gpu=metal", "--gpu=cuda", "--gpu=cpu"):
        return None
    return "" if arg == "--gpu=cpu" else arg[len("--gpu="):]


# the hostDemo options of render()'s and describe()'s extra_args: those without a value, and those with one
_EXTRA_FLAGS = ("--ofx14", "--no-normalised-defaults", "--allow-unwritten", "--quiet", "--no-cache", "--no-std-paths",
                "--gpu-no-software", "--strchoice", "--setable-fielding", "--gpu-only-in-chain")
EXTRA_VALUE_OPTIONS = ("-m", "-s", "--format", "-o", "--report", "--components", "--threads", "--field-order",
                       "--field-to-render")

# --field-order Clip=none|lower|upper and --field-to-render none|both|lower|upper (short names, as hostDemo takes them)
FIELDS_TO_RENDER = ("none", "both", "lower", "upper")
FIELD_ORDERS = ("none", "lower", "upper")


def field_order_arg(value: str, orders: dict) -> str | None:
    """--field-order Clip=none|lower|upper, into orders (clip: short name); the error, as hostDemo's, or None."""
    clip, eq, order = value.partition("=")
    if not clip or not eq or order not in FIELD_ORDERS:
        return f'Error: invalid field order "{value}", expected Clip=none|lower|upper'
    if clip in orders:
        return f'Error: input clip "{clip}" given twice (--field-order)'
    orders[clip] = order
    return None


def field_to_render_error(value: str) -> str | None:
    """--field-to-render none|both|lower|upper: the error, as hostDemo's, or None."""
    if value not in FIELDS_TO_RENDER:
        return f'Error: invalid field to render "{value}", expected none, both, lower or upper'
    return None


def check_extra_args(extra_args: Sequence[str]) -> None:
    """Refuse (ValueError) the options of extra_args that ofxhost.render() and describe() don't take, in this process
    and isolated alike: they take --ofx14, --no-normalised-defaults, --allow-unwritten, --strchoice,
    --setable-fielding, --gpu-only-in-chain, -m MAJOR, -s ASSIGNMENT, --format ppm|pfm, -o PREFIX, --report FILE,
    --components C,..., --threads N, --field-order CLIP=VALUE, --field-to-render VALUE, --gpu=MODE,
    --gpu-renderer=BACKEND:ID and --gpu-no-software (and the no-ops --quiet, --no-cache, --no-std-paths). Only the
    names are checked here (the values are checked where they are parsed, as hostDemo checks them)."""
    args = list(extra_args)
    i = 0
    while i < len(args):
        a = args[i]
        if a in EXTRA_VALUE_OPTIONS and i + 1 < len(args):
            i += 2
            continue
        if not (a in _EXTRA_FLAGS or parse_gpu_flag(a) is not None or a.startswith("--gpu-renderer=")):
            raise ValueError(f"extra_args {a!r}: not supported by ofxhost.render() and describe() (supported: "
                             "--ofx14, --no-normalised-defaults, --allow-unwritten, --strchoice, "
                             "--setable-fielding, --gpu-only-in-chain, -m MAJOR, "
                             "-s ASSIGNMENT, --format ppm|pfm, -o PREFIX, --report FILE, --components C,..., "
                             "--threads N, --field-order CLIP=VALUE, --field-to-render VALUE, --gpu=MODE, "
                             "--gpu-renderer=BACKEND:ID, --gpu-no-software)")
        i += 1


def parse_gpu_device(gpu: str, text: str) -> tuple[int, int] | int | None:
    """A device of the API gpu, as --gpu-devices lists it: what ofxh.init() takes to choose it.

    Args:
        gpu: "opencl", "metal" or "cuda".
        text: OpenCL: PLATFORM:DEVICE; Metal and CUDA: INDEX (decimal, >= 0).

    Returns:
        (platform, device) for opencl_device, or the index for metal_device or cuda_device; None if text isn't
        one (gpu_device_error() is the message), or gpu isn't one of those APIs.
    """
    parts = text.split(":") if gpu == "opencl" else [text] if gpu in GPU_NAMES else []
    if len(parts) != (2 if gpu == "opencl" else 1) or \
            not all(p.isascii() and p.isdigit() and int(p) <= INT_MAX for p in parts):
        return None
    values = tuple(int(p) for p in parts)
    return values if gpu == "opencl" else values[0]


def gpu_device_error(gpu: str, text: str) -> str:
    """The message of a --gpu-device that isn't a device of the API gpu (parse_gpu_device())."""
    return f"'{text}': expected {'PLATFORM:DEVICE' if gpu == 'opencl' else 'INDEX'} (see --gpu-devices)"


def gpu_option_error(gpu: str, gpu_renderer: str = "", ofx14: bool = False, accept_software: bool = True,
                     gpu_device: str = "") -> str:
    """hostDemo's usage error of its GPU options, as it checks them, and of ofxhost's --gpu-no-software.

    Args:
        gpu: --gpu=opengl, opencl, metal or cuda: "opengl"... ("" for none, or --gpu=cpu).
        gpu_renderer: --gpu-renderer=BACKEND:ID ("" for none).
        ofx14: --ofx14 or --ofx11 (a profile without the OFX 1.5 GPU APIs).
        accept_software: False for --gpu-no-software (ofxhost's own: hostDemo has no such option).
        gpu_device: the graph host's --gpu-device=ID ("" for none; hostDemo and ofxhost.hostdemo have no such
            option: they take the default device).

    Returns:
        The message of the first error ("Error: ..."), or "" if there is none.
    """
    if not accept_software and gpu not in ("opengl", "opencl"):
        return "Error: --gpu-no-software needs --gpu=opengl or --gpu=opencl (Metal and CUDA devices are GPUs)"
    if gpu_renderer and gpu != "opengl":
        return "Error: --gpu-renderer needs --gpu=opengl"
    if gpu_renderer and parse_gpu_renderer(gpu_renderer) is None:
        return f"Error: --gpu-renderer: {gpu_renderer_error(gpu_renderer)}"
    if gpu_device and gpu not in GPU_NAMES:
        return "Error: --gpu-device needs --gpu=opencl, --gpu=metal or --gpu=cuda (OpenGL's: --gpu-renderer)"
    if gpu_device and parse_gpu_device(gpu, gpu_device) is None:
        return f"Error: --gpu-device: {gpu_device_error(gpu, gpu_device)}"
    if ofx14 and gpu in GPU_NAMES:
        return f"Error: --gpu={gpu} can't be used with --ofx14 or --ofx11 ({GPU_NAMES[gpu]} render is OFX 1.5)"
    return ""


def gpu_build_error(gpu: str, build_config: dict) -> str:
    """The error of --gpu=gpu where ofxh (its build_config) was built without that API; "" if it wasn't, or no gpu.

    (hostDemo's message names its own build: "hostDemo was built without".)
    """
    option = f"OFX_HOSTSUPPORT_{gpu.upper()}"
    return f"Error: --gpu={gpu}: ofxh was built without {option}" if gpu and not build_config.get(option) else ""


def gpu_init_options(gpu: str, gpu_renderer: str = "", gpu_device: str = "", accept_software: bool = True) -> dict:
    """The ofxh.init() arguments of GPU options that gpu_option_error() accepts ({} without gpu, or for a gpu that
    isn't one of the APIs, e.g. hostDemo's "cpu", as gpu_made() and gpu_option()).

    For example {"opengl": True, "opengl_backends": ["egl-device"], "opengl_renderer": 0} for --gpu=opengl
    --gpu-renderer=egl-device:0, {"opencl": True, "opencl_device": (0, 1), "opencl_accept_software": False} for
    --gpu=opencl --gpu-device=0:1 --gpu-no-software.
    """
    if gpu != "opengl" and gpu not in GPU_NAMES:
        return {}
    options: dict = {gpu: True}
    if gpu_renderer:
        backend, renderer_id = parse_gpu_renderer(gpu_renderer)
        options.update(opengl_backends=[backend], opengl_renderer=renderer_id)
    if gpu_device:
        options[f"{gpu}_device"] = parse_gpu_device(gpu, gpu_device)
    if not accept_software and gpu in ("opengl", "opencl"):
        options[f"{gpu}_accept_software"] = False
    return options


def gpu_made(ofxh, gpu: str) -> dict | None:
    """What ofxh.init() made for the GPU API gpu: ofxh (the module)'s opengl_context(), or opencl_device(),
    metal_device() or cuda_device() (a dict, {"error": why} if it made none); None for a gpu that isn't one of the
    APIs, or without init(<gpu>=True)."""
    if gpu == "opengl":
        return ofxh.opengl_context()
    return getattr(ofxh, f"{gpu}_device")() if gpu in GPU_NAMES else None


def gpu_option(inst, gpu: str) -> dict:
    """The GPU option of the instance's actions with the GPU API gpu, {} if it doesn't render with it.

    From ofxh's render_mode() (HostSupport's choice of the render, from the plug-in's and the host's support
    properties and ImageEffect::canRenderOnCPU()): {"opengl": True}, {"opencl": "buffers"} or "images",
    {"metal": "buffers"} or "textures", {"cuda": True}; {} for "cpu" and "none", and for a gpu that isn't one
    of the APIs ("": no GPU API).
    """
    if gpu != "opengl" and gpu not in GPU_NAMES:
        return {}
    mode = inst.render_mode() if gpu == "opengl" else inst.render_mode(**{gpu: True})
    if mode == gpu:  # ("opengl", "cuda")
        return {gpu: True}
    return {gpu: mode[len(gpu) + 1:]} if mode.startswith(gpu + "-") else {}
