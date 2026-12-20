Part 1: Data Cache Capacity Allocation and
Associativity
Explore how data cache capacity, set mapping, associativity, and access latency affect
performance in ChampSim. Keep the instruction cache (L1I) unchanged and organize L1D
and L2C under an exact capacity budget. Your goal is to find the best configuration among
those you test, and explain its performance using cache statistics and configured latencies.
Use the course ChampSim environment from Project 1.
Access Patterns
cache-capacity mixes two regions. About 75% of its loads revisit a 96 KiB hot region; the
other 25% sweep through a 1 MiB warm region. Inside both regions, 64 B lines are visited in
a fixed pseudo-random order, so there is plenty of reuse but no simple sequential stride.
The total footprint is about 1.1 MiB: much larger than the 48 KiB L1D, but small enough for
the 2 MiB L2C. This trace therefore stresses L1D capacity without making L2C the bottleneck.
cache-conflict repeatedly touches 16 blocks spaced 4 KiB apart, in a fixed order that
repeats. For a 64-set cache with 64 B lines, the set stride is 4 KiB, so addresses 4 KiB apart
map to the same set. These 16 blocks therefore crowd into one L1D set (with 128 sets, they
alternate between two sets) instead of spreading across the cache; the 2 MiB L2C still
distributes them over different sets. With 6 or 12 L1D ways, the blocks cannot all stay
resident and conflict misses appear; with 24 ways, all 16 fit.
Build and Run
./config.sh lab3_config.json
make -j $(nproc)
mkdir -p results
Run the baseline on both traces from the ChampSim root:
./bin/champsim_proj3_baseline --json results/baseline_capacity.json --warmupinstructions 20000000 --simulation-instructions 100000000 traces/cachecapacity.champsimtrace.xz > results/baseline_capacity.txt
./bin/champsim_proj3_baseline --json results/baseline_conflict.json --warmupinstructions 20000000 --simulation-instructions 100000000 traces/cacheconflict.champsimtrace.xz > results/baseline_conflict.txt
All final comparisons must use 20M warmup + 100M measurement. Check that the run
completes and the final CPU statistics include at least 100M measured instructions.
For each modified configuration, you can save a separate JSON and use a distinct executable
name. You can then re-run config.sh and make , run the corresponding binary, and save its
stdout and JSON statistics under distinct result names.

3. Capacity Allocation Experiment
Use cache-capacity.champsimtrace.xz . Compare at least three L1D/L2C capacity
allocations under the exact budget. Keep L1I fixed. The following configurations are valid
starting points:
Configuration L1D
sets
L1D
ways
L1D
KiB
L2C
sets
L2C
ways
L2C
KiB
L1D
+
L2C
KiB
A: Baseline 64 12 48 2048 16 2048 2096
B 256 11 176 2048 15 1920 2096
C 256 27 432 2048 13 1664 2096
You may test additional valid configurations and refine your choices based on
measurements. Under this exact budget, ways may need to change along with capacity.
Explain these coupled changes.
Address the following questions:
Which tested allocation achieves the highest IPC, and what supports that conclusion?
How do the hot working set and reuse pattern explain L1D misses and L2C accesses?
Does a lower miss rate always produce higher IPC? Account for the configured
latencies.
Is there evidence that L2C capacity is insufficient?

4. Sets and Associativity Experiment
Use cache-conflict.champsimtrace.xz . Keep L1D capacity at 48 KiB, L2C at the full
baseline configuration, and L1I unchanged. Compare at least three L1D organizations:
L1D sets L1D ways L1D capacity
128 6 48 KiB
64 12 48 KiB
L1D sets L1D ways L1D capacity
32 24 48 KiB
The set/way product must remain constant. Changing sets also changes address mapping;
changing ways may change the default latency. Analyze both effects.
Address the following questions:
How can a working set smaller than the cache still cause frequent misses?
Which address bits select a set, and how do the trace's page offsets affect mapping?
Does increasing ways always improve performance when sets decrease at the same
time?
Which comparison most clearly isolates mapping conflicts from latency changes?
Use workload structure, warmup, and measured counters to support a conflict-miss
explanation. Ordinary miss counters do not directly classify misses as compulsory, capacity,
or conflict misses.

5. Measurements, Analysis, and Deliverables
Use the final Region of Interest Statistics, excluding warmup. For these load-based traces,
consistently use the LOAD rows of CPU 0's L1D and L2C:
Metric Definition
IPC Measured retired instructions / measured CPU cycles
Total cycles CPU cycles from the same measurement window
Local LOAD miss rate Cache LOAD MISS / cache LOAD ACCESS
LOAD MPKI 1000 × cache LOAD MISS / measured retired instructions
Also retain LOAD ACCESS, MISS, and MISS_MERGE counts, and record cache sets, ways,
capacities, MSHRs, and configured hit/fill latencies. Keep MISS and MISS_MERGE separate.
L2C only sees requests that missed in L1D. Its local miss rate can rise simply because fewer
requests reach it, so always read the rate together with the access count and MPKI.
If a cache has zero LOAD accesses, report its miss rate as N/A. If the text output does not list
a cache at all, check the JSON: zero counters mean the cache was never accessed, while
missing fields mean the run did not finish or the output is incomplete

Submit the following in your report and source archive:
1. Reproducible configurations: The baseline and every tested variant JSON,
course ChampSim revision, build/run commands, and successful build/run
evidence.
2. Capacity allocation results: At least three allocations on cache-capacity ,
with IPC, cycles, L1D/L2C LOAD counts, miss rates, MPKI, and configured
hit/fill latencies. Explain the best tested allocation using the measurements.
3. Associativity results: At least three fixed-capacity L1D organizations on
cache-conflict , with the same metrics. Explain the observed mapping
conflicts and latency effects.
4. Raw evidence: Original stdout and JSON statistics, plus the result tables in
CSV form. Discuss unchanged or degraded performance when observed; an
improvement is not required for every modification.
At minimum, run six simulations: three allocations on cache-capacity and
three organizations on cache-conflict . The baseline must be run separately on
each trace.