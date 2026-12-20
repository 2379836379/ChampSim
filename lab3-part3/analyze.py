#!/usr/bin/env python3
"""Extract Part 3 ROI counters and regenerate CSVs using only the standard library."""

import argparse
import csv
import hashlib
import json
import re
from decimal import Decimal, localcontext
from pathlib import Path


ROOT = Path(__file__).resolve().parent
RAW_FIELDS = [
    "workload", "prefetcher", "instructions", "cycles", "issued", "useful",
    "demand_misses",
]
SUPPORT_FIELDS = [
    "workload", "prefetcher", "requested", "useless", "load_access",
    "load_misses", "load_miss_merge", "rfo_access", "rfo_misses",
    "l1d_total_misses", "l1d_prefetch_access", "l1d_prefetch_misses",
    "l2c_load_access", "l2c_load_misses", "l2c_prefetch_access",
    "l2c_prefetch_misses", "l2c_total_misses", "l1d_average_miss_latency",
    "l2c_average_miss_latency",
]


def require(condition, message):
    if not condition:
        raise ValueError(message)


def one(pattern, text, label):
    matches = list(re.finditer(pattern, text, re.MULTILINE))
    require(len(matches) == 1, f"{label}: expected one match, got {len(matches)}")
    return matches[0]


def cache_row(roi, cache, kind):
    match = one(
        rf"^cpu0->cpu0_{cache} {kind}\s+ACCESS:\s+(\d+) HIT:\s+(\d+) "
        rf"MISS:\s+(\d+) MISS_MERGE:\s+(\d+)\s*$",
        roi, f"{cache} {kind}",
    )
    access, hit, miss, merge = map(int, match.groups())
    require(access == hit + miss, f"{cache} {kind}: ACCESS != HIT + MISS")
    require(merge <= miss, f"{cache} {kind}: MISS_MERGE exceeds MISS")
    return access, hit, miss, merge


def extract(path, workload, prefetcher):
    text = path.read_text(encoding="utf-8")
    require("ChampSim completed all CPUs" in text, f"{path}: incomplete simulation")
    warmup = int(one(r"^Warmup Instructions: (\d+)$", text, "warmup")[1])
    simulation = int(one(r"^Simulation Instructions: (\d+)$", text, "simulation")[1])
    require(warmup == 20_000_000, f"{path}: unexpected warmup target")
    require(simulation == 100_000_000, f"{path}: unexpected simulation target")
    require(int(one(r"^Number of CPUs: (\d+)$", text, "CPUs")[1]) == 1,
            f"{path}: expected one CPU")
    warmup_actual = int(one(r"^Warmup complete CPU 0 instructions: (\d+).*$",
                           text, "warmup completion")[1])
    require(warmup_actual >= warmup, f"{path}: insufficient warmup")
    complete = one(r"^Simulation complete CPU 0 instructions: (\d+) cycles: (\d+).*$",
                   text, "simulation completion")
    require(text.count("Region of Interest Statistics") == 1, f"{path}: ambiguous ROI")
    roi = text.split("Region of Interest Statistics", 1)[1]
    trace = one(r"^CPU 0 runs (.+)$", text, "trace")[1]
    require(trace == f"traces/{workload}.champsimtrace.xz", f"{path}: wrong trace")
    cpu = one(r"^CPU 0 cumulative IPC: ([\d.]+) instructions: (\d+) cycles: (\d+)$",
              roi, "ROI CPU counters")
    instructions, cycles = int(cpu[2]), int(cpu[3])
    require(instructions >= simulation and cycles > 0, f"{path}: invalid ROI counters")
    require((instructions, cycles) == tuple(map(int, complete.groups())),
            f"{path}: completion and ROI counters differ")
    # Printed IPC is rounded; its last decimal place controls the tolerance.
    printed_ipc = Decimal(cpu[1])
    rounding_tolerance = Decimal(5).scaleb(printed_ipc.as_tuple().exponent - 1)
    require(abs(printed_ipc - Decimal(instructions) / Decimal(cycles)) <= rounding_tolerance,
            f"{path}: printed IPC disagrees with integer counters")
    pf = one(r"^cpu0->cpu0_L1D PREFETCH REQUESTED:\s+(\d+) ISSUED:\s+(\d+) "
             r"USEFUL:\s+(\d+) USELESS:\s+(\d+)\s*$", roi, "L1D prefetch")
    requested, issued, useful, useless = map(int, pf.groups())
    require(issued <= requested, f"{path}: issued exceeds requested")
    if prefetcher == "no":
        require(requested == issued == useful == useless == 0,
                f"{path}: nonzero prefetch counters for no baseline")
    load = cache_row(roi, "L1D", "LOAD")
    rfo = cache_row(roi, "L1D", "RFO")
    total = cache_row(roi, "L1D", "TOTAL")
    pf_access = cache_row(roi, "L1D", "PREFETCH")
    l2_load = cache_row(roi, "L2C", "LOAD")
    l2_pf = cache_row(roi, "L2C", "PREFETCH")
    l2_total = cache_row(roi, "L2C", "TOTAL")
    latencies = [one(rf"^cpu0->cpu0_{cache} AVERAGE MISS LATENCY: ([\d.]+) cycles$",
                     roi, f"{cache} latency")[1] for cache in ("L1D", "L2C")]
    raw = dict(zip(RAW_FIELDS, (workload, prefetcher, instructions, cycles,
                               issued, useful, load[2] + rfo[2])))
    support = dict(zip(SUPPORT_FIELDS, (
        workload, prefetcher, requested, useless, load[0], load[2], load[3],
        rfo[0], rfo[2], total[2], pf_access[0], pf_access[2], l2_load[0],
        l2_load[2], l2_pf[0], l2_pf[2], l2_total[2], *latencies,
    )))
    roi_start = text.index("Region of Interest Statistics") + len("Region of Interest Statistics")
    source_patterns = {
        "instructions_and_cycles": r"^CPU 0 cumulative IPC:.*$",
        "issued_and_useful": r"^cpu0->cpu0_L1D PREFETCH REQUESTED:.*$",
        "load_misses": r"^cpu0->cpu0_L1D LOAD\s+ACCESS:.*$",
        "rfo_misses": r"^cpu0->cpu0_L1D RFO\s+ACCESS:.*$",
    }
    source_lines = {
        key: text[:roi_start + one(pattern, roi, key).start()].count("\n") + 1
        for key, pattern in source_patterns.items()
    }
    previous = ROOT.parent / "lab3-p2" / "p2" / path.name
    reused = prefetcher != "my_prefetcher"
    if reused:
        require(previous.is_file() and previous.read_bytes() == path.read_bytes(),
                f"{path}: reused baseline is not identical to Part 2")
    audit = {
        "log": f"p3/{path.name}", "sha256": hashlib.sha256(path.read_bytes()).hexdigest(),
        "trace_path_reported": trace,
        "warmup_target": warmup, "warmup_completed_instructions": warmup_actual,
        "simulation_target": simulation, "measured_instructions": instructions,
        "completed": True, "counter_checks_passed": True,
        "source_lines": source_lines,
        "reused_part2_log": reused,
        "part2_byte_identity_verified": True if reused else None,
        "part2_source": f"../lab3-p2/p2/{path.name}" if reused else None,
    }
    return raw, support, audit


