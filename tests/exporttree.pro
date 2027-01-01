QT = core concurrent testlib network
CONFIG += console testcase c++17
CONFIG -= app_bundle
TARGET = tst_exporttree
unix: LIBS += -larchive -lz
win32-msvc: LIBS += archive.lib zlib.lib
win32-g++|win32-clang-g++: LIBS += -larchive -lz
INCLUDEPATH += ../src
# 语言资源与翻译注册由 src/i18n.pri 统一提供（应用、CLI 与独立 QtTest 共用）。
include(../src/i18n.pri)
# 导出树与 LQJ 组件导出套件：直接链接生产实现（packworkflow/forExport、packcontroller 导出端）。
SOURCES += tst_exporttree.cpp ../src/packarchive.cpp ../src/packformat.cpp ../src/packnetwork.cpp \
           ../src/packworkflow.cpp ../src/packcontroller.cpp ../src/componentjars.cpp \
           ../src/lwjglcomponents.cpp \
           ../src/instances.cpp ../src/readiness.cpp ../src/catalog.cpp ../src/versionmeta.cpp \
           ../src/zip.cpp ../src/download.cpp ../src/java.cpp ../src/gameruntime.cpp \
           ../src/install.cpp ../src/legacy.cpp ../src/loader.cpp ../src/legacyfabricmeta.cpp \
           ../src/quiltmeta.cpp ../src/liteloadermeta.cpp ../src/forgemeta.cpp ../src/forgeinstall.cpp \
           ../src/neoforgemeta.cpp ../src/neoforgeinstall.cpp ../src/optifinemeta.cpp \
           ../src/optifineinstall.cpp ../src/optifinecompat.cpp ../src/downloadsupport.cpp \
           ../src/downloadsupportnet.cpp
HEADERS += ../src/packworkflow.h ../src/packcontroller.h ../src/packtypes.h ../src/packarchive.h \
           ../src/componentjars.h ../src/componentstate.h ../src/instances.h
