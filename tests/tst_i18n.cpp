#include "appcontroller.h"
#include "i18n.h"

#include <QByteArray>
#include <QDir>
#include <QFile>
#include <QFileInfo>
#include <QGuiApplication>
#include <QJsonArray>
#include <QJsonDocument>
#include <QLocale>
#include <QQmlContext>
#include <QSignalSpy>
#include <QJsonObject>
#include <QMap>
#include <QObject>
#include <QProcess>
#include <QProcessEnvironment>
#include <QRegularExpression>
#include <QQmlComponent>
#include <QQmlEngine>
#include <QQmlError>
#include <QScopedPointer>
#include <QStandardPaths>
#include <QStringList>
#include <QTemporaryDir>
#include <QUrl>
#include <QVariant>
#include <QList>
#include <QStringConverter>
#include <QJsonParseError>
#include <QSet>
#include <QVector>
#include <QtTest>

#include <algorithm>
#include <cstdio>
#include <type_traits>

namespace {

const char kChildEnv[] = "TST_I18N_CHILD";
const char kRequestEnv[] = "TST_I18N_REQUEST";
const char kResponseEnv[] = "TST_I18N_RESPONSE";

const QString kHomeKey = QStringLiteral("home.launch");
const QString kLanguageNameKey = QStringLiteral("prefs.language.name.zh_CN");
const QString kHomeText = QStringLiteral("启动游戏");
const QString kLanguageNameText = QStringLiteral("简体中文（zh_CN）");
const QString kJaHomeText = QStringLiteral("ゲームを起動");
const QString kJaLanguageNameText = QStringLiteral("日本語");

struct ParsedLang {
    QMap<QString, QString> values;
    QStringList order;
    QString error;
    bool ok = true;
};

const QChar kBackslash = QLatin1Char('\\');

// 键契约：仅 [a-zA-Z0-9_.-]，稳定 ASCII 点分键；拒绝空段、纯数字段（行号/序号）、纯哈希段。
bool isContractKey(const QString &key, QString *reason)
{
    if (key.isEmpty()) {
        if (reason) *reason = QStringLiteral("键为空");
        return false;
    }
    bool hasLetter = false;
    bool hasDot = false;
    for (const QChar ch : key) {
        const ushort u = ch.unicode();
        const bool letter = (u >= 'a' && u <= 'z') || (u >= 'A' && u <= 'Z');
        const bool digit = (u >= '0' && u <= '9');
        const bool dot = u == '.';
        const bool underscore = u == '_';
        const bool hyphen = u == '-';
        if (!(letter || digit || dot || underscore || hyphen)) {
            if (reason) *reason = QStringLiteral("含非法字符 U+%1").arg(int(u), 4, 16, QLatin1Char('0'));
            return false;
        }
        if (letter) hasLetter = true;
        if (dot) hasDot = true;
    }
    if (!hasLetter) {
        if (reason) *reason = QStringLiteral("键缺少 ASCII 字母，疑似行号或纯序号");
        return false;
    }
    if (!hasDot) {
        if (reason) *reason = QStringLiteral("键不是点分键（缺少 '.'）");
        return false;
    }
    if (key.startsWith(QLatin1Char('.')) || key.endsWith(QLatin1Char('.')) || key.contains(QStringLiteral(".."))) {
        if (reason) *reason = QStringLiteral("键含空段");
        return false;
    }
    const QStringList segments = key.split(QLatin1Char('.'));
    for (const QString &segment : segments) {
        bool allDigits = true;
        for (const QChar ch : segment) {
            if (ch.unicode() < '0' || ch.unicode() > '9') { allDigits = false; break; }
        }
        if (allDigits) {
            if (reason) *reason = QStringLiteral("点分段为纯数字，疑似行号/连续序号：%1").arg(segment);
            return false;
        }
        if (segment.size() >= 16) {
            bool hexOnly = true;
            for (const QChar ch : segment) {
                const ushort u = ch.unicode();
                const bool hex = (u >= '0' && u <= '9') || (u >= 'a' && u <= 'f') || (u >= 'A' && u <= 'F');
                if (!hex) { hexOnly = false; break; }
            }
            if (hexOnly) {
                if (reason) *reason = QStringLiteral("点分段疑似纯哈希：%1").arg(segment);
                return false;
            }
        }
    }
    return true;
}

QString encodeValue(const QString &value)
{
    // 仅末尾连续空格写成重复的 \s（一个 \s 恰为一个空格）；前导与中间空格字面保留。
    // 字面反斜杠照常写成双反斜杠，因此值中的 \s 会编码成 \\s，解码后仍是反斜杠加 s。
    qsizetype trailingStart = value.size();
    while (trailingStart > 0 && value.at(trailingStart - 1) == QLatin1Char(' ')) --trailingStart;
    QString out;
    out.reserve(value.size() + (value.size() - trailingStart) + 8);
    for (qsizetype i = 0; i < value.size(); ++i) {
        const QChar ch = value.at(i);
        if (ch == kBackslash) { out.append(kBackslash); out.append(kBackslash); }
        else if (ch == QLatin1Char('\n')) { out.append(kBackslash); out.append(QLatin1Char('n')); }
        else if (ch == QLatin1Char('\t')) { out.append(kBackslash); out.append(QLatin1Char('t')); }
        else if (ch == QLatin1Char('\r')) { out.append(kBackslash); out.append(QLatin1Char('r')); }
        else if (ch == QLatin1Char(' ') && i >= trailingStart) { out.append(kBackslash); out.append(QLatin1Char('s')); }
        else out.append(ch);
    }
    return out;
}

QVector<int> placeholderIndexes(const QString &value)
{
    QVector<int> tokens;
    for (int i = 0; i + 1 < value.size(); ++i) {
        if (value.at(i) != QLatin1Char('%')) continue;
        int j = i + 1;
        if (!value.at(j).isDigit()) continue;
        int number = 0;
        while (j < value.size() && value.at(j).isDigit()) {
            number = number * 10 + value.at(j).digitValue();
            ++j;
        }
        tokens.append(number);
        i = j - 1;
    }
    return tokens;
}

ParsedLang parseLangBytes(const QByteArray &bytes)
{
    ParsedLang parsed;
    QByteArray content = bytes;
    // 与 i18n 核心一致：允许 UTF-8 BOM 与 CRLF；支持 \s（一个 \s 恰为一个空格）与字面空格；
    // 未知转义与末尾悬空反斜杠按坏条目忽略（回退），其余格式错误在底包里一律视为不合格。
    if (content.size() >= 3 && static_cast<unsigned char>(content.at(0)) == 0xEF
        && static_cast<unsigned char>(content.at(1)) == 0xBB && static_cast<unsigned char>(content.at(2)) == 0xBF) {
        content.remove(0, 3);
    }
    const QList<QByteArray> rawLines = content.split('\n');
    for (int i = 0; i < rawLines.size(); ++i) {
        QByteArray lineBytes = rawLines.at(i);
        if (lineBytes.endsWith('\r')) lineBytes.chop(1);
        if (lineBytes.isEmpty()) continue;
        QStringDecoder decoder(QStringDecoder::Utf8);
        const QString line = decoder.decode(lineBytes);
        if (decoder.hasError()) {
            parsed.ok = false;
            parsed.error = QStringLiteral("第 %1 行不是有效 UTF-8").arg(i + 1);
            return parsed;
        }
        const QString trimmed = line.trimmed();
        if (trimmed.isEmpty() || trimmed.startsWith(QLatin1Char('#'))) continue;
        const int eq = line.indexOf(QLatin1Char('='));
        if (eq <= 0) {
            parsed.ok = false;
            parsed.error = QStringLiteral("第 %1 行缺少键或等号").arg(i + 1);
            return parsed;
        }
        const QString key = line.left(eq);
        QString reason;
        if (!isContractKey(key, &reason)) {
            parsed.ok = false;
            parsed.error = QStringLiteral("第 %1 行键 %2 不符合契约：%3").arg(i + 1).arg(key, reason);
            return parsed;
        }
        const QString raw = line.mid(eq + 1);
        if (raw.isEmpty()) {
            parsed.ok = false;
            parsed.error = QStringLiteral("第 %1 行键 %2 的值为空").arg(i + 1).arg(key);
            return parsed;
        }
        QString value;
        value.reserve(raw.size());
        bool badEscape = false;
        for (int j = 0; j < raw.size(); ++j) {
            const QChar ch = raw.at(j);
            if (ch != kBackslash) { value.append(ch); continue; }
            if (j + 1 >= raw.size()) { badEscape = true; break; }
            const QChar escaped = raw.at(++j);
            if (escaped == kBackslash) value.append(kBackslash);
            else if (escaped == QLatin1Char('n')) value.append(QLatin1Char('\n'));
            else if (escaped == QLatin1Char('t')) value.append(QLatin1Char('\t'));
            else if (escaped == QLatin1Char('r')) value.append(QLatin1Char('\r'));
            else if (escaped == QLatin1Char('s')) value.append(QLatin1Char(' '));
            else { badEscape = true; break; }
        }
        if (badEscape) continue; // 未知转义或末尾悬空反斜杠：按坏条目回退，与核心一致。
        if (parsed.values.contains(key)) {
            parsed.ok = false;
            parsed.error = QStringLiteral("第 %1 行键 %2 重复").arg(i + 1).arg(key);
            return parsed;
        }
        parsed.values.insert(key, value);
        parsed.order.append(key);
    }
    return parsed;
}

bool writeTextFile(const QString &path, const QString &content)
{
    const QFileInfo info(path);
    if (!QDir().mkpath(info.absolutePath())) return false;
    QFile file(path);
    if (!file.open(QIODevice::WriteOnly | QIODevice::Truncate)) return false;
    const QByteArray bytes = content.toUtf8();
    return file.write(bytes) == bytes.size() && file.flush();
}

QJsonObject toJsonObject(const QMap<QString, QString> &map)
{
    QJsonObject object;
    for (auto it = map.constBegin(); it != map.constEnd(); ++it)
        object.insert(it.key(), it.value());
    return object;
}

QStringList stringList(const QJsonArray &array)
{
    QStringList list;
    for (int i = 0; i < array.size(); ++i) list.append(array.at(i).toString());
    return list;
}

bool writeJsonFile(const QString &path, const QJsonObject &object)
{
    QFile file(path);
    if (!file.open(QIODevice::WriteOnly | QIODevice::Truncate)) return false;
    const QByteArray bytes = QJsonDocument(object).toJson(QJsonDocument::Compact);
    return file.write(bytes) == bytes.size() && file.flush();
}

QJsonObject readJsonObject(const QString &path, bool *ok)
{
    if (ok) *ok = false;
    QFile file(path);
    if (!file.open(QIODevice::ReadOnly)) return QJsonObject();
    QJsonParseError parseError;
    const QJsonDocument doc = QJsonDocument::fromJson(file.readAll(), &parseError);
    if (parseError.error != QJsonParseError::NoError || !doc.isObject()) return QJsonObject();
    if (ok) *ok = true;
    return doc.object();
}

struct QmlRenderResult {
    bool ok = false;
    QString error;
    QMap<QString, QString> values;
};

// 用真实 QtQuick Text 的 qsTrId 绑定验证 QML 渲染（不是直接调 C++ 查表）。
QmlRenderResult renderQsTrId(const QStringList &keys)
{
    QmlRenderResult result;
    QStringList lines;
    lines.append(QStringLiteral("import QtQuick"));
    lines.append(QStringLiteral("Item {"));
    for (int i = 0; i < keys.size(); ++i) {
        lines.append(QStringLiteral("    Text { objectName: \"t%1\"; text: qsTrId(\"%2\") }").arg(i).arg(keys.at(i)));
    }
    lines.append(QStringLiteral("}"));
    const QString qml = lines.join(QLatin1Char('\n'));

    QQmlEngine engine;
    QStringList warnings;
    QObject::connect(&engine, &QQmlEngine::warnings, &engine, [&warnings](const QList<QQmlError> &list) {
        for (const QQmlError &warning : list) warnings.append(warning.toString());
    });
    QQmlComponent component(&engine);
    component.setData(qml.toUtf8(), QUrl(QStringLiteral("qrc:/tst_i18n_probe.qml")));
    if (component.status() != QQmlComponent::Ready) {
        QStringList errors;
        for (const QQmlError &error : component.errors()) errors.append(error.toString());
        result.error = QStringLiteral("QML 探测组件未就绪：") + errors.join(QStringLiteral("; "));
        return result;
    }
    QScopedPointer<QObject> root(component.create());
    if (!root) {
        result.error = QStringLiteral("QML 探测组件创建失败：") + component.errorString();
        return result;
    }
    for (int i = 0; i < keys.size(); ++i) {
        QObject *item = root->findChild<QObject *>(QStringLiteral("t%1").arg(i));
        if (!item) {
            result.error = QStringLiteral("QML 探测组件缺少 Text 项：") + keys.at(i);
            return result;
        }
        result.values.insert(keys.at(i), item->property("text").toString());
    }
    if (!warnings.isEmpty()) {
        result.error = QStringLiteral("QML 警告：") + warnings.join(QStringLiteral("; "));
        return result;
    }
    result.ok = true;
    return result;
}

QByteArray readBaseResource(QString *error)
{
    QFile file(QStringLiteral(":/i18n/zh_CN.lang"));
    if (!file.open(QIODevice::ReadOnly)) {
        if (error) *error = QStringLiteral("无法打开内置资源 :/i18n/zh_CN.lang（i18n.pri 应引入 assets/i18n.qrc）");
        return QByteArray();
    }
    if (error) error->clear();
    return file.readAll();
}

int runChildProbe(int argc, char **argv)
{
    // 子进程用于验证“换进程重新加载”：同一测试二进制、同一隔离 HOME/XDG 与唯一应用名。
    qputenv("QT_QPA_PLATFORM", "offscreen");
    qputenv("QT_QUICK_BACKEND", "software");
    // 固定系统语言为简体中文，避免宿主 LC_MESSAGES=C 使“系统默认”落到 en_US。
    qputenv("LC_ALL", "zh_CN.UTF-8");
    const QString requestPath = QString::fromLocal8Bit(qgetenv(kRequestEnv));
    bool requestOk = false;
    const QJsonObject request = readJsonObject(requestPath, &requestOk);
    if (!requestOk) {
        fprintf(stderr, "tst_i18n: 无法读取子进程请求 %s\n", qPrintable(requestPath));
        return 6;
    }
    const QString appName = request.value(QStringLiteral("appName")).toString();
    if (appName.isEmpty()) {
        fprintf(stderr, "tst_i18n: 子进程请求缺少应用名\n");
        return 7;
    }
    QStandardPaths::setTestModeEnabled(true);
    QGuiApplication app(argc, argv);
    QCoreApplication::setApplicationName(appName);
    i18n::initialize();

    QJsonObject response;
    response.insert(QStringLiteral("selected"), i18n::selectedLanguage());
    response.insert(QStringLiteral("available"), QJsonArray::fromStringList(i18n::availableLanguages()));
    response.insert(QStringLiteral("languageDirectory"), i18n::languageDirectory());

    const QJsonObject base = request.value(QStringLiteral("base")).toObject();
    const QJsonObject expected = request.value(QStringLiteral("expected")).toObject();
    QJsonArray mismatches;
    auto addMismatch = [&mismatches](const QString &kind, const QString &key, const QString &got, const QString &want) {
        QJsonObject mismatch;
        mismatch.insert(QStringLiteral("kind"), kind);
        mismatch.insert(QStringLiteral("key"), key);
        mismatch.insert(QStringLiteral("got"), got);
        mismatch.insert(QStringLiteral("want"), want);
        mismatches.append(mismatch);
    };
    // 动态遍历简中底包全部键：逐条核对当前语言 text() 与固定简中 source()。
    for (auto it = base.constBegin(); it != base.constEnd(); ++it) {
        const QString key = it.key();
        const QString baseValue = it.value().toString();
        const QString want = expected.contains(key) ? expected.value(key).toString() : baseValue;
        const QByteArray keyBytes = key.toUtf8();
        const QString gotText = i18n::text(keyBytes.constData());
        if (gotText != want) addMismatch(QStringLiteral("text"), key, gotText, want);
        const QString gotSource = i18n::source(keyBytes.constData());
        if (gotSource != baseValue) addMismatch(QStringLiteral("source"), key, gotSource, baseValue);
    }

    QStringList renderKeys;
    const QJsonArray renderArray = request.value(QStringLiteral("renderKeys")).toArray();
    for (int i = 0; i < renderArray.size(); ++i) renderKeys.append(renderArray.at(i).toString());
    const QmlRenderResult rendered = renderQsTrId(renderKeys);
    if (!rendered.ok) {
        response.insert(QStringLiteral("probeError"), rendered.error);
    } else {
        QJsonObject qml;
        for (const QString &key : renderKeys) {
            const QString got = rendered.values.value(key);
            qml.insert(key, got);
            const QString want = expected.contains(key) ? expected.value(key).toString() : base.value(key).toString();
            if (got != want) addMismatch(QStringLiteral("qml"), key, got, want);
        }
        response.insert(QStringLiteral("qml"), qml);
    }
    QJsonObject textOut;
    for (const QString &key : renderKeys) {
        const QByteArray keyBytes = key.toUtf8();
        textOut.insert(key, i18n::text(keyBytes.constData()));
    }
    response.insert(QStringLiteral("text"), textOut);
    response.insert(QStringLiteral("mismatches"), mismatches);

    const QString responsePath = QString::fromLocal8Bit(qgetenv(kResponseEnv));
    if (responsePath.isEmpty()) return 8;
    QFile out(responsePath);
    if (!out.open(QIODevice::WriteOnly | QIODevice::Truncate)) return 9;
    const QByteArray payload = QJsonDocument(response).toJson(QJsonDocument::Compact);
    if (out.write(payload) != payload.size()) return 10;
    out.close();
    return 0;
}

} // namespace

