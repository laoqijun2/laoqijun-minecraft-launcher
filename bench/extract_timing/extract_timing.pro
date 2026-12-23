# 工单 30：extractZip 直接计时工具（基准用，不进入产品构建）。
QT = core
CONFIG += c++17 console release
TARGET = extract-timing
INCLUDEPATH += ../../src
SOURCES += main.cpp ../../src/zip.cpp
HEADERS += ../../src/zip.h
unix: LIBS += -lz
win32-msvc: LIBS += zlib.lib
win32-g++: LIBS += -lz
