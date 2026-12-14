/**
 * @file detect_task.h
 * @brief 人脸 + 人体（行人）周期检测任务。
 *
 * 按配置周期（默认 500ms）取最近一帧摄像头 YUYV 画面，分别跑人脸模型与
 * 人体模型；超过置信度阈值记为命中，通过冷却时间后经 BLE HID 发送配置的
 * 按键组合。检测与触发状态可被上位机串口查询。
 */
#pragma once

#include <stdint.h>
#include <stdbool.h>

#ifdef __cplusplus
extern "C" {
#endif

typedef struct {
    int      face_count;        /* 本周期检出的人脸数（过阈值） */
    int      person_count;      /* 本周期检出的人体数（过阈值） */
    float    last_face_score;   /* 本帧"达标"候选的最高分（无达标候选时为 0） */
    float    last_person_score;
    float    raw_face_score;    /* 本帧全部候选中的人脸最高分（未按阈值截断，0=模型无任何输出） */
    float    raw_person_score;
    bool     last_hit;          /* 最近一次是否真正触发了按键 */
    char     last_hit_kind[8];  /* "face" / "person" */
    float    last_hit_score;
    float    last_hit_thresh;   /* 本次命中所用阈值（人脸/人体各自的阈值） */
    int      last_hit_box[4];   /* [x1,y1,x2,y2]，320×240 坐标系 */
    uint32_t last_hit_ts;       /* 设备 uptime 秒 */
    bool     armed;             /* true=可触发；false=刚触发过，等目标离开再武装 */
    bool     ble_connected;
} detect_status_t;

/** 启动检测任务（模型懒加载在任务内完成）。重复调用安全。 */
void detect_task_start(void);

/** 停止检测任务并释放模型。 */
void detect_task_stop(void);

/** 取当前状态副本。 */
void detect_get_status(detect_status_t *out);

/** 手动触发一次当前配置的按键（供上位机测试按钮）。 */
void detect_trigger_test(void);

#ifdef __cplusplus
}
#endif
