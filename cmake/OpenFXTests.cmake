# The tests of openfx, for ctest (included by the top-level CMakeLists.txt, in a top-level build with
# the example plug-ins, which every test loads or is built with). A test is registered when the
# build has what it runs: its program, the plug-ins it loads, and for a GPU selection the plug-ins
# built with that API; a missing device or OpenGL context makes it skip at run time (or fail with
# OFXH_REQUIRE=1).
#
# Names: cpp-<check program>, script-<shell script>, py-<suite>-<directory or selection>, where the
# suites are ofxh (HostSupport/python/tests), ofxhost (HostSupport/examples/python/tests), hostdemo
# (HostSupport/examples/tests: hostDemo against python -m ofxhost.hostdemo) and plugins
# (Support/Plugins/tests). Labels: the kind (cpp, script, python), the directory of the tests
# (functional, regression; a program or a GPU selection with both has both, or none), and the GPU API
# or OpenGL backend (opengl, opencl, metal, cuda; glx: under xvfb-run, Linux).
#   ctest --test-dir build -L python -LE 'opencl|metal|cuda|glx'   (what CI runs is in build.yml)
# CI has no CUDA device: cpp-cudaRenderChecks runs there on its fake CUDA driver and skips its
# checks on a device. Those checks, and the py-*-cuda suites (registered with OFX_HOSTSUPPORT_CUDA
# and a GPUGain built with CUDA, OFX_SUPPORTS_CUDARENDER), run only by hand on a machine with a CUDA
# device (ctest -L cuda, with OFXH_REQUIRE_CUDA=1).
#
# Environment: ENVIRONMENT has this build tree's paths, and the settings that CI always gives that
# test. OFXH_REQUIRE, OFXH_REQUIRE_OPENGL, OFXH_REQUIRE_CUDA, PYTEST_ADDOPTS... come from the
# caller's environment (build.yml sets them for CI). ctest -N -V -R <name> prints a test's command,
# working directory and environment, e.g. to run pytest by hand. Every test has OFXHOST_CONFIG=none:
# no configuration file of the ofxhost command line (a developer's user file) is read (not an empty
# value: Windows deletes the variable then, #466).

set(_ofx_plugins "${OFX_PLUGIN_BUILD_DIR}")
file(TO_NATIVE_PATH "${_ofx_plugins}" _ofx_plugins_native)
# the pytest selection of every run that has no GPU API (OpenGL included); the opencl, metal and cuda
# ones are run apart, where the build and the machine have them
set(_ofx_cpu_marker "not opencl and not metal and not cuda")
# the shell of the shell scripts: the bash of their #! line, /bin/bash, not the first one on the PATH
# when ctest runs (Homebrew's on a Mac whose PATH has it first, #416), so that CI and local runs use
# the same one. Windows: MSYS2's bash, found once at configure time, which CI runs in the MSYS2 shell
# (its PATH starts with MSYS2's directories). Not found: the tests fail (OFX_BASH-NOTFOUND), they
# aren't left out
if(WIN32)
  find_program(OFX_BASH bash DOC "bash, for the shell script tests (MSYS2's)")
else()
  find_program(OFX_BASH bash PATHS /bin NO_DEFAULT_PATH DOC "bash, for the shell script tests (/bin/bash, their #! line)")
endif()
if(CMAKE_SYSTEM_NAME STREQUAL "Linux")
  # the GLX runs, on an X server of their own (Xvfb)
  find_program(OFX_XVFB_RUN xvfb-run DOC "xvfb-run, for the GLX tests (Linux)")
endif()

