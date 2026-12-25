#pragma once

#include <QString>

// 脱敏阶段诊断日志：仅记录登录/下载等流程的阶段与 HTTP 状态，
// 绝不写入授权码、设备码、访问/刷新令牌、Cookie 或带查询参数的 URL。
namespace diagnostics {
// 应用数据目录下的 diagnostics.log（首次创建权限 0600）。
QString logPath();
void append(const QString &stage, const QString &detail = {});
// 供「查看详情」展示：返回已脱敏的最近若干行，缺失时返回空串。
QString recentText(int maxLines = 200);
// 清空日志（例如诊断重置时）。
void clear();
}
