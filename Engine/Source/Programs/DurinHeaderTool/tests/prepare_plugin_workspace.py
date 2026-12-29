"""Run DHT against the current test workspace and report descriptor reads."""
from collections import Counter
import json
from pathlib import Path
import sys

sys.path.insert(0, str(Path(__file__).resolve().parents[1]))
from durin_header_tool import config
from durin_header_tool.cli.main import main


def count_reads(event, args):
    if event != "open":
        return
    path, mode, _ = args
    if isinstance(path, str) and path.endswith((".dproject", ".dmodule", ".dplugin")) and mode == "r":
        reads[str(Path(path).resolve().relative_to(root))] += 1


if __name__ == "__main__":
    root = Path.cwd()
    config.environment.DURIN_ENGINE_PROJECT_DIR = root / "Engine"
    reads = Counter()
    sys.addaudithook(count_reads)
    main()
    print(json.dumps(reads))
