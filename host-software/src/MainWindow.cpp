#include "MainWindow.h"

#include <QApplication>
#include <QClipboard>
#include <QDateTime>
#include <QDesktopServices>
#include <QDir>
#include <QElapsedTimer>
#include <QFile>
#include <QFileDialog>
#include <QGridLayout>
#include <QHBoxLayout>
#include <QInputDialog>
#include <QJsonArray>
#include <QJsonDocument>
#include <QJsonObject>
#include <QJsonParseError>
#include <QLineEdit>
#include <QNetworkInterface>
#include <QNetworkReply>
#include <QNetworkRequest>
#include <QScrollArea>
#include <QSerialPortInfo>
#include <QSet>
#include <QTextCursor>
#include <QTextStream>
#include <QUdpSocket>
#include <QUrl>
#include <QVBoxLayout>

MainWindow::MainWindow(QWidget *parent) : QWidget(parent) {
    qRegisterMetaType<SerialSettings>("SerialSettings");

    m_worker = new SerialWorker();
    m_worker->moveToThread(&m_thread);

    connect(&m_thread, &QThread::finished, m_worker, &QObject::deleteLater);
    connect(m_worker, &SerialWorker::opened, this, &MainWindow::onWorkerOpened);
    connect(m_worker, &SerialWorker::closed, this, &MainWindow::onWorkerClosed);
    connect(m_worker, &SerialWorker::failed, this, &MainWindow::onWorkerFailed);
    connect(m_worker, &SerialWorker::lineReady, this, &MainWindow::onLineReady);

    buildUi();
    refreshPorts();

    // 恢复上次串口选择。
    const QString lastPort = m_settings.lastPort();
    const int lastBaud = m_settings.lastBaud();
    int portIdx = m_portCombo->findData(lastPort);
    if (portIdx >= 0) {
        m_portCombo->setCurrentIndex(portIdx);
    } else if (m_portCombo->count() > 0) {
        /* 上次的端口已不存在（换口/换线），退回第一个可用端口，避免连到不存在的 COM 号 */
        m_portCombo->setCurrentIndex(0);
    } else {
        m_portCombo->setCurrentText(lastPort);
    }
    int baudIdx = m_baudCombo->findText(QString::number(lastBaud));
    if (baudIdx >= 0) m_baudCombo->setCurrentIndex(baudIdx);

    m_thread.start();

    /* 记住上次搜到的板子：这次开机没接串口也能直接点「读取配置」（网络只读） */
    m_deviceIp = m_settings.lastIp();
    if (!m_deviceIp.isEmpty() && m_discoverLabel) {
        m_discoverLabel->setText(QStringLiteral("上次的设备：%1（可直接读取配置，IP 变了请重新搜索）").arg(m_deviceIp));
    }
    setConnectedUi(false);
}

MainWindow::~MainWindow() {
    m_thread.quit();
    m_thread.wait();
}

/* ----------------------------- 界面搭建 ----------------------------- */

void MainWindow::buildUi() {
    /* 左右分栏：左侧参数（可滚动），右侧日志。窗口再宽日志也不会被压窄。 */
    auto *root = new QHBoxLayout(this);
    root->setContentsMargins(12, 12, 12, 12);
    root->setSpacing(12);

    auto *paramCard = new QWidget();
    paramCard->setObjectName(QStringLiteral("paramCard"));
    auto *paramLayout = new QVBoxLayout(paramCard);
    paramLayout->setContentsMargins(0, 0, 0, 0);
    paramLayout->setSpacing(10);
    paramLayout->addWidget(buildConnectionRow());
    paramLayout->addWidget(buildConfigGroup());
    paramLayout->addWidget(buildApGroup());
    paramLayout->addWidget(buildNetGroup());
    paramLayout->addWidget(buildButtonRow());
    paramLayout->addWidget(buildStatusGroup());
    paramLayout->addStretch(1);

    /* 参数区放进滚动容器：任何 DPI / 窗口高度下都不会把输入框压成细线 */
    auto *scroll = new QScrollArea();
    scroll->setObjectName(QStringLiteral("paramScroll"));
    scroll->setWidgetResizable(true);
    scroll->setFrameShape(QFrame::NoFrame);
    scroll->setHorizontalScrollBarPolicy(Qt::ScrollBarAlwaysOff);
    scroll->setWidget(paramCard);
    scroll->setSizePolicy(QSizePolicy::Preferred, QSizePolicy::Expanding);
    scroll->setMinimumWidth(760);

    auto *logGroup = buildLogGroup();
    logGroup->setMinimumWidth(430);

    root->addWidget(scroll, 0);
    root->addWidget(logGroup, 1);

    setWindowTitle(QStringLiteral("ESP32-S3 视觉触发配置工具"));
    /* 高 DPI 下按逻辑像素布局：给足最小尺寸，避免控件被裁切 */
    setMinimumSize(1290, 720);
    resize(1330, 760);
}

QWidget *MainWindow::buildLogGroup() {
    auto *box = new QGroupBox(QStringLiteral("日志"));
    box->setObjectName(QStringLiteral("logGroup"));
    auto *column = new QVBoxLayout(box);
    column->setContentsMargins(10, 10, 10, 10);
    column->setSpacing(8);

    /* 顶部工具条：模式 + 清空 / 保存 */
    auto *bar = new QHBoxLayout();
    bar->setSpacing(8);

    bar->addWidget(new QLabel(QStringLiteral("模式")));
    m_modeCombo = new QComboBox();
    m_modeCombo->addItem(QStringLiteral("日志"), QStringLiteral("log"));
    m_modeCombo->addItem(QStringLiteral("全部"), QStringLiteral("all"));
    m_modeCombo->setMinimumWidth(96);
    bar->addWidget(m_modeCombo);

    bar->addStretch(1);

    m_pauseLogBtn = new QPushButton(QStringLiteral("暂停"));
    m_pauseLogBtn->setObjectName(QStringLiteral("pauseLogButton"));
    m_pauseLogBtn->setCheckable(true);
    bar->addWidget(m_pauseLogBtn);

    m_clearLogBtn = new QPushButton(QStringLiteral("清空"));
    m_saveLogBtn  = new QPushButton(QStringLiteral("保存"));
    bar->addWidget(m_clearLogBtn);
    bar->addWidget(m_saveLogBtn);

    column->addLayout(bar);

    /* 日志正文：保持深色底，独立圆角面板 */
    m_logEdit = new QPlainTextEdit();
    m_logEdit->setObjectName(QStringLiteral("logTextEdit"));
    m_logEdit->setReadOnly(true);
    m_logEdit->setMinimumHeight(150);
    column->addWidget(m_logEdit, 1);

    connect(m_pauseLogBtn, &QPushButton::toggled, this, [this](bool paused) {
        m_pauseLogBtn->setText(paused ? QStringLiteral("继续")
                                      : QStringLiteral("暂停"));
        if (paused) {
            /* 先把"已暂停"这条写进去，再真正停写 */
            logMessage(QStringLiteral("系统"), QStringLiteral("日志已暂停（数据仍在后台接收）"),
                       QStringLiteral("#F59E0B"));
            m_pausedLines = 0;
            m_logPaused = true;
        } else {
            const int skipped = m_pausedLines;
            m_pausedLines = 0;
            m_logPaused = false;
            logMessage(QStringLiteral("系统"),
                       QStringLiteral("日志已恢复%1")
                           .arg(skipped > 0 ? QStringLiteral("，暂停期间省略 %1 行").arg(skipped)
                                            : QString()),
                       QStringLiteral("#38BDF8"));
        }
    });

    connect(m_clearLogBtn, &QPushButton::clicked, this, [this] {
        m_logEdit->clear();
        m_pausedLines = 0;
    });

    connect(m_saveLogBtn, &QPushButton::clicked, this, [this] {
        const QString path = QFileDialog::getSaveFileName(
            this, QStringLiteral("保存日志"),
            QDir::homePath() + QStringLiteral("/esp32-s3-log.txt"),
            QStringLiteral("文本文件 (*.txt);;所有文件 (*)"));
        if (path.isEmpty()) return;
        QFile file(path);
        if (!file.open(QIODevice::WriteOnly | QIODevice::Text)) {
            logMessage(QStringLiteral("错误"),
                       QStringLiteral("日志保存失败: %1").arg(file.errorString()),
                       QStringLiteral("#F87171"));
            return;
        }
        QTextStream out(&file);
        out << m_logEdit->toPlainText();
        file.close();
        logMessage(QStringLiteral("系统"),
                   QStringLiteral("日志已保存: %1").arg(path),
                   QStringLiteral("#38BDF8"));
    });

    return box;
}

QWidget *MainWindow::buildConnectionRow() {
    auto *box = new QGroupBox(QStringLiteral("串口连接"));
    auto *row = new QHBoxLayout(box);

    row->addWidget(new QLabel(QStringLiteral("串口:")));
    m_portCombo = new QComboBox();
    m_portCombo->setEditable(false);
    m_portCombo->setSizeAdjustPolicy(QComboBox::AdjustToMinimumContentsLengthWithIcon);
    m_portCombo->setMinimumContentsLength(14);
    row->addWidget(m_portCombo, 2);

    row->addWidget(new QLabel(QStringLiteral("波特率:")));
    m_baudCombo = new QComboBox();
    m_baudCombo->addItem(QStringLiteral("115200"), 115200);
    m_baudCombo->setSizeAdjustPolicy(QComboBox::AdjustToMinimumContentsLengthWithIcon);
    m_baudCombo->setMinimumContentsLength(7);
    row->addWidget(m_baudCombo, 1);

    m_refreshBtn = new QPushButton(QStringLiteral("刷新"));
    connect(m_refreshBtn, &QPushButton::clicked, this, &MainWindow::refreshPorts);
    row->addWidget(m_refreshBtn);

    m_connectBtn = new QPushButton(QStringLiteral("连接"));
    m_connectBtn->setObjectName(QStringLiteral("primaryButton"));
    connect(m_connectBtn, &QPushButton::clicked, this, &MainWindow::onConnectClicked);
    row->addWidget(m_connectBtn);

    m_connBadge = new QLabel(QStringLiteral("未连接"));
    m_connBadge->setObjectName(QStringLiteral("badgeLabel"));
    setBadge(m_connBadge, false, QStringLiteral("未连接"));
    row->addWidget(m_connBadge);

    return box;
}

