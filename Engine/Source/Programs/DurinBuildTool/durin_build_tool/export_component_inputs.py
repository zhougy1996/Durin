"""Select export binaries once for both the publisher recipe and Ninja dependencies."""
from pathlib import Path


def plan(platform: str, cmake: str, graph: Path) -> tuple[str, list[str]]:
    if platform not in {"Win64", "MacOS"}:
        raise ValueError(f"Unsupported export platform: {platform}")
    binaries = [cmake] if platform == "Win64" else []
    recipe = binaries.copy()
    for row in graph.read_text(encoding="utf-8").splitlines():
        kind, location, imported, binary, runtime_dlls = row.split("\t")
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
