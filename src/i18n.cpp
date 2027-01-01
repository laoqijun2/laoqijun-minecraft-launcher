#include "i18n.h"

#include <QByteArray>
#include <QCoreApplication>
#include <QDir>
#include <QEvent>
#include <QFile>
#include <QFileInfo>
#include <QHash>
#include <QList>
#include <QLocale>
#include <QMetaType>
#include <QPointer>
#include <QSaveFile>
#include <QSet>
#include <QStandardPaths>
#include <QStringConverter>
#include <QTranslator>
#include <QtGlobal>
#include <QVariant>

#include <atomic>
#include <memory>
#include <mutex>
#include <utility>

namespace {

constexpr char kChineseLanguage[] = "zh_CN";
constexpr char kEnglishLanguage[] = "en_US";
constexpr char kBuiltinChinesePath[] = ":/i18n/zh_CN.lang";
constexpr char kBuiltinEnglishPath[] = ":/i18n/en_US.lang";
constexpr char kLanguageSelectionFile[] = "language.txt";
constexpr qint64 kMaxLanguageFileBytes = 2 * 1024 * 1024;
constexpr qint64 kMaxSelectionFileBytes = 4096;
constexpr qsizetype kMaxKeyLength = 256;

using TranslationMap = QHash<QString, QString>;

QString chineseLanguageCode()
{
    return QString::fromLatin1(kChineseLanguage);
}

QString englishLanguageCode()
{
    return QString::fromLatin1(kEnglishLanguage);
}

// AppDataLocation 为空时与项目其他模块一致回退 ~/.local-launcher。
QString appDataBase()
{
    QString base = QStandardPaths::writableLocation(QStandardPaths::AppDataLocation);
    if (base.isEmpty())
        base = QDir::home().filePath(QStringLiteral(".local-launcher"));
    return base;
}

bool isValidKey(const QString &key)
{
    if (key.isEmpty() || key.size() > kMaxKeyLength) return false;
    for (const QChar c : key) {
        const ushort u = c.unicode();
        const bool ok = (u >= 'a' && u <= 'z') || (u >= 'A' && u <= 'Z')
            || (u >= '0' && u <= '9') || u == '.' || u == '_' || u == '-';
        if (!ok) return false;
    }
    return true;
}

// 语言 code：以 '_' 分段的 ASCII 标识；首段 2-8 个字母，后续段 2-8 个字母/数字。
// 不含路径分隔符、点号、空白或连字符，天然排除路径穿越；zh_CN 等 Qt locale 写法均合法。
bool isValidLanguageCode(const QString &code)
{
    if (code.size() < 2 || code.size() > 64) return false;
    qsizetype start = 0;
    int segment = 0;
    for (qsizetype i = 0; i <= code.size(); ++i) {
        const bool end = i == code.size();
        const QChar c = end ? QChar() : code.at(i);
        const bool separator = !end && c == QLatin1Char('_');
        if (!end && !separator) continue;
        const qsizetype length = i - start;
        if (length < 2 || length > 8) return false;
        for (qsizetype j = start; j < i; ++j) {
            const ushort u = code.at(j).unicode();
            const bool letter = (u >= 'a' && u <= 'z') || (u >= 'A' && u <= 'Z');
            const bool digit = u >= '0' && u <= '9';
            if (segment == 0 ? !letter : !(letter || digit)) return false;
        }
        ++segment;
        start = i + 1;
    }
    return segment > 0;
}

// 提取 Qt 占位符标记（%1、%2、%L1 等），仅比较标记集合：允许调序，但不允许增删或改号。
QSet<QString> placeholderTokens(const QString &value)
{
    QSet<QString> tokens;
    const qsizetype size = value.size();
    for (qsizetype i = 0; i < size; ++i) {
        if (value.at(i) != QLatin1Char('%')) continue;
        qsizetype j = i + 1;
        QString token = QStringLiteral("%");
        if (j < size && value.at(j) == QLatin1Char('L')) {
            token += QLatin1Char('L');
            ++j;
        }
        const qsizetype digitsStart = j;
        while (j < size && value.at(j).unicode() >= '0' && value.at(j).unicode() <= '9') ++j;
        if (j == digitsStart) continue;
        token += value.mid(digitsStart, j - digitsStart);
        tokens.insert(token);
        i = j - 1;
    }
    return tokens;
}

void stripUtf8Bom(QByteArray *bytes)
{
    if (bytes->size() >= 3
        && static_cast<unsigned char>(bytes->at(0)) == 0xEF
        && static_cast<unsigned char>(bytes->at(1)) == 0xBB
        && static_cast<unsigned char>(bytes->at(2)) == 0xBF) {
        bytes->remove(0, 3);
    }
}

// 裸控制字符（含裸制表符、裸换行残留与文件中间的 BOM）一律视为坏条目。
bool containsRawControl(const QString &line)
{
    for (const QChar c : line) {
        const ushort u = c.unicode();
        if (u < 0x20 || u == 0x7F || u == 0xFEFF) return true;
    }
    return false;
}

// 解析 .lang 文本：逐行 UTF-8 解码（坏 UTF-8 只作废该行）；首个 '=' 分割；值保留空格，
// 解码双反斜杠、反斜杠 n/t/r 与反斜杠 s（一个反斜杠 s 恰好表示一个空格；连续多个空格重复写）。
// 坏条目与重复键的后续行都忽略，首条生效。
TranslationMap parseLanguageBytes(const QByteArray &bytes)
{
    TranslationMap entries;
    QByteArray content = bytes;
    stripUtf8Bom(&content);
    const QList<QByteArray> rawLines = content.split('\n');
    for (const QByteArray &rawLine : rawLines) {
        QByteArray lineBytes = rawLine;
        if (lineBytes.endsWith('\r')) lineBytes.chop(1);
        if (lineBytes.isEmpty()) continue;

        // 必须用 Stateless：有状态解码会把行尾不完整的 UTF-8 序列留在内部缓冲，
        // hasError() 仍为 false，截断字节就会被当作合法前缀接受。
        QStringDecoder decoder(QStringDecoder::Utf8, QStringConverter::Flag::Stateless);
        const QString line = decoder.decode(lineBytes);
        if (decoder.hasError()) continue;
        if (containsRawControl(line)) continue;

        // 仅用 trimmed 判断空行/注释；'=' 位置与 key/value 均取自原 line，
        // 不能先整行 trim 再解析，否则合法值的首尾空格会被裁掉。
        const QString trimmed = line.trimmed();
        if (trimmed.isEmpty() || trimmed.startsWith(QLatin1Char('#'))) continue;

        const qsizetype equals = line.indexOf(QLatin1Char('='));
        if (equals <= 0) continue;
        const QString key = line.left(equals);
        if (!isValidKey(key)) continue;

        const QString rawValue = line.mid(equals + 1);
        QString value;
        value.reserve(rawValue.size());
        bool badEscape = false;
        for (qsizetype i = 0; i < rawValue.size(); ++i) {
            const QChar c = rawValue.at(i);
            if (c != QLatin1Char('\\')) {
                value += c;
                continue;
            }
            if (i + 1 >= rawValue.size()) {
                badEscape = true;
                break;
            }
            const QChar escaped = rawValue.at(++i);
            if (escaped == QLatin1Char('\\')) value += QLatin1Char('\\');
            else if (escaped == QLatin1Char('n')) value += QLatin1Char('\n');
            else if (escaped == QLatin1Char('t')) value += QLatin1Char('\t');
            else if (escaped == QLatin1Char('r')) value += QLatin1Char('\r');
            else if (escaped == QLatin1Char('s')) {
                // 一个反斜杠 s 仅表示一个空格：紧随其后的普通 s 不会被吞掉；
                // 需要连续多个空格时重复写。
                value += QLatin1Char(' ');
            } else {
                badEscape = true;
                break;
            }
        }
        if (badEscape || value.isEmpty()) continue;
        if (entries.contains(key)) continue;
        entries.insert(key, value);
    }
    return entries;
}

QByteArray readBuiltinResource(const char *path)
{
    QFile file(QString::fromLatin1(path));
    if (!file.open(QIODevice::ReadOnly)) return QByteArray();
    return file.readAll();
}

// 内置表只读缓存：进程级惰性加载，故意不析构以避免退出时的静态析构顺序问题。
// 内置简中始终是回退基线；内置英文只包含与简中同键的条目。
const TranslationMap &builtinChineseTable()
{
    static const TranslationMap *table = [] {
        const QByteArray bytes = readBuiltinResource(kBuiltinChinesePath);
        if (bytes.isEmpty())
            qWarning("i18n: built-in zh_CN.lang resource is missing");
        return new TranslationMap(parseLanguageBytes(bytes));
    }();
    return *table;
}

// 覆盖表过滤：只保留内置简中已有的键，且占位符标记集合必须与简中同键一致。
// 内置 en_US 与外置语言共用同一规则，不兼容条目逐条回退。
TranslationMap filterCompatibleEntries(const TranslationMap &parsed)
{
    TranslationMap filtered;
    const TranslationMap &chinese = builtinChineseTable();
    for (auto it = parsed.constBegin(); it != parsed.constEnd(); ++it) {
        const auto sourceIt = chinese.constFind(it.key());
        if (sourceIt == chinese.constEnd()) continue;
        if (placeholderTokens(sourceIt.value()) != placeholderTokens(it.value())) continue;
        filtered.insert(it.key(), it.value());
    }
    return filtered;
}

const TranslationMap &builtinEnglishTable()
{
    static const TranslationMap *table = [] {
        return new TranslationMap(
            filterCompatibleEntries(parseLanguageBytes(readBuiltinResource(kBuiltinEnglishPath))));
    }();
    return *table;
}

struct Overlay {
    QString code;
    TranslationMap values;
};

// 当前生效语言的覆盖表：空表示只用内置简中；code 为 en_US 时叠加在内置英文之上。
std::mutex g_overlayMutex;
std::shared_ptr<const Overlay> g_overlay;

std::shared_ptr<const Overlay> currentOverlay()
{
    std::lock_guard<std::mutex> lock(g_overlayMutex);
    return g_overlay;
}

QString currentLanguageCode()
{
    std::lock_guard<std::mutex> lock(g_overlayMutex);
    return g_overlay ? g_overlay->code : chineseLanguageCode();
}

void resetActiveLanguage()
{
    std::lock_guard<std::mutex> lock(g_overlayMutex);
    g_overlay.reset();
}

// 最近一次 selectLanguage 失败的稳定键与参数；供 C++ 状态在语言切换后重新取文案。
std::mutex g_lastErrorMutex;
QString g_lastErrorKey;
QStringList g_lastErrorArgs;

void setLastError(const QString &key, const QStringList &args)
{
    std::lock_guard<std::mutex> lock(g_lastErrorMutex);
    g_lastErrorKey = key;
    g_lastErrorArgs = args;
}

void clearLastError()
{
    std::lock_guard<std::mutex> lock(g_lastErrorMutex);
    g_lastErrorKey.clear();
    g_lastErrorArgs.clear();
}

// 查表：只查内置简中里已有的键。
// 生效顺序：外置覆盖 -> 内置 en_US（仅当前语言为 en_US 时）-> 内置 zh_CN -> 原样 id。
QString lookupTranslation(const QString &key, bool *found)
{
    const TranslationMap &chinese = builtinChineseTable();
    const auto sourceIt = chinese.constFind(key);
    if (sourceIt == chinese.constEnd()) {
        if (found) *found = false;
        return QString();
    }
    if (found) *found = true;
    const std::shared_ptr<const Overlay> overlay = currentOverlay();
    if (!overlay) return sourceIt.value();
    const auto overlayIt = overlay->values.constFind(key);
    if (overlayIt != overlay->values.constEnd()) return overlayIt.value();
    if (overlay->code == englishLanguageCode()) {
        const TranslationMap &english = builtinEnglishTable();
        const auto englishIt = english.constFind(key);
        if (englishIt != english.constEnd()) return englishIt.value();
    }
    return sourceIt.value();
}

QString formatValue(const QString &value, const QVariantList &args)
{
    if (args.isEmpty()) return value;
    QString out;
    out.reserve(value.size() + 16);
    const qsizetype size = value.size();
    for (qsizetype i = 0; i < size; ++i) {
        const QChar c = value.at(i);
        if (c != QLatin1Char('%')) {
            out += c;
            continue;
        }
        qsizetype j = i + 1;
        if (j < size && value.at(j) == QLatin1Char('L')) ++j;
        const qsizetype digitsStart = j;
        while (j < size && value.at(j).unicode() >= '0' && value.at(j).unicode() <= '9') ++j;
        if (j == digitsStart) {
            out += c;
            continue;
        }
        bool ok = false;
        const int index = value.mid(digitsStart, j - digitsStart).toInt(&ok);
        if (!ok || index < 1 || index > args.size()) {
            out += value.mid(i, j - i);
            i = j - 1;
            continue;
        }
        out += args.at(index - 1).toString();
        i = j - 1;
    }
    return out;
}

QString languageDirectoryImpl()
{
    return QDir(appDataBase()).filePath(QStringLiteral("lang"));
}

// 读取外置语言并按“键存在于内置简中 + 占位符集合与简中一致”过滤成覆盖条目。
// 文件缺失、符号链接、目录、超限、不可读或目录不可用时返回 false（调用方按空覆盖处理）。
bool loadExternalEntries(const QString &code, TranslationMap *values)
{
    if (!values) return false;
    if (!isValidLanguageCode(code) || code == chineseLanguageCode()) return false;
    const QString directory = languageDirectoryImpl();
    const QFileInfo directoryInfo(directory);
    if (!directoryInfo.exists() || directoryInfo.isSymLink() || !directoryInfo.isDir()
        || !directoryInfo.isReadable()) {
        return false;
    }
    const QString filePath = QDir(directory).filePath(code + QStringLiteral(".lang"));
    const QFileInfo fileInfo(filePath);
    if (!fileInfo.exists() || fileInfo.isSymLink() || !fileInfo.isFile() || !fileInfo.isReadable())
        return false;
    if (fileInfo.size() < 0 || fileInfo.size() > kMaxLanguageFileBytes) return false;
    QFile file(filePath);
    if (!file.open(QIODevice::ReadOnly)) return false;
    const QByteArray bytes = file.read(kMaxLanguageFileBytes + 1);
    file.close();
    if (bytes.size() > kMaxLanguageFileBytes) return false;

    const TranslationMap filtered = filterCompatibleEntries(parseLanguageBytes(bytes));
    for (auto it = filtered.constBegin(); it != filtered.constEnd(); ++it)
        values->insert(it.key(), it.value());
    return true;
}

// 为语言 code 构造覆盖表：zh_CN 返回空（只用底包）；en_US/外置语言读外置 overlay（可缺省）。
std::shared_ptr<const Overlay> buildOverlay(const QString &code)
{
    if (code == chineseLanguageCode()) return nullptr;
    auto overlay = std::make_shared<Overlay>();
    overlay->code = code;
    TranslationMap entries;
    if (loadExternalEntries(code, &entries)) overlay->values = std::move(entries);
    return overlay;
}

void notifyLanguageChangeEvent()
{
    QCoreApplication *app = QCoreApplication::instance();
    if (!app) return;
    QEvent event(QEvent::LanguageChange);
    QCoreApplication::sendEvent(app, &event);
}

// 切换生效语言：更新覆盖表；语言变化时发送 LanguageChange 并通知已注册的 I18n 上下文。
bool publishLanguage(const QString &code)
{
    std::shared_ptr<const Overlay> overlay = buildOverlay(code);
    const QString nextCode = overlay ? overlay->code : chineseLanguageCode();
    bool changed = false;
    {
        std::lock_guard<std::mutex> lock(g_overlayMutex);
        const std::shared_ptr<const Overlay> previous = g_overlay;
        const QString previousCode = previous ? previous->code : chineseLanguageCode();
        changed = previousCode != nextCode;
        // 同一语言重新载入（rescan/重新选择）时，外置文件内容变化也要触发重译。
        if (!changed && overlay && previous && overlay->values != previous->values)
            changed = true;
        g_overlay = std::move(overlay);
    }
    if (changed) {
        notifyLanguageChangeEvent();
        i18n::notifyLanguageChanged();
    }
    return changed;
}

// 安装翻译器的瞬间临时置位：此时 isEmpty() 报告为空，阻止 installTranslator 在
// QCoreApplication 构造期间广播 LanguageChange；安装完成后按实际加载情况报告。
std::atomic<bool> g_suppressInstallEvent{false};

// qsTrId / qtTrId / QCoreApplication::translate(nullptr, id, ...) 都经过 QTranslator；
// 只翻译内置简中已知的键，陌生字符串返回空串让 Qt 回退原 sourceText。
class LauncherTranslator final : public QTranslator
{
public:
    explicit LauncherTranslator(QObject *parent = nullptr) : QTranslator(parent) {}

