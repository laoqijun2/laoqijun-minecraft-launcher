#pragma once

#include <QObject>
#include <QString>
#include <QUrl>
#include <QVariantList>
#include <QVariantMap>

// 实例窗口的文件服务（上下文属性 instanceFiles）。
//
// 约定：
//  - 每次调用都按传入的实例 id 重新读取 InstanceStore，只用该实例自己的目录；
//    窗口固定实例，不会因为当前选中项变化而串到别的实例。
//  - 所有路径都是相对实例目录的路径；拒绝绝对路径、反斜杠、`.`/`..` 片段、
//    空字节与符号链接（含中间目录），实例目录本身也必须位于实例根目录内。
//  - 所有操作都是显式调用触发的本地读写；不轮询、不启动后台任务、不访问网络。
//  - 失败时返回空列表/false，并把原因放在 lastError（读取日志与服务器列表另外
//    在返回的 map 里带 ok/error，方便界面直接展示）。
class InstanceFiles final : public QObject {
    Q_OBJECT
    Q_PROPERTY(QString lastError READ lastError NOTIFY errorChanged)

public:
    // 空路径与 InstanceStore 的默认值一致（应用数据目录下的 instances.json 与实例根目录）。
    explicit InstanceFiles(QString instancesFile = {}, QString instancesRoot = {}, QObject *parent = nullptr);

    QString lastError() const { return m_error; }

    // ---- 文件管理：folder 只接受 mods / resourcepacks / shaderpacks ----
    // 返回直接子项：name、displayName（去掉 .disabled）、path、isDir、enabled、size、modifiedMs。
    Q_INVOKABLE QVariantList entries(const QString &instanceId, const QString &folder);
    // 把本地文件复制进实例的 folder；同名文件会被原子替换（先写临时文件再改名）。
    Q_INVOKABLE bool addFiles(const QString &instanceId, const QString &folder, const QVariantList &urls);
    // 把本地文件夹复制成实例 folder 下的同名文件夹；目标已存在时拒绝，不覆盖。
    // folder 接受 resourcepacks / shaderpacks / saves；世界文件夹必须含 level.dat。
    Q_INVOKABLE bool importFolder(const QString &instanceId, const QString &folder, const QString &sourcePath);
    // 启用/禁用：在条目名后追加或去掉 .disabled（不改文件内容）。
    Q_INVOKABLE bool setEnabled(const QString &instanceId, const QString &folder, const QString &path,
                                bool enabled);
    // 删除文件或文件夹：只接受 mods / resourcepacks / shaderpacks / saves / screenshots 的直接子项。
    // 删除文件夹会递归删除其内容；调用方负责先让玩家确认。
    Q_INVOKABLE bool removeEntry(const QString &instanceId, const QString &path);

    // ---- 世界与截图 ----
    // saves/ 下的世界文件夹：name、path、hasLevel、iconUrl、modifiedMs。
    Q_INVOKABLE QVariantList worlds(const QString &instanceId);
    // screenshots/ 下的图片：name、path、url、size、modifiedMs、width、height。
    Q_INVOKABLE QVariantList screenshots(const QString &instanceId);

    // ---- 日志 ----
    // group 为 "game"（logs/ 下的 Minecraft 日志）或 "other"（启动日志、崩溃报告、旧日志归档）。
    // 返回：name、label、path、kind、size、modifiedMs、compressed。
    Q_INVOKABLE QVariantList logs(const QString &instanceId, const QString &group);
    // 只读取 logs/ 或 crash-reports/ 下的日志/文本/压缩日志；普通文本只读末尾 maxBytes
    // （0 表示默认 512 KiB，上限 4 MiB），截断时丢掉开头的残行；.gz 会先解压再取末尾。
    // 返回：ok、error、text、totalBytes、loadedBytes、truncated、compressed。
    Q_INVOKABLE QVariantMap readLog(const QString &instanceId, const QString &path, int maxBytes = 0);
    // 导出日志到玩家选择的本地路径：.gz 解压成文本，其余按原字节复制；覆盖前由文件对话框确认。
    Q_INVOKABLE bool exportLog(const QString &instanceId, const QString &path, const QString &targetPath);

    // ---- 服务器列表（真实 servers.dat：未压缩 raw NBT；旧 gzip 文件仍可读取）----
    // 返回：ok、error、exists、servers（name、ip、icon（base64）、iconUrl、acceptTextures）。
    Q_INVOKABLE QVariantMap servers(const QString &instanceId);
    // 以列表内容整体重写 servers.dat 为 raw NBT（先写临时文件再原子替换）；旧 gzip 读入后也按 raw 写回，
    // 现有文件无法解析时拒绝覆盖。
    Q_INVOKABLE bool saveServers(const QString &instanceId, const QVariantList &servers);

    // ---- 打开目录/文件（QDesktopServices）----
    // 只打开实例内的目录；空路径表示实例根目录。
    Q_INVOKABLE bool openFolder(const QString &instanceId, const QString &path);
    // 只打开实例内的普通文件。
    Q_INVOKABLE bool openPath(const QString &instanceId, const QString &path);
    // 打开实例记录的游戏版本目录（共享只读目录，来自 InstanceStore 而非界面输入）。
    Q_INVOKABLE bool openVersionFolder(const QString &instanceId);

    // ---- 小工具 ----
    // 把文件对话框的 URL 还原成解码后的本地路径；不是本地文件时返回空串。
    Q_INVOKABLE QString localPath(const QUrl &url) const;
    // 复制文本到系统剪贴板（日志复制）；没有可用的图形应用时返回 false。
    Q_INVOKABLE bool copyText(const QString &text);

signals:
    void errorChanged();

private:
    void setError(const QString &text);
    bool resolveInstance(const QString &instanceId, QString *root, QString *error) const;
    bool resolveExisting(const QString &root, const QString &relative, QString *absolute, QString *error) const;
    bool resolveTarget(const QString &root, const QString &relative, QString *absolute, QString *error) const;
    bool resolveFolder(const QString &instanceId, const QString &folder, bool create, QString *root,
                       QString *absolute, QString *error) const;

    QString m_instancesFile;
    QString m_instancesRoot;
    QString m_error;
};
