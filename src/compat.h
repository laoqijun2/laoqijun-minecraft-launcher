#pragma once

#include <QJsonObject>
#include <QString>
#include <QStringList>
#include <QVector>

// 工单 31：同一批官方版本的六平台安装/启动方案只读检查与兼容结果记录。
//
// 检查器只读取离线缓存里的官方元数据（冻结版本清单、936 个版本描述、按 SHA1
// 去重的资源索引、Java 运行时清单）和证据台账，不下载、不安装、不写游戏目录。
// 对每个“官方版本 × 六目标平台”组合逐项核对：
//   - 版本描述/SHA1/标识；
//   - 依赖库与原生库（平台/架构规则、旧式 natives/classifiers、已核实兼容库）；
//   - 资源索引（SHA1/大小/对象表/旧版布局）；
//   - Java 选择（版本声明、2013 年无声明兜底、游戏运行架构、官方运行时覆盖）；
//   - 旧版 minecraftArguments 或现代条件参数（按目标平台求值规则）。
// 单项失败记录上下文并继续其余组合。结果状态区分：
//   verified             证据台账里有该精确组合的实机进入可交互界面记录；
//   pending-verification 能生成方案（或需在目标设备确认系统转译能力）但尚未实测；
//   known-limitation     有明确限制/可复现问题与可行替代说明；
//   input-missing        当前批次缺少或无法校验所需输入，无法完成该项检查。
//
// 六目标组合固定顺序为 Windows AMD64、Windows ARM64、Linux AMD64、Linux ARM64、
// macOS AMD64、macOS ARM64；目标标识形如 "linux-amd64"。

struct CompatTarget {
    QString id;               // windows-amd64 / linux-arm64 / macos-amd64 ...
    QString platform;         // windows / linux / macos（人读与记录）
    QString metadataPlatform; // windows / linux / osx（版本描述 rules 使用）
    QString architecture;     // amd64 / arm64
    QString hostArchitecture; // x86_64 / arm64
    QString displayName;
};

// 六个目标平台组合（固定顺序）。
QVector<CompatTarget> compatTargets();
// 按平台与架构生成目标标识，例如 ("linux","amd64") -> "linux-amd64"；
// 不在六个组合内时返回空字符串。
QString compatTargetId(const QString &platform, const QString &architecture);

// 证据台账中的一条记录。精确组合由 kind、游戏版本、组件（如有）、目标平台与架构、
// 游戏运行架构、运行方式（原生/兼容库/转译）以及 Java 主版本与组件共同确定。
// 同一游戏版本的不同平台、不同 Java 或不同运行方式分别保存，互不覆盖。
struct CompatEvidence {
    QString sourceMode;    // official / official+bmclapi / bmclapi / local-package ...
    QString javaVersion;   // 实机使用的 Java 版本，例如 17.0.21.1、1.8.0_202
    QString javaComponent; // 实机使用的运行时组件（空时按记录的 Java 组件）
    QString build;         // 实际核实的组件/游戏构建，例如 Fabric Loader 0.20.1
    QString date;          // YYYY-MM-DD
    QString report;        // 工单 Comments / 证据报告出处
    QString artifacts;     // 复现证据（截图、日志等；忽略目录产物注明未提交）
    QString observation;   // 目标环境实际观察到的可交互界面与组件证据
    QString limitation;    // known-limitation 的限制或可复现问题
    QString alternative;   // known-limitation 的可行替代说明
    bool interactive = false; // 是否在目标环境进入可交互界面
};

struct CompatEvidenceRecord {
    QString kind = QStringLiteral("vanilla"); // vanilla / component / catalog-external
    QString version;            // 游戏版本标识（保留原始大小写、空格与标点）
    QString componentFamily;    // 例如 fabric-loader（component 时必填）
    QString componentName;      // 例如 Fabric Loader
    QString componentVersion;   // 例如 0.20.1；OptiFine 为 HD_U_I6
    QString target;             // 六目标标识
    QString platform;           // windows / linux / macos
    QString architecture;       // amd64 / arm64
    QString gameArchitecture;   // x86_64 / arm64（游戏进程实际架构）
    QString runtimeMode = QStringLiteral("native"); // native / compatible-native / translated
    int javaMajor = 0;
    QString javaComponent;
    QString status;             // verified / known-limitation / pending-verification
    QString updatedAt;
    QString note;
    CompatEvidence evidence;

