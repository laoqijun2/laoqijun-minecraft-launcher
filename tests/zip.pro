QT = core testlib
CONFIG += console testcase c++17
CONFIG -= app_bundle
TARGET = tst_zip
unix: LIBS += -lz
win32-msvc: LIBS += zlib.lib
win32-g++: LIBS += -lz
INCLUDEPATH += ../src
# 语言资源与翻译注册由 src/i18n.pri 统一提供（应用、CLI 与独立 QtTest 共用）。
include(../src/i18n.pri)
SOURCES += tst_zip.cpp ../src/zip.cpp
HEADERS += ../src/zip.h
