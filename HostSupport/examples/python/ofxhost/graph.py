"""Plug-in instance graphs: build a DAG of nodes, save it to JSON or load it; ofxhost.graphhost runs them.

A Node is a plug-in instance: its plug-in (and version), context, parameters, and inputs. An input
is another Node, a Files image sequence, or anything ofxhost.render() takes. A Graph names the
nodes, says which ones are its outputs (and the files they are written to), and holds the project
and render settings. README.md describes the JSON format ("ofxhost.graph", version 1).

    src = Node("net.sf.openfx.invertPlugin", inputs={"Source": "ramp"})
    out = Node("net.sf.openfx.basicPlugin", "general", {"scale": Keys({0: 1., 10: 2.})},
               inputs={"Source": src, "Mask": src})
    g = Graph.of(out, frames=[0, 1])           # names the nodes; outputs {"basicPlugin": None}
    g.save("graph.json")                       # load("graph.json") gives an equivalent graph

A graph is like a script: it chooses the plug-ins that run, with their parameters, and the files
it reads and writes, anywhere the user can. Run only the graphs you trust.
"""

from __future__ import annotations

import dataclasses
import json
import math
import numbers
import os
from collections.abc import Mapping, Sequence
from typing import Any

import numpy as np

from . import DEPTHS, split_components
from .rects import scale_pair
from .specs import GPU_NAMES, gpu_option_error, parse_gpu_device, parse_gpu_flag, parse_gpu_renderer, resolve_spec

__all__ = ["Node", "Keys", "Files", "FilePath", "Project", "Gpu", "Graph", "topological_order", "load", "loads", "stem",
           "json_value", "keys_of", "SCHEMA", "SCHEMA_VERSION"]

SCHEMA = "ofxhost.graph"
SCHEMA_VERSION = 1


@dataclasses.dataclass(eq=False)  # nodes are compared by identity
class Node:
    """A plug-in instance.

    The plug-in, its context, its parameter values, its input clips' sources, its name in the graph and the
    plug-in's (major, minor) version (None: the latest).
    """
    plugin: str
    context: str = "filter"
    params: dict = dataclasses.field(default_factory=dict)  # name -> value | Keys | {time: value} | None (press)
    inputs: dict = dataclasses.field(default_factory=dict)  # clip -> Node | Files | render() input
    name: str = ""
    version: tuple | None = None  # (major, minor) of the plug-in; None: the latest

    def __repr__(self) -> str:
        return f"Node({self.name or self.plugin!r})"


@dataclasses.dataclass
class Keys:
    """The keys of an animated parameter, {time: value}.

    A plain {time: value} dict in Node.params means the same. They are interpolated as hostDemo and ofxh do:
    linearly, rounded for integers, held for booleans and choices.
    """
    values: dict

    def __post_init__(self):
        if not self.values:
            raise ValueError("Keys: no keys")


_PREMULTS = ("premult", "unpremult", "opaque")


@dataclasses.dataclass(frozen=True)
class Files:
    """An input read from image files.

    A file name pattern (ofxhost.sequences: "in.####.pfm"), one file per frame, or a still image (the same at all
    times). Relative to the graph's directory. A "#premult", "#unpremult" or "#opaque" suffix gives the
    premultiplication of the files (default: unpremultiplied, as hostDemo's file inputs); then a "#rgb", "#alpha" or
    "#rgba" suffix the components they give the clip (its unmapped components, default RGBA: an RGB file is opaque
    RGBA, a grey one r = g = b = a), e.g. "in.####.pfm#rgb", "matte.pfm#premult#alpha".
    """
    pattern: str

    def split(self) -> tuple[str, str | None]:
        """(the file name pattern, the premultiplication suffix or None), without the components."""
        pattern = split_components(self.pattern)[0]
        head, sep, tail = pattern.rpartition("#")
        return (head, tail) if sep and tail in _PREMULTS else (pattern, None)

    @property
    def components(self) -> str:
        """The components suffix: "rgb", "alpha", or "rgba" (the default)."""
        return split_components(self.pattern)[1] or "rgba"


class FilePath(str):
    """The value of a file parameter ({"file": path} in the JSON).

    A path, or a file name pattern, relative to the graph's directory; save() rewrites it as it does
    the file inputs.
    """

    def __repr__(self) -> str:
        return f"FilePath({str.__repr__(self)})"


