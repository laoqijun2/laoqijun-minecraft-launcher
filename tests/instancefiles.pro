QT += core gui qml quick quickcontrols2 testlib
unix: LIBS += -lz
CONFIG += console testcase c++17
CONFIG -= app_bundle
TARGET = tst_instancefiles
INCLUDEPATH += ../src
# 语言资源与翻译注册由 src/i18n.pri 统一提供（应用、CLI 与独立 QtTest 共用）。
include(../src/i18n.pri)
SOURCES += tst_instancefiles.cpp ../src/instancefiles.cpp ../src/instances.cpp \
           ../src/versionmeta.cpp ../src/zip.cpp ../src/legacy.cpp
HEADERS += ../src/instancefiles.h ../src/instances.h ../src/versionmeta.h ../src/zip.h ../src/legacy.h
DEFINES += LAUNCHER_NO_KEYCHAIN
