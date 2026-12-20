# Lab 3 Part 3

## 本地测试得分：124.918602

local-result.json

## 1. 计算方法

原始 CSV 包含以下七列：

```csv
workload,prefetcher,instructions,cycles,issued,useful,demand_misses
```

| CSV 字段 | 日志字段与提取规则 |
| --- | --- |
| workload / prefetcher | trace 路径与日志文件名；脚本校验工作负载路径 |
| instructions | CPU 0 cumulative IPC: ... instructions: ... 中的整数 |
| cycles | 同一 CPU 0 ROI 行中的 cycles 整数 |
| issued | cpu0->cpu0_L1D PREFETCH REQUESTED: ... ISSUED: ... 的 ISSUED |
| useful | 同一 L1D 预取统计行中的 USEFUL |
| demand_misses | cpu0->cpu0_L1D LOAD 的 MISS 加 RFO 的 MISS |

所有八组的 RFO MISS 均为 0，因此本次 demand_misses 数值等于 LOAD MISS。MISS_MERGE 已包含在 MISS 内，不再加一次，也不从 MISS 中扣除；PREFETCH、WRITE 和 TRANSLATION 的缺失均不计入需求缺失。

四项指标按下式计算：

```text
IPC               = instructions / cycles
Accuracy          = useful / issued
Coverage estimate = useful / (useful + demand_misses)
Speedup           = IPC_prefetcher / IPC_no（同一工作负载）
```

## 2. 实验结果

### 2.1 原始计数器

| workload | prefetcher | instructions | cycles | issued | useful | demand_misses |
| --- | --- | --- | --- | --- | --- | --- |
| shell_sort | no | 100,000,001 | 346,845,153 | 0 | 0 | 2,324,955 |
| shell_sort | next_line | 100,000,004 | 173,546,874 | 14,461,910 | 1,099,724 | 933,959 |
| shell_sort | ip_stride | 100,000,001 | 296,355,316 | 573,523 | 240,645 | 1,880,668 |
| shell_sort | my_prefetcher | 100,000,004 | 106,737,849 | 3,648,596 | 1,250,722 | 156,198 |
| gemm | no | 100,000,004 | 117,194,390 | 0 | 0 | 271,881 |
| gemm | next_line | 100,000,004 | 116,948,824 | 2,464,337 | 3,325 | 270,676 |
| gemm | ip_stride | 100,000,004 | 117,194,390 | 1 | 0 | 271,881 |
| gemm | my_prefetcher | 100,000,004 | 76,269,066 | 382,745 | 226,707 | 45,323 |

### 2.2 四项比较指标

| workload | prefetcher | IPC | Accuracy | Coverage estimate | Speedup（相对 no） |
| --- | --- | --- | --- | --- | --- |
| shell_sort | no | 0.288313 | N/A | N/A | 1.0000× |
| shell_sort | next_line | 0.576213 | 7.6043% | 54.0755% | 1.9986× |
| shell_sort | ip_stride | 0.337433 | 41.9591% | 11.3442% | 1.1704× |
| shell_sort | my_prefetcher | 0.936875 | 34.2795% | 88.8979% | 3.2495× |
| gemm | no | 0.853283 | N/A | N/A | 1.0000× |
| gemm | next_line | 0.855075 | 0.1349% | 1.2135% | 1.0021× |
| gemm | ip_stride | 0.853283 | 0.0000% | 0.0000% | 1.0000× |
| gemm | my_prefetcher | 1.311148 | 59.2319% | 83.3390% | 1.5366× |


## 3. 结果分析

### 3.1 shell_sort

无预取时，L1D 需求缺失为 2,324,955 次，IPC 只有 0.288313。next_line 将需求缺失降至 933,959 次，取得 1.9986× 加速，说明该负载中存在能够被相邻缓存行预取利用的局部性。不过它发出 14,461,910 次被接受的预取，Accuracy 仅 7.6043%，请求效率较低。

ip_stride 的 Accuracy 达到 41.9591%，高于自定义预取器的 34.2795%，但 useful 仅有 240,645，Coverage 只有 11.3442%，最终仅获得 1.1704× 加速。这说明高准确率不必然带来高 IPC：预测范围过窄时，大部分需求缺失仍然存在。

my_prefetcher 的 useful 为 1,250,722，需求缺失降至 156,198，相对 no 减少 93.28%，Coverage 达 88.8979%。其 issued 比 next_line 少 74.77%，却覆盖了更多有用访问，IPC 比 next_line 高 62.59%。这与设计中多上下文学习和增加提前量的目标一致。

