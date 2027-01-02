.. SPDX-License-Identifier: CC-BY-4.0
.. _demoHostsGuide:

============================================
The Demo Hosts: hostDemo and the Python Host
============================================

openfx ships two sample hosts built on the HostSupport library
(``HostSupport/``, the ``ofxh*`` classes):

- **hostDemo** (``HostSupport/examples/hostDemo*``), a C++ command-line
  host. It loads one plug-in, creates one instance on generated or PFM
  inputs, renders a few frames and writes the output images, with an
  optional JSON report of every action. The plug-in repositories' CI
  runs their plug-ins under it.
- **the Python host**: the HostSupport Python bindings (the ``ofxh``
  module, ``HostSupport/python``), and the ``ofxhost`` package on top of
  them (``HostSupport/examples/python``). ``ofxhost`` renders plug-ins
  from Python tests in-process, or in a worker process of its own with
  ``isolate=True``, and has a
  sample host that runs a graph of plug-in instances, described in JSON,
  over a frame sequence.

Use hostDemo to check that a plug-in loads, describes itself and renders
in a simple, predictable host, and to compare its output with reference
images in CI. hostDemo is frozen: it gets bug fixes and test hooks only,
no new features. Use the Python host for what hostDemo can't do (for
example, inputs with RGB or Alpha components, plug-ins connected in a
graph, image sequences, reader and writer plug-ins), and as the starting
point of a new host written in Python.

Both are also example code for host authors: they show which HostSupport
classes a host derives from, and the order in which a host calls the
actions.

This chapter is the reference for hostDemo's host profiles and test hooks,
which ``python -m ofxhost.hostdemo`` shares: each has its section below,
with what the Python host takes for it. The reference for the file
formats, the input specifications, the JSON documents and the ``ofxhost``
API is
`HostSupport/examples/python/README.md
<https://github.com/NatronGitHub/openfx/blob/master/HostSupport/examples/python/README.md>`__,
and this chapter points to the sections of that file.


Building the Demo Hosts
=======================

With CMake, two options of the top-level ``CMakeLists.txt`` build them
(both turn on ``OFX_BUILD_HOSTSUPPORT``):

- ``BUILD_EXAMPLE_HOSTS`` builds hostDemo and the other example programs
  of ``HostSupport/examples``, ``cacheDemo`` and ``propsetDump``, and the
  check programs of ``HostSupport/tests`` (``suiteHandleChecks``,
  ``multiThreadChecks`` and the GPU components' checks: functional checks in ``functional/``,
  regression checks in ``regression/``). They are skipped when ``OFX_SUPPORTS_MULTITHREAD``
  is on, because they don't implement the multi-thread suite functions
  that option makes pure virtual.
- ``OFX_PYTHON_BINDINGS`` builds the ``ofxh`` module. It needs Python 3.10
  or later and `nanobind <https://github.com/wjakob/nanobind>`__ (found
  through ``python -m nanobind --cmake_dir``, or ``nanobind_DIR``).
  ``ofxhost`` and ``ofxh`` also need NumPy, and the tests pytest.
- ``OFX_TEST_OFXH_PYTHON`` (the absolute path of a Python, in a build
  without ``OFX_PYTHON_BINDINGS``) registers the pytest tests against the
  ``ofxh`` module installed in that Python (see `Running the Tests`_).

.. code-block:: sh

   cmake -S . -B build -G Ninja -DCMAKE_BUILD_TYPE=Release \
       -DBUILD_EXAMPLE_PLUGINS=ON -DBUILD_EXAMPLE_HOSTS=ON -DOFX_PYTHON_BINDINGS=ON
   cmake --build build -j4

hostDemo is then ``build/HostSupport/examples/hostDemo``, the module is in
``build/HostSupport/python`` (put that directory in ``PYTHONPATH``), and
the sample plug-ins are in ``build/Plugins``.

The Makefiles build hostDemo too, but not the ``ofxh`` module:
``make -C HostSupport`` builds the library, then
``make -C HostSupport/examples`` builds the example hosts into
``HostSupport/examples/<OS>-release`` (``<OS>-debug`` with
``DEBUG=true``). Both builds use the system's expat. Without the module,
only the ``test_hostdemo_alone`` tests of ``HostSupport/examples/tests`` can
test a Makefile-built hostDemo (see `Running the Tests`_);
``.github/scripts/make-build-test.sh`` runs them.

The ``ofxh`` module and the ``ofxhost`` package
(``HostSupport/examples/python/ofxhost``) can also be installed as one
Python package, ``ofxhost`` (Python 3.10 or later, with NumPy). PyPI has
wheels for CPython 3.11 to 3.15 on Linux (x86_64 and aarch64, glibc 2.34
or later), macOS 14 or later (arm64 and x86_64) and Windows (x86_64),
built with openfx's default options (no GPU rendering: build from a
checkout for that):

.. code-block:: sh

   pip install ofxhost

To build it from a checkout instead (on Windows, the module then needs
the Visual C++ Redistributable, which the PyPI wheels bundle):

.. code-block:: sh

   pip install ./HostSupport/python

