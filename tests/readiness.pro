QT = core concurrent testlib
CONFIG += console testcase c++17
CONFIG -= app_bundle
TARGET = tst_readiness
INCLUDEPATH += ../src
# 语言资源与翻译注册由 src/i18n.pri 统一提供（应用、CLI 与独立 QtTest 共用）。
include(../src/i18n.pri)
SOURCES += tst_readiness.cpp ../src/readiness.cpp ../src/gameruntime.cpp \
           ../src/versionmeta.cpp ../src/legacy.cpp
HEADERS += ../src/readiness.h ../src/gameruntime.h ../src/versionmeta.h \
           ../src/legacy.h
