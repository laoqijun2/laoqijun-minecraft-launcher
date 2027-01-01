QT = core testlib
CONFIG += console testcase c++17
CONFIG -= app_bundle
TARGET = tst_versionmodel
INCLUDEPATH += ../src
# 语言资源与翻译注册由 src/i18n.pri 统一提供（应用、CLI 与独立 QtTest 共用）。
include(../src/i18n.pri)
SOURCES += tst_versionmodel.cpp ../src/versiontypes.cpp ../src/versionlistmodel.cpp
HEADERS += ../src/versiontypes.h ../src/versionlistmodel.h ../src/catalog.h ../src/download.h
