QT += core gui widgets qml quick quickcontrols2 testlib concurrent
LIBS += -lz
CONFIG += console testcase c++17
CONFIG -= app_bundle
TARGET = tst_quit
INCLUDEPATH += ../src
SOURCES += tst_quit.cpp ../src/appcontroller.cpp ../src/windowpolicy.cpp \
           ../src/auth.cpp ../src/launch.cpp ../src/gameruntime.cpp \
           ../src/versionmeta.cpp ../src/zip.cpp ../src/legacy.cpp \
           ../src/diagnostics.cpp
HEADERS += ../src/appcontroller.h ../src/windowpolicy.h ../src/auth.h ../src/launch.h \
           ../src/gameruntime.h ../src/versionmeta.h ../src/zip.h ../src/legacy.h \
           ../src/diagnostics.h
RESOURCES += ../qml/qml.qrc
