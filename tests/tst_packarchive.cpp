#include "packarchive.h"
#include "packtypes.h"

#include <QtTest>
#include <QCryptographicHash>
#include <QDir>
#include <QDirIterator>
#include <QFile>
#include <QFileInfo>
#include <QJsonDocument>
#include <QJsonObject>
#include <QTemporaryDir>

#include <archive.h>
#include <archive_entry.h>

#if defined(Q_OS_LINUX)
#include <langinfo.h>
#include <locale.h>
#endif


namespace {

void put(const QString &path, const QByteArray &data)
{
    QVERIFY(QDir().mkpath(QFileInfo(path).absolutePath()));
    QFile file(path);
    QVERIFY(file.open(QIODevice::WriteOnly));
    QCOMPARE(file.write(data), data.size());
}

QByteArray content(const QString &path)
{
    QFile file(path);
    return file.open(QIODevice::ReadOnly) ? file.readAll() : QByteArray();
}

QStringList entriesOf(const QString &dir)
{
    return QDir(dir).entryList(QDir::AllEntries | QDir::Hidden | QDir::System
                               | QDir::NoDotAndDotDot, QDir::Name);
}

QChar backslash() { return QChar(0x5c); }
QChar newline() { return QChar(0x0a); }

// 测试辅助写 7z / tar 时也要保证中文路径按 UTF-8 处理，和被测代码相互独立。
#if defined(Q_OS_LINUX)
class Utf8Scope {
public:
    Utf8Scope()
    {
        locale_t loc = newlocale(LC_CTYPE_MASK, "C.UTF-8", nullptr);
        if (!loc) loc = newlocale(LC_CTYPE_MASK, "C.utf8", nullptr);
        if (!loc) loc = newlocale(LC_CTYPE_MASK, "en_US.UTF-8", nullptr);
        if (loc) { old = uselocale(loc); active = loc; }
    }
    ~Utf8Scope()
    {
        if (active) { uselocale(old); freelocale(active); }
    }
private:
    locale_t active = nullptr;
    locale_t old = nullptr;
};

// 临时把当前线程的 LC_CTYPE 设为 C，验证解压在 C locale 下仍能读出中文路径。
class CLocaleScope {
public:
    CLocaleScope()
    {
        const char *current = setlocale(LC_CTYPE, nullptr);
        if (current) saved = QByteArray(current);
        setlocale(LC_CTYPE, "C");
    }
    ~CLocaleScope()
    {
        if (!saved.isEmpty()) setlocale(LC_CTYPE, saved.constData());
    }
private:
    QByteArray saved;
};
#else
class Utf8Scope {};
#endif

// 用 libarchive 写 7z（LZMA2）或 tar，作为解压测试的外部输入。
bool writeEntries(const QString &path, int format, const QList<QPair<QString, QByteArray>> &files)
{
    Utf8Scope scope;
    archive *writer = archive_write_new();
    if (!writer) return false;
    bool ok = true;
    if (format == 7) {
        ok = archive_write_set_format_7zip(writer) == ARCHIVE_OK
            && archive_write_set_options(writer, "compression=lzma2") == ARCHIVE_OK;
    } else {
        ok = archive_write_set_format_pax_restricted(writer) == ARCHIVE_OK;
    }
#if defined(Q_OS_WIN)
    if (ok) ok = archive_write_open_filename_w(writer, path.toStdWString().c_str()) == ARCHIVE_OK;
#else
    if (ok) ok = archive_write_open_filename(writer, QFile::encodeName(path).constData()) == ARCHIVE_OK;
#endif
    if (!ok) { archive_write_free(writer); return false; }
    for (const auto &pair : files) {
        const QByteArray name = pair.first.toUtf8();
        archive_entry *entry = archive_entry_new();
        archive_entry_set_pathname_utf8(entry, name.constData());
        archive_entry_set_filetype(entry, AE_IFREG);
        archive_entry_set_size(entry, pair.second.size());
        archive_entry_set_perm(entry, 0644);
        archive_entry_set_mtime(entry, 1700000000, 0);
        if (archive_write_header(writer, entry) != ARCHIVE_OK) {
            archive_entry_free(entry);
            ok = false;
            break;
        }
        if (!pair.second.isEmpty()
            && archive_write_data(writer, pair.second.constData(), size_t(pair.second.size()))
                   != la_ssize_t(pair.second.size())) {
            archive_entry_free(entry);
            ok = false;
            break;
        }
        archive_entry_free(entry);
    }
    if (ok && archive_write_close(writer) != ARCHIVE_OK) ok = false;
    archive_write_free(writer);
    return ok;
}

bool write7z(const QString &path, const QList<QPair<QString, QByteArray>> &files)
{
    return writeEntries(path, 7, files);
}

bool writeTar(const QString &path, const QList<QPair<QString, QByteArray>> &files)
{
    return writeEntries(path, 0, files);
}

// ---------- 手写最小 zip（stored），用来构造穿越、链接、重复、越界声明等样例 ----------

void put16(QByteArray &out, quint16 value)
{
    out.append(char(value & 0xff));
    out.append(char((value >> 8) & 0xff));
}

void put32(QByteArray &out, quint32 value)
{
    for (int i = 0; i < 4; ++i) out.append(char((value >> (8 * i)) & 0xff));
}

quint32 crc32Of(const QByteArray &bytes)
{
    quint32 crc = 0xffffffffu;
    for (char raw : bytes) {
        crc ^= quint8(raw);
        for (int bit = 0; bit < 8; ++bit) crc = (crc >> 1) ^ (0xedb88320u & (0u - (crc & 1u)));
    }
    return ~crc;
}

struct RawEntry {
    QByteArray name;
    QByteArray data;
    quint32 mode = 0100644;
    bool hasDeclaredSize = false;
    quint32 declaredSize = 0;
};

RawEntry rawFile(const QString &name, const QByteArray &data, quint32 mode = 0100644)
{
    RawEntry entry;
    entry.name = name.toUtf8();
    entry.data = data;
    entry.mode = mode;
    return entry;
}

RawEntry rawDir(const QString &name)
{
    RawEntry entry;
    entry.name = (name + QLatin1Char('/')).toUtf8();
    entry.mode = 040755;
    return entry;
}

RawEntry rawSymlink(const QString &name, const QString &target)
{
    RawEntry entry;
    entry.name = name.toUtf8();
    entry.data = target.toUtf8();
    entry.mode = 0120777;
    return entry;
}

QByteArray buildZip(const QList<RawEntry> &entries)
{
    QByteArray out;
    QByteArray central;
    for (const RawEntry &entry : entries) {
        const quint32 localOffset = quint32(out.size());
        const quint32 size = entry.hasDeclaredSize ? entry.declaredSize : quint32(entry.data.size());
        const quint32 crc = crc32Of(entry.data);
        put32(out, 0x04034b50u);
        put16(out, 20);
        put16(out, 0x0800);
        put16(out, 0);
        put16(out, 0);
        put16(out, 0);
        put32(out, crc);
        put32(out, quint32(entry.data.size()));
        put32(out, size);
        put16(out, quint16(entry.name.size()));
        put16(out, 0);
        out.append(entry.name);
        out.append(entry.data);
        put32(central, 0x02014b50u);
        put16(central, 0x031e);
        put16(central, 20);
        put16(central, 0x0800);
        put16(central, 0);
        put16(central, 0);
        put16(central, 0);
        put32(central, crc);
        put32(central, quint32(entry.data.size()));
        put32(central, size);
        put16(central, quint16(entry.name.size()));
        put16(central, 0);
        put16(central, 0);
        put16(central, 0);
        put16(central, 0);
        put32(central, entry.mode << 16);
        put32(central, localOffset);
        central.append(entry.name);
    }
    const quint32 centralOffset = quint32(out.size());
    out.append(central);
    put32(out, 0x06054b50u);
    put16(out, 0);
    put16(out, 0);
    put16(out, quint16(entries.size()));
    put16(out, quint16(entries.size()));
    put32(out, quint32(central.size()));
    put32(out, centralOffset);
    put16(out, 0);
    return out;
}

void writeZip(const QString &path, const QList<RawEntry> &entries)
{
    put(path, buildZip(entries));
}

QStringList linesOf(const QByteArray &bytes)
{
    QStringList lines = QString::fromUtf8(bytes).split(newline());
    while (!lines.isEmpty() && lines.last().isEmpty()) lines.removeLast();
    return lines;
}

QString valueOf(const QByteArray &bytes, const QString &key)
{
    for (const QString &line : linesOf(bytes)) {
        if (line.startsWith(key + QLatin1Char('='))) return line.mid(key.size() + 1);
    }
    return QStringLiteral("__missing__");
}

QString unescapeDescription(const QString &text)
{
    QString out;
    for (int i = 0; i < text.size(); ++i) {
        const QChar ch = text.at(i);
        if (ch == backslash() && i + 1 < text.size()) {
            const QChar next = text.at(i + 1);
            if (next == QLatin1Char('n')) { out += newline(); ++i; continue; }
            if (next == backslash()) { out += backslash(); ++i; continue; }
        }
        out += ch;
    }
    return out;
}

packs::Manifest baseManifest()
{
    packs::Manifest manifest;
    manifest.name = QStringLiteral("游乐场");
    manifest.icon = QStringLiteral("applications-games");
    manifest.version = QStringLiteral("2.1.0");
    manifest.minecraft = QStringLiteral("1.20.1");
    manifest.loader = QStringLiteral("fabric");
    manifest.loaderVersion = QStringLiteral("0.15.0");
    manifest.description = QStringLiteral("第一行") + newline() + QStringLiteral("第二行") + backslash()
        + QStringLiteral("反斜杠") + newline() + QStringLiteral("第三行");
    return manifest;
}

packs::File remoteMod(const QString &platform, const QString &project, const QString &version,
                      const QString &path, const QString &title)
{
    packs::File file;
    file.platform = platform;
    file.projectId = project;
    file.versionId = version;
    file.path = path;
    file.title = title;
    return file;
}

QString sha256Of(const QByteArray &data)
{
    return QString::fromLatin1(QCryptographicHash::hash(data, QCryptographicHash::Sha256).toHex());
}

packs::File componentEntry(const QString &path, const QString &kind)
{
    packs::File file;
    file.path = path;
    file.componentKind = kind;
    return file;
}

void writeInstanceBase(const QString &root)
{
    put(root + "/config/配置.txt", "配置内容");
    QVERIFY(QDir().mkpath(root + "/config/empty"));
    put(root + "/config/debug.log", "cfglog");
    put(root + "/config/keep.json", "{}");
    put(root + "/saves/world/level.dat", "private");
    put(root + "/mods/local.jar", "local-bytes");
    put(root + "/mods/remote.jar", "remote-bytes");
    put(root + "/logs/latest.log", "log");
    put(root + "/crash-reports/crash.txt", "crash");
    put(root + "/.launcher/pack.json", "pack-meta");
    put(root + "/accounts.json", "secret-account");
    put(root + "/launcher_accounts.json", "secret-account2");
    put(root + "/credentials/token.txt", "secret-token");
    put(root + "/tokens/refresh.txt", "secret-refresh");
    put(root + "/auth.json", "secret-auth");
    put(root + "/audit.log", "log");
}

} // namespace

class PackArchiveTests : public QObject {
    Q_OBJECT

private slots:
    void safePathRules();
    void unpackZipAnd7zByContent();
    void unpackReadsChineseUnderCLocale();
    void unpackRejectsUnsafePaths();
    void unpackRejectsLinks();
    void unpackRejectsDuplicatesAndConflicts();
    void unpackRejectsUnsupportedFormats();
    void unpackCleansUpAfterLaterFailure();
    void unpackEnforcesLimits();
    void unpackCancellation();
    void copyFileCopiesAndCreatesParents();
    void copyFileRefusesOverwriteAndLinks();
    void copyFileCancellationLeavesNothing();
    void writeLqjLayoutRoundTrip();
    void writeLqjSelectedRemoteModInDirectory();
    void writeLqjSelfExclusionAndAtomicity();
    void writeLqjRejectsUnsafeSelectionsAndManifest();
    void writeLqjEmptySelectionAndDataDirectory();
    void writeLqjRoundTripsThroughParse();
    void writeLqjRoundTripsWithoutRemoteMods();
    void exportablePathRules();
    void writeLqjComponentsRoundTrip();
    void writeLqjComponentGuards();
    void writeLqjReplacementAndCoreGuards();
};

void PackArchiveTests::safePathRules()
{
    QVERIFY(packs::safePath(QStringLiteral("mods/a.jar")));
    QVERIFY(packs::safePath(QStringLiteral("中文/文件.txt")));
    QVERIFY(packs::safePath(QStringLiteral("config/.hidden")));
    QVERIFY(packs::safePath(QStringLiteral("saves/world/level.dat")));
    QVERIFY(packs::safePath(QStringLiteral("mods/a..b.jar")));
    QVERIFY(packs::safePath(QStringLiteral("mods/foo (1).jar")));
    QVERIFY(packs::safePath(QStringLiteral("mods/Mod-1.2.3+mc1.20.1.jar")));

    const QStringList bad = {
        QString(),
        QStringLiteral("/etc/passwd"),
        QStringLiteral("../x"),
        QStringLiteral("a/../b"),
        QStringLiteral("a/.."),
        QStringLiteral(".."),
        QStringLiteral("."),
        QStringLiteral("./a"),
        QStringLiteral("a/./b"),
        QStringLiteral("a//b"),
        QStringLiteral("a/"),
        QStringLiteral("a\\b"),
        QStringLiteral("C:/x"),
        QStringLiteral("c:x"),
        QStringLiteral("a:b"),
        QStringLiteral("mods/CON"),
        QStringLiteral("mods/con.txt"),
        QStringLiteral("mods/NUL.jar"),
        QStringLiteral("mods/a."),
        QStringLiteral("mods/a "),
        QStringLiteral("a/") + QChar(1) + QStringLiteral("b"),
        QStringLiteral("mods/a?b.jar"),
        QStringLiteral("mods/a*b.jar"),
    };
    for (const QString &path : bad)
        QVERIFY2(!packs::safePath(path), qPrintable(path));
}

