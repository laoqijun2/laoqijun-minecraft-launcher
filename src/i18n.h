#pragma once

#include <QObject>
#include <QString>
#include <QStringList>
#include <QVariant>

// 启动器国际化核心（仅依赖 QtCore）。
//
// 内置语言：简体中文 zh_CN（底包/逐条回退基线）与英文 en_US；两者分别来自
// Qt 资源 :/i18n/zh_CN.lang 与 :/i18n/en_US.lang（由 assets/i18n.qrc 打入）。
// 外部语言文件：AppDataLocation/lang/<code>.lang（AppDataLocation 为空时回退
// ~/.local-launcher/lang）。外置 zh_CN.lang 永不加载，也不能覆盖内置底包；外置 en_US.lang
// 只在选中 en_US 时叠加在内置 en_US 之上，缺项仍回退内置 en_US / 简体中文。
//
// 文案文件（内置与外部 .lang）格式：
//   - UTF-8 文本，允许开头 BOM 与 CRLF 换行；空行、首个非空白字符为 '#' 的行忽略。
//   - 每行一个条目：稳定 ASCII 键=显示值；以第一个 '=' 分割，值原样保留空格与其中的 '='。
//   - 键仅允许 [A-Za-z0-9_.-]（长度 1-256）；值中的反斜杠写成双反斜杠，换行写成 \\n，
//     另支持 \\t、\\r 与 \\s。一个 \\s 恰表示一个空格（\\\\s 为字面反斜杠加 s）；末尾连续空格
//     写重复的 \\s\\s，前导与中间空格可字面保留。空键、无 '='、非法键字符、未知转义、
//     末尾悬空反斜杠、空值、裸控制字符（含裸制表符/BOM）与重复键的后续行按坏条目忽略。
//   - 占位符 %1、%2、%L1 等按集合与内置简中同键文案比较（允许调序），不允许增删或改号；
//     不兼容的条目逐条回退。该规则同时适用于内置 en_US 与外置语言覆盖表。
//   - 外置语言只覆盖内置简中已有的键，缺项/坏条目/占位符不兼容时逐条回退简体中文；
//     内置 en_US 只覆盖简中已有的键，坏条目或占位符不兼容时回退简体中文；未知键、
//     任意字符串一律原样返回。
//   - 外置 .lang 文件大小上限 2 MiB，language.txt 上限 4 KiB；超限文件/选择按无效处理。
//
// 选择与生效：
//   - 没有有效保存选择（language.txt 缺失/损坏/语言文件已删除）时按系统语言选择：
//     zh* -> zh_CN，其余（en* 与其他）-> en_US。
//   - selectLanguage()/setLanguage() 校验 code 属于 availableLanguages() 后原子写入
//     language.txt，并立即热切换到新语言（更新翻译器、广播 LanguageChange、通知 QML 上下文）；
//     保存失败或 code 无效时报错并保持原语言不变。
//   - initialize() 由 GUI main 在设置应用名后调用一次：安装翻译器并按保存选择/系统语言载入。
//     未调用时（如独立 QtTest / CLI）生效语言保持内置 zh_CN。
//   - 需要随语言切换重译的控制器状态请保存 i18n::Message：稳定键消息在读取时按当前语言
//     重新渲染；路径、玩家内容、外部错误等原始数据用 Message::raw 直通，绝不查表。
//
// 线程安全：text()/source()/translate() 可在任意线程调用；只读内置表与当前语言快照均
// 惰性初始化，不依赖静态 QString 的初始化顺序。
namespace i18n {

// 当前语言中 id 对应的文案；缺项/坏条目/占位符不兼容时回退内置简中，
// 内置简中也没有该键时原样返回 id。id 为空指针时返回空串。
QString text(const char *id);

// 按稳定键取当前语言文案（不格式化）；未知 key 原样返回。等价于 text(key.toUtf8())。
QString translate(const QString &key);

// 按稳定键取当前语言文案并用 args 依次替换 %1/%2/.../%L1（同一占位符可重复出现）。
// 未知 key 原样返回且不做占位符格式化。args 可为单个值、QStringList 或 QVariantList。
QString translate(const QString &key, const QVariant &args);

// 轻量文案消息（仅 QtCore、可复制、可存入控制器）：保存“稳定键 + 原始参数”或“原始文本”，
// 读取时 render() 按当前语言渲染，因此语言热切换后已保存的状态自然重译。
//  - i18n::message("key", {args...})：保存原始 QVariantList；render() 单次调用
//    translate(key, args) 查表并替换 %1/%2/.../%L1。未知键原样渲染且不做格式化。
//  - Message::raw(text)：render() 原样返回，绝不查表——即使 text 恰好是稳定键或含 %1，
//    也不翻译、不格式化。
// 默认构造为空；不提供 QString 隐式转换，避免把新类型直接暴露给 QML。
class Message {
public:
    Message() = default;

