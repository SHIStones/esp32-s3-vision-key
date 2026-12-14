/**
 * @file ble_hid_kbd.h
 * @brief BLE HID 键盘：把 ESP32-S3 模拟成蓝牙键盘，PC 配对后接收按键报告。
 *
 * 触发动作由 detect_task 在命中且通过冷却后调用；也可由上位机串口手动测试。
 * 底层走 esp_hid device（BLE 传输），报告为标准 8 字节引导键盘报告。
 */
#pragma once

#include <stdbool.h>
#include <esp_err.h>

#ifdef __cplusplus
extern "C" {
#endif

/** 初始化蓝牙控制器、GAP 与 HID 设备并开始广播。重复调用安全。 */
esp_err_t ble_hid_kbd_init(void);

/** 卸载 HID 设备与蓝牙栈。 */
void ble_hid_kbd_deinit(void);

/** 当前是否有 PC 连接（HID 链路已建立）。 */
bool ble_hid_kbd_is_connected(void);

/** 是否已绑定（bonding）。 */
bool ble_hid_kbd_is_paired(void);

/**
 * 按预设名发送一次按键（按下 → 延时 → 释放）。
 * @param preset CFG_TRIGGER_WIN_D / CFG_TRIGGER_ALT_TAB / CFG_TRIGGER_WIN_L /
 *               CFG_TRIGGER_CUSTOM / CFG_TRIGGER_TEXT
 * @return ESP_OK 已发出；ESP_ERR_INVALID_STATE 未连接；ESP_ERR_INVALID_ARG 预设非法
 */
esp_err_t ble_hid_kbd_send_preset(const char *preset);

/** 逐字符敲出 ASCII 文本（自定义输出内容）。 */
esp_err_t ble_hid_kbd_send_text(const char *text);

#ifdef __cplusplus
}
#endif
