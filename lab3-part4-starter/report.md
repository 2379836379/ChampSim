# Lab 3 Part 4：遥测分析程序的缓存优化实验报告

本实验比较原始 Reference、第一类优化的三个消融版本 1a/1b/1c，以及使用阶段流水融合的版本 2。在官方输入及完整 ROI 测量下，版本 1c 的加速比为 **6.0377×**，版本 2 为 **7.5153×**。版本 2 使用 34,382,408 个周期完成任务，比 Reference 减少 **86.69%**，是当前已测方案中的最终选择。

所有数值均重新读取当前 `results/` 和 `traces/` 中的文件计算，统一使用当前 Reference 的 **258,395,788 cycles**，不混用此前测量批次的数据。本报告依据本目录 [AGENT.md](AGENT.md) 的统计及实验要求，并结合 [README.txt](README.txt)、固定接口和源码说明计算语义。

## 1. 任务与固定计算语义

输入是设备网关采集的有符号 32 位传感器读数，布局为 `[time][device][channel]`：

```text
index(t,d,c) = (t × D + d) × 16 + c
```

每个设备的每个通道独立进行四阶段滤波。令 `x[0]` 为输入，第 `s` 阶段（`s=0,1,2,3`）从 `t=3(s+1)` 开始计算：

```text
weighted = int64(x[s][t,d,c])
         + 2 × int64(x[s][t-1,d,c])
         + 3 × int64(x[s][t-2,d,c])
         + 4 × int64(x[s][t-3,d,c])
limit = 2400 - 100 × s + 50 × (c % 4)
x[s+1][t,d,c] = clamp(weighted / 10, -limit, limit)
```

除法向零截断，每个阶段分别执行 clamp。所有版本都调用 `telemetry.h` 中的 `condition()`，没有把四阶段合成一个数学滤波器，也没有使用滑动加权和、前缀和、预计算答案或跳过必要贡献。

最终输出覆盖 `12 <= t < T`，存储在 `output.filtered[((t-12)×D+d)×16+c]`。每个设备的风险是 16 个最终值绝对值之和；风险严格大于 `600×16+(19×d)%(400×16)` 时报警。每组至多 16 个设备，输出风险总和、报警设备数和最大设备风险。五个版本都保留原有 `summarize()`，最后不足 16 个设备的分组仍由该函数处理。

官方输入下，各阶段分别计算 509、506、503、500 个时间点，共计算 `(509+506+503+500)×64×16 = 2,066,432` 个阶段输出值。各优化版本保持这一计算集合不变。

## 2. 实验设置与统计口径

### 2.1 输入、编译与硬件

| 项目 | 设置 |
|---|---|
| 时间点 T | 512 |
| 设备 D | 64 |
| 每设备通道数 | 16 |
| 模式、随机种子 | `stress`、123 |
| 原始输入范围 | [-10000, 10000] |
| 输入大小 | 2,097,152 B = 2 MiB |
| 最终滤波输出 | 512,000 个 int32，2,048,000 B ≈ 1.953 MiB |
| 分组报告 | 500 个有效时间点 × 4 组 = 2,000 条 |
| 执行方式 | 单线程、标量 C++17，固定编译选项 |

当前 Makefile 的固定编译选项为：

```text
-std=c++17 -O2 -fno-tree-vectorize -fno-tree-slp-vectorize
-fno-unroll-loops -fno-pie -no-pie -Wall -Wextra -Werror
```

硬件依据 [part4_config.json](part4_config.json)，各方案使用同一课程平台：

| 部件 | 固定设置 |
|---|---|
| CPU | 单核，4 GHz，ROB 352，bimodal，basic_btb，误预测惩罚 15 |
| L1I | 64 sets × 8 ways × 64 B = 32 KiB；无预取；16 MSHRs；tag/fill 吞吐参数 1/1 |
| L1D | 64 sets × 12 ways × 64 B = 48 KiB；next_line；16 MSHRs；tag/fill 吞吐参数 1/1 |
| L2C | 2048 sets × 16 ways × 64 B = 2 MiB；无预取；20 MSHRs；tag/fill 吞吐参数 4/4 |
| 层次与替换 | 分离 L1I/L1D → L2C → DRAM，无 LLC，LRU |
| 行大小、页大小 | 64 B、4 KiB |

`max_tag_check`、`max_fill` 是吞吐参数，不直接作为缓存访问延迟。程序优化没有修改硬件 JSON；缓存延迟沿用课程模拟器的默认计算。

