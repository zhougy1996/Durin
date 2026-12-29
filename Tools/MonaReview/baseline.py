"""Summarize serial DURIN_MONA_BASELINE captures. Times are diagnostic, in us."""
import csv
import sys
from collections import defaultdict
from statistics import median


def summarize(source, output):
    groups = defaultdict(lambda: defaultdict(list))
    for row in csv.DictReader(source):
        groups[row["case"], row["mode"]][int(row["run"])].append(row)
    if not groups:
        raise ValueError("empty capture")
    output.writerow(["case", "mode", "metric", "median", "p95", "screen", "peak_cache_bytes"])
    for (case, mode), runs in sorted(groups.items()):
        if {m for c, m in groups if c == case} != {"full", "incremental"} or set(runs) != {0, 1, 2}:
            raise ValueError(f"incomplete capture for {case}")
        for rows in runs.values():
            if [int(row["sample"]) for row in rows] != list(range(40)):
                raise ValueError(f"missing or duplicate samples for {case}")
        peak = max(int(row["cache_bytes"]) for rows in runs.values() for row in rows)
        for metric in runs[0][0]:
            if metric.endswith("_us"):
                samples = [sorted(float(r[metric]) for r in rows) for rows in runs.values()]
                tails = [s[37] for s in samples]  # nearest rank, 40 samples
                screen = max(tails) + (max(tails) - min(tails))
                output.writerow([case, mode, metric, median(map(median, samples)),
                                 median(tails), round(screen, 3), peak])


if __name__ == "__main__":
    with open(sys.argv[1], newline="", encoding="utf-8") as capture:
        summarize(capture, csv.writer(sys.stdout, lineterminator="\n"))
