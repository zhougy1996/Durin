"""Validate and summarize a foreground Mona review interval without launching a host."""

import argparse
import csv
import math
from statistics import mean, median
from collections import defaultdict
from pathlib import Path


def distribution(values):
    ordered = sorted(values)
    if not all(math.isfinite(x) and x >= 0 for x in ordered):
        raise ValueError("invalid or negative counter")
    return tuple(ordered[math.ceil(q * len(ordered)) - 1] for q in (0.5, 0.95, 1))


def summarize_camera_rows(rows):
    """Check the entire synthetic trace, including setup samples, before slicing."""
    if len(rows) != 12 * 780:
        raise ValueError("expected six complete camera row pairs")
    height = float(rows[0]["height"])
    has_refresh = "refresh_us" in rows[0]
    if not 0 < height <= 60:
        raise ValueError("camera rows outside the fixture")
    result = {}
    for workload in ("idle", "drag"):
        for pair in ("1", "2", "3"):
            hosts = ("immediate", "retained")
            for host in reversed(hosts) if pair == "2" else hosts:
                offset = len(result) * 780
                run = rows[offset:offset + 780]
                key = workload, pair, host
                for i, row in enumerate(run):
                    step = (i + 1) % 120 if workload == "drag" else 0
                    if ((row["workload"], row["pair"], row["host"]) != key
                            or int(row["frame"]) != i or float(row["height"]) != height
                            or float(row["x"]) != min(step, 120 - step) / 10):
                        raise ValueError("camera row order, geometry or gesture mismatch")
                    preview = float(row["preview_us"])
                    update = float(row["root_update_us"]) if host == "retained" else 0
                    total = float(row["total_us"])
                    refresh = float(row["refresh_us"]) if has_refresh and host == "retained" else 0
                    if not (math.isfinite(total) and 0 <= preview <= total and 0 <= refresh
                            and 0 <= update <= total - preview - refresh + 1e-6):
                        raise ValueError("invalid nested camera row timings")
                fields = ["total_us", "preview_us"]
                if host == "retained":
                    fields.append("root_update_us")
                    if has_refresh:
                        fields.append("refresh_us")
                result[key] = {k: distribution(float(r[k]) for r in run[180:]) for k in fields}
    return result


def pass_metrics(rows, native):
    fields = ("scissor_sets", "parameter_sets", "skipped", "recorded_draws", "rhi_ms")
    splits = ("clip_only", "texture_only", "both", "neither")
    if native:
        fields += splits + ("clip_runs", "scissor_runs", "receipt_changes", "receipt_batches",
                            "mask_pages", "art_pages", "texture_upload")
    metrics = {key: distribution(float(row[key]) for row in rows) for key in fields}
    previous = 0
    for row in sorted(rows, key=lambda r: int(r["frame"])):
        serial = int(row["present_serial"])
        if serial <= previous or (previous and serial != previous + 1):
            raise ValueError("failed or discontinuous presentation")
        previous = serial
        if float(row["rhi_ms"]) <= 0 or int(row["draws"]) != int(row["recorded_draws"]):
            raise ValueError("missing replay or draw count mismatch")
        batches = int(row["batches"])
        if batches != int(row["draws"]) + int(row["skipped"]):
            raise ValueError("inconsistent skipped draw count")
        if native:
            if sum(int(row[k]) for k in splits) != max(0, batches - 1):
                raise ValueError("inconsistent batch boundaries")
            if int(row["scissor_runs"]) != int(batches > 0) + int(row["clip_only"]) + int(row["both"]):
                raise ValueError("inconsistent effective scissors")
    metrics["rhi_mean_ms"] = mean(float(row["rhi_ms"]) for row in rows)
    return metrics


