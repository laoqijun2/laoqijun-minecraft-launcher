# 语言包（i18n）测试：内置简中底包、外置 .lang 发现/保存/回退与 QML qsTrId 实际渲染。
# 说明：简中底包从内置资源 :/i18n/zh_CN.lang 动态读取，不在测试里硬编码全部键值。
QT += core gui qml quick testlib
CONFIG += console testcase c++17
CONFIG -= app_bundle
TARGET = tst_i18n
INCLUDEPATH += ../src
# i18n.pri 同时提供 src/i18n.cpp、src/i18n.h 与 assets/i18n.qrc（内含 :/i18n/zh_CN.lang 底包）。
include(../src/i18n.pri)
# C++ 状态文案（关闭确认/在途任务）随语言即时重译的验证需要 AppController。
SOURCES += tst_i18n.cpp ../src/appcontroller.cpp
HEADERS += ../src/appcontroller.h
