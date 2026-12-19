Part 4: Cache-Aware Optimization of a
Telemetry Analysis Program
A device gateway records sensor readings in arrival order. An offline program filters these
readings through four stages and builds a health report for groups of devices. Your job is to
make this program run faster on a fixed ChampSim machine by helping it use the cache
hierarchy better. The outputs must stay exactly the same.
Part 4 is worth 6 points. Most of the points are for designing and explaining experiments.
Performance is judged by one number: the number of cycles needed to finish the whole
task.
Starter Program and Business Function
Download and extract the Part 4 starter package. It contains the original program, a copy for
you to optimize, the fixed arithmetic and checking driver, a ChampSim configuration, and a
trace capture tool. It does not contain optimized implementations.
File Purpose
telemetry.h Fixed data types, constants and the four-point arithmetic
primitive
reference.cc Original pipeline and the provided health-report calculation
student.cc Starting version of telemetry::analyze() ; this is the file you
optimize
driver.cc Generates the input, marks the measured region, verifies the
full output and can export CSV
Makefile Fixed compiler flags; builds the reference and student
executables separately
part4_config.json Complete fixed ChampSim configuration
capture_trace.py
Captures the complete computation as a trace and records its
instruction length
File Purpose
tracer/
Course-format Pin tracer and build files, with ROI symbol
support
The one input used for the performance score is:
Parameter Value
Time samples ( T ) 512
Devices ( D ) 64
Channels per device 16
Filter stages / points per stage 4 / 4
Input pattern / seed stress / 123
Input readings Signed 32-bit integers in [-10000, 10000]
Input size 2 MiB
The sixteen channels stand for different measurements, such as temperature, vibration,
current, voltage, pressure and flow. Every channel affects the output.
The original program is correct. Its problem is how it moves data: each stage writes its
complete output to an array, and the next stage reads that array back. The arrays are large,
so the program keeps streaming data through the cache instead of reusing what is already
there. This is what you will improve.
Only the medium input above is used for scoring. The checker also runs small inputs, and
hidden correctness tests may change the data, seed and medium dimensions, including
incomplete device groups and block tails. These never change: sixteen channels, four
stages and four history points per stage.
Exactly What the Program Computes
The input is stored in acquisition order [time][device][channel] :
input.data[(t * D + d) * 16 + c]
Start with x[0] = input . For each stage s = 0, 1, 2, 3 , every device, every channel, and
every time t >= 3*(s+1) :
weighted = x[s][t,d,c] + 2*x[s][t-1,d,c]
+ 3*x[s][t-2,d,c] + 4*x[s][t-3,d,c]
value = weighted / 10
limit = 2400 - 100*s + 50*(c % 4)
x[s+1][t,d,c] = clamp(value, -limit, limit)
Use signed 64-bit accumulation. Division is integer division toward zero, and the result is
clamped after every stage. You do not need to design this filter yourself: the supplied
condition() primitive already implements it.
After four stages, only times 12 <= t < T are valid. Store every final filtered value at:
output.filtered[((t - 12) * D + d) * 16 + c]
Then, for each valid time, compute the risk of a device as the sum of the absolute values of
its sixteen final readings. Its alert threshold is
threshold[d] = 600*16 + (19*d) % (400*16)
A device is in alert when its risk is strictly greater than its threshold. For each group of up
to sixteen devices, report the total risk, the number of devices in alert, and the maximum
device risk. The last group may contain fewer devices. The report layout is [t-12][group] ,
with ceil(D/16) groups. summarize() already does this part.
What You May Change
The input, every final filtered reading and every report field must stay the same. Keep the
per-stage weighted sum, the integer truncation, the clamping, and the main O(stages * T *
D * channels * history) computation.
You may reorganize loops, change internal data layouts, process the data in blocks, pack
values into smaller types, fuse loops or stages that can be fused, and reuse samples or
weighted = x[s][t,d,c] + 2*x[s][t-1,d,c]
+ 3*x[s][t-2,d,c] + 4*x[s][t-3,d,c]
value = weighted / 10
limit = 2400 - 100*s + 50*(c % 4)
x[s+1][t,d,c] = clamp(value, -limit, limit)
output.filtered[((t - 12) * D + d) * 16 + c]
threshold[d] = 600*16 + (19*d) % (400*16)
intermediate values that are already loaded. For each change, explain why the result is still
the same.
All data-dependent work must stay inside analyze() : preprocessing, initialization, copying
and building the report. The input is read-only. Use single-threaded scalar C++ with the
supplied compiler flags. Keep the fixed headers, reference implementation, driver, ROI
markers, tracer and hardware configuration. You may add your own helper files, but add
them only to the student executable's build dependencies and command, with the flags
unchanged.
These are outside the scope of this lab: prefix sums or running updates of window
aggregates, FFT-based filtering, collapsing stages, skipping required contributions, changing
the input or the task size, and precomputed answers. Keeping history samples for later
reuse is allowed, as long as each valid output is still computed from the prescribed
contributions. Hidden tests check the output; source review also checks that the required
computation structure is preserved. The grader uses the original course driver and
reference files.
Build and Check
Use the Linux environment prepared in Project 1. After extracting the archive:
cd part4-starter
make -j2
make check
./bin/telemetry_student --pattern demo --csv health-report.csv
make check compares every filtered reading and report field on several inputs. The demo
writes a readable device-group report with quiet periods, short spikes and sustained faults.
It is not the official stress performance input.
The fixed build flags are:
-std=c++17 -O2 -fno-tree-vectorize -fno-tree-slp-vectorize
-fno-unroll-loops -fno-pie -no-pie -Wall -Wextra -Werror
The reference executable is built separately from student.cc . On every normal run, the
driver checks the complete output outside the measured region and prints JSON with
verified: true and a checksum. The checksum is only for reproducibility; the check itself
compares the actual arrays and report fields. Do not use native wall-clock time as the
ChampSim performance result.
Fixed Hardware Platform
Use part4_config.json. It keeps the Part 2 shared hardware platform and fixes L1D
next_line for every implementation.
Component Fixed setting
CPU One core, 4 GHz, ROB 352, bimodal , basic_btb ,
mispredict penalty 15
L1I 64 sets × 8 ways = 32 KiB; no ; 16 MSHRs; tag/fill 1/1
L1D 64 sets × 12 ways = 48 KiB; next_line ; 16 MSHRs; tag/fill
1/1
L2C 2048 sets × 16 ways = 2 MiB; no ; 20 MSHRs; tag/fill 4/4
Hierarchy /
replacement Split L1I/L1D → L2C → DRAM; no LLC; LRU
Cache line / page 64 B / 4 KiB
Cache delays Course ChampSim's default calculation, with no manual
latency overrides
The program is what you optimize. Keep this hardware fixed, including L1I and the
prefetchers.
Set the paths to your installations and build the supplied tracer and simulator:
export CHAMPSIM_ROOT=/absolute/path/to/ChampSim
export PIN_ROOT=/absolute/path/to/pin
export PART4_ROOT="$PWD"
make -C tracer PIN_ROOT="$PIN_ROOT"
cd "$CHAMPSIM_ROOT"
./config.sh --no-compile-all-modules "$PART4_ROOT/part4_config.json"
make -j8
cd "$PART4_ROOT"
Measure the Complete Task
A faster implementation executes fewer instructions. So instead of simulating a fixed 100Minstruction window, we capture the whole call to the analysis function for each version
and measure exactly its own instruction count, with zero warmup.
The fixed driver places roi_begin and roi_end around the computation. Input generation,
driver checks and CSV export are outside this region. Everything the analysis function does is
measured, including temporary allocation, initialization, packing and report construction.
Capture the reference and your current student implementation:
python3 capture_trace.py --pin-root "$PIN_ROOT" \
--tracer tracer/obj-intel64/champsim_tracer.so \
--output traces/reference.champsimtrace.xz -- \
./bin/telemetry_reference --times 512 --devices 64 --seed 123 --pattern
stress
python3 capture_trace.py --pin-root "$PIN_ROOT" \
--tracer tracer/obj-intel64/champsim_tracer.so \
--output traces/student.champsimtrace.xz -- \
./bin/telemetry_student --times 512 --devices 64 --seed 123 --pattern
stress
A capture succeeds only if the ROI completes and the driver verifies the output. It writes the
compressed trace, a .xz.json metadata file containing roi_instructions , and a
.xz.capture.log . Compression is streamed, so the large uncompressed trace is never
stored. Use a new filename for each experiment; --force replaces an existing capture after
a successful run.
The trace file contains 8192 extra lookahead records after the ROI. They stop the simulator
from reaching the end of the trace while it is still fetching the last task instructions. Do not
count them: use roi_instructions from the metadata, not the number of records in the
file. Truncated captures, or captures that hit the safety limit, are rejected.
Run the two complete tasks, each with its own instruction count:
mkdir -p results
N_REFERENCE=$(python3 -c 'import json;
print(json.load(open("traces/reference.champsimtrace.xz.json"))
["roi_instructions"])')
N_STUDENT=$(python3 -c 'import json;
print(json.load(open("traces/student.champsimtrace.xz.json"))
["roi_instructions"])')
"$CHAMPSIM_ROOT/bin/champsim_part4" --warmup-instructions 0 \
--simulation-instructions "$N_REFERENCE" --json
results/reference.stats.json \
traces/reference.champsimtrace.xz > results/reference.log
"$CHAMPSIM_ROOT/bin/champsim_part4" --warmup-instructions 0 \
--simulation-instructions "$N_STUDENT" --json results/student.stats.json \
traces/student.champsimtrace.xz > results/student.log
Check that each run finishes and that the retired instruction count reaches the requested
ROI length. A small overshoot is normal. An incomplete run is not a final result. Different
versions may have different instruction counts and IPC; the only requirement is that all of
them process the same input and produce the same output.
You may reuse an earlier reference capture and simulation across experiments when the
reference sources, compiler version and flags, input, tracer and format, hardware and
measurement method all match. Keep its metadata, binary/source provenance and logs.
Regenerate the baseline when any of these change.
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
