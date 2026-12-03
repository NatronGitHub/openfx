#!/usr/bin/env python3
# SPDX-License-Identifier: BSD-3-Clause
"""Checks the ofxhost wheels before they are published (the dist job of .github/workflows/pypi.yml).

- one wheel per Python and platform, each at the given version;
- no expat library in any wheel, nor linked by the module (it links a pinned expat statically:
  OFX_PYTHON_EXPAT_STATIC, HostSupport/python/CMakeLists.txt), and no XML_ symbol exported by the
  module, which exports PyInit_ofxh (ELF, Mach-O and PE, read with LIEF);
- the licence files of the code in the module, the same bytes in every wheel.

usage: check-wheels.py --version X.Y.Z --platforms N --pythons cp311-* ... -- WHEEL...
"""

import argparse
import collections
import hashlib
import os
import sys
import zipfile

import lief


# the licences of the code in the module (HostSupport/python/pyproject.toml and CMakeLists.txt), in .dist-info/licenses
_LICENCES = ("LICENSE.md", "licenses/nanobind-LICENSE", "licenses/robin_map-LICENSE", "licenses/expat-COPYING",
             "licenses/openfx-third-party-NOTICES")


def _is_library(name: str) -> bool:
    """Whether a file name is a shared or static library (libexpat.so.1, libexpat-1a2b.dll...)."""
    base = os.path.basename(name).lower()
    return base.endswith((".so", ".dylib", ".dll", ".a", ".lib")) or ".so." in base


def _symbols(data: bytes) -> tuple[list[str], list[str]]:
    """The functions that a binary (ELF, Mach-O or PE) exports, without Mach-O's leading _, and the
    libraries it links (DT_NEEDED, LC_LOAD_DYLIB, the PE imports)."""
    binary = lief.parse(list(data))
    if binary is None:
        raise ValueError("not a binary that LIEF can read")
    macho = isinstance(binary, lief.MachO.Binary)
    exports = [f.name[1:] if macho and f.name.startswith("_") else f.name for f in binary.exported_functions]
    # (ELF: strings; Mach-O and PE: objects with a name)
    libraries = [getattr(lib, "name", lib) for lib in binary.libraries]
    return exports, libraries


def _licence_texts(path: str) -> dict[str, str]:
    """The SHA256 of each file of a wheel's .dist-info/licenses, by its name there."""
    with zipfile.ZipFile(path) as z:
        return {n.split(".dist-info/licenses/", 1)[1]: hashlib.sha256(z.read(n)).hexdigest()
                for n in z.namelist() if ".dist-info/licenses/" in n and not n.endswith("/")}


def check_wheel(path: str) -> list[str]:
    """The problems of one wheel: an expat library in it or linked by the module, a module that exports
    XML_ symbols or not PyInit_ofxh, or a missing licence."""
    problems = []
    with zipfile.ZipFile(path) as z:
        names = z.namelist()
        problems += [f"bundles {n}" for n in names if "expat" in os.path.basename(n).lower() and _is_library(n)]
        licences = {n.split(".dist-info/licenses/", 1)[1] for n in names if ".dist-info/licenses/" in n}
        problems += [f"has no licence file {lic} in .dist-info/licenses" for lic in _LICENCES if lic not in licences]
        modules = [n for n in names if "/" not in n and n.startswith("ofxh.") and n.endswith((".so", ".pyd"))]
        if len(modules) != 1:
            return problems + [f"{len(modules)} ofxh modules at the top: {modules}"]
        exports, libraries = _symbols(z.read(modules[0]))
    if "PyInit_ofxh" not in exports:
        problems.append(f"{modules[0]} doesn't export PyInit_ofxh (exports: {exports[:10]})")
    xml = [e for e in exports if e.startswith("XML_")]
    if xml:
        problems.append(f"{modules[0]} exports expat's symbols: {xml[:5]}")
    expat = [lib for lib in libraries if "expat" in lib.lower()]
    if expat:
        problems.append(f"{modules[0]} links expat: {expat}")
    return problems


def main(argv: list[str]) -> int:
    """Checks the wheels of the command line.

    Args:
        argv: the command line (see the module's docstring).

    Returns:
        0 if every check passes, else 1 (each problem is printed as a GitHub error annotation).
    """
    parser = argparse.ArgumentParser(description=__doc__.splitlines()[0])
    parser.add_argument("--version", required=True)
    parser.add_argument("--platforms", type=int, required=True)
    parser.add_argument("--pythons", nargs="+", required=True, help="cibuildwheel's CIBW_BUILD selectors, cpXY-*")
    parser.add_argument("wheels", nargs="+")
    args = parser.parse_args(argv[1:])
    errors = []
    pythons = sorted(p.split("-")[0] for p in args.pythons)
    tags = collections.Counter()
    # the licence files' hashes in every wheel: the same bytes everywhere (.gitattributes keeps them LF)
    texts = collections.defaultdict(set)
    for path in args.wheels:
        # {name}-{version}-{python tag}-{abi tag}-{platform tag}.whl
        parts = os.path.basename(path)[:-len(".whl")].split("-")
        if len(parts) != 5 or parts[:2] != ["ofxhost", args.version]:
            errors.append(f"{path}: not an ofxhost {args.version} wheel")
            continue
        tags[parts[2]] += 1
        problems = check_wheel(path)
        for name, digest in _licence_texts(path).items():
            texts[name].add(digest)
        errors += [f"{path}: {p}" for p in problems]
        print(os.path.basename(path), "failed" if problems else "ok")
    errors += [f"{name} differs between the wheels ({len(d)} versions: a CRLF checkout?)"
               for name, d in sorted(texts.items()) if len(d) > 1]
    expected = {p: args.platforms for p in pythons}
    if dict(tags) != expected:
        errors.append(f"wheels per Python: {dict(tags)}, expected {expected}")
    for e in errors:
        print(f"::error::{e}")
    return 1 if errors else 0


if __name__ == "__main__":
    sys.exit(main(sys.argv))
