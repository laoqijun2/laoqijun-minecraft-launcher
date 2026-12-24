QT = core concurrent testlib
CONFIG += console testcase c++17
CONFIG -= app_bundle
TARGET = tst_java
INCLUDEPATH += ../src
SOURCES += tst_java.cpp ../src/java.cpp ../src/download.cpp ../src/versionmeta.cpp \
           ../src/legacy.cpp
HEADERS += ../src/java.h ../src/download.h ../src/versionmeta.h ../src/legacy.h
SOURCES += ../src/downloadsupport.cpp
QT += network
