/**
 * @file  camera.c
 * @brief OV2640 + ESP32-S3 LCD_CAM(DVP) 采集 + 片上 JPEG 编码
 *
 * 数据通路:
 *   OV2640 --8bit DVP YUV422--> LCD_CAM --GDMA--> YUV 帧缓存(PSRAM)
 *        --> esp_new_jpeg 硬件/软件编码 --> JPEG 帧缓存(PSRAM) --> 应用层(MJPEG/快照)
 *
 * 为什么不用 OV2640 硬件 JPEG:
 *   IDF 6.1 的 esp_driver_cam DVP 控制器只在「DMA 缓冲填满」或「VSYNC 触发 EOF」时
 *   结束一帧。实测本板 OV2640 进 JPEG 模式后 VSYNC 侧 EOF 不产生, 帧长又是变长的,
 *   于是整块 307200 字节缓冲要 5 秒才填满, 拿不到正常帧; 而 YUV422 格式下帧长固定,
 *   实测稳定 6.3fps。所以这里固定用 YUV422 采集, 再在片上编码成 JPEG:
 *   输出仍是标准 JPEG, 推流/快照接口与分辨率语义都不变。
 *
 * 本板硬件要点 (见原理图):
 *   - SCCB 走硬件 I2C0: SDA=IO8, SCL=IO9, 100kHz, 板上 5.1k 上拉到 2V8;
 *   - XCLK 只能由 LCD_CAM 输出 (IO40, 20MHz), OV2640 驱动里的 OUT_CLOCK 宏是空的;
 *   - RESET / PWDN 由电阻固定电平(不接 GPIO), 所以传 -1;
 *   - 传感器 AVDD/DO=2.8V, DVDD=1.5V。
 *
 * 初始化顺序必须是: 建 DVP 控制器(输出 XCLK) -> SCCB 探测 -> 设格式 -> 开流,
 * 否则 OV2640 没有主时钟, SCCB 读不到 ID。
 */

#include <string.h>
#include <inttypes.h>
#include "sdkconfig.h"
#include "freertos/FreeRTOS.h"
#include "freertos/task.h"
#include "freertos/queue.h"
#include "freertos/semphr.h"
#include "esp_log.h"
#include "esp_heap_caps.h"
#include "esp_timer.h"

#include "driver/i2c_master.h"
#include "esp_sccb_intf.h"
#include "esp_sccb_i2c.h"
#include "esp_cam_sensor.h"
#include "esp_cam_sensor_detect.h"
#include "esp_cam_ctlr.h"
#include "esp_cam_ctlr_dvp.h"
#include "esp_jpeg_enc.h"

#include "camera_pins.h"
#include "camera.h"

static const char *TAG = "camera";

#define CAM_DMA_BUF_COUNT   (5)     /* 缓冲越多, 编码/Wi-Fi 抖动时越不容易丢帧 */
#define CAM_TASK_STACK      (6144)
#define CAM_TASK_PRIO       (5)

#ifndef CONFIG_CAM_JPEG_QUALITY
#define CONFIG_CAM_JPEG_QUALITY 60
#endif

/* DMA 缓冲状态: 空闲 / 正在被 DMA 写 / 已收完待拷贝 */
typedef enum {
    CAM_BUF_FREE = 0,
    CAM_BUF_DMA,
    CAM_BUF_QUEUED,
} cam_buf_state_t;

typedef struct {
    uint8_t *ptr;
    size_t   cap;
} cam_dma_buf_t;

typedef struct {
    int    idx;      /* 缓冲下标, -1 表示丢弃缓冲 */
    size_t len;
} cam_msg_t;

static cam_dma_buf_t s_dma_buf[CAM_DMA_BUF_COUNT];
static volatile cam_buf_state_t s_buf_state[CAM_DMA_BUF_COUNT];
static volatile int  s_fill_idx = -1;
static portMUX_TYPE  s_buf_mux = portMUX_INITIALIZER_UNLOCKED;

/* 所有缓冲都在用时, 让 DMA 把这一帧写进这里直接丢掉, 避免覆盖正在拷贝的缓冲 */
static uint8_t *s_drop_buf;
static size_t   s_drop_cap;

static esp_cam_ctlr_handle_t     s_ctlr;
static esp_cam_sensor_device_t  *s_sensor;
static i2c_master_bus_handle_t   s_i2c_bus;
static esp_sccb_io_handle_t      s_sccb;

static QueueHandle_t     s_done_q;
static SemaphoreHandle_t s_frame_mutex;

/* YUV422 原始帧(编码输入) */
static uint8_t *s_yuv_buf;
static size_t   s_yuv_cap;
/* JPEG 编码输出(工作缓冲) */
static uint8_t *s_jpg_work;
static size_t   s_jpg_cap;
/* 对外发布区(供 HTTP 使用, 受 s_frame_mutex 保护) */
static uint8_t *s_app_buf;
static size_t   s_app_cap;
static volatile size_t   s_app_len;
/* 最近一帧原始 YUV(调试导出用, 同样受 s_frame_mutex 保护) */
static uint8_t *s_raw_buf;
static size_t   s_raw_cap;
static volatile size_t   s_raw_len;

static jpeg_enc_handle_t s_enc;
static volatile uint32_t s_seq;
static volatile uint32_t s_frames;
static volatile uint32_t s_dropped;
static volatile float    s_fps;
static volatile uint32_t s_enc_us;
static volatile uint32_t s_rowfix_us;
static volatile int64_t  s_raw_req_us;
static size_t            s_last_len;

