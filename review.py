"""FonControl offline review. Standard library only, no hardware or network access."""
import argparse
import csv
import os
from collections import Counter, defaultdict, deque
from datetime import datetime, timedelta
from pathlib import Path

LABELS = {"action", "mode", "reason", "event", "outcome", "version", "local_time"}
FILES = ("fan", "samples", "events", "filter")
REQUIRED = {
    "fan": "event mode samples valid writes mean_cpu_pwm_pct mean_gpu_pwm_pct pad_min pad_max pad_last "
           "cpu_pwm_min cpu_pwm_max gpu_pwm_min gpu_pwm_max mean_cpu_rpm mean_gpu_rpm trim_last",
    "samples": "session tick dt_ms mode action valid pad_before pad_after base trim filter_counted "
               "bin_pct evaluated extra_high rpm_high cpu_raw gpu_raw",
    "events": "session mode reason outcome requested readback write_ms old_pad pre_n post_n "
              "cpu_raw gpu_raw cpu_post gpu_post cpu_pre gpu_pre",
    "filter": "event bin_pct qualified_s high_s mean_trim score_after",
}


def volumes(directory, family):
    for i in range(31, -1, -1):
        suffix = "" if not i else ".previous" if i == 1 else f".{i}"
        p = directory / f"{family}{suffix}.csv"
        if p.is_file():
            yield p


def rows(directory, family, since="", quality=None):
    """Stream records from oldest to newest, skipping damaged rows."""
    for path in volumes(directory, family):
        with path.open(encoding="utf-8-sig", errors="replace", newline="") as f:
            # The native writer emits one unquoted record per line. A damaged
            # quote or oversized field must not consume all following samples.
            reader = csv.DictReader(f, quoting=csv.QUOTE_NONE)
            required = {"local_time", *REQUIRED[family].split()}
            try:
                fields = reader.fieldnames or ()
            except csv.Error:
                fields = ()
            if not required.issubset(fields) or len(fields) != len(set(fields)):
                if quality is not None:
                    quality[family, "unreadable"] += 1
                continue
            while True:
                try:
                    row = next(reader)
                    stamp = row["local_time"]
                    if not stamp or len(stamp) < 19 or None in row:
                        raise ValueError
                    if datetime.fromisoformat(stamp).tzinfo is not None:
                        raise ValueError
                    if stamp < since:
                        continue
                    rec = {k: v if k in LABELS else int(v) for k, v in row.items()}
                    if any(v is None or (isinstance(v, str) and '"' in v) for v in rec.values()):
                        raise ValueError
                    if family == "fan" and rec.get("event") == "minute" and (
                            rec["samples"] != 30 or not 0 <= rec["valid"] <= 30):
                        raise ValueError
                except StopIteration:
                    break
                except (csv.Error, ValueError, KeyError, TypeError):
                    if quality is not None:
                        quality[family, "bad"] += 1
                    continue
                if quality is not None:
                    quality.setdefault((family, "first"), stamp)
                    quality[family, "last"] = stamp
                    quality[family, "count"] += 1
                    quality[family, "lost"] += rec.get("missed", 0)
                yield rec


def median(hist):
    n = sum(hist.values())
    if not n:
        return "-"
    seen, left = 0, None
    for k in sorted(hist):
        seen += hist[k]
        if left is None and seen >= (n + 1) // 2:
            left = k
        if seen > n // 2:
            return (left+k)//2 if (left+k)%2 == 0 else (left+k)/2


def minutes(data):
    bins = defaultdict(lambda: [Counter(), Counter(), Counter()])
    weekly = defaultdict(lambda: defaultdict(lambda: [0, 0, 0]))
    count = valid = writes = mixed = steady = 0
    marks = Counter()
    for r in data:
        if r["event"] != "minute":
            marks[r["event"]] += 1
            continue
        count += 1
        valid += r["valid"]
        writes += r["writes"]
        if r["mode"] != "auto" or r["valid"] < 30 or r["pad_min"] <= 0:
            continue
        c, g = r["mean_cpu_pwm_pct"], r["mean_gpu_pwm_pct"]
        mixed += c != g
        if (r["writes"] or r["pad_min"] != r["pad_max"] or any(
                r[f"{f}_pwm_min"] != r[f"{f}_pwm_max"] for f in ("cpu", "gpu"))):
            continue
        steady += 1
        group = bins[c, g, r["pad_last"]]
        for hist, key in zip(group, ("mean_cpu_rpm", "mean_gpu_rpm", "trim_last")):
            hist[r[key]] += 1
        date = datetime.fromisoformat(r["local_time"]).date()
        monday = date - timedelta(days=date.weekday())
        w = weekly[c, g, r["pad_last"]][monday]
        w[0] += 1
        w[1] += r["mean_cpu_rpm"]
        w[2] += r["mean_gpu_rpm"]
    print(f"\n完整分钟 {count}，读数 {valid}/{count*30}，写入 {writes} 次，双扇平均占空比不同 {mixed} 分钟，稳定 {steady} 分钟")
    print("其他事件", dict(marks))
    if bins:
        print("稳定工况（按时长取前 15 组）  CPU%  GPU%    底座  分钟  CPU中位  GPU中位  补偿中位")
        order = sorted(bins.items(), key=lambda x: -sum(x[1][0].values()))
        for (c, g, pad), hists in order[:15]:
            print(f"{c:31} {g:5} {pad:7} {sum(hists[0].values()):5}",
                  *(f"{median(h):7}" for h in hists))
        for key, _ in order[:3]:
            if len(weekly[key]) < 2:
                continue
            print(f"  同工况周均值  CPU {key[0]}% / GPU {key[1]}%，底座 {key[2]} RPM")
            for day, (n, cpu, gpu) in sorted(weekly[key].items())[-12:]:
                print(f"    {day} 起  {n:5} 分钟  CPU {cpu/n:.1f}  GPU {gpu/n:.1f} RPM")


