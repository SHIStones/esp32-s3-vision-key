/**
 * @file  status_led.c
 * @brief 板载指示灯驱动（IO5 状态灯 / IO6 触发灯）
 *
 * 原理图依据（SCH_Schematic1_2026-12-05.pdf P1）：
 *   IO5 -- R24 4.7k -- LED6 -- GND   "状态指示灯 500ms闪烁"
 *   IO6 -- R23 4.7k -- LED7 -- GND   "PWM输出 信号越强亮度越亮"
 * 两颗都是高电平点亮，这里用普通 GPIO 输出（不做 PWM），
 * 因为触发灯需要"闪一次"这种确定性动作。
 */

#include "status_led.h"

#include "freertos/FreeRTOS.h"
#include "freertos/task.h"
#include "driver/gpio.h"
#include "esp_log.h"

#ifndef CONFIG_CAM_LED_STATUS_GPIO
#define CONFIG_CAM_LED_STATUS_GPIO 5
#endif
#ifndef CONFIG_CAM_LED_TRIGGER_GPIO
#define CONFIG_CAM_LED_TRIGGER_GPIO 6
#endif

#define LED_STATUS_GPIO     CONFIG_CAM_LED_STATUS_GPIO
#define LED_TRIGGER_GPIO    CONFIG_CAM_LED_TRIGGER_GPIO
#define LED_HAS_STATUS      (LED_STATUS_GPIO >= 0)
#define LED_HAS_TRIGGER     (LED_TRIGGER_GPIO >= 0)
#define LED_BLINK_HALF_MS   250      /* 500ms 周期：亮 250 / 灭 250 */
#define LED_TRIGGER_MS      150      /* 触发后亮 150ms，肉眼能看清又不干扰 */

static const char *TAG = "status_led";

static volatile bool     s_net_up;
static volatile bool     s_flash_pending;
static volatile uint32_t s_trig_count;

static void led_task(void *arg)
{
    (void)arg;
    bool level = false;
    bool blink_phase = false;

    while (true) {
        if (s_flash_pending) {
            s_flash_pending = false;
            s_trig_count++;
#if LED_HAS_TRIGGER
            /* 触发灯亮一次；用延时保证宽度，任务周期 250ms 不会把它吃掉 */
            gpio_set_level(LED_TRIGGER_GPIO, 1);
            vTaskDelay(pdMS_TO_TICKS(LED_TRIGGER_MS));
            gpio_set_level(LED_TRIGGER_GPIO, 0);
#else
            (void)level;
#endif
            continue;
        }

        /* 状态灯：连上常亮，没连上 500ms 闪烁 */
        const bool want = s_net_up ? true : blink_phase;
        if (want != level) {
            level = want;
#if LED_HAS_STATUS
            gpio_set_level(LED_STATUS_GPIO, level ? 1 : 0);
#endif
        }
        blink_phase = s_net_up ? false : !blink_phase;
        vTaskDelay(pdMS_TO_TICKS(LED_BLINK_HALF_MS));
    }
}

void status_led_init(void)
{
    s_net_up = false;
    s_flash_pending = false;
    s_trig_count = 0;

    if (!LED_HAS_STATUS && !LED_HAS_TRIGGER) {
        ESP_LOGW(TAG, "两颗指示灯都被配置为 -1，指示灯功能关闭");
        return;
    }

    gpio_config_t io = {
        .pin_bit_mask = 0,
        .mode = GPIO_MODE_OUTPUT,
        .pull_up_en = GPIO_PULLUP_DISABLE,
        .pull_down_en = GPIO_PULLDOWN_DISABLE,
        .intr_type = GPIO_INTR_DISABLE,
    };
#if LED_HAS_STATUS
    io.pin_bit_mask |= (1ULL << LED_STATUS_GPIO);
#endif
#if LED_HAS_TRIGGER
    io.pin_bit_mask |= (1ULL << LED_TRIGGER_GPIO);
#endif
    ESP_ERROR_CHECK(gpio_config(&io));
#if LED_HAS_STATUS
    gpio_set_level(LED_STATUS_GPIO, 0);
#endif
#if LED_HAS_TRIGGER
    gpio_set_level(LED_TRIGGER_GPIO, 0);
#endif

    xTaskCreate(led_task, "status_led", 2560, NULL, 2, NULL);
    ESP_LOGI(TAG, "指示灯就绪: 状态灯=IO%d(未连网闪烁/连上常亮) 触发灯=IO%d(命中闪 %dms)",
             LED_STATUS_GPIO, LED_TRIGGER_GPIO, LED_TRIGGER_MS);
}

void status_led_set_network_up(bool up)
{
    if (s_net_up == up) {
        return;
    }
    s_net_up = up;
    ESP_LOGI(TAG, "状态灯: %s", up ? "常亮（已连上热点）" : "开始闪烁（未连上热点）");
}

bool status_led_network_up(void)
{
    return s_net_up;
}

void status_led_flash_trigger(void)
{
    s_flash_pending = true;
}

uint32_t status_led_trigger_count(void)
{
    return s_trig_count;
}

const char *status_led_state_text(void)
{
    return s_net_up ? "on" : "blink";
}