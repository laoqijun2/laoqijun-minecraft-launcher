#include "componentjars.h"
#include "componentstate.h"

#include <QtTest>
#include <QCryptographicHash>
#include <QDir>
#include <QDirIterator>
#include <QFile>
#include <QFileInfo>
#include <QMap>
#include <QSet>
#include <QTemporaryDir>
#include <QUrl>

#include <archive.h>
#include <archive_entry.h>

#if defined(Q_OS_LINUX)
#include <locale.h>
#endif

// tst_componentjars：实例组件 JAR 的导入校验、缓存与客户端合成。
//
// 测试不读取任何真实游戏文件：每个用例都用自己写出的最小虚拟 JAR（raw zip 或
// libarchive 写的 tar），只操作 QTemporaryDir 下的实例/共享目录，并核对共享客户端
// 与来源文件未被改写、缓存之外没有多余文件。

namespace {

// ---- 基础文件工具 ----

bool writeBytes(const QString &path, const QByteArray &data)
{
    const QString parent = QFileInfo(path).absolutePath();
    if (!parent.isEmpty() && !QDir().mkpath(parent)) return false;
    QFile file(path);
    if (!file.open(QIODevice::WriteOnly)) return false;
    return file.write(data) == data.size();
}

QByteArray readBytes(const QString &path)
{
    QFile file(path);
    return file.open(QIODevice::ReadOnly) ? file.readAll() : QByteArray();
}

QString sha256Hex(const QByteArray &data)
{
    return QString::fromLatin1(QCryptographicHash::hash(data, QCryptographicHash::Sha256).toHex());
}

QStringList filesUnder(const QString &root)
{
    QStringList result;
    QDirIterator it(root, QDir::Files | QDir::Hidden | QDir::System | QDir::NoDotAndDotDot,
                    QDirIterator::Subdirectories);
    while (it.hasNext()) result.append(QDir(root).relativeFilePath(it.next()));
    result.sort();
    return result;
}

// ---- 最小 JAR 构造器（测试独立实现，不调用被测代码）----
//
// 直接写出 store 方式的 ZIP：可以精确控制条目名（含 ../、绝对路径、反斜杠、重复项、
// 仅大小写不同的同名项）与 Unix 模式（含符号链接），不依赖外部 zip 命令与 locale。

quint32 crc32Of(const QByteArray &data)
{
    quint32 crc = 0xFFFFFFFFu;
    for (const char raw : data) {
        crc ^= static_cast<unsigned char>(raw);
        for (int bit = 0; bit < 8; ++bit) crc = (crc >> 1) ^ (0xEDB88320u & (0u - (crc & 1u)));
    }
    return crc ^ 0xFFFFFFFFu;
}

void append16(QByteArray &out, quint32 value)
{
    out.append(char(value & 0xff));
    out.append(char((value >> 8) & 0xff));
}

void append32(QByteArray &out, quint32 value)
{
    for (int i = 0; i < 4; ++i) out.append(char((value >> (8 * i)) & 0xff));
}

struct JarFile {
    QString name;
    QByteArray data;
    quint32 mode = 0100644; // 普通文件
};

JarFile fileEntry(const QString &name, const QByteArray &data)
{
    return JarFile{name, data, 0100644};
}

JarFile dirEntry(const QString &name)
{
    return JarFile{name.endsWith(QLatin1Char('/')) ? name : name + QLatin1Char('/'), QByteArray(), 0040755};
}

JarFile symlinkEntry(const QString &name, const QString &target)
{
    return JarFile{name, target.toUtf8(), 0120777};
}

bool writeJar(const QString &path, const QList<JarFile> &entries)
{
    QByteArray out;
    struct Central {
        quint32 offset = 0;
        quint32 crc = 0;
        quint32 size = 0;
        QByteArray name;
        quint32 mode = 0;
    };
    QList<Central> centrals;
    for (const JarFile &item : entries) {
        Central central;
        central.offset = quint32(out.size());
        central.name = item.name.toUtf8();
        central.size = quint32(item.data.size());
        central.crc = crc32Of(item.data);
        central.mode = item.mode;
        append32(out, 0x04034b50u);
        append16(out, 20);
        append16(out, 0x0800); // UTF-8 名称
        append16(out, 0);      // 存储，不压缩
        append16(out, 0);      // 修改时间
        append16(out, 0);      // 修改日期
        append32(out, central.crc);
        append32(out, central.size);
        append32(out, central.size);
        append16(out, quint32(central.name.size()));
        append16(out, 0);
        out.append(central.name);
        out.append(item.data);
        centrals.append(central);
    }
    const quint32 cdOffset = quint32(out.size());
    for (const Central &central : centrals) {
        append32(out, 0x02014b50u);
        append16(out, 0x031E); // 由 Unix 创建，版本 3.0
        append16(out, 20);
        append16(out, 0x0800);
        append16(out, 0);
        append16(out, 0);
        append16(out, 0);
        append32(out, central.crc);
        append32(out, central.size);
        append32(out, central.size);
        append16(out, quint32(central.name.size()));
        append16(out, 0);
        append16(out, 0);
        append16(out, 0); // 磁盘号
        append16(out, 0); // 内部属性
        append32(out, (central.mode & 0xFFFFu) << 16); // 外部属性：Unix 模式
        append32(out, central.offset);
        out.append(central.name);
    }
    const quint32 cdSize = quint32(out.size()) - cdOffset;
    append32(out, 0x06054b50u);
    append16(out, 0);
    append16(out, 0);
    append16(out, quint32(centrals.size()));
    append16(out, quint32(centrals.size()));
    append32(out, cdSize);
    append32(out, cdOffset);
    append16(out, 0);
    return writeBytes(path, out);
}

// 用 libarchive 写一个 tar，用于验证非 ZIP 归档被拒绝。
bool writeTar(const QString &path, const QByteArray &data)
{
    archive *writer = archive_write_new();
    if (!writer) return false;
    bool ok = archive_write_set_format_pax_restricted(writer) == ARCHIVE_OK;
    if (ok) ok = archive_write_open_filename(writer, QFile::encodeName(path).constData()) == ARCHIVE_OK;
    if (ok) {
        archive_entry *entry = archive_entry_new();
        archive_entry_set_pathname(entry, "a.txt");
        archive_entry_set_filetype(entry, AE_IFREG);
        archive_entry_set_size(entry, data.size());
        archive_entry_set_perm(entry, 0644);
        ok = archive_write_header(writer, entry) == ARCHIVE_OK;
        archive_entry_free(entry);
        if (ok && !data.isEmpty())
            ok = archive_write_data(writer, data.constData(), size_t(data.size())) == data.size();
    }
    if (ok) archive_write_close(writer);
    archive_write_free(writer);
    return ok;
}

// ---- 读取合成结果（独立实现）----

struct JarContents {
    bool ok = false;
    QStringList order;
    QMap<QString, QByteArray> entries;
};

JarContents readJar(const QString &path)
{
    JarContents result;
    archive *reader = archive_read_new();
    if (!reader) return result;
    archive_read_support_filter_all(reader);
    archive_read_support_format_zip(reader);
    if (archive_read_open_filename(reader, QFile::encodeName(path).constData(), 65536) != ARCHIVE_OK) {
        archive_read_free(reader);
        return result;
    }
    archive_entry *entry = nullptr;
    bool complete = true;
    QByteArray chunk(65536, Qt::Uninitialized);
    while (true) {
        const int rc = archive_read_next_header(reader, &entry);
        if (rc == ARCHIVE_EOF) break;
        if (rc != ARCHIVE_OK) {
            complete = false;
            break;
        }
        const char *utf8 = archive_entry_pathname_utf8(entry);
        const QString name = utf8 ? QString::fromUtf8(utf8) : QString();
        QByteArray data;
        while (true) {
            const la_ssize_t got = archive_read_data(reader, chunk.data(), chunk.size());
            if (got == 0) break;
            if (got < 0) {
                complete = false;
                break;
            }
            data.append(chunk.constData(), int(got));
        }
        if (!complete) break;
        result.order.append(name);
        result.entries.insert(name, data);
    }
    archive_read_free(reader);
    result.ok = complete;
    return result;
}

// ---- 清单解析辅助（独立实现）----

QStringList logicalManifestLines(const QByteArray &manifest)
{
    QStringList physical;
    QString current;
    const QString text = QString::fromUtf8(manifest);
    for (int i = 0; i < text.size(); ++i) {
        const QChar ch = text.at(i);
        if (ch == QLatin1Char('\r')) {
            if (i + 1 < text.size() && text.at(i + 1) == QLatin1Char('\n')) ++i;
            physical.append(current);
            current.clear();
        } else if (ch == QLatin1Char('\n')) {
            physical.append(current);
            current.clear();
        } else {
            current.append(ch);
        }
    }
    if (!current.isEmpty()) physical.append(current);
    QStringList logical;
    for (const QString &line : physical) {
        if (line.startsWith(QLatin1Char(' '))) {
            if (!logical.isEmpty()) logical.last() += line.mid(1);
        } else {
            logical.append(line);
        }
    }
    return logical;
}

QString manifestAttr(const QByteArray &manifest, const QString &name)
{
    for (const QString &line : logicalManifestLines(manifest)) {
        if (line.isEmpty()) break;
        const int colon = line.indexOf(QLatin1Char(':'));
        if (colon <= 0) continue;
        if (line.left(colon).compare(name, Qt::CaseInsensitive) != 0) continue;
        QString value = line.mid(colon + 1);
        if (value.startsWith(QLatin1Char(' '))) value.remove(0, 1);
        return value;
    }
    return {};
}

bool manifestLinesWithinLimit(const QByteArray &manifest, int limit = 72)
{
    for (const QByteArray &raw : manifest.split('\n')) {
        QByteArray line = raw;
        if (line.endsWith('\r')) line.chop(1);
        if (line.size() > limit) return false;
    }
    return true;
}

// ---- 固定夹具 ----

const QByteArray kBaseManifest = QByteArray(
    "Manifest-Version: 1.0\r\n"
    "Main-Class: net.minecraft.client.main.Main\r\n"
    "Multi-Release: true\r\n"
    "SHA-256-Digest-Manifest: 0000000000000000000000000000000000000000000000000000000000000000\r\n"
    "\r\n"
    "Name: base/Base.class\r\n"
    "SHA-256-Digest: 1111111111111111111111111111111111111111111111111111111111111111\r\n"
    "\r\n");

// 带签名块的虚拟原版客户端：META-INF 顶层签名文件与 INDEX.LIST 应在合成时去掉；
// 子目录里的同名文件（KEEP.SF）与 services/versions 必须保留。
QList<JarFile> baseEntries()
{
    return {
        fileEntry("META-INF/MANIFEST.MF", kBaseManifest),
        dirEntry("assets/"),
        fileEntry("base/Base.class", "base-class-bytes"),
        fileEntry("shared.txt", "base-shared"),
        fileEntry("override.txt", "base-override"),
        fileEntry("assets/中文.txt", "中文内容"),
        fileEntry("META-INF/BASE.SF", "base-sf"),
        fileEntry("META-INF/BASE.RSA", "base-rsa"),
        fileEntry("META-INF/BASE.DSA", "base-dsa"),
        fileEntry("META-INF/BASE.EC", "base-ec"),
        fileEntry("META-INF/BASE.SIG", "base-sig-ext"),
        fileEntry("META-INF/SIG-BASE", "base-sig-block"),
        fileEntry("META-INF/INDEX.LIST", "base-index"),
        fileEntry("META-INF/services/demo.Service", "demo.Impl"),
        fileEntry("META-INF/versions/9/demo/V9.class", "v9-class"),
        fileEntry("META-INF/SUB/KEEP.SF", "nested-keep"),
    };
}

QList<JarFile> patch1Entries()
{
    return {
        fileEntry("META-INF/MANIFEST.MF",
                   "Manifest-Version: 1.0\r\n"
                   "Launcher-Agent-Class: demo.Agent\r\n"
                   "SHA-256-Digest-Manifest: 2222222222222222222222222222222222222222222222222222222222222222\r\n"
                   "\r\n"),
        fileEntry("override.txt", "p1-override"),
        fileEntry("shared.txt", "p1-shared"),
        fileEntry("p1.txt", "p1"),
        fileEntry("assets/别名.txt", "别名内容"),
        fileEntry("META-INF/PATCH.SF", "patch-sf"),
    };
}

QList<JarFile> patch2Entries()
{
    return {
        fileEntry("META-INF/MANIFEST.MF",
                   "Manifest-Version: 1.0\r\nMain-Class: demo.OverrideMain\r\n\r\n"),
        fileEntry("override.txt", "p2-override"),
        fileEntry("shared.txt", "p2-shared"),
        fileEntry("p2/New.class", "p2"),
    };
}

QList<JarFile> replacementEntries()
{
    return {
        fileEntry("META-INF/MANIFEST.MF",
                   "Manifest-Version: 1.0\r\n"
                   "Main-Class: replaced.Main\r\n"
                   "Multi-Release: true\r\n"
                   "SHA-256-Digest-Manifest: 3333333333333333333333333333333333333333333333333333333333333333\r\n"
                   "\r\n"),
        fileEntry("rep/Only.class", "rep-class"),
        fileEntry("shared.txt", "rep-shared"),
        fileEntry("override.txt", "rep-override"),
        fileEntry("META-INF/REP.SF", "rep-sf"),
        fileEntry("META-INF/services/demo.Service", "rep.Impl"),
        fileEntry("META-INF/versions/9/demo/V9.class", "rep-v9"),
    };
}

#if defined(Q_OS_LINUX)
// 在 C locale 下调用被测代码，离开作用域时恢复，验证实现内部的 UTF-8 保护。
class CLocaleGuard {
public:
    CLocaleGuard()
    {
        const char *current = setlocale(LC_CTYPE, nullptr);
        if (current) saved = QByteArray(current);
        setlocale(LC_CTYPE, "C");
    }
    ~CLocaleGuard()
    {
        if (!saved.isEmpty()) setlocale(LC_CTYPE, saved.constData());
    }

private:
    QByteArray saved;
};
#else
class CLocaleGuard {};
#endif

} // namespace