### 2.2 完整任务测量

采集范围为驱动标记的 `roi_begin → roi_end`。输入生成、结果校验和 CSV 导出位于 ROI 外；`analyze()` 内的分配、清零、滤波、复制和报告生成都计入 ROI。

各版本用自己的 metadata `roi_instructions` 作为 `--simulation-instructions`，统一 `--warmup-instructions 0`。每条 trace 后附的 8192 条 lookahead 不计入模拟长度。因此各版本指令数可以不同，比较对象是完成相同任务的周期数，而不是固定指令窗口的 IPC。

本次整理逐项核对了：

- 五份 metadata 的输入参数均为官方输入，格式均为 `course-champsim-input_instr-64`，tracer SHA-256 一致。
- 五份压缩 trace 的 SHA-256 与 metadata 一致。
- capture 日志含开始和停止标记，停止指令数与 metadata 相等，没有命中指令上限。
- 模拟日志均有 `ChampSim completed all CPUs`；请求的指令长度和统计文件中的退休指令数相等。
- 五次采集的驱动均返回 `verified: true`，checksum 均为 **14002531831078925779**。驱动实际比较每一个滤波值、每个报告字段，并检查输入未改变；checksum 只是辅助复现信息。

上述是已保存文件可支持的验证结论。本次编写报告不重新执行性能测量。当前目录没有各版本独立保存的 `make check` 输出，因而不把官方输入验证扩大表述为“所有版本的全部边界测试均有记录通过”；完整测试集和隐藏输入的验证记录需要另行保留。

### 2.3 指标计算与 merged miss

所有性能统计均读取 native JSON 的 `[0].roi`：

```text
instructions = roi.cores[0].instructions
cycles = roi.cores[0].cycles
speedup = reference_cycles / version_cycles
IPC = instructions / cycles

LOAD_hits = sum(cache.LOAD.hit)
LOAD_misses = sum(cache.LOAD.miss)
LOAD_miss_rate = LOAD_misses / (LOAD_hits + LOAD_misses)

DRAM_reads = sum_over_channels(RQ ROW_BUFFER_HIT + RQ ROW_BUFFER_MISS)
```

缓存名称使用 `cpu0_L1D`、`cpu0_L2C`，数组按核心求和，分母为零时记为 `N/A`。本次所有 LOAD 分母均非零。

课程实现的 `src/cache.cc` 在 MSHR 合并路径先增加 `miss_merge`，随后仍增加 `misses`，所以 JSON 中 `miss` **已包含 merged misses**。本报告直接使用原生 `miss`，既不减去 `miss_merge`，也不再把它加一次；CSV 中另存 `miss_merge` 供核对。合并缺失可能共享同一条下游请求，所以 L1D miss 数不能直接等同于 L2 或 DRAM 请求数。

DRAM RQ 是内存控制器读请求计数，不仅对应 CPU LOAD，也可能由预取、写分配等流量引起。RQ ROW_BUFFER_MISS 表示 DRAM 行缓冲区缺失，不是 CPU 缓存缺失。性能评分仅使用完整任务周期比；IPC、写流量及预取请求数只用于解释。

## 3. 优化方案与正确性说明

### 3.1 Reference：按通道跨时间扫描

[reference.cc](reference.cc) 使用 `stage → channel → device → time` 顺序，两个完整的 int32 临时数组 a、b 交替作为阶段输出。每个数组 2 MiB，共 4 MiB，构造时清零。每阶段完成后，下一阶段重新遍历完整结果，最终还复制有效后缀至 `output.filtered`。

官方维度下，固定设备和通道后沿时间前进的地址步长为 `64×16×4 = 4096 B`。一次标量访问只处理所在 64 B 行中的一个 4 B 通道值；同设备的其余通道留待后续长距离扫描。虽然同一通道的相邻窗口能复用部分历史值，但跨通道的缓存行复用距离很长，完整阶段间的中间值复用距离也很长。4 KiB 步长还可能带来组冲突和 TLB 压力，单靠总容量无法保证命中。

单个完整数组已经占满名义 L2 容量，输入、输出和多个临时数组会竞争缓存。其主要问题是有效缓存行利用率和阶段间复用距离，而非滤波公式本身。

### 3.2 1a：仅循环改序