class I18nTests : public QObject {
    Q_OBJECT

public:
    void setHomePath(const QString &path) { m_homePath = path; }
    void setAppName(const QString &name) { m_appName = name; }

private slots:
    void initTestCase();
    void cleanup();
    void defaultsToSimplifiedChinese();
    void baseEntriesMatchIndependentDecoding();
    void qmlQsTrIdRendersSimplifiedChinese();
    void availableLanguagesDiscoversOnlyValidFiles();
    void externalChineseFileIsNeverLoaded();
    void symlinksAreRejected();
    void selectLanguageValidatesPersistsAndHotSwitches();
    void removedSelectedLanguageFallsBackToSimplifiedChinese();
    void externalLanguageLoadsInNewProcessWithFallbacks();
    void equalsSpacesAndEscapesArePreserved();
    void trailingSpacesConsecutiveSpacesAndBackslashS();
    void truncatedUtf8ExternalLineIsIgnored();
    void placeholderMismatchFallsBackAndOrderIsAccepted();
    void localeMapping();
    void builtinEnglishAndExternalEnglishFallbacks();
    void languageSwitchRetranslatesLiveQml();
    void cppStatusTextRetranslatesOnLanguageChange();
    void messageRendersKeyedAndRawText();
    void setLanguageDoesNotBroadcastTwiceAfterError();
    void selectionSymlinkIsNeverOverwritten();
    void atomicSaveFailureKeepsLanguage();
    void cancelableMessageRetranslatesQuitDescription();

private:
    void resetState();
    bool writeLangFile(const QString &code, const QMap<QString, QString> &overrides, const QStringList &extraRawLines);
    QMap<QString, QString> expectedWith(const QMap<QString, QString> &overrides) const;
    struct ChildOutcome {
        bool launched = false;
        bool ok = false;
        QString error;
        QString output;
        QJsonObject response;
    };
    ChildOutcome spawnChild(const QMap<QString, QString> &expected, const QStringList &renderKeys);
    ChildOutcome runExternalScenario(const QMap<QString, QString> &validOverrides, const QStringList &extraRawLines, const QStringList &renderKeys);
    QString childFailure(const ChildOutcome &child, const QString &expectedSelected, const QStringList &mustHave, const QStringList &mustNotHave, const QMap<QString, QString> &renderExpect) const;
    QString mismatchSummary(const QJsonArray &mismatches) const;

    QString m_homePath;
    QString m_appName;
    ParsedLang m_base;
    QStringList m_plainKeys;
    QStringList m_phKeys;
    QString m_reorderKey;
    QVector<int> m_reorderTokens;
};

void I18nTests::initTestCase()
{
    QVERIFY2(!m_appName.isEmpty(), "测试应用名未初始化");
    // 隔离校验：AppData 必须落在临时 HOME 下，不能读写真实用户目录。
    const QString appData = QStandardPaths::writableLocation(QStandardPaths::AppDataLocation);
    QVERIFY2(!appData.isEmpty(), "AppDataLocation 为空");
    QVERIFY2(QDir::cleanPath(appData).startsWith(QDir::cleanPath(m_homePath) + QLatin1Char('/')),
             qPrintable(QStringLiteral("测试未隔离到临时 HOME：%1（HOME=%2）").arg(appData, m_homePath)));
    QDir(appData).removeRecursively();

    QString baseError;
    const QByteArray baseBytes = readBaseResource(&baseError);
    QVERIFY2(baseError.isEmpty(), qPrintable(baseError));
    m_base = parseLangBytes(baseBytes);
    QVERIFY2(m_base.ok, qPrintable(QStringLiteral("内置简中资源 :/i18n/zh_CN.lang 不符合契约：%1").arg(m_base.error)));
    QVERIFY2(m_base.values.size() >= 2, "简中底包条目过少");
    for (const QString &key : m_base.order) {
        if (key == kHomeKey || key == kLanguageNameKey) continue;
        if (placeholderIndexes(m_base.values.value(key)).isEmpty()) m_plainKeys.append(key);
        else m_phKeys.append(key);
    }
    for (const QString &key : m_phKeys) {
        const QVector<int> tokens = placeholderIndexes(m_base.values.value(key));
        QSet<int> distinct;
        for (int index : tokens) distinct.insert(index);
        QVector<int> reversedTokens = tokens;
        std::reverse(reversedTokens.begin(), reversedTokens.end());
        if (distinct.size() >= 2 && reversedTokens != tokens) {
            m_reorderKey = key;
            m_reorderTokens = tokens;
            break;
        }
    }
    i18n::initialize();
}

void I18nTests::cleanup()
{
    const QString appData = QStandardPaths::writableLocation(QStandardPaths::AppDataLocation);
    if (!appData.isEmpty()) QDir(appData).removeRecursively();
}

void I18nTests::resetState()
{
    const QString appData = QStandardPaths::writableLocation(QStandardPaths::AppDataLocation);
    QDir(appData).removeRecursively();
    QDir().mkpath(i18n::languageDirectory());
}

