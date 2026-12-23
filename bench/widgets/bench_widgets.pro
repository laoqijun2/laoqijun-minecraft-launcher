# 工单 30：Qt Widgets 候选的基准驱动，直接实例化维护中的 Home 与 CatalogDialog。
QT += widgets concurrent svg network
CONFIG += c++17 release
TARGET = bench-widgets
INCLUDEPATH += ../../src
SOURCES += main.cpp ../../src/home.cpp ../../src/accounts.cpp ../../src/readiness.cpp \
           ../../src/launch.cpp ../../src/versionmeta.cpp ../../src/zip.cpp \
           ../../src/catalog.cpp ../../src/catalogfetch.cpp ../../src/catalogdialog.cpp \
           ../../src/windowpolicy.cpp ../../src/instances.cpp ../../src/import.cpp \
           ../../src/download.cpp ../../src/downloadfetch.cpp ../../src/java.cpp \
           ../../src/gameruntime.cpp ../../src/install.cpp ../../src/loader.cpp \
           ../../src/quiltmeta.cpp ../../src/forgemeta.cpp ../../src/forgeinstall.cpp \
           ../../src/legacy.cpp ../../src/auth.cpp
HEADERS += ../../src/home.h ../../src/launch.h ../../src/catalogdialog.h \
           ../../src/import.h ../../src/auth.h ../../src/forgemeta.h \
           ../../src/forgeinstall.h ../../src/legacy.h
RESOURCES += ../../assets/art.qrc
unix: LIBS += -lz
win32-msvc: LIBS += zlib.lib
win32-g++: LIBS += -lz
