QT = core concurrent testlib
CONFIG += console testcase c++17
CONFIG -= app_bundle
TARGET = tst_layers
unix: LIBS += -lz
win32-msvc: LIBS += zlib.lib
win32-g++: LIBS += -lz
INCLUDEPATH += ../src
SOURCES += tst_layers.cpp ../src/versionmeta.cpp ../src/gameruntime.cpp \
           ../src/readiness.cpp ../src/launch.cpp ../src/zip.cpp \
           ../src/legacy.cpp
HEADERS += ../src/versionmeta.h ../src/gameruntime.h ../src/readiness.h \
           ../src/launch.h ../src/zip.h ../src/legacy.h