bool I18nTests::writeLangFile(const QString &code, const QMap<QString, QString> &overrides, const QStringList &extraRawLines)
{
    QStringList lines;
    for (auto it = overrides.constBegin(); it != overrides.constEnd(); ++it)
        lines.append(it.key() + QLatin1Char('=') + encodeValue(it.value()));
    lines.append(extraRawLines);
    return writeTextFile(i18n::languageDirectory() + QLatin1Char('/') + code + QStringLiteral(".lang"),
                         lines.join(QLatin1Char('\n')) + QLatin1Char('\n'));
}

QMap<QString, QString> I18nTests::expectedWith(const QMap<QString, QString> &overrides) const
{
    QMap<QString, QString> expected = m_base.values;
    for (auto it = overrides.constBegin(); it != overrides.constEnd(); ++it) expected.insert(it.key(), it.value());
    return expected;
}

I18nTests::ChildOutcome I18nTests::spawnChild(const QMap<QString, QString> &expected, const QStringList &renderKeys)
{
    ChildOutcome outcome;
    const QString requestPath = m_homePath + QStringLiteral("/i18n_request.json");
    const QString responsePath = m_homePath + QStringLiteral("/i18n_response.json");
    QFile::remove(responsePath);
    QJsonObject request;
    request.insert(QStringLiteral("appName"), m_appName);
    request.insert(QStringLiteral("base"), toJsonObject(m_base.values));
    request.insert(QStringLiteral("expected"), toJsonObject(expected));
    request.insert(QStringLiteral("renderKeys"), QJsonArray::fromStringList(renderKeys));
    if (!writeJsonFile(requestPath, request)) {
        outcome.error = QStringLiteral("无法写入子进程请求：") + requestPath;
        return outcome;
    }
    QProcess process;
    QProcessEnvironment env = QProcessEnvironment::systemEnvironment();
    env.insert(QString::fromLatin1(kChildEnv), QStringLiteral("1"));
    env.insert(QString::fromLatin1(kRequestEnv), requestPath);
    env.insert(QString::fromLatin1(kResponseEnv), responsePath);
    process.setProcessEnvironment(env);
    process.setProcessChannelMode(QProcess::MergedChannels);
    process.start(QCoreApplication::applicationFilePath(), QStringList());
    if (!process.waitForStarted(10000)) {
        outcome.error = QStringLiteral("子进程未能启动：") + process.errorString();
        return outcome;
    }
    if (!process.waitForFinished(30000)) {
        process.kill();
        process.waitForFinished(3000);
        outcome.error = QStringLiteral("子进程超时：") + QString::fromUtf8(process.readAll());
        return outcome;
    }
    outcome.launched = true;
    outcome.output = QString::fromUtf8(process.readAll());
    if (process.exitStatus() != QProcess::NormalExit || process.exitCode() != 0) {
        outcome.error = QStringLiteral("子进程退出码 %1：%2").arg(process.exitCode()).arg(outcome.output);
        return outcome;
    }
    bool responseOk = false;
    const QJsonObject response = readJsonObject(responsePath, &responseOk);
    if (!responseOk) {
        outcome.error = QStringLiteral("无法读取子进程响应：") + outcome.output;
        return outcome;
    }
    outcome.response = response;
    outcome.ok = true;
    return outcome;
}

I18nTests::ChildOutcome I18nTests::runExternalScenario(const QMap<QString, QString> &validOverrides, const QStringList &extraRawLines, const QStringList &renderKeys)
{
    ChildOutcome outcome;
    resetState();
    for (auto it = validOverrides.constBegin(); it != validOverrides.constEnd(); ++it) {
        if (!m_base.values.contains(it.key())) {
            outcome.error = QStringLiteral("测试夹具键不在简中底包中：") + it.key();
            return outcome;
        }
    }
    if (!writeLangFile(QStringLiteral("ja_JP"), validOverrides, extraRawLines)) {
        outcome.error = QStringLiteral("无法写入 ja_JP.lang");
        return outcome;
    }
    QString error;
    if (!i18n::selectLanguage(QStringLiteral("ja_JP"), &error)) {
        outcome.error = QStringLiteral("selectLanguage(ja_JP) 失败：") + error;
        return outcome;
    }
    return spawnChild(expectedWith(validOverrides), renderKeys);
}

QString I18nTests::mismatchSummary(const QJsonArray &mismatches) const
{
    QStringList parts;
    for (int i = 0; i < mismatches.size() && i < 8; ++i) {
        const QJsonObject entry = mismatches.at(i).toObject();
        parts.append(QStringLiteral("%1[%2] got=%3 want=%4")
                         .arg(entry.value(QStringLiteral("kind")).toString())
                         .arg(entry.value(QStringLiteral("key")).toString())
                         .arg(entry.value(QStringLiteral("got")).toString())
                         .arg(entry.value(QStringLiteral("want")).toString()));
    }
    if (mismatches.size() > parts.size()) parts.append(QStringLiteral("…共 %1 条").arg(int(mismatches.size())));
    return parts.join(QStringLiteral("；"));
}

QString I18nTests::childFailure(const ChildOutcome &child, const QString &expectedSelected, const QStringList &mustHave, const QStringList &mustNotHave, const QMap<QString, QString> &renderExpect) const
{
    if (!child.launched) return child.error;
    if (!child.ok) return child.error;
    const QJsonObject &response = child.response;
    if (response.contains(QStringLiteral("probeError")))
        return QStringLiteral("QML 探测失败：") + response.value(QStringLiteral("probeError")).toString();
    const QJsonArray mismatches = response.value(QStringLiteral("mismatches")).toArray();
    if (!mismatches.isEmpty())
        return QStringLiteral("子进程翻译结果不符：") + mismatchSummary(mismatches) + QStringLiteral("；子进程输出：") + child.output;
    const QString selected = response.value(QStringLiteral("selected")).toString();
    if (selected != expectedSelected)
        return QStringLiteral("子进程 selectedLanguage=%1，期望 %2").arg(selected, expectedSelected);
    const QStringList available = stringList(response.value(QStringLiteral("available")).toArray());
    if (available.isEmpty() || available.first() != QStringLiteral("zh_CN"))
        return QStringLiteral("子进程 availableLanguages 首项不是 zh_CN：%1").arg(available.join(QStringLiteral(",")));
    for (const QString &code : mustHave) {
        if (!available.contains(code))
            return QStringLiteral("子进程 availableLanguages 缺少 %1：%2").arg(code, available.join(QStringLiteral(",")));
    }
    for (const QString &code : mustNotHave) {
        if (available.contains(code))
            return QStringLiteral("子进程 availableLanguages 不应包含 %1：%2").arg(code, available.join(QStringLiteral(",")));
    }
    const QString dir = QDir::cleanPath(response.value(QStringLiteral("languageDirectory")).toString());
    const QString wantDir = QDir::cleanPath(i18n::languageDirectory());
    if (dir != wantDir) return QStringLiteral("子进程 languageDirectory=%1，期望 %2").arg(dir, wantDir);
    const QJsonObject qml = response.value(QStringLiteral("qml")).toObject();
    for (auto it = renderExpect.constBegin(); it != renderExpect.constEnd(); ++it) {
        if (!qml.contains(it.key())) return QStringLiteral("子进程缺少 QML 渲染结果：") + it.key();
        const QString got = qml.value(it.key()).toString();
        if (got != it.value())
            return QStringLiteral("QML qsTrId(\"%1\") 渲染为 %2，期望 %3").arg(it.key(), got, it.value());
    }
    return QString();
}

void I18nTests::defaultsToSimplifiedChinese()
{
    // initTestCase 已清空 AppData 并调用 initialize()：无外置语言、无保存选择时默认简中。
    QCOMPARE(i18n::selectedLanguage(), QStringLiteral("zh_CN"));
    QCOMPARE(i18n::language(), QStringLiteral("zh_CN"));
    QCOMPARE(i18n::builtinLanguages(), (QStringList{QStringLiteral("zh_CN"), QStringLiteral("en_US")}));
    const QStringList available = i18n::availableLanguages();
    QCOMPARE(available, (QStringList{QStringLiteral("zh_CN"), QStringLiteral("en_US")}));
    QVERIFY2(!i18n::languageDirectory().isEmpty(), "languageDirectory 为空");
    const QString expectedDir = QDir(QStandardPaths::writableLocation(QStandardPaths::AppDataLocation)).filePath(QStringLiteral("lang"));
    QCOMPARE(QDir::cleanPath(i18n::languageDirectory()), QDir::cleanPath(expectedDir));
    QVERIFY2(QDir::isAbsolutePath(i18n::languageDirectory()), "languageDirectory 应为绝对路径");
    QCOMPARE(i18n::text("home.launch"), kHomeText);
    QCOMPARE(i18n::text("prefs.language.name.zh_CN"), kLanguageNameText);
    QCOMPARE(i18n::source("home.launch"), kHomeText);
    QCOMPARE(i18n::source("prefs.language.name.zh_CN"), kLanguageNameText);
    // 未知键与任意字符串不翻译，原样返回 id（与 i18n.h 契约一致）。
    QCOMPARE(i18n::text("i18n.unknown.key"), QStringLiteral("i18n.unknown.key"));
    QCOMPARE(i18n::source("i18n.unknown.key"), QStringLiteral("i18n.unknown.key"));
    QCOMPARE(i18n::text("未在译表里的任意字符串"), QStringLiteral("未在译表里的任意字符串"));
    QCOMPARE(i18n::text(nullptr), QString());
}

void I18nTests::baseEntriesMatchIndependentDecoding()
{
    QVERIFY2(m_base.values.size() >= 2, "简中底包条目过少");
    QCOMPARE(m_base.values.value(kHomeKey), kHomeText);
    QCOMPARE(m_base.values.value(kLanguageNameKey), kLanguageNameText);
    const QRegularExpression asciiLetter(QStringLiteral("[a-zA-Z]"));
    const QRegularExpression pureHash(QStringLiteral("^[0-9a-fA-F]{16,}$"));
    const QRegularExpression cjk(QStringLiteral("[\\x{4e00}-\\x{9fff}]"));
    int chineseValues = 0;
    for (const QString &key : m_base.order) {
        const QString value = m_base.values.value(key);
        QVERIFY2(isContractKey(key, nullptr), qPrintable(QStringLiteral("简中键不符合 [a-zA-Z0-9_.-]：%1").arg(key)));
        QVERIFY2(key.contains(QLatin1Char('.')), qPrintable(QStringLiteral("简中键应为点分域键：%1").arg(key)));
        QVERIFY2(!key.startsWith(QLatin1Char('.')) && !key.endsWith(QLatin1Char('.')) && !key.contains(QStringLiteral("..")),
                 qPrintable(QStringLiteral("简中键含空点段：%1").arg(key)));
        QVERIFY2(key.contains(asciiLetter), qPrintable(QStringLiteral("简中键缺少语义字母：%1").arg(key)));
        QVERIFY2(!pureHash.match(key).hasMatch(), qPrintable(QStringLiteral("简中键不应是纯哈希：%1").arg(key)));
        if (value.contains(cjk)) ++chineseValues;
        // 逐键比较独立解码值：同时覆盖中文值、保留空格、等号与 \\n/\\t/\\r/\\\\ 转义。
        const QByteArray keyBytes = key.toUtf8();
        const QString gotText = i18n::text(keyBytes.constData());
        QVERIFY2(gotText == value, qPrintable(QStringLiteral("text(%1) 与底包解码值不一致：got=%2 want=%3").arg(key, gotText, value)));
        const QString gotSource = i18n::source(keyBytes.constData());
        QVERIFY2(gotSource == value, qPrintable(QStringLiteral("source(%1) 与底包原值不一致：got=%2 want=%3").arg(key, gotSource, value)));
    }
    QVERIFY2(chineseValues > 0, "简中底包没有中文值");
}

