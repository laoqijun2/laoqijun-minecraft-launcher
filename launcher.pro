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
# 语言资源与翻译注册由 src/i18n.pri 统一提供（应用、CLI 与独立 QtTest 共用）。
include(src/i18n.pri)

# 安装前缀（打包时可传 PREFIX=/usr；默认使用标准 XDG 路径而非 Qt 的 /usr/share/qt6）
isEmpty(PREFIX): PREFIX = /usr
target.path = $$PREFIX/bin
# KDE 桌面入口（XDG 应用 ID：org.laoqijun2.local-launcher）
# 源码 .desktop 只保留英文通用描述；.in 是本地化行模板（@desktop.comment.zh_CN@ 与
# @desktop.comment.en_US@ 分别从内置简中底包 assets/zh_CN.lang 与内置英文底包
# assets/en_US.lang 取值）。构建时由 qmake 读取两份语言包、替换模板行，与英文
# 源合并后在构建目录生成副本并安装（源码文件永不被覆盖）。in-source 构建输出到
# 被 .gitignore 忽略的 build/desktop，不在源码根直接生成副本。
# 注意：QMAKE_SUBSTITUTES 展开变量时会把非 ASCII 字符写成 ?（中文会丢失），所以这里
# 用 qmake 内置 write_file() 直接写 UTF-8 文件。
DESKTOP_SOURCE = $$PWD/org.laoqijun2.local-launcher.desktop
DESKTOP_TEMPLATE = $$PWD/org.laoqijun2.local-launcher.desktop.in
DESKTOP_LANG_FILE = $$PWD/assets/zh_CN.lang
DESKTOP_LANG_FILE_EN = $$PWD/assets/en_US.lang
DESKTOP_LINES = $$cat($$DESKTOP_SOURCE, lines)
isEmpty(DESKTOP_LINES): error("无法读取桌面入口源文件：$$DESKTOP_SOURCE")
DESKTOP_TEMPLATE_LINES = $$cat($$DESKTOP_TEMPLATE, lines)
isEmpty(DESKTOP_TEMPLATE_LINES): error("无法读取桌面入口本地化模板：$$DESKTOP_TEMPLATE")
# 从内置底包提取 desktop.comment（首个 = 后的值原样保留）。zh_CN 底包缺少该键时
# warning 并跳过该本地化行；en_US 底包允许暂缺（英文通用描述仍由源码 Comment= 提供）。
DESKTOP_LANG_LINES = $$cat($$DESKTOP_LANG_FILE, lines)
DESKTOP_COMMENT_ZH =
for(desktop_lang_line, DESKTOP_LANG_LINES) {
    contains(desktop_lang_line, "desktop.comment=.*") {
        DESKTOP_COMMENT_ZH = $$replace(desktop_lang_line, "^desktop.comment=", "")
    }
}
isEmpty(DESKTOP_COMMENT_ZH): warning("内置简中底包缺少 desktop.comment，桌面入口不追加中文描述：$$DESKTOP_LANG_FILE")
DESKTOP_COMMENT_EN =
exists($$DESKTOP_LANG_FILE_EN) {
    DESKTOP_LANG_LINES_EN = $$cat($$DESKTOP_LANG_FILE_EN, lines)
    for(desktop_lang_line, DESKTOP_LANG_LINES_EN) {
        contains(desktop_lang_line, "desktop.comment=.*") {
            DESKTOP_COMMENT_EN = $$replace(desktop_lang_line, "^desktop.comment=", "")
        }
    }
}
equals(PWD, $$OUT_PWD): DESKTOP_OUT_DIR = $$OUT_PWD/build/desktop
else: DESKTOP_OUT_DIR = $$OUT_PWD/desktop
DESKTOP_GENERATED = $$DESKTOP_OUT_DIR/org.laoqijun2.local-launcher.desktop
# 本地化模板行按语言取值后追加到英文源；缺键时只跳过该行，保持英文兜底与已有 zh_CN 行为。
for(desktop_tpl_line, DESKTOP_TEMPLATE_LINES) {
    contains(desktop_tpl_line, ".*@desktop[.]comment[.]zh_CN@.*") {
        !isEmpty(DESKTOP_COMMENT_ZH) {
            desktop_resolved = $$replace(desktop_tpl_line, "@desktop[.]comment[.]zh_CN@", $$DESKTOP_COMMENT_ZH)
            DESKTOP_LINES += $$desktop_resolved
        }
    } else:contains(desktop_tpl_line, ".*@desktop[.]comment[.]en_US@.*") {
        !isEmpty(DESKTOP_COMMENT_EN) {
            desktop_resolved = $$replace(desktop_tpl_line, "@desktop[.]comment[.]en_US@", $$DESKTOP_COMMENT_EN)
            DESKTOP_LINES += $$desktop_resolved
        }
    } else {
        DESKTOP_LINES += $$desktop_tpl_line
    }
}
mkpath($$DESKTOP_OUT_DIR)
write_file($$DESKTOP_GENERATED, DESKTOP_LINES) | error("无法生成桌面入口：$$DESKTOP_GENERATED")
# 源码 .desktop、本地化模板与内置底包变化时让 make 重新运行 qmake，刷新生成副本。
QMAKE_INTERNAL_INCLUDED_FILES += $$DESKTOP_SOURCE $$DESKTOP_TEMPLATE $$DESKTOP_LANG_FILE $$DESKTOP_LANG_FILE_EN
desktop.files = $$DESKTOP_GENERATED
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
