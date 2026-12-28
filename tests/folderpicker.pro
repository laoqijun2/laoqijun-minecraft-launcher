QT += core gui qml quick quickcontrols2 testlib
CONFIG += console testcase c++17
CONFIG -= app_bundle
TARGET = tst_folderpicker
INCLUDEPATH += ../src
SOURCES += tst_folderpicker.cpp ../src/theme.cpp
HEADERS += ../src/theme.h
RESOURCES += ../qml/qml.qrc
