"""Tests of the configuration file of the sample host's command line (ofxhost.config, read by ofxhost.cli: #453).

The file is --config FILE, else $OFXHOST_CONFIG (none or empty: no file), else the user's file; its keys are the
defaults of the command-line options, which override them one by one; -b directories come before its plugin_path,
whose relative entries are relative to the file's directory (a symlink's own); a bad file is a usage error (status 2),
which names the file: test_lookup_order uses that to see which file was read.
"""

import importlib
import json
import sys
import types

import numpy as np
import pytest

import ofxhost
from ofxhost import config
from ofxhost.testing import require_ofxh

require_ofxh()  # (the whole module: skipped, or failed with OFXH_REQUIRE=1)
from ofxhost import cli  # noqa: E402

pytestmark = pytest.mark.usefixtures("tmp_cwd")

INVERT = "net.sf.openfx.invertPlugin"


@pytest.fixture
def home(tmp_path, monkeypatch):
    """A home directory of the test's own, no $OFXHOST_CONFIG and no $OFX_PLUGIN_PATH; returns the user's file
    (not written), after checking that it is where the README says, for this platform."""
    monkeypatch.delenv(config.ENV, raising=False)
    monkeypatch.delenv("OFX_PLUGIN_PATH", raising=False)
    h = tmp_path / "home"
    monkeypatch.setenv("HOME", str(h))
    monkeypatch.setenv("USERPROFILE", str(h))
    monkeypatch.setenv("XDG_CONFIG_HOME", str(h / "xdg"))
    monkeypatch.setenv("APPDATA", str(h / "AppData" / "Roaming"))
    expected = {"win32": h / "AppData" / "Roaming", "darwin": h / "Library" / "Application Support"}
    f = config.user_file()
    assert f == expected.get(sys.platform, h / "xdg") / "ofxhost" / "config.toml"
    return f


@pytest.fixture
def run(capsys):
    """Run the command line: (exit status, stdout, stderr); a usage error (SystemExit) gives its status."""
    def run_(*args):
        try:
            status = cli.main([str(a) for a in args])
        except SystemExit as e:
            status = e.code
        out = capsys.readouterr()
        return status, out.out, out.err
    return run_


def write(path, text):
    path.parent.mkdir(parents=True, exist_ok=True)
    path.write_text(text)
    return path


@pytest.mark.parametrize("given, read", [
    (("option", "env", "user"), "option"),
    (("env", "user"), "env"),
    (("env-empty", "user"), None),
    (("env-none", "user"), None),
    (("user",), "user"),
    ((), None),
], ids=["option-first", "env-before-user", "empty-env-no-file", "none-env-no-file", "user-file", "defaults"])
def test_lookup_order(home, tmp_path, monkeypatch, run, given, read):
    """Which file is read: --config FILE, else $OFXHOST_CONFIG (none or empty: no file), else the user's file, else
    none (#453). OFXHOST_CONFIG=none means no file also on Windows, where a variable can't be set empty, even with a
    file named none in the current directory (#466). Each file has a key that isn't one, and the usage error names
    the file read."""
    files = {k: write(f, f"not_a_key_of_{k} = 1\n")
             for k, f in (("option", tmp_path / "option.toml"), ("env", tmp_path / "env.toml"), ("user", home))
             if k in given}
    args = ["--config", files["option"]] if "option" in files else []
    if "env" in files:
        monkeypatch.setenv(config.ENV, str(files["env"]))
    elif "env-empty" in given:
        monkeypatch.setenv(config.ENV, "")
    elif "env-none" in given:
        monkeypatch.setenv(config.ENV, "none")
        write(tmp_path / "none", "not_a_key_of_none = 1\n")  # (the current directory: tmp_cwd)
    status, out, err = run(*args, "list")
    if read is None:
        assert (status, out) == (0, ""), err  # (no plug-in directory: no plug-in)
    else:
        assert status == 2 and f"{files[read]}: unknown key 'not_a_key_of_{read}'" in err, err


