# 当前源码版本

2026-12-21 恢复至已存档的在线 81.37 版 Hyperion+。

- 运行源码：`../prefetcher/my_prefetcher/my_prefetcher.h`、`my_prefetcher.cc`。
- 提交副本：`my_prefetcher/my_prefetcher.h`、`my_prefetcher.cc`。
- 两处源码均与 `versions/score-81.37/manifest.json` 中的 SHA-256 一致。
- 保留 PC/页面及时 delta、PC 步长辅助、来源反馈和重试缓冲；历史长度为 64，步长前瞻上限为 8。
- 回退前源码保存在 `versions/before-rollback-20261221/`。

现有设计报告中历史长度 128、步长前瞻上限 16 的描述，以及八组实验数据和本地得分 124.918602，均属于回退前版本。原始材料保留作为历史记录，不能直接作为本次恢复版本的实验结果。此前在线分数 81.37 也不代表此次重新评测的得分。
