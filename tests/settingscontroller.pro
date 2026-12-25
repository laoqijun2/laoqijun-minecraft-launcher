QT += core gui widgets network concurrent testlib
unix: LIBS += -lz
CONFIG += console testcase c++17
CONFIG -= app_bundle
TARGET = tst_settingscontroller
INCLUDEPATH += ../src
SOURCES += tst_settingscontroller.cpp ../src/settingscontroller.cpp ../src/appcontroller.cpp \
           ../src/windowpolicy.cpp ../src/onboarding.cpp ../src/java.cpp ../src/download.cpp \
           ../src/downloadsupport.cpp ../src/theme.cpp ../src/versionmeta.cpp ../src/legacy.cpp
HEADERS += ../src/settingscontroller.h ../src/appcontroller.h ../src/windowpolicy.h \
           ../src/onboarding.h ../src/download.h ../src/downloadsupport.h ../src/theme.h
