/**
 * @file  main.c
 * @brief ESP32-S3-WROOM-1-N16R8 + OV2640 图像采集示例
 *
 * 流程:
 *   1. NVS 初始化
 *   2. camera_init()  -> SCCB 探测 OV2640 / 配置 DVP / 开始硬件 JPEG 采集
 *   3. 上电自检: 抓 N 帧, 校验 JPEG 的 SOI(FF D8) / EOI(FF D9)
 *   4. 启动 Wi-Fi AP + HTTP 服务 ( /  /stream  /snapshot  /api/info )
 *   5. 主循环每 10s 打印一次帧率与帧长
 */

#include <string.h>
#include <stdio.h>
#include "sdkconfig.h"
#include "freertos/FreeRTOS.h"
#include "freertos/task.h"
#include "esp_log.h"
#include "esp_err.h"
#include "esp_timer.h"
#include "esp_idf_version.h"
#include "nvs_flash.h"

#include "camera_pins.h"
#include "camera.h"
#include "stream_server.h"
#include "config_store.h"
#include "serial_protocol.h"
#include "ble_hid_kbd.h"
#include "detect_task.h"
#include "status_led.h"
#include "log_ring.h"

static const char *TAG = "main";

/* ---- 采集分辨率由 menuconfig 决定 ---- */
#if defined(CONFIG_CAM_RES_QVGA)
#define APP_CAM_W   320
#define APP_CAM_H   240
#elif defined(CONFIG_CAM_RES_HD)
#define APP_CAM_W   1280
#define APP_CAM_H   720
#elif defined(CONFIG_CAM_RES_UXGA)
#define APP_CAM_W   1600
#define APP_CAM_H   1200
#else
#define APP_CAM_W   640
#define APP_CAM_H   480
#endif

/* 校验 JPEG: 首字节 FF D8, 尾部 FF D9 */
static bool jpeg_check(const uint8_t *d, size_t len, size_t *real_len)
{
    if (d == NULL || len < 4) {
        return false;
    }
    if (d[0] != 0xFF || d[1] != 0xD8) {
        ESP_LOGW(TAG, "帧头不是 JPEG SOI: %02X %02X", d[0], d[1]);
        return false;
    }
    for (size_t i = len - 1; i >= 1; i--) {
        if (d[i - 1] == 0xFF && d[i] == 0xD9) {
            if (real_len) {
                *real_len = i + 1;
            }
            return true;
        }
    }
    ESP_LOGW(TAG, "未找到 JPEG EOI, 帧长 %u", (unsigned)len);
    return false;
}

static void print_pin_map(void)
{
    ESP_LOGI(TAG, "摄像头引脚: SDA=%d SCL=%d XCLK=%d PCLK=%d VSYNC=%d HREF=%d",
             CAM_PIN_SCCB_SDA, CAM_PIN_SCCB_SCL, CAM_PIN_XCLK,
             CAM_PIN_PCLK, CAM_PIN_VSYNC, CAM_PIN_HREF);
    ESP_LOGI(TAG, "数据线: D0=%d D1=%d D2=%d D3=%d D4=%d D5=%d D6=%d D7=%d (PWDN/RESET 未接 GPIO)",
             CAM_PIN_D0, CAM_PIN_D1, CAM_PIN_D2, CAM_PIN_D3,
             CAM_PIN_D4, CAM_PIN_D5, CAM_PIN_D6, CAM_PIN_D7);
}

static esp_err_t camera_selftest(void)
{
#if CONFIG_CAM_SELFTEST_FRAMES > 0
    ESP_LOGI(TAG, "开始自检: 抓取 %d 帧", CONFIG_CAM_SELFTEST_FRAMES);
    int64_t t0 = esp_timer_get_time();
    int ok = 0;
    for (int i = 0; i < CONFIG_CAM_SELFTEST_FRAMES; i++) {
        camera_frame_t f;
        if (!camera_acquire(&f, 3000)) {
            ESP_LOGW(TAG, "第 %d 帧超时", i + 1);
            continue;
        }
        size_t real = 0;
        bool good = jpeg_check(f.data, f.len, &real);
        ESP_LOGI(TAG, "  第 %d 帧: seq=%u len=%u %s", i + 1, (unsigned)f.seq,
                 (unsigned)f.len, good ? "OK(JPEG)" : "格式异常");
        if (good) {
            ok++;
        }
        camera_release();
    }
    int64_t dt = esp_timer_get_time() - t0;
    float fps = dt > 0 ? (float)ok * 1000000.0f / (float)dt : 0.0f;
    ESP_LOGI(TAG, "自检完成: %d/%d 帧有效, 实测 %.1f fps, 耗时 %lld ms",
             ok, CONFIG_CAM_SELFTEST_FRAMES, (double)fps, (long long)(dt / 1000));

    if (ok == 0) {
        ESP_LOGE(TAG, "一帧有效数据都没抓到, 请检查: 排线方向 / 2V8 与 1V5 供电 / XCLK");
        return ESP_FAIL;
    }
#endif
    return ESP_OK;
}

