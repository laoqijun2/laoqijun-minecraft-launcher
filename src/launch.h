#pragma once

#include "componentstate.h"
#include "gameruntime.h"

#include <QObject>
#include <QProcess>
#include <QProcessEnvironment>
#include <QStringList>
#include <atomic>
#include <functional>
#include <memory>

enum class LaunchPhase { Preparing, Starting, Running, Failed, Exited };

// 启动失败的稳定类别：供界面把恢复建议与随语言变化的文案、日志内容解耦。
// None 表示不是 GameLauncher 自身判定的失败（如外部准备错误），界面沿用原因文本兜底匹配。
enum class LaunchFailureKind { None, ExitedEarly, Crashed, JavaStartFailed };

struct LaunchRequest {
    QString versionDirectory;
    QString javaExecutable;
    QString username;
    QString instanceDirectory;
    // 额外游戏参数（例如 --width/--height）；为空时完全按版本描述启动。
    QStringList extraArguments;
    // 在线身份（微软账号）的启动凭据。uuid 为空时按玩家名推导离线 UUID；
    // accessToken 为空时使用离线占位值 "0"；userType 为空时为 legacy。
    // 这些字段只用于拼装启动参数，不写入日志或界面。
    QString uuid;
    QString accessToken;
    QString userType;
    QString xuid;
    QString clientId;
    // 实例的版本组件方案：客户端补丁/替换合并、LWJGL 版本与受管 OptiFine 组合模组
    // 按它应用到真实启动；方案只影响本实例，共享的原版客户端 JAR 只读。
    // 旧调用不带方案（默认空）时保持原来的启动行为。
    components::Plan components;
};

QString offlineUuid(const QString &username);

// 脱敏：把访问令牌、刷新令牌和登录凭据替换为可识别占位「[已隐藏]」。
// 界面显示、日志文件与复制出的诊断内容都使用同一规则，因此原值不会留在这三处。
QString redactSecrets(const QString &text);

// 取消令牌：界面线程与启动准备任务共享的原子标志。窗口关闭、改选实例/版本/身份时
// 置位；准备任务在步骤之间检查它，清理暂存目录后放弃启动，不再触碰界面或进程。
class LaunchCancellation {
public:
    void cancel() noexcept { cancelled.store(true, std::memory_order_relaxed); }
    bool isCancelled() const noexcept { return cancelled.load(std::memory_order_relaxed); }

private:
    std::atomic_bool cancelled{false};
};
using LaunchCancelToken = std::shared_ptr<LaunchCancellation>;

// 一次启动准备的结果：只含值数据，可由工作线程生成后交回拥有 QProcess 的线程。
// 失败时 error 给出可直接展示的原因；取消（或失败）时不启动任何进程。
struct LaunchPreparation {
    bool ready = false;
    bool cancelled = false;
    QString error;
    QString javaExecutable;
    QStringList arguments;
    QString workingDirectory;
    QString commandLine;
    QString logFilePath;
    QStringList startMarkers;
    // 启动进程的环境快照（旧版隔离 home 需要改写 APPDATA/HOME）；在准备线程生成值，
    // 由拥有 QProcess 的线程应用。
    QProcessEnvironment processEnvironment;
    QString gameArchitecture;
    QString runtimeChoice;
    bool translated = false;
};

// 启动准备接缝：解析版本描述与继承层、核对运行架构/Java/缺失文件、原生库原子解压、
// 旧版资源准备并拼装命令行。只读取值快照与磁盘，不访问界面对象或 QProcess，
// 因此可以在后台线程运行；失败时保留实例原有原生库与存档。
using LaunchPrepare =
    std::function<LaunchPreparation(const LaunchRequest &, const LaunchCancelToken &)>;

// 默认的启动准备实现。成功时 ready=true；失败时 error 说明原因并保留实例原有原生库
// 与存档；取消时先清理暂存目录，再返回 cancelled=true。
LaunchPreparation prepareLaunch(const LaunchRequest &request,
                                const RuntimeEnvironment &environment,
                                const LaunchCancelToken &cancel = {});

class GameLauncher : public QObject {
    Q_OBJECT

public:
    explicit GameLauncher(QObject *parent = nullptr);
    ~GameLauncher() override;

    bool running() const;
    qint64 processId() const;
    QString commandLine() const { return command; }
    QString logPath() const { return logFilePath; }

    // 最近一次由 GameLauncher 自身判定的失败类别：在失败时供界面映射恢复建议，
    // 不依赖随界面语言变化的文案，也不受日志内容影响；外部准备错误保持 None。
    LaunchFailureKind failureKind() const { return lastFailureKind; }

    // 最近一次输出，已脱敏；用于在界面显示启动失败时的日志片段。
    QString logExcerpt() const;

    // 平台能力与兼容库接缝：默认探测本机；自动化测试注入 ARM64 等模拟能力，
    // 不需要真实设备就能核对四条运行架构路径。
    void setRuntimeEnvironment(const RuntimeEnvironment &environment);

    // 最近一次启动决定的游戏运行架构（原生 / 兼容库 / 转译），供界面与诊断展示。
    QString gameArchitecture() const { return plannedArchitecture; }
    QString runtimeChoice() const { return runtimeChoiceName; }
    bool translated() const { return translatedLaunch; }

    // 同步启动：在调用线程完成准备并创建进程，等待进程真正开始（CLI 与启动模块测试）。
    void start(const LaunchRequest &request);

    // 界面在后台线程开始 prepareLaunch() 之前调用：清空上一次启动的日志与阶段状态，
    // 并同步发出 Preparing。不触碰 QProcess，可从界面线程安全调用。
    void beginPreparation();

    // 界面拿到后台 prepareLaunch() 的结果后调用：在拥有 QProcess 的线程里创建并
    // 异步启动进程（不阻塞等待进程开始）。准备失败时通过 phaseChanged(Failed) 报告，
    // 与普通启动失败走同一套诊断与窗口策略；取消的结果不会启动进程。
    void startPrepared(const LaunchPreparation &preparation);

    void stop();

    // 交出运行中的游戏进程：启动器退出时不再结束它，游戏独立继续运行（完全退出模式）。
    void detach();

signals:
    void phaseChanged(LaunchPhase phase, const QString &detail);

private:
    void startPrepared(const LaunchPreparation &preparation, bool waitForStarted);
    void handleOutput();
    void handleStarted();
    void emitStartingOnce();
    void handleFinished(int exitCode, QProcess::ExitStatus status);
    void fail(const QString &detail, LaunchFailureKind kind);
    // 按行缓冲后再脱敏写盘：令牌可能被输出块的边界切断，整行处理才不会漏掉。
    void appendOutput(const QByteArray &bytes);
    void flushLog();
    void writeLog(const QByteArray &bytes);

    // 完全退出模式会把进程交给系统，所以不按值持有；交付后指针为空。
    QProcess *process = nullptr;
    QString command;
    QString logFilePath;
    QByteArray tail;
    QByteArray pendingLog;
    // 本版本可用的运行信号标记；由 start()/startPrepared() 按版本格式选择。
    QStringList activeStartMarkers;
    bool sawStartMarker = false;
    bool starting = false;
    bool startingReported = false;
    bool reported = false;

    RuntimeEnvironment runtimeEnvironment;
    bool runtimeEnvironmentInjected = false;
    QString plannedArchitecture;
    QString runtimeChoiceName;
    bool translatedLaunch = false;
    LaunchFailureKind lastFailureKind = LaunchFailureKind::None;
};
