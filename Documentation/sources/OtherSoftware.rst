.. SPDX-License-Identifier: CC-BY-4.0
.. _otherSoftware:

===========================
Other Software Using OpenFX
===========================

The OpenFX C API can be used from languages other than C and C++. This
page lists third-party projects that write or host OpenFX plug-ins in
other languages. They are not part of OpenFX and are maintained
separately; check each project for its status, the OpenFX version it
supports, and its license. This repository's own Python bindings and
sample host are described in :ref:`demoHostsGuide`.

Python
======

`pyOFX <https://www.nukepedia.com/tools/plugins/other/pyofx/>`__ (source: `ofxpp <https://github.com/gatgui/ofxpp>`__)
    A C++ wrapper for the OpenFX API, Python bindings for it, and an
    OpenFX plug-in that loads image effect plug-ins written in Python,
    with the OpenFX 1.1 to 1.3 headers. LGPL-3.0. The Nukepedia package
    (for Nuke 6.0 and later) was last updated in 2011, and the source in
    2013.

`OfxPyIOPlugin <https://github.com/snowzhangy/OfxPyIOPlugin>`__
    A C++ OpenFX plug-in that embeds Python (through pybind11) to
    process images with a Python script. Described by its author as test
    code, tested in DaVinci Resolve 16, and built with Visual Studio
    against the OpenFX 1.4 headers and Support library. No license is
    stated. Last updated in 2020.

`pyofx <https://github.com/davebarkeruk/pyofx>`__
    A command-line OpenFX host written in Python 3, which loads plug-in
    bundles through ``ctypes``. It lists the plug-ins in a bundle and
    their parameters, and renders a single frame in the filter context
    with default parameter values, or in the filter or general context
    from a JSON file of parameter values, image paths and frame size.
    MIT license. Last updated in 2020.

Rust
====

`openfx-rs <https://github.com/kreantio/openfx-rs>`__
    Rust crates for OpenFX: ``openfx`` (low-level bindings to the C API
    and a thin wrapper over them), ``opk`` (a framework for writing
    plug-ins) and ``ohk`` (a framework for writing hosts), published on
    crates.io. BSD-3-Clause.

`OpenDefocus <https://opendefocus.github.io/opendefocus/>`__
    A Rust library that simulates lens defocus and bokeh by convolution,
    on the GPU through wgpu (Vulkan or Metal). Its OpenFX plug-in,
    `opendefocus-ofx <https://github.com/opendefocus/opendefocus/tree/main/crates/opendefocus-ofx>`__,
    is written in Rust on its own declarations of the OpenFX C API.
    EUPL-1.2.