QWidget *MainWindow::buildConfigGroup() {
    auto *box = new QGroupBox(QStringLiteral("检测与触发配置"));
    auto *grid = new QGridLayout(box);
    grid->setColumnStretch(1, 1);
    grid->setColumnStretch(3, 1);

    m_detectCheck  = new QCheckBox(QStringLiteral("启用检测"));
    m_faceCheck    = new QCheckBox(QStringLiteral("人脸检测"));
    m_personCheck  = new QCheckBox(QStringLiteral("人体检测"));
    m_bleCheck     = new QCheckBox(QStringLiteral("蓝牙 HID 输出"));
    grid->addWidget(m_detectCheck, 0, 0);
    grid->addWidget(m_faceCheck, 0, 1);
    grid->addWidget(m_personCheck, 0, 2);
    grid->addWidget(m_bleCheck, 0, 3);

    /* 人脸阈值 / 人体阈值分开设置：两个模型分布不同，同一阈值会一边误检一边漏检 */
    grid->addWidget(new QLabel(QStringLiteral("人脸检测阈值:")), 1, 0);
    m_faceThr = new QDoubleSpinBox();
    m_faceThr->setRange(0.30, 0.95);
    m_faceThr->setSingleStep(0.05);
    m_faceThr->setDecimals(2);
    m_faceThr->setValue(0.55);
    grid->addWidget(m_faceThr, 1, 1);

    grid->addWidget(new QLabel(QStringLiteral("人体检测阈值:")), 1, 2);
    m_personThr = new QDoubleSpinBox();
    m_personThr->setRange(0.30, 0.95);
    m_personThr->setSingleStep(0.05);
    m_personThr->setDecimals(2);
    m_personThr->setValue(0.55);
    grid->addWidget(m_personThr, 1, 3);

    grid->addWidget(new QLabel(QStringLiteral("检测周期 (ms):")), 2, 0);
    m_periodSpin = new QSpinBox();
    m_periodSpin->setRange(50, 2000);
    m_periodSpin->setSingleStep(50);
    grid->addWidget(m_periodSpin, 2, 1);

    grid->addWidget(new QLabel(QStringLiteral("触发冷却 (ms):")), 2, 2);
    m_cooldownSpin = new QSpinBox();
    m_cooldownSpin->setRange(500, 60000);
    m_cooldownSpin->setSingleStep(500);
    grid->addWidget(m_cooldownSpin, 2, 3);

    grid->addWidget(new QLabel(QStringLiteral("日志打印频率 (ms):")), 3, 0);
    m_logSpin = new QSpinBox();
    m_logSpin->setRange(100, 1000);
    m_logSpin->setSingleStep(100);
    m_logSpin->setValue(500);
    grid->addWidget(m_logSpin, 3, 1);

    /* 命中确认次数：1.5s 窗口内累计到该次数才触发。1=最灵敏，2=默认，越大越稳 */
    grid->addWidget(new QLabel(QStringLiteral("命中确认次数:")), 3, 2);
    m_confirmSpin = new QSpinBox();
    m_confirmSpin->setRange(1, 5);
    m_confirmSpin->setSingleStep(1);
    m_confirmSpin->setValue(2);
    m_confirmSpin->setToolTip(QStringLiteral("1.5 秒内累计命中多少次才发按键；1=单帧即触发，越大越抗误检"));
    grid->addWidget(m_confirmSpin, 3, 3);

    grid->addWidget(new QLabel(QStringLiteral("命中动作:")), 4, 0);
    m_triggerCombo = new QComboBox();
    m_triggerCombo->addItem(QStringLiteral("Win+D 显示桌面"), QStringLiteral("win_d"));
    m_triggerCombo->addItem(QStringLiteral("Alt+Tab 切换窗口"), QStringLiteral("alt_tab"));
    m_triggerCombo->addItem(QStringLiteral("Win+L 锁定屏幕"), QStringLiteral("win_l"));
    m_triggerCombo->addItem(QStringLiteral("自定义快捷键"), QStringLiteral("custom"));
    m_triggerCombo->addItem(QStringLiteral("自定义文本（逐字符输出）"), QStringLiteral("text"));
    grid->addWidget(m_triggerCombo, 4, 1, 1, 3);

    /* 自定义动作：修饰键 + HID 键码，仅在选中"自定义快捷键"时可用 */
    grid->addWidget(new QLabel(QStringLiteral("自定义快捷键:")), 5, 0);
    m_customModCombo = new QComboBox();
    m_customModCombo->addItem(QStringLiteral("无修饰"), 0x00);
    m_customModCombo->addItem(QStringLiteral("Ctrl"), 0x01);
    m_customModCombo->addItem(QStringLiteral("Shift"), 0x02);
    m_customModCombo->addItem(QStringLiteral("Alt"), 0x04);
    m_customModCombo->addItem(QStringLiteral("Win"), 0x08);
    m_customModCombo->addItem(QStringLiteral("Ctrl+Shift"), 0x03);
    m_customModCombo->addItem(QStringLiteral("Ctrl+Alt"), 0x05);
    m_customModCombo->addItem(QStringLiteral("Win+Shift"), 0x0A);
    m_customModCombo->setCurrentIndex(m_customModCombo->findData(0x08));
    grid->addWidget(m_customModCombo, 5, 1);

    m_customKeyCombo = new QComboBox();
    addKeyOptions(m_customKeyCombo);
    m_customKeyCombo->setCurrentIndex(m_customKeyCombo->findData(0x07)); // 默认 D
    grid->addWidget(m_customKeyCombo, 5, 2);

    auto *hint = new QLabel(QStringLiteral("（选“自定义快捷键”时生效）"));
    hint->setObjectName(QStringLiteral("hintLabel"));
    grid->addWidget(hint, 5, 3);

    /* 自定义输出内容：命中后逐字符敲出，支持字母/数字/符号，不支持中文 */
    grid->addWidget(new QLabel(QStringLiteral("自定义输出内容:")), 6, 0);
    m_customTextEdit = new QLineEdit();
    m_customTextEdit->setPlaceholderText(
        QStringLiteral("例如 Hello World! 2026 —— 命中后逐字符键入（仅英文/数字/符号）"));
    m_customTextEdit->setMaxLength(63);
    grid->addWidget(m_customTextEdit, 6, 1, 1, 3);

    auto syncCustomEnabled = [this] {
        const QString t = m_triggerCombo->currentData().toString();
        const bool custom = t == QLatin1String("custom");
        const bool text = t == QLatin1String("text");
        m_customModCombo->setEnabled(custom);
        m_customKeyCombo->setEnabled(custom);
        m_customTextEdit->setEnabled(text);
    };
    connect(m_triggerCombo, QOverload<int>::of(&QComboBox::currentIndexChanged),
            this, [syncCustomEnabled](int) { syncCustomEnabled(); });
    syncCustomEnabled();

    return box;
}

/* 回落 AP 模式的热点参数：改了要"应用配置"，AP 模式下立即重启热点 */
QWidget *MainWindow::buildApGroup() {
    auto *box = new QGroupBox(QStringLiteral("热点（AP 回落模式）"));
    auto *grid = new QGridLayout(box);
    grid->setColumnStretch(1, 1);
    grid->setColumnStretch(3, 1);

    grid->addWidget(new QLabel(QStringLiteral("热点名称:")), 0, 0);
    m_apSsidEdit = new QLineEdit();
    m_apSsidEdit->setPlaceholderText(QStringLiteral("SerialLink-CAM（1~32 字节）"));
    m_apSsidEdit->setMaxLength(32);
    grid->addWidget(m_apSsidEdit, 0, 1);

    grid->addWidget(new QLabel(QStringLiteral("热点密码:")), 0, 2);
    m_apPassEdit = new QLineEdit();
    m_apPassEdit->setPlaceholderText(QStringLiteral("至少 8 位；留空=开放网络"));
    m_apPassEdit->setMaxLength(63);
    m_apPassEdit->setEchoMode(QLineEdit::Password);
    m_apPassEdit->setToolTip(QStringLiteral("8~63 位；留空为开放网络。改完点“应用配置”，AP 模式下热点会立即重启"));
    grid->addWidget(m_apPassEdit, 0, 3);

    /* 密码显示开关：核对到底有没有输错（含大小写、末尾多打的字符） */
    m_apPassToggle = new QPushButton(QStringLiteral("显示"));
    m_apPassToggle->setCheckable(true);
    m_apPassToggle->setFixedWidth(60);
    m_apPassToggle->setToolTip(QStringLiteral("切换显示热点密码，用来核对密码是否输错"));
    connect(m_apPassToggle, &QPushButton::toggled, this, [this](bool on) {
        m_apPassEdit->setEchoMode(on ? QLineEdit::Normal : QLineEdit::Password);
        m_apPassToggle->setText(on ? QStringLiteral("隐藏") : QStringLiteral("显示"));
    });
    grid->addWidget(m_apPassToggle, 0, 4);

    auto *hint = new QLabel(QStringLiteral("连不上路由器时板子才开热点（192.168.4.1）；是否连上路由器、拿到什么 IP，看下方“设备状态”的网络那一格。"));
    hint->setObjectName(QStringLiteral("hintLabel"));
    hint->setWordWrap(true);
    grid->addWidget(hint, 1, 0, 1, 5);

    return box;
}

/* 局域网地址：固定 IP + 域名。<br>
 * DHCP 拿到的地址会随路由器租约变化（现场就遇到过重启后从 .66 变成 .17），
 * 所以这里给了两条"地址不再变"的路子：填固定 IP，或者直接用域名访问。 */
