QT = core testlib
CONFIG += console testcase c++17
CONFIG -= app_bundle
TARGET = tst_versionmodel
INCLUDEPATH += ../src
SOURCES += tst_versionmodel.cpp ../src/versiontypes.cpp ../src/versionlistmodel.cpp
HEADERS += ../src/versiontypes.h ../src/versionlistmodel.h ../src/catalog.h ../src/download.h
