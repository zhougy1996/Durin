"""Format Make-style dependencies for CMake build commands."""
from collections.abc import Iterable
from pathlib import Path


def format_depfile(output: Path, dependencies: Iterable[Path] | Iterable[str]) -> str:
    """Sort the caller's paths before escaping. DHT supplies POSIX strings."""
    def escape(path: Path | str) -> str:
        value = path if isinstance(path, str) else path.as_posix()
        return value.replace("$", "$$").replace("#", "\\#").replace(" ", "\\ ")

    paths = " ".join(escape(path) for path in sorted(dependencies))
    return f"{escape(output)}: {paths}\n"


def write_depfile(depfile: Path, output: Path, dependencies: Iterable[Path]) -> None:
    depfile.write_text(format_depfile(output, dependencies), encoding="utf-8")