# _ofx_test(NAME LABELS ... COMMAND ... [ENVIRONMENT ...] [WORKING_DIRECTORY dir] [FAIL_REGULAR_EXPRESSION re])
# (the default working directory is the build tree)
function(_ofx_test name)
  cmake_parse_arguments(T "" "WORKING_DIRECTORY;FAIL_REGULAR_EXPRESSION" "LABELS;COMMAND;ENVIRONMENT" ${ARGN})
  if(NOT T_WORKING_DIRECTORY)
    set(T_WORKING_DIRECTORY "${CMAKE_BINARY_DIR}")
  endif()
  add_test(NAME ${name} COMMAND ${T_COMMAND} WORKING_DIRECTORY "${T_WORKING_DIRECTORY}")
  # TIMEOUT: a hung test fails after 15 minutes instead of holding its CI job until the job's
  # timeout (the slowest test takes a few minutes in CI, in the UBSan Debug job; with
  # OFX_TEST_CHILD_WRAPPER, see py-hostdemo-cli below; pytest's faulthandler_timeout only dumps the
  # stacks)
  set_tests_properties(${name} PROPERTIES LABELS "${T_LABELS}" TIMEOUT 900)
  # (OFXHOST_CONFIG=none first: a test's own ENVIRONMENT may set it)
  list(PREPEND T_ENVIRONMENT "OFXHOST_CONFIG=none")
  set_tests_properties(${name} PROPERTIES ENVIRONMENT "${T_ENVIRONMENT}")
  if(T_FAIL_REGULAR_EXPRESSION)
    set_tests_properties(${name} PROPERTIES FAIL_REGULAR_EXPRESSION "${T_FAIL_REGULAR_EXPRESSION}")
  endif()
endfunction()

# --- C++ check programs ------------------------------------------------------------------------
# Support/tests: the OpenGL DrawSuite core and HostSupport's helper on a fake OpenGL table
if(TARGET drawsuite-opengl-test)
  _ofx_test(cpp-drawsuite-opengl-test LABELS cpp functional COMMAND drawsuite-opengl-test)
endif()
# the Support library: the functional tests and the regression tests (they print "FAILED regression:")
if(TARGET support-library-test)
  _ofx_test(cpp-support-library-test LABELS cpp functional regression COMMAND support-library-test)
endif()
# regression test of #385: every example plug-in binary (in the bundles of the build tree, found when
# the test runs) is really unloaded by dlclose(), and has no thread-local variables; then the
# ThreadScope binaries (Support/tests/regression/plugin-unload-test.sh). None may be left unchecked
# ("unload not checked:", e.g. an Objective-C dylib or a Swift image on macOS). Its negative
# control: a binary with a thread-local variable must be reported
# (https://github.com/NatronGitHub/openfx/issues/385).
if(TARGET plugin-unload-test)
  _ofx_test(cpp-plugin-unload-test LABELS cpp regression
    COMMAND "${OFX_BASH}" "${PROJECT_SOURCE_DIR}/Support/tests/regression/plugin-unload-test.sh"
      $<TARGET_FILE:plugin-unload-test> "${_ofx_plugins}"
      $<TARGET_FILE:thread-scope-test> $<TARGET_FILE:thread-scope-test-default>
    FAIL_REGULAR_EXPRESSION "unload not checked:")
  _ofx_test(cpp-plugin-unload-test-thread-local LABELS cpp regression
    COMMAND plugin-unload-test $<TARGET_FILE:thread-local-test>)
  # (PASS_REGULAR_EXPRESSION: the exit status, 1, is not checked)
  set_tests_properties(cpp-plugin-unload-test-thread-local PROPERTIES
    PASS_REGULAR_EXPRESSION "FAILED regression: [^\n]* has thread-local variables")
  # macOS: dyld unloads a bundle with Objective-C metadata (no Swift), which is checked (twice: it
  # loads again), and never unloads a dylib with it, which is not checked
  if(TARGET objc-bundle-test)
    _ofx_test(cpp-plugin-unload-test-objc-bundle LABELS cpp regression
      COMMAND plugin-unload-test $<TARGET_FILE:objc-bundle-test> $<TARGET_FILE:objc-bundle-test>
      FAIL_REGULAR_EXPRESSION "unload not checked:")
    _ofx_test(cpp-plugin-unload-test-objc-dylib LABELS cpp regression
      COMMAND plugin-unload-test $<TARGET_FILE:objc-dylib-test>
      FAIL_REGULAR_EXPRESSION "FAILED")
    set_tests_properties(cpp-plugin-unload-test-objc-dylib PROPERTIES
      PASS_REGULAR_EXPRESSION "unload not checked: Objective-C metadata and not an MH_BUNDLE")
  endif()
endif()
# DrawArgs::getDrawContext() and its OpenGL backend: macOS with an offscreen CGL context, Linux
# without a context (run-time loading of libGL); it writes ofxPluginLog.txt in the build tree
if(TARGET drawcontext-opengl-test)
  _ofx_test(cpp-drawcontext-opengl-test LABELS cpp functional opengl COMMAND drawcontext-opengl-test)
