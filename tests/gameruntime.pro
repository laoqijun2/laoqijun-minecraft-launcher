QT = core testlib
CONFIG += console testcase c++17
CONFIG -= app_bundle
TARGET = tst_gameruntime
INCLUDEPATH += ../src
SOURCES += tst_gameruntime.cpp ../src/gameruntime.cpp ../src/versionmeta.cpp ../src/legacy.cpp
HEADERS += ../src/gameruntime.h ../src/versionmeta.h ../src/legacy.h