static int  s_width;
static int  s_height;
static bool s_started;

/* ------------------------------ DVP 回调 ------------------------------ */

static bool IRAM_ATTR cam_on_get_new_trans(esp_cam_ctlr_handle_t handle,
                                           esp_cam_ctlr_trans_t *trans, void *user_data)
{
    (void)handle;
    (void)user_data;

    portENTER_CRITICAL_ISR(&s_buf_mux);
    for (int i = 1; i <= CAM_DMA_BUF_COUNT; i++) {
        int idx = (s_fill_idx + i) % CAM_DMA_BUF_COUNT;
        if (s_buf_state[idx] == CAM_BUF_FREE) {
            s_buf_state[idx] = CAM_BUF_DMA;
            s_fill_idx = idx;
            trans->buffer = s_dma_buf[idx].ptr;
            trans->buflen = s_dma_buf[idx].cap;
            portEXIT_CRITICAL_ISR(&s_buf_mux);
            return false;
        }
    }
    /* 三块缓冲都还在用(编码没跟上): 这一帧写进丢弃缓冲, 保证不覆盖已收完的帧 */
    s_fill_idx = -1;
    trans->buffer = s_drop_buf;
    trans->buflen = s_drop_cap;
    portEXIT_CRITICAL_ISR(&s_buf_mux);
    return false;
}

static bool IRAM_ATTR cam_on_trans_finished(esp_cam_ctlr_handle_t handle,
                                            esp_cam_ctlr_trans_t *trans, void *user_data)
{
    (void)handle;
    (void)user_data;

    int idx = -1;
    for (int i = 0; i < CAM_DMA_BUF_COUNT; i++) {
        if (s_dma_buf[i].ptr == trans->buffer) {
            idx = i;
            break;
        }
    }

    BaseType_t woken = pdFALSE;
    if (idx < 0 || s_buf_state[idx] != CAM_BUF_DMA) {
        s_dropped++;          /* 丢弃缓冲收完, 丢帧 */
        return false;
    }

    s_buf_state[idx] = CAM_BUF_QUEUED;
    cam_msg_t msg = { .idx = idx, .len = trans->received_size };
    if (xQueueSendFromISR(s_done_q, &msg, &woken) != pdTRUE) {
        s_buf_state[idx] = CAM_BUF_FREE;
        s_dropped++;
    }
    return woken == pdTRUE;
}

/* ------------------------------ 逐行条带抑制 ------------------------------ */

/*
 * 现象: 模拟域逐行偏置波动(室内 LED 频闪 / 模拟电源行噪声), 让整行亮度随机偏移,
 *       形成密集横向条纹, 且帧间不相关; 传感器内部彩条是数字注入的, 所以彩条看不到。
 * 处理: 逐行"加法偏置"校正 —— 用纵向大窗口(±win 行)滑动平均估计该行应有的亮度,
 *       差值(限幅后)直接加到这一行的 Y 上。两遍迭代(先大窗口再小窗口),
 *       实测能把行残差从 30~35 压到 8~10(接近无条纹底噪), 且只做加法, 代价极小。
 *       只动 Y, 不动色度 —— 缩放色度反而会放大彩色噪声。
 */
#define ROWFIX_WIN   32
#define ROWFIX_LIM   96

static volatile int s_rowfix = 1;
static volatile int s_encode_en = 1;

void camera_set_encode(int on)
{
    s_encode_en = on ? 1 : 0;
}

int camera_get_encode(void)
{
    return s_encode_en;
}

void camera_set_row_fix(int on)
{
    s_rowfix = on ? 1 : 0;
}

int camera_get_row_fix(void)
{
    return s_rowfix;
}

/**
 * @brief 单遍逐行偏置校正: 行均值 -> 纵向滑动平均作为参考 -> 差值加回该行 Y
 *
 * 缓冲在 PSRAM, 逐字节 stride-2 访问会大量打 cache, 所以按 32 位字读写:
 * 一个 uint32 = [Y0 Cb Y1 Cr], 一次处理两个像素。
 */
static void row_fix_yuyv(uint8_t *buf, int width, int height)
{
    int32_t mean[256];
    int32_t ref[256];
    const int win = ROWFIX_WIN;
    if (height > (int)(sizeof(mean) / sizeof(mean[0])) || (width & 1)) {
        return;
    }
    const int words = width / 2;

    int lit = 0;
    for (int y = 0; y < height; y++) {
        const uint32_t *p = (const uint32_t *)(buf + (size_t)y * width * 2);
        int32_t sum = 0;
        for (int i = 0; i < words; i++) {
            uint32_t v = p[i];
            sum += (int32_t)(v & 0xFF) + (int32_t)((v >> 16) & 0xFF);
        }
        mean[y] = sum / (int32_t)width;
        if (mean[y] > 2) {
            lit++;
        }
    }
    if (lit < height / 2) {
        return;                      /* 画面几乎全黑, 不做处理 */
    }

    /* 滑动平均估计每行的基准亮度(窗口远大于条纹周期 2~8 行) */
    int64_t acc = 0;
    int lo = 0, hi = -1;
    for (int y = 0; y < height; y++) {
        int want_lo = y - win;        if (want_lo < 0) want_lo = 0;
        int want_hi = y + win;        if (want_hi > height - 1) want_hi = height - 1;
        while (hi < want_hi) { hi++; acc += mean[hi]; }
        while (lo < want_lo) { acc -= mean[lo]; lo++; }
        ref[y] = (int32_t)(acc / (hi - lo + 1));
    }

    for (int y = 0; y < height; y++) {
        int d = ref[y] - mean[y];
        if (d >  ROWFIX_LIM) d =  ROWFIX_LIM;
        if (d < -ROWFIX_LIM) d = -ROWFIX_LIM;
        if (d == 0) {
            continue;
        }
        uint32_t *p = (uint32_t *)(buf + (size_t)y * width * 2);
        for (int i = 0; i < words; i++) {
            uint32_t v = p[i];
            int y0 = (int)(v & 0xFF) + d;
            int y1 = (int)((v >> 16) & 0xFF) + d;
            y0 = (y0 < 0) ? 0 : (y0 > 255 ? 255 : y0);
            y1 = (y1 < 0) ? 0 : (y1 > 255 ? 255 : y1);
            p[i] = (v & 0xFF00FF00u) | (uint32_t)y0 | ((uint32_t)y1 << 16);
        }
    }
}

