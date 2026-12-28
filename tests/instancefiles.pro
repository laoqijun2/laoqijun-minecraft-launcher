QT += core gui qml quick quickcontrols2 testlib
unix: LIBS += -lz
CONFIG += console testcase c++17
CONFIG -= app_bundle
TARGET = tst_instancefiles
INCLUDEPATH += ../src
SOURCES += tst_instancefiles.cpp ../src/instancefiles.cpp ../src/instances.cpp \
           ../src/versionmeta.cpp ../src/zip.cpp ../src/legacy.cpp
HEADERS += ../src/instancefiles.h ../src/instances.h ../src/versionmeta.h ../src/zip.h ../src/legacy.h
DEFINES += LAUNCHER_NO_KEYCHAIN
