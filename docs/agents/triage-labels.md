# 工单分流标签

技能提到分流角色时，将对应的标签写入普通工单的 `Status:` 行。自定义名称时只改第二列。

| 技能角色 | 本地标签 | 含义 |
| --- | --- | --- |
| `needs-triage` | `needs-triage` | 等待维护者评估 |
| `needs-info` | `needs-info` | 等待提交者补充信息 |
| `ready-for-agent` | `ready-for-agent` | 需求已明确，代理可独立实现 |
| `ready-for-human` | `ready-for-human` | 需要人工实现 |
| `wontfix` | `wontfix` | 决定不处理 |
