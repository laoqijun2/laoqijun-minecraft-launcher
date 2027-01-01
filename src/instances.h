#pragma once

#include "componentstate.h"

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
    QString group;             // 玩家自定义的分组名；空表示未分组
    QString icon;              // 实例图标标识；空表示默认图标
    QString notes;             // 玩家备注
    // 启动前检查开关（实例级）：useGlobalChecks 为 true 时跟随全局设置；为 false 时
    // 使用本实例记住的 verifyGame/verifyJava 本地值（切换回跟随全局时本地值保留）。
    bool useGlobalChecks = true;
    bool verifyGame = true;
    bool verifyJava = true;

    // 组件方案：当前生效的方案与上次成功变更前的方案。只保留一条前态供一次撤销，
    // 回滚成功后清空；previousComponents 的本机路径是变更前的旧路径。
    components::Plan components;
    components::Plan previousComponents;
    bool hasPreviousComponents = false;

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
    QString group;
    QString icon;
    // 创建/导入实例时一并写入的组件方案；为空字段由版本目录与请求补齐。
    components::Plan components;
};

namespace components {
// 实例当前生效的组件方案。索引里已有组件数据时直接返回并让 versionDirectory、
// javaExecutable、minecraft 与实例字段保持同步；旧索引没有组件数据时，从版本层
// 元数据（加载器、独立 OptiFine）与 mods/ 中可保守识别的组合 OptiFine 模组补齐。
// versionDirectory/javaExecutable 是本机路径；跨机器写入整合包请用 toPackJson()
// 或 withoutHostPaths()，不要把实例外的绝对路径写进包。
Plan current(const GameInstance &instance);
} // namespace components

// 游戏实例的应用接口：界面与自动化测试共用同一套实例逻辑。
// 应用数据目录保留 instances.json 索引；每个实例在游戏目录下使用独立的 instances/<id>/。
//
// 删除只影响该实例自己的目录；共享的游戏目录、assets/libraries 与 Java 运行时
// 从不删除，因此删除一个实例后其他实例仍能启动，断网时也如此。
class InstanceStore {
public:
    // filePath 为空时使用应用数据目录下的 instances.json；只指定 filePath 时，
    // 默认使用同级 game/instances；旧布局在确认迁移前保留。显式实例目录优先。
    explicit InstanceStore(QString filePath = {}, QString instancesRoot = {});

    QString filePath() const { return path; }
    QString instancesRoot() const { return root; }

    // 读取本地文件；没有文件或内容不可用时保持空状态，不抛出错误。
    // 文件里与 id 不一致或越界的条目会被丢弃，实例目录永远由根目录和 id 推导。
    bool load();
    QString managedGameRoot() const { return managed; }
    bool needsMigration() const { return legacy; }
    bool storageAvailable(QString *error = nullptr) const;
    // 调用方独占安装和实例写入期间执行。成功后旧文件仍保留在原处。
    bool relocate(const QString &target, QString *error = nullptr);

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

    // 局部更新实例的可编辑属性：name/group/icon/notes/javaChoice/useGlobalChecks/
    // verifyGame/verifyJava。id、目录与共享路径不可改；javaChoice 为空表示取消指定。
    // 先校验再原子写入；失败时不变更已有记录。
    bool update(const QString &id, const GameInstance &values, QString *error = nullptr);

    // 应用新的组件方案。校验游戏版本目录（必须位于该实例共享的游戏根目录内且
    // 可读取）、Java 运行时与方案字段；成功后原子保存，并把上一个成功方案保留为
    // 唯一前态。受管组合 OptiFine 模组从实例缓存 .launcher/components/blobs/<hash>.jar
    // 复制到 mods/ 或禁用/删除，只处理能由记录哈希与缓存核对的对象，不覆盖同名
    // 无关文件；失败时索引、模组与选择保持原样，实例仍是同一个稳定 id。
    // Java 变化时：已指定运行时的实例跟随到新运行时；跟随检查结果的实例保持
    // 「未指定」，只更新最后生效的运行时。
    bool applyComponents(const QString &id, const components::Plan &plan, QString *error = nullptr);

    // 撤销最近一次成功的组件变更：恢复上一个方案、版本/Java 选择与受管 OptiFine
    // 模组，成功后清空前态；没有前态或恢复失败时返回 false，当前方案保持不变。
    bool rollbackComponents(const QString &id, QString *error = nullptr);

    // 删除实例：只删除它自己的目录，共享内容与其余实例保持原样。
    // 未知实例或删除失败时返回 false 并说明原因。
    bool remove(const QString &id, QString *error = nullptr);

private:
    bool write(QString *error = nullptr) const;
    int indexOf(const QString &id) const;
    QString directoryFor(const QString &id) const;

    QString path;
    QString explicitRoot;
    QString managed;
    QString root;
    bool legacy = false;
    bool readable = false;
    bool indexValid = false;
    QList<GameInstance> items;
    QString chosen;
};
