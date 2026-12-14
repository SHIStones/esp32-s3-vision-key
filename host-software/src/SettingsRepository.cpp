#include "SettingsRepository.h"

#include <QSettings>

namespace {
constexpr const char *kKeyPort = "serial/port";
constexpr const char *kKeyBaud = "serial/baud";
constexpr const char *kKeyIp   = "net/lastIp";
}

QString SettingsRepository::lastPort() const {
    QSettings s;
    return s.value(kKeyPort, QStringLiteral("COM3")).toString();
}

void SettingsRepository::savePort(const QString &portName) const {
    QSettings s;
    s.setValue(kKeyPort, portName);
}

int SettingsRepository::lastBaud() const {
    QSettings s;
    return s.value(kKeyBaud, 115200).toInt();
}

void SettingsRepository::saveBaud(int baudRate) const {
    QSettings s;
    s.setValue(kKeyBaud, baudRate);
}

QString SettingsRepository::lastIp() const {
    QSettings s;
    return s.value(kKeyIp, QString()).toString();
}

void SettingsRepository::saveIp(const QString &ip) const {
    QSettings s;
    s.setValue(kKeyIp, ip);
}
