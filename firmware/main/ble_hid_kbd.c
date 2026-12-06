/**
 * @file ble_hid_kbd.c
 * @brief BLE HID 键盘实现（基于 esp_hid device，BLE 传输）。
 *
 * 依赖示例自带的 esp_hid_gap.c/.h（控制器/栈初始化与广播），报告描述符
 * 为标准 8 字节引导键盘报告。仅实现 BLE，不开经典蓝牙。
 */
#include "ble_hid_kbd.h"
#include "config_store.h"

#include <string.h>
#include "esp_log.h"
#include "esp_hidd.h"
#include "esp_hidd_gatts.h"
#include "esp_hid_gap.h"
#if CONFIG_BT_BLE_ENABLED
#include "esp_gatts_api.h"
#endif
#include "freertos/FreeRTOS.h"
#include "freertos/task.h"

static const char *TAG = "ble_hid_kbd";

#define HID_DEV_NAME      "ESP32-S3-Key"
#define HID_MANUFACTURER  "SHIStones"
#define HID_SERIAL        "0000000001"
#define HID_BATTERY_LEVEL 80

/* 标准 HID 修饰键位 */
#define MOD_LEFT_CTRL    0x01
#define MOD_LEFT_SHIFT    0x02
#define MOD_LEFT_ALT      0x04
#define MOD_LEFT_GUI      0x08

/* USB HID 键码 */
#define KEY_D             0x07
#define KEY_L             0x0F
#define KEY_TAB           0x2B

typedef struct {
    const char *name;
    uint8_t     mod;
    uint8_t     key;
} preset_t;

static const preset_t s_presets[] = {
    { CFG_TRIGGER_WIN_D,   MOD_LEFT_GUI, KEY_D   }, // Win+D 显示桌面
    { CFG_TRIGGER_ALT_TAB, MOD_LEFT_ALT, KEY_TAB }, // Alt+Tab 切换窗口
    { CFG_TRIGGER_WIN_L,   MOD_LEFT_GUI, KEY_L   }, // Win+L 锁定屏幕
};

/* 标准键盘报告描述符（Report ID 1）
 * 输入报告为 7 字节：[modifier, reserved, k1..k5]
 * 关键约束：Report Count(按键槽) 必须与「发送的字节数」严格一致。
 * Windows 按配对时缓存的描述符校验长度，长度不符的报文被静默丢弃（表现为"日志已发送但毫无反应"）。 */
static const unsigned char s_keyboard_report_map[] = {
    0x05, 0x01, 0x09, 0x06, 0xA1, 0x01, 0x85, 0x01,
    0x05, 0x07, 0x19, 0xE0, 0x29, 0xE7, 0x15, 0x00,
    0x25, 0x01, 0x75, 0x01, 0x95, 0x08, 0x81, 0x02,
    0x95, 0x01, 0x75, 0x08, 0x81, 0x03,
    0x95, 0x05, 0x75, 0x01, 0x05, 0x08, 0x19, 0x01,
    0x29, 0x05, 0x91, 0x02, 0x95, 0x01, 0x75, 0x03,
    0x91, 0x03,
    0x95, 0x05, 0x75, 0x08, 0x15, 0x00, 0x25, 0x65,
    0x05, 0x07, 0x19, 0x00, 0x29, 0x65, 0x81, 0x00,
    0xC0,
};

static esp_hid_raw_report_map_t s_report_maps[] = {
    { .data = s_keyboard_report_map, .len = sizeof(s_keyboard_report_map) },
};

static esp_hid_device_config_t s_config = {
    .vendor_id         = 0x16C0,
    .product_id       = 0x05DF,
    .version          = 0x0100,
    .device_name      = HID_DEV_NAME,
    .manufacturer_name = HID_MANUFACTURER,
    .serial_number    = HID_SERIAL,
    .report_maps      = s_report_maps,
    .report_maps_len  = 1,
};

static esp_hidd_dev_t *s_dev    = NULL;
static bool            s_inited = false;
static bool            s_connected = false;

/* esp_hid_gap.c 在 BLE 认证/绑定完成后回调本钩子；初版仅记录状态。 */
void ble_hid_task_start_up(void)
{
    ESP_LOGI(TAG, "BLE 认证/绑定完成");
}

static const preset_t *preset_lookup(const char *name)
{
    for (size_t i = 0; i < sizeof(s_presets) / sizeof(s_presets[0]); ++i) {
        if (strcmp(s_presets[i].name, name) == 0) return &s_presets[i];
    }
    return NULL;
}

