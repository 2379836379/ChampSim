#!/usr/bin/env python3
"""Validate the six supplied ROI results and reproduce the report's CSV tables.

Run with: python3 lab3-p1/analyze.py
Configuration labels follow AGENT.md; inferred settings are not run metadata.
Only Python's standard library is needed. Original results are never modified.
"""

import csv
import json
import math
from pathlib import Path
import re


ROOT = Path(__file__).resolve().parent
CASES = [
    ("baseline_capacity", "capacity", "A", 64, 12, 2048, 16),
    ("1.3B_capacity", "capacity", "B", 256, 11, 2048, 15),
    ("1.3C_capacity", "capacity", "C", 256, 27, 2048, 13),
    ("1.4A_conflict", "conflict", "128x6", 128, 6, 2048, 16),
    ("baseline_conflict", "conflict", "64x12", 64, 12, 2048, 16),
    ("1.4C_conflict", "conflict", "32x24", 32, 24, 2048, 16),
]


def require(condition, message):
    if not condition:
        raise ValueError(message)


def latency(sets, ways):
    """Current inc/cache_builder.h default, not a value stored in the results."""
    total = max(2, math.floor(0.416 * (sets * ways) ** 0.343
                             * (1 + 0.04 * math.log2(ways)) + 0.5))
    fill = (total + 1) // 2
    return total - fill, fill


def write_csv(name, rows):
    with (ROOT / "report-data" / name).open("w", newline="", encoding="utf-8") as out:
        writer = csv.DictWriter(out, fieldnames=list(rows[0]))
        writer.writeheader()
        writer.writerows(rows)


def main():
    cache_rows, summary_rows, config_rows, validation_rows = [], [], [], []
    for stem, experiment, label, l1s, l1w, l2s, l2w in CASES:
        path = ROOT / "p1" / f"{stem}.json"
        phases = json.loads(path.read_text())
        require(len(phases) == 1 and phases[0]["name"] == "Simulation", stem)
        data = phases[0]
        roi = data["roi"]
        text = path.with_suffix(".txt").read_text()
        core = roi["cores"][0]
        instructions, cycles = core["instructions"], core["cycles"]
        require(instructions >= 100_000_000 and cycles > 0, f"{stem}: incomplete ROI")
        require("ChampSim completed all CPUs" in text, f"{stem}: no completion")
        require("Warmup Instructions: 20000000" in text, f"{stem}: warmup target")
        require("Simulation Instructions: 100000000" in text, f"{stem}: ROI target")
        require(data["traces"] == [f"traces/cache-{experiment}.champsimtrace.xz"], stem)
        warmup = re.search(r"Warmup complete CPU 0 instructions: (\d+)", text)
        require(warmup is not None and int(warmup[1]) >= 20_000_000, stem)
        roi_text = text.split("Region of Interest Statistics", 1)[1]
        final = re.search(r"CPU 0 cumulative IPC: \S+ instructions: (\d+) cycles: (\d+)", roi_text)
        require(final is not None and tuple(map(int, final.groups())) == (instructions, cycles),
                f"{stem}: CPU text/JSON mismatch")
        summary_rows.append(dict(run=stem, experiment=experiment, configuration=label,
                                 measured_instructions=instructions, cycles=cycles,
                                 ipc=instructions / cycles))
        missing_zero_rows = []
        for cache in ("L1D", "L2C", "DTLB"):
            name = "cpu0_" + cache
            counters = roi[name]["LOAD"]
            hit, miss, merge = [counters[k][0] for k in ("hit", "miss", "miss_merge")]
            access = hit + miss
            match = re.search(rf"cpu0->{name}\s+LOAD\s+ACCESS:\s+(\d+) HIT:\s+(\d+) "
                              r"MISS:\s+(\d+) MISS_MERGE:\s+(\d+)", roi_text)
            if match is None:
                require(hit == miss == merge == 0, f"{stem}: absent nonzero {name}")
                missing_zero_rows.append(cache)
            else:
                require(tuple(map(int, match.groups())) == (access, hit, miss, merge),
                        f"{stem}: {name} text/JSON mismatch")
            cache_rows.append(dict(run=stem, experiment=experiment, configuration=label,
                                   cache=cache, load_access=access, load_hit=hit,
                                   load_miss=miss, load_miss_merge=merge,
                                   load_local_miss_rate_percent=100 * miss / access if access else "N/A",
                                   load_mpki=1000 * miss / instructions,
                                   measured_average_miss_latency_cycles=(
                                       roi[name]["miss latency"] if roi[name]["miss latency"] is not None else "N/A")))
        require(l1s * l1w * 64 + l2s * l2w * 64 == 2096 * 1024, stem)
        for cache, sets, ways, mshrs in [("L1I", 64, 8, 16), ("L1D", l1s, l1w, 16),
                                        ("L2C", l2s, l2w, 20)]:
            hit_lat, fill_lat = latency(sets, ways)
            config_rows.append(dict(run=stem, cache=cache, sets=sets, ways=ways,
                                    capacity_kib=sets * ways * 64 // 1024, mshrs=mshrs,
                                    inferred_hit_latency_cycles=hit_lat,
                                    inferred_fill_latency_cycles=fill_lat,
                                    evidence="task_spec_and_current_source_not_original_run_configuration"))
        validation_rows.append(dict(run=stem, warmup_target=20_000_000,
                                    actual_warmup_instructions=int(warmup[1]),
                                    roi_target=100_000_000, actual_roi_instructions=instructions,
                                    completed=True, cpu_and_load_text_json_agree=True,
                                    caches_absent_in_text_but_zero_in_json=",".join(missing_zero_rows)))
    baselines = {r["experiment"]: r for r in summary_rows if r["run"].startswith("baseline_")}
    for row in summary_rows:
        baseline = baselines[row["experiment"]]
        row["ipc_speedup_vs_baseline"] = row["ipc"] / baseline["ipc"]
        row["ipc_change_percent"] = 100 * (row["ipc_speedup_vs_baseline"] - 1)
        row["cycle_reduction_percent"] = 100 * (1 - row["cycles"] / baseline["cycles"])
    (ROOT / "report-data").mkdir(exist_ok=True)
    for name, rows in [("summary.csv", summary_rows), ("cache_metrics.csv", cache_rows),
                       ("configurations_inferred.csv", config_rows), ("validation.csv", validation_rows)]:
        write_csv(name, rows)
    print("Validated 6 completed runs: ROI CPU/LOAD counters agree with stdout; wrote 4 CSV tables.")


if __name__ == "__main__":
    main()