@pytest.mark.parametrize("text, message", [
    ("threads = 4\n", "unknown key 'threads'"),
    ("isolate = true\ntimeout = 60\njobs = 2\n", "unknown key 'isolate'"),
    ('[gpu]\nrenderer = "egl-device:0"\n', "unknown key 'gpu.renderer'"),
    ('env_path = "yes"\n', "env_path is true or false"),
    ('plugin_path = "/a/dir"\n', "plugin_path is a list"),
    ('[gpu]\napi = "vulkan"\n', "gpu.api is opengl, opencl, metal, cuda or cpu"),
    ("[gpu]\ndevice = 1\n", "gpu.device is a string"),
    ("env_path = \n", "Invalid value"),
    ('[gpu]\ndevice = "0"\n', "gpu.device needs gpu.api"),
    ('[gpu]\napi = "cpu"\ndevice = "0"\n', "gpu.device needs gpu.api"),
    ("[gpu]\nsoftware = false\n", "gpu.software needs gpu.api opengl or opencl"),
    ('[gpu]\napi = "cuda"\nsoftware = false\n', "gpu.software needs gpu.api opengl or opencl"),
    ("plugin_path = ['nowhere']\n", "plugin_path entry 'nowhere': no such directory"),
], ids=["unknown-key", "isolate-timeout-jobs", "unknown-gpu-key", "bool-type", "plugin-path-type", "gpu-api",
        "gpu-device-type", "not-toml", "device-no-api", "device-cpu", "software-no-api", "software-cuda",
        "plugin-path-missing"])
def test_bad_file(home, tmp_path, run, text, message):
    """A file with an unknown key (threads and gpu.renderer are not keys), a value of the wrong type, a device or
    software without the API they belong to, a plugin_path entry that isn't a directory, or that isn't TOML is a usage
    error, status 2, with the file and the key in the message: not a failure of every render (#453). threads
    (blocked by #458 and #454), isolate, timeout and jobs are not keys: nothing that reads the file has these
    features."""
    f = write(tmp_path / "c.toml", text)
    status, out, err = run("--config", f, "list")
    assert status == 2 and out == "" and str(f) in err and message in err, err


def test_tomli_fallback(tmp_path, monkeypatch):
    """Without tomllib (Python 3.10), ofxhost.config reads the file with the tomli package (the wheel's dependency
    there), which has the same API: here a stand-in for tomli, in a new import of the module."""
    tomllib = pytest.importorskip("tomllib")
    tomli = types.ModuleType("tomli")
    tomli.load, tomli.TOMLDecodeError = tomllib.load, tomllib.TOMLDecodeError
    monkeypatch.setitem(sys.modules, "tomli", tomli)
    monkeypatch.setitem(sys.modules, "tomllib", None)  # (import tomllib: ModuleNotFoundError)
    monkeypatch.delitem(sys.modules, "ofxhost.config")
    monkeypatch.setattr(ofxhost, "config", config)  # (restored after the new import has replaced it)
    fresh = importlib.import_module("ofxhost.config")
    assert fresh is not config and fresh.tomllib is tomli
    assert fresh.load(write(tmp_path / "c.toml", "std_paths = true\n")).std_paths
    with pytest.raises(fresh.ConfigError, match="c2.toml"):
        fresh.load(write(tmp_path / "c2.toml", "env_path = \n"))


@pytest.mark.parametrize("how", ["option", "env"])
def test_missing_file(home, tmp_path, monkeypatch, run, how):
    """A file given by --config or $OFXHOST_CONFIG that doesn't exist is a usage error (status 2), not the
    defaults; a missing user file is the defaults (test_lookup_order) (#453)."""
    missing = tmp_path / "nowhere.toml"
    if how == "env":
        monkeypatch.setenv(config.ENV, str(missing))
    status, _, err = run(*(["--config", missing] if how == "option" else []), "list")
    assert status == 2 and str(missing) in err, err


def test_empty_option(home, run):
    """--config '' is a usage error (status 2) that says so, not the current directory read as the file (#466)."""
    status, _, err = run("--config", "", "list")
    assert status == 2 and "--config: an empty file name" in err, err


