#include "serial_protocol.h"
#include "config_store.h"
#include "detect_task.h"
#include "ble_hid_kbd.h"
#include "stream_server.h"

#include "esp_log.h"
#include "esp_system.h"
#include "esp_heap_caps.h"
#include "esp_timer.h"
#include "cJSON.h"
#include "freertos/FreeRTOS.h"
#include "freertos/task.h"

#include <stdio.h>
#include <string.h>
#include <math.h>

#include "driver/usb_serial_jtag.h"

static const char *TAG = "serial_proto";

#define PROTO_LINE_MAX 512

static TaskHandle_t s_rx_task = NULL;
static TaskHandle_t s_status_task = NULL;
static bool s_prev_hit = false;

/* ----------------------------- JSON 输出 ----------------------------- */

static void emit_json(cJSON *root)
{
    char *s = cJSON_PrintUnformatted(root);
    if (s) {
        printf("%s\n", s);
        cJSON_free(s);
    }
    cJSON_Delete(root);
}

/* 阈值按两位小数输出，避免 0.600000023841858 这类浮点尾串。 */
static double threshold_rounded(float v)
{
    return (double)lroundf(v * 100.0f) / 100.0;
}

static void add_config(cJSON *root, const app_config_t *c)
{
    cJSON_AddBoolToObject(root, "detect_enable", c->detect_enable);
    cJSON_AddBoolToObject(root, "face_enable",   c->face_enable);
    cJSON_AddBoolToObject(root, "person_enable", c->person_enable);
    cJSON_AddNumberToObject(root, "threshold",   threshold_rounded(c->threshold));
    cJSON_AddNumberToObject(root, "face_threshold",   threshold_rounded(c->face_threshold));
    cJSON_AddNumberToObject(root, "person_threshold", threshold_rounded(c->person_threshold));
    cJSON_AddNumberToObject(root, "period_ms",   c->period_ms);
    cJSON_AddNumberToObject(root, "cooldown_ms", c->cooldown_ms);
    cJSON_AddNumberToObject(root, "log_ms",      c->log_ms);
    cJSON_AddNumberToObject(root, "confirm_count", c->confirm_count);
    cJSON_AddStringToObject(root, "ap_ssid",     c->ap_ssid);
    cJSON_AddStringToObject(root, "ap_password", c->ap_password);
    cJSON_AddBoolToObject(root, "ble_enable",   c->ble_enable);
    cJSON_AddStringToObject(root, "trigger",     c->trigger);
    cJSON_AddNumberToObject(root, "custom_mod",  c->custom_mod);
    cJSON_AddNumberToObject(root, "custom_key",  c->custom_key);
    cJSON_AddStringToObject(root, "custom_text", c->custom_text);
    cJSON_AddBoolToObject(root, "net_dhcp",   c->net_dhcp);
    cJSON_AddStringToObject(root, "net_ip",   c->net_ip);
    cJSON_AddStringToObject(root, "net_mask", c->net_mask);
    cJSON_AddStringToObject(root, "net_gw",   c->net_gw);
    cJSON_AddStringToObject(root, "net_dns",  c->net_dns);
    cJSON_AddStringToObject(root, "mdns_host", c->mdns_host);
}