def stem(plugin_id: str) -> str:
    """A node name from a plug-in id: its last component ("net.sf.openfx.invertPlugin": "invertPlugin")."""
    return plugin_id.replace(":", ".").split(".")[-1] or "node"


def _rebase(p: str, src: str | None, dst: str | None) -> str:
    """A path of a graph whose base is src (None: the current directory), for one whose base is dst.

    The same if it is empty or absolute or the bases are the same, else relative to dst, or absolute
    if there is no relative path (another drive).
    """
    if not p or dst is None or os.path.isabs(p):  # (an empty path stays empty: "no file")
        return p
    src = os.path.abspath(src or os.getcwd())
    if src == os.path.abspath(dst):
        return p
    full = os.path.normpath(os.path.join(src, p))
    try:
        return os.path.relpath(full, dst)
    except ValueError:
        return full


@dataclasses.dataclass
class Project:
    """The project of the sample host (ofxhost.graphhost); the defaults are hostDemo's.

    frame_range is the first and last frames (the timeline bounds).
    """
    size: tuple = (768., 576.)
    offset: tuple = (0., 0.)
    pixel_aspect_ratio: float = 768. / 720.
    frame_rate: float = 25.
    frame_range: tuple = (0., 24.)

    def to_json(self) -> dict:
        return {"size": [float(v) for v in self.size], "offset": [float(v) for v in self.offset],
                "pixelAspectRatio": float(self.pixel_aspect_ratio), "frameRate": float(self.frame_rate),
                "frameRange": [float(v) for v in self.frame_range]}

    @classmethod
    def from_json(cls, d: Mapping) -> Project:
        known = {"size", "offset", "pixelAspectRatio", "frameRate", "frameRange"}
        if not isinstance(d, Mapping) or set(d) - known:
            raise ValueError(f'"project": an object with some of {sorted(known)}')
        p = cls()
        return cls(size=_floats(d.get("size", p.size), 2, "project size"),
                   offset=_floats(d.get("offset", p.offset), 2, "project offset"),
                   pixel_aspect_ratio=_positive(d.get("pixelAspectRatio", p.pixel_aspect_ratio), "pixelAspectRatio"),
                   frame_rate=_number(d.get("frameRate", p.frame_rate), "frameRate"),
                   frame_range=_floats(d.get("frameRange", p.frame_range), 2, "frameRange"))


