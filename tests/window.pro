QT = core testlib
CONFIG += console testcase c++17
CONFIG -= app_bundle
TARGET = tst_window
INCLUDEPATH += ../src
SOURCES += tst_window.cpp ../src/windowpolicy.cpp
HEADERS += ../src/windowpolicy.h
