#pragma once

#include <QList>
#include <QString>

// 一个游戏实例：选定游戏版本的一套独立游戏环境。玩家可见的名称用于区分同一
// 游戏版本的多个实例；存档、模组和配置保存在实例自己的可写目录。
// 共享内容（游戏版本目录、assets/libraries、兼容 Java）只读复用，不复制进实例目录。
struct GameInstance {
    QString id;                // 稳定标识，也是实例目录名
    QString name;              // 玩家可辨认的名称
    QString gameVersion;       // 游戏版本标识，例如 1.20.1
    QString directory;         // 实例自己的可写目录，含 saves/mods/config
    QString versionDirectory;  // 共享的游戏版本目录（只读）
    QString gameRoot;          // 共享资源根目录，assets 与 libraries 位于其下（只读）
    QString javaExecutable;    // 上次实际生效的 Java 运行时（只读，自动记录）
    QString javaChoice;        // 玩家为该实例指定的运行时；空表示跟随本轮检查的结果

    bool isValid() const
    {
        return !id.isEmpty() && !name.isEmpty() && !directory.isEmpty();
    }
    bool hasJavaChoice() const { return !javaChoice.isEmpty(); }

    QString savesDirectory() const { return directory + "/saves"; }
    QString modsDirectory() const { return directory + "/mods"; }
    QString configDirectory() const { return directory + "/config"; }
    QString assetsDirectory() const { return gameRoot + "/assets"; }
    QString librariesDirectory() const { return gameRoot + "/libraries"; }
};

// 创建实例所需的输入：游戏版本目录、可辨认的名称（留空则使用版本号）、
// 已通过兼容检查的 Java 运行时。
struct InstanceRequest {
    QString versionDirectory;
    QString name;
    QString javaExecutable;
};

// 游戏实例的应用接口：界面与自动化测试共用同一套实例逻辑。
// 实例目录与元数据保存在 QStandardPaths::AppDataLocation 下：元数据为
// instances.json，每个实例一个 instances/<id>/ 目录。
//
// 删除只影响该实例自己的目录；共享的游戏目录、assets/libraries 与 Java 运行时
// 从不删除，因此删除一个实例后其他实例仍能启动，断网时也如此。
class InstanceStore {
public:
    // filePath 为空时使用应用数据目录下的 instances.json；只指定 filePath 时，
    // 实例根目录默认是它同级的 instances 目录。测试用显式路径隔离数据。
    explicit InstanceStore(QString filePath = {}, QString instancesRoot = {});

    QString filePath() const { return path; }
    QString instancesRoot() const { return root; }

    // 读取本地文件；没有文件或内容不可用时保持空状态，不抛出错误。
    // 文件里与 id 不一致或越界的条目会被丢弃，实例目录永远由根目录和 id 推导。
    bool load();

    QList<GameInstance> instances() const { return items; }

    // 按 id 查找；未知 id 返回无效实例。
    GameInstance instance(const QString &id) const;

    // 上次的有效选择；没有保存过，或指向已不存在的实例时返回无效实例。
    GameInstance selected() const;
    bool hasSelection() const;

    // 创建实例：建立 saves/mods/config，记录共享内容并选中它。
    // 失败时不改变已有的实例列表和选择。
    GameInstance create(const InstanceRequest &request, QString *error = nullptr);

    // 选中已保存的实例。未知实例不会改变当前选择。
    bool select(const QString &id, QString *error = nullptr);

    // 记录实例实际使用的 Java 运行时。启动时实例没有可用记录（未记录或文件已不存在）
    // 会回落到本轮检查的 Java，并把结果写回实例，之后启动直接复用。
    bool rememberJava(const QString &id, const QString &javaExecutable, QString *error = nullptr);

    // 为实例指定 Java 运行时：只影响这个实例，其他实例与系统默认 Java 保持原样。
    // 记录前由调用方按游戏版本的要求校验运行时；这里只要求可执行文件存在。
    // 指定的运行时之后缺失或不再匹配时仍会保留，供启动前说明原因并改选。
    bool designateJava(const QString &id, const QString &javaExecutable, QString *error = nullptr);

    // 取消实例的 Java 指定，回到跟随本轮检查结果的运行时；最后生效的运行时保留。
    // 没有指定时调用是无操作。
    bool clearJavaDesignation(const QString &id, QString *error = nullptr);

    // 删除实例：只删除它自己的目录，共享内容与其余实例保持原样。
    // 未知实例或删除失败时返回 false 并说明原因。
    bool remove(const QString &id, QString *error = nullptr);

private:
    bool write(QString *error = nullptr) const;
    int indexOf(const QString &id) const;
    QString directoryFor(const QString &id) const;

    QString path;
    QString root;
    QList<GameInstance> items;
    QString chosen;
};