void app_main(void)
{
    ESP_LOGI(TAG, "==== SerialLink Camera (ESP32-S3-WROOM-1-N16R8 + OV2640) ====");
    ESP_LOGI(TAG, "IDF=%s  target=esp32s3  采集=%dx%d JPEG", esp_get_idf_version(), APP_CAM_W, APP_CAM_H);
    print_pin_map();

    /* 日志钩子 + 指示灯：尽早起来，后面的启动日志才能被 /api/logs 抓到，
     * 指示灯也能从"没连上"状态开始闪 */
    log_ring_init();
    status_led_init();

    esp_err_t ret = nvs_flash_init();
    if (ret == ESP_ERR_NVS_NO_FREE_PAGES || ret == ESP_ERR_NVS_NEW_VERSION_FOUND) {
        ESP_ERROR_CHECK(nvs_flash_erase());
        ret = nvs_flash_init();
    }
    ESP_ERROR_CHECK(ret);

    /* 摄像头初始化, 失败重试 3 次 */
    for (int attempt = 1; attempt <= 3; attempt++) {
        ret = camera_init(APP_CAM_W, APP_CAM_H);
        if (ret == ESP_OK) {
            break;
        }
        ESP_LOGE(TAG, "camera_init 失败(%s), 第 %d/3 次", esp_err_to_name(ret), attempt);
        camera_deinit();
        vTaskDelay(pdMS_TO_TICKS(500));
    }
    if (ret != ESP_OK) {
        ESP_LOGE(TAG, "摄像头初始化最终失败, 停止运行");
        while (1) {
            vTaskDelay(pdMS_TO_TICKS(5000));
        }
    }

    camera_stats_t st0;
    camera_get_stats(&st0);
    ESP_LOGI(TAG, "摄像头就绪: %dx%d, 帧缓存上限 %u 字节", st0.width, st0.height,
             (unsigned)st0.last_len);

    camera_selftest();

    /* 配置必须先加载：Wi-Fi 回落到 AP 时要用配置里的热点名称/密码 */
    config_store_init();

    ret = stream_server_start();
    if (ret != ESP_OK) {
        ESP_LOGE(TAG, "HTTP/Wi-Fi 启动失败: %s", esp_err_to_name(ret));
    } else {
        ESP_LOGI(TAG, "服务已就绪: 局域网 http://%s/ (或 http://%s.local/)",
                 stream_server_get_ip(), stream_server_get_host());
    }

    /* --- 视觉检测 + BLE HID 键盘 + 串口配置链路 --- */
    serial_protocol_init();

    app_config_t app_cfg;
    config_store_get(&app_cfg);
    if (app_cfg.ble_enable) {
        esp_err_t ble_ret = ble_hid_kbd_init();
        if (ble_ret != ESP_OK) {
            ESP_LOGE(TAG, "BLE HID 初始化失败: %s", esp_err_to_name(ble_ret));
        }
    } else {
        ESP_LOGI(TAG, "蓝牙已在配置中关闭，跳过 BLE 初始化");
    }
    detect_task_start();

    uint32_t last_frames = 0;
    while (1) {
        vTaskDelay(pdMS_TO_TICKS(10000));
        camera_stats_t st;
        camera_get_stats(&st);
        ESP_LOGI(TAG, "采集: %u 帧 (10s 内 %u), 丢 %u, %.1f fps, 最近帧 %u 字节",
                 (unsigned)st.frames, (unsigned)(st.frames - last_frames),
                 (unsigned)st.dropped, (double)st.fps, (unsigned)st.last_len);
        last_frames = st.frames;
    }
}