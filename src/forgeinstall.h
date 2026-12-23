#pragma once

#include "download.h"
#include "forgemeta.h"
#include "installerrun.h"

#include <QByteArray>
#include <QString>
#include <QStringList>
#include <functional>

// 默认实现：用 QProcess 运行官方安装器，参数逐个传递，不拼命令行。
ForgeInstallerRunner forgeProcessRunner();

// 一次安装器类加载器（Forge/NeoForge）安装所需的输入。安装只写入 gameRoot
// （暂存目录在 gameRoot 内），不碰其他游戏实例；安装器 jar 缓存在 cacheDirectory，
// 校验通过后重试直接复用。
struct ForgeInstallSetup {
    QString gameRoot;
    QString stagingRoot;   // 留空时使用 <gameRoot>/.launcher/<family>-staging/<mavenVersion>
    QString javaExecutable;
    int javaMajor = 0;     // 已知的 Java 主版本；0 时从 javaExecutable 读取
    DownloadFetch download;
    // 工单 09/10：官方安装器与 NeoForge 预置库的下载遵守来源策略；锁定来源缺项时
    // 暂停，可重试、提供经 SHA1 校验的本地补件，或仅为该文件临时改用另一来源。
    DownloadSourcePolicy source;
    DownloadOptions downloadOptions;
    QString cacheDirectory;  // 留空时使用 <gameRoot>/.launcher/cache
    ForgeInstallerRunner runInstaller;  // 留空时使用 forgeProcessRunner()
    // 官方 SHA1 不可用时的退路：用 NeoForged 官方 PGP 签名核对安装器。
    // 空表示使用内置的 gpg 实现；测试注入自己的验证器。
    InstallerSignatureVerifier verifyInstallerSignature;
    // 安装阶段的进度文字（下载安装器、运行安装器、发布产物）；可为空。
    std::function<void(const QString &)> progress;

    bool canInstall() const
    {
        return !gameRoot.isEmpty() && static_cast<bool>(download);
    }
};

struct ForgeInstallResult {
    bool ok = false;
    QString error;
    QString profileId;
    QString versionDirectory;
    QString stagingDirectory;
    QString installerPath;
    QString installerSha1;
    QStringList notes;
    QStringList issues;
    QByteArray installerOutput;
    int installerExitCode = -1;
    // NeoForge：启动安装器前由启动器按安装器声明预置的库（Forge 由安装器自行下载）。
    int seededLibraries = 0;
    int downloaded = 0;
    int reused = 0;
    // 安装器下载（以及 NeoForge 预置依赖库）的逐文件结果与恢复状态，供安装结果
    // 汇总实际来源、暂停项与本地补件。
    QVector<DownloadFileOutcome> fileOutcomes;
    int paused = 0;
    int local = 0;
    int recovered = 0;
    int switched = 0;
    int downloadedOfficial = 0;
    int downloadedBmclapi = 0;
    qint64 bytes = 0;
    qint64 downloadedBytes = 0;
    QString sourceSummary;
};

// 安装一个 Forge 或 NeoForge 构建（按 build.kind 区分）：
// 1. 核对游戏版本配对、原版文件与 Java 要求，不满足就在写入前拒绝；
// 2. 在隔离的暂存目录准备原版版本描述、客户端 jar 与官方安装器要求的启动器标记；
// 3. 下载并校验官方安装器（SHA1；NeoForge 在官方 SHA1 不可得时用官方 PGP 签名核对），
//    NeoForge 还先按安装器内的 install_profile/version.json 预置全部声明库，
//    再运行 `--installClient <暂存目录> [--offline]`；
// 4. 核对安装器写出的版本描述与依赖库，全部齐备后才发布到 gameRoot；
// 5. 发布中途中断时留下标记，未完成的安装不会被当成成功。
bool installForgeBuild(const ForgeBuild &build, const ForgeInstallSetup &setup,
                       ForgeInstallResult *result, QString *error = nullptr);

// 检查一个安装器版本目录是否真的可用：版本描述、继承的原版、主类与全部依赖库都要齐备，
// 且没有未完成的发布标记。用于启动前的准备检查，也是“未完成安装不能冒充成功”的判据。
bool forgeProfileReady(const QString &gameRoot, const QString &profileId, QStringList *issues,
                       QString *error = nullptr, LoaderKind kind = LoaderKind::Forge);

QString defaultForgeStagingRoot(const QString &gameRoot, const QString &mavenVersion,
                                LoaderKind kind = LoaderKind::Forge);
