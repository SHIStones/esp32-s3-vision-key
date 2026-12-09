#include "config_store.h"

#include <string.h>
#include "sdkconfig.h"
#include "esp_log.h"
#include "nvs_flash.h"
#include "nvs.h"
#include "freertos/FreeRTOS.h"
#include "freertos/semphr.h"

static const char *TAG = "config_store";

static app_config_t       s_cfg;
static SemaphoreHandle_t  s_lock = NULL;

static void cfg_set_defaults(app_config_t *c)
{
    c->detect_enable  = true;
    c->face_enable    = true;
    c->person_enable  = true;
    c->threshold      = 0.60f;
    c->face_threshold = 0.60f;
    c->person_threshold = 0.60f;
    c->period_ms      = 500;
    c->cooldown_ms    = 3000;
    c->log_ms         = 500;
    c->confirm_count  = 2;
    c->ble_enable     = true;
    c->custom_mod     = 0x08;   /* 左 Win */
    c->custom_key     = 0x07;   /* D */
    c->custom_text[0] = '\0';
    strncpy(c->trigger, CFG_TRIGGER_WIN_D, sizeof(c->trigger) - 1);
    c->trigger[sizeof(c->trigger) - 1] = '\0';
    /* 热点默认取 menuconfig 里的编译期默认值，之后可由上位机改并存 NVS */
    strncpy(c->ap_ssid, CONFIG_CAM_WIFI_SSID, sizeof(c->ap_ssid) - 1);
    c->ap_ssid[sizeof(c->ap_ssid) - 1] = '\0';
    strncpy(c->ap_password, CONFIG_CAM_WIFI_PASSWORD, sizeof(c->ap_password) - 1);
    c->ap_password[sizeof(c->ap_password) - 1] = '\0';
    /* 默认走 DHCP；静态地址只是"关掉 DHCP 后"的预填值，换成自己局域网的网段即可 */
    c->net_dhcp = true;
    snprintf(c->net_ip,   sizeof(c->net_ip),   "%s", "192.168.1.50");
    snprintf(c->net_mask, sizeof(c->net_mask), "%s", "255.255.255.0");
    snprintf(c->net_gw,   sizeof(c->net_gw),   "%s", "192.168.1.1");
    snprintf(c->net_dns,  sizeof(c->net_dns),  "%s", "223.5.5.5");
    snprintf(c->mdns_host, sizeof(c->mdns_host), "%s", "esp32cam");
}

/* 点分十进制 IPv4 校验（顺带拒绝越界和空串） */
static bool ip4_valid(const char *s)
{
    if (!s || s[0] == '\0') {
        return false;
    }
    int part = 0, digits = 0, val = 0, dots = 0;
    for (const char *p = s; ; ++p) {
        if (*p >= '0' && *p <= '9') {
            val = val * 10 + (*p - '0');
            if (++digits > 3 || val > 255) {
                return false;
            }
        } else if (*p == '.' || *p == '\0') {
            if (digits == 0) {
                return false;
            }
            part++;
            digits = 0;
            val = 0;
            if (*p == '\0') {
                break;
            }
            if (++dots > 3) {
                return false;
            }
        } else {
            return false;
        }
    }
    return part == 4;
}

/* mDNS 主机名：只允许字母数字和连字符，1~32 字节 */
static bool host_valid(const char *s)
{
    if (!s) {
        return false;
    }
    const size_t n = strlen(s);
    if (n < 1 || n > 32) {
        return false;
    }
    for (size_t i = 0; i < n; ++i) {
        const char c = s[i];
        const bool ok = (c >= 'a' && c <= 'z') || (c >= 'A' && c <= 'Z') ||
                        (c >= '0' && c <= '9') || c == '-';
        if (!ok) {
            return false;
        }
    }
    return true;
}

bool config_trigger_valid(const char *t)
{
    return t &&
           (strcmp(t, CFG_TRIGGER_WIN_D) == 0 ||
            strcmp(t, CFG_TRIGGER_ALT_TAB) == 0 ||
            strcmp(t, CFG_TRIGGER_WIN_L) == 0 ||
            strcmp(t, CFG_TRIGGER_CUSTOM) == 0 ||
            strcmp(t, CFG_TRIGGER_TEXT) == 0);
}

