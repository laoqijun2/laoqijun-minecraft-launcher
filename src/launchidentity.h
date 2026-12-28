#pragma once

#include <QString>

// 当前选中的玩家身份快照：由 AccountsController 产出，InstancesController 在启动时取用；
// 只含启动所需字段，不含刷新令牌等持久凭据。离线身份 uuid/accessToken 为空，
// 由启动逻辑按玩家名推导离线 UUID 并使用占位令牌。
struct LaunchIdentity {
    QString username;     // 启动时写入游戏玩家名
    QString uuid;         // 微软账号的玩家 UUID；离线为空
    QString accessToken;  // 微软账号访问令牌；离线为空
    QString userType;     // legacy / msa；离线为空
    QString xuid;         // 微软账号 xuid；离线为空
    QString clientId;     // 微软账号对应的启动器应用 ID（如需要）；离线为空
    bool online = false;  // 是否为微软账号身份
};
