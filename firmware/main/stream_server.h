/**
 * @file  stream_server.h
 * @brief Wi-Fi (STA 优先, 失败回落 AP) + HTTP 图像服务
 *        (MJPEG 推流 / 单张抓拍 / 状态查询)
 */
#pragma once

#include "esp_err.h"
#include <stdbool.h>

#ifdef __cplusplus
extern "C" {
#endif

/**
 * @brief 启动网络(STA 连路由器, 失败则开 AP)、启动 HTTP 服务并注册摄像头接口
 *
 * 接口:
 *   GET /           预览网页 (自动加载 MJPEG)
 *   GET /stream     multipart/x-mixed-replace MJPEG 流
 *   GET /snapshot   单张 JPEG
 *   GET /api/info   JSON 统计信息(含 IP / 模式 / 帧率)
 */
esp_err_t stream_server_start(void);

/**
 * @brief 取当前可访问的 IP 字符串(STA 为路由器分配的地址, AP 模式为 192.168.4.1)
 */
const char *stream_server_get_ip(void);

/**
 * @brief 当前是否回落为 AP 模式
 *
 * true  = 没连上路由器，板子自己开热点（地址 192.168.4.1，电脑需连该热点才能访问）
 * false = 已连上路由器，与板子处在同一局域网即可访问
 */
bool stream_server_is_ap_mode(void);

/**
 * @brief 运行期应用配置里的热点名称/密码
 *
 * 仅在 AP 模式下生效（重启热点，SSID/密码立即变化）；STA 模式返回 ESP_ERR_INVALID_STATE，
 * 新参数已存 NVS，下次回落 AP 时使用。
 */
esp_err_t stream_server_apply_ap_config(void);

#ifdef __cplusplus
}
#endif