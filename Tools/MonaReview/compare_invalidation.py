"""Compare three alternating pairs for one operator-verified idle selection."""

import argparse
import csv
from pathlib import Path
from statistics import median

from review import summarize


ORDER = ("full", "incremental", "incremental", "full", "full", "incremental")


def compare_invalidation(captures):
    runs = {"full": [], "incremental": []}
    baseline = None
    for mode, rows in zip(ORDER, captures, strict=True):
        frames = [r for r in rows if r["kind"] == "frame"]
        start = len(frames) - 610
        report = summarize(rows, "idle-mona", start)
        metrics = {key[0]: values for key, values in report.items()}
        surface = metrics["native"]
        if (surface["reuse_fraction"] > 0) != (mode == "incremental"):
            raise ValueError(f"unexpected paint reuse for {mode}")
        interval = {r["frame"] for r in frames[start - 180:start + 600]}
        native = [r for r in rows if r["kind"] == "native" and r["frame"] in interval]
        if any("rhi_ms" in r for r in native):
            raise ValueError("keep instrumented captures separate")
        if len(native) != 780 or {r["frame"] for r in native} != interval:
            raise ValueError("missing or duplicate warmup surfaces")
        for kind, group in (("frame", frames[start - 180:start + 600]), ("native", native)):
            if len({(r["surface"], r["generation"], r["width"], r["height"]) for r in group}) != 1:
                raise ValueError(f"{kind} geometry changed during warmup")
        workload = {(frames[start]["width"], frames[start]["height"], r["width"], r["height"],
                     r["paint_items"], r["batches"], r["draws"]) for r in native}
        if len(workload) != 1 or (baseline is not None and baseline != workload):
            raise ValueError("geometry or workload changed")
        baseline = workload
        runs[mode].append({**metrics["frame"], **surface})
    fields = ("details_ms", "panel", "batch_ms", "prepare", "record", "raw_interval", "draws")
    return {mode: {key: tuple(median(run[key][i] for run in group) for i in (0, 1))
                   for key in fields} for mode, group in runs.items()}


def read_capture(path):
    with path.open(newline="", encoding="utf-8") as stream:
        return list(csv.DictReader(stream))


if __name__ == "__main__":
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("files", nargs=6, type=Path, help="chronological order: " + ", ".join(ORDER))
    args = parser.parse_args()
    if len({path.resolve() for path in args.files}) != 6:
        parser.error("six independent runs required")
    try:
        result = compare_invalidation(map(read_capture, args.files))
    except (OSError, KeyError, TypeError, ValueError) as error:
        parser.error(str(error))
    print("mode metric median p95")
    for mode, metrics in result.items():
        for key, values in metrics.items():
            print(mode, key, *values)
