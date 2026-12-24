QT += widgets concurrent svg network qml quick
# 原生库解压使用 zlib：Linux/macOS 链接系统 zlib；MSVC 需要自备 zlib 开发库（zlib.lib）。
unix: LIBS += -lz
win32-msvc: LIBS += zlib.lib
win32-g++|win32-clang-g++: LIBS += -lz
# 凭据持久化：本地 AES-256-GCM 回退使用 OpenSSL libcrypto；Linux 优先 QtKeychain。
unix: LIBS += -lcrypto
unix:!macx: LIBS += -lqt6keychain
win32-msvc: LIBS += libcrypto.lib
win32-g++|win32-clang-g++: LIBS += -lcrypto
CONFIG += c++17
TARGET = local-launcher
SOURCES += src/main.cpp src/home.cpp src/accounts.cpp src/readiness.cpp \
           src/launch.cpp src/versionmeta.cpp src/zip.cpp src/catalog.cpp \
           src/catalogfetch.cpp src/catalogdialog.cpp src/windowpolicy.cpp \
           src/instances.cpp src/import.cpp src/download.cpp src/downloadfetch.cpp \
           src/java.cpp src/gameruntime.cpp src/install.cpp src/optifinemeta.cpp src/legacy.cpp \
           src/loader.cpp src/neoforgemeta.cpp src/neoforgeinstall.cpp src/legacyfabricmeta.cpp src/quiltmeta.cpp src/forgemeta.cpp src/forgeinstall.cpp \
           src/liteloadermeta.cpp \
           src/auth.cpp src/authfetch.cpp src/moddeps.cpp src/moddialog.cpp src/compat.cpp src/optifineinstall.cpp src/optifinecompat.cpp \
           src/downloadsupport.cpp src/credentials.cpp src/theme.cpp src/onboarding.cpp src/homecontroller.cpp
HEADERS += src/home.h src/accounts.h src/readiness.h src/launch.h \
           src/versionmeta.h src/zip.h src/catalog.h src/catalogdialog.h \
           src/windowpolicy.h src/instances.h src/import.h src/download.h src/java.h \
           src/gameruntime.h src/install.h src/optifinemeta.h src/legacy.h src/loader.h \
           src/forgemeta.h src/forgeinstall.h src/neoforgemeta.h src/neoforgeinstall.h src/auth.h src/moddeps.h src/moddialog.h src/compat.h src/optifineinstall.h src/optifinecompat.h src/optifineprocess.h \
           src/downloadsupport.h src/credentials.h src/theme.h src/onboarding.h src/homecontroller.h
RESOURCES += assets/art.qrc qml/qml.qrc

# KDE 桌面入口（XDG 应用 ID：org.laoqijun2.local-launcher）
desktop.files = org.laoqijun2.local-launcher.desktop
desktop.path = $$[QT_INSTALL_DATA]/applications
INSTALLS += desktop
SOURCES += src/downloadsupportnet.cpp
