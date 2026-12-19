export CHAMPSIM_ROOT=/champsim
export PART4_ROOT=/champsim/lab3-part4-starter
export PIN_ROOT=/pin-external-4.3-99850-gce5652921-gcc-linux

cp student-1c.cc student.cc
make -B bin/telemetry_student
make check

python3 capture_trace.py --pin-root "$PIN_ROOT" \
--tracer tracer/obj-intel64/champsim_tracer.so \
--output traces/reference.champsimtrace.xz -- \
./bin/telemetry_reference --times 512 --devices 64 --seed 123 --pattern stress

python3 capture_trace.py --pin-root "$PIN_ROOT" \
--tracer tracer/obj-intel64/champsim_tracer.so \
--output traces/student.champsimtrace1c.xz -- \
./bin/telemetry_student --times 512 --devices 64 --seed 123 --pattern stress

mkdir -p results
N_REFERENCE=$(python3 -c 'import json;
print(json.load(open("traces/reference.champsimtrace.xz.json"))
["roi_instructions"])')

N_STUDENT=$(python3 -c 'import json;
print(json.load(open("traces/student.champsimtrace1c.xz.json"))
["roi_instructions"])')

"$CHAMPSIM_ROOT/bin/champsim_part4" --warmup-instructions 0 \
--simulation-instructions "$N_REFERENCE" --json results/reference.stats.json \
traces/reference.champsimtrace.xz > results/reference.log

"$CHAMPSIM_ROOT/bin/champsim_part4" --warmup-instructions 0 \
--simulation-instructions "$N_STUDENT" --json results/student.stats1c.json \
traces/student.champsimtrace1c.xz > results/student1c.log