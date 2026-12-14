/**
 * @file serial_protocol.h
 * @brief 上位机串口配置协议解析（UART0 控制台，115200，一行一 JSON）。
 *
 * 协议报文见 docs/PROTOCOL.md。本模块负责：读取上位机命令、校验并下发配置、
 * 应答 get/set、周期性推送状态、在命中边沿推送 hit 事件。
 */
#pragma once

#ifdef __cplusplus
extern "C" {
#endif

/** 启动串口协议解析任务。 */
void serial_protocol_init(void);

#ifdef __cplusplus
}
#endif