    // 精确组合键（不含 updatedAt）。台账中必须唯一。
    QString key() const;
    // 台账/报告使用的 JSON 对象。
    QJsonObject toJson() const;
    // 严格解析与校验；失败时写 error 并返回 false。
    static bool fromJson(const QJsonObject &object, CompatEvidenceRecord *record,
                         QString *error);
};

// 只计算组合键；记录字段不一致时给出空键。
QString compatEvidenceKey(const CompatEvidenceRecord &record);

struct CompatCheckOptions {
    // 官方版本描述缓存目录：包含 version_manifest_v2.json 与 versions/<sha1>.json。
    QString catalogCacheDirectory;
    // 可选：catalog-index.json / catalog-snapshot.json；为空时若缓存父目录有同名
    // 文件则自动读取，用于校验冻结清单校验值和保留清单获取时间。
    QString catalogIndexPath;
    QString catalogSnapshotPath;
    // 可选：task-47 附加缓存目录（url-to-local.json、asset-index-map.json、
    // java-runtimes-summary.json、asset-indexes/、java/all.json）。
    QString auxDirectory;
    // url-to-local.json / asset-index-map.json 中工作区相对路径的解析根；为空时使用
    // 当前目录，并尝试从 auxDirectory 路径推导工作区根。
    QString workspaceRoot;
    // 可选：证据台账 JSON；为指定路径但文件缺失/损坏时检查失败（不静默丢弃证据）。
    QString evidencePath;
    // 可选：固定报告生成时间（ISO 8601），便于可复现运行；为空时用当前 UTC 时间。
    QString now;
    // 有界读取上限；超过上限按该项输入缺失记录，不无界读取。
    int maxVersions = 10000;
    qint64 maxManifestBytes = 8 * 1024 * 1024;
    qint64 maxMetadataBytes = 4 * 1024 * 1024;
    qint64 maxAssetIndexBytes = 8 * 1024 * 1024;
    qint64 maxJavaCatalogBytes = 4 * 1024 * 1024;
    qint64 maxAuxMappingBytes = 8 * 1024 * 1024;
    qint64 maxEvidenceBytes = 4 * 1024 * 1024;
};

struct CompatCheckResult {
    bool ok = false;
    QString error;       // 清单/台账等整体输入无法使用时说明原因
    QJsonObject report;  // 完整报告（records 为 5616 条组合）
    QString summary;     // 简明准确的中文摘要，可直接转述
};

// 运行一次只读检查（不写任何文件）。同一批输入与 now 得到相同报告。
CompatCheckResult runCompatCheck(const CompatCheckOptions &options);

struct CompatRecordOptions {
    bool replace = false; // 同一精确组合已有不同记录时，是否显式覆盖
    QString now;          // 记录/覆盖时的 updatedAt；为空时用当前 UTC 时间
};

struct CompatRecordResult {
    bool ok = false;
    QString error;
    QString key;
    bool changed = false;   // false 表示与已有记录相同或拒绝覆盖，未改写台账
    bool replaced = false;  // true 表示覆盖了同一组合的旧记录
    int recordCount = 0;    // 写入后台账记录总数
    QJsonObject record;     // 写入后的记录（含 updatedAt）
};

// 把一个精确组合的实机结果记录/回填到台账。
// - 台账不存在时创建；已有台账先严格校验，损坏时拒绝写入（不会覆盖原文件）。
// - 新组合追加；同一组合相同内容不改写；不同内容默认拒绝，replace=true 才覆盖。
// - 只改动目标组合；其他记录保持原值，写入使用原子替换。
CompatRecordResult recordCompatResult(const QString &ledgerPath, const QJsonObject &record,
                                      const CompatRecordOptions &options = {});

// 任务要求的分批实测代表样例与组件组合（供报告与文档复用）。
QStringList compatComponentFamilies();
