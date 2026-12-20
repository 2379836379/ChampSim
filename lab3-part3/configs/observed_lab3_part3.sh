./config.sh lab3_config3.json
make -j $(nproc)

./bin/champsim_my_prefetcher --warmup-instructions 20000000 --simulation-instructions 100000000 traces/shell_sort.champsimtrace.xz > result/lab3/my_prefetcher_sort.txt
./bin/champsim_my_prefetcher --warmup-instructions 20000000 --simulation-instructions 100000000 traces/gemm.champsimtrace.xz > result/lab3/my_prefetcher_gemm.txt

python3 lab3-auto-run.py --max-worker 4 --output-file result/lab3/local-result.json --config /home/ubuntu/ChampSim/lab3_config3.json