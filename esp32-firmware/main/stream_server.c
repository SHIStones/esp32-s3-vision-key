/**
 * @file  stream_server.c
 * @brief Wi-Fi (STA 优先, 失败回落 AP) + HTTP 图像服务
 *
 * 说明: 本板 USB-C 的 D+/D- 在原理图上未连接, 只能供电, 无法走 USB CDC 传图,
 *       所以图像通过 Wi-Fi + HTTP 输出。
 *       默认让板子作为 STA 连到 menuconfig 配置的路由器, 电脑/手机在同一个局域网里
 *       直接用板子拿到的 IP 访问; 连不上路由器时自动退回自己开热点, 保证总能用。
 */

#include <string.h>
#include <stdio.h>
#include <stdlib.h>
#include <stdint.h>
#include "sdkconfig.h"
#include "freertos/FreeRTOS.h"
#include "freertos/task.h"
#include "freertos/semphr.h"
#include "esp_log.h"
#include "esp_err.h"
#include "esp_heap_caps.h"
#include "esp_timer.h"
#include "esp_check.h"
#include "esp_netif.h"
#include "esp_event.h"
#include "esp_wifi.h"
#include "esp_http_server.h"
#include "mdns.h"
#include "lwip/sockets.h"
#include "netinet/tcp.h"

#include "camera.h"
#include "stream_server.h"
#include "config_store.h"
#include "llmnr.h"
#include "discovery.h"
#include "log_ring.h"
#include "status_led.h"

static const char *TAG = "http";

static httpd_handle_t s_server;
static esp_netif_t   *s_netif_sta;
static esp_netif_t   *s_netif_ap;
static SemaphoreHandle_t s_got_ip;

/* 记录当前可用访问地址, 供日志和 /api/info 使用 */
static char s_ip_str[16] = "0.0.0.0";
static char s_host_str[33] = "esp32cam";   /* mDNS 主机名，不含 .local */
static bool s_mdns_up;
static bool s_ap_mode;
static volatile bool s_suppress_reconnect;

/* Wi-Fi 连接状态机：上位机靠这几个量回答"到底连没连上路由器、为什么没连上" */
typedef enum {
    WIFI_ST_DISABLED = 0,   /* 编译期没配 SSID，直接开热点 */
    WIFI_ST_CONNECTING,     /* 正在连/正在重连 */
    WIFI_ST_CONNECTED,      /* 已拿到 IP */
    WIFI_ST_FAILED,         /* 连不上，已回落 AP */
    WIFI_ST_AP,             /* 热点已就绪（AP 回落） */
} wifi_state_t;

static volatile wifi_state_t s_wifi_state = WIFI_ST_DISABLED;
static char s_target_ssid[33];   /* 编译期配置的路由器 SSID，供上位机显示 */
static char s_fail_reason[96];   /* 最近一次失败原因（中文 + 原因码，直接给用户看） */
static volatile int s_rssi;      /* 最近一次拿到的信号强度 */

/* ------------------------------ 首页 ------------------------------ */

static const char INDEX_HTML[] =
    "<!DOCTYPE html><html lang=\"zh-CN\"><head><meta charset=\"utf-8\">"
    "<meta name=\"viewport\" content=\"width=device-width,initial-scale=1\">"
    "<title>ESP32-S3 OV2640</title>"
    "<style>"
    "body{margin:0;background:#111;color:#ddd;font:14px/1.5 -apple-system,Segoe UI,sans-serif;"
    "display:flex;flex-direction:column;align-items:center;padding:16px}"
    "h1{font-size:16px;font-weight:600;margin:8px 0 12px;letter-spacing:.5px}"
    "img{width:100%;max-width:720px;border-radius:8px;background:#000;border:1px solid #333}"
    ".bar{display:flex;gap:8px;flex-wrap:wrap;justify-content:center;margin:12px 0}"
    "a,button{color:#ddd;background:#222;border:1px solid #3a3a3a;border-radius:6px;"
    "padding:8px 14px;text-decoration:none;font-size:13px;cursor:pointer}"
    "a:hover,button:hover{background:#2d2d2d}"
    "pre{margin:8px 0 0;font-size:12px;color:#8fd;max-width:720px;white-space:pre-wrap;text-align:left}"
    "</style></head><body>"
    "<h1>ESP32-S3-WROOM-1-N16R8 + OV2640</h1>"
    "<img id=\"v\" src=\"/stream\" alt=\"MJPEG\">"
    "<div class=\"bar\">"
    "<a href=\"/snapshot\" target=\"_blank\">抓拍一张</a>"
    "<button onclick=\"info()\">状态</button>"
    "<a href=\"/stream\">重连视频流</a>"
    "</div>"
    "<pre id=\"o\">--</pre>"
    "<script>"
    "async function info(){try{const r=await fetch('/api/info');document.getElementById('o')"
    ".textContent=JSON.stringify(await r.json(),null,2)}catch(e){document.getElementById('o')"
    ".textContent='请求失败: '+e}}"
    "document.getElementById('v').onerror=function(){setTimeout(()=>{this.src='/stream?t='+Date.now()},1000)};"
    "setInterval(info,3000);info();"
    "</script></body></html>";

static esp_err_t index_get(httpd_req_t *req)
{
    httpd_resp_set_type(req, "text/html; charset=utf-8");
    httpd_resp_set_hdr(req, "Cache-Control", "no-store");
    return httpd_resp_send(req, INDEX_HTML, HTTPD_RESP_USE_STRLEN);
}

/* ------------------------------ 发送缓冲 ------------------------------ */

/* 每帧先在 PSRAM 里拷一份再发送: 发送期间不占用采集锁, 采集不会被网络拖慢 */
static uint8_t *tx_buf_alloc(size_t *cap_out)
{
    size_t cap = camera_frame_max();
    if (cap == 0) {
        cap = 128 * 1024;
    }
    uint8_t *p = heap_caps_malloc(cap, MALLOC_CAP_SPIRAM | MALLOC_CAP_8BIT);
    if (p == NULL) {
        p = heap_caps_malloc(cap, MALLOC_CAP_INTERNAL | MALLOC_CAP_8BIT);
    }
    if (cap_out) {
        *cap_out = cap;
    }
    return p;
}

static bool grab_frame_copy(void *dst, size_t cap, size_t *len_out)
{
    camera_frame_t f;
    if (!camera_acquire(&f, 3000)) {
        return false;
    }
    bool ok = (f.len > 0 && f.len <= cap);
    if (ok) {
        memcpy(dst, f.data, f.len);
        *len_out = f.len;
    }
    camera_release();          /* 拷完立刻放锁, 编码任务可以继续出帧 */
    return ok;
}

