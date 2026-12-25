QT += core gui widgets network concurrent testlib
unix: LIBS += -lz
CONFIG += console testcase c++17
CONFIG -= app_bundle
TARGET = tst_modscontroller
INCLUDEPATH += ../src
SOURCES += tst_modscontroller.cpp ../src/modscontroller.cpp ../src/moddeps.cpp \
           ../src/zip.cpp ../src/versionmeta.cpp ../src/download.cpp ../src/downloadsupport.cpp \
           ../src/downloadsupportnet.cpp ../src/instances.cpp ../src/onboarding.cpp ../src/java.cpp \
           ../src/legacy.cpp ../src/appcontroller.cpp ../src/windowpolicy.cpp ../src/gameruntime.cpp
HEADERS += ../src/modscontroller.h ../src/moddeps.h ../src/instances.h ../src/onboarding.h \
           ../src/java.h ../src/download.h ../src/appcontroller.h ../src/windowpolicy.h