/* ------------------------------ 搬运+编码任务 ------------------------------ */

static void cam_copy_task(void *arg)
{
    (void)arg;
    cam_msg_t msg;
    int64_t  t_start = esp_timer_get_time();
    uint32_t cnt = 0;

    for (;;) {
        if (xQueueReceive(s_done_q, &msg, pdMS_TO_TICKS(1000)) != pdTRUE) {
            continue;
        }
        if (msg.len == 0 || msg.idx < 0 || msg.idx >= CAM_DMA_BUF_COUNT) {
            if (msg.idx >= 0 && msg.idx < CAM_DMA_BUF_COUNT) {
                s_buf_state[msg.idx] = CAM_BUF_FREE;
            }
            continue;
        }

        const uint8_t *src = s_dma_buf[msg.idx].ptr;

        /* 1. 先把 DMA 帧拷出来, 拷完立刻把缓冲还给驱动 */
        size_t n = (msg.len > s_yuv_cap) ? s_yuv_cap : msg.len;
#if CONFIG_CAM_YUV_BYTE_SWAP
        /* OV2640 实际输出为 UYVY(Y Cb Y Cr 换成 Cb Y Cr Y), 相邻字节交换后
         * 才是编码器要的 YCbYCr(YUYV) 排列 */
        {
            uint8_t *dst = s_yuv_buf;
            size_t i = 0;
            for (; i + 1 < n; i += 2) {
                dst[i]     = src[i + 1];
                dst[i + 1] = src[i];
            }
            if (i < n) {
                dst[i] = src[i];
            }
        }
#else
        memcpy(s_yuv_buf, src, n);
#endif

        /* 释放 DMA 缓冲: 尽早还给驱动, 避免驱动用丢弃缓冲导致丢帧 */
        portENTER_CRITICAL(&s_buf_mux);
        s_buf_state[msg.idx] = CAM_BUF_FREE;
        portEXIT_CRITICAL(&s_buf_mux);

        /* 1.5 留一份"未处理"的原始帧, 供 /api/pair 对比条带抑制效果
         *     仅在最近有人取过原始帧时才拷贝, 避免白吃 153KB/frame 的带宽 */
        if (s_raw_buf && n <= s_raw_cap &&
            (esp_timer_get_time() - s_raw_req_us) < 15000000LL &&
            xSemaphoreTake(s_frame_mutex, pdMS_TO_TICKS(20)) == pdTRUE) {
            memcpy(s_raw_buf, s_yuv_buf, n);
            s_raw_len = n;
            xSemaphoreGive(s_frame_mutex);
        }

        /* 1.6 逐行条带抑制(模拟域行增益波动 -> 横向细条纹) */
        if (s_rowfix) {
            int64_t tr0 = esp_timer_get_time();
            row_fix_yuyv(s_yuv_buf, s_width, s_height);
            s_rowfix_us = (uint32_t)(esp_timer_get_time() - tr0);
        }

        /* 2. YUV422 -> JPEG (调试模式可关闭, 用于判断编码器对 PSRAM/DMA 的干扰) */
        if (!s_encode_en) {
            s_frames++;
            continue;
        }
        int64_t t0  = esp_timer_get_time();
        int     out = 0;
        jpeg_error_t jerr = jpeg_enc_process(s_enc, s_yuv_buf, (int)s_yuv_cap,
                                            s_jpg_work, (int)s_jpg_cap, &out);
        int64_t t1 = esp_timer_get_time();
        if (jerr != JPEG_ERR_OK || out <= 0) {
            s_dropped++;
            continue;
        }

#if CONFIG_CAM_DEBUG_FRAMES > 0
        {
            static int dbg_cnt = 0;
            if (dbg_cnt < CONFIG_CAM_DEBUG_FRAMES) {
                ESP_LOGI(TAG, "[dbg] #%d yuv=%u jpg=%d enc=%lldms head=%02X %02X tail=%02X %02X dropped=%u",
                         dbg_cnt, (unsigned)n, out, (long long)((t1 - t0) / 1000),
                         s_jpg_work[0], s_jpg_work[1],
                         s_jpg_work[out - 2], s_jpg_work[out - 1], (unsigned)s_dropped);
                dbg_cnt++;
            }
        }
#endif

        /* 3. 发布最新帧 */
        size_t jn = ((size_t)out > s_app_cap) ? s_app_cap : (size_t)out;
        if (xSemaphoreTake(s_frame_mutex, pdMS_TO_TICKS(500)) == pdTRUE) {
            memcpy(s_app_buf, s_jpg_work, jn);
            s_app_len  = jn;
            s_last_len = jn;
            s_enc_us   = (uint32_t)(t1 - t0);
            s_seq++;
            s_frames++;
            xSemaphoreGive(s_frame_mutex);
        } else {
            s_dropped++;
        }

        cnt++;
        int64_t now = esp_timer_get_time();
        if (now - t_start >= 2000000) {
            s_fps = (float)cnt * 1000000.0f / (float)(now - t_start);
            cnt = 0;
            t_start = now;
        }

        /* 编完一帧让出 1 tick: 编码是纯计算, 不让出会把本核 IDLE 任务饿死,
         * 触发 task watchdog (5s 报一次)。1ms 对 160ms 帧周期没有影响。 */
        vTaskDelay(1);
    }
}