class TestComponentJars : public QObject
{
    Q_OBJECT

private slots:
    void initTestCase();
    void artifactPathShape();
    void hasCoreChangeSemantics();
    void importValidJar();
    void importRejectsDangerousPaths_data();
    void importRejectsDangerousPaths();
    void importRejectsSymlink();
    void importRejectsDuplicatesAndConflicts();
    void importRejectsOversize();
    void importRejectsInvalidArchive();
    void importRejectsBadManifest();
    void prepareNoCoreChange();
    void prepareReplacementOnly();
    void prepareOverlayWithReplacement();
    void preparePatchOrderLastWins();
    void prepareDisabledItemsIgnored();
    void prepareCancellation();
    void prepareCacheHitAndCorruption();
    void prepareSourceChangeAndBlobCorruption();
    void prepareRestoresPreviousPlan();
    void prepareManifestWrappingAndDefaults();
    void prepareErrorCases();
    void prepareLimits();
    void nonAsciiNamesSurviveCLocale();
    void writesOnlyInsideInstanceCache();
    void importCacheBoundaryAndSource();
    void prepareCacheBoundary();
};

void TestComponentJars::initTestCase()
{
#if defined(Q_OS_LINUX)
    // 测试自身写/读 UTF-8 文件名的 JAR；生产实现内部另有 locale 保护（见 CLocale 用例）。
    for (const char *name : {"C.UTF-8", "C.utf8", "en_US.UTF-8", "en_US.utf8"}) {
        if (setlocale(LC_CTYPE, name)) break;
    }
#endif
}

void TestComponentJars::artifactPathShape()
{
    const QString hash(64, QLatin1Char('a'));
    const QString dir = QDir::tempPath() + QStringLiteral("/some-instance");
    QCOMPARE(components::artifactPath(dir, hash),
             dir + "/.launcher/components/blobs/" + hash + ".jar");
    QVERIFY(components::artifactPath(dir, hash.toUpper()).isEmpty());
    QVERIFY(components::artifactPath(dir, QString(63, QLatin1Char('a'))).isEmpty());
    QVERIFY(components::artifactPath(dir, QString(64, QLatin1Char('g'))).isEmpty());
    QVERIFY(components::artifactPath(dir, QStringLiteral("../../etc/passwd")).isEmpty());
    QVERIFY(components::artifactPath(dir, hash + QStringLiteral("/../x")).isEmpty());
    QVERIFY(components::artifactPath(QString(), hash).isEmpty());
}

void TestComponentJars::hasCoreChangeSemantics()
{
    components::Plan plan;
    QVERIFY(!components::hasCoreChange(plan));

    plan.loader = QStringLiteral("fabric");
    plan.loaderVersion = QStringLiteral("0.15.0");
    plan.optiFine = QStringLiteral("HD_U_I6");
    plan.lwjgl = QStringLiteral("3.3.3");
    QVERIFY(!components::hasCoreChange(plan));

    components::Patch patch;
    patch.hash = QString(64, QLatin1Char('a'));
    patch.name = QStringLiteral("p.jar");
    plan.patches.append(patch);
    QVERIFY(components::hasCoreChange(plan));
    plan.patches[0].enabled = false;
    QVERIFY(!components::hasCoreChange(plan));
    plan.patches[0].enabled = true;
    plan.patches[0].hash.clear();
    QVERIFY(!components::hasCoreChange(plan));
    plan.patches.clear();

    plan.replacement = QString(64, QLatin1Char('b'));
    plan.replacementEnabled = true;
    QVERIFY(components::hasCoreChange(plan));
    plan.replacementEnabled = false;
    QVERIFY(!components::hasCoreChange(plan));
    plan.replacement.clear();
    plan.replacementEnabled = true;
    QVERIFY(!components::hasCoreChange(plan));
}

void TestComponentJars::importValidJar()
{
    QTemporaryDir dir;
    QVERIFY(dir.isValid());
    const QString inst = dir.filePath(QStringLiteral("instances/inst"));
    const QString source = dir.filePath(QStringLiteral("incoming/custom.jar"));
    QVERIFY(writeJar(source, {
        fileEntry("META-INF/MANIFEST.MF", kBaseManifest),
        dirEntry("assets/"),
        fileEntry("base/Base.class", "base-class"),
        fileEntry("assets/中文.txt", "中文内容"),
        fileEntry("META-INF/BASE.SF", "sig"),
        fileEntry("META-INF/services/demo.Service", "demo.Impl"),
    }));
    const QByteArray original = readBytes(source);
    QVERIFY(!original.isEmpty());

    QString hash;
    QString error;
    QVERIFY2(components::importArtifact(inst, source, &hash, &error), qPrintable(error));
    QVERIFY(error.isEmpty());
    QCOMPARE(hash, sha256Hex(original));
    const QString artifact = components::artifactPath(inst, hash);
    QVERIFY(artifact.endsWith("/.launcher/components/blobs/" + hash + ".jar"));
    QVERIFY(QFileInfo(artifact).isFile());
    QCOMPARE(readBytes(artifact), original);
    QCOMPARE(readBytes(source), original); // 来源文件不被改写

    // 同一来源再次导入：复用同一哈希与缓存。
    QString hash2;
    QVERIFY2(components::importArtifact(inst, source, &hash2, &error), qPrintable(error));
    QCOMPARE(hash2, hash);
    QCOMPARE(readBytes(artifact), original);

    // 来源变化：导出新哈希与新缓存，旧缓存保持原样（来源变化失效而非覆盖旧内容）。
    QVERIFY(writeJar(source, {
        fileEntry("META-INF/MANIFEST.MF", "Manifest-Version: 1.0\r\n\r\n"),
        fileEntry("changed.txt", "v2"),
    }));
    const QByteArray changed = readBytes(source);
    QString hash3;
    QVERIFY2(components::importArtifact(inst, source, &hash3, &error), qPrintable(error));
    QVERIFY(hash3 != hash);
    QCOMPARE(hash3, sha256Hex(changed));
    QCOMPARE(readBytes(components::artifactPath(inst, hash)), original);
    QCOMPARE(readBytes(components::artifactPath(inst, hash3)), changed);

    // 缓存文件损坏：再次导入同一来源时原子替换为正确内容。
    QVERIFY(writeBytes(artifact, "corrupted cache"));
    QString hash4;
    QVERIFY2(components::importArtifact(inst, source, &hash4, &error), qPrintable(error));
    QCOMPARE(readBytes(components::artifactPath(inst, hash4)), changed);
}

void TestComponentJars::importRejectsDangerousPaths_data()
{
    QTest::addColumn<QString>("entryName");
    QTest::newRow("parent-dir") << QStringLiteral("../evil.txt");
    QTest::newRow("nested-parent") << QStringLiteral("a/../../evil.txt");
    QTest::newRow("backslash-parent")
        << (QStringLiteral("..") + QChar(0x5c) + QStringLiteral("evil.txt"));
    QTest::newRow("absolute") << QStringLiteral("/abs.txt");
    QTest::newRow("drive-slash") << QStringLiteral("C:/evil.txt");
    QTest::newRow("drive-relative") << QStringLiteral("C:evil.txt");
    QTest::newRow("double-slash") << QStringLiteral("a//b.txt");
    QTest::newRow("dot-prefix") << QStringLiteral("./a.txt");
    QTest::newRow("dot-segment") << QStringLiteral("a/./b.txt");
    QTest::newRow("parent-segment") << QStringLiteral("a/../b.txt");
    QTest::newRow("windows-device") << QStringLiteral("CON");
    QTest::newRow("windows-device-in-dir") << QStringLiteral("a/NUL.txt");
    QTest::newRow("windows-device-com") << QStringLiteral("a/COM1");
    QTest::newRow("control-char")
        << (QStringLiteral("bad") + QChar(0x01) + QStringLiteral("name.txt"));
}

void TestComponentJars::importRejectsDangerousPaths()
{
    QFETCH(QString, entryName);
    QTemporaryDir dir;
    QVERIFY(dir.isValid());
    const QString inst = dir.filePath(QStringLiteral("instances/inst"));
    const QString source = dir.filePath(QStringLiteral("incoming/evil.jar"));
    QVERIFY(writeJar(source, {fileEntry(entryName, "evil")}));
    QString hash;
    QString error;
    QVERIFY(!components::importArtifact(inst, source, &hash, &error));
    QVERIFY(hash.isEmpty());
    QVERIFY2(error.contains(QStringLiteral("不安全")), qPrintable(error));
    QVERIFY(!QFileInfo::exists(inst + QStringLiteral("/.launcher")));
    QVERIFY(!QFileInfo::exists(dir.filePath(QStringLiteral("evil.txt"))));
}

void TestComponentJars::importRejectsSymlink()
{
    QTemporaryDir dir;
    QVERIFY(dir.isValid());
    const QString inst = dir.filePath(QStringLiteral("instances/inst"));
    const QString source = dir.filePath(QStringLiteral("incoming/links.jar"));
    QString hash;
    QString error;

    // 指向实例外的链接。
    QVERIFY(writeJar(source, {
        fileEntry("ok.txt", "ok"),
        symlinkEntry("link.txt", "../outside.txt"),
    }));
    QVERIFY(!components::importArtifact(inst, source, &hash, &error));
    QVERIFY(hash.isEmpty());
    QVERIFY2(error.contains(QStringLiteral("链接")), qPrintable(error));
    QVERIFY(!QFileInfo::exists(dir.filePath(QStringLiteral("outside.txt"))));

    // 即使指向包内普通文件也拒绝任何链接条目。
    QVERIFY(writeJar(source, {
        fileEntry("ok.txt", "ok"),
        symlinkEntry("link.txt", "ok.txt"),
    }));
    QVERIFY(!components::importArtifact(inst, source, &hash, &error));
    QVERIFY2(error.contains(QStringLiteral("链接")), qPrintable(error));
    QVERIFY(!QFileInfo::exists(inst + QStringLiteral("/.launcher")));
}

void TestComponentJars::importRejectsDuplicatesAndConflicts()
{
    QTemporaryDir dir;
    QVERIFY(dir.isValid());
    const QString inst = dir.filePath(QStringLiteral("instances/inst"));
    const QString source = dir.filePath(QStringLiteral("incoming/dup.jar"));
    QString hash;
    QString error;

    QVERIFY(writeJar(source, {fileEntry("dup.txt", "one"), fileEntry("dup.txt", "two")}));
    QVERIFY(!components::importArtifact(inst, source, &hash, &error));
    QVERIFY2(error.contains(QStringLiteral("重复")), qPrintable(error));

    QVERIFY(writeJar(source, {fileEntry("Case.txt", "a"), fileEntry("case.txt", "b")}));
    QVERIFY(!components::importArtifact(inst, source, &hash, &error));
    QVERIFY2(error.contains(QStringLiteral("同名冲突")), qPrintable(error));

    // 普通文件与同名目录（文件在前）。
    QVERIFY(writeJar(source, {fileEntry("dir", "file"), fileEntry("dir/child.txt", "c")}));
    QVERIFY(!components::importArtifact(inst, source, &hash, &error));
    QVERIFY2(error.contains(QStringLiteral("文件与目录同名")), qPrintable(error));

    // 普通文件与同名目录（目录在前）。
    QVERIFY(writeJar(source, {fileEntry("dir/child.txt", "c"), fileEntry("dir", "file")}));
    QVERIFY(!components::importArtifact(inst, source, &hash, &error));
    QVERIFY2(error.contains(QStringLiteral("文件与目录同名")), qPrintable(error));

    // 目录项与文件项同名。
    QVERIFY(writeJar(source, {dirEntry("dir"), fileEntry("dir", "file")}));
    QVERIFY(!components::importArtifact(inst, source, &hash, &error));
    QVERIFY(error.contains(QStringLiteral("重复")) || error.contains(QStringLiteral("同名冲突"))
            || error.contains(QStringLiteral("文件与目录同名")));

    QVERIFY(!QFileInfo::exists(inst + QStringLiteral("/.launcher")));
}

