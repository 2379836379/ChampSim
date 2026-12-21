# 已知在线版本

| 目录 | 用户报告的在线分数 | 结构 |
| --- | ---: | --- |
| `score-81.37/` | 81.37 | Hyperion+：PC/页面及时 delta、步长辅助、反馈选层 |
| `score-71.4/` | 71.4 | StreamFusion：next-line、步长、delta 序列、空间访问图 |

各目录的 `manifest.json` 保存对应头文件和实现文件的 SHA-256。两份文件必须使用同一版本，不能混用。

2026-12-21 按用户要求，当前 `prefetcher/my_prefetcher/` 及提交副本 `lab3-part3/my_prefetcher/` 均已恢复为 `score-81.37/` 中的原始源码，SHA-256 与其 manifest 一致。

回退前源码保存在 `before-rollback-20261221/`。已有 `design.md`、`design-report.md`、`report.md`、计数器 CSV、验证记录及本地得分 124.918602 对应回退前版本，不应当作当前 81.37 版的新测试结果。81.37 是此前用户报告的在线得分，本次回退没有重新进行性能评测。
