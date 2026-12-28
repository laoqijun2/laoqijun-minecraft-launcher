QT = core network testlib
CONFIG += console testcase c++17
CONFIG -= app_bundle
TARGET = tst_downloadsupport
INCLUDEPATH += ../src
SOURCES += tst_downloadsupport.cpp ../src/downloadsupport.cpp
HEADERS += ../src/downloadsupport.h ../src/download.h
SOURCES += ../src/downloadsupportnet.cpp
