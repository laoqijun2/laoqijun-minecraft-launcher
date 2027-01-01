QT = core gui concurrent network testlib
CONFIG += console testcase c++17
CONFIG -= app_bundle
TARGET = tst_authloopback
INCLUDEPATH += ../src
# 语言资源与翻译注册由 src/i18n.pri 统一提供（应用、CLI 与独立 QtTest 共用）。
include(../src/i18n.pri)
# 启动与组件合成（componentjars/lwjglcomponents）共用模块，含 libarchive。
include(../src/components.pri)
SOURCES += tst_authloopback.cpp ../src/authfetch.cpp ../src/downloadsupport.cpp \
           ../src/downloadsupportnet.cpp ../src/auth.cpp ../src/launch.cpp \
           ../src/gameruntime.cpp ../src/versionmeta.cpp ../src/zip.cpp ../src/legacy.cpp
LIBS += -lz
HEADERS += ../src/auth.h ../src/downloadsupport.h ../src/launch.h ../src/gameruntime.h \
           ../src/versionmeta.h ../src/zip.h ../src/legacy.h
SOURCES += ../src/diagnostics.cpp
HEADERS += ../src/diagnostics.h