[student-1a.cc](student-1a.cc) 把每阶段顺序改成 `time → device → channel`，保留清零的两个 vector、四次完整阶段扫描和最后复制，作为第一项受控改动。

最内层连续处理 16 个通道，即一个设备时间点的 64 B 数据。若起始地址行对齐，这恰好是一条缓存行；即使存在未对齐边界，相邻访问也能连续消费缓存行。四条历史输入流和一条输出流顺序推进，改善空间局部性，也更适合固定的 next_line 预取器。

一个时间切片大小为 4096 B，四片源数据加一片目标数据约 **20 KiB**，低于 48 KiB L1D 容量。它是短时间内需要复用的数据量估计，不是实际缓存占用的严格上界，尚未计入其他数据、预取和组冲突。完整 a、b 仍占 4 MiB，阶段之间的大范围重读仍存在。

正确性：同一阶段不同 `(t,d,c)` 的输出互不依赖，均读取上一阶段的独立源数组。循环交换没有跨越阶段边界，每个元素仍调用同一 `condition()`，因此结果不变。

### 3.3 1b：在 1a 基础上消除最终复制

[student-1b.cc](student-1b.cc) 保留前面三阶段，在最后阶段把结果直接写到紧凑的 `output.filtered`，不再先写完整临时数组再调用 `std::copy`。

官方输入下，被省去的复制包含 **2,048,000 B 源读取和同样大小的目标写入**，合计约 3.906 MiB 的逻辑数组访问。最终结果本身的生成与存储仍然保留。这里的字节数是源码层面的负载估计，不能直接当成 DRAM 节省量；真实下游流量还受缓存、预取和写分配影响。

正确性：最后阶段的源仍为完整第三阶段结果，只有目标地址从 `t×stride+offset` 换成 `(t-12)×stride+offset`。没有后续滤波阶段依赖原临时目标数组，`summarize()` 读取的最终值和布局均不变。

1a→1b 同时包含最后阶段从循环中拆出的代码生成影响，因此测得的是“直接输出实现”的整体增益，不宣称所有周期差都来自内存复制本身。

### 3.4 1c：在 1b 基础上取消临时数组清零

[student-1c.cc](student-1c.cc) 将 value-initialized 的 `vector<int32_t>` 替换为 `unique_ptr<int32_t[]>` 管理的 `new int32_t[count]`。没有括号初始化，因此去掉两个数组总计 **4,194,304 B = 4 MiB** 的显式元素清零；仍保留分配、释放和相同的两块完整存储。

这不等于分配零成本。分配器及其可见运行时操作仍在 ROI 内，输出数组的外部准备也没有被移进或移出 ROI。该消融比较包括容器初始化策略改变后的代码生成和分配器路径差异。

未初始化区域不会被读取，证明如下：第 s 阶段开始于 `t=3(s+1)`，其最早读取的历史时间为 `t-3=3s`，正好是上一阶段的有效起点。上一阶段已经把所需范围完整写入；第一阶段则读取原始输入。因此不需要依靠前缀区域的零值，取消清零保持语义。

### 3.5 版本 2：按设备流水融合四阶段

[student-2.cc](student-2.cc) 使用 `device → time` 顺序，在每个时间点依次推进四个阶段。`filter_row()` 的通道循环仍逐个调用 `condition()`。前面三阶段的结果写入 `ring[3][4][16]`，最后阶段直接写最终输出，之后仍调用原有 `summarize()`。

各阶段在 `t=3、6、9、12` 开始生效。每个中间阶段只保留当前及过去三个时间点，环形槽号为 `t % 4`。存储需求为：

```text
3 个中间阶段 × 4 个时间槽 × 16 通道 × 4 B = 768 B
```

这把完整临时数组的 4 MiB 存储改为栈上 768 B 历史区，缩小约 **5461 倍**。768 B 等价于 12 条缓存行的有效负载，实际跨行数量取决于地址对齐。结合当前设备的四条输入通道行和输出行，滤波局部有效负载约为 **1088 B**，远低于 L1D 容量；该估计不包含控制变量、其他栈内容、预取行及最后报告阶段。

每个时间点产生的中间数据立即参与下一阶段，随后只为未来三个时间点保留。原先前面三阶段要向大数组写入 `6,217,728 B` 有效中间结果；版本 2 仍计算并写入同样数量的中间值，但反复覆盖同一小片历史区，主要收益来自把这些访问留在上层缓存，而不是省掉滤波计算。

正确性分为两个不变量：

