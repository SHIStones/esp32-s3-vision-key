/**
 * @file config_store.h
 * @brief 视觉触发配置的 NVS 持久化。
 *
 * 配置项与 docs/PROTOCOL.md 一一对应；所有取值在写入前做范围校验，
 * 缺省值见 config_defaults。重启后从 NVS 恢复，缺失键回退默认值。
 */
#pragma once

#include <stdbool.h>
#include <stdint.h>

#ifdef __cplusplus
extern "C" {
#endif

#define CFG_NVS_NAMESPACE   "camcfg"
#define CFG_TRIGGER_WIN_D   "win_d"
#define CFG_TRIGGER_ALT_TAB "alt_tab"
#define CFG_TRIGGER_WIN_L   "win_l"
#define CFG_TRIGGER_CUSTOM  "custom"
#define CFG_TRIGGER_TEXT    "text"

typedef struct {
    bool     detect_enable;
    bool     face_enable;
    bool     person_enable;
    float    threshold;      /* 0.30 ~ 0.95，兼容旧协议：作为双阈值的兜底值 */
    float    face_threshold; /* 0.30 ~ 0.95，人脸检测阈值 */
    float    person_threshold;/* 0.30 ~ 0.95，人体检测阈值 */
    uint32_t period_ms;      /* 50 ~ 2000 */
    uint32_t cooldown_ms;    /* 500 ~ 60000 */
    uint32_t log_ms;         /* 状态上报间隔 100 ~ 1000 */
    uint8_t  confirm_count;  /* 命中确认次数 1~5：窗口内累计到该次数才触发 */
    bool     ble_enable;
    char     trigger[16];     /* win_d / alt_tab / win_l / custom / text */
    uint8_t  custom_mod;      /* 自定义动作的修饰键位（bit0 Ctrl / bit1 Shift / bit2 Alt / bit3 GUI） */
    uint8_t  custom_key;      /* 自定义动作的 HID 键码 */
    char     custom_text[64]; /* 自定义输出内容：逐字符敲出（ASCII 可打印字符） */
    char     ap_ssid[33];     /* 回落 AP 模式的热点名称（1~32 字节） */
    char     ap_password[65]; /* 热点密码：空=开放网络，否则 8~63 字节 */
    /* 局域网寻址：默认 DHCP，路由器换了租约时 IP 会变；
     * 想"地址永远不变"就关掉 DHCP 填静态地址，或者直接用域名 http://<mdns_host>.local/ */
    bool     net_dhcp;        /* true=自动获取；false=用下面的静态地址 */
    char     net_ip[16];      /* 静态 IP，如 192.168.124.50 */
    char     net_mask[16];    /* 子网掩码，如 255.255.255.0 */
    char     net_gw[16];      /* 网关 */
    char     net_dns[16];     /* DNS（可留空） */
    char     mdns_host[33];   /* mDNS 主机名前缀：http://<mdns_host>.local/ */
} app_config_t;

/** 上电加载：NVS 读取，缺键补默认。返回 ESP_OK / 错误码。 */
int config_store_init(void);

/** 取当前配置副本（线程安全，只读副本返回）。 */
void config_store_get(app_config_t *out);

/**
 * 逐项校验并写入配置，通过项落 NVS。
 * @param new_cfg 待写入配置（未提供的字段沿用现值，调用方先 get 再改）
 * @param err_msg  校验失败时返回静态错误描述
 * @return true 全部接受；false 时 err_msg 指向原因，未接受的字段保持原值
 */
bool config_store_apply(const app_config_t *new_cfg, const char **err_msg);

/** 清空 NVS 命名空间并恢复默认值。 */
void config_store_reset(void);

/** 校验 trigger 字符串是否为合法预设。 */
bool config_trigger_valid(const char *trigger);

#ifdef __cplusplus
}
#endif