void PackArchiveTests::unpackZipAnd7zByContent()
{
    QTemporaryDir temp;
    QVERIFY(temp.isValid());
    packs::Context ctx;
    QStringList messages;
    ctx.progress = [&messages](const QString &text, qint64, qint64) { messages << text; };

    // zip 内容故意用 .7z 扩展名：按内容识别，不看扩展名。
    const QString zipPath = temp.filePath("actually-zip.7z");
    writeZip(zipPath, {rawDir(QStringLiteral("中文")),
                       rawFile(QStringLiteral("中文/文件.txt"), QStringLiteral("你好").toUtf8()),
                       rawFile(QStringLiteral("run.sh"), QByteArray("#!/bin/sh\n"), 0100755),
                       rawFile(QStringLiteral("empty.bin"), QByteArray())});
    const QString dest1 = temp.filePath("dest1");
    QString error = QStringLiteral("sentinel");
    QVERIFY2(packs::unpack(zipPath, dest1, ctx, &error), qPrintable(error));
    QVERIFY(error.isEmpty());
    QCOMPARE(content(dest1 + QStringLiteral("/中文/文件.txt")), QStringLiteral("你好").toUtf8());
    QCOMPARE(content(dest1 + QStringLiteral("/run.sh")), QByteArray("#!/bin/sh\n"));
    QVERIFY(QFileInfo(dest1 + QStringLiteral("/empty.bin")).isFile());
    QCOMPARE(QFileInfo(dest1 + QStringLiteral("/empty.bin")).size(), qint64(0));
    QVERIFY(QFileInfo(dest1 + QStringLiteral("/run.sh")).permissions() & QFileDevice::ExeOwner);
    QVERIFY(QFileInfo(dest1 + QStringLiteral("/中文")).isDir());
    QVERIFY(!messages.isEmpty());
    QVERIFY(messages.join(QLatin1Char(' ')).contains(QStringLiteral("解压")));

    // 7z 内容用 .zip 扩展名。
    const QString sevenPath = temp.filePath("actually-7z.zip");
    QVERIFY(write7z(sevenPath, {{QStringLiteral("中文/数据.txt"), QStringLiteral("七z内容").toUtf8()},
                                {QStringLiteral("a/b/c.txt"), QByteArray("nested")}}));
    const QString dest2 = temp.filePath("dest2");
    error = QStringLiteral("sentinel");
    QVERIFY2(packs::unpack(sevenPath, dest2, ctx, &error), qPrintable(error));
    QCOMPARE(content(dest2 + QStringLiteral("/中文/数据.txt")), QStringLiteral("七z内容").toUtf8());
    QCOMPARE(content(dest2 + QStringLiteral("/a/b/c.txt")), QByteArray("nested"));

    // mrpack 就是普通 zip：用 .mrpack 扩展名，且不按扩展名拒绝其它名字。
    const QString mrpack = temp.filePath("pack.mrpack");
    writeZip(mrpack, {rawFile(QStringLiteral("modrinth.index.json"), QByteArray("{\"formatVersion\":1}")),
                      rawFile(QStringLiteral("overrides/config/a.toml"), QByteArray("abc"))});
    const QString dest3 = temp.filePath("dest3");
    QVERIFY2(packs::unpack(mrpack, dest3, ctx, &error), qPrintable(error));
    QCOMPARE(content(dest3 + QStringLiteral("/modrinth.index.json")), QByteArray("{\"formatVersion\":1}"));
    QCOMPARE(content(dest3 + QStringLiteral("/overrides/config/a.toml")), QByteArray("abc"));

    // 空 zip 是合法压缩包：解压成功且什么都不写。
    const QString emptyZip = temp.filePath("empty.zip");
    writeZip(emptyZip, {});
    const QString dest4 = temp.filePath("dest4");
    QVERIFY2(packs::unpack(emptyZip, dest4, ctx, &error), qPrintable(error));
    QVERIFY(entriesOf(dest4).isEmpty());

    // 目标目录已有内容时拒绝，不覆盖已有文件。
    const QString dest5 = temp.filePath("dest5");
    put(dest5 + QStringLiteral("/existing.txt"), "keep");
    QVERIFY(!packs::unpack(zipPath, dest5, ctx, &error));
    QVERIFY(error.contains(QStringLiteral("必须为空")));
    QCOMPARE(content(dest5 + QStringLiteral("/existing.txt")), QByteArray("keep"));
}

void PackArchiveTests::unpackReadsChineseUnderCLocale()
{
#if defined(Q_OS_LINUX)
    QTemporaryDir temp;
    QVERIFY(temp.isValid());
    const QString sevenPath = temp.filePath("locale.7z");
    QVERIFY(write7z(sevenPath, {{QStringLiteral("目录/中文.txt"), QByteArray("seven")}}));
    const QString zipPath = temp.filePath("locale.zip");
    writeZip(zipPath, {rawFile(QStringLiteral("目录/中文.zip.txt"), QByteArray("zip"))});

    CLocaleScope cLocale;
    packs::Context ctx;
    QString error;
    const QString dest1 = temp.filePath("c-dest1");
    QVERIFY2(packs::unpack(sevenPath, dest1, ctx, &error), qPrintable(error));
    QCOMPARE(content(dest1 + QStringLiteral("/目录/中文.txt")), QByteArray("seven"));
    const QString dest2 = temp.filePath("c-dest2");
    QVERIFY2(packs::unpack(zipPath, dest2, ctx, &error), qPrintable(error));
    QCOMPARE(content(dest2 + QStringLiteral("/目录/中文.zip.txt")), QByteArray("zip"));
#endif
}

void PackArchiveTests::unpackRejectsUnsafePaths()
{
    QTemporaryDir temp;
    QVERIFY(temp.isValid());
    const QStringList unsafe = {
        QStringLiteral("../evil.txt"),
        QStringLiteral("a/../b.txt"),
        QStringLiteral("/abs.txt"),
        QStringLiteral("C:/win.txt"),
        QStringLiteral("..") + QChar(0x5c) + QStringLiteral("evil.txt"),
        QStringLiteral("a//b.txt"),
        QStringLiteral("./a.txt"),
        QStringLiteral("a/./b.txt"),
        QStringLiteral("中文/../evil.txt"),
    };
    packs::Context ctx;
    int index = 0;
    for (const QString &name : unsafe) {
        const QString archive = temp.filePath(QStringLiteral("bad-%1.zip").arg(index));
        writeZip(archive, {rawFile(name, QByteArray("bad"))});
        const QString dest = temp.filePath(QStringLiteral("bad-dest-%1").arg(index));
        QString error;
        QVERIFY2(!packs::unpack(archive, dest, ctx, &error), qPrintable(name));
        QVERIFY2(error.contains(QStringLiteral("不安全")), qPrintable(name + ": " + error));
        QVERIFY2(entriesOf(dest).isEmpty(), qPrintable(name));
        QVERIFY(!QFileInfo::exists(temp.filePath(QStringLiteral("evil.txt"))));
        QVERIFY(!QFileInfo::exists(temp.filePath(QStringLiteral("abs.txt"))));
        QVERIFY(!QFileInfo::exists(temp.filePath(QStringLiteral("b.txt"))));
        ++index;
    }
}

void PackArchiveTests::unpackRejectsLinks()
{
    QTemporaryDir temp;
    QVERIFY(temp.isValid());
    const QString archive = temp.filePath("links.zip");
    writeZip(archive, {rawFile(QStringLiteral("ok.txt"), "ok"),
                       rawSymlink(QStringLiteral("link"), QStringLiteral("/etc/passwd")),
                       rawFile(QStringLiteral("after.txt"), "after")});
    const QString dest = temp.filePath("dest");
    QString error;
    QVERIFY(!packs::unpack(archive, dest, {}, &error));
    QVERIFY2(error.contains(QStringLiteral("链接")), qPrintable(error));
    QVERIFY(entriesOf(dest).isEmpty());
    QVERIFY(!QFileInfo(dest + QStringLiteral("/link")).isSymLink());
}

void PackArchiveTests::unpackRejectsDuplicatesAndConflicts()
{
    QTemporaryDir temp;
    QVERIFY(temp.isValid());
    packs::Context ctx;
    QString error;

    // 完全相同的路径
    const QString dup = temp.filePath("dup.zip");
    writeZip(dup, {rawFile(QStringLiteral("a.txt"), "1"), rawFile(QStringLiteral("a.txt"), "2")});
    QString dest = temp.filePath("dup-dest");
    QVERIFY(!packs::unpack(dup, dest, ctx, &error));
    QVERIFY2(error.contains(QStringLiteral("重复")), qPrintable(error));
    QVERIFY(entriesOf(dest).isEmpty());

    // 大小写不同但在 Windows / macOS 上会互相覆盖
    const QString caSe = temp.filePath("case.zip");
    writeZip(caSe, {rawFile(QStringLiteral("mods/A.jar"), "1"), rawFile(QStringLiteral("mods/a.jar"), "2")});
    dest = temp.filePath("case-dest");
    QVERIFY(!packs::unpack(caSe, dest, ctx, &error));
    QVERIFY2(error.contains(QStringLiteral("重复")), qPrintable(error));
    QVERIFY(entriesOf(dest).isEmpty());

    // 文件与目录同名冲突（两种先后顺序），且失败后清理已写出的文件
    const QString conflict1 = temp.filePath("conflict1.zip");
    writeZip(conflict1, {rawFile(QStringLiteral("a"), "file"), rawFile(QStringLiteral("a/b.txt"), "x")});
    dest = temp.filePath("conflict1-dest");
    QVERIFY(!packs::unpack(conflict1, dest, ctx, &error));
    QVERIFY(!error.isEmpty());
    QVERIFY(entriesOf(dest).isEmpty());

    const QString conflict2 = temp.filePath("conflict2.zip");
    writeZip(conflict2, {rawFile(QStringLiteral("a/b.txt"), "x"), rawFile(QStringLiteral("a"), "file")});
    dest = temp.filePath("conflict2-dest");
    QVERIFY(!packs::unpack(conflict2, dest, ctx, &error));
    QVERIFY(!error.isEmpty());
    QVERIFY(entriesOf(dest).isEmpty());

    // 先有目录项、再放同目录文件是合法的
    const QString fine = temp.filePath("fine.zip");
    writeZip(fine, {rawDir(QStringLiteral("d")), rawFile(QStringLiteral("d/x.txt"), "ok")});
    dest = temp.filePath("fine-dest");
    QVERIFY2(packs::unpack(fine, dest, ctx, &error), qPrintable(error));
    QCOMPARE(content(dest + QStringLiteral("/d/x.txt")), QByteArray("ok"));
}

void PackArchiveTests::unpackRejectsUnsupportedFormats()
{
    QTemporaryDir temp;
    QVERIFY(temp.isValid());
    packs::Context ctx;
    QString error;

    const QString tarPath = temp.filePath("pack.tar");
    QVERIFY(writeTar(tarPath, {{QStringLiteral("a.txt"), QByteArray("x")}}));
    QString dest = temp.filePath("tar-dest");
    QVERIFY(!packs::unpack(tarPath, dest, ctx, &error));
    QVERIFY2(error.contains(QStringLiteral("仅支持")), qPrintable(error));
    QVERIFY(entriesOf(dest).isEmpty());

    const QString tarAs7z = temp.filePath("tar-as.7z");
    QVERIFY(writeTar(tarAs7z, {{QStringLiteral("a.txt"), QByteArray("x")}}));
    dest = temp.filePath("tar-as-7z-dest");
    QVERIFY(!packs::unpack(tarAs7z, dest, ctx, &error));
    QVERIFY(entriesOf(dest).isEmpty());

    const QString garbage = temp.filePath("garbage.zip");
    put(garbage, QByteArray(2048, 'n'));
    dest = temp.filePath("garbage-dest");
    QVERIFY(!packs::unpack(garbage, dest, ctx, &error));
    QVERIFY2(error.contains(QStringLiteral("仅支持")), qPrintable(error));
    QVERIFY(entriesOf(dest).isEmpty());

    const QString empty = temp.filePath("empty.7z");
    put(empty, QByteArray());
    dest = temp.filePath("empty-dest");
    QVERIFY(!packs::unpack(empty, dest, ctx, &error));
    QVERIFY(!error.isEmpty());
    QVERIFY(entriesOf(dest).isEmpty());

    const QString missing = temp.filePath("does-not-exist.7z");
    dest = temp.filePath("missing-dest");
    QVERIFY(!packs::unpack(missing, dest, ctx, &error));
    QVERIFY(!error.isEmpty());

    // 不可以把散落文件直接解到目标目录本身之外。
    const QString outsideInside = temp.filePath("inside-target");
    QVERIFY(packs::unpack(tarPath, outsideInside, ctx, &error) == false);
}

void PackArchiveTests::unpackCleansUpAfterLaterFailure()
{
    QTemporaryDir temp;
    QVERIFY(temp.isValid());
    const QString archive = temp.filePath("late-bad.zip");
    writeZip(archive, {rawFile(QStringLiteral("ok.txt"), "1"),
                       rawFile(QStringLiteral("sub/ok2.txt"), "2"),
                       rawFile(QStringLiteral("../evil.txt"), "x")});
    const QString dest = temp.filePath("dest");
    QString error;
    QVERIFY(!packs::unpack(archive, dest, {}, &error));
    QVERIFY(!error.isEmpty());
    QVERIFY2(entriesOf(dest).isEmpty(), qPrintable(entriesOf(dest).join(',')));
    QVERIFY(!QFileInfo::exists(temp.filePath(QStringLiteral("evil.txt"))));
}

void PackArchiveTests::unpackEnforcesLimits()
{
    QTemporaryDir temp;
    QVERIFY(temp.isValid());
    packs::Context ctx;
    QString error;

    // 单文件上限
    const QString big = temp.filePath("big.zip");
    writeZip(big, {rawFile(QStringLiteral("big.bin"), QByteArray(64, 'a'))});
    packs::UnpackLimits limits;
    limits.maxEntryBytes = 32;
    QString dest = temp.filePath("limit-entry");
    QVERIFY(!packs::unpackArchive(big, dest, ctx, &error, limits));
    QVERIFY2(error.contains(QStringLiteral("过大")), qPrintable(error));
    QVERIFY(entriesOf(dest).isEmpty());

    // 解压总大小上限：第二个文件触发上限，第一个文件要被清理
    const QString total = temp.filePath("total.zip");
    writeZip(total, {rawFile(QStringLiteral("a.bin"), QByteArray(60, 'a')),
                     rawFile(QStringLiteral("b.bin"), QByteArray(60, 'b'))});
    limits = packs::UnpackLimits{};
    limits.maxEntryBytes = 1000;
    limits.maxTotalBytes = 100;
    dest = temp.filePath("limit-total");
    QVERIFY(!packs::unpackArchive(total, dest, ctx, &error, limits));
    QVERIFY2(error.contains(QStringLiteral("总大小")), qPrintable(error));
    QVERIFY(entriesOf(dest).isEmpty());

    // 条目数量上限
    limits = packs::UnpackLimits{};
    limits.maxEntries = 1;
    dest = temp.filePath("limit-count");
    QVERIFY(!packs::unpackArchive(total, dest, ctx, &error, limits));
    QVERIFY2(error.contains(QStringLiteral("过多")), qPrintable(error));
    QVERIFY(entriesOf(dest).isEmpty());

    // 头部声明超大、实际数据很少的条目：不写出任何内容就拒绝
    RawEntry huge = rawFile(QStringLiteral("huge.bin"), QByteArray("x"));
    huge.hasDeclaredSize = true;
    huge.declaredSize = 500;
    const QString declared = temp.filePath("declared.zip");
    writeZip(declared, {huge});
    limits = packs::UnpackLimits{};
    limits.maxEntryBytes = 100;
    dest = temp.filePath("limit-declared");
    QVERIFY(!packs::unpackArchive(declared, dest, ctx, &error, limits));
    QVERIFY2(error.contains(QStringLiteral("过大")), qPrintable(error));
    QVERIFY(entriesOf(dest).isEmpty());
}