def summarize(rows, mode, start=180):
    if mode == "rows":
        if start != 180:
            raise ValueError("camera review uses a fixed 180-frame warmup")
        return summarize_camera_rows(rows)
    frames = [r for r in rows if r["kind"] == "frame"]
    if len(rows) >= 65536 or start < 180 or len(frames) < start + 600:
        raise ValueError("truncated capture or insufficient warmup and measurement frames")
    warm = frames[start - 180:start + 600]
    if any(r.get("focused") != "1" for r in warm):
        raise ValueError("background frame or missing focus evidence")
    if any("raw_interval" not in r for r in warm):
        raise ValueError("unsmoothed frame timing required")
    ids = [int(r["frame"]) for r in warm]
    if ids != list(range(ids[0], ids[0] + len(ids))):
        raise ValueError("frame gap or duplicate")
    selected = {r["frame"]: r for r in warm[180:]}
    groups = defaultdict(list)
    identity = ("surface", "generation", "width", "height")
    for row in rows:
        frame = selected.get(row["frame"])
        if frame is None:
            continue
        key = tuple(row[k] for k in identity)
        if row["kind"] == "overlay" and key != tuple(frame[k] for k in identity):
            raise ValueError("overlay does not match the scene target")
        groups[(row["kind"], *key)].append(row)
    kinds = {key[0] for key in groups}
    expected = {"direct": {"frame"}, "hud": {"frame", "overlay"},
                "idle-mona": {"frame", "native"}, "idle-imgui": {"frame", "immediate"},
                "editor": {"frame", "immediate"}, "details": {"frame", "immediate", "native"}}
    if kinds != expected[mode]:
        raise ValueError(f"unexpected surface types {sorted(kinds)}")
    if mode == "hud" and len(groups) != 2:
        raise ValueError("expected one overlay")
    idle = mode.startswith("idle-")
    if idle and len(groups) != 2:
        raise ValueError("idle comparison requires one stable scene and one surface")
    result = {}
    for key, group in groups.items():
        kind = key[0]
        if len(group) != 600 or {r["frame"] for r in group} != selected.keys():
            raise ValueError(f"missing or duplicate samples or geometry change for {key}")
        fields = ("raw_interval", "build", "scene", "submit", "sync") if kind == "frame" else (
            "copy", "record", "uploaded", "resident", "draws")
        # Older pilot captures predate panel timing and resource breakdowns.
        if kind == "frame":
            fields += tuple(k for k in ("panel", "details_ms") if k in group[0])
        if kind in ("native", "overlay") and "paint_items" in group[0]:
            fields += ("paint_items", "batches", "glyph_bytes", "artwork_bytes")
            fields += tuple(k for k in ("batch_ms", "compiled_instances", "reused_ranges", "cached_bytes")
                            if k in group[0] and group[0][k] != "")
        metrics = {k: distribution(float(r[k]) for r in group) for k in fields}
        if kind in ("native", "overlay"):
            metrics["prepare"] = distribution(float(r["prepare"]) for r in group)
            metrics["prepare+record"] = distribution(float(r["prepare"]) + float(r["record"]) for r in group)
            metrics["reuse_fraction"] = sum(int(r["reused"]) for r in group) / len(group)
        if kind == "overlay":
            metrics["scene_excluding_prepare"] = distribution(
                float(selected[r["frame"]]["scene"]) - float(r["prepare"]) for r in group)
        if idle and kind == "frame":
            intervals = [float(r["raw_interval"]) for r in group]
            if min(intervals) <= 0:
                raise ValueError("missing interval")
            metrics["raw_interval"] = (median(intervals), *metrics["raw_interval"][1:])
            metrics["fps"] = 1000 / mean(intervals)
        elif idle:
            if kind == "native" and len({r["paint_items"] for r in group}) != 1:
                raise ValueError("paint item count changed during idle capture")
            if "rhi_ms" in group[0]:
                metrics.update(pass_metrics(group, kind == "native"))
        result[key] = metrics
    return result


if __name__ == "__main__":
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("mode", choices=("direct", "hud", "editor", "details", "rows", "idle-mona", "idle-imgui"))
    parser.add_argument("files", nargs="+", type=Path)
    parser.add_argument("--start", type=int, default=180, help="first measured ready frame index (zero-based)")
    args = parser.parse_args()
    for path in args.files:
        try:
            with path.open(newline="", encoding="utf-8") as stream:
                report = summarize(list(csv.DictReader(stream)), args.mode, args.start)
        except (OSError, KeyError, TypeError, ValueError) as error:
            parser.error(f"{path}: {error}")
        print(path, "(median / p95 / max)")
        for target, counters in report.items():
            print(*target)
            for name, value in counters.items():
                print(" ", name, value)
