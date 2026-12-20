# Hyperion 复现说明

本版将 `my_prefetcher` 改为 Hyperion 的预测行为复现，仍挂载于 L1D。依据论文第 4 节、表 2 和表 3 实现 PC/Page 两路及时 delta 学习、置信度调度和预取缓冲。原有混合方案的步长预测、额外 MSHR 配额、4 KB 跨页过滤、平滑反馈均已移除。

## 参数与结构

| 结构/参数 | 当前实现 |
| --- | --- |
| PC 历史表 | 16 项全相联，每项 8 条块地址/时间戳历史 |
| Page 历史表 | 2 组 × 16 路，每项 8 条历史 |
| PC delta 表 | 16 项全相联，每项 8 个 delta |
| Page delta 表 | 4 组 × 16 路，每项 8 个 delta |
| delta / 计数器 | 有符号 13 位范围（−4096…4095 个块）；总计数和局部计数均按 4 位范围维护 |
| 逻辑页 | 32 KB，与操作系统 4 KB 页区分 |
| 输出门槛 | 总计数 ≥8；L2 置信度 ≥0.2，L1D ≥0.8 |
| 发出上限 | 每次 potential miss 最多选择 12 个去重目标，按置信度降序处理 |
| 反馈 | 每 10,000 个本地周期计算 useful/(useful+useless)，低于 0.6 时全部转往 L2 |
| Prefetch Buffer | 32 项 FIFO，记录尚未被接口接受的目标与填充选择 |

历史表和 delta 表分开替换，生命周期独立。组索引使用上下文键取模，替换优先空项，其次选择模拟时间最早使用的项，同时间时按固定顺序处理。软件保留完整 tag、地址和时间戳，不模拟论文的截断或位级压缩，因此不能声称软件结构占用论文所列的 4.43 KB。

## 事件流程

1. **Demand miss**：保存首次需求时间、PC 和块地址，更新 PC/Page 历史，再查询两路 delta 表。对已跟踪的同块未完成需求，不重复写历史，也不覆盖首次时间。
2. **Demand fill**：用填充时间减请求开始时间得到时延 `L`。分别查找同 PC、同逻辑页历史，从时间不晚于 `t_d−L` 的触发块学习 `delta=目标块−触发块`。不会因延迟填充而恢复已被替换的历史。
3. **Prefetch fill**：保存从接口接受到填充的时延，等待首次需求命中后再训练。该首次命中随后更新历史并生成下一批预测。
4. **普通需求命中**：不训练、不更新历史、不生成新预测，只尝试按 FIFO 顺序发出缓冲中的预测。

Page 历史同块只保留一条，新的 potential miss 将其移到最新位置并更新时间；PC 历史保留访问顺序。每次训练同一 delta 只计一次。总计数递增到 15 时，总计数与已有局部计数减半，再更新本次匹配的局部计数；新 delta 替换局部计数最小项。只有总计数至少为 8 时才输出候选。

PC 和 Page 分别学习，不使用 `(PC, Page)` 组合键。两路候选取置信度较高者去重并排序，过滤已知驻留或未完成请求。没有额外步长补充、访问间隔估计或基于 MSHR 占用的数量限制。

## 请求、填充与反馈边界

`prefetch_line(address, fill_l1, metadata)` 的布尔值只表示是否填入当前 L1D。低置信度候选通过 `false` 向下层转发，不修改共享层次。拒绝请求不写入已发出请求表；PB 保存这些候选，在普通需求命中时重试，以真正被接受的时刻作为预取计时起点。缓冲已满时只允许新的 L1D 目标替换最老项，相同缓冲目标可升级为 L1D。

需求若合并到已接受的 L1D 预取，保留预取起始时间和首次需求时间，在填充时训练一次，并清除该行的未使用状态。按论文的首次命中/未使用淘汰定义，它不额外增加模块 useful；这与 ChampSim 原生 useful（包括在途合并）不同。若原先只是下层预取，后来发生 L1D demand miss，则重新从该需求计量 L1D 取数时延。

反馈不使用平滑和最少样本数；初始准确率为 1.0，无 useful/useless 样本的区间保留上次值。未使用的预取行被真正替换时记 useless。旁路 `way == NUM_WAY` 只结束请求跟踪，不访问逐 way 状态。

请求计时使用模块自有的 64 组 ×16 路元数据表，逐 set/way 状态也归模块所有。接口接受可能只产生命中/合并而没有 fill；因此请求在 4,096 个本地周期后失效，避免永久抑制目标。这是对课程回调可见性的适配，并非扩大模拟器的 MSHR 或队列。所有时间均来自 `intern_->current_time`，周期换算只用 `intern_->clock_period`，状态跨 warmup/ROI 保留。

## 课程平台适配与复现范围

- PC/Page 历史表和 delta 表使用独立结构，采用课程允许的简化。
- 论文按虚拟地址学习；本平台提供物理地址，因此本版使用 **32 KB 物理区域**作为 Page 上下文，并允许学到的 PC delta 跨页应用。这保留论文预测行为，但无法恢复不可见的虚拟邻接关系。
- 仅 LOAD 形成需求历史，零 PC 只参与 Page 学习；不将外部 PREFETCH 流量当成需求训练。
- 按课程允许的简化，不实现预取填充触发的额外预测。fill 仍维护时延、请求和行状态。
- 保持 `lab3_config3.json`、缓存延迟、激活掩码、队列、MSHR、物理/虚拟模式和缓存层次不变。

## 构建与验证

测试位于 `test/cpp/src/454-my-prefetcher-behavior.cc`，针对 potential miss、及时性筛选、独立历史/delta 状态、计数衰减、候选优先级和数量、两级门槛、跨 4 KB/32 KB 边界、接口拒绝与 PB 重试、首次使用/在途合并、下层请求计时、反馈、旁路和跨阶段保留进行验证。

本次编译通过，11 个定向测试、172 条断言通过。`shell_sort` 和 `gemm` 均完成 100,000 条预热、1,000,000 条测量指令的短程仿真：

| trace | IPC | 原生 L1D pf_issued | 原生 L1D pf_useful |
| --- | --- | --- | --- |
| shell_sort | 0.8801 | 12,605 | 0 |
| gemm | 1.308 | 3,039 | 994 |

这里的 issued 包含向下层转发的请求，不能据此直接计算 L1D 预取准确率。特别是 `shell_sort` 未观察到 L1D useful，不能将行为复现视为性能已改善。日志保存在 `/tmp/champsim-lab3-build/hyperion-shell-sort-smoke.txt`、`hyperion-gemm-smoke.txt`；短测没有运行统一 next_line 对照。

原构建目录有不可写的旧产物，本环境使用独立中间目录：

```bash
./config.sh --no-compile-all-modules \
  --prefix /tmp/champsim-lab3-build \
  --bindir /home/ubuntu/ChampSim/bin lab3_config3.json
make -j4 OBJ_ROOT=/tmp/champsim-lab3-build/.csconfig \
  DEP_ROOT=/tmp/champsim-lab3-build/.csconfig \
  CPPFLAGS='-I/home/ubuntu/ChampSim/inc -isystem /home/ubuntu/ChampSim/vcpkg_installed/x64-linux/include' \
  /home/ubuntu/ChampSim/bin/champsim_my_prefetcher
```

功能检查不能证明性能改善。完整性能需使用课程固定平台、相同分支预测器与统一 next_line 基线进行 20M 预热、100M 测量评估；论文的性能数字不代表本版实现的实测结果。