1. **启动范围。** 第二阶段在 t=6 启动时，第一阶段 t=3..6 已全部写入；第三阶段在 t=9 启动时，第二阶段 t=6..9 已全部写入；第四阶段在 t=12 启动时，第三阶段 t=9..12 已全部写入。每个设备都重新经过这一启动过程，不会读取上一设备遗留的槽内容。
2. **覆盖时机。** 写入 t 的槽会覆盖 t-4。下一阶段在 t 时只需 t、t-1、t-2、t-3；t-4 的最后一次使用发生在 t-1，已经处理完毕。因此覆盖不会破坏仍需使用的数据。

所有阶段的截断与 clamp 都在对应 `condition()` 内完成，流水融合仅改变调度，没有把多阶段计算代数合并。时间长度不要求是 4 的倍数，设备数也不要求是 16 的倍数；循环按输入边界结束，报告尾组由原函数处理。

版本 2 的代价是环形索引、启动判断和不同的循环结构。设备优先使原始输入与最终输出沿时间仍有 4096 B 步长，可能影响预取、TLB 和组冲突；但一次处理完整 16 通道，而非 Reference 的单通道扫描。由于它同时改变调度和存储方式，1c→2 被解释为整体方案对比，不将收益强行拆分归因于某一个子改动。

## 4. 受控对比设计

| 版本 | 滤波访问顺序 | 最终直接输出 | 临时缓冲区清零 | 中间存储 |
|---|---|---|---|---|
| Reference | stage→channel→device→time | 否 | 是 | 两个完整数组 |
| 1a | stage→time→device→channel | 否 | 是 | 两个完整数组 |
| 1b | 前三阶段同 1a，第四阶段单独直接写出 | 是 | 是 | 两个完整数组 |
| 1c | 同 1b | 是 | 否 | 两个完整数组 |
| 2 | device→time→stage，每阶段处理通道行 | 是 | 否 | 三个四行环形缓冲区 |

本实验没有引入可调分块尺寸。版本 2 的四个历史槽和三个中间阶段来自固定依赖结构，单设备流水也是当前固定实现，并未暴露一个需要扫描的设备块大小参数。因此使用受控对比替代参数扫描：Reference→1a 隔离循环改序，1a→1b 隔离直接输出策略，1b→1c 隔离临时缓冲区初始化策略；1c→2 比较完整阶段数组和设备流水方案。

这里的一组逐项消融加上第二种方案对比用于满足题面的无可调参数实验要求。它不证明流水融合内部每个设计选择各自贡献了多少，也不声称已经搜索到全局最优方案。若以后新增可调设备块大小，应在其余条件不变时至少测三档，不能继续把该参数视为固定约束。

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

### 5.5 相邻方案的增量效果

表内百分数为 `(后者/前者−1)×100%`，负数表示减少。增量加速比是前者周期除以后者周期，不是相对 Reference 的总加速比。

| 对比 | 增量加速比 | 周期变化 | 指令变化 | L1D LOAD miss 变化 | L2C LOAD miss 变化 | DRAM 读请求变化 |
|---|---:|---:|---:|---:|---:|---:|
| Reference→1a | 3.7155× | −73.09% | +19.76% | −91.25% | −99.06% | −92.83% |
| 1a→1b | 1.3695× | −26.98% | −2.18% | −0.68% | −3.20% | −15.40% |
| 1b→1c | 1.1866× | −15.72% | −6.09% | −9.81% | +55.92% | −18.46% |
| 1c→2 | 1.2447× | −19.66% | +4.28% | −45.76% | +33.34% | −35.07% |

## 6. 从访问模式到周期变化的解释

### 6.1 循环改序是最大的一次改善

Reference→1a 没有减少源码中需要处理的滤波元素，甚至动态指令增加 19.76%，条件分支误预测数也从 38,759 增至 165,769。但 L1D LOAD 缺失从 5,166,800 降到 451,955，DRAM 读请求从 5,888,257 降到 422,185，最终周期减少 73.09%。

这与连续消费缓存行、缩短同一时间窗口的复用距离相符。尽管完整中间存储不变，热点由长距离跨通道重访转向约 20 KiB 的时间窗口，使更多访问在上层缓存完成，IPC 从 0.2276 提升至 1.0129。

与此同时 L2 LOAD 缺失率从 87.39% 升到 99.88%，但其 LOAD 请求总数从 2,080,498 降到 17,041。剩余到达 L2 的请求构成已发生变化，不能据更高的局部缺失率判断优化失败。

