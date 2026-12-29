QT = core testlib
CONFIG += console testcase c++17
CONFIG -= app_bundle
TARGET = tst_launch
unix: LIBS += -lz
win32-msvc: LIBS += zlib.lib
win32-g++: LIBS += -lz
INCLUDEPATH += ../src
# 启动与组件合成（componentjars/lwjglcomponents）共用模块，含 libarchive。
include(../src/components.pri)
SOURCES += tst_launch.cpp ../src/launch.cpp ../src/gameruntime.cpp ../src/zip.cpp \
           ../src/versionmeta.cpp ../src/legacy.cpp
HEADERS += ../src/launch.h ../src/gameruntime.h ../src/zip.h \
           ../src/versionmeta.h ../src/legacy.h
