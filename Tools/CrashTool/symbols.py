"""Read Mach-O slice identities for both archiving and offline analysis."""
from __future__ import annotations

from pathlib import Path
import re
import subprocess
from uuid import UUID


def identities(image: Path) -> set[tuple[str, str]]:
    result = subprocess.run(["xcrun", "dwarfdump", "--uuid", str(image)], check=True,
                            capture_output=True, text=True, timeout=30)
    slices = {(str(UUID(key)), arch) for key, arch in
              re.findall(r"^UUID: (\S+) \((\w+)\)", result.stdout, re.MULTILINE)}
    if not slices:
        raise ValueError(f"Missing Mach-O UUID: {image}")
    return slices