QWidget *MainWindow::buildNetGroup() {
    auto *box = new QGroupBox(QStringLiteral("局域网地址（固定 IP / 域名）"));
    auto *grid = new QGridLayout(box);
    grid->setColumnStretch(1, 1);
    grid->setColumnStretch(3, 1);

    grid->addWidget(new QLabel(QStringLiteral("地址方式:")), 0, 0);
    m_netModeCombo = new QComboBox();
    m_netModeCombo->addItem(QStringLiteral("自动获取（DHCP，地址可能变）"), true);
    m_netModeCombo->addItem(QStringLiteral("固定 IP（断电重启也不变）"), false);
    m_netModeCombo->setToolTip(QStringLiteral("选固定 IP 后，下面的地址/掩码/网关会写进板子，重启也保持不变"));
    grid->addWidget(m_netModeCombo, 0, 1);

    grid->addWidget(new QLabel(QStringLiteral("域名:")), 0, 2);
    auto *hostRow = new QWidget();
    auto *hostLayout = new QHBoxLayout(hostRow);
    hostLayout->setContentsMargins(0, 0, 0, 0);
    m_mdnsHostEdit = new QLineEdit();
    m_mdnsHostEdit->setPlaceholderText(QStringLiteral("esp32cam"));
    m_mdnsHostEdit->setMaxLength(32);
    m_mdnsHostEdit->setToolTip(QStringLiteral("访问地址就是 http://<这里填的>.local/，与 IP 无关"));
    hostLayout->addWidget(m_mdnsHostEdit, 1);
    auto *suffix = new QLabel(QStringLiteral(".local"));
    suffix->setObjectName(QStringLiteral("hintLabel"));
    hostLayout->addWidget(suffix);
    grid->addWidget(hostRow, 0, 3);

    grid->addWidget(new QLabel(QStringLiteral("IP 地址:")), 1, 0);
    m_netIpEdit = new QLineEdit();
    m_netIpEdit->setPlaceholderText(QStringLiteral("192.168.124.50"));
    grid->addWidget(m_netIpEdit, 1, 1);

    grid->addWidget(new QLabel(QStringLiteral("子网掩码:")), 1, 2);
    m_netMaskEdit = new QLineEdit();
    m_netMaskEdit->setPlaceholderText(QStringLiteral("255.255.255.0"));
    grid->addWidget(m_netMaskEdit, 1, 3);

    grid->addWidget(new QLabel(QStringLiteral("网关:")), 2, 0);
    m_netGwEdit = new QLineEdit();
    m_netGwEdit->setPlaceholderText(QStringLiteral("192.168.124.1"));
    grid->addWidget(m_netGwEdit, 2, 1);

    grid->addWidget(new QLabel(QStringLiteral("DNS:")), 2, 2);
    m_netDnsEdit = new QLineEdit();
    m_netDnsEdit->setPlaceholderText(QStringLiteral("可留空"));
    grid->addWidget(m_netDnsEdit, 2, 3);

    auto *hint = new QLabel(QStringLiteral(
        "改完点“应用配置”，板子会立即按新地址重连一次。固定 IP 要和路由器同网段（网关一般是 x.x.x.1），"
        "填错会连不上，届时用串口改回“自动获取”。域名方式不依赖路由器，手机与没装代理的电脑可直接用 "
        "http://esp32cam.local/ ；若这台电脑装了代理/虚拟网卡拦截组播，请改用 IP，或在 hosts 里加一行 "
        "“192.168.124.50 esp32cam”。"));
    hint->setObjectName(QStringLiteral("hintLabel"));
    hint->setWordWrap(true);
    grid->addWidget(hint, 4, 0, 1, 5);

    /* 搜索设备：不知道板子这次拿到什么 IP 时，一条广播就能把它找出来 */
    auto *discRow = new QWidget();
    auto *discLayout = new QHBoxLayout(discRow);
    discLayout->setContentsMargins(0, 0, 0, 0);
    m_discoverBtn = new QPushButton(QStringLiteral("搜索设备"));
    m_discoverBtn->setToolTip(QStringLiteral("和板子连同一个热点/局域网时，点这里会自动广播搜索，"
                                             "找到后把地址填进来，不需要事先知道 IP"));
    discLayout->addWidget(m_discoverBtn);
    m_discoverLabel = new QLabel(QStringLiteral("不知道板子这次拿到什么 IP？点“搜索设备”，同一局域网内可直接找出来"));
    m_discoverLabel->setObjectName(QStringLiteral("hintLabel"));
    m_discoverLabel->setTextInteractionFlags(Qt::TextSelectableByMouse);
    m_discoverLabel->setWordWrap(true);
    discLayout->addWidget(m_discoverLabel, 1);
    grid->addWidget(discRow, 3, 0, 1, 5);
    connect(m_discoverBtn, &QPushButton::clicked, this, &MainWindow::discoverDevices);

    auto syncEnabled = [this]() {
        const bool dhcp = m_netModeCombo->currentData().toBool();
        for (QLineEdit *e : {m_netIpEdit, m_netMaskEdit, m_netGwEdit, m_netDnsEdit}) {
            if (e) e->setEnabled(!dhcp);
        }
    };
    connect(m_netModeCombo, QOverload<int>::of(&QComboBox::currentIndexChanged),
            this, [syncEnabled](int) { syncEnabled(); });
    syncEnabled();

    return box;
}

/* 常用按键 → HID 键码（USB HID Usage ID, Keyboard/Keypad page 0x07） */
void MainWindow::addKeyOptions(QComboBox *combo) {
    struct { const char *name; int code; } keys[] = {
        {"A", 0x04}, {"B", 0x05}, {"C", 0x06}, {"D", 0x07}, {"E", 0x08}, {"F", 0x09},
        {"G", 0x0A}, {"H", 0x0B}, {"I", 0x0C}, {"J", 0x0D}, {"K", 0x0E}, {"L", 0x0F},
        {"M", 0x10}, {"N", 0x11}, {"O", 0x12}, {"P", 0x13}, {"Q", 0x14}, {"R", 0x15},
        {"S", 0x16}, {"T", 0x17}, {"U", 0x18}, {"V", 0x19}, {"W", 0x1A}, {"X", 0x1B},
        {"Y", 0x1C}, {"Z", 0x1D},
        {"1", 0x1E}, {"2", 0x1F}, {"3", 0x20}, {"4", 0x21}, {"5", 0x22},
        {"6", 0x23}, {"7", 0x24}, {"8", 0x25}, {"9", 0x26}, {"0", 0x27},
        {"Enter", 0x28}, {"Esc", 0x29}, {"Backspace", 0x2A}, {"Tab", 0x2B},
        {"Space", 0x2C}, {"Delete", 0x4C}, {"Insert", 0x49},
        {"Home", 0x4A}, {"End", 0x4D}, {"PgUp", 0x4B}, {"PgDn", 0x4E},
        {"←", 0x50}, {"→", 0x4F}, {"↑", 0x52}, {"↓", 0x51},
        {"F1", 0x3A}, {"F2", 0x3B}, {"F3", 0x3C}, {"F4", 0x3D}, {"F5", 0x3E}, {"F6", 0x3F},
        {"F7", 0x40}, {"F8", 0x41}, {"F9", 0x42}, {"F10", 0x43}, {"F11", 0x44}, {"F12", 0x45},
    };
    for (const auto &k : keys) {
        combo->addItem(QString::fromUtf8(k.name), k.code);
    }
}

QWidget *MainWindow::buildButtonRow() {
    auto *row = new QWidget();
    auto *layout = new QHBoxLayout(row);
    layout->setContentsMargins(0, 0, 0, 0);

    m_getBtn = new QPushButton(QStringLiteral("读取配置"));
    m_getBtn->setObjectName(QStringLiteral("accentButton"));
    connect(m_getBtn, &QPushButton::clicked, this, &MainWindow::sendGet);

    m_setBtn = new QPushButton(QStringLiteral("应用配置"));
    m_setBtn->setObjectName(QStringLiteral("primaryButton"));
    connect(m_setBtn, &QPushButton::clicked, this, &MainWindow::sendSet);

    m_testBtn = new QPushButton(QStringLiteral("测试触发"));
    m_testBtn->setObjectName(QStringLiteral("accentButton"));
    connect(m_testBtn, &QPushButton::clicked, this, &MainWindow::sendTriggerTest);

    m_resetBtn = new QPushButton(QStringLiteral("恢复出厂"));
    m_resetBtn->setObjectName(QStringLiteral("dangerButton"));
    connect(m_resetBtn, &QPushButton::clicked, this, &MainWindow::sendFactoryReset);

    layout->addWidget(m_getBtn);
    layout->addWidget(m_setBtn);
    layout->addWidget(m_testBtn);
    layout->addWidget(m_resetBtn);
    layout->addStretch();
    return row;
}

QWidget *MainWindow::buildStatusGroup() {
    auto *box = new QGroupBox(QStringLiteral("设备状态"));
    auto *grid = new QGridLayout(box);

    m_bleConnBadge  = new QLabel(QStringLiteral("蓝牙 未连接"));
    m_blePairBadge  = new QLabel(QStringLiteral("未绑定"));
    m_netBadge      = new QLabel(QStringLiteral("网络: —"));
    m_ipBadge       = new QLabel(QStringLiteral("IP: —"));
    m_hostBadge     = new QLabel(QStringLiteral("域名: —"));
    m_rssiBadge     = new QLabel(QStringLiteral("信号: —"));
    m_faceCountBadge = new QLabel(QStringLiteral("人脸: 0"));
    m_personCountBadge = new QLabel(QStringLiteral("人体: 0"));
    m_faceScoreBadge = new QLabel(QStringLiteral("人脸分: -"));
    m_personScoreBadge = new QLabel(QStringLiteral("人体分: -"));
    m_heapBadge     = new QLabel(QStringLiteral("空闲堆: 0 KB"));
    m_psramBadge    = new QLabel(QStringLiteral("空闲 PSRAM: 0 KB"));
    m_uptimeBadge   = new QLabel(QStringLiteral("运行: 0 s"));

    for (QLabel *b : {m_bleConnBadge, m_blePairBadge, m_netBadge, m_ipBadge, m_hostBadge, m_rssiBadge,
                      m_faceCountBadge, m_personCountBadge,
                      m_faceScoreBadge, m_personScoreBadge, m_heapBadge, m_psramBadge, m_uptimeBadge}) {
        b->setObjectName(QStringLiteral("badgeLabel"));
    }
    m_netBadge->setTextInteractionFlags(Qt::TextSelectableByMouse);
    m_ipBadge->setTextInteractionFlags(Qt::TextSelectableByMouse);
    m_hostBadge->setTextInteractionFlags(Qt::TextSelectableByMouse);
    m_hostBadge->setToolTip(QStringLiteral("用域名访问，路由器重新分配 IP 也不影响（需 mDNS 支持）"));

    grid->addWidget(m_bleConnBadge, 0, 0);
    grid->addWidget(m_blePairBadge, 0, 1);
    grid->addWidget(m_netBadge, 0, 2);
    grid->addWidget(m_ipBadge, 0, 3);
    grid->addWidget(m_faceCountBadge, 1, 0);
    grid->addWidget(m_personCountBadge, 1, 1);
    grid->addWidget(m_faceScoreBadge, 1, 2);
    grid->addWidget(m_personScoreBadge, 1, 3);
    grid->addWidget(m_heapBadge, 2, 0);
    grid->addWidget(m_psramBadge, 2, 1);
    grid->addWidget(m_rssiBadge, 2, 2);
    grid->addWidget(m_uptimeBadge, 2, 3);
    grid->addWidget(m_hostBadge, 3, 0, 1, 4);

    /* 实时画面地址：设备连上 Wi-Fi 后由固件上报，点击链接直接用系统浏览器打开 */
    m_streamUrlLabel = new QLabel(QStringLiteral("实时画面: —"));
    m_streamUrlLabel->setObjectName(QStringLiteral("badgeLabel"));
    m_streamUrlLabel->setTextFormat(Qt::RichText);
    m_streamUrlLabel->setOpenExternalLinks(true);          /* 点链接走系统浏览器 */
    m_streamUrlLabel->setTextInteractionFlags(Qt::TextBrowserInteraction);
    m_streamUrlLabel->setWordWrap(true);

    m_openUrlBtn = new QPushButton(QStringLiteral("打开实时画面"));
    m_copyUrlBtn = new QPushButton(QStringLiteral("复制地址"));
    m_openUrlBtn->setEnabled(false);
    m_copyUrlBtn->setEnabled(false);
    m_openUrlBtn->setToolTip(QStringLiteral("用系统默认浏览器打开板子的推流页面"));
    m_copyUrlBtn->setToolTip(QStringLiteral("把地址复制到剪贴板，方便发给别人或手动粘贴"));
    connect(m_openUrlBtn, &QPushButton::clicked, this, [this] {
        if (!m_pageUrl.isEmpty()) QDesktopServices::openUrl(QUrl(m_pageUrl));
    });
    connect(m_copyUrlBtn, &QPushButton::clicked, this, [this] {
        if (m_pageUrl.isEmpty()) return;
        QApplication::clipboard()->setText(m_pageUrl);
        logMessage(QStringLiteral("网络"), QStringLiteral("已复制地址: %1").arg(m_pageUrl),
                   QStringLiteral("#38BDF8"));
    });

    auto *urlBtns = new QHBoxLayout();
    urlBtns->setContentsMargins(0, 0, 0, 0);
    urlBtns->addWidget(m_openUrlBtn);
    urlBtns->addWidget(m_copyUrlBtn);
    urlBtns->addStretch();

    grid->addWidget(m_streamUrlLabel, 4, 0, 1, 2);
    grid->addLayout(urlBtns, 4, 2, 1, 2);

    return box;
}

