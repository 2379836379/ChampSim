./config.sh lab3_config2.json
make -j $(nproc)

./bin/champsim_ip_stride --warmup-instructions 20000000 --simulation-instructions 100000000 traces/shell_sort.champsimtrace.xz > result/lab3/ip_stride_sort.txt
./bin/champsim_ip_stride --warmup-instructions 20000000 --simulation-instructions 100000000 traces/gemm.champsimtrace.xz > result/lab3/ip_stride_gemm.txt

./bin/champsim_no --warmup-instructions 20000000 --simulation-instructions 100000000 traces/shell_sort.champsimtrace.xz > result/lab3/no_sort.txt
./bin/champsim_no --warmup-instructions 20000000 --simulation-instructions 100000000 traces/gemm.champsimtrace.xz > result/lab3/no_gemm.txt

./bin/champsim_next_line --warmup-instructions 20000000 --simulation-instructions 100000000 traces/shell_sort.champsimtrace.xz > result/lab3/next_line_sort.txt
./bin/champsim_next_line --warmup-instructions 20000000 --simulation-instructions 100000000 traces/gemm.champsimtrace.xz > result/lab3/next_line_gemm.txt