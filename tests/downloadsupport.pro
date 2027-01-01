QT = core network testlib
CONFIG += console testcase c++17
CONFIG -= app_bundle
TARGET = tst_downloadsupport
INCLUDEPATH += ../src
# 语言资源与翻译注册由 src/i18n.pri 统一提供（应用、CLI 与独立 QtTest 共用）。
include(../src/i18n.pri)
SOURCES += tst_downloadsupport.cpp ../src/downloadsupport.cpp
HEADERS += ../src/downloadsupport.h ../src/download.h
SOURCES += ../src/downloadsupportnet.cpp