void PackArchiveTests::unpackCancellation()
{
    QTemporaryDir temp;
    QVERIFY(temp.isValid());
    const QByteArray big(400 * 1024, 'a');
    const QString archive = temp.filePath("cancel.zip");
    writeZip(archive, {rawFile(QStringLiteral("a.bin"), big), rawFile(QStringLiteral("sub/b.bin"), big)});

    // 开始前已取消
    auto cancelled = std::make_shared<DownloadCancel>();
    cancelled->cancel();
    packs::Context ctx;
    ctx.cancel = cancelled;
    QString error;
    QString dest = temp.filePath("cancel-before");
    QVERIFY(!packs::unpack(archive, dest, ctx, &error));
    QVERIFY2(error.contains(QStringLiteral("已取消")), qPrintable(error));
    QVERIFY(entriesOf(dest).isEmpty());

    // 写出第一块后取消：已写的半截文件与目录都要清掉
    auto token = std::make_shared<DownloadCancel>();
    packs::Context mid;
    mid.cancel = token;
    mid.progress = [token](const QString &, qint64 done, qint64) { if (done > 0) token->cancel(); };
    dest = temp.filePath("cancel-mid");
    QVERIFY(!packs::unpack(archive, dest, mid, &error));
    QVERIFY2(error.contains(QStringLiteral("已取消")), qPrintable(error));
    QVERIFY2(entriesOf(dest).isEmpty(), qPrintable(entriesOf(dest).join(',')));
}

void PackArchiveTests::copyFileCopiesAndCreatesParents()
{
    QTemporaryDir temp;
    QVERIFY(temp.isValid());
    const QString src = temp.filePath(QStringLiteral("src"));
    const QString dst = temp.filePath(QStringLiteral("dst"));
    put(src + QStringLiteral("/config/配置.txt"), QStringLiteral("配置内容").toUtf8());
    put(src + QStringLiteral("/scripts/run.sh"), QByteArray("#!/bin/sh\n"));
    QVERIFY(QFile::setPermissions(src + QStringLiteral("/scripts/run.sh"),
                                  QFileDevice::ReadOwner | QFileDevice::WriteOwner | QFileDevice::ExeOwner
                                      | QFileDevice::ReadGroup | QFileDevice::ExeGroup
                                      | QFileDevice::ReadOther | QFileDevice::ExeOther));
    QVERIFY(QDir().mkpath(dst));
    packs::Context ctx;
    QStringList messages;
    ctx.progress = [&messages](const QString &text, qint64, qint64) { messages << text; };
    QString error = QStringLiteral("sentinel");

    QVERIFY2(packs::copyFile(src, QStringLiteral("config/配置.txt"), dst,
                             QStringLiteral("config/子目录/配置.txt"), ctx, &error),
             qPrintable(error));
    QVERIFY(error.isEmpty());
    QCOMPARE(content(dst + QStringLiteral("/config/子目录/配置.txt")), QStringLiteral("配置内容").toUtf8());
    QVERIFY(QFileInfo(dst + QStringLiteral("/config/子目录")).isDir());
    QCOMPARE(content(src + QStringLiteral("/config/配置.txt")), QStringLiteral("配置内容").toUtf8());
    QVERIFY(!messages.isEmpty());

    QVERIFY2(packs::copyFile(src, QStringLiteral("scripts/run.sh"), dst, QStringLiteral("bin/run.sh"), ctx, &error),
             qPrintable(error));
    QCOMPARE(content(dst + QStringLiteral("/bin/run.sh")), QByteArray("#!/bin/sh\n"));
    QVERIFY(QFileInfo(dst + QStringLiteral("/bin/run.sh")).permissions() & QFileDevice::ExeOwner);

    // 目标根目录和父目录都不存在时创建；成功后 error 被清空。
    const QString dst2 = temp.filePath(QStringLiteral("new/dst"));
    error = QStringLiteral("sentinel");
    QVERIFY2(packs::copyFile(src, QStringLiteral("config/配置.txt"), dst2, QStringLiteral("a/b.txt"), ctx, &error),
             qPrintable(error));
    QVERIFY(error.isEmpty());
    QCOMPARE(content(dst2 + QStringLiteral("/a/b.txt")), QStringLiteral("配置内容").toUtf8());
}

void PackArchiveTests::copyFileRefusesOverwriteAndLinks()
{
    QTemporaryDir temp;
    QVERIFY(temp.isValid());
    const QString src = temp.filePath(QStringLiteral("src"));
    const QString dst = temp.filePath(QStringLiteral("dst"));
    put(src + QStringLiteral("/a.txt"), "new");
    put(dst + QStringLiteral("/a.txt"), "old");
    QVERIFY(QDir().mkpath(dst + QStringLiteral("/adir")));
    packs::Context ctx;
    QString error;

    // 拒绝覆盖已有文件
    QVERIFY(!packs::copyFile(src, QStringLiteral("a.txt"), dst, QStringLiteral("a.txt"), ctx, &error));
    QVERIFY2(error.contains(QStringLiteral("拒绝覆盖")), qPrintable(error));
    QCOMPARE(content(dst + QStringLiteral("/a.txt")), QByteArray("old"));

    // 拒绝覆盖已有目录
    QVERIFY(!packs::copyFile(src, QStringLiteral("a.txt"), dst, QStringLiteral("adir"), ctx, &error));
    QVERIFY2(error.contains(QStringLiteral("拒绝覆盖")), qPrintable(error));

    // 两边路径都必须安全
    QVERIFY(!packs::copyFile(src, QStringLiteral("../outside.txt"), dst, QStringLiteral("x.txt"), ctx, &error));
    QVERIFY2(error.contains(QStringLiteral("不安全")), qPrintable(error));
    QVERIFY(!packs::copyFile(src, QStringLiteral("a.txt"), dst, QStringLiteral("../escape.txt"), ctx, &error));
    QVERIFY2(error.contains(QStringLiteral("不安全")), qPrintable(error));
    QVERIFY(!QFileInfo::exists(temp.filePath(QStringLiteral("escape.txt"))));

    QVERIFY(QDir().mkpath(src + QStringLiteral("/config")));

    // 源必须是存在的普通文件
    QVERIFY(!packs::copyFile(src, QStringLiteral("missing.txt"), dst, QStringLiteral("x.txt"), ctx, &error));
    QVERIFY2(error.contains(QStringLiteral("找不到源文件")), qPrintable(error));
    QVERIFY(!packs::copyFile(src, QStringLiteral("config"), dst, QStringLiteral("x.txt"), ctx, &error));
    QVERIFY2(error.contains(QStringLiteral("不是普通文件")), qPrintable(error));
    QVERIFY(!QFileInfo::exists(dst + QStringLiteral("/x.txt")));

#if !defined(Q_OS_WIN)
    const QString outside = temp.filePath(QStringLiteral("outside"));
    put(outside + QStringLiteral("/secret.txt"), "secret");
    put(src + QStringLiteral("/real.txt"), "real");

    // 源文件本身是符号链接
    QVERIFY(QFile::link(src + QStringLiteral("/real.txt"), src + QStringLiteral("/link.txt")));
    QVERIFY(!packs::copyFile(src, QStringLiteral("link.txt"), dst, QStringLiteral("copied.txt"), ctx, &error));
    QVERIFY2(error.contains(QStringLiteral("符号链接")), qPrintable(error));
    QVERIFY(!QFileInfo::exists(dst + QStringLiteral("/copied.txt")));

    // 源路径经由符号链接目录越出源根目录
    QVERIFY(QFile::link(outside, src + QStringLiteral("/linkdir")));
    QVERIFY(!packs::copyFile(src, QStringLiteral("linkdir/secret.txt"), dst, QStringLiteral("from-link.txt"), ctx, &error));
    QVERIFY2(error.contains(QStringLiteral("符号链接")), qPrintable(error));
    QVERIFY(!QFileInfo::exists(dst + QStringLiteral("/from-link.txt")));

    // 目标路径经由符号链接目录写到外面
    QVERIFY(QFile::link(outside, dst + QStringLiteral("/outlink")));
    QVERIFY(!packs::copyFile(src, QStringLiteral("real.txt"), dst, QStringLiteral("outlink/pwn.txt"), ctx, &error));
    QVERIFY2(error.contains(QStringLiteral("符号链接")), qPrintable(error));
    QVERIFY(!QFileInfo::exists(outside + QStringLiteral("/pwn.txt")));

    // 目标文件本身是符号链接：不能覆盖或跟随
    QVERIFY(QFile::link(outside + QStringLiteral("/secret.txt"), dst + QStringLiteral("/targetlink")));
    QVERIFY(!packs::copyFile(src, QStringLiteral("real.txt"), dst, QStringLiteral("targetlink"), ctx, &error));
    QVERIFY2(error.contains(QStringLiteral("符号链接")), qPrintable(error));
    QCOMPARE(content(outside + QStringLiteral("/secret.txt")), QByteArray("secret"));
    QVERIFY(QFileInfo(dst + QStringLiteral("/targetlink")).isSymLink());
#endif
}

void PackArchiveTests::copyFileCancellationLeavesNothing()
{
    QTemporaryDir temp;
    QVERIFY(temp.isValid());
    const QString src = temp.filePath(QStringLiteral("src"));
    const QString dst = temp.filePath(QStringLiteral("dst"));
    const QByteArray big(1024 * 1024, 'x');
    put(src + QStringLiteral("/big.bin"), big);
    QVERIFY(QDir().mkpath(dst));
    QString error;

    // 开始前已取消
    auto before = std::make_shared<DownloadCancel>();
    before->cancel();
    packs::Context first;
    first.cancel = before;
    QVERIFY(!packs::copyFile(src, QStringLiteral("big.bin"), dst, QStringLiteral("new/sub/big.bin"), first, &error));
    QVERIFY2(error.contains(QStringLiteral("已取消")), qPrintable(error));
    QVERIFY(!QFileInfo::exists(dst + QStringLiteral("/new")));

    // 复制过程中取消：半截文件与新建目录都清掉
    auto token = std::make_shared<DownloadCancel>();
    packs::Context second;
    second.cancel = token;
    second.progress = [token](const QString &, qint64 done, qint64) { if (done > 0) token->cancel(); };
    QVERIFY(!packs::copyFile(src, QStringLiteral("big.bin"), dst, QStringLiteral("new/sub/big.bin"), second, &error));
    QVERIFY2(error.contains(QStringLiteral("已取消")), qPrintable(error));
    QVERIFY(!QFileInfo::exists(dst + QStringLiteral("/new")));
    QVERIFY(entriesOf(dst).isEmpty());

    // 未取消时完整复制 1 MiB
    auto live = std::make_shared<DownloadCancel>();
    packs::Context third;
    third.cancel = live;
    QVERIFY2(packs::copyFile(src, QStringLiteral("big.bin"), dst, QStringLiteral("new/sub/big.bin"), third, &error),
             qPrintable(error));
    QCOMPARE(content(dst + QStringLiteral("/new/sub/big.bin")), big);
}

void PackArchiveTests::writeLqjLayoutRoundTrip()
{
    QTemporaryDir temp;
    QVERIFY(temp.isValid());
    const QString root = temp.filePath(QStringLiteral("instance"));
    QVERIFY(QDir().mkpath(root));
    writeInstanceBase(root);
    const QString outDir = temp.filePath(QStringLiteral("out"));
    QVERIFY(QDir().mkpath(outDir));
    const QString output = outDir + QStringLiteral("/测试.7z");

    auto manifest = baseManifest();
    manifest.files = {remoteMod(QStringLiteral("modrinth"), QStringLiteral("AANobbMI"),
                                QStringLiteral("abc123"), QStringLiteral("mods/remote.jar"),
                                QStringLiteral("Sodium"))};
    const QString sha1 = QString(40, QLatin1Char('a'));
    const QString sha256 = QString(64, QLatin1Char('b'));
    const QString sha512 = QString(128, QLatin1Char('c'));
    manifest.files[0].sha1 = sha1;
    manifest.files[0].sha256 = sha256;
    manifest.files[0].sha512 = sha512;
    manifest.files[0].size = 12;
    manifest.files.append(remoteMod(QStringLiteral("curseforge"), QStringLiteral("123"),
                                    QStringLiteral("456"), QStringLiteral("mods/other.jar"),
                                    QStringLiteral("Other Mod")));
    manifest.files[1].alternatePlatform = QStringLiteral("modrinth");
    manifest.files[1].alternateProjectId = QStringLiteral("otherProj");
    manifest.files[1].alternateVersionId = QStringLiteral("otherVer");

    packs::Context ctx;
    QString error = QStringLiteral("sentinel");
    QVERIFY2(packs::writeLqj(root, manifest,
                             {QStringLiteral("config"), QStringLiteral("saves"), QStringLiteral("mods/local.jar")},
                             output, ctx, &error),
             qPrintable(error));
    QVERIFY(error.isEmpty());
    QCOMPARE(entriesOf(outDir), QStringList{QStringLiteral("测试.7z")});
    QCOMPARE(content(output).left(6), QByteArray::fromHex("377abcaf271c"));

    const QString unpacked = temp.filePath(QStringLiteral("unpacked"));
    QVERIFY2(packs::unpack(output, unpacked, ctx, &error), qPrintable(error));
    QVERIFY(error.isEmpty());

    QCOMPARE(content(unpacked + QStringLiteral("/game.txt")),
             QByteArray("minecraft=1.20.1\nloader=fabric\nloaderVersion=0.15.0\n"));
    QCOMPARE(content(unpacked + QStringLiteral("/version.txt")), QByteArray("2.1.0\n"));
    const QByteArray nameBytes = content(unpacked + QStringLiteral("/name.txt"));
    QCOMPARE(valueOf(nameBytes, QStringLiteral("name")), QStringLiteral("游乐场"));
    QCOMPARE(valueOf(nameBytes, QStringLiteral("icon")), QStringLiteral("applications-games"));
    const QString rawDescription = valueOf(nameBytes, QStringLiteral("description"));
    QVERIFY2(rawDescription.contains(QString(backslash()) + QStringLiteral("n第二行")), qPrintable(rawDescription));
    QVERIFY2(rawDescription.contains(QString(backslash()) + backslash() + QStringLiteral("反斜杠")), qPrintable(rawDescription));
    QVERIFY2(rawDescription.contains(QString(backslash()) + QStringLiteral("n第三行")), qPrintable(rawDescription));
    QVERIFY(!rawDescription.contains(newline()));
    QCOMPARE(unescapeDescription(rawDescription), manifest.description);

    const QStringList modLines = linesOf(content(unpacked + QStringLiteral("/mods.txt")));
    QCOMPARE(modLines.size(), 2);
    for (const QString &line : modLines) {
        QJsonParseError parseError;
        const QJsonDocument document = QJsonDocument::fromJson(line.toUtf8(), &parseError);
        QVERIFY2(parseError.error == QJsonParseError::NoError && document.isObject(), qPrintable(line));
        QCOMPARE(QString::fromUtf8(QJsonDocument(document.object()).toJson(QJsonDocument::Compact)), line);
    }
    const QJsonObject first = QJsonDocument::fromJson(modLines.at(0).toUtf8()).object();
    QCOMPARE(first.value(QStringLiteral("platform")).toString(), QStringLiteral("modrinth"));
    QCOMPARE(first.value(QStringLiteral("projectId")).toString(), QStringLiteral("AANobbMI"));
    QCOMPARE(first.value(QStringLiteral("versionId")).toString(), QStringLiteral("abc123"));
    QCOMPARE(first.value(QStringLiteral("path")).toString(), QStringLiteral("mods/remote.jar"));
    QCOMPARE(first.value(QStringLiteral("sha1")).toString(), sha1);
    QCOMPARE(first.value(QStringLiteral("sha512")).toString(), sha512);
    QCOMPARE(first.value(QStringLiteral("sha256")).toString(), sha256);
    QCOMPARE(first.value(QStringLiteral("size")).toInteger(), qint64(12));
    QCOMPARE(first.value(QStringLiteral("title")).toString(), QStringLiteral("Sodium"));
    QVERIFY(!first.contains(QStringLiteral("url")));
    QVERIFY(!first.contains(QStringLiteral("urls")));
    QVERIFY(!first.contains(QStringLiteral("alternatePlatform")));
    QVERIFY(!modLines.at(0).contains(QStringLiteral("http")));
    const QJsonObject second = QJsonDocument::fromJson(modLines.at(1).toUtf8()).object();
    QCOMPARE(second.value(QStringLiteral("platform")).toString(), QStringLiteral("curseforge"));
    QCOMPARE(second.value(QStringLiteral("projectId")).toString(), QStringLiteral("123"));
    QCOMPARE(second.value(QStringLiteral("versionId")).toString(), QStringLiteral("456"));
    QCOMPARE(second.value(QStringLiteral("path")).toString(), QStringLiteral("mods/other.jar"));
    QCOMPARE(second.value(QStringLiteral("title")).toString(), QStringLiteral("Other Mod"));
    QCOMPARE(second.value(QStringLiteral("alternatePlatform")).toString(), QStringLiteral("modrinth"));
    QCOMPARE(second.value(QStringLiteral("alternateProjectId")).toString(), QStringLiteral("otherProj"));
    QCOMPARE(second.value(QStringLiteral("alternateVersionId")).toString(), QStringLiteral("otherVer"));
    QVERIFY(!second.contains(QStringLiteral("sha256")));
    QVERIFY(!second.contains(QStringLiteral("size")));

    const QString data = unpacked + QStringLiteral("/data");
    QVERIFY(QFileInfo(data).isDir());
    QCOMPARE(content(data + QStringLiteral("/config/配置.txt")), QStringLiteral("配置内容").toUtf8());
    QCOMPARE(content(data + QStringLiteral("/config/keep.json")), QByteArray("{}"));
    QVERIFY(QFileInfo(data + QStringLiteral("/config/empty")).isDir());
    QVERIFY(entriesOf(data + QStringLiteral("/config/empty")).isEmpty());
    QCOMPARE(content(data + QStringLiteral("/saves/world/level.dat")), QByteArray("private"));
    QCOMPARE(content(data + QStringLiteral("/mods/local.jar")), QByteArray("local-bytes"));

    const QStringList excludedFromData = {
        QStringLiteral("mods/remote.jar"), QStringLiteral("mods/other.jar"),
        QStringLiteral("logs"), QStringLiteral("crash-reports"), QStringLiteral(".launcher"),
        QStringLiteral("accounts.json"), QStringLiteral("launcher_accounts.json"),
        QStringLiteral("credentials"), QStringLiteral("tokens"), QStringLiteral("auth.json"),
        QStringLiteral("audit.log"), QStringLiteral("config/debug.log"),
    };
    for (const QString &relative : excludedFromData)
        QVERIFY2(!QFileInfo::exists(data + QLatin1Char('/') + relative), qPrintable(relative));
    for (const QString &top : {QStringLiteral("logs"), QStringLiteral(".launcher"),
                               QStringLiteral("accounts.json"), QStringLiteral("credentials"),
                               QStringLiteral("auth.json"), QStringLiteral("audit.log")})
        QVERIFY2(!QFileInfo::exists(unpacked + QLatin1Char('/') + top), qPrintable(top));

    const QStringList rootEntries = entriesOf(unpacked);
    QCOMPARE(rootEntries, (QStringList{QStringLiteral("data"), QStringLiteral("game.txt"),
                                       QStringLiteral("mods.txt"), QStringLiteral("name.txt"),
                                       QStringLiteral("version.txt")}));
}

