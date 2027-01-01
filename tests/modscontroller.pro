QT += core gui network concurrent testlib
unix: LIBS += -lz
CONFIG += console testcase c++17
CONFIG -= app_bundle
TARGET = tst_modscontroller
INCLUDEPATH += ../src
# 语言资源与翻译注册由 src/i18n.pri 统一提供（应用、CLI 与独立 QtTest 共用）。
include(../src/i18n.pri)
SOURCES += tst_modscontroller.cpp ../src/modscontroller.cpp ../src/moddeps.cpp \
           ../src/zip.cpp ../src/versionmeta.cpp ../src/download.cpp ../src/downloadsupport.cpp \
           ../src/downloadsupportnet.cpp ../src/instances.cpp ../src/onboarding.cpp ../src/java.cpp \
           ../src/legacy.cpp ../src/appcontroller.cpp ../src/windowpolicy.cpp ../src/gameruntime.cpp
HEADERS += ../src/modscontroller.h ../src/moddeps.h ../src/instances.h ../src/onboarding.h \
           ../src/java.h ../src/download.h ../src/appcontroller.h ../src/windowpolicy.h
