QT = core concurrent testlib
CONFIG += console testcase c++17
CONFIG -= app_bundle
TARGET = tst_diagnostics
INCLUDEPATH += ../src
# 语言资源与翻译注册由 src/i18n.pri 统一提供（应用、CLI 与独立 QtTest 共用）。
include(../src/i18n.pri)
# 启动与组件合成（componentjars/lwjglcomponents）共用模块，含 libarchive。
include(../src/components.pri)
SOURCES += tst_diagnostics.cpp ../src/diagnostics.cpp ../src/launch.cpp \
           ../src/gameruntime.cpp ../src/versionmeta.cpp ../src/zip.cpp ../src/legacy.cpp \
           ../src/download.cpp ../src/downloadsupport.cpp
LIBS += -lz
HEADERS += ../src/diagnostics.h ../src/launch.h ../src/gameruntime.h \
           ../src/versionmeta.h ../src/zip.h ../src/legacy.h ../src/download.h ../src/downloadsupport.h
