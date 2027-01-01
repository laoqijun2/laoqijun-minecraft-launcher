QT += core concurrent network testlib
CONFIG += console testcase c++17
CONFIG -= app_bundle
TARGET = tst_importzip
unix: LIBS += -lz
win32-msvc: LIBS += zlib.lib
win32-g++: LIBS += -lz
INCLUDEPATH += ../src
# 语言资源与翻译注册由 src/i18n.pri 统一提供（应用、CLI 与独立 QtTest 共用）。
include(../src/i18n.pri)
# 启动与组件合成（componentjars/lwjglcomponents）共用模块，含 libarchive。
include(../src/components.pri)
SOURCES += tst_importzip.cpp ../src/import.cpp ../src/instances.cpp ../src/versionmeta.cpp \
    ../src/zip.cpp ../src/legacy.cpp ../src/loader.cpp ../src/neoforgemeta.cpp ../src/neoforgeinstall.cpp ../src/legacyfabricmeta.cpp ../src/quiltmeta.cpp ../src/forgemeta.cpp ../src/forgeinstall.cpp ../src/liteloadermeta.cpp ../src/launch.cpp ../src/install.cpp ../src/optifinemeta.cpp ../src/download.cpp ../src/java.cpp \
    ../src/catalog.cpp ../src/catalogfetch.cpp ../src/downloadfetch.cpp ../src/gameruntime.cpp ../src/optifineinstall.cpp ../src/optifinecompat.cpp
HEADERS += ../src/gameruntime.h ../src/import.h ../src/instances.h ../src/versionmeta.h ../src/zip.h ../src/legacy.h ../src/loader.h ../src/forgemeta.h ../src/forgeinstall.h ../src/neoforgemeta.h ../src/neoforgeinstall.h \
    ../src/launch.h ../src/install.h ../src/optifinemeta.h ../src/download.h ../src/java.h ../src/catalog.h ../src/optifineinstall.h ../src/optifinecompat.h ../src/optifineprocess.h
SOURCES += ../src/downloadsupport.cpp
SOURCES += ../src/downloadsupportnet.cpp
SOURCES += ../src/theme.cpp