static void add_status(cJSON *root, const detect_status_t *st)
{
    /* 一并回传设备当前生效的阈值：上位机据此判断"是否达标"，
     * 避免与界面输入框里的值不一致，出现"日志显示未达标却已触发" */
    app_config_t cfg;
    config_store_get(&cfg);
    cJSON_AddNumberToObject(root, "threshold",        threshold_rounded(cfg.threshold));
    cJSON_AddNumberToObject(root, "face_threshold",   threshold_rounded(cfg.face_threshold));
    cJSON_AddNumberToObject(root, "person_threshold", threshold_rounded(cfg.person_threshold));
    cJSON_AddNumberToObject(root, "face_count",       st->face_count);
    cJSON_AddNumberToObject(root, "person_count",     st->person_count);
    cJSON_AddNumberToObject(root, "last_face_score",  st->last_face_score);
    cJSON_AddNumberToObject(root, "last_person_score", st->last_person_score);
    /* raw_* ：未按阈值截断的最高分，用于上位机实时显示"离达标还差多少"；
     * 0 表示本帧模型没有任何候选。enable 标志让上位机区分"未启用"与"分数为 0" */
    cJSON_AddNumberToObject(root, "raw_face_score",   st->raw_face_score);
    cJSON_AddNumberToObject(root, "raw_person_score", st->raw_person_score);
    cJSON_AddBoolToObject(root,   "face_enable",      cfg.face_enable);
    cJSON_AddBoolToObject(root,   "person_enable",    cfg.person_enable);

    /* 网络与实时画面地址：上位机据此展示可点击的流地址，省得用户自己去路由器里翻 IP。
     IP 会随路由器租约变化，所以同时给一份域名（mDNS，形如 esp32cam.local），
     上位机优先展示域名，用户点哪个都能开。 */
    const char *ip = stream_server_get_ip();
    const char *host = stream_server_get_host();
    char url_page[48], url_mjpeg[48], url_snapshot[48];
    char url_page_host[64], url_mjpeg_host[64];
    snprintf(url_page,        sizeof(url_page),        "http://%s/", ip);
    snprintf(url_mjpeg,       sizeof(url_mjpeg),       "http://%s/stream", ip);
    snprintf(url_snapshot,    sizeof(url_snapshot),    "http://%s/snapshot", ip);
    snprintf(url_page_host,   sizeof(url_page_host),   "http://%s.local/", host);
    snprintf(url_mjpeg_host,  sizeof(url_mjpeg_host),  "http://%s.local/stream", host);
    cJSON_AddStringToObject(root, "net_mode",      stream_server_is_ap_mode() ? "AP" : "STA");
    cJSON_AddStringToObject(root, "ip",            ip);
    cJSON_AddStringToObject(root, "host",          host);
    cJSON_AddStringToObject(root, "page_host_url", url_page_host);
    cJSON_AddStringToObject(root, "mjpeg_host_url", url_mjpeg_host);
    cJSON_AddBoolToObject(root,   "net_dhcp",      cfg.net_dhcp);
    /* 连接状态：让上位机能直接回答"到底连没连上路由器、为什么没连上" */
    cJSON_AddStringToObject(root, "wifi_state",    stream_server_get_wifi_state());
    cJSON_AddStringToObject(root, "wifi_ssid",     stream_server_get_target_ssid());
    cJSON_AddNumberToObject(root, "wifi_rssi",     stream_server_get_rssi());
    cJSON_AddStringToObject(root, "wifi_reason",   stream_server_get_fail_reason());
    cJSON_AddStringToObject(root, "page_url",      url_page);
    cJSON_AddStringToObject(root, "mjpeg_url",     url_mjpeg);
    cJSON_AddStringToObject(root, "snapshot_url",  url_snapshot);
    cJSON_AddBoolToObject(root,   "ble_connected",    st->ble_connected);
    /* armed=false 表示刚触发过、还在等目标离开，此时再达标也不会发键 */
    cJSON_AddBoolToObject(root,   "armed",            st->armed);
    cJSON_AddBoolToObject(root,   "ble_paired",       ble_hid_kbd_is_paired());
    cJSON_AddNumberToObject(root, "free_heap",        esp_get_free_heap_size());
    cJSON_AddNumberToObject(root, "free_psram",
                            heap_caps_get_free_size(MALLOC_CAP_SPIRAM));
    cJSON_AddNumberToObject(root, "uptime_s",
                            (uint32_t)(esp_timer_get_time() / 1000000));
}

/* ----------------------------- 命令处理 ----------------------------- */

static void reply_ok(const char *cmd, const char *msg)
{
    cJSON *r = cJSON_CreateObject();
    cJSON_AddTrueToObject(r, "ok");
    cJSON_AddStringToObject(r, "cmd", cmd);
    if (msg) cJSON_AddStringToObject(r, "msg", msg);
    emit_json(r);
}

static void reply_err(const char *cmd, const char *msg)
{
    cJSON *r = cJSON_CreateObject();
    cJSON_AddFalseToObject(r, "ok");
    cJSON_AddStringToObject(r, "cmd", cmd);
    cJSON_AddStringToObject(r, "msg", msg ? msg : "error");
    emit_json(r);
}

static void handle_get(void)
{
    app_config_t cfg;
    detect_status_t st;
    config_store_get(&cfg);
    detect_get_status(&st);

    cJSON *r = cJSON_CreateObject();
    cJSON_AddTrueToObject(r, "ok");
    cJSON_AddStringToObject(r, "cmd", "get");
    cJSON *cj = cJSON_CreateObject(); add_config(cj, &cfg);
    cJSON_AddItemToObject(r, "config", cj);
    cJSON *sj = cJSON_CreateObject(); add_status(sj, &st);
    cJSON_AddItemToObject(r, "status", sj);
    emit_json(r);
}

