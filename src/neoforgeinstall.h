#pragma once

#include "forgeinstall.h"

#include <QByteArray>
#include <QString>
#include <QStringList>

// NeoForge 安装器的专属准备步骤；暂存、产物核对、发布与失败标记沿用 Forge 安装器的
// 同一套实现（src/forgeinstall.cpp），这里只补 NeoForge 需要的两件事：
//
// 1. 官方安装器自己会去 maven.neoforged.net 下载声明库，无法遵守启动器选定的下载源，
//    在官方 Maven 不可达时也必然失败。因此安装前先读取安装器内的 install_profile.json
//    与 version.json，核对它们确实属于所选游戏版本与构建，再按启动器选定的来源
//    （官方源/BMCLAPI）预置并校验全部声明库，最后以 `--offline` 运行安装器。
// 2. 官方 .sha1 不可得（BMCLAPI 未同步 NeoForge 校验值）时，用官方 .asc 分离签名和
//    内置的 NeoForged 公钥核对安装器本身；校验通过后才运行安装器。
//
// 这两步都只处理官方 Maven 声明的数据；失败时不运行安装器，也不改动原版与已有实例。

// 读取安装器内的官方配置并预置声明库到 staging/libraries；成功后 extraArguments 带上
// `--offline`。安装器不是有效 zip、配置与所选版本不配对、声明库缺失/校验不符时失败。
bool prepareNeoForgeOfflineInstall(const QString &installerPath, const QString &staging,
                                   const ForgeBuild &build, const ForgeInstallSetup &setup,
                                   ForgeInstallResult *result, QStringList *extraArguments,
                                   QString *error = nullptr);

// 用官方 .asc 与 NeoForged 公钥核对安装器。setup.verifyInstallerSignature 为空时调用
// 系统 gpg（需要 GnuPG）；自动化测试可注入验证器。通过后把安装器的 SHA1 写回 result。
bool verifyNeoForgeInstallerSignature(const QString &installerPath, const ForgeBuild &build,
                                      const ForgeInstallSetup &setup,
                                      ForgeInstallResult *result, QString *error = nullptr);

// 默认的 PGP 分离签名验证：在隔离的临时 GnuPG 主目录导入内置公钥并执行 `gpg --verify`，
// 只接受由内置 NeoForged 指纹签出的有效签名。系统没有 gpg 时失败并说明原因。
bool verifyNeoForgedSignature(const QString &installerPath, const QString &signatureArmored,
                              const QString &publicKeyArmored, QString *error = nullptr);

// 检查 NeoForge 版本目录是否真的可用（与 Forge 的判据相同，标记目录区分家族）。
bool neoforgeProfileReady(const QString &gameRoot, const QString &profileId, QStringList *issues,
                          QString *error = nullptr);
