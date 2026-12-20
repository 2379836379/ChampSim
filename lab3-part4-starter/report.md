## 1. Lab 3 Part 4

本实验比较原始 Reference、第一类优化的三个消融版本 1a/1b/1c，以及使用阶段流水融合的版本 2。在官方输入及完整 ROI 测量下，版本 1c 的加速比为 **6.0377×**，版本 2 为 **7.5153×**。版本 2 使用 34,382,408 个周期完成任务，比 Reference 减少 **86.69%**，是当前已测方案中的最终选择。

## 2. 实验设置

| 项目 | 设置 |
|---|---|
| 时间点 T | 512 |
| 设备 D | 64 |
| 每设备通道数 | 16 |
| 过滤级数／每级点数 | 4/4 |
| 模式、随机种子 | `stress`、123 |
| 原始输入范围 | [-10000, 10000] |
| 输入大小 | 2,097,152 B = 2 MiB |

当前 Makefile 的固定编译选项为：
```text
-std=c++17 -O2 -fno-tree-vectorize -fno-tree-slp-vectorize
-fno-unroll-loops -fno-pie -no-pie -Wall -Wextra -Werror
```

硬件依据 part4_config.json：

| 部件 | 固定设置 |
|---|---|
| CPU | 单核，4 GHz，ROB 352，bimodal，basic_btb，误预测惩罚 15 |
| L1I | 64 sets × 8 ways × 64 B = 32 KiB；无预取；16 MSHRs；tag/fill 吞吐参数 1/1 |
| L1D | 64 sets × 12 ways × 64 B = 48 KiB；next_line；16 MSHRs；tag/fill 吞吐参数 1/1 |
| L2C | 2048 sets × 16 ways × 64 B = 2 MiB；无预取；20 MSHRs；tag/fill 吞吐参数 4/4 |
| 层次与替换 | 分离 L1I/L1D → L2C → DRAM，无 LLC，LRU |
| 行大小、页大小 | 64 B、4 KiB |

## 3. 优化方案

### 3.1 Reference：按通道跨时间扫描

reference.cc使用 `stage → channel → device → time` 顺序，两个完整的 int32 临时数组 a、b 交替作为阶段输出。每个数组 2 MiB，共 4 MiB，构造时清零。每阶段完成后，下一阶段重新遍历完整结果，最终还复制有效后缀至 `output.filtered`。

官方维度下，固定设备和通道后沿时间前进的地址步长为 `64×16×4 = 4096 B`。一次标量访问只处理所在 64 B 行中的一个 4 B 值，但跨通道的缓存行复用距离很长，完整阶段间的中间值复用距离也很长。4 KiB 步长还可能带来组冲突和 TLB 压力，单靠总容量无法保证命中。单个完整数组已经占满名义 L2 容量，输入、输出和多个临时数组会竞争缓存。

### 3.2 1a：仅循环改序

student-1a.cc把每阶段顺序改成 `time → device → channel`，保留清零的两个 vector、四次完整阶段扫描和最后复制，作为第一项改动。

最内层连续处理 16 个通道，即一个设备时间点的 64 B 数据。若起始地址行对齐，这恰好是一条缓存行。

一个时间维度大小为 4096 B，四片源数据加一片目标数据约 20 KiB，低于 48 KiB L1D 容量。完整 a、b 仍占 4 MiB，阶段之间的大范围重读仍存在。

### 3.3 1b：在 1a 基础上消除最终复制

student-1b.cc保留前面阶段，在最后阶段把结果直接写到紧凑的 `output.filtered`，不再先写完整临时数组再调用 `std::copy`。

官方输入下，被省去的复制包含 **2,048,000 B 源读取和同样大小的目标写入**，合计约 3.906 MiB 的数组访问。

### 3.4 1c：在 1b 基础上取消临时数组清零

student-1c.cc将 value-initialized 的 `vector<int32_t>` 替换为 `unique_ptr<int32_t[]>` 管理的 `new int32_t[count]`。没有括号初始化，因此去掉两个数组总计 **4,194,304 B = 4 MiB** 的显式元素清零。

