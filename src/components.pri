# 实例组件模块（JAR 合成与 LWJGL 选择）：所有编译 launch.cpp、使用 packs.pri 或测试组件
# 导出的工程共用这一份定义。libarchive 用于读写 ZIP/JAR；lwjglcomponents 复用各工程已有的
# versionmeta/gameruntime/legacy（它们随 launch.cpp 一起编入）。重复 include 只生效一次，
# 避免同一源文件被列出两次。
!contains(C2_COMPONENTS_PRI, 1) {
    C2_COMPONENTS_PRI = 1
    unix: LIBS += -larchive
    win32-g++|win32-clang-g++: LIBS += -larchive
    win32-msvc: LIBS += archive.lib
    SOURCES += $$PWD/componentjars.cpp $$PWD/lwjglcomponents.cpp
    HEADERS += $$PWD/componentstate.h $$PWD/componentjars.h $$PWD/lwjglcomponents.h
}