void I18nTests::qmlQsTrIdRendersSimplifiedChinese()
{
    QStringList keys;
    keys.append(kHomeKey);
    keys.append(kLanguageNameKey);
    // 其他键从简中底包动态取：中文值、含等号、转义原值、占位符与普通无占位符值都实际走 QML qsTrId 渲染。
    auto addFirst = [&keys, this](const auto &predicate) {
        for (const QString &key : m_base.order) {
            if (keys.contains(key)) continue;
            if (predicate(key, m_base.values.value(key))) {
                keys.append(key);
                return;
            }
        }
    };
    addFirst([](const QString &, const QString &value) {
        return value.contains(QRegularExpression(QStringLiteral("[\\x{4e00}-\\x{9fff}]")));
    });
    addFirst([](const QString &, const QString &value) {
        return value.contains(QLatin1Char('='));
    });
    addFirst([](const QString &, const QString &value) {
        return value.contains(QLatin1Char('\n')) || value.contains(QLatin1Char('\t')) || value.contains(QLatin1Char('\r'))
               || value.contains(QLatin1Char('\\'));
    });
    addFirst([](const QString &, const QString &value) {
        return !placeholderIndexes(value).isEmpty();
    });
    QVERIFY2(keys.size() >= 3, qPrintable(QStringLiteral("用于 QML 渲染的简中键过少：%1").arg(keys.join(QStringLiteral(",")))));
    const QmlRenderResult rendered = renderQsTrId(keys);
    QVERIFY2(rendered.ok, qPrintable(rendered.error));
    for (const QString &key : keys) {
        QVERIFY2(rendered.values.contains(key), qPrintable(QStringLiteral("QML 渲染结果缺少 %1").arg(key)));
        QCOMPARE(rendered.values.value(key), m_base.values.value(key));
    }
    // 未知键经 qsTrId 渲染仍应回退为 id 本身，不显示空白或别的键。
    const QmlRenderResult unknown = renderQsTrId(QStringList{QStringLiteral("i18n.unknown.key")});
    QVERIFY2(unknown.ok, qPrintable(unknown.error));
    QCOMPARE(unknown.values.value(QStringLiteral("i18n.unknown.key")), QStringLiteral("i18n.unknown.key"));
}

void I18nTests::availableLanguagesDiscoversOnlyValidFiles()
{
    resetState();
    const QString langDir = i18n::languageDirectory();
    QVERIFY2(writeTextFile(langDir + QStringLiteral("/ja_JP.lang"), QStringLiteral("home.launch=ゲームを起動\n")), "写入 ja_JP.lang 失败");
    QVERIFY2(writeTextFile(langDir + QStringLiteral("/en_US.lang"), QStringLiteral("home.launch=Launch Game\n")), "写入 en_US.lang 失败");
    QVERIFY2(writeTextFile(langDir + QStringLiteral("/bad name.lang"), QStringLiteral("home.launch=坏\n")), "写入非法文件名失败");
    QVERIFY2(writeTextFile(langDir + QStringLiteral("/ignore.txt"), QStringLiteral("home.launch=忽略\n")), "写入非 .lang 文件失败");
    QVERIFY2(writeTextFile(langDir + QStringLiteral("/a.lang"), QStringLiteral("home.launch=A\n")), "写入过短语言码失败");
    QVERIFY2(writeTextFile(langDir + QStringLiteral("/abcdefghi.lang"), QStringLiteral("home.launch=B\n")), "写入过长语言码失败");
    QVERIFY2(writeTextFile(langDir + QStringLiteral("/en-US.lang"), QStringLiteral("home.launch=C\n")), "写入连字符语言码失败");
    QVERIFY2(QDir().mkpath(langDir + QStringLiteral("/dir.lang")), "创建目录 dir.lang 失败");
    const QStringList available = i18n::availableLanguages();
    QVERIFY2(!available.isEmpty(), "availableLanguages 为空");
    QCOMPARE(available.first(), QStringLiteral("zh_CN"));
    QVERIFY2(available.contains(QStringLiteral("ja_JP")), qPrintable(QStringLiteral("未发现 ja_JP：") + available.join(QStringLiteral(","))));
    QVERIFY2(available.contains(QStringLiteral("en_US")), qPrintable(QStringLiteral("未发现 en_US：") + available.join(QStringLiteral(","))));
    QCOMPARE(available.count(QStringLiteral("zh_CN")), 1);
    QVERIFY2(available.indexOf(QStringLiteral("en_US")) < available.indexOf(QStringLiteral("ja_JP")), "外置语言应按不区分大小写排序");
    QVERIFY2(!available.contains(QStringLiteral("a")), "首段仅 1 个字母的语言文件名不合法");
    QVERIFY2(!available.contains(QStringLiteral("abcdefghi")), "首段超过 8 个字母的语言文件名不合法");
    QVERIFY2(!available.contains(QStringLiteral("en-US")), "含连字符的语言文件名不合法");
    QVERIFY2(!available.contains(QStringLiteral("bad name")), qPrintable(QStringLiteral("非法文件名不应被当作语言：") + available.join(QStringLiteral(","))));
    QVERIFY2(!available.contains(QStringLiteral("ignore")), "非 .lang 文件不应被当作语言");
    QVERIFY2(!available.contains(QStringLiteral("ignore.txt")), "非 .lang 文件不应被当作语言");
    QVERIFY2(!available.contains(QStringLiteral("dir")), "目录不应被当作语言文件");
    QVERIFY2(!available.contains(QStringLiteral("dir.lang")), "目录不应被当作语言文件");
}

void I18nTests::externalChineseFileIsNeverLoaded()
{
    resetState();
    const QString langDir = i18n::languageDirectory();
    // 外置 lang/zh_CN.lang 即使存在也不得覆盖内置底包，也不得重复出现在可用语言里。
    QVERIFY2(writeTextFile(langDir + QStringLiteral("/zh_CN.lang"),
                           QStringLiteral("home.launch=外置覆盖\nprefs.language.name.zh_CN=外置简中\n")), "写入外置 zh_CN.lang 失败");
    i18n::initialize();
    QCOMPARE(i18n::selectedLanguage(), QStringLiteral("zh_CN"));
    const QStringList available = i18n::availableLanguages();
    QVERIFY2(!available.isEmpty() && available.first() == QStringLiteral("zh_CN"), "首项应为 zh_CN");
    QCOMPARE(available.count(QStringLiteral("zh_CN")), 1);
    QCOMPARE(i18n::text("home.launch"), kHomeText);
    QCOMPARE(i18n::text("prefs.language.name.zh_CN"), kLanguageNameText);
    const QmlRenderResult rendered = renderQsTrId(QStringList{kHomeKey, kLanguageNameKey});
    QVERIFY2(rendered.ok, qPrintable(rendered.error));
    QCOMPARE(rendered.values.value(kHomeKey), kHomeText);
    QCOMPARE(rendered.values.value(kLanguageNameKey), kLanguageNameText);
}

void I18nTests::symlinksAreRejected()
{
    resetState();
    const QString langDir = i18n::languageDirectory();
    QVERIFY2(writeTextFile(langDir + QStringLiteral("/ja_JP.lang"), QStringLiteral("home.launch=ゲームを起動\n")), "写入 ja_JP.lang 失败");
    const QString outsideDir = m_homePath + QStringLiteral("/outside");
    QVERIFY2(QDir().mkpath(outsideDir), "创建外部目录失败");
    const QString outsideFile = outsideDir + QStringLiteral("/evil.lang");
    QVERIFY2(writeTextFile(outsideFile, QStringLiteral("home.launch=不正\n")), "写入外部语言文件失败");
    if (!QFile::link(outsideFile, langDir + QStringLiteral("/evil.lang")))
        QSKIP("当前文件系统不支持符号链接，跳过链接拒绝测试");
    QVERIFY2(QFile::link(langDir + QStringLiteral("/ja_JP.lang"), langDir + QStringLiteral("/link.lang")), "创建指向合法语言文件的链接失败");
    const QStringList available = i18n::availableLanguages();
    QVERIFY2(!available.isEmpty(), "availableLanguages 为空");
    QCOMPARE(available.first(), QStringLiteral("zh_CN"));
    QVERIFY2(available.contains(QStringLiteral("ja_JP")), qPrintable(QStringLiteral("未发现 ja_JP：") + available.join(QStringLiteral(","))));
    QVERIFY2(!available.contains(QStringLiteral("evil")), "指向语言目录外的符号链接不应被发现");
    QVERIFY2(!available.contains(QStringLiteral("link")), "指向语言文件的符号链接不应被发现");
    QString error;
    QVERIFY2(!i18n::selectLanguage(QStringLiteral("evil"), &error), "越界符号链接不应可选中");
    QVERIFY2(!error.isEmpty(), "拒绝越界符号链接时应给出错误说明");
    QCOMPARE(i18n::selectedLanguage(), QStringLiteral("zh_CN"));
    error.clear();
    QVERIFY2(!i18n::selectLanguage(QStringLiteral("link"), &error), "符号链接语言不应可选中");
    QVERIFY2(!error.isEmpty(), "拒绝符号链接语言时应给出错误说明");
    QCOMPARE(i18n::selectedLanguage(), QStringLiteral("zh_CN"));
}

void I18nTests::selectLanguageValidatesPersistsAndHotSwitches()
{
    resetState();
    QVERIFY2(writeLangFile(QStringLiteral("ja_JP"), QMap<QString, QString>{{kHomeKey, kJaHomeText}}, QStringList()), "写入 ja_JP.lang 失败");
    QCOMPARE(i18n::selectedLanguage(), QStringLiteral("zh_CN"));
    QCOMPARE(i18n::text("home.launch"), kHomeText);

    // 越界、不存在、空码一律拒绝并保持原选择。
    const QStringList rejected{
        QString(),
        QStringLiteral("xx_YY"),
        QStringLiteral(".."),
        QStringLiteral("."),
        QStringLiteral("../ja_JP"),
        QStringLiteral("ja_JP/../ja_JP"),
        QStringLiteral("../../evil"),
        QStringLiteral("/etc/passwd"),
        i18n::languageDirectory() + QStringLiteral("/ja_JP"),
    };
    for (const QString &code : rejected) {
        QString error;
        QVERIFY2(!i18n::selectLanguage(code, &error), qPrintable(QStringLiteral("不应接受语言代码：%1").arg(code)));
        QVERIFY2(!error.isEmpty(), qPrintable(QStringLiteral("拒绝 %1 时应给出错误说明").arg(code)));
        QCOMPARE(i18n::selectedLanguage(), QStringLiteral("zh_CN"));
    }
    QVERIFY2(!i18n::selectLanguage(QStringLiteral("../ja_JP"), nullptr), "无错误指针时也应拒绝越界代码");

    // 合法外置语言：保存选择并立即热切换 text()/QML 渲染（无需重启）。
    QString error;
    QVERIFY2(i18n::selectLanguage(QStringLiteral("ja_JP"), &error), qPrintable(QStringLiteral("应接受 ja_JP：") + error));
    QVERIFY2(error.isEmpty(), qPrintable(QStringLiteral("成功选择不应写错误：") + error));
    QCOMPARE(i18n::selectedLanguage(), QStringLiteral("ja_JP"));
    QCOMPARE(i18n::language(), QStringLiteral("ja_JP"));
    QCOMPARE(i18n::text("home.launch"), kJaHomeText);
    // ja_JP.lang 未覆盖语言名键：逐条回退内置简中。
    QCOMPARE(i18n::text("prefs.language.name.zh_CN"), kLanguageNameText);
    const QmlRenderResult afterSwitch = renderQsTrId(QStringList{kHomeKey, kLanguageNameKey});
    QVERIFY2(afterSwitch.ok, qPrintable(afterSwitch.error));
    QCOMPARE(afterSwitch.values.value(kHomeKey), kJaHomeText);
    QCOMPARE(afterSwitch.values.value(kLanguageNameKey), kLanguageNameText);

    // 已选 ja_JP 时再传无效代码：拒绝且不覆盖已保存选择。
    error.clear();
    QVERIFY2(!i18n::selectLanguage(QStringLiteral("xx_YY"), &error), "已选语言后仍应拒绝未知代码");
    QVERIFY2(!error.isEmpty(), "拒绝未知代码时应给出错误说明");
    QCOMPARE(i18n::selectedLanguage(), QStringLiteral("ja_JP"));

    // 切回简中；zh_CN 是内建底包，不依赖 lang/zh_CN.lang 存在。
    error.clear();
    QVERIFY2(i18n::selectLanguage(QStringLiteral("zh_CN"), &error), qPrintable(QStringLiteral("应接受 zh_CN：") + error));
    QVERIFY2(error.isEmpty(), qPrintable(QStringLiteral("选择 zh_CN 不应写错误：") + error));
    QCOMPARE(i18n::selectedLanguage(), QStringLiteral("zh_CN"));
    QCOMPARE(i18n::language(), QStringLiteral("zh_CN"));
    QCOMPARE(i18n::text("home.launch"), kHomeText);
}

