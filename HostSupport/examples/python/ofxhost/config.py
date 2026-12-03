"""The configuration file of the sample host's command line (ofxhost.cli): TOML.

    plugin_path = ["~/OFX/Plugins", "plugins"]   # after the -b directories; relative to the file's directory (of
                                                 # the path given: a symlink isn't followed); they must exist
    std_paths = false        # also the standard plug-in locations (--std-paths)
    env_path = true          # also $OFX_PLUGIN_PATH (--no-env-path)
    keep_loaded = false      # keep the scanned plug-ins loaded (--keep-loaded)

    [gpu]                    # the GPU render: --gpu, --gpu-device or --gpu-renderer, --gpu-no-software
    api = "opencl"           # opengl, opencl, metal, cuda or cpu
    device = "0:1"           # the device of that API (OpenGL: its renderer, BACKEND:ID), as the graph's
    software = false         # refuse the software renderers and the OpenCL devices that aren't GPUs

device and software need an api (software: opengl or opencl).

The file is --config FILE, else $OFXHOST_CONFIG (a path; none, or empty: no file), else the user file (user_file()),
if it exists. (none: Windows deletes a variable set to the empty string; a file named none is ./none.) Each key is
the default of its command-line option: an option given overrides that key only. The Python API (ofxhost.render(),
ofxhost.graphhost) never reads the file, and neither does ofxhost.hostdemo, which stays hostDemo's command line.
"""

from __future__ import annotations

import dataclasses
import os
import sys
from collections.abc import Mapping
from pathlib import Path
from typing import Any

try:
    import tomllib
except ModuleNotFoundError:  # Python 3.10: the tomli package (the wheel depends on it there), the same API
    import tomli as tomllib

from .specs import parse_gpu_flag

__all__ = ["Config", "ConfigError", "ENV", "NO_FILE", "find", "load", "user_file"]

ENV = "OFXHOST_CONFIG"
NO_FILE = "none"  # $OFXHOST_CONFIG's value for no file
_BOOLS = ("std_paths", "env_path", "keep_loaded")
_GPU_KEYS = ("api", "device", "software")


class ConfigError(ValueError):
    """The file can't be read, isn't TOML, or has an unknown key or a value of the wrong type."""


@dataclasses.dataclass(frozen=True)
class Config:
    """The settings of a configuration file (the defaults without one).

    Attributes:
        path: the file read, or None.
        plugin_path: the plug-in directories, absolute.
        std_paths, env_path, keep_loaded: the scan of the plug-ins (graphhost.host()).
        gpu: the [gpu] keys that the file sets: {"api", "device", "software": value}.
    """
    path: Path | None = None
    plugin_path: tuple[str, ...] = ()
    std_paths: bool = False
    env_path: bool = True
    keep_loaded: bool = False
    gpu: Mapping[str, Any] = dataclasses.field(default_factory=dict)


def user_file() -> Path:
    """The user's file: %APPDATA%\\ofxhost\\config.toml on Windows, ~/Library/Application Support/ofxhost/config.toml
    on macOS, ${XDG_CONFIG_HOME:-~/.config}/ofxhost/config.toml elsewhere."""
    if sys.platform == "win32":
        base = Path(os.environ.get("APPDATA") or Path.home() / "AppData" / "Roaming")
    elif sys.platform == "darwin":
        base = Path.home() / "Library" / "Application Support"
    else:
        base = Path(os.environ.get("XDG_CONFIG_HOME") or Path.home() / ".config")
    return base / "ofxhost" / "config.toml"


def find(option: str | None = None) -> Path | None:
    """The file to read.

    Args:
        option: the --config FILE of the command line, or None.

    Returns:
        option, else $OFXHOST_CONFIG (NO_FILE or empty: None), else user_file() if it exists, else None.

    Raises:
        ConfigError: option is empty (Path("") would be the current directory).
    """
    if option is not None:
        if not option:
            raise ConfigError(f"--config: an empty file name (no file: {ENV}={NO_FILE})")
        return Path(option)
    env = os.environ.get(ENV)
    if env is not None:
        return Path(env) if env not in ("", NO_FILE) else None
    f = user_file()
    return f if f.is_file() else None


