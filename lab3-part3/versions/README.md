# 已知在线版本

| 目录 | 用户报告的在线分数 | 结构 |
| --- | ---: | --- |
| `score-81.37/` | 81.37 | Hyperion+：PC/页面及时 delta、步长辅助、反馈选层 |
| `score-71.4/` | 71.4 | StreamFusion：next-line、步长、delta 序列、空间访问图 |

各目录的 `manifest.json` 保存对应头文件和实现文件的 SHA-256。两份文件必须使用同一版本，不能混用。

当前工作源码是 `prefetcher/my_prefetcher/` 下的 Hyperion 恢复候选版，不等同于上述任一已测版本，在线分数尚待评测。详情见上级 `design.md`、`validation.json`。
