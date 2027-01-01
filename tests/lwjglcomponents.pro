QT = core testlib
CONFIG += console testcase c++17
CONFIG -= app_bundle
TARGET = tst_lwjglcomponents
INCLUDEPATH += ../src
# 语言资源与翻译注册由 src/i18n.pri 统一提供（应用、CLI 与独立 QtTest 共用）。
include(../src/i18n.pri)
SOURCES += tst_lwjglcomponents.cpp ../src/lwjglcomponents.cpp ../src/versionmeta.cpp ../src/legacy.cpp ../src/gameruntime.cpp
HEADERS += ../src/lwjglcomponents.h ../src/versionmeta.h ../src/legacy.h ../src/gameruntime.h
