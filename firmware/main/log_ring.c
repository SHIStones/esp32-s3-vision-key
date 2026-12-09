/**
 * @file  log_ring.c
 * @brief 日志环形缓冲 + esp_log 输出钩子
 */

#include "log_ring.h"

#include <stdio.h>
#include <stdarg.h>
#include <string.h>

#include "freertos/FreeRTOS.h"
#include "esp_log.h"

#define LOG_RING_LINES   40      /* 留 40 条，够上位机 600ms 轮询追上 */
#define LOG_LINE_MAX     160     /* 单条上限，超长截断 */

typedef struct {
    uint32_t seq;
    char     text[LOG_LINE_MAX];
} log_entry_t;

static log_entry_t        s_ring[LOG_RING_LINES];
static size_t             s_head;       /* 下一条写入位置 */
static size_t             s_count;      /* 当前有效条数 */
static uint32_t           s_next_seq = 1;
static portMUX_TYPE       s_mux = portMUX_INITIALIZER_UNLOCKED;

static void ring_push(const char *line)
{
    if (line == NULL || line[0] == '\0') {
        return;
    }
    portENTER_CRITICAL(&s_mux);
    log_entry_t *e = &s_ring[s_head];
    e->seq = s_next_seq++;
    size_t n = strlen(line);
    if (n >= LOG_LINE_MAX) {
        n = LOG_LINE_MAX - 1;
    }
    memcpy(e->text, line, n);
    e->text[n] = '\0';
    s_head = (s_head + 1) % LOG_RING_LINES;
    if (s_count < LOG_RING_LINES) {
        s_count++;
    }
    portEXIT_CRITICAL(&s_mux);
}

/* 钩子：先入环，再交给原来的 vprintf 打到串口 */
static int log_hook(const char *fmt, va_list ap)
{
    va_list copy;
    va_copy(copy, ap);
    char buf[LOG_LINE_MAX];
    int n = vsnprintf(buf, sizeof(buf), fmt, copy);
    va_end(copy);
    if (n > 0) {
        size_t len = strlen(buf);
        while (len > 0 && (buf[len - 1] == '\n' || buf[len - 1] == '\r')) {
            buf[--len] = '\0';
        }
        ring_push(buf);
    }
    return vprintf(fmt, ap);
}

void log_ring_init(void)
{
    s_head = 0;
    s_count = 0;
    s_next_seq = 1;
    esp_log_set_vprintf(log_hook);
}

uint32_t log_ring_last_seq(void)
{
    portENTER_CRITICAL(&s_mux);
    const uint32_t last = (s_count == 0) ? 0 : (s_next_seq - 1);
    portEXIT_CRITICAL(&s_mux);
    return last;
}

/* JSON 字符串转义：只处理 " \ 和不可见字符，UTF-8 中文原样透传 */
static size_t json_escape(const char *src, char *dst, size_t cap)
{
    size_t o = 0;
    for (size_t i = 0; src[i] != '\0' && o + 7 < cap; i++) {
        const unsigned char c = (unsigned char)src[i];
        if (c == '"' || c == '\\') {
            dst[o++] = '\\';
            dst[o++] = (char)c;
        } else if (c == '\t') {
            dst[o++] = '\\';
            dst[o++] = 't';
        } else if (c < 0x20) {
            o += (size_t)snprintf(dst + o, cap - o, "\\u%04x", c);
        } else {
            dst[o++] = (char)c;
        }
    }
    dst[o] = '\0';
    return o;
}

size_t log_ring_to_json(uint32_t since, char *out, size_t cap, uint32_t *last_seq)
{
    if (out == NULL || cap < 64) {
        if (last_seq) {
            *last_seq = since;
        }
        return 0;
    }

    size_t o = 0;
    uint32_t last = since;
    o += (size_t)snprintf(out + o, cap - o, "{\"evt\":\"logs\",\"lines\":[");
    bool first = true;
    char esc[LOG_LINE_MAX * 2];

    /* 逐条取：每次只在锁内拷一条，避免在临界区里做转义，也避免占大块栈 */
    for (size_t i = 0; i < LOG_RING_LINES; i++) {
        log_entry_t e;
        portENTER_CRITICAL(&s_mux);
        const size_t start = (s_count < LOG_RING_LINES) ? 0 : s_head;
        if (i >= s_count) {
            portEXIT_CRITICAL(&s_mux);
            break;
        }
        e = s_ring[(start + i) % LOG_RING_LINES];
        portEXIT_CRITICAL(&s_mux);

        if (e.seq <= since || e.seq <= last) {
            continue;
        }
        json_escape(e.text, esc, sizeof(esc));
        const int need = (int)strlen(esc) + 40;
        if (o + (size_t)need >= cap) {
            break;      /* 缓冲不够就先给这些，剩下的下次轮询继续拿 */
        }
        o += (size_t)snprintf(out + o, cap - o, "%s{\"s\":%u,\"t\":\"%s\"}",
                             first ? "" : ",", (unsigned)e.seq, esc);
        first = false;
        last = e.seq;
    }
    o += (size_t)snprintf(out + o, cap - o, "],\"last\":%u}", (unsigned)last);
    if (last_seq) {
        *last_seq = last;
    }
    return o;
}