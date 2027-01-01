# 工单 30：Qt Quick 候选界面（基准用最小等价实现，不替代维护中的 Qt Widgets 启动器）。
QT += quick concurrent network svg
CONFIG += c++17 release
TARGET = bench-quick
INCLUDEPATH += ../../src
SOURCES += main.cpp quickbridge.cpp \
           ../../src/accounts.cpp ../../src/readiness.cpp ../../src/launch.cpp \
           ../../src/versionmeta.cpp ../../src/zip.cpp ../../src/catalog.cpp \
           ../../src/catalogfetch.cpp ../../src/windowpolicy.cpp \
           ../../src/instances.cpp ../../src/download.cpp ../../src/downloadfetch.cpp \
           ../../src/java.cpp ../../src/gameruntime.cpp ../../src/install.cpp \
           ../../src/loader.cpp ../../src/quiltmeta.cpp \
           ../../src/forgemeta.cpp ../../src/forgeinstall.cpp ../../src/legacy.cpp
HEADERS += quickbridge.h ../../src/launch.h ../../src/forgemeta.h \
           ../../src/forgeinstall.h ../../src/legacy.h
RESOURCES += quick.qrc ../../assets/art.qrc
# 链接的 accounts/catalog/install 等模块已改用 i18n；与 qmake 入口一致由 i18n.pri 带入
# src/i18n.cpp、src/i18n.h 与内置简中底包 assets/i18n.qrc（:/i18n/zh_CN.lang）。
include(../../src/i18n.pri)
unix: LIBS += -lz
win32-msvc: LIBS += zlib.lib
win32-g++: LIBS += -lz