class Replay:
    """Change only the delay. Freeze observed demand and compensation."""
    def __init__(self, delay):
        self.delay = delay
        self.down = self.target = self.pad = self.changes = self.total = self.n = 0

    def step(self, row, reset):
        if reset:
            self.pad, self.down = row["pad_before"], 0
        goal = row["base"] + row["trim"]
        prev = self.pad
        if goal >= self.pad:
            self.pad, self.down = goal, 0
        else:
            self.target = max(goal, self.target) if self.down else goal
            self.down += 2
            if self.down >= self.delay:
                self.pad = max(self.target, self.pad - 100)
                self.down = 0
        self.changes += self.pad != prev
        self.total += self.pad
        self.n += 1
        return self.pad


def samples(data):
    sims = [Replay(d) for d in (8, 16, 30)]
    prev = None
    actions = Counter()
    stopped = Counter()
    unmatched = Counter()
    feedback = defaultdict(Counter)
    gaps = counted = mismatch = 0
    for r in data:
        actions[r["action"]] += 1
        if (r["mode"] != "auto" or not r["valid"] or not r["pad_before"]
                or not r["pad_after"] or r["action"] == "write_failed"):
            prev = None
            continue
        reset = (prev is None or r["session"] != prev["session"] or r["tick"] != prev["tick"] + 1
                 or r["pad_before"] != prev["pad_after"] or not 1000 <= r["dt_ms"] <= 3500)
        gaps += reset and prev is not None
        counted += r["filter_counted"]
        # The valid check above excludes v1.1's all-zero error placeholders.
        if not r["cpu_raw"] or not r["gpu_raw"]:
            state = ("双扇停转" if not (r["cpu_raw"] or r["gpu_raw"]) else
                     "GPU 停转" if not r["gpu_raw"] else "CPU 停转")
            stopped[state] += 1
        if r["bin_pct"] < 0:
            unmatched[r["cpu_raw"], r["gpu_raw"]] += 1
        else:
            b = feedback[r["bin_pct"]]
            b["ticks"] += 1
            b["eval"] += r["evaluated"]
            b["max"] += r["trim"] >= 150
            b["extra"] += r["extra_high"]
            b["rpm"] += r["rpm_high"]
            b["eligible"] += r["filter_counted"]
        for sim in sims:
            p = sim.step(r, reset)
            if sim.delay == 16:
                mismatch += p != r["pad_after"]
        prev = r
    print("\n逐次调速", dict(actions))
    if stopped:
        print("有效自动采样中的内扇停转次数（每个采样点计一次）", dict(stopped))
    if actions["sensor_fallback"]:
        print(f"保护采样 {actions['sensor_fallback']} 次，未计入有效停转或回放。1.1 版的无效读数不能区分停转和故障。")
    n = sims[0].n
    if not n:
        print("没有可回放的自动跟随采样。")
        return
    print(f"有效 {n} 次，滤网可用 {counted} 次，采样中断或设备变更 {gaps} 处。现行 16 秒规则与回读不同 {mismatch} 次。")
    for duty, b in sorted(feedback.items()):
        print(f"  {duty}%  采样 {b['ticks']} 次，反馈评估 {b['eval']} 次，补偿触顶 {b['max']} 次，"
              f"滤网有效 {b['eligible']} 次，其中补偿偏高 {b['extra']} 次、双扇偏高 {b['rpm']} 次（可重叠）")
    if unmatched:
        print(f"  未标定占比 {100*sum(unmatched.values())/n:.1f}%，最常见的 CPU/GPU 原码组合及样本数")
        for (c, g), m in unmatched.most_common(5):
            print(f"    {c}/{g}  {m} 次")
    print("固定实际需求和补偿，只比较降速延迟。没有模拟改变设定后气流、温度和反馈的新变化。")
    for sim in sims:
        print(f"  延迟 {sim.delay:2} 秒  改档 {sim.changes:5} 次  平均设定 {sim.total/sim.n:.1f} RPM")
    if mismatch:
        print("回放存在偏差，请先排查采样间断、模式切换和算法版本。")
    if not any(s.changes for s in sims):
        print("本段没有调速变化，不能据此选择降速延迟。")


