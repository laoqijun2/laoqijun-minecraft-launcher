#pragma once

#include "catalog.h"
#include "download.h"
#include "instances.h"

#include <QDialog>
#include <QList>
#include <QString>
#include <QStringList>
#include <functional>

class QComboBox;
class QLabel;
class QLineEdit;
class QPushButton;
class QTreeWidget;

// 本地导入的来源：单个版本文件夹、已有 Minecraft 游戏目录，或清单外实验版的压缩包。
enum class ImportKind { VersionFolder, GameDirectory, ZipArchive };

// 预览里一项可识别的内容。只读项按 ADR 0001 复用原件，可写项才会复制进实例。
enum class ImportItemKind {
    VersionJson,   // 版本描述
    VersionJar,    // 客户端 JAR
    Library,       // 依赖库
    AssetIndex,    // 资源索引
    AssetObject,   // 资源文件
    LogConfig,     // 日志配置
    Save,          // 存档
    Mod,           // 模组
    Config,        // 配置
};

struct ImportItem {
    QString relativePath;  // 只读项相对游戏根目录；可写项相对实例目录
    QString sourcePath;    // 来源机器上的绝对路径
    ImportItemKind kind = ImportItemKind::VersionJson;
    qint64 size = 0;
    bool writable = false;  // 可写内容才复制；只读内容只记录路径、复用原件

    bool operator==(const ImportItem &other) const
    {
        return relativePath == other.relativePath && sourcePath == other.sourcePath
            && kind == other.kind && size == other.size && writable == other.writable;
    }
};

// 导入实验版压缩包时可以按版本描述声明的地址准备缺失文件。
// 复用安装模块的下载清单与下载引擎，不另写一套下载器：
// 压缩包里的版本描述就是「已给定的版本」，其余文件仍按描述声明的来源核对与获取。
struct ImportSetup {
    CatalogFetch fetch;      // 元数据取数（资源索引等）；版本描述直接来自压缩包
    DownloadFetch download;  // 文件下载；为空时只复用已有文件，缺项列为待补内容
    DownloadSource source = DownloadSource::Official;

    bool canPrepare() const { return static_cast<bool>(download); }
};

// 预览选项：来源里选定的版本、复用已有游戏文件时的游戏根目录（只读），以及准备缺失文件的方式。
// reuseRoot 为空时，若已选中某个游戏实例，则用它的游戏根目录复用已有文件。
struct ImportPreviewOptions {
    QString versionDirectory;  // 版本文件夹或游戏目录来源里选定的版本
    QString reuseRoot;         // 复用已有内容时读取的游戏根目录；从不写入
    ImportSetup setup;         // 有下载实现时按声明的地址准备缺失文件
    // reuseRoot 为空时是否用当前实例共享的游戏根目录复用已有文件；自动化测试可以关掉。
    bool useSelectedInstance = true;
};

// 一次预览的结果：来源、可选择的版本、可识别内容和会阻止启动的待处理项。
struct ImportPreview {
    ImportKind kind = ImportKind::VersionFolder;
    QString source;            // 绝对路径
    QString gameRoot;          // 来源游戏根目录；无法确定时为空
    QString versionDirectory;  // 本次预览的版本目录
    QString version;           // 版本描述里的版本标识
    QStringList versions;      // 来源中可选的版本目录
    QList<ImportItem> items;
    QStringList problems;      // 待处理项：缺少的文件或运行环境
    // 压缩包来源：导入后由启动器管理的游戏根目录、复用的游戏根目录，以及包内声明的父版本。
    QString archivePath;       // 已校验的压缩包路径（原件的唯一写入对象是它所在的目录之外的托管目录）
    QString managedRoot;       // 导入后启动器管理的游戏根目录
    QString reuseRoot;         // 实际复用的游戏根目录；为空表示没有可复用的文件
    QString inheritedFrom;     // 压缩包声明的父版本；为空表示独立描述
    QStringList pending;       // 待补内容：包内与复用来源都没有的声明内容，导入后仍可补齐
    // 按版本描述声明的地址准备缺失文件时，安装清单给出的规模（复用安装模块的下载清单）。
    ImportSetup setup;         // 这次预览可用的准备方式
    bool canPrepare = false;   // 导入时会按声明地址准备缺失文件
    int downloadFiles = 0;     // 需要准备的文件数
    qint64 downloadBytes = 0;  // 需要准备的文件大小合计
    int reusableFiles = 0;     // 已存在、可直接复用的文件数

    bool valid() const { return !source.isEmpty() && !versionDirectory.isEmpty(); }
};

QString importItemKindName(ImportItemKind kind);
QString importSizeText(qint64 bytes);

