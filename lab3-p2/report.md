# Lab 3 Part 2：L1D 预取器性能评估报告

## 1. 实验摘要

本实验使用 `shell_sort` 与 `gemm` 两条 trace，对无预取（`no`）、下一行预取（`next_line`）和指令地址步长预取（`ip_stride`）进行六组比较。数据全部来自 [p2](p2/) 中已有的原始日志；本报告未重新运行仿真。各组均完成 20M 指令目标的预热和至少 100M 指令的正式测量。

在所提供的结果中，`shell_sort` 使用 `next_line` 后，IPC 从 **0.288313 提升到 0.576213**，达到 **1.998568×** 加速；`ip_stride` 的 IPC 为 **0.337433**，达到 **1.170369×** 加速。尽管 `ip_stride` 的预取准确率更高，其覆盖率估计和有效预取数量均较低，因此性能不及 `next_line`。

`gemm` 的无预取 IPC 已达到 **0.853283**，两种预取器的额外收益很小：`next_line` 加速 **1.002100×**，约提升 **0.2100%**；`ip_stride` 与无预取基线的指令数、周期数和 demand miss 数完全相同。由此可见，预取效果取决于具体 trace 的访存行为，不能仅由算法名称或预取准确率判断。

**证据范围：**六份日志足以验证运行完成、指令长度和统计计算；它们没有记录历史构建版本、完整硬件配置和预取模块身份。因此，本文的性能排序是在给定日志及其文件名标签下得到的实测结论，尚不能据此确认历史实验完全遵守了固定平台要求。第 8 节列出了复现材料与这一限制。

## 2. 实验目标与平台

### 2.1 实验目标

根据 [任务说明](AGENT.md)，本部分需要回答以下问题：

1. 三种 L1D 预取配置在两个工作负载上的 IPC 与加速比如何变化？
2. 预取准确率、覆盖率估计与最终性能之间有什么关系？
3. 预取收益是否伴随着额外请求和缓存层级流量的代价？

比较共包含 `3 种配置 × 2 个工作负载 = 6 次仿真`。`spfa` 和 `binary_search` 为可选任务，不纳入本报告。

### 2.2 课程要求的平台与配置审计

课程要求沿用 Part 1 的原始基线容量，预取器挂在 L1D，L1I 与 L2C 的预取器保持关闭。L2C 显式连接 DRAM，不使用自动插入的 LLC。CPU、缓存几何结构、缓存时序、替换策略和内存系统在各次比较中应保持一致。

当前仓库的 `lab3_config1.json` 可作为基线配置参考，其副本保存在 [configs/baseline_lab3_config1.json](configs/baseline_lab3_config1.json)。以下是该参考配置的主要参数，**不是从六份日志反推出的历史配置**。

| 项目 | 基线参考设置 |
|---|---|
| CPU | 单核，4000 MHz，ROB 352 项 |
| 分支预测与 BTB | `bimodal`、`basic_btb` |
| 分支预测错误惩罚 | 15 周期 |
| 缓存行 | 64 B，容量按该默认行大小计算 |
| L1I | 64 sets × 8 ways，32 KiB，MSHR 16，预取器 `no` |
| L1D | 64 sets × 12 ways，48 KiB，MSHR 16，三种预取配置分别比较 |
| L2C | 2048 sets × 16 ways，2048 KiB，MSHR 20，预取器 `no` |
| L1I / L1D 带宽参数 | `max_tag_check=1`，`max_fill=1` |
| L2C 带宽参数 | `max_tag_check=4`，`max_fill=4` |
| 替换策略 | 三个缓存均为 LRU |
| 数据缓存路径 | L1D → L2C → DRAM，无 LLC |

日志直接确认的信息包括：单 CPU、4096 B 页、20M/100M 指令目标，以及 16 GiB、单通道、64-bit、3205 MT/s 的 DRAM 启动信息。六份日志中的这些启动字段一致。