### 6.2 消除复制：缺失率上升并不等于变慢

1a→1b 省去最终结果重读和重写，L1D LOAD 总访问从 10,865,710 降到 8,815,204，减少 2,050,506 次。LOAD miss 只减少 3,073 次，所以分母收缩得更快，缺失率反而由 4.1595% 升至 5.0921%。

这种变化说明被消除的访问里有大量原本可命中的访问；“命中访问”也需要指令、端口与缓存带宽，并不是零成本。下游 DRAM 读请求下降 15.40%，周期下降 26.98%，加速比达到 5.0883×。不能只看 miss rate，也不能仅按指令减少 2.18% 估计周期收益。

### 6.3 取消清零：读与写需要一起观察

1b→1c 去掉两个临时数组的清零后，指令减少 6.09%，周期减少 15.72%，DRAM 读请求减少 18.46%。以下辅助计数直接取自 ROI，保存在 raw CSV：

| 指标 | 1b | 1c |
|---|---:|---:|
| L1D WRITE 总访问（hit+miss） | 6,274,287 | 2,080,158 |
| L2C RFO misses | 195,477 | 129,949 |
| L2C PREFETCH misses | 144,930 | 135,260 |
| L2C LOAD misses | 16,477 | 25,691 |

L1D WRITE 访问减少 4,194,129 次，与清零实现产生大量写访问这一机制相符，但它是 trace/cache 事件数，不是字节数，不能按一事件一字节解释。写缺失引起的写分配可形成下游读请求，因此去掉写操作也会减少 DRAM RQ。

L2 LOAD miss 此时增加 55.92%。清零预热效应、分配地址和请求到达时序都可能影响 LOAD、PREFETCH、RFO 之间的分布；当前数据不足以单独区分这些因素。可以直接确认的是 RFO 和预取缺失下降，DRAM 总读请求和完整周期也下降，收益不依赖于“所有类型的 miss 必须同时减少”。

### 6.4 流水融合：更多指令换取更少下游流量

1c→2 指令增加 4.28%，L1D LOAD 总访问增加约 8.17%。环形索引、阶段启动判断、栈上历史访问和不同代码生成均可能增加工作，不能把版本 2 描述为“单纯减少指令”。

不过，中间值在小型历史区快速复用，L1D LOAD miss 从 404,847 降到 219,574，下降 45.76%；L1D WRITE miss 从 2,053,779 降到 513,607，而 WRITE hit 从 26,379 增至 1,819,570，支持了中间写入更集中于缓存的解释。

下游流量也发生结构性变化：

| 指标 | 1c | 2 |
|---|---:|---:|
| L2C LOAD misses | 25,691 | 34,256 |
| L2C PREFETCH misses | 135,260 | 89,964 |
| L2C RFO misses | 129,949 | 64,764 |
| DRAM 读请求 | 291,210 | 189,085 |

L2 的需求 LOAD miss 增加，但预取及写分配相关缺失显著减少，DRAM 读请求合计下降 35.07%。因此不能把“L2 LOAD miss 增加”解释成“整体内存流量增加”。缓存计数和 DRAM 计数属于不同层次、不同请求类型与完成时机，也不要求每一类逐项严格相等。

相应代价也可以观察到：L1D `useless prefetch` 从 2,590 增到 33,591，与设备优先的跨时间访问不如全数组连续扫描匹配 next_line 的判断相容，但不足以单独证明因果。预取器保持固定，未调整它来改善结果。

最终 IPC 从 1.5121 提升到 1.9626，足以抵消额外指令，周期从 42,796,921 降至 34,382,408。相对 1c 再快 1.2447×，相对 Reference 为 7.5153×。

## 7. 最终选择与结论范围

当前选择版本 2，理由是它在相同官方输入和完整 ROI 口径下周期最少，而非因为某个局部缺失率最低。与 Reference 相比，它的周期减少 86.69%，L1D LOAD 缺失减少 95.75%，DRAM 读请求减少 96.79%。

实验展示了两类不同收益：第一类通过连续访问、消除复制和取消无用初始化减少数据搬运；第二类把中间值的复用距离压缩到少数时间点，使大数组的阶段间通信转为小型历史区通信。四个优化版本并非每项指标都单调改善，但完整任务周期持续下降。