/* ------------------------------ 单张抓拍 ------------------------------ */

static esp_err_t snapshot_get(httpd_req_t *req)
{
    size_t   cap = 0;
    size_t   len = 0;
    uint8_t *buf = tx_buf_alloc(&cap);
    if (buf == NULL) {
        return httpd_resp_send_err(req, HTTPD_500_INTERNAL_SERVER_ERROR, "no mem");
    }
    if (!grab_frame_copy(buf, cap, &len)) {
        free(buf);
        ESP_LOGW(TAG, "/snapshot: 取帧失败");
        return httpd_resp_send_err(req, HTTPD_500_INTERNAL_SERVER_ERROR, "camera timeout");
    }

    char len_str[16];
    snprintf(len_str, sizeof(len_str), "%u", (unsigned)len);
    httpd_resp_set_type(req, "image/jpeg");
    httpd_resp_set_hdr(req, "Content-Length", len_str);
    httpd_resp_set_hdr(req, "Cache-Control", "no-store");
    httpd_resp_set_hdr(req, "Access-Control-Allow-Origin", "*");

    esp_err_t err = httpd_resp_send(req, (const char *)buf, len);
    free(buf);

    if (err != ESP_OK) {
        ESP_LOGW(TAG, "/snapshot: 发送失败 %s", esp_err_to_name(err));
    }
    return err;
}

/* ------------------------------ MJPEG 推流 ------------------------------ */

#define STREAM_BOUNDARY "frame"
#define HDR_RESERVE      128        /* 发送缓冲头部留给 multipart 边界头 */

static volatile uint32_t s_stream_gen;      /* 当前"合法"推流的代号, 新客户端接入即递增 */
static volatile int      s_stream_clients;  /* 正在跑的推流任务数 */
static volatile uint32_t s_stream_frames;   /* 最近一次推流发出的帧数 */

typedef struct {
    httpd_req_t *req;
    uint32_t     gen;
} stream_ctx_t;

/**
 * @brief 独立任务里推流
 *
 * HTTP 服务器只有一个任务, 如果直接在 handler 里死循环, /snapshot、/api/info
 * 就再也得不到响应。所以用 httpd_req_async_handler_begin() 把这个 socket
 * 交给独立任务, 让 httpd 任务立刻回去接别的请求。
 */
static void stream_task(void *arg)
{
    stream_ctx_t *ctx = (stream_ctx_t *)arg;
    httpd_req_t  *req = ctx->req;
    const uint32_t gen = ctx->gen;
    free(ctx);
    s_stream_clients++;

    /* 关掉 Nagle: MJPEG 每帧都是一串小段, 开 Nagle 会被延迟 ACK 卡住,
     * 实测帧率会被压到 22fps 左右 */
    {
        int fd = httpd_req_to_sockfd(req);
        if (fd >= 0) {
            int nodelay = 1;
            setsockopt(fd, IPPROTO_TCP, TCP_NODELAY, &nodelay, sizeof(nodelay));
        }
    }

    size_t   cap = 0;
    size_t   len = 0;
    uint8_t *buf = tx_buf_alloc(&cap);
    uint32_t sent = 0;

    if (buf == NULL) {
        httpd_resp_send_err(req, HTTPD_500_INTERNAL_SERVER_ERROR, "no mem");
        goto done;
    }

    httpd_resp_set_type(req, "multipart/x-mixed-replace;boundary=" STREAM_BOUNDARY);
    httpd_resp_set_hdr(req, "Cache-Control", "no-store");
    httpd_resp_set_hdr(req, "Access-Control-Allow-Origin", "*");
    httpd_resp_set_hdr(req, "Connection", "close");

    ESP_LOGI(TAG, "/stream: 客户端接入");

    const TickType_t period = pdMS_TO_TICKS(1000 / CONFIG_CAM_STREAM_FPS);
    (void)period;
    int  fail = 0;

    while (gen == s_stream_gen) {
        /* 边界头 + JPEG + CRLF 一次性 send 出去(拆成 3 次 chunk 会引出
         * Nagle/延迟 ACK, 帧率腰斩)。做法: JPEG 固定放在 buf+HDR_RESERVE,
         * 头部右对齐贴着它写 —— 这样头部长度怎么变都不会压到 JPEG 首字节。 */
        if (!grab_frame_copy(buf + HDR_RESERVE, cap - HDR_RESERVE - 2, &len)) {
            if (++fail >= 10) {
                ESP_LOGW(TAG, "/stream: 连续取帧失败, 结束推流");
                break;
            }
            vTaskDelay(pdMS_TO_TICKS(100));
            continue;
        }
        fail = 0;

        char hdr[96];
        int hlen = snprintf(hdr, sizeof(hdr),
                            "--" STREAM_BOUNDARY "\r\n"
                            "Content-Type: image/jpeg\r\n"
                            "Content-Length: %u\r\n\r\n", (unsigned)len);
        if (hlen <= 0 || hlen > HDR_RESERVE) {
            continue;                       /* 不可能发生, 防御性跳过 */
        }
        memcpy(buf + HDR_RESERVE - hlen, hdr, hlen);
        buf[HDR_RESERVE + len]     = '\r';
        buf[HDR_RESERVE + len + 1] = '\n';

        esp_err_t err = httpd_resp_send_chunk(req, (const char *)(buf + HDR_RESERVE - hlen),
                                              hlen + len + 2);
        if (err != ESP_OK) {
            ESP_LOGI(TAG, "/stream: 客户端断开 (已发 %u 帧, %s)", (unsigned)sent,
                     esp_err_to_name(err));
            break;
        }
        sent++;
        s_stream_frames = sent;
        /* 不额外 vTaskDelay: camera_acquire 本身就在等下一帧,
         * 再睡一个帧周期等于把帧率砍半(实测 25fps 掉到 11.7fps)。 */
    }

done:
    if (buf) {
        free(buf);
    }
    s_stream_clients--;
    esp_err_t e = httpd_req_async_handler_complete(req);
    ESP_LOGI(TAG, "/stream: 推流结束 (共发 %u 帧, %s)", (unsigned)sent, esp_err_to_name(e));
    vTaskDelete(NULL);
}

