#pragma once

#include "download.h"
#include <QHash>
#include <QStringList>
#include <QUrl>
#include <functional>

namespace packs {

// Paths inside a pack and paths relative to the instance use forward slashes.
struct File {
    QString path;           // e.g. mods/example.jar, empty when only platform IDs are known
    QString source;         // relative to the unpacked source root, empty for a download
    QString platform;       // modrinth, curseforge, ftb, direct
    QString projectId;
    QString versionId;      // Modrinth version ID or CurseForge file ID
    QStringList urls;
    QString sha1, sha512, sha256;
    qint64 size = -1;
    bool required = true;
    QString title;
    QString alternatePlatform, alternateProjectId, alternateVersionId;
};

struct Manifest {
    QString format, name, icon, description, version;
    QString minecraft, loader, loaderVersion; // none, fabric, quilt, forge, neoforge, liteloader, legacyfabric
    QList<File> files;
    QStringList warnings;
};

using Progress = std::function<void(const QString &, qint64, qint64)>;
struct Context {
    DownloadCancelPtr cancel;
    Progress progress;
    DownloadSourcePolicy policy;
    QString curseKey;
    bool cancelled() const { return cancel && cancel->isCancelled(); }
};

// Pack formats. The caller supplies a local, unpacked directory.
bool parse(const QString &root, Manifest *result, QString *error);
QString modLine(const File &file); // single compact UTF-8 JSON record in mods.txt
bool parseModLine(const QString &line, File *file, QString *error);

// Archives. The caller owns empty destination directories and validates final paths too.
bool unpack(const QString &archive, const QString &root, const Context &ctx, QString *error);
bool safePath(const QString &relative);
bool copyFile(const QString &sourceRoot, const QString &source, const QString &targetRoot,
              const QString &target, const Context &ctx, QString *error);
bool writeLqj(const QString &instanceRoot, const Manifest &manifest, const QStringList &paths,
              const QString &output, const Context &ctx, QString *error);

// Network and recovery. Local replacements go through the same size and hash checks.
bool fetchPack(const QUrl &url, const QString &output, const Context &ctx, QString *error);
bool materialize(File *file, const QString &localReplacement, const QString &emptyRoot,
                 const Context &ctx, QString *error);
bool identify(const QString &localFile, File *file, const Context &ctx, QString *error);

} // namespace packs