未初始化区域不会被读取：第 s 阶段开始于 `t=3(s+1)`，其最早读取的历史时间为 `t-3=3s`，是上一阶段的起点。上一阶段已经把所需范围完整写入；第一阶段则读取原始输入，因此不需要依靠零值。

### 3.5 版本 2：按设备流水融合四阶段

student-2.cc使用 `device → time` 顺序，在每个时间点依次推进四个阶段。`filter_row()` 的通道循环仍逐个调用 `condition()`。前面三阶段的结果写入 `ring[3][4][16]`，最后阶段直接写最终输出，之后仍调用原有 `summarize()`。

各阶段在 `t=3、6、9、12` 开始生效。每个中间阶段只保留当前及过去三个时间点，环形槽号为 `t % 4`。存储需求为：

```text
3 个中间阶段 × 4 个时间槽 × 16 通道 × 4 B = 768 B
```

这把完整临时数组的 4 MiB 存储改为栈上 768 B 历史区。768 B 等价于 12 条缓存行的有效负载，低于 L1D 容量。

每个时间点产生的中间数据立即参与下一阶段，随后只为未来三个时间点保留。原先前面三阶段要向大数组写入 `6,217,728 B` 有效中间结果；版本 2 仍计算并写入同样数量的中间值，但反复覆盖同一小片历史区，主要收益来自把这些访问留在上层缓存。

## 4. 受控对比设计

| 版本 | 滤波访问顺序 | 最终直接输出 | 临时缓冲区清零 | 中间存储 |
|---|---|---|---|---|
| Reference | stage→channel→device→time | 否 | 是 | 两个完整数组 |
| 1a | stage→time→device→channel | 否 | 是 | 两个完整数组 |
| 1b | 前三阶段同 1a，第四阶段单独直接写出 | 是 | 是 | 两个完整数组 |
| 1c | 同 1b | 是 | 否 | 两个完整数组 |
| 2 | device→time→stage，每阶段处理通道行 | 是 | 否 | 三个四行环形缓冲区 |

本实验没有引入可调参数，因此使用受控对比替代参数扫描。

## 5. 实测结果

### 5.1 完整任务周期与加速比

| 版本 | ROI 指令长度 | 实测退休指令数 | 周期 | 相对 Reference 加速比 | IPC |
|---|---:|---:|---:|---:|---:|
| Reference | 58,816,003 | 58,816,003 | 258,395,788 | 1.0000× | 0.2276 |
| 1a | 70,439,881 | 70,439,881 | 69,544,473 | 3.7155× | 1.0129 |
| 1b | 68,904,863 | 68,904,863 | 50,782,168 | 5.0883× | 1.3569 |
| 1c | 64,711,741 | 64,711,741 | 42,796,921 | 6.0377× | 1.5121 |
| 2 | 67,480,306 | 67,480,306 | 34,382,408 | 7.5153× | 1.9626 |

五组退休指令数都精确达到各自 ROI 长度，没有把额外 8192 条 padding 算进去。Reference 的指令最少但周期最多，说明不能只按指令数判断性能。

### 5.2 L1D LOAD

| 版本 | LOAD hits | LOAD misses（含合并） | 其中 miss_merge | LOAD 总访问 | 缺失率 |
|---|---:|---:|---:|---:|---:|
| Reference | 5,691,324 | 5,166,800 | 3,086,436 | 10,858,124 | 47.5846% |
| 1a | 10,413,755 | 451,955 | 435,053 | 10,865,710 | 4.1595% |
| 1b | 8,366,322 | 448,882 | 432,533 | 8,815,204 | 5.0921% |
| 1c | 8,410,663 | 404,847 | 379,297 | 8,815,510 | 4.5924% |
| 2 | 9,316,470 | 219,574 | 185,095 | 9,536,044 | 2.3026% |

### 5.3 L2C LOAD