def ratio(numerator, denominator):
    if denominator == 0:
        return "N/A"
    with localcontext() as ctx:
        ctx.prec = 50
        return format(Decimal(numerator) / Decimal(denominator), ".15f")


def write_csv(path, fields, rows):
    with path.open("w", newline="", encoding="utf-8") as handle:
        writer = csv.DictWriter(handle, fieldnames=fields)
        writer.writeheader()
        writer.writerows(rows)


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("--output-dir", type=Path, default=ROOT)
    args = parser.parse_args()
    raw, support, audit = [], [], []
    for workload, suffix in (("shell_sort", "sort"), ("gemm", "gemm")):
        for prefetcher in ("no", "next_line", "ip_stride", "my_prefetcher"):
            row, extra, evidence = extract(
                ROOT / "p3" / f"{prefetcher}_{suffix}.txt", workload, prefetcher,
            )
            raw.append(row)
            support.append(extra)
            audit.append(evidence)
    baselines = {r["workload"]: r for r in raw if r["prefetcher"] == "no"}
    metrics = []
    for row in raw:
        baseline = baselines[row["workload"]]
        metrics.append({
            "workload": row["workload"], "prefetcher": row["prefetcher"],
            "ipc": ratio(row["instructions"], row["cycles"]),
            "accuracy": "N/A" if row["prefetcher"] == "no" else ratio(row["useful"], row["issued"]),
            "coverage_estimate": "N/A" if row["prefetcher"] == "no" else ratio(
                row["useful"], row["useful"] + row["demand_misses"]),
            "speedup": ratio(row["instructions"] * baseline["cycles"],
                             row["cycles"] * baseline["instructions"]),
        })
    args.output_dir.mkdir(parents=True, exist_ok=True)
    write_csv(args.output_dir / "raw_counters.csv", RAW_FIELDS, raw)
    write_csv(args.output_dir / "metrics.csv", list(metrics[0]), metrics)
    write_csv(args.output_dir / "supporting_counters.csv", SUPPORT_FIELDS, support)
    validation = {
        "input_directory": "p3", "run_count": len(raw), "all_log_checks_passed": True,
        "ratios": "Decimal fractions, not percentages; N/A for undefined metrics",
        "checks_scope": "Completion, instruction targets, trace paths, counter identities and ROI consistency only",
        "historical_revision_verified": False,
        "historical_build_configuration_verified": False,
        "historical_trace_hash_and_start_position_verified": False,
        "prefetcher_labels": "Inferred from supplied filenames; not printed in the logs",
        "runs": audit,
    }
    (args.output_dir / "experiment-validation.json").write_text(
        json.dumps(validation, ensure_ascii=False, indent=2) + "\n", encoding="utf-8",
    )
    print(f"Validated {len(raw)} completed logs; wrote CSVs and experiment-validation.json to {args.output_dir}")


if __name__ == "__main__":
    main()