static esp_err_t stream_get(httpd_req_t *req)
{
    httpd_req_t *areq = NULL;
    esp_err_t err = httpd_req_async_handler_begin(req, &areq);
    if (err != ESP_OK) {
        ESP_LOGE(TAG, "/stream: async handler 启动失败 %s", esp_err_to_name(err));
        return err;
    }

    /* 新客户端接入时把旧推流任务"踢下线"(旧任务看到代号变化就退出),
     * 这样一个客户端断了立刻能重连, 不用等超时, 也不会让 httpd 任务阻塞 */
    s_stream_gen++;
    stream_ctx_t *ctx = calloc(1, sizeof(*ctx));
    if (ctx == NULL) {
        httpd_req_async_handler_complete(areq);
        return httpd_resp_send_err(req, HTTPD_500_INTERNAL_SERVER_ERROR, "no mem");
    }
    ctx->req = areq;
    ctx->gen = s_stream_gen;

    if (xTaskCreate(stream_task, "mjpeg", 6144, ctx, 4, NULL) != pdPASS) {
        free(ctx);
        httpd_req_async_handler_complete(areq);
        return httpd_resp_send_err(req, HTTPD_500_INTERNAL_SERVER_ERROR, "no task");
    }
    return ESP_OK;
}

/* ------------------------------ 原始 YUV 导出(调试) ------------------------------ */

static esp_err_t raw_get(httpd_req_t *req)
{
    size_t cap = camera_raw_max();
    if (cap == 0) {
        return httpd_resp_send_err(req, HTTPD_500_INTERNAL_SERVER_ERROR, "raw disabled");
    }
    uint8_t *buf = heap_caps_malloc(cap, MALLOC_CAP_SPIRAM | MALLOC_CAP_8BIT);
    if (buf == NULL) {
        return httpd_resp_send_err(req, HTTPD_500_INTERNAL_SERVER_ERROR, "no mem");
    }
    size_t len = 0;
    if (!camera_copy_raw(buf, cap, &len)) {
        free(buf);
        return httpd_resp_send_err(req, HTTPD_500_INTERNAL_SERVER_ERROR, "raw timeout");
    }
    char len_str[16];
    snprintf(len_str, sizeof(len_str), "%u", (unsigned)len);
    httpd_resp_set_type(req, "application/octet-stream");
    httpd_resp_set_hdr(req, "Content-Length", len_str);
    httpd_resp_set_hdr(req, "X-Width", "?");
    esp_err_t err = httpd_resp_send(req, (const char *)buf, len);
    free(buf);
    return err;
}

/* ------------------------------ 彩条测试图 ------------------------------ */

/**
 * @brief /api/testpat?v=1|0  开关传感器内部彩条(诊断采集链路用)
 *       彩条是纯竖条, 正常采集时每一行数据应完全一致, 出现横带即采集出错
 */
static esp_err_t testpat_get(httpd_req_t *req)
{
    char q[16] = {0};
    int  on = 1;
    if (httpd_req_get_url_query_str(req, q, sizeof(q)) == ESP_OK) {
        char v[8] = {0};
        if (httpd_query_key_value(q, "v", v, sizeof(v)) == ESP_OK) {
            on = (v[0] == '0') ? 0 : 1;
        }
    }
    esp_err_t err = camera_set_test_pattern(on);
    char buf[64];
    snprintf(buf, sizeof(buf), "{\"testpat\":%d,\"err\":\"%s\"}", on, esp_err_to_name(err));
    httpd_resp_set_type(req, "application/json");
    httpd_resp_set_hdr(req, "Cache-Control", "no-store");
    return httpd_resp_send(req, buf, HTTPD_RESP_USE_STRLEN);
}

/* ------------------------------ 行带抑制开关 ------------------------------ */

static int q_int(httpd_req_t *req, const char *key)
{
    char q[64] = {0};
    char v[16] = {0};
    if (httpd_req_get_url_query_str(req, q, sizeof(q)) != ESP_OK) {
        return -1;
    }
    if (httpd_query_key_value(q, key, v, sizeof(v)) != ESP_OK) {
        return -1;
    }
    return (int)strtol(v, NULL, 0);
}

static esp_err_t rowfix_get(httpd_req_t *req)
{
    int v = q_int(req, "v");
    if (v >= 0) {
        camera_set_row_fix(v);
    }
    char buf[48];
    snprintf(buf, sizeof(buf), "{\"rowfix\":%d}", camera_get_row_fix());
    httpd_resp_set_type(req, "application/json");
    httpd_resp_set_hdr(req, "Cache-Control", "no-store");
    return httpd_resp_send(req, buf, HTTPD_RESP_USE_STRLEN);
}

/* ------------------------------ 寄存器调试 ------------------------------ */

/**
 * @brief /api/enc?v=0|1  临时关闭/打开 JPEG 编码(诊断 PSRAM 争用用)
 */
static esp_err_t enc_get(httpd_req_t *req)
{
    int v = q_int(req, "v");
    if (v >= 0) {
        camera_set_encode(v);
    }
    char buf[40];
    snprintf(buf, sizeof(buf), "{\"encode\":%d}", camera_get_encode());
    httpd_resp_set_type(req, "application/json");
    httpd_resp_set_hdr(req, "Cache-Control", "no-store");
    return httpd_resp_send(req, buf, HTTPD_RESP_USE_STRLEN);
}

/**
 * @brief /api/reg?bank=0&dump=1            整 bank 读回(0x00-0xFF)
 *        /api/reg?bank=0&reg=0x13&v=0x00   写寄存器
 */
static esp_err_t reg_get(httpd_req_t *req)
{
    int bank = q_int(req, "bank");
    if (bank < 0) {
        bank = 0;
    }
    int dump = q_int(req, "dump");
    int reg  = q_int(req, "reg");
    int val  = q_int(req, "v");

    if (dump > 0) {
        char *buf = malloc(512 + 8);
        if (buf == NULL) {
            return httpd_resp_send_err(req, HTTPD_500_INTERNAL_SERVER_ERROR, "no mem");
        }
        int n = 0;
        for (int i = 0; i < 256; i++) {
            uint8_t r = 0;
            if (camera_reg_access(bank, (uint8_t)i, 0, false, &r) != ESP_OK) {
                n += snprintf(buf + n, 8, "??");
            } else {
                n += snprintf(buf + n, 8, "%02x", r);
            }
            if (n > 500) {
                break;
            }
        }
        buf[n] = 0;
        httpd_resp_set_type(req, "text/plain");
        return httpd_resp_send(req, buf, HTTPD_RESP_USE_STRLEN);
    }

    if (reg >= 0) {
        uint8_t out = 0;
        bool write = (val >= 0);
        esp_err_t err = camera_reg_access(bank, (uint8_t)reg, (uint8_t)val, write, &out);
        if (write && err == ESP_OK) {
            /* 写完回读, 方便确认寄存器真的写进去了 */
            camera_reg_access(bank, (uint8_t)reg, 0, false, &out);
        }
        char rbuf[80];
        snprintf(rbuf, sizeof(rbuf), "{\"reg\":%d,\"write\":%d,\"val\":%d,\"err\":\"%s\"}",
                 reg, write ? 1 : 0, out, esp_err_to_name(err));
        httpd_resp_set_type(req, "application/json");
        return httpd_resp_send(req, rbuf, HTTPD_RESP_USE_STRLEN);
    }
    return httpd_resp_send_err(req, HTTPD_400_BAD_REQUEST, "need reg or dump");
}

