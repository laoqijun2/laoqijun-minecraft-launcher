QT = core gui concurrent network testlib
CONFIG += console testcase c++17
CONFIG -= app_bundle
TARGET = tst_authloopback
INCLUDEPATH += ../src
SOURCES += tst_authloopback.cpp ../src/authfetch.cpp ../src/downloadsupport.cpp \
           ../src/downloadsupportnet.cpp ../src/auth.cpp ../src/launch.cpp \
           ../src/gameruntime.cpp ../src/versionmeta.cpp ../src/zip.cpp ../src/legacy.cpp
LIBS += -lz
HEADERS += ../src/auth.h ../src/downloadsupport.h ../src/launch.h ../src/gameruntime.h \
           ../src/versionmeta.h ../src/zip.h ../src/legacy.h
SOURCES += ../src/diagnostics.cpp
HEADERS += ../src/diagnostics.h