def load(path: str | os.PathLike | None) -> Config:
    """Read a configuration file.

    Args:
        path: the file (find()), or None for the defaults.

    Returns:
        Its Config: plugin_path absolute (relative entries are relative to the directory of path as given, not of
        a symlink's target; ~ expanded).

    Raises:
        ConfigError: the file can't be read, isn't TOML, or has an unknown key, a bad value, or a plugin_path entry
            that isn't a directory.
    """
    if path is None:
        return Config()
    path = Path(path)
    try:
        with open(path, "rb") as f:
            doc = tomllib.load(f)
    except (OSError, tomllib.TOMLDecodeError) as e:
        raise ConfigError(f"{path}: {e}") from None
    gpu = doc.pop("gpu", {})
    plugin_path = doc.pop("plugin_path", [])
    bools = {k: doc.pop(k) for k in _BOOLS if k in doc}
    if doc:
        raise ConfigError(f"{path}: unknown key {sorted(doc)[0]!r} (plugin_path, {', '.join(_BOOLS)}, [gpu])")
    if not isinstance(plugin_path, list) or not all(isinstance(d, str) for d in plugin_path):
        raise ConfigError(f"{path}: plugin_path is a list of directories (strings), not {plugin_path!r}")
    for k, v in bools.items():
        if not isinstance(v, bool):
            raise ConfigError(f"{path}: {k} is true or false, not {v!r}")
    base = path.absolute().parent  # (not resolve(): a symlinked file's entries are relative to the link's directory)
    dirs = tuple(str(base / Path(d).expanduser()) for d in plugin_path)  # (an absolute path stays as it is)
    for d, given in zip(dirs, plugin_path):
        if not os.path.isdir(d):  # (here, not at the scan: the error names the file)
            raise ConfigError(f"{path}: plugin_path entry {given!r}: no such directory ({d})")
    return Config(path=path, plugin_path=dirs, gpu=_gpu(path, gpu), **bools)


def _gpu(path: Path, gpu: Any) -> dict:
    """The [gpu] table, checked (ConfigError)."""
    if not isinstance(gpu, dict):
        raise ConfigError(f"{path}: gpu is a table ([gpu]), not {gpu!r}")
    unknown = sorted(set(gpu) - set(_GPU_KEYS))
    if unknown:
        raise ConfigError(f"{path}: unknown key 'gpu.{unknown[0]}' ({', '.join(_GPU_KEYS)})")
    if "api" in gpu and (not isinstance(gpu["api"], str) or parse_gpu_flag(f"--gpu={gpu['api']}") is None):
        raise ConfigError(f"{path}: gpu.api is opengl, opencl, metal, cuda or cpu, not {gpu['api']!r}")
    if "device" in gpu and not isinstance(gpu["device"], str):
        raise ConfigError(f"{path}: gpu.device is a string (as --gpu-device or --gpu-renderer), not {gpu['device']!r}")
    if "software" in gpu and not isinstance(gpu["software"], bool):
        raise ConfigError(f"{path}: gpu.software is true or false, not {gpu['software']!r}")
    # (a device and software are an API's: without one they would fail every render, whatever the command line)
    api = parse_gpu_flag(f"--gpu={gpu['api']}") if "api" in gpu else ""
    if "device" in gpu and not api:
        raise ConfigError(f"{path}: gpu.device needs gpu.api (opengl, opencl, metal or cuda)")
    if "software" in gpu and api not in ("opengl", "opencl"):
        raise ConfigError(f"{path}: gpu.software needs gpu.api opengl or opencl (Metal and CUDA devices are GPUs)")
    return dict(gpu)
