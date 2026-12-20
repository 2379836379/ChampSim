# 自定义预取器实现说明

实现位于 `prefetcher/my_prefetcher/my_prefetcher.h` 和 `my_prefetcher.cc`，由 `lab3_config3.json` 挂载到 L1D。该方案借鉴 Hyperion 的 PC/Page 互补上下文和及时 delta 训练，加入稳定步长预测作为冷启动补充。

**预测结构**

- PC 表：64 组、4 路，共 256 项，以完整 PC 为键。
- 页面表：32 组、4 路，共 128 项，以物理页号为键。
- 每个上下文保存最多 32 条块地址/时间戳历史、8 个 delta 及其计数，以及最近步长、步长稳定度和平均访问间隔。
- 请求时间表与近期目标表各为 64 组、4 路；另用模块自身的逐 set/way 状态记录已填充行的取数时延和是否尚未使用。

表容量固定，以模拟时间选择被替换项。代码不修改缓存、MSHR 或队列内部结构，也没有复现论文的位级存储压缩，因此不能将其存储量视为论文的 4.43 KB。

**训练和预测流程**

1. 只用 LOAD 更新模式。PC 为零时仍学习页面模式，但不创建零 PC 项。同一上下文连续访问同一缓存行时，不重复更新历史和步长。
2. 对 demand miss 记录首次观察到的请求时间；重复访问和请求合并保留原时间。填充时计算取数时延，并从同 PC、同页面历史中寻找足够早的触发块，学习最多 8 个不同的及时 delta。
3. 对已接受的 L1D 预取保存发出时间，填充后保存取数时延；首次需求命中时再训练。若 demand 在填充前到达，则按请求合并处理，在填充时训练并计入模块反馈中的 useful，避免随后误记为 unused。
4. delta 置信度为局部计数除以训练总计数。至少训练 8 次才输出；PC 候选门槛为 40%，页面候选门槛为 55%。总计数达到 63 后减半所有计数，以适应阶段变化。
5. PC 步长连续稳定后提供补充预测，根据测量时延与访问间隔选择 1–8 步的提前距离。两路 delta 和步长候选合并去重，以最高置信度排序。
6. 过滤已经驻留、尚在请求中、或近期已发出的目标。考虑到输入为物理地址，所有目标限制在当前物理页内，避免把跨页物理连续性当作程序规律。

**发出控制和状态维护**

MSHR 占用低于 50% 时，每次最多接受 4 个预测；达到 50% 后最多 2 个，达到 85% 或反馈准确率低于 45% 时最多 1 个。候选置信度至少 80%、反馈准确率至少 60%、且 MSHR 占用低于 50% 时填入 L1D；其他被选中的候选通过 `prefetch_line(..., false, ...)` 向下层转发。

每 10,000 个本地缓存周期，用首次使用、需求合并与未使用淘汰的反馈更新平滑准确率。样本少于 8 个时保留先前估计。反馈统计用于发出控制，与 ChampSim 原生统计不必完全相同。

只有 `prefetch_line()` 返回成功才登记预取请求或近期目标。拒绝时丢弃本轮剩余候选，后续预测仍可重新尝试。近期过滤使用有期限的模拟时间窗口；可能永远没有填充回调的请求在 4,096 周期后失效。向下层转发的请求只进入近期过滤表，不假定其一定产生 L1D 填充。

operate 和 fill 都按 `champsim::block_number` 归一化地址。所有时间来自 `intern_->current_time`，通过 `intern_->clock_period` 转换周期；预测器状态跨预热/测量边界保留。fill 的旁路标志 `way == NUM_WAY` 不会索引逐 way 状态。回调原样返回传入的 metadata。

**验证与运行**

已编译生成 `bin/champsim_my_prefetcher`。7 个针对性测试、95 条断言通过，测试源码位于 `test/cpp/src/454-my-prefetcher-behavior.cc`，覆盖字节归一化、首次请求时间、及时性筛选、拒绝后的重新发出、去重、需求合并、首次预取命中训练、不同/零 PC 的页面学习、旁路、过期、预取流量过滤、跨阶段状态和物理页边界。

另外，`shell_sort` 和 `gemm` 均完成 100,000 条预热、1,000,000 条测量指令的短程仿真，并观察到非零预取请求与 useful 计数。这些检查用于验证功能，不代表完整评测分数。

本环境原有 `.csconfig` 和 `absolute.options` 含不可写的旧构建产物，因此本次使用独立中间目录构建：

```bash
./config.sh --no-compile-all-modules \
  --prefix /tmp/champsim-lab3-build \
  --bindir /home/ubuntu/ChampSim/bin lab3_config3.json
make -j4 OBJ_ROOT=/tmp/champsim-lab3-build/.csconfig \
  DEP_ROOT=/tmp/champsim-lab3-build/.csconfig \
  CPPFLAGS='-I/home/ubuntu/ChampSim/inc -isystem /home/ubuntu/ChampSim/vcpkg_installed/x64-linux/include' \
  /home/ubuntu/ChampSim/bin/champsim_my_prefetcher
```

短程仿真日志在 `/tmp/champsim-lab3-build/shell_sort-smoke.txt` 和 `gemm-smoke.txt`。完整性能仍需按课程的 20M 预热、100M 测量和统一基线进行人工评测；目前没有声称相对 `next_line` 的加速。