当前 `lab3_config2.json` 只有 `next_line` 一种配置，并且缺少上述基线中的整个 `ooo_cpu` 显式设置。它不能作为三个历史构建均使用同一 CPU 设置的充分证据。例如，当前源码 `inc/defaults.hpp` 的默认核心采用 `hashed_perceptron`，默认错误预测惩罚为 1 周期，与参考基线的 `bimodal`、15 周期不同。因此，不能把省略 CPU 字段视为已经保留了 Part 1 的 CPU 设置，也不能声称现有日志一定来自当前这份 JSON。

### 2.3 三种预取方法

以下机制说明依据当前仓库中的标准预取器源码；由于历史 revision 未记录，不能据此证明生成日志时的源码逐字相同。

- **`no`：**不主动发起预取，作为同一工作负载的性能基线。
- **`next_line`：**每次预取器回调时，对当前缓存行的下一行调用 `prefetch_line()`，目标为当前块号加一，并请求填入本级。它不需要训练稳定步长，适合利用相邻块的空间相关性，也容易产生冗余请求。
- **`ip_stride`：**按指令地址跟踪缓存行地址差，当前实现的表为 256 sets × 4 ways，预取深度为 3。连续两次观测到相同且非零的步长后激活预测；逐周期尝试后续块。在物理地址模式下限制跨页预测，并根据 MSHR 占用是否低于 50% 决定是否填入本级。它更依赖稳定的指令级步长和资源状态。

源码见 [next_line.cc](../prefetcher/next_line/next_line.cc)、[ip_stride.h](../prefetcher/ip_stride/ip_stride.h) 和 [ip_stride.cc](../prefetcher/ip_stride/ip_stride.cc)。

## 3. 数据提取与指标定义

### 3.1 只使用正式测量统计

CPU 计数和缓存计数均从日志的 `Region of Interest Statistics` 部分提取，不使用心跳、预热统计或墙钟运行时间。`Simulation complete CPU 0` 用于交叉核验最终指令数、周期数；`ChampSim completed all CPUs` 用于确认正常完成。

日志中的 `Simulation time` 表示宿主机执行仿真所花的时间，受宿主负载影响，不能用来计算被模拟处理器的 Speedup。

| CSV 原始字段 | 日志输出字段及提取规则 |
|---|---|
| `workload` | 由 `CPU 0 runs traces/…` 核对为 `shell_sort` 或 `gemm` |
| `prefetcher` | 由用户提供的日志文件名确定；日志正文未打印所编译的模块名 |
| `instructions` | ROI 的 `CPU 0 cumulative IPC: … instructions: …` |
| `cycles` | 同一行的 `cycles: …` |
| `issued` | `cpu0->cpu0_L1D PREFETCH … ISSUED:` |
| `useful` | 同一条 L1D 预取统计行的 `USEFUL:` |
| `demand_misses` | `cpu0->cpu0_L1D LOAD` 的 `MISS` 加上 `RFO` 的 `MISS` |

六组实验的 L1D RFO MISS 均为 0，因此本次 `demand_misses` 数值上等于 L1D LOAD MISS。计算规则仍明确保留 LOAD + RFO，不把本次偶然相等写成通用定义。

`MISS_MERGE` 是已计入 MISS 的合并事件，既不额外加到 demand miss 上，也不从 MISS 中扣除。不能以 L1D TOTAL MISS 代替 demand miss，因为 TOTAL 还包含预取、写入、地址翻译等访问类型。例如 `next_line_sort` 的 TOTAL MISS 为 4,374,677，而本实验所需的 demand miss 是 933,959。

### 3.2 四项核心指标

```text
IPC               = instructions / cycles
Accuracy          = useful / issued
Coverage estimate = useful / (useful + demand_misses)
Speedup           = IPC当前预取配置 / IPC同工作负载的no配置
```

无预取基线的 Accuracy、Coverage estimate 一律填 `N/A`，Speedup 为 1，并保留其 `issued=0`、`useful=0` 原始计数。其他情况只要分母为零，也填 `N/A`。

