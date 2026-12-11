# Tests of the sample plug-ins

pytest tests of the Support/Plugins samples, rendered by `ofxhost`, hostDemo's test host in Python on the
HostSupport Python bindings (see HostSupport/examples/python/README.md for its API and for the inputs, report and
describe JSON), through the `render` and `describe` fixtures of `conftest.py` (`PYTHONPATH=<build>/HostSupport/python`,
or `pip install ./HostSupport/python`; skipped if `ofxh` isn't built). Each file shows one testing pattern, named in
its docstring, and each test says what it checks, why, and the pull request or issue (`#N`: NatronGitHub/openfx)
that added it. `functional/` has the tests of what the samples and the Support library must do; `regression/` the
tests of past bugs, each naming its issue or pull request (a regression test stays as long as the bug could come
back):

| File | Pattern |
|---|---|
| functional/test_invert.py | exact pixels at byte, short and float depth (`assert_close`); the report |
| functional/test_basic.py | parameters; a mask clip (an image, or disconnected); instanceChanged enabling params |
| functional/test_multibundle.py | two plug-ins in a bundle: a formula (gamma), an output RoD that is not the input's (dot) |
| functional/test_generator.py | no input, in the general and generator contexts; an infinite RoD; deterministic output |
| functional/test_retimer.py | a temporal effect: frames needed, output depending on time and speed, time domain |
| functional/test_transition.py | two inputs and a transition value |
| functional/test_field.py | unfielded rendering; the plug-in's stdout |
| functional/test_gpugain.py | the CPU path of a plug-in with Metal, CUDA, OpenCL and OpenGL render: rounding and clamping at byte and short depth; RGB and Alpha inputs (`components=`); an identity |
| functional/test_choiceparams.py | Choice values are indices whatever the option order; a StrChoice value is its enum; params identified by option ID, StrChoice or Choice params by host (`--strchoice`) |
| functional/test_describe.py | contexts, clips, parameters and flags, from `describe()` |
| functional/test_ofx14.py | an OFX 1.4 host (hostDemo `--ofx14`): the plug-in's fallbacks for the OFX 1.5 features |
| regression/test_tester.py | the host's report: the progress calls that reached the host |
| regression/test_entry_point.py | the C entry point called directly (ctypes, in a subprocess, so that a crash fails the test): a null action, an unknown action |

The Tester sample only has describe checks (its render is an invert, and its push buttons
need an interactive host), and a check of the progress calls of its render (regression/test_tester.py).
Support/PropTester isn't tested: it writes no pixels (hostDemo would fail on the unwritten
output), and it only dumps properties to its log.

Run them (after `make -C HostSupport && make -C HostSupport/examples && make -C
Support/Plugins CONFIG=release`):

```sh
python3 -m venv /tmp/venv && /tmp/venv/bin/pip install numpy pytest
/tmp/venv/bin/python -m pytest -q -p no:cacheprovider Support/Plugins/tests
```

`OFX_TEST_CHILD_WRAPPER=<program>` runs the processes that the tests start (regression/test_entry_point.py's) as
`<program> <command>...`, e.g. under a debugger wrapper that passes their stdin, stdout, stderr and exit status
through (local runs; see HostSupport/examples/python/README.md, "Tests").

The `__init__.py` files make these modules a package (`tests.functional.test_describe`...). pytest imports a test
module of a directory without `__init__.py` by its basename, so two such modules with the same basename can't be
collected in one run: here `functional/test_describe.py` would clash with
HostSupport/python/tests/functional/test_describe.py when the three openfx suites run together. In a plug-in repo,
keep them if your tests may run with other suites that have test modules of the same names.

## Using these as templates for your plug-in repo

1. Copy `conftest.py` and the test file closest to your plug-in into a `tests/` directory of
   your repo (openfx-misc, openfx-io, openfx-arena...), and replace the plug-in identifier,
   clip and parameter names, and the expected images. Keep the layout: `conftest.py` in `tests/`,
   the tests in `tests/functional/` and `tests/regression/` (with an `__init__.py` in each, if
   their names could clash with other tests run in the same pytest).
2. Edit the three settings at the top of `conftest.py`. With `tests/` at the root of a repo
   that has openfx as a submodule, and the Makefile builds:
   ```python
   REPO = Path(__file__).resolve().parents[1]
   OPENFX = REPO / "openfx"
   BUNDLE_DIRS = sorted(REPO.glob("*/*-release"))  # e.g. Misc/Linux-64-release/Misc.ofx.bundle
   ```
3. Install the ofxh module (the HostSupport Python bindings) from your openfx submodule:
   `pip install ./openfx/HostSupport/python`, or build it with CMake (`-DOFX_PYTHON_BINDINGS=ON`) and set
   `PYTHONPATH=<build>/HostSupport/python`.
4. Run: `pip install numpy pytest` (Python 3.10 or later), then `python -m pytest -q tests`.
   The tests are skipped if the ofxh module or the bundles aren't built.

Use a few small images, and compare with a formula or with another render rather than with stored reference
images.

The renders run in pytest's process (fast). A plug-in that crashes then ends the whole pytest run, and one that
hangs hangs it: for plug-ins that may, render each in a worker process of its own, with a timeout, so that a crash or
a hang fails that test only. In `conftest.py`:
`functools.partial(ofxhost.render, bundles, isolate=True, timeout=120)` (and the same for `describe`).

CI: don't add a job. Add a step to the existing Linux job, after the plug-ins are built:

```yaml
      - name: Plug-in tests (ofxhost)
        run: |
          python3 -m venv /tmp/venv && /tmp/venv/bin/pip install -q numpy pytest ./openfx/HostSupport/python
          /tmp/venv/bin/python -m pytest -q -p no:cacheprovider tests
```