void MainWindow::clearStreamUrl() {
    m_pageUrl.clear();
    m_mjpegUrl.clear();
    m_hostUrl.clear();
    m_ipUrl.clear();
    if (m_streamUrlLabel) m_streamUrlLabel->setText(QStringLiteral("实时画面: —"));
    if (m_openUrlBtn) m_openUrlBtn->setEnabled(false);
    if (m_copyUrlBtn) m_copyUrlBtn->setEnabled(false);
}

/* 地址只会在 DHCP 续租/掉线重连/改配置时变化，值相同就不重复刷界面，避免每 500ms 重排一次。
 * 域名和 IP 都给出来：域名是"固定不变"的入口（推荐），IP 作为兜底（mDNS 不通时用）。 */
void MainWindow::updateStreamUrl(const QString &pageUrl, const QString &mjpegUrl,
                                 const QString &mode, const QString &ip,
                                 const QString &hostUrl) {
    const bool hasIp = !ip.isEmpty() && ip != QStringLiteral("0.0.0.0");
    if (hostUrl.isEmpty() && !hasIp) {
        clearStreamUrl();
        return;
    }
    const bool same = (hostUrl == m_hostUrl && pageUrl == m_ipUrl && m_openUrlBtn->isEnabled());
    m_mjpegUrl = mjpegUrl;
    m_hostUrl = hostUrl;
    m_ipUrl = pageUrl;
    if (same) return;

    /* 「打开/复制」优先给域名：IP 变了链接也不会失效 */
    m_pageUrl = hostUrl.isEmpty() ? pageUrl : hostUrl;
    const QString hint = (mode == QStringLiteral("AP"))
                             ? QStringLiteral("板子热点，电脑需先连该热点")
                             : QStringLiteral("与板子同一局域网");

    QString html;
    if (!hostUrl.isEmpty()) {
        html += QStringLiteral("<a href=\"%1\" style=\"color:#38BDF8;text-decoration:none\">%1</a>"
                               "　<span style=\"color:#94A3B8\">(域名，固定不变)</span>")
                    .arg(hostUrl);
    }
    if (hasIp) {
        if (!html.isEmpty()) html += QStringLiteral("　·　");
        html += QStringLiteral("<span style=\"color:#94A3B8\">IP </span>"
                               "<a href=\"http://%1/\" style=\"color:#94A3B8;text-decoration:none\">http://%1/</a>")
                    .arg(ip);
    }
    html += QStringLiteral("　<span style=\"color:#94A3B8\">(%1)</span>").arg(hint);

    m_streamUrlLabel->setText(QStringLiteral("实时画面: ") + html);
    m_openUrlBtn->setEnabled(true);
    m_copyUrlBtn->setEnabled(true);
    logMessage(QStringLiteral("网络"),
               QStringLiteral("实时画面地址: %1%2（%3）")
                   .arg(hostUrl.isEmpty() ? QString() : hostUrl + QStringLiteral("　"),
                        hasIp ? QStringLiteral("http://%1/").arg(ip) : QString(),
                        hint),
               QStringLiteral("#38BDF8"));
}

/* --------------------------- 局域网搜索设备 --------------------------- */

/* 板子这次拿到什么 IP 不用去路由器后台翻：向 UDP 8099 发一条广播 "VISION?"，
 * 板子回一条 JSON（ip / 域名 / SSID / 地址方式），找到后直接把地址填进来。
 * 用广播而不是 mDNS 组播，是因为不少路由器丢客户端之间的组播，装了代理 TUN 的电脑更是发不出去。 */
void MainWindow::discoverDevices() {
    if (!m_discoverBtn || !m_discoverLabel) return;

    logMessage(QStringLiteral("网络"), QStringLiteral("正在局域网内搜索设备（UDP 8099 广播）…"));
    m_discoverBtn->setEnabled(false);
    m_discoverLabel->setText(QStringLiteral("正在搜索…"));
    QApplication::setOverrideCursor(Qt::WaitCursor);

    QUdpSocket sock;
    QList<QJsonObject> found;
    QSet<QString> seen;

    if (!sock.bind(QHostAddress(QHostAddress::AnyIPv4), quint16(0))) {
        QApplication::restoreOverrideCursor();
        m_discoverBtn->setEnabled(true);
        m_discoverLabel->setText(QStringLiteral("搜索失败：无法创建 UDP 套接字"));
        logMessage(QStringLiteral("error"), QStringLiteral("搜索失败：%1").arg(sock.errorString()),
                   QStringLiteral("#E11D48"));
        return;
    }

    /* 受限广播 + 各网卡的子网广播，双保险 */
    const QByteArray req("VISION?");
    QSet<QString> targets{QStringLiteral("255.255.255.255")};
    for (const QNetworkInterface &iface : QNetworkInterface::allInterfaces()) {
        if (!(iface.flags().testFlag(QNetworkInterface::IsUp)) ||
            !(iface.flags().testFlag(QNetworkInterface::IsRunning))) {
            continue;
        }
        for (const QNetworkAddressEntry &entry : iface.addressEntries()) {
            if (entry.ip().protocol() != QAbstractSocket::IPv4Protocol) continue;
            const QHostAddress bcast = entry.broadcast();
            if (!bcast.isNull()) targets.insert(bcast.toString());
        }
    }
    for (const QString &t : targets) {
        sock.writeDatagram(req, QHostAddress(t), 8099);
    }

    QElapsedTimer timer;
    timer.start();
    while (timer.elapsed() < 2000) {
        if (!sock.waitForReadyRead(250)) {
            if (!found.isEmpty()) break;      /* 已经找到，不用等满 2 秒 */
            continue;
        }
        while (sock.hasPendingDatagrams()) {
            QByteArray buf;
            buf.resize(int(sock.pendingDatagramSize()));
            QHostAddress from;
            quint16 fromPort = 0;
            const qint64 n = sock.readDatagram(buf.data(), buf.size(), &from, &fromPort);
            if (n <= 0) continue;
            buf.truncate(int(n));
            const QJsonObject obj = QJsonDocument::fromJson(buf).object();
            if (obj.value(QStringLiteral("evt")).toString() != QStringLiteral("discover")) continue;
            const QString ip = obj.value(QStringLiteral("ip")).toString();
            if (ip.isEmpty() || seen.contains(ip)) continue;
            seen.insert(ip);
            found.append(obj);
        }
    }

    QApplication::restoreOverrideCursor();
    m_discoverBtn->setEnabled(true);

    if (found.isEmpty()) {
        m_discoverLabel->setText(QStringLiteral("没搜到设备：确认板子已连上同一个热点，且电脑也在该局域网"));
        logMessage(QStringLiteral("网络"),
                   QStringLiteral("没搜到设备（板子要先连上同一个热点/局域网；USB 插着也可以直接用串口读）"),
                   QStringLiteral("#F59E0B"));
        return;
    }

    auto describe = [](const QJsonObject &o) {
        const QString ip = o.value(QStringLiteral("ip")).toString();
        const QString host = o.value(QStringLiteral("host")).toString();
        const QString ssid = o.value(QStringLiteral("ssid")).toString();
        const bool dhcp = o.value(QStringLiteral("dhcp")).toBool(true);
        const bool ap = o.value(QStringLiteral("mode")).toString() == QStringLiteral("AP");
        return QStringLiteral("%1  ·  域名 %2  ·  %3  ·  %4")
            .arg(ip, host.isEmpty() ? QStringLiteral("—") : host,
                 ssid.isEmpty() ? QStringLiteral("(未连路由器)") : ssid,
                 ap ? QStringLiteral("热点") : (dhcp ? QStringLiteral("自动获取") : QStringLiteral("固定 IP")));
    };

    QJsonObject chosen = found.first();
    if (found.size() > 1) {
        QStringList items;
        for (const QJsonObject &o : found) items << describe(o);
        bool ok = false;
        const QString pick = QInputDialog::getItem(this, QStringLiteral("搜索设备"),
                                                   QStringLiteral("找到 %1 台设备，选择要使用的一台：").arg(found.size()),
                                                   items, 0, false, &ok);
        if (!ok) {
            m_discoverLabel->setText(QStringLiteral("已取消（找到 %1 台设备）").arg(found.size()));
            return;
        }
        chosen = found.at(items.indexOf(pick));
    }

    const QString ip = chosen.value(QStringLiteral("ip")).toString();
    const QString host = chosen.value(QStringLiteral("host")).toString();
    const QString ssid = chosen.value(QStringLiteral("ssid")).toString();
    const bool isAp = chosen.value(QStringLiteral("mode")).toString() == QStringLiteral("AP");
    const QString hostUrl = host.isEmpty() ? QString() : QStringLiteral("http://%1.local/").arg(host);
    const QString pageUrl = QStringLiteral("http://%1/").arg(ip);

    /* 地址填进界面：域名与实时画面链接直接可用 */
    if (host.isEmpty() == false) m_mdnsHostEdit->setText(host);
    if (m_netIpEdit->text().trimmed().isEmpty()) m_netIpEdit->setText(ip);
    updateStreamUrl(pageUrl, QStringLiteral("http://%1/stream").arg(ip),
                    isAp ? QStringLiteral("AP") : QStringLiteral("STA"), ip, hostUrl);
    m_pageUrl = pageUrl;

    /* 记住这台设备：没接串口时，「读取配置」「应用配置提示」都按网络通道走 */
    m_deviceIp = ip;
    m_settings.saveIp(ip);
    setConnectedUi(m_connected);

    m_discoverLabel->setText(QStringLiteral("已找到：%1").arg(describe(chosen)));
    logMessage(QStringLiteral("网络"),
               QStringLiteral("搜索到设备 %1（SSID %2，%3）→ %4%5")
                   .arg(ip, ssid.isEmpty() ? QStringLiteral("—") : ssid,
                        isAp ? QStringLiteral("热点模式") : QStringLiteral("已连路由器"),
                        hostUrl.isEmpty() ? QString() : hostUrl + QStringLiteral("　"),
                        pageUrl),
               QStringLiteral("#22C55E"));
    if (isAp) {
        logMessage(QStringLiteral("网络"),
                   QStringLiteral("板子现在是热点模式，电脑需要先连上它开的热点才能打开上面地址"),
                   QStringLiteral("#F59E0B"));
    }

    /* 搜到就顺手把配置读回来，省一次点击（没接串口时唯一能读到参数的途径） */
    if (!m_connected) {
        logMessage(QStringLiteral("网络"), QStringLiteral("搜到设备，自动读取它的配置…"));
        fetchConfigOverNetwork();
        startNetLog();      /* 顺便把设备日志接到日志框里 */
    }
}

/* ----------------------------- 连接控制 ----------------------------- */