/* ------------------------------ 内部步骤 ------------------------------ */

static esp_err_t cam_create_ctlr(int w, int h)
{
    esp_cam_ctlr_dvp_pin_config_t pin_cfg = {
        .data_width = CAM_CTLR_DATA_WIDTH_8,
        .data_io = {
            CAM_PIN_D0, CAM_PIN_D1, CAM_PIN_D2, CAM_PIN_D3,
            CAM_PIN_D4, CAM_PIN_D5, CAM_PIN_D6, CAM_PIN_D7,
        },
        .vsync_io = CAM_PIN_VSYNC,
        .de_io    = CAM_PIN_HREF,
        .pclk_io  = CAM_PIN_PCLK,
        .xclk_io  = CAM_PIN_XCLK,
    };

    esp_cam_ctlr_dvp_config_t cfg = {
        .ctlr_id         = 0,
        .clk_src         = CAM_CLK_SRC_DEFAULT,
        .h_res           = (uint32_t)w,
        .v_res           = (uint32_t)h,
        .dma_burst_size  = 64,
        .xclk_freq       = CAM_XCLK_FREQ_HZ,
        .pin             = &pin_cfg,
        .cam_data_width  = 8,
        .bit_swap_en     = false,
        .byte_swap_en    = false,
        .bk_buffer_dis   = 1,
        .pic_format_jpeg = false,          /* 恒为 YUV422, JPEG 在片上编码 */
        .input_data_color_type  = CAM_CTLR_COLOR_YUV422_YUYV,
        .output_data_color_type = CAM_CTLR_COLOR_YUV422_YUYV,
    };

    esp_err_t err = esp_cam_new_dvp_ctlr(&cfg, &s_ctlr);
    if (err != ESP_OK) {
        ESP_LOGE(TAG, "创建 DVP 控制器失败: %s", esp_err_to_name(err));
        return err;
    }
    return ESP_OK;
}

static void cam_destroy_ctlr(void)
{
    if (s_ctlr) {
        esp_cam_ctlr_del(s_ctlr);
        s_ctlr = NULL;
    }
}

static esp_err_t cam_detect_sensor(void)
{
    esp_cam_sensor_config_t cfg = {
        .sccb_handle  = NULL,
        .reset_pin    = CAM_PIN_RESET,
        .pwdn_pin     = CAM_PIN_PWDN,
        .xclk_pin     = CAM_PIN_XCLK,
        .xclk_freq_hz = CAM_XCLK_FREQ_HZ,
        .sensor_port  = ESP_CAM_SENSOR_DVP,
    };

    esp_cam_sensor_detect_fn_t *start = NULL;
    esp_cam_sensor_detect_fn_t *end   = NULL;
    esp_cam_sensor_detect_get_array(&start, &end);

    if (start == NULL || end == NULL || start == end) {
        ESP_LOGE(TAG, "没有可用的探测函数, 请确认 CONFIG_CAMERA_OV2640=y 且开启了自动探测");
        return ESP_ERR_NOT_FOUND;
    }

    for (esp_cam_sensor_detect_fn_t *p = start; p < end; ++p) {
        if (p->port != ESP_CAM_SENSOR_DVP) {
            continue;
        }
        sccb_i2c_config_t io_cfg = {
            .scl_speed_hz    = CAM_SCCB_FREQ_HZ,
            .device_address  = p->sccb_addr,
            .dev_addr_length = I2C_ADDR_BIT_LEN_7,
        };
        esp_sccb_io_handle_t io = NULL;
        esp_err_t err = sccb_new_i2c_io(s_i2c_bus, &io_cfg, &io);
        if (err != ESP_OK) {
            ESP_LOGW(TAG, "sccb_new_i2c_io(0x%02X) 失败: %s", p->sccb_addr, esp_err_to_name(err));
            continue;
        }
        cfg.sccb_handle = io;
        cfg.sensor_port = p->port;

        esp_cam_sensor_device_t *dev = p->detect(&cfg);
        if (dev) {
            s_sensor = dev;
            s_sccb   = io;
            ESP_LOGI(TAG, "检测到摄像头: %s (SCCB 0x%02X, PID=0x%04X)",
                     esp_cam_sensor_get_name(dev), p->sccb_addr, dev->id.pid);
            return ESP_OK;
        }
        esp_sccb_del_i2c_io(io);
    }

    ESP_LOGE(TAG, "SCCB 上未探测到摄像头, 请检查 FPC 排线方向与 2V8/1V5 供电");
    return ESP_ERR_NOT_FOUND;
}