@dataclasses.dataclass(frozen=True)
class Gpu:
    """The GPU render of the sample host (ofxhost.graphhost): "gpu" in the JSON.

    The settings of ofxhost.hostdemo's options, with the same values; the default is the CPU.

    Attributes:
        api: "opengl", "opencl", "metal" or "cuda" (--gpu=API), "" for the CPU ("cpu" in the JSON, --gpu=cpu).
        device: the API's renderer or device, as ofxhost.hostdemo lists them; "": the default. OpenGL: BACKEND:ID
            (--gpu-renderers, and hostDemo's --gpu-renderer); OpenCL: PLATFORM:DEVICE, Metal and CUDA: INDEX
            (--gpu-devices, and the graph host's --gpu-device).
        software: with api "opengl" or "opencl", False refuses the software renderers and the OpenCL devices that
            aren't GPUs (--gpu-no-software).
    """
    api: str = ""
    device: str = ""
    software: bool = True

    def options(self) -> tuple[str, str]:
        """(gpu_renderer, gpu_device) of the specs.gpu_* functions: OpenGL's device is its renderer."""
        return (self.device, "") if self.api == "opengl" else ("", self.device)

    def error(self) -> str:
        """The first error of the settings, as ofxhost.hostdemo's of its options, or "" if there is none."""
        if self.api == "cpu":
            return 'api "cpu": the CPU is Gpu() (api "")'
        if self.api != "opengl" and self.api not in ("", *GPU_NAMES):
            return f"--gpu={self.api}: unknown GPU API (opengl, opencl, metal or cuda)"
        if self.device and not self.api:
            return "a GPU device needs a GPU API (--gpu=opengl for --gpu-renderer, opencl, metal or cuda for " \
                   "--gpu-device)"
        # (neutral wording: the device may be the graph's, --gpu-renderer or --gpu-device)
        if self.api == "opengl" and self.device and parse_gpu_renderer(self.device) is None:
            return f"GPU device '{self.device}': OpenGL's is BACKEND:ID (see --gpu-renderers)"
        if self.api in GPU_NAMES and self.device and parse_gpu_device(self.api, self.device) is None:
            form = "PLATFORM:DEVICE" if self.api == "opencl" else "INDEX"
            return f"GPU device '{self.device}': {GPU_NAMES[self.api]}'s is {form} (see --gpu-devices)"
        renderer, device = self.options()
        return gpu_option_error(self.api, renderer, accept_software=self.software,
                                gpu_device=device).removeprefix("Error: ")

    def merged(self, overrides: Mapping) -> Gpu:
        """These settings with overrides (the command line's): {"api", "device", "software": value}.

        api takes the values of --gpu ("cpu", or "" as Gpu's, for none), device is a string, software a bool. An
        api other than this one replaces all the settings (this device and software are this API's).

        Raises:
            ValueError: an unknown key, or a value of the wrong type, or an unknown api.
        """
        unknown = set(overrides) - {"api", "device", "software"}
        if unknown:
            raise ValueError(f"GPU settings: unknown key {sorted(unknown)[0]!r} (api, device, software)")
        api = overrides.get("api", self.api)
        api = (api or "cpu") if isinstance(api, str) else api  # (None, a number...: refused below)
        if not isinstance(api, str) or parse_gpu_flag(f"--gpu={api}") is None:
            raise ValueError(f"GPU settings: unknown api {api!r} (opengl, opencl, metal, cuda, or cpu)")
        if not isinstance(overrides.get("device", ""), str) or not isinstance(overrides.get("software", True), bool):
            raise ValueError("GPU settings: device is a string, software a bool")
        api = parse_gpu_flag(f"--gpu={api}")
        base = self if api == self.api else Gpu(api)
        return dataclasses.replace(base, **{k: v for k, v in overrides.items() if k != "api"})

    def to_json(self) -> dict:
        return {"api": self.api or "cpu", "device": self.device or None, "software": self.software}

    @classmethod
    def from_json(cls, d: Mapping) -> Gpu:
        known = ("api", "device", "software")
        if not isinstance(d, Mapping) or set(d) - set(known):
            raise ValueError(f'"gpu": an object with some of {", ".join(known)}')
        api = d.get("api", "cpu")
        if not isinstance(api, str) or parse_gpu_flag(f"--gpu={api}") is None:
            raise ValueError(f'"gpu": "api" is opengl, opencl, metal, cuda or cpu, not {api!r}')
        if d.get("device") is not None and not isinstance(d["device"], str):
            raise ValueError(f'"gpu": "device" is a string or null, not {d["device"]!r}')
        if not isinstance(d.get("software", True), bool):
            raise ValueError(f'"gpu": "software" is true or false, not {d["software"]!r}')
        gpu = cls(parse_gpu_flag(f"--gpu={api}"), d.get("device") or "", d.get("software", True))
        if gpu.error():
            raise ValueError(f'"gpu": {gpu.error()}')
        return gpu


def _number(v, what: str) -> float:
    if isinstance(v, bool) or not isinstance(v, numbers.Real) or not math.isfinite(v):
        raise ValueError(f"{what}: a finite number, not {v!r}")
    return float(v)


def _positive(v, what: str) -> float:
    x = _number(v, what)
    if x <= 0:
        raise ValueError(f"{what}: a positive number, not {v!r}")
    return x


def _floats(v, n: int, what: str) -> tuple:
    if isinstance(v, (str, bytes)) or not isinstance(v, Sequence) or len(v) != n:
        raise ValueError(f"{what}: {n} numbers, not {v!r}")
    return tuple(_number(x, what) for x in v)


def json_value(v):
    """A parameter value as JSON data: lists, not tuples; bytes as lists of ints (as ofxh.param_template())."""
    if isinstance(v, (bytes, bytearray)):
        return list(v)
    if isinstance(v, np.ndarray):
        return v.tolist()
    if isinstance(v, np.generic):
        return v.item()
    if isinstance(v, (list, tuple)):
        return [json_value(x) for x in v]
    if isinstance(v, float) and not math.isfinite(v):
        raise ValueError(f"parameter value {v!r} is not finite")
    return v


