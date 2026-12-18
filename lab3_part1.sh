./config.sh lab3_config.json
make -j $(nproc)

./bin/champsim_proj3_baseline --json result/lab3/baseline_capacity.json --warmup-instructions 20000000 --simulation-instructions 100000000 traces/cache-capacity.champsimtrace.xz > result/lab3/baseline_capacity.txt
./bin/champsim_proj3_baseline --json result/lab3/baseline_conflict.json --warmup-instructions 20000000 --simulation-instructions 100000000 traces/cache-conflict.champsimtrace.xz > result/lab3/baseline_conflict.txt