void PackArchiveTests::writeLqjSelectedRemoteModInDirectory()
{
    QTemporaryDir temp;
    QVERIFY(temp.isValid());
    const QString root = temp.filePath(QStringLiteral("instance"));
    QVERIFY(QDir().mkpath(root));
    put(root + QStringLiteral("/mods/remote.jar"), "remote-bytes");
    put(root + QStringLiteral("/mods/local.jar"), "local-bytes");
    put(root + QStringLiteral("/config/a.txt"), "a");

    auto manifest = baseManifest();
    manifest.files = {remoteMod(QStringLiteral("modrinth"), QStringLiteral("P1"),
                                QStringLiteral("V1"), QStringLiteral("mods/remote.jar"),
                                QStringLiteral("Remote"))};
    packs::Context ctx;
    QString error;

    // 选择整个 mods/ 目录：远程模组仍只记入 mods.txt，不复制进 data/；本地模组随包保存。
    const QString out1 = temp.filePath(QStringLiteral("a.7z"));
    QVERIFY2(packs::writeLqj(root, manifest, {QStringLiteral("mods")}, out1, ctx, &error), qPrintable(error));
    const QString unpacked1 = temp.filePath(QStringLiteral("unpacked1"));
    QVERIFY2(packs::unpack(out1, unpacked1, ctx, &error), qPrintable(error));
    QCOMPARE(content(unpacked1 + QStringLiteral("/data/mods/local.jar")), QByteArray("local-bytes"));
    QVERIFY(!QFileInfo::exists(unpacked1 + QStringLiteral("/data/mods/remote.jar")));
    QCOMPARE(linesOf(content(unpacked1 + QStringLiteral("/mods.txt"))).size(), 1);

    // 只选远程模组文件本身：data/ 下不出现该文件，记录仍在 mods.txt。
    const QString out2 = temp.filePath(QStringLiteral("b.7z"));
    QVERIFY2(packs::writeLqj(root, manifest, {QStringLiteral("mods/remote.jar")}, out2, ctx, &error),
             qPrintable(error));
    const QString unpacked2 = temp.filePath(QStringLiteral("unpacked2"));
    QVERIFY2(packs::unpack(out2, unpacked2, ctx, &error), qPrintable(error));
    QVERIFY(!QFileInfo::exists(unpacked2 + QStringLiteral("/data/mods/remote.jar")));
    QVERIFY(QFileInfo(unpacked2 + QStringLiteral("/data")).isDir());
    QVERIFY(entriesOf(unpacked2 + QStringLiteral("/data")).isEmpty());
    QCOMPARE(linesOf(content(unpacked2 + QStringLiteral("/mods.txt"))).size(), 1);
}

void PackArchiveTests::writeLqjSelfExclusionAndAtomicity()
{
    QTemporaryDir temp;
    QVERIFY(temp.isValid());
    const QString root = temp.filePath(QStringLiteral("instance"));
    QVERIFY(QDir().mkpath(root));
    put(root + QStringLiteral("/config/配置.txt"), QStringLiteral("配置内容").toUtf8());
    put(root + QStringLiteral("/config/keep.json"), "{}");
    put(root + QStringLiteral("/config/old-pack.7z"), "OLD-PACK");
    auto manifest = baseManifest();
    packs::Context ctx;
    QString error;

    // 输出就在被选中的目录里，且已存在旧的导出文件：不能把输出自身或旧包打进新包。
    const QString insideOutput = root + QStringLiteral("/config/pack.7z");
    QVERIFY2(packs::writeLqj(root, manifest, {QStringLiteral("config")}, insideOutput, ctx, &error),
             qPrintable(error));
    QCOMPARE(content(insideOutput).left(6), QByteArray::fromHex("377abcaf271c"));
    const QString unpacked = temp.filePath(QStringLiteral("unpacked"));
    QVERIFY2(packs::unpack(insideOutput, unpacked, ctx, &error), qPrintable(error));
    QVERIFY(!QFileInfo::exists(unpacked + QStringLiteral("/data/config/pack.7z")));
    QCOMPARE(content(unpacked + QStringLiteral("/data/config/配置.txt")), QStringLiteral("配置内容").toUtf8());
    QCOMPARE(content(unpacked + QStringLiteral("/data/config/keep.json")), QByteArray("{}"));
    // 没有远程模组时 mods.txt 仍存在且为零字节。
    QVERIFY(QFileInfo(unpacked + QStringLiteral("/mods.txt")).isFile());
    QCOMPARE(QFileInfo(unpacked + QStringLiteral("/mods.txt")).size(), qint64(0));

    // 失败时保留旧输出，且不留临时文件。
    const QString outDir = temp.filePath(QStringLiteral("out"));
    QVERIFY(QDir().mkpath(outDir));
    const QString output = outDir + QStringLiteral("/pack.7z");
    put(output, "OLD");
    QVERIFY(!packs::writeLqj(root, manifest, {QStringLiteral("config"), QStringLiteral("missing")},
                             output, ctx, &error));
    QVERIFY2(error.contains(QStringLiteral("找不到")), qPrintable(error));
    QCOMPARE(content(output), QByteArray("OLD"));
    QCOMPARE(entriesOf(outDir), QStringList{QStringLiteral("pack.7z")});

    auto badManifest = manifest;
    badManifest.files = {remoteMod(QStringLiteral("modrinth"), QStringLiteral("P"), QString(),
                                   QStringLiteral("mods/x.jar"), QStringLiteral("x"))};
    QVERIFY(!packs::writeLqj(root, badManifest, {QStringLiteral("config")}, output, ctx, &error));
    QVERIFY(!error.isEmpty());
    QCOMPARE(content(output), QByteArray("OLD"));
    QCOMPARE(entriesOf(outDir), QStringList{QStringLiteral("pack.7z")});

#if !defined(Q_OS_WIN)
    QVERIFY(QFile::link(root + QStringLiteral("/config/keep.json"), root + QStringLiteral("/config/link.json")));
    QVERIFY(!packs::writeLqj(root, manifest, {QStringLiteral("config")}, output, ctx, &error));
    QVERIFY2(error.contains(QStringLiteral("符号链接")), qPrintable(error));
    QCOMPARE(content(output), QByteArray("OLD"));
    QCOMPARE(entriesOf(outDir), QStringList{QStringLiteral("pack.7z")});
    QVERIFY(QFile::remove(root + QStringLiteral("/config/link.json")));
#endif

    // 压缩过程中取消：旧输出保持不变，临时文件被清掉。
    QByteArray big(1024 * 1024, Qt::Uninitialized);
    for (int i = 0; i < big.size(); ++i) big[i] = char((i * 131 + (i >> 8)) & 0xff);
    put(root + QStringLiteral("/config/big.bin"), big);
    auto token = std::make_shared<DownloadCancel>();
    packs::Context cancelCtx;
    cancelCtx.cancel = token;
    cancelCtx.progress = [token](const QString &, qint64 done, qint64) { if (done > 0) token->cancel(); };
    error.clear();
    QVERIFY(!packs::writeLqj(root, manifest, {QStringLiteral("config")}, output, cancelCtx, &error));
    QVERIFY2(error.contains(QStringLiteral("已取消")), qPrintable(error));
    QCOMPARE(content(output), QByteArray("OLD"));
    QCOMPARE(entriesOf(outDir), QStringList{QStringLiteral("pack.7z")});

    // 取消后仍可正常重新导出并原子替换旧文件。
    QVERIFY2(packs::writeLqj(root, manifest, {QStringLiteral("config")}, output, ctx, &error), qPrintable(error));
    QCOMPARE(content(output).left(6), QByteArray::fromHex("377abcaf271c"));
    QCOMPARE(entriesOf(outDir), QStringList{QStringLiteral("pack.7z")});
}

