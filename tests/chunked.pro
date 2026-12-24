QT = core concurrent network testlib
CONFIG += console testcase c++17
CONFIG -= app_bundle
TARGET = tst_chunked
INCLUDEPATH += ../src
SOURCES += tst_chunked.cpp ../src/download.cpp ../src/downloadsupport.cpp \
           ../src/versionmeta.cpp
HEADERS += ../src/download.h ../src/downloadsupport.h ../src/versionmeta.h
SOURCES += ../src/downloadsupportnet.cpp
