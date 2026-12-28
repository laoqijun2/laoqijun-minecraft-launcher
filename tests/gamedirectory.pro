QT = core testlib concurrent
CONFIG += console testcase c++17
CONFIG -= app_bundle
TARGET = tst_gamedirectory
LIBS += -lz
INCLUDEPATH += ../src
SOURCES += tst_gamedirectory.cpp ../src/gamedirectorycontroller.cpp ../src/instances.cpp ../src/launch.cpp \
           ../src/gameruntime.cpp ../src/versionmeta.cpp ../src/zip.cpp \
           ../src/legacy.cpp
HEADERS += ../src/gamedirectorycontroller.h ../src/instances.h ../src/launch.h ../src/gameruntime.h \
           ../src/versionmeta.h ../src/zip.h ../src/legacy.h
