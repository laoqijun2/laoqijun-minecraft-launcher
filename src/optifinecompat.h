#pragma once

#include "optifinemeta.h"

#include <QString>
#include <QStringList>
#include <QUrl>
#include <QVector>

// Player's OptiFine choice: standalone install (no loader) or combined with a mod loader.
// Game version, loader build and OptiFine release are checked together; the publisher's
// documented compatibility decides whether installation is allowed.
struct OptiFineSelection {
    bool enabled = false;
    QString build;          // e.g. HD_U_I6; empty means no OptiFine
    QString packagePath;    // local package obtained from the official OptiFine site
    // Only set when the caller registered a publisher-permitted automatic source.
    QUrl autoSourceUrl;
    QString autoSourceSha1;
    qint64 autoSourceSize = -1;
    QString autoSourcePublisher;

    bool hasAutoSource() const
    {
        return !autoSourceUrl.isEmpty() || !autoSourceSha1.trimmed().isEmpty()
            || autoSourceSize >= 0 || !autoSourcePublisher.trimmed().isEmpty();
    }
};

enum class OptiFineCompatibilityStatus { NotSelected, Compatible, Conflict, Insufficient };

struct OptiFineCompatibility {
    OptiFineCompatibilityStatus status = OptiFineCompatibilityStatus::NotSelected;
    QString gameVersion;
    QString loaderKind;       // loaderKindKey: empty/none, forge, fabric, quilt, neoforge...
    QString loaderBuild;
    OptiFineBuild optiFine;
    QString summary;          // short conclusion shown in the UI
    QString reason;           // evidence, conflict reason or uncertainty explanation
    QStringList evidence;     // publisher quotes and source URLs
    QStringList alternatives; // grounded, actionable alternatives

    bool installable() const { return status == OptiFineCompatibilityStatus::Compatible; }
};

QString optiFineLoaderKindName(const QString &loaderKind);
QString optiFineCompatibilityLabel(OptiFineCompatibilityStatus status);

// Check game version, loader build and OptiFine release together using only
// publisher-published compatibility facts: the official downloads page (Forge
// version per release) and the official changelog (compatible with Forge/NeoForge,
// not compatible with Forge, antialiasing conflict). The catalog is used to offer
// concrete alternatives when a selection is blocked.
OptiFineCompatibility evaluateOptiFineCombination(const QString &gameVersion,
                                                  const QString &loaderKind,
                                                  const QString &loaderBuild,
                                                  const OptiFineBuild &build,
                                                  const OptiFineCatalog *catalog = nullptr);

// Evaluate every OptiFine release listed for the game version, so the UI can show
// choices together with their reasons.
QVector<OptiFineCompatibility> evaluateOptiFineChoices(const OptiFineCatalog &catalog,
                                                       const QString &loaderKind,
                                                       const QString &loaderBuild);