void I18nTests::removedSelectedLanguageFallsBackToSimplifiedChinese()
{
    resetState();
    QVERIFY2(writeLangFile(QStringLiteral("ja_JP"), QMap<QString, QString>{{kHomeKey, kJaHomeText}}, QStringList()), "写入 ja_JP.lang 失败");
    QString error;
    QVERIFY2(i18n::selectLanguage(QStringLiteral("ja_JP"), &error), qPrintable(error));
    QCOMPARE(i18n::selectedLanguage(), QStringLiteral("ja_JP"));
    QVERIFY2(QFile::remove(i18n::languageDirectory() + QStringLiteral("/ja_JP.lang")), "删除 ja_JP.lang 失败");
    // 保存的选择已失效：selectedLanguage 回退 zh_CN；重新扫描外置目录应立即使生效语言回退。
    QCOMPARE(i18n::selectedLanguage(), QStringLiteral("zh_CN"));
    const QStringList available = i18n::availableLanguages();
    QVERIFY2(!available.contains(QStringLiteral("ja_JP")), "删除后 availableLanguages 不应再包含 ja_JP");
    QCOMPARE(available.first(), QStringLiteral("zh_CN"));
    I18n *context = I18n::instance();
    QVERIFY(context);
    QSignalSpy languageSpy(context, &I18n::languageChanged);
    context->rescanLanguages();
    QCOMPARE(i18n::language(), QStringLiteral("zh_CN"));
    QCOMPARE(i18n::text("home.launch"), kHomeText);
    QVERIFY2(languageSpy.count() >= 1, "外置语言被删除后重新扫描应广播 languageChanged");

    const QStringList renderKeys{kHomeKey, kLanguageNameKey};
    const ChildOutcome child = spawnChild(m_base.values, renderKeys);
    const QString failure = childFailure(child, QStringLiteral("zh_CN"), QStringList{QStringLiteral("zh_CN")}, QStringList{QStringLiteral("ja_JP")},
                                        QMap<QString, QString>{{kHomeKey, kHomeText}, {kLanguageNameKey, kLanguageNameText}});
    QVERIFY2(failure.isEmpty(), qPrintable(failure + QStringLiteral("\n子进程输出：") + child.output));
}

void I18nTests::externalLanguageLoadsInNewProcessWithFallbacks()
{
    QVERIFY2(m_plainKeys.size() >= 3, "简中底包缺少至少 3 个无占位符条目，无法验证外置缺失/坏条目回退");
    const QString keyMissing = m_plainKeys.at(0);
    const QString keyNoEquals = m_plainKeys.at(1);
    const QString keyEmpty = m_plainKeys.at(2);
    const QMap<QString, QString> overrides{
        {kHomeKey, kJaHomeText},
        {kLanguageNameKey, kJaLanguageNameText},
    };
    const QStringList extraRawLines{
        keyNoEquals,
        keyEmpty + QLatin1Char('='),
        QStringLiteral("bad key=坏值"),
        QStringLiteral("=空键"),
        QStringLiteral("bad/key=坏值"),
        QStringLiteral("bad@key=坏值"),
    };
    const QStringList renderKeys{kHomeKey, kLanguageNameKey, keyMissing};
    const ChildOutcome child = runExternalScenario(overrides, extraRawLines, renderKeys);
    QMap<QString, QString> renderExpect;
    renderExpect.insert(kHomeKey, kJaHomeText);
    renderExpect.insert(kLanguageNameKey, kJaLanguageNameText);
    renderExpect.insert(keyMissing, m_base.values.value(keyMissing));
    const QString failure = childFailure(child, QStringLiteral("ja_JP"), QStringList{QStringLiteral("zh_CN"), QStringLiteral("ja_JP")}, QStringList(), renderExpect);
    QVERIFY2(failure.isEmpty(), qPrintable(failure + QStringLiteral("\n子进程输出：") + child.output));
}

void I18nTests::equalsSpacesAndEscapesArePreserved()
{
    QVERIFY2(m_plainKeys.size() >= 3, "简中底包缺少至少 3 个无占位符条目，无法验证等号、空格与转义");
    const QString keyEquals = m_plainKeys.at(0);
    const QString keyEscapeText = m_plainKeys.at(1);
    const QString keyEscapeQml = m_plainKeys.at(2);
    const QString equalsValue = QStringLiteral("左=右=尾");
    // 前后各两个空格、双空格、\n 换行、\\ 反斜杠、\t 制表、\r 回车。
    const QString escapeTextValue = QStringLiteral("  第一行\n第二行\\尾\t制表 双 空格\r回车  ");
    const QString escapeQmlValue = QStringLiteral("  制表\t反斜杠\\换行\n尾  ");
    const QMap<QString, QString> overrides{
        {keyEquals, equalsValue},
        {keyEscapeText, escapeTextValue},
        {keyEscapeQml, escapeQmlValue},
    };
    // QML 只渲染不含 \r 的键，避免 Text 对回车符号的规范化影响断言；\r 由 text() 逐键比对覆盖。
    const QStringList renderKeys{kHomeKey, kLanguageNameKey, keyEquals, keyEscapeQml};
    const ChildOutcome child = runExternalScenario(overrides, QStringList(), renderKeys);
    QMap<QString, QString> renderExpect;
    renderExpect.insert(kHomeKey, kHomeText);
    renderExpect.insert(kLanguageNameKey, kLanguageNameText);
    renderExpect.insert(keyEquals, equalsValue);
    renderExpect.insert(keyEscapeQml, escapeQmlValue);
    const QString failure = childFailure(child, QStringLiteral("ja_JP"), QStringList{QStringLiteral("zh_CN"), QStringLiteral("ja_JP")}, QStringList(), renderExpect);
    QVERIFY2(failure.isEmpty(), qPrintable(failure + QStringLiteral("\n子进程输出：") + child.output));
}

void I18nTests::trailingSpacesConsecutiveSpacesAndBackslashS()
{
    // 编码器：仅末尾连续空格写成重复的 \s（一个 \s 恰为一个空格）；
    // 前导与中间空格字面保留；字面反斜杠后的 s 编成 \\s，不会被当成空格转义。
    QCOMPARE(encodeValue(QStringLiteral("尾  ")), QStringLiteral("尾\\s\\s"));
    QCOMPARE(encodeValue(QStringLiteral("尾 ")), QStringLiteral("尾\\s"));
    QCOMPARE(encodeValue(QStringLiteral("  前 中  尾  ")), QStringLiteral("  前 中  尾\\s\\s"));
    QCOMPARE(encodeValue(QStringLiteral("\\s")), QStringLiteral("\\\\s"));
    QCOMPARE(encodeValue(QStringLiteral("路径\\suffix")), QStringLiteral("路径\\\\suffix"));
    QCOMPARE(encodeValue(QStringLiteral("\\s尾 ")), QStringLiteral("\\\\s尾\\s"));

    // 参考解码器与核心一致：单个 \s 为一个空格，连续 \s 为连续空格，字面空格原样保留；
    // \\s 是字面反斜杠加 s；未知转义按坏条目忽略（回退），不影响其他行。
    const ParsedLang parsed = parseLangBytes(QByteArrayLiteral(
        "test.space=前\\s中\\s\\s尾\\s\\s\n"
        "test.literal=  前  中  尾  \n"
        "test.backslash_s=路径\\\\suffix\n"
        "test.leading=\\s前 后  \n"
        "test.unknown=坏\\q\n"
        "test.after=仍生效\n"));
    QVERIFY2(parsed.ok, qPrintable(parsed.error));
    QCOMPARE(parsed.values.value(QStringLiteral("test.space")), QStringLiteral("前 中  尾  "));
    QCOMPARE(parsed.values.value(QStringLiteral("test.literal")), QStringLiteral("  前  中  尾  "));
    QCOMPARE(parsed.values.value(QStringLiteral("test.backslash_s")), QStringLiteral("路径\\suffix"));
    QCOMPARE(parsed.values.value(QStringLiteral("test.leading")), QStringLiteral(" 前 后  "));
    QVERIFY2(!parsed.values.contains(QStringLiteral("test.unknown")), "未知转义应按坏条目回退");
    QCOMPARE(parsed.values.value(QStringLiteral("test.after")), QStringLiteral("仍生效"));

    // 端到端：经外置语言文件、Qt 翻译与 QML qsTrId 验证尾空格、连续空格、字面 \s 与未知转义回退。
    QVERIFY2(m_plainKeys.size() >= 6, "简中底包缺少至少 6 个无占位符条目，无法验证尾空格、连续空格与反斜杠 s");
    const QString keyTrailing = m_plainKeys.at(3);
    const QString keyConsecutive = m_plainKeys.at(4);
    const QString keyBackslashS = m_plainKeys.at(5);
    const QString trailingValue = QStringLiteral("尾空格  ");
    const QString consecutiveValue = QStringLiteral("前导  连续  空格  尾  ");
    const QString backslashSValue = QStringLiteral("路径\\suffix 与 \\s 尾  ");
    const QMap<QString, QString> overrides{
        {keyTrailing, trailingValue},
        {keyConsecutive, consecutiveValue},
        {keyBackslashS, backslashSValue},
    };
    // 未知转义与末尾悬空反斜杠为坏条目：home.launch 与 language.name 应回退内置简中。
    const QStringList extraRawLines{
        kHomeKey + QStringLiteral("=坏\\q"),
        kLanguageNameKey + QStringLiteral("=坏\\"),
    };
    const QStringList renderKeys{kHomeKey, kLanguageNameKey, keyTrailing, keyConsecutive, keyBackslashS};
    const ChildOutcome child = runExternalScenario(overrides, extraRawLines, renderKeys);
    QMap<QString, QString> renderExpect;
    renderExpect.insert(kHomeKey, kHomeText);
    renderExpect.insert(kLanguageNameKey, kLanguageNameText);
    renderExpect.insert(keyTrailing, trailingValue);
    renderExpect.insert(keyConsecutive, consecutiveValue);
    renderExpect.insert(keyBackslashS, backslashSValue);
    const QString failure = childFailure(child, QStringLiteral("ja_JP"), QStringList{QStringLiteral("zh_CN"), QStringLiteral("ja_JP")}, QStringList(), renderExpect);
    QVERIFY2(failure.isEmpty(), qPrintable(failure + QStringLiteral("\n子进程输出：") + child.output));

    // 落盘稳定：尾空格必须写成重复 \s，不能以裸尾空格结束行。
    QFile written(i18n::languageDirectory() + QStringLiteral("/ja_JP.lang"));
    QVERIFY2(written.open(QIODevice::ReadOnly), "无法回读 ja_JP.lang");
    const QString writtenText = QString::fromUtf8(written.readAll());
    QVERIFY2(writtenText.contains(keyTrailing + QStringLiteral("=尾空格\\s\\s")), qPrintable(writtenText));
}