def keys_of(v) -> Keys | None:
    """The Keys of a parameter value (a Keys or a {time: value} mapping), else None."""
    if isinstance(v, Keys):
        return v
    if isinstance(v, Mapping):
        return Keys(dict(v))
    return None


@dataclasses.dataclass(eq=False)
class Graph:
    """A graph: named nodes, the output nodes, and the project and render settings (see README.md).

    Attributes:
        nodes: name -> Node.
        outputs: output node name -> output file pattern, or None.
        frames, scale, window, depth, project, gpu: the settings (None: the defaults; gpu None: the CPU).
        base: the directory that relative paths are relative to (load(): the graph file's; None: the
            current directory).
    """
    nodes: dict
    outputs: dict
    frames: list | None = None
    scale: tuple = (1., 1.)
    window: tuple | None = None
    depth: str = "float"
    project: Project | None = None
    base: str | None = None
    gpu: Gpu | None = None

    @classmethod
    def of(cls, *outputs: Node, **settings) -> Graph:
        """The graph of output nodes and of the nodes they depend on.

        Args:
            *outputs: the output nodes (not written to files: Graph.outputs[name] is None).
            **settings: the other fields of Graph (frames, scale, window, depth, project, base, gpu).

        Returns:
            The Graph, its nodes in topological order. Nodes without a name get one from their
            plug-in id ("invertPlugin", "invertPlugin2"...).

        Raises:
            ValueError: two nodes have the same name, or the graph has a cycle.
        """
        order: list[Node] = []
        for out in outputs:
            order += [n for n in topological_order(out) if all(n is not m for m in order)]
        used = [n.name for n in order if n.name]
        if len(set(used)) != len(used):
            raise ValueError(f"two nodes have the same name: {sorted(used)}")
        names: dict[int, str] = {}
        for node in order:
            name = node.name
            if not name:
                s = stem(node.plugin)
                name, k = s, 2
                while name in used:
                    name, k = f"{s}{k}", k + 1
                used.append(name)
            names[id(node)] = name
        nodes = {names[id(n)]: n for n in order}
        return cls(nodes=nodes, outputs={names[id(o)]: None for o in outputs}, **settings)

    @property
    def output(self) -> Node:
        """The first output node."""
        return self.nodes[next(iter(self.outputs))]

    def path(self, p: str) -> str:
        """A path of the graph (an input or output file), relative to base."""
        return p if os.path.isabs(p) or self.base is None else os.path.join(self.base, p)

    def to_json(self, base: str | os.PathLike | None = None) -> dict:
        """The graph as JSON data (the format of README.md).

        Args:
            base: the directory the JSON will be in (save(): the file's), for which the relative
                paths are rewritten (None: as they are).

        Returns:
            The JSON data, with the keys in the order of README.md.

        Raises:
            ValueError: what JSON can't hold: an array or Image input, a node that isn't in nodes,
                a non-finite value.
        """
        dst = None if base is None else os.path.abspath(base)

        def path(p: str) -> str:
            return _rebase(p, self.base, dst)

        names = {id(n): name for name, n in self.nodes.items()}
        if len(names) != len(self.nodes):
            raise ValueError("a node is in the graph under two names")
        for name in self.outputs:
            if name not in self.nodes:
                raise ValueError(f"output {name!r} is not a node of the graph")
        doc: dict[str, Any] = {"schema": SCHEMA, "schemaVersion": SCHEMA_VERSION}
        if self.project is not None:
            doc["project"] = self.project.to_json()
        doc["render"] = {"frames": None if self.frames is None else [float(t) for t in self.frames],
                         "renderScale": [float(s) for s in scale_pair(self.scale)],
                         "window": None if self.window is None else [int(v) for v in self.window],
                         "depth": self.depth}
        if self.gpu is not None:
            doc["gpu"] = self.gpu.to_json()
        doc["outputs"] = {name: None if f is None else path(os.fspath(f)) for name, f in self.outputs.items()}
        nodes = doc["nodes"] = {}
        for name, n in self.nodes.items():
            d: dict[str, Any] = {"plugin": n.plugin}
            if n.version is not None:
                d["version"] = [int(v) for v in n.version]
            d["context"] = n.context
            params = d["params"] = {}
            for p, v in n.params.items():
                params[p] = _param_json(v, path)
            inputs = d["inputs"] = {}
            for clip, v in n.inputs.items():
                if isinstance(v, Node):
                    if id(v) not in names:
                        raise ValueError(f"{name}.{clip}: its input node {v!r} is not in the graph")
                    inputs[clip] = {"node": names[id(v)]}
                elif isinstance(v, Files):
                    pattern, premult = v.split()
                    comps = split_components(v.pattern)[1]
                    inputs[clip] = {"file": path(pattern) + ("#" + premult if premult else "") +
                                    ("#" + comps if comps else "")}
                elif isinstance(v, str):
                    # (a hostDemo "file:" spec is made absolute when the base changes)
                    rebase = v.startswith("file:") and dst is not None and \
                        os.path.abspath(self.base or os.getcwd()) != dst
                    inputs[clip] = resolve_spec(v, self.base) if rebase else v
                else:
                    raise ValueError(f"{name}.{clip}: an input of type {type(v).__name__} can't be saved "
                                     "(write the image to a file, and use Files or \"file:x.pfm\")")
            nodes[name] = d
        return doc

    def dumps(self, base: str | os.PathLike | None = None) -> str:
        """The JSON text (2-space indents, a newline at the end); base: as to_json()."""
        return json.dumps(self.to_json(base), indent=2, ensure_ascii=False, allow_nan=False) + "\n"

    def save(self, path: str | os.PathLike) -> None:
        """Write the JSON file, with the relative paths rewritten for its directory."""
        text = self.dumps(os.path.dirname(os.path.abspath(path)))  # (before opening: an error writes nothing)
        with open(path, "w", encoding="utf-8") as f:
            f.write(text)