void PackArchiveTests::writeLqjRejectsUnsafeSelectionsAndManifest()
{
    QTemporaryDir temp;
    QVERIFY(temp.isValid());
    const QString root = temp.filePath(QStringLiteral("instance"));
    QVERIFY(QDir().mkpath(root));
    put(root + QStringLiteral("/config/a.txt"), "a");
    put(root + QStringLiteral("/logs/latest.log"), "log");
    put(root + QStringLiteral("/accounts.json"), "secret");
    put(root + QStringLiteral("/credentials/token.txt"), "token");
    put(root + QStringLiteral("/.launcher/pack.json"), "{}");
    put(root + QStringLiteral("/auth.log"), "log");
    const QString outDir = temp.filePath(QStringLiteral("out"));
    QVERIFY(QDir().mkpath(outDir));
    const QString output = outDir + QStringLiteral("/pack.7z");
    const auto manifest = baseManifest();
    packs::Context ctx;
    QString error;

    struct PathCase {
        QStringList paths;
        QString expect;
    };
    const QList<PathCase> cases = {
        {{QStringLiteral("logs")}, QStringLiteral("不能导出")},
        {{QStringLiteral("accounts.json")}, QStringLiteral("不能导出")},
        {{QStringLiteral("credentials")}, QStringLiteral("不能导出")},
        {{QStringLiteral(".launcher")}, QStringLiteral("不能导出")},
        {{QStringLiteral("auth.log")}, QStringLiteral("不能导出")},
        {{QStringLiteral("config/logs")}, QStringLiteral("不能导出")},
        {{QStringLiteral("config/accounts.json")}, QStringLiteral("不能导出")},
        {{QStringLiteral("config/debug.log")}, QStringLiteral("不能导出")},
        {{QStringLiteral("config/.launcher")}, QStringLiteral("不能导出")},
        {{QStringLiteral("../outside")}, QStringLiteral("不安全")},
        {{QStringLiteral("/abs")}, QStringLiteral("不安全")},
        {{QStringLiteral("a\\b")}, QStringLiteral("不安全")},
        {{QStringLiteral("config"), QStringLiteral("config/a.txt")}, QStringLiteral("重复或重叠")},
        {{QStringLiteral("config"), QStringLiteral("config/sub")}, QStringLiteral("重复或重叠")},
        {{QStringLiteral("config"), QStringLiteral("CONFIG")}, QStringLiteral("重复或重叠")},
        // 反向顺序（先子后父）同样按路径层级识别，不依赖输入顺序。
        {{QStringLiteral("config/a.txt"), QStringLiteral("config")}, QStringLiteral("重复或重叠")},
        {{QStringLiteral("config/a.txt"), QStringLiteral("config/a.txt")}, QStringLiteral("重复或重叠")},
        {{QStringLiteral("config/sub/x"), QStringLiteral("config/sub")}, QStringLiteral("重复或重叠")},
        {{QStringLiteral("missing")}, QStringLiteral("找不到")},
    };
    for (const auto &item : cases) {
        error.clear();
        QVERIFY2(!packs::writeLqj(root, manifest, item.paths, output, ctx, &error),
                 qPrintable(item.paths.join(QLatin1Char(','))));
        QVERIFY2(error.contains(item.expect),
                 qPrintable(item.paths.join(QLatin1Char(',')) + QStringLiteral(" -> ") + error));
        QVERIFY(!QFileInfo::exists(output));
        QVERIFY(entriesOf(outDir).isEmpty());
    }

    // 输出位置本身不可用
    error.clear();
    QVERIFY(!packs::writeLqj(root, manifest, {QStringLiteral("config")}, outDir, ctx, &error));
    QVERIFY2(error.contains(QStringLiteral("不是普通文件")), qPrintable(error));

    error.clear();
    const QString missingParent = temp.filePath(QStringLiteral("no-such-dir/pack.7z"));
    QVERIFY(!packs::writeLqj(root, manifest, {QStringLiteral("config")}, missingParent, ctx, &error));
    QVERIFY2(error.contains(QStringLiteral("不存在")), qPrintable(error));

#if !defined(Q_OS_WIN)
    error.clear();
    const QString linkedOutput = outDir + QStringLiteral("/link.7z");
    const QString linkTarget = temp.filePath(QStringLiteral("target.7z"));
    QVERIFY(QFile::link(linkTarget, linkedOutput));
    QVERIFY(!packs::writeLqj(root, manifest, {QStringLiteral("config")}, linkedOutput, ctx, &error));
    QVERIFY2(error.contains(QStringLiteral("符号链接")), qPrintable(error));
    QVERIFY(!QFileInfo::exists(linkTarget));
    QVERIFY(QFile::remove(linkedOutput));

    // 勾选目录内部出现符号链接：整次导出失败，不留输出。
    error.clear();
    QVERIFY(QFile::link(root + QStringLiteral("/config/a.txt"), root + QStringLiteral("/config/link.txt")));
    QVERIFY(!packs::writeLqj(root, manifest, {QStringLiteral("config")}, output, ctx, &error));
    QVERIFY2(error.contains(QStringLiteral("符号链接")), qPrintable(error));
    QVERIFY(!QFileInfo::exists(output));
    QVERIFY(entriesOf(outDir).isEmpty());
    QVERIFY(QFile::remove(root + QStringLiteral("/config/link.txt")));
#endif

    // 清单字段校验
    struct BadManifest {
        packs::Manifest manifest;
        QString expect;
    };
    QList<BadManifest> bads;
    {
        auto bad = manifest;
        bad.name.clear();
        bads.append({bad, QStringLiteral("名称")});
    }
    {
        auto bad = manifest;
        bad.version = QStringLiteral("   ");
        bads.append({bad, QStringLiteral("版本")});
    }
    {
        auto bad = manifest;
        bad.minecraft.clear();
        bads.append({bad, QStringLiteral("游戏版本")});
    }
    {
        auto bad = manifest;
        bad.name = QStringLiteral("a") + newline() + QStringLiteral("b");
        bads.append({bad, QStringLiteral("换行")});
    }
    {
        auto bad = manifest;
        bad.icon = QStringLiteral("a") + newline() + QStringLiteral("b");
        bads.append({bad, QStringLiteral("换行")});
    }
    {
        auto bad = manifest;
        bad.version = QStringLiteral("1") + newline() + QStringLiteral("2");
        bads.append({bad, QStringLiteral("换行")});
    }
    {
        auto bad = manifest;
        bad.description = QStringLiteral("x") + QChar(0);
        bads.append({bad, QStringLiteral("无效字符")});
    }
    {
        auto bad = manifest;
        bad.files = {remoteMod(QStringLiteral("direct"), QStringLiteral("1"), QStringLiteral("2"),
                               QStringLiteral("mods/x.jar"), QStringLiteral("x"))};
        bads.append({bad, QStringLiteral("来源")});
    }
    {
        auto bad = manifest;
        bad.files = {remoteMod(QStringLiteral("modrinth"), QStringLiteral("1"), QString(),
                               QStringLiteral("mods/x.jar"), QStringLiteral("x"))};
        bads.append({bad, QStringLiteral("来源")});
    }
    {
        auto bad = manifest;
        bad.files = {remoteMod(QStringLiteral("modrinth"), QStringLiteral("1"), QStringLiteral("2"),
                               QStringLiteral("config/x.jar"), QStringLiteral("x"))};
        bads.append({bad, QStringLiteral("mods/")});
    }
    {
        auto bad = manifest;
        bad.files = {remoteMod(QStringLiteral("modrinth"), QStringLiteral("1"), QStringLiteral("2"),
                               QStringLiteral("mods/../x.jar"), QStringLiteral("x"))};
        bads.append({bad, QStringLiteral("mods/")});
    }
    {
        auto bad = manifest;
        bad.files = {remoteMod(QStringLiteral("modrinth"), QStringLiteral("1"), QStringLiteral("2"),
                               QStringLiteral("mods/x.jar"), QStringLiteral("x")),
                     remoteMod(QStringLiteral("modrinth"), QStringLiteral("3"), QStringLiteral("4"),
                               QStringLiteral("mods/X.jar"), QStringLiteral("y"))};
        bads.append({bad, QStringLiteral("重复")});
    }
    for (const auto &item : bads) {
        error.clear();
        QVERIFY2(!packs::writeLqj(root, item.manifest, {QStringLiteral("config")}, output, ctx, &error),
                 qPrintable(item.expect));
        QVERIFY2(error.contains(item.expect), qPrintable(item.expect + QStringLiteral(" -> ") + error));
        QVERIFY(!QFileInfo::exists(output));
    }

    // 递归目录里的日志与敏感文件被跳过，其余正常导出。
    put(root + QStringLiteral("/config/accounts.json"), "secret");
    put(root + QStringLiteral("/config/debug.log"), "log");
    put(root + QStringLiteral("/config/.launcher/pack.json"), "{}");
    QVERIFY(QDir().mkpath(root + QStringLiteral("/config/.launcher")));
    QVERIFY2(packs::writeLqj(root, manifest, {QStringLiteral("config")}, output, ctx, &error), qPrintable(error));
    const QString unpacked = temp.filePath(QStringLiteral("unpacked-skip"));
    QVERIFY2(packs::unpack(output, unpacked, ctx, &error), qPrintable(error));
    QCOMPARE(content(unpacked + QStringLiteral("/data/config/a.txt")), QByteArray("a"));
    QVERIFY(!QFileInfo::exists(unpacked + QStringLiteral("/data/config/accounts.json")));
    QVERIFY(!QFileInfo::exists(unpacked + QStringLiteral("/data/config/debug.log")));
    QVERIFY(!QFileInfo::exists(unpacked + QStringLiteral("/data/config/.launcher")));
}

void PackArchiveTests::writeLqjEmptySelectionAndDataDirectory()
{
    QTemporaryDir temp;
    QVERIFY(temp.isValid());
    const QString root = temp.filePath(QStringLiteral("empty-instance"));
    QVERIFY(QDir().mkpath(root));
    auto manifest = baseManifest();
    manifest.description.clear();
    packs::Context ctx;
    QString error;
    const QString out1 = temp.filePath(QStringLiteral("empty.7z"));
    QVERIFY2(packs::writeLqj(root, manifest, {}, out1, ctx, &error), qPrintable(error));
    const QString unpacked1 = temp.filePath(QStringLiteral("unpacked-empty"));
    QVERIFY2(packs::unpack(out1, unpacked1, ctx, &error), qPrintable(error));
    QCOMPARE(entriesOf(unpacked1),
             (QStringList{QStringLiteral("data"), QStringLiteral("game.txt"),
                          QStringLiteral("mods.txt"), QStringLiteral("name.txt"),
                          QStringLiteral("version.txt")}));
    QVERIFY(entriesOf(unpacked1 + QStringLiteral("/data")).isEmpty());
    QVERIFY(QFileInfo(unpacked1 + QStringLiteral("/mods.txt")).isFile());
    QCOMPARE(QFileInfo(unpacked1 + QStringLiteral("/mods.txt")).size(), qint64(0));
    QCOMPARE(valueOf(content(unpacked1 + QStringLiteral("/name.txt")), QStringLiteral("description")),
             QString());

    // 实例根目录下本身有 data 目录时，包内路径是 data/data/…，不与元数据目录冲突。
    const QString root2 = temp.filePath(QStringLiteral("instance-with-data"));
    QVERIFY(QDir().mkpath(root2));
    put(root2 + QStringLiteral("/data/inside.txt"), "inside");
    const QString out2 = temp.filePath(QStringLiteral("with-data.7z"));
    QVERIFY2(packs::writeLqj(root2, manifest, {QStringLiteral("data")}, out2, ctx, &error), qPrintable(error));
    const QString unpacked2 = temp.filePath(QStringLiteral("unpacked-with-data"));
    QVERIFY2(packs::unpack(out2, unpacked2, ctx, &error), qPrintable(error));
    QCOMPARE(content(unpacked2 + QStringLiteral("/data/data/inside.txt")), QByteArray("inside"));
    QVERIFY(QFileInfo(unpacked2 + QStringLiteral("/data")).isDir());

    // 原版整合包：即使调用方残留 loaderVersion，也按 LQJ 契约写空。
    auto vanilla = manifest;
    vanilla.loader = QStringLiteral("vanilla");
    vanilla.loaderVersion = QStringLiteral("9.9.9");
    const QString out3 = temp.filePath(QStringLiteral("vanilla.7z"));
    QVERIFY2(packs::writeLqj(root, vanilla, {}, out3, ctx, &error), qPrintable(error));
    const QString unpacked3 = temp.filePath(QStringLiteral("unpacked-vanilla"));
    QVERIFY2(packs::unpack(out3, unpacked3, ctx, &error), qPrintable(error));
    QCOMPARE(content(unpacked3 + QStringLiteral("/game.txt")),
             QByteArray("minecraft=1.20.1\nloader=none\nloaderVersion=\n"));
}

void PackArchiveTests::writeLqjRoundTripsThroughParse()
{
    QTemporaryDir temp;
    QVERIFY(temp.isValid());
    const QString root = temp.filePath(QStringLiteral("instance"));
    QVERIFY(QDir().mkpath(root));
    writeInstanceBase(root);
    auto manifest = baseManifest();
    manifest.files = {remoteMod(QStringLiteral("modrinth"), QStringLiteral("AANobbMI"),
                                QStringLiteral("abc123"), QStringLiteral("mods/remote.jar"),
                                QStringLiteral("Sodium"))};
    manifest.files[0].sha256 = QString(64, QLatin1Char('d'));
    manifest.files[0].size = 12;
    packs::Context ctx;
    QString error;
    const QString output = temp.filePath(QStringLiteral("roundtrip.7z"));
    QVERIFY2(packs::writeLqj(root, manifest,
                             {QStringLiteral("config"), QStringLiteral("saves"), QStringLiteral("mods/local.jar")},
                             output, ctx, &error),
             qPrintable(error));
    const QString unpacked = temp.filePath(QStringLiteral("unpacked"));
    QVERIFY2(packs::unpack(output, unpacked, ctx, &error), qPrintable(error));
    packs::Manifest parsed;
    QVERIFY2(packs::parse(unpacked, &parsed, &error), qPrintable(error));
    QCOMPARE(parsed.format, QStringLiteral("LQJ"));
    QCOMPARE(parsed.name, manifest.name);
    QCOMPARE(parsed.icon, manifest.icon);
    QCOMPARE(parsed.description, manifest.description);
    QCOMPARE(parsed.version, manifest.version);
    QCOMPARE(parsed.minecraft, manifest.minecraft);
    QCOMPARE(parsed.loader, manifest.loader);
    QCOMPARE(parsed.loaderVersion, manifest.loaderVersion);

    QMap<QString, packs::File> byPath;
    for (const auto &file : parsed.files) byPath.insert(file.path, file);
    QVERIFY(byPath.contains(QStringLiteral("config/配置.txt")));
    QVERIFY(byPath.contains(QStringLiteral("config/keep.json")));
    QVERIFY(byPath.contains(QStringLiteral("saves/world/level.dat")));
    QVERIFY(byPath.contains(QStringLiteral("mods/local.jar")));
    QVERIFY(byPath.contains(QStringLiteral("mods/remote.jar")));
    QVERIFY(!byPath.contains(QStringLiteral("config/debug.log")));
    for (const QString &local : {QStringLiteral("config/配置.txt"), QStringLiteral("mods/local.jar")}) {
        const auto file = byPath.value(local);
        QVERIFY(file.source.startsWith(QStringLiteral("data/")));
        QVERIFY(file.platform.isEmpty());
    }
    const auto remote = byPath.value(QStringLiteral("mods/remote.jar"));
    QCOMPARE(remote.platform, QStringLiteral("modrinth"));
    QCOMPARE(remote.projectId, QStringLiteral("AANobbMI"));
    QCOMPARE(remote.versionId, QStringLiteral("abc123"));
    QCOMPARE(remote.sha256, QString(64, QLatin1Char('d')));
    QCOMPARE(remote.size, qint64(12));
    QCOMPARE(remote.title, QStringLiteral("Sodium"));
    QVERIFY(remote.source.isEmpty());
}

void PackArchiveTests::writeLqjRoundTripsWithoutRemoteMods()
{
    QTemporaryDir temp;
    QVERIFY(temp.isValid());
    const QString root = temp.filePath(QStringLiteral("instance"));
    QVERIFY(QDir().mkpath(root));
    writeInstanceBase(root);
    packs::Context ctx;
    QString error;
    auto noRemote = baseManifest();
    noRemote.files.clear();

    // 没有远程模组：mods.txt 是零字节文件，真实解析器可以往返且不出现远程模组。
    const QString output1 = temp.filePath(QStringLiteral("no-remote.7z"));
    QVERIFY2(packs::writeLqj(root, noRemote,
                             {QStringLiteral("config"), QStringLiteral("mods/local.jar")},
                             output1, ctx, &error),
             qPrintable(error));
    const QString unpacked1 = temp.filePath(QStringLiteral("unpacked-no-remote"));
    QVERIFY2(packs::unpack(output1, unpacked1, ctx, &error), qPrintable(error));
    QVERIFY(QFileInfo(unpacked1 + QStringLiteral("/mods.txt")).isFile());
    QCOMPARE(QFileInfo(unpacked1 + QStringLiteral("/mods.txt")).size(), qint64(0));
    packs::Manifest parsed1;
    QVERIFY2(packs::parse(unpacked1, &parsed1, &error), qPrintable(error));
    QCOMPARE(parsed1.format, QStringLiteral("LQJ"));
    QCOMPARE(parsed1.name, noRemote.name);
    QCOMPARE(parsed1.icon, noRemote.icon);
    QCOMPARE(parsed1.description, noRemote.description);
    QCOMPARE(parsed1.version, noRemote.version);
    QCOMPARE(parsed1.minecraft, noRemote.minecraft);
    QCOMPARE(parsed1.loader, noRemote.loader);
    QCOMPARE(parsed1.loaderVersion, noRemote.loaderVersion);
    QMap<QString, packs::File> byPath1;
    for (const auto &file : parsed1.files) byPath1.insert(file.path, file);
    QCOMPARE(byPath1.size(), 3);
    QVERIFY(byPath1.contains(QStringLiteral("config/配置.txt")));
    QVERIFY(byPath1.contains(QStringLiteral("config/keep.json")));
    QVERIFY(byPath1.contains(QStringLiteral("mods/local.jar")));
    QVERIFY(!byPath1.contains(QStringLiteral("mods/remote.jar")));
    for (const auto &file : parsed1.files) {
        QVERIFY(file.source.startsWith(QStringLiteral("data/")));
        QVERIFY(file.platform.isEmpty());
        QVERIFY(file.projectId.isEmpty());
    }

    // 空数据包：只有元数据、零字节 mods.txt 与空 data/，真实解析器同样可以往返。
    const QString emptyRoot = temp.filePath(QStringLiteral("empty-instance"));
    QVERIFY(QDir().mkpath(emptyRoot));
    const QString output2 = temp.filePath(QStringLiteral("empty-data.7z"));
    QVERIFY2(packs::writeLqj(emptyRoot, noRemote, {}, output2, ctx, &error), qPrintable(error));
    const QString unpacked2 = temp.filePath(QStringLiteral("unpacked-empty-data"));
    QVERIFY2(packs::unpack(output2, unpacked2, ctx, &error), qPrintable(error));
    QCOMPARE(entriesOf(unpacked2),
             (QStringList{QStringLiteral("data"), QStringLiteral("game.txt"),
                          QStringLiteral("mods.txt"), QStringLiteral("name.txt"),
                          QStringLiteral("version.txt")}));
    QVERIFY(entriesOf(unpacked2 + QStringLiteral("/data")).isEmpty());
    QVERIFY(QFileInfo(unpacked2 + QStringLiteral("/mods.txt")).isFile());
    QCOMPARE(QFileInfo(unpacked2 + QStringLiteral("/mods.txt")).size(), qint64(0));
    packs::Manifest parsed2;
    QVERIFY2(packs::parse(unpacked2, &parsed2, &error), qPrintable(error));
    QCOMPARE(parsed2.format, QStringLiteral("LQJ"));
    QCOMPARE(parsed2.name, noRemote.name);
    QCOMPARE(parsed2.icon, noRemote.icon);
    QCOMPARE(parsed2.description, noRemote.description);
    QCOMPARE(parsed2.version, noRemote.version);
    QCOMPARE(parsed2.minecraft, noRemote.minecraft);
    QCOMPARE(parsed2.loader, noRemote.loader);
    QCOMPARE(parsed2.loaderVersion, noRemote.loaderVersion);
    QCOMPARE(parsed2.files.size(), 0);
}

