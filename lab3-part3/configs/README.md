# 实验配置附件说明

这里区分当前文件快照与规范参考配置。现有日志没有保存完整历史构建配置，以下文件均不能直接作为生成八组日志的原始配置证明。

| 文件 | 来源与用途 |
| --- | --- |
| `observed_lab3_config3.json` | 当前仓库 `lab3_config3.json` 的逐字节快照 |
| `observed_lab3_part3.sh` | 当前运行脚本的逐字节快照，仅作证据；直接执行会重新运行模拟并写入结果 |
| `observed_core_inst.cc.inc` | 当前生成代码的逐字节快照，可见 `my_prefetcher` 与 `hashed_perceptron` 的实例化；不是可移植配置文件 |
| `part2_reference_{no,next_line,ip_stride}.json` | Part 2 已有参考配置的逐字节副本，Part 2 未确认其为历史运行配置 |
| `reference_{no,next_line,ip_stride,my_prefetcher}.json` | 从当前 `lab3-auto-run.py` 的 `DEFAULT_CONFIG` 生成，只有可执行文件名和 L1D 预取器不同；本次没有使用它们运行模拟 |

当前直接构建配置省略了 `ooo_cpu`，默认实现采用 `hashed_perceptron`；规范参考配置显式指定 `bimodal`，与评分脚本一致。不能混用这两条构建路径的结果并直接宣称平台相同。

如需按规范配置重跑，可在仓库根目录对四个 `reference_*.json` 分别执行 `./config.sh` 和 `make`，再用对应的 `bin/champsim_p3_reference_<prefetcher>` 运行两个 trace；每组固定 `--warmup-instructions 20000000 --simulation-instructions 100000000`。运行时应另存实际构建配置、源码版本和 trace 哈希，并同时保留标准输出及错误输出。本文没有执行该重跑流程。

附件哈希和原始来源路径见 [experiment-provenance.json](../experiment-provenance.json)。
