#include "theme.h"

#include <QColor>
#include <QDir>
#include <QFont>
#include <QGuiApplication>
#include <QIcon>
#include <QPalette>
#include <QSettings>
#include <QStandardPaths>
#include <QStyleHints>
#include <memory>

namespace {
constexpr char kDesktopFile[] = "org.laoqijun2.local-launcher";
QString g_appearanceOverride;  // "dark" / "light"；空表示跟随系统

QString kdeGlobalsPath()
{
    const QString located = QStandardPaths::locate(QStandardPaths::ConfigLocation,
                                                   QStringLiteral("kdeglobals"));
    if (!located.isEmpty())
        return located;
    return QDir::homePath() + QStringLiteral("/.config/kdeglobals");
}

std::unique_ptr<QSettings> kdeGlobals()
{
    return std::make_unique<QSettings>(kdeGlobalsPath(), QSettings::IniFormat);
}

QString readKdeString(QSettings &settings, const QString &group, const QString &key)
{
    settings.beginGroup(group);
    const QString value = settings.value(key).toString().trimmed();
    settings.endGroup();
    return value;
}

QColor readKdeColor(QSettings &settings, const QString &group, const QString &key)
{
    // QSettings 将未加引号的逗号分隔 RGB 解析为 QStringList。
    const QString value = settings.value(group + '/' + key).toStringList().join(',');
    if (value.isEmpty())
        return {};
    const QStringList parts = value.split(',');
    if (parts.size() < 3)
        return {};
    bool ok = false;
    const int r = parts.at(0).trimmed().toInt(&ok);
    if (!ok)
        return {};
    const int g = parts.at(1).trimmed().toInt(&ok);
    if (!ok)
        return {};
    const int b = parts.at(2).trimmed().toInt(&ok);
    if (!ok)
        return {};
    return QColor(qBound(0, r, 255), qBound(0, g, 255), qBound(0, b, 255));
}

QPalette kdePalette(QSettings &config, QPalette fallback)
{
    const auto color = [&](const QString &group, const QString &key, QColor defaultColor) {
        const auto value = readKdeColor(config, "Colors:" + group, key);
        return value.isValid() ? value : defaultColor;
    };
    const auto bg = color("Window", "BackgroundNormal", {});
    const auto fg = color("Window", "ForegroundNormal", {});
    if (!bg.isValid() || !fg.isValid())
        return fallback;

    QPalette palette(color("Button", "BackgroundNormal", bg), bg);
    const auto pair = [&](const QString &group, QPalette::ColorRole background,
                          QPalette::ColorRole foreground) {
        palette.setColor(background, color(group, "BackgroundNormal", bg));
        palette.setColor(foreground, color(group, "ForegroundNormal", fg));
        palette.setColor(QPalette::Disabled, foreground,
                         color(group, "ForegroundInactive", fg));
    };
    pair("Window", QPalette::Window, QPalette::WindowText);
    pair("View", QPalette::Base, QPalette::Text);
    pair("Button", QPalette::Button, QPalette::ButtonText);
    pair("Selection", QPalette::Highlight, QPalette::HighlightedText);
    pair("Tooltip", QPalette::ToolTipBase, QPalette::ToolTipText);
    palette.setColor(QPalette::AlternateBase, color("View", "BackgroundAlternate", bg));
    palette.setColor(QPalette::PlaceholderText, color("View", "ForegroundInactive", fg));
    palette.setColor(QPalette::Link, color("View", "ForegroundLink", fg));
    palette.setColor(QPalette::LinkVisited, color("View", "ForegroundVisited", fg));
    palette.setColor(QPalette::Accent, palette.highlight().color());
    return palette;
}

QString iconThemeFromGlobals(QSettings &settings)
{
    const QString icons = readKdeString(settings, QStringLiteral("Icons"),
                                        QStringLiteral("Theme"));
    if (!icons.isEmpty())
        return icons;
    return readKdeString(settings, QStringLiteral("General"), QStringLiteral("Theme"));
}
} // namespace

