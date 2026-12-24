QT = core concurrent network testlib
CONFIG += console testcase c++17
CONFIG -= app_bundle
TARGET = tst_metaprefetch
INCLUDEPATH += ../src
SOURCES += tst_metaprefetch.cpp ../src/download.cpp ../src/downloadsupport.cpp \
           ../src/downloadsupportnet.cpp ../src/versionmeta.cpp
HEADERS += ../src/download.h ../src/downloadsupport.h ../src/versionmeta.h