void PackArchiveTests::exportablePathRules()
{
    const QStringList allowed = {
        QStringLiteral("config"), QStringLiteral("config/a.toml"), QStringLiteral("mods/local.jar"),
        QStringLiteral("mods/sub/My Mod.jar"), QStringLiteral("saves/world/level.dat"),
        QStringLiteral("resourcepacks/p.zip"), QStringLiteral("options.txt"),
        QStringLiteral("config/versions"), QStringLiteral("mods"),
        // 合法配置与资源：OptiFine 的配置目录与资源包里的 optifine 资源不是二进制；普通模组照常随包。
        QStringLiteral("config/optifine"), QStringLiteral("config/optifine/options.txt"),
        QStringLiteral("config/optifine/shaders.properties"),
        QStringLiteral("resourcepacks/MyPack/optifine"),
        QStringLiteral("resourcepacks/MyPack/optifine/sky/world0.png"),
        QStringLiteral("shaderpacks/MyPack/optifine/shader.fsh"),
        QStringLiteral("mods/independent.jar"),
        // 与 OptiFine 搭配的独立模组（名称不含 optifine）照常随包。
        QStringLiteral("mods/OptiFabric-1.20.1.jar"), QStringLiteral("mods/OptiForge-1.20.1.jar"),
    };
    const QStringList blocked = {
        QStringLiteral(".launcher"), QStringLiteral(".launcher/components/x.jar"),
        QStringLiteral("config/.launcher/pack.json"), QStringLiteral("logs"),
        QStringLiteral("config/logs/latest.log"), QStringLiteral("crash-reports/crash.txt"),
        QStringLiteral("accounts.json"), QStringLiteral("config/accounts.json"),
        QStringLiteral("launcher_accounts.json"), QStringLiteral("credentials/token.txt"),
        QStringLiteral("tokens/t"), QStringLiteral("config/debug.log"), QStringLiteral("auth.part"),
        QStringLiteral("auth.part.meta"), QStringLiteral("versions"),
        QStringLiteral("versions/1.20.1/1.20.1.jar"), QStringLiteral("libraries/a.jar"),
        QStringLiteral("assets/indexes/5.json"), QStringLiteral(".lqj-patches"),
        QStringLiteral(".lqj-patches/abc.jar"), QStringLiteral("config/.lqj-patches/abc.jar"),
        // OptiFine 二进制：安装包、受管模组与改名成 .disabled 的同一文件；配置/资源目录不在此列。
        QStringLiteral("mods/OptiFine-1.20.1_HD_U_I6.jar"),
        QStringLiteral("OptiFine_1.20.1_HD_U_I6.jar"),
        QStringLiteral("mods/OptiFine-1.20.1_HD_U_I6.jar.disabled"),
        QStringLiteral("OptiFine_1.20.1_HD_U_I6.jar.disabled"),
        QStringLiteral("OptiFine_1.20.1_HD_U_I6.disabled"),
        QStringLiteral("mods/optifine.jar"), QStringLiteral("config/OptiFine_extra.jar"),
        // 原版核心/服务端的典型名称与版本 JAR（含改名成 .disabled 的同一文件）。
        QStringLiteral("minecraft.jar"), QStringLiteral("client.jar"), QStringLiteral("server.jar"),
        QStringLiteral("1.20.1.jar"), QStringLiteral("1.20.1-client.jar"),
        QStringLiteral("minecraft-1.20.1.jar"), QStringLiteral("minecraft-client-1.20.1.jar"),
        QStringLiteral("client-1.20.1.jar"), QStringLiteral("minecraft-23w45a.jar"),
        QStringLiteral("23w45a.jar"), QStringLiteral("1.20.1-forge-47.2.18.jar"),
        QStringLiteral("mods/minecraft.jar"), QStringLiteral("config/1.20.1.jar"),
        QStringLiteral("minecraft.jar.disabled"), QStringLiteral("1.20.1.jar.disabled"),
        QString(), QStringLiteral("../x"), QStringLiteral("/abs"), QStringLiteral("a\\b"),
        QStringLiteral("a:b"), QStringLiteral("mods/CON"),
    };
    for (const QString &relative : allowed)
        QVERIFY2(packs::exportablePath(relative), qPrintable(relative));
    for (const QString &relative : blocked)
        QVERIFY2(!packs::exportablePath(relative), qPrintable(relative));
}

void PackArchiveTests::writeLqjComponentsRoundTrip()
{
    QTemporaryDir temp;
    QVERIFY(temp.isValid());
    const QString root = temp.filePath(QStringLiteral("instance"));
    QVERIFY(QDir().mkpath(root));
    put(root + QStringLiteral("/config/a.txt"), "a");
    const QByteArray patchOne("PATCH-ONE");
    const QByteArray patchTwo("PATCH-TWO");
    const QByteArray optiBytes("OPTIFINE-JAR");
    const QByteArray probeBytes("PROBE");
    const QByteArray outsideBytes("OUTSIDE");
    put(root + QStringLiteral("/.launcher/components/patch-one.jar"), patchOne);
    put(root + QStringLiteral("/.launcher/components/patch-two.jar"), patchTwo);
    put(root + QStringLiteral("/.launcher/components/OptiFine_1.20.1_HD_U_I6.jar"), optiBytes);
    put(root + QStringLiteral("/.launcher/components/probe.jar"), probeBytes);
    put(root + QStringLiteral("/.launcher/components/notes.txt"), "notes");
    put(root + QStringLiteral("/outside.jar"), outsideBytes);
    const QString h1 = sha256Of(patchOne);
    const QString h2 = sha256Of(patchTwo);
    const QString hOpti = sha256Of(optiBytes);
    const QString hProbe = sha256Of(probeBytes);
    const QString hOutside = sha256Of(outsideBytes);
    const QString hRep = QString(64, QLatin1Char('e'));
    const QString plan = QStringLiteral("{\"schema\":1,\"lwjgl\":\"3.3.3\",\"optiFine\":\"HD_U_I6\",\"patches\":[{\"hash\":\"%1\",\"name\":\"patch-one.jar\",\"enabled\":true,\"bundled\":true},{\"hash\":\"%2\",\"name\":\"patch-two.jar\",\"enabled\":false,\"bundled\":false}],\"replacement\":{\"hash\":\"%3\",\"name\":\"replacement.jar\",\"enabled\":true}}")
        .arg(h1, h2, hRep);
    auto manifest = baseManifest();
    manifest.componentPlan = plan;
    manifest.files = {
        remoteMod(QStringLiteral("modrinth"), QStringLiteral("P"), QStringLiteral("V"),
                  QStringLiteral("mods/remote.jar"), QStringLiteral("Remote")),
        componentEntry(QStringLiteral(".lqj-patches/") + h1 + QStringLiteral(".jar"), QStringLiteral("patch")),
        componentEntry(QStringLiteral("mods/replacement.jar"), QStringLiteral("replacement")),
    };
    const QMap<QString, QString> patchFiles = {
        {h1, root + QStringLiteral("/.launcher/components/patch-one.jar")},
        {h2, root + QStringLiteral("/.launcher/components/patch-two.jar")},
        {hOpti, root + QStringLiteral("/.launcher/components/OptiFine_1.20.1_HD_U_I6.jar")},
        {hProbe, root + QStringLiteral("/.launcher/components/probe.jar")},
        {hOutside, root + QStringLiteral("/outside.jar")},
    };
    const QString outDir = temp.filePath(QStringLiteral("out"));
    QVERIFY(QDir().mkpath(outDir));
    const QString output = outDir + QStringLiteral("/components.7z");
    packs::Context ctx;
    QString error;
    QVERIFY2(packs::writeLqj(root, manifest, {QStringLiteral("config")}, output, ctx, &error, patchFiles),
             qPrintable(error));
    QVERIFY(error.isEmpty());
    const QString unpacked = temp.filePath(QStringLiteral("unpacked"));
    QVERIFY2(packs::unpack(output, unpacked, ctx, &error), qPrintable(error));
    const QByteArray gameBytes = content(unpacked + QStringLiteral("/game.txt"));
    QCOMPARE(valueOf(gameBytes, QStringLiteral("minecraft")), QStringLiteral("1.20.1"));
    QCOMPARE(valueOf(gameBytes, QStringLiteral("loader")), QStringLiteral("fabric"));
    QCOMPARE(valueOf(gameBytes, QStringLiteral("loaderVersion")), QStringLiteral("0.15.0"));
    QCOMPARE(valueOf(gameBytes, QStringLiteral("components")), plan);
    QCOMPARE(linesOf(gameBytes).size(), 4);
    QCOMPARE(linesOf(gameBytes).last(), QStringLiteral("components=") + plan);
    QCOMPARE(content(unpacked + QStringLiteral("/data/.lqj-patches/") + h1 + QStringLiteral(".jar")), patchOne);
    QVERIFY(!QFileInfo::exists(unpacked + QStringLiteral("/data/.lqj-patches/") + h2 + QStringLiteral(".jar")));
    QVERIFY(!QFileInfo::exists(unpacked + QStringLiteral("/data/.lqj-patches/") + hOpti + QStringLiteral(".jar")));
    QVERIFY(!QFileInfo::exists(unpacked + QStringLiteral("/data/.lqj-patches/") + hProbe + QStringLiteral(".jar")));
    QVERIFY(!QFileInfo::exists(unpacked + QStringLiteral("/data/.lqj-patches/") + hOutside + QStringLiteral(".jar")));
    QCOMPARE(content(unpacked + QStringLiteral("/data/config/a.txt")), QByteArray("a"));
    QCOMPARE(linesOf(content(unpacked + QStringLiteral("/mods.txt"))).size(), 1);
    QVERIFY(!content(unpacked + QStringLiteral("/mods.txt")).contains("patch-one"));

    packs::Manifest parsed;
    QVERIFY2(packs::parse(unpacked, &parsed, &error), qPrintable(error));
    QCOMPARE(parsed.format, QStringLiteral("LQJ"));
    QCOMPARE(parsed.componentPlan, plan);
    const packs::File *patchEntry = nullptr;
    for (const auto &file : parsed.files) {
        if (file.path == QStringLiteral(".lqj-patches/") + h1 + QStringLiteral(".jar")) patchEntry = &file;
        else QVERIFY2(file.componentKind.isEmpty(), qPrintable(file.path));
    }
    QVERIFY(patchEntry);
    QCOMPARE(patchEntry->componentKind, QStringLiteral("patch"));
    QCOMPARE(patchEntry->source, QStringLiteral("data/.lqj-patches/") + h1 + QStringLiteral(".jar"));
    QCOMPARE(patchEntry->sha256, h1);
    QCOMPARE(patchEntry->size, qint64(patchOne.size()));
    QCOMPARE(patchEntry->required, true);
    QVERIFY(patchEntry->platform.isEmpty());
    QVERIFY(patchEntry->urls.isEmpty());
    QVERIFY(!QFileInfo::exists(unpacked + QStringLiteral("/.lqj-patches")));

    // 用解析回来的 componentPlan 再导出一次：声明原样保留，随包补丁仍只按哈希归档。
    auto again = baseManifest();
    again.componentPlan = parsed.componentPlan;
    const QString output2 = outDir + QStringLiteral("/again.7z");
    QMap<QString, QString> againFiles;
    againFiles.insert(h1, root + QStringLiteral("/.launcher/components/patch-one.jar"));
    QVERIFY2(packs::writeLqj(root, again, {QStringLiteral("config")}, output2, ctx, &error, againFiles),
             qPrintable(error));
    const QString unpacked2 = temp.filePath(QStringLiteral("unpacked2"));
    QVERIFY2(packs::unpack(output2, unpacked2, ctx, &error), qPrintable(error));
    QCOMPARE(valueOf(content(unpacked2 + QStringLiteral("/game.txt")), QStringLiteral("components")), plan);
    packs::Manifest parsed2;
    QVERIFY2(packs::parse(unpacked2, &parsed2, &error), qPrintable(error));
    QCOMPARE(parsed2.componentPlan, plan);

    // 与实例组件缓存一致的来源布局（.launcher/components/blobs/<hash>.jar）、带空格和括号的
    // 真实文件名，以及 QJsonDocument 键排序后的声明都能接受并往返。
    const QByteArray blobBytes("BLOB-PATCH");
    const QString hBlob = sha256Of(blobBytes);
    put(root + QStringLiteral("/.launcher/components/blobs/") + hBlob + QStringLiteral(".jar"), blobBytes);
    const QString spacedName = QStringLiteral("My Patch (1).jar");
    const QString blobPlan = QStringLiteral("{\"lwjgl\":\"3.3.3\",\"patches\":[{\"bundled\":true,\"enabled\":true,\"hash\":\"%1\",\"name\":\"%2\"}],\"schema\":1}")
        .arg(hBlob, spacedName);
    auto blobManifest = baseManifest();
    blobManifest.componentPlan = blobPlan;
    QMap<QString, QString> blobFiles;
    blobFiles.insert(hBlob, root + QStringLiteral("/.launcher/components/blobs/") + hBlob + QStringLiteral(".jar"));
    const QString outBlob = outDir + QStringLiteral("/blob.7z");
    QVERIFY2(packs::writeLqj(root, blobManifest, {QStringLiteral("config")}, outBlob, ctx, &error, blobFiles),
             qPrintable(error));
    const QString unpackedBlob = temp.filePath(QStringLiteral("unpacked-blob"));
    QVERIFY2(packs::unpack(outBlob, unpackedBlob, ctx, &error), qPrintable(error));
    QCOMPARE(content(unpackedBlob + QStringLiteral("/data/.lqj-patches/") + hBlob + QStringLiteral(".jar")), blobBytes);
    QCOMPARE(valueOf(content(unpackedBlob + QStringLiteral("/game.txt")), QStringLiteral("components")), blobPlan);
    packs::Manifest parsedBlob;
    QVERIFY2(packs::parse(unpackedBlob, &parsedBlob, &error), qPrintable(error));
    QCOMPARE(parsedBlob.componentPlan, blobPlan);
    bool foundBlob = false;
    for (const auto &file : parsedBlob.files)
        if (file.path == QStringLiteral(".lqj-patches/") + hBlob + QStringLiteral(".jar")) foundBlob = true;
    QVERIFY(foundBlob);
}