endif()

# regression test of #469, Windows: the example hosts, the HostSupport check programs and
# support-library-test (ofx_host_stack(), CMakeLists.txt) are linked with an 8 MB stack reserve, as Natron.exe
# (HostSupport/tests/regression/stackReserve.cmake reads it in each program's PE header)
get_property(_ofx_stack_targets GLOBAL PROPERTY OFX_HOST_STACK_TARGETS)
if(WIN32 AND _ofx_stack_targets)
  set(_ofx_stack_files "")
  foreach(t IN LISTS _ofx_stack_targets)
    list(APPEND _ofx_stack_files $<TARGET_FILE:${t}>)
  endforeach()
  _ofx_test(script-stack-reserve LABELS script regression
    COMMAND "${CMAKE_COMMAND}" -P "${PROJECT_SOURCE_DIR}/HostSupport/tests/regression/stackReserve.cmake"
      ${_ofx_stack_files})
endif()

# HostSupport/tests. They load the example plug-ins of the build tree.
if(BUILD_EXAMPLE_PLUGINS)
  # the param, progress, timeline, interact and draw suites reject NULL and descriptor handles, NULL
  # names and NULL return pointers; the functional checks and the regression checks (a failed one
  # prints "suiteHandleChecks: regression: ..."). Always with OFXH_REQUIRE=1: the Invert plug-in
  # is needed.
  if(TARGET suiteHandleChecks)
    _ofx_test(cpp-suiteHandleChecks LABELS cpp functional regression COMMAND suiteHandleChecks
      ENVIRONMENT "OFXH_REQUIRE=1" "OFX_PLUGIN_PATH=${_ofx_plugins_native}")
  endif()
  # HostSupport's own multi-thread suite (ImageEffect::setNumThreads(), #451): the suite's contract,
  # and Support/Plugins/MultiThread rendered with 1 and 4 threads (OFXH_REQUIRE=1: the plug-in is needed)
  if(TARGET multiThreadChecks)
    _ofx_test(cpp-multiThreadChecks LABELS cpp functional COMMAND multiThreadChecks
      ENVIRONMENT "OFXH_REQUIRE=1" "OFX_PLUGIN_PATH=${_ofx_plugins_native}")
  endif()
  # openfx::HostSupportOpenGL: Linux with EGL, macOS with CGL, Windows with WGL (CI runs it there on
  # Mesa, outside ctest: build.yml); and Linux with GLX under xvfb-run
  if(TARGET openglRenderChecks)
    _ofx_test(cpp-openglRenderChecks LABELS cpp functional opengl COMMAND openglRenderChecks
      ENVIRONMENT "OFX_PLUGIN_PATH=${_ofx_plugins_native}")
    if(OFX_XVFB_RUN)
      _ofx_test(cpp-openglRenderChecks-glx LABELS cpp functional opengl glx
        COMMAND "${OFX_XVFB_RUN}" -a $<TARGET_FILE:openglRenderChecks>
        ENVIRONMENT "OFXH_OPENGL_BACKENDS=glx" "OFX_PLUGIN_PATH=${_ofx_plugins_native}")
    endif()
  endif()
  # openfx::HostSupportOpenCL, with GPUGain's OpenCL kernels (OFX_SUPPORTS_OPENCLRENDER)
  if(TARGET openclRenderChecks AND OFX_SUPPORTS_OPENCLRENDER)
    _ofx_test(cpp-openclRenderChecks LABELS cpp functional opencl COMMAND openclRenderChecks
      ENVIRONMENT "OFX_PLUGIN_PATH=${_ofx_plugins_native}")
  endif()
  # openfx::HostSupportMetal, with GPUGain's Metal kernel. OBJC_DEBUG_MISSING_POOLS: an object
  # autoreleased on a thread without a pool, as a host's render thread may be, is a leak; the
  # component must leave none (build.yml prints their backtraces when this test fails)
  if(TARGET metalRenderChecks AND OFX_EXAMPLE_GPUGAIN_METAL)
    _ofx_test(cpp-metalRenderChecks LABELS cpp functional metal COMMAND metalRenderChecks
      ENVIRONMENT "OBJC_DEBUG_MISSING_POOLS=YES" "OFX_PLUGIN_PATH=${_ofx_plugins_native}"
      FAIL_REGULAR_EXPRESSION "autoreleased with no pool")
  endif()
  # openfx::HostSupportCUDA: on a fake CUDA driver (always), and on a real device if there is one
  # (OFXH_REQUIRE_CUDA=1 requires one)
  if(TARGET cudaRenderChecks)
    _ofx_test(cpp-cudaRenderChecks LABELS cpp functional cuda COMMAND cudaRenderChecks
      ENVIRONMENT "OFX_PLUGIN_PATH=${_ofx_plugins_native}")
  endif()
