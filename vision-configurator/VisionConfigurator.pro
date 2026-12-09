# VisionConfigurator 上位机工程（Qt 5.15.2 + qmake + C++17）。
# 技术栈对齐 SerialLink：widgets + serialport，串口 JSON 行协议配置 ESP32-S3 视觉触发固件。

QT += core gui widgets serialport network
CONFIG += c++17 release
msvc:QMAKE_CXXFLAGS += /utf-8

TEMPLATE = app
TARGET = VisionConfigurator
VERSION = 0.7.0
DEFINES += APP_VERSION=\\\"0.7.0\\\"

DESTDIR = $$PWD/build/bin
OBJECTS_DIR = $$PWD/build/obj
MOC_DIR = $$PWD/build/moc
UI_DIR = $$PWD/build/ui
INCLUDEPATH += $$PWD/src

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