void I18nTests::truncatedUtf8ExternalLineIsIgnored()
{
    QVERIFY2(m_plainKeys.size() >= 3, "简中底包缺少至少 3 个无占位符条目，无法验证截断 UTF-8 外置行");
    const QString keyBadValue = kHomeKey;
    const QString keyBadKey = m_plainKeys.at(0);
    const QString keyGoodBefore = m_plainKeys.at(1);
    const QString keyGoodAfter = m_plainKeys.at(2);
    const QString goodBeforeValue = QStringLiteral("坏行之前的正常条目");
    const QString goodAfterValue = QStringLiteral("坏行之后的正常条目");

    // 逐字节构造外置文件：坏行分别是值末尾与键末尾被截断的 UTF-8 多字节序列（“日”只写前两字节 E6 97）；
    // 截断序列不得被当作合法前缀接受，也不能影响坏行前后的正常条目。
    QByteArray content;
    content += (kLanguageNameKey + QLatin1Char('=') + kJaLanguageNameText).toUtf8() + "\n";
    content += (keyGoodBefore + QLatin1Char('=') + goodBeforeValue).toUtf8() + "\n";
    content += keyBadValue.toUtf8() + QByteArrayLiteral("=\xE6\x97\r\n");
    content += keyBadKey.toUtf8() + QByteArrayLiteral("\xE6\x97=bad\n");
    content += (keyGoodAfter + QLatin1Char('=') + goodAfterValue).toUtf8() + "\n";
    // 重复键的后续行按坏条目忽略（首条为准）：不应覆盖上面的有效译文。
    content += (keyGoodBefore + QLatin1Char('=') + QStringLiteral("重复条目不应生效")).toUtf8() + "\n";

    resetState();
    const QString langPath = i18n::languageDirectory() + QStringLiteral("/ja_JP.lang");
    QFile file(langPath);
    QVERIFY2(file.open(QIODevice::WriteOnly | QIODevice::Truncate), qPrintable(langPath));
    QCOMPARE(file.write(content), static_cast<qint64>(content.size()));
    file.close();
    QString selectError;
    QVERIFY2(i18n::selectLanguage(QStringLiteral("ja_JP"), &selectError), qPrintable(selectError));

    const QMap<QString, QString> overrides{
        {kLanguageNameKey, kJaLanguageNameText},
        {keyGoodBefore, goodBeforeValue},
        {keyGoodAfter, goodAfterValue},
    };
    const QStringList renderKeys{kHomeKey, kLanguageNameKey, keyBadKey, keyGoodBefore, keyGoodAfter};
    const ChildOutcome child = spawnChild(expectedWith(overrides), renderKeys);
    QMap<QString, QString> renderExpect;
    renderExpect.insert(kHomeKey, kHomeText);
    renderExpect.insert(kLanguageNameKey, kJaLanguageNameText);
    renderExpect.insert(keyBadKey, m_base.values.value(keyBadKey));
    renderExpect.insert(keyGoodBefore, goodBeforeValue);
    renderExpect.insert(keyGoodAfter, goodAfterValue);
    const QString failure = childFailure(child, QStringLiteral("ja_JP"), QStringList{QStringLiteral("zh_CN"), QStringLiteral("ja_JP")}, QStringList(), renderExpect);
    QVERIFY2(failure.isEmpty(), qPrintable(failure + QStringLiteral("\n子进程输出：") + child.output));
}

void I18nTests::placeholderMismatchFallsBackAndOrderIsAccepted()
{
    QVERIFY2(m_phKeys.size() >= 3, qPrintable(QStringLiteral("简中底包含占位符的条目不足 3 个（%1 个），无法验证缺占位符、多余占位符与调序").arg(m_phKeys.size())));
    QVERIFY2(!m_reorderKey.isEmpty(), "简中底包缺少至少含两个不同占位符且可调序的条目，无法验证占位符调序兼容");
    QString keyMissing;
    QString keyExtra;
    for (const QString &key : m_phKeys) {
        if (key == m_reorderKey) continue;
        if (keyMissing.isEmpty()) keyMissing = key;
        else if (keyExtra.isEmpty()) { keyExtra = key; break; }
    }
    QVERIFY2(!keyMissing.isEmpty() && !keyExtra.isEmpty(), "需要三个不同的含占位符条目");

    // 调序但不改占位符多重集：应接受外置译文。
    QStringList reordered;
    for (int i = m_reorderTokens.size() - 1; i >= 0; --i) reordered.append(QStringLiteral("%") + QString::number(m_reorderTokens.at(i)));
    const QString reorderValue = reordered.join(QStringLiteral("，"));
    // 缺占位符：译文不含任何 %N，应回退简中。
    const QString missingRaw = QStringLiteral("译文中没有占位符");
    // 多余占位符：使用简中里不存在的新索引，集合/多重集都不兼容，应回退简中。
    const QVector<int> extraTokens = placeholderIndexes(m_base.values.value(keyExtra));
    int maxIndex = 0;
    QStringList extraTexts;
    for (int index : extraTokens) {
        maxIndex = qMax(maxIndex, index);
        extraTexts.append(QStringLiteral("%") + QString::number(index));
    }
    const QString extraRaw = extraTexts.join(QLatin1Char(' ')) + QStringLiteral(" %") + QString::number(maxIndex + 1);

    const QMap<QString, QString> overrides{{m_reorderKey, reorderValue}};
    const QStringList extraRawLines{
        keyMissing + QLatin1Char('=') + missingRaw,
        keyExtra + QLatin1Char('=') + extraRaw,
    };
    const QStringList renderKeys{m_reorderKey, keyMissing, keyExtra};
    const ChildOutcome child = runExternalScenario(overrides, extraRawLines, renderKeys);
    QMap<QString, QString> renderExpect;
    renderExpect.insert(m_reorderKey, reorderValue);
    renderExpect.insert(keyMissing, m_base.values.value(keyMissing));
    renderExpect.insert(keyExtra, m_base.values.value(keyExtra));
    const QString failure = childFailure(child, QStringLiteral("ja_JP"), QStringList{QStringLiteral("zh_CN"), QStringLiteral("ja_JP")}, QStringList(), renderExpect);
    QVERIFY2(failure.isEmpty(), qPrintable(failure + QStringLiteral("\n子进程输出：") + child.output));
}

void I18nTests::localeMapping()
{
    QCOMPARE(i18n::languageForLocale(QStringLiteral("zh_CN.UTF-8")), QStringLiteral("zh_CN"));
    QCOMPARE(i18n::languageForLocale(QStringLiteral("zh_TW")), QStringLiteral("zh_CN"));
    QCOMPARE(i18n::languageForLocale(QStringLiteral("zh")), QStringLiteral("zh_CN"));
    QCOMPARE(i18n::languageForLocale(QStringLiteral("en_US.UTF-8")), QStringLiteral("en_US"));
    QCOMPARE(i18n::languageForLocale(QStringLiteral("fr_FR")), QStringLiteral("en_US"));
    QCOMPARE(i18n::languageForLocale(QStringLiteral("C")), QStringLiteral("en_US"));
    QCOMPARE(i18n::languageForLocale(QString()), QStringLiteral("en_US"));
    QCOMPARE(i18n::builtinLanguages(), (QStringList{QStringLiteral("zh_CN"), QStringLiteral("en_US")}));
    QCOMPARE(i18n::systemLanguage(), i18n::languageForLocale(QLocale::system().name()));
}

void I18nTests::builtinEnglishAndExternalEnglishFallbacks()
{
    // 内置 en_US 只覆盖内置简中已有的键，且占位符集合必须与简中同键一致。
    QFile enFile(QStringLiteral(":/i18n/en_US.lang"));
    QVERIFY2(enFile.open(QIODevice::ReadOnly), "无法读取内置 :/i18n/en_US.lang");
    const ParsedLang en = parseLangBytes(enFile.readAll());
    QVERIFY2(en.ok, qPrintable(QStringLiteral("内置 en_US 不符合契约：%1").arg(en.error)));
    QCOMPARE(en.values.value(QStringLiteral("home.launch")), QStringLiteral("Launch Game"));
    for (auto it = en.values.constBegin(); it != en.values.constEnd(); ++it) {
        QVERIFY2(m_base.values.contains(it.key()), qPrintable(QStringLiteral("内置 en_US 出现简中底包没有的键：%1").arg(it.key())));
        QSet<int> got;
        for (int index : placeholderIndexes(it.value())) got.insert(index);
        QSet<int> want;
        for (int index : placeholderIndexes(m_base.values.value(it.key()))) want.insert(index);
        QVERIFY2(got == want, qPrintable(QStringLiteral("内置 en_US 占位符不兼容：%1").arg(it.key())));
    }

    resetState();
    QString error;
    QVERIFY2(i18n::selectLanguage(QStringLiteral("en_US"), &error), qPrintable(error));
    QCOMPARE(i18n::language(), QStringLiteral("en_US"));
    QCOMPARE(i18n::text("home.launch"), QStringLiteral("Launch Game"));
    QCOMPARE(i18n::text("home.common.cancel"), QStringLiteral("Cancel"));

    // 内置 en_US 如果缺某个简中键，该条应逐条回退简体中文；若已完整覆盖则跳过
    // （外置语言的缺项回退由 externalLanguageLoadsInNewProcessWithFallbacks 等覆盖）。
    QString keyMissing;
    for (const QString &key : m_base.order) {
        if (key == kHomeKey || key == kLanguageNameKey) continue;
        if (!en.values.contains(key)) { keyMissing = key; break; }
    }
    if (!keyMissing.isEmpty())
        QCOMPARE(i18n::text(keyMissing.toUtf8().constData()), m_base.values.value(keyMissing));

    // 外置 en_US.lang 叠加在内置 en_US 之上：已知键且占位符兼容的条目生效，
    // 占位符不兼容/未知键逐条忽略，缺项回退内置 en_US，再缺项回退简中。
    const QString externalHome = QStringLiteral("External Launch");
    const QString externalName = QStringLiteral("External Chinese");
    const QMap<QString, QString> overrides{
        {QStringLiteral("home.launch"), externalHome},
        {QStringLiteral("prefs.language.name.zh_CN"), externalName},
        {QStringLiteral("language.error.unsupported"), QStringLiteral("No placeholder")},
        {QStringLiteral("prefs.language.current"), QStringLiteral("Current: no placeholder")},
        {QStringLiteral("i18n.unknown.key"), QStringLiteral("ignored")},
    };
    QVERIFY2(writeLangFile(QStringLiteral("en_US"), overrides, QStringList()), "写入外置 en_US.lang 失败");
    // 再次选择同一语言必须立即重新载入外置覆盖表（无需重启）。
    QVERIFY2(i18n::selectLanguage(QStringLiteral("en_US"), &error), qPrintable(error));
    QCOMPARE(i18n::language(), QStringLiteral("en_US"));
    QCOMPARE(i18n::text("home.launch"), externalHome);
    QCOMPARE(i18n::text("prefs.language.name.zh_CN"), externalName);
    QCOMPARE(i18n::text("language.error.unsupported"), QStringLiteral("Unsupported language: %1"));
    QCOMPARE(i18n::text("prefs.language.current"), QStringLiteral("Current language: %1"));
    QCOMPARE(i18n::text("home.common.cancel"), QStringLiteral("Cancel"));
    if (!keyMissing.isEmpty())
        QCOMPARE(i18n::text(keyMissing.toUtf8().constData()), m_base.values.value(keyMissing));
    QCOMPARE(i18n::text("i18n.unknown.key"), QStringLiteral("i18n.unknown.key"));

    QVERIFY2(i18n::selectLanguage(QStringLiteral("zh_CN"), &error), qPrintable(error));
    QCOMPARE(i18n::language(), QStringLiteral("zh_CN"));
    QCOMPARE(i18n::text("home.launch"), kHomeText);
}

