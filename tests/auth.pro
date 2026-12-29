QT = core testlib
CONFIG += console testcase c++17
CONFIG -= app_bundle
TARGET = tst_auth
LIBS += -lz
INCLUDEPATH += ../src
# 启动与组件合成（componentjars/lwjglcomponents）共用模块，含 libarchive。
include(../src/components.pri)
SOURCES += tst_auth.cpp ../src/auth.cpp ../src/launch.cpp \
           ../src/gameruntime.cpp ../src/versionmeta.cpp ../src/zip.cpp \
           ../src/legacy.cpp
HEADERS += ../src/auth.h ../src/launch.h ../src/gameruntime.h ../src/versionmeta.h \
           ../src/zip.h ../src/legacy.h
SOURCES += ../src/diagnostics.cpp
HEADERS += ../src/diagnostics.h
