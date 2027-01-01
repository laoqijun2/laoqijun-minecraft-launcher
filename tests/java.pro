QT = core concurrent testlib
CONFIG += console testcase c++17
CONFIG -= app_bundle
TARGET = tst_java
INCLUDEPATH += ../src
# 语言资源与翻译注册由 src/i18n.pri 统一提供（应用、CLI 与独立 QtTest 共用）。
include(../src/i18n.pri)
SOURCES += tst_java.cpp ../src/java.cpp ../src/download.cpp ../src/versionmeta.cpp \
           ../src/legacy.cpp
HEADERS += ../src/java.h ../src/download.h ../src/versionmeta.h ../src/legacy.h
SOURCES += ../src/downloadsupport.cpp
QT += network
