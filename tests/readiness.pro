QT = core concurrent testlib
CONFIG += console testcase c++17
CONFIG -= app_bundle
TARGET = tst_readiness
INCLUDEPATH += ../src
SOURCES += tst_readiness.cpp ../src/readiness.cpp ../src/gameruntime.cpp \
           ../src/versionmeta.cpp ../src/legacy.cpp
HEADERS += ../src/readiness.h ../src/gameruntime.h ../src/versionmeta.h \
           ../src/legacy.h
