/**
 * @file  camera_pins.h
 * @brief SerialLink 主板 OV2640 摄像头接口引脚定义
 *
 * 依据: SCH_Schematic1_2026-12-05.pdf (P1) 与 BOM
 *       FPC1 = AFC24-S24FIA-00 (24pin, 0.5mm), 模组 ESP32-S3-WROOM-1-N16R8
 *
 * 连接关系 (摄像头 24pin 定义 -> 原理图网络 -> ESP32-S3 GPIO):
 *   01 NC              --  未连接
 *   02 AGND            --  GND
 *   03 SIO-D  (SDA)    ->  I2C1_SDA  -> IO8    (5.1k 上拉至 2V8)
 *   04 AVDD            ->  2V8       -- 由 U8 ME6211C28M5G-N 供电
 *   05 SIO-C  (SCL)    ->  I2C1_SCL  -> IO9    (5.1k 上拉至 2V8)
 *   06 RESET           ->  5.1k 上拉至 2V8, 未接 GPIO (固定为"非复位")
 *   07 VSYNC           ->  DCMI_VSYNC-> IO21
 *   08 PWDN            ->  10k 下拉至 GND, 未接 GPIO (固定为"不省电")
 *   09 HREF            ->  DCMI_HSYNC-> IO38
 *   10 DVDD            ->  1V5       -- 由 U9 ME6211C15M5G-N 供电
 *   11 DOVDD           ->  2V8
 *   12 Y9              ->  DCMI_D7   -> IO39
 *   13 MCLK (XCLK)     ->  DCMI_CLK  -> IO40   (ESP32-S3 输出 20MHz)
 *   14 Y8              ->  DCMI_D6   -> IO41
 *   15 DGND            --  GND
 *   16 Y7              ->  DCMI_D5   -> IO42
 *   17 PCLK            ->  DCMI_PCLK -> IO11
 *   18 Y6              ->  DCMI_D4   -> IO12
 *   19 Y2              ->  DCMI_D0   -> IO13
 *   20 Y5              ->  DCMI_D3   -> IO3
 *   21 Y3              ->  DCMI_D1   -> IO47
 *   22 Y4              ->  DCMI_D2   -> IO14
 *   23 Y1              --  R29 0R/NC, 8bit DVP 不使用
 *   24 Y0              --  R30 0R/NC 到 GND, 8bit DVP 不使用
 */

#pragma once

/* SCCB (与 I2C 兼容的摄像头控制总线) */
#define CAM_PIN_SCCB_SDA    8
#define CAM_PIN_SCCB_SCL    9

/* 时钟与同步 */
#define CAM_PIN_XCLK        40      /* ESP32-S3 -> 摄像头 MCLK */
#define CAM_PIN_PCLK        11      /* 摄像头 -> ESP32-S3 像素时钟 */
#define CAM_PIN_VSYNC       21      /* 帧同步 */
#define CAM_PIN_HREF        38      /* 行有效 (DE) */

/* 8bit 数据总线 Y2..Y9 -> D0..D7 */
#define CAM_PIN_D0          13
#define CAM_PIN_D1          47
#define CAM_PIN_D2          14
#define CAM_PIN_D3          3
#define CAM_PIN_D4          12
#define CAM_PIN_D5          42
#define CAM_PIN_D6          41
#define CAM_PIN_D7          39

/* 复位与掉电: 本板上由电阻固定电平, 未连接 GPIO */
#define CAM_PIN_PWDN        (-1)    /* 10k 下拉到 GND -> 摄像头一直工作 */
#define CAM_PIN_RESET       (-1)    /* 5.1k 上拉到 2V8 -> 摄像头一直不复位 */

/* SCCB 速率: OV2640 支持到 400kHz, 100kHz 更稳 */
#define CAM_SCCB_FREQ_HZ    (100 * 1000)

/* XCLK 频率: OV2640 数据手册上限 24MHz, 官方配置使用 20MHz。
 * 由 menuconfig 的 CAM_XCLK_MHZ 决定 (降频可改善 DVP 信号裕量, 但帧率同比下降) */
#ifdef CONFIG_CAM_XCLK_MHZ
#define CAM_XCLK_FREQ_HZ    (CONFIG_CAM_XCLK_MHZ * 1000 * 1000)
#else
#define CAM_XCLK_FREQ_HZ    (20 * 1000 * 1000)
#endif