def loads(text: str, base: str | None = None) -> Graph:
    """A graph from JSON text (as load()); base: the directory its relative paths are relative to."""
    return _from_json(json.loads(text), base)


def load(path: str | os.PathLike) -> Graph:
    """Load a graph file.

    Args:
        path: a JSON file (the format of README.md).

    Returns:
        The Graph. Relative paths stay as they are in the graph, relative to the file's directory
        (Graph.base).

    Raises:
        OSError: the file can't be read.
        ValueError: not a JSON graph (an unknown key, a bad value...).
    """
    with open(path, encoding="utf-8") as f:
        return loads(f.read(), os.path.dirname(os.path.abspath(path)))


_TOP_KEYS = ("schema", "schemaVersion", "project", "render", "gpu", "outputs", "nodes")
_NODE_KEYS = ("plugin", "version", "context", "params", "inputs")


def _unknown(d: dict, known, where: str) -> None:
    extra = [k for k in d if k not in known]
    if extra:
        raise ValueError(f"{where}: unknown key {extra[0]!r} (the keys are {', '.join(known)})")


def _from_json(doc, base) -> Graph:
    if not isinstance(doc, dict) or not isinstance(doc.get("nodes"), dict):
        raise ValueError('a graph file needs "nodes": {name: {"plugin": ...}, ...}')
    _unknown(doc, _TOP_KEYS, "the graph")
    if doc.get("schema", SCHEMA) != SCHEMA or doc.get("schemaVersion", SCHEMA_VERSION) != SCHEMA_VERSION:
        raise ValueError(f"schema {doc.get('schema')!r} version {doc.get('schemaVersion')!r}: expected "
                         f"{SCHEMA!r} version {SCHEMA_VERSION}")
    for name, d in doc["nodes"].items():
        if not isinstance(d, dict) or not isinstance(d.get("plugin"), str):
            raise ValueError(f'node {name!r}: expected {{"plugin": id, ...}}')
        _unknown(d, _NODE_KEYS, f"node {name!r}")
        if not isinstance(d.get("inputs", {}), dict) or not isinstance(d.get("params", {}), dict):
            raise ValueError(f'node {name!r}: "inputs" and "params" are objects')
        v = d.get("version")
        if v is not None and (not isinstance(v, list) or len(v) != 2 or not all(type(x) is int for x in v)):
            raise ValueError(f'node {name!r}: "version" is [major, minor]')
    nodes = {name: Node(d["plugin"], d.get("context", "filter"), _params(name, d.get("params", {})), name=name,
                        version=tuple(d["version"]) if d.get("version") is not None else None)
             for name, d in doc["nodes"].items()}
    for name, d in doc["nodes"].items():
        for clip, v in d.get("inputs", {}).items():
            if isinstance(v, dict) and set(v) == {"node"}:
                if v["node"] not in nodes:
                    raise ValueError(f"{name}.{clip}: unknown node {v['node']!r}")
                v = nodes[v["node"]]
            elif isinstance(v, dict) and set(v) == {"file"} and isinstance(v["file"], str):
                v = Files(v["file"])
            elif not isinstance(v, str):
                raise ValueError(f'{name}.{clip}: an input is {{"node": name}}, {{"file": pattern}} or a string, '
                                 f"not {v!r}")
            nodes[name].inputs[clip] = v
    outputs = doc.get("outputs")
    if not isinstance(outputs, dict) or not outputs:
        raise ValueError('a graph file needs "outputs": {node: file pattern or null}')
    for name, f in outputs.items():
        if name not in nodes:
            raise ValueError(f"unknown output node {name!r}")
        if f is not None and not isinstance(f, str):
            raise ValueError(f"output {name!r}: a file name pattern or null, not {f!r}")
    r = doc.get("render") or {}
    if not isinstance(r, dict) or set(r) - {"frames", "renderScale", "window", "depth"}:
        raise ValueError('"render": an object with some of frames, renderScale, window, depth')
    frames = r.get("frames")
    if frames is not None:
        if not isinstance(frames, list) or not frames:
            raise ValueError('"frames": a list of times, or null')
        frames = [_number(t, "frames") for t in frames]
    window = r.get("window")
    if window is not None:
        if not isinstance(window, list) or len(window) != 4 or not all(type(v) is int for v in window):
            raise ValueError('"window": [x1, y1, x2, y2] (integers), or null')
        window = tuple(window)
    depth = r.get("depth", "float")
    if depth not in DEPTHS:
        raise ValueError(f'"depth": one of {DEPTHS}, not {depth!r}')
    return Graph(nodes=nodes, outputs=dict(outputs), frames=frames,
                 scale=_floats(r.get("renderScale", [1., 1.]), 2, "renderScale"), window=window, depth=depth,
                 project=Project.from_json(doc["project"]) if doc.get("project") is not None else None, base=base,
                 gpu=Gpu.from_json(doc["gpu"]) if doc.get("gpu") is not None else None)


