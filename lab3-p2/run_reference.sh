#!/usr/bin/env bash
# Optional new experiments. These configurations did NOT produce p2/*.txt.
set -euo pipefail

cd -- "$(dirname -- "${BASH_SOURCE[0]}")/.."
output_dir="lab3-p2/reference_results"
mkdir -p "$output_dir/configs"
git rev-parse HEAD > "$output_dir/revision.txt"
git diff > "$output_dir/tracked_source.patch"
sha256sum traces/shell_sort.champsimtrace.xz traces/gemm.champsimtrace.xz > "$output_dir/traces.sha256"

for prefetcher in no next_line ip_stride; do
    config="lab3-p2/configs/reference_${prefetcher}.json"
    cp "$config" "$output_dir/configs/"
    ./config.sh "$config" > "$output_dir/config_${prefetcher}.log" 2>&1
    make -j "$(nproc)" > "$output_dir/build_${prefetcher}.log" 2>&1
    for workload in shell_sort gemm; do
        "./bin/champsim_p2_reference_${prefetcher}" \
            --json "$output_dir/${prefetcher}_${workload}.json" \
            --warmup-instructions 20000000 \
            --simulation-instructions 100000000 \
            "traces/${workload}.champsimtrace.xz" \
            > "$output_dir/${prefetcher}_${workload}.txt" \
            2> "$output_dir/${prefetcher}_${workload}.stderr.txt"
    done
done
