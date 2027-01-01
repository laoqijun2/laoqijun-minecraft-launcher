QT += core gui concurrent network testlib
unix: LIBS += -lz
win32-msvc: LIBS += zlib.lib
win32-g++: LIBS += -lz
CONFIG += console testcase c++17
CONFIG -= app_bundle
TARGET = tst_mirror_auth
INCLUDEPATH += ../src
# 语言资源与翻译注册由 src/i18n.pri 统一提供（应用、CLI 与独立 QtTest 共用）。
include(../src/i18n.pri)
# 启动与组件合成（componentjars/lwjglcomponents）共用模块，含 libarchive。
include(../src/components.pri)
DEFINES += LAUNCHER_NO_KEYCHAIN
include(openssl.pri)
SOURCES += tst_mirror_auth.cpp ../src/accountscontroller.cpp ../src/accounts.cpp \
           ../src/auth.cpp ../src/credentials.cpp ../src/appcontroller.cpp \
           ../src/windowpolicy.cpp ../src/launch.cpp ../src/gameruntime.cpp \
           ../src/versionmeta.cpp ../src/zip.cpp ../src/legacy.cpp ../src/diagnostics.cpp \
           ../src/instancescontroller.cpp ../src/instances.cpp ../src/readiness.cpp \
           ../src/catalog.cpp ../src/download.cpp ../src/java.cpp ../src/install.cpp \
           ../src/optifinemeta.cpp ../src/optifineinstall.cpp ../src/optifinecompat.cpp \
           ../src/loader.cpp ../src/neoforgemeta.cpp ../src/neoforgeinstall.cpp \
           ../src/liteloadermeta.cpp ../src/legacyfabricmeta.cpp ../src/quiltmeta.cpp \
           ../src/forgemeta.cpp ../src/forgeinstall.cpp ../src/downloadsupport.cpp \
           ../src/downloadcontroller.cpp ../src/versiontypes.cpp ../src/versionlistmodel.cpp \
           ../src/installgroups.cpp ../src/onboarding.cpp ../src/theme.cpp
HEADERS += ../src/accountscontroller.h ../src/accounts.h ../src/auth.h ../src/credentials.h \
           ../src/appcontroller.h ../src/windowpolicy.h ../src/launch.h \
           ../src/launchidentity.h ../src/gameruntime.h ../src/versionmeta.h ../src/zip.h \
           ../src/legacy.h ../src/diagnostics.h ../src/instancescontroller.h ../src/instances.h \
           ../src/readiness.h ../src/catalog.h ../src/download.h ../src/java.h \
           ../src/install.h ../src/optifinemeta.h ../src/optifineinstall.h \
           ../src/optifinecompat.h ../src/optifineprocess.h ../src/loader.h \
           ../src/neoforgemeta.h ../src/neoforgeinstall.h ../src/liteloadermeta.h \
           ../src/legacyfabricmeta.h ../src/quiltmeta.h ../src/forgemeta.h \
           ../src/forgeinstall.h ../src/downloadsupport.h ../src/downloadcontroller.h \
           ../src/versiontypes.h ../src/versionlistmodel.h ../src/installgroups.h \
           ../src/onboarding.h ../src/theme.h