/* ------------------------------ 同帧原始+JPEG ------------------------------ */

/**
 * @brief /api/pair 返回同一帧的原始 YUV 与编码后的 JPEG:
 *        头 8 字节 = jpg_len(LE32) + yuv_len(LE32), 之后是 JPEG 与 YUV 数据
 *        用于判断条纹是采集侧还是编码侧造成的
 */
static esp_err_t pair_get(httpd_req_t *req)
{
    size_t jcap = camera_frame_max();
    size_t ycap = camera_raw_max();
    if (jcap == 0 || ycap == 0) {
        return httpd_resp_send_err(req, HTTPD_500_INTERNAL_SERVER_ERROR, "disabled");
    }
    uint8_t *buf = heap_caps_malloc(jcap + ycap + 8, MALLOC_CAP_SPIRAM | MALLOC_CAP_8BIT);
    if (buf == NULL) {
        return httpd_resp_send_err(req, HTTPD_500_INTERNAL_SERVER_ERROR, "no mem");
    }

    size_t jlen = 0, ylen = 0;
    camera_frame_t f;
    if (!camera_acquire(&f, 3000)) {
        free(buf);
        return httpd_resp_send_err(req, HTTPD_500_INTERNAL_SERVER_ERROR, "no frame");
    }
    jlen = f.len;
    memcpy(buf + 8, f.data, jlen);
    camera_release();

    /* camera_copy_raw 内部会再拿锁, 必须是上一帧之后调用;
     * 由于发布时 JPEG 与 raw 成对写入, 这里取到的仍是同一帧的数据 */
    if (!camera_copy_raw(buf + 8 + jcap, ycap, &ylen)) {
        free(buf);
        return httpd_resp_send_err(req, HTTPD_500_INTERNAL_SERVER_ERROR, "no raw");
    }
    /* raw 先放在 jcap 之后的大片空白区, 再挪到 JPEG 末尾, 让输出紧凑 */
    memmove(buf + 8 + jlen, buf + 8 + jcap, ylen);

    buf[0] = (uint8_t)(jlen & 0xff); buf[1] = (uint8_t)((jlen >> 8) & 0xff);
    buf[2] = (uint8_t)((jlen >> 16) & 0xff); buf[3] = (uint8_t)((jlen >> 24) & 0xff);
    buf[4] = (uint8_t)(ylen & 0xff); buf[5] = (uint8_t)((ylen >> 8) & 0xff);
    buf[6] = (uint8_t)((ylen >> 16) & 0xff); buf[7] = (uint8_t)((ylen >> 24) & 0xff);

    httpd_resp_set_type(req, "application/octet-stream");
    httpd_resp_set_hdr(req, "Cache-Control", "no-store");
    esp_err_t err = httpd_resp_send(req, (const char *)buf, 8 + jlen + ylen);
    free(buf);
    return err;
}

/* ------------------------------ 编码自检 ------------------------------ */

static esp_err_t enctest_get(httpd_req_t *req)
{
    char q[16] = {0};
    int  mode = 0;
    if (httpd_req_get_url_query_str(req, q, sizeof(q)) == ESP_OK) {
        char v[8] = {0};
        if (httpd_query_key_value(q, "m", v, sizeof(v)) == ESP_OK) {
            mode = (v[0] == '1') ? 1 : 0;
        }
    }
    size_t cap = camera_frame_max();
    uint8_t *buf = heap_caps_malloc(cap, MALLOC_CAP_SPIRAM | MALLOC_CAP_8BIT);
    if (buf == NULL) {
        return httpd_resp_send_err(req, HTTPD_500_INTERNAL_SERVER_ERROR, "no mem");
    }
    size_t len = 0;
    esp_err_t err = camera_encode_pattern(mode, buf, cap, &len);
    if (err != ESP_OK) {
        free(buf);
        return httpd_resp_send_err(req, HTTPD_500_INTERNAL_SERVER_ERROR, esp_err_to_name(err));
    }
    httpd_resp_set_type(req, "image/jpeg");
    httpd_resp_set_hdr(req, "Cache-Control", "no-store");
    err = httpd_resp_send(req, (const char *)buf, len);
    free(buf);
    return err;
}

/* ------------------------------ 状态 JSON ------------------------------ */

static esp_err_t info_get(httpd_req_t *req)
{
    camera_stats_t st;
    camera_get_stats(&st);

    char buf[560];
    snprintf(buf, sizeof(buf),
             "{\"module\":\"ESP32-S3-WROOM-1-N16R8\",\"sensor\":\"OV2640\","
             "\"format\":\"JPEG\",\"width\":%d,\"height\":%d,"
             "\"wifi_mode\":\"%s\",\"ip\":\"%s\","
             "\"frames\":%u,\"dropped\":%u,\"fps\":%.1f,\"last_len\":%u,"
             "\"enc_ms\":%.1f,\"rowfix_ms\":%.1f,\"encode\":%d,"
             "\"streaming\":%s,\"stream_frames\":%u,"
             "\"uptime_s\":%u,\"free_heap\":%u,\"free_psram\":%u,"
             "\"led_status\":\"%s\",\"trig_flashes\":%u,\"log_seq\":%u}",
             st.width, st.height, s_ap_mode ? "AP" : "STA", s_ip_str,
             (unsigned)st.frames, (unsigned)st.dropped,
             (double)st.fps, (unsigned)st.last_len,
             (double)st.enc_us / 1000.0, (double)st.rowfix_us / 1000.0,
             camera_get_encode(),
             s_stream_clients > 0 ? "true" : "false", (unsigned)s_stream_frames,
             (unsigned)(esp_timer_get_time() / 1000000),
             (unsigned)heap_caps_get_free_size(MALLOC_CAP_INTERNAL),
             (unsigned)heap_caps_get_free_size(MALLOC_CAP_SPIRAM),
             status_led_state_text(), (unsigned)status_led_trigger_count(),
             (unsigned)log_ring_last_seq());

    httpd_resp_set_type(req, "application/json");
    httpd_resp_set_hdr(req, "Cache-Control", "no-store");
    httpd_resp_set_hdr(req, "Access-Control-Allow-Origin", "*");
    return httpd_resp_send(req, buf, HTTPD_RESP_USE_STRLEN);
}

