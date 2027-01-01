QT = core testlib
CONFIG += console testcase c++17
CONFIG -= app_bundle
TARGET = tst_packarchive
unix: LIBS += -larchive
win32-g++|win32-clang-g++: LIBS += -larchive
win32-msvc: LIBS += archive.lib
INCLUDEPATH += ../src
# 语言资源与翻译注册由 src/i18n.pri 统一提供（应用、CLI 与独立 QtTest 共用）。
include(../src/i18n.pri)
# 归档套件必须链接生产 packformat 实现：导出包的回环用例直接调用 packs::parse。
SOURCES += tst_packarchive.cpp ../src/packarchive.cpp ../src/packformat.cpp
HEADERS += ../src/packtypes.h ../src/packarchive.h