当前源码在两类事件中增加 useful：需求访问消费仍标记为预取的缓存行；或者需求请求与本级发起的在途预取合并。后一种情况中，同一次访问可能同时增加 useful 和 demand miss。此外，useful 的消费方可以包含写访问，而 demand miss 只统计 LOAD 与 RFO。因此，Coverage 是课程规定的估计指标，不是“原本所有缺失中被消除的精确百分比”。

当前 `CACHE::prefetch_line()` 在内部预取队列接受请求时增加 issued。因此，issued 不等于唯一缓存行数量、不等于 L2 收到的请求数，也不等于实际 DRAM 事务数。请求可能命中现有缓存行，或在后续阶段合并。分析低 Accuracy 时需要保留这一区别。实现语义见 [src/cache.cc](../src/cache.cc)。

CSV 中的比值以 0～1 的小数形式保存；报告表格中的 Accuracy 和 Coverage 显式使用百分数。IPC 与 Speedup 根据整数原始计数重新计算，不使用日志中仅保留四位有效数字的 IPC。

### 3.3 运行有效性检查

| 日志 | 预热实际完成指令数 | ROI 实际指令数 | 正常完成 | 达到 100M 测量要求 |
|---|---:|---:|---|---|
| [no_sort.txt](p2/no_sort.txt) | 20,000,001 | 100,000,001 | 是 | 是 |
| [next_line_sort.txt](p2/next_line_sort.txt) | 20,000,001 | 100,000,004 | 是 | 是 |
| [ip_stride_sort.txt](p2/ip_stride_sort.txt) | 20,000,001 | 100,000,001 | 是 | 是 |
| [no_gemm.txt](p2/no_gemm.txt) | 20,000,000 | 100,000,004 | 是 | 是 |
| [next_line_gemm.txt](p2/next_line_gemm.txt) | 20,000,000 | 100,000,004 | 是 | 是 |
| [ip_stride_gemm.txt](p2/ip_stride_gemm.txt) | 20,000,000 | 100,000,004 | 是 | 是 |

退出时略超目标的 1～4 条指令不应手动截断。本文使用真实指令数计算 IPC；同一工作负载各配置的名义预热和测量窗口一致，但日志没有保存可用于独立核对的 trace 起点和历史 trace 校验值。

分析脚本还检查 CPU 完成行与 ROI 计数相同、IPC 与整数比值在打印舍入精度内一致、缓存 `ACCESS=HIT+MISS`、`MISS_MERGE≤MISS`，以及无预取配置的预取计数为零。全部六组通过检查。详细结果和日志 SHA-256 见 [validation.json](validation.json)。

## 4. 原始计数与核心结果

### 4.1 原始计数

以下整数直接对应 [raw_counters.csv](raw_counters.csv)。

| 工作负载 | 预取器 | instructions | cycles | issued | useful | demand_misses |
|---|---|---:|---:|---:|---:|---:|
| shell_sort | no | 100,000,001 | 346,845,153 | 0 | 0 | 2,324,955 |
| shell_sort | next_line | 100,000,004 | 173,546,874 | 14,461,910 | 1,099,724 | 933,959 |
| shell_sort | ip_stride | 100,000,001 | 296,355,316 | 573,523 | 240,645 | 1,880,668 |
| gemm | no | 100,000,004 | 117,194,390 | 0 | 0 | 271,881 |
| gemm | next_line | 100,000,004 | 116,948,824 | 2,464,337 | 3,325 | 270,676 |
| gemm | ip_stride | 100,000,004 | 117,194,390 | 1 | 0 | 271,881 |

### 4.2 四项核心指标

