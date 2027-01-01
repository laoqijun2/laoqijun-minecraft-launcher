# 国际化核心（i18n）：启动器与所有需要 qsTrId / i18n::text 的 qmake 目标共用。
# 仅依赖 QtCore；包含自身源码、头与内置简中资源（assets/i18n.qrc）。
# 重复 include 只生效一次，避免同一源文件/资源被列出两次。
!contains(C2_I18N_PRI, 1) {
    C2_I18N_PRI = 1
    QT += core
    INCLUDEPATH += $$PWD
    SOURCES += $$PWD/i18n.cpp
    HEADERS += $$PWD/i18n.h
    RESOURCES += $$PWD/../assets/i18n.qrc
}
