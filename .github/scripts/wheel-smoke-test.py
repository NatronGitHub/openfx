#!/usr/bin/env python3
# SPDX-License-Identifier: BSD-3-Clause
"""Smoke test of an installed ofxhost wheel (cibuildwheel's test command in .github/workflows/pypi.yml).

Imports ofxh and ofxhost and runs each console script with --help. Given the folder of the sample
plug-ins of a CMake build (<build>/Plugins), it also lists Invert with the ofxhost command line and
renders it in-process.

usage: wheel-smoke-test.py [PLUGIN_DIR]
"""

import os
import shutil
import subprocess
import sys
import sysconfig

import numpy as np

import ofxh
import ofxhost

_INVERT = "net.sf.openfx.invertPlugin"


def _script(name: str) -> str:
    """The path of the wheel's console script `name`, in this interpreter's scripts folder."""
    scripts = sysconfig.get_path("scripts")
    path = shutil.which(name, path=scripts)
    if path is None:
        sys.exit(f"wheel-smoke-test: {name} is not in {scripts}")
    return path


def main(argv: list[str]) -> int:
    """Runs the smoke test; exits with a message on the first failure.

    Args:
        argv: the command line: the script, and optionally the folder of the sample plug-ins.

    Returns:
        0 when every check passes.
    """
    print(ofxh.__file__, ofxh.build_config)
    print(ofxhost.__file__)
    # (no configuration file: the user's would change the command line's defaults)
    env = dict(os.environ, OFXHOST_CONFIG="none")
    for name in ("ofxhost", "ofxhost-minimal", "ofxhost-hostdemo"):
        subprocess.run([_script(name), "--help"], check=True, stdout=subprocess.DEVNULL, env=env)
    if len(argv) > 1:
        plugins = argv[1]
        listing = subprocess.run([_script("ofxhost"), "-b", plugins, "list", "invert"], check=True,
                                 capture_output=True, text=True, env=env).stdout
        if not any(line.startswith(_INVERT + " ") for line in listing.splitlines()):
            sys.exit(f"wheel-smoke-test: ofxhost list doesn't show {_INVERT} in {plugins}:\n{listing}")
        src = np.random.default_rng(0).random((48, 64, 3), dtype=np.float32)
        r = ofxhost.render(plugins, _INVERT, inputs={"Source": src}, depth="float")
        # (one output per frame, or per frame and view with the Nuke or Vegas extension)
        if not r.outputs:
            sys.exit("wheel-smoke-test: Invert rendered nothing")
        for key, out in r.outputs.items():
            if not np.allclose(out[..., :3], 1 - src, atol=1e-6):
                sys.exit(f"wheel-smoke-test: Invert's output {key!r} isn't 1 - input")
        print("rendered:", sorted(r.outputs, key=repr))
    print("wheel-smoke-test: ok")
    return 0


if __name__ == "__main__":
    sys.exit(main(sys.argv))
