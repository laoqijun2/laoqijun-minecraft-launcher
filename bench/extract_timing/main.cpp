#include "zip.h"

#include <QCoreApplication>
#include <QDir>
#include <QDirIterator>
#include <QElapsedTimer>
#include <QFileInfo>
#include <QStringList>
#include <cstdio>

// 工单 30：直接计时启动路径使用的 extractZip，量化真实原生库与合成大压缩包的解压成本。
int main(int argc, char **argv)
{
    QCoreApplication app(argc, argv);
    if (argc < 3) {
        std::printf("usage: %s <dest> <archive>...\n", argv[0]);
        return 2;
    }
    const QString dest = QString::fromLocal8Bit(argv[1]);
    QStringList archives;
    for (int i = 2; i < argc; ++i) archives << QString::fromLocal8Bit(argv[i]);
    QDir(dest).removeRecursively();
    QDir().mkpath(dest);
    int totalFiles = 0;
    qint64 totalBytes = 0;
    QStringList errors;
    QElapsedTimer timer;
    timer.start();
    for (const auto &archive : archives) {
        QString error;
        if (!extractZip(archive, dest, &error)) errors << archive + ": " + error;
    }
    const double ms = timer.nsecsElapsed() / 1e6;
    QDirIterator it(dest, QDir::Files, QDirIterator::Subdirectories);
    while (it.hasNext()) {
        it.next();
        ++totalFiles;
        totalBytes += it.fileInfo().size();
    }
    std::printf("extract: archives=%d files=%d bytes=%lld ms=%.2f errors=%s\n",
                archives.size(), totalFiles, static_cast<long long>(totalBytes), ms,
                errors.isEmpty() ? "none" : qPrintable(errors.join(" | ")));
    return errors.isEmpty() ? 0 : 1;
}
