QT += core gui qml quick quickcontrols2 concurrent network testlib
unix: LIBS += -lz
include(openssl.pri)
CONFIG += console testcase c++17
CONFIG -= app_bundle
TARGET = tst_qmlshell
INCLUDEPATH += ../src
SOURCES += tst_qmlshell.cpp \
           ../src/appcontroller.cpp ../src/windowpolicy.cpp \
           ../src/onboarding.cpp ../src/java.cpp \
           ../src/downloadcontroller.cpp ../src/versiontypes.cpp ../src/versionlistmodel.cpp ../src/installgroups.cpp \
           ../src/install.cpp ../src/optifinemeta.cpp ../src/gameruntime.cpp \
           ../src/download.cpp ../src/catalog.cpp ../src/versionmeta.cpp \
           ../src/readiness.cpp ../src/loader.cpp ../src/neoforgemeta.cpp ../src/neoforgeinstall.cpp ../src/zip.cpp \
           ../src/legacyfabricmeta.cpp ../src/quiltmeta.cpp ../src/forgemeta.cpp ../src/forgeinstall.cpp \
           ../src/legacy.cpp ../src/instances.cpp ../src/liteloadermeta.cpp ../src/optifineinstall.cpp ../src/optifinecompat.cpp \
           ../src/downloadsupport.cpp
HEADERS += ../src/appcontroller.h ../src/windowpolicy.h ../src/onboarding.h ../src/java.h \
           ../src/downloadcontroller.h ../src/versiontypes.h ../src/versionlistmodel.h ../src/installgroups.h \
           ../src/download.h ../src/catalog.h ../src/install.h ../src/loader.h ../src/optifinemeta.h ../src/optifineinstall.h ../src/optifinecompat.h \
           ../src/forgemeta.h ../src/forgeinstall.h ../src/neoforgemeta.h ../src/neoforgeinstall.h ../src/legacy.h ../src/instances.h \
           ../src/gameruntime.h ../src/versionmeta.h ../src/readiness.h ../src/zip.h
RESOURCES += ../qml/qml.qrc
SOURCES += ../src/gamedirectorycontroller.cpp
HEADERS += ../src/gamedirectorycontroller.h
DEFINES += LAUNCHER_NO_KEYCHAIN
