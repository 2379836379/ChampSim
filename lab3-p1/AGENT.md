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