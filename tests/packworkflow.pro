QT = core concurrent testlib network
CONFIG += console testcase c++17
CONFIG -= app_bundle
TARGET = tst_packworkflow
unix: LIBS += -lz
win32-msvc: LIBS += zlib.lib
win32-g++|win32-clang-g++: LIBS += -lz
INCLUDEPATH += ../src
include(../src/packs.pri)
SOURCES += tst_packworkflow.cpp ../src/instances.cpp ../src/readiness.cpp \
           ../src/catalog.cpp ../src/versionmeta.cpp ../src/zip.cpp ../src/download.cpp \
           ../src/java.cpp ../src/gameruntime.cpp ../src/install.cpp ../src/legacy.cpp \
           ../src/loader.cpp ../src/legacyfabricmeta.cpp ../src/quiltmeta.cpp ../src/liteloadermeta.cpp \
           ../src/forgemeta.cpp ../src/forgeinstall.cpp ../src/neoforgemeta.cpp ../src/neoforgeinstall.cpp \
           ../src/optifinemeta.cpp ../src/optifineinstall.cpp ../src/optifinecompat.cpp \
           ../src/downloadsupport.cpp ../src/downloadsupportnet.cpp
