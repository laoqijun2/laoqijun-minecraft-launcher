# QML 是唯一的界面技术：启动器不再链接 QtWidgets（不出现 QWidget/QDialog 等控件）。
QT += concurrent svg network qml quick
# 原生库解压使用 zlib：Linux/macOS 链接系统 zlib；MSVC 需要自备 zlib 开发库（zlib.lib）。
unix: LIBS += -lz
win32-msvc: LIBS += zlib.lib
win32-g++|win32-clang-g++: LIBS += -lz
# 凭据持久化依赖为可选构建依赖，缺失时 src/credentials.cpp 的 __has_include
# 自动降级（无 QtKeychain 只用本地加密；无 OpenSSL 禁用凭据持久化）。
OPENSSL_AVAILABLE = 0
packagesExist(libcrypto): OPENSSL_AVAILABLE = 1
packagesExist(openssl): OPENSSL_AVAILABLE = 1
exists($$[QT_INSTALL_HEADERS]/openssl/evp.h): OPENSSL_AVAILABLE = 1
exists(/usr/include/openssl/evp.h): OPENSSL_AVAILABLE = 1
exists(/usr/local/include/openssl/evp.h): OPENSSL_AVAILABLE = 1
win32-msvc:exists($$(OPENSSL_ROOT_DIR)/include/openssl/evp.h): OPENSSL_AVAILABLE = 1
equals(OPENSSL_AVAILABLE, 1) {
    unix: LIBS += -lcrypto
    win32-msvc: LIBS += libcrypto.lib
    win32-g++|win32-clang-g++: LIBS += -lcrypto
}
unix:!macx {
    KEYCHAIN_AVAILABLE = 0
    packagesExist(qt6keychain): KEYCHAIN_AVAILABLE = 1
    exists($$[QT_INSTALL_HEADERS]/qt6keychain/keychain.h): KEYCHAIN_AVAILABLE = 1
    exists(/usr/include/qt6keychain/keychain.h): KEYCHAIN_AVAILABLE = 1
    exists(/usr/local/include/qt6keychain/keychain.h): KEYCHAIN_AVAILABLE = 1
    exists($$[QT_INSTALL_LIBS]/libqt6keychain.so): KEYCHAIN_AVAILABLE = 1
    exists(/usr/lib/libqt6keychain.so): KEYCHAIN_AVAILABLE = 1
    exists(/usr/lib64/libqt6keychain.so): KEYCHAIN_AVAILABLE = 1
    equals(KEYCHAIN_AVAILABLE, 1): LIBS += -lqt6keychain
}
CONFIG += c++17
TARGET = laoqijun-minecraft-launcher
SOURCES += src/main.cpp src/accounts.cpp src/readiness.cpp \
           src/launch.cpp src/versionmeta.cpp src/zip.cpp src/catalog.cpp \
           src/catalogfetch.cpp src/windowpolicy.cpp \
           src/instances.cpp src/import.cpp src/download.cpp src/downloadfetch.cpp \
           src/java.cpp src/gameruntime.cpp src/install.cpp src/optifinemeta.cpp src/legacy.cpp \
           src/loader.cpp src/neoforgemeta.cpp src/neoforgeinstall.cpp src/legacyfabricmeta.cpp src/quiltmeta.cpp src/forgemeta.cpp src/forgeinstall.cpp \
           src/liteloadermeta.cpp \
           src/auth.cpp src/authfetch.cpp src/moddeps.cpp src/compat.cpp src/optifineinstall.cpp src/optifinecompat.cpp \
           src/downloadsupport.cpp src/credentials.cpp src/theme.cpp src/onboarding.cpp \
           src/appcontroller.cpp src/instancescontroller.cpp src/importcontroller.cpp \
           src/accountscontroller.cpp src/settingscontroller.cpp src/modscontroller.cpp \
           src/downloadcontroller.cpp src/versiontypes.cpp src/versionlistmodel.cpp src/installgroups.cpp
HEADERS += src/accounts.h src/readiness.h src/launch.h \
           src/versionmeta.h src/zip.h src/catalog.h \
           src/windowpolicy.h src/instances.h src/import.h src/download.h src/java.h \
           src/gameruntime.h src/install.h src/optifinemeta.h src/legacy.h src/loader.h \
           src/forgemeta.h src/forgeinstall.h src/neoforgemeta.h src/neoforgeinstall.h src/auth.h src/moddeps.h src/compat.h src/optifineinstall.h src/optifinecompat.h src/optifineprocess.h \
           src/downloadsupport.h src/credentials.h src/theme.h src/onboarding.h \
           src/appcontroller.h src/instancescontroller.h src/importcontroller.h \
           src/accountscontroller.h src/settingscontroller.h src/modscontroller.h \
           src/downloadcontroller.h src/versiontypes.h src/versionlistmodel.h src/installgroups.h
RESOURCES += assets/art.qrc qml/qml.qrc

# 安装前缀（打包时可传 PREFIX=/usr；默认使用标准 XDG 路径而非 Qt 的 /usr/share/qt6）
isEmpty(PREFIX): PREFIX = /usr
target.path = $$PREFIX/bin
# KDE 桌面入口（XDG 应用 ID：org.laoqijun2.local-launcher）
desktop.files = org.laoqijun2.local-launcher.desktop
desktop.path = $$PREFIX/share/applications
# XDG 应用图标（与 .desktop 的 Icon=org.laoqijun2.local-launcher 一致）
icon.files = assets/org.laoqijun2.local-launcher.svg
icon.path = $$PREFIX/share/icons/hicolor/scalable/apps
INSTALLS += target desktop icon
SOURCES += src/downloadsupportnet.cpp
SOURCES += src/diagnostics.cpp
HEADERS += src/diagnostics.h
HEADERS += src/checksettings.h
include(src/packs.pri)
SOURCES += src/instancefiles.cpp
HEADERS += src/instancefiles.h
SOURCES += src/gamedirectorycontroller.cpp
HEADERS += src/gamedirectorycontroller.h
# 实例组件管理（ComponentManager，含安装会话）：QML 上下文 versionManager / versionInstaller；
# 组件 JAR 合成与 LWJGL 模块由 components.pri 提供（与 CLI、打包工作流共用，libarchive 只引一次）。
include(src/components.pri)
SOURCES += src/componentmanager.cpp src/componentmanagerinstall.cpp
HEADERS += src/componentmanager.h src/componentmanager_p.h
