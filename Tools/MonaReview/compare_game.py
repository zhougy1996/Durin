"""Check first-release timing and payload limits for one matched game workload."""

import argparse
import csv
from pathlib import Path
from statistics import median

from review import summarize


def compare(captures, start=180):
    """Consume direct/HUD pairs in recording order, reversing every second pair."""
    pairs = []
    issues = []
    captures = iter(captures)
    for pair, first in enumerate(captures, 1):
        second = next(captures, None)
        if second is None:
            raise ValueError(f"incomplete pair {pair}")
        if pair % 2 == 0:
            first, second = second, first
        baseline = summarize(first, "direct", start)
        candidate = summarize(second, "hud", start)
        if any(key[-2:] != ("1280", "720") for key in (*baseline, *candidate)):
            raise ValueError(f"pair {pair}: expected 1280 x 720")
        direct = next(iter(baseline.values()))["raw_interval"][1]
        metrics = {key[0]: value for key, value in candidate.items()}
        hud = metrics["frame"]["raw_interval"][1]
        overlay = metrics["overlay"]
        cpu = overlay["prepare+record"][1]
        draws = overlay["draws"][2]
        resident = overlay["resident"][2]
        pairs.append((direct, hud, hud - direct, cpu, draws, resident))
        for label, value, limit in (("frame p95 delta", hud - direct, max(0.2, direct * 0.1)),
                                    ("overlay p95", cpu, 0.75), ("draws", draws, 48),
                                    ("resident bytes", resident, 6 * 1024 * 1024)):
            if value > limit:
                issues.append(f"pair {pair} {label}")
    if len(pairs) < 3:
        raise ValueError("expected at least three complete pairs")
    references = [row[0] for row in pairs]
    spread = max(references) - min(references)
    if spread > max(0.2, median(references) * 0.1):
        issues.append("unstable direct p95")
    return pairs, spread, issues


def read_captures(paths):
    for path in paths:
        with path.open(newline="", encoding="utf-8") as stream:
            yield list(csv.DictReader(stream))


if __name__ == "__main__":
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("files", nargs="+", type=Path, help="direct1 hud1 hud2 direct2 direct3 hud3 ...")
    parser.add_argument("--start", type=int, default=180)
    args = parser.parse_args()
    if len(set(path.resolve() for path in args.files)) != len(args.files):
        parser.error("each run needs a distinct file")
    try:
        pairs, spread, issues = compare(read_captures(args.files), args.start)
    except (OSError, KeyError, TypeError, ValueError) as error:
        parser.error(str(error))
    print("pair direct_p95_ms hud_p95_ms delta_ms overlay_p95_ms peak_draws peak_resident_bytes")
    for index, row in enumerate(pairs, 1):
        print(index, *(round(x, 6) for x in row))
    print("direct p95 spread (ms)", round(spread, 6))
    print("Timing/payload exceptions:", ", ".join(issues) or "none")