static void nvs_load(nvs_handle_t h, app_config_t *c)
{
    uint8_t  b;
    uint32_t u;
    char     s[16];

    if (nvs_get_u8(h, "detect_enable", &b) == ESP_OK) c->detect_enable = b;
    if (nvs_get_u8(h, "face_enable",   &b) == ESP_OK) c->face_enable   = b;
    if (nvs_get_u8(h, "person_enable",  &b) == ESP_OK) c->person_enable = b;
    if (nvs_get_u32(h, "threshold_m",   &u) == ESP_OK) c->threshold    = u / 1000.0f;
    /* 新旧 NVS 兼容：没有 face_thr_m / person_thr_m 时，双阈值继承旧的总阈值 */
    c->face_threshold = c->threshold;
    c->person_threshold = c->threshold;
    if (nvs_get_u32(h, "face_thr_m",   &u) == ESP_OK) c->face_threshold   = u / 1000.0f;
    if (nvs_get_u32(h, "person_thr_m", &u) == ESP_OK) c->person_threshold = u / 1000.0f;
    if (nvs_get_u32(h, "period_ms",    &u) == ESP_OK) c->period_ms      = u;
    if (nvs_get_u32(h, "cooldown_ms",  &u) == ESP_OK) c->cooldown_ms    = u;
    if (nvs_get_u32(h, "log_ms",       &u) == ESP_OK) c->log_ms         = u;
    if (nvs_get_u8(h, "confirm_cnt",   &b) == ESP_OK) c->confirm_count = b;
    if (nvs_get_u8(h, "ble_enable",    &b) == ESP_OK) c->ble_enable     = b;
    if (nvs_get_u8(h, "custom_mod",    &b) == ESP_OK) c->custom_mod     = b;
    if (nvs_get_u8(h, "custom_key",    &b) == ESP_OK) c->custom_key     = b;
    char     txt[64];
    size_t   tlen = sizeof(txt);
    if (nvs_get_str(h, "custom_text", txt, &tlen) == ESP_OK) {
        strncpy(c->custom_text, txt, sizeof(c->custom_text) - 1);
        c->custom_text[sizeof(c->custom_text) - 1] = '\0';
    }
    size_t slen = sizeof(s);
    if (nvs_get_str(h, "trigger", s, &slen) == ESP_OK) {
        strncpy(c->trigger, s, sizeof(c->trigger) - 1);
        c->trigger[sizeof(c->trigger) - 1] = '\0';
    }
    size_t alen = sizeof(c->ap_ssid);
    if (nvs_get_str(h, "ap_ssid", c->ap_ssid, &alen) != ESP_OK) {
        strncpy(c->ap_ssid, CONFIG_CAM_WIFI_SSID, sizeof(c->ap_ssid) - 1);
        c->ap_ssid[sizeof(c->ap_ssid) - 1] = '\0';
    }
    size_t plen = sizeof(c->ap_password);
    if (nvs_get_str(h, "ap_pass", c->ap_password, &plen) != ESP_OK) {
        strncpy(c->ap_password, CONFIG_CAM_WIFI_PASSWORD, sizeof(c->ap_password) - 1);
        c->ap_password[sizeof(c->ap_password) - 1] = '\0';
    }
    if (nvs_get_u8(h, "net_dhcp", &b) == ESP_OK) c->net_dhcp = b;
    char buf[33];
    size_t blen;
#define LOAD_STR(key, dst)                                     \
    do {                                                       \
        blen = sizeof(buf);                                    \
        if (nvs_get_str(h, key, buf, &blen) == ESP_OK) {        \
            size_t n = strlen(buf);                             \
            if (n >= sizeof(dst)) n = sizeof(dst) - 1;          \
            memcpy(dst, buf, n);                                \
            dst[n] = '\0';                                      \
        }                                                      \
    } while (0)
    LOAD_STR("net_ip",   c->net_ip);
    LOAD_STR("net_mask", c->net_mask);
    LOAD_STR("net_gw",   c->net_gw);
    LOAD_STR("net_dns",  c->net_dns);
    LOAD_STR("mdns_host", c->mdns_host);
#undef LOAD_STR
}

