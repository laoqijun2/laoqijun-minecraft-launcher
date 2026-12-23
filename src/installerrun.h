#pragma once

#include <QByteArray>
#include <QString>
#include <QStringList>
#include <functional>

// 安装器类加载器（Forge/NeoForge）的运行接缝：真实实现用 QProcess 运行
// `java -jar <installer> --installClient <staging> [额外参数]`；自动化测试注入自己的
// 实现，复现成功、安装器报错、被杀中断和必要产物缺失，不启动外部进程。
struct ForgeInstallerRun {
    QStringList arguments;   // 交给安装器的参数（不含 java 与 -jar）
    QString workingDirectory;
    QByteArray output;       // 安装器输出（由调用方限制长度）
    int exitCode = -1;
    bool started = true;
    QString error;           // 进程根本没有起来时说明原因
};
using ForgeInstallerRunner = std::function<ForgeInstallerRun(
    const QString &javaExecutable, const QString &installerJar, const QString &stagingDirectory,
    const QStringList &extraArguments, const std::function<void(const QString &)> &phase)>;

// 官方安装器分离签名的验证接缝（NeoForge 在官方 SHA1 不可得时使用）：
// 真实实现用 GnuPG 与内置公钥核对；自动化测试注入自己的实现。
using InstallerSignatureVerifier = std::function<bool(
    const QString &installerPath, const QString &signatureArmored,
    const QString &publicKeyArmored, QString *error)>;
