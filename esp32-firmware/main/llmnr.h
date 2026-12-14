/**
 * @file  llmnr.h
 * @brief 极简 LLMNR 应答器：让 Windows 能直接用主机名（不带 .local）访问板子。
 */
#pragma once

#ifdef __cplusplus
extern "C" {
#endif

/**
 * @brief 启动 LLMNR 应答任务（UDP 5355）
 *
 * 与 mDNS 互补：
 *   - mDNS  → http://esp32cam.local/  浏览器（Chrome/Edge/macOS/iOS）可用
 *   - LLMNR → http://esp32cam/        Windows 系统解析器可用（ping、curl、任意程序）
 */
void llmnr_start(void);

#ifdef __cplusplus
}
#endif