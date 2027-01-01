QT += core gui qml quick quickcontrols2 concurrent network testlib
unix: LIBS += -lz
include(openssl.pri)
CONFIG += console testcase c++17
CONFIG -= app_bundle
TARGET = tst_instancesqml
INCLUDEPATH += ../src
# 语言资源与翻译注册由 src/i18n.pri 统一提供（应用、CLI 与独立 QtTest 共用）。
include(../src/i18n.pri)
# 启动与组件合成（componentjars/lwjglcomponents）共用模块，含 libarchive。
include(../src/components.pri)
SOURCES += tst_instancesqml.cpp ../src/instancescontroller.cpp ../src/importcontroller.cpp \
    ../src/import.cpp ../src/instances.cpp ../src/launch.cpp ../src/readiness.cpp \
    ../src/versionmeta.cpp ../src/zip.cpp ../src/legacy.cpp ../src/loader.cpp \
    ../src/neoforgemeta.cpp ../src/neoforgeinstall.cpp ../src/legacyfabricmeta.cpp ../src/quiltmeta.cpp \
    ../src/forgemeta.cpp ../src/forgeinstall.cpp ../src/liteloadermeta.cpp \
    ../src/install.cpp ../src/optifinemeta.cpp ../src/download.cpp ../src/java.cpp ../src/catalog.cpp \
    ../src/gameruntime.cpp ../src/optifineinstall.cpp ../src/optifinecompat.cpp \
    ../src/downloadsupport.cpp ../src/downloadsupportnet.cpp ../src/windowpolicy.cpp \
    ../src/onboarding.cpp ../src/theme.cpp ../src/diagnostics.cpp
HEADERS += ../src/instancescontroller.h ../src/importcontroller.h ../src/import.h ../src/instances.h \
    ../src/launch.h ../src/readiness.h ../src/versionmeta.h ../src/zip.h ../src/loader.h \
    ../src/forgemeta.h ../src/forgeinstall.h ../src/neoforgemeta.h ../src/neoforgeinstall.h \
    ../src/install.h ../src/optifinemeta.h ../src/download.h ../src/java.h ../src/catalog.h \
    ../src/optifineinstall.h ../src/optifinecompat.h ../src/optifineprocess.h \
    ../src/windowpolicy.h ../src/onboarding.h ../src/diagnostics.h
RESOURCES += ../qml/qml.qrc
DISTFILES += instancesqml_harness.qml
DEFINES += LAUNCHER_NO_KEYCHAIN
