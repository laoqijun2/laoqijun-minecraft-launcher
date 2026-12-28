QT = core network testlib
CONFIG += console testcase c++17
CONFIG -= app_bundle
TARGET = tst_packnetwork
INCLUDEPATH += ../src
SOURCES += tst_packnetwork.cpp ../src/packnetwork.cpp ../src/downloadsupport.cpp ../src/downloadsupportnet.cpp
HEADERS += ../src/packnetwork.h ../src/packtypes.h ../src/download.h ../src/downloadsupport.h