static void on_hid_event(void *handler_args, esp_event_base_t base, int32_t id, void *event_data)
{
    esp_hidd_event_t event = (esp_hidd_event_t)id;
    switch (event) {
    case ESP_HIDD_START_EVENT:
        ESP_LOGI(TAG, "HID 栈启动，开始广播");
        esp_hid_ble_gap_adv_start();
        break;
    case ESP_HIDD_CONNECT_EVENT:
        s_connected = true;
        ESP_LOGI(TAG, "PC 已连接 HID 键盘");
        break;
    case ESP_HIDD_DISCONNECT_EVENT:
        s_connected = false;
        ESP_LOGI(TAG, "HID 断开，重新广播");
        esp_hid_ble_gap_adv_start();
        break;
    case ESP_HIDD_STOP_EVENT:
        s_connected = false;
        break;
    default:
        break;
    }
}

esp_err_t ble_hid_kbd_init(void)
{
    if (s_inited) return ESP_OK;

    esp_err_t ret = esp_hid_gap_init(HIDD_BLE_MODE);
    if (ret != ESP_OK) {
        ESP_LOGE(TAG, "gap init 失败: %s", esp_err_to_name(ret));
        return ret;
    }

    ret = esp_hid_ble_gap_adv_init(ESP_HID_APPEARANCE_KEYBOARD, s_config.device_name);
    if (ret != ESP_OK) {
        ESP_LOGE(TAG, "adv init 失败: %s", esp_err_to_name(ret));
        return ret;
    }

#if CONFIG_BT_BLE_ENABLED
    esp_ble_gatts_register_callback(esp_hidd_gatts_event_handler);
#endif

    ret = esp_hidd_dev_init(&s_config, ESP_HID_TRANSPORT_BLE, on_hid_event, &s_dev);
    if (ret != ESP_OK) {
        ESP_LOGE(TAG, "HID 设备初始化失败: %s", esp_err_to_name(ret));
        return ret;
    }
    esp_hidd_dev_battery_set(s_dev, HID_BATTERY_LEVEL);

    s_inited = true;
    ESP_LOGI(TAG, "BLE HID 键盘就绪，设备名: %s", s_config.device_name);
    return ESP_OK;
}

void ble_hid_kbd_deinit(void)
{
    if (s_dev) {
        esp_hidd_dev_deinit(s_dev);
        s_dev = NULL;
    }
    /* 拆除 GAP 层与蓝牙控制器，使后续重新 init 可走完整初始化流程。 */
    esp_hid_gap_deinit();
    s_inited = false;
    s_connected = false;
}

bool ble_hid_kbd_is_connected(void)
{
    if (!s_dev) return false;
    return esp_hidd_dev_connected(s_dev);
}

bool ble_hid_kbd_is_paired(void)
{
    /* 初版：绑定状态以连接态近似表示；SMP 加密完成后可在此细化。 */
    return ble_hid_kbd_is_connected();
}

/* 发送一份输入报告（7 字节，与描述符 Report Count 5 严格对应）。
 * 只发一次，避免主机侧收到重复按下导致按键被放大成连发。 */
static esp_err_t send_report(uint8_t *buf7)
{
    return esp_hidd_dev_input_set(s_dev, 0, 1, buf7, 7);
}

/* ASCII 可打印字符 → HID 键码 + 是否需要 Shift（美式键盘布局）。
 * BLE HID 只能输出按键，无法直接送中文，因此自定义文本限 ASCII。 */
