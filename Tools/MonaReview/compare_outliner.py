"""Compare paired Outliner CPU traces. This does not evaluate native presentation."""

import argparse
import csv
import sys
from pathlib import Path

from review import distribution


def compare_outliner(rows, *, legacy=False):
    scroll = ("scroll",) if legacy else ("scroll_first", "scroll_steady")
    actions = ("idle", *scroll, "filter", "expand", "range", "move")
    hosts = ("imgui", "mona")
    samples = iter(rows)
    report = []
    for pair in range(1, 4):
        timing = {}
        for host in reversed(hosts) if pair == 2 else hosts:
            for action in actions:
                values = []
                for index in range(600 if action == "idle" else 35):
                    row = next(samples, None)
                    if not row or (row["pair"], row["host"], row["action"], row["sample"]) != (
                        str(pair), host, action, str(index)
                    ):
                        raise ValueError(f"expected pair {pair} {host} {action} sample {index}")
                    values.append(float(row["cpu_us"]))
                timing[host, action] = distribution(values)
        for action in actions:
            for i, metric in enumerate(("median", "p95")):
                baseline, retained = (timing[host, action][i] for host in hosts)
                limit = baseline + max(0.10 * baseline, 100)
                report.append((pair, action, metric, baseline, retained, round(limit, 3), retained > limit))
            if action in scroll:
                # The CPU allowance applies only to median and p95.
                report.append((pair, action, "max", *(timing[host, action][2] for host in hosts), None, None))
    if next(samples, None) is not None:
        raise ValueError("extra samples after final pair")
    return report


if __name__ == "__main__":
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("--legacy", action="store_true", help="read older single-pass scroll captures")
    parser.add_argument("files", nargs="+", type=Path)
    args = parser.parse_args()
    output = csv.writer(sys.stdout, lineterminator="\n")
    output.writerow(("file", "pair", "action", "metric", "imgui_us", "mona_us", "limit_us", "over_limit"))
    for path in args.files:
        try:
            with path.open(newline="", encoding="utf-8") as stream:
                report = compare_outliner(csv.DictReader(stream), legacy=args.legacy)
        except (OSError, KeyError, TypeError, ValueError) as error:
            parser.error(f"{path}: {error}")
        output.writerows((path.name, *row) for row in report)
