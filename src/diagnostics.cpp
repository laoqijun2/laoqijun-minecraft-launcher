#include "diagnostics.h"
#include "i18n.h"
#include "launch.h"

#include <QDir>
#include <QFile>
#include <QFileInfo>
#include <QDateTime>
#include <QRegularExpression>
#include <QStandardPaths>

namespace diagnostics {
namespace {
constexpr qint64 kMaxLogBytes = 256 * 1024;

QString sanitize(const QString &text)
{
    // 先按项目统一脱敏，再剔除可能出现的查询参数、长十六进制/Base64 串与设备码样式。
    QString out = redactSecrets(text);
    out.replace(QRegularExpression(QStringLiteral(R"([?&](?:code|device_code|user_code|access_token|refresh_token|id_token|otc|state|code_verifier)=[^\s&"']*)")),
                i18n::text("app.diagnostics.redact.query"));
    out.replace(QRegularExpression(QStringLiteral(R"(\b[A-Z0-9]{4,6}-[A-Z0-9]{4,6}\b)")),
                i18n::text("app.diagnostics.redact.device_code"));
    out.replace(QRegularExpression(QStringLiteral(R"(\b[A-Za-z0-9._~+/=-]{40,}\b)")),
                i18n::text("app.diagnostics.redact.credential"));
    out.remove(QChar('\r'));
    out.replace(QChar('\n'), QStringLiteral(" "));
    if (out.size() > 400) out.truncate(400);
    return out;
}

QString resolvePath()
{
    auto base = QStandardPaths::writableLocation(QStandardPaths::AppDataLocation);
    if (base.isEmpty()) base = QDir::home().filePath(QStringLiteral(".local-launcher"));
    return QDir(base).filePath(QStringLiteral("diagnostics.log"));
}
} // namespace

QString logPath()
{
    return resolvePath();
}

void append(const QString &stage, const QString &detail)
{
    const QString path = resolvePath();
    QDir().mkpath(QFileInfo(path).absolutePath());
    QFile file(path);
    const bool existed = file.exists();
    if (!file.open(QIODevice::Append | QIODevice::Text)) return;
#if defined(Q_OS_UNIX)
    // 仅当前用户可读可写；已有文件权限过宽时不收紧也不扩大。
    if (!existed) file.setPermissions(QFileDevice::ReadOwner | QFileDevice::WriteOwner);
#endif
    const QString line = QDateTime::currentDateTime().toString(Qt::ISODate)
        + QStringLiteral(" | ") + sanitize(stage)
        + (detail.isEmpty() ? QString()
                                         : QStringLiteral(" | ") + sanitize(detail))
        + QStringLiteral("\n");
    const auto bytes = line.toUtf8();
    if (file.write(bytes) != bytes.size()) return;
    file.close();
    if (QFileInfo(path).size() > kMaxLogBytes) {
        QFile read(path);
        if (read.open(QIODevice::ReadOnly)) {
            const auto lines = QString::fromUtf8(read.readAll()).split('\n');
            read.close();
            QFile rewrite(path);
            if (rewrite.open(QIODevice::WriteOnly | QIODevice::Truncate)) {
                const auto tail = lines.mid(qMax(0, lines.size() - 200)).join('\n') + '\n';
                rewrite.write(tail.toUtf8());
            }
        }
    }
}

QString recentText(int maxLines)
{
    QFile file(resolvePath());
    if (!file.open(QIODevice::ReadOnly | QIODevice::Text)) return {};
    const auto lines = QString::fromUtf8(file.readAll()).split('\n');
    const int start = qMax(0, lines.size() - qMax(1, maxLines));
    return lines.mid(start).join('\n').trimmed();
}

void clear()
{
    QFile::remove(resolvePath());
}
} // namespace diagnostics
