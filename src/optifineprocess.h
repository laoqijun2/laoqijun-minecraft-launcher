#pragma once

#include <QByteArray>
#include <QHash>
#include <QString>
#include <QStringList>
#include <functional>

// 运行官方安装器的接缝。默认实现用 QProcess 以无界面方式运行官方安装包里的
// optifine.Installer；测试注入自己的实现，复现安装器成功、失败、缺产物与中断。
// 单独放在这个头文件里，安装请求（install.h）也能持有这个接缝，而不与
// optifineinstall.h 形成循环包含。
struct OptiFineInstallerInvocation {
    QString javaExecutable;
    QString packagePath;       // 暂存后的原始官方安装包
    QString stagingRoot;       // 任务管理的隔离目录
    QString userHome;          // 隔离的 user.home
    QString minecraftDirectory; // 安装器实际写入的隔离 .minecraft
    QStringList arguments;     // 完整 JVM 参数（不含可执行文件）
    QHash<QString, QString> environment; // 追加/覆盖的进程环境变量
};

struct OptiFineInstallerRun {
    QByteArray output;
    int exitCode = -1;
    bool started = true;
    QString error;
};

using OptiFineInstallerRunner = std::function<OptiFineInstallerRun(
    const OptiFineInstallerInvocation &invocation,
    const std::function<void(const QString &)> &phase)>;