void I18nTests::languageSwitchRetranslatesLiveQml()
{
    resetState();
    QVERIFY2(writeLangFile(QStringLiteral("ja_JP"), QMap<QString, QString>{{kHomeKey, kJaHomeText}}, QStringList()),
             "写入 ja_JP.lang 失败");
    QString error;
    QVERIFY2(i18n::selectLanguage(QStringLiteral("zh_CN"), &error), qPrintable(error));
    QCOMPARE(i18n::text("home.launch"), kHomeText);

    QQmlEngine engine;
    I18n *context = I18n::instance();
    QVERIFY(context);
    engine.rootContext()->setContextProperty(QStringLiteral("i18n"), context);
    QSignalSpy languageSpy(context, &I18n::languageChanged);
    // 与 main.cpp 相同：语言切换后让引擎重新求值所有 qsTrId 绑定。
    QObject::connect(context, &I18n::languageChanged, &engine, [&engine] { engine.retranslate(); });

    QStringList lines;
    lines.append(QStringLiteral("import QtQuick"));
    lines.append(QStringLiteral("Item {"));
    lines.append(QStringLiteral("    Text { objectName: 'translated'; text: qsTrId('home.launch') }"));
    lines.append(QStringLiteral("    Text { objectName: 'context'; text: i18n.text('home.launch') + '|' + i18n.language }"));
    lines.append(QStringLiteral("}"));
    QQmlComponent component(&engine);
    component.setData(lines.join(QLatin1Char('\n')).toUtf8(), QUrl(QStringLiteral("qrc:/tst_i18n_live.qml")));
    QVERIFY2(component.status() == QQmlComponent::Ready, qPrintable(component.errorString()));
    QScopedPointer<QObject> root(component.create());
    QVERIFY2(!root.isNull(), qPrintable(component.errorString()));
    QObject *translated = root->findChild<QObject *>(QStringLiteral("translated"));
    QObject *contextText = root->findChild<QObject *>(QStringLiteral("context"));
    QVERIFY(translated);
    QVERIFY(contextText);
    QCOMPARE(translated->property("text").toString(), kHomeText);
    QCOMPARE(contextText->property("text").toString(), kHomeText + QStringLiteral("|zh_CN"));

    // 已打开的 QML 绑定无需重建引擎/窗口，切换后立即刷新为外置日文。
    QVERIFY2(i18n::selectLanguage(QStringLiteral("ja_JP"), &error), qPrintable(error));
    QCoreApplication::processEvents();
    QCOMPARE(i18n::language(), QStringLiteral("ja_JP"));
    QVERIFY2(languageSpy.count() >= 1, "I18n 上下文未广播 languageChanged");
    QCOMPARE(translated->property("text").toString(), kJaHomeText);
    QCOMPARE(contextText->property("text").toString(), kJaHomeText + QStringLiteral("|ja_JP"));

    // 内置 en_US 与外置回退同样即时生效。
    QVERIFY2(i18n::selectLanguage(QStringLiteral("en_US"), &error), qPrintable(error));
    QCoreApplication::processEvents();
    QCOMPARE(translated->property("text").toString(), QStringLiteral("Launch Game"));
    QCOMPARE(contextText->property("text").toString(), QStringLiteral("Launch Game|en_US"));
}

void I18nTests::cppStatusTextRetranslatesOnLanguageChange()
{
    resetState();
    const QMap<QString, QString> englishOverrides{
        {QStringLiteral("app.quit.title"), QStringLiteral("Quit the launcher?")},
        {QStringLiteral("app.task_kind.microsoft_sign_in"), QStringLiteral("Microsoft sign-in")},
    };
    QVERIFY2(writeLangFile(QStringLiteral("en_US"), englishOverrides, QStringList()), "写入外置 en_US.lang 失败");
    QString error;
    QVERIFY2(i18n::selectLanguage(QStringLiteral("zh_CN"), &error), qPrintable(error));

    AppController controller(m_homePath + QStringLiteral("/quit.json"));
    controller.setPersistConfirmOnClose(false);
    QSignalSpy busySpy(&controller, &AppController::busyChanged);
    controller.setConfirmOnClose(true);
    controller.setQuitDialogAvailable(true);
    QSignalSpy textSpy(&controller, &AppController::quitTextChanged);

    const QString dialogPath = QFINDTESTDATA("../qml/QuitConfirmDialog.qml");
    QVERIFY(!dialogPath.isEmpty());
    QQmlEngine engine;
    engine.rootContext()->setContextProperty(QStringLiteral("appController"), &controller);
    QQmlComponent component(&engine);
    component.setData(R"qml(
        import QtQuick
        Window {
            width: 800
            height: 600
            visible: true
            QuitConfirmDialog { controller: appController }
        }
    )qml", QUrl::fromLocalFile(dialogPath).resolved(QUrl(QStringLiteral("tst_quit_dialog.qml"))));
    QVERIFY2(component.isReady(), qPrintable(component.errorString()));
    QScopedPointer<QObject> root(component.create());
    QVERIFY2(root, qPrintable(component.errorString()));
    auto *dialog = root->findChild<QObject *>(QStringLiteral("quitConfirmDialog"));
    QVERIFY(dialog);
    auto *label = dialog->findChild<QObject *>(QStringLiteral("quitDescriptionLabel"));
    QVERIFY(label);
    controller.requestClose();
    QTRY_VERIFY(dialog->property("opened").toBool());
    QCOMPARE(label->property("text").toString(), controller.quitDescription());

    QVERIFY2(controller.quitDescription().contains(QStringLiteral("确定要退出启动器吗？")),
             qPrintable(controller.quitDescription()));
    bool cancelled = false;
    const QString task = controller.registerCancelable(QStringLiteral("auth"), QString(),
                                                       [&cancelled] { cancelled = true; });
    QCOMPARE(label->property("text").toString(), controller.quitDescription());
    QVERIFY2(controller.busySummary().contains(QStringLiteral("微软登录")), qPrintable(controller.busySummary()));

    busySpy.clear();
    textSpy.clear();
    QVERIFY2(i18n::selectLanguage(QStringLiteral("en_US"), &error), qPrintable(error));
    QCOMPARE(textSpy.count(), 1);
    QCOMPARE(busySpy.count(), 0);
    QCOMPARE(controller.activeTaskCount(), 1);
    QVERIFY(!cancelled);
    QVERIFY(dialog->property("opened").toBool());
    QCOMPARE(label->property("text").toString(), controller.quitDescription());
    QVERIFY2(controller.quitDescription().contains(QStringLiteral("Quit the launcher?")),
             qPrintable(controller.quitDescription()));
    QVERIFY2(controller.busySummary().contains(QStringLiteral("Microsoft sign-in")),
             qPrintable(controller.busySummary()));

    controller.removeCancelable(task);
    QCOMPARE(label->property("text").toString(), controller.quitDescription());
    QVERIFY(!label->property("text").toString().contains(QStringLiteral("Microsoft sign-in")));
    QVERIFY2(i18n::selectLanguage(QStringLiteral("zh_CN"), &error), qPrintable(error));
    QCOMPARE(label->property("text").toString(), controller.quitDescription());
    controller.cancelClose();
    QVERIFY2(controller.quitDescription().contains(QStringLiteral("确定要退出启动器吗？")),
             qPrintable(controller.quitDescription()));
}

void I18nTests::messageRendersKeyedAndRawText()
{
    // 对外不提供 QString 隐式转换，避免新类型在 QML/旧接口中被隐式当作已翻译文本。
    static_assert(!std::is_convertible_v<i18n::Message, QString>);

    resetState();
    i18n::initialize();

    i18n::Message empty;
    QVERIFY(empty.isEmpty());
    QCOMPARE(empty.render(), QString());

    i18n::Message keyed;
    keyed = i18n::message(QStringLiteral("home.launch"));
    QVERIFY(!keyed.isEmpty());
    QCOMPARE(keyed.render(), kHomeText);
    // 字面量键重载：i18n::message("key", {参数,...})。
    QCOMPARE(i18n::message("home.launch").render(), kHomeText);
    QCOMPARE(i18n::message("home.common.remainingSeconds", {5}).render(), QStringLiteral("剩余 5 秒"));
    QVERIFY(i18n::message(static_cast<const char *>(nullptr)).isEmpty());
    // 未知键原样渲染，即使给了参数也不做占位符格式化。
    QCOMPARE(i18n::message(QStringLiteral("no.such.key"), QVariantList{7}).render(), QStringLiteral("no.such.key"));

    // 原始文本绝不查表：即使内容恰好是稳定键或含 %1/%2 也原样返回。
    const i18n::Message rawKey = i18n::Message::raw(QStringLiteral("home.launch"));
    QVERIFY(!rawKey.isEmpty());
    QCOMPARE(rawKey.render(), QStringLiteral("home.launch"));
    const i18n::Message rawPlaceholder = i18n::Message::raw(QStringLiteral("home.launch %1 %2"));
    QCOMPARE(rawPlaceholder.render(), QStringLiteral("home.launch %1 %2"));
    QVERIFY(i18n::Message::raw(QString()).isEmpty());

    const i18n::Message seconds = i18n::message(QStringLiteral("home.common.remainingSeconds"), QVariantList{7});
    QCOMPARE(seconds.render(), QStringLiteral("剩余 7 秒"));
    const i18n::Message copy = seconds;
    QCOMPARE(copy.render(), QStringLiteral("剩余 7 秒"));

    QString error;
    QVERIFY2(i18n::selectLanguage(QStringLiteral("en_US"), &error), qPrintable(error));
    // 已保存的消息按当前语言重新渲染；原始文本保持原样。
    QCOMPARE(keyed.render(), QStringLiteral("Launch Game"));
    QCOMPARE(seconds.render(), QStringLiteral("7 seconds remaining"));
    QCOMPARE(copy.render(), QStringLiteral("7 seconds remaining"));
    QCOMPARE(rawKey.render(), QStringLiteral("home.launch"));
    QCOMPARE(rawPlaceholder.render(), QStringLiteral("home.launch %1 %2"));

    i18n::Message cleared = seconds;
    cleared.clear();
    QVERIFY(cleared.isEmpty());
    QCOMPARE(cleared.render(), QString());

    QVERIFY2(i18n::selectLanguage(QStringLiteral("zh_CN"), &error), qPrintable(error));
    QCOMPARE(keyed.render(), kHomeText);
}

