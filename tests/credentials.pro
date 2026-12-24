QT = core testlib
CONFIG += console testcase c++17
CONFIG -= app_bundle
DEFINES += LAUNCHER_NO_KEYCHAIN
TARGET = tst_credentials
include(openssl.pri)
INCLUDEPATH += ../src
SOURCES += tst_credentials.cpp ../src/credentials.cpp
HEADERS += ../src/credentials.h