| 版本 | LOAD hits | LOAD misses（含合并） | 其中 miss_merge | LOAD 总访问 | 缺失率 |
|---|---:|---:|---:|---:|---:|
| Reference | 262,281 | 1,818,217 | 0 | 2,080,498 | 87.3934% |
| 1a | 20 | 17,021 | 0 | 17,041 | 99.8826% |
| 1b | 11 | 16,477 | 0 | 16,488 | 99.9333% |
| 1c | 0 | 25,691 | 0 | 25,691 | 100.0000% |
| 2 | 253 | 34,256 | 0 | 34,509 | 99.2669% |

### 5.4 DRAM 读请求

| 版本 | RQ ROW_BUFFER_HIT | RQ ROW_BUFFER_MISS | DRAM 读请求合计 |
|---|---:|---:|---:|
| Reference | 125,267 | 5,762,990 | 5,888,257 |
| 1a | 13,165 | 409,020 | 422,185 |
| 1b | 13,537 | 343,622 | 357,159 |
| 1c | 2,826 | 288,384 | 291,210 |
| 2 | 3,216 | 185,869 | 189,085 |

## 6. 从访问模式到周期变化的解释

### 6.1 循环改序

Reference→1a 没有减少源码中需要处理的滤波元素，动态指令增加 19.76%，条件分支误预测数也从 38,759 增至 165,769。但 L1D LOAD 缺失从 5,166,800 降到 451,955，DRAM 读请求从 5,888,257 降到 422,185，最终周期减少 73.09%。

这与连续消费缓存行、缩短同一时间窗口的复用距离相符。尽管完整中间存储不变，热点由长距离跨通道重访转向约 20 KiB 的时间窗口，使更多访问在上层缓存完成，IPC 从 0.2276 提升至 1.0129。

与此同时 L2 LOAD 缺失率从 87.39% 升到 99.88%，但其 LOAD 请求总数从 2,080,498 降到 17,041。

### 6.2 消除复制

1a→1b 省去最终结果重读和重写，L1D LOAD 总访问从 10,865,710 降到 8,815,204，减少 2,050,506 次。LOAD miss 只减少 3,073 次，缺失率反而由 4.1595% 升至 5.0921%。

这种变化说明被消除的访问里有大量原本可命中的访问。下游 DRAM 读请求下降 15.40%，周期下降 26.98%，加速比达到 5.0883×。

### 6.3 取消清零

1b→1c 去掉两个临时数组的清零后，指令减少 6.09%，周期减少 15.72%，DRAM 读请求减少 18.46%。

| 指标 | 1b | 1c |
|---|---:|---:|
| L1D WRITE 总访问（hit+miss） | 6,274,287 | 2,080,158 |
| L2C RFO misses | 195,477 | 129,949 |
| L2C PREFETCH misses | 144,930 | 135,260 |
| L2C LOAD misses | 16,477 | 25,691 |

L1D WRITE 访问减少 4,194,129 次，与清零实现产生大量写访问这一机制相符。写缺失引起的写分配可形成下游读请求，因此去掉写操作也会减少 DRAM RQ。

### 6.4 流水融合

1c→2 指令增加 4.28%，L1D LOAD 总访问增加约 8.17%。环形索引、阶段启动判断、栈上历史访问和不同代码生成均可能增加工作。

中间值在小型历史区快速复用，L1D LOAD miss 从 404,847 降到 219,574，下降 45.76%；L1D WRITE miss 从 2,053,779 降到 513,607，而 WRITE hit 从 26,379 增至 1,819,570，支持了中间写入更集中于缓存的解释。

| 指标 | 1c | 2 |
|---|---:|---:|
| L2C LOAD misses | 25,691 | 34,256 |
| L2C PREFETCH misses | 135,260 | 89,964 |
| L2C RFO misses | 129,949 | 64,764 |
| DRAM 读请求 | 291,210 | 189,085 |

L2 的需求 LOAD miss 增加，但预取及写分配相关缺失显著减少，DRAM 读请求合计下降 35.07%。

相应代价也可以观察到：L1D `useless prefetch` 从 2,590 增到 33,591，与设备优先的跨时间访问不如全数组连续扫描匹配 next_line 的相符。

