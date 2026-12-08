/**
 * @file  camera.h
 * @brief OV2640 + ESP32-S3 DVP(LCD_CAM) 采集接口
 */
#pragma once

#include <stdint.h>
#include <stdbool.h>
#include <stddef.h>
#include "esp_err.h"

#ifdef __cplusplus
extern "C" {
#endif

/** 一帧图像 (JPEG 压缩数据) */
typedef struct {
    const uint8_t *data;    /*!< 指向内部帧缓存, 调用 camera_release() 后失效 */
    size_t         len;     /*!< JPEG 数据长度 (从 SOI 到 EOI) */
    uint32_t       seq;     /*!< 帧序号, 每帧递增 */
    int            width;
    int            height;
} camera_frame_t;

typedef struct {
    uint32_t frames;        /*!< 累计有效帧数 */
    uint32_t dropped;       /*!< 队列溢出丢弃帧数 */
    float    fps;           /*!< 最近统计周期的帧率 */
    size_t   last_len;      /*!< 最近一帧长度 */
    int      width;
    int      height;
    uint32_t enc_us;        /*!< 最近一帧编码耗时(us) */
    uint32_t rowfix_us;     /*!< 最近一帧条带抑制耗时(us) */
} camera_stats_t;

/**
 * @brief 初始化 SCCB / OV2640 / DVP 控制器并开始采集
 *
 * @param width   期望分辨率宽度, 0 表示按 menuconfig 选择
 * @param height  期望分辨率高度, 0 表示按 menuconfig 选择
 *
 * @return ESP_OK 成功; 其它值为失败原因 (无传感器/无内存/DVP 初始化失败等)
 */
esp_err_t camera_init(int width, int height);

/** 取一帧 (加锁)。成功返回 true, 用完必须调用 camera_release() */
bool camera_acquire(camera_frame_t *out, uint32_t timeout_ms);

/** 释放 camera_acquire() 拿到的帧 */
void camera_release(void);

/** 获取统计数据 */
void camera_get_stats(camera_stats_t *out);

/** 释放资源 */
void camera_deinit(void);

/**
 * @brief 单帧 JPEG 的最大字节数(供上层分配发送缓冲)
 */
size_t camera_frame_max(void);

/**
 * @brief 原始 YUV422 帧的字节数(调试用: 导出未编码数据)
 */
size_t camera_raw_max(void);

/**
 * @brief 拷贝最近一帧原始 YUV422 数据(YUYV)
 * @return true 表示成功, len_out 为有效字节数
 */
bool camera_copy_raw(void *dst, size_t cap, size_t *len_out);

/**
 * @brief 无锁拷贝最近一帧 YUV422（给检测任务用）
 *
 * 与 camera_copy_raw() 的区别：不等相机任务的锁，直接读采集缓冲。
 * 代价是极小概率读到"半新半旧"的一帧（撕裂），对检测分数只有轻微抖动；
 * 收益是检测不必排在编码后面等锁——实测能少掉 60 ms 的等待。
 * 侧Effect：不再刷新 /api/pair 的"近期取过原始帧"标记，相机任务因此省掉
 * 每帧一次 153 KB 的冗余拷贝（帧率同时受益）。
 */
bool camera_copy_yuv_nolock(void *dst, size_t cap, size_t *len_out);

/**
 * @brief 直接读写传感器寄存器(bank 0=SENSOR 1=DSP), write=false 时 out 返回读值
 */
esp_err_t camera_reg_access(int bank, uint8_t reg, uint8_t val, bool write, uint8_t *out);

/**
 * @brief 逐行条带抑制开关(默认开)
 */
void camera_set_row_fix(int on);
int  camera_get_row_fix(void);
void camera_set_encode(int on);
int  camera_get_encode(void);

/**
 * @brief 开关传感器内部彩条测试图(诊断采集链路用)
 */
esp_err_t camera_set_test_pattern(int on);

/**
 * @brief 编码自检: mode 0=恒定色, 1=垂直渐变; 结果写入 dst
 */
esp_err_t camera_encode_pattern(int mode, uint8_t *dst, size_t cap, size_t *len);

#ifdef __cplusplus
}
#endif