def adjustments(data):
    reasons, outcomes, latency = Counter(), Counter(), Counter()
    response = defaultdict(lambda: [Counter(), Counter()])
    recent = deque(maxlen=6)
    reverse = failed = 0
    prev = None
    for r in data:
        reasons[r["reason"]] += 1
        outcomes[r["outcome"]] += 1
        recent.append(r)
        if r["outcome"] == "write_failed" or r["requested"] != r["readback"]:
            failed += 1
            prev = None
            continue
        latency[r["write_ms"]] += 1
        delta = r["readback"] - r["old_pad"]
        if r["mode"] == "auto" and r["reason"] not in ("auto_start", "sensor_fallback") and delta:
            if prev and r["session"] == prev["session"] and r["old_pad"] == prev["readback"]:
                gap = datetime.fromisoformat(r["local_time"]) - datetime.fromisoformat(prev["local_time"])
                reverse += 0 <= gap.total_seconds() <= 30 and delta*(prev["readback"] - prev["old_pad"]) < 0
            prev = r
        else:
            prev = None
        if r["outcome"] == "settled" and r["pre_n"] >= 3 and r["post_n"] >= 3 and delta:
            pair = response[r["cpu_raw"], r["gpu_raw"], r["old_pad"], r["readback"]]
            for hist, f in zip(pair, ("cpu", "gpu")):
                hist[r[f+"_post"] - r[f+"_pre"]] += 1
    print("\n改档原因", dict(reasons))
    print("响应分类", dict(outcomes))
    print(f"回读异常 {failed} 次，写入至确认中位数 {median(latency)} ms，自动档 30 秒内反向变化 {reverse} 次")
    for r in recent:
        print(" ", r["local_time"], r["reason"], f"{r['old_pad']} → {r['requested']}",
              "回读", r["readback"], "结果", r["outcome"])
    if response:
        print("同 PWM、前后各至少 3 个样本的响应（最多 15 组，转速差为后减前）")
        for (c, g, old, new), h in sorted(response.items(), key=lambda x: -sum(x[1][0].values()))[:15]:
            print(f"  PWM 原码 {c}/{g}，底座 {old} → {new}，{sum(h[0].values())} 次，CPU/GPU 中位差 {median(h[0])}/{median(h[1])} RPM")
    else:
        print("暂时没有前后都满足采样条件的改档，不能估计调速效果。")


def filters(data):
    stats = defaultdict(lambda: [0, 0, 0, 0, 0])
    marks = Counter()
    last_clean = None
    for r in data:
        marks[r["event"]] += 1
        if r["event"] == "clean":
            stats = defaultdict(lambda: [0, 0, 0, 0, 0],
                                {(0, ix): v for (period, ix), v in stats.items() if period == 1})
            last_clean = r["local_time"]
        if r["event"] != "window":
            continue
        b = stats[1, r["bin_pct"]]
        b[0] += r["qualified_s"]
        b[1] += r["high_s"]
        b[2] += r["mean_trim"] * r["qualified_s"]
        b[3] = max(b[3], r["score_after"])
        b[4] += 1
    print("\n滤网记录", dict(marks))
    print("最近清洁", last_clean or "所选范围内没有清洁记录")
    for (period, duty), (sec, high, total, peak, n) in sorted(stats.items()):
        name = ("清洁后" if period else "清洁前") if last_clean else "当前区间"
        if sec:
            print(f"  {name} {duty}%  {n} 组  偏离 {100*high/sec:.1f}%  平均补偿 {total/sec:.1f} RPM  连续偏离最高 {peak} 组")
    if not stats:
        print("尚无完整的滤网评估组。")
    print("只比较相同档位，注意样本量。偏离和补偿都不能直接换算气压或积灰量。")


def summarize(directory, tail=0, days=0, quick=False):
    since = (datetime.now() - timedelta(days=days)).strftime("%Y-%m-%d %H:%M:%S") if days else ""
    quality = Counter()
    if tail:
        ends = deque((r["local_time"] for r in rows(directory, "fan", since)
                      if r["event"] == "minute"), maxlen=tail)
        if len(ends) == tail:
            since = max(since, (datetime.fromisoformat(ends[0]) - timedelta(seconds=59)).isoformat(" "))
    for family, report in zip(FILES, (minutes, samples, adjustments, filters)):
        if quick and family == "samples":
            continue
        report(rows(directory, family, since, quality))
        print(f"  {family} 记录 {quality[family,'count']} 行，坏行 {quality[family,'bad']}，"
              f"无法识别的文件 {quality[family,'unreadable']}，缓存丢行 {quality[family,'lost']}")
        if quality[family, "count"]:
            print(f"  记录范围 {quality[family, 'first']} 至 {quality[family, 'last']}")


if __name__ == "__main__":
    parser = argparse.ArgumentParser()
    parser.add_argument("--dir", type=Path, default=Path(os.environ.get("LOCALAPPDATA", ".")) / "FonControl")
    parser.add_argument("--tail", type=int, default=0, help="从最近 N 个完整分钟的起点开始")
    parser.add_argument("--days", type=int, default=0, help="只分析最近 N 天")
    parser.add_argument("--quick", action="store_true", help="跳过逐次采样和降速回放")
    args = parser.parse_args()
    summarize(args.dir, max(0, args.tail), max(0, args.days), args.quick)
