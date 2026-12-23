#include "zip.h"

#include <QTemporaryDir>
#include <QtTest>
#include <zlib.h>

namespace {
struct Entry {
    QByteArray name;
    QByteArray content;
    bool deflate = false;
    // 覆盖中央目录里的本地头偏移，用来构造越界与越界前的边界样例。
    quint32 localOffsetOverride = 0;
    bool overrideLocalOffset = false;
};

void put16(QByteArray &out, quint16 value)
{
    for (int index = 0; index < 2; ++index) out.append(char((value >> (8 * index)) & 0xff));
}

void put32(QByteArray &out, quint32 value)
{
    for (int index = 0; index < 4; ++index) out.append(char((value >> (8 * index)) & 0xff));
}

QByteArray deflateRaw(const QByteArray &input)
{
    z_stream stream{};
    if (deflateInit2(&stream, Z_DEFAULT_COMPRESSION, Z_DEFLATED, -MAX_WBITS, 8,
                     Z_DEFAULT_STRATEGY) != Z_OK)
        return {};
    QByteArray output;
    output.resize(int(deflateBound(&stream, uLong(input.size()))));
    stream.next_in = reinterpret_cast<Bytef *>(const_cast<char *>(input.constData()));
    stream.avail_in = uInt(input.size());
    stream.next_out = reinterpret_cast<Bytef *>(output.data());
    stream.avail_out = uInt(output.size());
    const int result = deflate(&stream, Z_FINISH);
    const auto written = qint64(stream.total_out);
    deflateEnd(&stream);
    if (result != Z_STREAM_END) return {};
    output.resize(int(written));
    return output;
}

// 生成只包含所需字段的 zip：本地头、中央目录与目录结束记录。
QByteArray buildZip(const QList<Entry> &entries)
{
    QByteArray bodies;
    QByteArray directory;
    for (const auto &entry : entries) {
        const auto payload = entry.deflate ? deflateRaw(entry.content) : entry.content;
        const quint32 localOffset = quint32(bodies.size());
        put32(bodies, 0x04034b50);
        put16(bodies, 20);
        put16(bodies, 0);
        put16(bodies, entry.deflate ? 8 : 0);
        put16(bodies, 0);
        put16(bodies, 0);
        put32(bodies, 0);
        put32(bodies, quint32(payload.size()));
        put32(bodies, quint32(entry.content.size()));
        put16(bodies, quint16(entry.name.size()));
        put16(bodies, 0);
        bodies += entry.name;
        bodies += payload;

        put32(directory, 0x02014b50);
        put16(directory, 20);
        put16(directory, 20);
        put16(directory, 0);
        put16(directory, entry.deflate ? 8 : 0);
        put16(directory, 0);
        put16(directory, 0);
        put32(directory, 0);
        put32(directory, quint32(payload.size()));
        put32(directory, quint32(entry.content.size()));
        put16(directory, quint16(entry.name.size()));
        put16(directory, 0);
        put16(directory, 0);
        put16(directory, 0);
        put16(directory, 0);
        put32(directory, 0);
        put32(directory, entry.overrideLocalOffset ? entry.localOffsetOverride : localOffset);
        directory += entry.name;
    }
    QByteArray archive = bodies + directory;
    put32(archive, 0x06054b50);
    put16(archive, 0);
    put16(archive, 0);
    put16(archive, quint16(entries.size()));
    put16(archive, quint16(entries.size()));
    put32(archive, quint32(directory.size()));
    put32(archive, quint32(bodies.size()));
    put16(archive, 0);
    return archive;
}

QByteArray readFile(const QString &path)
{
    QFile file(path);
    return file.open(QIODevice::ReadOnly) ? file.readAll() : QByteArray();
}
}

class ZipTests : public QObject {
    Q_OBJECT

private slots:
    void extractsStoredAndDeflatedFilesAndSkipsMetadata()
    {
        QTemporaryDir temp;
        QVERIFY(temp.isValid());
        const auto archive = temp.filePath("native.zip");
        const QByteArray large("Minecraft native library bytes, repeated. ", 42);
        QList<Entry> entries{
            {QByteArray("liblwjgl.so"), QByteArray("stored-content")},
            {QByteArray("nested/jemalloc.dll"), large.repeated(64), true},
            {QByteArray("META-INF/MANIFEST.MF"), QByteArray("ignored")},
        };
        QFile file(archive);
        QVERIFY(file.open(QIODevice::WriteOnly));
        const auto bytes = buildZip(entries);
        QCOMPARE(file.write(bytes), qint64(bytes.size()));
        file.close();

        QString error;
        const auto destination = temp.filePath("out");
        QVERIFY2(extractZip(archive, destination, &error), qPrintable(error));
        QCOMPARE(readFile(destination + "/liblwjgl.so"), QByteArray("stored-content"));
        QCOMPARE(readFile(destination + "/nested/jemalloc.dll"), large.repeated(64));
        QVERIFY(!QFileInfo::exists(destination + "/META-INF"));
    }