    QString translate(const char *context, const char *sourceText,
                      const char *disambiguation, int n) const override
    {
        Q_UNUSED(context);
        Q_UNUSED(disambiguation);
        Q_UNUSED(n);
        if (!sourceText) return QString();
        bool found = false;
        const QString value = lookupTranslation(QString::fromUtf8(sourceText), &found);
        return found ? value : QString();
    }

    // QCoreApplication::installTranslator() 只在 isEmpty() 为 false 时广播 LanguageChange。
    // 应用构造期间用 g_suppressInstallEvent 临时报告为空，避免在 QCoreApplication
    // 尚未构造完成时派发事件；之后如实在内置简中加载成功时返回 false，保持 QTranslator
    // 语义（即使未来 Qt 在查找路径上检查 isEmpty() 也能正常翻译）。
    bool isEmpty() const override
    {
        if (g_suppressInstallEvent.load(std::memory_order_acquire)) return true;
        return builtinChineseTable().isEmpty();
    }
};

std::mutex g_translatorMutex;
QPointer<QCoreApplication> g_translatorApp;
QPointer<QTranslator> g_translator;

void installTranslatorFor(QCoreApplication *app)
{
    if (!app) return;
    std::lock_guard<std::mutex> lock(g_translatorMutex);
    if (g_translatorApp.data() == app && !g_translator.isNull()) return;
    auto *translator = new LauncherTranslator(app);
    g_suppressInstallEvent.store(true, std::memory_order_release);
    app->installTranslator(translator);
    g_suppressInstallEvent.store(false, std::memory_order_release);
    g_translator = translator;
    g_translatorApp = app;
}

// 已注册的 I18n 上下文（QML 上下文属性 i18n）；语言切换/可选列表变化时逐个通知。
std::mutex g_contextMutex;
QList<QPointer<I18n>> g_contexts;

// Q_COREAPP_STARTUP_FUNCTION：QCoreApplication 构造期间自动装入内置简中翻译器，
// 独立 QtTest 不调用 initialize() 也能通过 qsTrId 取得简中；新应用实例先重置为简中，
// 保存选择与系统语言只由 initialize() 载入，避免影响未调用 initialize() 的 CLI/测试。
void installOnApplicationStartup()
{
    if (QCoreApplication *app = QCoreApplication::instance()) {
        installTranslatorFor(app);
        resetActiveLanguage();
    }
}

} // namespace

