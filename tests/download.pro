QT = core concurrent network testlib
CONFIG += console testcase c++17
CONFIG -= app_bundle
TARGET = tst_download
INCLUDEPATH += ../src
SOURCES += tst_download.cpp ../src/download.cpp ../src/downloadfetch.cpp \
           ../src/versionmeta.cpp
HEADERS += ../src/download.h ../src/versionmeta.h
SOURCES += ../src/downloadsupport.cpp
SOURCES += ../src/downloadsupportnet.cpp