| 工作负载 | 预取器 | IPC（instructions/cycle） | Accuracy（%） | Coverage estimate（%） | Speedup（×） |
|---|---|---:|---:|---:|---:|
| shell_sort | no | 0.288313 | N/A | N/A | 1.000000 |
| shell_sort | next_line | **0.576213** | 7.6043 | **54.0755** | **1.998568** |
| shell_sort | ip_stride | 0.337433 | **41.9591** | 11.3442 | 1.170369 |
| gemm | no | 0.853283 | N/A | N/A | 1.000000 |
| gemm | next_line | **0.855075** | 0.1349 | 1.2135 | **1.002100** |
| gemm | ip_stride | 0.853283 | 0.0000 | 0.0000 | 1.000000 |

`gemm/ip_stride` 的 Accuracy 应为 **0**，而不是 `N/A`：其 issued 为 1，分母不为零；Coverage 的分母为 271,881，同样有效。

以 `shell_sort/next_line` 为例，计算过程为：

```text
IPC      = 100000004 / 173546874                  = 0.576213225252332
Accuracy = 1099724 / 14461910                     = 0.076042791028294
Coverage = 1099724 / (1099724 + 933959)           = 0.540754876743327
Speedup  = (100000004 / 173546874)
           / (100000001 / 346845153)             = 1.998567622747008
```

完整的小数结果见 [metrics.csv](metrics.csv)，保留小数点后 15 位，避免表格展示舍入影响复核。

## 5. shell_sort：覆盖更多需求访问比单独提高准确率更有效

### 5.1 性能与缺失变化

| 预取器 | L1D LOAD ACCESS | L1D demand miss | LOAD 缺失率（%） | demand MPKI | demand miss 相对减少（%） |
|---|---:|---:|---:|---:|---:|
| no | 24,321,741 | 2,324,955 | 9.5592 | 23.2495 | 0.0000 |
| next_line | 24,367,608 | 933,959 | 3.8328 | 9.3396 | 59.8289 |
| ip_stride | 24,349,350 | 1,880,668 | 7.7237 | 18.8067 | 19.1095 |

辅助指标定义为 `LOAD 缺失率=LOAD MISS/LOAD ACCESS`、`demand MPKI=1000×demand_misses/instructions`。由于本次 RFO MISS 为零，demand MPKI 数值等于 LOAD MPKI。各组的 LOAD ACCESS 有少量差异，缺失率分别使用本组 ACCESS 作为分母；不强制把这些缓存事件计数当作退休指令计数。

`next_line` 相比基线减少 **1,390,996** 次 demand miss，减少 **173,298,279** 个周期，周期数下降约 **49.9642%**，IPC 提高约 **99.8568%**。周期下降比例和 IPC 提升比例的分母不同，不能把“约 2 倍加速”写成“耗时下降约 100%”。

`ip_stride` 相比基线减少 **444,287** 次 demand miss，减少 **50,489,837** 个周期，周期数下降约 **14.5569%**，IPC 提高约 **17.0369%**。它有效，但收益明显小于 `next_line`。

基线的 59.8289% demand miss 相对减少量并不等于 `next_line` 的 54.0755% Coverage estimate。前者比较两个运行的 miss 总数，后者仅使用当前运行的 useful 和剩余 demand miss；其差异符合第 3 节对统计口径的说明。

### 5.2 为什么准确率更低的 next_line 反而更快？

`ip_stride` 的 Accuracy 为 41.9591%，高于 `next_line` 的 7.6043%，但最终性能取决于预取覆盖了多少对执行有帮助的请求，而不只是单个预取请求的成功比例。

`next_line` 发出的预取为 `ip_stride` 的约 **25.22 倍**，useful 数量为其约 **4.57 倍**，Coverage estimate 从 11.3442% 提高到 54.0755%，最终留下的 demand miss 也更少。因此，在这条 trace 和给定平台下，积极利用相邻行的策略取得了更大的绝对收益。

这说明当前测量区间存在可由相邻行预取利用的空间相关性，但不能进一步断言所有访存都是顺序访问，或者推导出源程序中某个特定循环的精确访问顺序。类似地，`ip_stride` 收益较小与其稳定步长训练条件、跨页限制和调度策略相容，但日志没有逐 PC 地址序列，不能据此确定是哪一项限制占主导。

