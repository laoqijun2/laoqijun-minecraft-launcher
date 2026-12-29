QT = core concurrent network
CONFIG += console c++17
CONFIG -= app_bundle
TARGET = launcher-cli
unix: LIBS += -lz
win32-msvc: LIBS += zlib.lib
win32-g++|win32-clang-g++: LIBS += -lz
INCLUDEPATH += ../src
# 启动与组件合成（componentjars/lwjglcomponents）共用模块，含 libarchive。
include(../src/components.pri)
SOURCES += launcher-cli.cpp ../src/catalog.cpp ../src/catalogfetch.cpp ../src/compat.cpp \
           ../src/download.cpp ../src/downloadfetch.cpp ../src/java.cpp \
           ../src/install.cpp ../src/gameruntime.cpp ../src/versionmeta.cpp \
           ../src/readiness.cpp ../src/launch.cpp ../src/zip.cpp ../src/legacy.cpp \
           ../src/loader.cpp ../src/neoforgemeta.cpp ../src/neoforgeinstall.cpp ../src/legacyfabricmeta.cpp ../src/quiltmeta.cpp ../src/forgemeta.cpp \
           ../src/forgeinstall.cpp ../src/liteloadermeta.cpp \
            ../src/optifinemeta.cpp ../src/optifineinstall.cpp ../src/optifinecompat.cpp ../src/moddeps.cpp
SOURCES += ../src/downloadsupport.cpp
HEADERS += ../src/catalog.h ../src/download.h ../src/java.h ../src/install.h \
           ../src/gameruntime.h ../src/versionmeta.h ../src/readiness.h \
           ../src/launch.h ../src/zip.h ../src/legacy.h ../src/loader.h \
           ../src/forgemeta.h ../src/forgeinstall.h ../src/neoforgemeta.h ../src/neoforgeinstall.h \
           ../src/optifinemeta.h ../src/optifineinstall.h ../src/optifinecompat.h ../src/optifineprocess.h ../src/moddeps.h ../src/compat.h
SOURCES += ../src/downloadsupportnet.cpp