def test_bundles_before_plugin_path(home, tmp_path):
    """The plug-in directories of a run are the -b ones, then the file's plugin_path, whose relative entries are
    relative to the file's directory (#453)."""
    (tmp_path / "conf" / "rel").mkdir(parents=True)
    f = write(tmp_path / "conf" / "c.toml", 'plugin_path = ["rel"]\n')
    ap = cli._parser()
    args = ap.parse_args(["--config", str(f), "-b", "b1", "-b", "b2", "list"])
    cli._configure(ap, args)
    assert args.bundles == ["b1", "b2", str(tmp_path / "conf" / "rel")]


def test_symlinked_file(home, tmp_path):
    """A symlinked file (as dotfile managers make) has its relative plugin_path entries relative to the link's
    directory, the path given, not the target's (#466)."""
    target = write(tmp_path / "dotfiles" / "c.toml", 'plugin_path = ["rel"]\n')
    (tmp_path / "conf" / "rel").mkdir(parents=True)
    link = tmp_path / "conf" / "c.toml"
    try:
        link.symlink_to(target)
    except OSError as e:  # (Windows without the privilege to make symlinks)
        pytest.skip(f"no symlink: {e}")
    assert config.load(link).plugin_path == (str(tmp_path / "conf" / "rel"),)


def test_env_path_key(home, tmp_path, monkeypatch, run, sample_plugins):
    """env_path = false: $OFX_PLUGIN_PATH isn't scanned; --env-path overrides the key, and plugin_path is
    scanned (#453)."""
    monkeypatch.setenv("OFX_PLUGIN_PATH", str(sample_plugins[0]))
    f = write(tmp_path / "c.toml", "env_path = false\n")
    status, out, err = run("--config", f, "list", "invert")
    assert (status, out) == (0, ""), err
    status, out, err = run("--config", f, "--env-path", "list", "invert")
    assert status == 0 and INVERT in out, err
    f = write(tmp_path / "c.toml", f"env_path = false\nplugin_path = ['{sample_plugins[0]}']\n")
    status, out, err = run("--config", f, "list", "invert")
    assert status == 0 and INVERT in out, err


def test_gpu_keys(home, tmp_path, run, sample_plugins):
    """[gpu] api, device and software are the defaults of --gpu, --gpu-device and --gpu-no-software: an option
    overrides its key only, and a --gpu of another API drops the file's device and software (they are its API's).
    The settings are checked before the render, whatever the build: a bad device names itself (#453)."""
    ofxhost.write_pfm(tmp_path / "in.pfm", np.zeros((4, 4, 3), np.float32))
    bundles = [a for d in sample_plugins for a in ("-b", d)]
    f = write(tmp_path / "c.toml", '[gpu]\napi = "metal"\ndevice = "from-file"\n')
    status, _, err = run("--config", f, *bundles, "filter", INVERT, "in.pfm", "out.pfm")
    assert status == 1 and "GPU device 'from-file'" in err, err
    status, _, err = run("--config", f, *bundles, "filter", INVERT, "in.pfm", "out.pfm", "--gpu-device=from-cli")
    assert status == 1 and "GPU device 'from-cli'" in err and "from-file" not in err, err
    status, _, err = run("--config", f, *bundles, "filter", INVERT, "in.pfm", "out.pfm", "--gpu=cpu",
                         "--report", "r.json")
    assert status == 0, err
    assert json.loads((tmp_path / "r.json").read_text())["host"]["gpu"]["device"] is None


def test_gpu_file_over_graph(home, tmp_path, run, sample_plugins):
    """The file's [gpu], as the --gpu options it stands for, overrides the graph's "gpu" (#453): a graph that asks
    for Metal renders on the CPU with api = "cpu" in the file, on any build (one without Metal would refuse the
    graph's)."""
    bundles = [a for d in sample_plugins for a in ("-b", d)]
    status, out, err = run(*bundles, "params", INVERT, "-j")
    assert status == 0, err
    doc = json.loads(out)
    doc["gpu"] = {"api": "metal"}
    write(tmp_path / "g.json", json.dumps(doc))
    f = write(tmp_path / "c.toml", '[gpu]\napi = "cpu"\n')
    status, _, err = run("--config", f, *bundles, "render", "g.json", "--report", "r.json")
    assert status == 0, err
    assert json.loads((tmp_path / "r.json").read_text())["host"]["gpu"]["api"] == "cpu"