void MainWindow::refreshPorts() {
    /* 记住用户当前选中的端口名 */
    const QString current = currentPortName();
    m_portCombo->clear();

    /* 蓝牙虚拟串口（"蓝牙链接上的标准串行"）排到最后：
     * 板子走 USB-Serial/JTAG，真实串口应优先出现在列表首位 */
    QList<QSerialPortInfo> infos = QSerialPortInfo::availablePorts();
    auto isVirtual = [](const QSerialPortInfo &i) {
        const QString d = i.description().toLower();
        return d.contains(QStringLiteral("蓝牙")) || d.contains(QStringLiteral("bluetooth"));
    };
    /* 明确像开发板的串口（USB-Serial/JTAG、CP210x、CH340/CH9102、FTDI）优先 */
    auto isBoard = [](const QSerialPortInfo &i) {
        const QString d = (i.description() + QLatin1Char(' ') + i.portName()).toLower();
        return d.contains(QStringLiteral("usb")) || d.contains(QStringLiteral("jtag")) ||
               d.contains(QStringLiteral("cp210")) || d.contains(QStringLiteral("ch340")) ||
               d.contains(QStringLiteral("ch9102")) || d.contains(QStringLiteral("ftdi")) ||
               d.contains(QStringLiteral("vendor"));
    };
    std::stable_sort(infos.begin(), infos.end(),
                     [&](const QSerialPortInfo &a, const QSerialPortInfo &b) {
                         const int va = isVirtual(a) ? 2 : (isBoard(a) ? 0 : 1);
                         const int vb = isVirtual(b) ? 2 : (isBoard(b) ? 0 : 1);
                         return va < vb;
                     });

    for (const QSerialPortInfo &info : infos) {
        const QString label = info.description().isEmpty()
            ? info.portName()
            : QStringLiteral("%1 (%2)").arg(info.portName(), info.description());
        m_portCombo->addItem(label, info.portName());
    }

    /* 选端口的优先级：上次用的端口 > 当前选中的端口 > 第一个开发板串口 */
    int idx = m_portCombo->findData(m_settings.lastPort());
    if (idx < 0 && !current.isEmpty()) idx = m_portCombo->findData(current);
    if (idx >= 0) {
        m_portCombo->setCurrentIndex(idx);
    } else if (m_portCombo->count() > 0) {
        m_portCombo->setCurrentIndex(0);
    }
}

/* 当前选中的端口名：下拉项优先用 data，手输文本退化为第一个空格前的部分。 */
QString MainWindow::currentPortName() const {
    const int idx = m_portCombo->currentIndex();
    if (idx >= 0) {
        const QString data = m_portCombo->itemData(idx).toString();
        if (!data.isEmpty() && m_portCombo->itemText(idx) == m_portCombo->currentText()) return data;
    }
    const QString text = m_portCombo->currentText().trimmed();
    const int sp = text.indexOf(QLatin1Char(' '));
    return sp > 0 ? text.left(sp) : text;
}

void MainWindow::onConnectClicked() {
    if (m_connected) {
        QMetaObject::invokeMethod(m_worker, "close", Qt::QueuedConnection);
        return;
    }

    SerialSettings settings;
    settings.portName = currentPortName();
    bool baudOk = false;
    const int baud = m_baudCombo->currentData().toInt(&baudOk);
    settings.baudRate = baudOk ? baud : 115200;
    if (settings.portName.isEmpty()) {
        logMessage("error", QStringLiteral("请选择有效的串口"), "#E11D48");
        return;
    }

    m_settings.savePort(settings.portName);
    m_settings.saveBaud(settings.baudRate);
    logMessage("info", QStringLiteral("正在连接 %1 @ %2 …").arg(settings.portName).arg(settings.baudRate));
    QMetaObject::invokeMethod(m_worker, "open", Qt::QueuedConnection,
                              Q_ARG(SerialSettings, settings));
}

void MainWindow::onWorkerOpened() {
    m_connected = true;
    setConnectedUi(true);
    logMessage("info", QStringLiteral("串口已打开，拉取设备配置…"), "#047857");
    sendGet();
}

void MainWindow::onWorkerFailed(const QString &message) {
    logMessage("error", message, "#E11D48");
    setConnectedUi(false);
    m_connected = false;
}

void MainWindow::onWorkerClosed() {
    m_connected = false;
    setConnectedUi(false);
    logMessage("info", QStringLiteral("串口已关闭"), "#64748B");
}

void MainWindow::setConnectedUi(bool connected) {
    m_connectBtn->setText(connected ? QStringLiteral("断开") : QStringLiteral("连接"));
    setBadge(m_connBadge, connected, connected ? QStringLiteral("已连接") : QStringLiteral("未连接"));
    m_portCombo->setEnabled(!connected);
    m_baudCombo->setEnabled(!connected);
    m_refreshBtn->setEnabled(!connected);
    const bool enabled = connected;
    /* 没接串口但已经搜到设备时，「读取配置」走 HTTP 也能用（只读） */
    const bool netReady = !m_deviceIp.isEmpty();
    m_getBtn->setEnabled(enabled || netReady);
    m_getBtn->setToolTip(connected
                             ? QStringLiteral("通过串口读取设备全部配置")
                             : (netReady ? QStringLiteral("通过局域网 http://%1/api/config 读取（只读）").arg(m_deviceIp)
                                         : QStringLiteral("先点「搜索设备」或接上串口")));
    m_setBtn->setEnabled(enabled);
    m_setBtn->setToolTip(connected ? QStringLiteral("把界面上的配置写入设备并保存到 NVS")
                                   : QStringLiteral("写配置需要串口连接（局域网接口目前只读）"));
    m_testBtn->setEnabled(enabled);
    m_resetBtn->setEnabled(enabled);
    if (!connected && !netReady) clearStreamUrl();   /* 掉线且没有网络地址时，旧流地址不再可用 */
    if (connected) {
        stopNetLog();      /* 串口日志更完整，网络轮询让路 */
    } else if (netReady) {
        startNetLog();
    }
}

/* ----------------------------- 协议收发 ----------------------------- */

void MainWindow::onLineReady(const QByteArray &line) {
    QJsonParseError err;
    const QJsonDocument doc = QJsonDocument::fromJson(line, &err);
    if (err.error != QJsonParseError::NoError || !doc.isObject()) {
        logMessage("raw", QString::fromUtf8(line).trimmed(), "#64748B");
        return;
    }

    const QJsonObject obj = doc.object();
    if (obj.contains(QStringLiteral("cmd"))) {
        handleReply(obj);
    } else if (obj.contains(QStringLiteral("evt"))) {
        const QString evt = obj.value(QStringLiteral("evt")).toString();
        if (evt == QStringLiteral("status")) handleStatusEvent(obj);
        else if (evt == QStringLiteral("hit")) handleHitEvent(obj);
    }
}

void MainWindow::handleReply(const QJsonObject &obj) {
    const QString cmd = obj.value(QStringLiteral("cmd")).toString();
    const bool ok = obj.value(QStringLiteral("ok")).toBool();
    const QString msg = obj.value(QStringLiteral("msg")).toString();

    if (cmd == QStringLiteral("get")) {
        if (obj.contains(QStringLiteral("config"))) fillConfig(obj.value(QStringLiteral("config")).toObject());
        if (obj.contains(QStringLiteral("status"))) fillStatus(obj.value(QStringLiteral("status")).toObject());
        logMessage("reply", QStringLiteral("get → %1 %2").arg(ok ? QStringLiteral("ok") : QStringLiteral("fail"), msg),
                   ok ? QStringLiteral("#047857") : QStringLiteral("#E11D48"));
    } else {
        logMessage("reply", QStringLiteral("%1 → %2 %3").arg(cmd, ok ? QStringLiteral("ok") : QStringLiteral("fail"), msg),
                   ok ? QStringLiteral("#047857") : QStringLiteral("#E11D48"));
    }
}

void MainWindow::handleStatusEvent(const QJsonObject &obj) {
    fillStatus(obj);

    /* 状态心跳里带上识别分值与当前阈值，便于判断“没触发”到底是没检测到还是没过阈值。
     * 新固件额外上报 raw_face_score / raw_person_score（未按阈值截断的最高分），
     * 优先用它，才能看到 0.42 这类“差一点”的真实数值；老固件自动退回 last_* 字段 */
    const double faceScore = obj.contains(QStringLiteral("raw_face_score"))
                                 ? obj.value(QStringLiteral("raw_face_score")).toDouble(0.0)
                                 : obj.value(QStringLiteral("last_face_score")).toDouble(0.0);
    const double personScore = obj.contains(QStringLiteral("raw_person_score"))
                                   ? obj.value(QStringLiteral("raw_person_score")).toDouble(0.0)
                                   : obj.value(QStringLiteral("last_person_score")).toDouble(0.0);
    /* 以设备侧实际生效的启停为准，界面勾选状态可能还没下发 */
    const bool faceOn = obj.contains(QStringLiteral("face_enable"))
                            ? obj.value(QStringLiteral("face_enable")).toBool(m_faceCheck->isChecked())
                            : m_faceCheck->isChecked();
    const bool personOn = obj.contains(QStringLiteral("person_enable"))
                              ? obj.value(QStringLiteral("person_enable")).toBool(m_personCheck->isChecked())
                              : m_personCheck->isChecked();
    /* 阈值以设备回传的实时值为准（界面输入框可能还没应用），避免"日志显示未达标却已触发"；
     * 新旧协议兼容：没有分阈值时退回总阈值 threshold */
    const double legacyThr = obj.contains(QStringLiteral("threshold"))
                                 ? obj.value(QStringLiteral("threshold")).toDouble(0.55)
                                 : 0.55;
    const double faceThr   = obj.contains(QStringLiteral("face_threshold"))
                                 ? obj.value(QStringLiteral("face_threshold")).toDouble(legacyThr)
                                 : legacyThr;
    const double personThr = obj.contains(QStringLiteral("person_threshold"))
                                 ? obj.value(QStringLiteral("person_threshold")).toDouble(legacyThr)
                                 : legacyThr;
    const bool   bleConn     = obj.value(QStringLiteral("ble_connected")).toBool(false);
    const bool   facePass    = faceOn   && faceScore   >= faceThr;
    const bool   personPass  = personOn && personScore >= personThr;
    const bool   pass        = facePass || personPass;

    /* 打印节奏完全由设备侧的"日志打印频率"决定：status 事件到了就打一条，
     * 不再做二次节流，否则用户把频率调到 100ms 也看不到更密的日志 */
    m_lastPass        = pass;
    m_lastFaceScore   = faceScore;
    m_lastPersonScore = personScore;

    QStringList parts;
    if (faceOn) {
        parts << QStringLiteral("人脸 %1 %2 (阈值 %3)")
                     .arg(faceScore, 0, 'f', 3)
                     .arg(faceScore >= faceThr ? QStringLiteral("达标") : QStringLiteral("未达标"))
                     .arg(faceThr, 0, 'f', 2);
    }
    if (personOn) {
        parts << QStringLiteral("人体 %1 %2 (阈值 %3)")
                     .arg(personScore, 0, 'f', 3)
                     .arg(personScore >= personThr ? QStringLiteral("达标") : QStringLiteral("未达标"))
                     .arg(personThr, 0, 'f', 2);
    }
    if (!faceOn && !personOn) parts << QStringLiteral("检测未启用");
    else if (!personOn && faceOn) parts << QStringLiteral("人体 未启用");
    else if (!faceOn && personOn) parts << QStringLiteral("人脸 未启用");
    /* armed=false：上一轮已触发、还没等到目标离开，此时即使达标也不会再发键，
     * 把它显示出来，避免"分数一直达标却没动作"的困惑；老固件没该字段时按 true 处理 */
    const bool armed = obj.contains(QStringLiteral("armed")) ? obj.value(QStringLiteral("armed")).toBool(true) : true;
    if (pass && !armed) parts << QStringLiteral("已触发·等目标离开");
    parts << (bleConn ? QStringLiteral("蓝牙已连接") : QStringLiteral("蓝牙未连接"));

    logMessage(QStringLiteral("状态"), parts.join(QStringLiteral(" | ")),
               pass ? QStringLiteral("#047857") : QStringLiteral("#94A3B8"));
}