namespace i18n {

QString text(const char *id)
{
    if (!id) return QString();
    const QString key = QString::fromUtf8(id);
    bool found = false;
    const QString value = lookupTranslation(key, &found);
    return found ? value : key;
}

QString translate(const QString &key)
{
    if (key.isEmpty()) return QString();
    bool found = false;
    const QString value = lookupTranslation(key, &found);
    return found ? value : key;
}

QString translate(const QString &key, const QVariant &args)
{
    if (key.isEmpty()) return QString();
    bool found = false;
    const QString value = lookupTranslation(key, &found);
    // 未知 key 原样回退，不做占位符格式化（动态用户内容不进入翻译/格式化）。
    if (!found) return key;
    QVariantList list;
    if (args.isValid() && !args.isNull()) {
        const int type = args.typeId();
        if (type == QMetaType::QVariantList) {
            list = args.toList();
        } else if (type == QMetaType::QStringList) {
            const QStringList strings = args.toStringList();
            for (const QString &string : strings) list.append(string);
        } else {
            list.append(args);
        }
    }
    return formatValue(value, list);
}

QString Message::render() const
{
    // 稳定键消息：单次 translate 查表并按当前语言替换参数；原始文本绝不查表。
    if (!m_key.isEmpty()) return translate(m_key, QVariant::fromValue(m_args));
    return m_raw;
}

Message Message::raw(const QString &text)
{
    Message message;
    message.m_raw = text;
    return message;
}

Message message(const QString &key, const QVariantList &args)
{
    Message message;
    message.m_key = key;
    message.m_args = args;
    return message;
}

Message message(const char *key)
{
    return key ? message(QString::fromUtf8(key), QVariantList()) : Message();
}

Message message(const char *key, const QVariantList &args)
{
    return key ? message(QString::fromUtf8(key), args) : Message();
}

QString source(const char *id)
{
    if (!id) return QString();
    const QString key = QString::fromUtf8(id);
    const TranslationMap &chinese = builtinChineseTable();
    const auto it = chinese.constFind(key);
    return it == chinese.constEnd() ? key : it.value();
}

QString language()
{
    return currentLanguageCode();
}

QString languageForLocale(const QString &localeName)
{
    const QString lower = localeName.trimmed().toLower();
    if (lower.startsWith(QStringLiteral("zh"))) return chineseLanguageCode();
    return englishLanguageCode();
}

QString systemLanguage()
{
    return languageForLocale(QLocale::system().name());
}

QStringList builtinLanguages()
{
    return QStringList{chineseLanguageCode(), englishLanguageCode()};
}

QString languageDirectory()
{
    return languageDirectoryImpl();
}

QStringList availableLanguages()
{
    QStringList languages = builtinLanguages();
    const QString directory = languageDirectoryImpl();
    const QFileInfo directoryInfo(directory);
    if (!directoryInfo.exists() || directoryInfo.isSymLink() || !directoryInfo.isDir()
        || !directoryInfo.isReadable()) {
        return languages;
    }

    const QFileInfoList entries = QDir(directory).entryInfoList(
        QDir::Files | QDir::NoDotAndDotDot | QDir::NoSymLinks | QDir::Readable, QDir::NoSort);
    QStringList codes;
    for (const QFileInfo &entry : entries) {
        if (entry.isSymLink() || !entry.isFile() || !entry.isReadable()) continue;
        if (entry.size() < 0 || entry.size() > kMaxLanguageFileBytes) continue;
        const QString name = entry.fileName();
        if (!name.endsWith(QStringLiteral(".lang"), Qt::CaseSensitive)) continue;
        const QString code = name.left(name.size() - 5);
        if (!isValidLanguageCode(code)) continue;
        if (code == chineseLanguageCode() || code == englishLanguageCode()) continue;
        codes.append(code);
    }
    codes.sort(Qt::CaseInsensitive);
    languages.append(codes);
    return languages;
}

QString selectedLanguage()
{
    const QString selectionPath = QDir(appDataBase()).filePath(QString::fromLatin1(kLanguageSelectionFile));
    const QFileInfo selectionInfo(selectionPath);
    if (!selectionInfo.exists() || selectionInfo.isSymLink() || !selectionInfo.isFile()
        || !selectionInfo.isReadable()) {
        return systemLanguage();
    }
    if (selectionInfo.size() < 0 || selectionInfo.size() > kMaxSelectionFileBytes) return systemLanguage();
    QFile file(selectionPath);
    if (!file.open(QIODevice::ReadOnly)) return systemLanguage();
    QByteArray bytes = file.read(kMaxSelectionFileBytes + 1);
    file.close();
    if (bytes.size() > kMaxSelectionFileBytes) return systemLanguage();
    stripUtf8Bom(&bytes);
    // 与 parseLanguageBytes 同理：language.txt 末尾截断的 UTF-8 不得被当成合法 code。
    QStringDecoder decoder(QStringDecoder::Utf8, QStringConverter::Flag::Stateless);
    const QString code = QString(decoder.decode(bytes)).trimmed();
    if (decoder.hasError() || code.isEmpty()) return systemLanguage();
    if (!isValidLanguageCode(code)) return systemLanguage();
    if (!availableLanguages().contains(code)) return systemLanguage();
    return code;
}

QString lastErrorKey()
{
    std::lock_guard<std::mutex> lock(g_lastErrorMutex);
    return g_lastErrorKey;
}

QStringList lastErrorArgs()
{
    std::lock_guard<std::mutex> lock(g_lastErrorMutex);
    return g_lastErrorArgs;
}

bool selectLanguage(const QString &code, QString *error, bool *hotSwitched)
{
    if (error) error->clear();
    if (hotSwitched) *hotSwitched = false;
    const QString clean = code.trimmed();
    if (!isValidLanguageCode(clean) || !availableLanguages().contains(clean)) {
        const QString key = QStringLiteral("language.error.unsupported");
        const QStringList args{clean};
        if (error) *error = translate(key, QVariant::fromValue(args));
        setLastError(key, args);
        return false;
    }

    const QString base = appDataBase();
    const QString selectionPath = QDir(base).filePath(QString::fromLatin1(kLanguageSelectionFile));
    // language.txt 是符号链接时拒绝覆写：既不跟随链接写到别处，也不替换链接本身。
    if (QFileInfo(selectionPath).isSymLink()) {
        const QString key = QStringLiteral("language.error.save");
        const QStringList args{selectionPath};
        if (error) *error = translate(key, QVariant::fromValue(args));
        setLastError(key, args);
        return false;
    }
    if (!QDir().mkpath(base)) {
        const QString key = QStringLiteral("language.error.save");
        const QStringList args{base};
        if (error) *error = translate(key, QVariant::fromValue(args));
        setLastError(key, args);
        return false;
    }

    QSaveFile file(selectionPath);
    if (!file.open(QIODevice::WriteOnly)) {
        const QString detail = file.errorString();
        const QString key = QStringLiteral("language.error.save");
        const QStringList args{detail.isEmpty() ? selectionPath : detail};
        if (error) *error = translate(key, QVariant::fromValue(args));
        setLastError(key, args);
        return false;
    }

    const QByteArray payload = (clean + QLatin1Char('\n')).toUtf8();
    bool saved = file.write(payload) == static_cast<qint64>(payload.size());
    if (saved) saved = file.commit();
    if (!saved) {
        const QString detail = file.errorString();
        const QString key = QStringLiteral("language.error.save");
        const QStringList args{detail.isEmpty() ? selectionPath : detail};
        if (error) *error = translate(key, QVariant::fromValue(args));
        setLastError(key, args);
        file.cancelWriting();
        return false;
    }
    clearLastError();
    // 保存成功后立即热切换：更新翻译器、发送 LanguageChange 并通知 QML 上下文。
    const bool switched = publishLanguage(clean);
    if (hotSwitched) *hotSwitched = switched;
    return true;
}

void initialize()
{
    QCoreApplication *app = QCoreApplication::instance();
    if (app) installTranslatorFor(app);
    publishLanguage(selectedLanguage());
}

void notifyLanguageChanged()
{
    QList<QPointer<I18n>> contexts;
    {
        std::lock_guard<std::mutex> lock(g_contextMutex);
        contexts = g_contexts;
    }
    for (const QPointer<I18n> &context : contexts) {
        if (!context.isNull()) context->notifyChanged();
    }
}

} // namespace i18n

