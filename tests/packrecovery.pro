# 持久离线 Qt 集成测试：真实 PackController + 真实 PackImportPane.qml 的 LQJ 导入/缺件补齐/校验/实例提交。
# 运行：qmake6 -o build-pack-recovery/Makefile tests/packrecovery.pro && make -C build-pack-recovery -j2
#       QT_QPA_PLATFORM=offscreen QT_QUICK_BACKEND=software build-pack-recovery/tst_packrecovery -silent
QT = core gui qml quick quickcontrols2 concurrent network testlib
CONFIG += console testcase c++17
CONFIG -= app_bundle
TARGET = tst_packrecovery
unix: LIBS += -lz
win32-msvc: LIBS += zlib.lib
win32-g++|win32-clang-g++: LIBS += -lz
INCLUDEPATH += ../src
# 语言资源与翻译注册由 src/i18n.pri 统一提供（应用、CLI 与独立 QtTest 共用）。
include(../src/i18n.pri)
include(../src/packs.pri)
SOURCES += tst_packrecovery.cpp ../src/instances.cpp ../src/readiness.cpp \
           ../src/catalog.cpp ../src/versionmeta.cpp ../src/zip.cpp ../src/download.cpp \
           ../src/java.cpp ../src/gameruntime.cpp ../src/install.cpp ../src/legacy.cpp \
           ../src/loader.cpp ../src/legacyfabricmeta.cpp ../src/quiltmeta.cpp ../src/liteloadermeta.cpp \
           ../src/forgemeta.cpp ../src/forgeinstall.cpp ../src/neoforgemeta.cpp ../src/neoforgeinstall.cpp \
           ../src/optifinemeta.cpp ../src/optifineinstall.cpp ../src/optifinecompat.cpp \
           ../src/downloadsupport.cpp ../src/downloadsupportnet.cpp
DISTFILES += packui_harness.qml