static void handle_set(const cJSON *root)
{
    app_config_t cfg;
    config_store_get(&cfg);
    const bool old_ble = cfg.ble_enable;
    char old_ap_ssid[33];
    char old_ap_pass[65];
    strncpy(old_ap_ssid, cfg.ap_ssid, sizeof(old_ap_ssid) - 1);
    old_ap_ssid[sizeof(old_ap_ssid) - 1] = '\0';
    strncpy(old_ap_pass, cfg.ap_password, sizeof(old_ap_pass) - 1);
    old_ap_pass[sizeof(old_ap_pass) - 1] = '\0';

    cJSON *v;
    /* 网络相关改动要判断"是否变了"，变了就重连一次让新地址立刻生效 */
    const bool old_dhcp = cfg.net_dhcp;
    char old_net[5][16];
    snprintf(old_net[0], 16, "%s", cfg.net_ip);
    snprintf(old_net[1], 16, "%s", cfg.net_mask);
    snprintf(old_net[2], 16, "%s", cfg.net_gw);
    snprintf(old_net[3], 16, "%s", cfg.net_dns);
    char old_host[33];
    snprintf(old_host, sizeof(old_host), "%s", cfg.mdns_host);
    if ((v = cJSON_GetObjectItemCaseSensitive(root, "detect_enable")) && cJSON_IsBool(v))
        cfg.detect_enable = cJSON_IsTrue(v);
    if ((v = cJSON_GetObjectItemCaseSensitive(root, "face_enable")) && cJSON_IsBool(v))
        cfg.face_enable = cJSON_IsTrue(v);
    if ((v = cJSON_GetObjectItemCaseSensitive(root, "person_enable")) && cJSON_IsBool(v))
        cfg.person_enable = cJSON_IsTrue(v);
    if ((v = cJSON_GetObjectItemCaseSensitive(root, "threshold")) && cJSON_IsNumber(v)) {
        /* 兼容：老上位机只发 threshold 时，两个阈值一起改 */
        cfg.threshold = (float)v->valuedouble;
        cfg.face_threshold = cfg.threshold;
        cfg.person_threshold = cfg.threshold;
    }
    if ((v = cJSON_GetObjectItemCaseSensitive(root, "face_threshold")) && cJSON_IsNumber(v))
        cfg.face_threshold = (float)v->valuedouble;
    if ((v = cJSON_GetObjectItemCaseSensitive(root, "person_threshold")) && cJSON_IsNumber(v))
        cfg.person_threshold = (float)v->valuedouble;
    if ((v = cJSON_GetObjectItemCaseSensitive(root, "period_ms")) && cJSON_IsNumber(v))
        cfg.period_ms = (uint32_t)v->valuedouble;
    if ((v = cJSON_GetObjectItemCaseSensitive(root, "cooldown_ms")) && cJSON_IsNumber(v))
        cfg.cooldown_ms = (uint32_t)v->valuedouble;
    if ((v = cJSON_GetObjectItemCaseSensitive(root, "log_ms")) && cJSON_IsNumber(v))
        cfg.log_ms = (uint32_t)v->valuedouble;
    if ((v = cJSON_GetObjectItemCaseSensitive(root, "confirm_count")) && cJSON_IsNumber(v))
        cfg.confirm_count = (uint8_t)v->valuedouble;
    if ((v = cJSON_GetObjectItemCaseSensitive(root, "ap_ssid")) && cJSON_IsString(v)) {
        strncpy(cfg.ap_ssid, v->valuestring, sizeof(cfg.ap_ssid) - 1);
        cfg.ap_ssid[sizeof(cfg.ap_ssid) - 1] = '\0';
    }
    if ((v = cJSON_GetObjectItemCaseSensitive(root, "ap_password")) && cJSON_IsString(v)) {
        strncpy(cfg.ap_password, v->valuestring, sizeof(cfg.ap_password) - 1);
        cfg.ap_password[sizeof(cfg.ap_password) - 1] = '\0';
    }
    if ((v = cJSON_GetObjectItemCaseSensitive(root, "ble_enable")) && cJSON_IsBool(v))
        cfg.ble_enable = cJSON_IsTrue(v);
    if ((v = cJSON_GetObjectItemCaseSensitive(root, "net_dhcp")) && cJSON_IsBool(v))
        cfg.net_dhcp = cJSON_IsTrue(v);
    if ((v = cJSON_GetObjectItemCaseSensitive(root, "net_ip")) && cJSON_IsString(v)) {
        snprintf(cfg.net_ip, sizeof(cfg.net_ip), "%s", v->valuestring ? v->valuestring : "");
    }
    if ((v = cJSON_GetObjectItemCaseSensitive(root, "net_mask")) && cJSON_IsString(v)) {
        snprintf(cfg.net_mask, sizeof(cfg.net_mask), "%s", v->valuestring ? v->valuestring : "");
    }
    if ((v = cJSON_GetObjectItemCaseSensitive(root, "net_gw")) && cJSON_IsString(v)) {
        snprintf(cfg.net_gw, sizeof(cfg.net_gw), "%s", v->valuestring ? v->valuestring : "");
    }
    if ((v = cJSON_GetObjectItemCaseSensitive(root, "net_dns")) && cJSON_IsString(v)) {
        snprintf(cfg.net_dns, sizeof(cfg.net_dns), "%s", v->valuestring ? v->valuestring : "");
    }
    if ((v = cJSON_GetObjectItemCaseSensitive(root, "mdns_host")) && cJSON_IsString(v)) {
        snprintf(cfg.mdns_host, sizeof(cfg.mdns_host), "%s", v->valuestring ? v->valuestring : "");
    }
    if ((v = cJSON_GetObjectItemCaseSensitive(root, "trigger")) && cJSON_IsString(v)) {
        strncpy(cfg.trigger, v->valuestring, sizeof(cfg.trigger) - 1);
        cfg.trigger[sizeof(cfg.trigger) - 1] = '\0';
    }
    if ((v = cJSON_GetObjectItemCaseSensitive(root, "custom_mod")) && cJSON_IsNumber(v))
        cfg.custom_mod = (uint8_t)v->valuedouble;
    if ((v = cJSON_GetObjectItemCaseSensitive(root, "custom_key")) && cJSON_IsNumber(v))
        cfg.custom_key = (uint8_t)v->valuedouble;
    if ((v = cJSON_GetObjectItemCaseSensitive(root, "custom_text")) && cJSON_IsString(v)) {
        /* 只保留 ASCII 可打印字符：HID 键盘无法直接输入中文 */
        const char *src = v->valuestring ? v->valuestring : "";
        size_t o = 0;
        for (size_t i = 0; src[i] && o < sizeof(cfg.custom_text) - 1; ++i) {
            unsigned char ch = (unsigned char)src[i];
            if (ch >= 0x20 && ch <= 0x7E) cfg.custom_text[o++] = (char)ch;
        }
        cfg.custom_text[o] = '\0';
    }

    const char *err = NULL;
    if (config_store_apply(&cfg, &err)) {
        /* 热点名称/密码改了：AP 模式下立即按新参数重启热点（STA 模式不受影响） */
        if (strcmp(cfg.ap_ssid, old_ap_ssid) != 0 || strcmp(cfg.ap_password, old_ap_pass) != 0) {
            esp_err_t aerr = stream_server_apply_ap_config();
            if (aerr == ESP_ERR_INVALID_STATE) {
                ESP_LOGI(TAG, "当前是 STA 模式，新热点参数已保存，下次回落 AP 时生效");
            } else if (aerr != ESP_OK) {
                ESP_LOGW(TAG, "热点重启失败: %s", esp_err_to_name(aerr));
            }
        }
        /* 蓝牙开关运行期同步：开 → 初始化并广播；关 → 卸载 HID 设备。 */
        if (cfg.ble_enable && !old_ble) {
            esp_err_t bret = ble_hid_kbd_init();
            if (bret != ESP_OK) {
                ESP_LOGW(TAG, "BLE 运行期初始化失败: %s", esp_err_to_name(bret));
            }
        } else if (!cfg.ble_enable && old_ble) {
            ble_hid_kbd_deinit();
        }
        /* 网络参数变了：立刻按新地址重连一次（DHCP/静态切换、改 IP、改域名都走这里） */
        const bool net_changed = (cfg.net_dhcp != old_dhcp) ||
                                 strcmp(cfg.net_ip,   old_net[0]) != 0 ||
                                 strcmp(cfg.net_mask, old_net[1]) != 0 ||
                                 strcmp(cfg.net_gw,   old_net[2]) != 0 ||
                                 strcmp(cfg.net_dns,  old_net[3]) != 0 ||
                                 strcmp(cfg.mdns_host, old_host) != 0;
        if (net_changed) {
            esp_err_t nerr = stream_server_apply_net_config();
            if (nerr == ESP_ERR_INVALID_STATE) {
                ESP_LOGI(TAG, "当前是 AP 模式，新网络参数已保存，下次连路由器时生效");
            } else if (nerr != ESP_OK) {
                ESP_LOGW(TAG, "应用新网络参数失败: %s", esp_err_to_name(nerr));
            }
        }
        reply_ok("set", "applied");
    } else {
        reply_err("set", err ? err : "invalid config");
    }
}

