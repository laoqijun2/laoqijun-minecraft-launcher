QT = core testlib
CONFIG += console testcase c++17
CONFIG -= app_bundle
DEFINES += LAUNCHER_NO_KEYCHAIN
TARGET = tst_credentials
include(openssl.pri)
INCLUDEPATH += ../src
# 语言资源与翻译注册由 src/i18n.pri 统一提供（应用、CLI 与独立 QtTest 共用）。
include(../src/i18n.pri)
SOURCES += tst_credentials.cpp ../src/credentials.cpp
HEADERS += ../src/credentials.h