I18n::I18n(QObject *parent)
    : QObject(parent)
{
    std::lock_guard<std::mutex> lock(g_contextMutex);
    g_contexts.append(this);
}

I18n::~I18n()
{
    std::lock_guard<std::mutex> lock(g_contextMutex);
    g_contexts.removeAll(QPointer<I18n>(this));
}

I18n *I18n::instance()
{
    static QPointer<I18n> instance;
    if (instance.isNull()) {
        QCoreApplication *app = QCoreApplication::instance();
        instance = new I18n(app);
    }
    return instance;
}

QString I18n::language() const
{
    return i18n::language();
}

QString I18n::selectedLanguage() const
{
    return i18n::selectedLanguage();
}

QStringList I18n::availableLanguages() const
{
    return i18n::availableLanguages();
}

QString I18n::languageDirectory() const
{
    return i18n::languageDirectory();
}

QString I18n::lastError() const
{
    return m_lastError;
}

QString I18n::text(const QString &key) const
{
    return i18n::translate(key);
}

QString I18n::text(const QString &key, const QVariant &args) const
{
    return i18n::translate(key, args);
}

QString I18n::source(const QString &key) const
{
    return i18n::source(key.toUtf8().constData());
}

QString I18n::languageName(const QString &code) const
{
    const QString trimmed = code.trimmed();
    bool simple = !trimmed.isEmpty();
    for (const QChar c : trimmed) {
        const ushort u = c.unicode();
        const bool ok = (u >= 'a' && u <= 'z') || (u >= 'A' && u <= 'Z')
            || (u >= '0' && u <= '9') || u == '_' || u == '-';
        if (!ok) {
            simple = false;
            break;
        }
    }
    if (!simple) return code;
    const QString key = QStringLiteral("prefs.language.name.") + trimmed;
    bool found = false;
    const QString value = lookupTranslation(key, &found);
    return found ? value : code;
}

