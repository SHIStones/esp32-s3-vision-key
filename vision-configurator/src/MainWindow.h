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
#include <QNetworkAccessManager>
#include <QPointer>
#include <QTimer>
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
    void discoverDevices();   /* UDP 8099 广播：不知道 IP 也能把设备搜出来 */

private:
    // 界面搭建
    void buildUi();
    QWidget *buildConnectionRow();
    QWidget *buildConfigGroup();
    QWidget *buildApGroup();
    QWidget *buildNetGroup();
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

    /* 网络只读通道：没接串口、但已用「搜索设备」找到板子时，走 HTTP /api/config 读配置 */
    void fetchConfigOverNetwork();
    void applyNetStatus(const QJsonObject &obj);

    /* 网络日志通道：没接串口时定时拉 /api/logs，把设备打印显示在日志框里 */
    void startNetLog();
    void stopNetLog();
    void pollNetLog();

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

    /* 局域网地址：固定 IP 与域名，解决"重启后 IP 变了、地址记不住" */
    QComboBox   *m_netModeCombo   = nullptr;   /* 自动获取(DHCP) / 固定 IP */
    QLineEdit   *m_netIpEdit      = nullptr;
    QLineEdit   *m_netMaskEdit    = nullptr;
    QLineEdit   *m_netGwEdit      = nullptr;
    QLineEdit   *m_netDnsEdit     = nullptr;
    QLineEdit   *m_mdnsHostEdit   = nullptr;
    QPushButton *m_discoverBtn    = nullptr;   /* 搜索设备：UDP 广播，不用知道板子 IP */
    QLabel      *m_discoverLabel  = nullptr;   /* 搜索结果显示在这里 */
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
    QLabel *m_hostBadge     = nullptr;   /* 域名（mDNS），IP 变了也能用这个访问 */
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
    QString      m_pageUrl;         /* 「打开实时画面」按钮实际打开的地址（域名优先） */
    QString      m_mjpegUrl;
    QString      m_hostUrl;         /* http://host.local/，IP 变了也能用 */
    QString      m_ipUrl;           /* http://<ip>/，mDNS 不通时的兜底 */
    QString      m_lastNetState;    /* 上一次的网络状态，只在变化时写日志 */
    void         updateStreamUrl(const QString &pageUrl, const QString &mjpegUrl,
                                 const QString &mode, const QString &ip,
                                 const QString &hostUrl);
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

    /* 网络（只读）通道 */
    QNetworkAccessManager *m_nam   = nullptr;
    QString            m_deviceIp;        /* 「搜索设备」得到/手动填的板子 IP */
    bool               m_busyNetGet = false;

    /* 网络日志（/api/logs 轮询） */
    QTimer            *m_netLogTimer = nullptr;
    QNetworkAccessManager *m_logNam  = nullptr;
    quint32            m_logSeq = 0;        /* 日志已经显示到哪一条 */
    bool               m_logPolling = false;

    // 状态日志节流用
    bool   m_lastPass        = false;
    double m_lastFaceScore   = -1.0;
    double m_lastPersonScore = -1.0;

    // 日志暂停
    bool m_logPaused   = false;
    int  m_pausedLines = 0;
};
