QT += core concurrent network testlib
unix: LIBS += -lz
include(openssl.pri)
CONFIG += console testcase c++17
CONFIG -= app_bundle
TARGET = tst_importcontroller
INCLUDEPATH += ../src
# 启动与组件合成（componentjars/lwjglcomponents）共用模块，含 libarchive。
include(../src/components.pri)
SOURCES += tst_importcontroller.cpp ../src/importcontroller.cpp ../src/import.cpp \
    ../src/instances.cpp ../src/versionmeta.cpp ../src/zip.cpp ../src/legacy.cpp ../src/loader.cpp \
    ../src/neoforgemeta.cpp ../src/neoforgeinstall.cpp ../src/legacyfabricmeta.cpp ../src/quiltmeta.cpp \
    ../src/forgemeta.cpp ../src/forgeinstall.cpp ../src/liteloadermeta.cpp ../src/launch.cpp \
    ../src/install.cpp ../src/optifinemeta.cpp ../src/download.cpp ../src/java.cpp ../src/catalog.cpp \
    ../src/gameruntime.cpp ../src/optifineinstall.cpp ../src/optifinecompat.cpp \
    ../src/downloadsupport.cpp ../src/downloadsupportnet.cpp ../src/theme.cpp ../src/onboarding.cpp
HEADERS += ../src/importcontroller.h ../src/import.h ../src/instances.h ../src/versionmeta.h ../src/zip.h \
    ../src/loader.h ../src/forgemeta.h ../src/forgeinstall.h ../src/neoforgemeta.h ../src/neoforgeinstall.h \
    ../src/launch.h ../src/install.h ../src/optifinemeta.h ../src/download.h ../src/java.h ../src/catalog.h \
    ../src/optifineinstall.h ../src/optifinecompat.h ../src/optifineprocess.h ../src/onboarding.h
DEFINES += LAUNCHER_NO_KEYCHAIN
