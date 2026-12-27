import unittest

from compare_details import compare_details
from compare_game import compare
from compare_invalidation import ORDER, compare_invalidation
from compare_outliner import compare_outliner
from review import summarize


def capture():
    for index in range(780):
        yield dict(frame=str(index), kind="frame", focused="1", surface="7", generation="2",
                   width="1280", height="720", raw_interval=index, build=1, scene=3, submit=1, sync=2)
        yield dict(frame=str(index), kind="overlay", surface="7", generation="2",
                   width="1280", height="720", prepare=1, record=2, copy=0.5,
                   uploaded=600, resident=2000, draws=3, reused=1)


class ReviewTests(unittest.TestCase):
    def test_invalidation_pairs_use_run_percentiles_and_reject_workload_drift(self):
        runs = []
        for mode, cost in zip(ORDER, (6, 3, 1, 8, 4, 2)):
            rows = list(capture())
            for row in rows[::2]:
                row.update(panel=1, details_ms=0.5)
            for row in rows[1::2]:
                row.update(kind="native", reused=int(mode == "incremental"), paint_items=7,
                           batches=3, glyph_bytes=0, artwork_bytes=0,
                           batch_ms=cost * (2 if int(row["frame"]) >= 740 else 1))
            runs.append(rows + [dict(row, frame=str(int(row["frame"]) + 780)) for row in rows[:20]])
        report = compare_invalidation(runs)
        self.assertEqual(report["full"]["batch_ms"], (6, 12))
        self.assertEqual(report["incremental"]["batch_ms"], (2, 4))
        with self.assertRaisesRegex(ValueError, "reuse"):
            compare_invalidation(runs[::-1])
        for field in ("width", "draws", "rhi_ms"):
            with self.subTest(field=field), self.assertRaises(ValueError):
                changed = runs[0].copy()
                changed[1] = dict(changed[1], **{field: 1})
                compare_invalidation([changed, *runs[1:]])

    def test_idle_requires_presented_commands_and_complete_splits(self):
        rows = list(capture())
        for r in rows[1::2]:
            r.update(kind="native", paint_items=6, batches=4, glyph_bytes=0, artwork_bytes=0, clip_runs=5, scissor_runs=3, clip_only=1,
                     texture_only=1, both=1, neither=0, receipt_changes=2, receipt_batches=1,
                     mask_pages=1, art_pages=1, texture_upload=0, scissor_sets=3, parameter_sets=4,
                     skipped=1, recorded_draws=3, rhi_ms=1.2, present_serial=int(r["frame"]) + 1)
        result = summarize(rows, "idle-mona")
        self.assertEqual(next(v["rhi_mean_ms"] for v in result.values() if "rhi_mean_ms" in v), 1.2)
        for field in ("paint_items", "present_serial", "recorded_draws", "both", "scissor_runs", "skipped", "rhi_ms"):
            with self.subTest(field=field), self.assertRaises(ValueError):
                summarize(rows[:-1] + [dict(rows[-1], **{field: 0})], "idle-mona")


    def test_surface_costs_keep_frame_and_surface_counters_separate(self):
        rows = list(capture())
        for row in rows:
            row.update(panel=0.25, details_ms=0.1, paint_items=12, batches=8, glyph_bytes=512,
                       artwork_bytes=64, batch_ms=0.02, compiled_instances=0, reused_ranges=8, cached_bytes=640)
        report = {key[0]: value for key, value in summarize(rows, "hud").items()}
        self.assertEqual(report["frame"]["panel"], (0.25, 0.25, 0.25))
        self.assertEqual(report["frame"]["details_ms"], (0.1, 0.1, 0.1))
        self.assertNotIn("batch_ms", report["frame"])
        self.assertNotIn("details_ms", report["overlay"])
        self.assertEqual(report["overlay"]["batch_ms"], (0.02, 0.02, 0.02))
        self.assertEqual(report["overlay"]["compiled_instances"], (0, 0, 0))
        self.assertEqual(report["overlay"]["reused_ranges"], (8, 8, 8))
        self.assertNotIn("batches", report["frame"])
        self.assertNotIn("panel", report["overlay"])
        self.assertEqual(report["overlay"]["artwork_bytes"], (64, 64, 64))
        rows[-1]["glyph_bytes"] = -1
        with self.assertRaisesRegex(ValueError, "negative counter"):
            summarize(rows, "hud")

    def test_details_pairs_match_surfaces_and_count_only_measured_stalls(self):
        rows = []
        for offset in (0, 780):
            for row in capture():
                index = int(row["frame"])
                row["frame"] = str(offset + index + 10)
                if row["kind"] == "frame":
                    row["raw_interval"] = 100 if index < 180 else 10
                    if offset and index >= 749:
                        row["raw_interval"] = 25
                else:
                    row["kind"] = "immediate"
                    rows.append(dict(row, kind="native", surface="8", reused=int(offset == 0)))
                rows.append(row)
        self.assertEqual(compare_details(rows, 180, 960), {
            "idle": ("190", "789", 10, 10, 10, 0, 1),
            "drag": ("970", "1569", 10, 25, 25, 31, 0),
        })
        with self.assertRaisesRegex(ValueError, "separate"):
            compare_details(rows, 180, 959)
        with self.assertRaisesRegex(ValueError, "numbering"):
            compare_details(rows[2340:] + rows[:2340], 180, 960)
        for row in rows:
            if row["kind"] == "native" and int(row["frame"]) >= 790:
                row["width"] = "400"
        with self.assertRaisesRegex(ValueError, "geometry"):
            compare_details(rows, 180, 960)

    def test_outliner_preserves_pairs_and_checks_both_cpu_allowances(self):
        rows = []
        for pair in ("1", "2", "3"):
            for host in (("mona", "imgui") if pair == "2" else ("imgui", "mona")):
                for action in ("idle", "scroll_first", "scroll_steady", "filter", "expand", "range", "move"):
                    for index in range(600 if action == "idle" else 35):
                        value = 2000 if action == "scroll_first" else 50
                        if host == "mona":
                            value += 200 if action == "scroll_first" else 100
                            if action == "scroll_first" and index == 15:
                                value += 1000
                            if pair == "2" and action == "move" and index < 2:
                                value += 1
                        rows.append(dict(pair=pair, host=host, action=action, sample=str(index), cpu_us=str(value)))
        report = compare_outliner(rows)
        self.assertEqual(len(report), 48)
        self.assertIn((1, "scroll_first", "max", 2000, 3200, None, None), report)
        self.assertIn((1, "scroll_steady", "max", 50, 150, None, None), report)
        self.assertEqual([row[:3] for row in report if row[-1]], [(2, "move", "p95")])
        single = [row for row in rows if row["action"] != "scroll_steady"]
        legacy = [dict(row, action="scroll") if row["action"] == "scroll_first" else row for row in single]
        self.assertEqual(len(compare_outliner(legacy, legacy=True)), 39)
        for broken in (single, legacy, rows[:-1], rows + rows[:1], rows[1:] + rows[:1], [dict(rows[0], cpu_us="nan"), *rows[1:]]):
            with self.assertRaises(ValueError):
                compare_outliner(broken)

    def test_game_pairs_apply_limits_and_preserve_unstable_references(self):
        hud = list(capture())
        for frame in hud[::2]:
            frame["raw_interval"] = 11
        for overlay in hud[1::2]:
            overlay.update(prepare=0.25, record=0.5, draws=48, resident=6 * 1024 * 1024)
        direct = [dict(frame, raw_interval=10) for frame in hud[::2]]
        runs = [direct, hud, hud, direct, direct, hud]
        self.assertEqual(compare(runs)[2], [])
        runs[3] = [dict(frame, raw_interval=12) for frame in direct]
        runs[-1] = [dict(row) for row in hud]
        for frame in runs[-1][::2]:
            frame["raw_interval"] = 11.1
        for overlay in runs[-1][1::2]:
            overlay["prepare"] = 0.26
        runs[-1][-1].update(draws=49, resident=6 * 1024 * 1024 + 1)
        self.assertEqual(compare(runs)[2], ["pair 3 frame p95 delta", "pair 3 overlay p95",
                                            "pair 3 draws", "pair 3 resident bytes", "unstable direct p95"])

    def test_game_pairs_reject_incomplete_wrong_order_and_wrong_size(self):
        hud = list(capture())
        direct = hud[::2]
        for runs in ([direct, hud] * 3, [direct, hud, hud, direct], [direct, hud, hud]):
            with self.assertRaises(ValueError):
                compare(runs)
        with self.assertRaisesRegex(ValueError, "1280"):
            compare([[dict(row, width="800") for row in direct], hud])

    def test_camera_pairs_require_matching_geometry_and_trace(self):
        rows = []
        for work in ("idle", "drag"):
            for run, host in enumerate(("immediate", "retained", "retained", "immediate", "immediate", "retained")):
                for i in range(780):
                    step = (i + 1) % 120 if work == "drag" else 0
                    rows.append(dict(workload=work, pair=str(run // 2 + 1), host=host, frame=i, height=38,
                                     x=min(step, 120 - step) / 10, preview_us=0, total_us=i, root_update_us=0))
        report = summarize(rows, "rows")
        self.assertEqual(report["drag", "3", "retained"]["total_us"], (479, 749, 779))
        for row in rows:
            row["refresh_us"] = row["frame"] if row["host"] == "retained" else ""
        self.assertEqual(summarize(rows, "rows")["idle", "1", "retained"]["refresh_us"], (479, 749, 779))
        with self.assertRaises(ValueError):
            summarize(rows[:-1] + [dict(rows[-1], root_update_us=1)], "rows")
        for field, value in (("x", 0), ("height", 39), ("frame", 778), ("preview_us", 800)):
            with self.assertRaises(ValueError):
                summarize(rows[:-1] + [dict(rows[-1], **{field: value})], "rows")

    def test_selects_steady_frames_and_excludes_nested_times(self):
        frame, hud = summarize(list(capture()), "hud").values()
        self.assertEqual(frame["raw_interval"], (479, 749, 779))
        self.assertEqual(hud["prepare+record"], (3, 3, 3))
        self.assertEqual(hud["scene_excluding_prepare"], (2, 2, 2))
        self.assertEqual(hud["reuse_fraction"], 1)

    def test_rejects_old_smoothed_timing(self):
        rows = list(capture())
        rows[0]["interval"] = rows[0].pop("raw_interval")
        with self.assertRaisesRegex(ValueError, "unsmoothed"):
            summarize(rows, "hud")

    def test_rejects_background_warmup_and_missing_focus(self):
        for value in ("0", None):
            rows = list(capture())
            rows[0]["focused"] = value
            with self.assertRaisesRegex(ValueError, "focus"):
                summarize(rows, "hud")

    def test_rejects_resize_replacement_and_invalid_timing(self):
        for field in ("width", "generation", "surface", "record"):
            rows = list(capture())
            rows[-1][field] = "nan"
            with self.assertRaises(ValueError):
                summarize(rows, "hud")

    def test_rejects_missing_or_duplicate_overlay_and_wrong_mode(self):
        rows = list(capture())
        for data, mode in ((rows[:-1], "hud"), (rows + rows[-1:], "hud"), (rows, "direct")):
            with self.assertRaises(ValueError):
                summarize(data, mode)

    def test_editor_accepts_only_native_windows(self):
        rows = list(capture())
        for r in rows[1::2]:
            r["kind"] = "native"
        other = [dict(r, surface="8") for r in rows[1::2]]
        self.assertEqual(len(summarize(rows + other, "editor")), 3)
        with self.assertRaises(ValueError):
            summarize(rows + [dict(r, kind="immediate") for r in other], "editor")

    def test_legacy_details_windows_stay_separate(self):
        rows = list(capture())
        for r in rows[1::2]:
            r["kind"] = "immediate"
        native = [dict(r, kind="native", surface="8") for r in rows[1::2]]
        self.assertEqual(len(summarize(rows + native, "details")), 3)
