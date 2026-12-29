QT = core testlib
CONFIG += console testcase c++17
CONFIG -= app_bundle
TARGET = tst_instances
unix: LIBS += -lz -larchive
win32-msvc: LIBS += zlib.lib archive.lib
win32-g++: LIBS += -lz -larchive
INCLUDEPATH += ../src
SOURCES += tst_instances.cpp ../src/instances.cpp ../src/launch.cpp \
           ../src/gameruntime.cpp ../src/versionmeta.cpp ../src/zip.cpp \
           ../src/legacy.cpp ../src/componentjars.cpp ../src/lwjglcomponents.cpp
HEADERS += ../src/instances.h ../src/componentstate.h ../src/launch.h \
           ../src/gameruntime.h ../src/versionmeta.h ../src/zip.h ../src/legacy.h \
           ../src/componentjars.h ../src/lwjglcomponents.h
