/**
 * @file MainWindow.h
 * @brief 视觉触发配置上位机主窗口。
 *
 * 串口工作在独立线程；界面负责串口枚举、配置回填/收集、命令下发与状态/命中事件展示。
 * 协议口径与固件 docs/PROTOCOL.md 一致：一行一条 JSON，\n 结尾。
 */
#pragma once

#include <QComboBox>
#include <QCheckBox>
#include <QDoubleSpinBox>
#include <QGroupBox>
#include <QLabel>
#include <QPlainTextEdit>
#include <QPushButton>
#include <QSpinBox>
#include <QThread>
#include <QWidget>

#include "ConfigTypes.h"
#include "SerialWorker.h"
#include "SettingsRepository.h"

class MainWindow final : public QWidget {
    Q_OBJECT

public:
    explicit MainWindow(QWidget *parent = nullptr);
    ~MainWindow() override;

private slots:
    void onConnectClicked();
    void onWorkerOpened();
    void onWorkerFailed(const QString &message);
    void onWorkerClosed();
    void onLineReady(const QByteArray &line);

    void refreshPorts();
    void sendGet();
    void sendSet();
    void sendTriggerTest();
    void sendFactoryReset();

private:
    // 界面搭建
    void buildUi();
    QWidget *buildConnectionRow();
    QWidget *buildConfigGroup();
    QWidget *buildApGroup();
    QWidget *buildButtonRow();
    QWidget *buildStatusGroup();
    QWidget *buildLogGroup();
    void addKeyOptions(QComboBox *combo);
    QString currentPortName() const;

    // 协议处理
    void handleReply(const QJsonObject &obj);
    void handleStatusEvent(const QJsonObject &obj);
    void handleHitEvent(const QJsonObject &obj);
    void fillConfig(const QJsonObject &cfg);
    void fillStatus(const QJsonObject &st);

    // 界面辅助
    VisionConfig collectConfig() const;
    void applyConfigToUi(const VisionConfig &cfg);
    void setBadge(QLabel *badge, bool on, const QString &text);
    void logMessage(const QString &category, const QString &text, const QString &color = QStringLiteral("#E2E8F0"));
    void setConnectedUi(bool connected);

    // 控件
    QComboBox   *m_portCombo    = nullptr;
    QComboBox   *m_baudCombo    = nullptr;
    QPushButton *m_refreshBtn    = nullptr;
    QPushButton *m_connectBtn     = nullptr;
    QLabel      *m_connBadge     = nullptr;

    QCheckBox   *m_detectCheck    = nullptr;
    QCheckBox   *m_faceCheck     = nullptr;
    QCheckBox   *m_personCheck   = nullptr;
    QCheckBox   *m_bleCheck      = nullptr;
    QDoubleSpinBox *m_faceThr    = nullptr;
    QDoubleSpinBox *m_personThr  = nullptr;
    QSpinBox    *m_periodSpin     = nullptr;
    QSpinBox    *m_cooldownSpin   = nullptr;
    QSpinBox    *m_logSpin        = nullptr;
    QSpinBox    *m_confirmSpin    = nullptr;
    QLineEdit   *m_apSsidEdit     = nullptr;
    QLineEdit   *m_apPassEdit     = nullptr;
    QPushButton *m_apPassToggle   = nullptr;   /* 显示/隐藏热点密码，方便核对是否输错 */
    QComboBox   *m_triggerCombo  = nullptr;
    QComboBox   *m_customModCombo = nullptr;
    QComboBox   *m_customKeyCombo = nullptr;
    QLineEdit   *m_customTextEdit = nullptr;

    QPushButton *m_getBtn         = nullptr;
    QPushButton *m_setBtn         = nullptr;
    QPushButton *m_testBtn        = nullptr;
    QPushButton *m_resetBtn       = nullptr;

    QLabel *m_bleConnBadge  = nullptr;
    QLabel *m_blePairBadge  = nullptr;
    QLabel *m_netBadge      = nullptr;   /* 有没有连上路由器 / 为什么没连上 */
    QLabel *m_ipBadge       = nullptr;   /* 拿到 IP 后的地址 */
    QLabel *m_rssiBadge     = nullptr;   /* 连上时的信号强度 */
    QLabel *m_faceCountBadge = nullptr;
    QLabel *m_personCountBadge = nullptr;
    QLabel *m_faceScoreBadge = nullptr;
    QLabel *m_personScoreBadge = nullptr;
    QLabel *m_heapBadge     = nullptr;
    QLabel *m_psramBadge    = nullptr;
    QLabel *m_uptimeBadge   = nullptr;

    /* 实时画面（设备连上 Wi-Fi 后由固件上报地址） */
    QLabel      *m_streamUrlLabel = nullptr;
    QPushButton *m_openUrlBtn     = nullptr;
    QPushButton *m_copyUrlBtn     = nullptr;
    QString      m_pageUrl;
    QString      m_mjpegUrl;
    QString      m_lastNetState;    /* 上一次的网络状态，只在变化时写日志 */
    void         updateStreamUrl(const QString &pageUrl, const QString &mjpegUrl,
                                 const QString &mode, const QString &ip);
    void         clearStreamUrl();

    QPlainTextEdit *m_logEdit = nullptr;
    QComboBox   *m_modeCombo    = nullptr;
    QPushButton *m_pauseLogBtn  = nullptr;
    QPushButton *m_clearLogBtn  = nullptr;
    QPushButton *m_saveLogBtn   = nullptr;

    // 运行态
    QThread           m_thread;
    SerialWorker     *m_worker  = nullptr;
    SettingsRepository m_settings;
    bool              m_connected = false;

    // 状态日志节流用
    bool   m_lastPass        = false;
    double m_lastFaceScore   = -1.0;
    double m_lastPersonScore = -1.0;

    // 日志暂停
    bool m_logPaused   = false;
    int  m_pausedLines = 0;
};
