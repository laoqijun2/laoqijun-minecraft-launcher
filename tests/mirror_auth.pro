QT += widgets concurrent svg testlib
unix: LIBS += -lz
win32-msvc: LIBS += zlib.lib
win32-g++: LIBS += -lz
CONFIG += console testcase c++17
CONFIG -= app_bundle
TARGET = tst_mirror_auth
INCLUDEPATH += ../src
SOURCES += tst_mirror_auth.cpp ../src/home.cpp ../src/accounts.cpp ../src/readiness.cpp \
           ../src/launch.cpp ../src/versionmeta.cpp ../src/zip.cpp ../src/catalog.cpp \
           ../src/catalogdialog.cpp ../src/windowpolicy.cpp ../src/instances.cpp \
           ../src/download.cpp ../src/java.cpp ../src/gameruntime.cpp \
           ../src/install.cpp ../src/optifinemeta.cpp ../src/moddeps.cpp ../src/moddialog.cpp ../src/import.cpp ../src/loader.cpp ../src/neoforgemeta.cpp ../src/neoforgeinstall.cpp ../src/liteloadermeta.cpp ../src/legacyfabricmeta.cpp ../src/quiltmeta.cpp \
           ../src/forgemeta.cpp ../src/forgeinstall.cpp ../src/legacy.cpp ../src/auth.cpp ../src/optifineinstall.cpp ../src/optifinecompat.cpp
HEADERS += ../src/home.h ../src/accounts.h ../src/readiness.h ../src/launch.h \
           ../src/versionmeta.h ../src/zip.h ../src/catalog.h ../src/catalogdialog.h \
           ../src/windowpolicy.h ../src/instances.h ../src/download.h \
           ../src/java.h ../src/gameruntime.h ../src/install.h ../src/optifinemeta.h ../src/moddeps.h ../src/moddialog.h ../src/import.h \
           ../src/loader.h ../src/legacy.h ../src/auth.h ../src/optifineinstall.h ../src/optifinecompat.h ../src/optifineprocess.h
RESOURCES += ../assets/art.qrc
SOURCES += ../src/downloadsupport.cpp
SOURCES += ../src/credentials.cpp
include(openssl.pri)
QT += network
SOURCES += ../src/theme.cpp
DEFINES += LAUNCHER_NO_KEYCHAIN
SOURCES += ../src/diagnostics.cpp
HEADERS += ../src/diagnostics.h
