#include "SerialWorker.h"

#include <QMutexLocker>

SerialWorker::SerialWorker(QObject *parent) : QObject(parent) {}

void SerialWorker::open(const SerialSettings &settings) {
    if (m_port != nullptr) {
        emit failed(QStringLiteral("串口已在打开状态"));
        return;
    }
    if (settings.portName.isEmpty()) {
        emit failed(QStringLiteral("未选择串口"));
        return;
    }

    m_port = new QSerialPort(this);
    m_port->setPortName(settings.portName);
    const bool configured =
        m_port->setBaudRate(settings.baudRate) &&
        m_port->setDataBits(QSerialPort::Data8) &&
        m_port->setParity(QSerialPort::NoParity) &&
        m_port->setStopBits(QSerialPort::OneStop) &&
        m_port->setFlowControl(QSerialPort::NoFlowControl);
    if (!configured) {
        emit failed(QStringLiteral("串口参数应用失败"));
        close();
        return;
    }

    connect(m_port, &QSerialPort::readyRead, this, &SerialWorker::readAvailable);
    connect(m_port, &QSerialPort::errorOccurred, this,
            [this](QSerialPort::SerialPortError error) {
                if (error != QSerialPort::NoError && m_port != nullptr && m_port->isOpen()) {
                    emit failed(QStringLiteral("串口运行错误: ") + m_port->errorString());
                    close();
                }
            });

    if (!m_port->open(QIODevice::ReadWrite)) {
        emit failed(QStringLiteral("串口打开失败: ") + m_port->errorString());
        close();
        return;
    }

    m_rxBuffer.clear();
    emit opened();
}

void SerialWorker::readAvailable() {
    if (m_port == nullptr) return;
    m_rxBuffer += m_port->readAll();

    while (m_rxBuffer.contains('\n')) {
        const int idx = m_rxBuffer.indexOf('\n');
        QByteArray line = m_rxBuffer.left(idx);
        m_rxBuffer.remove(0, idx + 1);
        if (line.endsWith('\r')) line.chop(1);
        if (!line.trimmed().isEmpty()) {
            emit lineReady(line);
        }
    }
}

void SerialWorker::sendLine(const QString &line) {
    if (m_port == nullptr || !m_port->isOpen()) {
        emit failed(QStringLiteral("串口未连接，无法发送"));
        return;
    }
    const QByteArray payload = line.toUtf8() + "\n";
    const qint64 written = m_port->write(payload);
    if (written != payload.size()) {
        emit failed(QStringLiteral("串口写入失败"));
    }
}

void SerialWorker::close() {
    m_rxBuffer.clear();
    if (m_port != nullptr) {
        if (m_port->isOpen()) m_port->close();
        m_port->deleteLater();
        m_port = nullptr;
    }
    emit closed();
}
