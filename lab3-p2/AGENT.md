Analyzing Statistics
Extract these counters from CPU 0 and L1D in the course version's statistics output, and
keep the original logs:
Field Meaning
instructions Instructions retired by CPU 0 during measurement
cycles Cycles used by CPU 0 during measurement
issued L1D prefetch requests that the cache accepted and sent out
useful Prefetch requests that actually helped (see below)
demand_misses L1D LOAD misses plus RFO misses
What useful counts. A prefetch is useful when its data is consumed before it is thrown
away. The simulator's L1D counter adds one in two cases: an access hits a line that is still
marked as prefetched, or a demand request arrives while the prefetch is still in flight and
merges with it. In the second case, both useful and demand_misses can increase for the
same access.
What demand_misses counts. ChampSim reports LOAD and RFO misses separately, so
calculate the sum yourself:
demand_misses = L1D LOAD MISS + L1D RFO MISS
Count miss events on real LOAD and RFO accesses only. Do not include prefetch requests,
writes/writebacks or translations. A demand access that merges with an outstanding
prefetch still counts as a miss in the simulator, so keep it: do not remove duplicates by
address. Use the same counting rule for every run.
Report four metrics:
IPC: instructions/cycles.
Accuracy: useful/issued.
Coverage estimate: useful/(useful + demand_misses).
Speedup: IPCpf/IPCno, using the same workload, platform and instruction window.
The no baseline has Speedup 1.
What Accuracy and Coverage tell you. Accuracy answers one question: of the prefetches
the cache sent out, how many paid off? Coverage estimate answers another: compared with
the demand misses that remain, how much traffic did prefetching cover? The second
number is only an estimate. The simulator's useful count can also include consumption by
writes, while demand_misses counts only LOAD and RFO, and a merged access can appear in
both. So it is not an exact fraction of the misses that prefetching removed. Prefetching also
changes cache pollution and execution timing.
If a denominator is zero, report N/A . For the no run, always report Accuracy and Coverage
as N/A , but keep its zero issued and useful counters. Do not measure or submit a lateprefetch count.
Reproducible Metric Calculation
Students are responsible for extracting and checking their own simulation counters and
calculating the metrics. Record the counters in a CSV with exactly these columns, one row
per workload/prefetcher pair:
workload,prefetcher,instructions,cycles,issued,useful,demand_misses
Include a no row for every workload. Keep raw counters as integers and ratios as fractions
(or label percentages explicitly in figures). Students must extract the counters and
calculate IPC, Accuracy, Coverage, and Speedup themselves using the formulas above.
Explain the mapping from simulator output fields to your raw counters.
For the prefetcher comparisons in Parts 2 and 3, check that each run completes, has valid
counters, and includes at least 100M measurement instructions. Use the same platform and
instruction window, include the matching no baseline, and apply the zero-denominator
rules above. Submit raw_counters.csv , your calculated results in metrics.csv , the
configurations, and the original logs.
Deliverables
Please run two prefetch-sensitive workloads ( shell_sort.champsimtrace.xz and
gemm.champsimtrace.xz ) across the three prefetcher configurations. The
remaining workloads ( spfa and binary_search ) are prefetch-insensitive and
optional.
Include figures or tables in your report presenting the four critical metrics (IPC,
Accuracy, Coverage estimate, and Speedup) across all six test cases:
Prefetchers: no (No prefetcher), next_line , ip_stride .
Workloads: shell_sort.champsimtrace.xz , gemm.champsimtrace.xz .
Cache Hierarchy: Use the fixed shared evaluation platform above, attaching
prefetchers to L1D .
In total, you will run 6 simulation runs (3 prefetcher configurations × 2
workloads)