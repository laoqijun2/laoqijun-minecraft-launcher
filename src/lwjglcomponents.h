#pragma once

#include <QJsonObject>
#include <QString>
#include <QStringList>

// 实例的 LWJGL 组件替换（只改传入的版本描述，不写磁盘、不修改共享版本）。
//
// LWJGL 子集：依赖库里 group 为 org.lwjgl（LWJGL 3）或 org.lwjgl.lwjgl（LWJGL 2）
// 的条目，包括 Java 基础 JAR、原生库条目（natives-* 分类器或旧式 natives 映射）
// 与平台/架构变体；其他依赖条目与它们的相对顺序保持不变。
//
// 候选只从本机已安装的版本描述（<gameRoot>/versions/<目录>/<目录>.json，用
// mcmeta::resolveVersion 合并 inheritsFrom）中提取，不联网、不执行外部命令。
// 一个候选版本可用，当且仅当：
//  1. 与目标当前原生 LWJGL 同代：主版本与次版本相同、且构建后缀相同。例如
//     3.3.1 与 3.3.3 同代（3.3）；3.3.x 与 3.4.x、3.2.x 与 3.3.x、2.9.x 与 3.3.x、
//     2.9.4-nightly-20150209 与 2.9.4+legacyfabric.18 都不同代，不提供；
//  2. 覆盖目标原 LWJGL 组件集合：原集合的每个族（group:artifact）在候选版本里都有
//     同版本条目。候选里多出的 LWJGL 族（例如较新版本描述里的 lwjgl-freetype）
//     不会加入，组件集合保持原样；
//  3. 按当前平台与宿主架构（mcmeta::platformName() / mcmeta::nativeArchitecture()，
//     与 RuntimeEnvironment::detected() 相同）选择依赖库后，原集合的每个基础 JAR /
//     原生库角色都有对应条目，原生库族齐全（已核实的原生兼容库按 gameruntime 的
//     规则参与选择），候选自身没有规则/路径问题；
//  4. 所选到的每个文件（包括原生兼容库）在 <gameRoot>/libraries 下存在、可读；声明了
//     size 时大小一致，声明了 sha1 时摘要一致；声明了无效摘要视为不可用。
// 仅验证当前平台架构实际会选中的文件；其他平台的文件不要求在本机存在。
// 兼容性判断到此为止：它证明的是「本机文件齐全、元数据同代且组件集合完整」，
// 不保证游戏或其模组一定运行正常；无法确认时按不可用处理。
//
// 扫描结果与已核对文件的摘要按路径/大小/修改时间缓存，版本描述或文件变化后自动
// 重新读取，避免界面反复刷新时重复解析与哈希。缓存不是线程安全的：请在界面线程
// 调用（与控制器一致）。
namespace components {

// 版本描述当前生效的 LWJGL 版本：取 org.lwjgl:lwjgl 或 org.lwjgl.lwjgl:lwjgl
// 的条目版本；没有这两个族时取出现最多的版本；没有任何 LWJGL 条目时返回空字符串。
QString lwjglVersion(const QJsonObject &version);

// 本机已安装、可以换成且通过上述校验的兼容 LWJGL 版本，按版本号从旧到新排序。
// 不包含当前生效的版本（version 已有 LWJGL 覆盖时取 lwjglVersion(version)，否则取
// 原生默认版本），因此每一项都是一次真实变更，可直接作为 applyLwjgl 的 requested；
// 原生默认版本与当前生效版本不同时会包含在结果里，用于从兼容版本切回原生。集成方
// 传原生版本描述时，原生版本不在候选里，切回原生用 requested 空（跟随版本默认）。
// 没有可用候选（或 version 没有 LWJGL 组件、无法确定原生版本）时返回空列表。
//
// version 是实例解析后的版本描述（或 inheritsFrom 指向共享版本的实例层）。原生
// 默认与组件集合按 gameRoot/versions 中对应 id / inheritsFrom 的版本描述链重新
// 解析；找不到对应描述时退回按传入对象自身的 LWJGL 子集判断。
QStringList lwjglChoices(const QString &gameRoot, const QJsonObject &version);

// 把 *version 的 LWJGL 子集换成 requested，其余依赖条目与它们的相对顺序不变：
// 新子集放在原第一个 LWJGL 条目的位置，原来的所有 LWJGL 条目被移除并替换。
//   - requested 为空：恢复原生默认 LWJGL 子集（从 gameRoot 的版本描述链重新解析；
//     仅修改 *version，不写共享版本文件）。若 version 带 inheritsFrom 却解析不到
//     继承版本，返回 false 且不修改 *version；找不到磁盘上的原始描述时，当前
//     子集即视为原生默认（无改动，返回 true）。
//   - requested 非空：requested 必须通过和 lwjglChoices 相同的校验；否则不修改
//     *version，返回 false 并在 error 说明原因（不同代、缺组件、缺文件、大小/摘要
//     不符等）。
// 成功时 *version 已更新，返回 true，*error 清空。只改传入对象；写回哪个文件由
// 调用方负责。请求跨代版本、缺失版本或任何无法验证的候选都会被拒绝并保留现状。
bool applyLwjgl(QJsonObject *version, const QString &gameRoot, const QString &requested,
                QString *error);

} // namespace components