static void dispatch(const char *line)
{
    cJSON *root = cJSON_Parse(line);
    if (!root) {
        /* 非 JSON 行（设备日志等）忽略。 */
        return;
    }
    cJSON *cmd = cJSON_GetObjectItemCaseSensitive(root, "cmd");
    if (!cmd || !cJSON_IsString(cmd)) {
        cJSON_Delete(root);
        return;
    }

    if (strcmp(cmd->valuestring, "get") == 0) {
        handle_get();
    } else if (strcmp(cmd->valuestring, "set") == 0) {
        handle_set(root);
    } else if (strcmp(cmd->valuestring, "trigger_test") == 0) {
        detect_trigger_test();
        reply_ok("trigger_test", "fired");
    } else if (strcmp(cmd->valuestring, "factory_reset") == 0) {
        config_store_reset();
        reply_ok("factory_reset", "defaults restored");
    } else {
        reply_err(cmd->valuestring, "unknown cmd");
    }
    cJSON_Delete(root);
}

/* ----------------------------- 任务 ----------------------------- */

static void rx_task(void *arg)
{
    static char line[PROTO_LINE_MAX];
    int idx = 0;
    uint8_t byte;

    while (true) {
        /* 输入直接走 USB-Serial-JTAG 驱动；控制台主口仍为 UART0，stdin 读不到 JTAG 上行数据。 */
        int n = usb_serial_jtag_read_bytes(&byte, 1, pdMS_TO_TICKS(20));
        if (n <= 0) {
            continue;
        }
        const char ch = (char)byte;
        if (ch == '\n' || ch == '\r') {
            if (idx > 0) {
                line[idx] = '\0';
                dispatch(line);
                idx = 0;
            }
        } else if (idx < PROTO_LINE_MAX - 1) {
            line[idx++] = ch;
        } else {
            idx = 0; /* 溢出丢弃 */
        }
    }
}

