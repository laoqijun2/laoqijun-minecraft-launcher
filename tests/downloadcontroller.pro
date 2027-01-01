QT = core concurrent testlib network
CONFIG += console testcase c++17
CONFIG -= app_bundle
TARGET = tst_downloadcontroller
unix: LIBS += -lz
win32-msvc: LIBS += zlib.lib
win32-g++|win32-clang-g++: LIBS += -lz
INCLUDEPATH += ../src
# 语言资源与翻译注册由 src/i18n.pri 统一提供（应用、CLI 与独立 QtTest 共用）。
include(../src/i18n.pri)
SOURCES += tst_downloadcontroller.cpp \
           ../src/downloadcontroller.cpp ../src/versiontypes.cpp ../src/versionlistmodel.cpp ../src/installgroups.cpp \
           ../src/install.cpp ../src/optifinemeta.cpp ../src/java.cpp ../src/gameruntime.cpp \
           ../src/download.cpp ../src/catalog.cpp ../src/versionmeta.cpp \
           ../src/readiness.cpp ../src/loader.cpp ../src/neoforgemeta.cpp ../src/neoforgeinstall.cpp ../src/zip.cpp ../src/legacyfabricmeta.cpp \
           ../src/quiltmeta.cpp ../src/forgemeta.cpp ../src/forgeinstall.cpp \
           ../src/legacy.cpp ../src/instances.cpp ../src/liteloadermeta.cpp ../src/optifineinstall.cpp ../src/optifinecompat.cpp \
           ../src/downloadsupport.cpp
HEADERS += ../src/downloadcontroller.h ../src/versiontypes.h ../src/versionlistmodel.h ../src/installgroups.h \
           ../src/download.h ../src/catalog.h ../src/install.h ../src/loader.h ../src/optifinemeta.h ../src/optifineinstall.h ../src/optifinecompat.h ../src/optifineprocess.h \
           ../src/forgemeta.h ../src/forgeinstall.h ../src/neoforgemeta.h ../src/neoforgeinstall.h ../src/legacy.h ../src/instances.h ../src/java.h ../src/gameruntime.h ../src/versionmeta.h ../src/readiness.h ../src/zip.h