def _param_json(v, path) -> Any:
    """A parameter value of Node.params in the JSON format; path(p) writes a file path."""
    if v is None:
        return None  # (press the push button)
    if isinstance(v, FilePath):
        return {"file": path(v)}
    k = keys_of(v)
    if k is None:
        return json_value(v)
    return {"keys": [[float(t), json_value(x)] for t, x in sorted(k.values.items(), key=lambda kv: float(kv[0]))]}


def _params(node: str, params: dict) -> dict:
    out = {}
    for name, v in params.items():
        if isinstance(v, dict) and set(v) == {"file"} and isinstance(v["file"], str):
            v = FilePath(v["file"])
        elif isinstance(v, dict):
            if set(v) != {"keys"} or not isinstance(v["keys"], list):
                raise ValueError(f'{node}.{name}: keys are {{"keys": [[time, value]...]}}')
            if not all(isinstance(k, list) and len(k) == 2 for k in v["keys"]):
                raise ValueError(f"{node}.{name}: each key is [time, value]")
            v = Keys({_number(t, f"{node}.{name} key time"): x for t, x in v["keys"]})
        out[name] = v
    return out


def topological_order(output: Node) -> list[Node]:
    """The nodes that output depends on, inputs first, output last.

    Raises ValueError on a cycle.
    """
    order: list[Node] = []
    state: dict[int, str] = {}  # id(node) -> "visiting" | "done"

    def visit(node: Node, path: list[Node]):
        s = state.get(id(node))
        if s == "done":
            return
        if s == "visiting":
            raise ValueError("cycle in the graph: " + " -> ".join(map(repr, path + [node])))
        state[id(node)] = "visiting"
        for child in node.inputs.values():
            if isinstance(child, Node):
                visit(child, path + [node])
        state[id(node)] = "done"
        order.append(node)

    visit(output, [])
    return order