void TestComponentJars::importRejectsOversize()
{
    QTemporaryDir dir;
    QVERIFY(dir.isValid());
    const QString inst = dir.filePath(QStringLiteral("instances/inst"));
    const QString source = dir.filePath(QStringLiteral("incoming/big.jar"));
    QString hash;
    QString error;

    // 源文件本身过大。
    QVERIFY(writeJar(source, {fileEntry("a.txt", "x")}));
    components::JarLimits limits;
    limits.maxArchiveBytes = 16;
    QVERIFY(!components::importArtifact(inst, source, &hash, &error, limits));
    QVERIFY2(error.contains(QStringLiteral("过大")), qPrintable(error));

    // 单个条目解压后过大。
    QVERIFY(writeJar(source, {fileEntry("a.txt", QByteArray(2048, 'A'))}));
    limits = {};
    limits.maxEntryBytes = 1024;
    QVERIFY(!components::importArtifact(inst, source, &hash, &error, limits));
    QVERIFY2(error.contains(QStringLiteral("条目过大")), qPrintable(error));

    // 解压后总大小过大。
    QVERIFY(writeJar(source, {fileEntry("a.txt", QByteArray(1000, 'A')),
                              fileEntry("b.txt", QByteArray(1000, 'B'))}));
    limits = {};
    limits.maxEntryBytes = 1024;
    limits.maxTotalBytes = 1500;
    QVERIFY(!components::importArtifact(inst, source, &hash, &error, limits));
    QVERIFY2(error.contains(QStringLiteral("总大小过大")), qPrintable(error));

    // 条目数过多。
    QVERIFY(writeJar(source, {fileEntry("1.txt", "1"), fileEntry("2.txt", "2"),
                              fileEntry("3.txt", "3"), fileEntry("4.txt", "4")}));
    limits = {};
    limits.maxEntries = 3;
    QVERIFY(!components::importArtifact(inst, source, &hash, &error, limits));
    QVERIFY2(error.contains(QStringLiteral("条目过多")), qPrintable(error));

    // 清单过大。
    QVERIFY(writeJar(source, {fileEntry("META-INF/MANIFEST.MF",
                                        "Manifest-Version: 1.0\r\nComment: "
                                        + QByteArray(300, 'x') + "\r\n\r\n")}));
    limits = {};
    limits.maxManifestBytes = 128;
    QVERIFY(!components::importArtifact(inst, source, &hash, &error, limits));
    QVERIFY2(error.contains(QStringLiteral("MANIFEST.MF 过大")), qPrintable(error));

    // 路径过长。
    QVERIFY(writeJar(source, {fileEntry("long/path/name.txt", "x")}));
    limits = {};
    limits.maxPathBytes = 12;
    QVERIFY(!components::importArtifact(inst, source, &hash, &error, limits));
    QVERIFY2(error.contains(QStringLiteral("路径过长")), qPrintable(error));

    // 默认上限下同一内容可以导入。
    QVERIFY(writeJar(source, {fileEntry("a.txt", "x"), fileEntry("b.txt", "y")}));
    QVERIFY2(components::importArtifact(inst, source, &hash, &error), qPrintable(error));
    QCOMPARE(hash, sha256Hex(readBytes(source)));
    QVERIFY(!QFileInfo::exists(dir.filePath(QStringLiteral("evil.txt"))));
}

void TestComponentJars::importRejectsInvalidArchive()
{
    QTemporaryDir dir;
    QVERIFY(dir.isValid());
    const QString inst = dir.filePath(QStringLiteral("instances/inst"));
    const QString source = dir.filePath(QStringLiteral("incoming/bad.jar"));
    QString hash;
    QString error;

    // 纯文本。
    QVERIFY(writeBytes(source, "this is not a zip archive"));
    QVERIFY(!components::importArtifact(inst, source, &hash, &error));
    QVERIFY2(error.contains(QStringLiteral("不是有效")), qPrintable(error));

    // 空文件。
    QVERIFY(writeBytes(source, QByteArray()));
    QVERIFY(!components::importArtifact(inst, source, &hash, &error));
    QVERIFY(error.contains(QStringLiteral("JAR")));

    // 截断的 ZIP。
    const QString valid = dir.filePath(QStringLiteral("incoming/valid.jar"));
    QVERIFY(writeJar(valid, {fileEntry("a.txt", "hello"), fileEntry("b.txt", "world")}));
    const QByteArray full = readBytes(valid);
    QVERIFY(writeBytes(source, full.left(full.size() - 8)));
    QVERIFY(!components::importArtifact(inst, source, &hash, &error));
    QVERIFY(error.contains(QStringLiteral("JAR")));

    // 非 ZIP 归档（tar）即使能被 libarchive 读取也拒绝。
    QVERIFY(writeTar(source, "inside a tar"));
    QVERIFY(!components::importArtifact(inst, source, &hash, &error));
    QVERIFY2(error.contains(QStringLiteral("不是有效")), qPrintable(error));

    // 不存在的文件。
    QVERIFY(!components::importArtifact(inst, dir.filePath(QStringLiteral("incoming/missing.jar")),
                                        &hash, &error));
    QVERIFY2(error.contains(QStringLiteral("找不到")), qPrintable(error));

    QVERIFY(!QFileInfo::exists(inst + QStringLiteral("/.launcher")));
}

void TestComponentJars::importRejectsBadManifest()
{
    QTemporaryDir dir;
    QVERIFY(dir.isValid());
    const QString inst = dir.filePath(QStringLiteral("instances/inst"));
    const QString source = dir.filePath(QStringLiteral("incoming/badmanifest.jar"));
    QString hash;
    QString error;

    // 属性行缺少冒号。
    QVERIFY(writeJar(source, {fileEntry("META-INF/MANIFEST.MF",
                                        "Manifest-Version: 1.0\r\nno colon here\r\n\r\n")}));
    QVERIFY(!components::importArtifact(inst, source, &hash, &error));
    QVERIFY2(error.contains(QStringLiteral("MANIFEST.MF 无效")), qPrintable(error));

    // 开头就是续行（前面没有属性）。
    QVERIFY(writeJar(source, {fileEntry("META-INF/MANIFEST.MF",
                                        " orphan\r\nManifest-Version: 1.0\r\n\r\n")}));
    QVERIFY(!components::importArtifact(inst, source, &hash, &error));
    QVERIFY2(error.contains(QStringLiteral("MANIFEST.MF 无效")), qPrintable(error));

    // 非 UTF-8 清单。
    QByteArray raw = QByteArray("Manifest-Version: 1.0\r\nX: ") + char(0xff) + char(0xfe)
                     + QByteArray("\r\n\r\n");
    QVERIFY(writeJar(source, {fileEntry("META-INF/MANIFEST.MF", raw)}));
    QVERIFY(!components::importArtifact(inst, source, &hash, &error));
    QVERIFY2(error.contains(QStringLiteral("MANIFEST.MF 无效")), qPrintable(error));

    // 命名节里的未知内容按规范忽略，不影响导入。
    QVERIFY(writeJar(source, {fileEntry("META-INF/MANIFEST.MF",
                                        "Manifest-Version: 1.0\r\n\r\nName: x\r\nnot a pair\r\n"),
                              fileEntry("a.txt", "a")}));
    QVERIFY2(components::importArtifact(inst, source, &hash, &error), qPrintable(error));
    QCOMPARE(hash, sha256Hex(readBytes(source)));

    QVERIFY(!QFileInfo::exists(inst + QStringLiteral("/.launcher/components/blobs/"))
            || QDir(inst + QStringLiteral("/.launcher/components/blobs"))
                       .entryList(QDir::Files | QDir::Hidden)
                       .size() == 1);
}

void TestComponentJars::prepareNoCoreChange()
{
    QTemporaryDir dir;
    QVERIFY(dir.isValid());
    const QString inst = dir.filePath(QStringLiteral("instances/inst"));
    const QString base = dir.filePath(QStringLiteral("shared/client.jar"));
    QVERIFY(writeJar(base, baseEntries()));
    const QByteArray baseBytes = readBytes(base);
    QVERIFY(QFile::setPermissions(base, QFileDevice::ReadOwner)); // 只读共享客户端

    components::Plan plan;
    QString out;
    QString error;
    QVERIFY2(components::prepareClient(plan, inst, base, &out, &error), qPrintable(error));
    QCOMPARE(out, base);
    QVERIFY(error.isEmpty());
    QVERIFY(!QFileInfo::exists(inst + QStringLiteral("/.launcher")));
    QCOMPARE(readBytes(base), baseBytes);

    // 禁用的替换/补丁（哪怕哈希不存在）完全不参与；启用的空哈希补丁视为未选择。
    plan.replacement = QString(64, QLatin1Char('a'));
    plan.replacementEnabled = false;
    components::Patch off;
    off.hash = QString(64, QLatin1Char('b'));
    off.name = QStringLiteral("off.jar");
    off.enabled = false;
    plan.patches.append(off);
    QVERIFY(!components::hasCoreChange(plan));
    QString out2;
    QVERIFY2(components::prepareClient(plan, inst, base, &out2, &error), qPrintable(error));
    QCOMPARE(out2, base);
    QVERIFY(!QFileInfo::exists(inst + QStringLiteral("/.launcher")));

    components::Plan emptyHash;
    emptyHash.patches.append(components::Patch{QString(), QStringLiteral("空"), true});
    QVERIFY(!components::hasCoreChange(emptyHash));
    QString out3;
    QVERIFY2(components::prepareClient(emptyHash, inst, base, &out3, &error), qPrintable(error));
    QCOMPARE(out3, base);

    // 没有核心变更但基础客户端缺失：明确报错而不是返回不存在的路径。
    components::Plan plain;
    QString out4;
    QVERIFY(!components::prepareClient(plain, inst, dir.filePath(QStringLiteral("missing/client.jar")),
                                       &out4, &error));
    QVERIFY2(error.contains(QStringLiteral("找不到基础客户端")), qPrintable(error));
    QVERIFY(out4.isEmpty());
    QCOMPARE(readBytes(base), baseBytes);
}

void TestComponentJars::prepareReplacementOnly()
{
    QTemporaryDir dir;
    QVERIFY(dir.isValid());
    const QString inst = dir.filePath(QStringLiteral("instances/inst"));
    const QString replacement = dir.filePath(QStringLiteral("incoming/replacement.jar"));
    QVERIFY(writeJar(replacement, replacementEntries()));
    const QByteArray replacementBytes = readBytes(replacement);
    QString hash;
    QString error;
    QVERIFY2(components::importArtifact(inst, replacement, &hash, &error), qPrintable(error));

    components::Plan plan;
    plan.replacement = hash;
    plan.replacementName = QStringLiteral("replacement.jar");
    plan.replacementEnabled = true;
    QVERIFY(components::hasCoreChange(plan));
    QString out;
    // 只有替换、没有补丁：不读取也不依赖基础客户端，字节原样复用替换缓存（签名仍有效）。
    QVERIFY2(components::prepareClient(plan, inst, dir.filePath(QStringLiteral("missing/base.jar")),
                                       &out, &error),
             qPrintable(error));
    QCOMPARE(out, components::artifactPath(inst, hash));
    QCOMPARE(readBytes(out), replacementBytes);
    QVERIFY(!QFileInfo::exists(inst + QStringLiteral("/.launcher/components/clients")));

    // 缓存缺失。
    plan.replacement = QString(64, QLatin1Char('d'));
    QString out2;
    QVERIFY(!components::prepareClient(plan, inst, QString(), &out2, &error));
    QVERIFY2(error.contains(QStringLiteral("不存在")), qPrintable(error));
    QVERIFY(out2.isEmpty());

    // 哈希格式无效（大写不是约定的 SHA256 小写十六进制）。
    plan.replacement = QStringLiteral("ABC");
    QVERIFY(!components::prepareClient(plan, inst, QString(), &out2, &error));
    QVERIFY2(error.contains(QStringLiteral("哈希格式无效")), qPrintable(error));

    // 替换缓存被篡改后哈希不一致：拒绝使用而非接受未知字节。
    plan.replacement = hash;
    QVERIFY(writeBytes(components::artifactPath(inst, hash), "tampered replacement"));
    QVERIFY(!components::prepareClient(plan, inst, QString(), &out2, &error));
    QVERIFY2(error.contains(QStringLiteral("已损坏")), qPrintable(error));
}


