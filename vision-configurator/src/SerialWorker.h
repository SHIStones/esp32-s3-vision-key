/**
 * @file SerialWorker.h
 * @brief 独立串口线程中的 JSON 行帧收发。
 *
 * QSerialPort 及其缓冲只在 worker 所属线程内访问；GUI 线程通过排队槽调用打开/关闭/写行，
 * 收到完整一行后经 lineReady 信号上交。本模块不解析业务协议。
 */
#pragma once

#include <QByteArray>
#include <QObject>
#include <QSerialPort>

#include "ConfigTypes.h"

class SerialWorker final : public QObject {
    Q_OBJECT

public:
    explicit SerialWorker(QObject *parent = nullptr);

public slots:
    /** 按给定参数打开串口；成功发 opened，失败发 failed 并释放资源。 */
    void open(const SerialSettings &settings);
    /** 关闭串口并清空缓冲，可重复调用。 */
    void close();
    /** 在串口线程写入一行（自动补 \n）。 */
    void sendLine(const QString &line);

signals:
    void opened();
    void closed();
    void failed(const QString &message);
    /** 一条完整的串口文本行（已去掉换行符）。 */
    void lineReady(const QByteArray &line);

private slots:
    void readAvailable();

private:
    QSerialPort *m_port = nullptr;
    QByteArray   m_rxBuffer;
};