最终 IPC 从 1.5121 提升到 1.9626，足以抵消额外指令，周期从 42,796,921 降至 34,382,408。相对 1c 再快 1.2447×，相对 Reference 为 7.5153×。

## 7. 结论

最终选择版本 2，它在相同官方输入和完整 ROI 口径下周期最少。与 Reference 相比，它的周期减少 86.69%，L1D LOAD 缺失减少 95.75%，DRAM 读请求减少 96.79%。

实验展示了两类不同收益：第一类通过连续访问、消除复制和取消无用初始化减少数据搬运；第二类把中间值的复用距离压缩到少数时间点，使大数组的阶段间通信转为小型历史区通信。四个优化版本并非每项指标都单调改善，但完整任务周期持续下降。

## 8. 数据文件

| 版本 | 源码 | stats | 模拟日志 | trace metadata |
|---|---|---|---|---|
| Reference | [reference.cc](reference.cc) | [reference.stats.json](results/reference.stats.json) | [reference.log](results/reference.log) | [reference metadata](traces/reference.champsimtrace.xz.json) |
| 1a | [student-1a.cc](student-1a.cc) | [student.stats1a.json](results/student.stats1a.json) | [student1a.log](results/student1a.log) | [1a metadata](traces/student.champsimtrace1a.xz.json) |
| 1b | [student-1b.cc](student-1b.cc) | [student.stats1b.json](results/student.stats1b.json) | [student1b.log](results/student1b.log) | [1b metadata](traces/student.champsimtrace1b.xz.json) |
| 1c | [student-1c.cc](student-1c.cc) | [student.stats1c.json](results/student.stats1c.json) | [student1c.log](results/student1c.log) | [1c metadata](traces/student.champsimtrace1c.xz.json) |
| 2 | [student-2.cc](student-2.cc) | [student.stats2.json](results/student.stats2.json) | [student2.log](results/student2.log) | [2 metadata](traces/student.champsimtrace2.xz.json) |


### 8.1 原始计数与派生 CSV

本次新增的 [report-data](report-data/) 保存以下结果：

- [summary.csv](report-data/summary.csv)：各版本 ROI 长度、实测退休指令数、周期、加速比、IPC、L1D/L2C LOAD hits/misses/miss_merge/访问数/缺失率、DRAM RQ 原始分项与合计。
- [raw_counters.csv](report-data/raw_counters.csv)：L1D/L2C 各请求类型的原始 hit、miss、miss_merge，辅助预取及延迟计数、DRAM 各通道计数、core 指令与周期。缓存数组逐核心保留，DRAM 逐通道保留。
- [comparisons.csv](report-data/comparisons.csv)：相邻版本增量加速比，以及周期、指令、LOAD miss 和 DRAM 请求的百分比变化。
- [provenance.csv](report-data/provenance.csv)：输入文件路径、stats 和 trace 哈希、采集二进制与 tracer 哈希、当前版本源码/Makefile/硬件 JSON 哈希。

### 8.2 make check
- results/student-check1a.log
- results/student-check1b.log
- results/student-check1c.log
- results/student-check2.log

### 8.3 复测方法

复测 1a/1b/1c 时同步替换源码、trace 名称、metadata 路径和结果名称。

```bash
cd "$CHAMPSIM_ROOT/lab3-part4-starter"
cp student-2.cc student.cc
make -B bin/telemetry_student
make check

python3 capture_trace.py --pin-root "$PIN_ROOT" \
  --tracer tracer/obj-intel64/champsim_tracer.so \
  --output traces/student-2-rerun.champsimtrace.xz -- \
  ./bin/telemetry_student --times 512 --devices 64 --seed 123 --pattern stress

N_STUDENT=$(python3 -c 'import json; print(json.load(open("traces/student-2-rerun.champsimtrace.xz.json"))["roi_instructions"])')
"$CHAMPSIM_ROOT/bin/champsim_part4" --warmup-instructions 0 \
  --simulation-instructions "$N_STUDENT" \
  --json results/student-2-rerun.stats.json \
  traces/student-2-rerun.champsimtrace.xz > results/student-2-rerun.log
```