void I18nTests::setLanguageDoesNotBroadcastTwiceAfterError()
{
    resetState();
    i18n::initialize();

    I18n context;
    QSignalSpy spy(&context, &I18n::languageChanged);

    // 先失败一次：记下错误并广播一次，语言仍为简中。
    QVERIFY(!context.setLanguage(QStringLiteral("xx_YY")));
    QVERIFY(!context.lastError().isEmpty());
    QCOMPARE(spy.count(), 1);
    QCOMPARE(i18n::language(), QStringLiteral("zh_CN"));

    // 之前出错后切换成功：核心切换已广播一次，不能因清空旧错误再补发一次。
    spy.clear();
    QVERIFY2(context.setLanguage(QStringLiteral("en_US")), qPrintable(context.lastError()));
    QVERIFY(context.lastError().isEmpty());
    QCOMPARE(spy.count(), 1);
    QCOMPARE(i18n::language(), QStringLiteral("en_US"));
    QCOMPARE(i18n::text("home.launch"), QStringLiteral("Launch Game"));

    // 无旧错误且语言/覆盖表未变（同一语言重选）时保持不广播。
    spy.clear();
    QVERIFY(context.setLanguage(QStringLiteral("en_US")));
    QCOMPARE(spy.count(), 0);

    QVERIFY(context.setLanguage(QStringLiteral("zh_CN")));
    QCOMPARE(i18n::language(), QStringLiteral("zh_CN"));
}

void I18nTests::selectionSymlinkIsNeverOverwritten()
{
    resetState();
    i18n::initialize();
    QVERIFY2(writeLangFile(QStringLiteral("ja_JP"), QMap<QString, QString>{{kHomeKey, kJaHomeText}}, QStringList()),
             "写入 ja_JP.lang 失败");

    const QString appData = QStandardPaths::writableLocation(QStandardPaths::AppDataLocation);
    const QString selectionPath = appData + QStringLiteral("/language.txt");
    const QString targetPath = m_homePath + QStringLiteral("/outside-selection.txt");
    QVERIFY2(writeTextFile(targetPath, QStringLiteral("zh_CN\n")), "写入链接目标失败");
    QFile::remove(selectionPath);
    QVERIFY2(QFile::link(targetPath, selectionPath), "无法创建 language.txt 符号链接");
    QVERIFY(QFileInfo(selectionPath).isSymLink());

    QString error;
    QVERIFY2(!i18n::selectLanguage(QStringLiteral("ja_JP"), &error), "language.txt 是符号链接时必须拒绝覆写");
    QVERIFY2(!error.isEmpty(), "拒绝覆写时应给出错误说明");
    QCOMPARE(i18n::language(), QStringLiteral("zh_CN"));
    QVERIFY2(QFileInfo(selectionPath).isSymLink(), "拒绝后符号链接应保持原样");
    QVERIFY2(i18n::selectedLanguage() != QStringLiteral("ja_JP"), "符号链接不得被当作有效保存选择");
    QFile target(targetPath);
    QVERIFY(target.open(QIODevice::ReadOnly));
    QCOMPARE(target.readAll(), QByteArray("zh_CN\n"));
    target.close();

    // 失败原因按稳定键保存，界面语言切换后可用 lastErrorKey/lastErrorArgs 重译。
    QCOMPARE(i18n::lastErrorKey(), QStringLiteral("language.error.save"));
    QCOMPARE(i18n::lastErrorArgs().size(), 1);
    QVERIFY(!i18n::lastErrorArgs().first().isEmpty());
}

void I18nTests::atomicSaveFailureKeepsLanguage()
{
    resetState();
    i18n::initialize();
    QVERIFY2(writeLangFile(QStringLiteral("ja_JP"), QMap<QString, QString>{{kHomeKey, kJaHomeText}}, QStringList()),
             "写入 ja_JP.lang 失败");
    QString error;
    QVERIFY2(i18n::selectLanguage(QStringLiteral("ja_JP"), &error), qPrintable(error));
    QCOMPARE(i18n::language(), QStringLiteral("ja_JP"));
    QCOMPARE(i18n::text("home.launch"), kJaHomeText);

    // 制造原子保存失败：language.txt 被目录占用，QSaveFile 无法落盘。
    const QString appData = QStandardPaths::writableLocation(QStandardPaths::AppDataLocation);
    const QString selectionPath = appData + QStringLiteral("/language.txt");
    QVERIFY(QFile::remove(selectionPath));
    QVERIFY(QDir().mkpath(selectionPath));

    error.clear();
    QVERIFY2(!i18n::selectLanguage(QStringLiteral("zh_CN"), &error), "保存失败时不得报告成功");
    QVERIFY2(!error.isEmpty(), "保存失败时应给出错误说明");
    // 语言与生效文案保持不变，原路径也未被破坏。
    QCOMPARE(i18n::language(), QStringLiteral("ja_JP"));
    QCOMPARE(i18n::text("home.launch"), kJaHomeText);
    QVERIFY2(QFileInfo(selectionPath).isDir(), "保存失败不得破坏原路径");
    QCOMPARE(i18n::lastErrorKey(), QStringLiteral("language.error.save"));
}

void I18nTests::cancelableMessageRetranslatesQuitDescription()
{
    resetState();
    const QMap<QString, QString> englishOverrides{
        {QStringLiteral("app.quit.title"), QStringLiteral("Quit the launcher?")},
        {QStringLiteral("app.task_kind.mods_prerequisites"), QStringLiteral("Mod prerequisites")},
        {QStringLiteral("app.task_kind.microsoft_sign_in"), QStringLiteral("Microsoft sign-in")},
        {QStringLiteral("mods.controller.java.version_label"), QStringLiteral("Java %1 (%2)")},
    };
    QVERIFY2(writeLangFile(QStringLiteral("en_US"), englishOverrides, QStringList()), "写入外置 en_US.lang 失败");
    QString error;
    QVERIFY2(i18n::selectLanguage(QStringLiteral("zh_CN"), &error), qPrintable(error));

    AppController controller(m_homePath + QStringLiteral("/quit.json"));
    controller.setPersistConfirmOnClose(false);
    QSignalSpy textSpy(&controller, &AppController::quitTextChanged);

    // 真实动态标签含 %2（Java %1（%2））：以稳定键 + 原始参数保存，读取时才渲染。
    const QString modsTask = controller.registerCancelableMessage(
        QStringLiteral("mods"),
        i18n::message(QStringLiteral("mods.controller.java.version_label"),
                      QVariantList{QStringLiteral("17"), QStringLiteral("17.0.9")}),
        [] {});
    QVERIFY(!modsTask.isEmpty());
    // 旧入口的 label 作为原始文本直通：即使内容恰好是稳定键也不翻译。
    controller.registerCancelable(QStringLiteral("auth"), QStringLiteral("home.launch"), [] {});
    // 原始文本消息同样直通：%1 不被替换，键不被查表。
    controller.registerCancelableMessage(QStringLiteral("install"),
                                         i18n::Message::raw(QStringLiteral("raw %1 home.launch")), [] {});

    const QString before = controller.busySummary();
    QVERIFY2(before.contains(QStringLiteral("模组前置库（Java 17（17.0.9））")), qPrintable(before));
    QVERIFY2(before.contains(QStringLiteral("微软登录（home.launch）")), qPrintable(before));
    QVERIFY2(before.contains(QStringLiteral("raw %1 home.launch")), qPrintable(before));
    QVERIFY2(controller.quitDescription().contains(QStringLiteral("确定要退出启动器吗？")),
             qPrintable(controller.quitDescription()));
    QVERIFY2(controller.quitDescription().contains(QStringLiteral("以下任务正在进行：")),
             qPrintable(controller.quitDescription()));

    textSpy.clear();
    QVERIFY2(i18n::selectLanguage(QStringLiteral("en_US"), &error), qPrintable(error));
    QCOMPARE(textSpy.count(), 1);

    const QString after = controller.busySummary();
    QVERIFY2(after.contains(QStringLiteral("Mod prerequisites(Java 17 (17.0.9))")), qPrintable(after));
    QVERIFY2(after.contains(QStringLiteral("Microsoft sign-in(home.launch)")), qPrintable(after));
    QVERIFY2(after.contains(QStringLiteral("raw %1 home.launch")), qPrintable(after));
    QVERIFY2(controller.quitDescription().contains(QStringLiteral("Quit the launcher?")),
             qPrintable(controller.quitDescription()));
    QVERIFY2(controller.quitDescription().contains(QStringLiteral("The following tasks are in progress")),
             qPrintable(controller.quitDescription()));
    QVERIFY2(!controller.quitDescription().contains(QStringLiteral("以下任务正在进行")),
             qPrintable(controller.quitDescription()));

    QVERIFY2(i18n::selectLanguage(QStringLiteral("zh_CN"), &error), qPrintable(error));
    const QString back = controller.busySummary();
    QVERIFY2(back.contains(QStringLiteral("模组前置库（Java 17（17.0.9））")), qPrintable(back));
    QVERIFY2(controller.quitDescription().contains(QStringLiteral("确定要退出启动器吗？")),
             qPrintable(controller.quitDescription()));
}

int main(int argc, char **argv)
{
    if (qEnvironmentVariableIsSet(kChildEnv)) return runChildProbe(argc, argv);

    // 隔离：离屏、软件渲染、临时 HOME/XDG 与唯一应用名，不触碰真实用户数据；必须在 QGuiApplication 之前设置。
    qputenv("QT_QPA_PLATFORM", "offscreen");
    qputenv("QT_QUICK_BACKEND", "software");
    // 固定系统语言为简体中文，避免宿主 LC_MESSAGES=C 使“系统默认”落到 en_US。
    qputenv("LC_ALL", "zh_CN.UTF-8");
    QStandardPaths::setTestModeEnabled(true);
    QScopedPointer<QTemporaryDir> home(new QTemporaryDir);
    if (!home->isValid()) {
        fprintf(stderr, "tst_i18n: 无法创建临时 HOME\n");
        return 2;
    }
    const QString homePath = home->path();
    if (!QDir().mkpath(homePath + QStringLiteral("/share")) || !QDir().mkpath(homePath + QStringLiteral("/config"))
        || !QDir().mkpath(homePath + QStringLiteral("/cache")) || !QDir().mkpath(homePath + QStringLiteral("/state"))) {
        fprintf(stderr, "tst_i18n: 无法初始化临时 XDG 目录\n");
        return 2;
    }
    qputenv("HOME", homePath.toUtf8());
    qputenv("XDG_DATA_HOME", (homePath + QStringLiteral("/share")).toUtf8());
    qputenv("XDG_CONFIG_HOME", (homePath + QStringLiteral("/config")).toUtf8());
    qputenv("XDG_CACHE_HOME", (homePath + QStringLiteral("/cache")).toUtf8());
    qputenv("XDG_STATE_HOME", (homePath + QStringLiteral("/state")).toUtf8());

    QGuiApplication app(argc, argv);
    const QString appName = QStringLiteral("tst_i18n_%1").arg(QCoreApplication::applicationPid());
    QCoreApplication::setApplicationName(appName);

    I18nTests tests;
    tests.setHomePath(homePath);
    tests.setAppName(appName);
    const int rc = QTest::qExec(&tests, argc, argv);

    const QString appData = QStandardPaths::writableLocation(QStandardPaths::AppDataLocation);
    if (!appData.isEmpty()) QDir(appData).removeRecursively();
    return rc;
}

#include "tst_i18n.moc"