void kde_theme::applyDesktopIntegration(QGuiApplication *app)
{
    if (!app)
        return;

    // XDG 应用 ID 与桌面文件、窗口 WMClass 绑定。
    QGuiApplication::setDesktopFileName(QString::fromLatin1(kDesktopFile));

    auto settings = kdeGlobals();
    if (!settings)
        return;

    // 图标主题：平台主题插件或显式设置已提供主题时不覆盖，只在默认/空主题时补上。
    const QString configuredIconTheme = iconThemeFromGlobals(*settings);
    const QString currentIconTheme = QIcon::themeName();
    if (currentIconTheme.isEmpty() || currentIconTheme == QStringLiteral("hicolor")) {
        const QString iconTheme = configuredIconTheme.isEmpty()
            ? effectiveIconTheme()
            : configuredIconTheme;
        if (!iconTheme.isEmpty())
            QIcon::setThemeName(iconTheme);
    }

    // 调色板：kdeglobals 提供 KDE 当前生效的颜色；缺失时保留平台主题给出的调色板。
    QGuiApplication::setPalette(kdePalette(*settings, QGuiApplication::palette()));

    // 字体：kdeglobals [General] font 采用 KConfig 逗号格式
    // "<family>,<pointSize>,<pixelSize>,<style>,<weight>,..."。
    const QString fontLine = readKdeString(*settings, QStringLiteral("General"),
                                           QStringLiteral("font"));
    if (!fontLine.isEmpty()) {
        const QStringList fields = fontLine.split(',');
        QFont font = QGuiApplication::font();
        const QString family = fields.value(0).trimmed();
        bool ok = false;
        const int pointSize = fields.value(1).trimmed().toInt(&ok);
        if (!family.isEmpty())
            font.setFamily(family);
        if (ok && pointSize > 0 && pointSize <= 144)
            font.setPointSize(pointSize);
        QGuiApplication::setFont(font);
    }
}

QString kde_theme::effectiveIconTheme()
{
    auto settings = kdeGlobals();
    if (settings) {
        const QString configured = iconThemeFromGlobals(*settings);
        if (!configured.isEmpty())
            return configured;
    }
    return isDarkScheme() ? QStringLiteral("breeze-dark") : QStringLiteral("breeze");
}

void kde_theme::applyAppearanceOverride(const QString &appearance)
{
    const bool wasSystem = g_appearanceOverride.isEmpty();
    g_appearanceOverride = (appearance == "dark" || appearance == "light") ? appearance : QString();
    auto *app = qGuiApp;
    if (!app || (wasSystem && g_appearanceOverride.isEmpty()))
        return;

    // Kirigami 的 KDE 插件从此应用属性加载 KColorScheme；先设置路径，再由
    // Qt 调色板变更通知已有控件。仅 setPalette 不会切换 Kirigami 语义色。
    constexpr auto key = "KDE_COLOR_SCHEME_PATH";
    static QPalette systemPalette;
    static QVariant systemPath;
    if (wasSystem) {
        systemPalette = app->palette();
        systemPath = app->property(key);
    }
    if (g_appearanceOverride.isEmpty()) {
        app->setProperty(key, systemPath);
        app->styleHints()->unsetColorScheme();
        // 覆盖期间桌面也可能更换配色，优先读取当前的 kdeglobals。
        app->setPalette(kdePalette(*kdeGlobals(), systemPalette));
        return;
    }

    const bool dark = appearance == "dark";
    const auto path = QStandardPaths::locate(QStandardPaths::GenericDataLocation,
        dark ? "color-schemes/BreezeDark.colors" : "color-schemes/BreezeLight.colors");
    if (path.isEmpty()) {
        // 未安装 Breeze 时释放旧的显式调色板，让 Qt 平台主题响应明暗请求。
        app->setProperty(key, systemPath);
        app->setPalette(QPalette());
    } else {
        app->setProperty(key, path);
    }
    app->styleHints()->setColorScheme(dark ? Qt::ColorScheme::Dark : Qt::ColorScheme::Light);
    if (!path.isEmpty()) {
        QSettings scheme(path, QSettings::IniFormat);
        app->setPalette(kdePalette(scheme, systemPalette));
    }
}

QString kde_theme::colorSchemeName()
{
    if (g_appearanceOverride == QStringLiteral("dark"))
        return QStringLiteral("Breeze Dark");
    if (g_appearanceOverride == QStringLiteral("light"))
        return QStringLiteral("Breeze Light");
    auto settings = kdeGlobals();
    if (settings) {
        const QString configured = readKdeString(*settings, QStringLiteral("General"),
                                                 QStringLiteral("ColorScheme"));
        if (!configured.isEmpty())
            return configured;
        // 新版 Plasma 可能只写 ColorSchemeHash，直接按平台主题报告的配色说明。
    }
    if (const auto *hints = QGuiApplication::styleHints()) {
        switch (hints->colorScheme()) {
        case Qt::ColorScheme::Dark:
            return QStringLiteral("Breeze Dark");
        case Qt::ColorScheme::Light:
            return QStringLiteral("Breeze Light");
        case Qt::ColorScheme::Unknown:
            break;
        }
    }
    return QStringLiteral("Breeze");
}

bool kde_theme::isDarkScheme()
{
    const QString name = colorSchemeName();
    if (name.contains(QStringLiteral("dark"), Qt::CaseInsensitive))
        return true;
    if (name.contains(QStringLiteral("light"), Qt::CaseInsensitive))
        return false;
    if (const auto *hints = QGuiApplication::styleHints())
        return hints->colorScheme() == Qt::ColorScheme::Dark;
    return false;
}