bool I18n::setLanguage(const QString &code)
{
    const bool hadError = !m_lastError.isEmpty();
    // 先清空上一次错误，保证核心成功切换时广播的 languageChanged 读取到空 lastError。
    m_lastError.clear();
    QString error;
    bool hotSwitched = false;
    if (i18n::selectLanguage(code, &error, &hotSwitched)) {
        // 核心仅在语言/覆盖表实际变化时广播；之前有错误而本次未广播（同一语言重选）时
        // 补发一次，让 lastError 绑定刷新为空。核心已广播时绝不再发，避免重复广播。
        if (hadError && !hotSwitched) notifyChanged();
        return true;
    }
    m_lastError = error;
    // 失败也通知一次：让绑定 lastError 的界面刷新原因；语言本身保持不变。
    notifyChanged();
    return false;
}

void I18n::rescanLanguages()
{
    // 重新读取生效语言覆盖表（外置文件可能新增/修改/删除），并刷新可用列表：
    // 保存的选择仍可用时重载其最新内容；对应文件已删除时回退系统默认语言。
    const QString target = i18n::selectedLanguage();
    const bool changed = publishLanguage(target);
    if (!changed) i18n::notifyLanguageChanged();
}

void I18n::notifyChanged()
{
    emit languageChanged();
}

Q_COREAPP_STARTUP_FUNCTION(installOnApplicationStartup)