/**
 * @brief 选择 YUV422 (YUYV) 输出格式
 * @note  编码器输入要求 YCbYCr(YUYV) 排列, 所以必须用 *_YUV422_YUYV 那一档。
 */
static esp_err_t cam_select_format(int want_w, int want_h, const esp_cam_sensor_format_t **out)
{
    esp_cam_sensor_format_array_t arr = {0};
    esp_err_t err = esp_cam_sensor_query_format(s_sensor, &arr);
    if (err != ESP_OK) {
        ESP_LOGE(TAG, "查询格式失败: %s", esp_err_to_name(err));
        return err;
    }
    if (arr.count == 0 || arr.format_array == NULL) {
        ESP_LOGE(TAG, "传感器没有可用格式, 请检查 CONFIG_CAMERA_OV2640_DVP_YUV422_* 选项");
        return ESP_ERR_NOT_FOUND;
    }

    ESP_LOGI(TAG, "支持 %"PRIu32" 种格式:", arr.count);

    const esp_cam_sensor_format_t *exact    = NULL;
    const esp_cam_sensor_format_t *same_fmt = NULL;

    for (uint32_t i = 0; i < arr.count; i++) {
        const esp_cam_sensor_format_t *f = &arr.format_array[i];
        ESP_LOGI(TAG, "  [%"PRIu32"] %-42s port=%d %ux%u", i,
                 f->name ? f->name : "(null)", (int)f->port, f->width, f->height);
        if (f->port != ESP_CAM_SENSOR_DVP) {
            continue;
        }
        if (f->format != ESP_CAM_SENSOR_PIXFORMAT_YUV422 &&
            f->format != ESP_CAM_SENSOR_PIXFORMAT_YUV422_YUYV) {
            continue;
        }
        if (same_fmt == NULL) {
            same_fmt = f;
        }
        if ((int)f->width == want_w && (int)f->height == want_h) {
            exact = f;
        }
    }

    const esp_cam_sensor_format_t *chosen = exact ? exact : same_fmt;
    if (chosen == NULL) {
        ESP_LOGE(TAG, "没有 YUV422 输出格式可用, 请打开 CONFIG_CAMERA_OV2640_DVP_YUV422_YUYV_* ");
        return ESP_ERR_NOT_SUPPORTED;
    }
    if (chosen != exact) {
        ESP_LOGW(TAG, "没有 %dx%d 的 YUV422 格式, 退化为 %s", want_w, want_h,
                 chosen->name ? chosen->name : "?");
    }

    err = esp_cam_sensor_set_format(s_sensor, chosen);
    if (err != ESP_OK) {
        ESP_LOGE(TAG, "设置格式 %s 失败: %s", chosen->name ? chosen->name : "?",
                 esp_err_to_name(err));
        return err;
    }
    ESP_LOGI(TAG, "使用格式: %s (%ux%u)", chosen->name ? chosen->name : "?",
             chosen->width, chosen->height);
    *out = chosen;
    return ESP_OK;
}

static uint8_t *cam_alloc(size_t size, uint32_t caps)
{
    uint8_t *p = heap_caps_aligned_alloc(64, size, caps);
    if (p == NULL) {
        p = heap_caps_aligned_alloc(64, size, MALLOC_CAP_INTERNAL | MALLOC_CAP_8BIT);
    }
    return p;
}

static esp_err_t cam_alloc_buffers(int w, int h)
{
    size_t yuv_size = (size_t)w * (size_t)h * 2;       /* YUV422 = 2 字节/像素 */
    yuv_size = (yuv_size + 63U) & ~(size_t)63;

    s_yuv_cap = yuv_size;
    s_yuv_buf = cam_alloc(yuv_size, MALLOC_CAP_SPIRAM);
    if (s_yuv_buf == NULL) {
        ESP_LOGE(TAG, "YUV 帧缓存分配失败 (%u 字节)", (unsigned)yuv_size);
        return ESP_ERR_NO_MEM;
    }

    /* JPEG 输出上限: VGA 质量 60 一般 40~90KB, 留 1/2 帧空间足够 */
    s_jpg_cap = yuv_size / 2;
    s_jpg_work = cam_alloc(s_jpg_cap, MALLOC_CAP_SPIRAM);
    s_app_cap  = s_jpg_cap;
    s_app_buf  = cam_alloc(s_app_cap, MALLOC_CAP_SPIRAM);
    if (s_jpg_work == NULL || s_app_buf == NULL) {
        ESP_LOGE(TAG, "JPEG 帧缓存分配失败 (%u 字节)", (unsigned)s_jpg_cap);
        return ESP_ERR_NO_MEM;
    }

    /* 原始 YUV 导出缓冲(调试 /raw.yuv 用) */
    s_raw_cap = yuv_size;
    s_raw_buf = cam_alloc(s_raw_cap, MALLOC_CAP_SPIRAM);
    if (s_raw_buf == NULL) {
        ESP_LOGW(TAG, "原始 YUV 缓冲分配失败, /raw.yuv 不可用");
        s_raw_cap = 0;
    }

    for (int i = 0; i < CAM_DMA_BUF_COUNT; i++) {
        s_dma_buf[i].cap = yuv_size;
        s_dma_buf[i].ptr = esp_cam_ctlr_alloc_buffer(s_ctlr, yuv_size,
                                                     MALLOC_CAP_SPIRAM | MALLOC_CAP_DMA);
        if (s_dma_buf[i].ptr == NULL) {
            s_dma_buf[i].ptr = esp_cam_ctlr_alloc_buffer(s_ctlr, yuv_size,
                                                         MALLOC_CAP_INTERNAL | MALLOC_CAP_DMA);
        }
        if (s_dma_buf[i].ptr == NULL) {
            ESP_LOGE(TAG, "DMA 帧缓存 %d 分配失败 (%u 字节)", i, (unsigned)yuv_size);
            return ESP_ERR_NO_MEM;
        }
        s_buf_state[i] = CAM_BUF_FREE;
    }

    /* 丢弃缓冲: 三块都占用时的兜底, 防止 DMA 覆盖还在拷贝的帧 */
    s_drop_cap = yuv_size;
    s_drop_buf = esp_cam_ctlr_alloc_buffer(s_ctlr, yuv_size,
                                           MALLOC_CAP_SPIRAM | MALLOC_CAP_DMA);
    if (s_drop_buf == NULL) {
        s_drop_buf = esp_cam_ctlr_alloc_buffer(s_ctlr, yuv_size,
                                               MALLOC_CAP_INTERNAL | MALLOC_CAP_DMA);
    }
    if (s_drop_buf == NULL) {
        ESP_LOGE(TAG, "丢弃缓冲分配失败 (%u 字节)", (unsigned)yuv_size);
        return ESP_ERR_NO_MEM;
    }

    ESP_LOGI(TAG, "帧缓存: DMA %d+1 x %u(YUV) + YUV %u + JPEG %u x2",
             CAM_DMA_BUF_COUNT + 1, (unsigned)yuv_size, (unsigned)yuv_size, (unsigned)s_jpg_cap);
    return ESP_OK;
}

