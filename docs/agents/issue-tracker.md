# 本地 Markdown 工单

## 需求与实现工单

每个功能使用一个 `.scratch/<feature-slug>/` 目录。发布时按需创建目录，使用以下相对路径。

- `spec.md` 存放需求规格。
- `issues/<NN>-<slug>.md` 每个文件存放一张实现工单，编号从 `01` 开始。
- 在工单开头用 `Status:` 记录分流状态，取值见同目录下的 `triage-labels.md`（相对于本文档）。
- 在工单末尾的 `## Comments` 下追加讨论记录。

读取工单时，优先使用给定路径。只有编号时，在对应功能目录下按编号查找。若多个功能有相同编号且无法确定范围，先确认功能名。

## /wayfinder

每项探索使用 `.scratch/<effort>/`。在 `map.md` 中保留 `## Notes`、`## Decisions so far` 和 `## Fog` 三节。

每个子工单写入 `issues/<NN>-<slug>.md`，从 `01` 开始编号，正文写清待解答的问题。子工单使用独立的认领和解决状态。

1. 在文件开头用 `Type:` 标明 `research`、`prototype`、`grilling` 或 `task`。如有依赖，用 `Blocked by: 01, 02` 这样的格式列出编号。
2. 按编号从小到大，选取第一张未解决、未认领且所有依赖都已解决的子工单。
3. 开始工作前写入 `Status: claimed` 并保存。
4. 完成后在 `## Answer` 下追加答案，改为 `Status: resolved`，再把结论摘要和工单链接加到 `map.md` 的 `## Decisions so far` 下。
