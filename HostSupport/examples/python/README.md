# ofxhost: render OFX plug-ins from Python

A test host for OFX plug-ins: `ofxhost.inprocess`, the test host of the demo host `hostDemo`
(HostSupport/examples) ported to Python on the HostSupport bindings (the `ofxh` module, built with
`-DOFX_PYTHON_BINDINGS=ON` and found on `PYTHONPATH=<build>/HostSupport/python`, or installed with `pip install ofxhost`).
It has hostDemo's inputs, actions, render
windows, errors and JSON report, without files: each fetch of an input gives the plug-in a new contiguous NumPy
array at the clip's depth, made from the input as hostDemo makes its image at each fetch, or copied from the one an
earlier fetch of the same image made (the inputs that don't change with time, and the fetches of a frame after the
first, within 256 MiB of kept images; ofxh passes that array itself, without another copy), and outputs are the arrays
it rendered into. It doesn't run hostDemo:
HostSupport/examples/tests checks it against hostDemo, on the same command lines.

A render runs in this process, or with `isolate=True` in a worker process of ofxhost's own (the batch mode of
`python -m ofxhost.hostdemo`, below), so that a plug-in that crashes can't take down the interpreter, nor one that
hangs, given a `timeout`.
Needs Python 3.10 or later and NumPy (3.10: and tomli, for the configuration file; pytest for the tests).
The plug-ins' actions (and thread 0 of their multi-thread suite) run on the stack of the thread that calls ofxh.
On Windows, the main thread of `python.exe` reserves about 2 MB in the python.org release builds, where Natron gives
its threads 8 MB: a plug-in that keeps large buffers on the stack may overflow it there. ofxhost's command lines
(`ofxhost`, `ofxhost-minimal`, `python -m ofxhost.hostdemo`) and the worker processes of `isolate=True` and of the
batch mode run their work on a new thread with an 8 MB stack, but on macOS, where they stay on the caller's thread
(Python's threads and the main thread have 16 MB there). Except `ofxhost-minimal`, which makes no OpenGL context, they
return only once that thread has ended in the system, after the libraries' thread-local destructors (a GL driver's) have
run. Python 3.13's `Thread.join()` waits for that; with older Pythons on Linux, they wait for the thread's `/proc` entry
to go, for at most 5 s, when `/proc` is available. A script that calls ofxh (or
`ofxhost.render()` without `isolate`) runs on its own thread: call ofxh, `ofxh.init()` and every render, from one
thread started after `threading.stack_size(8 << 20)` (ofxh must be called from a single thread, which can be any
thread), as `minimal.py`'s `main()` does. The threads that ofxh starts for the multi-thread suite already have 8 MB.

ofxhost is a pure-Python package. The `ofxhost` wheel (`HostSupport/python/pyproject.toml`, scikit-build-core)
holds it and the `ofxh` module, with three console scripts: `ofxhost` (the sample host's command line,
`python -m ofxhost`), `ofxhost-minimal` (the minimal host, `python -m ofxhost.minimal`) and `ofxhost-hostdemo`
(hostDemo's command line, `python -m ofxhost.hostdemo`):

```sh
pip install ofxhost
ofxhost --config my.toml render g.json
```

The PyPI wheels are for CPython 3.11 to 3.15 on Linux (x86_64 and aarch64, glibc 2.34 or later), macOS 14 or
later (arm64 and x86_64) and Windows (x86_64), with openfx's default options (the Natron, Nuke, Vegas and
TuttleOFX extensions; no GPU API). To build the wheel from a checkout instead (other options, another platform or Python,
or unreleased changes), with a C++17 compiler and CMake 3.21 or later (the build downloads and
links a pinned expat release: offline, add `-C cmake.define.FETCHCONTENT_SOURCE_DIR_EXPAT=<its extracted tarball>`,
or `-C cmake.define.OFX_PYTHON_EXPAT_STATIC=OFF` for the system's expat; on Windows, the module then needs the
Visual C++ Redistributable):

```sh
pip install ./HostSupport/python     # (--no-build-isolation: the installed builders)
```

Without installing it, put this directory on `PYTHONPATH` with the `ofxh` module:
`PYTHONPATH=<build>/HostSupport/python:HostSupport/examples/python python -m ofxhost ...`.

```python
import numpy as np, ofxhost
src = np.random.default_rng(0).random((48, 64, 3), dtype=np.float32)
r = ofxhost.render("Support/Plugins/Invert/Linux-64-release", "net.sf.openfx.invertPlugin",
                   inputs={"Source": src}, depth="float")
# one output per frame (0 and 1), or per (frame, view) with the Nuke or Vegas extension
for out in r.outputs.values():
    assert np.allclose(out[..., :3], 1 - src, atol=1e-6)
```

