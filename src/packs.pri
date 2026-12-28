# libarchive supports both ZIP and 7z without invoking an external archiver.
unix: LIBS += -larchive
win32-g++|win32-clang-g++: LIBS += -larchive
win32-msvc: LIBS += archive.lib
SOURCES += $$PWD/packarchive.cpp $$PWD/packformat.cpp $$PWD/packnetwork.cpp \
           $$PWD/packworkflow.cpp $$PWD/packcontroller.cpp
HEADERS += $$PWD/packtypes.h $$PWD/packarchive.h $$PWD/packnetwork.h $$PWD/packworkflow.h \
           $$PWD/packcontroller.h
