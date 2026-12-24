QT += core testlib gui concurrent network
unix: LIBS += -lz -lcrypto
CONFIG += console testcase c++17
CONFIG -= app_bundle
TARGET = tst_homecontroller
INCLUDEPATH += ../src
SOURCES += tst_homecontroller.cpp ../src/homecontroller.cpp ../src/onboarding.cpp \
           ../src/java.cpp ../src/download.cpp ../src/downloadsupport.cpp \
           ../src/accounts.cpp ../src/instances.cpp ../src/credentials.cpp ../src/theme.cpp \
           ../src/launch.cpp ../src/gameruntime.cpp ../src/versionmeta.cpp ../src/zip.cpp \
           ../src/legacy.cpp
HEADERS += ../src/homecontroller.h ../src/onboarding.h ../src/accounts.h ../src/instances.h \
           ../src/launch.h ../src/credentials.h
DEFINES += LAUNCHER_NO_KEYCHAIN