- `render(bundle_paths, plugin_id, context="filter", inputs=None, params=None, depth="float",
  frames=None, scale=None, window=None, query=False, extra_args=(), check=True, components=None,
  isolate=False, timeout=None)` renders a plug-in as hostDemo would with
  `--no-std-paths --no-cache --quiet`, on the plug-ins of `bundle_paths` (directories, or `.ofx.bundle` paths,
  which stand for their parent directory; hostDemo's `OFX_PLUGIN_PATH`), by default at frames 0 and 1. `frames`,
  `scale`, `window` and `query` are hostDemo's `--frames`, `--scale`, `--window` and `--query`; `context` is
  `-c`: `"filter"`, `"general"` or `"generator"` (or their OFX names).
  - `inputs`: clip name to a NumPy array (H×W, H×W×1, H×W×3 or H×W×4; top-down; at pixel 0,0), an
    `ofxhost.Image` (pixels, bounds at the render scale, and premultiplication: e.g. an output of another
    render), a `pathlib.Path` or `"file:x.pfm"`, or a hostDemo spec: `"none"` (disconnected), `"default"`,
    `"solid:r,g,b,a"`, `"ramp"`, `"checker:N"`.
  - `params`: name to value (number, bool, string, or a sequence), as `-s name=value`; or keys,
    `{time: value}` (numeric parameters that animate), as `-s name@time=value`; or None, to press a push button
    (`-s name`).
  - A failed render raises `RenderError` (with the command line, stdout and stderr, the exit status in
    `.returncode`), unless `check=False`; a command-line error (as hostDemo's, before the run) raises it
    anyway.
  - `isolate=True`: the render runs hostDemo's command line of these arguments (`--format pfm --report`, the
    arrays written to PFM files, in a temporary directory) in a worker process, a one-command batch of
    `ofxhost._batch`; the result is the same as in this process, and `extra_args` are checked the same way. A
    worker that crashes, or a command that runs past `timeout` seconds (only with `isolate`: a `timeout` without
    it is a `ValueError`), raises `RenderError` with `.crashed` or `.timed_out`, also with `check=False`; its
    message has the worker's exit status, and `.stderr` what the command and the worker printed. Without a
    `timeout` (the default), a hang waits forever. The timeout bounds the command: the worker's start and exit
    have the batch's own limits (at least 60 s each).
- The result has `.outputs` (frame to float32 H×W×C, top-down; with the Nuke or Vegas extension, on by default
  and in the PyPI wheels, the keys are `(frame, "l"|"r")`),
  `.output` (the first frame), `.alpha` (frame to H×W), `.report` (hostDemo's `--report` JSON:
  `renders[i].output` has the size, min, max, mean, NaN count and crc32 of each output image), `.images` (the
  same keys to `Image`, with the bounds and the output premultiplication), `.returncode`, `.stdout`, `.stderr`
  and `.cmd`.
- `describe(bundle_paths, plugin_id, context=None, extra_args=(), isolate=False, timeout=None)` returns the
  `--describe` JSON.
- In this process, where it differs from a hostDemo run:
  - no files unless `extra_args` asks for them (`--format`, `-o`, `--report`, below): the report's
    `output.files` is `[]`, and an array input's `spec` is `"array:WxHxC[@x1,y1][#premult]"`; the
    report's `host.name` is ofxh's (`net.sf.openfx.ofxh`);
  - a hang hangs the caller, and a plug-in crash kills the interpreter: use `isolate=True` for plug-ins that may
    crash. The crash's last output (an assert message, for example) is then lost with the captured stdout and
    stderr, which are unlinked temporary files: `OFXHOST_CAPTURE=0` leaves the file descriptors 1 and 2 alone
    (then `RenderResult.stdout` and `.stderr` are empty, and hostDemo's messages go to the real stderr);
  - `extra_args`: only `--ofx14`, `--no-normalised-defaults`, `--allow-unwritten`, `--strchoice`, `-m MAJOR` and
    `-s ASSIGNMENT` (as hostDemo's, before those of `params`; e.g. to press a button twice), `--components C,...`,
    `--field-order CLIP=VALUE`, `--field-to-render VALUE`, `--setable-fielding`, `--gpu-only-in-chain`,
    `--threads N` (the multi-thread suite's thread count during the render, restored after it; without it, a
    render in this process runs at the process's count, `ofxh.num_threads()`, and an isolated one at 1), `--gpu=MODE`,
    `--gpu-renderer=BACKEND:ID`, `--gpu-no-software` (ofxhost's own, see below), `--format ppm|pfm`,
    `-o PREFIX` and `--report FILE` (and the no-ops `--quiet`, `--no-cache`, `--no-std-paths`);
    anything else raises `ValueError`. With `--format` or `-o`, the outputs are also written as
    hostDemo writes them (`<prefix>.<t>[l|r].ppm`, PPM by default as hostDemo's; or `.pfm` and
    `.alpha.pfm`; `-o` defaults to `Output`), relative to the caller's current directory, and the
    report's `output.files` lists them; `--report FILE` writes the report there too, also after a
    failure. An isolated render refuses these three too (`ValueError`: it writes its own);
  - stdout and stderr are captured from the file descriptors 1 and 2 during the call (the
    plug-ins' `printf` and `std::cerr` too), and the call runs in a temporary current directory, as
    hostDemo does (relative paths in the inputs are resolved before). Both are the process's: during
    the call, what other threads write to them is captured too, and their relative paths are
    relative to the temporary directory. `render()`, `describe()` and `shutdown()` calls from several
    threads run one at a time;
  - ofxh has one host per process. ofxhost keeps its host between the renders with the same
    plug-in directories, profile (`--ofx14`) and options (`--no-normalised-defaults`, `--strchoice`,
    `--gpu-only-in-chain`), so the
    plug-ins stay loaded (hostDemo loads them in each run); other directories, another profile or
    other options make a new host. It refuses to run
    while another ofxh host is initialized (RuntimeError). `ofxhost.inprocess.shutdown()` releases
    its host.
  - the template of a host on ofxh is the sample host, `ofxhost/graphhost.py` (below), and
    `ofxhost/minimal.py` the minimal one; `ofxhost.inprocess` is a port of hostDemo.
- **Per-input components**: `render(..., components={"Source": "rgb"})` (`"rgb"`,
  `"alpha"`, `"rgba"`, or the `kOfxImageComponent*` names; a clip that isn't in `inputs` gets the
  default pattern), or hostDemo's `#rgb`, `#alpha` or `#rgba` suffix at the end of a spec string
  (`"ramp#rgb"`, `"checker:8#alpha"`, `"file:x.pfm#premult#rgb"`; `components=` overrides it).
  `ofxhost.split_components(spec)` splits the suffix. See `-i` below.
- Beyond hostDemo (hostDemo is frozen):
  - **worker threads**: a plug-in's worker thread (e.g. an OpenMP render loop) may be the first to
    fetch the output image of a render, or ask for the output's RoD during it. During a render, the
    output clip's `region_of_definition()` at the render's time and view returns the RoD computed
    before the render action, so no RoD action runs on the worker (ofxh refuses actions on a worker
    thread). Another time or view still runs the action, and is refused on a worker thread. Several
    worker threads may first-fetch the output at once: the bindings keep one output image per
    render (a `get_image()` that returns after another thread made the image is dropped), so no
    image is leaked and every thread writes into the same pixels. The sample
    host does the same; a host on ofxh should too (the default `ClipInstance.region_of_definition()`
    of the output runs the action).
- `read_pfm` / `write_pfm`: top-down float32 arrays; files are bottom-up, little-endian
  when written, either byte order when read.

`ofxhost.testing` has `assert_close(actual, expected, atol, rtol)`, which reports the number
of mismatches, the largest difference and where; `require_ofxh()`, which skips a test or, at its top level, a whole
module if the ofxh module can't be imported (or fails with `OFXH_REQUIRE=1`); `skip_or_fail(why, var="OFXH_REQUIRE")`,
which skips a test, or fails it if `$var` is 1 (`OFXH_REQUIRE=1` in CI); `child_cmd(cmd)`, a command that a test
starts, prefixed with `$OFX_TEST_CHILD_WRAPPER` if it is set (see below); `views(ofx14=False)`, the views
rendered for each frame (two in Nuke or Vegas builds, but one with `--ofx14`): `.count`, `.keys(t)` (the keys of
frame t in `outputs`, one per view), `.stems(prefix, t)` (the output file names without their extension) and
`.vegas` (the "default" input is then red in view 0 and cyan in view 1); and the `opencl`, `metal` and `cuda`
markers. To get the markers: `pytest_plugins = ["ofxhost.testing"]` in the top-level conftest.py (pytest refuses
`pytest_plugins` in the others), or `from ofxhost.testing import pytest_configure` in any conftest.py (a conftest.py
with its own `pytest_configure` calls `ofxhost.testing.pytest_configure(config)` from it instead).

`ofxhost/minimal.py` is not a hostDemo wrapper: it is a minimal OFX host in Python, in-process, on
the HostSupport Python bindings (the `ofxh` module, built with `-DOFX_PYTHON_BINDINGS=ON`). It renders one frame of a plug-in on one input, and is a template:
which classes to subclass, and what each override does
(`ofxhost-minimal <plugin dir> <plugin id> in.npy out.npy`, or `python -m ofxhost.minimal ...`). The file
imports only `ofxh` and NumPy: copy it to start a host.
`list_gpus.py` lists, for each GPU API, whether `ofxh` was built with it and its renderers or devices,
with the `ofxh.init()` arguments that choose each (`python list_gpus.py [--json]`); Metal on macOS only, CUDA
everywhere but macOS (`--json` has no key for the other). An empty list says why: `ofxh.opencl_devices()`,
`metal_devices()` and `cuda_devices()` take `with_error=True` and then return `(list, why)` (`why` is `""` if
the list isn't empty); `opengl_renderers()` has no reason to give.
The module is installed with the package, by `pip install ./HostSupport/python` (above). Its tests are in
`HostSupport/python/tests`.

## hostDemo file formats

- `--format ppm` (default): plain PPM (P3), 8 bits, top row first. Short and float images are
  converted to 8 bits (float is clamped to [0,1]), Alpha images are written as grey, and
  unwritten (NaN) pixels as 0.
- `--format pfm`: PFM, little-endian (scale -1.0), bottom row first (as in OFX images; PFM
  rows are "in left to right, bottom to top order"). Byte and short values are converted to
  float in [0,1], float values (NaN included) are kept. RGB and RGBA images are written as
  PF (RGB): the alpha of an RGBA image goes to `<prefix>.<t>[l|r].alpha.pfm` (Pf;
  `<prefix>.<t><name>.alpha.pfm` with `--views`). Alpha images are Pf.
- `-i Clip=file:rgb.pfm[+alpha.pfm][@x1,y1][%x1,y1,x2,y2][~first,last][#premult|#unpremult|#opaque]`: a little-endian PFM (PF or Pf, negative scale; a positive
  scale is rejected), the same at all times. Each file pixel is a clip pixel at the render
  scale (`--scale`, default 1), the bottom-left one at pixel (x1,y1) (default 0,0): the clip's
  RoD is the file's pixel bounds divided by the render scale, at the project PAR (768/720, or `--par`),
  i.e. x1/sx*PAR, y1/sy, (x1+width)/sx*PAR, (y1+height)/sy. `+alpha.pfm` gives the alpha of
  a PF file (a Pf file of the same size, as written for RGBA outputs), and `#premult`,
  `#unpremult` or `#opaque` the premultiplication state (the suffixes in this order; the pixel
  values must be finite, unless `--nonfinite-inputs` is given) (default: unpremultiplied, opaque for
  RGB). So the output of a render, with its `bounds` and the `outputPremultiplication` of its
  clip preferences, can be the input of the next one at the same scale:
  `file:Out.0.pfm+Out.0.alpha.pfm@x1,y1#premult`. PF gives (r,g,b,1), Pf gives r=g=b=a=value; the values are converted
  to the clip's depth (clamped to [0,1] for byte and short) and components. Malformed files
  are rejected. The clip's format (`kOfxImageClipPropFormat`, a Natron extension) is the file's
  pixel bounds at render scale 1, or `%x1,y1,x2,y2` ([Clip Formats](https://natron-openfx.readthedocs.io/en/latest/Guide/ofxDemoHosts.html#clip-formats-x1-y1-x2-y2)); its
  frame range is 0 to 25, or `~first,last` ([Clip Frame Ranges](https://natron-openfx.readthedocs.io/en/latest/Guide/ofxDemoHosts.html#clip-frame-ranges-first-last-and-unconnected-frame-range)).
- Any other `-i` spec but `none` may end with `~first,last` too, before its `#rgb`, `#alpha` or `#rgba`
  (`ramp~1,10#rgb`): the clip's frame range, as for a file ([Clip Frame Ranges](https://natron-openfx.readthedocs.io/en/latest/Guide/ofxDemoHosts.html#clip-frame-ranges-first-last-and-unconnected-frame-range)).
- Any `-i` spec may end with `#rgb`, `#alpha` or `#rgba` (after `#premult`...): the input's
  components, i.e. the clip's unmapped components (what is connected to it; default RGBA). The
  clip preferences then give the clip's components: HostSupport's default is the closest one the
  clip supports (an RGB input of an RGBA-only clip gets RGBA), and the plug-in may ask for
  another; each fetch converts the input to them. An RGB input is opaque (alpha 1 in an RGBA
  clip, premultiplication opaque); an Alpha input is the alpha of the pattern or file (a Pf
  file's value, 1 for a PF file without `+alpha.pfm`), and gives (a, a, a, a) to an RGBA clip, as
  Pf files. The report's input `unmappedComponents` and `spec` (with the suffix) say what was
  given. This lets a test cover the RGB-source code paths of a plug-in.
- The other `-i` specs: `default` (a grey level t: black at t=0, white at t=1, with the time
  drawn in the reverse colour), `solid:r,g,b,a`, `ramp` (0 at the left to 1 at the right),
  `checker:N` (N-pixel squares of 0 and 1), `none` (disconnected, optional clips only).
  Numbers, in `-i` and in parameter values, must be finite decimals.
- Parameters (`-s name=value` or `name=value`) are set in order after createInstance and
  getClipPreferences, each one between begin/end instanceChanged (kOfxChangeUserEdited, time
  0); the clip preferences are run again if a clip preferences slave param changed.
  Multi-dimensional values are comma-separated; booleans take 0/1/true/false, Choice the
  index or label, String/StrChoice/Custom the whole value. A StrChoice value that isn't one of
  its enums gives its default, with a warning on stderr, as a project load (OFX 1.5,
  String-Valued Choice Parameters); a plug-in's own paramSetValue of such a value fails with
  kOfxStatErrValue, as in ofxh. `-s name` presses a push button (instanceChanged only).
- Keys: `-s name@t=value` sets a key at time t, followed by instanceChanged at time t; numeric
  parameters that animate only (kOfxParamPropAnimates). Between keys, values are interpolated
  linearly (rounded for integers), and held for booleans and choices; before the first key and
  after the last one, they are those of the first and last keys. A plug-in may set keys too
  (paramSetValueAtTime), and use paramGetNumKeys, paramGetKeyTime, paramGetKeyIndex (keys
  within 1e-4 of a time match it), paramDeleteKey, paramDeleteAllKeys, and paramGetDerivative
  and paramGetIntegral of a Double (exact, piecewise linear). paramSetValue on a parameter with
  keys sets the key at the current time: the timeline (timeLineGetTime) is at the time of the
  current action (the render's time, or the time of the instanceChanged). String, Custom and
  Bytes parameters don't animate, and StrChoice parameters only with `--strchoice` (below).
  paramEditBegin and paramEditEnd succeed.
- Times, scale and window: `--frames t0,t1,...` (default 0,1; any distinct finite times,
  fractional too, distinct to 12 significant digits) renders each time, in the given order, into
  `<prefix>.<t>[l|r]` (12 significant digits; `<prefix>.<t><name>` with `--views`). Before the actions of each
  time and view, every clip is set to that view (`ClipInstance::setView()`; ofxh's `ClipInstance.view`), so a
  plug-in's clipGetRegionOfDefinition and clipGetImage without a view answer for it in all of them
  (getRegionOfDefinition, getRegionsOfInterest, isIdentity...), not only in the render action, which sets it too.
  begin/endSequenceRender declare a sequential render with the frames' step if they increase with a constant
  step, else a non-sequential one with step 1.
  The render window is at most 1000000 pixels wide or high and 2^28 pixels in all.
  `--scale s[,sy]` is the render scale, in (0,1]. `--window x1,y1,x2,y2` is the render window in
  pixels at the render scale, clipped to the output RoD; without it, the render window is the
  RoD clipped to the project. `--query` calls only the actions that query the effect at each
  time (getRegionOfDefinition, isIdentity, getFramesNeeded, getRegionsOfInterest), with no
  begin/endSequenceRender and no render: the `render` and `output` of each `renders` item are
  null, and no file is written.
- The images have the depth and components that getClipPreferences maps each clip to. The
  output image is filled with NaN (float) or 0xCD bytes before each render; unwritten float
  pixels fail the run unless `--allow-unwritten`.

## hostDemo's options and test hooks

The [Demo Hosts chapter](https://natron-openfx.readthedocs.io/en/latest/Guide/ofxDemoHosts.html) of the openfx Guide is the reference for hostDemo's host profiles and test hooks,
which `python -m ofxhost.hostdemo` shares (`hostDemo -h` lists them). In brief:

- `-c generator`: renders a generator in the generator context
  ([Running a Plug-in](https://natron-openfx.readthedocs.io/en/latest/Guide/ofxDemoHosts.html#running-a-plug-in)).
- `--ofx14`: an OFX 1.4 host (its host properties and suites only, no StrChoice or Bytes params, one view)
  ([An OFX 1.4 Host](https://natron-openfx.readthedocs.io/en/latest/Guide/ofxDemoHosts.html#an-ofx-1-4-host-ofx14)).
- `--ofx11`: an OFX 1.1 host modelled on VEGAS Pro (no tiles, multi-resolution or overlays, byte and float depths
  only) ([An OFX 1.1 Host](https://natron-openfx.readthedocs.io/en/latest/Guide/ofxDemoHosts.html#an-ofx-1-1-host-ofx11)).
- `--no-normalised-defaults`: a host without normalised parameter defaults
  ([Normalised Parameter Defaults](https://natron-openfx.readthedocs.io/en/latest/Guide/ofxDemoHosts.html#normalised-parameter-defaults-no-normalised-defaults)).
- `--components c,...`: the components the host supports (default `rgba,alpha`)
  ([The Host's Components](https://natron-openfx.readthedocs.io/en/latest/Guide/ofxDemoHosts.html#the-host-s-components-components)).
- `--keep-components=output|inputs|all`: a host that ignores the components a plug-in requests in getClipPreferences
  ([Ignored Component Requests](https://natron-openfx.readthedocs.io/en/latest/Guide/ofxDemoHosts.html#ignored-component-requests-keep-components)).
- `--multiplane` and `-i Clip@Plane=spec`: a multi-plane host, as Nuke, with motion vector and disparity planes on
  the inputs ([Multi-Plane Inputs](https://natron-openfx.readthedocs.io/en/latest/Guide/ofxDemoHosts.html#multi-plane-inputs-multiplane)).
- `--views=name[:WxH],...`: renders these views instead of left and right ([Views](https://natron-openfx.readthedocs.io/en/latest/Guide/ofxDemoHosts.html#views-views)).
- `--view-params`: the Nuke extension's view chooser and view pair params
  ([The View Parameters](https://natron-openfx.readthedocs.io/en/latest/Guide/ofxDemoHosts.html#the-view-parameters-view-params)).
- `--parametric` and `-s NAME[:C]=X0,Y0,...`: HostSupport's example parametric parameter suite, and the control
  points of its curves ([Parametric Parameters](https://natron-openfx.readthedocs.io/en/latest/Guide/ofxDemoHosts.html#parametric-parameters-parametric)).
- `--transform-edges=0|1|2`: an identity transform matrix and that edge handling on the input images that accept a
  transform ([Folded Transform Edges](https://natron-openfx.readthedocs.io/en/latest/Guide/ofxDemoHosts.html#folded-transform-edges-transform-edges)).
- `--strchoice`: the Support library's choice params by option ID become StrChoice params, set by option ID
  ([Choice Params as StrChoice Params](https://natron-openfx.readthedocs.io/en/latest/Guide/ofxDemoHosts.html#choice-params-as-strchoice-params-strchoice)).
- `%x1,y1,x2,y2` on a `file:` input: the clip's format ([Clip Formats](https://natron-openfx.readthedocs.io/en/latest/Guide/ofxDemoHosts.html#clip-formats-x1-y1-x2-y2)).
- `~first,last` on an input, and `--unconnected-frame-range=X1,X2`: the frame ranges of the connected and the
  disconnected inputs ([Clip Frame Ranges](https://natron-openfx.readthedocs.io/en/latest/Guide/ofxDemoHosts.html#clip-frame-ranges-first-last-and-unconnected-frame-range)).
- `--nonfinite-inputs`: inf and NaN in the input files, with the NaN 0x7fc0cdcd marking the unwritten output pixels;
  `--par=X`: the project's pixel aspect ratio
  ([Non-Finite Inputs and Pixel Aspect Ratio](https://natron-openfx.readthedocs.io/en/latest/Guide/ofxDemoHosts.html#non-finite-inputs-and-pixel-aspect-ratio-nonfinite-inputs-and-par)).
- `--threads N`: the multi-thread suite's thread count ([The Thread Count](https://natron-openfx.readthedocs.io/en/latest/Guide/ofxDemoHosts.html#the-thread-count-threads-n)).
- `--field-order Clip=none|lower|upper`, `--field-to-render none|both|lower|upper` and `--setable-fielding`: fielded
  clips ([Fielded Clips](https://natron-openfx.readthedocs.io/en/latest/Guide/ofxDemoHosts.html#fielded-clips-field-order-field-to-render-and-setable-fielding)).
- `-s @begin-edit`, `-s @end-edit` and `-s @dump-params`: the instance edit actions, and checkpoints of the params'
  enabled and secret states in the report
  ([Instance Edits](https://natron-openfx.readthedocs.io/en/latest/Guide/ofxDemoHosts.html#instance-edits-s-begin-edit-s-end-edit-and-s-dump-params)).
- `OFX_HOSTDEMO_KEEP_LOADED=1` (an environment variable): keeps the plug-ins loaded after the scan
  ([Plug-ins Kept Loaded](https://natron-openfx.readthedocs.io/en/latest/Guide/ofxDemoHosts.html#plug-ins-kept-loaded-ofx-hostdemo-keep-loaded-1)).
- `--gpu=opengl|opencl|metal|cuda`: renders with that GPU API the plug-ins that can
  ([OpenGL](https://natron-openfx.readthedocs.io/en/latest/Guide/ofxDemoHosts.html#opengl-rendering-gpu-opengl), [OpenCL](https://natron-openfx.readthedocs.io/en/latest/Guide/ofxDemoHosts.html#opencl-rendering-gpu-opencl),
  [Metal](https://natron-openfx.readthedocs.io/en/latest/Guide/ofxDemoHosts.html#metal-rendering-gpu-metal), [CUDA](https://natron-openfx.readthedocs.io/en/latest/Guide/ofxDemoHosts.html#cuda-rendering-gpu-cuda)).
- `--gpu-only-in-chain`: a host that takes kNatronOfxImageEffectPropGPUOnlyInChain, for the plug-ins that have a GPU
  render only in such a host; `--gpu=MODE` renders them on the GPU as any other
  ([GPU Renders Only in a Chain](https://natron-openfx.readthedocs.io/en/latest/Guide/ofxDemoHosts.html#gpu-renders-only-in-a-chain-gpu-only-in-chain)).
- `--gpu-renderers`, `--gpu-renderer=BACKEND:ID` and `--gpu-devices` list the GPU renderers and devices, and
  choose the OpenGL renderer; `--gpu-no-software` (the Python host's only) refuses the software ones
  ([Choosing and Listing GPU Devices](https://natron-openfx.readthedocs.io/en/latest/Guide/ofxDemoHosts.html#choosing-and-listing-gpu-devices)).

## hostDemo JSON

Numbers have 17 significant digits; NaN (no value) is null. Rectangles are `[x1,y1,x2,y2]`,
in canonical coordinates, except `renderWindow` and `bounds` (pixels).

`--report file.json` (also the report of ofxhost.render()), written after the run even if it failed (but not if the command line
is invalid: hostDemo then exits with status 1 before running anything): `schema`
("hostDemo.report"), `schemaVersion` (1), `ok`, `exitStatus`, `plugin` {id, versionMajor,
versionMinor, label, grouping, filePath}, `context`, `host` {name, profile ("default", or "ofx14"
with `--ofx14`)}, `depth`,
`frames`, `renderScale` [sx, sy], `window` (`--window`, or null), `query`,
`inputs` {Clip: {spec, connected, optional, isMask, unmappedDepth, unmappedComponents, fieldOrder}},
`actions` [{action, ok, status[, param, value, time]}] (value null for a button press) (createInstance, getClipPreferences,
begin/end/instanceChanged, begin/endInstanceEdit, begin/endSequenceRender), `clipPreferences` {clips {Clip: {depth,
components, pixelAspectRatio, unmappedDepth, unmappedComponents, connected, format}},
outputPremultiplication, outputFielding, outputFrameRate, continuousSamples, frameVarying} (format: the
clip's `kOfxImageClipPropFormat` [x1, y1, x2, y2] as a plug-in reads it, null without the Natron
extension, or with `--ofx14` or `--ofx11`),
`timeDomain` {ok, status, range} (null outside the general context), `renders`, `params`
{name: {type, value, enabled, secret[, keys]}} (after the run; value at time 0, null for groups,
pages, push buttons, bytes and parametric parameters; keys [[time, value]...] for the numeric
parameters), `paramCheckpoints` [{position, interactive, params {name: {enabled, secret}}}] (one per `-s @dump-params`, in
order; position: its index in the `-s` sequence, from 0; interactive: the instance's kOfxPropIsInteractive; empty
without one), `messages` [{kind, type, id, text}],
`progress` [{message, id, started, ended, ends (the number of progressEnd calls), updates, lastValue}].
With `--multiplane`, also: `inputs` {Clip: {planes {Plane: spec}}}, `clipPreferences` {clips
{Clip: {planesPresent}}}, and in each `renders` item `isIdentity` {identityPlane} and
`clipComponents` {ok, status, clips {Clip: [plane...]}, passThroughClip, passThroughTime,
passThroughView} (the GetClipComponents action, after isIdentity).

Each `renders` item is one time and view: {time, view, fieldToRender (`--field-to-render`, an OFX value), renderScale,
params {name: value} (at that time, for the parameters with keys), inputs {Clip: {connected,
regionOfDefinition}} (null for a disconnected clip), regionOfDefinition {ok, status, rod},
supportsTiles {effect, clips {Clip: bool}} (the instance's values, which a plug-in may change in
instanceChanged: without tiles, the render window is the whole RoD and the input images are
whole-RoD, if hostDemo can make images that large), renderWindow, isIdentity {ok, status, identity, clip, time}, framesNeeded {ok, status, clips
{Clip: [[min,max]...]}}, regionsOfInterest {ok, status, regionOfInterest, clips {Clip:
rect}}, render {ok, status, imageFetchErrors, seconds[, openGL | openCL | metal | cuda, cpuRetry][, phases {upload,
render, readback}]}, output}.
`seconds`: the wall-clock time of the render (the render action with its image fetches; on a GPU, its transfers and
a CPU retry). `phases`, only for a frame that the GPU rendered (not on the CPU, not after a CPU retry): where its
time went, in wall-clock seconds. `upload` is the copies to the device: the output's render
window and the inputs the plug-in fetched, with their device memory, staging and wait, but not the fetches of the
CPU images. It is summed over the copies, so inputs fetched on several threads at once can count more than the
wall-clock time, and more than `seconds`. `render` is the render action, with the host's fetches of the CPU input images it made, less the
uploads made meanwhile. `readback` is the copy of the output back, with its wait for the work that the plug-in
queued on the device. OpenGL queues its uploads and the output's clear (no `glFinish`), so their GPU time falls in
`render` or `readback`. `render` and `readback` are within `seconds`. What `seconds` has outside the phases is the output image and the session's setup and
teardown (the device memory given back to the device's pool, or freed). `openGL` and `cpuRetry` (with
`--gpu=opengl` only): OpenGL rendered the frame; the CPU rendered it again after OpenGL failed. `openCL` and
`cpuRetry` (with `--gpu=opencl` only): the same for OpenCL; `metal` and `cpuRetry` (with `--gpu=metal` only),
for Metal; `cuda` and `cpuRetry` (with `--gpu=cuda` only), for CUDA. `output` is null if nothing was
written, else {w, h, bounds, depth (byte|short|float), comps (RGBA|RGB|Alpha), min, max,
mean (per component, in the native range of the depth, NaN left out), nan (the number of
pixels with a NaN component), crc32 (zlib's CRC-32 of the pixel bytes within the bounds, row
by row from the bottom, components little-endian), files}. Actions run in this order, and
one that fails stops the run: the later items are missing or null. `ok` is true for
kOfxStatOK and kOfxStatReplyDefault (only kOfxStatOK for render); `status` is the status
name (null for getClipPreferences, whose status HostSupport doesn't return). An identity
effect is rendered anyway.

`--describe file.json` describes the plug-in in all its contexts, without creating an
instance: {schema ("hostDemo.describe"), schemaVersion (1), ok, plugin, contexts {context:
{ok, flags, clips, params}}}. flags: supportedPixelDepths, supportsTiles,
supportsMultiResolution, temporalClipAccess, supportsMultipleClipDepths,
supportsMultipleClipPARs, fieldRenderTwiceAlways, singleInstance, hostFrameThreading,
renderThreadSafety, sequentialRender, clipPreferencesSlaveParams, openGLRenderSupported,
openCLRenderSupported, openCLSupported, openGLPixelDepths, cudaRenderSupported,
cudaStreamSupported, metalRenderSupported, metalTextureSupported, cpuRenderSupported, and
only with `--gpu-only-in-chain`, gpuOnlyInChain (the plug-in's kNatronOfxImageEffectPropGPUOnlyInChain, which its
effects have only in such a host). clips: {name, label, hint, optional, isMask, supportedComponents,
temporalClipAccess, supportsTiles, fieldExtraction, secret}. params, in definition order:
{name, type, label, hint, scriptName, secret, enabled, parent, page, dimension, default, min,
max, displayMin, displayMax, doubleType, choiceOptions, choiceEnums, animates,
evaluateOnChange, children}; a property that the type doesn't have is null, one-dimensional
values are scalars. choiceEnums is the kOfxParamPropChoiceEnum property as the plug-in
described it, in definition order: a StrChoice's values, and for a Choice (a Natron extension,
ofxNatron.h) the ids of its options, an option without an id being identified by its label.
It is null for a Choice on a host without the Natron extension, or with `--ofx14` or `--ofx11`
(an OFX 1.4 or 1.1 host has none), and empty if the plug-in gives no ids.

## Graphs

`ofxhost.graph` builds plug-in instance graphs (DAGs: an output may feed several inputs), saves
them to JSON and loads them; the sample host (`ofxhost.graphhost`, below) runs them. A `Node` has a plug-in (and
optionally its `version`, `(major, minor)`), a context, parameters and inputs; an input is another
`Node`, a `Files` image sequence, or anything `render()` takes; an input clip that the node
doesn't give is disconnected. A parameter is a value, `Keys` (or a `{time: value}` dict), a
`FilePath` (the value of a file parameter), or `None` to press a push button. A `Graph` names the nodes, says
which ones are its outputs (and the file each one is written to), and holds the project and the
render settings.

```python
from ofxhost import graphhost
from ofxhost.graph import Files, Graph, Keys, Node, load
src = Node("net.sf.openfx.invertPlugin", inputs={"Source": Files("in.####.pfm")})
out = Node("net.sf.openfx.basicPlugin", "general", {"scale": Keys({0: 1., 10: 2.})},
           inputs={"Source": src, "Mask": src})
g = Graph.of(out, frames=[0, 1], scale=0.5)   # names the nodes ("invertPlugin", "basicPlugin")
g.outputs["basicPlugin"] = "out.####.pfm"     # where the sample host writes it
g.save("graph.json")                          # load("graph.json") gives an equivalent Graph
images = graphhost.run(g, bundles).images["basicPlugin"]   # {0.0: Image, 1.0: Image}
images[0].pixels, images[0].bounds            # top-down array, pixel bounds at the render scale
```

The JSON format (`schema` "ofxhost.graph", `schemaVersion` 1; `save()` writes the keys in this
order, `Graph.dumps()` gives the text; everything but `nodes` and `outputs` is optional):

```json
{"schema": "ofxhost.graph", "schemaVersion": 1,
 "project": {"size": [768.0, 576.0], "offset": [0.0, 0.0], "pixelAspectRatio": 1.0666666666666667,
             "frameRate": 25.0, "frameRange": [0.0, 24.0]},
 "render": {"frames": [0.0, 1.0], "renderScale": [0.5, 0.5], "window": null, "depth": "float"},
 "gpu": {"api": "opengl", "device": null, "software": true},
 "outputs": {"basicPlugin": "out.####.pfm"},
 "nodes": {
  "invertPlugin": {"plugin": "net.sf.openfx.invertPlugin", "version": [1, 0], "context": "filter",
                   "params": {}, "inputs": {"Source": {"file": "in.####.pfm#premult"}}},
  "basicPlugin": {"plugin": "net.sf.openfx.basicPlugin", "context": "general",
                  "params": {"scale": {"keys": [[0.0, 1.0], [10.0, 2.0]]},
                             "scaleComponents": false},
                  "inputs": {"Source": {"node": "invertPlugin"}, "Mask": {"node": "invertPlugin"}}}}}
```

- `project`: the project (the defaults are hostDemo's, above; the pixel aspect ratio is positive).
- `render`: `frames` (null: every frame of the outputs' time domains), `renderScale`, `window`
  (pixels at the render scale; null: the project), and `depth` (of the patterns and unconnected
  inputs: byte, short or float).
- `gpu` (`graph.Gpu`): the sample host's GPU render, with the values of `ofxhost.hostdemo`'s options
  (below): `api` (`--gpu=API`: `opengl`, `opencl`, `metal`, `cuda`, or `cpu`, the default), `device` (the
  API's renderer or device as `python -m ofxhost.hostdemo` lists them, null for the default: OpenGL's
  `BACKEND:ID` of `--gpu-renderers`, which is `--gpu-renderer=BACKEND:ID`; OpenCL's `PLATFORM:DEVICE`, Metal's
  and CUDA's `INDEX` of `--gpu-devices`, which is `--gpu-device=ID`), and `software` (false:
  `--gpu-no-software`, with `opengl` or `opencl`). Without `gpu`, the CPU.
- `outputs`: each output node, and the file name pattern it is written to by the sample host
  (null: rendered only; e.g. a writer plug-in, which writes its own files).
- `params`: values as `ofxh.param_template()` gives them (numbers, booleans, strings, lists; a
  choice's index, or the label of one of its options; a parametric parameter's curves, one list of
  `[key, value]` control points per curve, with `ofxh` built with
  `OFX_HOSTSUPPORT_PARAMETRIC_EXAMPLE`), keys, `{"file": path}` (a file parameter's value, which
  `save()` rewrites as it does the file inputs), or null (press a push button).
  Keys are interpolated as hostDemo and ofxh do: linearly, rounded for integers, held for booleans
  and choices.
- `inputs`: `{"node": name}`, `{"file": pattern}` (an image sequence, or a still image; a
  `#premult`, `#unpremult` or `#opaque` suffix gives its premultiplication), or a `render()` string:
  a test pattern (`"default"`, `"ramp"`, `"checker:16"`, `"solid:r,g,b,a"`, `"rod:..."`), `"none"`,
  or `"file:x.pfm"`. **An input clip that the graph doesn't give is disconnected**, as in a real host:
  the test patterns must be asked for.
- Relative paths (file inputs, outputs and file parameters) are relative to the graph file's
  directory (`Graph.base`). `load()` keeps them as they are, so that saving the loaded graph gives
  the same bytes; `save()` to another directory rewrites them for that directory (absolute when
  there is no relative path, and `"file:"` specs absolute), so that the saved graph still finds its
  files.
- `version` is `[major, minor]`: the latest version of that major is used; without it, the latest.
- Unknown keys are refused (in the nodes and at the top level).
- A graph built in Python, saved, then loaded, is equivalent (the same nodes, versions,
  connections, values and keys, outputs and settings), and saving it again gives the same bytes.
  Arrays and `Image` inputs can't be saved (`ValueError`): write them to files.
- **Trust:** a graph is like a script: it chooses the plug-ins that run, with their parameters,
  and the files they read and write, anywhere you can. Run only the graphs you trust.

`python -m ofxhost render graph.json` runs a graph file (see below).

## The sample host and its command line

`ofxhost.graphhost` is the full sample host on the ofxh bindings: it runs a `Graph` over a frame
sequence in this process, with the images in memory between the nodes. It is the template for a
real host (`ofxhost/minimal.py` is the minimal one).

```python
from ofxhost import graph, graphhost
r = graphhost.run(graph.load("graph.json"), ["/path/to/plugins"])
r.ok, r.report, r.images["basicPlugin"][0.0], r.files
```

What it does (see its docstring):
- **Project load:** each node's values and keys are set before `kOfxActionCreateInstance`, with no
  instanceChanged (ofxCore.h: "if the values are being loaded from an old setup, that load should
  have taken place before the create instance action is called"; the report's
  `paramChangedCount` is 0). Then the clip preferences, and the push buttons (null values) are
  pressed as a user would, at the project's first frame.
- **Time domain:** the frames are the graph's (or `--frames`), else every frame of the outputs'
  time domains. The spec says of `kOfxImageEffectActionGetTimeDomain`: "Only effects instantiated in
  the General Context can have this called on them. In all other the host is in strict control
  over the temporal duration of the effect." This host's choice, following Natron
  (`OfxEffectInstance::getFrameRange`), is to call it in the general, reader, writer and generator
  contexts. Otherwise, or when the plug-in replies default, it uses the spec's default, "the union
  of all the frame ranges of the connected non optional input clips, infinite if no non optional
  input clip is connected" (infinite: the project's frame range; every non optional input clip is
  connected, since the host refuses a graph that leaves one disconnected). An infinite or huge
  (beyond ±1e7) end is clamped to the project's frame range; NaN fails the run. An input clip's
  frame range is its input node's time domain, or the frames of its image sequence.
- **Sequence renders:** each node gets `beginSequenceRender` with the frames it will render
  (planned from the outputs' frames, the frames needed and the identities), sequential if they
  increase by a constant step, and `endSequenceRender` if its begin succeeded (an input's frames
  are planned over the regions of interest of the nodes that use it). A render action is
  sequential if its node's sequence is and it comes after the node's last render. A render outside
  a begun sequence that covers its time (for a push button pressed during the setup, or an
  unplanned fetch) gets its own begin and end over [t, t], not sequential, as Natron's analysis
  renders, since the render action requires "kOfxImageEffectActionBeginSequenceRender has been
  called on the instance". These may nest: an unplanned fetch at a time outside the node's open
  [first, last] sequence gets its [t, t] begin and end inside the open one (the spec says nothing
  about nested sequence renders; Natron's analysis renders nest the same way). A time inside
  [first, last] but off the step counts as covered. Each render is also in the node's `actions` of
  the report. The planning keeps the union of the windows asked of each node at each time, and
  plans a node again only when that union grows, so deep diamond-shaped graphs whose regions of
  interest differ along each path don't plan a node once per path.
- **Renders:** before each render action, the frames needed and the regions of interest of its
  inputs are rendered (in memory, kept for the current frame), so temporal effects (e.g. Retimer)
  work. A node without tiles renders its whole RoD, from whole-RoD inputs (a RoD too large for an
  image: the window, or the region of interest, as hostDemo). An identity (isIdentity) isn't rendered: its
  output is the image of the clip and time it gives. Each input gets its image at its clip's
  depth and components.
- **GPU renders**: with a `gpu` API (the graph's, or the command line's), ofxh makes its context or device
  before the scan (the host then says it supports that API's render), and each node renders with it if the plug-in
  can, as `ofxhost.hostdemo --gpu=API` (HostSupport's choice: the plug-in's and the host's support properties, and
  `ImageEffect::canRenderOnCPU()`), else on the CPU. Each render, begin and end sequence render gets the API
  the instance renders with when it is sent (the end: its begin's, unless the instance no longer renders with it),
  so the three may differ in one sequence: a plug-in that changes its support property in its begin, a sticky CUDA
  error (or OpenCL broken by a faulty kernel) in a render, an attach that failed, or a render on the CPU during an
  OpenGL render (below). The spec allows it: each of these actions has its own Enabled flag in its inArgs
  (`kOfxImageEffectPropOpenGLEnabled`, and OpenCL's, Metal's and CUDA's), and nothing says they match. A GPU render
  that ofxh couldn't send, or that failed with a status that allows a CPU retry (kOfxStatGPURenderFailed,
  kOfxStatGPUOutOfMemory, kOfxStatErrMemory, or an input it couldn't copy), is rendered again on the CPU if the
  plug-in can render there. A plug-in that can't render on the CPU and can't use the API fails the run. Without a
  context or device, the run renders on the CPU (a
  warning), unless the device (OpenGL's renderer) was chosen: then it is an error, as hostDemo's `--gpu-renderer`.
  An input node that an OpenGL render fetches and that wasn't rendered before it (a fetch that wasn't planned)
  renders on the CPU, so that no render nests in the OpenGL render: HostSupport would restore only the framebuffer
  and the viewport after it, not the rest of the GL state the outer plug-in keeps through its render.
  Outside the input node's sequence render, it gets its own [t, t] begin and end, without OpenGL; inside its
  sequence render, which may have begun with OpenGL, it gets no begin or end of its own: that sequence's begin and
  end keep their OpenGL. Such an input that can't render on the CPU (e.g. OpenGL "needed") still renders with
  OpenGL, nested in the outer render (HostSupport allows it), with a warning that names it: the nested render may
  change the outer render's GL state.
- **Image sequences and file name patterns** (`ofxhost.sequences`, as Natron): `####` (the frame,
  zero-padded to the number of `#`), `%d`, `%0Nd`, `%V` (the view name), `%v` (its first letter,
  upper case), `%%` (a literal `%`). The frame of a time is floor(t + 0.5). They apply to the
  `Files` inputs (held at the first and last frames outside the sequence), to the output files
  (two times that give the same file name fail the run), and to the plug-ins' file parameters: the
  output file paths (string parameters in file path mode with `kOfxParamPropStringFilePathExists` =
  0), and the `filename` and `proxy` parameters of a reader or writer (a plug-in with the reader or
  writer context). Those hold the pattern; paramGetValue
  returns the name at the current time, paramGetValueAtTime at its time (Natron's
  `OfxStringInstance::get`), made absolute against the graph's directory, as Natron resolves them
  against the project's path. A reader's `originalFrameRange` (Integer2D), if the graph doesn't set
  it, is set from the files (by the same rule), as Natron's `Node::computeFrameRangeForReader`.
  `%V` is ofxh's name of view 0, `main` (Natron's is `Main`), and `%v` its first letter, `M`.
- **Images:** `ofxhost.imageio`: only PFM (an RGBA image is written as RGB and
  `<name>.alpha.pfm`, as hostDemo, and read back) and NumPy `.npy`; no PNG or JPEG yet. `Files`
  inputs are given to the plug-ins as float RGBA (an RGB file is opaque, a grey one r = g = b = a),
  at the project's PAR (HostSupport doesn't let the clip preferences change an input's PAR), unless
  the input has a components suffix: `{"file": "in.####.pfm#rgb"}` (`Files("in.####.pfm#rgb")`,
  after an optional `#premult`...) or `"ramp#alpha"` gives the clip RGB or Alpha as its unmapped
  components, as in ofxhost.render(). The output files cover the window (the project by
  default), with the image at its place.
- **Report** (`schema` "ofxhost.graphReport", `schemaVersion` 1): `ok`, `error` (the message of
  the failure: a bad graph, an unknown plug-in, parameter or clip, a missing or unreadable file, an
  unsupported output format, a failed action; the run stops there, and `run()` doesn't raise), `host` {name, gpu
  {api, device, software (the settings of the run), made (null without an API, else what ofxh made:
  the context's or device's facts, as `ofxh.opengl_context()`, `opencl_device()`... give them, or {error})}},
  `project`, `frames`, `renderScale`, `nodes` {name: {plugin {id, version,
  label}, context, actions [{action, ok, status[, param, time]}] (createInstance,
  getClipPreferences, instanceChanged for the presses, begin/endSequenceRender[, first, last, step,
  sequential, gpu (with a GPU API: the action was sent with it)], render [, time, sequential]),
  paramChangedCount, clipPreferences {clips {Clip: {depth, components, pixelAspectRatio,
  connected}}, outputPremultiplication, frameRate}, timeDomain {action (its status, null outside
  the general context), range (null: infinite)}, renders [{time, renderWindow, identity (null, or
  {clip, time}), ok, status, and with a GPU API: gpu (rendered with it), cpuRetry (rendered again on the
  CPU); one `gpu` key for every API, where hostDemo's report has `openGL`, `openCL`, `metal` or `cuda`, since
  the API is in `host.gpu`}], messages [{kind, type, id, text}], params (after the run, in the
  graph's form: they can be pasted back into a graph)}}, `outputs` {node: [{time, output (w, h,
  bounds, depth, comps, min, max, mean, nan, crc32, as hostDemo's report), files}]}.
- **Threads:** `graphhost.run(..., threads=N)` gives the plug-ins' multi-thread suite N threads
  (`ofxh.set_num_threads()`, default 1; 1 <= N <= 2**32 - 1, else the run fails; at most 1024 are used). Before a
  render action, the host renders the input nodes at the frames t1, t1 + 1... and t2 of each frames-needed range, over
  the regions of interest. A plug-in's worker thread (a thread function, or its own threads) can fetch those, with the
  RoDs computed then, and the file and spec inputs; it runs no action (ofxh refuses them there). Its fetch of an input
  node at another time or over a region larger than the region of interest fails the render with an error; on the
  render's thread (the suite's thread 0) the host renders it. That includes a time between those frames, e.g. t + 0.5
  in [t, t + 1] (frame blending, motion blur), a known limit: each range is "a continuous range of frames"
  (ofxImageEffect.h), but the host can't know which of its times a plug-in will fetch. Its worker threads may fetch
  the output image first, see ofxhost.render().
- Limits: one view (view 0), the colour plane, no interacts, no worker-thread fetches of input nodes at times
  between the pre-rendered frames of a frames-needed range (Threads, above). ofxh has one host per process:
  `graphhost.run()` shuts down ofxhost's in-process host, and refuses to run while another one is initialized.

The command line (`python -m ofxhost`, or `ofxhost` installed; `ofxhost/cli.py`, after pyofx's), with `-b DIR`
(repeatable; `$OFX_PLUGIN_PATH` is scanned too, but with `--no-env-path`), `--std-paths` (also the standard plug-in
locations), `--keep-loaded` (keep the plug-ins loaded after the scan), `--config FILE` (below) and
`--loglevel debug|info|warning|error` (the plug-ins' messages are logged at info, their log messages at debug):

```sh
python -m ofxhost -b build/Plugins list [TEXT]                 # the plug-ins: id, version, label, contexts
python -m ofxhost -b build/Plugins params PLUGIN [-c CTX]       # its clips and parameters
python -m ofxhost -b build/Plugins params PLUGIN -j > g.json    # a one-node graph with the defaults
python -m ofxhost -b build/Plugins filter PLUGIN in.####.pfm out.####.pfm -s scale=2 [--save-graph g.json]
python -m ofxhost -b build/Plugins render g.json [--frames 1-10] [--scale 0.5] [--report r.json]
python -m ofxhost -b build/Plugins render g.json --gpu=opencl --gpu-device=0:1    # over the graph's "gpu"
python -m ofxhost render g.json --dump                          # print the graph (normalised), don't render
```

`filter` renders a plug-in on an image or a sequence, in a project of the input's size with
square pixels, over the sequence's frames; `-s NAME=VALUE` takes JSON values (`1.5`, `true`,
`[1, 2]`) or strings (a choice's option label), and `-s NAME` presses a button. `params -j` writes
the template of a graph: the parameter defaults (`ofxh.param_template()`; file parameters as
`{"file": ...}`), the mandatory input clips on hostDemo's default pattern (`"default"`; the optional
ones left out, so disconnected), and the output written to
`<name>.####.pfm`; it renders as it is. Frames: `1-10`, `0-20x2`, `1,3,5`. `filter` and `render` take the GPU
options `--gpu=API`, `--gpu-renderer=BACKEND:ID` or `--gpu-device=ID` (OpenGL's and the other APIs' spellings of
the graph's `device`: not both), and `--gpu-no-software`, with the values of the graph's `gpu` (above), over it,
key by key: a `--gpu` with another API replaces all the graph's settings
(they are that API's), e.g. `--gpu=cpu` renders on the CPU whatever the graph says. (`--gpu-device` is the
sample host's own: hostDemo and `ofxhost.hostdemo` take the API's default device.) The exit status is 0,
1 if it failed (`error: ...` on stderr: a plug-in not found, a bad graph, a missing file, a failed
render...), 2 for a usage error (the command line itself, e.g. `--scale 0`, or the configuration file). The
`ofxh` module is imported after the command line is read.

The configuration file (TOML, `ofxhost/config.py`) gives the defaults of these options: `--config FILE`, else
`$OFXHOST_CONFIG` (a path; `none`: no file), else the user's file if it exists:
`${XDG_CONFIG_HOME:-~/.config}/ofxhost/config.toml` on Linux, `~/Library/Application Support/ofxhost/config.toml`
on macOS, `%APPDATA%\ofxhost\config.toml` on Windows; without one, the defaults below.

```toml
plugin_path = ["~/OFX/Plugins", "plugins"]  # after the -b directories; relative to the file's directory; they must exist
std_paths = false                           # --std-paths / --no-std-paths
env_path = true                             # --env-path / --no-env-path ($OFX_PLUGIN_PATH)
keep_loaded = false                         # --keep-loaded / --no-keep-loaded

[gpu]                                       # filter and render, over the graph's "gpu"
api = "opencl"                              # --gpu: opengl, opencl, metal, cuda or cpu
device = "0:1"                              # --gpu-device (OpenGL: --gpu-renderer), a device of that API
software = false                            # --gpu-no-software
```

An option given on the command line overrides its key only; a `--gpu` of another API than the file's also drops
its `device` and `software`, which are that API's. An unknown key, a value of the wrong type, a `device` without
an `api` (or a `software` without `api` opengl or opencl), a `plugin_path` entry that isn't a directory, or a file
that can't be read is a usage error (status 2) that names the file. Only the `ofxhost` command line reads the file: not the Python API
(`ofxhost.render()`, `ofxhost.graphhost`), `ofxhost-minimal`, nor `ofxhost-hostdemo`, which stays hostDemo's
command line. `OFXHOST_CONFIG=none` works on every platform; an empty value also means no file, but Windows can't
set one (`set OFXHOST_CONFIG=` deletes the variable), and a file named `none` is `./none`. A relative `plugin_path`
entry is relative to the directory of the file's path as given: a symlinked file (as dotfile managers make) isn't
followed to its target's directory. The tests run with `OFXHOST_CONFIG=none` (ctest and the ofxhost tests'
`conftest.py` set it), so that a user's file is never read.

## hostDemo's command line, in-process (`ofxhost.hostdemo`)

All the plug-in repositories drive hostDemo through its command line, from shell scripts, CMake
scripts or Python subprocesses. `ofxhost.hostdemo` is that command line on ofxhost's
in-process host, a drop-in for the hostDemo binary:

```sh
python -m ofxhost.hostdemo [hostDemo's options] [[-s] name=value]...
HostSupport/examples/python/hostdemo-inprocess [hostDemo's options]...    # the same, as a script
ofxhost-hostdemo [hostDemo's options]...                                  # the same, installed (the wheel's)
```

It takes all of hostDemo's options (`-h` lists them) with the same meaning and errors, reads the
plug-ins of `$OFX_PLUGIN_PATH` (and the standard locations without `--no-std-paths`), keeps them
loaded after the scan with `OFX_HOSTDEMO_KEEP_LOADED=1` (`ofxh.init(keep_loaded=True)`), writes the
same output files (`<prefix>.<t>[l|r].ppm`, `<prefix>.<t><name>.ppm` with `--views`, or `.pfm` and
`.alpha.pfm`) and the same `--report` (but the render times) and `--describe` JSON, prints the plug-ins' messages on stdout as hostDemo
(`<type> <id> <text>`, also with `--quiet`) and, without `--quiet`, hostDemo's line on stderr for each `-s`
parameter (`Set parameter NAME = VALUE`, `Set a key of parameter NAME at TIME = VALUE`, `Set curve C of parameter
NAME = VALUE`, `Pressed button NAME`), and has the same exit status (0, or 1 on failure). Like hostDemo, it
runs in the current directory, one run per process (so a harness keeps its crash isolation, timeouts and
parallel jobs; the batch mode below runs many in one Python), and unloads the plug-ins at the end, after writing the
report. `HostSupport/examples/tests/functional/test_hostdemo_cli.py` runs the consumers' command lines with both and compares the files byte for byte, the reports (but the render times),
the error messages and those `-s` lines. The `ofxh` module is that of `PYTHONPATH`, or the installed one. `hostdemo-inprocess` (which
openfx-io's ctests run, with `$OFXHOST_PYTHON` and `PYTHONPATH`) runs this directory's ofxhost with
`$OFXHOST_PYTHON` (default `python3`).

What differs from hostDemo (the complete list; `HostSupport/examples/tests/functional/test_hostdemo_cli.py` checks the rest):
- the report's `host.name` is ofxh's (`net.sf.openfx.ofxh`);
- the report's `plugin.filePath` is absolute (ofxh's plug-in paths are; hostDemo's is the path as
  found in `$OFX_PLUGIN_PATH`);
- numbers in the JSON are written by Python: `0.0`, not `0`, and the shortest repr instead of
  `%.17g`. NaN and infinities are `null`, as in hostDemo, and the JSON is strict;
- the `mean` statistics can differ from hostDemo's in their last bits (NumPy's pairwise summation;
  `min`, `max`, `nan`, `crc32` and the files are the same);
- during a render, an output image fetch, and the output's RoD asked for at the render's time, run
  no nested RoD action: the host uses the RoD it computed before the render action (see the worker
  threads above). hostDemo runs the plug-in's RoD action again, so a plug-in that traces its actions
  (e.g. the property tester with `OFX_PROPTESTER_TRACE=1`) prints fewer RoD actions;
- `--no-cache` is a no-op (ofxh has no cache file), and without `--quiet` the list of the plug-ins
  is shorter than hostDemo's dump;
- a GPU feature the build lacks (`--gpu=API`, `--gpu-renderers`, `--opengl-describe`): "ofxh was built without
  ...", where hostDemo says "hostDemo was built without ...". hostDemo refuses the OpenGL options (`--gpu=opengl`,
  `--gpu-renderers`, `--opengl-describe`) that its build lacks before most of its usage checks, and ofxhost checks
  its build only after reading the whole command line (hostDemo checks the OpenCL, Metal and CUDA builds after the
  option conflicts, as ofxhost does). So in a build without the feature, a usage error that hostDemo checks after
  it, together with such an OpenGL option, gives that error in ofxhost and the built-without one in hostDemo (both
  exit with status 1): e.g. without OpenGL, `--ofx11 --gpu=opengl`,
  `-i Clip@Plane=spec --gpu=opengl` without `--multiplane`, or `--gpu=opengl` with a malformed
  `--gpu-renderer=X`; without OFX_SUPPORTS_OPENGLRENDER, `--ofx11 --describe FILE --opengl-describe`;
- an error in the Python host itself (a bug: an uncaught Python exception) exits with status 1 and a
  traceback on stderr, and writes no report;
- beyond hostDemo: `--gpu-no-software` refuses the software OpenGL renderers and the OpenCL devices that aren't
  GPUs (see above; hostDemo has no such option, and stays frozen);
- beyond hostDemo: `$OFXHOST_PRELOAD` lists libraries (`os.pathsep`-separated) to load with
  `RTLD_GLOBAL` before the plug-in scan: e.g. MacPorts' `libtbbmalloc` for IO.ofx, since oneTBB
  2023.2 can crash at exit when OpenImageIO loaded it.

As hostDemo, it reads the whole command line before it imports `ofxh`: `-h` and the usage errors
behave the same where `ofxh` isn't built. Only `--multiplane`, `--views` and `--view-params` import it at the
option, to refuse them there, as hostDemo does, when `ofxh` has no Nuke extension, `--transform-edges`,
`--strchoice` and `--gpu-only-in-chain`, when it has no Natron extension, and `--parametric`, when it has no
example parametric suite.

**Windows** (MSYS2 UCRT64, a native `python.exe`): run `python -m ofxhost.hostdemo ARGS...` with
Windows paths in `PYTHONPATH`, separated by `;`:
`PYTHONPATH="$(cygpath -w <build>/HostSupport/python);$(cygpath -w <openfx>/HostSupport/examples/python)"`,
and `OFX_PLUGIN_PATH` as for hostDemo (`cygpath -w -p`). From an MSYS2 shell script, the
`hostdemo-inprocess` script works too (`OFXHOST_PYTHON=python`): it converts its own directory with
`cygpath -w` and joins `PYTHONPATH` with `;` when `cygpath` exists. A native program (CMake's
`execute_process`, Python's `subprocess`) can't run the sh script: give it the
`python -m ofxhost.hostdemo` command. CI runs a describe and a small render both ways on UCRT64,
and compares them with hostDemo.exe.

### Batch mode: many command lines in one Python

Each run of `python -m ofxhost.hostdemo` starts Python and imports NumPy and `ofxh` (0.1 to 0.2 s
here) before it scans the plug-ins. The batch mode pays that once per worker process instead of
once per command line:

```sh
python -m ofxhost.hostdemo --batch cmds.txt -j 4 --timeout 120 > records.jsonl   # or --batch - (stdin)
```

```python
from ofxhost.hostdemo import run_batch
records = run_batch(["--quiet -p net.sf.openfx.invertPlugin -o a --report a.json",
                     ["--quiet", "-p", "net.sf.openfx.invertPlugin", "--describe", "d.json"]],
                    jobs=4, timeout=120)          # host="fresh" (the default), "per-plugin" or "reuse"
```

- **The commands**: one hostDemo command line per line, without the program name, split as a POSIX
  shell does (`shlex`, on every platform: on Windows write the paths with `/`, or quote them, since
  `\` escapes; `#` is literal inside a line, as in `-i Source=ramp#rgb`). Blank lines and lines
  whose first non-blank character is `#` are ignored. A line may start with `--cwd DIR` (its
  directory: a native path, relative to the batch's), `--env NAME=VALUE` (`--env NAME` unsets it),
  e.g. `--env OFX_PLUGIN_PATH=...`, and `--timeout SECONDS` (its own timeout). No shell syntax:
  `cd DIR && ...`, pipes and redirections are not supported. `run_batch()` also takes argument
  lists, `Command` objects and dicts `{"args", "cwd", "env", "timeout"}`.
- **Each command runs as a separate run would**: the same output files and `--report` and
  `--describe` JSON, relative to its directory, the same exit status, and its stdout and stderr
  captured at the file-descriptor level (the plug-ins' `printf` and `std::cerr` too), into files
  that survive the death of the worker.
- **The records**: one JSON line per command, in the order of the commands, on stdout (or in
  `--batch-report FILE`), and the list that `run_batch()` returns:
  `{"line", "args", "cwd", "env", "exitStatus", "ok", "stdout", "stderr", "seconds", "crashed",
  "timedOut", "worker", "seq"}`.
  - `crashed`: the worker died during the command (a signal, or a plug-in that called `exit()`), and
    the record has what the command printed before. `timedOut`: it ran longer than its timeout; the
    worker first printed the stacks of its Python threads (faulthandler) to the command's stderr,
    then it was killed, with its process group. In both cases the worker is replaced and the batch
    goes on. **Match `crashed` and `timedOut`, not `exitStatus`**, which depends on the platform: on
    POSIX minus the signal (-11 for SIGSEGV, -9 for a timeout), on Windows the NTSTATUS of a crash
    (e.g. 3221225477, an access violation) and 1 for a timeout.
  - `seconds`: the command's time in its worker, without the start of the worker (Python, NumPy);
    a worker's first command still includes the import of `ofxh` (0.1 to 0.2 s), which depends on
    its `$OFX_PLUGIN_PATH`. `worker`:
    `[slot, generation]` (the pool's slot, 0 to N-1, and which of its workers: 2 after the first was
    replaced...); `seq`: the command's position in that worker (the commands before it in the same
    process). `env`: its `--env` changes. `workerStderr` (crashed and timed-out commands): what the
    worker printed outside of the commands, e.g. while it shut a host down. `internalError` (a bug
    of the batch; the command may not have run): the traceback.
  - Worker events follow the command records, with `"line": null` and `"event"`: `"died"` (a worker
    died or hung after its previous command and before the next one started, e.g. in a plug-in's
    unload action when its host was shut down: the command runs again in a new worker, once),
    `"exit"` (a worker failed when it shut down at the end of the batch), `"start"` (a worker didn't
    start). They have the worker's stderr, and the `seq` of the last command that the worker ran.
  - A summary goes to stderr. The exit status is 0 if every command succeeded and no worker event
    happened, 1 otherwise, 2 for a usage error of the batch options (also an unopenable
    `--batch-report`), 3 for an internal error (e.g. the records can't be written: `| head`).
- **`-j N`** worker processes (default 1, `0`: one per CPU) take the commands in order, each the
  next one when it is free. They are subprocesses that speak JSON lines over pipes (the same on
  macOS, Linux and Windows), run in the batch's temporary directory with ofxhost's directory first
  on `sys.path` (a file of the batch's directory can't shadow a module; `PYTHONPATH` still applies),
  in their own process group (POSIX), which the batch kills when a worker is replaced, and when the
  batch gets SIGTERM or SIGHUP. A worker also ends if the batch dies without killing it (SIGKILL):
  it watches its parent (and Linux sends it SIGKILL, `PR_SET_PDEATHSIG`). On Windows, closing the
  console ends the workers too (they share it); a batch killed by `TerminateProcess` leaves its
  workers to end at their next read of a request, after the command that runs.
- **The host's lifetime** (isolation against speed):
  - default (`host="fresh"`): the host is shut down after each command, as at the end of a separate
    run (unload action, binaries unloaded): each command gets its own scan, load and describe, as
    with hostDemo. What survives the unloading of a binary is still shared by a worker's commands:
    the libraries it loaded, and the globals of the binaries that the OS doesn't really unload
    (`dlclose()` may keep a binary loaded: on Linux one with GNU unique C++ symbols, on macOS one
    with Objective-C code);
  - `--fresh-host-per-plugin` (`host="per-plugin"`): the host is kept while the plug-in (`-p`) is
    the same as the worker's previous command's;
  - `--reuse-host` (`host="reuse"`): a worker keeps its host while the plug-in directories, the
    profile (`--ofx14`), `OFX_HOSTDEMO_KEEP_LOADED` and `--no-std-paths` stay the same (the
    in-process host starts a new host when they change). The fastest, but the commands of a
    worker share the plug-ins' globals, caches and static data. The plug-in scan, which sends every
    plug-in its load, describe and unload actions, runs once per host, so what plug-ins print
    during it (e.g. a describe that fails) is only in the stderr of the host's first command; a
    plug-in's first use in the worker loads it again (load and describe), and it gets its unload
    action when the host shuts down;
  - in the per-plugin and reuse modes, a host is shut down before the next command starts, on the
    worker's own stdout and stderr: what the unload actions print, or a crash there, is not the
    next command's (the crash is a `"died"` event);
  - one process per command line (`python -m ofxhost.hostdemo`, or hostDemo) isolates the runs
    completely.

  With `-j N` the commands that share a worker are not known in advance (`worker` and `seq` say
  which they were), so a test whose result depends on what ran before it in the same process is a
  bug that the batch can show.
- Also shared by a worker: the `ofxh` module, imported once, and the `$OFXHOST_PRELOAD` libraries.
- Test hook, for ofxhost's tests only: `--env OFXHOST_BATCH_TEST_HOOK=segv|kill|exit|hang|raise|host|unload|unload-crash`
  (the command's own `--env`, not an inherited variable) makes the worker crash, hang... after the
  command (`ofxhost/_batch.py`).

## OFX constants

`ofxhost.constants` has every `#define` of `include/` (strings, status codes, key symbols...),
with its C name:

```python
from ofxhost import constants as k
k.kOfxImageEffectPropSupportedPixelDepths   # 'OfxImageEffectPropSupportedPixelDepths'
```

It is generated from the headers by `scripts/gen-ofxhost-py.py` (needs PyYAML); run it after
changing a header. CI fails if it is out of date, and `scripts/check-props.py` fails if a
`#define` of `include/` is neither a property with a `@propdef` nor classified in
`scripts/ofx_fork_props.py` (enum value, alias, or name).

## Tests

```sh
cmake -S . -B build -G Ninja -DCMAKE_BUILD_TYPE=Release -DBUILD_EXAMPLE_PLUGINS=ON -DBUILD_EXAMPLE_HOSTS=ON \
    -DOFX_PYTHON_BINDINGS=ON && cmake --build build -j4
ctest --test-dir build -R '^py-(ofxhost|hostdemo|plugins)-' --output-on-failure   # these tests (ctest -N lists them all)
ctest --test-dir build -N -V -R '^py-ofxhost-functional$'   # its command and environment, to run pytest by hand:
OFX_TEST_PLUGIN_PATH=build/Plugins PYTHONPATH=build/HostSupport/python \
    python3 -m pytest -q -rs -p no:cacheprovider HostSupport/examples/python/tests Support/Plugins/tests
OFX_TEST_PLUGIN_PATH=build/Plugins PYTHONPATH=build/HostSupport/python OFX_TEST_HOSTDEMO=build/HostSupport/examples/hostDemo \
    python3 -m pytest -q -rs -p no:cacheprovider HostSupport/examples/tests
```

(The Makefiles build no ofxh module and register no ctest test.)
The ctest tests and their labels are described in the Guide's "Running the Tests" (`Documentation/sources/Guide/ofxDemoHosts.rst`).

`OFX_TEST_CHILD_WRAPPER=<program>` (local runs; CI leaves it unset): the four pytest suites (these,
HostSupport/python/tests and Support/Plugins/tests) start each process they spawn as `<program> <command>...`: the
Python and hostDemo command lines, and ofxhost's batch workers (`--batch`, `isolate=True`; a test-only hook of
`ofxhost/_batch.py`, not API). The program must pass the stdin, stdout, stderr and exit status through (a child
killed by a signal may get the wrapper's own failure status instead, which `test_crash_and_timeout` accepts). lldb
takes no argument with a newline: the tests pass their scripts on stdin, not with `-c`. It is meant for a debugger
wrapper, so that a crash of a child gives a backtrace, not a system crash report. Any program that runs its
arguments `argv...` as a command works. The suites also set `NATRON_LLDB_PASSTHROUGH=1`: that is the pass-through
switch of natron-lldb.sh, the maintainers' local lldb wrapper, which is not in the repository. Not wrapped: the
workers of `test_batch_killed_leaves_no_worker`, which must be the batch's own children: they end when their parent
does, and under the wrapper their parent is lldb's debugserver; and the hostdemo-inprocess shell script of
`test_entry_points`.

Support/Plugins/tests has tests of the sample plug-ins, meant as templates for plug-in repos (see
its README.md). Without the ofxh module, their tests are skipped (`OFXH_REQUIRE=1` makes them fail instead, as in CI).
`tests/functional/` has the tests of the contracts: `test_isolate.py` checks that isolated renders give the pixels
and reports of renders in this process, and that a crash or a timeout is a `RenderError`; `test_render_api.py` the
`RenderResult`; `test_beyond_hostdemo.py` covers per-input components, the files of `extra_args` and the sample
host's planning; `test_graph.py` and `test_graphhost.py` the graphs and the sample host; `test_graphhost_gpu.py`
its GPU renders (against the CPU's) and settings (marked `opencl`, `metal` and `cuda` but for OpenGL);
`test_hostdemo_batch.py` the batch mode (its parser, the same files, reports and output as separate
runs, the host's lifetime, and workers that crash or hang); `test_host_stack.py` the thread, with at least 8 MB of
stack, of the command lines and workers. `tests/regression/` has the tests of past
bugs, each naming its issue or PR (a worker thread that fetches the output image first, non-finite
bounds, frames and statistics, huge images, the batch's workers). `tests/conftest.py` and
`tests/ofxhost_helpers.py` are their shared fixtures and helpers: `conftest.py` runs the tests on this directory's
ofxhost package, and on the `ofxh` module of `PYTHONPATH`, else of the CMake build tree of this checkout that holds
`$OFX_TEST_PLUGIN_PATH`, or the only one. `test_config.py` covers the configuration file. CI runs them in the Linux
job.

HostSupport/examples/tests compares hostDemo with `python -m ofxhost.hostdemo`, as subprocesses only (it imports
neither ofxhost nor ofxh): `functional/test_hostdemo_cli.py` runs them on the same command lines (those of the
plug-in repositories) and compares their files, reports and errors; `test_hostdemo_renders.py` on the cases of
`test_isolate.py`; `test_hostdemo_views.py` `--views`; `test_ofx11.py` `--ofx11`, and
`test_view_params.py` `--view-params`. What hostDemo was built with (its views, GPU APIs and Nuke extension) comes
from its own output, and `test_build_facts.py` fails if the Python host says otherwise.

## Developer notes

- Python code follows the [Google Python Style Guide](https://google.github.io/styleguide/pyguide.html),
  with lines of up to 120 columns ([line length](https://google.github.io/styleguide/pyguide.html#s3.2-line-length)
  is 80 there). `HostSupport/python/pyproject.toml` says so to ruff (`line-length`, and E501, which
  ruff doesn't check by default; the generated `constants.py` is excluded). The
  Linux CI job runs `ruff check --config HostSupport/python/pyproject.toml` on these directories,
  `Support/Plugins/tests` and the fork's own scripts (see `.github/workflows/build.yml`).
- The helpers shared by `ofxhost.inprocess` and the sample host are public modules of the package:
  `ofxhost.rects` (rectangles), `ofxhost.pixels` (arrays, depths, statistics), `ofxhost.specs`
  (hostDemo's input specs and patterns), `ofxhost.pfm`, `ofxhost.status` (status names),
  `ofxhost.stdio` (the file descriptors 1 and 2) and `ofxhost.config` (the command line's configuration file).
  OFX names
  come from `ofxhost.constants`.
