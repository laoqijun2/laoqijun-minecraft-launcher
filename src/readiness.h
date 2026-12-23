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

QFuture<Readiness> checkLocalGame(QString gamePath, QString javaPath);

// 用注入的平台能力与兼容库做同样的检查：自动化测试用它覆盖原生、兼容库、
// 仅可转译和无可行组合四条路径，不需要真实 ARM64 设备。
QFuture<Readiness> checkLocalGame(QString gamePath, QString javaPath,
                                  const RuntimeEnvironment &environment);
