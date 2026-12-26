"""Publish a verified private archive for one linked macOS runtime image."""

import argparse
import json
from pathlib import Path
import subprocess
import sys
import tempfile

sys.path.insert(0, str(Path(__file__).resolve().parents[3] / "Tools"))
from CrashTool.symbols import identities


def archive(image: Path, root: Path) -> None:
    slices = identities(image)
    root.mkdir(parents=True, exist_ok=True)
    with tempfile.TemporaryDirectory(dir=root) as temporary:
        directory = Path(temporary)
        bundle = directory / (image.name + ".dSYM")
        subprocess.run(["xcrun", "dsymutil", str(image), "-o", str(bundle)], check=True)
        if identities(bundle) != slices:
            raise ValueError(f"Symbol UUID mismatch: {image}")
        manifest = {"image": image.name, "slices": sorted(slices)}
        (directory / "Symbols.json").write_text(json.dumps(manifest, indent=2) + "\n", encoding="utf-8")
        destination = root / sorted(slices)[0][0]
        if destination.exists():
            if identities(destination / bundle.name) != slices:
                raise ValueError(f"Conflicting archive: {destination}")
            return
        directory.rename(destination)


if __name__ == "__main__":
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("image", type=Path)
    parser.add_argument("root", type=Path)
    args = parser.parse_args()
    archive(args.image, args.root)