static void nvs_save(nvs_handle_t h, const app_config_t *c)
{
    nvs_set_u8 (h, "detect_enable", c->detect_enable);
    nvs_set_u8 (h, "face_enable",   c->face_enable);
    nvs_set_u8 (h, "person_enable", c->person_enable);
    nvs_set_u32(h, "threshold_m",   (uint32_t)(c->threshold * 1000 + 0.5f));
    nvs_set_u32(h, "face_thr_m",    (uint32_t)(c->face_threshold * 1000 + 0.5f));
    nvs_set_u32(h, "person_thr_m",  (uint32_t)(c->person_threshold * 1000 + 0.5f));
    nvs_set_u32(h, "period_ms",     c->period_ms);
    nvs_set_u32(h, "cooldown_ms",   c->cooldown_ms);
    nvs_set_u32(h, "log_ms",        c->log_ms);
    nvs_set_u8 (h, "confirm_cnt",   c->confirm_count);
    nvs_set_str(h, "ap_ssid",       c->ap_ssid);
    nvs_set_str(h, "ap_pass",       c->ap_password);
    nvs_set_u8 (h, "net_dhcp",      c->net_dhcp);
    nvs_set_str(h, "net_ip",        c->net_ip);
    nvs_set_str(h, "net_mask",      c->net_mask);
    nvs_set_str(h, "net_gw",        c->net_gw);
    nvs_set_str(h, "net_dns",       c->net_dns);
    nvs_set_str(h, "mdns_host",     c->mdns_host);
    nvs_set_u8 (h, "ble_enable",    c->ble_enable);
    nvs_set_u8 (h, "custom_mod",    c->custom_mod);
    nvs_set_u8 (h, "custom_key",    c->custom_key);
    nvs_set_str(h, "custom_text",   c->custom_text);
    nvs_set_str(h, "trigger",       c->trigger);
    nvs_commit(h);
}

int config_store_init(void)
{
    if (!s_lock) {
        s_lock = xSemaphoreCreateMutex();
    }
    cfg_set_defaults(&s_cfg);

    nvs_handle_t h;
    esp_err_t err = nvs_open(CFG_NVS_NAMESPACE, NVS_READONLY, &h);
    if (err == ESP_OK) {
        nvs_load(h, &s_cfg);
        nvs_close(h);
    } else {
        ESP_LOGW(TAG, "NVS 未初始化或无记录，使用默认配置 (%s)", esp_err_to_name(err));
    }

    /* 兜底：校验一次，非法值回退默认 */
    const char *msg = NULL;
    app_config_t tmp = s_cfg;
    if (!config_store_apply(&tmp, &msg)) {
        ESP_LOGW(TAG, "历史配置非法，回退默认: %s", msg);
        cfg_set_defaults(&s_cfg);
    }
    return ESP_OK;
}

void config_store_get(app_config_t *out)
{
    if (!out) return;
    xSemaphoreTake(s_lock, portMAX_DELAY);
    *out = s_cfg;
    xSemaphoreGive(s_lock);
}