endif()

# --- shell scripts -----------------------------------------------------------------------------
# (hostDemo's and cacheDemo's own answers on the example plug-ins are pytest tests of the hostdemo suite,
# HostSupport/examples/tests/*/test_hostdemo_alone*.py, below)
if(TARGET hostDemo AND BUILD_EXAMPLE_PLUGINS AND WIN32 AND TARGET ofxh)
  # Windows (MSYS2's bash): ofxhost.hostdemo against hostDemo.exe; the outputs are in <build>/smoke
  _ofx_test(script-windows-hostdemo-smoke LABELS script functional
    COMMAND "${OFX_BASH}" "${PROJECT_SOURCE_DIR}/.github/scripts/windows-hostdemo-smoke.sh" "${CMAKE_BINARY_DIR}")
endif()

# --- pytest suites -----------------------------------------------------------------------------
# run from the source tree, with the Python of the ofxh module (which needs pytest and NumPy): the
# module of this tree (OFX_PYTHON_BINDINGS), or without it an installed one (OFX_TEST_OFXH_PYTHON,
# e.g. pip install ./HostSupport/python: extended.yml's ofxh-wheel jobs), tested against this tree's
# plug-ins and hostDemo; its GPU selections follow this tree's options, which must be the module's
# (the hostdemo suite checks that hostDemo's and the module's are: test_build_facts.py)
set(OFX_TEST_OFXH_PYTHON "" CACHE FILEPATH
  "Without OFX_PYTHON_BINDINGS: the absolute path of a Python that has the ofxh module installed, for the pytest tests")
if(OFX_TEST_OFXH_PYTHON)
  if(TARGET ofxh)
    message(WARNING "OFX_TEST_OFXH_PYTHON is ignored: OFX_PYTHON_BINDINGS is on, and the pytest tests use this tree's module")
  elseif(NOT IS_ABSOLUTE "${OFX_TEST_OFXH_PYTHON}" OR NOT EXISTS "${OFX_TEST_OFXH_PYTHON}")
    message(WARNING "OFX_TEST_OFXH_PYTHON=${OFX_TEST_OFXH_PYTHON}: not an absolute path to an existing file; "
      "the pytest tests registered with it will fail")
  endif()
endif()
# the hostdemo suite's tests of hostDemo and cacheDemo alone, which need neither the ofxh module nor
# ofxhost (py-hostdemo-alone, below: with the module's Python, or without the module any Python 3 with
# pytest and NumPy)
set(_ofx_hostdemo_alone HostSupport/examples/tests/functional/test_hostdemo_alone.py
  HostSupport/examples/tests/regression/test_hostdemo_alone_regressions.py)
