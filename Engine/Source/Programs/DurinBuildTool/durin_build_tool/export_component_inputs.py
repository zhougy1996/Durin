"""Select export binaries once for both the publisher recipe and Ninja dependencies."""
from pathlib import Path

from .cmake_records import read_records


def plan(platform: str, cmake: str, graph: Path) -> tuple[str, list[str]]:
    if platform not in {"Win64", "MacOS"}:
        raise ValueError(f"Unsupported export platform: {platform}")
    binaries = [cmake] if platform == "Win64" else []
    recipe = binaries.copy()
    for row in read_records(graph):
        kind, location, imported, binary, runtime_dlls = row.fields(5, tagged=False)
        # Some imported macOS libraries have a location but no declared library type.
        dylib = platform == "MacOS" and kind == "UNKNOWN_LIBRARY" and location.endswith(".dylib")
        if kind not in {"EXECUTABLE", "SHARED_LIBRARY", "MODULE_LIBRARY"} and not dylib:
            continue
        binaries.append(binary)
        recipe.append(binary)
        if platform == "Win64" and imported == "FALSE":
            # CMake expands the same list into dependency edges and one recipe path per line.
            binaries.append(runtime_dlls)
            recipe.append(f"$<JOIN:{runtime_dlls},\n>")
    return "\n".join(recipe) + "\n", binaries
