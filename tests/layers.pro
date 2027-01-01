QT = core concurrent testlib
CONFIG += console testcase c++17
CONFIG -= app_bundle
TARGET = tst_layers
unix: LIBS += -lz
win32-msvc: LIBS += zlib.lib
win32-g++: LIBS += -lz
INCLUDEPATH += ../src
# 语言资源与翻译注册由 src/i18n.pri 统一提供（应用、CLI 与独立 QtTest 共用）。
include(../src/i18n.pri)
# 启动与组件合成（componentjars/lwjglcomponents）共用模块，含 libarchive。
include(../src/components.pri)
SOURCES += tst_layers.cpp ../src/versionmeta.cpp ../src/gameruntime.cpp \
           ../src/readiness.cpp ../src/launch.cpp ../src/zip.cpp \
           ../src/legacy.cpp
HEADERS += ../src/versionmeta.h ../src/gameruntime.h ../src/readiness.h \
           ../src/launch.h ../src/zip.h ../src/legacy.h