    // 原始文本消息：永不查表，render() 原样返回 text。
    static Message raw(const QString &text);

    bool isEmpty() const { return m_key.isEmpty() && m_raw.isEmpty(); }
    void clear()
    {
        m_key.clear();
        m_args.clear();
        m_raw.clear();
    }

    // 按当前语言渲染：稳定键消息走 translate(key, args)；原始文本原样返回。
    QString render() const;

private:
    friend Message message(const QString &key, const QVariantList &args);
    QString m_key;       // 非空：稳定键消息
    QVariantList m_args; // 仅稳定键消息使用
    QString m_raw;       // 仅原始文本消息使用
};

// 创建稳定键消息：args 保存原始参数，渲染时才替换。
// const char* 重载支持字面量键：i18n::message("key", {args...})；空指针键得到空消息。
Message message(const QString &key, const QVariantList &args = QVariantList());
Message message(const char *key, const QVariantList &args);
Message message(const char *key);

// 内置简中的固定原文（不受当前语言与外部文件影响），供必须保留旧协议/持久化原值
// 的场合使用；内置简中没有该键时原样返回 id。
QString source(const char *id);

// 当前生效语言 code（未 initialize 时固定 zh_CN）。
QString language();

// 系统语言映射：QLocale::system() 的名称以 zh 开头 -> zh_CN，其余 -> en_US。
QString systemLanguage();

// 纯函数：把 locale 名称（如 zh_CN.UTF-8 / zh_TW / en_US / fr_FR / C / 空）映射为
// zh_CN（以 zh 开头）或 en_US（其他一律）。
QString languageForLocale(const QString &localeName);

// 内置语言列表：固定为 zh_CN、en_US。
QStringList builtinLanguages();

// 外部语言目录：QStandardPaths::AppDataLocation 下的 lang/（AppDataLocation 为空时
// 回退 ~/.local-launcher/lang）。返回值不带末尾斜杠。
QString languageDirectory();

// 首两项固定为内置 zh_CN、en_US，其后是 lang/ 中合法、可读、非符号链接、未超限的
// <code>.lang 文件名去掉 .lang 后的 code（按不区分大小写排序）。合法 code 为 '_' 分段的
// ASCII 标识：首段 2-8 个字母，后续段 2-8 个字母/数字（如 en、ja_JP、zh_Hans_CN）。
// 目录不存在、目录为符号链接或文件名非法（含路径穿越）时不会进入结果；zh_CN/en_US 不重复。
QStringList availableLanguages();

// 已保存的语言 code（保存在 AppDataLocation/language.txt）：文件缺失、内容非法、超限或对应
// 外置语言不可用时回退系统语言（systemLanguage()）。不改变当前生效语言。
QString selectedLanguage();

// 校验 code 属于 availableLanguages() 后原子写入 language.txt 并立即热切换生效；
// 失败返回 false，通过 error 输出可展示的（按当前语言本地化的）原因，当前语言与已保存
// 选择保持不变；language.txt 是符号链接时拒绝覆写（不跟随链接，也不替换链接本身）。
// lastErrorKey()/lastErrorArgs() 给出该原因的稳定键与参数，供 C++ 状态
// 按稳定键保存并在语言切换后重取文案；成功时两者清空。
// hotSwitched（可选）报告本次是否实际广播了语言切换：同一语言重选且外置覆盖内容未变时为 false，
// 调用方据此避免重复广播。
bool selectLanguage(const QString &code, QString *error = nullptr, bool *hotSwitched = nullptr);
QString lastErrorKey();
QStringList lastErrorArgs();

// 在 GUI main 设置应用名后、使用任何文案前调用：确保 qsTrId 翻译器已安装，并按
// selectedLanguage()（保存选择或系统语言）载入语言并广播 LanguageChange。
// 未调用时（如独立 QtTest 只创建 QCoreApplication）仍由 Q_COREAPP_STARTUP_FUNCTION
// 自动安装的翻译器提供内置简中。
void initialize();

// 通知所有已注册的 I18n 上下文 languageChanged（用于 rescan 等可选语言列表变化）。
void notifyLanguageChanged();

} // namespace i18n

