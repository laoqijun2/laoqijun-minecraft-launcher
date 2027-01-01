QT = core concurrent testlib
CONFIG += console testcase c++17
CONFIG -= app_bundle
TARGET = tst_optifinecombo
unix: LIBS += -lz
win32-msvc: LIBS += zlib.lib
win32-g++: LIBS += -lz
INCLUDEPATH += ../src
# 语言资源与翻译注册由 src/i18n.pri 统一提供（应用、CLI 与独立 QtTest 共用）。
include(../src/i18n.pri)
DEFINES += FIXTURES=\\\"$$PWD/fixtures\\\"
SOURCES += tst_optifinecombo.cpp ../src/install.cpp ../src/java.cpp ../src/gameruntime.cpp \
           ../src/download.cpp ../src/catalog.cpp ../src/versionmeta.cpp ../src/readiness.cpp \
           ../src/loader.cpp ../src/liteloadermeta.cpp ../src/legacyfabricmeta.cpp ../src/neoforgemeta.cpp ../src/neoforgeinstall.cpp ../src/quiltmeta.cpp ../src/forgemeta.cpp ../src/forgeinstall.cpp \
           ../src/legacy.cpp ../src/optifinemeta.cpp ../src/optifineinstall.cpp \
           ../src/optifinecompat.cpp ../src/zip.cpp
HEADERS += ../src/install.h ../src/java.h ../src/gameruntime.h ../src/download.h \
           ../src/catalog.h ../src/versionmeta.h ../src/readiness.h ../src/loader.h \
           ../src/forgemeta.h ../src/forgeinstall.h ../src/legacy.h \
           ../src/optifinemeta.h ../src/optifineinstall.h ../src/optifinecompat.h \
           ../src/optifineprocess.h
SOURCES += ../src/downloadsupport.cpp
QT += network