void TestComponentJars::prepareOverlayWithReplacement()
{
    QTemporaryDir dir;
    QVERIFY(dir.isValid());
    const QString inst = dir.filePath(QStringLiteral("instances/inst"));
    const QString base = dir.filePath(QStringLiteral("shared/base.jar"));
    QVERIFY(writeJar(base, baseEntries()));
    const QByteArray baseBytes = readBytes(base);
    QVERIFY(QFile::setPermissions(base, QFileDevice::ReadOwner)); // 共享客户端只读

    const QString repSource = dir.filePath(QStringLiteral("incoming/replacement.jar"));
    const QString p1Source = dir.filePath(QStringLiteral("incoming/patch1.jar"));
    const QString p2Source = dir.filePath(QStringLiteral("incoming/patch2.jar"));
    QVERIFY(writeJar(repSource, replacementEntries()));
    QVERIFY(writeJar(p1Source, patch1Entries()));
    QVERIFY(writeJar(p2Source, patch2Entries()));
    QString error;
    QString repHash;
    QString p1Hash;
    QString p2Hash;
    QVERIFY2(components::importArtifact(inst, repSource, &repHash, &error), qPrintable(error));
    QVERIFY2(components::importArtifact(inst, p1Source, &p1Hash, &error), qPrintable(error));
    QVERIFY2(components::importArtifact(inst, p2Source, &p2Hash, &error), qPrintable(error));

    components::Plan plan;
    plan.replacement = repHash;
    plan.replacementName = QStringLiteral("replacement.jar");
    plan.replacementEnabled = true;
    plan.patches = {components::Patch{p1Hash, QStringLiteral("patch1.jar"), true},
                    components::Patch{p2Hash, QStringLiteral("patch2.jar"), true}};
    QString out;
    QVERIFY2(components::prepareClient(plan, inst, base, &out, &error), qPrintable(error));
    QVERIFY(out.startsWith(inst + QStringLiteral("/.launcher/components/clients/")));
    QVERIFY(out.endsWith(QStringLiteral(".jar")));

    const JarContents jar = readJar(out);
    QVERIFY2(jar.ok, qPrintable(out));
    QVERIFY(jar.order.size() > 0);
    QCOMPARE(jar.order.first(), QStringLiteral("META-INF/MANIFEST.MF"));

    // 替换基底：原版客户端独有内容与签名文件不出现在结果里。
    const QStringList gone = {
        QStringLiteral("base/Base.class"), QStringLiteral("assets/中文.txt"),
        QStringLiteral("assets/"), QStringLiteral("META-INF/BASE.SF"),
        QStringLiteral("META-INF/BASE.RSA"), QStringLiteral("META-INF/BASE.DSA"),
        QStringLiteral("META-INF/BASE.EC"), QStringLiteral("META-INF/BASE.SIG"),
        QStringLiteral("META-INF/SIG-BASE"), QStringLiteral("META-INF/INDEX.LIST"),
        QStringLiteral("META-INF/REP.SF"), QStringLiteral("META-INF/PATCH.SF"),
        QStringLiteral("META-INF/SUB/KEEP.SF"),
    };
    for (const QString &name : gone) QVERIFY2(!jar.entries.contains(name), qPrintable(name));

    // 替换基底的条目 + 按顺序覆盖的补丁条目。
    QCOMPARE(jar.entries.value("rep/Only.class"), QByteArray("rep-class"));
    QCOMPARE(jar.entries.value("override.txt"), QByteArray("p2-override"));
    QCOMPARE(jar.entries.value("shared.txt"), QByteArray("p2-shared"));
    QCOMPARE(jar.entries.value("p1.txt"), QByteArray("p1"));
    QCOMPARE(jar.entries.value("p2/New.class"), QByteArray("p2"));
    QCOMPARE(jar.entries.value("assets/别名.txt"), QByteArray("别名内容"));
    QCOMPARE(jar.entries.value("META-INF/services/demo.Service"), QByteArray("rep.Impl"));
    QCOMPARE(jar.entries.value("META-INF/versions/9/demo/V9.class"), QByteArray("rep-v9"));

    // 清单：主信息保留并合并，签名摘要与命名节去掉，后来源主属性覆盖前来源。
    const QByteArray manifest = jar.entries.value("META-INF/MANIFEST.MF");
    QVERIFY(!manifest.isEmpty());
    QVERIFY(manifest.startsWith("Manifest-Version: 1.0\r\n"));
    QCOMPARE(manifestAttr(manifest, QStringLiteral("Main-Class")), QStringLiteral("demo.OverrideMain"));
    QCOMPARE(manifestAttr(manifest, QStringLiteral("Multi-Release")), QStringLiteral("true"));
    QCOMPARE(manifestAttr(manifest, QStringLiteral("Launcher-Agent-Class")), QStringLiteral("demo.Agent"));
    QVERIFY(manifestAttr(manifest, QStringLiteral("SHA-256-Digest-Manifest")).isEmpty());
    QVERIFY(!manifest.toLower().contains("digest"));
    QVERIFY(!manifest.contains("Name:"));
    QVERIFY(manifestLinesWithinLimit(manifest));
    QVERIFY(manifest.endsWith("\r\n\r\n"));

    // 共享客户端没有被改写，权限也没有变化。
    QCOMPARE(readBytes(base), baseBytes);
    QCOMPARE(QFileInfo(base).size(), qint64(baseBytes.size()));

    // 合成结果本身是可再次校验导入的合法 JAR（同时覆盖 deflate 与 UTF-8 名称的读取）。
    QString outHash;
    QVERIFY2(components::importArtifact(inst, out, &outHash, &error), qPrintable(error));
    QCOMPARE(outHash, sha256Hex(readBytes(out)));

    // 合成结果再次作为补丁参与另一次合成：索引模式跳过未使用条目的路径对 deflate、
    // 数据描述符与 UTF-8 名称同样有效，结果回到原版基底并叠加补丁内容。
    components::Plan second;
    second.patches = {components::Patch{outHash, QStringLiteral("merged.jar"), true}};
    QString out2;
    QVERIFY2(components::prepareClient(second, inst, base, &out2, &error), qPrintable(error));
    const JarContents jar2 = readJar(out2);
    QVERIFY2(jar2.ok, qPrintable(out2));
    QCOMPARE(jar2.order.first(), QStringLiteral("META-INF/MANIFEST.MF"));
    QCOMPARE(jar2.entries.value("override.txt"), QByteArray("p2-override"));
    QCOMPARE(jar2.entries.value("shared.txt"), QByteArray("p2-shared"));
    QCOMPARE(jar2.entries.value("assets/别名.txt"), QByteArray("别名内容"));
    QCOMPARE(jar2.entries.value("base/Base.class"), QByteArray("base-class-bytes"));
    QCOMPARE(manifestAttr(jar2.entries.value("META-INF/MANIFEST.MF"), QStringLiteral("Main-Class")),
             QStringLiteral("demo.OverrideMain"));
    QCOMPARE(readBytes(base), baseBytes);
}

void TestComponentJars::preparePatchOrderLastWins()
{
    QTemporaryDir dir;
    QVERIFY(dir.isValid());
    const QString inst = dir.filePath(QStringLiteral("instances/inst"));
    const QString base = dir.filePath(QStringLiteral("shared/base.jar"));
    QVERIFY(writeJar(base, baseEntries()));
    const QByteArray baseBytes = readBytes(base);
    const QString p1Source = dir.filePath(QStringLiteral("incoming/patch1.jar"));
    const QString p2Source = dir.filePath(QStringLiteral("incoming/patch2.jar"));
    QVERIFY(writeJar(p1Source, patch1Entries()));
    QVERIFY(writeJar(p2Source, patch2Entries()));
    QString error;
    QString p1Hash;
    QString p2Hash;
    QVERIFY2(components::importArtifact(inst, p1Source, &p1Hash, &error), qPrintable(error));
    QVERIFY2(components::importArtifact(inst, p2Source, &p2Hash, &error), qPrintable(error));

    // 顺序 [p1, p2]：后者优先。
    components::Plan planA;
    planA.patches = {components::Patch{p1Hash, QStringLiteral("patch1.jar"), true},
                     components::Patch{p2Hash, QStringLiteral("patch2.jar"), true}};
    QString outA;
    QVERIFY2(components::prepareClient(planA, inst, base, &outA, &error), qPrintable(error));
    {
        const JarContents jar = readJar(outA);
        QVERIFY2(jar.ok, qPrintable(outA));
        QCOMPARE(jar.order.first(), QStringLiteral("META-INF/MANIFEST.MF"));
        QCOMPARE(jar.entries.value("override.txt"), QByteArray("p2-override"));
        QCOMPARE(jar.entries.value("shared.txt"), QByteArray("p2-shared"));
        QCOMPARE(jar.entries.value("p1.txt"), QByteArray("p1"));
        QCOMPARE(jar.entries.value("p2/New.class"), QByteArray("p2"));
        QCOMPARE(jar.entries.value("base/Base.class"), QByteArray("base-class-bytes"));
        QCOMPARE(jar.entries.value("assets/中文.txt"), QByteArray("中文内容"));
        QCOMPARE(jar.entries.value("assets/别名.txt"), QByteArray("别名内容"));
        QCOMPARE(jar.entries.value("META-INF/services/demo.Service"), QByteArray("demo.Impl"));
        QCOMPARE(jar.entries.value("META-INF/versions/9/demo/V9.class"), QByteArray("v9-class"));
        QCOMPARE(jar.entries.value("META-INF/SUB/KEEP.SF"), QByteArray("nested-keep"));
        // 顶层签名块与过期索引被去掉；目录项不写出。
        const QStringList gone = {
            QStringLiteral("META-INF/BASE.SF"), QStringLiteral("META-INF/BASE.RSA"),
            QStringLiteral("META-INF/BASE.DSA"), QStringLiteral("META-INF/BASE.EC"),
            QStringLiteral("META-INF/BASE.SIG"), QStringLiteral("META-INF/SIG-BASE"),
            QStringLiteral("META-INF/INDEX.LIST"), QStringLiteral("META-INF/PATCH.SF"),
            QStringLiteral("assets/"),
        };
        for (const QString &name : gone) QVERIFY2(!jar.entries.contains(name), qPrintable(name));
        const QByteArray manifest = jar.entries.value("META-INF/MANIFEST.MF");
        QCOMPARE(manifestAttr(manifest, QStringLiteral("Main-Class")), QStringLiteral("demo.OverrideMain"));
        QCOMPARE(manifestAttr(manifest, QStringLiteral("Multi-Release")), QStringLiteral("true"));
        QCOMPARE(manifestAttr(manifest, QStringLiteral("Launcher-Agent-Class")), QStringLiteral("demo.Agent"));
        QVERIFY(manifestAttr(manifest, QStringLiteral("SHA-256-Digest-Manifest")).isEmpty());
        QVERIFY(!manifest.toLower().contains("digest"));
        QVERIFY(!manifest.contains("Name:"));
        QVERIFY(manifestLinesWithinLimit(manifest));
    }

    // 顺序 [p2, p1]：换成 p1 优先，输出与缓存键都不同。
    components::Plan planB;
    planB.patches = {components::Patch{p2Hash, QStringLiteral("patch2.jar"), true},
                     components::Patch{p1Hash, QStringLiteral("patch1.jar"), true}};
    QString outB;
    QVERIFY2(components::prepareClient(planB, inst, base, &outB, &error), qPrintable(error));
    QVERIFY(outB != outA);
    {
        const JarContents jar = readJar(outB);
        QVERIFY2(jar.ok, qPrintable(outB));
        QCOMPARE(jar.entries.value("override.txt"), QByteArray("p1-override"));
        QCOMPARE(jar.entries.value("shared.txt"), QByteArray("p1-shared"));
        QCOMPARE(jar.entries.value("p1.txt"), QByteArray("p1"));
        QCOMPARE(jar.entries.value("p2/New.class"), QByteArray("p2"));
        QCOMPARE(jar.entries.value("base/Base.class"), QByteArray("base-class-bytes"));
        // p2 先出现设置了 Main-Class，p1 没有该属性因此保留；清单不是整体替换。
        const QByteArray manifest = jar.entries.value("META-INF/MANIFEST.MF");
        QCOMPARE(manifestAttr(manifest, QStringLiteral("Main-Class")), QStringLiteral("demo.OverrideMain"));
        QCOMPARE(manifestAttr(manifest, QStringLiteral("Launcher-Agent-Class")), QStringLiteral("demo.Agent"));
        QCOMPARE(manifestAttr(manifest, QStringLiteral("Multi-Release")), QStringLiteral("true"));
    }

    // 只启用 p1：p2 的条目与 Main-Class 都不出现。
    components::Plan planC;
    planC.patches = {components::Patch{p1Hash, QStringLiteral("patch1.jar"), true}};
    QString outC;
    QVERIFY2(components::prepareClient(planC, inst, base, &outC, &error), qPrintable(error));
    QVERIFY(outC != outA);
    QVERIFY(outC != outB);
    {
        const JarContents jar = readJar(outC);
        QVERIFY2(jar.ok, qPrintable(outC));
        QCOMPARE(jar.entries.value("override.txt"), QByteArray("p1-override"));
        QCOMPARE(jar.entries.value("shared.txt"), QByteArray("p1-shared"));
        QVERIFY(!jar.entries.contains("p2/New.class"));
        QVERIFY(!jar.entries.contains("META-INF/BASE.SF"));
        const QByteArray manifest = jar.entries.value("META-INF/MANIFEST.MF");
        QCOMPARE(manifestAttr(manifest, QStringLiteral("Main-Class")),
                 QStringLiteral("net.minecraft.client.main.Main"));
        QCOMPARE(manifestAttr(manifest, QStringLiteral("Launcher-Agent-Class")), QStringLiteral("demo.Agent"));
        QCOMPARE(manifestAttr(manifest, QStringLiteral("Multi-Release")), QStringLiteral("true"));
    }
    QCOMPARE(readBytes(base), baseBytes);
}

