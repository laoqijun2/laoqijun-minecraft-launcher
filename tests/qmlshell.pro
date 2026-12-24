QT += core gui qml quick quickcontrols2 concurrent network testlib
unix: LIBS += -lz
include(openssl.pri)
CONFIG += console testcase c++17
CONFIG -= app_bundle
TARGET = tst_qmlshell
INCLUDEPATH += ../src
SOURCES += tst_qmlshell.cpp ../src/homecontroller.cpp ../src/onboarding.cpp \
           ../src/java.cpp ../src/download.cpp ../src/downloadsupport.cpp \
           ../src/accounts.cpp ../src/instances.cpp ../src/credentials.cpp ../src/theme.cpp \
           ../src/launch.cpp ../src/gameruntime.cpp ../src/versionmeta.cpp ../src/zip.cpp \
           ../src/legacy.cpp
HEADERS += ../src/homecontroller.h ../src/onboarding.h ../src/accounts.h ../src/instances.h \
           ../src/launch.h ../src/credentials.h
RESOURCES += ../qml/qml.qrc
DEFINES += LAUNCHER_NO_KEYCHAIN
