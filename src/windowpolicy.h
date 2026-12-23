#pragma once

#include <QString>

#include <functional>

// 窗口偏好：启动成功后如何处置启动器窗口。启动成功前失败时三种偏好都保留可操作窗口。
enum class WindowPreference {
    Keep,          // 保持原样，默认
    HideUntilExit, // 启动成功后隐藏，游戏正常结束或崩溃后恢复
    QuitOnSuccess, // 启动成功后完全退出启动器，游戏独立继续运行
};

// 窗口意图：与 Qt 窗口动作解耦的决策结果。应用接口在正确时点发出，由 main.cpp 执行。
enum class WindowIntent {
    Keep,    // 窗口保持原样，不执行动作
    Hide,    // 隐藏启动器窗口
    Restore, // 恢复启动器窗口（显示并置前）
    Quit,    // 完全退出启动器进程
};

// 窗口偏好保存在应用数据目录下的 window.json。文件缺失或内容不可用时回到默认「保持原样」。
class WindowSettings {
public:
    explicit WindowSettings(QString filePath = {});

    QString filePath() const { return path; }
    WindowPreference preference() const { return current; }

    // 保存偏好；无法写入时返回 false 并保持内存中的选择。
    bool save(WindowPreference preference, QString *error = nullptr);

private:
    bool load();

    QString path;
    WindowPreference current = WindowPreference::Keep;
};

// 窗口策略：应用接口的窗口决策接缝。只有取得「游戏已开始运行」的可信信号后才发出
// 隐藏或退出意图；仅创建 Java 进程时三种偏好都发出 Keep。意图处理入口由应用注入，
// 测试用同一个入口记录意图序列，不必在测试进程内执行窗口动作或退出。
class WindowPolicy {
public:
    explicit WindowPolicy(WindowPreference preference = WindowPreference::Keep);

    WindowPreference preference() const { return mode; }
    void setPreference(WindowPreference preference) { mode = preference; }

    // 意图接缝：不注入处理入口时不产生任何窗口动作。
    void setIntentHandler(std::function<void(WindowIntent)> handler);

    // 启动流程事件按实际顺序进入。游戏开始运行前只有 launchStarting()，
    // 取得运行信号后是 launchSucceeded()，随后 gameEnded()；
    // 启动成功前失败时以 launchFailed() 结束，不会先经过 launchSucceeded()。
    void launchStarting();
    void launchSucceeded();
    void gameEnded();
    void launchFailed();

private:
    void emitIntent(WindowIntent intent);

    WindowPreference mode;
    std::function<void(WindowIntent)> handler;
    bool hidden = false;
    bool quit = false;
};