void MainWindow::handleHitEvent(const QJsonObject &obj) {
    const QString kind = obj.value(QStringLiteral("kind")).toString();
    const double score = obj.value(QStringLiteral("score")).toDouble();
    const QString action = obj.value(QStringLiteral("action")).toString();
    const QJsonArray box = obj.value(QStringLiteral("box")).toArray();
    QStringList boxText;
    for (const QJsonValue &v : box) boxText << QString::number(v.toInt());
    const QJsonValue thrV = obj.value(QStringLiteral("threshold"));
    const QString thrText = thrV.isUndefined()
                                ? QString()
                                : QStringLiteral(" 阈值 %1").arg(thrV.toDouble(), 0, 'f', 2);
    logMessage(QStringLiteral("hit"),
               QStringLiteral("命中 [%1] 得分 %2%3 框 [%4] 动作 %5")
                   .arg(kind, QString::number(score, 'f', 2), thrText, boxText.join(", "), action),
               QStringLiteral("#F59E0B"));
}

void MainWindow::fillConfig(const QJsonObject &c) {
    m_detectCheck->setChecked(c.value(QStringLiteral("detect_enable")).toBool(true));
    m_faceCheck->setChecked(c.value(QStringLiteral("face_enable")).toBool(true));
    m_personCheck->setChecked(c.value(QStringLiteral("person_enable")).toBool(true));
    m_bleCheck->setChecked(c.value(QStringLiteral("ble_enable")).toBool(true));
    m_faceThr->setValue(c.value(QStringLiteral("face_threshold"))
                            .toDouble(c.value(QStringLiteral("threshold")).toDouble(0.55)));
    m_personThr->setValue(c.value(QStringLiteral("person_threshold"))
                              .toDouble(c.value(QStringLiteral("threshold")).toDouble(0.55)));
    m_periodSpin->setValue(c.value(QStringLiteral("period_ms")).toInt(500));
    m_cooldownSpin->setValue(c.value(QStringLiteral("cooldown_ms")).toInt(3000));
    if (m_logSpin) m_logSpin->setValue(c.value(QStringLiteral("log_ms")).toInt(500));
    if (m_confirmSpin) m_confirmSpin->setValue(c.value(QStringLiteral("confirm_count")).toInt(2));
    if (m_apSsidEdit && c.contains(QStringLiteral("ap_ssid")))
        m_apSsidEdit->setText(c.value(QStringLiteral("ap_ssid")).toString());
    if (m_apPassEdit && c.contains(QStringLiteral("ap_password")))
        m_apPassEdit->setText(c.value(QStringLiteral("ap_password")).toString());

    /* 网络：老固件没有这些键，保持界面现值不动 */
    if (c.contains(QStringLiteral("net_dhcp")) && m_netModeCombo) {
        const bool dhcp = c.value(QStringLiteral("net_dhcp")).toBool(true);
        const int ni = m_netModeCombo->findData(dhcp);
        if (ni >= 0) m_netModeCombo->setCurrentIndex(ni);
    }
    if (m_netIpEdit && c.contains(QStringLiteral("net_ip")))
        m_netIpEdit->setText(c.value(QStringLiteral("net_ip")).toString());
    if (m_netMaskEdit && c.contains(QStringLiteral("net_mask")))
        m_netMaskEdit->setText(c.value(QStringLiteral("net_mask")).toString());
    if (m_netGwEdit && c.contains(QStringLiteral("net_gw")))
        m_netGwEdit->setText(c.value(QStringLiteral("net_gw")).toString());
    if (m_netDnsEdit && c.contains(QStringLiteral("net_dns")))
        m_netDnsEdit->setText(c.value(QStringLiteral("net_dns")).toString());
    if (m_mdnsHostEdit && c.contains(QStringLiteral("mdns_host")))
        m_mdnsHostEdit->setText(c.value(QStringLiteral("mdns_host")).toString());

    const QString trigger = c.value(QStringLiteral("trigger")).toString(QStringLiteral("win_d"));
    const int idx = m_triggerCombo->findData(trigger);
    m_triggerCombo->setCurrentIndex(idx >= 0 ? idx : 0);

    /* 自定义动作的修饰键与键码回填 */
    if (c.contains(QStringLiteral("custom_mod")) && m_customModCombo) {
        const int mi = m_customModCombo->findData(c.value(QStringLiteral("custom_mod")).toInt());
        if (mi >= 0) m_customModCombo->setCurrentIndex(mi);
    }
    if (c.contains(QStringLiteral("custom_key")) && m_customKeyCombo) {
        const int ki = m_customKeyCombo->findData(c.value(QStringLiteral("custom_key")).toInt());
        if (ki >= 0) m_customKeyCombo->setCurrentIndex(ki);
    }
    if (c.contains(QStringLiteral("custom_text")) && m_customTextEdit) {
        m_customTextEdit->setText(c.value(QStringLiteral("custom_text")).toString());
    }

    QString actionText = trigger;
    if (trigger == QLatin1String("custom") && m_customModCombo && m_customKeyCombo) {
        actionText = QStringLiteral("自定义 %1+%2")
                         .arg(m_customModCombo->currentText(), m_customKeyCombo->currentText());
    } else if (trigger == QLatin1String("text")) {
        actionText = QStringLiteral("输出文本 \"%1\"")
                         .arg(m_customTextEdit ? m_customTextEdit->text() : QString());
    }

    logMessage(QStringLiteral("配置"),
               QStringLiteral("人脸阈值 %1 | 人体阈值 %2 | 周期 %3 ms | 冷却 %4 ms | 日志 %5 ms | 动作 %6 | 人脸 %7 人体 %8 蓝牙 %9")
                   .arg(m_faceThr->value(), 0, 'f', 2)
                   .arg(m_personThr->value(), 0, 'f', 2)
                   .arg(m_periodSpin->value())
                   .arg(m_cooldownSpin->value())
                   .arg(m_logSpin ? m_logSpin->value() : 0)
                   .arg(actionText)
                   .arg(m_faceCheck->isChecked() ? QStringLiteral("开") : QStringLiteral("关"),
                        m_personCheck->isChecked() ? QStringLiteral("开") : QStringLiteral("关"),
                        m_bleCheck->isChecked() ? QStringLiteral("开") : QStringLiteral("关")),
               QStringLiteral("#38BDF8"));
}