static void status_task(void *arg)
{
    uint32_t elapsed = 0;

    while (true) {
        /* 100ms 细粒度轮询：命中边沿能立刻抓到，status 按 log_ms 节流上报 */
        vTaskDelay(pdMS_TO_TICKS(100));
        elapsed += 100;

        detect_status_t st;
        detect_get_status(&st);

        /* 命中边沿：上一帧未命中、本帧命中则推 hit 事件 */
        if (st.last_hit && !s_prev_hit) {
            cJSON *h = cJSON_CreateObject();
            cJSON_AddStringToObject(h, "evt", "hit");
            cJSON_AddStringToObject(h, "kind", st.last_hit_kind);
            cJSON_AddNumberToObject(h, "score", st.last_hit_score);
            cJSON *box = cJSON_CreateArray();
            for (int i = 0; i < 4; ++i) cJSON_AddItemToArray(box, cJSON_CreateNumber(st.last_hit_box[i]));
            cJSON_AddItemToObject(h, "box", box);
            app_config_t cfg; config_store_get(&cfg);
            cJSON_AddStringToObject(h, "action", cfg.trigger);
            cJSON_AddNumberToObject(h, "threshold", threshold_rounded(st.last_hit_thresh));
            cJSON_AddNumberToObject(h, "face_threshold", threshold_rounded(cfg.face_threshold));
            cJSON_AddNumberToObject(h, "person_threshold", threshold_rounded(cfg.person_threshold));
            cJSON_AddNumberToObject(h, "ts", st.last_hit_ts);
            emit_json(h);
        }
        s_prev_hit = st.last_hit;

        app_config_t cfg;
        config_store_get(&cfg);
        const uint32_t interval = (cfg.log_ms >= 100 && cfg.log_ms <= 1000) ? cfg.log_ms : 500;
        if (elapsed < interval) continue;
        elapsed = 0;

        cJSON *r = cJSON_CreateObject();
        cJSON_AddStringToObject(r, "evt", "status");
        add_status(r, &st);
        emit_json(r);
    }
}

void serial_protocol_init(void)
{
    if (!usb_serial_jtag_is_driver_installed()) {
        usb_serial_jtag_driver_config_t usj_cfg = USB_SERIAL_JTAG_DRIVER_CONFIG_DEFAULT();
        if (usb_serial_jtag_driver_install(&usj_cfg) != ESP_OK) {
            ESP_LOGW(TAG, "USB-Serial-JTAG 驱动安装失败，串口输入不可用");
        }
    }
    if (!s_rx_task) {
        xTaskCreate(rx_task, "proto_rx", 4096, NULL, 5, &s_rx_task);
    }
    if (!s_status_task) {
        xTaskCreate(status_task, "proto_status", 4096, NULL, 4, &s_status_task);
    }
    ESP_LOGI(TAG, "串口协议就绪 (115200, JSON 行协议)");
}
