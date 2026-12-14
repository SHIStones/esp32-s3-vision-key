# VisionHookTool 上位机工程（Qt 5.15.2 + qmake + C++17）。
# 技术栈对齐 SerialLink：widgets + serialport，串口 JSON 行协议配置 ESP32-S3 视觉触发固件。

QT += core gui widgets serialport network
CONFIG += c++17 release
msvc:QMAKE_CXXFLAGS += /utf-8

TEMPLATE = app
TARGET = VisionHookTool
VERSION = 0.9.2
DEFINES += APP_VERSION=\\\"0.9.2\\\"

DESTDIR = $$PWD/build/bin
OBJECTS_DIR = $$PWD/build/obj
MOC_DIR = $$PWD/build/moc
UI_DIR = $$PWD/build/ui
INCLUDEPATH += $$PWD/src

RESOURCES += resources.qrc

SOURCES += \
    src/main.cpp \
    src/SettingsRepository.cpp \
    src/SerialWorker.cpp \
    src/MainWindow.cpp

HEADERS += \
    src/AppStyle.h \
    src/ConfigTypes.h \
    src/SettingsRepository.h \
    src/SerialWorker.h \
    src/MainWindow.h
# Windows 可执行文件图标与版本资源（qmake 会自动生成 <TARGET>_resource.rc，
# 手动改那个文件每次 qmake 都会被覆盖，必须走这些变量）
RC_ICONS = assets/app.ico
QMAKE_TARGET_COMPANY = SHIStones
QMAKE_TARGET_PRODUCT = VisionHookTool
QMAKE_TARGET_DESCRIPTION = VisionHookTool - ESP32-S3 Vision Trigger Configurator
QMAKE_TARGET_COPYRIGHT = MIT License