if((TARGET ofxh OR OFX_TEST_OFXH_PYTHON) AND BUILD_EXAMPLE_PLUGINS)
  # _ofx_pytest(NAME LABELS ... ENVIRONMENT ... ARGS <pytest arguments> [XVFB])
  function(_ofx_pytest name)
    cmake_parse_arguments(T "XVFB" "" "LABELS;ENVIRONMENT;ARGS" ${ARGN})
    set(launcher "")
    if(T_XVFB)
      set(launcher "${OFX_XVFB_RUN}" -a)
    endif()
    _ofx_test(${name} LABELS python ${T_LABELS} ENVIRONMENT ${T_ENVIRONMENT}
      COMMAND ${launcher} "${OFX_PYTHON_EXECUTABLE}" -m pytest ${T_ARGS}
      WORKING_DIRECTORY "${PROJECT_SOURCE_DIR}")
  endfunction()
  # the hostdemo suite needs hostDemo; the ofxh suite compares a few tests with it (they skip without
  # it, or fail with OFXH_REQUIRE=1); ofxhost and plugins don't run it
  set(_hostdemo "")
  if(TARGET hostDemo)
    set(_hostdemo "OFX_TEST_HOSTDEMO=$<TARGET_FILE:hostDemo>")
  endif()
  if(TARGET ofxh)
    # the ofxh tests find the plug-ins from the module's build tree (hostDemo: its target's path, which
    # is in a configuration directory with multi-config generators)
    set(_ofxh_env "PYTHONPATH=$<TARGET_FILE_DIR:ofxh>" ${_hostdemo})
    set(_ofxhost_env "${_ofxh_env}" "OFX_TEST_PLUGIN_PATH=${_ofx_plugins_native}")
  else()
    # (an installed module has no build tree: this tree's plug-ins and hostDemo, for all the suites)
    set(OFX_PYTHON_EXECUTABLE "${OFX_TEST_OFXH_PYTHON}")
    set(_ofxhost_env "OFX_TEST_PLUGIN_PATH=${_ofx_plugins_native}")
    set(_ofxh_env ${_ofxhost_env} ${_hostdemo})
  endif()
  # the hostdemo suite runs hostDemo and python -m ofxhost.hostdemo (this tree's ofxhost, with the
  # ofxh module of PYTHONPATH) as subprocesses
  set(_hostdemo_env ${_ofxhost_env} ${_hostdemo})
  set(_cli HostSupport/examples/tests/functional/test_hostdemo_cli.py)
  foreach(dir functional regression)
    _ofx_pytest(py-ofxhost-${dir} LABELS ${dir} ENVIRONMENT ${_ofxhost_env}
      ARGS -m "${_ofx_cpu_marker}" HostSupport/examples/python/tests/${dir})
    _ofx_pytest(py-plugins-${dir} LABELS ${dir} ENVIRONMENT ${_ofxhost_env}
      ARGS -m "${_ofx_cpu_marker}" Support/Plugins/tests/${dir})
    _ofx_pytest(py-ofxh-${dir} LABELS ${dir} ENVIRONMENT ${_ofxh_env}
      ARGS -m "${_ofx_cpu_marker}" HostSupport/python/tests/${dir})
  endforeach()
  if(TARGET hostDemo)
    # hostDemo's tests are four ctest tests: test_hostdemo_cli.py (py-hostdemo-cli), the *_alone
    # files of both directories (py-hostdemo-alone: hostDemo and cacheDemo alone, which the Makefile
    # build also runs), and the other functional and regression tests. With OFX_TEST_CHILD_WRAPPER (a
    # debugger wrapper, local runs) the whole functional directory took about 890 s, at the 900 s
    # TIMEOUT, before the *_alone files; on a Mac, py-hostdemo-cli takes 396 s, py-hostdemo-functional
    # 469 s and py-hostdemo-alone 250 s with it (22 s without), and much longer on a loaded Mac
    # (py-hostdemo-cli: 848 s at a load average of about 40, past 1200 s at about 50), so run them alone
    # on a busy machine. (The TIMEOUT can't depend on the wrapper: it is set at configure time, and the
    # wrapper comes from ctest's environment.)
    _ofx_pytest(py-hostdemo-cli LABELS functional ENVIRONMENT ${_hostdemo_env}
      ARGS -m "${_ofx_cpu_marker}" ${_cli})
    _ofx_pytest(py-hostdemo-alone LABELS functional regression ENVIRONMENT ${_hostdemo_env}
      ARGS -m "${_ofx_cpu_marker}" ${_ofx_hostdemo_alone})
    set(_ignore "")
    foreach(f IN LISTS _cli _ofx_hostdemo_alone)
      list(APPEND _ignore --ignore=${f})
    endforeach()
    _ofx_pytest(py-hostdemo-functional LABELS functional ENVIRONMENT ${_hostdemo_env}
      ARGS -m "${_ofx_cpu_marker}" ${_ignore} HostSupport/examples/tests/functional)
    _ofx_pytest(py-hostdemo-regression LABELS regression ENVIRONMENT ${_hostdemo_env}
      ARGS -m "${_ofx_cpu_marker}" ${_ignore} HostSupport/examples/tests/regression)
  endif()
  # the tests marked with a GPU API, where the plug-ins are built with it: the ofxh module's renders,
  # ofxhost's (the sample host's GPU renders, test_graphhost_gpu.py, and --gpu-no-software,
  # test_beyond_hostdemo.py), and hostDemo --gpu=<api> against python -m ofxhost.hostdemo
  # (test_hostdemo_cli.py)
  set(_gpu_apis "")
  if(OFX_HOSTSUPPORT_OPENCL AND OFX_SUPPORTS_OPENCLRENDER)
    list(APPEND _gpu_apis opencl)
  endif()
  if(OFX_HOSTSUPPORT_METAL AND OFX_EXAMPLE_GPUGAIN_METAL)
    list(APPEND _gpu_apis metal)
  endif()
  if(OFX_HOSTSUPPORT_CUDA AND OFX_SUPPORTS_CUDARENDER)
    list(APPEND _gpu_apis cuda)
  endif()
  foreach(api ${_gpu_apis})
    _ofx_pytest(py-ofxhost-${api} LABELS functional ${api} ENVIRONMENT ${_ofxhost_env}
      ARGS -m ${api} HostSupport/examples/python/tests)
    _ofx_pytest(py-ofxh-${api} LABELS ${api} ENVIRONMENT ${_ofxh_env} ARGS -m ${api} HostSupport/python/tests)
    if(TARGET hostDemo)
      _ofx_pytest(py-hostdemo-cli-${api} LABELS functional ${api} ENVIRONMENT ${_hostdemo_env}
        ARGS -m ${api} ${_cli})
    endif()
  endforeach()
  # the OpenGL tests with GLX (Xvfb): ofxh's renderers of OFXH_OPENGL_BACKENDS, and hostDemo
  # --gpu-renderers (which lists GLX after EGL there)
  if(OFX_HOSTSUPPORT_OPENGL AND OFX_XVFB_RUN)
    _ofx_pytest(py-ofxh-opengl-glx XVFB LABELS functional opengl glx
      ENVIRONMENT "OFXH_OPENGL_BACKENDS=glx" ${_ofxh_env}
      ARGS -m "${_ofx_cpu_marker}" HostSupport/python/tests/functional/test_opengl.py)
    if(TARGET hostDemo)
      _ofx_pytest(py-hostdemo-cli-gpu-glx XVFB LABELS functional opengl glx ENVIRONMENT ${_hostdemo_env}
        ARGS -m "${_ofx_cpu_marker}" ${_cli} -k gpu)
    endif()
  endif()