/* GET /api/config：把 NVS 里的配置参数以 JSON 返回（不返回热点密码明文，只报是否设了密码） */
static esp_err_t config_get(httpd_req_t *req)
{
    static char buf[1024];
    app_config_t c;
    config_store_get(&c);

    const int len = snprintf(buf, sizeof(buf),
        "{\"evt\":\"config\",\"ip\":\"%s\",\"host\":\"%s\",\"mode\":\"%s\","
        "\"detect_enable\":%s,\"face_enable\":%s,\"person_enable\":%s,"
        "\"threshold\":%.2f,\"face_threshold\":%.2f,\"person_threshold\":%.2f,"
        "\"period_ms\":%u,\"cooldown_ms\":%u,\"log_ms\":%u,\"confirm_count\":%u,"
        "\"ble_enable\":%s,\"trigger\":\"%s\",\"custom_mod\":%u,\"custom_key\":%u,"
        "\"custom_text\":\"%s\","
        "\"ap_ssid\":\"%s\",\"ap_has_password\":%s,"
        "\"net_dhcp\":%s,\"net_ip\":\"%s\",\"net_mask\":\"%s\",\"net_gw\":\"%s\","
        "\"net_dns\":\"%s\",\"mdns_host\":\"%s\","
        "\"ssid\":\"%s\",\"rssi\":%d,"
        "\"page_url\":\"http://%s/\",\"page_host_url\":\"http://%s.local/\","
        "\"mjpeg_url\":\"http://%s/stream\"}",
        s_ip_str, s_host_str, s_ap_mode ? "AP" : "STA",
        c.detect_enable ? "true" : "false",
        c.face_enable ? "true" : "false",
        c.person_enable ? "true" : "false",
        (double)c.threshold, (double)c.face_threshold, (double)c.person_threshold,
        (unsigned)c.period_ms, (unsigned)c.cooldown_ms, (unsigned)c.log_ms,
        (unsigned)c.confirm_count,
        c.ble_enable ? "true" : "false", c.trigger,
        (unsigned)c.custom_mod, (unsigned)c.custom_key, c.custom_text,
        c.ap_ssid, c.ap_password[0] ? "true" : "false",
        c.net_dhcp ? "true" : "false", c.net_ip, c.net_mask, c.net_gw,
        c.net_dns, c.mdns_host,
        stream_server_get_target_ssid(), stream_server_get_rssi(),
        s_ip_str, s_host_str, s_ip_str);

    httpd_resp_set_type(req, "application/json");
    httpd_resp_set_hdr(req, "Cache-Control", "no-store");
    httpd_resp_set_hdr(req, "Access-Control-Allow-Origin", "*");
    return httpd_resp_send(req, buf, len);
}

/* GET /api/logs?since=<seq>：把最近日志按序号增量返回。
 * 上位机没插串口时靠它拿到设备的打印（命中、分数、网络状态都在这），
 * 600ms 轮询一次即可，不带 since 则返回环里现有的最后几十条。 */
static esp_err_t logs_get(httpd_req_t *req)
{
    uint32_t since = 0;
    char q[64];
    if (httpd_req_get_url_query_str(req, q, sizeof(q)) == ESP_OK) {
        char v[16];
        if (httpd_query_key_value(q, "since", v, sizeof(v)) == ESP_OK) {
            since = (uint32_t)strtoul(v, NULL, 10);
        }
    }

    const size_t cap = 4096;
    char *buf = heap_caps_malloc(cap, MALLOC_CAP_SPIRAM | MALLOC_CAP_8BIT);
    if (buf == NULL) {
        buf = malloc(cap);
    }
    if (buf == NULL) {
        httpd_resp_send_500(req);
        return ESP_FAIL;
    }
    uint32_t last = since;
    size_t len = log_ring_to_json(since, buf, cap, &last);

    httpd_resp_set_type(req, "application/json");
    httpd_resp_set_hdr(req, "Cache-Control", "no-store");
    httpd_resp_set_hdr(req, "Access-Control-Allow-Origin", "*");
    const esp_err_t err = httpd_resp_send(req, buf, len);
    free(buf);
    return err;
}

/* ------------------------------ Wi-Fi 与 HTTP 启动 ------------------------------ */

/* 把 ESP-IDF 的断开原因码翻译成人话，直接回答"密码对不对" */
static void set_fail_reason_from_code(uint8_t reason)
{
    const char *text;
    switch (reason) {
    case WIFI_REASON_NO_AP_FOUND:
        text = "找不到该 WiFi（SSID 不对或路由器不在范围内）";
        break;
    case WIFI_REASON_AUTH_FAIL:
    case WIFI_REASON_4WAY_HANDSHAKE_TIMEOUT:
    case WIFI_REASON_HANDSHAKE_TIMEOUT:
    case WIFI_REASON_MIC_FAILURE:
        text = "密码错误";
        break;
    case WIFI_REASON_ASSOC_FAIL:
    case WIFI_REASON_CONNECTION_FAIL:
    case WIFI_REASON_NO_AP_FOUND_W_COMPATIBLE_SECURITY:
        text = "连接被拒绝（加密方式或 MAC 过滤）";
        break;
    case WIFI_REASON_BEACON_TIMEOUT:
        text = "信号丢失（距离太远）";
        break;
    default:
        text = "连接失败";
        break;
    }
    snprintf(s_fail_reason, sizeof(s_fail_reason), "%s（原因码 %u）", text, (unsigned)reason);
}

