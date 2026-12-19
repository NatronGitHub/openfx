"""The 8 MB stack of ofxhost's command lines and workers (ofxhost._stack).

HostSupport runs the actions on the thread that calls ofxh; Natron's render threads and hostDemo's main thread have
8 MB of stack, python.exe's main thread about 2 MB on Windows. Each entry point runs its work on a thread with
8 MB, but on macOS (Python's main thread has 16 MB there): its work function is replaced by a probe of the thread
it runs on, so no plug-in is needed. The caller waits for the thread to end in the system too (#595).
"""

import ctypes
import os
import sys
import threading

import pytest

from ofxhost import _batch, _stack, cli, hostdemo, minimal

MB8 = 8 << 20


def _stack_size() -> int:
    """The stack size of the calling thread, in bytes (its reserve on Windows)."""
    if sys.platform == "win32":
        low, high = ctypes.c_size_t(), ctypes.c_size_t()
        ctypes.windll.kernel32.GetCurrentThreadStackLimits(ctypes.byref(low), ctypes.byref(high))
        return high.value - low.value
    libc = ctypes.CDLL(None)
    libc.pthread_self.restype = ctypes.c_void_p
    if sys.platform == "darwin":
        libc.pthread_get_stacksize_np.restype = ctypes.c_size_t
        libc.pthread_get_stacksize_np.argtypes = [ctypes.c_void_p]
        return libc.pthread_get_stacksize_np(libc.pthread_self())
    attr = ctypes.create_string_buffer(256)  # (a pthread_attr_t: 56 or 64 bytes on Linux)
    size = ctypes.c_size_t()
    assert libc.pthread_getattr_np(ctypes.c_void_p(libc.pthread_self()), attr) == 0
    try:
        assert libc.pthread_attr_getstacksize(attr, ctypes.byref(size)) == 0
    finally:
        libc.pthread_attr_destroy(attr)
    return size.value


def _run(monkeypatch, entry, work, size):
    """The entry point's main function, with `work` for its work function and `size` for the thread's stack."""
    monkeypatch.setattr(_stack, "HOST_STACK_SIZE", size)
    monkeypatch.setattr(minimal, "STACK_SIZE", size)
    if entry == "hostdemo":
        monkeypatch.setattr(hostdemo, "run", work)
        return hostdemo.main(["-h"])
    if entry == "worker":
        monkeypatch.setattr(_batch, "_worker_loop", work)
        return _batch.worker_main()
    if entry == "cli":
        monkeypatch.setattr(cli, "_main", work)
        return cli.main([])
    monkeypatch.setattr(minimal, "_main", work)
    return minimal.main([])


ENTRIES = ["hostdemo", "worker", "cli", "minimal"]


@pytest.mark.parametrize("entry", ENTRIES)
def test_entry_point_stack(monkeypatch, entry):
    """python -m ofxhost.hostdemo, the batch and isolate=True workers, python -m ofxhost and ofxhost-minimal run
    their work on a thread other than the main thread, with at least 8 MB of stack (#469), as they do but on macOS
    (forced here on every platform); the work's return value is the exit status."""
    seen = []

    def probe(*args):
        seen.append((threading.current_thread() is threading.main_thread(), _stack_size()))
        return 7

    assert _run(monkeypatch, entry, probe, MB8) == 7
    assert len(seen) == 1
    on_main, size = seen[0]
    assert not on_main
    assert size >= MB8, f"{entry}: a stack of {size} bytes"


@pytest.mark.parametrize("entry", ENTRIES)
def test_entry_point_direct(monkeypatch, entry):
    """With a size of 0 (macOS, where Python's main thread has 16 MB), the work runs on the caller's thread."""
    seen = []

    def probe(*args):
        seen.append(threading.current_thread() is threading.main_thread())
        return 7

    assert _run(monkeypatch, entry, probe, 0) == 7
    assert seen == [True]


@pytest.mark.parametrize("entry", ["cli", "minimal"])
def test_error_reaches_the_caller(monkeypatch, entry):
    """An exception of the work on its thread (SystemExit too, e.g. a usage error, with its code) is raised again in
    the caller's thread."""
    def fail(*args):
        raise SystemExit(2)

    with pytest.raises(SystemExit) as e:
        _run(monkeypatch, entry, fail, MB8)
    assert e.value.code == 2


@pytest.mark.skipif(not sys.platform.startswith("linux"), reason="the system thread's end is seen in /proc (Linux)")
@pytest.mark.skipif(sys.version_info >= (3, 13), reason="Thread.join() joins the system thread: no wait to test")
def test_waits_for_the_system_thread(monkeypatch):
    """call_with_host_stack() returns once its thread has ended in the system, after the thread-local destructors of
    C libraries (e.g. a GL driver's), not when its Python part ends (Thread.join() before Python 3.13): else they may
    run during the process's exit (#595). The work registers a destructor that sleeps 0.3 s: libc's usleep(), called
    with the key's value as its argument, which relies on the LP64 calling conventions of x86-64 and AArch64 Linux
    (the pointer's register holds the useconds_t)."""
    libc = ctypes.CDLL(None, use_errno=True)
    key = ctypes.c_uint()
    usleep = ctypes.cast(libc.usleep, ctypes.c_void_p)
    assert libc.pthread_key_create(ctypes.byref(key), usleep) == 0
    seen = []

    def work():
        assert libc.pthread_setspecific(key, ctypes.c_void_p(300000)) == 0
        seen.append(threading.get_native_id())
        return 7

    monkeypatch.setattr(_stack, "HOST_STACK_SIZE", MB8)
    try:
        assert _stack.call_with_host_stack(work) == 7
        assert len(seen) == 1
        assert not os.path.exists(f"/proc/self/task/{seen[0]}"), "returned before the thread's destructors ran"
    finally:
        libc.pthread_key_delete(key)