void PackArchiveTests::writeLqjComponentGuards()
{
    QTemporaryDir temp;
    QVERIFY(temp.isValid());
    const QString root = temp.filePath(QStringLiteral("instance"));
    QVERIFY(QDir().mkpath(root));
    put(root + QStringLiteral("/config/a.txt"), "a");
    put(root + QStringLiteral("/config/keep.txt"), "keep");
    put(root + QStringLiteral("/config/logs/x.log"), "nested-log");
    put(root + QStringLiteral("/config/.launcher/pack.json"), "{}");
    put(root + QStringLiteral("/config/OptiFine_extra.jar"), "OF2");
    put(root + QStringLiteral("/config/optifine/options.txt"), "of-options");
    put(root + QStringLiteral("/config/optifine/shaders.properties"), "shaders");
    put(root + QStringLiteral("/resourcepacks/MyPack/optifine/sky/world0.png"), "png");
    put(root + QStringLiteral("/mods/keep.jar"), "KEEP");
    put(root + QStringLiteral("/mods/replacement.jar"), "REPL");
    put(root + QStringLiteral("/mods/OptiFine-1.20.1_HD_U_I6.jar"), "OF");
    put(root + QStringLiteral("/mods/OptiFine-1.20.1_HD_U_I6.jar.disabled"), "OF-DISABLED");
    put(root + QStringLiteral("/mods/minecraft.jar"), "VANILLA");
    put(root + QStringLiteral("/versions/1.20.1/1.20.1.jar"), "VANILLA");
    put(root + QStringLiteral("/libraries/lib.jar"), "LIB");
    put(root + QStringLiteral("/assets/indexes/5.json"), "{}");
    put(root + QStringLiteral("/.lqj-patches/old.jar"), "OLD");
    put(root + QStringLiteral("/minecraft.jar"), "CORE");
    put(root + QStringLiteral("/client.jar"), "CORE-CLIENT");
    put(root + QStringLiteral("/1.20.1.jar"), "CORE-1201");
    put(root + QStringLiteral("/1.20.1-client.jar"), "CORE-1201-CLIENT");
    put(root + QStringLiteral("/minecraft-1.20.1.jar"), "CORE-MC-1201");
    put(root + QStringLiteral("/.launcher/components/good.jar"), "GOOD-PATCH");
    put(root + QStringLiteral("/.launcher/components/OptiFine_bad.jar"), "OF-BAD");
    put(root + QStringLiteral("/.launcher/components/probe.jar"), "PROBE");
    put(root + QStringLiteral("/.launcher/components/secret.txt"), "SECRET");
    put(root + QStringLiteral("/good.jar"), "GOOD-PATCH");
    put(root + QStringLiteral("/.launcher/cache/good.jar"), "GOOD-PATCH");
    const QString hGood = sha256Of("GOOD-PATCH");
    const QString hOpti = sha256Of("OF-BAD");
    const QString hProbe = sha256Of("PROBE");
    const QString hSecret = sha256Of("SECRET");
    const QString hOther = sha256Of("OTHER");
    const QString hRep = QString(64, QLatin1Char('e'));
    const QString outDir = temp.filePath(QStringLiteral("out"));
    QVERIFY(QDir().mkpath(outDir));
    const QString output = outDir + QStringLiteral("/pack.7z");
    packs::Context ctx;
    QString error;
    const auto base = baseManifest();
    const QMap<QString, QString> none;
    auto withPlan = [&](const QString &plan) {
        auto manifest = base;
        manifest.componentPlan = plan;
        return manifest;
    };
    auto bundledPlan = [&](const QString &hash, const QString &name) {
        return QStringLiteral("{\"schema\":1,\"patches\":[{\"hash\":\"%1\",\"name\":\"%2\",\"enabled\":true,\"bundled\":true}]}")
            .arg(hash, name);
    };
    auto expectFail = [&](const QString &label, const packs::Manifest &manifest, const QStringList &paths,
                          const QMap<QString, QString> &patchFiles, const QString &expect) {
        error.clear();
        const bool ok = packs::writeLqj(root, manifest, paths, output, ctx, &error, patchFiles);
        QVERIFY2(!ok, qPrintable(label));
        QVERIFY2(error.contains(expect), qPrintable(label + " -> " + error));
        QVERIFY2(!QFileInfo::exists(output), qPrintable(label));
    };

    auto goodFiles = [&]() {
        QMap<QString, QString> map;
        map.insert(hGood, root + QStringLiteral("/.launcher/components/good.jar"));
        return map;
    };

    // 声明与来源授权
    expectFail(QStringLiteral("missing-file"), withPlan(bundledPlan(hGood, QStringLiteral("good.jar"))),
               {QStringLiteral("config")}, none, QStringLiteral("缺少随包补丁"));
    {
        QMap<QString, QString> relative;
        relative.insert(hGood, QStringLiteral("relative/good.jar"));
        expectFail(QStringLiteral("relative-path"), withPlan(bundledPlan(hGood, QStringLiteral("good.jar"))),
                   {QStringLiteral("config")}, relative, QStringLiteral("绝对路径"));
    }
    {
        QMap<QString, QString> outside;
        outside.insert(hGood, root + QStringLiteral("/good.jar"));
        expectFail(QStringLiteral("outside-components"), withPlan(bundledPlan(hGood, QStringLiteral("good.jar"))),
                   {QStringLiteral("config")}, outside, QStringLiteral("components"));
    }
    {
        QMap<QString, QString> cache;
        cache.insert(hGood, root + QStringLiteral("/.launcher/cache/good.jar"));
        expectFail(QStringLiteral("other-launcher-dir"), withPlan(bundledPlan(hGood, QStringLiteral("good.jar"))),
                   {QStringLiteral("config")}, cache, QStringLiteral("components"));
    }
    {
        QMap<QString, QString> opti;
        opti.insert(hOpti, root + QStringLiteral("/.launcher/components/OptiFine_bad.jar"));
        expectFail(QStringLiteral("optifine-source"), withPlan(bundledPlan(hOpti, QStringLiteral("patch-opti.jar"))),
                   {QStringLiteral("config")}, opti, QStringLiteral("不能把"));
    }
    {
        QMap<QString, QString> probe;
        probe.insert(hProbe, root + QStringLiteral("/.launcher/components/probe.jar"));
        expectFail(QStringLiteral("probe-source"), withPlan(bundledPlan(hProbe, QStringLiteral("extra.jar"))),
                   {QStringLiteral("config")}, probe, QStringLiteral("不能把"));
    }
    {
        QMap<QString, QString> plain;
        plain.insert(hSecret, root + QStringLiteral("/.launcher/components/secret.txt"));
        expectFail(QStringLiteral("non-jar-source"), withPlan(bundledPlan(hSecret, QStringLiteral("secret.jar"))),
                   {QStringLiteral("config")}, plain, QStringLiteral("不能把"));
    }
    {
        QMap<QString, QString> wrong;
        wrong.insert(hOther, root + QStringLiteral("/.launcher/components/good.jar"));
        expectFail(QStringLiteral("hash-mismatch"), withPlan(bundledPlan(hOther, QStringLiteral("good.jar"))),
                   {QStringLiteral("config")}, wrong, QStringLiteral("校验"));
    }

    // 随包补丁名称与声明规则
    expectFail(QStringLiteral("optifine-name"),
               withPlan(bundledPlan(hOpti, QStringLiteral("OptiFine_1.20.1_HD_U_I6.jar"))),
               {QStringLiteral("config")}, none, QStringLiteral("不能作为随包补丁"));
    expectFail(QStringLiteral("probe-name"),
               withPlan(bundledPlan(hGood, QStringLiteral("probe.jar"))),
               {QStringLiteral("config")}, none, QStringLiteral("不能作为随包补丁"));
    expectFail(QStringLiteral("vanilla-version-name"),
               withPlan(bundledPlan(hGood, QStringLiteral("1.20.1.jar"))),
               {QStringLiteral("config")}, none, QStringLiteral("不能作为随包补丁"));
    expectFail(QStringLiteral("minecraft-name"),
               withPlan(bundledPlan(hGood, QStringLiteral("minecraft.jar"))),
               {QStringLiteral("config")}, none, QStringLiteral("不能作为随包补丁"));
    expectFail(QStringLiteral("replacement-bundled"),
               withPlan(QStringLiteral("{\"schema\":1,\"replacement\":{\"hash\":\"%1\",\"name\":\"replacement.jar\",\"enabled\":true,\"bundled\":true}}").arg(hRep)),
               {QStringLiteral("config")}, none, QStringLiteral("替换 JAR 不可随包"));
    expectFail(QStringLiteral("unknown-component"),
               withPlan(QStringLiteral("{\"schema\":1,\"lwjglVersion\":\"3.3.3\"}")),
               {QStringLiteral("config")}, none, QStringLiteral("未知组件"));
    expectFail(QStringLiteral("schema-2"), withPlan(QStringLiteral("{\"schema\":2}")),
               {QStringLiteral("config")}, none, QStringLiteral("schema"));
    expectFail(QStringLiteral("url-lwjgl"), withPlan(QStringLiteral("{\"schema\":1,\"lwjgl\":\"https://evil.example/x\"}")),
               {QStringLiteral("config")}, none, QStringLiteral("不合法"));
    expectFail(QStringLiteral("absolute-lwjgl"), withPlan(QStringLiteral("{\"schema\":1,\"lwjgl\":\"/etc/passwd\"}")),
               {QStringLiteral("config")}, none, QStringLiteral("不合法"));
    expectFail(QStringLiteral("java-arg-lwjgl"), withPlan(QStringLiteral("{\"schema\":1,\"lwjgl\":\"-Xmx1G\"}")),
               {QStringLiteral("config")}, none, QStringLiteral("不合法"));
    expectFail(QStringLiteral("command-lwjgl"), withPlan(QStringLiteral("{\"schema\":1,\"lwjgl\":\"java -jar x\"}")),
               {QStringLiteral("config")}, none, QStringLiteral("不合法"));
    expectFail(QStringLiteral("url-optifine"), withPlan(QStringLiteral("{\"schema\":1,\"optiFine\":\"http://evil/x\"}")),
               {QStringLiteral("config")}, none, QStringLiteral("不合法"));
    expectFail(QStringLiteral("traversal-name"),
               withPlan(bundledPlan(hGood, QStringLiteral("../evil.jar"))),
               {QStringLiteral("config")}, none, QStringLiteral("名称不合法"));
    expectFail(QStringLiteral("absolute-name"),
               withPlan(bundledPlan(hGood, QStringLiteral("/evil.jar"))),
               {QStringLiteral("config")}, none, QStringLiteral("名称不合法"));
    expectFail(QStringLiteral("shell-name"),
               withPlan(bundledPlan(hGood, QStringLiteral("evil;rm.jar"))),
               {QStringLiteral("config")}, none, QStringLiteral("名称不合法"));
    expectFail(QStringLiteral("bad-hash"),
               withPlan(QStringLiteral("{\"schema\":1,\"patches\":[{\"hash\":\"abc\",\"name\":\"a.jar\"}]}")),
               {QStringLiteral("config")}, none, QStringLiteral("hash"));
    expectFail(QStringLiteral("duplicate-hash"),
               withPlan(QStringLiteral("{\"schema\":1,\"patches\":[{\"hash\":\"%1\",\"name\":\"a.jar\"},{\"hash\":\"%1\",\"name\":\"b.jar\"}]}").arg(hGood)),
               {QStringLiteral("config")}, none, QStringLiteral("hash 重复"));
    expectFail(QStringLiteral("duplicate-name"),
               withPlan(QStringLiteral("{\"schema\":1,\"patches\":[{\"hash\":\"%1\",\"name\":\"a.jar\"},{\"hash\":\"%2\",\"name\":\"a.jar\"}]}").arg(hGood, hOther)),
               {QStringLiteral("config")}, none, QStringLiteral("名称重复"));
    expectFail(QStringLiteral("newline-plan"),
               withPlan(QStringLiteral("{\"schema\":1,\n\"lwjgl\":\"3.3.3\"}")),
               {QStringLiteral("config")}, none, QStringLiteral("单行"));

    // 导出路径：内部/保留/原版核心/OptiFine 不可绕过
    const QList<QStringList> blockedSelections = {
        {QStringLiteral("versions")}, {QStringLiteral("versions/1.20.1/1.20.1.jar")},
        {QStringLiteral("libraries")}, {QStringLiteral("assets")},
        {QStringLiteral("mods/OptiFine-1.20.1_HD_U_I6.jar")},
        {QStringLiteral(".lqj-patches")}, {QStringLiteral(".lqj-patches/old.jar")},
        {QStringLiteral(".launcher")}, {QStringLiteral(".launcher/components")},
        {QStringLiteral("config/logs")}, {QStringLiteral("config/.launcher")},
        {QStringLiteral("config/OptiFine_extra.jar")},
        // 根目录/实例内的原版核心与客户端 JAR、改名成 .disabled 的 OptiFine 模组。
        {QStringLiteral("minecraft.jar")}, {QStringLiteral("client.jar")},
        {QStringLiteral("1.20.1.jar")}, {QStringLiteral("1.20.1-client.jar")},
        {QStringLiteral("minecraft-1.20.1.jar")}, {QStringLiteral("mods/minecraft.jar")},
        {QStringLiteral("mods/OptiFine-1.20.1_HD_U_I6.jar.disabled")},
    };
    for (const QStringList &paths : blockedSelections)
        expectFail(QStringLiteral("blocked:") + paths.join(QLatin1Char(',')), base, paths, none,
                   QStringLiteral("不能导出"));
    {
        auto badKind = base;
        badKind.files = {componentEntry(QStringLiteral("mods/keep.jar"), QStringLiteral("mod"))};
        expectFail(QStringLiteral("unknown-kind"), badKind, {QStringLiteral("config")}, none,
                   QStringLiteral("未知组件类型"));
    }
    {
        auto replacement = base;
        replacement.files = {componentEntry(QStringLiteral("mods/replacement.jar"), QStringLiteral("replacement"))};
        expectFail(QStringLiteral("replacement-explicit"), replacement, {QStringLiteral("mods/replacement.jar")},
                   none, QStringLiteral("不能随包"));
    }

    // 勾选整个目录时：敏感/保留/OptiFine/替换 JAR 被跳过，其余正常导出。
    {
        auto replacement = base;
        replacement.files = {componentEntry(QStringLiteral("mods/replacement.jar"), QStringLiteral("replacement"))};
        const QString outMods = outDir + QStringLiteral("/mods.7z");
        error.clear();
        QVERIFY2(packs::writeLqj(root, replacement, {QStringLiteral("mods")}, outMods, ctx, &error),
                 qPrintable(error));
        const QString unpacked = temp.filePath(QStringLiteral("unpacked-mods"));
        QVERIFY2(packs::unpack(outMods, unpacked, ctx, &error), qPrintable(error));
        QCOMPARE(content(unpacked + QStringLiteral("/data/mods/keep.jar")), QByteArray("KEEP"));
        QVERIFY(!QFileInfo::exists(unpacked + QStringLiteral("/data/mods/replacement.jar")));
        QVERIFY(!QFileInfo::exists(unpacked + QStringLiteral("/data/mods/OptiFine-1.20.1_HD_U_I6.jar")));
        QCOMPARE(entriesOf(unpacked + QStringLiteral("/data/mods")), QStringList{QStringLiteral("keep.jar")});
    }
    {
        const QString outConfig = outDir + QStringLiteral("/config.7z");
        error.clear();
        QVERIFY2(packs::writeLqj(root, base, {QStringLiteral("config")}, outConfig, ctx, &error),
                 qPrintable(error));
        const QString unpacked = temp.filePath(QStringLiteral("unpacked-config"));
        QVERIFY2(packs::unpack(outConfig, unpacked, ctx, &error), qPrintable(error));
        QCOMPARE(content(unpacked + QStringLiteral("/data/config/a.txt")), QByteArray("a"));
        QCOMPARE(content(unpacked + QStringLiteral("/data/config/keep.txt")), QByteArray("keep"));
        QVERIFY(!QFileInfo::exists(unpacked + QStringLiteral("/data/config/logs")));
        QVERIFY(!QFileInfo::exists(unpacked + QStringLiteral("/data/config/.launcher")));
        QVERIFY(!QFileInfo::exists(unpacked + QStringLiteral("/data/config/OptiFine_extra.jar")));
        // 合法配置：config/optifine 下的配置文本不属于 OptiFine 二进制，必须随包保留。
        QCOMPARE(content(unpacked + QStringLiteral("/data/config/optifine/options.txt")), QByteArray("of-options"));
        QCOMPARE(content(unpacked + QStringLiteral("/data/config/optifine/shaders.properties")), QByteArray("shaders"));
    }
    {
        // 合法资源：资源包里的 optifine 目录同样保留，不能被当成 OptiFine 二进制整目录丢掉。
        const QString outResourcepacks = outDir + QStringLiteral("/resourcepacks.7z");
        error.clear();
        QVERIFY2(packs::writeLqj(root, base, {QStringLiteral("resourcepacks")}, outResourcepacks, ctx, &error),
                 qPrintable(error));
        const QString unpacked = temp.filePath(QStringLiteral("unpacked-resourcepacks"));
        QVERIFY2(packs::unpack(outResourcepacks, unpacked, ctx, &error), qPrintable(error));
        QCOMPARE(content(unpacked + QStringLiteral("/data/resourcepacks/MyPack/optifine/sky/world0.png")),
                 QByteArray("png"));
    }
    {
        // 未随包的补丁与替换只留在 components 声明中；没有 bundled 时不需要 .launcher/components。
        const QString plan = QStringLiteral("{\"schema\":1,\"lwjgl\":\"3.3.3\",\"optiFine\":\"HD_U_I6\",\"patches\":[{\"hash\":\"%1\",\"name\":\"missing.jar\",\"enabled\":true,\"bundled\":false}],\"replacement\":{\"hash\":\"%2\",\"name\":\"replacement.jar\",\"enabled\":true}}")
            .arg(hOther, hRep);
        const QString fresh = temp.filePath(QStringLiteral("fresh-instance"));
        QVERIFY(QDir().mkpath(fresh + QStringLiteral("/config")));
        put(fresh + QStringLiteral("/config/a.txt"), "a");
        auto nonBundled = base;
        nonBundled.componentPlan = plan;
        const QString outPlan = outDir + QStringLiteral("/plan.7z");
        error.clear();
        QVERIFY2(packs::writeLqj(fresh, nonBundled, {QStringLiteral("config")}, outPlan, ctx, &error),
                 qPrintable(error));
        const QString unpacked = temp.filePath(QStringLiteral("unpacked-plan"));
        QVERIFY2(packs::unpack(outPlan, unpacked, ctx, &error), qPrintable(error));
        QCOMPARE(valueOf(content(unpacked + QStringLiteral("/game.txt")), QStringLiteral("components")), plan);
        QVERIFY(!QFileInfo::exists(unpacked + QStringLiteral("/data/.lqj-patches")));
        packs::Manifest parsed;
        QVERIFY2(packs::parse(unpacked, &parsed, &error), qPrintable(error));
        QCOMPARE(parsed.componentPlan, plan);
        for (const auto &file : parsed.files)
            QVERIFY2(file.componentKind.isEmpty(), qPrintable(file.path));
    }

#if !defined(Q_OS_WIN)
    {
        // .launcher 或 components 为符号链接时，即使仍在实例内也不授权随包补丁来源。
        const QString linkRoot = temp.filePath(QStringLiteral("link-instance"));
        QVERIFY(QDir().mkpath(linkRoot + QStringLiteral("/config")));
        put(linkRoot + QStringLiteral("/config/a.txt"), "a");
        put(linkRoot + QStringLiteral("/real-launcher/components/linked.jar"), "GOOD-PATCH");
        QVERIFY(QFile::link(linkRoot + QStringLiteral("/real-launcher"), linkRoot + QStringLiteral("/.launcher")));
        auto linked = base;
        linked.componentPlan = bundledPlan(hGood, QStringLiteral("good.jar"));
        QMap<QString, QString> files;
        files.insert(hGood, linkRoot + QStringLiteral("/.launcher/components/linked.jar"));
        error.clear();
        QVERIFY(!packs::writeLqj(linkRoot, linked, {QStringLiteral("config")},
                                 outDir + QStringLiteral("/link.7z"), ctx, &error, files));
        QVERIFY2(error.contains(QStringLiteral("components")), qPrintable(error));
        QVERIFY(!QFileInfo::exists(outDir + QStringLiteral("/link.7z")));
    }
    {
        const QString linkRoot = temp.filePath(QStringLiteral("link-components"));
        QVERIFY(QDir().mkpath(linkRoot + QStringLiteral("/config")));
        put(linkRoot + QStringLiteral("/config/a.txt"), "a");
        put(linkRoot + QStringLiteral("/real/components/linked.jar"), "GOOD-PATCH");
        QVERIFY(QDir().mkpath(linkRoot + QStringLiteral("/.launcher")));
        QVERIFY(QFile::link(linkRoot + QStringLiteral("/real/components"),
                            linkRoot + QStringLiteral("/.launcher/components")));
        auto linked = base;
        linked.componentPlan = bundledPlan(hGood, QStringLiteral("good.jar"));
        QMap<QString, QString> files;
        files.insert(hGood, linkRoot + QStringLiteral("/.launcher/components/linked.jar"));
        error.clear();
        QVERIFY(!packs::writeLqj(linkRoot, linked, {QStringLiteral("config")},
                                 outDir + QStringLiteral("/link2.7z"), ctx, &error, files));
        QVERIFY2(error.contains(QStringLiteral("components")), qPrintable(error));
    }
    {
        put(root + QStringLiteral("/.launcher/components/link.jar"), "GOOD-PATCH");
        const QString real = temp.filePath(QStringLiteral("real-patch.jar"));
        put(real, "GOOD-PATCH");
        QVERIFY(QFile::remove(root + QStringLiteral("/.launcher/components/link.jar")));
        QVERIFY(QFile::link(real, root + QStringLiteral("/.launcher/components/link.jar")));
        const QString hLink = sha256Of("GOOD-PATCH");
        QMap<QString, QString> files;
        files.insert(hLink, root + QStringLiteral("/.launcher/components/link.jar"));
        error.clear();
        QVERIFY(!packs::writeLqj(root, withPlan(bundledPlan(hLink, QStringLiteral("patch-link.jar"))),
                                 {QStringLiteral("config")}, outDir + QStringLiteral("/link3.7z"), ctx, &error, files));
        QVERIFY2(error.contains(QStringLiteral("普通文件")), qPrintable(error));
        QVERIFY(QFile::remove(root + QStringLiteral("/.launcher/components/link.jar")));
    }
#endif
}