static void wifi_event_handler(void *arg, esp_event_base_t base, int32_t id, void *data)
{
    (void)arg;
    if (base == WIFI_EVENT && id == WIFI_EVENT_STA_START) {
        s_wifi_state = WIFI_ST_CONNECTING;
        status_led_set_network_up(false);      /* 还没连上：状态灯闪烁 */
        esp_wifi_connect();
    } else if (base == WIFI_EVENT && id == WIFI_EVENT_STA_DISCONNECTED) {
        wifi_event_sta_disconnected_t *d = (wifi_event_sta_disconnected_t *)data;
        if (d) {
            set_fail_reason_from_code(d->reason);
            ESP_LOGW(TAG, "STA 断开: %s", s_fail_reason);
        }
        s_wifi_state = WIFI_ST_CONNECTING;
        s_rssi = 0;
        status_led_set_network_up(false);      /* 掉线回到闪烁 */
        if (s_suppress_reconnect) {
            return;   /* 正在按新地址重连，别在这里又补一次 connect */
        }
        vTaskDelay(pdMS_TO_TICKS(1000));
        esp_wifi_connect();
    } else if (base == WIFI_EVENT && id == WIFI_EVENT_STA_CONNECTED) {
        s_wifi_state = WIFI_ST_CONNECTING;   /* 关联成功但还没拿到 IP */
    } else if (base == IP_EVENT && id == IP_EVENT_STA_GOT_IP) {
        ip_event_got_ip_t *e = (ip_event_got_ip_t *)data;
        snprintf(s_ip_str, sizeof(s_ip_str), IPSTR, IP2STR(&e->ip_info.ip));
        s_wifi_state = WIFI_ST_CONNECTED;
        s_fail_reason[0] = '\0';
        status_led_set_network_up(true);       /* 连上了：状态灯常亮 */
        ESP_LOGI(TAG, "已连接路由器, 板子 IP: %s", s_ip_str);
        if (s_got_ip) {
            xSemaphoreGive(s_got_ip);
        }
    }
}

static esp_err_t wifi_netif_common(void)
{
    ESP_RETURN_ON_ERROR(esp_netif_init(), TAG, "netif init");
    esp_err_t err = esp_event_loop_create_default();
    if (err != ESP_OK && err != ESP_ERR_INVALID_STATE) {
        return err;
    }
    wifi_init_config_t init_cfg = WIFI_INIT_CONFIG_DEFAULT();
    return esp_wifi_init(&init_cfg);
}

/* 按配置决定 STA 的寻址方式：DHCP 自动获取 / 静态地址（地址永远不变） */
static esp_err_t netif_apply_ip_config(void)
{
    app_config_t cfg;
    config_store_get(&cfg);
    snprintf(s_host_str, sizeof(s_host_str), "%s",
             cfg.mdns_host[0] != '\0' ? cfg.mdns_host : "esp32cam");

    if (cfg.net_dhcp) {
        esp_err_t derr = esp_netif_dhcpc_start(s_netif_sta);
        if (derr != ESP_OK && derr != ESP_ERR_ESP_NETIF_DHCP_ALREADY_STARTED) {
            ESP_LOGW(TAG, "启动 DHCP 客户端失败: %s", esp_err_to_name(derr));
        }
        ESP_LOGI(TAG, "地址方式: DHCP 自动获取（路由器换租约时 IP 可能变，建议用 http://%s.local/）",
                 s_host_str);
        return ESP_OK;
    }

    esp_err_t err = esp_netif_dhcpc_stop(s_netif_sta);
    if (err != ESP_OK && err != ESP_ERR_ESP_NETIF_DHCP_ALREADY_STOPPED) {
        ESP_LOGW(TAG, "停止 DHCP 客户端失败: %s", esp_err_to_name(err));
    }
    esp_netif_ip_info_t ip = {0};
    if (esp_netif_str_to_ip4(cfg.net_ip, &ip.ip) != ESP_OK ||
        esp_netif_str_to_ip4(cfg.net_mask, &ip.netmask) != ESP_OK ||
        esp_netif_str_to_ip4(cfg.net_gw, &ip.gw) != ESP_OK) {
        ESP_LOGE(TAG, "静态地址格式非法，退回 DHCP");
        esp_netif_dhcpc_start(s_netif_sta);
        return ESP_ERR_INVALID_ARG;
    }
    err = esp_netif_set_ip_info(s_netif_sta, &ip);
    if (err != ESP_OK) {
        ESP_LOGE(TAG, "设置静态 IP 失败: %s", esp_err_to_name(err));
        return err;
    }
    if (cfg.net_dns[0] != '\0') {
        esp_netif_dns_info_t dn = {0};
        dn.ip.type = ESP_IPADDR_TYPE_V4;
        if (esp_netif_str_to_ip4(cfg.net_dns, &dn.ip.u_addr.ip4) == ESP_OK) {
            esp_netif_set_dns_info(s_netif_sta, ESP_NETIF_DNS_MAIN, &dn);
        }
    }
    ESP_LOGI(TAG, "地址方式: 静态 %s / %s，网关 %s（断电重启也不会变）",
             cfg.net_ip, cfg.net_mask, cfg.net_gw);
    return ESP_OK;
}

/* 以 STA 方式连接路由器; 成功返回 ESP_OK 并填充 s_ip_str */
static esp_err_t wifi_start_sta(void)
{
    snprintf(s_target_ssid, sizeof(s_target_ssid), "%s", CONFIG_CAM_STA_SSID);
    if (strlen(CONFIG_CAM_STA_SSID) == 0) {
        s_wifi_state = WIFI_ST_DISABLED;
        return ESP_ERR_INVALID_STATE;
    }
    s_wifi_state = WIFI_ST_CONNECTING;

    s_got_ip = xSemaphoreCreateBinary();
    ESP_RETURN_ON_FALSE(s_got_ip, ESP_ERR_NO_MEM, TAG, "创建信号量失败");

    s_netif_sta = esp_netif_create_default_wifi_sta();
    /* 先定寻址方式（DHCP / 静态），再启动 Wi-Fi 才会用上这个地址 */
    netif_apply_ip_config();
    /* DHCP 主机名（option 12）：路由器会把 "esp32cam" 记进它的本地名字表，
     * 于是 Windows 的 ping/浏览器直接敲 http://esp32cam 就能通，
     * 不必依赖 .local（Windows 系统解析器默认不走 mDNS）。 */
    esp_err_t herr = esp_netif_set_hostname(s_netif_sta, s_host_str);
    if (herr != ESP_OK) {
        ESP_LOGW(TAG, "设置 DHCP 主机名失败: %s", esp_err_to_name(herr));
    }

    ESP_RETURN_ON_ERROR(esp_event_handler_instance_register(WIFI_EVENT, ESP_EVENT_ANY_ID,
                        wifi_event_handler, NULL, NULL), TAG, "注册 WIFI 事件失败");
    ESP_RETURN_ON_ERROR(esp_event_handler_instance_register(IP_EVENT, IP_EVENT_STA_GOT_IP,
                        wifi_event_handler, NULL, NULL), TAG, "注册 IP 事件失败");

    wifi_config_t wc = {0};
    strncpy((char *)wc.sta.ssid, CONFIG_CAM_STA_SSID, sizeof(wc.sta.ssid) - 1);
    strncpy((char *)wc.sta.password, CONFIG_CAM_STA_PASSWORD, sizeof(wc.sta.password) - 1);
    wc.sta.threshold.authmode = WIFI_AUTH_WPA2_PSK;

    ESP_RETURN_ON_ERROR(esp_wifi_set_mode(WIFI_MODE_STA), TAG, "set mode");
    ESP_RETURN_ON_ERROR(esp_wifi_set_config(WIFI_IF_STA, &wc), TAG, "set config");
    ESP_RETURN_ON_ERROR(esp_wifi_start(), TAG, "wifi start");

    ESP_LOGI(TAG, "正在连接路由器 \"%s\" ...", CONFIG_CAM_STA_SSID);

    if (xSemaphoreTake(s_got_ip, pdMS_TO_TICKS(20000)) != pdTRUE) {
        ESP_LOGW(TAG, "20 秒内没拿到 IP, 回落到 AP 模式");
        s_wifi_state = WIFI_ST_FAILED;
        if (s_fail_reason[0] == '\0') {
            snprintf(s_fail_reason, sizeof(s_fail_reason), "20 秒内没连上（未收到路由器响应）");
        }
        esp_wifi_stop();
        esp_netif_destroy_default_wifi(s_netif_sta);
        s_netif_sta = NULL;
        return ESP_ERR_TIMEOUT;
    }
    return ESP_OK;
}

