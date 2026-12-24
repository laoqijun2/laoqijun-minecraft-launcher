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
#include <QPalette>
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
    const QString value = readKdeString(settings, group, key);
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
    const QColor windowBg = readKdeColor(*settings, QStringLiteral("Colors:Window"),
                                         QStringLiteral("BackgroundNormal"));
    const QColor windowFg = readKdeColor(*settings, QStringLiteral("Colors:Window"),
                                         QStringLiteral("ForegroundNormal"));
    if (windowBg.isValid() && windowFg.isValid()) {
        QPalette palette = QGuiApplication::palette();
        const QColor viewBg = readKdeColor(*settings, QStringLiteral("Colors:View"),
                                           QStringLiteral("BackgroundNormal"));
        const QColor buttonBg = readKdeColor(*settings, QStringLiteral("Colors:Button"),
                                             QStringLiteral("BackgroundNormal"));
        const QColor selectionBg = readKdeColor(*settings, QStringLiteral("Colors:Selection"),
                                                QStringLiteral("BackgroundNormal"));
        const QColor selectionFg = readKdeColor(*settings, QStringLiteral("Colors:Selection"),
                                                QStringLiteral("ForegroundNormal"));
        const QColor linkFg = readKdeColor(*settings, QStringLiteral("Colors:Window"),
                                           QStringLiteral("ForegroundLink"));
        palette.setColor(QPalette::Window, windowBg);
        palette.setColor(QPalette::WindowText, windowFg);
        palette.setColor(QPalette::Base, viewBg.isValid() ? viewBg : windowBg);
        palette.setColor(QPalette::AlternateBase, windowBg);
        palette.setColor(QPalette::Text, windowFg);
        palette.setColor(QPalette::Button, buttonBg.isValid() ? buttonBg : windowBg);
        palette.setColor(QPalette::ButtonText, windowFg);
        if (selectionBg.isValid())
            palette.setColor(QPalette::Highlight, selectionBg);
        if (selectionFg.isValid())
            palette.setColor(QPalette::HighlightedText, selectionFg);
        if (linkFg.isValid())
            palette.setColor(QPalette::Link, linkFg);
        QGuiApplication::setPalette(palette);
    }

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
    g_appearanceOverride = (appearance == QStringLiteral("dark")
                            || appearance == QStringLiteral("light"))
        ? appearance : QString();
    auto *hints = QGuiApplication::styleHints();
    if (!hints) return;
    if (g_appearanceOverride == QStringLiteral("dark")) {
        hints->setColorScheme(Qt::ColorScheme::Dark);
        // KDE 平台主题会固定 styleHints()->colorScheme()，因此显式覆盖时
        // 同步调整调色板，保证 Widgets 与内联 QSS 真正切换深色/浅色。
        QPalette palette = QGuiApplication::palette();
        palette.setColor(QPalette::Window, QColor(0x20, 0x23, 0x26));
        palette.setColor(QPalette::WindowText, QColor(0xfc, 0xfc, 0xfc));
        palette.setColor(QPalette::Base, QColor(0x14, 0x16, 0x18));
        palette.setColor(QPalette::Text, QColor(0xfc, 0xfc, 0xfc));
        palette.setColor(QPalette::Button, QColor(0x29, 0x2c, 0x30));
        palette.setColor(QPalette::ButtonText, QColor(0xfc, 0xfc, 0xfc));
        palette.setColor(QPalette::Highlight, QColor(0x3d, 0xae, 0xe9));
        palette.setColor(QPalette::HighlightedText, QColor(0xfc, 0xfc, 0xfc));
        QGuiApplication::setPalette(palette);
    } else if (g_appearanceOverride == QStringLiteral("light")) {
        hints->setColorScheme(Qt::ColorScheme::Light);
        QPalette palette = QGuiApplication::palette();
        palette.setColor(QPalette::Window, QColor(0xef, 0xef, 0xef));
        palette.setColor(QPalette::WindowText, QColor(0x00, 0x00, 0x00));
        palette.setColor(QPalette::Base, QColor(0xff, 0xff, 0xff));
        palette.setColor(QPalette::Text, QColor(0x00, 0x00, 0x00));
        palette.setColor(QPalette::Button, QColor(0xef, 0xef, 0xef));
        palette.setColor(QPalette::ButtonText, QColor(0x00, 0x00, 0x00));
        palette.setColor(QPalette::Highlight, QColor(0x30, 0x8c, 0xc6));
        palette.setColor(QPalette::HighlightedText, QColor(0xff, 0xff, 0xff));
        QGuiApplication::setPalette(palette);
    }
    // system：保留 KDE 平台主题给出的配色方案，不覆盖。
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

