"""Verify the public measurements and compare the final 10 seconds of each phase."""
import csv
from pathlib import Path
from collections import defaultdict
from statistics import mean

HEADER = "trial phase second pad_rpm cpu_pwm gpu_pwm cpu_period gpu_period cpu_temp_raw gpu_temp_raw cpu_usage_pct"
DUTIES = {102: 40, 140: 55, 179: 70, 217: 85, 255: 100}


def main():
    groups = defaultdict(list)
    with Path(__file__).with_name("measurements.csv").open(encoding="ascii", newline="") as f:
        reader = csv.DictReader(f)
        assert reader.fieldnames == HEADER.split()
        for r in reader:
            assert None not in r
            trial, second, pad = (int(r[k]) for k in ("trial", "second", "pad_rpm"))
            assert 1 <= trial <= 14 and 0 <= second < 20 and 325 <= pad <= 1500 and pad % 25 == 0
            assert 0 <= float(r["cpu_usage_pct"]) <= 100
            assert r["phase"] in (("before", "open", "after") if trial <= 5 else ("sealed",))
            for fan in ("cpu", "gpu"):
                assert 0 <= int(r[fan + "_pwm"]) <= 255 and 200 <= int(r[fan + "_period"]) <= 6000
                assert 0 <= int(r[fan + "_temp_raw"]) <= 255
            block = groups[trial, pad, r["phase"]]
            assert second == len(block)
            block.append(r)
    assert len(groups) == 57 and all(len(v) == 20 for v in groups.values())
    print("trial pad PWM%    CPU sealed/open    GPU sealed/open")
    for trial, pad in sorted({(t, p) for t, p, _ in groups}):
        def samples(phase):
            return groups[trial, pad, phase][10:]
        sealed = samples("sealed") if trial > 5 else samples("before") + samples("after")
        raised = [] if trial > 5 else samples("open")
        pwm = {int(r[fan + "_pwm"]) for r in sealed + raised for fan in ("cpu", "gpu")}
        if len(pwm) != 1 or not pwm <= DUTIES.keys():
            print(trial, pad, "PWM changed, skipped")
            continue
        def rpm(rows, fan):
            return round(mean(2156250 / int(r[fan + "_period"]) for r in rows)) if rows else "-"
        print(f"{trial:5} {pad:4} {DUTIES[pwm.pop()]:4}", *(
            f"{rpm(sealed, fan):9} / {rpm(raised, fan):4}" for fan in ("cpu", "gpu")))


if __name__ == "__main__":
    main()
