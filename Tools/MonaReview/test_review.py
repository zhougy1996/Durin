import unittest

from review import summarize


def capture():
    for index in range(780):
        yield dict(frame=str(index), kind="frame", focused="1", surface="7", generation="2",
                   width="1280", height="720", raw_interval=index, build=1, scene=3, submit=1, sync=2)
        yield dict(frame=str(index), kind="overlay", surface="7", generation="2",
                   width="1280", height="720", prepare=1, record=2, copy=0.5,
                   uploaded=600, resident=2000, draws=3, reused=1)


class ReviewTests(unittest.TestCase):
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

    def test_editor_windows_stay_separate(self):
        rows = list(capture())
        for r in rows[1::2]:
            r["kind"] = "immediate"
        native = [dict(r, kind="native", surface="8") for r in rows[1::2]]
        self.assertEqual(len(summarize(rows + native, "details")), 3)
