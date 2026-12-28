#pragma once

#include "gameruntime.h"

#include <QFuture>
#include <QStringList>

struct Readiness {
    QString version;
    // 加载器层：空的 loaderName 表示原版；有值时 version 仍是它继承的原版游戏版本。
    QString loaderName;
    QString loaderVersion;
    QString loaderProfile;
    QString baseVersionDirectory;
    bool layered = false;
    QString javaVersion;
    QString javaArchitecture;  // 运行时 release 声明的架构；空表示未声明
    QString javaExecutable;
    QString versionDirectory;
    QString gameRoot;
    QStringList versionChoices;
    QStringList notes;
    QStringList issues;
    // 游戏运行架构（游戏进程实际使用的架构）与选择依据。
    QString gameArchitecture;
    bool translated = false;
    QString runtimeChoice;  // 原生 / 兼容库 / 转译 / 不可用

    bool ready() const { return !version.isEmpty() && issues.isEmpty(); }
};

// 检查开关（来自全局设置与实例覆盖的有效值）：
//  - verifyGame 为 true 时核对游戏文件的大小与内容校验值（声明了校验信息才校验）；
//    false 时只保留最低启动条件：路径安全、元数据完整、文件存在且可读。
//  - verifyJava 为 true 时核对 Java 版本是否满足游戏要求；false 时跳过版本兼容性，
//    但仍保留可执行文件有效性与运行架构核对（路径与进程安全）。
struct ReadinessOptions {
    bool verifyGame = true;
    bool verifyJava = true;
};

QFuture<Readiness> checkLocalGame(QString gamePath, QString javaPath);
QFuture<Readiness> checkLocalGame(QString gamePath, QString javaPath,
                                  const ReadinessOptions &options);

// 用注入的平台能力与兼容库做同样的检查：自动化测试用它覆盖原生、兼容库、
// 仅可转译和无可行组合四条路径，不需要真实 ARM64 设备。
QFuture<Readiness> checkLocalGame(QString gamePath, QString javaPath,
                                  const RuntimeEnvironment &environment);
QFuture<Readiness> checkLocalGame(QString gamePath, QString javaPath,
                                  const RuntimeEnvironment &environment,
                                  const ReadinessOptions &options);