This runs CMake through scikit-build-core, and builds only HostSupport and
the module. It needs a C++17 compiler and CMake 3.21 or later, and links
a pinned expat release statically, downloaded by the build (offline:
``-C cmake.define.FETCHCONTENT_SOURCE_DIR_EXPAT=<its extracted tarball>``;
the system's expat: ``-C cmake.define.OFX_PYTHON_EXPAT_STATIC=OFF``).
``HostSupport/python/pyproject.toml`` documents the
options (for example, ``--no-build-isolation`` to use the nanobind and
scikit-build-core already installed, and ``-C cmake.define.<option>=...``
to change an openfx option). The wheel has three console scripts:
``ofxhost`` (the sample host's command line, below), ``ofxhost-minimal``
(the minimal host) and ``ofxhost-hostdemo`` (hostDemo's command line).

The ``ofxhost`` command line also reads a configuration file (TOML): the
plug-in path, the scan options and the GPU settings, as defaults of its
options. It is ``--config FILE``, else ``$OFXHOST_CONFIG`` (``none``: no
file), else the user's file; the README's
`command line <https://github.com/NatronGitHub/openfx/blob/master/HostSupport/examples/python/README.md#the-sample-host-and-its-command-line>`__
section lists the keys. The Python API, ``ofxhost-minimal`` and
``ofxhost-hostdemo`` never read it.


hostDemo
========

Running a Plug-in
-----------------

hostDemo looks for plug-ins in ``OFX_PLUGIN_PATH`` and in the standard
plug-in locations (``--no-std-paths`` skips those). By default it renders
the Support library's Invert example, ``net.sf.openfx.invertPlugin``, in
the filter context, at times 0 and 1, on a PAL SD project, and writes
``Output.0.ppm`` and ``Output.1.ppm``. Its options choose the plug-in and
context, the inputs, the parameter values and keys, the frames, the
render scale and window, and the output format. ``hostDemo -h`` prints
them:

`hostDemo.cpp <https://github.com/NatronGitHub/openfx/blob/master/HostSupport/examples/hostDemo.cpp>`__

.. literalinclude:: ../../../HostSupport/examples/hostDemo.cpp
   :language: c++
   :start-at: "Usage: "
   :end-at: Exit status: 0 on success

For example, to render the Basic example in the general context, with a
key on its ``scale`` parameter, as float PFM files, and to write a report:

.. code-block:: sh

   OFX_PLUGIN_PATH=build/Plugins build/HostSupport/examples/hostDemo \
       -p net.sf.openfx.basicPlugin -c general -i Source=ramp -i Mask=none \
       -s scale@0=1 -s scale@1=2 --format pfm --report report.json

``-c generator`` renders a generator, such as the Support library's Noise
example, in the generator context: the plug-in has no mandated input
clip, only its ``Output`` clip, and its region of definition defaults to
the project extent (``ofxImageEffect.h``: "generator context - defaults
to the project window"). An optional input clip that the plug-in defines
gets the default input unless ``-i Clip=none`` disconnects it.

Parameters given with ``-s`` are set after the create instance action, as
a user would set them, each followed by an instance changed action. A
host that loads a saved project would instead set them before the create
instance action, with no instance changed action: the graph host does
that (see below).

The exit status is 0 if every action succeeded. The output image is
filled with NaN (float) or ``0xCD`` bytes before each render, and a float
render that leaves NaN pixels fails, unless ``--allow-unwritten`` is
given (with ``--nonfinite-inputs``, only the NaN ``0x7fc0cdcd`` counts,
see below). A render on a GPU (``--gpu``) never uploads the output's
pixels: its device image (or OpenGL texture) is cleared, on the device
where it can be, to the same NaN for a float output, so the pixels that
the plug-in leaves unwritten come back as that NaN and are found too; a
byte, short or half output starts transparent black on a GPU. The GPU
components of HostSupport clear the output to 0 unless the host gives
them another float pattern (``floatOutputClearBits`` in each component's
``Hooks``; ``gpu_float_output_clear_bits`` in ``ofxh.init()``).

Multiple Resolutions
--------------------

hostDemo and the Python host report
:c:macro:`kOfxImageEffectPropSupportsMultiResolution` 1: their images may be
of any size and offset from the origin. A plug-in that declares 0 gets its
images in one frame, the project extent rooted at the origin (PAL SD:
0,0 to 768,576 in canonical coordinates): its output's region of
definition is that frame, and so is every input's. Each input image is
cropped to the frame where it extends beyond it (negative coordinates
included), and padded with black and transparent pixels where it falls
short, as the specification prefers ("pad images with an appropriate
amount of black/transparent pixels", ``ofxProcessingArch.rst``). An input
covers the whole frame, cropped to the region the plug-in asks for if it
supports tiles. The same applies to every plug-in in a host that reports
0: ``--ofx11``, or a Python host that sets the property to 0. The report
gives the inputs' own regions of definition, before the crop and pad.

The JSON Documents
------------------

- ``--report file.json`` writes the report of the run, even if it failed:
  the plug-in, the inputs, every action and its status, the clip
  preferences, the time domain, and for each time and view the region of
  definition, isIdentity, the frames needed, the regions of interest, the
  render (its status and its wall-clock time in seconds; for a frame
  rendered on a GPU, also the time of its uploads, of the render action
  and of the readback: with OpenCL, CUDA and Metal, the uploads are only
  queued, except with CUDA when the plug-in doesn't use the host's
  stream, and the readback first waits for every queued copy and the
  render, so a copy still running when the render action starts counts in
  the render or the readback; a CUDA copy from pageable memory may still
  wait for the stream before it returns, as `CUDA's API synchronization
  behavior
  <https://docs.nvidia.com/cuda/cuda-driver-api/api-sync-behavior.html>`__
  allows), and statistics
  and a CRC of the output image. It ends with the
  parameter values, the messages and the progress calls of the plug-in.
- ``--describe file.json`` describes the plug-in in all its contexts,
  without creating an instance: its effect flags, clips and parameters.
  It can't be used with ``--report``.

Both have a ``schema`` and a ``schemaVersion``. Their contents are
documented in the
`hostDemo JSON <https://github.com/NatronGitHub/openfx/blob/master/HostSupport/examples/python/README.md#hostdemo-json>`__
section of the README, and the input specifications and output files in
`hostDemo file formats <https://github.com/NatronGitHub/openfx/blob/master/HostSupport/examples/python/README.md#hostdemo-file-formats>`__.

An OFX 1.4 Host: ``--ofx14``
----------------------------

Plug-ins should still work in hosts that only implement OFX 1.4. With
``--ofx14``, hostDemo behaves as such a host: the host descriptor has
only the OFX 1.4 host properties (reading another one, such as
:c:macro:`kOfxParamHostPropSupportsStrChoice`,
:c:macro:`kOfxImageEffectPropCPURenderSupported`, the colour management
or the Natron properties, gives :c:macro:`kOfxStatErrUnknown`),
``fetchSuite`` returns only the OFX 1.4 suites (no draw suite, OpenCL
program suite, plane or Vegas suites), ``OfxSetHost`` is not called,
StrChoice and Bytes parameters can't be defined (``paramDefine`` returns
:c:macro:`kOfxStatErrUnknown`), Choice parameters have no
:c:macro:`kOfxParamPropChoiceEnum` (a Natron extension on them: OFX 1.5
defines it for StrChoice parameters only), clips have no
:c:macro:`kOfxImageClipPropFormat` (a Natron extension), and one view is
rendered: even in the stereo builds (the Nuke or Vegas extension), the
output files have no ``l`` or ``r`` suffix (``<prefix>.<t>``), and the
keys of ``RenderResult.outputs`` are plain times, not ``(t, "l")`` or
``(t, "r")``. The actions get no argument that the host doesn't offer: no
view (``kFnOfxImageEffectPropView``) and no plane
(``kOfxImageEffectPropRenderPlanes``, ``kOfxImageEffectPropIdentityPlane``)
of the Nuke extensions, no render view, views to render or render quality
of the Vegas extensions, no OpenGL context data or transform edges of the
Natron extensions, and none of the OFX 1.5 arguments (the GPU render
arguments other than OpenGL's, the thumbnail render, the render without
spatial awareness; the interacts' draw context stays, since plug-ins read
it only with the draw suite, which this host doesn't offer); the OpenGL
context actions get no arguments at all, as the OFX specification says. HostSupport passes an argument only to a host
that offers it: for the Nuke views and planes, a host with the plane suite
V2; for the Vegas arguments, the Vegas stereoscopic suite, which stands
for the whole Vegas extension; for the others, a host descriptor that has
the host property of their feature (the Natron host properties, the OFX
1.5 GPU render properties, :c:macro:`kOfxImageEffectPropCPURenderSupported`).
It uses its own
plug-in cache file, ``hostDemoPluginCache-ofx14.xml``, because a plug-in
may describe itself differently to an OFX 1.4 host. The report's
``host.profile`` is ``"ofx14"`` (else ``"default"``). ``python -m
ofxhost.hostdemo`` takes the same option, and ``ofxhost.render()`` takes
it in ``extra_args``.

An OFX 1.1 Host: ``--ofx11``
----------------------------

Some hosts still implement OFX 1.1: VEGAS Pro, for one (openfx-misc's
``README-hosts.txt``). With ``--ofx11``, hostDemo behaves as such a host:
the host descriptor has only the OFX 1.1 host properties, and API version
1.1 (no :c:macro:`kOfxPropVersion`,
:c:macro:`kOfxImageEffectInstancePropSequentialRender` or
:c:macro:`kOfxPropHostOSHandle`); it has no tiles, no multi-resolution
(every plug-in's inputs are cropped and padded, see above), no overlays
or custom interacts, byte and float
depths only (``-d short`` is an error), and a single clip pixel aspect
ratio (:c:macro:`kOfxImageEffectPropSupportsMultipleClipPARs` 0).
``fetchSuite`` returns the OFX 1.1 suites but the interact suite,
which VEGAS lacks, plus the message suite V2, which VEGAS Pro 12 lists
(no progress suite V2, parametric parameter, OpenGL render or dialog
suite); it refuses persistent messages (:c:macro:`kOfxStatFailed`, and
they are not in the report), as DaVinci Resolve and Fusion 2026 do.
``OfxSetHost`` is not called. The double
parameters have no :c:macro:`kOfxParamPropDefaultCoordinateSystem` (OFX
1.2; as with ``--no-normalised-defaults``, below), and the plug-in
descriptors and instances no
:c:macro:`kOfxImageEffectInstancePropSequentialRender`, which other hosts
lack on the descriptor. As with ``--ofx14``, Choice parameters have no
:c:macro:`kOfxParamPropChoiceEnum`, clips no
:c:macro:`kOfxImageClipPropFormat`, and the actions get no argument that
the host doesn't offer; nor, since the host descriptor lacks their host
properties, the OFX 1.2 to 1.4 render arguments: no sequential or
interactive render status (OFX 1.2), no OpenGL enabled flag (OFX 1.3) and
no draft render (OFX 1.4). One view is rendered. As in every
profile, a plug-in may set the clip depths and pixel aspect ratios in its
clip preferences only if both the host and the plug-in support multiple
clip depths and pixel aspect ratios: otherwise hostDemo refuses the
write. The option can't be combined with ``--ofx14``, ``--multiplane``,
``--opengl-describe`` or ``--gpu=opengl``. It uses its own
plug-in cache file, ``hostDemoPluginCache-ofx11.xml``, and the report's
``host.profile`` is ``"ofx11"``. ``python -m ofxhost.hostdemo`` takes the
same option (``ofxh.init(profile="ofx11")``); ``ofxhost.render()``
doesn't take it in ``extra_args``.

Normalised Parameter Defaults: ``--no-normalised-defaults``
-----------------------------------------------------------

``--no-normalised-defaults`` makes hostDemo a host without normalised
parameter defaults, a host from before OFX 1.2 or one that ignores them:
the double parameter descriptors have no
:c:macro:`kOfxParamPropDefaultCoordinateSystem`, so a plug-in's set of it
fails (:c:macro:`kOfxStatErrUnknown`), the Support library's
``supportsDefaultCoordinateSystem()`` is false, and the defaults are taken
as canonical coordinates. The report's ``params`` then show the values
such a host gives. ``python -m ofxhost.hostdemo`` takes the same option
(``ofxh.init(normalised_defaults=False)``), and ``ofxhost.render()`` takes
it in ``extra_args``.

The Host's Components: ``--components``
---------------------------------------

hostDemo's host descriptor lists RGBA and Alpha in
:c:macro:`kOfxImageEffectPropSupportedComponents`. ``--components
rgba,rgb,alpha`` (distinct ``rgba``, ``rgb`` or ``alpha``, in order) sets
that list, so that a plug-in which offers an RGB output only to a host
that supports RGB (the generators of openfx-supportext, for example) can
be tested: it then gets an RGB output, which the report's
``clipPreferences.clips.Output.components`` shows, and which is written
as a PF file (PFM) or a PPM. Only what a plug-in reads changes: the
images themselves may have any of the
three components, whatever the list. A list other than the default
(``rgba,alpha``) uses its own plug-in cache file, e.g.
``hostDemoPluginCache-components-rgba-rgb-alpha.xml``, because a plug-in
may describe itself differently to such a host. ``python -m
ofxhost.hostdemo`` takes the same option, and ``ofxhost.render()`` takes
it in ``extra_args``.

Ignored Component Requests: ``--keep-components``
-------------------------------------------------

``--keep-components=output``, ``inputs`` or ``all`` makes hostDemo a host
that ignores the components a plug-in requests in
:c:macro:`kOfxImageEffectActionGetClipPreferences`: the output keeps
HostSupport's default (``setDefaultClipPreferences()``: the most chromatic
components of the connected inputs as their clips support them, RGBA if
they mix Alpha and colour, RGBA without a connected input, as the output
clip supports them; in the filter, paint and retimer contexts, the
Source's; in the transition context, the union of SourceFrom's and
SourceTo's), the inputs keep their source's (as the clip supports them: no
remap, not even HostSupport's default remap of an optional input to the
components of the other inputs), or both. The clips'
:c:macro:`kOfxImageClipPropComponents`, the images and the report's
``clipPreferences.clips`` say what the host
delivers, so a plug-in can be tested for how it handles such a host. The
option has no effect on the plug-in cache. Both hosts override
``ImageEffect::Host::keepClipComponents()`` for it: ``python -m
ofxhost.hostdemo`` takes the same option (``ofxh.init(keep_components=...)``);
``ofxhost.render()`` doesn't take it in ``extra_args``.

Multi-Plane Inputs: ``--multiplane``
------------------------------------

``--multiplane`` (builds with ``OFX_EXTENSIONS_NUKE``; not with
``--ofx14`` or ``--ofx11``) makes hostDemo a multi-plane host, as Nuke is:
the host descriptor has ``kFnOfxImageEffectPropMultiPlanar`` 1, with the
plane suite (V1 and V2) that HostSupport implements. ``-i
Clip@Plane=spec`` gives an input an extra plane: ``Plane`` is
``ForwardMotionVector``, ``BackMotionVector``, ``StereoDisparityLeft`` or
``StereoDisparityRight`` (the ``kFnOfxImagePlane*`` names without
``uk.co.thefoundry.OfxImagePlane``), and ``spec`` any ``-i`` spec but
``none``: the plane's two components (u, v or x, y) are the first two of
the spec's pattern or file, at the clip's depth, over the clip's region
of definition. A plug-in fetches it with ``clipGetImagePlane`` (an image
of ``kFnOfxImageComponentMotionVectors`` or
``kFnOfxImageComponentStereoDisparity`` components, opaque); a plane that
isn't given gives no image. ``kFnOfxImageEffectPropComponentsPresent``
lists "the planes present" (``nuke/fnOfxExtensions.h``): the colour plane,
then the given ones. Before each render, hostDemo calls the plug-in's
GetClipComponents action, and the report gives the planes it needs and its
pass-through clip; hostDemo still renders the colour plane only (the
output has no other plane). There are no dynamic choices
(``kNatronOfxParamHostPropSupportsDynamicChoices`` stays 0), so the
multi-plane plug-ins of openfx-supportext see a "V1" host, with the
built-in planes only. The option has its own plug-in cache file,
``hostDemoPluginCache-multiplane.xml``.

``python -m ofxhost.hostdemo`` takes the same option, on the multi-plane
support of the ``ofxh`` module (builds with the Nuke extension): a host
on ``ofxh`` lists an input's planes in
``ClipInstance.components_present``, gets
``get_image(..., plane="BackMotionVector")`` for those (the short names of
``-i``; ``ofxh.ofx_name("plane", ...)`` gives the OFX ones), and returns
(H, W, 2) arrays; ``ImageEffectInstance.get_clip_components_action()``
runs the GetClipComponents action. ``ofxhost.render()`` doesn't take the
option in ``extra_args``.

Views: ``--views``
------------------

``--views=name[:WxH],...`` (builds with ``OFX_EXTENSIONS_NUKE``; not with
``--ofx14`` or ``--ofx11``, which have one view) renders these views
instead of left and right, e.g. ``--views=left,right,center:400x300``: 1
to 7 views, with distinct names (ignoring the case) of letters, digits
and ``_``, starting with a letter. The plug-in gets their names and
number (the plane suite V2's ``getViewName`` and ``getViewCount``,
``nuke/fnOfxExtensions.h``), each time and view is rendered, in order,
into ``<prefix>.<t><name>`` (e.g. ``out.0center.pfm``), and the report's
renders have their ``view`` index (the clips are set to each view before
its actions, as in every run). The default input pattern has the colour
of its view, times its grey level: red, cyan, green, magenta, blue,
yellow and white, and black for an index that isn't one of the views;
without ``--views`` it stays grey, or red and cyan in the Vegas builds.
``:WxH`` sets the region of definition of the inputs in that view to (0,
0, W, H) in canonical coordinates (W and H integers in [1, 1000000]; the
default is 768x576), except for ``rod:`` and ``file:`` inputs, which keep
theirs, and for a plug-in without multiple resolutions, whose inputs all
have the project frame as their region of definition (as without
``--views``). An index that isn't one of the views gets the default
768x576. The project and the clips' format stay PAL SD. This is for the
tests of multi-view plug-ins. ``python -m ofxhost.hostdemo`` takes the
same option; ``ofxhost.render()`` doesn't take it in ``extra_args``.

The View Parameters: ``--view-params``
--------------------------------------

The Nuke extension (``nuke/fnOfxExtensions.h``) has two parameter types
whose values are views: ``kFnOfxParamTypeViewChooser``, a "1D int
param", and ``kFnOfxParamTypeViewPair``, a "2D int param". By default
hostDemo doesn't have them: ``paramDefine`` returns
``kOfxStatErrUnknown``, and a plug-in defines its fallback, e.g. an
Integer and an Integer2D parameter (the Support library's
``defineViewChooserParam`` and ``defineViewPairParam`` return NULL).
With ``--view-params`` (builds with ``OFX_EXTENSIONS_NUKE``), hostDemo
has them: ``paramDefine`` accepts them with the properties of an Integer
and an Integer2D parameter (``Host::supportsNukeViewParams()``), and the
instances are integer parameters (one and two dimensions) whose type is the
view type, which ``--describe`` and the report give, and which ``-s``
sets as integers. Without the option, the Tester plug-in defines its
fallback, an Integer and an Integer2D parameter of the same names. This
also works with ``--ofx14`` and ``--ofx11`` (the
view parameters are parameter types of the extension, not host
properties or suites). The plug-in cache file is the same: the
parameters are described in
:c:macro:`kOfxImageEffectActionDescribeInContext`, which the cache doesn't
keep. ``python -m
ofxhost.hostdemo`` takes the same option (``ofxh.init(view_params=True)``);
``ofxhost.render()`` doesn't take it in ``extra_args``.

Parametric Parameters: ``--parametric``
---------------------------------------

By default hostDemo has no parametric parameter suite: ``paramDefine``
of a parametric parameter returns ``kOfxStatErrUnsupported`` (with
``--ofx11``, a host from before the type, ``kOfxStatErrUnknown``), and a
plug-in that tests ``kOfxParametricParameterSuite`` first defines its
fallback, or none. With ``--parametric`` (the CMake build, with
``OFX_HOSTSUPPORT_PARAMETRIC_EXAMPLE``; the Makefile build refuses the
option), hostDemo offers HostSupport's example suite (version 1, curves
smooth between their control points, that don't animate). An instance
starts with the curves the plug-in set on the descriptor, and the renders
use them; ``--describe`` lists the parameter, and the report gives it with
a null value (hostDemo doesn't report curves).

``-s NAME:C=X0,Y0,X1,Y1,...`` sets the control points (X, Y) of curve C
of a parametric parameter, from 0 to its
``kOfxParamPropParametricDimension`` minus 1, replacing that curve's
points, and is followed by an instance changed action like any ``-s``,
whose entry in the report names the parameter and gives the points, not
the curve (the action itself names only the parameter). ``-s
NAME=X0,Y0,...``, without the curve, sets the only curve of a
parametric parameter with one curve, and is an error for one with
several. No points (``-s NAME:C=``) leave the curve without control
points, which makes it the identity. The points are sorted by X; the
values are finite decimals, as everywhere on the command line. The
curves don't animate, so ``-s NAME@T=...`` is an error.

Between two control points the curve is smooth, as Natron's smooth
curves: a cubic curve whose slope at each control point is the
Catmull-Rom slope (the slope between the previous and the next control
points), zero at a local minimum or maximum (as
``kOfxHostParametricInterpolationSmooth`` of this fork's version 2
extension of ``ofxParametricParam.h`` says), and shortened, as Natron
does, where the curve would otherwise go beyond the values of the two
control points around it. At the first
and the last control point the second derivative is zero. A curve with
two control points is the line between them. Before the first control
point and after the last one the curve is constant. The option works with
``--ofx14`` (OFX 1.4 has the suite), not with ``--ofx11`` (OFX 1.1 has no
parametric parameters: a usage error). It is not the default, because the
renders of plug-ins with an optional parametric parameter change with it
(openfx-misc's ColorCorrect, Retime and TimeDissolve, whose tests expect
their fallback curves). The plug-in cache
file is the same. ``python -m ofxhost.hostdemo`` takes the same option
(``ofxh.init(parametric=False)`` without it); ofxh's own default is to
offer the suite.

Folded Transform Edges: ``--transform-edges``
---------------------------------------------

A host that folds a chain of transforms into one matrix attached to an
image (``kFnOfxPropMatrix2D``, ``nuke/fnOfxExtensions.h``) can also fold
their edge handling, and set it on the image
(``kNatronOfxImageEffectPropTransformEdges``, ``ofxNatron.h``); it says
so with ``kNatronOfxImageEffectHostPropSupportsTransformEdges``. hostDemo
folds no transforms. ``--transform-edges=N`` (builds with
``OFX_EXTENSIONS_NATRON``) is a test hook for the plug-ins that read
these properties: the host property is 1, and every input image that
accepts a transform (its clip sets ``kFnOfxImageEffectCanTransform``)
gets an identity ``kFnOfxPropMatrix2D`` and the edge value N, 0 (none),
1 (black outside) or 2 (extend edges); any other value is a usage error.
In a GPU render, the image's device copy or texture has them too.
A real host folds transforms and their edge handling; hostDemo folds
nothing: it never calls ``kFnOfxImageEffectActionGetTransform``, and its
own ``kFnOfxImageEffectCanTransform`` stays 0. The pixels don't change:
a plug-in that ignores the two properties renders the same. With N = 2,
render full frames: the plug-ins' regions of interest may not include
the edge strip, so a render of a ``--window`` can differ from a host
that folds transforms. The option is refused with ``--ofx14`` and ``--ofx11``
(hosts without the extension), and has its own plug-in cache file
(``hostDemoPluginCache-transform-edges.xml``: the plug-ins can read the
host property when they describe themselves). ``python -m
ofxhost.hostdemo`` takes the same option (``ofxh.ImageData``'s
``transform`` and ``transform_edges``). ``ofxhost.render()`` doesn't take it in
``extra_args``.

Choice Params as StrChoice Params: ``--strchoice``
--------------------------------------------------

The Support library's ``defineChoiceParamByID()`` defines a
:c:macro:`kOfxParamTypeStrChoice` parameter only on a host that has
StrChoice parameters (:c:macro:`kOfxParamHostPropSupportsStrChoice`) and
restores a Choice parameter saved in a project as a StrChoice parameter
of the same name (``kNatronOfxParamHostPropRestoresChoiceAsStrChoice``,
``ofxNatron.h``); a parameter that animates also needs
:c:macro:`kOfxParamHostPropSupportsStrChoiceAnimation`. Elsewhere it is
a Choice parameter. hostDemo has StrChoice parameters, but by default
not the two other properties, so these parameters are Choice parameters.
``--strchoice`` (builds with ``OFX_EXTENSIONS_NATRON``) is a test hook
that sets both to 1, as Natron does: these parameters are then StrChoice
parameters, whose values are option IDs: ``-s NAME=ID`` sets one, and
``--describe`` and the report give its value and default as option IDs.
An index or a label isn't an option ID: like any value that isn't one of
its option IDs, it gives the default, with a warning on stderr, so a
command line that sets these parameters by index needs their IDs with
the option. A StrChoice parameter that animates keeps keys, by option
ID, held until the next key, as a Choice parameter's: ``-s NAME@T=ID``
sets one, and so can the plug-in. The report gives its keys as
``[[time, ID]...]`` and its value in each render, as for a Choice
parameter. Without the option, StrChoice parameters don't animate and
have no keys in the report, as before.
hostDemo loads no project. The option is refused with
``--ofx14`` and ``--ofx11`` (hosts without StrChoice parameters), and
has its own plug-in cache file (``hostDemoPluginCache-strchoice.xml``:
the plug-ins can read the host properties when they describe
themselves). ``python -m ofxhost.hostdemo`` takes the same option, and
``ofxhost.render()`` and ``ofxhost.describe()`` take it in
``extra_args``.

Clip Formats: ``%x1,y1,x2,y2``
------------------------------

A clip's format (:c:macro:`kOfxImageClipPropFormat`, a Natron extension)
is, for a ``file:`` input, the file's pixel bounds at render scale 1.
``%x1,y1,x2,y2`` after the file's name and its ``@x1,y1`` offset
(``file:in.pfm@10,10%0,0,720,576``) is a test hook that sets another one,
the format of a cropped or padded image: in pixels at render scale 1,
whatever ``--scale`` and ``@x1,y1`` are, four integers with x1 < x2 and
y1 < y2 in [-1000000, 1000000]. A ``%...`` that isn't four integers is
part of the file name, as is one before ``@x1,y1``, and a plane (``-i
Clip@Plane=spec``) refuses it: a plane has its clip's format. The
property is the Natron extension's, so the hook needs a build with it,
and is refused with ``--ofx14`` and ``--ofx11``. The report gives each
clip's ``format`` in its ``clipPreferences``. ``python -m
ofxhost.hostdemo`` and ``ofxhost.render()`` take it too, with the same
checks, and so do the graph host's ``file:`` inputs, which have no OFX
1.4 profile (without the Natron extension, their format is not read).

Clip Frame Ranges: ``~first,last`` and ``--unconnected-frame-range``
--------------------------------------------------------------------

Every input clip of hostDemo has the frame range 0 to 25
(:c:macro:`kOfxImageEffectPropFrameRange`, "the frame range over which a
clip has images", and :c:macro:`kOfxImageEffectPropUnmappedFrameRange`,
the same since hostDemo maps no frame rate), a second of PAL. Two test
hooks change it, for the plug-ins whose time domain or whose fetches
depend on their inputs' ranges. Every input spec but ``none`` may end
with ``~first,last``, before its ``#`` suffixes (``ramp~1,10#rgb``; a
``file:`` input's comes after ``%x1,y1,x2,y2`` and before ``#premult``):
two finite numbers with first <= last, the frame range of that clip. The
images don't change: a file is the same image at every time, and the
``default`` input draws the time, which shows the frame that a plug-in
fetched (its grey level is the time at float depth: use ``-d float`` to
read it). Give two inputs disjoint ranges (``default~0,9`` and
``default~100,109``), and the fetched time also tells which input was
fetched, as an AppendClip test needs. As for ``@x1,y1``, a ``~...`` that isn't two numbers is part of
a file name (and makes any other spec invalid), and a plane
(``-i Clip@Plane=spec``) refuses it: a plane has the frame range of its
clip. The specification has no value for an infinite frame range;
:c:macro:`kOfxFlagInfiniteMin` and :c:macro:`kOfxFlagInfiniteMax`, which
flag infinite rectangles, give the range that a test of an "infinite"
input can use: ``~-2147483648,2147483647``.
``--unconnected-frame-range=X1,X2`` sets the
frame range of the disconnected inputs (``-i Clip=none``), any two finite
numbers, X1 > X2 included. The specification doesn't say what a host
reports for a clip that isn't connected, so the option lets a test choose:
``1,0`` is an empty range, which a plug-in that wrongly uses a
disconnected clip's range can't mistake for frames; ``0,0`` is
HostSupport's default value of the property; the project's range, 0 to 25
in hostDemo (its timeline bounds), is what Natron gives
(``OfxClipInstance::getFrameRange()`` in
https://github.com/NatronGitHub/Natron/blob/RB-2.6/Engine/OfxClipInstance.cpp),
and hostDemo's default. Both hooks are core OFX, so they work with
``--ofx14`` and ``--ofx11``. The report and the plug-in cache files don't
change (the report has the spec as given). ``python -m ofxhost.hostdemo``
takes both, and ``ofxhost.render()`` and the graph host's spec inputs
take ``~first,last``.

Non-Finite Inputs and Pixel Aspect Ratio: ``--nonfinite-inputs`` and ``--par``
-------------------------------------------------------------------------------

hostDemo refuses an input file that holds an inf or NaN value, because it
fills its float output images with NaN before each render, and a NaN left
in the output marks a pixel that the plug-in didn't write. A plug-in that
passes a NaN through from its input would then fail. ``--nonfinite-inputs``
is a test hook that accepts inf and NaN in the input files (wherever it is
on the command line). The output images are then filled with one NaN bit
pattern, ``0x7fc0cdcd``, and only that pattern marks an unwritten pixel: a
NaN that the plug-in wrote, whatever its bits (one it copied from an
input, or the default NaN that an operation such as inf - inf makes), is
a value, which the report's ``nan`` counts. Only that pattern causes the
unwritten-pixels error (or the warning, with ``--allow-unwritten``). An input file may hold no NaN with that payload, whatever its
sign and quiet bit (``0x7f80cdcd``, ``0xffc0cdcd``...): converting a
signalling NaN, as the input path's float to double to float conversion
and any arithmetic do, quiets it, and a negation or ``fabs()`` changes its
sign, so
a plug-in would write the sentinel from such an input. Use ``-d float``:
byte and short inputs get 0 for a NaN and are clamped to [0, 1] as
before. With ``--gpu``, a float output is cleared to ``0x7fc0cdcd`` too
(see above).

Every clip of hostDemo has the project's pixel aspect ratio, 768/720 (PAL),
and hostDemo has no multiple clip PARs
(:c:macro:`kOfxImageEffectPropSupportsMultipleClipPARs` 0): "If the host
sets this to 0, then all effect's input and output clips will always have
the same pixel aspect ratio, and the plugin may not remap them"
(``ofxClipPreferences.rst``). ``--par=X`` (0.01 <= X <= 100) is a test hook that sets
the pixel aspect ratio of the project
(:c:macro:`kOfxImageEffectPropProjectPixelAspectRatio`) and so of every
clip and image (:c:macro:`kOfxImagePropPixelAspectRatio`): a file input's
region of definition is its pixels at that PAR, the renders are in pixels
at that PAR, and the default input's format is 768/X pixels wide
(rounded). A
per-clip value would break the rule above for any two connected inputs.
Both hooks are core OFX, so they work with ``--ofx14`` and ``--ofx11``.
Without them, the renders, the report and the plug-in cache files don't
change. ``python -m ofxhost.hostdemo`` takes both (the ``ofxh`` instance's
``project_pixel_aspect_ratio`` and ``output_nan_bits``).

The Thread Count: ``--threads N``
---------------------------------

HostSupport's multi-thread suite (``OfxMultiThreadSuiteV1``) reports one
CPU by default, so a plug-in's ``multiThread()`` runs its function on the
render's thread only. ``--threads N`` is a test hook that sets the suite's
thread count to N, an integer from 1 to 4294967295 (the largest unsigned
int), of which at most 1024 are used; the default is 1.
``multiThreadNumCPUs()`` then gives min(N, 1024), and
``multiThread(func, nThreads)`` runs func on at most that many threads:
"*nThreads* can be more than the value returned by multiThreadNumCPUs,
however the threads will be limited to the number of CPUs returned by
multiThreadNumCPUs" (``ofxMultiThread.h``). During a GPU render the suite
reports 1 and runs func on the render's thread only, whatever N. The
thread count is core OFX, so it works with ``--ofx14`` and ``--ofx11``,
and the report and the plug-in cache files don't change.
``python -m ofxhost.hostdemo`` and ``ofxhost.render()`` (in
``extra_args``) take it too (``ofxh.set_num_threads()``, restored after
the run).

Fielded Clips: ``--field-order``, ``--field-to-render`` and ``--setable-fielding``
----------------------------------------------------------------------------------

hostDemo's clips are progressive PAL: every input clip has the field
order (:c:macro:`kOfxImageClipPropFieldOrder`) none, and the render
actions get the field to render
(:c:macro:`kOfxImageEffectPropFieldToRender`) none. Two test hooks change
that, for the plug-ins that handle fielded footage.
``--field-order Clip=none|lower|upper`` sets the field order of an input
clip; it may be given once per clip, and an unknown clip or value is an
error. "In general, if any of the input clips are fielded, so will the
output clip" (``ofxClipPreferences.rst``), so the default output fielding
that getClipPreferences gets is the field order of the first fielded
connected input, by clip name, and the output clip's field order is the
fielding after that action. hostDemo's
:c:macro:`kOfxImageEffectPropSetableFielding` is 0, "the plugin may not
change the fielding of the output clip": HostSupport then keeps the
default fielding when a plug-in sets another, and prints a warning that
names the plug-in. Its :c:macro:`kOfxImageEffectPropSetableFrameRate` is
0 too, and HostSupport keeps the default output frame rate in the same
way. ``--setable-fielding`` sets
:c:macro:`kOfxImageEffectPropSetableFielding` to 1, "a plugin is able
to change the output clip's fielding in the
:c:macro:`kOfxImageEffectActionGetClipPreferences` action", for the
plug-ins that change it only in such a host (NoOp's Set Field Order, for
example); the plug-in cache file is then
``hostDemoPluginCache-setable-fielding.xml``, since a plug-in may
describe itself differently. HostSupport still keeps the default, with
the same warning, when a plug-in sets a value that isn't a field order
(none, lower or upper). ``--field-to-render
none|both|lower|upper`` sets the field to render of the isIdentity and
render actions, the two actions that take it.

The images follow the specification's :c:macro:`kOfxImagePropField`:
none, "the image is an unfielded frame", for an unfielded clip; for a
fielded clip, the field to render, none included ("there are no fields
to deal with, all images are full frame"), as the Support library's
debug builds check. hostDemo models no
more than these properties: it extracts no field, so the images stay full
frames whatever the clip's :c:macro:`kOfxImageClipPropFieldExtraction`,
and it renders each ``--frames`` time once, whatever the plug-in's
:c:macro:`kOfxImageEffectPluginPropFieldRenderTwiceAlways` ("if called
twice per frame, the time passed to the render action will be frame and
frame+0.5", ``ofxRendering.rst``): for the two fields of frame 0 of
lower-first material, run ``--frames 0 --field-to-render lower``, then
``--frames 0.5 --field-to-render upper``. The three hooks are core OFX,
so they work with ``--ofx14`` and ``--ofx11``. The report gets each
input's ``fieldOrder`` and each render's ``fieldToRender``; only
``--setable-fielding`` changes the plug-in cache file.
``python -m ofxhost.hostdemo`` and ``ofxhost.render()`` (in
``extra_args``) take the three (the ``ofxh`` clips' ``field_order``, the
instance's ``default_output_fielding`` and the images' ``field``).

Instance Edits: ``-s @begin-edit``, ``-s @end-edit`` and ``-s @dump-params``
-----------------------------------------------------------------------------

A host calls :c:macro:`kOfxActionBeginInstanceEdit` "when an instance is
*first* actively edited by a user", and :c:macro:`kOfxActionEndInstanceEdit`
"when the *last* user interface on an instance closed" (``ofxCore.h``).
hostDemo has no user interface, so by default it sends neither. Three
``-s`` tokens are test hooks for the plug-ins whose parameters depend on
these actions, such as a plug-in that shows or enables some of its
parameters while it is edited. Each takes effect at its place in the
sequence of ``-s`` parameters (and ``name=value`` arguments), which are
set in order after the create instance action: ``-s @begin-edit`` sends
the begin action, at time 0, after the parameters before it and before
those after it, and ``-s @end-edit`` sends the end action. hostDemo models one
editor: ``@begin-edit`` while an edit is open and ``@end-edit`` without
one are usage errors. An edit still open at the end of the run, after
the renders or after a failure, gets the end action before the final
report and the destroy instance action, since "kOfxActionEndInstanceEdit
will be called when the last editor is closed on the instance". The end
action also follows a begin action that failed: its precondition is that
the begin action "has been called". While an edit is open, from just
before the begin action to just after the end action, the instance's
:c:macro:`kOfxPropIsInteractive` is 1, since a host with an editor open
"is actively editing the effect with some GUI"; it is 0 otherwise. A
failed instance edit action
(:c:macro:`kOfxStatFailed`, :c:macro:`kOfxStatErrFatal`) fails the run,
as any other action does, and the report lists each instance edit action
with its status. ``-s @dump-params`` records the enabled and secret
states of every parameter at that point, as an item of the report's
``paramCheckpoints`` with its position in the ``-s`` sequence (from 0)
and the instance's :c:macro:`kOfxPropIsInteractive`.
Any other ``-s`` value that starts with ``@`` is a usage error: no
parameter name starts with ``@``. The actions are core OFX, so the
tokens also work with ``--ofx14`` and ``--ofx11``. ``python -m
ofxhost.hostdemo`` takes them too (the ``ofxh`` instance's
``begin_instance_edit_action()`` and ``end_instance_edit_action()``).

Plug-ins Kept Loaded: ``OFX_HOSTDEMO_KEEP_LOADED=1``
----------------------------------------------------

By default, as in a run that uses the plug-in cache, hostDemo's scan of a
plug-in binary sends :c:macro:`kOfxActionLoad`,
:c:macro:`kOfxActionDescribe` and :c:macro:`kOfxActionUnload`, then
unloads the binary, and the first use of the plug-in loads it again. The
environment variable ``OFX_HOSTDEMO_KEEP_LOADED=1`` makes hostDemo keep
the plug-ins that the scan found loaded
(``Host::keepPluginsLoadedAfterScan()``): they get one
:c:macro:`kOfxActionLoad` and :c:macro:`kOfxActionDescribe`, and
:c:macro:`kOfxActionUnload` at exit. ``python -m ofxhost.hostdemo`` reads
the same variable (``ofxh.init(keep_loaded=True)``).

OpenGL Rendering: ``--gpu=opengl``
----------------------------------

With ``--gpu=opengl`` (builds with ``OFX_HOSTSUPPORT_OPENGL``), both hosts
render on an offscreen OpenGL context of ``openfx::HostSupportOpenGL`` (see
:ref:`hostSupportGuide`): EGL or GLX on Linux (EGL on Mesa's llvmpipe in
CI), CGL on
macOS, WGL on Windows (built by the Windows CI job, which runs the
library's checks on WGL but not ``--gpu=opengl``). The host descriptor then says the host supports OpenGL render, and
a plug-in that can (:c:macro:`kOfxImageEffectPropOpenGLRenderSupported`
``"true"`` or ``"needed"``) renders with
:c:macro:`kOfxImageEffectPropOpenGLEnabled` 1: it loads its images as
textures, and its output texture is read back into the output image.
Other plug-ins render on the CPU. Without a context, the hosts warn and
render on the CPU, and a plug-in that needs OpenGL fails (its describe
action returns :c:macro:`kOfxStatErrMissingHostFeature`, as the OpenGL
example does). When an OpenGL render fails
(:c:macro:`kOfxStatGPURenderFailed`, :c:macro:`kOfxStatGPUOutOfMemory`,
:c:macro:`kOfxStatErrMemory`, or an input that couldn't be loaded as a
texture), the frame is rendered again on the CPU if the plug-in can
(``"true"``, and :c:macro:`kOfxImageEffectPropCPURenderSupported` not
``"false"``): "the host should retry the render with OpenGL rendering
disabled" (``ofxGPURender.h``). The report's renders then have ``openGL``
(OpenGL rendered the frame) and ``cpuRetry``. GPUGain
(``Support/Plugins/GPUGain``) has an OpenGL path for its scales in
[0, 1], which gives the CPU render's pixels, and returns
:c:macro:`kOfxStatGPURenderFailed` for the others. ``python -m
ofxhost.hostdemo`` takes the option, and ``ofxhost.render()`` takes it in
``extra_args``; the ``ofxh`` module's ``init(opengl=True)``,
``render_mode()``, ``opengl=True`` on the render actions (refused unless
``render_mode()`` is ``"opengl"``), ``opengl_result`` and
``opengl_error`` are what they use.

OpenCL Rendering: ``--gpu=opencl``
----------------------------------

With ``--gpu=opencl`` (builds with ``OFX_HOSTSUPPORT_OPENCL``), both hosts
render on an OpenCL device of ``openfx::HostSupportOpenCL`` (the first GPU,
else the first device; PoCL's CPU device in the Linux CI job). The host
descriptor then sets :c:macro:`kOfxImageEffectPropOpenCLRenderSupported`
(Buffers) to ``"true"``, and :c:macro:`kOfxImageEffectPropOpenCLSupported`
(Images) too if the device has images. A plug-in that supports Buffers
(``"true"``) renders with OpenCL Buffers; one that supports
only Images renders with OpenCL Images if its clips are RGBA; the others
render on the CPU. Without a device, the hosts warn and render on the CPU
if the plug-in can. The actions then get
:c:macro:`kOfxImageEffectPropOpenCLEnabled` 1 and
:c:macro:`kOfxImageEffectPropOpenCLCommandQueue`, and the images of
``clipGetImage`` are OpenCL buffers or images, copied from the CPU ones; the
output is copied back. After a failure (an image that couldn't be copied,
:c:macro:`kOfxStatGPURenderFailed`, :c:macro:`kOfxStatGPUOutOfMemory` or
:c:macro:`kOfxStatErrMemory`), the frame is rendered again on the CPU if
the plug-in can render there (see the rule below): "If a
call using OpenCL rendering fails, the host may re-attempt using CPU buffers
instead" (``ofxGPURender.h``). The report's renders then have ``openCL`` and
``cpuRetry``. Not with ``--ofx14`` or ``--ofx11``: OpenCL render is OFX 1.5.
GPUGain, built with ``OFX_SUPPORTS_OPENCLRENDER``, has OpenCL Buffers and
Images kernels. In Python, the ``ofxh`` module's ``opencl_devices()``,
``init(opencl=True, opencl_device=(platform, device))``,
``opencl_device()``, ``render_mode(opencl=True, prefer_images=...)``
(``"opencl-buffers"``, ``"opencl-images"``, ``"cpu"`` or ``"none"``),
``opencl="buffers"`` or ``"images"`` on the render actions (refused unless
``render_mode()`` is that mode), ``opencl_result`` and ``opencl_error`` are
what ``ofxhost`` uses.

Metal Rendering: ``--gpu=metal``
--------------------------------

With ``--gpu=metal`` (macOS builds with ``OFX_HOSTSUPPORT_METAL``), both
hosts render on the system default Metal device of
``openfx::HostSupportMetal``, as with ``--gpu=opencl``: the host descriptor
sets :c:macro:`kOfxImageEffectPropMetalRenderSupported` and
:c:macro:`kOfxImageEffectPropMetalTextureSupported` to ``"true"``, a plug-in
that supports Metal buffers (``"true"``) gets them, with
:c:macro:`kOfxImageEffectPropMetalEnabled` 1 and
:c:macro:`kOfxImageEffectPropMetalCommandQueue`, one that supports Metal
textures only gets textures if its clips are RGBA or Alpha
(:c:macro:`kOfxImageEffectPropMetalTextureEnabled` 1), and the others render
on the CPU. Without a Metal device, the hosts warn and render on the CPU
if the plug-in can. The CPU retry and its rule are those of
``--gpu=opencl``. The report's renders then have ``metal`` and ``cpuRetry``. Not with ``--ofx14``
or ``--ofx11``: Metal render is OFX 1.5. GPUGain has a Metal kernel on macOS
(``OFX_EXAMPLE_GPUGAIN_METAL``, on by default). In Python: the ``ofxh``
module's ``metal_devices()``, ``init(metal=True, metal_device=index)``,
``metal_device()``, ``render_mode(metal=True, prefer_textures=...)``
(``"metal-buffers"``, ``"metal-textures"``, ``"cpu"`` or ``"none"``),
``metal="buffers"`` or ``"textures"`` on the render actions (refused
unless ``render_mode()`` is that mode), ``metal_result`` and
``metal_error``.

CUDA Rendering: ``--gpu=cuda``
------------------------------

With ``--gpu=cuda`` (builds with ``OFX_HOSTSUPPORT_CUDA``, on Linux and
Windows; the CUDA driver is loaded at run time), both hosts render
on the first CUDA device of ``openfx::HostSupportCUDA``, as with
``--gpu=opencl``: the host descriptor sets
:c:macro:`kOfxImageEffectPropCudaRenderSupported` and
:c:macro:`kOfxImageEffectPropCudaStreamSupported` to ``"true"``, a plug-in
that supports CUDA (``"true"``) gets its images in CUDA
device memory, with :c:macro:`kOfxImageEffectPropCudaEnabled` 1, and also
:c:macro:`kOfxImageEffectPropCudaStream` if it supports CUDA streams; the
others render on the CPU. Without a CUDA device (or driver), both warn and
render on the CPU. The CPU retry and its rule are those of
``--gpu=opencl``. The report's renders then have ``cuda`` and ``cpuRetry``.
Not with ``--ofx14`` or ``--ofx11``: CUDA render is OFX 1.5. GPUGain has a
CUDA kernel when it is built with ``OFX_SUPPORTS_CUDARENDER`` (it needs the
CUDA toolkit; not on macOS). In Python: the ``ofxh`` module's
``cuda_devices()``, ``init(cuda=True, cuda_device=index)``,
``cuda_device()``, ``render_mode(cuda=True)`` (``"cuda"``, ``"cpu"`` or
``"none"``), ``cuda=True`` on the render actions, ``cuda_result`` and
``cuda_error``.

Only :c:macro:`kOfxImageEffectPropOpenGLRenderSupported` has a ``"needed"``
value. On the CUDA, CUDA stream, Metal buffer and OpenCL Buffers
properties, a plug-in's ``"needed"`` is ``"true"``, with a warning.

A plug-in that can't render on the CPU
(:c:macro:`kOfxImageEffectPropCPURenderSupported` ``"false"``, or OpenGL
``"needed"``, unless the plug-in itself set
:c:macro:`kOfxImageEffectPropCPURenderSupported` to ``"true"``, which
allows CPU renders with a warning: ``ImageEffect::canRenderOnCPU()``)
renders only with a GPU
API it can use, in the render actions; its other actions, such as
:c:macro:`kOfxActionInstanceChanged`, get CPU images. A plug-in whose
:c:macro:`kOfxImageEffectPropCPURenderSupported` is ``"false"`` and that
supports none of the host's GPU APIs isn't offered, and neither is a
plug-in whose OpenGL is ``"needed"`` when the host's OpenGL isn't
``"true"`` (it is ``"true"`` only when ``--gpu=opengl`` made an OpenGL
context, or with ``--opengl-describe``): the plug-in
scan ignores it, with a warning, and the hosts then say that the plug-in
isn't found (``--opengl-describe`` lists it). Without ``--gpu``, the hosts
refuse the render of a plug-in that can't render on the CPU only from its
instance (such as OpenGL ``"needed"`` set in
:c:macro:`kOfxActionCreateInstance` or :c:macro:`kOfxActionInstanceChanged`)
with an error
("the plug-in can't render on the CPU"), and so do the Python hosts
``ofxhost.minimal``, which renders on the CPU, and ``ofxhost.graphhost``
without a GPU API.

GPU Renders Only in a Chain: ``--gpu-only-in-chain``
----------------------------------------------------

An effect whose CPU render costs less than copying its images to the GPU
and back sets ``kNatronOfxImageEffectPropGPUOnlyInChain``
(``ofxNatron.h``), which asks the host to render it on the GPU only
between effects that render there. Only a host that applies this rule,
and says so with the value 1 on its host descriptor, has the property on
its effects; in any other, setting it fails, and the plug-in may then say
that it has no GPU render. By default hostDemo is such another host: a
plug-in that then declares no GPU render renders on the CPU even with
``--gpu``.

``--gpu-only-in-chain`` (builds with ``OFX_EXTENSIONS_NATRON``) is a test
hook that sets the property to 1 on the host descriptor, to test the GPU
render of these plug-ins. hostDemo renders one effect, which is in no
chain, and this follows the rule: a host ignores the value 1 "where its
user chose the GPU API for this effect or its plug-in", which is what
``--gpu=MODE`` does for the one effect. With ``--gpu=MODE``, the effect
thus renders on the GPU as any other, whatever its value; without it,
every effect renders on the CPU. ``--describe`` gives the plug-in's value
as the flag ``gpuOnlyInChain``, which is there only with the option. The
option is refused with ``--ofx14`` and ``--ofx11`` (hosts without the
Natron extensions), and has its own plug-in cache file
(``hostDemoPluginCache-gpu-only-in-chain.xml``), since the plug-ins
describe themselves differently. ``python -m ofxhost.hostdemo`` takes the
same option, and ``ofxhost.render()`` and ``ofxhost.describe()`` take it
in ``extra_args``.

Choosing and Listing GPU Devices
--------------------------------

``--gpu-renderers`` lists the OpenGL renderers, one per line: ``BACKEND:ID``,
a tab, then the renderer, vendor, version, GLSL version and video memory
("Unknown" if the driver doesn't say). The renderers are EGL devices, CGL renderers, the GPUs of
``WGL_NV_gpu_affinity`` or ``WGL_AMD_gpu_association``, or a backend's
default (``-1``). ``--gpu-renderer=BACKEND:ID``, with ``--gpu=opengl``, makes
the OpenGL context on that renderer (e.g. ``--gpu-renderer=egl-device:1``);
if it can't be made, it is an error (status 1, no report), not a fallback
to the CPU. In Python: ``ofxh.opengl_renderers(backends)``, and
``ofxh.init(opengl=True, opengl_backends=[...], opengl_renderer=id)``;
``ofxhost.render()`` takes ``--gpu-renderer=BACKEND:ID`` in
``extra_args``.

``--gpu-devices`` lists the OpenGL renderers (as ``--gpu-renderers``) and
the OpenCL (``PLATFORM:DEVICE``), Metal (macOS) and CUDA (not macOS, which
has no CUDA driver; both by index) devices of the APIs the host was built
with, under a heading per API ("OpenGL renderers:", "OpenCL devices:",
"Metal devices:", "CUDA devices:"), one per line, "  (none)" under an
empty heading (with the reason on stderr, but for OpenGL, whose listing
gives none), and exits. Each entry is ``ID<TAB>description``: programs
should read only the id, as the description is for people and may change;
a script that needs the details should use ``list_gpus.py --json``
(below). Both listings come after the checks of ``--report``,
``--opengl-describe`` and ``--gpu-renderer``, and of whether the host was
built with OpenGL, and before the other checks. With ``--gpu=opencl``,
``--gpu=metal`` and ``--gpu=cuda``, the hosts render on the first GPU (else
the first device), the system default device and the first device
respectively: no hostDemo option chooses another one, but ``ofxh.init()``
does (``opencl_device``, ``metal_device``, ``cuda_device`` or
``cuda_uuid``), with the ids of these lists.
``HostSupport/examples/python/list_gpus.py`` lists them on ``ofxh``, with
the ``ofxh.init()`` arguments that choose each (``--json``: as JSON).

``--gpu-no-software``, with ``--gpu=opengl`` or ``--gpu=opencl``, is the
Python host's only (``python -m ofxhost.hostdemo``, and
``ofxhost.render()`` in ``extra_args``; hostDemo has none): it refuses the software OpenGL renderers (``"software"`` in
``ofxh.opengl_renderers()``, e.g. Mesa's llvmpipe) and the OpenCL devices
that aren't GPUs (``"gpu"`` False in ``ofxh.opencl_devices()``, e.g.
PoCL's), as a GUI host's choice of GPU rendering does. Without a hardware
one there is no context or device: the host warns, doesn't say it
supports that API, and the plug-ins render on the CPU (one that needs the
API fails its describe action with
:c:macro:`kOfxStatErrMissingHostFeature`, ``ofxGPURender.h``). With
``--gpu-renderer=BACKEND:ID`` on a software renderer, it is an error
(status 1, no report). Metal and CUDA devices are GPUs: with
``--gpu=metal``, ``--gpu=cuda`` or without ``--gpu``, the option is a
usage error. In Python: ``ofxh.init(opengl_accept_software=False)`` and
``ofxh.init(opencl_accept_software=False)``.

The Code, as an Example Host
----------------------------

hostDemo's classes are in the ``MyHost`` namespace, one pair of files
each:

- ``MyHost::Host`` (``hostDemoHostDescriptor.h``) derives from
  ``OFX::Host::ImageEffect::Host``. It describes the host, makes the
  effect instances (``newInstance``) and descriptors
  (``makeDescriptor``), and shows the plug-ins' messages.
  ``restrictToOFX14()`` gives ``--ofx14``, and ``restrictToOFX11()``
  ``--ofx11``.
- ``MyHost::MyEffectInstance`` (``hostDemoEffectInstance.h``) derives from
  ``OFX::Host::ImageEffect::Instance``: the project (size, pixel aspect
  ratio, frame rate), the timeline, the messages and progress, and the
  factories of the clips and parameters.
- ``MyHost::MyClipInstance`` and ``MyHost::MyImage``
  (``hostDemoClipInstance.h``) derive from
  ``OFX::Host::ImageEffect::ClipInstance`` and
  ``OFX::Host::ImageEffect::Image``: the inputs' regions of definition and
  images, and the output image of a render.
- ``MyHost::MyDoubleInstance``, ``MyHost::MyChoiceInstance`` and the other
  ``My*Instance`` classes (``hostDemoParamInstance.h``) derive from the
  ``OFX::Host::Param::*Instance`` classes, and store each parameter's
  value and keys. Their values are ``MyHost::MyCurve``, a thin subclass of
  ``OFX::Host::CurveExample::Curve``, the animated-parameter curve of
  HostSupport's examples, which the Python host shares. It is in
  ``HostSupport/src/curves/ofxhCurveExample.h``,
  which ``hostDemoParamInstance.h`` includes by its path relative to it:
  a program that compiles these files needs no other include directory.

The test programs ``propsetDump`` and ``suiteHandleChecks`` reuse these
classes, compiled from the same files (see
``HostSupport/examples/CMakeLists.txt`` and ``HostSupport/tests/CMakeLists.txt``): a C++ test host that needs a
working host and effect instance can do the same, and only add its
checks.

``hostDemo.cpp`` has the main program: it sets up the plug-in cache,
creates one instance and calls the actions of a render in the order
described in :ref:`hostSupportGuide`, the chapter on writing a host with
HostSupport. Running hostDemo in a debugger, with a breakpoint in a
plug-in's action, is a quick way to see the whole sequence.


The Python Host
===============

The ``ofxh`` Module
-------------------

``ofxh`` exposes HostSupport to Python: a host is a set of subclasses of
``ofxh.Host``, ``ofxh.ImageEffectInstance``, ``ofxh.ClipInstance`` and,
optionally, ``ofxh.Param``, that override the callbacks the host needs.
Images are NumPy arrays. ``ofxh.init()`` loads the plug-ins (there is one
host per process), ``ofxh.get_plugin()`` finds one,
``ofxh.create_instance()`` makes an instance, and the instance's methods
call the actions.

``HostSupport/examples/python/ofxhost/minimal.py`` is the smallest complete
host on ``ofxh``: it renders one frame of a filter on one input image. A
host overrides the message callback of ``ofxh.Host``:

.. literalinclude:: ../../../HostSupport/examples/python/ofxhost/minimal.py
   :language: python
   :pyobject: Host

a clip gives its image and region of definition to the plug-in (the
output keeps the defaults):

.. literalinclude:: ../../../HostSupport/examples/python/ofxhost/minimal.py
   :language: python
   :pyobject: Clip

the instance holds the project and makes the clips:

.. literalinclude:: ../../../HostSupport/examples/python/ofxhost/minimal.py
   :language: python
   :pyobject: Instance

and ``render()`` calls the actions of one render, in order:

.. literalinclude:: ../../../HostSupport/examples/python/ofxhost/minimal.py
   :language: python
   :pyobject: render

Run it on a NumPy image (``.npy``, bottom-up rows, as OFX images):

.. code-block:: sh

   ofxhost-minimal build/Plugins net.sf.openfx.invertPlugin in.npy out.npy   # pip install ./HostSupport/python
   PYTHONPATH=build/HostSupport/python:HostSupport/examples/python python -m ofxhost.minimal \
       build/Plugins net.sf.openfx.invertPlugin in.npy out.npy

HostSupport's own messages (``OFX::Host::setLogHook()``, see
:ref:`hostSupportGuide`) go to ``stderr``, unless the host gives them to a
Python function with ``ofxh.set_log_hook(hook)``: ``hook(level, message)``,
``level`` ``"error"``, ``"warning"``, ``"info"`` or ``"debug"``, e.g. to
send them to the ``logging`` module:

.. code-block:: python

   import logging
   LEVELS = {"error": logging.ERROR, "warning": logging.WARNING, "info": logging.INFO, "debug": logging.DEBUG}
   ofxh.set_log_hook(lambda level, message: logging.getLogger("ofxh").log(LEVELS[level], message))

HostSupport may log on any thread, with a lock held that the hook can't
wait on, so the messages are queued and the hook is called later, in
order, on the main thread with the GIL (``Py_AddPendingCall()``): when the
main thread next runs Python bytecode, e.g. as ``init()`` or an action
returns, but not while it waits in C code (``Thread.join()``,
``Future.result()``, a Qt event loop). If the pending call can't be added,
the messages wait for the next message, ``set_log_hook()`` or the exit.
``set_log_hook()`` first delivers the messages already logged to the
previous hook (unless a delivery is running, e.g. the hook itself called
it: that delivery goes on with the new hook); a message logged on another
thread meanwhile may reach either hook. ``set_log_hook(None)`` (also done
at exit) gives them back to ``stderr``. An exception of the hook goes to
``sys.unraisablehook``.

The plug-ins' multi-thread suite (HostSupport's own) has one thread, unless
``ofxh.set_num_threads(n)`` says more (``ofxh.num_threads()`` reads it): then
``multiThread()`` runs the plug-in's function on up to min(``n``, 1024)
threads, the action's thread and new ones. The actions run without the GIL,
and each callback takes it, so the plug-in's threads may call back into
Python (a Python parameter's ``get()``, ``get_image()``): the callbacks run
one at a time.

Rendering from Tests: ``ofxhost.render()``
------------------------------------------

``ofxhost.render()`` renders a plug-in on NumPy arrays or test patterns,
with parameter values and keys, and returns the output images and the
hostDemo report. ``ofxhost.describe()`` returns the ``--describe`` JSON.
They run a port of hostDemo on ``ofxh`` (``ofxhost.inprocess``), without
files, which adds what hostDemo can't do, such as RGB and Alpha inputs; they
don't run hostDemo. With ``isolate=True``, a call runs in a worker process of
ofxhost's own, so that a crashing or hanging plug-in (with ``timeout=``)
raises ``ofxhost.RenderError`` instead of stopping the tests. The README's
first section documents them and their arguments. For example, with the CMake build
above, which puts the sample plug-ins in ``build/Plugins``:

.. code-block:: python

   import numpy as np, ofxhost
   src = np.random.default_rng(0).random((48, 64, 3), dtype=np.float32)
   r = ofxhost.render("build/Plugins", "net.sf.openfx.invertPlugin",
                      inputs={"Source": src}, depth="float")
   # one output per frame (0 and 1), or per (frame, view) with the Nuke or Vegas extension
   for out in r.outputs.values():
       assert np.allclose(out[..., :3], 1 - src, atol=1e-6)

``ofxhost.testing`` has pytest helpers (``assert_close()``, ``require_ofxh()``).
``Support/Plugins/tests`` tests the sample plug-ins this way, and is a
template for the plug-in repositories' tests.

The Graph Host: ``ofxhost.graphhost``
-------------------------------------

``ofxhost.graph`` describes a graph of plug-in instances: each ``Node``
has a plug-in, a context, parameter values or keys, and inputs, which are
other nodes, image sequences or test patterns. A ``Graph`` names its
nodes and outputs, and holds the project and the render settings. It is
saved and loaded as JSON (``"schema": "ofxhost.graph"``). The format is
in the README's
`Graphs <https://github.com/NatronGitHub/openfx/blob/master/HostSupport/examples/python/README.md#graphs>`__
section; ``python -m ofxhost params PLUGIN -j`` writes a one-node graph
with the plug-in's defaults, to start from.

``ofxhost.graphhost.run()`` runs a graph in this process, with the images
in memory between the nodes, and writes the outputs' files. It returns a
``graphhost.Result``: ``ok`` (whether the run succeeded), ``report`` (the
JSON report, as a dict), ``images`` (the rendered images of each output
node, by time) and ``files`` (the files written). From the command line:

.. code-block:: sh

   PYTHONPATH=build/HostSupport/python:HostSupport/examples/python \
       python -m ofxhost -b build/Plugins render graph.json --frames 1-10
   ofxhost -b build/Plugins render graph.json --frames 1-10   # the same, installed

``graphhost.py`` is the template for a real host on ``ofxh``. It calls the
actions in a host's order, as Natron calls them: the project load, the
time domains, the sequence renders, the frames needed and regions of
interest of each input before a render, identities, image sequences and
file parameters. For example, a node's instance is set up as a host loads
a saved project, with the parameter values set before the create instance
action:

.. literalinclude:: ../../../HostSupport/examples/python/ofxhost/graphhost.py
   :language: python
   :pyobject: _Run.setup

It renders with OpenGL, OpenCL, Metal or CUDA the plug-ins that can, as
``--gpu`` does: the graph's ``"gpu"`` object, or the command line's
``--gpu=API``, ``--gpu-renderer``, ``--gpu-device`` and ``--gpu-no-software``
over it. What it does at each step, its limits (one view, single-threaded
renders, no interacts) and its command line are in the README's
`The sample host and its command line <https://github.com/NatronGitHub/openfx/blob/master/HostSupport/examples/python/README.md#the-sample-host-and-its-command-line>`__
section. A graph is like a script: it chooses the plug-ins that run and
the files they read and write, so only run the graphs you trust.

Running the Tests
-----------------

With the build above, ctest runs the tests (``cmake/OpenFXTests.cmake``
registers them): the C++ check programs (``cpp-*``: the Support self-tests,
``suiteHandleChecks`` and the GPU components' checks), and the pytest suites,
one test per directory and per GPU selection: ``py-ofxh-*`` for the ``ofxh``
bindings (``HostSupport/python/tests``), ``py-ofxhost-*`` for the Python host
(``HostSupport/examples/python/tests``), ``py-hostdemo-*`` for hostDemo
(``HostSupport/examples/tests``, which runs hostDemo and
``python -m ofxhost.hostdemo`` as subprocesses, compares them, and learns
what hostDemo was built with from its own output; its ``test_hostdemo_alone``
files check hostDemo's and cacheDemo's own answers, without the Python host;
it is four tests, ``py-hostdemo-cli`` for ``test_hostdemo_cli.py``,
``py-hostdemo-alone`` for the two ``test_hostdemo_alone`` files, and
``py-hostdemo-functional`` and ``py-hostdemo-regression`` for the others),
``py-plugins-*`` for the sample plug-ins
(``Support/Plugins/tests``). pytest runs with the Python of the
build (``Python_EXECUTABLE``), which needs pytest and NumPy. A build without
``OFX_PYTHON_BINDINGS`` can test an installed ``ofxh`` module (``pip install
./HostSupport/python``, the ``ofxhost`` wheel) instead: ``-DOFX_TEST_OFXH_PYTHON=<the absolute
path of its Python>`` registers the same pytest suites, with that Python and
this build's plug-ins and hostDemo (CMake warns if the path doesn't exist,
and ignores the variable with ``OFX_PYTHON_BINDINGS``). With neither, only
``py-hostdemo-alone`` is registered, with a Python 3 that has pytest and
NumPy (``Python3_EXECUTABLE``, or the first one found); CMake prints a
status line when it finds none. The same tests can be run by hand on any
hostDemo build. ``OFX_TEST_PLUGIN_PATH`` lists the directories that hold
the plug-in bundles, separated by ``:``; relative paths are resolved from
the current directory. For a CMake build:

.. code-block:: sh

   OFX_TEST_HOSTDEMO=build/HostSupport/examples/hostDemo OFX_TEST_PLUGIN_PATH=build/Plugins \
     python3 -m pytest HostSupport/examples/tests/functional/test_hostdemo_alone.py \
     HostSupport/examples/tests/regression/test_hostdemo_alone_regressions.py

For a Makefile build, hostDemo is in ``HostSupport/examples/<OS>-release``
and the bundles are in the ``<OS>-release`` directories of
``Support/Plugins/*``, ``Support/PropTester`` and ``Examples/*`` (built with
``CONFIG=release``); ``.github/scripts/make-build-test.sh`` shows the
commands.

.. code-block:: sh

   ctest --test-dir build --output-on-failure        # all the tests
   ctest --test-dir build -N                         # their names
   ctest --test-dir build -R '^py-ofxh-functional$' -V    # one test, with its output
   ctest --test-dir build -L python -LE 'opencl|metal|cuda|glx' --output-on-failure

The labels are the kind of test (``cpp``, ``script``, ``python``), its
directory (``functional``, ``regression``), and the GPU API or OpenGL
backend it needs (``opengl``, ``opencl``, ``metal``, ``cuda``, and ``glx``
for the runs under ``xvfb-run``, on Linux). A test is registered only if
the build has what it runs (its program, the plug-ins built with its GPU
API); one that finds no device or OpenGL context skips its checks, unless
``OFXH_REQUIRE=1`` (and ``OFXH_REQUIRE_OPENGL=1`` for the pytest OpenGL
tests), which CI sets: these settings are read from ctest's environment.
``.github/workflows/build.yml`` shows which labels each CI job runs. The
weekly ``extended.yml`` CMake jobs run the same labels as build.yml's job of
their platform, except: opencl (PoCL) only in its Linux Debug job, and on
MSVC only cpp and script (no ofxh module, no GPU component there).

To run pytest by hand, for example on one file or with ``-k``,
``ctest --test-dir build -N -V -R <name>`` prints a test's command, its
working directory (the source tree, for pytest) and its environment, the
paths of the build tree:

.. code-block:: sh

   OFX_TEST_PLUGIN_PATH=build/Plugins PYTHONPATH=build/HostSupport/python \
   OFX_TEST_HOSTDEMO=build/HostSupport/examples/hostDemo \
       python3 -m pytest -q -rs HostSupport/examples/tests/functional/test_hostdemo_cli.py

Each of the four test directories has a ``functional/`` subdirectory,
for the contracts (the OFX specification, the APIs, hostDemo's command
line and report), and a ``regression/`` one, for the past bugs, each
test naming its issue or pull request; the shared fixtures and helpers
are at the top of the directory. ctest runs these two subdirectories
only: a test file put directly in a ``tests/`` directory isn't run.

The README's
`Tests <https://github.com/NatronGitHub/openfx/blob/master/HostSupport/examples/python/README.md#tests>`__
section says what each test file covers.
