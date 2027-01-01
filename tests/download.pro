QT = core concurrent network testlib
CONFIG += console testcase c++17
CONFIG -= app_bundle
TARGET = tst_download
INCLUDEPATH += ../src
# 语言资源与翻译注册由 src/i18n.pri 统一提供（应用、CLI 与独立 QtTest 共用）。
include(../src/i18n.pri)
SOURCES += tst_download.cpp ../src/download.cpp ../src/downloadfetch.cpp \
           ../src/versionmeta.cpp
HEADERS += ../src/download.h ../src/versionmeta.h
SOURCES += ../src/downloadsupport.cpp
SOURCES += ../src/downloadsupportnet.cpp
