QT = core testlib
CONFIG += console testcase c++17
CONFIG -= app_bundle
TARGET = tst_gameruntime
INCLUDEPATH += ../src
# 语言资源与翻译注册由 src/i18n.pri 统一提供（应用、CLI 与独立 QtTest 共用）。
include(../src/i18n.pri)
SOURCES += tst_gameruntime.cpp ../src/gameruntime.cpp ../src/versionmeta.cpp ../src/legacy.cpp
HEADERS += ../src/gameruntime.h ../src/versionmeta.h ../src/legacy.h