void TestComponentJars::prepareDisabledItemsIgnored()
{
    QTemporaryDir dir;
    QVERIFY(dir.isValid());
    const QString inst = dir.filePath(QStringLiteral("instances/inst"));
    const QString base = dir.filePath(QStringLiteral("shared/base.jar"));
    QVERIFY(writeJar(base, baseEntries()));
    const QByteArray baseBytes = readBytes(base);
    const QString repSource = dir.filePath(QStringLiteral("incoming/replacement.jar"));
    const QString p1Source = dir.filePath(QStringLiteral("incoming/patch1.jar"));
    QVERIFY(writeJar(repSource, replacementEntries()));
    QVERIFY(writeJar(p1Source, patch1Entries()));
    QString error;
    QString repHash;
    QString p1Hash;
    QVERIFY2(components::importArtifact(inst, repSource, &repHash, &error), qPrintable(error));
    QVERIFY2(components::importArtifact(inst, p1Source, &p1Hash, &error), qPrintable(error));

    // 全部禁用（包括不存在的哈希）：不读缓存、不生成客户端，退回共享原版 JAR。
    components::Plan plan;
    plan.replacement = repHash;
    plan.replacementEnabled = false;
    plan.patches = {components::Patch{p1Hash, QStringLiteral("patch1.jar"), false},
                    components::Patch{QString(64, QLatin1Char('f')), QStringLiteral("missing.jar"), false}};
    QVERIFY(!components::hasCoreChange(plan));
    QString out;
    QVERIFY2(components::prepareClient(plan, inst, base, &out, &error), qPrintable(error));
    QCOMPARE(out, base);
    QVERIFY(!QFileInfo::exists(inst + QStringLiteral("/.launcher/components/clients")));

    // 启用的 p1 + 禁用的替换/补丁：禁用的都不参与，即使哈希不存在也不报错。
    components::Plan plan2;
    plan2.replacement = QString(64, QLatin1Char('e'));
    plan2.replacementEnabled = false;
    plan2.patches = {components::Patch{p1Hash, QStringLiteral("patch1.jar"), true},
                     components::Patch{QString(64, QLatin1Char('d')), QStringLiteral("disabled.jar"), false}};
    QString out2;
    QVERIFY2(components::prepareClient(plan2, inst, base, &out2, &error), qPrintable(error));
    const JarContents jar = readJar(out2);
    QVERIFY2(jar.ok, qPrintable(out2));
    QCOMPARE(jar.entries.value("override.txt"), QByteArray("p1-override"));
    QCOMPARE(jar.entries.value("shared.txt"), QByteArray("p1-shared"));
    QVERIFY(!jar.entries.contains("rep/Only.class")); // 禁用的替换不生效
    QCOMPARE(manifestAttr(jar.entries.value("META-INF/MANIFEST.MF"), QStringLiteral("Main-Class")),
             QStringLiteral("net.minecraft.client.main.Main"));
    QCOMPARE(readBytes(base), baseBytes);
}

void TestComponentJars::prepareCancellation()
{
    QTemporaryDir dir;
    QVERIFY(dir.isValid());
    const QString inst = dir.filePath(QStringLiteral("instances/inst"));
    const QString base = dir.filePath(QStringLiteral("shared/base.jar"));
    QVERIFY(writeJar(base, baseEntries()));
    const QByteArray baseBytes = readBytes(base);
    const QString p1Source = dir.filePath(QStringLiteral("incoming/patch1.jar"));
    QVERIFY(writeJar(p1Source, patch1Entries()));
    QString error;
    QString p1Hash;
    QVERIFY2(components::importArtifact(inst, p1Source, &p1Hash, &error), qPrintable(error));

    components::Plan plan;
    plan.patches = {components::Patch{p1Hash, QStringLiteral("patch1.jar"), true}};
    const QString clientsDir = inst + QStringLiteral("/.launcher/components/clients");
    QString out;

    // 开始前已取消：立刻失败，不写任何文件。
    QVERIFY(!components::prepareClient(plan, inst, base, &out, &error, [] { return true; }));
    QVERIFY2(error.contains(QStringLiteral("已取消")), qPrintable(error));
    QVERIFY(out.isEmpty());
    QVERIFY(QDir(clientsDir).entryList(QDir::Files | QDir::Hidden | QDir::System).isEmpty());

    // 在任意一次回调处取消：扫描、写出临时文件与写条目阶段都会被覆盖。每次取消都必须
    // 失败且 error 为「已取消」，不留下输出 JAR、摘要或临时文件；取消回调不再触发后能
    // 正常合成。
    int cancelledRuns = 0;
    bool succeeded = false;
    for (int limit = 1; limit <= 400; ++limit) {
        int calls = 0;
        auto cancelled = [&calls, limit]() { return ++calls > limit; };
        QString attemptOut;
        QString attemptError;
        const bool ok = components::prepareClient(plan, inst, base, &attemptOut, &attemptError, cancelled);
        if (ok) {
            QVERIFY(QFileInfo(attemptOut).isFile());
            QCOMPARE(readJar(attemptOut).entries.value("override.txt"), QByteArray("p1-override"));
            out = attemptOut;
            succeeded = true;
            break;
        }
        ++cancelledRuns;
        QVERIFY2(attemptError.contains(QStringLiteral("已取消")), qPrintable(attemptError));
        QVERIFY(attemptOut.isEmpty());
        QVERIFY2(QDir(clientsDir).entryList(QDir::Files | QDir::Hidden | QDir::System).isEmpty(),
                 qPrintable(QDir(clientsDir).entryList(QDir::Files | QDir::Hidden | QDir::System).join(',')));
    }
    QVERIFY2(succeeded, "取消回调不再触发后应能完成合成");
    QVERIFY2(cancelledRuns > 0, "至少应有一次未完成的合成");
    QVERIFY(QFileInfo(out).isFile());
    const JarContents jar = readJar(out);
    QVERIFY2(jar.ok, qPrintable(out));
    QCOMPARE(jar.entries.value("override.txt"), QByteArray("p1-override"));
    QCOMPARE(readBytes(base), baseBytes);
}

void TestComponentJars::prepareCacheHitAndCorruption()
{
    QTemporaryDir dir;
    QVERIFY(dir.isValid());
    const QString inst = dir.filePath(QStringLiteral("instances/inst"));
    const QString base = dir.filePath(QStringLiteral("shared/base.jar"));
    QVERIFY(writeJar(base, baseEntries()));
    const QString p1Source = dir.filePath(QStringLiteral("incoming/patch1.jar"));
    QVERIFY(writeJar(p1Source, patch1Entries()));
    QString error;
    QString p1Hash;
    QVERIFY2(components::importArtifact(inst, p1Source, &p1Hash, &error), qPrintable(error));
    components::Plan plan;
    plan.patches = {components::Patch{p1Hash, QStringLiteral("patch1.jar"), true}};
    QString out;
    QVERIFY2(components::prepareClient(plan, inst, base, &out, &error), qPrintable(error));
    const QString stamp = QFileInfo(out).path() + QLatin1Char('/') + QFileInfo(out).completeBaseName()
                          + QStringLiteral(".sha256");
    QVERIFY(QFileInfo(stamp).isFile());
    QCOMPARE(QString::fromLatin1(readBytes(stamp)).trimmed(), sha256Hex(readBytes(out)));
    const QByteArray goodBytes = readBytes(out);

    // 命中：同一 Plan 再次合成返回同一路径与同样内容。
    QString out2;
    QVERIFY2(components::prepareClient(plan, inst, base, &out2, &error), qPrintable(error));
    QCOMPARE(out2, out);
    QCOMPARE(readBytes(out), goodBytes);

    // 缓存被写成无效字节：摘要不匹配 → 重建。
    QVERIFY(writeBytes(out, "broken cache bytes"));
    QVERIFY2(components::prepareClient(plan, inst, base, &out2, &error), qPrintable(error));
    QCOMPARE(out2, out);
    QCOMPARE(readBytes(out), goodBytes);

    // 缓存被换成另一个有效 JAR（摘要不匹配）：不能把冒名内容当成合成结果。
    QVERIFY(writeJar(out, {fileEntry("evil.txt", "evil")}));
    QVERIFY2(components::prepareClient(plan, inst, base, &out2, &error), qPrintable(error));
    {
        const JarContents jar = readJar(out);
        QVERIFY2(jar.ok, qPrintable(out));
        QVERIFY(!jar.entries.contains("evil.txt"));
        QCOMPARE(jar.entries.value("override.txt"), QByteArray("p1-override"));
    }
    QCOMPARE(readBytes(out), goodBytes);

    // 摘要记录丢失：重新合成并补写记录。
    QVERIFY(QFile::remove(stamp));
    QVERIFY(!QFileInfo::exists(stamp));
    QVERIFY2(components::prepareClient(plan, inst, base, &out2, &error), qPrintable(error));
    QVERIFY(QFileInfo(stamp).isFile());
    QCOMPARE(QString::fromLatin1(readBytes(stamp)).trimmed(), sha256Hex(readBytes(out)));
    QCOMPARE(readBytes(out), goodBytes);
}

void TestComponentJars::prepareSourceChangeAndBlobCorruption()
{
    QTemporaryDir dir;
    QVERIFY(dir.isValid());
    const QString inst = dir.filePath(QStringLiteral("instances/inst"));
    const QString base = dir.filePath(QStringLiteral("shared/base.jar"));
    const QByteArray manifest("Manifest-Version: 1.0\r\n\r\n");
    QVERIFY(writeJar(base, {fileEntry("META-INF/MANIFEST.MF", manifest),
                            fileEntry("base.txt", "v1"), fileEntry("shared.txt", "v1")}));
    const QString p1Source = dir.filePath(QStringLiteral("incoming/patch1.jar"));
    QVERIFY(writeJar(p1Source, {fileEntry("patch.txt", "p1-v1")}));
    QString error;
    QString p1Hash;
    QVERIFY2(components::importArtifact(inst, p1Source, &p1Hash, &error), qPrintable(error));
    components::Plan plan;
    plan.patches = {components::Patch{p1Hash, QStringLiteral("patch1.jar"), true}};
    QString out1;
    QVERIFY2(components::prepareClient(plan, inst, base, &out1, &error), qPrintable(error));
    QCOMPARE(readJar(out1).entries.value("base.txt"), QByteArray("v1"));
    QCOMPARE(readJar(out1).entries.value("patch.txt"), QByteArray("p1-v1"));

    // 共享基底内容变化：缓存键随基底内容变化，新结果使用新基底，旧结果不被复用。
    QVERIFY(writeJar(base, {fileEntry("META-INF/MANIFEST.MF", manifest),
                            fileEntry("base.txt", "v2"), fileEntry("shared.txt", "v2"),
                            fileEntry("new-in-base.txt", "new")}));
    QString out2;
    QVERIFY2(components::prepareClient(plan, inst, base, &out2, &error), qPrintable(error));
    QVERIFY(out2 != out1);
    {
        const JarContents jar = readJar(out2);
        QVERIFY2(jar.ok, qPrintable(out2));
        QCOMPARE(jar.entries.value("base.txt"), QByteArray("v2"));
        QCOMPARE(jar.entries.value("patch.txt"), QByteArray("p1-v1"));
        QCOMPARE(jar.entries.value("new-in-base.txt"), QByteArray("new"));
    }
    QVERIFY(QFileInfo(out1).isFile());
    QCOMPARE(readJar(out1).entries.value("base.txt"), QByteArray("v1"));

    // 已启用补丁的 blob 损坏时：合成缓存命中也不能掩盖补丁缓存损坏；prepareClient
    // 先按内容核对启用补丁的 blob，失败即拒绝，不返回旧合成结果，也不改动已有缓存。
    const QString artifact = components::artifactPath(inst, p1Hash);
    const QByteArray goodOut2 = readBytes(out2);
    QVERIFY(writeBytes(artifact, "corrupted patch blob"));
    QString cachedOut;
    QVERIFY(!components::prepareClient(plan, inst, base, &cachedOut, &error));
    QVERIFY2(error.contains(QStringLiteral("已损坏")), qPrintable(error));
    QVERIFY(cachedOut.size() == 0);
    QVERIFY(QFileInfo(out2).isFile());
    QCOMPARE(readBytes(out2), goodOut2);

    // 补丁 blob 缺失时同样拒绝，不返回旧合成结果。
    QVERIFY(QFile::remove(artifact));
    QVERIFY(!QFileInfo::exists(artifact));
    QVERIFY(!components::prepareClient(plan, inst, base, &cachedOut, &error));
    QVERIFY2(error.contains(QStringLiteral("不存在")), qPrintable(error));
    QVERIFY(cachedOut.size() == 0);
    QVERIFY(QFileInfo(out2).isFile());
    QCOMPARE(readBytes(out2), goodOut2);

    // 重新导入来源后缓存恢复，合成重新可用（原合成缓存仍通过校验复用）。
    QString reimported;
    QVERIFY2(components::importArtifact(inst, p1Source, &reimported, &error), qPrintable(error));
    QCOMPARE(reimported, p1Hash);
    QCOMPARE(readBytes(artifact), readBytes(p1Source));
    QString out3;
    QVERIFY2(components::prepareClient(plan, inst, base, &out3, &error), qPrintable(error));
    QCOMPARE(out3, out2);

    // 补丁来源变化：新哈希、新结果；旧补丁哈希仍指向旧内容。
    QVERIFY(writeJar(p1Source, {fileEntry("patch.txt", "p1-v2"), fileEntry("extra.txt", "extra")}));
    QString p1bHash;
    QVERIFY2(components::importArtifact(inst, p1Source, &p1bHash, &error), qPrintable(error));
    QVERIFY(p1bHash != p1Hash);
    components::Plan plan2;
    plan2.patches = {components::Patch{p1bHash, QStringLiteral("patch1.jar"), true}};
    QString out4;
    QVERIFY2(components::prepareClient(plan2, inst, base, &out4, &error), qPrintable(error));
    QVERIFY(out4 != out2);
    {
        const JarContents jar = readJar(out4);
        QVERIFY2(jar.ok, qPrintable(out4));
        QCOMPARE(jar.entries.value("patch.txt"), QByteArray("p1-v2"));
        QCOMPARE(jar.entries.value("extra.txt"), QByteArray("extra"));
        QCOMPARE(jar.entries.value("base.txt"), QByteArray("v2"));
    }
    QCOMPARE(readJar(out2).entries.value("patch.txt"), QByteArray("p1-v1"));
}