/* 用配置里的热点参数填充 wifi_config_t（ssid 空则回落到编译期默认值） */
static void ap_config_from_store(wifi_config_t *wc)
{
    app_config_t cfg;
    config_store_get(&cfg);

    const char *ssid = (cfg.ap_ssid[0] != '\0') ? cfg.ap_ssid : CONFIG_CAM_WIFI_SSID;
    const char *pass = cfg.ap_password;

    memset(wc, 0, sizeof(*wc));
    /* SSID 最长 32 字节、可以不含结尾 0，用定长拷贝避免 -Werror=stringop-truncation */
    size_t sl = strlen(ssid);
    if (sl > sizeof(wc->ap.ssid)) sl = sizeof(wc->ap.ssid);
    memcpy(wc->ap.ssid, ssid, sl);
    wc->ap.ssid_len = sl;
    wc->ap.channel  = CONFIG_CAM_WIFI_CHANNEL;
    wc->ap.max_connection = CONFIG_CAM_WIFI_MAX_CONN;
    if (strlen(pass) >= 8) {
        size_t pl = strlen(pass);
        if (pl > sizeof(wc->ap.password) - 1) pl = sizeof(wc->ap.password) - 1;
        memcpy(wc->ap.password, pass, pl);
        wc->ap.authmode = WIFI_AUTH_WPA2_PSK;
    } else {
        wc->ap.authmode = WIFI_AUTH_OPEN;
    }
}

/* 运行期改热点名称/密码：AP 模式下按新参数重启热点；STA 模式返回 INVALID_STATE */
esp_err_t stream_server_apply_ap_config(void)
{
    if (!s_ap_mode) {
        return ESP_ERR_INVALID_STATE;
    }

    wifi_config_t wc;
    ap_config_from_store(&wc);

    esp_wifi_stop();
    esp_err_t err = esp_wifi_set_config(WIFI_IF_AP, &wc);
    if (err != ESP_OK) {
        ESP_LOGE(TAG, "应用新热点参数失败: %s", esp_err_to_name(err));
        esp_wifi_start();
        return err;
    }
    err = esp_wifi_start();
    if (err != ESP_OK) {
        ESP_LOGE(TAG, "重启热点失败: %s", esp_err_to_name(err));
        return err;
    }

    ESP_LOGI(TAG, "热点已按新配置重启: SSID=\"%s\" 密码=%s 地址=http://%s/",
             (const char *)wc.ap.ssid,
             (wc.ap.authmode == WIFI_AUTH_OPEN) ? "(开放)" : "******",
             s_ip_str);
    return ESP_OK;
}

static esp_err_t wifi_start_ap(void)
{
    s_ap_mode = true;
    /* 若是"连路由器失败后回落"，保留 FAILED 让上位机知道连过但没成功；
     * 若是压根没配 SSID，则保持 DISABLED（未配置） */
    if (s_wifi_state != WIFI_ST_FAILED) {
        s_wifi_state = WIFI_ST_AP;
    }
    s_netif_ap = esp_netif_create_default_wifi_ap();

    wifi_config_t wc;
    ap_config_from_store(&wc);
    const char *ssid = (const char *)wc.ap.ssid;

    ESP_RETURN_ON_ERROR(esp_wifi_set_mode(WIFI_MODE_AP), TAG, "set mode");
    ESP_RETURN_ON_ERROR(esp_wifi_set_config(WIFI_IF_AP, &wc), TAG, "set config");
    ESP_RETURN_ON_ERROR(esp_wifi_start(), TAG, "wifi start");

    snprintf(s_ip_str, sizeof(s_ip_str), "192.168.4.1");
    ESP_LOGI(TAG, "AP 已启动: SSID=\"%s\" 密码=%s 地址=http://%s/",
             ssid, (wc.ap.authmode == WIFI_AUTH_OPEN) ? "(开放)" : "******", s_ip_str);
    return ESP_OK;
}

static void mdns_start(void)
{
    if (mdns_init() != ESP_OK) {
        ESP_LOGW(TAG, "mDNS 启动失败, 只能用 IP 访问");
        return;
    }
    mdns_hostname_set(s_host_str);
    mdns_instance_name_set("ESP32-S3 OV2640 Camera");
    mdns_service_add(NULL, "_http", "_tcp", 80, NULL, 0);
    s_mdns_up = true;
    ESP_LOGI(TAG, "mDNS 就绪: http://%s.local/", s_host_str);
}

/* AP 回落模式下的默认 AP 配置需要先进入 AP 模式, STA 之后切模式前要 stop */
static esp_err_t wifi_start(void)
{
    ESP_RETURN_ON_ERROR(wifi_netif_common(), TAG, "wifi 通用初始化失败");

    if (wifi_start_sta() == ESP_OK) {
        ESP_LOGI(TAG, "网络就绪(STA): 局域网访问 http://%s/ 或 http://%s.local/", s_ip_str, s_host_str);
        mdns_start();
        llmnr_start();      /* 让 Windows 也能直接敲 http://%s/ 这种主机名 */
        discovery_start();  /* UDP 8099 广播：上位机不用知道 IP 也能搜到本机 */
        return ESP_OK;
    }

    /* 回落: 自己开热点 */
    ESP_LOGW(TAG, "改用 AP 模式");
    ESP_RETURN_ON_ERROR(wifi_start_ap(), TAG, "启动 AP 失败");
    /* 板子并没连上路由器，状态灯继续闪，用亮灭节奏提示"还没连 WiFi" */
    ESP_LOGW(TAG, "未连上路由器：状态灯 IO%d 保持闪烁，连上后才会常亮", CONFIG_CAM_LED_STATUS_GPIO);
    discovery_start();      /* AP 模式下同样支持发现（连上板子热点即可） */
    return ESP_OK;
}