### 5.3 额外请求与缓存层级流量

| 预取器 | L1D issued | L2C LOAD ACCESS | L2C PREFETCH ACCESS | L2C TOTAL MISS | L1D 平均缺失延迟（cycles） |
|---|---:|---:|---:|---:|---:|
| no | 0 | 1,351,510 | 0 | 1,353,472 | 222.0 |
| next_line | 14,461,910 | 251,786 | 1,185,051 | 1,438,797 | 156.6 |
| ip_stride | 573,523 | 1,110,865 | 240,652 | 1,353,479 | 218.9 |

`next_line` 的 L2C 需求 LOAD 请求大幅减少，同时新增大量 PREFETCH 请求。L2C TOTAL MISS 比基线增加 **85,325 次，约 6.3042%**，但处理器仍显著加速。这表明收益主要体现为需求路径上的等待被提前处理，而不是简单地减少所有层级的请求总数。

L1D 平均缺失延迟从 222.0 降至 156.6 cycles，与更短的总体执行时间一致。不过，日志的该延迟是缓存整体统计，访问类型构成会随预取变化，不能当作同一组 LOAD 的平均等待时间，也不能用“平均延迟 × miss 数”直接推算总周期。

`ip_stride` 的 L2C TOTAL MISS 几乎不变，仅比基线多 7 次，但部分需求 LOAD 被提前变为预取访问，仍能获得 17.0369% 的 IPC 提升。这个结果进一步说明：请求发生在需求之前还是之后，比单独比较总 miss 数更能解释预取收益。

## 6. gemm：本测量窗口的新增预取机会有限

### 6.1 next_line 收益很小

| 预取器 | L1D demand miss | LOAD 缺失率（%） | demand MPKI | L2C LOAD ACCESS | L2C PREFETCH ACCESS | L2C TOTAL MISS |
|---|---:|---:|---:|---:|---:|---:|
| no | 271,881 | 0.9622 | 2.7188 | 271,879 | 0 | 272,303 |
| next_line | 270,676 | 0.9579 | 2.7068 | 268,554 | 7,579 | 276,557 |
| ip_stride | 271,881 | 0.9622 | 2.7188 | 271,879 | 0 | 272,303 |

无预取时，`gemm` 的 L1D LOAD 缺失率约为 **0.9622%**，显著低于 `shell_sort` 的 9.5592%。这表明本窗口内需求访问已有较高的 L1D 命中比例；仍存在缺失，但两种给定算法能带来的额外收益很有限。

`next_line` 发出 **2,464,337** 次预取，只有 **3,325** 次 useful，Accuracy 为 **0.1349%**，Coverage estimate 为 **1.2135%**。demand miss 仅减少 **1,205 次，约 0.4432%**；总周期减少 **245,566 个**，IPC 提高约 **0.2100%**。

与此同时，L2C TOTAL MISS 增加 **4,254 次，约 1.5622%**。这说明 `next_line` 在这条 trace 上以额外请求换得了很小的性能收益。低 Accuracy 并不意味着每一个其余 issued 都造成了额外 DRAM 读取：L1D PREFETCH 行中已有 2,189,412 次 HIT，另有请求合并，必须区分内部预取请求与下层流量。

不能仅凭这组结果声称“GEMM 天生不适合预取”。本结论只适用于给定 trace、测量区间和两种具体算法。不同矩阵规模、循环顺序或分块方式可能改变空间局部性和步长模式，但本次日志没有足够信息分析这些源程序级细节。

### 6.2 ip_stride 与 no 完全相同的性能

`ip_stride` 的 `instructions=100,000,004`、`cycles=117,194,390`、`demand_misses=271,881` 均与 `no` 相同，useful 为 0，因此本窗口没有观察到可测的性能收益。

