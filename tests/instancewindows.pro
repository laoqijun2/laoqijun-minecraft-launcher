include(instancesqml.pro)
# 语言资源与翻译注册随 instancesqml.pro 的 include(../src/i18n.pri) 一起继承，此处不重复包含。
include(../src/packs.pri)
TARGET = tst_instancewindows
SOURCES -= tst_instancesqml.cpp
SOURCES += tst_instancewindows.cpp ../src/instancefiles.cpp ../src/gamedirectorycontroller.cpp \
           ../src/appcontroller.cpp ../src/settingscontroller.cpp ../src/downloadcontroller.cpp \
           ../src/versiontypes.cpp ../src/versionlistmodel.cpp ../src/installgroups.cpp
HEADERS += ../src/instancefiles.h ../src/gamedirectorycontroller.h ../src/appcontroller.h \
           ../src/settingscontroller.h ../src/downloadcontroller.h ../src/versionlistmodel.h
