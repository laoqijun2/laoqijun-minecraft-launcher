QT += widgets concurrent svg network
# 原生库解压使用 zlib：Linux/macOS 链接系统 zlib；MSVC 需要自备 zlib 开发库（zlib.lib）。
unix: LIBS += -lz
win32-msvc: LIBS += zlib.lib
win32-g++|win32-clang-g++: LIBS += -lz
CONFIG += c++17
TARGET = local-launcher
SOURCES += src/main.cpp src/home.cpp src/accounts.cpp src/readiness.cpp \
           src/launch.cpp src/versionmeta.cpp src/zip.cpp src/catalog.cpp \
           src/catalogfetch.cpp src/catalogdialog.cpp src/windowpolicy.cpp \
           src/instances.cpp src/import.cpp src/download.cpp src/downloadfetch.cpp \
           src/java.cpp src/gameruntime.cpp src/install.cpp src/optifinemeta.cpp src/legacy.cpp \
           src/loader.cpp src/neoforgemeta.cpp src/neoforgeinstall.cpp src/legacyfabricmeta.cpp src/quiltmeta.cpp src/forgemeta.cpp src/forgeinstall.cpp \
           src/liteloadermeta.cpp \
           src/auth.cpp src/authfetch.cpp src/moddeps.cpp src/moddialog.cpp src/compat.cpp src/optifineinstall.cpp src/optifinecompat.cpp
HEADERS += src/home.h src/accounts.h src/readiness.h src/launch.h \
           src/versionmeta.h src/zip.h src/catalog.h src/catalogdialog.h \
           src/windowpolicy.h src/instances.h src/import.h src/download.h src/java.h \
           src/gameruntime.h src/install.h src/optifinemeta.h src/legacy.h src/loader.h \
           src/forgemeta.h src/forgeinstall.h src/neoforgemeta.h src/neoforgeinstall.h src/auth.h src/moddeps.h src/moddialog.h src/compat.h src/optifineinstall.h src/optifinecompat.h src/optifineprocess.h
RESOURCES += assets/art.qrc
