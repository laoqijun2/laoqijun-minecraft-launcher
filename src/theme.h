#pragma once

#include <QString>
#include <QPalette>

class QGuiApplication;
class QPalette;
class QColor;

// KDE 桌面集成辅助：不链接 KF6 C++ 库，仅读取 kdeglobals 与 QGuiApplication
// 的 platform theme 状态，因此 qmake 可直接编译。
namespace kde_theme {
// 设置 XDG 应用 ID，并应用系统调色板、图标主题与字体。
// 不修改 QT_QPA_PLATFORMTHEME：尊重玩家或桌面会话显式选择的平台主题。
void applyDesktopIntegration(QGuiApplication *app);

// 应用 setup.json 中显式选择的外观（dark/light）；"system" 时保持桌面默认不覆盖。
void applyAppearanceOverride(const QString &appearance);

// 读取 ~/.config/kdeglobals 的 Theme=，没有配置时按当前配色回落到
// breeze-dark / breeze。
QString effectiveIconTheme();

// 读取 kdeglobals 的 ColorScheme=；缺失时按 styleHints()->colorScheme() 返回
// "Breeze Dark" / "Breeze Light" / "Breeze"。
QString colorSchemeName();

// 当前是否为深色配色方案。
bool isDarkScheme();

// 语义色：随 KDE 深/浅配色切换，避免硬编码固定深色值。
enum class SemanticColor { Success, Warning, Error, Muted, Accent };
QColor semanticColor(SemanticColor role);
QString semanticColorHex(SemanticColor role);

// 由当前调色板生成整套 Widgets QSS，替代硬编码深色样式表。
QString paletteStyleSheet(const QPalette &palette);
// 生成标签用的内联样式：color:#...; 后接 extra（如 font-size）。
QString paletteTextStyle(QPalette::ColorRole role, const QString &extra = {});
QString semanticTextStyle(SemanticColor role, const QString &extra = {});
}