static bool ascii_to_hid(char ch, uint8_t *key, bool *shift)
{
    *shift = false;
    if (ch >= 'a' && ch <= 'z') { *key = (uint8_t)(0x04 + (ch - 'a')); return true; }
    if (ch >= 'A' && ch <= 'Z') { *key = (uint8_t)(0x04 + (ch - 'A')); *shift = true; return true; }
    if (ch >= '1' && ch <= '9') { *key = (uint8_t)(0x1E + (ch - '1')); return true; }
    if (ch == '0') { *key = 0x27; return true; }
    switch (ch) {
    case ' ':  *key = 0x2C; return true;
    case '!':  *key = 0x1E; *shift = true; return true;
    case '@':  *key = 0x1F; *shift = true; return true;
    case '#':  *key = 0x20; *shift = true; return true;
    case '$':  *key = 0x21; *shift = true; return true;
    case '%':  *key = 0x22; *shift = true; return true;
    case '^':  *key = 0x23; *shift = true; return true;
    case '&':  *key = 0x24; *shift = true; return true;
    case '*':  *key = 0x25; *shift = true; return true;
    case '(':  *key = 0x26; *shift = true; return true;
    case ')':  *key = 0x27; *shift = true; return true;
    case '-':  *key = 0x2D; return true;
    case '_':  *key = 0x2D; *shift = true; return true;
    case '=':  *key = 0x2E; return true;
    case '+':  *key = 0x2E; *shift = true; return true;
    case '[':  *key = 0x2F; return true;
    case '{':  *key = 0x2F; *shift = true; return true;
    case ']':  *key = 0x30; return true;
    case '}':  *key = 0x30; *shift = true; return true;
    case '\\': *key = 0x31; return true;
    case '|':  *key = 0x31; *shift = true; return true;
    case ';':  *key = 0x33; return true;
    case ':':  *key = 0x33; *shift = true; return true;
    case '\'': *key = 0x34; return true;
    case '"':  *key = 0x34; *shift = true; return true;
    case '`':  *key = 0x35; return true;
    case '~':  *key = 0x35; *shift = true; return true;
    case ',':  *key = 0x36; return true;
    case '<':  *key = 0x36; *shift = true; return true;
    case '.':  *key = 0x37; return true;
    case '>':  *key = 0x37; *shift = true; return true;
    case '/':  *key = 0x38; return true;
    case '?':  *key = 0x38; *shift = true; return true;
    default:   return false;
    }
}

/* 逐字符敲出整串文本（每个字符按下→释放，间隔 ~30ms） */
esp_err_t ble_hid_kbd_send_text(const char *text)
{
    if (!s_inited || !s_dev) return ESP_ERR_INVALID_STATE;
    if (!ble_hid_kbd_is_connected()) return ESP_ERR_INVALID_STATE;
    if (!text || text[0] == '\0') {
        ESP_LOGW(TAG, "自定义文本为空，忽略");
        return ESP_ERR_INVALID_ARG;
    }

    int typed = 0;
    for (const char *p = text; *p && typed < 64; ++p) {
        uint8_t key = 0;
        bool    shift = false;
        if (!ascii_to_hid(*p, &key, &shift)) continue;

        uint8_t buf[7] = {0};
        buf[0] = shift ? MOD_LEFT_SHIFT : 0;
        buf[2] = key;
        esp_err_t ret = send_report(buf);
        if (ret != ESP_OK) return ret;
        vTaskDelay(12 / portTICK_PERIOD_MS);

        memset(buf, 0, sizeof(buf));
        send_report(buf);
        vTaskDelay(18 / portTICK_PERIOD_MS);
        typed++;
    }
    ESP_LOGI(TAG, "已输出文本 %d 个字符: %s", typed, text);
    return ESP_OK;
}

esp_err_t ble_hid_kbd_send_preset(const char *preset)
{
    if (!s_inited || !s_dev) return ESP_ERR_INVALID_STATE;
    if (!ble_hid_kbd_is_connected()) return ESP_ERR_INVALID_STATE;

    if (preset && strcmp(preset, CFG_TRIGGER_TEXT) == 0) {
        app_config_t cfg;
        config_store_get(&cfg);
        return ble_hid_kbd_send_text(cfg.custom_text);
    }

    uint8_t mod = 0, key = 0;
    if (preset && strcmp(preset, CFG_TRIGGER_CUSTOM) == 0) {
        /* 用户自定义动作：修饰键与 HID 键码由上位机下发并持久化在 NVS */
        app_config_t cfg;
        config_store_get(&cfg);
        mod = (uint8_t)(cfg.custom_mod & 0x0F);
        key = cfg.custom_key;
        if (key == 0) {
            ESP_LOGW(TAG, "自定义动作的键码为 0，忽略");
            return ESP_ERR_INVALID_ARG;
        }
    } else {
        const preset_t *p = preset_lookup(preset);
        if (!p) return ESP_ERR_INVALID_ARG;
        mod = p->mod;
        key = p->key;
    }

    uint8_t buf[7] = {0};
    buf[0] = mod;          /* 修饰键 */
    buf[2] = key;          /* 主键 */

    esp_err_t ret = send_report(buf);
    if (ret != ESP_OK) {
        ESP_LOGE(TAG, "按键按下报告发送失败: %s", esp_err_to_name(ret));
        return ret;
    }
    vTaskDelay(40 / portTICK_PERIOD_MS);

    memset(buf, 0, sizeof(buf));
    send_report(buf); /* 释放 */
    ESP_LOGI(TAG, "已发送按键: %s (mod=0x%02X key=0x%02X)", preset, mod, key);
    return ESP_OK;
}
