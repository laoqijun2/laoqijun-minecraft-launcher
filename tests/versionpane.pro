# 版本分区离线交互验证：只编译 QML 验证所需的 VersionListModel 与测试桩，不链接启动器全部核心。
QT += core gui qml quick quickcontrols2 testlib
CONFIG += console testcase c++17
CONFIG -= app_bundle
TARGET = tst_versionpane
INCLUDEPATH += ../src
SOURCES += tst_versionpane.cpp ../src/versionlistmodel.cpp ../src/versiontypes.cpp
HEADERS += ../src/versionlistmodel.h ../src/versiontypes.h ../src/catalog.h
