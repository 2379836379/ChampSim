Evaluation and Grading Criteria
Your prefetcher implementation will be evaluated using a suite of ChampSim trace
workloads (including both prefetch-sensitive and undisclosed hidden benchmarks).
All baseline and custom prefetchers must run on the shared evaluation platform defined in
Part 2, with 20M warmup instructions followed by 100M simulation instructions per trace.
Attach your prefetcher only to L1D. Do not use your optimized Part 1 cache configuration.
The same fixed platform and instruction window apply to hidden benchmarks and
leaderboard runs.
Extract the counters and calculate the metrics yourself using the definitions, formulas, and
zero-denominator rules in Part 2. Submit raw logs, counter CSV files, and calculated results
for baseline and custom prefetchers.
Reuse Part 2 Baselines
You may reuse the six Part 2 baseline results ( no , next_line , and ip_stride on both
workloads) when they use the same simulator revision, baseline implementations,
CPU/cache/memory configuration, trace files and starting positions, and 20M warmup
+ 100M measurement window. Identify the reused runs and include their original
configurations, logs, counters, and calculated results. If these conditions differ, rerun the
affected baselines.
With matching Part 2 results, Part 3 requires only two additional final simulations: your
custom prefetcher on shell_sort and on gemm . The final comparison contains eight cases
(four prefetchers × two workloads), with six cases reused and two newly measured.
Additional debugging, tuning, or ablation runs are optional.

he ranking uses that result. The online evaluation and the local 16-
trace suite share only two traces, 603.bwaves_s-1080B.champsimtrace.xz and 654.roms_s-
1021B.champsimtrace.xz ; the other evaluation traces differ, so treat your local score as a
rough self-check rather than a prediction of your rank.
Grading Structure
Part 3 contributes 11 points: 5 points for the paper summary and 6 points for design,
implementation, and performance. The 6 points count toward the 18-point experimental
component of the project.
1. Paper Summary (5 pts): Background and motivation: 1 pt; core architecture and
prediction mechanisms: 3 pts; design insights: 1 pt.
2. Prefetcher Design & Implementation (2 pts): Students should provide:
Description of their prefetcher design.
Motivation behind the design choices.
Explanation of prediction mechanisms and metadata structures.
Correct implementation in ChampSim.
Analysis of IPC, accuracy, coverage estimate, and speedup
Performance Evaluation (4 pts):
Absolute Performance (2 pts): Obtain score >= 100 with the local lab3-autorun.py to earn the full 2 points.
Relative Ranking (up to 2 pts): Ranked by the geometric mean IPC ratio relative
to next_line . See Relative Ranking for the metric, bands and evaluation details.
Deliverables
Please run your implemented prefetcher on the test workloads
( shell_sort.champsimtrace.xz and gemm.champsimtrace.xz ). Submit the
following deliverables:
1. Source Code: Submit both prefetcher/my_prefetcher/my_prefetcher.h
and prefetcher/my_prefetcher/my_prefetcher.cc , plus any other files
needed by your implementation.
2. Paper Summary: A 1–2 page PDF document summarizing the Hyperion
paper:
Background
Core Design/Mechanisms
Key insights for prefetcher design
3. Prefetcher Design Report: Include:
Overview of your prefetcher architecture.
Explanation of prediction algorithms and metadata structures.
Comparison with existing approaches.
4. Lab Report: Include tables or figures comparing:
IPC
Accuracy
Coverage estimate
Speedup
Compare your implementation with:
no prefetcher
next_line
ip_stride
Your proposed prefetcher
Provide a discussion explaining:
Why your prefetcher improves or regresses on particular workloads.
Which access patterns are difficult to predict.
Potential limitations and future improvements.