void TestComponentJars::prepareRestoresPreviousPlan()
{
    QTemporaryDir dir;
    QVERIFY(dir.isValid());
    const QString inst = dir.filePath(QStringLiteral("instances/inst"));
    const QString base = dir.filePath(QStringLiteral("shared/base.jar"));
    QVERIFY(writeJar(base, baseEntries()));
    const QByteArray baseBytes = readBytes(base);
    const QString repSource = dir.filePath(QStringLiteral("incoming/replacement.jar"));
    const QString p1Source = dir.filePath(QStringLiteral("incoming/patch1.jar"));
    const QString p2Source = dir.filePath(QStringLiteral("incoming/patch2.jar"));
    QVERIFY(writeJar(repSource, replacementEntries()));
    QVERIFY(writeJar(p1Source, patch1Entries()));
    QVERIFY(writeJar(p2Source, patch2Entries()));
    QString error;
    QString repHash;
    QString p1Hash;
    QString p2Hash;
    QVERIFY2(components::importArtifact(inst, repSource, &repHash, &error), qPrintable(error));
    QVERIFY2(components::importArtifact(inst, p1Source, &p1Hash, &error), qPrintable(error));
    QVERIFY2(components::importArtifact(inst, p2Source, &p2Hash, &error), qPrintable(error));

    // 方案 A：替换 + p1。方案 B：替换 + p1 + p2。基线：不使用任何组件。
    components::Plan baseline;
    components::Plan planA;
    planA.replacement = repHash;
    planA.replacementName = QStringLiteral("replacement.jar");
    planA.replacementEnabled = true;
    planA.patches = {components::Patch{p1Hash, QStringLiteral("patch1.jar"), true}};
    components::Plan planB = planA;
    planB.patches.append(components::Patch{p2Hash, QStringLiteral("patch2.jar"), true});

    QString baselineOut;
    QVERIFY2(components::prepareClient(baseline, inst, base, &baselineOut, &error), qPrintable(error));
    QCOMPARE(baselineOut, base);

    QString outA;
    QVERIFY2(components::prepareClient(planA, inst, base, &outA, &error), qPrintable(error));
    {
        const JarContents jar = readJar(outA);
        QVERIFY2(jar.ok, qPrintable(outA));
        QCOMPARE(jar.entries.value("override.txt"), QByteArray("p1-override"));
        QCOMPARE(jar.entries.value("shared.txt"), QByteArray("p1-shared"));
        QVERIFY(!jar.entries.contains("p2/New.class"));
        QCOMPARE(manifestAttr(jar.entries.value("META-INF/MANIFEST.MF"), QStringLiteral("Main-Class")),
                 QStringLiteral("replaced.Main"));
    }
    QString outB;
    QVERIFY2(components::prepareClient(planB, inst, base, &outB, &error), qPrintable(error));
    QVERIFY(outB != outA);
    QCOMPARE(readJar(outB).entries.value("override.txt"), QByteArray("p2-override"));
    QCOMPARE(readJar(outB).entries.value("p2/New.class"), QByteArray("p2"));

    // 撤销：按上一份成功方案的 Plan 重新准备，得到原来的客户端；共享客户端始终未改。
    QString restoredA;
    QVERIFY2(components::prepareClient(planA, inst, base, &restoredA, &error), qPrintable(error));
    QCOMPARE(restoredA, outA);
    {
        const JarContents jar = readJar(restoredA);
        QVERIFY2(jar.ok, qPrintable(restoredA));
        QCOMPARE(jar.entries.value("override.txt"), QByteArray("p1-override"));
        QVERIFY(!jar.entries.contains("p2/New.class"));
        QCOMPARE(readBytes(restoredA), readBytes(outA));
    }
    // 恢复到基线：重新使用共享原版客户端。
    QString restoredBaseline;
    QVERIFY2(components::prepareClient(baseline, inst, base, &restoredBaseline, &error), qPrintable(error));
    QCOMPARE(restoredBaseline, base);
    QCOMPARE(readBytes(base), baseBytes);
}

void TestComponentJars::prepareManifestWrappingAndDefaults()
{
    QTemporaryDir dir;
    QVERIFY(dir.isValid());
    const QString inst = dir.filePath(QStringLiteral("instances/inst"));
    const QString base = dir.filePath(QStringLiteral("shared/base.jar"));
    const QString longValue = QStringLiteral("lib/") + QString(100, QLatin1Char('a')) + QStringLiteral(".jar ")
                              + QString(80, QLatin1Char('b'));
    const QByteArray manifest = QByteArray("Main-Class: demo.WrapMain\r\nClass-Path: ")
                                  + longValue.toUtf8() + QByteArray("\r\n\r\n");
    QVERIFY(writeJar(base, {fileEntry("META-INF/MANIFEST.MF", manifest), fileEntry("base.txt", "b")}));
    const QString p1Source = dir.filePath(QStringLiteral("incoming/patch1.jar"));
    QVERIFY(writeJar(p1Source, patch1Entries()));
    QString error;
    QString p1Hash;
    QVERIFY2(components::importArtifact(inst, p1Source, &p1Hash, &error), qPrintable(error));
    components::Plan plan;
    plan.patches = {components::Patch{p1Hash, QStringLiteral("patch1.jar"), true}};
    QString out;
    QVERIFY2(components::prepareClient(plan, inst, base, &out, &error), qPrintable(error));
    const JarContents jar = readJar(out);
    QVERIFY2(jar.ok, qPrintable(out));
    const QByteArray merged = jar.entries.value("META-INF/MANIFEST.MF");
    QVERIFY(!merged.isEmpty());
    // 缺少 Manifest-Version 时补 1.0 并放到第一条；长值按 72 字节折行且能还原。
    QVERIFY(merged.startsWith("Manifest-Version: 1.0\r\n"));
    QCOMPARE(manifestAttr(merged, QStringLiteral("Main-Class")), QStringLiteral("demo.WrapMain"));
    QCOMPARE(manifestAttr(merged, QStringLiteral("Class-Path")), longValue);
    QCOMPARE(manifestAttr(merged, QStringLiteral("Launcher-Agent-Class")), QStringLiteral("demo.Agent"));
    QVERIFY(manifestAttr(merged, QStringLiteral("SHA-256-Digest-Manifest")).isEmpty());
    QVERIFY(manifestLinesWithinLimit(merged));
    QVERIFY(merged.endsWith("\r\n\r\n"));
    QVERIFY(merged.count("\r\n") > 5); // 至少 Class-Path 发生了折行

    // 基底与补丁都没有清单：输出仍带最小清单，便于工具按标准 JAR 读取。
    const QString base2 = dir.filePath(QStringLiteral("shared/base2.jar"));
    QVERIFY(writeJar(base2, {fileEntry("base.txt", "b2"), fileEntry("x.txt", "x")}));
    const QString plainSource = dir.filePath(QStringLiteral("incoming/plain.jar"));
    QVERIFY(writeJar(plainSource, {fileEntry("plain.txt", "plain")}));
    QString plainHash;
    QVERIFY2(components::importArtifact(inst, plainSource, &plainHash, &error), qPrintable(error));
    components::Plan plainPlan;
    plainPlan.patches = {components::Patch{plainHash, QStringLiteral("plain.jar"), true}};
    QString out2;
    QVERIFY2(components::prepareClient(plainPlan, inst, base2, &out2, &error), qPrintable(error));
    const JarContents jar2 = readJar(out2);
    QVERIFY2(jar2.ok, qPrintable(out2));
    QCOMPARE(jar2.order.first(), QStringLiteral("META-INF/MANIFEST.MF"));
    QCOMPARE(jar2.entries.value("META-INF/MANIFEST.MF"), QByteArray("Manifest-Version: 1.0\r\n\r\n"));
    QCOMPARE(jar2.entries.value("base.txt"), QByteArray("b2"));
    QCOMPARE(jar2.entries.value("plain.txt"), QByteArray("plain"));
}

void TestComponentJars::prepareErrorCases()
{
    QTemporaryDir dir;
    QVERIFY(dir.isValid());
    const QString inst = dir.filePath(QStringLiteral("instances/inst"));
    const QString base = dir.filePath(QStringLiteral("shared/base.jar"));
    const QString p1Source = dir.filePath(QStringLiteral("incoming/patch1.jar"));
    QVERIFY(writeJar(p1Source, patch1Entries()));
    QString error;
    QString p1Hash;
    QVERIFY2(components::importArtifact(inst, p1Source, &p1Hash, &error), qPrintable(error));
    QString out;

    // 基础客户端不是有效 ZIP。
    QVERIFY(writeBytes(base, "definitely not a jar"));
    components::Plan plan;
    plan.patches = {components::Patch{p1Hash, QStringLiteral("patch1.jar"), true}};
    QVERIFY(!components::prepareClient(plan, inst, base, &out, &error));
    QVERIFY2(error.contains(QStringLiteral("不是有效")), qPrintable(error));
    QVERIFY(out.isEmpty());
    QVERIFY(!QFileInfo::exists(inst + QStringLiteral("/.launcher/components/clients")));

    // 之后换成有效基底，检查计划本身的错误。
    QVERIFY(writeJar(base, baseEntries()));
    components::Plan badHash;
    badHash.patches = {components::Patch{QStringLiteral("xyz"), QStringLiteral("bad.jar"), true}};
    QVERIFY(!components::prepareClient(badHash, inst, base, &out, &error));
    QVERIFY2(error.contains(QStringLiteral("哈希格式无效")), qPrintable(error));

    components::Plan missingPatch;
    missingPatch.patches = {components::Patch{QString(64, QLatin1Char('e')), QStringLiteral("missing.jar"), true}};
    QVERIFY(!components::prepareClient(missingPatch, inst, base, &out, &error));
    QVERIFY2(error.contains(QStringLiteral("不存在")), qPrintable(error));

    components::Plan badReplacement;
    badReplacement.replacement = QStringLiteral("ABCDEF");
    badReplacement.replacementEnabled = true;
    QVERIFY(!components::prepareClient(badReplacement, inst, base, &out, &error));
    QVERIFY2(error.contains(QStringLiteral("哈希格式无效")), qPrintable(error));

    components::Plan missingReplacement;
    missingReplacement.replacement = QString(64, QLatin1Char('d'));
    missingReplacement.replacementEnabled = true;
    QVERIFY(!components::prepareClient(missingReplacement, inst, base, &out, &error));
    QVERIFY2(error.contains(QStringLiteral("不存在")), qPrintable(error));
    QVERIFY(!QFileInfo::exists(inst + QStringLiteral("/.launcher/components/clients")));
}

