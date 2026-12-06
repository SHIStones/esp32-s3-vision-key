#include "SettingsRepository.h"

#include <QSettings>

namespace {
constexpr const char *kKeyPort = "serial/port";
constexpr const char *kKeyBaud = "serial/baud";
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
