./config.sh lab3_config1.json
make -j $(nproc)

./bin/champsim_proj3_baseline --json result/lab3/baseline_capacity.json --warmup-instructions 20000000 --simulation-instructions 100000000 traces/cache-capacity.champsimtrace.xz > result/lab3/baseline_capacity.txt
./bin/champsim_proj3_baseline --json result/lab3/baseline_conflict.json --warmup-instructions 20000000 --simulation-instructions 100000000 traces/cache-conflict.champsimtrace.xz > result/lab3/baseline_conflict.txt

./bin/champsim_proj3_baseline --json result/lab3/1.3B_capacity.json --warmup-instructions 20000000 --simulation-instructions 100000000 traces/cache-capacity.champsimtrace.xz > result/lab3/1.3B_capacity.txt
./bin/champsim_proj3_baseline --json result/lab3/1.3C_capacity.json --warmup-instructions 20000000 --simulation-instructions 100000000 traces/cache-capacity.champsimtrace.xz > result/lab3/1.3C_capacity.txt

./bin/champsim_proj3_baseline --json result/lab3/1.4A_conflict.json --warmup-instructions 20000000 --simulation-instructions 100000000 traces/cache-conflict.champsimtrace.xz > result/lab3/1.4A_conflict.txt
./bin/champsim_proj3_baseline --json result/lab3/1.4C_conflict.json --warmup-instructions 20000000 --simulation-instructions 100000000 traces/cache-conflict.champsimtrace.xz > result/lab3/1.4C_conflict.txt