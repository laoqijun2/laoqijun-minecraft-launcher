# libarchive 读写 ZIP/7z 不调用外部压缩程序；组件模块（components.pri）也依赖它，统一由那里引入，
# 打包/导入/导出工作流同时获得组件 JAR 合成与 LWJGL 模块。
include($$PWD/components.pri)
SOURCES += $$PWD/packarchive.cpp $$PWD/packformat.cpp $$PWD/packnetwork.cpp \
           $$PWD/packworkflow.cpp $$PWD/packcontroller.cpp
HEADERS += $$PWD/packtypes.h $$PWD/packarchive.h $$PWD/packnetwork.h $$PWD/packworkflow.h \
           $$PWD/packcontroller.h