// 本地导入的应用接口：界面与自动化测试共用同一套导入逻辑。
//
// 只读内容（版本目录、assets、libraries）按 ADR 0001 复用原件：记录路径、从不复制、
// 也从不写入来源。只有玩家选定的可写内容（存档、模组、配置）复制进新实例自己的目录。
// 复制先写入实例根目录下的临时目录，全部成功后才用 InstanceStore 建立实例并把临时内容
// 改名进实例目录；取消或失败时清理临时产物，不产生半成品实例，来源与已有实例保持原样。
//
// 清单外实验版的压缩包（例如只提供版本描述的官方实验版包）走同一条预览/导入路径：
// 把包内描述放进启动器管理的游戏根目录，按描述声明的有效来源（包内、复用的游戏目录）
// 准备客户端、依赖库、资源索引与日志配置，没有的内容列为待补内容；压缩包本身从不改动。
class ImportApp {
public:
    // 复制进度：copying 为已复制的文件数。返回 false 表示取消。
    using Progress = std::function<bool(int copying, int total)>;

    struct Result {
        bool ok = false;
        bool canceled = false;
        GameInstance instance;
        QString error;
        QStringList copied;
    };

    explicit ImportApp(InstanceStore *store);

    // 预览：source 可以是版本文件夹、版本描述文件、游戏根目录、versions 目录或实验版 ZIP。
    // 默认预览第一个可识别版本；options.versionDirectory 非空时预览来源中的这个版本。
    // 来源不可读、压缩包损坏或内容越出目标范围时返回 false，并在 error 里说明原因；
    // 已识别但缺少必要信息时返回 true，把要处理的原因放进 problems。
    bool preview(const QString &source, ImportPreview *result,
                 QString *error = nullptr) const;
    bool preview(const QString &source, const QString &versionDirectory,
                 ImportPreview *result, QString *error = nullptr) const;
    bool preview(const QString &source, const ImportPreviewOptions &options,
                 ImportPreview *result, QString *error = nullptr) const;

    // 导入：只复制 selected 中列出的可写项。存在待处理项、来源已变化或 Java 不可用时
    // 拒绝导入并说明原因；取消或失败时不创建实例，也不改动来源与已有实例。
    // 压缩包来源没有可写项：把描述与包内文件放进托管游戏根目录并复用已有文件；
    // 待补内容不阻止建立实例，但补齐前启动会说明缺件。
    Result importSelected(const ImportPreview &preview, const QStringList &selected,
                          const QString &name, const QString &javaExecutable,
                          const Progress &progress = {}) const;

    // 复制用的临时目录（实例根目录下），成功后改名进实例，取消或失败后不留痕迹。
    QString stagingDirectory() const;

    // 压缩包的托管游戏根目录：<实例根目录>/.games/<版本标识>。
    QString managedRootFor(const QString &versionId) const;

private:
    bool previewArchive(const QString &archive, const ImportPreviewOptions &options,
                        ImportPreview *result, QString *error) const;
    Result importArchive(const ImportPreview &preview, const QString &name,
                         const QString &javaExecutable, const Progress &progress) const;
    InstanceStore *store;
};

// 导入窗口：真实控件，供首页和自动化测试共用；成功时以 Accepted 关闭并交出实例。
class ImportDialog : public QDialog {
    Q_OBJECT

public:
    ImportDialog(InstanceStore *store, const QString &javaExecutable,
                 const ImportSetup &setup = {}, QWidget *parent = nullptr);

    // 预览一个来源，返回是否识别成功。
    bool setSource(const QString &source);
    QString source() const;
    ImportPreview preview() const { return current; }
    QString targetName() const;
    bool wasImported() const { return imported; }
    GameInstance importedInstance() const { return created; }
    // 玩家勾选、会复制进实例的可写项（相对实例目录）。
    QStringList selectedItems() const;

    // 导入进行中只记录取消意图，导入返回后再关闭窗口，避免在复制途中销毁控件。
    void reject() override;

private:
    void refreshPreview();
    void chooseVersion(int index);
    void browse();
    void browseArchive();
    void startImport();
    void cancelImport();
    void buildItems();
    void showProblems();
    void setStatus(const QString &text, bool bad);

    ImportApp app;
    QString javaExecutable;
    ImportSetup setup;  // 按声明地址准备缺失文件时用的取数与下载接缝
    ImportPreview current;
    GameInstance created;
    bool imported = false;
    bool importing = false;
    bool cancelRequested = false;
    bool canceled = false;

    QLineEdit *sourceField;
    QPushButton *browseButton;
    QPushButton *browseZipButton;
    QPushButton *previewButton;
    QComboBox *versionBox;
    QTreeWidget *items;
    QLineEdit *nameField;
    QLabel *summary;
    QLabel *problems;
    QLabel *status;
    QPushButton *startButton;
    QPushButton *cancelButton;
};