void TestComponentJars::prepareLimits()
{
    QTemporaryDir dir;
    QVERIFY(dir.isValid());
    const QString inst = dir.filePath(QStringLiteral("instances/inst"));
    const QString base = dir.filePath(QStringLiteral("shared/base.jar"));
    QVERIFY(writeJar(base, {fileEntry("META-INF/MANIFEST.MF", "Manifest-Version: 1.0\r\n\r\n"),
                            fileEntry("a.bin", QByteArray(100, 'A')),
                            fileEntry("b.bin", QByteArray(100, 'B'))}));
    const QString p1Source = dir.filePath(QStringLiteral("incoming/patch1.jar"));
    QVERIFY(writeJar(p1Source, {fileEntry("p.bin", QByteArray(100, 'P'))}));
    QString error;
    QString p1Hash;
    QVERIFY2(components::importArtifact(inst, p1Source, &p1Hash, &error), qPrintable(error));
    components::Plan plan;
    plan.patches = {components::Patch{p1Hash, QStringLiteral("patch1.jar"), true}};
    QString out;

    // 基底解压后总大小超限：合成前被拒绝，不生成半成品。
    components::JarLimits limits;
    limits.maxTotalBytes = 150;
    QVERIFY(!components::prepareClient(plan, inst, base, &out, &error, {}, limits));
    QVERIFY2(error.contains(QStringLiteral("总大小过大")), qPrintable(error));
    QVERIFY(!QFileInfo::exists(inst + QStringLiteral("/.launcher/components/clients")));

    // 源文件大小超限。
    limits = {};
    limits.maxArchiveBytes = 32;
    QVERIFY(!components::prepareClient(plan, inst, base, &out, &error, {}, limits));
    QVERIFY2(error.contains(QStringLiteral("文件过大")), qPrintable(error));

    // 默认上限下成功。
    limits = {};
    QVERIFY2(components::prepareClient(plan, inst, base, &out, &error, {}, limits), qPrintable(error));
    const JarContents jar = readJar(out);
    QVERIFY2(jar.ok, qPrintable(out));
    QCOMPARE(jar.entries.value("p.bin"), QByteArray(100, 'P'));
}

void TestComponentJars::nonAsciiNamesSurviveCLocale()
{
    QTemporaryDir dir;
    QVERIFY(dir.isValid());
    const QString inst = dir.filePath(QStringLiteral("instances/inst"));
    const QString base = dir.filePath(QStringLiteral("shared/base.jar"));
    QVERIFY(writeJar(base, {fileEntry("META-INF/MANIFEST.MF", "Manifest-Version: 1.0\r\n\r\n"),
                            fileEntry("assets/中文.txt", "base-中文"),
                            fileEntry("base.txt", "b")}));
    const QByteArray baseBytes = readBytes(base);
    const QString patchSource = dir.filePath(QStringLiteral("incoming/中文补丁.jar"));
    QVERIFY(writeJar(patchSource, {fileEntry("assets/补丁.txt", "补丁内容"),
                                   fileEntry("override.txt", "补丁"),
                                   fileEntry("中文文件.txt", "中文")}));
    const QByteArray patchBytes = readBytes(patchSource);
    components::Plan plan;
    QString out;
    QString error;
    QString patchHash;
    {
        // 在 C locale 下导入与合成：实现内部必须自行切到 UTF-8 处理 ZIP 名称。
        CLocaleGuard guard;
        QVERIFY2(components::importArtifact(inst, patchSource, &patchHash, &error), qPrintable(error));
        QCOMPARE(patchHash, sha256Hex(patchBytes));
        plan.patches = {components::Patch{patchHash, QStringLiteral("中文补丁.jar"), true}};
        QVERIFY2(components::prepareClient(plan, inst, base, &out, &error), qPrintable(error));
    }
    const JarContents jar = readJar(out);
    QVERIFY2(jar.ok, qPrintable(out));
    QCOMPARE(jar.order.first(), QStringLiteral("META-INF/MANIFEST.MF"));
    QCOMPARE(jar.entries.value("assets/中文.txt"), QByteArray("base-中文"));
    QCOMPARE(jar.entries.value("assets/补丁.txt"), QByteArray("补丁内容"));
    QCOMPARE(jar.entries.value("中文文件.txt"), QByteArray("中文"));
    QCOMPARE(jar.entries.value("override.txt"), QByteArray("补丁"));
    QCOMPARE(readBytes(base), baseBytes);
}

void TestComponentJars::writesOnlyInsideInstanceCache()
{
    QTemporaryDir dir;
    QVERIFY(dir.isValid());
    const QString root = dir.path();
    const QString inst = dir.filePath(QStringLiteral("instances/inst"));
    const QString base = dir.filePath(QStringLiteral("shared/base.jar"));
    const QString p1Source = dir.filePath(QStringLiteral("incoming/patch1.jar"));
    QVERIFY(writeJar(base, baseEntries()));
    const QByteArray baseBytes = readBytes(base);
    QVERIFY(writeJar(p1Source, patch1Entries()));
    const QByteArray p1Bytes = readBytes(p1Source);
    QString error;
    QString p1Hash;
    QVERIFY2(components::importArtifact(inst, p1Source, &p1Hash, &error), qPrintable(error));
    components::Plan plan;
    plan.patches = {components::Patch{p1Hash, QStringLiteral("patch1.jar"), true}};
    QString out;
    QVERIFY2(components::prepareClient(plan, inst, base, &out, &error), qPrintable(error));
    const QString key = QFileInfo(out).completeBaseName();

    // 整个临时根目录里只有：来源 JAR、共享客户端、实例缓存（blobs + clients + 摘要）。
    // 没有在实例 .launcher/components 之外写出任何文件，也没有遗留临时文件。
    QStringList expected = {
        QStringLiteral("incoming/patch1.jar"),
        QStringLiteral("instances/inst/.launcher/components/blobs/") + p1Hash + QStringLiteral(".jar"),
        QStringLiteral("instances/inst/.launcher/components/clients/") + key + QStringLiteral(".jar"),
        QStringLiteral("instances/inst/.launcher/components/clients/") + key + QStringLiteral(".sha256"),
        QStringLiteral("shared/base.jar"),
    };
    expected.sort();
    QCOMPARE(filesUnder(root), expected);
    QCOMPARE(readBytes(base), baseBytes);
    QCOMPARE(readBytes(p1Source), p1Bytes);
    QCOMPARE(QDir(dir.filePath(QStringLiteral("shared")))
                 .entryList(QDir::Files | QDir::Hidden | QDir::System),
             QStringList{QStringLiteral("base.jar")});
    QVERIFY(!QFileInfo::exists(dir.filePath(QStringLiteral("evil.txt"))));
    QVERIFY(!QFileInfo::exists(dir.filePath(QStringLiteral("instances/evil.txt"))));
}

void TestComponentJars::importCacheBoundaryAndSource()
{
    QTemporaryDir dir;
    QVERIFY(dir.isValid());
    const QString root = dir.path();
    const QString external = root + QStringLiteral("/external");
    QVERIFY(QDir().mkpath(external));
    const QString source = root + QStringLiteral("/incoming/patch.jar");
    QVERIFY(writeJar(source, patch1Entries()));
    const QByteArray sourceBytes = readBytes(source);
    const QString hash = sha256Hex(sourceBytes);
    auto freshInstance = [&](const QString &name) -> QString {
        const QString inst = root + QStringLiteral("/instances/") + name;
        QDir().mkpath(inst);
        return inst;
    };
    auto expectEmpty = [&](const QString &where) {
        QCOMPARE(QDir(where).entryList(QDir::AllEntries | QDir::Hidden | QDir::System
                                       | QDir::NoDotAndDotDot),
                 QStringList());
    };

    // .launcher 是符号链接：拒绝导入，不跟随、不写到实例外。
    {
        const QString inst = freshInstance(QStringLiteral("launcher-link"));
        const QString target = external + QStringLiteral("/launcher-target");
        QVERIFY(QDir().mkpath(target));
        QVERIFY(QFile::link(target, inst + QStringLiteral("/.launcher")));
        QVERIFY(QFileInfo(inst + QStringLiteral("/.launcher")).isSymLink());
        QString outHash;
        QString error;
        QVERIFY(!components::importArtifact(inst, source, &outHash, &error));
        QVERIFY2(error.contains(QStringLiteral("符号链接")), qPrintable(error));
        QVERIFY(outHash.size() == 0);
        expectEmpty(target);
        QCOMPARE(readBytes(source), sourceBytes);
    }

    // .launcher/components 是符号链接：拒绝导入，外部目录保持为空。
    {
        const QString inst = freshInstance(QStringLiteral("components-link"));
        const QString target = external + QStringLiteral("/components-target");
        QVERIFY(QDir().mkpath(target));
        QVERIFY(QDir().mkpath(inst + QStringLiteral("/.launcher")));
        QVERIFY(QFile::link(target, inst + QStringLiteral("/.launcher/components")));
        QString outHash;
        QString error;
        QVERIFY(!components::importArtifact(inst, source, &outHash, &error));
        QVERIFY2(error.contains(QStringLiteral("符号链接")), qPrintable(error));
        QVERIFY(outHash.size() == 0);
        expectEmpty(target);
        QCOMPARE(readBytes(source), sourceBytes);
    }

    // blobs 是符号链接：拒绝导入，外部目录保持为空。
    {
        const QString inst = freshInstance(QStringLiteral("blobs-link"));
        const QString target = external + QStringLiteral("/blobs-target");
        QVERIFY(QDir().mkpath(target));
        QVERIFY(QDir().mkpath(inst + QStringLiteral("/.launcher/components")));
        QVERIFY(QFile::link(target, inst + QStringLiteral("/.launcher/components/blobs")));
        QString outHash;
        QString error;
        QVERIFY(!components::importArtifact(inst, source, &outHash, &error));
        QVERIFY2(error.contains(QStringLiteral("符号链接")), qPrintable(error));
        QVERIFY(outHash.size() == 0);
        expectEmpty(target);
        QCOMPARE(readBytes(source), sourceBytes);
    }

    // 受管路径段被普通文件占用：拒绝且不删除该文件。
    {
        const QString inst = freshInstance(QStringLiteral("launcher-file"));
        QVERIFY(writeBytes(inst + QStringLiteral("/.launcher"), "keep-me"));
        QString outHash;
        QString error;
        QVERIFY(!components::importArtifact(inst, source, &outHash, &error));
        QVERIFY2(error.contains(QStringLiteral("不是目录")), qPrintable(error));
        QVERIFY(outHash.size() == 0);
        QCOMPARE(readBytes(inst + QStringLiteral("/.launcher")), QByteArray("keep-me"));
        QCOMPARE(readBytes(source), sourceBytes);
    }

    // 来源是符号链接：只接受本机普通文件，拒绝且不创建缓存、不改动目标。
    {
        const QString inst = freshInstance(QStringLiteral("source-link"));
        const QString link = root + QStringLiteral("/incoming/patch-link.jar");
        QVERIFY(QFile::link(source, link));
        QVERIFY(QFileInfo(link).isSymLink());
        QString outHash;
        QString error;
        QVERIFY(!components::importArtifact(inst, link, &outHash, &error));
        QVERIFY2(error.contains(QStringLiteral("符号链接")), qPrintable(error));
        QVERIFY(outHash.size() == 0);
        QVERIFY(!QFileInfo::exists(inst + QStringLiteral("/.launcher")));
        QCOMPARE(readBytes(source), sourceBytes);
    }

    // 远程 URL 与带远程主机的 file URL：只接受本机普通文件，不创建缓存。
    {
        const QString inst = freshInstance(QStringLiteral("remote-url"));
        QString outHash;
        QString error;
        QVERIFY(!components::importArtifact(inst, QStringLiteral("https://example.invalid/patch.jar"),
                                            &outHash, &error));
        QVERIFY2(error.contains(QStringLiteral("本机普通文件")), qPrintable(error));
        QVERIFY(!components::importArtifact(inst, QStringLiteral("file://remote.example/tmp/patch.jar"),
                                            &outHash, &error));
        QVERIFY2(error.contains(QStringLiteral("本机普通文件")), qPrintable(error));
        QVERIFY(outHash.size() == 0);
        QVERIFY(!QFileInfo::exists(inst + QStringLiteral("/.launcher")));
        QCOMPARE(readBytes(source), sourceBytes);
    }

    // 本机 file:// URL 指向普通文件：与路径导入等价，来源字节不变。
    {
        const QString inst = freshInstance(QStringLiteral("local-url"));
        const QString url = QUrl::fromLocalFile(source).toString();
        QString outHash;
        QString error;
        QVERIFY2(components::importArtifact(inst, url, &outHash, &error), qPrintable(error));
        QCOMPARE(outHash, hash);
        QCOMPARE(readBytes(components::artifactPath(inst, hash)), sourceBytes);
        QCOMPARE(readBytes(source), sourceBytes);
    }

    // 缓存 blob 自身是指向外部 JAR 的符号链接（父路径合法、目标内容与来源一致）：
    // 恢复为普通文件而不是复用链接；链接目标、无关文件与来源字节都不变。
    {
        const QString inst = freshInstance(QStringLiteral("blob-link-same"));
        QString error;
        QString imported;
        QVERIFY2(components::importArtifact(inst, source, &imported, &error), qPrintable(error));
        QCOMPARE(imported, hash);
        const QString blob = components::artifactPath(inst, hash);
        const QString target = external + QStringLiteral("/blob-target-same.jar");
        QVERIFY(writeBytes(target, sourceBytes));
        const QByteArray targetBytes = readBytes(target);
        QVERIFY(QFile::remove(blob));
        QVERIFY(QFile::link(target, blob));
        QVERIFY(QFileInfo(blob).isSymLink());
        const QString unrelated = root + QStringLiteral("/external/unrelated.txt");
        QVERIFY(writeBytes(unrelated, "keep"));
        QString restored;
        QVERIFY2(components::importArtifact(inst, source, &restored, &error), qPrintable(error));
        QCOMPARE(restored, hash);
        QVERIFY(QFileInfo(blob).isFile());
        QVERIFY(!QFileInfo(blob).isSymLink());
        QCOMPARE(readBytes(blob), sourceBytes);
        QVERIFY(QFileInfo(target).isFile());
        QCOMPARE(readBytes(target), targetBytes);
        QCOMPARE(readBytes(unrelated), QByteArray("keep"));
        QCOMPARE(readBytes(source), sourceBytes);
    }

    // 缓存 blob 是指向不同内容外部文件的符号链接：同样只移除链接入口写回普通文件，
    // 绝不把来源写到链接目标。
    {
        const QString inst = freshInstance(QStringLiteral("blob-link-diff"));
        QString error;
        QString imported;
        QVERIFY2(components::importArtifact(inst, source, &imported, &error), qPrintable(error));
        QCOMPARE(imported, hash);
        const QString blob = components::artifactPath(inst, hash);
        const QString target = external + QStringLiteral("/blob-target-diff.jar");
        const QByteArray other("outside-content");
        QVERIFY(writeBytes(target, other));
        QVERIFY(QFile::remove(blob));
        QVERIFY(QFile::link(target, blob));
        QVERIFY(QFileInfo(blob).isSymLink());
        QString restored;
        QVERIFY2(components::importArtifact(inst, source, &restored, &error), qPrintable(error));
        QCOMPARE(restored, hash);
        QVERIFY(!QFileInfo(blob).isSymLink());
        QCOMPARE(readBytes(blob), sourceBytes);
        QCOMPARE(readBytes(target), other);
    }

    // 缓存 blob 路径被目录占用：拒绝覆盖，不删除目录内文件。
    {
        const QString inst = freshInstance(QStringLiteral("blob-dir"));
        const QString blob = components::artifactPath(inst, hash);
        QVERIFY(QDir().mkpath(blob));
        QVERIFY(writeBytes(blob + QStringLiteral("/keep.txt"), "keep"));
        QString outHash;
        QString error;
        QVERIFY(!components::importArtifact(inst, source, &outHash, &error));
        QVERIFY2(error.contains(QStringLiteral("非普通文件")), qPrintable(error));
        QCOMPARE(readBytes(blob + QStringLiteral("/keep.txt")), QByteArray("keep"));
        QCOMPARE(readBytes(source), sourceBytes);
    }
}