endif()

# Without the ofxh module, py-hostdemo-alone only, with a Python 3 that has pytest and NumPy (found at
# configure time), so that a build without OFX_PYTHON_BINDINGS still tests hostDemo's and cacheDemo's
# own answers. Not on Windows (its CI jobs run only the cpp and script labels).
if(NOT (TARGET ofxh OR OFX_TEST_OFXH_PYTHON) AND TARGET hostDemo AND BUILD_EXAMPLE_PLUGINS AND NOT WIN32)
  find_package(Python3 3.10 COMPONENTS Interpreter QUIET)
  set(_ofx_alone_python "")
  if(Python3_Interpreter_FOUND)
    execute_process(COMMAND "${Python3_EXECUTABLE}" -c "import numpy, pytest"
      RESULT_VARIABLE _ofx_alone_status OUTPUT_QUIET ERROR_QUIET)
    if(_ofx_alone_status EQUAL 0)
      set(_ofx_alone_python "${Python3_EXECUTABLE}")
    endif()
  endif()
  if(_ofx_alone_python)
    _ofx_test(py-hostdemo-alone LABELS python functional regression
      ENVIRONMENT "OFX_TEST_HOSTDEMO=$<TARGET_FILE:hostDemo>" "OFX_TEST_PLUGIN_PATH=${_ofx_plugins_native}"
      COMMAND "${_ofx_alone_python}" -m pytest -m "${_ofx_cpu_marker}" ${_ofx_hostdemo_alone}
      WORKING_DIRECTORY "${PROJECT_SOURCE_DIR}")
  else()
    message(STATUS "py-hostdemo-alone (hostDemo's own tests) is not registered: no Python 3 with pytest and NumPy "
      "was found (Python3_EXECUTABLE selects one)")
  endif()
endif()