    void localOffsetBeyondIntRangeIsRejectedWithoutReadingOutsideTheArchive()
    {
        QTemporaryDir temp;
        QVERIFY(temp.isValid());
        // 本地头偏移 0x80000000：按 int 处理会变成负数并读出界，必须按 64 位比较后拒绝。
        Entry entry{QByteArray("liblwjgl.so"), QByteArray("content")};
        entry.overrideLocalOffset = true;
        entry.localOffsetOverride = 0x80000000u;
        const auto archive = temp.filePath("offset.zip");
        QFile file(archive);
        QVERIFY(file.open(QIODevice::WriteOnly));
        file.write(buildZip({entry}));
        file.close();

        QString error;
        QVERIFY(!extractZip(archive, temp.filePath("out"), &error));
        QVERIFY2(error.contains(QStringLiteral("损坏")) || error.contains(QStringLiteral("越界")),
                 qPrintable(error));
    }

    void maximumLocalOffsetIsRejected()
    {
        QTemporaryDir temp;
        QVERIFY(temp.isValid());
        Entry entry{QByteArray("liblwjgl.so"), QByteArray("content")};
        entry.overrideLocalOffset = true;
        entry.localOffsetOverride = 0xffffffffu;
        const auto archive = temp.filePath("offset.zip");
        QFile file(archive);
        QVERIFY(file.open(QIODevice::WriteOnly));
        file.write(buildZip({entry}));
        file.close();

        QString error;
        QVERIFY(!extractZip(archive, temp.filePath("out"), &error));
        QVERIFY(!error.isEmpty());
    }

    void backslashPathsAreRejected()
    {
        QTemporaryDir temp;
        QVERIFY(temp.isValid());
        const auto archive = temp.filePath("windows.zip");
        QFile file(archive);
        QVERIFY(file.open(QIODevice::WriteOnly));
        file.write(buildZip({{QByteArray("nested\\..\\evil.txt"), QByteArray("content")}}));
        file.close();

        QString error;
        QVERIFY(!extractZip(archive, temp.filePath("out"), &error));
        QVERIFY2(error.contains(QStringLiteral("不安全")), qPrintable(error));
        QVERIFY(!QFileInfo::exists(temp.filePath("evil.txt")));
    }

    void parentDirectoryPathsAreRejected()
    {
        QTemporaryDir temp;
        QVERIFY(temp.isValid());
        const auto archive = temp.filePath("traversal.zip");
        QFile file(archive);
        QVERIFY(file.open(QIODevice::WriteOnly));
        file.write(buildZip({{QByteArray("../evil.txt"), QByteArray("content")}}));
        file.close();

        QString error;
        QVERIFY(!extractZip(archive, temp.filePath("out"), &error));
        QVERIFY2(error.contains(QStringLiteral("不安全")), qPrintable(error));
        QVERIFY(!QFileInfo::exists(temp.filePath("evil.txt")));
    }

    void cumulativeExtractionBudgetIsEnforced()
    {
        QTemporaryDir temp;
        QVERIFY(temp.isValid());
        const QByteArray content(1000, 'x');
        QList<Entry> entries{
            {QByteArray("first.bin"), content, true},
            {QByteArray("second.bin"), content, true},
        };
        const auto archive = temp.filePath("many.zip");
        QFile file(archive);
        QVERIFY(file.open(QIODevice::WriteOnly));
        file.write(buildZip(entries));
        file.close();

        ZipLimits limits;
        limits.maxTotalBytes = 1500;
        QString error;
        QVERIFY(!extractZip(archive, temp.filePath("out"), &error, limits));
        QVERIFY2(error.contains(QStringLiteral("累计解压")), qPrintable(error));
        // 预算足够时同一个压缩包可以正常解压。
        QVERIFY2(extractZip(archive, temp.filePath("ok"), &error), qPrintable(error));
    }

    void entryCountLimitIsEnforced()
    {
        QTemporaryDir temp;
        QVERIFY(temp.isValid());
        const auto archive = temp.filePath("entries.zip");
        QFile file(archive);
        QVERIFY(file.open(QIODevice::WriteOnly));
        file.write(buildZip({{QByteArray("one"), QByteArray("1")},
                             {QByteArray("two"), QByteArray("2")}}));
        file.close();

        ZipLimits limits;
        limits.maxEntries = 1;
        QString error;
        QVERIFY(!extractZip(archive, temp.filePath("out"), &error, limits));
        QVERIFY2(error.contains(QStringLiteral("条目过多")), qPrintable(error));
    }

    void archiveSizeLimitIsEnforced()
    {
        QTemporaryDir temp;
        QVERIFY(temp.isValid());
        const auto archive = temp.filePath("big.zip");
        QFile file(archive);
        QVERIFY(file.open(QIODevice::WriteOnly));
        file.write(buildZip({{QByteArray("payload"), QByteArray(4096, 'z')}}));
        file.close();

        ZipLimits limits;
        limits.maxArchiveBytes = 64;
        QString error;
        QVERIFY(!extractZip(archive, temp.filePath("out"), &error, limits));
        QVERIFY2(error.contains(QStringLiteral("压缩包过大")), qPrintable(error));
    }

    void garbageIsNotTreatedAsAnArchive()
    {
        QTemporaryDir temp;
        QVERIFY(temp.isValid());
        const auto archive = temp.filePath("garbage.zip");
        QFile file(archive);
        QVERIFY(file.open(QIODevice::WriteOnly));
        file.write(QByteArray(1024, 'n'));
        file.close();

        QString error;
        QVERIFY(!extractZip(archive, temp.filePath("out"), &error));
        QVERIFY2(error.contains(QStringLiteral("不是有效的 zip")), qPrintable(error));
    }
};

QTEST_GUILESS_MAIN(ZipTests)
#include "tst_zip.moc"
