QT += core gui qml quick quickcontrols2 testlib
CONFIG += console testcase c++17
CONFIG -= app_bundle
TARGET = tst_packui
INCLUDEPATH += ../src
SOURCES += tst_packui.cpp
DISTFILES += packui_harness.qml
DEFINES += LAUNCHER_NO_KEYCHAIN
