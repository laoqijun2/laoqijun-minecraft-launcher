QT = core testlib
CONFIG += console testcase c++17
CONFIG -= app_bundle
TARGET = tst_instances
LIBS += -lz
INCLUDEPATH += ../src
SOURCES += tst_instances.cpp ../src/instances.cpp ../src/launch.cpp \
           ../src/gameruntime.cpp ../src/versionmeta.cpp ../src/zip.cpp \
           ../src/legacy.cpp
HEADERS += ../src/instances.h ../src/launch.h ../src/gameruntime.h \
           ../src/versionmeta.h ../src/zip.h ../src/legacy.h