void MainWindow::fillStatus(const QJsonObject &st) {
    /* 网络与实时画面地址（老固件没有这些字段，保持显示"—"） */
    if (st.contains(QStringLiteral("page_url"))) {
        updateStreamUrl(st.value(QStringLiteral("page_url")).toString(),
                        st.value(QStringLiteral("mjpeg_url")).toString(),
                        st.value(QStringLiteral("net_mode")).toString(),
                        st.value(QStringLiteral("ip")).toString(),
                        st.value(QStringLiteral("page_host_url")).toString());
    }
    const int faceCount = st.value(QStringLiteral("face_count")).toInt(0);
    const int personCount = st.value(QStringLiteral("person_count")).toInt(0);
    const double faceScore = st.contains(QStringLiteral("raw_face_score"))
                                 ? st.value(QStringLiteral("raw_face_score")).toDouble(0.0)
                                 : st.value(QStringLiteral("last_face_score")).toDouble(0.0);
    const double personScore = st.contains(QStringLiteral("raw_person_score"))
                                   ? st.value(QStringLiteral("raw_person_score")).toDouble(0.0)
                                   : st.value(QStringLiteral("last_person_score")).toDouble(0.0);
    const bool faceOn = st.contains(QStringLiteral("face_enable"))
                            ? st.value(QStringLiteral("face_enable")).toBool(true)
                            : true;
    const bool personOn = st.contains(QStringLiteral("person_enable"))
                              ? st.value(QStringLiteral("person_enable")).toBool(true)
                              : true;
    const bool bleConnected = st.value(QStringLiteral("ble_connected")).toBool(false);
    const bool blePaired = st.value(QStringLiteral("ble_paired")).toBool(false);
    const qint64 freeHeap = st.value(QStringLiteral("free_heap")).toVariant().toLongLong();
    const qint64 freePsram = st.value(QStringLiteral("free_psram")).toVariant().toLongLong();
    const qint64 uptime = st.value(QStringLiteral("uptime_s")).toVariant().toLongLong();

    setBadge(m_bleConnBadge, bleConnected, bleConnected ? QStringLiteral("蓝牙 已连接") : QStringLiteral("蓝牙 未连接"));
    setBadge(m_blePairBadge, blePaired, blePaired ? QStringLiteral("已绑定") : QStringLiteral("未绑定"));

    /* ---- 网络：到底连没连上路由器 / 拿到什么 IP / 为什么没连上 ---- */
    auto styleBadge = [](QLabel *b, const QString &state, const QString &text, const QString &tip) {
        b->setText(text);
        b->setProperty("state", state);
        b->setToolTip(tip);
        b->style()->unpolish(b);
        b->style()->polish(b);
    };

    const QString wifiState = st.value(QStringLiteral("wifi_state")).toString();
    const QString wifiSsid  = st.value(QStringLiteral("wifi_ssid")).toString();
    const QString reason    = st.value(QStringLiteral("wifi_reason")).toString();
    const QString netMode   = st.value(QStringLiteral("net_mode")).toString();
    const QString ip        = st.value(QStringLiteral("ip")).toString();
    const int     rssi      = st.value(QStringLiteral("wifi_rssi")).toInt(0);

    /* 老固件没有 wifi_state，退回按 net_mode 判断 */
    const QString state = wifiState.isEmpty()
                              ? (netMode.compare(QStringLiteral("STA"), Qt::CaseInsensitive) == 0
                                     ? QStringLiteral("connected") : QStringLiteral("ap"))
                              : wifiState;
    const QString ssidText = wifiSsid.isEmpty() ? QStringLiteral("路由器") : wifiSsid;

    QString netText, netState, netTip, ipText, rssiText;
    if (state == QLatin1String("connected")) {
        netText  = QStringLiteral("网络: 已连上 WiFi");
        netState = QStringLiteral("on");
        netTip   = QStringLiteral("已连上 %1，电脑与板子在同一局域网即可直接访问").arg(ssidText);
        ipText   = QStringLiteral("IP: %1").arg(ip);
        if (rssi != 0) {
            const QString q = rssi > -55 ? QStringLiteral("强")
                            : rssi > -70 ? QStringLiteral("中") : QStringLiteral("弱");
            rssiText = QStringLiteral("信号: %1 dBm（%2）").arg(rssi).arg(q);
        } else {
            rssiText = QStringLiteral("信号: —");
        }
    } else if (state == QLatin1String("connecting")) {
        netText  = QStringLiteral("网络: 正在连接…");
        netState = QStringLiteral("warn");
        netTip   = QStringLiteral("正在连接 %1，最多等 20 秒").arg(ssidText);
        ipText   = QStringLiteral("IP: 等待分配");
        rssiText = QStringLiteral("信号: —");
    } else if (state == QLatin1String("failed")) {
        netText  = QStringLiteral("网络: 未连上路由器");
        netState = QStringLiteral("err");
        netTip   = reason.isEmpty() ? QStringLiteral("连接失败") : reason;
        ipText   = QStringLiteral("IP: %1（热点）").arg(ip);
        rssiText = QStringLiteral("信号: —");
    } else if (state == QLatin1String("disabled")) {
        netText  = QStringLiteral("网络: 未配置路由器");
        netState = QStringLiteral("off");
        netTip   = QStringLiteral("固件编译时没填路由器 SSID，板子直接开热点");
        ipText   = QStringLiteral("IP: %1（热点）").arg(ip);
        rssiText = QStringLiteral("信号: —");
    } else {   /* ap */
        netText  = QStringLiteral("网络: 热点模式");
        netState = QStringLiteral("warn");
        netTip   = QStringLiteral("板子开了热点，电脑需先连这个热点才能访问");
        ipText   = QStringLiteral("IP: %1（热点）").arg(ip);
        rssiText = QStringLiteral("信号: —");
    }

    styleBadge(m_netBadge, netState, netText, netTip);
    styleBadge(m_ipBadge, netState, ipText,
               ip.isEmpty() ? QStringLiteral("还没拿到地址") : ip);
    styleBadge(m_rssiBadge, QStringLiteral("off"), rssiText, QString());

    /* 域名：与 IP 不同，它不随路由器租约变化，是最稳的访问入口 */
    const QString host = st.value(QStringLiteral("host")).toString();
    const bool dhcp = st.value(QStringLiteral("net_dhcp")).toBool(true);
    if (host.isEmpty()) {
        styleBadge(m_hostBadge, QStringLiteral("off"), QStringLiteral("域名: —（固件不支持）"),
                   QStringLiteral("该固件没有域名上报，只能用 IP 访问"));
    } else {
        styleBadge(m_hostBadge, netState,
                   QStringLiteral("域名: http://%1.local/　%2")
                       .arg(host, dhcp ? QStringLiteral("(自动获取 IP)") : QStringLiteral("(固定 IP)")),
                   QStringLiteral("域名不随 IP 变化，浏览器/手机都能直接用这个地址打开画面"));
    }

    /* 状态变化时写一条日志，便于回溯"什么时候连上/断开、什么原因" */
    const QString netKey = state + QLatin1Char('|') + reason + QLatin1Char('|') + ip;
    if (netKey != m_lastNetState) {
        m_lastNetState = netKey;
        QString detail = netText;
        if (state == QLatin1String("connected")) {
            detail += QStringLiteral(" %1，IP %2").arg(ssidText, ip);
        } else if (state == QLatin1String("failed")) {
            detail += QStringLiteral(" %1：%2").arg(ssidText, reason.isEmpty() ? QStringLiteral("连接失败") : reason);
        } else if (state == QLatin1String("disabled")) {
            detail += QStringLiteral("（固件未配置 SSID）");
        }
        logMessage(QStringLiteral("网络"), detail,
                   state == QLatin1String("connected") ? QStringLiteral("#047857")
                 : state == QLatin1String("failed")    ? QStringLiteral("#B91C1C")
                                                       : QStringLiteral("#B45309"));
    }

    m_faceCountBadge->setText(QStringLiteral("人脸: %1").arg(faceCount));
    m_personCountBadge->setText(QStringLiteral("人体: %1").arg(personCount));
    m_faceScoreBadge->setText(faceOn ? QStringLiteral("人脸分: %1").arg(faceScore, 0, 'f', 3)
                                     : QStringLiteral("人脸分: 未启用"));
    m_personScoreBadge->setText(personOn ? QStringLiteral("人体分: %1").arg(personScore, 0, 'f', 3)
                                         : QStringLiteral("人体分: 未启用"));
    m_heapBadge->setText(QStringLiteral("空闲堆: %1 KB").arg(freeHeap / 1024));
    m_psramBadge->setText(QStringLiteral("空闲 PSRAM: %1 KB").arg(freePsram / 1024));
    m_uptimeBadge->setText(QStringLiteral("运行: %1 s").arg(uptime));
}

/* ----------------------------- 命令下发 ----------------------------- */

VisionConfig MainWindow::collectConfig() const {
    VisionConfig c;
    c.detectEnable = m_detectCheck->isChecked();
    c.faceEnable = m_faceCheck->isChecked();
    c.personEnable = m_personCheck->isChecked();
    c.bleEnable = m_bleCheck->isChecked();
    c.faceThreshold = m_faceThr->value();
    c.personThreshold = m_personThr->value();
    c.periodMs = m_periodSpin->value();
    c.cooldownMs = m_cooldownSpin->value();
    c.trigger = m_triggerCombo->currentData().toString();
    if (m_logSpin) c.logMs = m_logSpin->value();
    if (m_confirmSpin) c.confirmCount = m_confirmSpin->value();
    if (m_apSsidEdit) c.apSsid = m_apSsidEdit->text().trimmed();
    if (m_apPassEdit) c.apPassword = m_apPassEdit->text();
    if (m_netModeCombo) c.netDhcp = m_netModeCombo->currentData().toBool();
    if (m_netIpEdit) c.netIp = m_netIpEdit->text().trimmed();
    if (m_netMaskEdit) c.netMask = m_netMaskEdit->text().trimmed();
    if (m_netGwEdit) c.netGw = m_netGwEdit->text().trimmed();
    if (m_netDnsEdit) c.netDns = m_netDnsEdit->text().trimmed();
    if (m_mdnsHostEdit) c.mdnsHost = m_mdnsHostEdit->text().trimmed();
    if (m_customTextEdit) c.customText = m_customTextEdit->text();
    if (m_customModCombo) c.customMod = m_customModCombo->currentData().toInt();
    if (m_customKeyCombo) c.customKey = m_customKeyCombo->currentData().toInt();
    return c;
}

void MainWindow::sendGet() {
    /* 串口优先：能拿到 status（堆、运行时长、蓝牙）等网络接口没有的实时项 */
    if (m_connected) {
        m_worker->sendLine(QStringLiteral("{\"cmd\":\"get\"}"));
        return;
    }
    if (!m_deviceIp.isEmpty()) {
        fetchConfigOverNetwork();
        return;
    }
    /* 用户可能直接在「局域网地址」里手填了 IP */
    if (m_netIpEdit) {
        const QString manual = m_netIpEdit->text().trimmed();
        if (!manual.isEmpty()) {
            m_deviceIp = manual;
            m_settings.saveIp(manual);
            setConnectedUi(m_connected);
            fetchConfigOverNetwork();
            return;
        }
    }
    logMessage(QStringLiteral("error"),
               QStringLiteral("读取失败：既没连串口，也还没搜到设备。先点「搜索设备」或在「局域网地址」里填板子 IP"),
               QStringLiteral("#E11D48"));
}

/* ------------------- 网络日志：没接串口时拉 /api/logs ------------------- */

void MainWindow::startNetLog() {
    if (m_deviceIp.isEmpty() || m_connected) {
        return;
    }
    if (!m_netLogTimer) {
        m_netLogTimer = new QTimer(this);
        m_netLogTimer->setInterval(600);
        connect(m_netLogTimer, &QTimer::timeout, this, &MainWindow::pollNetLog);
    }
    if (m_netLogTimer->isActive()) {
        return;
    }
    m_netLogTimer->start();
    logMessage(QStringLiteral("网络"),
               QStringLiteral("已开启网络日志：每 600ms 从 %1 拉取设备打印（串口连上后自动切回串口）")
                   .arg(m_deviceIp),
               QStringLiteral("#38BDF8"));
    pollNetLog();      /* 先立刻拉一次，把最近的日志铺出来 */
}

void MainWindow::stopNetLog() {
    if (m_netLogTimer && m_netLogTimer->isActive()) {
        m_netLogTimer->stop();
        logMessage(QStringLiteral("网络"), QStringLiteral("网络日志已停止（改用串口日志）"),
                   QStringLiteral("#64748B"));
    }
}

void MainWindow::pollNetLog() {
    if (m_logPolling || m_deviceIp.isEmpty()) {
        return;
    }
    if (!m_logNam) m_logNam = new QNetworkAccessManager(this);
    m_logPolling = true;

    const QUrl url(QStringLiteral("http://%1/api/logs?since=%2").arg(m_deviceIp).arg(m_logSeq));
    QNetworkRequest req(url);
#if QT_VERSION >= QT_VERSION_CHECK(5, 15, 0)
    req.setTransferTimeout(2500);
#endif
    QNetworkReply *reply = m_logNam->get(req);

    connect(reply, &QNetworkReply::finished, this, [this, reply]() {
        reply->deleteLater();
        m_logPolling = false;
        if (reply->error() != QNetworkReply::NoError) {
            /* 设备离线/固件太老（没有 /api/logs）：停掉轮询，别每 600ms 刷一条错 */
            static int s_fail = 0;
            if (++s_fail >= 3) {
                s_fail = 0;
                if (m_netLogTimer) m_netLogTimer->stop();
                logMessage(QStringLiteral("error"),
                           QStringLiteral("网络日志已停止：%1（固件需 0.9.0 及以上才有 /api/logs）")
                               .arg(reply->errorString()),
                           QStringLiteral("#E11D48"));
            }
            return;
        }
        const QJsonObject obj = QJsonDocument::fromJson(reply->readAll()).object();
        const QJsonArray lines = obj.value(QStringLiteral("lines")).toArray();
        for (const QJsonValue &v : lines) {
            const QString t = v.toObject().value(QStringLiteral("t")).toString();
            if (!t.isEmpty()) {
                logMessage(QStringLiteral("设备"), t, QStringLiteral("#94A3B8"));
            }
        }
        const quint32 last = quint32(obj.value(QStringLiteral("last")).toDouble(0));
        if (last >= m_logSeq) {
            m_logSeq = last;
        }
    });
}

