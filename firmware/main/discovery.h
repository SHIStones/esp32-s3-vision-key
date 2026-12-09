/**
 * @file  discovery.h
 * @brief 局域网设备发现（UDP 广播）
 *
 * 解决的问题：不知道板子这次拿到的是哪个 IP，也懒得去路由器后台翻。
 * 上位机只要和板子在同一个热点/局域网里，发一条广播 "VISION?" 到 UDP 8099，
 * 板子就回一条 JSON，里面带 IP、域名、SSID、地址方式等，上位机据此自动填地址。
 *
 * 为什么不用 mDNS 做发现：很多路由器丢弃客户端之间的组播，甚至电脑装了代理 TUN
 * 之后组播包根本出不去（实测如此）。广播报文走的是普通二层广播，成功率更高。
 */
#pragma once

#ifdef __cplusplus
extern "C" {
#endif

/**
 * @brief 启动发现应答任务（UDP 8099）
 *
 * 必须在拿到 IP 之后调用（Wi-Fi 起来、mDNS 启动之后）。
 */
void discovery_start(void);

#ifdef __cplusplus
}
#endif