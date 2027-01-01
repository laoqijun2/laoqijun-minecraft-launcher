QT = core concurrent testlib
CONFIG += console testcase c++17
CONFIG -= app_bundle
TARGET = tst_optifine
unix: LIBS += -lz
win32-msvc: LIBS += zlib.lib
win32-g++: LIBS += -lz
INCLUDEPATH += ../src
# 语言资源与翻译注册由 src/i18n.pri 统一提供（应用、CLI 与独立 QtTest 共用）。
include(../src/i18n.pri)
DEFINES += FIXTURES=\\\"$$PWD/fixtures\\\"
SOURCES += tst_optifine.cpp ../src/optifinemeta.cpp ../src/optifineinstall.cpp ../src/optifinecompat.cpp \
           ../src/download.cpp ../src/java.cpp ../src/versionmeta.cpp ../src/zip.cpp ../src/legacy.cpp
HEADERS += ../src/optifinemeta.h ../src/optifineinstall.h ../src/optifinecompat.h ../src/optifineprocess.h ../src/download.h \
           ../src/java.h ../src/versionmeta.h ../src/zip.h ../src/legacy.h
SOURCES += ../src/downloadsupport.cpp
QT += network
