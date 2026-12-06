/**
 * @file SettingsRepository.h
 * @brief 本地持久化上次使用的串口参数（QSettings）。
 *
 * 只记住串口号与波特率，不缓存设备配置；设备配置以串口 get 应答为准。
 */
#pragma once

#include <QString>

class SettingsRepository final {
public:
    QString lastPort() const;
    void savePort(const QString &portName) const;

    int lastBaud() const;
    void saveBaud(int baudRate) const;
};
