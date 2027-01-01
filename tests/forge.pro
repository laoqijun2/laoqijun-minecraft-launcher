QT = core concurrent testlib
CONFIG += console testcase c++17
CONFIG -= app_bundle
TARGET = tst_forge
unix: LIBS += -lz
win32-msvc: LIBS += zlib.lib
win32-g++: LIBS += -lz
INCLUDEPATH += ../src
# 语言资源与翻译注册由 src/i18n.pri 统一提供（应用、CLI 与独立 QtTest 共用）。
include(../src/i18n.pri)
DEFINES += FIXTURES=\\\"$$PWD/fixtures\\\"
SOURCES += tst_forge.cpp ../src/forgemeta.cpp ../src/forgeinstall.cpp ../src/neoforgemeta.cpp ../src/neoforgeinstall.cpp ../src/zip.cpp ../src/legacy.cpp \
           ../src/download.cpp ../src/java.cpp ../src/versionmeta.cpp ../src/loader.cpp ../src/legacyfabricmeta.cpp \
           ../src/quiltmeta.cpp ../src/liteloadermeta.cpp ../src/install.cpp ../src/optifinemeta.cpp \
           ../src/catalog.cpp ../src/gameruntime.cpp ../src/optifineinstall.cpp ../src/optifinecompat.cpp
HEADERS += ../src/forgemeta.h ../src/forgeinstall.h ../src/neoforgemeta.h ../src/neoforgeinstall.h ../src/download.h ../src/java.h \
           ../src/versionmeta.h ../src/loader.h ../src/legacy.h ../src/optifinemeta.h ../src/optifineinstall.h ../src/optifinecompat.h ../src/optifineprocess.h
SOURCES += ../src/downloadsupport.cpp
QT += network