void TestComponentJars::prepareCacheBoundary()
{
    QTemporaryDir dir;
    QVERIFY(dir.isValid());
    const QString root = dir.path();
    const QString external = root + QStringLiteral("/external");
    QVERIFY(QDir().mkpath(external));
    const QString base = root + QStringLiteral("/shared/base.jar");
    QVERIFY(writeJar(base, baseEntries()));
    const QByteArray baseBytes = readBytes(base);
    const QString patchSource = root + QStringLiteral("/incoming/patch1.jar");
    QVERIFY(writeJar(patchSource, patch1Entries()));
    const QByteArray patchBytes = readBytes(patchSource);
    const QString inst = root + QStringLiteral("/instances/inst");
    QString error;
    QString patchHash;
    QVERIFY2(components::importArtifact(inst, patchSource, &patchHash, &error), qPrintable(error));
    components::Plan plan;
    plan.patches = {components::Patch{patchHash, QStringLiteral("patch1.jar"), true}};
    QString out;
    QVERIFY2(components::prepareClient(plan, inst, base, &out, &error), qPrintable(error));
    const QByteArray goodOut = readBytes(out);
    const QString stamp = QFileInfo(out).path() + QLatin1Char('/') + QFileInfo(out).completeBaseName()
                          + QStringLiteral(".sha256");
    const QByteArray goodStamp = readBytes(stamp);
    const QString blob = components::artifactPath(inst, patchHash);

    // 合成缓存输出被换成指向外部的符号链接：即使外部目标内容正确，也不读取/复用；
    // 只移除链接入口并重建普通文件，外部目标字节不变。
    {
        const QString target = external + QStringLiteral("/cache-target.jar");
        QVERIFY(writeBytes(target, goodOut));
        const QByteArray targetBytes = readBytes(target);
        QVERIFY(QFile::remove(out));
        QVERIFY(QFile::link(target, out));
        QVERIFY(QFileInfo(out).isSymLink());
        QString rebuilt;
        QVERIFY2(components::prepareClient(plan, inst, base, &rebuilt, &error), qPrintable(error));
        QCOMPARE(rebuilt, out);
        QVERIFY(QFileInfo(out).isFile());
        QVERIFY(!QFileInfo(out).isSymLink());
        QCOMPARE(readBytes(out), goodOut);
        QVERIFY(QFileInfo(target).isFile());
        QCOMPARE(readBytes(target), targetBytes);
        QCOMPARE(readBytes(stamp), goodStamp);
    }

    // 指纹文件被换成指向外部的符号链接：不信任外部指纹、不改写外部目标；重新合成并
    // 写回普通指纹文件。
    {
        const QString target = external + QStringLiteral("/stamp-target.sha256");
        QVERIFY(writeBytes(target, goodStamp));
        const QByteArray targetBytes = readBytes(target);
        QVERIFY(QFile::remove(stamp));
        QVERIFY(QFile::link(target, stamp));
        QVERIFY(QFileInfo(stamp).isSymLink());
        QString rebuilt;
        QVERIFY2(components::prepareClient(plan, inst, base, &rebuilt, &error), qPrintable(error));
        QCOMPARE(rebuilt, out);
        QVERIFY(QFileInfo(stamp).isFile());
        QVERIFY(!QFileInfo(stamp).isSymLink());
        QCOMPARE(readBytes(stamp), goodStamp);
        QVERIFY(QFileInfo(target).isFile());
        QCOMPARE(readBytes(target), targetBytes);
    }

    // 启用补丁 blob 被换成指向内容正确的外部 JAR 的符号链接：即使合成缓存仍在且
    // 摘要一致，也必须拒绝；不跟随链接、不改写目标、不返回旧缓存。
    {
        const QString target = external + QStringLiteral("/patch-target.jar");
        QVERIFY(writeBytes(target, patchBytes));
        const QByteArray targetBytes = readBytes(target);
        QVERIFY(QFile::remove(blob));
        QVERIFY(QFile::link(target, blob));
        QVERIFY(QFileInfo(blob).isSymLink());
        QString refused;
        QVERIFY(!components::prepareClient(plan, inst, base, &refused, &error));
        QVERIFY2(error.contains(QStringLiteral("符号链接")), qPrintable(error));
        QVERIFY(refused.size() == 0);
        QVERIFY(QFileInfo(blob).isSymLink());
        QCOMPARE(readBytes(target), targetBytes);
        QVERIFY(QFileInfo(out).isFile());
        QCOMPARE(readBytes(out), goodOut);
        // 重新导入可信来源：只移除缓存中的链接入口，恢复为普通文件，链接目标不变。
        QString restored;
        QVERIFY2(components::importArtifact(inst, patchSource, &restored, &error), qPrintable(error));
        QCOMPARE(restored, patchHash);
        QVERIFY(QFileInfo(blob).isFile());
        QVERIFY(!QFileInfo(blob).isSymLink());
        QCOMPARE(readBytes(blob), patchBytes);
        QCOMPARE(readBytes(target), targetBytes);
        QCOMPARE(readBytes(patchSource), patchBytes);
    }

    // clients 目录被换成指向外部的符号链接：拒绝使用；即使外部目录里预先放好摘要
    // 正确的合成缓存，也绝不读取或复用，外部字节不变。
    {
        const QString inst2 = root + QStringLiteral("/instances/clients-link");
        QString hash2;
        QVERIFY2(components::importArtifact(inst2, patchSource, &hash2, &error), qPrintable(error));
        const QString target = external + QStringLiteral("/clients-target");
        QVERIFY(QDir().mkpath(target));
        QVERIFY(writeBytes(target + QLatin1Char('/') + QFileInfo(out).fileName(), goodOut));
        QVERIFY(writeBytes(target + QLatin1Char('/') + QFileInfo(stamp).fileName(), goodStamp));
        const QByteArray targetOut = readBytes(target + QLatin1Char('/') + QFileInfo(out).fileName());
        const QByteArray targetStamp = readBytes(target + QLatin1Char('/') + QFileInfo(stamp).fileName());
        QVERIFY(QFile::link(target, inst2 + QStringLiteral("/.launcher/components/clients")));
        components::Plan plan2;
        plan2.patches = {components::Patch{patchHash, QStringLiteral("patch1.jar"), true}};
        QString refused;
        QVERIFY(!components::prepareClient(plan2, inst2, base, &refused, &error));
        QVERIFY2(error.contains(QStringLiteral("符号链接")), qPrintable(error));
        QVERIFY(refused.size() == 0);
        QCOMPARE(readBytes(target + QLatin1Char('/') + QFileInfo(out).fileName()), targetOut);
        QCOMPARE(readBytes(target + QLatin1Char('/') + QFileInfo(stamp).fileName()), targetStamp);
        QCOMPARE(readBytes(base), baseBytes);
        QCOMPARE(readBytes(patchSource), patchBytes);
    }

    // .launcher/components 被换成指向外部的符号链接：prepareClient 拒绝，外部保持为空。
    {
        const QString inst3 = root + QStringLiteral("/instances/components-link");
        const QString target = external + QStringLiteral("/components-target");
        QVERIFY(QDir().mkpath(target));
        QVERIFY(QDir().mkpath(inst3 + QStringLiteral("/.launcher")));
        QVERIFY(QFile::link(target, inst3 + QStringLiteral("/.launcher/components")));
        QString refused;
        QVERIFY(!components::prepareClient(plan, inst3, base, &refused, &error));
        QVERIFY2(error.contains(QStringLiteral("符号链接")), qPrintable(error));
        QVERIFY(refused.size() == 0);
        QCOMPARE(QDir(target).entryList(QDir::AllEntries | QDir::Hidden | QDir::System
                                        | QDir::NoDotAndDotDot),
                 QStringList());
        QCOMPARE(readBytes(base), baseBytes);
    }

    // 输出缓存路径被目录占用：拒绝覆盖，不删除该目录及其中文件。
    {
        const QString inst4 = root + QStringLiteral("/instances/out-dir");
        QString hash4;
        QVERIFY2(components::importArtifact(inst4, patchSource, &hash4, &error), qPrintable(error));
        components::Plan plan4;
        plan4.patches = {components::Patch{hash4, QStringLiteral("patch1.jar"), true}};
        QString out4;
        QVERIFY2(components::prepareClient(plan4, inst4, base, &out4, &error), qPrintable(error));
        QVERIFY(QFile::remove(out4));
        QVERIFY(QDir().mkpath(out4));
        QVERIFY(writeBytes(out4 + QStringLiteral("/keep.txt"), "keep"));
        const QString occupiedPath = out4;
        QVERIFY(!components::prepareClient(plan4, inst4, base, &out4, &error));
        QVERIFY2(error.contains(QStringLiteral("非普通文件")), qPrintable(error));
        QVERIFY(out4.size() == 0);
        QVERIFY(QFileInfo(occupiedPath).isDir());
        QCOMPARE(readBytes(occupiedPath + QStringLiteral("/keep.txt")), QByteArray("keep"));
    }

    // 全程原件字节不变。
    QCOMPARE(readBytes(base), baseBytes);
    QCOMPARE(readBytes(patchSource), patchBytes);
}

QTEST_GUILESS_MAIN(TestComponentJars)

#include "tst_componentjars.moc"
