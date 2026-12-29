QT += core gui network concurrent testlib
unix: LIBS += -lz
include(openssl.pri)
CONFIG += console testcase c++17
CONFIG -= app_bundle
TARGET = tst_accountscontroller
INCLUDEPATH += ../src
# 启动与组件合成（componentjars/lwjglcomponents）共用模块，含 libarchive。
include(../src/components.pri)
SOURCES += tst_accountscontroller.cpp ../src/accountscontroller.cpp ../src/accounts.cpp \
           ../src/auth.cpp ../src/credentials.cpp ../src/appcontroller.cpp \
           ../src/windowpolicy.cpp ../src/launch.cpp ../src/gameruntime.cpp \
           ../src/versionmeta.cpp ../src/zip.cpp ../src/legacy.cpp ../src/diagnostics.cpp
HEADERS += ../src/accountscontroller.h ../src/accounts.h ../src/auth.h ../src/credentials.h \
           ../src/appcontroller.h ../src/windowpolicy.h ../src/launch.h ../src/launchidentity.h
DEFINES += LAUNCHER_NO_KEYCHAIN
