Part 4: Cache-Aware Optimization of a
Telemetry Analysis Program

Performance and Cache Statistics
Read the simulation-phase region of interest (ROI) from the native JSON. With one core, read
roi.cores[0].instructions and roi.cores[0].cycles . The task speedup is
speedup = reference_cycles / optimized_cycles
The original implementation has speedup 1; higher is better. This is a full-task cycle ratio,
which is different from the Part 2 prefetcher IPC ratio.
For every version you report, extract the counters and calculate these values yourself
ROI instruction length, measured retired instructions, cycles and task speedup.
L1D and L2C LOAD hits, LOAD misses and LOAD miss rate. Read cpu0_L1D and
cpu0_L2C ; sum per-core arrays where present. Miss rate is misses / (hits +
misses) ; report N/A when the denominator is zero. Keep the native miss counts,
including merged misses.
DRAM read requests: sum RQ ROW_BUFFER_HIT + RQ ROW_BUFFER_MISS over the ROI's
DRAM channels. These are memory-controller counts, not CPU LOAD counts.
Store raw counters and derived results in clearly labelled CSV files, and keep the native JSON
and stdout logs. Prefetch Accuracy/Coverage are not required here, because the prefetcher
is fixed. IPC, branch and TLB counters can support your analysis, but the score uses cycles
only.
Discuss absolute traffic as well as miss rates: a lower cache level may see fewer requests
even when its local miss rate goes up. Compare your working-set estimates with cache
capacity, cache-line usage and the measured changes. When you add packing or other extra
work, include its cost in the explanation.
Experiments and Report
Present the original implementation and at least two optimization versions, with a clear
reason for each change. All final performance comparisons use the official medium input
and the complete-ROI method above.
If a choice has a tunable parameter, compare at least three settings while keeping
everything else fixed. The same runs can count as both your parameter sweep and your
optimization versions. If your approach has no tunable parameter, provide an equivalent set
of controlled comparisons or ablations. Explain improvements and regressions, estimate the
working set that is actually reused, and justify your final implementation with
measurements.
Your report should let a reader follow a change from code to access pattern, from access
pattern to cache behavior, and from cache behavior to complete-task cycles. Correctnessonly inputs are fine for debugging, but their performance is not the official result.

Deliverables
Submit:
1. Your final student.cc , any added helpers, the complete starter sources and build files,
and the fixed JSON. Identify every intermediate version used in the report.
2. The correctness-check output, and the reference and final traces with their capture
metadata and logs.
3. Native ChampSim JSON and stdout logs for the baseline and all reported versions, plus
the raw counter CSV and your independently calculated metric tables.
4. The report's design progression, controlled experiments, working-set reasoning and
final choice. Record the compiler and ChampSim versions, the exact
build/capture/simulation commands, and the mapping from sources to results.
See Submission for the combined project archive and grading breakdown.