其 L1D 预取计数为 `REQUESTED=482`、`ISSUED=1`，L2C PREFETCH ACCESS 为 0。它并非完全没有调用预取接口，而是测量期接受的预取极少，且没有记录到有用贡献。按当前代码语义，REQUESTED 与 ISSUED 的差值反映接口调用未被内部队列接受；这些调用也可能包含对同一候选的重试，不能当作 482 个不同预测块。

同一日志还记录了 L1D PREFETCH ACCESS 为 9。ACCESS 与 ISSUED 发生在不同处理阶段，测量边界还可能保留预热期的在途请求，因此不应要求两个计数完全相等，更不能用 ACCESS=9 替换公式要求的 issued=1。

稳定非零步长训练不足、同一行内多次访问、页边界或资源限制都可能影响 `ip_stride` 的行为，但现有汇总统计不能确定根因。要区分这些解释，需要额外的内部训练和队列观测；本文不把这些可能性写成已证实事实。

## 7. 跨工作负载讨论

**Accuracy 不能单独决定性能。** `shell_sort` 上准确率更高的 `ip_stride` 反而更慢。准确率描述已接受请求中的有用比例，不能替代有用请求总量、覆盖程度和 CPU 周期的比较。

**Coverage estimate 更接近覆盖范围，但仍不是精确的 miss 消除比例。** `next_line` 在 `shell_sort` 上的高覆盖估计与较大的 IPC 收益一致；在 `gemm` 上覆盖估计很低，收益也很小。该一致性支持指标之间的关联，但不消除 useful 与 demand miss 可能重叠的计数事实。

**预取可以增加总流量并减少需求等待。** `shell_sort/next_line` 的 L2C 总 miss 增加约 6.30%，但 IPC 接近翻倍。应同时报告需求侧效果与额外请求代价，不能把所有缓存 miss 混为一个“越少越好”的数字。

**同一种预取器需要逐工作负载判断。** 在给定日志中，`next_line` 对 `shell_sort` 最有效，对 `gemm` 只有很小的收益；`ip_stride` 对前者有效，对后者没有性能变化。两个样本不足以推断更广泛程序集合上的普遍排名，本文不将两条 trace 的绝对 IPC 直接相互比较。

## 8. 可复现性、限制与命令

### 8.1 本次已保存的材料

| 文件或目录 | 内容 |
|---|---|
| [p2/](p2/) | 用户提供的六份原始日志，内容保持不变 |
| [raw_counters.csv](raw_counters.csv) | 严格使用课程要求的七列，六组原始整数计数 |
| [metrics.csv](metrics.csv) | 六组 IPC、Accuracy、Coverage estimate、Speedup，小数比例 |
| [supporting_counters.csv](supporting_counters.csv) | LOAD、MISS_MERGE、预取请求、L2C 流量及日志平均延迟等辅助证据 |
| [validation.json](validation.json) | 完成状态、指令长度、计数校验、主要字段行号和六份日志的 SHA-256 |
| [analyze.py](analyze.py) | 仅依赖 Python 标准库的提取与计算脚本 |
| [provenance.json](provenance.json) | 分析时 revision、当前相关源码和 trace 的 SHA-256，以及历史信息缺失声明 |
| [configs/](configs/) | 当前配置快照，以及基于 Part 1 基线构造的三份参考配置 |
| [run_reference.sh](run_reference.sh) | 可选的六组新实验脚本，保存配置、构建日志、stdout 和 JSON 统计 |

从仓库根目录重新提取统计：

```bash
python3 lab3-p2/analyze.py
```

也可输出到独立目录进行核对：

```bash
python3 lab3-p2/analyze.py --output-dir /tmp/lab3-p2-check
```

脚本仅解析原始日志并生成结果文件，不编译或运行模拟器。

### 8.2 历史复现信息的缺口

本次分析时，仓库 HEAD 为：

```text
d77455477c4afd0fab2aadc77d5ae5b6fc72142f
```

