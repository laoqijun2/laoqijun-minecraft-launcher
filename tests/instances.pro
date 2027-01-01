QT = core testlib
CONFIG += console testcase c++17
CONFIG -= app_bundle
TARGET = tst_instances
unix: LIBS += -lz -larchive
win32-msvc: LIBS += zlib.lib archive.lib
win32-g++: LIBS += -lz -larchive
INCLUDEPATH += ../src
# 语言资源与翻译注册由 src/i18n.pri 统一提供（应用、CLI 与独立 QtTest 共用）。
include(../src/i18n.pri)
SOURCES += tst_instances.cpp ../src/instances.cpp ../src/launch.cpp \
           ../src/gameruntime.cpp ../src/versionmeta.cpp ../src/zip.cpp \
           ../src/legacy.cpp ../src/componentjars.cpp ../src/lwjglcomponents.cpp
HEADERS += ../src/instances.h ../src/componentstate.h ../src/launch.h \
           ../src/gameruntime.h ../src/versionmeta.h ../src/zip.h ../src/legacy.h \
           ../src/componentjars.h ../src/lwjglcomponents.h
