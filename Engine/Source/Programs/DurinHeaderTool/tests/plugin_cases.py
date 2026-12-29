"""Shared inputs from the native plugin resolver contract."""
import json
from pathlib import Path


ROOT = Path(__file__).resolve().parents[5]
DATA = ROOT / "Engine/Tests/Native/PluginResolutionTests/Data"
CASES = json.loads((DATA / "Cases.json").read_bytes())["Cases"]
DEPENDENCY_EDITOR = next(case["Files"] for case in CASES if case["Name"] == "DependencyEditor")


def write_case(root, files):
    for relative, text in files:
        path = root / relative
        path.parent.mkdir(parents=True, exist_ok=True)
        path.write_bytes(text.encode("utf-8"))
