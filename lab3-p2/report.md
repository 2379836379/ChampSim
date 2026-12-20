# Lab 3 Part 2

## 1. 原始计数与核心结果

### 1.1 原始计数

| 工作负载 | 预取器 | instructions | cycles | issued | useful | demand_misses |
|---|---|---:|---:|---:|---:|---:|
| shell_sort | no | 100,000,001 | 346,845,153 | 0 | 0 | 2,324,955 |
| shell_sort | next_line | 100,000,004 | 173,546,874 | 14,461,910 | 1,099,724 | 933,959 |
| shell_sort | ip_stride | 100,000,001 | 296,355,316 | 573,523 | 240,645 | 1,880,668 |
| gemm | no | 100,000,004 | 117,194,390 | 0 | 0 | 271,881 |
| gemm | next_line | 100,000,004 | 116,948,824 | 2,464,337 | 3,325 | 270,676 |
| gemm | ip_stride | 100,000,004 | 117,194,390 | 1 | 0 | 271,881 |

### 1.2 四项核心指标

| 工作负载 | 预取器 | IPC（instructions/cycle） | Accuracy（%） | Coverage estimate（%） | Speedup（×） |
|---|---|---:|---:|---:|---:|
| shell_sort | no | 0.288313 | N/A | N/A | 1.000000 |
| shell_sort | next_line | 0.576213 | 7.6043 | 54.0755 | 1.998568 |
| shell_sort | ip_stride | 0.337433 | 41.9591 | 11.3442 | 1.170369 |
| gemm | no | 0.853283 | N/A | N/A | 1.000000 |
| gemm | next_line | 0.855075 | 0.1349 | 1.2135 | 1.002100 |
| gemm | ip_stride | 0.853283 | 0.0000 | 0.0000 | 1.000000 |

### 1.3 计数

| 原始字段 | 日志中的对应字段 |
|---|---|
| instructions | ROI 中 CPU 0 cumulative IPC 行的 instructions |
| cycles | 同一 CPU 0 行的 cycles |
| issued | cpu0->cpu0_L1D PREFETCH REQUESTED 行的 ISSUED |
| useful | 同一 L1D 预取统计行的 USEFUL |
| demand_misses | L1D LOAD 行的 MISS 与 L1D RFO 行的 MISS 之和 |

demand_misses 不包含 PREFETCH、WRITE 或 TRANSLATION；已经包含在 MISS 中的 MISS_MERGE 不再额外相加，也不扣除。本次六组的 L1D RFO MISS 都为零。

```text
IPC               = instructions / cycles
Accuracy          = useful / issued
Coverage estimate = useful / (useful + demand_misses)
Speedup           = 当前配置 IPC / 同一工作负载的 no 配置 IPC
```

## 2. 材料

| 文件或目录 | 内容 |
|---|---|
| [p2/](p2/) | 用户提供的六份原始日志，内容保持不变 |
| [raw_counters.csv](raw_counters.csv) | 严格使用课程要求的七列，六组原始整数计数 |
| [metrics.csv](metrics.csv) | 六组 IPC、Accuracy、Coverage estimate、Speedup，小数比例 |
| [supporting_counters.csv](supporting_counters.csv) | LOAD、MISS_MERGE、预取请求、L2C 流量及日志平均延迟等辅助证据 |
| [validation.json](validation.json) | 完成状态、指令长度、计数校验、主要字段行号和六份日志的 SHA-256 |
| [analyze.py](analyze.py) | 仅依赖 Python 标准库的提取与计算脚本 |
| [provenance.json](provenance.json) | 分析时 revision、当前相关源码和 trace 的 SHA-256，以及历史信息缺失声明 |
| [lab3_config-2-no.json](lab3_config-2-no.json) | no 参考配置 |
| [lab3_config-2-next_line.json](lab3_config-2-next_line.json) | next_line 参考配置 |
| [lab3_config-2-ip_stride.json](lab3_config-2-ip_stride.json) | ip_stride 参考配置 |
