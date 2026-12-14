/**
 * @file  status_led.h
 * @brief 板载两颗指示灯的软件控制（原理图 P1：IO5 = 状态灯，IO6 = 触发灯）
 *
 * 行为约定（与用户约定一致）：
 *   - 状态灯（IO5）：还没连上热点时 500ms 周期闪烁（亮 250ms / 灭 250ms）；
 *                    连上热点并拿到 IP 后常亮。
 *   - 触发灯（IO6）：平时灭，检测命中并成功发出按键/文本后亮一次（默认 150ms）。
 */

#pragma once

#include <stdbool.h>
#include <stdint.h>

#ifdef __cplusplus
extern "C" {
#endif

/** 初始化两颗灯并启动驱动任务（app_main 里尽早调用） */
void status_led_init(void);

/** 网络状态变化：true=已连上路由器（常亮），false=未连上（闪烁） */
void status_led_set_network_up(bool up);

/** 当前是否处于"已连上"状态 */
bool status_led_network_up(void);

/** 触发一次指示灯闪烁（默认 150ms，非阻塞） */
void status_led_flash_trigger(void);

/** 累计触发闪灯次数，供 /api/info 与自检查看 */
uint32_t status_led_trigger_count(void);

/** 当前状态灯描述："常亮" / "闪烁"，供 /api/info 上报 */
const char *status_led_state_text(void);

#ifdef __cplusplus
}
#endif