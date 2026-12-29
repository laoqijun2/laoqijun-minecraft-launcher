QT = core testlib
CONFIG += console testcase c++17
CONFIG -= app_bundle
TARGET = tst_lwjglcomponents
INCLUDEPATH += ../src
SOURCES += tst_lwjglcomponents.cpp ../src/lwjglcomponents.cpp ../src/versionmeta.cpp ../src/legacy.cpp ../src/gameruntime.cpp
HEADERS += ../src/lwjglcomponents.h ../src/versionmeta.h ../src/legacy.h ../src/gameruntime.h