bool config_store_apply(const app_config_t *new_cfg, const char **err_msg)
{
    static const char *reason = "";
    if (!new_cfg) {
        reason = "null config";
        if (err_msg) *err_msg = reason;
        return false;
    }

    app_config_t cand = *new_cfg;

    if (cand.face_threshold <= 0.f)   cand.face_threshold   = cand.threshold;
    if (cand.person_threshold <= 0.f) cand.person_threshold = cand.threshold;

    if (cand.threshold < 0.30f || cand.threshold > 0.95f) {
        reason = "threshold out of range [0.30,0.95]";
        if (err_msg) *err_msg = reason;
        return false;
    }
    if (cand.face_threshold < 0.30f || cand.face_threshold > 0.95f) {
        reason = "face_threshold out of range [0.30,0.95]";
        if (err_msg) *err_msg = reason;
        return false;
    }
    if (cand.person_threshold < 0.30f || cand.person_threshold > 0.95f) {
        reason = "person_threshold out of range [0.30,0.95]";
        if (err_msg) *err_msg = reason;
        return false;
    }
    if (cand.period_ms < 50 || cand.period_ms > 2000) {
        reason = "period_ms out of range [50,2000]";
        if (err_msg) *err_msg = reason;
        return false;
    }
    if (cand.cooldown_ms < 500 || cand.cooldown_ms > 60000) {
        reason = "cooldown_ms out of range [500,60000]";
        if (err_msg) *err_msg = reason;
        return false;
    }
    if (cand.log_ms < 100 || cand.log_ms > 1000) {
        reason = "log_ms out of range [100,1000]";
        if (err_msg) *err_msg = reason;
        return false;
    }
    if (cand.confirm_count < 1 || cand.confirm_count > 5) {
        reason = "confirm_count out of range [1,5]";
        if (err_msg) *err_msg = reason;
        return false;
    }
    /* 热点名称 1~32 字节，密码空（开放）或 8~63 字节 */
    cand.ap_ssid[sizeof(cand.ap_ssid) - 1] = '\0';
    cand.ap_password[sizeof(cand.ap_password) - 1] = '\0';
    const size_t ssid_len = strlen(cand.ap_ssid);
    const size_t pass_len = strlen(cand.ap_password);
    if (ssid_len < 1 || ssid_len > 32) {
        reason = "ap_ssid length out of range [1,32]";
        if (err_msg) *err_msg = reason;
        return false;
    }
    if (pass_len != 0 && (pass_len < 8 || pass_len > 63)) {
        reason = "ap_password length must be 0 or 8..63";
        if (err_msg) *err_msg = reason;
        return false;
    }
    if (!config_trigger_valid(cand.trigger)) {
        reason = "invalid trigger preset";
        if (err_msg) *err_msg = reason;
        return false;
    }
    /* 网络地址：DHCP 模式下不校验静态字段（可能是占位值），只校验域名 */
    if (!host_valid(cand.mdns_host)) {
        reason = "mdns_host must be 1..32 chars of [a-z0-9-]";
        if (err_msg) *err_msg = reason;
        return false;
    }
    if (!cand.net_dhcp) {
        if (!ip4_valid(cand.net_ip)) {
            reason = "net_ip must be a valid IPv4 address";
            if (err_msg) *err_msg = reason;
            return false;
        }
        if (!ip4_valid(cand.net_mask)) {
            reason = "net_mask must be a valid IPv4 address";
            if (err_msg) *err_msg = reason;
            return false;
        }
        if (!ip4_valid(cand.net_gw)) {
            reason = "net_gw must be a valid IPv4 address";
            if (err_msg) *err_msg = reason;
            return false;
        }
        /* 静态地址不能和网关撞、也不能落在 0/255 的广播位上 */
        if (strcmp(cand.net_ip, cand.net_gw) == 0) {
            reason = "net_ip must differ from net_gw";
            if (err_msg) *err_msg = reason;
            return false;
        }
        const char *last = strrchr(cand.net_ip, '.');
        if (last && (strcmp(last, ".0") == 0 || strcmp(last, ".255") == 0)) {
            reason = "net_ip must not end with .0 or .255";
            if (err_msg) *err_msg = reason;
            return false;
        }
    }
    if (cand.net_dns[0] != '\0' && !ip4_valid(cand.net_dns)) {
        reason = "net_dns must be empty or a valid IPv4 address";
        if (err_msg) *err_msg = reason;
        return false;
    }
    cand.custom_text[sizeof(cand.custom_text) - 1] = '\0';
    if (strcmp(cand.trigger, CFG_TRIGGER_TEXT) == 0 && cand.custom_text[0] == '\0') {
        reason = "custom_text is empty";
        if (err_msg) *err_msg = reason;
        return false;
    }

    /* 旧字段 threshold 跟随双阈值中的较低者，老上位机读到的值不会比实际更严 */

    cand.threshold = (cand.face_threshold < cand.person_threshold)
                         ? cand.face_threshold : cand.person_threshold;

    xSemaphoreTake(s_lock, portMAX_DELAY);
    s_cfg = cand;
    nvs_handle_t h;
    if (nvs_open(CFG_NVS_NAMESPACE, NVS_READWRITE, &h) == ESP_OK) {
        nvs_save(h, &s_cfg);
        nvs_close(h);
    } else {
        ESP_LOGE(TAG, "NVS 写入失败，配置仅在内存生效");
    }
    xSemaphoreGive(s_lock);
    return true;
}

void config_store_reset(void)
{
    nvs_handle_t h;
    if (nvs_open(CFG_NVS_NAMESPACE, NVS_READWRITE, &h) == ESP_OK) {
        nvs_erase_all(h);
        nvs_close(h);
    }
    xSemaphoreTake(s_lock, portMAX_DELAY);
    cfg_set_defaults(&s_cfg);
    if (nvs_open(CFG_NVS_NAMESPACE, NVS_READWRITE, &h) == ESP_OK) {
        nvs_save(h, &s_cfg);
        nvs_close(h);
    }
    xSemaphoreGive(s_lock);
    ESP_LOGI(TAG, "配置已恢复出厂默认");
}