QColor kde_theme::semanticColor(SemanticColor role)
{
    const bool dark = isDarkScheme();
    switch (role) {
    case SemanticColor::Success:
        return dark ? QColor(0x6b, 0xe1, 0xb1) : QColor(0x0f, 0x7a, 0x53);
    case SemanticColor::Warning:
        return dark ? QColor(0xff, 0xce, 0x90) : QColor(0xa6, 0x5a, 0x00);
    case SemanticColor::Error:
        return dark ? QColor(0xff, 0x9f, 0x9f) : QColor(0xb4, 0x26, 0x26);
    case SemanticColor::Muted:
        return dark ? QColor(0x92, 0xa7, 0xa6) : QColor(0x5b, 0x6b, 0x6b);
    case SemanticColor::Accent:
        return QGuiApplication::palette().color(QPalette::Highlight);
    }
    return QGuiApplication::palette().color(QPalette::WindowText);
}

QString kde_theme::semanticColorHex(SemanticColor role)
{
    return semanticColor(role).name(QColor::HexRgb);
}

QString kde_theme::paletteTextStyle(QPalette::ColorRole role, const QString &extra)
{
    const auto color = QGuiApplication::palette().color(role).name(QColor::HexRgb);
    return extra.isEmpty() ? QStringLiteral("color:%1;").arg(color)
                                       : QStringLiteral("color:%1;%2").arg(color, extra);
}

QString kde_theme::semanticTextStyle(SemanticColor role, const QString &extra)
{
    return extra.isEmpty()
        ? QStringLiteral("color:%1;").arg(semanticColorHex(role))
        : QStringLiteral("color:%1;%2").arg(semanticColorHex(role), extra);
}

QString kde_theme::paletteStyleSheet(const QPalette &palette)
{
    const auto window = palette.color(QPalette::Window).name(QColor::HexRgb);
    const auto base = palette.color(QPalette::Base).name(QColor::HexRgb);
    const auto text = palette.color(QPalette::Text).name(QColor::HexRgb);
    const auto windowText = palette.color(QPalette::WindowText).name(QColor::HexRgb);
    const auto button = palette.color(QPalette::Button).name(QColor::HexRgb);
    const auto buttonText = palette.color(QPalette::ButtonText).name(QColor::HexRgb);
    const auto border = palette.color(QPalette::Mid).name(QColor::HexRgb);
    const auto highlight = palette.color(QPalette::Highlight).name(QColor::HexRgb);
    const auto highlightedText = palette.color(QPalette::HighlightedText).name(QColor::HexRgb);
    const auto accentText = palette.color(QPalette::HighlightedText).name(QColor::HexRgb);
    return QStringLiteral(R"(
        QWidget { background: %1; color: %2; }
        QLineEdit { color: %3; background: %4; border: 1px solid %5;
                    border-radius: 9px; padding: 0 14px; font-size: 14px;
                    selection-background-color: %6; selection-color: %7; }
        QLineEdit:focus { border-color: %6; }
        QComboBox { color: %3; background: %4; border: 1px solid %5;
                    border-radius: 9px; padding: 0 12px; font-size: 14px; }
        QComboBox:focus { border-color: %6; }
        QComboBox::drop-down { border: none; width: 26px; }
        QComboBox QAbstractItemView { color: %3; background: %4;
                                      border: 1px solid %5; outline: none;
                                      selection-background-color: %6; selection-color: %7; }
        QPushButton { color: %8; font-size: 14px; font-weight: 500;
                      background: %9; border: 1px solid %5; border-radius: 9px; }
        QPushButton:hover { background: %6; color: %7; }
        QPushButton:focus { border-color: %6; }
        QPushButton:pressed { background: %5; }
        QPushButton:disabled, QLineEdit:disabled { color: %5; }
        QPushButton#check { color: %7; font-size: 15px; font-weight: 600;
                            background: %6; border: 2px solid transparent; }
        QPushButton#check:focus, QPushButton#check:hover { border-color: %2; }
        QPushButton#check:pressed { background: %5; }
        QPushButton#details { border: none; background: transparent; color: %6; }
        QPushButton#details:hover, QPushButton#details:focus { text-decoration: underline; }
        QDialog { background: %1; }
        QPlainTextEdit { background: %4; color: %3; border: 1px solid %5; padding: 10px; }
    )")
        .arg(window, windowText, text, base, border, highlight, highlightedText, buttonText,
             button);
}