/* ------------------------------ 对外接口 ------------------------------ */

esp_err_t camera_init(int width, int height)
{
    esp_err_t err;

    if (width <= 0 || height <= 0) {
#if defined(CONFIG_CAM_RES_QVGA)
        width = 320;  height = 240;
#elif defined(CONFIG_CAM_RES_HD)
        width = 1280; height = 720;
#elif defined(CONFIG_CAM_RES_UXGA)
        width = 1600; height = 1200;
#else
        width = 640;  height = 480;
#endif
    }

    /* 1. SCCB 总线 (硬件 I2C0) */
    i2c_master_bus_config_t bus_cfg = {
        .i2c_port    = I2C_NUM_0,
        .sda_io_num  = CAM_PIN_SCCB_SDA,
        .scl_io_num  = CAM_PIN_SCCB_SCL,
        .clk_source  = I2C_CLK_SRC_DEFAULT,
        .glitch_ignore_cnt = 7,
        .flags.enable_internal_pullup = true,
    };
    err = i2c_new_master_bus(&bus_cfg, &s_i2c_bus);
    if (err != ESP_OK) {
        ESP_LOGE(TAG, "I2C 初始化失败: %s", esp_err_to_name(err));
        return err;
    }

    /* 2. 先建 DVP 控制器: 它负责输出 20MHz XCLK, OV2640 有了主时钟 SCCB 才能通信 */
    err = cam_create_ctlr(width, height);
    if (err != ESP_OK) {
        return err;
    }
    vTaskDelay(pdMS_TO_TICKS(20));

    /* 3. 探测传感器 */
    err = cam_detect_sensor();
    if (err != ESP_OK) {
        return err;
    }

    /* 4. 选择并设置输出格式 */
    const esp_cam_sensor_format_t *fmt = NULL;
    err = cam_select_format(width, height, &fmt);
    if (err != ESP_OK) {
        return err;
    }

    /* 5. 分辨率与控制器配置不一致时, 按实际格式重建控制器 */
    if ((int)fmt->width != width || (int)fmt->height != height) {
        ESP_LOGW(TAG, "重建 DVP 控制器: %dx%d -> %ux%u", width, height, fmt->width, fmt->height);
        cam_destroy_ctlr();
        width  = (int)fmt->width;
        height = (int)fmt->height;
        err = cam_create_ctlr(width, height);
        if (err != ESP_OK) {
            return err;
        }
    }
    s_width  = width;
    s_height = height;

#if CONFIG_CAM_FLIP_180
    /* 本板摄像头模组是倒装的(FPC 朝下), 需要 180 度翻转画面 */
    {
        int32_t on = 1;
        esp_err_t e1 = esp_cam_sensor_set_para_value(s_sensor, ESP_CAM_SENSOR_VFLIP, &on, sizeof(on));
        esp_err_t e2 = esp_cam_sensor_set_para_value(s_sensor, ESP_CAM_SENSOR_HMIRROR, &on, sizeof(on));
        if (e1 == ESP_OK && e2 == ESP_OK) {
            ESP_LOGI(TAG, "画面已做 180 度翻转 (VFLIP + HMIRROR)");
        } else {
            ESP_LOGW(TAG, "画面翻转设置失败: %s / %s", esp_err_to_name(e1), esp_err_to_name(e2));
        }
    }
#endif

    /* 6. 帧缓存 + 队列 */
    err = cam_alloc_buffers(s_width, s_height);
    if (err != ESP_OK) {
        return err;
    }

    s_done_q      = xQueueCreate(CAM_DMA_BUF_COUNT, sizeof(cam_msg_t));
    s_frame_mutex = xSemaphoreCreateMutex();
    if (s_done_q == NULL || s_frame_mutex == NULL) {
        ESP_LOGE(TAG, "创建队列/互斥量失败");
        return ESP_ERR_NO_MEM;
    }

    /* 7. JPEG 编码器 */
    jpeg_enc_config_t enc_cfg = DEFAULT_JPEG_ENC_CONFIG();
    enc_cfg.width       = s_width;
    enc_cfg.height      = s_height;
    enc_cfg.src_type    = JPEG_PIXEL_FORMAT_YCbYCr;   /* OV2640 YUYV: Y0 Cb Y1 Cr */
#if CONFIG_CAM_JPEG_SUB_422
    /* 注意: esp_new_jpeg 0.6.1 的 4:2:2 路径会把亮度行数据弄乱(实测条纹),
     * 只有在明确需要 4:2:2 时才打开 */
    enc_cfg.subsampling = JPEG_SUBSAMPLE_422;
#else
    enc_cfg.subsampling = JPEG_SUBSAMPLE_420;
#endif
    enc_cfg.quality     = CONFIG_CAM_JPEG_QUALITY;
    enc_cfg.task_enable = false;
    if (jpeg_enc_open(&enc_cfg, &s_enc) != JPEG_ERR_OK || s_enc == NULL) {
        ESP_LOGE(TAG, "JPEG 编码器初始化失败");
        return ESP_FAIL;
    }
    ESP_LOGI(TAG, "JPEG 编码器: %dx%d YUYV->JPEG, 质量 %d", s_width, s_height,
             CONFIG_CAM_JPEG_QUALITY);

    esp_cam_ctlr_evt_cbs_t cbs = {
        .on_get_new_trans  = cam_on_get_new_trans,
        .on_trans_finished = cam_on_trans_finished,
    };
    err = esp_cam_ctlr_register_event_callbacks(s_ctlr, &cbs, NULL);
    if (err != ESP_OK) {
        ESP_LOGE(TAG, "注册 DVP 回调失败: %s", esp_err_to_name(err));
        return err;
    }

    /* 编码任务放 CPU1、优先级低于 Wi-Fi/HTTP: Wi-Fi 栈在 CPU0, 分离后不会互相饿死,
     * 否则编码把 CPU0 占满会让 IDLE0 得不到调度, 触发 task watchdog 并且 HTTP 无响应 */
    xTaskCreatePinnedToCore(cam_copy_task, "cam_copy", CAM_TASK_STACK, NULL,
                            CAM_TASK_PRIO, NULL, 1);

    /* 8. 传感器开流 */
    int stream_on = 1;
    err = esp_cam_sensor_ioctl(s_sensor, ESP_CAM_SENSOR_IOC_S_STREAM, &stream_on);
    if (err != ESP_OK) {
        ESP_LOGE(TAG, "启动传感器数据流失败: %s", esp_err_to_name(err));
        return err;
    }

    /* 9. 启动 DVP 接收 */
    err = esp_cam_ctlr_enable(s_ctlr);
    if (err != ESP_OK) {
        ESP_LOGE(TAG, "DVP enable 失败: %s", esp_err_to_name(err));
        return err;
    }
    err = esp_cam_ctlr_start(s_ctlr);
    if (err != ESP_OK) {
        ESP_LOGE(TAG, "DVP start 失败: %s", esp_err_to_name(err));
        return err;
    }

    s_started = true;
    ESP_LOGI(TAG, "采集已启动: %dx%d YUV422(采集) -> JPEG(输出)", s_width, s_height);
    return ESP_OK;
}

