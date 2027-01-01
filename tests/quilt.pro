QT = core concurrent testlib
CONFIG += console testcase c++17
CONFIG -= app_bundle
TARGET = tst_quilt
unix: LIBS += -lz
win32-msvc: LIBS += zlib.lib
win32-g++: LIBS += -lz
INCLUDEPATH += ../src
# 语言资源与翻译注册由 src/i18n.pri 统一提供（应用、CLI 与独立 QtTest 共用）。
include(../src/i18n.pri)
# 启动与组件合成（componentjars/lwjglcomponents）共用模块，含 libarchive。
include(../src/components.pri)
SOURCES += tst_quilt.cpp ../src/quiltmeta.cpp ../src/legacyfabricmeta.cpp ../src/forgemeta.cpp ../src/forgeinstall.cpp ../src/neoforgemeta.cpp ../src/neoforgeinstall.cpp ../src/legacy.cpp ../src/loader.cpp ../src/catalog.cpp \
           ../src/install.cpp ../src/optifinemeta.cpp ../src/java.cpp ../src/gameruntime.cpp \
           ../src/download.cpp ../src/versionmeta.cpp ../src/readiness.cpp \
           ../src/launch.cpp ../src/zip.cpp ../src/instances.cpp ../src/liteloadermeta.cpp ../src/optifineinstall.cpp ../src/optifinecompat.cpp
HEADERS += ../src/quiltmeta.cpp ../src/loader.h ../src/legacy.h ../src/catalog.h \
           ../src/install.h ../src/optifinemeta.h \
           ../src/java.h ../src/gameruntime.h ../src/download.h ../src/versionmeta.h \
           ../src/readiness.h ../src/launch.h ../src/zip.h ../src/instances.h \
           ../src/legacy.h ../src/optifineinstall.h ../src/optifinecompat.h ../src/optifineprocess.h
SOURCES += ../src/downloadsupport.cpp
QT += network
