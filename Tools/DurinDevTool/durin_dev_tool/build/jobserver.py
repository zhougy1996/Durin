"""Windows GNU jobserver for independent Ninja builds in one login session."""

from __future__ import annotations

import ctypes
import time
from contextlib import contextmanager
from ctypes import wintypes
from typing import Callable, Iterator, Mapping, NamedTuple

from .errors import BuildToolError, BuildToolInterruptedError

# Use the default Windows session namespace. No checkout path or shell escaping.
_NAME = "Durin.Ninja.Jobserver.v1"
_SEMAPHORE_QUERY_STATE = 0x1
_ERROR_FILE_NOT_FOUND = 2
_WAIT_TIMEOUT = 258
_WAIT_LIMIT = 600
_HINT_AFTER = 60
SLOT_HINT = (
    "Forced termination can leave shared Ninja slots unavailable. "
    "If builds stall after an interruption, pause new builds across worktrees, "
    "cancel queued builds and let active builds finish. The next build recreates the pool."
)


def _kernel32():
    kernel = ctypes.WinDLL("kernel32", use_last_error=True)
    kernel.CreateSemaphoreW.argtypes = [ctypes.c_void_p, wintypes.LONG, wintypes.LONG, wintypes.LPCWSTR]
    kernel.CreateSemaphoreW.restype = wintypes.HANDLE
    kernel.WaitForSingleObject.argtypes = [wintypes.HANDLE, wintypes.DWORD]
    kernel.WaitForSingleObject.restype = wintypes.DWORD
    kernel.ReleaseSemaphore.argtypes = [wintypes.HANDLE, wintypes.LONG, ctypes.c_void_p]
    kernel.ReleaseSemaphore.restype = wintypes.BOOL
    kernel.CloseHandle.argtypes = [wintypes.HANDLE]
    kernel.CloseHandle.restype = wintypes.BOOL
    return kernel


class SlotUsage(NamedTuple):
    available: int
    capacity: int


def slot_usage(default_capacity: int) -> SlotUsage | None:
    """Observe the existing pool without creating it or borrowing a slot."""
    kernel = _kernel32()
    kernel.OpenSemaphoreW.argtypes = [wintypes.DWORD, wintypes.BOOL, wintypes.LPCWSTR]
    kernel.OpenSemaphoreW.restype = wintypes.HANDLE
    handle = kernel.OpenSemaphoreW(_SEMAPHORE_QUERY_STATE, False, _NAME)
    if not handle:
        if ctypes.get_last_error() == _ERROR_FILE_NOT_FOUND:
            return SlotUsage(default_capacity, default_capacity)
        return None
    try:
        # NtQuerySemaphore, SemaphoreBasicInformation (0): CurrentCount, MaximumCount.
        query = ctypes.WinDLL("ntdll").NtQuerySemaphore
        query.argtypes = [wintypes.HANDLE, ctypes.c_int, ctypes.c_void_p, wintypes.ULONG, ctypes.c_void_p]
        query.restype = wintypes.LONG
        counts = (wintypes.LONG * 2)()
        if query(handle, 0, counts, ctypes.sizeof(counts), None) != 0:
            return None
        return SlotUsage(*counts)
    except (AttributeError, OSError):
        return None
    finally:
        kernel.CloseHandle(handle)


def _acquire(kernel, handle: int, info: Callable[[str], None]) -> None:
    start = time.monotonic()
    report_at = start + 1
    hint_sent = False
    try:
        while True:
            result = kernel.WaitForSingleObject(handle, 250)
            if result == 0:
                return
            if result != _WAIT_TIMEOUT:
                raise BuildToolError(f"Cannot wait for the Ninja jobserver: {ctypes.WinError(ctypes.get_last_error())}")
            now = time.monotonic()
            if now - start >= _WAIT_LIMIT:
                raise BuildToolError(
                    "Timed out waiting for a shared Ninja build slot.",
                    recovery=SLOT_HINT,
                )
            if not hint_sent and now - start >= _HINT_AFTER:
                info("Other builds may still be using all slots. " + SLOT_HINT)
                hint_sent = True
            if now >= report_at:
                info(f"Waiting for a shared Ninja build slot ({now - start:.0f}s elapsed).")
                report_at = now + 30
    except KeyboardInterrupt as exc:
        raise BuildToolError("Cancelled while waiting for a shared Ninja build slot.") from exc


@contextmanager
def shared_environment(
    environment: Mapping[str, str], capacity: int, info: Callable[[str], None]
) -> Iterator[dict[str, str]]:
    kernel = _kernel32()
    handle = kernel.CreateSemaphoreW(None, capacity, capacity, _NAME)
    if not handle:
        raise BuildToolError(f"Cannot open the Ninja jobserver: {ctypes.WinError(ctypes.get_last_error())}")
    try:
        # Ninja starts one command without touching the semaphore. Reserve that
        # implicit slot for the whole invocation, just as a parent Make would.
        _acquire(kernel, handle, info)
        try:
            child = {k: v for k, v in environment.items()
                     if k.upper() not in {"MAKEFLAGS", "CMAKE_BUILD_PARALLEL_LEVEL"}}
            child["MAKEFLAGS"] = f"--jobserver-auth={_NAME}"
            yield child
        except BuildToolInterruptedError as exc:
            exc.recovery = f"{exc.recovery} {SLOT_HINT}".strip()
            raise
        finally:
            if not kernel.ReleaseSemaphore(handle, 1, None):
                raise BuildToolError(f"Cannot return the Ninja build slot: {ctypes.WinError(ctypes.get_last_error())}")
    finally:
        kernel.CloseHandle(handle)
