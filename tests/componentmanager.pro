QT = core concurrent testlib network gui
CONFIG += console testcase c++17
CONFIG -= app_bundle
TARGET = tst_componentmanager
unix: LIBS += -larchive -lz
win32-msvc: LIBS += archive.lib zlib.lib
win32-g++|win32-clang-g++: LIBS += -larchive -lz
INCLUDEPATH += ../src
# 语言资源与翻译注册由 src/i18n.pri 统一提供（应用、CLI 与独立 QtTest 共用）。
include(../src/i18n.pri)
SOURCES += tst_componentmanager.cpp \
           ../src/componentmanager.cpp ../src/componentmanagerinstall.cpp \
           ../src/componentjars.cpp ../src/lwjglcomponents.cpp \
           ../src/instances.cpp ../src/versionmeta.cpp ../src/zip.cpp ../src/legacy.cpp \
           ../src/gameruntime.cpp \
           ../src/downloadcontroller.cpp ../src/versiontypes.cpp ../src/versionlistmodel.cpp ../src/installgroups.cpp \
           ../src/install.cpp ../src/optifinemeta.cpp ../src/java.cpp \
           ../src/download.cpp ../src/catalog.cpp \
           ../src/readiness.cpp ../src/loader.cpp ../src/neoforgemeta.cpp ../src/neoforgeinstall.cpp \
           ../src/legacyfabricmeta.cpp ../src/quiltmeta.cpp ../src/forgemeta.cpp ../src/forgeinstall.cpp \
           ../src/liteloadermeta.cpp ../src/optifineinstall.cpp ../src/optifinecompat.cpp \
           ../src/downloadsupport.cpp
HEADERS += ../src/componentmanager.h ../src/componentmanager_p.h ../src/componentjars.h \
           ../src/componentstate.h ../src/lwjglcomponents.h ../src/instances.h \
           ../src/downloadcontroller.h ../src/versiontypes.h ../src/versionlistmodel.h ../src/installgroups.h \
           ../src/download.h ../src/catalog.h ../src/install.h ../src/loader.h ../src/optifinemeta.h \
           ../src/optifineinstall.h ../src/optifinecompat.h ../src/optifineprocess.h \
           ../src/forgemeta.h ../src/forgeinstall.h ../src/neoforgemeta.h ../src/neoforgeinstall.h \
           ../src/legacy.h ../src/java.h ../src/gameruntime.h ../src/versionmeta.h ../src/readiness.h \
           ../src/zip.h
