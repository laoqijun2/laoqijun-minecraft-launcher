#pragma once

#include "packworkflow.h"
#include <QFile>
#include <QTest>

namespace {

void put(const QString &path, const QByteArray &data)
{
    QVERIFY(QDir().mkpath(QFileInfo(path).absolutePath()));
    QFile file(path);
    QVERIFY(file.open(QIODevice::WriteOnly));
    QCOMPARE(file.write(data), data.size());
}

inline QByteArray content(const QString &path)
{
    QFile file(path);
    return file.open(QIODevice::ReadOnly) ? file.readAll() : QByteArray();
}

struct LocalGame {
    QTemporaryDir temp;
    QString game = temp.filePath("game");
    QString version = game + "/versions/1.20.1";
#ifdef Q_OS_WIN
    QString java = temp.filePath("jdk/bin/java.exe");
#else
    QString java = temp.filePath("jdk/bin/java");
#endif
    packs::Setup setup;
    LocalGame()
    {
        put(version + "/1.20.1.jar", "abc");
        put(version + "/1.20.1.json", R"({"id":"1.20.1","mainClass":"example.Main",
            "arguments":{"game":["--version","${version_name}"],"jvm":["-cp","${classpath}"]},
            "javaVersion":{"majorVersion":17},"downloads":{"client":{"size":3}},
            "libraries":[{"downloads":{"artifact":{"path":"core.jar","size":3}}}],
            "assetIndex":{"id":"5"}})");
        put(game + "/libraries/core.jar", "lib");
        put(game + "/assets/indexes/5.json", R"({"objects":{"demo":{"hash":"a9993e364706816aba3e25717850c26c9cd0d89d","size":3}}})");
        put(game + "/assets/objects/a9/a9993e364706816aba3e25717850c26c9cd0d89d", "abc");
        put(java, "sample");
        QFile::setPermissions(java, QFileDevice::ReadOwner | QFileDevice::ExeOwner);
        put(temp.filePath("jdk/release"), "JAVA_VERSION=\"17.0.9\"\nOS_ARCH=\""
            + QSysInfo::currentCpuArchitecture().toUtf8() + "\"\n");
        setup.install.gameRoot = game;
        setup.install.systemJava = java;
        setup.catalog.cache = CatalogCache{temp.filePath("cache")};
    }
};

} // namespace
