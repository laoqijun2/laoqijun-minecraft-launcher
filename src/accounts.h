#pragma once

#include <QList>
#include <QString>

// 本机保存的自定义离线账号。玩家名决定身份：uuid 与启动时写入游戏的 --uuid 相同，
// 因此同名账号始终代表同一名本地玩家，不同账号不会混淆。
struct OfflineAccount {
    QString name;
    QString uuid;

    bool isValid() const { return !name.isEmpty() && !uuid.isEmpty(); }
};

// 玩家名的规范化：去掉首尾空白，要求 1–16 个字符且不含空白或控制字符。
// 合法时返回规范化后的玩家名，否则返回空字符串。
QString normalizedPlayerName(const QString &name);

// 离线账号的应用接口：界面与自动化测试共用同一套账号逻辑。
// 账号列表与上次的选择保存在应用数据目录下的 accounts.json，只读写本地文件，
// 不访问网络，因此断网时仍可创建、切换账号并启动本地游戏。
// 选择只由 select()/remember() 这类显式操作改变：任何登录失败或读取失败都不会
// 自动改用离线身份。微软登录接入后沿用此规则，由玩家决定重试或改选身份。
class AccountStore {
public:
    explicit AccountStore(QString filePath = {});

    QString filePath() const { return path; }

    // 读取本地文件；没有文件或内容不可用时保持空状态，不抛出错误。
    bool load();

    QList<OfflineAccount> accounts() const { return items; }

    // 上次的有效选择；没有保存过，或指向已不存在的账号时返回无效账号。
    OfflineAccount selected() const;
    bool hasSelection() const;

    // 添加账号。同名账号直接复用，不会产生第二个身份；当前选择保持不变。
    OfflineAccount add(const QString &name, QString *error = nullptr);

    // 选中已保存的账号。未知身份不会改变当前选择。
    bool select(const QString &uuid, QString *error = nullptr);

    // 添加并选中：玩家确认使用某个身份时调用，重启后首页恢复这个选择。
    OfflineAccount remember(const QString &name, QString *error = nullptr);

    // 删除一个已保存的离线账号（供账号设置页使用）。被删除的账号正是上次选择时，
    // 选择一并清空；其余账号与选择保持不变。未知身份返回 false 并说明原因。
    bool remove(const QString &uuid, QString *error = nullptr);

private:
    bool write(QString *error = nullptr) const;
    int indexOf(const QString &uuid) const;

    QString path;
    QList<OfflineAccount> items;
    QString chosen;
};
