/**
 * @file  log_ring.h
 * @brief 把串口日志同步留存一份到内存环形缓冲，供 HTTP /api/logs 拉取
 *
 * 目的：上位机在"只有网络、没插串口"的情况下也能看到设备打印（含命中、分数、网络状态），
 * 做法是挂钩 esp_log_set_vprintf，每条日志先入环再照常打到串口，两边不互相影响。
 */

#pragma once

#include <stddef.h>
#include <stdint.h>

#ifdef __cplusplus
extern "C" {
#endif

/** 安装日志钩子（app_main 里尽早调用，越早越能抓到启动日志） */
void log_ring_init(void);

/** 最新一条日志的序号（0 表示当前没有日志） */
uint32_t log_ring_last_seq(void);

/**
 * 把序号 > since 的日志输出成 JSON 片段。
 * @param out     输出缓冲
 * @param cap     缓冲大小
 * @param last_seq 成功时写入本次返回的最后一条序号（无内容则写 since）
 * @return 实际写入的字节数（不含结尾 '\0'）
 */
size_t log_ring_to_json(uint32_t since, char *out, size_t cap, uint32_t *last_seq);

#ifdef __cplusplus
}
#endif