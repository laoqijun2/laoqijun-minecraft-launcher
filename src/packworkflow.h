#pragma once

#include "instances.h"
#include "install.h"
#include "packtypes.h"
#include <QTemporaryDir>
#include <memory>

namespace packs {

struct Selection {
    File file;
    bool selected = false;
    QString error, replacement;
    bool isMod = false;
};

// The extracted source lives until the preview is discarded, including after a failed import.
struct Preview {
    std::shared_ptr<QTemporaryDir> temporary;
    QString root;
    Manifest manifest;
    QList<Selection> entries;
};

struct Setup {
    CatalogSetup catalog;
    InstallSetup install;
    DownloadOptions options;
    bool allowJavaDownload = true;
};

struct Prepared {
    std::shared_ptr<QTemporaryDir> staging;
    QString versionDirectory, java;
};

Preview inspectSource(const QString &source, const Context &ctx, QString *error);
Prepared prepare(Preview *preview, const Setup &setup, const Context &ctx, QString *error);
GameInstance commit(InstanceStore &store, const InstanceRequest &request,
                    const Prepared &prepared, QString *error);
Preview forExport(const GameInstance &instance, QString *error);
bool exportSelected(const Preview &preview, const QString &output, const Context &ctx, QString *error);

} // namespace packs
