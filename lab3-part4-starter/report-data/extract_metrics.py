"""Rebuild report CSVs from existing captures and simulations; run no benchmarks."""
import csv
import hashlib
import json
import re
from pathlib import Path

ROOT = Path(__file__).resolve().parent.parent
OUT = Path(__file__).resolve().parent


def sha256(path):
    return hashlib.sha256(path.read_bytes()).hexdigest()


def write_csv(name, rows):
    with (OUT / name).open("w", newline="", encoding="utf-8") as stream:
        writer = csv.DictWriter(stream, fieldnames=list(rows[0]))
        writer.writeheader()
        writer.writerows(rows)


def total(value):
    return sum(value) if isinstance(value, list) else value


summaries, raw, provenance = [], [], []
baseline_cycles = None
tracer_hash = None
for version in ("reference", "1a", "1b", "1c", "2"):
    reference = version == "reference"
    stats_path = ROOT / "results" / ("reference.stats.json" if reference else f"student.stats{version}.json")
    log_path = ROOT / "results" / ("reference.log" if reference else f"student{version}.log")
    trace_path = ROOT / "traces" / ("reference.champsimtrace.xz" if reference else f"student.champsimtrace{version}.xz")
    meta_path = Path(str(trace_path) + ".json")
    capture_path = Path(str(trace_path) + ".capture.log")
    source_path = ROOT / ("reference.cc" if reference else f"student-{version}.cc")
    records = json.loads(stats_path.read_text())
    assert len(records) == 1
    roi = records[0]["roi"]
    meta = json.loads(meta_path.read_text())
    core = roi["cores"][0]
    assert len(roi["cores"]) == 1
    result = meta["driver_result"]
    assert result["verified"] is True
    assert (result["times"], result["devices"], result["channels"], result["seed"], result["pattern"]) == (512, 64, 16, 123, "stress")
    assert result["checksum"] == 14002531831078925779
    assert meta["warmup_instructions"] == 0 and meta["padding_instructions"] == 8192
    assert core["instructions"] >= meta["roi_instructions"]
    assert meta["format"] == "course-champsim-input_instr-64"
    assert sha256(trace_path) == meta["trace_sha256"]
    if tracer_hash is None:
        tracer_hash = meta["tracer_sha256"]
    assert tracer_hash == meta["tracer_sha256"]
    log = log_path.read_text()
    assert "Warmup Instructions: 0" in log
    assert f"Simulation Instructions: {meta['roi_instructions']}" in log
    assert f"Simulation complete CPU 0 instructions: {core['instructions']} cycles: {core['cycles']}" in log
    assert "ChampSim completed all CPUs" in log
    capture = capture_path.read_text()
    assert "Started tracing" in capture and "Reached instruction limit" not in capture
    assert int(re.search(r"Stopped tracing .* after (\d+) instructions", capture)[1]) == meta["roi_instructions"]
    if reference:
        baseline_cycles = core["cycles"]
    row = dict(version=version, roi_instructions=meta["roi_instructions"], retired_instructions=core["instructions"],
               cycles=core["cycles"], speedup=baseline_cycles / core["cycles"],
               ipc=core["instructions"] / core["cycles"], verified=result["verified"], checksum=result["checksum"])
    for cache in ("cpu0_L1D", "cpu0_L2C"):
        load = roi[cache]["LOAD"]
        hit, miss = total(load["hit"]), total(load["miss"])
        row[f"{cache}_load_hits"] = hit
        row[f"{cache}_load_misses"] = miss
        row[f"{cache}_load_miss_merge"] = total(load["miss_merge"])
        row[f"{cache}_load_accesses"] = hit + miss
        row[f"{cache}_load_miss_rate"] = miss / (hit + miss) if hit + miss else "N/A"
        for access, counts in roi[cache].items():
            if isinstance(counts, dict):
                for metric, values in counts.items():
                    for cpu, value in enumerate(values if isinstance(values, list) else [values]):
                        raw.append(dict(version=version, component=cache, access_type=access, metric=metric,
                                        core_or_channel=cpu, value=value))
            else:
                raw.append(dict(version=version, component=cache, access_type="ALL", metric=access,
                                core_or_channel="", value=counts))
    dram_hit = sum(channel["RQ ROW_BUFFER_HIT"] for channel in roi["DRAM"])
    dram_miss = sum(channel["RQ ROW_BUFFER_MISS"] for channel in roi["DRAM"])
    row.update(dram_rq_row_buffer_hits=dram_hit, dram_rq_row_buffer_misses=dram_miss,
               dram_read_requests=dram_hit + dram_miss)
    for channel_id, channel in enumerate(roi["DRAM"]):
        for metric, value in channel.items():
            raw.append(dict(version=version, component="DRAM", access_type="", metric=metric,
                            core_or_channel=channel_id, value=value))
    for metric in ("instructions", "cycles"):
        raw.append(dict(version=version, component="core", access_type="", metric=metric,
                        core_or_channel=0, value=core[metric]))
    summaries.append(row)
    provenance.append(dict(version=version, source=str(source_path.relative_to(ROOT)),
                           current_source_sha256=sha256(source_path), stats=str(stats_path.relative_to(ROOT)),
                           stats_sha256=sha256(stats_path), log=str(log_path.relative_to(ROOT)),
                           metadata=str(meta_path.relative_to(ROOT)), capture_log=str(capture_path.relative_to(ROOT)),
                           trace=str(trace_path.relative_to(ROOT)), trace_sha256=meta["trace_sha256"],
                           captured_binary_sha256=meta["binary_sha256"], tracer_sha256=meta["tracer_sha256"],
                           current_config_sha256=sha256(ROOT / "part4_config.json"),
                           current_makefile_sha256=sha256(ROOT / "Makefile")))

comparisons = []
for before, after in zip(summaries, summaries[1:]):
    row = dict(before=before["version"], after=after["version"],
               incremental_speedup=before["cycles"] / after["cycles"])
    for metric in ("cycles", "retired_instructions", "cpu0_L1D_load_misses", "cpu0_L2C_load_misses", "dram_read_requests"):
        row[f"{metric}_change_percent"] = 100 * (after[metric] / before[metric] - 1)
    comparisons.append(row)
write_csv("summary.csv", summaries)
write_csv("raw_counters.csv", raw)
write_csv("comparisons.csv", comparisons)
write_csv("provenance.csv", provenance)
print(json.dumps(dict(summary=summaries, comparisons=comparisons), indent=2))
