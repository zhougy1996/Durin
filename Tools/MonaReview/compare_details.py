"""Compare two operator-marked intervals in one live Mona Details capture."""

import argparse
import csv
from pathlib import Path

from review import summarize


def compare_details(rows, idle, drag):
    if abs(idle - drag) < 780:
        raise ValueError("idle and drag must have separate warmup and measurement frames")
    frames = [r for r in rows if r["kind"] == "frame"]
    result = {}
    baseline = None
    for action, start in (("idle", idle), ("drag", drag)):
        report = summarize(rows, "details", start)
        if len(report) != 3:
            raise ValueError("expected one viewport, one ImGui host and one Mona companion")
        if baseline is not None and report.keys() != baseline:
            raise ValueError("surface or geometry changed between intervals")
        baseline = report.keys()
        measured = frames[start:start + 600]
        metrics = {key[0]: values for key, values in report.items()}
        misses = sum(float(r["raw_interval"]) > 1000 / 60 for r in measured)
        result[action] = (measured[0]["frame"], measured[-1]["frame"],
                          *metrics["frame"]["raw_interval"], misses, metrics["native"]["reuse_fraction"])
    if int(result["drag"][0]) - int(result["idle"][0]) != drag - idle:
        raise ValueError("frame numbering changed between intervals")
    return result


if __name__ == "__main__":
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("file", type=Path)
    for action in ("idle", "drag"):
        parser.add_argument("--" + action, type=int, required=True,
                            help="zero-based first measured frame index after 180 warmup frames")
    args = parser.parse_args()
    try:
        with args.file.open(newline="", encoding="utf-8") as stream:
            report = compare_details(list(csv.DictReader(stream)), args.idle, args.drag)
    except (OSError, KeyError, TypeError, ValueError) as error:
        parser.error(str(error))
    print("action first_frame last_frame median_ms p95_ms max_ms frames_over_60hz_budget native_reuse_fraction")
    for action, values in report.items():
        print(action, *values)