这些结论适用于当前官方输入和固定硬件。不同维度下的 4 KiB 步长、组冲突、预取效果可能变化，不能据单一输入宣称任意规模下都达到 7.5153×。当前每种实现只有一组保存的正式结果，没有重复运行分布或置信区间。

现有元数据保存了二进制、tracer 和 trace 哈希，但没有保存当时的编译器完整版本、每次构建的源码快照哈希和模拟器二进制哈希。当前源码与命名版本的设计一致，测量脚本展示了预期构建流程；但无法仅靠现有记录独立证明每次历史构建的全部工具链和硬件来源完全一致。本次新增的来源 CSV 将源码与配置哈希明确标为 **current**，不冒充采集时已经记录的源码证明。正式归档时应补充历史构建记录；若无法确认参考测量的工具链、配置和方法一致，应按课程要求重建相应基线。

## 8. 数据文件、复现与归档

### 8.1 本次使用的五组原始文件

| 版本 | 源码 | stats | 模拟日志 | trace metadata |
|---|---|---|---|---|
| Reference | [reference.cc](reference.cc) | [reference.stats.json](results/reference.stats.json) | [reference.log](results/reference.log) | [reference metadata](traces/reference.champsimtrace.xz.json) |
| 1a | [student-1a.cc](student-1a.cc) | [student.stats1a.json](results/student.stats1a.json) | [student1a.log](results/student1a.log) | [1a metadata](traces/student.champsimtrace1a.xz.json) |
| 1b | [student-1b.cc](student-1b.cc) | [student.stats1b.json](results/student.stats1b.json) | [student1b.log](results/student1b.log) | [1b metadata](traces/student.champsimtrace1b.xz.json) |
| 1c | [student-1c.cc](student-1c.cc) | [student.stats1c.json](results/student.stats1c.json) | [student1c.log](results/student1c.log) | [1c metadata](traces/student.champsimtrace1c.xz.json) |
| 2 | [student-2.cc](student-2.cc) | [student.stats2.json](results/student.stats2.json) | [student2.log](results/student2.log) | [2 metadata](traces/student.champsimtrace2.xz.json) |

相应 `.xz` 原始 trace 和 `.xz.capture.log` 位于同一个 `traces/` 目录，均保留。所有性能表以这些当前文件为准。

### 8.2 原始计数与派生 CSV

本次新增的 [report-data](report-data/) 保存以下结果：

- [summary.csv](report-data/summary.csv)：各版本 ROI 长度、实测退休指令数、周期、加速比、IPC、L1D/L2C LOAD hits/misses/miss_merge/访问数/缺失率、DRAM RQ 原始分项与合计。
- [raw_counters.csv](report-data/raw_counters.csv)：L1D/L2C 各请求类型的原始 hit、miss、miss_merge，辅助预取及延迟计数、DRAM 各通道计数、core 指令与周期。缓存数组逐核心保留，DRAM 逐通道保留。
- [comparisons.csv](report-data/comparisons.csv)：相邻版本增量加速比，以及周期、指令、LOAD miss 和 DRAM 请求的百分比变化。
- [provenance.csv](report-data/provenance.csv)：输入文件路径、stats 和 trace 哈希、采集二进制与 tracer 哈希、当前版本源码/Makefile/硬件 JSON 哈希。

CSV 中缺失率是 0..1 比例；对比变化字段带 `_percent`，是百分数。报告表格为显示方便进行了四舍五入，CSV 保留计算精度。重建 CSV 和执行上述数据一致性核对的命令为：

```bash
cd /home/ubuntu/ChampSim/lab3-part4-starter
python3 report-data/extract_metrics.py
```

该脚本只读取既有测量文件并生成 CSV，不编译程序、不运行 Pin、不重新执行 ChampSim。

### 8.3 后续手动复测方法

每个版本是独立的 `telemetry::analyze()` 实现，应只选择一个编译，不能把四个 `.cc` 同时链接。以版本 2 为例，在已设置正确 `CHAMPSIM_ROOT`、`PIN_ROOT` 的课程环境中，可用新的文件名复测并避免覆盖本报告的数据：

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

复测 1a/1b/1c 时同步替换源码、trace 名称、metadata 路径和结果名称，并保存对应 `make check` 输出、编译器版本、编译命令、源码快照及模拟器来源。只有参考源码、工具链、输入、tracer、硬件和完整 ROI 方法都一致时才复用已有 Reference。
