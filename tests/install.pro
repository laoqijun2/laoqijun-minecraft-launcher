QT = core concurrent testlib
CONFIG += console testcase c++17
CONFIG -= app_bundle
TARGET = tst_install
unix: LIBS += -lz
win32-msvc: LIBS += zlib.lib
win32-g++: LIBS += -lz
INCLUDEPATH += ../src
# 语言资源与翻译注册由 src/i18n.pri 统一提供（应用、CLI 与独立 QtTest 共用）。
include(../src/i18n.pri)
SOURCES += tst_install.cpp ../src/install.cpp ../src/optifinemeta.cpp ../src/java.cpp ../src/gameruntime.cpp \
           ../src/download.cpp ../src/catalog.cpp ../src/versionmeta.cpp \
           ../src/readiness.cpp ../src/loader.cpp ../src/neoforgemeta.cpp ../src/neoforgeinstall.cpp ../src/zip.cpp ../src/legacyfabricmeta.cpp \
           ../src/quiltmeta.cpp ../src/forgemeta.cpp ../src/forgeinstall.cpp \
           ../src/legacy.cpp ../src/instances.cpp ../src/liteloadermeta.cpp ../src/optifineinstall.cpp ../src/optifinecompat.cpp
HEADERS += ../src/install.h ../src/optifinemeta.h ../src/java.h ../src/gameruntime.h ../src/download.h \
           ../src/catalog.h ../src/versionmeta.h ../src/readiness.h ../src/loader.h \
           ../src/forgemeta.h ../src/forgeinstall.h ../src/neoforgemeta.h ../src/neoforgeinstall.h ../src/legacy.h ../src/instances.h ../src/optifineinstall.h ../src/optifinecompat.h ../src/optifineprocess.h
SOURCES += ../src/downloadsupport.cpp
QT += network
