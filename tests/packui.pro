QT += core gui qml quick quickcontrols2 testlib
CONFIG += console testcase c++17
CONFIG -= app_bundle
TARGET = tst_packui
INCLUDEPATH += ../src
# 语言资源与翻译注册由 src/i18n.pri 统一提供（应用、CLI 与独立 QtTest 共用）。
include(../src/i18n.pri)
SOURCES += tst_packui.cpp
DISTFILES += packui_harness.qml
DEFINES += LAUNCHER_NO_KEYCHAIN
