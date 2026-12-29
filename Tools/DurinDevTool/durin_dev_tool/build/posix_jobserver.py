"""Per-user FIFO shared by independent macOS and Linux Ninja clients."""

import array
import fcntl
import os
import stat
import termios
import time
from contextlib import ExitStack, contextmanager
from pathlib import Path
from typing import Callable, Iterator

from .errors import BuildToolError

# A stable path without whitespace, independent of checkout and shell TMPDIR.
_ROOT = Path(f"/tmp/durin-ninja-{os.getuid()}-v1")


@contextmanager
def _guard() -> Iterator[None]:
    metadata = _ROOT.lstat()
    if not stat.S_ISDIR(metadata.st_mode) or metadata.st_uid != os.getuid() or metadata.st_mode & 0o077:
        raise PermissionError(f"Expected a private jobserver directory at {_ROOT}")
    directory = os.open(_ROOT, os.O_RDONLY | os.O_DIRECTORY | os.O_NOFOLLOW)
    try:
        fcntl.flock(directory, fcntl.LOCK_EX)
        yield
    finally:
        os.close(directory)


def _idle(fd: int) -> bool:
    try:
        fcntl.flock(fd, fcntl.LOCK_EX | fcntl.LOCK_NB)
        return True
    except BlockingIOError:
        return False


def usage(default_capacity: int) -> tuple[int, int] | None:
    try:
        with _guard(), (_ROOT / "capacity").open("rb") as pool:
            if _idle(pool.fileno()):
                return default_capacity, default_capacity
            capacity = int(pool.read())
            # Darwin reports zero for FIONREAD on a read/write FIFO descriptor.
            fd = os.open(_ROOT / "jobs", os.O_RDONLY | os.O_NONBLOCK)
            try:
                count = array.array("i", [0])
                fcntl.ioctl(fd, termios.FIONREAD, count)
                return count[0], capacity
            finally:
                os.close(fd)
    except FileNotFoundError:
        return default_capacity, default_capacity
    except (OSError, ValueError):
        return None


def _join(resources: ExitStack, capacity: int) -> int:
    _ROOT.mkdir(mode=0o700, exist_ok=True)
    path = _ROOT / "jobs"
    # Serialize admission and departure, never the build or its slot wait.
    # Shared locks disappear on process exit, even after a forced termination.
    with _guard():
        pool = resources.enter_context((_ROOT / "capacity").open("a+b"))
        first = _idle(pool.fileno())
        if first:
            path.unlink(missing_ok=True)
            os.mkfifo(path, 0o600)
            pool.truncate(0)
            pool.write(str(capacity).encode())
            pool.flush()
        fcntl.flock(pool, fcntl.LOCK_SH)
        fd = os.open(path, os.O_RDWR | os.O_NONBLOCK)
        resources.callback(os.close, fd)
        if first:
            os.write(fd, b"+" * capacity)
        return fd


def _try_acquire(fd: int) -> bool:
    try:
        return bool(os.read(fd, 1))
    except BlockingIOError:
        time.sleep(0.25)
        return False
    except OSError as exc:
        raise BuildToolError(f"Cannot wait for the Ninja jobserver: {exc}") from exc


@contextmanager
def slot(capacity: int, acquire: Callable[[Callable[[], bool]], None]) -> Iterator[str]:
    with ExitStack() as resources:
        try:
            fd = _join(resources, capacity)
        except OSError as exc:
            raise BuildToolError(f"Cannot open Ninja jobserver at {_ROOT}: {exc}") from exc
        try:
            acquire(lambda: _try_acquire(fd))
            resources.callback(os.write, fd, b"+")
            yield f"fifo:{_ROOT / 'jobs'}"
        finally:
            try:
                with _guard():
                    resources.close()
            except OSError as exc:
                raise BuildToolError(f"Cannot leave the Ninja jobserver: {exc}") from exc