bool camera_acquire(camera_frame_t *out, uint32_t timeout_ms)
{
    if (!s_started || out == NULL) {
        return false;
    }

    int64_t  deadline = esp_timer_get_time() + (int64_t)timeout_ms * 1000;
    uint32_t base = s_seq;

    for (;;) {
        if (xSemaphoreTake(s_frame_mutex, pdMS_TO_TICKS(50)) == pdTRUE) {
            if (s_app_len > 0 && s_seq != base) {
                out->data   = s_app_buf;
                out->len    = s_app_len;
                out->seq    = s_seq;
                out->width  = s_width;
                out->height = s_height;
                return true;          /* 锁由 camera_release() 释放 */
            }
            xSemaphoreGive(s_frame_mutex);
        }
        if (esp_timer_get_time() >= deadline) {
            return false;
        }
        vTaskDelay(pdMS_TO_TICKS(5));
    }
}

void camera_release(void)
{
    if (s_frame_mutex) {
        xSemaphoreGive(s_frame_mutex);
    }
}

void camera_get_stats(camera_stats_t *out)
{
    if (out == NULL) {
        return;
    }
    out->frames   = s_frames;
    out->dropped  = s_dropped;
    out->fps      = s_fps;
    out->last_len = s_last_len;
    out->width    = s_width;
    out->height   = s_height;
    out->enc_us   = s_enc_us;
    out->rowfix_us = s_rowfix_us;
}

size_t camera_frame_max(void)
{
    return s_app_cap;
}

size_t camera_raw_max(void)
{
    return s_raw_cap;
}

bool camera_copy_raw(void *dst, size_t cap, size_t *len_out)
{
    if (!s_started || dst == NULL || s_raw_buf == NULL) {
        return false;
    }
    s_raw_req_us = esp_timer_get_time();
    bool ok = false;
    if (xSemaphoreTake(s_frame_mutex, pdMS_TO_TICKS(1000)) == pdTRUE) {
        size_t n = s_raw_len;
        if (n > 0 && n <= cap) {
            memcpy(dst, s_raw_buf, n);
            if (len_out) {
                *len_out = n;
            }
            ok = true;
        }
        xSemaphoreGive(s_frame_mutex);
    }
    return ok;
}

