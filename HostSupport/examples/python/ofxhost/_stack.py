"""ofxhost's command lines and workers run their work on a stack of at least 8 MB (internal).

HostSupport runs every action, and thread 0 of the multi-thread suite, on the thread that calls ofxh. Natron runs
them on threads with 8 MB of stack, and hostDemo's main thread has 8 MB (on Windows, by its link flags); python.exe's
main thread has less on Windows (about 2 MB in the python.org builds), which a plug-in that keeps large buffers on
the stack can overflow, and a thread of Python's default size may have less on Linux (with `ulimit -s unlimited`,
or musl). So ofxhost's entry points (python -m ofxhost, python -m ofxhost.hostdemo, the batch and isolate=True
workers) call their main function through call_with_host_stack(), which runs it on a new thread with 8 MB, but on
macOS: there it runs on the caller's thread, as Python's threads and the main thread have 16 MB. minimal.py does the
same with its own few lines, as it imports only ofxh and NumPy. ofxh called from a user's own Python runs on the
caller's thread.
"""

from __future__ import annotations

import os
import sys
import threading
import time
from collections.abc import Callable
from typing import TypeVar

__all__ = ["HOST_STACK_SIZE", "call_with_host_stack"]

# Natron's render threads, Natron.exe's and hostDemo's main thread; 0 (macOS): the caller's thread, with 16 MB
HOST_STACK_SIZE = 0 if sys.platform == "darwin" else 8 << 20

# how long call_with_host_stack() waits for the system thread to end after its Python part ended (_wait_for_exit())
_EXIT_WAIT = 5.0


def _wait_for_exit(thread: threading.Thread) -> None:
    """Wait until thread, whose Python part has ended, has also ended in the system.

    Before Python 3.13, Thread.join() returns before the system thread has run its thread-local destructors (CPython
    3.12, Lib/threading.py, Thread._wait_for_tstate_lock()), which may then overlap the process's exit (#595); since
    3.13 it joins the system thread. So on Linux before 3.13, this waits until the kernel has removed the thread's
    /proc/self/task entry, for at most _EXIT_WAIT seconds; elsewhere it returns at once.

    Args:
        thread: a started thread that is no longer alive.
    """
    if sys.version_info >= (3, 13) or not sys.platform.startswith("linux") or thread.native_id is None:
        return
    task = f"/proc/self/task/{thread.native_id}"
    deadline = time.monotonic() + _EXIT_WAIT
    while os.path.exists(task) and time.monotonic() < deadline:
        time.sleep(0.001)


_T = TypeVar("_T")


def call_with_host_stack(fn: Callable[..., _T], *args, **kwargs) -> _T:
    """fn(*args, **kwargs) on a new thread with a HOST_STACK_SIZE stack, or on this thread if it is 0.

    This thread waits for the new one to end, in the system too (_wait_for_exit()).

    Returns:
        What fn returns.

    Raises:
        What fn raises (SystemExit included), re-raised here.
    """
    if not HOST_STACK_SIZE:
        return fn(*args, **kwargs)
    result: dict = {}

    def target():
        try:
            result["value"] = fn(*args, **kwargs)
        except BaseException as e:  # (re-raised by the caller's thread)
            result["error"] = e

    old = threading.stack_size(HOST_STACK_SIZE)  # (process-wide: for the threads started until it's restored)
    try:
        thread = threading.Thread(target=target, name="ofxhost-host", daemon=True)
        thread.start()
    finally:
        threading.stack_size(old)
    # (a join with a timeout, so that Ctrl-C reaches this thread on Windows too: then the work thread is abandoned,
    # its finally blocks don't run, and the process usually exits with the usual status)
    while thread.is_alive():
        thread.join(0.2)
    _wait_for_exit(thread)
    if "error" in result:
        raise result["error"]
    return result["value"]