/* 局域网只读读配置：GET http://<ip>/api/config，字段与串口 get 回复的 config 子对象一致 */
void MainWindow::fetchConfigOverNetwork() {
    if (m_deviceIp.isEmpty()) return;
    if (m_busyNetGet) {
        logMessage(QStringLiteral("网络"), QStringLiteral("上一次网络读取还没结束，稍等一下"));
        return;
    }
    if (!m_nam) m_nam = new QNetworkAccessManager(this);

    QNetworkRequest req(QUrl(QStringLiteral("http://%1/api/config").arg(m_deviceIp)));
    req.setAttribute(QNetworkRequest::RedirectPolicyAttribute, QNetworkRequest::NoLessSafeRedirectPolicy);
#if QT_VERSION >= QT_VERSION_CHECK(5, 15, 0)
    req.setTransferTimeout(3000);
#endif
    QNetworkReply *reply = m_nam->get(req);
    m_busyNetGet = true;
    m_getBtn->setEnabled(false);
    logMessage(QStringLiteral("网络"),
               QStringLiteral("正在通过网络读取配置：%1").arg(req.url().toString()));

    connect(reply, &QNetworkReply::finished, this, [this, reply]() {
        reply->deleteLater();
        m_busyNetGet = false;
        setConnectedUi(m_connected);                 /* 恢复「读取配置」可用状态 */
        if (reply->error() != QNetworkReply::NoError) {
            logMessage(QStringLiteral("error"),
                       QStringLiteral("网络读取失败：%1（板子要在线且和电脑在同一局域网；写配置仍需串口）")
                           .arg(reply->errorString()),
                       QStringLiteral("#E11D48"));
            return;
        }
        const QByteArray data = reply->readAll();
        QJsonParseError err;
        const QJsonObject obj = QJsonDocument::fromJson(data, &err).object();
        if (err.error != QJsonParseError::NoError || obj.isEmpty()) {
            /* 老固件没有 /api/config，可能返回 404 页面 */
            logMessage(QStringLiteral("error"),
                       QStringLiteral("网络读取失败：设备没有返回配置（固件需 0.7.0 及以上，请在设备页确认 /api/config 可访问）"),
                       QStringLiteral("#E11D48"));
            return;
        }
        applyNetStatus(obj);
        fillConfig(obj);
        logMessage(QStringLiteral("reply"),
                   QStringLiteral("get（网络）→ ok 读取到 %1 项配置").arg(obj.size()),
                   QStringLiteral("#047857"));
        logMessage(QStringLiteral("网络"),
                   QStringLiteral("网络读取成功：只读；写配置（应用配置）需要串口连接"),
                   QStringLiteral("#22C55E"));
        if (obj.value(QStringLiteral("ap_has_password")).toBool(false)) {
            logMessage(QStringLiteral("网络"),
                       QStringLiteral("热点已设密码：密码明文不经过局域网返回（安全考虑），要核对请用串口读取"),
                       QStringLiteral("#F59E0B"));
        }
    });
}

/* 只有网络时也能把「设备状态」里的网络/IP/域名/信号刷新出来；
 * 蓝牙、堆、运行时长属于串口 status 专有，这里不动，避免显示成假的 0 */
void MainWindow::applyNetStatus(const QJsonObject &obj) {
    auto styleBadge = [](QLabel *b, const QString &state, const QString &text, const QString &tip) {
        if (!b) return;
        b->setText(text);
        b->setProperty("state", state);
        b->setToolTip(tip);
        b->style()->unpolish(b);
        b->style()->polish(b);
    };

    const QString ip = obj.value(QStringLiteral("ip")).toString(m_deviceIp);
    const QString host = obj.value(QStringLiteral("host")).toString();
    const QString ssid = obj.value(QStringLiteral("ssid")).toString();
    const int rssi = obj.value(QStringLiteral("rssi")).toInt(0);
    const bool dhcp = obj.value(QStringLiteral("net_dhcp")).toBool(true);
    const bool isAp = obj.value(QStringLiteral("mode")).toString().compare(QStringLiteral("AP"), Qt::CaseInsensitive) == 0;
    const QString hostUrl = host.isEmpty() ? QString() : QStringLiteral("http://%1.local/").arg(host);

    const QString pageUrl = obj.value(QStringLiteral("page_url")).toString(
        QStringLiteral("http://%1/").arg(ip));
    const QString mjpegUrl = obj.value(QStringLiteral("mjpeg_url")).toString(
        QStringLiteral("http://%1/stream").arg(ip));
    updateStreamUrl(pageUrl, mjpegUrl, isAp ? QStringLiteral("AP") : QStringLiteral("STA"), ip, hostUrl);

    if (isAp || ssid.isEmpty()) {
        styleBadge(m_netBadge, QStringLiteral("warn"), QStringLiteral("网络: 热点模式"),
                   QStringLiteral("板子在自己开热点（或没连上路由器），电脑直连它的热点即可访问"));
    } else {
        styleBadge(m_netBadge, QStringLiteral("on"), QStringLiteral("网络: 已连上 WiFi"),
                   QStringLiteral("已连上 %1（配置经局域网读取）").arg(ssid));
    }
    styleBadge(m_ipBadge, QStringLiteral("on"), QStringLiteral("IP: %1").arg(ip), ip);
    styleBadge(m_rssiBadge, rssi != 0 ? QStringLiteral("on") : QStringLiteral("off"),
               rssi != 0 ? QStringLiteral("信号: %1 dBm").arg(rssi) : QStringLiteral("信号: —"),
               QString());
    if (host.isEmpty()) {
        styleBadge(m_hostBadge, QStringLiteral("off"), QStringLiteral("域名: —（未设置）"),
                   QStringLiteral("在「局域网地址」里填一个域名并应用后即可用域名访问"));
    } else {
        styleBadge(m_hostBadge, QStringLiteral("on"),
                   QStringLiteral("域名: http://%1.local/　%2")
                       .arg(host, dhcp ? QStringLiteral("(自动获取 IP)") : QStringLiteral("(固定 IP)")),
                   QStringLiteral("域名不随 IP 变化，浏览器/手机都能直接用这个地址打开画面"));
    }

    /* 堆、PSRAM、运行时长只在串口 status 里上报；网络读取拿不到，
     * 明确标成"—（需串口）"，别让人误以为设备内存耗尽了 */
    const QString serialOnly = QStringLiteral("—（需串口）");
    auto markSerialOnly = [&styleBadge, &serialOnly](QLabel *b, const QString &label) {
        if (!b) return;
        styleBadge(b, QStringLiteral("off"), label + QStringLiteral(": ") + serialOnly,
                   QStringLiteral("该数值由串口状态心跳上报，局域网接口不提供"));
    };
    markSerialOnly(m_heapBadge, QStringLiteral("空闲堆"));
    markSerialOnly(m_psramBadge, QStringLiteral("空闲 PSRAM"));
    markSerialOnly(m_uptimeBadge, QStringLiteral("运行"));

    if (m_apPassEdit) {
        m_apPassEdit->setToolTip(QStringLiteral("热点密码明文只走串口；局域网接口只报\"是否已设密码\""));
        if (m_apPassEdit->text().isEmpty()) {
            m_apPassEdit->setPlaceholderText(obj.value(QStringLiteral("ap_has_password")).toBool(false)
                                                 ? QStringLiteral("已设密码（明文需串口读取）")
                                                 : QStringLiteral("当前无密码"));
        }
    }
}

void MainWindow::sendSet() {
    if (!m_connected) {
        logMessage(QStringLiteral("error"),
                   QStringLiteral("写配置需要串口连接：局域网接口目前只读（可读取全部参数），"
                                  "插上 USB 后点「连接」再应用"),
                   QStringLiteral("#E11D48"));
        return;
    }
    const VisionConfig c = collectConfig();
    QJsonObject root;
    root.insert(QStringLiteral("cmd"), QStringLiteral("set"));
    root.insert(QStringLiteral("detect_enable"), c.detectEnable);
    root.insert(QStringLiteral("face_enable"), c.faceEnable);
    root.insert(QStringLiteral("person_enable"), c.personEnable);
    root.insert(QStringLiteral("face_threshold"), c.faceThreshold);
    root.insert(QStringLiteral("person_threshold"), c.personThreshold);
    root.insert(QStringLiteral("period_ms"), c.periodMs);
    root.insert(QStringLiteral("cooldown_ms"), c.cooldownMs);
    root.insert(QStringLiteral("log_ms"), c.logMs);
    root.insert(QStringLiteral("confirm_count"), c.confirmCount);
    root.insert(QStringLiteral("ap_ssid"), c.apSsid);
    root.insert(QStringLiteral("ap_password"), c.apPassword);
    root.insert(QStringLiteral("ble_enable"), c.bleEnable);
    root.insert(QStringLiteral("trigger"), c.trigger);
    root.insert(QStringLiteral("custom_mod"), c.customMod);
    root.insert(QStringLiteral("custom_key"), c.customKey);
    root.insert(QStringLiteral("custom_text"), c.customText);
    root.insert(QStringLiteral("net_dhcp"), c.netDhcp);
    root.insert(QStringLiteral("net_ip"), c.netIp);
    root.insert(QStringLiteral("net_mask"), c.netMask);
    root.insert(QStringLiteral("net_gw"), c.netGw);
    root.insert(QStringLiteral("net_dns"), c.netDns);
    root.insert(QStringLiteral("mdns_host"), c.mdnsHost);
    if (!c.netDhcp) {
        logMessage(QStringLiteral("网络"),
                   QStringLiteral("正在把板子改成固定地址 %1（网关 %2），板子会断开重连，等几秒")
                       .arg(c.netIp, c.netGw),
                   QStringLiteral("#B45309"));
    }
    m_worker->sendLine(QString::fromUtf8(QJsonDocument(root).toJson(QJsonDocument::Compact)));
}

void MainWindow::sendTriggerTest() {
    if (!m_connected) return;
    m_worker->sendLine(QStringLiteral("{\"cmd\":\"trigger_test\"}"));
}

void MainWindow::sendFactoryReset() {
    if (!m_connected) return;
    m_worker->sendLine(QStringLiteral("{\"cmd\":\"factory_reset\"}"));
}

/* ----------------------------- 辅助 ----------------------------- */

void MainWindow::setBadge(QLabel *badge, bool on, const QString &text) {
    badge->setText(text);
    badge->setProperty("state", on ? QStringLiteral("on") : QStringLiteral("off"));
    badge->style()->unpolish(badge);
    badge->style()->polish(badge);
}

void MainWindow::logMessage(const QString &category, const QString &text, const QString &color) {
    if (!m_logEdit) return;

    /* 模式=日志：隐藏固件原始串口行；模式=全部：全部显示 */
    const bool isRaw = category.compare(QStringLiteral("raw"), Qt::CaseInsensitive) == 0;
    if (isRaw && m_modeCombo &&
        m_modeCombo->currentData().toString() == QLatin1String("log")) {
        return;
    }

    /* 暂停：数据照常解析（状态、命中判定都在跑），只是不再写入日志视图，
     * 恢复时补一条"省略了多少行"，避免刷屏时丢信息 */
    if (m_logPaused) {
        m_pausedLines++;
        return;
    }

    const QString ts = QDateTime::currentDateTime().toString(QStringLiteral("HH:mm:ss.zzz"));
    m_logEdit->appendHtml(QStringLiteral("<span style='color:#64748B'>[%1]</span> "
                                          "<span style='color:%2'>[%3]</span> "
                                          "<span style='color:#E2E8F0'>%4</span>")
                               .arg(ts, color, category, text.toHtmlEscaped()));
    if (m_logEdit->blockCount() > 5000) {
        QTextCursor cursor(m_logEdit->document());
        cursor.movePosition(QTextCursor::Start);
        cursor.select(QTextCursor::BlockUnderCursor);
        cursor.removeSelectedText();
        cursor.deleteChar();
    }
}