// QML/C++ 上下文：main 注入为上下文属性 i18n；提供 text(key[, args])、language/
// currentLanguage、setLanguage、languageName、availableLanguages 与 languageChanged。
// QML 中 qsTrId(...) 绑定在 LanguageChange/retranslate 后自动刷新；i18n.text(...) 调用
// 不会自动建立语言依赖，绑定里需同时读取 i18n.language（或改用 qsTrId）。
class I18n : public QObject {
    Q_OBJECT
    // 当前生效语言（与 currentLanguage 同义）。
    Q_PROPERTY(QString language READ language NOTIFY languageChanged)
    Q_PROPERTY(QString currentLanguage READ language NOTIFY languageChanged)
    // 已保存/默认选择：无有效保存时等于系统语言；热切换后等于当前语言。
    Q_PROPERTY(QString selectedLanguage READ selectedLanguage NOTIFY languageChanged)
    // 可选语言：内置 zh_CN、en_US 在外置语言之前，外置按不分大小写排序。
    Q_PROPERTY(QStringList availableLanguages READ availableLanguages NOTIFY languageChanged)
    Q_PROPERTY(QString languageDirectory READ languageDirectory NOTIFY languageChanged)
    Q_PROPERTY(QString lastError READ lastError NOTIFY languageChanged)

public:
    explicit I18n(QObject *parent = nullptr);
    ~I18n() override;

    // 进程内单例（父对象为 QCoreApplication）；main 用它注入 QML 上下文属性。
    static I18n *instance();

    QString language() const;
    QString selectedLanguage() const;
    QStringList availableLanguages() const;
    QString languageDirectory() const;
    QString lastError() const;

    // QML: i18n.text("home.launch") 或 i18n.text("home.common.remainingSeconds", [n])
    // 或 i18n.text("key", arg)。未知 key 原样返回。两个重载避免 QML 默认参数兼容问题。
    Q_INVOKABLE QString text(const QString &key) const;
    Q_INVOKABLE QString text(const QString &key, const QVariant &args) const;
    // QML: i18n.source("key") —— 内置简中原值。
    Q_INVOKABLE QString source(const QString &key) const;
    // 语言显示名：内置语言取 prefs.language.name.<code> 的当前语言译文，其余返回 code。
    Q_INVOKABLE QString languageName(const QString &code) const;
    // 校验、持久化并立即热切换；失败返回 false，原因写入 lastError() 并发出 languageChanged。
    Q_INVOKABLE bool setLanguage(const QString &code);
    // 重新扫描外置语言目录并发出 languageChanged（可用列表刷新）。
    Q_INVOKABLE void rescanLanguages();

    // 核心/其他上下文通知信号（内部使用；也供 core 广播）。
    void notifyChanged();

signals:
    void languageChanged();

private:
    QString m_lastError;
};
