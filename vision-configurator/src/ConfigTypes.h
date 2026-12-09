/**
 * @file ConfigTypes.h
 * @brief 上位机与固件之间共享的值对象：串口参数、检测配置、运行时状态。
 *
 * 字段与固件 NVS 配置及 docs/PROTOCOL.md 一一对应；只做纯数据持有，不访问串口。
 */
#pragma once

#include <QString>
#include <QMetaType>

/** 串口连接参数（默认 115200 8N1）。 */
struct SerialSettings {
    QString portName;            ///< Windows COM 名，如 COM3。
    qint32  baudRate = 115200;   ///< 波特率，固定 115200。
};

/** 固件可持久化的检测/触发配置。 */
struct VisionConfig {
    bool     detectEnable  = true;   ///< 检测任务总开关。
    bool     faceEnable     = true;   ///< 人脸检测开关。
    bool     personEnable   = true;   ///< 人体（行人）检测开关。
    double   faceThreshold  = 0.55;   ///< 人脸检测阈值 0.30~0.95。
    double   personThreshold = 0.55;  ///< 人体检测阈值 0.30~0.95。
    int      periodMs       = 500;    ///< 检测周期 50~2000 ms。
    int      cooldownMs     = 3000;   ///< 触发冷却 500~60000 ms。
    int      logMs          = 500;    ///< 日志/状态上报间隔 100~1000 ms。
    int      confirmCount   = 2;      ///< 命中确认次数 1~5：窗口内累计到该次数才触发。
    bool     bleEnable      = true;   ///< 蓝牙 HID 开关。
    QString  trigger        = QStringLiteral("win_d"); ///< win_d / alt_tab / win_l / custom / text。
    int      customMod      = 0x08;  ///< 自定义动作修饰键位（Ctrl1/Shift2/Alt4/GUI8）。
    int      customKey      = 0x07;  ///< 自定义动作 HID 键码（默认 D）。
    QString  customText;             ///< 自定义输出内容：命中后逐字符键入（ASCII）。
    QString  apSsid;                 ///< 回落 AP 模式的热点名称（1~32 字节）。
    QString  apPassword;             ///< 热点密码：空=开放网络，否则 8~63 字节。
    /* 局域网寻址：DHCP 拿的地址会随路由器租约变化，想固定就填静态地址；
     * 或者干脆用域名 http://<mdnsHost>.local/ 访问，IP 变了也不影响。 */
    bool     netDhcp       = true;   ///< true=DHCP 自动获取；false=用下面的静态地址。
    QString  netIp;                  ///< 静态 IP，如 192.168.124.50。
    QString  netMask;                ///< 子网掩码，如 255.255.255.0。
    QString  netGw;                  ///< 网关。
    QString  netDns;                 ///< DNS（可留空）。
    QString  mdnsHost = QStringLiteral("esp32cam"); ///< 域名前缀：http://<mdnsHost>.local/。
};

/** 固件上报的运行时状态（缺失字段保持默认）。 */
struct DeviceStatus {
    int      faceCount       = 0;
    int      personCount     = 0;
    double   lastFaceScore   = 0.0;
    double   lastPersonScore = 0.0;
    bool     bleConnected    = false;
    bool     blePaired       = false;
    qint64   freeHeap        = 0;
    qint64   freePsram       = 0;
    qint64   uptimeS        = 0;
};

Q_DECLARE_METATYPE(SerialSettings)
Q_DECLARE_METATYPE(VisionConfig)
Q_DECLARE_METATYPE(DeviceStatus)