Shell sort 的不同 gap 阶段会改变访问距离，插入过程还会引入反向访问、重复访问及多条指令流交织。单一固定步长对这些变化适应有限；PC delta 可以保留多种关联距离，页面上下文可汇聚多个 PC 的访问，步长和 next-line 则提供规则阶段的候选。这是基于算法和设计的解释；本实验没有逐地址轨迹分析或消融实验，不能把收益精确分摊到某一个来源。

其代价同样明显：L2 TOTAL MISS 从 no 的 1,353,472 增至 1,781,184，增加 31.60%；L1D USELESS 为 165,784，也高于 next_line 的 85,253。L1D 平均缺失时延从 222 降至 129.3 周期，但 L2 平均缺失时延从 210 升至 234.1 周期。整体结果体现了通过更多提前取数减轻需求关键路径等待的权衡。

### 3.2 gemm

gemm 的 no IPC 为 0.853283。next_line 发出 2,464,337 次被接受的预取，但 useful 只有 3,325，Accuracy 为 0.1349%，Coverage 为 1.2135%，Speedup 仅 1.0021×。这说明无条件预测下一行对本次执行中的需求缺失覆盖很弱。

ip_stride 仅有 1 次 issued、0 次 useful，测量周期与 no 完全一致。可以据此判断该基线在此运行中没有形成有效预取覆盖，但不能推导出“矩阵乘法没有步长规律”。矩阵访问可能包含连续访问、跨行或跨列访问、循环回绕和重复使用；具体布局、循环次序及同 PC 的访问交织都会影响一个简单步长预测器能否稳定训练。

my_prefetcher 的 useful 为 226,707，Accuracy 达 59.2319%，Coverage 达 83.3390%。需求缺失从 271,881 降至 45,323，减少 83.33%；L2 LOAD MISS 从 271,879 降至 21,987。CPU IPC 提升到 1.311148，分别比 no 和 next_line 高 53.66%、53.34%。结果与多 delta 覆盖重复访问关系、依据观测时延选择提前触发关系的设计目标相符，但仍需消融验证具体贡献。

此负载暴露了请求调度的效率问题：L1D REQUESTED 为 18,075,219，ISSUED 为 382,745，接口接受比例仅 2.12%。按照当前缓存实现，接口会在内部预取队列满时返回失败；该差距说明存在大量未被接受的调用，可能包含对相同候选的多次尝试，不能当作独立预测地址数或缺失数量。模块已检查返回值，但仍有优化重试节奏的空间。另外，L2 TOTAL MISS 从 272,303 增至 308,762，增加 13.39%。

## 4. 总结

本预取器在 shell_sort 和 gemm 上均取得了性能提升，相对无预取的加速比分别为 3.2495× 和 1.5366×。对于 shell_sort，不同排序阶段的 gap 变化、反向访问和多条访存指令交织，使单一固定步长难以覆盖全部访问。PC 与页面双上下文、多 delta 学习以及步长辅助，为这些模式提供了互补的预测依据，使需求缺失相对无预取减少约 93.28%。虽然其准确率低于 ip_stride，但覆盖率更高，最终获得了更好的 IPC。对于 gemm，next_line 和 ip_stride 在本次运行中的有效覆盖较弱，而自定义预取器能够利用更多历史地址关联，并根据观测时延选择提前触发关系，需求缺失减少约83.33%。这些结果与设计目标一致，但各预测组件的具体贡献仍需消融实验确认。难以预测的模式主要包括随机访问、依赖前一次加载结果的指针追逐、频繁切换的步长、跨页跳跃以及训练样本不足的短阶段。当前设计也存在资源开销和请求调度方面的局限：两个负载的 L2 总缺失数量均增加，gemm 的预取接口接受比例仅约 2.12%，表明存在大量未被接受的请求尝试。虽然这两组实验没有出现整体性能下降，但额外流量、缓存污染和队列竞争可能使其他负载退化。未来可采用自适应重试退避、更严格的候选去重与过期机制，并结合来源收益和资源压力动态调整预取深度、发出数量及填充层级；同时通过组件消融、容量敏感性分析和更广泛的工作负载测试，验证各项机制的贡献与泛化能力。

## 5. 材料

| 附件 | 内容 |
| --- | --- |
| p3/ | 八份未经改写的原始日志 |
| raw_counters.csv | 八组、七列整数原始计数器 |
| metrics.csv | IPC、Accuracy、Coverage estimate、Speedup，比例用小数保存 |
| supporting_counters.csv | 原生 L1D/L2 辅助计数器和时延 |
| local-result.json | 本地测试结果 | 


