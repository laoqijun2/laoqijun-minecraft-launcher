QT = core concurrent testlib
CONFIG += console testcase c++17
CONFIG -= app_bundle
TARGET = tst_compat
INCLUDEPATH += ../src
SOURCES += tst_compat.cpp ../src/compat.cpp ../src/gameruntime.cpp ../src/java.cpp \
           ../src/download.cpp ../src/legacy.cpp ../src/versionmeta.cpp
HEADERS += ../src/compat.h ../src/gameruntime.h ../src/java.h ../src/download.h \
           ../src/legacy.h ../src/versionmeta.h
SOURCES += ../src/downloadsupport.cpp
QT += network