该值只表示**分析时当前仓库的版本**，不是已经核实的历史实验版本。`provenance.json` 中保存的 trace SHA-256 同样属于当前 trace 文件，无法证明历史运行使用了内容完全相同的文件。

现有日志与材料仍有以下限制：

1. 缺少三个历史构建的完整 JSON、成功构建记录及对应 revision；预取器标签来自文件名，日志本身不能独立证明模块身份。
2. 缺少历史 trace 校验值与起点记录。六组路径和名义窗口相同，但不能独立确认历史输入内容与起点完全一致。
3. 当前 `lab3_config2.json` 缺少基线 CPU 显式设置，不能据此完成课程固定平台要求的审计。
4. 每个组合只有一份结果，没有重复试验分布。对 `gemm/next_line` 的约 0.21% 收益，只报告这一确定配置下的观察值，不推断统计显著性或其他输入上的稳定提升。
5. 六份日志均出现相同的物理内存小于虚拟地址空间的 VMEM 警告，但随后正常完成。警告本身不等于运行失败，也不足以证明所有内存配置完全一致。

因此，本文已完成基于原始日志的有效性检查、指标计算和结果分析；若提交要求证明历史固定平台完全一致，还需找回原始构建材料，或在明确固定的平台上重新运行。不能用新生成的配置冒充历史运行配置。

### 8.3 后续严格平台复跑的参考配置

[reference_no.json](configs/reference_no.json)、[reference_next_line.json](configs/reference_next_line.json)、[reference_ip_stride.json](configs/reference_ip_stride.json) 均从当前 Part 1 基线复制，只改变 `L1D.prefetcher` 与 `executable_name`，保留 CPU 和其他基线字段。这些配置**未用于生成本文六组结果**，作用是提供明确、可检查的后续复跑入口。

以 `next_line` 为例，从仓库根目录执行：

```bash
./config.sh lab3-p2/configs/reference_next_line.json
make -j "$(nproc)"
mkdir -p lab3-p2/reference_results

./bin/champsim_p2_reference_next_line \
  --warmup-instructions 20000000 \
  --simulation-instructions 100000000 \
  traces/shell_sort.champsimtrace.xz \
  > lab3-p2/reference_results/next_line_shell_sort.txt

./bin/champsim_p2_reference_next_line \
  --warmup-instructions 20000000 \
  --simulation-instructions 100000000 \
  traces/gemm.champsimtrace.xz \
  > lab3-p2/reference_results/next_line_gemm.txt
```

对 `no` 和 `ip_stride` 分别切换到对应 reference JSON 并重新配置、编译，再运行相同的两条 trace。也可使用以下脚本完整执行六组新实验，并额外保存 JSON 统计与构建证据：

```bash
bash lab3-p2/run_reference.sh
```

上述复跑命令仅供后续使用，本次未执行。新结果写入 `reference_results/`，应单独核验和分析；如果性能发生变化，应使用新的完整六组结果重新建立基线，不能与当前 `p2/` 中的旧结果混算。

## 9. 实验结论

在本次六份日志中，`shell_sort` 的最佳配置为 **`next_line`**：IPC 为 **0.576213**，Speedup 为 **1.998568×**，Coverage estimate 为 **54.0755%**。它的 Accuracy 仅为 **7.6043%**，但通过更多有用预取和更少的需求缺失获得了最大收益。

`ip_stride` 在 `shell_sort` 上具有更高的 **41.9591%** Accuracy，但 Coverage estimate 只有 **11.3442%**，最终加速 **1.170369×**，说明较高准确率不足以单独保证更高性能。

`gemm` 在此测量区间内的新增预取收益很小：`next_line` 仅加速 **1.002100×**，`ip_stride` 没有性能变化。实验支持结合 **IPC、Accuracy、Coverage estimate、Speedup** 以及缓存层级请求计数进行判断；对这些结果的可复现性，则需保留第 8 节所述历史版本和配置未确认的边界。