/**
 * @brief 直接读写传感器寄存器(诊断/调参用)
 * @param bank  0=SENSOR 1=DSP  (写 0xFF 切 bank)
 * @param reg   寄存器地址
 * @param val   写入值; 读时忽略
 * @param out   读出值
 */
/**
 * @brief 无锁拷贝最近一帧 YUV422（供检测用，见 camera.h 的说明）
 */
bool camera_copy_yuv_nolock(void *dst, size_t cap, size_t *len_out)
{
    if (!s_started || dst == NULL || s_yuv_buf == NULL) {
        return false;
    }
    size_t n = s_yuv_cap;
    if (n == 0 || n > cap) {
        return false;
    }
    /* 不加 s_frame_mutex：宁可容忍极小概率的撕裂帧，也不让检测排在编码后面等锁。
     * 相机任务只会往这块缓冲写 YUYV，长度固定为 s_yuv_cap。 */
    memcpy(dst, s_yuv_buf, n);
    if (len_out) {
        *len_out = n;
    }
    return true;
}

esp_err_t camera_reg_access(int bank, uint8_t reg, uint8_t val, bool write, uint8_t *out)
{
    if (s_sensor == NULL) {
        return ESP_ERR_INVALID_STATE;
    }
    esp_cam_sensor_reg_val_t rv = { .regaddr = 0xFF, .value = (uint8_t)(bank ? 0x01 : 0x00) };
    esp_err_t err = esp_cam_sensor_ioctl(s_sensor, ESP_CAM_SENSOR_IOC_S_REG, &rv);
    if (err != ESP_OK) {
        return err;
    }
    rv.regaddr = reg;
    rv.value   = val;
    if (write) {
        return esp_cam_sensor_ioctl(s_sensor, ESP_CAM_SENSOR_IOC_S_REG, &rv);
    }
    err = esp_cam_sensor_ioctl(s_sensor, ESP_CAM_SENSOR_IOC_G_REG, &rv);
    if (err == ESP_OK && out) {
        *out = rv.value;
    }
    return err;
}

esp_err_t camera_set_test_pattern(int on)
{
    if (s_sensor == NULL) {
        return ESP_ERR_INVALID_STATE;
    }
    int v = on ? 1 : 0;
    return esp_cam_sensor_ioctl(s_sensor, ESP_CAM_SENSOR_IOC_S_TEST_PATTERN, &v);
}

/**
 * @brief 编码自检: 用合成 YUV 图走一遍 jpeg_enc_process, 检验编码链路
 *        mode 0 = 全屏恒定色(输出应当完全平整)
 *        mode 1 = 垂直渐变(输出应当严格随行递增)
 */
esp_err_t camera_encode_pattern(int mode, uint8_t *dst, size_t cap, size_t *len)
{
    if (!s_started || s_enc == NULL || dst == NULL) {
        return ESP_ERR_INVALID_STATE;
    }
    static uint8_t *in = NULL;
    static uint8_t *out = NULL;
    size_t in_len = (size_t)s_width * (size_t)s_height * 2;
    if (in == NULL) {
        in  = cam_alloc(in_len, MALLOC_CAP_SPIRAM);
        out = cam_alloc(s_jpg_cap, MALLOC_CAP_SPIRAM);
    }
    if (in == NULL || out == NULL) {
        return ESP_ERR_NO_MEM;
    }

    for (int y = 0; y < s_height; y++) {
        uint8_t *row = in + (size_t)y * (size_t)s_width * 2;
        uint8_t yv = (mode == 1) ? (uint8_t)(y * 255 / (s_height - 1)) : 128;
        for (int x = 0; x < s_width; x += 2) {
            row[x * 2 + 0] = yv;
            row[x * 2 + 1] = 128;
            row[x * 2 + 2] = yv;
            row[x * 2 + 3] = 128;
        }
    }

    int out_len = 0;
    if (jpeg_enc_process(s_enc, in, (int)in_len, out, (int)s_jpg_cap, &out_len) != JPEG_ERR_OK ||
        out_len <= 0) {
        return ESP_FAIL;
    }
    if ((size_t)out_len > cap) {
        return ESP_ERR_INVALID_SIZE;
    }
    memcpy(dst, out, (size_t)out_len);
    if (len) {
        *len = (size_t)out_len;
    }
    return ESP_OK;
}

void camera_deinit(void)
{
    if (s_ctlr && s_started) {
        esp_cam_ctlr_stop(s_ctlr);
        esp_cam_ctlr_disable(s_ctlr);
    }
    s_started = false;

    if (s_sensor) {
        int off = 0;
        esp_cam_sensor_ioctl(s_sensor, ESP_CAM_SENSOR_IOC_S_STREAM, &off);
        esp_cam_sensor_del_dev(s_sensor);
        s_sensor = NULL;
    }
    if (s_enc) {
        jpeg_enc_close(s_enc);
        s_enc = NULL;
    }
    cam_destroy_ctlr();

    if (s_sccb) {
        esp_sccb_del_i2c_io(s_sccb);
        s_sccb = NULL;
    }
    if (s_i2c_bus) {
        i2c_del_master_bus(s_i2c_bus);
        s_i2c_bus = NULL;
    }
}