const char *stream_server_get_ip(void)
{
    return s_ip_str;
}

const char *stream_server_get_host(void)
{
    return s_host_str;
}

esp_err_t stream_server_apply_net_config(void)
{
    if (s_ap_mode) {
        return ESP_ERR_INVALID_STATE;
    }

    app_config_t cfg;
    config_store_get(&cfg);
    snprintf(s_host_str, sizeof(s_host_str), "%s",
             cfg.mdns_host[0] != '\0' ? cfg.mdns_host : "esp32cam");
    if (s_mdns_up) {
        mdns_hostname_set(s_host_str);
        ESP_LOGI(TAG, "域名已更新: http://%s.local/", s_host_str);
    }

    ESP_LOGI(TAG, "按新地址配置重连 Wi-Fi ...");
    s_suppress_reconnect = true;
    esp_wifi_stop();
    s_wifi_state = WIFI_ST_CONNECTING;
    if (s_got_ip) {
        while (xSemaphoreTake(s_got_ip, 0) == pdTRUE) {
        }
    }
    netif_apply_ip_config();
    esp_err_t err = esp_wifi_start();
    s_suppress_reconnect = false;
    if (err != ESP_OK) {
        ESP_LOGE(TAG, "重启 Wi-Fi 失败: %s", esp_err_to_name(err));
        return err;
    }
    if (s_got_ip && xSemaphoreTake(s_got_ip, pdMS_TO_TICKS(15000)) == pdTRUE) {
        ESP_LOGI(TAG, "重连完成, 新地址 http://%s/ (http://%s.local/)", s_ip_str, s_host_str);
        return ESP_OK;
    }
    ESP_LOGW(TAG, "15 秒内没拿到新地址, 保持原配置重试中");
    return ESP_ERR_TIMEOUT;
}

bool stream_server_is_ap_mode(void)
{
    return s_ap_mode;
}

const char *stream_server_get_wifi_state(void)
{
    switch (s_wifi_state) {
    case WIFI_ST_CONNECTED:  return "connected";
    case WIFI_ST_CONNECTING: return "connecting";
    case WIFI_ST_FAILED:     return "failed";
    case WIFI_ST_AP:         return "ap";
    case WIFI_ST_DISABLED:
    default:                 return "disabled";
    }
}

const char *stream_server_get_target_ssid(void)
{
    return s_target_ssid;
}

const char *stream_server_get_fail_reason(void)
{
    return s_fail_reason;
}

int stream_server_get_rssi(void)
{
    if (s_wifi_state != WIFI_ST_CONNECTED) {
        return 0;
    }
    wifi_ap_record_t ap = {0};
    if (esp_wifi_sta_get_ap_info(&ap) == ESP_OK) {
        s_rssi = ap.rssi;
    }
    return s_rssi;
}

esp_err_t stream_server_start(void)
{
    ESP_RETURN_ON_ERROR(wifi_start(), TAG, "启动网络失败");

    httpd_config_t cfg = HTTPD_DEFAULT_CONFIG();
    cfg.server_port      = 80;
    cfg.stack_size       = 8192;
    cfg.max_uri_handlers = 12;
    cfg.max_open_sockets = 4;
    cfg.backlog_conn     = 4;
    cfg.lru_purge_enable = true;
    cfg.keep_alive_enable = false;   /* 避免客户端留半死连接占满 socket */
    /* 本工程一共注册 13 个接口，IDF 默认槽位只有 8 个，
     * 不显式放大就会出现 ESP_ERR_HTTPD_HANDLERS_FULL（/api/logs 之后的全部注册失败） */
    cfg.max_uri_handlers  = 16;
    cfg.recv_wait_timeout = 5;
    cfg.send_wait_timeout = 5;

    esp_err_t err = httpd_start(&s_server, &cfg);
    if (err != ESP_OK) {
        ESP_LOGE(TAG, "httpd_start 失败: %s", esp_err_to_name(err));
        return err;
    }

    const httpd_uri_t uris[] = {
        { .uri = "/",          .method = HTTP_GET, .handler = index_get,    .user_ctx = NULL },
        { .uri = "/stream",    .method = HTTP_GET, .handler = stream_get,   .user_ctx = NULL },
        { .uri = "/snapshot",  .method = HTTP_GET, .handler = snapshot_get, .user_ctx = NULL },
        { .uri = "/api/info",  .method = HTTP_GET, .handler = info_get,     .user_ctx = NULL },
        { .uri = "/api/config", .method = HTTP_GET, .handler = config_get,  .user_ctx = NULL },
        { .uri = "/api/logs",  .method = HTTP_GET, .handler = logs_get,    .user_ctx = NULL },
        { .uri = "/raw.yuv",   .method = HTTP_GET, .handler = raw_get,      .user_ctx = NULL },
        { .uri = "/api/testpat", .method = HTTP_GET, .handler = testpat_get, .user_ctx = NULL },
        { .uri = "/api/enctest", .method = HTTP_GET, .handler = enctest_get, .user_ctx = NULL },
        { .uri = "/api/pair",    .method = HTTP_GET, .handler = pair_get,     .user_ctx = NULL },
        { .uri = "/api/reg",     .method = HTTP_GET, .handler = reg_get,      .user_ctx = NULL },
        { .uri = "/api/rowfix",  .method = HTTP_GET, .handler = rowfix_get,   .user_ctx = NULL },
        { .uri = "/api/enc",     .method = HTTP_GET, .handler = enc_get,      .user_ctx = NULL },
    };
    for (size_t i = 0; i < sizeof(uris) / sizeof(uris[0]); i++) {
        err = httpd_register_uri_handler(s_server, &uris[i]);
        if (err != ESP_OK) {
            ESP_LOGE(TAG, "注册 %s 失败: %s", uris[i].uri, esp_err_to_name(err));
            return err;
        }
    }

    ESP_LOGI(TAG, "HTTP 服务已就绪, 端口 80 -> http://%s/", s_ip_str);
    return ESP_OK;
}