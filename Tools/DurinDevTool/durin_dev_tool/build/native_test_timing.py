"""Collect per-process GoogleTest events for one DevTool report invocation."""

from __future__ import annotations

import json
import tempfile
from collections.abc import Iterator, Mapping
from contextlib import contextmanager
from pathlib import Path

from .output import BuildOutput


def _read_events(path: Path) -> tuple[list[dict], list[dict]]:
    cases = []
    suites = []
    with path.open(encoding="utf-8") as events:
        target = events.readline().strip()
        for line in events:
            if not line.endswith("\n"):  # A crash can truncate the last record.
                break
            kind, value, *samples = line.rstrip("\n").split("\t")
            if kind == "start":
                cases.append(dict(target=target, case=value, status="incomplete", phases={}))
                continue
            phases = {}
            for index in range(0, len(samples), 3):
                name, count, duration = samples[index:index + 3]
                phases[name] = dict(calls=int(count), us=int(duration))
            if kind == "suite":
                suites.append(dict(target=target, suite=value, phases=phases))
                continue
            if (kind not in {"passed", "failed", "skipped"} or not cases
                    or cases[-1]["status"] != "incomplete"):
                raise ValueError(f"Unexpected timing record in {path.name}")
            total = int(value)
            cases[-1].update(
                status=kind, us=total, phases=phases,
                other_us=total - sum(sample["us"] for sample in phases.values()),
            )
    return cases, suites


def _publish(directory: Path, report: Path, output: BuildOutput) -> None:
    cases = []
    suites = []
    totals = {}
    for path in sorted(directory.glob("*.tsv")):
        try:
            process_cases, process_suites = _read_events(path)
            cases.extend(process_cases)
            suites.extend(process_suites)
        except (OSError, ValueError) as error:
            output.warning(f"Could not read native test timings: {error}")
    for case in cases:
        if case["status"] == "incomplete":
            output.warning(f"Unfinished native test: {case['target']} {case['case']}")
    for record in (*cases, *suites):
        for phase, sample in record["phases"].items():
            aggregate = totals.setdefault(phase, dict(calls=0, us=0))
            aggregate["calls"] += sample["calls"]
            aggregate["us"] += sample["us"]

    destination = report.with_name(report.name + ".timings.json")
    cases.sort(key=lambda case: (-case.get("us", 0), case["target"], case["case"]))
    document = dict(schemaVersion=1, phases=totals, cases=cases, suites=suites)
    temporary = directory / "timings.json"
    temporary.write_text(json.dumps(document, indent=2) + "\n", encoding="utf-8")
    temporary.replace(destination)
    output.info(f"Native test timings (cases={len(cases)}): {destination}")
    for case in cases[:5]:
        if "us" in case:
            output.info(f"  {case['us'] / 1000:.3f} ms  {case['target']} {case['case']} [{case['status']}]")
    for name, sample in sorted(totals.items(), key=lambda item: -item[1]["us"]):
        output.info(f"  {name}: {sample['us'] / 1000:.3f} ms (calls={sample['calls']})")


@contextmanager
def native_test_report(
    report: Path | None, environment: Mapping[str, str], output: BuildOutput,
) -> Iterator[Mapping[str, str]]:
    if report is None:
        yield environment
        return
    with tempfile.TemporaryDirectory(dir=report.parent, prefix=".native-timing-") as directory:
        try:
            yield {**environment, "DURIN_TEST_TIMING_DIRECTORY": directory}
        finally:
            try:
                _publish(Path(directory), report, output)
            except OSError as error:
                output.warning(f"Could not write native test timings: {error}")
