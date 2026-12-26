"""Offline regression checks. No connection to the controller or the user's logs."""
import csv
import io
import unittest
from collections import Counter
from contextlib import redirect_stdout
from pathlib import Path
from tempfile import TemporaryDirectory

import review


def output(fn, *args, **kwargs):
    text = io.StringIO()
    with redirect_stdout(text):
        fn(*args, **kwargs)
    return text.getvalue()


class ReviewTest(unittest.TestCase):
    def test_trial_measures_readbacks_by_arm_and_excludes_gaps(self):
        base = dict(trial_id=17, quiet_rpm=300, session=1, mode="auto", dt_ms=2000,
                    local_time="2026-12-27 03:00:00", pad_before=300, pad_after=300,
                    action="quiet_hold", valid=1, cpu_temp_raw=35, cpu_rpm=0, requested=300,
                    cpu_raw=0, gpu_raw=0, quiet_state="hold")
        totals, groups = review.trial_stats([
            {}, dict(base, tick=1, quiet_rpm=325, pad_after=325, requested=325),
            dict(base, tick=2, pad_before=500, action="quiet_enter"),
            dict(base, tick=3),
            dict(base, tick=4, cpu_raw=102, pad_after=500, requested=500, action="quiet_exit"),
            dict(base, tick=5, pad_before=500, action="write_failed", quiet_state="rejected"),
            dict(base, tick=6), dict(base, tick=7, dt_ms=5000),
            dict(base, tick=8, session=2), dict(base, tick=10, session=2),
            dict(base, tick=11, session=2, mode="observe"),
            dict(base, tick=12, session=2),
            dict(base, tick=13, session=2, action="power_resume")])
        key = (17, "B", "夜间")
        self.assertEqual(totals[key]["under"], 4000)
        self.assertEqual(totals[key]["minimum"], 4000)
        self.assertEqual(totals[key]["rejected"], 1)
        self.assertEqual(groups[key, "双停", 300]["wake"], 1)
        self.assertEqual(totals[17, "A", "全天"]["minimum"], 0)

    def test_damage_does_not_hide_later_rows(self):
        with TemporaryDirectory() as d:
            header = ["local_time", *review.REQUIRED["filter"].split()]
            with (Path(d) / "filter.csv").open("w", newline="") as f:
                w = csv.writer(f)
                w.writerow(header)
                f.write('"unterminated\n')
                f.write("0" * (csv.field_size_limit() + 1) + "\n")
                w.writerow(["2026-05-05 15:24:46", "window", 40, 300, 0, 0, 1])
            q = Counter()
            rows = list(review.rows(Path(d), "filter", quality=q))
            self.assertEqual([r["score_after"] for r in rows], [1])
            self.assertEqual(q["filter", "bad"], 2)

    def test_archives_and_damage(self):
        with TemporaryDirectory() as root:
            folder = Path(root)
            header = ["local_time", *review.REQUIRED["filter"].split(), "missed"]
            for day, part in enumerate((".2", ".previous", ""), 1):
                with (folder / f"filter{part}.csv").open("w", newline="") as f:
                    w = csv.writer(f)
                    w.writerow(header)
                    w.writerow([f"2026-05-0{day} 15:22:21.315", "window", 40, 300, 0, 0, day, 1])
                    w.writerow(["2026-05-05 15:24:46", "window"])
            (folder / "filter.3.csv").write_text("bad,header\n")
            q = Counter()
            data = list(review.rows(folder, "filter", "2026-05-02", q))
            self.assertEqual([r["score_after"] for r in data], [2, 3])
            self.assertEqual(q["filter", "bad"], 3)
            self.assertEqual(q["filter", "lost"], 2)
            self.assertEqual(q["filter", "unreadable"], 1)
            self.assertIn("2026-05-01", output(review.summarize, folder, quick=True))

    def test_policy_replay(self):
        demand = [500]*3 + [800]*2 + [500]*5 + [800]*10 + [500]*16
        for delay, count, final in ((8, 6, 500), (16, 3, 600), (30, 2, 700)):
            sim = review.Replay(delay)
            for i, base in enumerate(demand):
                sim.step(dict(pad_before=500, base=base, trim=0), i == 0)
            self.assertEqual((sim.changes, sim.pad), (count, final))
        sim = review.Replay(16)
        row = dict(pad_before=800, base=500, trim=25)
        for i in range(8):
            sim.step(row, i in (0, 6))
        self.assertEqual((sim.pad, sim.down), (800, 4))

    def test_peak_release_by_session(self):
        row = dict(pad_before=1100, base=700, trim=0, cpu_temp_raw=60, gpu_temp_raw=20, dt_ms=2000)
        for early, expected in ((False, 1100), (True, 950)):
            sim = review.Replay(16)
            for i in range(3):
                sim.step(row, i == 0, early)
            self.assertEqual(sim.pad, expected)
            self.assertEqual(sim.step(dict(row, base=1100), False, early), 1100)
        sim = review.Replay(16)
        for i in range(3):
            sim.step(dict(row, cpu_temp_raw=70), i == 0, True)
        self.assertEqual(sim.pad, 1100)
        self.assertEqual(sim.step(row, False, True), 950)
        self.assertEqual(sim.step(row, True, True), 1100)

    def test_reconnect_does_not_count_as_normal_deceleration(self):
        base = dict(valid=1, mode="auto", action="hold", cpu_raw=102, gpu_raw=102,
                    session=55, tick=1, dt_ms=2000, pad_before=750, pad_after=750,
                    base=500, trim=0, filter_counted=0, bin_pct=-1)
        report = output(review.samples, [
            base, dict(base, tick=2, pad_after=500, action="power_resume"),
            dict(base, tick=3, pad_before=500, pad_after=500)])
        self.assertIn("有效 2 次，滤网可用 0 次", report)

    def test_stopped_excludes_old_fallback(self):
        base = dict(valid=1, mode="auto", action="hold", cpu_raw=71, gpu_raw=0,
                    session=12, tick=1, dt_ms=2000, pad_before=500, pad_after=500,
                    base=500, trim=0, filter_counted=0, bin_pct=-1)
        report = output(review.samples, [
            dict(base, session=11, valid=0, cpu_raw=0, action="sensor_fallback"),
            base, dict(base, tick=2, cpu_raw=0), dict(base, tick=3, cpu_raw=0, gpu_raw=102)])
        for label in ("CPU 停转", "GPU 停转", "双扇停转"):
            self.assertIn(f"'{label}': 1", report)
        self.assertIn("保护采样 1 次", report)
        self.assertIn("有效 3 次，滤网可用 0 次", report)
        self.assertIn("与回读不同 0 次", report)

    def test_protection_runs_and_zero_pwm(self):
        row = dict(session=3, mode="auto", valid=0, action="sensor_fallback",
                   pad_before=500, pad_after=1100, dt_ms=2000, cpu_raw=102, gpu_raw=0)
        report = output(review.samples, [
            dict(row, tick=1),  # pre-1.5.1, period unknown
            dict(row, tick=2, gpu_period=1070),
            dict(row, tick=4, gpu_period=-1),
            dict(row, tick=5, dt_ms=4000, gpu_period=1201, pad_before=1100),
            dict(row, tick=6, session=4, gpu_period=2200),
            dict(row, tick=7, session=4, gpu_period=0, action="fan_transition"),
            dict(row, tick=8, session=4, gpu_period=880, mode="observe", action="observe")])
        self.assertIn("保护采样 5 次，合计 4 段", report)
        self.assertIn("GPU  底座 500 RPM  测速周期非零 2/3 次", report)
        self.assertIn("GPU  底座 1100 RPM  测速周期非零 1/1 次", report)
        self.assertNotIn("CPU  底座", report)

    def test_match_and_reversals(self):
        event = dict(session=30, mode="auto", reason="feedback_up", outcome="settled",
                     write_ms=80, requested=525, old_pad=500, readback=525, cpu_raw=102,
                     gpu_raw=102, pre_n=3, post_n=3, cpu_pre=3400, cpu_post=3390,
                     gpu_pre=3030, gpu_post=3025, local_time="2026-05-05 15:24:00")
        reverse = dict(event, reason="delayed_down", old_pad=525, requested=500,
                       readback=500, outcome="pwm_changed", local_time="2026-05-05 15:24:24")
        report = output(review.adjustments, [event, reverse, dict(event, pre_n=1, mode="fixed")])
        self.assertIn("反向变化 1 次", report)
        self.assertEqual(report.count("中位差"), 1)
        self.assertIn("1 次，CPU/GPU 中位差 -10/-5", report)
        self.assertEqual(review.median(Counter([63, 78])), 70.5)

    def test_clean_learning_and_previous_cycle(self):
        base = dict(event="window", bin_pct=40, qualified_s=300, high_s=0,
                    mean_trim=0, score_after=0, local_time="2026-05-01 12:00:00")
        clean = dict(base, event="clean")
        report = output(review.filters, [
            dict(base, mean_trim=15), clean, dict(base, high_s=270, mean_trim=100),
            clean, dict(base, event="learn", mean_trim=50), base])
        self.assertIn("清洁前 40%  1 组  偏离 90.0%  平均补偿 100.0", report)
        self.assertIn("清洁后 40%  1 组  偏离 0.0%  平均补偿 0.0", report)

    def test_stable_weeks_exclude_transitions(self):
        row = dict(event="minute", mode="auto", writes=0, valid=30, pad_min=500,
                   pad_max=500, pad_last=500, cpu_pwm_min=40, cpu_pwm_max=40,
                   gpu_pwm_min=40, gpu_pwm_max=40, mean_cpu_pwm_pct=40, mean_gpu_pwm_pct=40,
                   mean_cpu_rpm=3300, mean_gpu_rpm=2950, trim_last=0, local_time="2026-05-04 01:00:00")
        report = output(review.minutes, [row, dict(row, writes=1, mean_cpu_rpm=3999),
                                        dict(row, local_time="2026-05-11 02:00:00", mean_cpu_rpm=3320)])
        self.assertIn("稳定 2 分钟", report)
        self.assertIn("CPU 3320.0", report)
        self.assertNotIn("3999", report)


if __name__ == "__main__":
    unittest.main()