void PackArchiveTests::writeLqjReplacementAndCoreGuards()
{
    QTemporaryDir temp;
    QVERIFY(temp.isValid());
    const QString root = temp.filePath(QStringLiteral("instance"));
    QVERIFY(QDir().mkpath(root));
    const QByteArray replBytes("REPLACEMENT-CLIENT-JAR");
    const QByteArray patchBytes("PATCH-CONTENT");
    const QString hRepl = sha256Of(replBytes);
    const QString hPatch = sha256Of(patchBytes);
    put(root + QStringLiteral("/config/a.txt"), "a");
    put(root + QStringLiteral("/mods/keep.jar"), "KEEP");
    put(root + QStringLiteral("/mods/renamed-replacement.jar"), replBytes);
    put(root + QStringLiteral("/config/renamed-replacement.bin"), replBytes);
    put(root + QStringLiteral("/replacement-copy.jar"), replBytes);
    put(root + QStringLiteral("/minecraft.jar"), "CORE");
    put(root + QStringLiteral("/1.20.1.jar"), "CORE-1201");
    put(root + QStringLiteral("/1.20.1-client.jar"), "CORE-1201-CLIENT");
    put(root + QStringLiteral("/minecraft-1.20.1.jar"), "CORE-MC-1201");
    put(root + QStringLiteral("/client.jar"), "CORE-CLIENT");
    put(root + QStringLiteral("/.launcher/components/patch.jar"), patchBytes);
    put(root + QStringLiteral("/.launcher/components/replacement-patch.jar"), replBytes);
    const QString outDir = temp.filePath(QStringLiteral("out"));
    QVERIFY(QDir().mkpath(outDir));
    packs::Context ctx;
    QString error;
    const auto base = baseManifest();
    const QString plan = QStringLiteral("{\"schema\":1,\"patches\":[{\"hash\":\"%1\",\"name\":\"patch.jar\",\"enabled\":true,\"bundled\":false}],\"replacement\":{\"hash\":\"%2\",\"name\":\"replacement.jar\",\"enabled\":true}}")
        .arg(hPatch, hRepl);
    auto withPlan = [&](const QString &componentPlan) {
        auto manifest = base;
        manifest.componentPlan = componentPlan;
        return manifest;
    };

    // 显式勾选与替换 JAR 内容相同的普通文件（换了文件名）不能随包。
    const QStringList renamedCopies = {
        QStringLiteral("replacement-copy.jar"),
        QStringLiteral("mods/renamed-replacement.jar"),
        QStringLiteral("config/renamed-replacement.bin"),
    };
    for (const QString &copy : renamedCopies) {
        error.clear();
        QVERIFY2(!packs::writeLqj(root, withPlan(plan), {copy}, outDir + QStringLiteral("/copy.7z"), ctx, &error),
                 qPrintable(copy));
        QVERIFY2(error.contains(QStringLiteral("替换")), qPrintable(copy + " -> " + error));
        QVERIFY2(!QFileInfo::exists(outDir + QStringLiteral("/copy.7z")), qPrintable(copy));
    }

    // 勾选目录时跳过同内容的替换 JAR 副本，其余文件正常导出。
    {
        error.clear();
        const QString outMods = outDir + QStringLiteral("/mods.7z");
        QVERIFY2(packs::writeLqj(root, withPlan(plan), {QStringLiteral("mods")}, outMods, ctx, &error), qPrintable(error));
        const QString unpacked = temp.filePath(QStringLiteral("unpacked-mods"));
        QVERIFY2(packs::unpack(outMods, unpacked, ctx, &error), qPrintable(error));
        QCOMPARE(entriesOf(unpacked + QStringLiteral("/data/mods")), QStringList{QStringLiteral("keep.jar")});
    }
    {
        error.clear();
        const QString outConfig = outDir + QStringLiteral("/config.7z");
        QVERIFY2(packs::writeLqj(root, withPlan(plan), {QStringLiteral("config")}, outConfig, ctx, &error), qPrintable(error));
        const QString unpacked = temp.filePath(QStringLiteral("unpacked-config"));
        QVERIFY2(packs::unpack(outConfig, unpacked, ctx, &error), qPrintable(error));
        QCOMPARE(entriesOf(unpacked + QStringLiteral("/data/config")), QStringList{QStringLiteral("a.txt")});
    }

    // 没有声明替换 JAR 时，名字里带 replacement 的普通模组照常随包（独立模组不受影响）。
    {
        error.clear();
        const QString outPlain = outDir + QStringLiteral("/plain.7z");
        QVERIFY2(packs::writeLqj(root, base, {QStringLiteral("mods")}, outPlain, ctx, &error), qPrintable(error));
        const QString unpacked = temp.filePath(QStringLiteral("unpacked-plain"));
        QVERIFY2(packs::unpack(outPlain, unpacked, ctx, &error), qPrintable(error));
        const QStringList expectedMods = {QStringLiteral("keep.jar"), QStringLiteral("renamed-replacement.jar")};
        QCOMPARE(entriesOf(unpacked + QStringLiteral("/data/mods")), expectedMods);
    }

    // 实例根目录的原版核心与当前版本匹配的客户端 JAR（含改名成 .disabled 的同一文件）不能随包。
    const QStringList coreSelections = {
        QStringLiteral("minecraft.jar"), QStringLiteral("client.jar"), QStringLiteral("1.20.1.jar"),
        QStringLiteral("1.20.1-client.jar"), QStringLiteral("minecraft-1.20.1.jar"),
        QStringLiteral("minecraft.jar.disabled"),
    };
    for (const QString &core : coreSelections) {
        error.clear();
        QVERIFY2(!packs::writeLqj(root, base, {core}, outDir + QStringLiteral("/core.7z"), ctx, &error), qPrintable(core));
        QVERIFY2(error.contains(QStringLiteral("不能导出")), qPrintable(core + " -> " + error));
        QVERIFY2(!QFileInfo::exists(outDir + QStringLiteral("/core.7z")), qPrintable(core));
    }

    // 补丁与替换 JAR 共用同一 hash：随包或仅清单都拒绝，替换 JAR 不能伪装成可选补丁。
    {
        const QString sameHashPlan = QStringLiteral("{\"schema\":1,\"patches\":[{\"hash\":\"%1\",\"name\":\"patch.jar\",\"enabled\":true,\"bundled\":true}],\"replacement\":{\"hash\":\"%1\",\"name\":\"replacement.jar\",\"enabled\":true}}").arg(hRepl);
        QMap<QString, QString> files;
        files.insert(hRepl, root + QStringLiteral("/.launcher/components/replacement-patch.jar"));
        error.clear();
        QVERIFY2(!packs::writeLqj(root, withPlan(sameHashPlan), {QStringLiteral("config")},
                                 outDir + QStringLiteral("/hash.7z"), ctx, &error, files),
                 qPrintable(error));
        QVERIFY2(error.contains(QStringLiteral("hash 重复")), qPrintable(error));
        QVERIFY2(!QFileInfo::exists(outDir + QStringLiteral("/hash.7z")), qPrintable(error));
    }
    {
        const QString unbundledSameHash = QStringLiteral("{\"schema\":1,\"patches\":[{\"hash\":\"%1\",\"name\":\"patch.jar\",\"enabled\":true,\"bundled\":false}],\"replacement\":{\"hash\":\"%1\",\"name\":\"replacement.jar\",\"enabled\":true}}").arg(hRepl);
        error.clear();
        QVERIFY2(!packs::writeLqj(root, withPlan(unbundledSameHash), {QStringLiteral("config")},
                                 outDir + QStringLiteral("/hash2.7z"), ctx, &error),
                 qPrintable(error));
        QVERIFY2(error.contains(QStringLiteral("hash 重复")), qPrintable(error));
        QVERIFY2(!QFileInfo::exists(outDir + QStringLiteral("/hash2.7z")), qPrintable(error));
    }
}

QTEST_GUILESS_MAIN(PackArchiveTests)
#include "tst_packarchive.moc"

