/**
 * @file detect_task.cpp
 * @brief 人脸/人体周期检测任务实现（esp-dl）。
 *
 * 帧来源：camera 模块提供的最近一帧 YUYV（与推流同一采集链路，只读副本，
 * 不改动原采集/编码/推流）。模型在本任务内独占运行，不与采集/编码任务
 * 并发调用同一模型实例。
 */
#include "detect_task.h"
#include "config_store.h"
#include "ble_hid_kbd.h"
#include "camera.h"

#include "human_face_detect.hpp"
#include "pedestrian_detect.hpp"
#include "dl_image_define.hpp"
#include "dl_detect_define.hpp"

#include "esp_log.h"
#include "esp_heap_caps.h"
#include "esp_system.h"
#include "esp_timer.h"
#include "freertos/FreeRTOS.h"
#include "freertos/task.h"
#include "freertos/semphr.h"

#include <string.h>
#include <string>
#include <list>
#include <vector>

#include "status_led.h"

static const char *TAG = "detect_task";

/* 为了让上位机看到"差一点"的真实分数，模型侧阈值压到这个显示下限，
 * 未达标的候选也会被返回；是否算命中仍由配置阈值决定，不影响触发逻辑。
 * 为何不用更低（如 0.05）：实测在平坦/弱纹理场景（对着天花板）MSR 会吐出大量
 * 伪候选，第二级 MNP 对这些退化框直接饱和到 1.000，导致"空场景也触发"。
 * 0.30 既能暴露 0.30~阈值 之间的真实分数，又不会把噪声候选放进来。 */
static constexpr float DISPLAY_SCORE_FLOOR = 0.30f;

/* 人体模型单次推理约 340 ms（人脸只要 76 ms），是整条检测链路的瓶颈：
 * 两路都跑 → 2.2 Hz 上限；只跑人脸 → 10 Hz 级。
 * 策略：默认两路都跑（保证任意朝向的人都不漏），但一旦人脸本轮达标就跳过人体，
 * 把 340 ms 让给下一轮——正脸走近/走过时人脸回到 10 Hz 级快速复核。
 * PERSON_MIN_GAP_MS 是两路都要跑时的最小间隔（0 = 能跑就跑）。 */
static constexpr uint32_t PERSON_MIN_GAP_MS = 0;

static HumanFaceDetect  *s_face = nullptr;
static PedestrianDetect *s_ped  = nullptr;
static TaskHandle_t      s_task = nullptr;
static SemaphoreHandle_t s_status_lock = nullptr;
static detect_status_t   s_status = {};
static uint8_t          *s_yuyv = nullptr;
static size_t            s_yuyv_cap = 0;
static volatile bool     s_run = false;
static TickType_t        s_last_trigger_tick = 0;
static bool              s_armed = true;        /* 是否允许再次触发（边沿触发锁存） */
static int               s_absent_frames = 0;   /* 连续无目标的帧数，用于重新武装 */
static int               s_hit_streak = 0;      /* 确认窗口内的命中次数，用于抗单帧误检 */
static TickType_t        s_last_hit_tick = 0;   /* 最近一次"命中帧"的时刻 */

/* 命中确认窗口：窗口内累计到 2 次命中即触发。
 * 早期实现要求"连续两帧"，这在 period_ms=50 时等价于两帧只隔 50ms——
 * 模型在边缘样本上分数会在 0.99/0.00 之间跳，连续两帧都过阈值反而很难，
 * 于是出现"日志早显示达标、几千毫秒后才触发"。改成时间窗后与帧率无关。 */
#define HIT_CONFIRM_WINDOW_MS 1500

static void copy_box(int dst[4], const std::vector<int> &src)
{
    for (int i = 0; i < 4; ++i) dst[i] = (src.size() == 4) ? src[i] : 0;
}

/* ---- 帧差动检（门控） ----
 * 现场现象：设备刚跑起来时很快，重启后又"变慢"——其实是人体检测恢复了，
 * 340ms/次 的推理常驻，既拖慢检测频率，也抢编码的 CPU 让网页掉帧。
 *
 * 做法：把当前帧稀疏采样成 32x24 的亮度格（768 次读，耗时 <2ms），与上一帧比；
 * 变化格数或整体平均差值超阈值即判"画面有动静"，并保持 MOTION_HOLD_MS，
 * 避免人慢走/停顿时门控反复开关。只有"有动静"时才允许跑人体推理，
 * 没人时这条链路只剩人脸 7.4Hz + 采集 20fps。 */
static constexpr int      MOTION_GW        = 32;
static constexpr int      MOTION_GH        = 24;
static constexpr uint32_t MOTION_HOLD_MS   = 2000;
static constexpr int      MOTION_CELL_DIFF = 26;  /* 单格与背景亮度差超过它算"这一格变了" */
static constexpr int      MOTION_CHANGED_MIN = 55;/* 至少 55/768 格变化（约 7% 画面）才有动静 */
static constexpr int      MOTION_AVG_MIN   = 12;  /* 或者整体平均差值 ≥12 也算（噪声实测 5~7） */

static uint8_t s_prev_luma[MOTION_GW * MOTION_GH];  /* 背景模型：慢速跟随光照变化 */
static bool    s_prev_valid;
static int64_t s_motion_until_us;
static volatile bool s_motion;   /* 最近一次判定的结果 */
static volatile int  s_motion_changed;  /* 最近一次"变化格数"，日志标定用 */
static volatile int  s_motion_avg;      /* 最近一次平均亮度差 */

/* 用背景模型而不是"帧差"：室内自动曝光会让整幅亮度缓慢漂移，
 * 直接帧差会把这种漂移判成运动（实测刚上电就恒定"有动静"）。
 * 这里让背景每帧只向当前值靠 1/8，慢漂移被吸收，人走过留下的大块差异仍在。 */
static bool motion_update(const uint8_t *frame, int w, int h)
{
    if (w <= 0 || h <= 0) {
        return false;
    }
    int changed = 0;
    long long acc = 0;
    const size_t stride = (size_t)w * 2;
    for (int gy = 0; gy < MOTION_GH; ++gy) {
        const uint8_t *row = frame + (size_t)((gy * h) / MOTION_GH) * stride;
        for (int gx = 0; gx < MOTION_GW; ++gx) {
            const uint8_t v = row[(size_t)((gx * w) / MOTION_GW) * 2];
            const int idx = gy * MOTION_GW + gx;
            if (s_prev_valid) {
                int d = (int)v - (int)s_prev_luma[idx];
                if (d < 0) d = -d;
                acc += d;
                if (d >= MOTION_CELL_DIFF) changed++;
                /* 朝当前值缓慢跟随：静止场景几秒内就被吸收，运动的人持续产生差异 */
                s_prev_luma[idx] = (uint8_t)(((int)s_prev_luma[idx] * 7 + (int)v) / 8);
            } else {
                s_prev_luma[idx] = v;
            }
        }
    }
    const bool first = !s_prev_valid;
    s_prev_valid = true;

    const int64_t now = esp_timer_get_time();
    const int cells = MOTION_GW * MOTION_GH;
    s_motion_changed = changed;
    s_motion_avg = (int)(acc / cells);
    const bool active = (changed >= MOTION_CHANGED_MIN) || (s_motion_avg >= MOTION_AVG_MIN);
    if (active) {
        s_motion_until_us = now + (int64_t)MOTION_HOLD_MS * 1000;
    }
    s_motion = (s_motion_until_us > now) || first;
    return s_motion;
}

static uint32_t uptime_s(void)
{
    return (uint32_t)(esp_timer_get_time() / 1000000);
}

static void detect_loop(void *arg)
{
    app_config_t cfg;

    while (s_run) {
        config_store_get(&cfg);

        if (!cfg.detect_enable) {
            vTaskDelay(pdMS_TO_TICKS(cfg.period_ms));
            continue;
        }

        camera_stats_t cs;
        camera_get_stats(&cs);
        size_t len = 0;
        bool ok = camera_copy_yuv_nolock(s_yuyv, s_yuyv_cap, &len);
        if (!ok || len == 0 || cs.width <= 0 || cs.height <= 0) {
            ESP_LOGD(TAG, "无可用帧");
            vTaskDelay(pdMS_TO_TICKS(cfg.period_ms));
            continue;
        }

        dl::image::img_t img = {};
        img.data     = s_yuyv;
        img.width    = (uint16_t)cs.width;
        img.height   = (uint16_t)cs.height;
        img.pix_type = dl::image::DL_IMAGE_PIX_TYPE_YUYV;

        /* 动检门控：先花 <2ms 判断画面有没有动静，再决定要不要跑 340ms 的人体模型 */
        const bool motion = motion_update(s_yuyv, cs.width, cs.height);

        detect_status_t st = {};
        float  best_face = 0.f, best_ped = 0.f;
        float  raw_face  = 0.f, raw_ped  = 0.f;
        int    face_box[4] = {}, ped_box[4] = {};

        /* 人脸 */
        int64_t t_face0 = esp_timer_get_time();
        if (cfg.face_enable && s_face) {
            /* 两级网络（MSR 提框 + MNP 复核）都要把阈值压到下限，
             * 否则第二级仍按默认阈值过滤，raw 分永远看不到"差一点"的值 */
            const float faceModelThr = cfg.face_threshold < DISPLAY_SCORE_FLOOR
                                           ? cfg.face_threshold : DISPLAY_SCORE_FLOOR;
            s_face->set_score_thr(faceModelThr, 0);
#if defined(CONFIG_HUMAN_FACE_DETECT_MSRMNP_S8_V1) && CONFIG_HUMAN_FACE_DETECT_MSRMNP_S8_V1
            s_face->set_score_thr(faceModelThr, 1);
#endif
            auto &res = s_face->run(img);
            for (const auto &r : res) {
                if (r.score > raw_face) raw_face = r.score;
                if (r.score < cfg.face_threshold) continue;
                st.face_count++;
                if (r.score > best_face) {
                    best_face = r.score;
                    copy_box(face_box, r.box);
                }
            }
        }
        const int64_t t_face_ms = (esp_timer_get_time() - t_face0) / 1000;

        /* 人体（行人）：单次 340 ms 左右，是这条链路最贵的一步（人脸只要 76 ms）。
         * 所以不再"每轮都跑"，而是：
         *   ① 距上次人体推理 ≥ PERSON_MIN_GAP_MS 才跑（目标 ~2 Hz）；
         *   ② 本轮人脸已经达标就不跑——把 340 ms 让给下一轮，正脸走近时能连续
         *      快速复核（人脸单轮 96 ms → 10 Hz 级），"走得快"最容易漏的正脸场景因此不再漏。
         * 没跑人体时沿用上一次结果，避免界面分数在 0 与真实值之间跳。 */
        int64_t t_ped0 = esp_timer_get_time();
        static float   c_raw_ped  = 0.f;
        static float   c_best_ped = 0.f;
        static int     c_ped_cnt  = 0;
        static int     c_ped_box[4] = {0, 0, 0, 0};
        static int64_t c_ped_us   = 0;

        if (!cfg.person_enable || !s_ped) {
            c_raw_ped = 0.f;
            c_best_ped = 0.f;
            c_ped_cnt = 0;
        } else {
            const bool face_ok = (best_face >= cfg.face_threshold);
            /* 三个条件同时满足才跑人体：人脸没达标（否则让位给快速复核）、
             * 画面有动静（没人时别白烧 340ms）、距上次推理超过 PERSON_MIN_GAP_MS */
            const bool person_due = !face_ok && motion &&
                                    (c_ped_us == 0 ||
                                     (esp_timer_get_time() - c_ped_us) >= (int64_t)PERSON_MIN_GAP_MS * 1000);
            if (person_due) {
                const float personModelThr = cfg.person_threshold < DISPLAY_SCORE_FLOOR
                                                 ? cfg.person_threshold : DISPLAY_SCORE_FLOOR;
                s_ped->set_score_thr(personModelThr, 0);
                auto &res = s_ped->run(img);
                c_raw_ped = 0.f;
                c_best_ped = 0.f;
                c_ped_cnt = 0;
                for (const auto &r : res) {
                    if (r.score > c_raw_ped) c_raw_ped = r.score;
                    if (r.score < cfg.person_threshold) continue;
                    c_ped_cnt++;
                    if (r.score > c_best_ped) {
                        c_best_ped = r.score;
                        copy_box(c_ped_box, r.box);
                    }
                }
                c_ped_us = esp_timer_get_time();
            }
            raw_ped  = c_raw_ped;
            best_ped = c_best_ped;
            st.person_count = c_ped_cnt;
            if (c_best_ped > 0.f) copy_box(ped_box, std::vector<int>(c_ped_box, c_ped_box + 4));
        }
        const int64_t t_ped_ms = (esp_timer_get_time() - t_ped0) / 1000;
        ESP_LOGD(TAG, "推理耗时 人脸=%lldms 人体=%lldms 帧=%dx%d",
                 (long long)t_face_ms, (long long)t_ped_ms, cs.width, cs.height);

        /* 命中决策：同类内取最高分；人脸与人体并列时优先人脸 */
        const char *kind = nullptr;
        float  hit_score = 0.f;
        float  hit_thr   = 0.f;
        int    hit_box[4] = {};
        if (best_face >= cfg.face_threshold && best_face >= best_ped) {
            kind = "face"; hit_score = best_face;
            hit_thr = cfg.face_threshold;
            copy_box(hit_box, std::vector<int>(face_box, face_box + 4));
        } else if (best_ped >= cfg.person_threshold) {
            kind = "person"; hit_score = best_ped;
            hit_thr = cfg.person_threshold;
            copy_box(hit_box, std::vector<int>(ped_box, ped_box + 4));
        }

        bool fired = false;
        /* 防误检 1：丢弃退化的"整幅框"。模型在杂乱/低照度场景（例如对着天花板）
         * 会吐出覆盖几乎整个画面的框，真实行人不可能占满画面，直接判为无效。 */
        if (kind != nullptr) {
            const int bw = hit_box[2] - hit_box[0];
            const int bh = hit_box[3] - hit_box[1];
            const int fw = (int)cs.width, fh = (int)cs.height;
            if (fw > 0 && fh > 0 && bw > 0 && bh > 0 &&
                (int64_t)bw * bh * 100 >= (int64_t)fw * fh * 85) {
                ESP_LOGD(TAG, "丢弃整幅命中框: %s %.2f 框[%d,%d,%d,%d]",
                         kind, hit_score, hit_box[0], hit_box[1], hit_box[2], hit_box[3]);
                kind = nullptr;
            }
        }

        /* 防误检 2：时间窗内确认。窗口内有 2 次命中才算真目标；
         * 中间偶发漏检不清零，避免"分数在 0.99/0.00 之间跳"时永远凑不齐连击 */
        const TickType_t now_ticks = xTaskGetTickCount();
        if (kind != nullptr) {
            const uint32_t gap_ms = (now_ticks - s_last_hit_tick) * portTICK_PERIOD_MS;
            if (s_hit_streak > 0 && gap_ms <= HIT_CONFIRM_WINDOW_MS) {
                if (s_hit_streak < 255) s_hit_streak++;
            } else {
                s_hit_streak = 1;
            }
            s_last_hit_tick = now_ticks;
        } else if (s_hit_streak > 0 &&
                   (now_ticks - s_last_hit_tick) * portTICK_PERIOD_MS > HIT_CONFIRM_WINDOW_MS) {
            s_hit_streak = 0;
        }

        if (kind != nullptr) {
            /* 边沿触发：一次命中后必须先"目标离开画面"再重新武装，
             * 否则人一直站在镜头前会按冷却周期反复发键（Win+D 会被来回切换） */
            s_absent_frames = 0;
            const TickType_t now = now_ticks;
            uint32_t elapsed_ms = (now - s_last_trigger_tick) * portTICK_PERIOD_MS;
            /* 确认次数可配（1~5）：1=单帧即触发（最灵敏，也最容易误触），默认 2 */
            const int need = (cfg.confirm_count >= 1 && cfg.confirm_count <= 5) ? (int)cfg.confirm_count : 2;
            if (cfg.ble_enable && s_armed && s_hit_streak >= need && elapsed_ms >= cfg.cooldown_ms) {
                esp_err_t ret = ble_hid_kbd_send_preset(cfg.trigger);
                if (ret == ESP_OK) {
                    s_last_trigger_tick = now;
                    s_armed = false;   /* 命中后解除武装，等目标离开再武装 */
                    fired = true;
                    status_led_flash_trigger();   /* 触发灯闪一次，肉眼确认真的发出去了 */
                    /* 明确打印本次触发所依据的分数与阈值，便于核对"是否真的达标" */
                    ESP_LOGI(TAG, "命中触发: %s 得分 %.3f ≥ 阈值 %.2f",
                             kind, hit_score, hit_thr);
                } else {
                    ESP_LOGW(TAG, "按键发送失败: %s", esp_err_to_name(ret));
                }
            } else if (!fired) {
                /* 命中但没发键：把原因写清楚，避免"日志达标却没动作"看不懂 */
                const char *why = !cfg.ble_enable ? "蓝牙输出已关闭"
                                : !s_armed        ? "已触发过，等目标离开"
                                : s_hit_streak < need ? "确认中(窗口内命中次数不足)"
                                : "冷却未结束";
                ESP_LOGD(TAG, "命中 %s %.2f 未触发: %s (streak=%d, 距上次 %u ms)",
                         kind, hit_score, why, s_hit_streak, (unsigned)elapsed_ms);
            }
        } else if (!s_armed) {
            /* 目标离开：连续若干帧无目标即重新武装。
             * 重新武装时清掉确认计数，否则"离开不到窗口时长又回来"会立刻再次触发 */
            if (++s_absent_frames >= 3) {
                s_armed = true;
                s_absent_frames = 0;
                s_hit_streak = 0;
            }
        }

        st.last_face_score   = best_face;
        st.last_person_score = best_ped;
        st.raw_face_score    = raw_face;
        st.raw_person_score  = raw_ped;
        st.ble_connected     = ble_hid_kbd_is_connected();
        st.armed             = s_armed;
        if (fired) {
            st.last_hit       = true;
            strncpy(st.last_hit_kind, kind, sizeof(st.last_hit_kind) - 1);
            st.last_hit_kind[sizeof(st.last_hit_kind) - 1] = '\0';
            st.last_hit_score = hit_score;
            st.last_hit_thresh = hit_thr;
            memcpy(st.last_hit_box, hit_box, sizeof(hit_box));
            st.last_hit_ts    = uptime_s();
        }

        xSemaphoreTake(s_status_lock, portMAX_DELAY);
        s_status = st;
        xSemaphoreGive(s_status_lock);

        /* 每 5 秒打一行"检测速度 + 推理耗时"：判断漏检到底是帧率不够、还是模型太慢，
         * 这两件事的处理方式完全不同（前者降分辨率/提帧率，后者减模型或降频）。 */
        {
            static int64_t  win_start_us = 0;
            static uint32_t win_n = 0;
            static uint32_t win_face_n = 0;
            static uint32_t win_ped_n = 0;
            static int64_t  win_face_ms = 0;
            static int64_t  win_ped_ms = 0;
            const int64_t now_us = esp_timer_get_time();
            if (win_start_us == 0) win_start_us = now_us;
            win_n++;
            if (t_face_ms > 0) { win_face_n++; win_face_ms += t_face_ms; }
            if (t_ped_ms  > 0) { win_ped_n++;  win_ped_ms  += t_ped_ms; }
            if (now_us - win_start_us >= 5000000LL) {
                const float span_s = (float)(now_us - win_start_us) / 1000000.0f;
                ESP_LOGI(TAG,
                         "检测速度: %.1f Hz (人脸 %.1f Hz, 人体 %.1f Hz), "
                         "人脸均 %.0f ms, 人体均 %.0f ms, 帧 %dx%d, 动检=%s(%d格/均%d)",
                         (double)(win_n / span_s),
                         (double)(win_face_n / span_s),
                         (double)(win_ped_n / span_s),
                         win_face_n ? (double)win_face_ms / win_face_n : 0.0,
                         win_ped_n  ? (double)win_ped_ms  / win_ped_n  : 0.0,
                         cs.width, cs.height, s_motion ? "有动静" : "静止",
                         s_motion_changed, s_motion_avg);
                win_start_us = now_us;
                win_n = 0;
                win_face_n = 0;
                win_ped_n = 0;
                win_face_ms = 0;
                win_ped_ms  = 0;
            }
        }

        vTaskDelay(pdMS_TO_TICKS(cfg.period_ms));
    }

    s_task = nullptr;
    vTaskDelete(nullptr);
}

void detect_task_start(void)
{
    if (s_task) return;

    if (!s_status_lock) s_status_lock = xSemaphoreCreateMutex();

    if (!s_yuyv) {
        camera_stats_t cs;
        camera_get_stats(&cs);
        int w = cs.width > 0 ? cs.width : 320;
        int h = cs.height > 0 ? cs.height : 240;
        s_yuyv_cap = (size_t)w * (size_t)h * 2;
        /* 优先放内部 RAM：检测每轮都要从 PSRAM 拷一帧过来（QVGA 153 KB），
         * 源在 PSRAM、目标也在 PSRAM 时这一拷就吃掉 40~50 ms；目标放内部 RAM 后
         * 拷贝和随后的模型输入读取都快一截。内部 RAM 不够时退回 PSRAM。 */
        s_yuyv = (uint8_t *)heap_caps_malloc(s_yuyv_cap, MALLOC_CAP_INTERNAL | MALLOC_CAP_8BIT);
        const bool yuyv_in_psram = (s_yuyv == nullptr);
        if (!s_yuyv) {
            s_yuyv = (uint8_t *)heap_caps_malloc(s_yuyv_cap, MALLOC_CAP_SPIRAM);
        }
        if (!s_yuyv) {
            ESP_LOGE(TAG, "PSRAM 分配帧缓冲失败 (%u 字节)", (unsigned)s_yuyv_cap);
            return;
        }
        ESP_LOGI(TAG, "检测帧缓冲: %dx%d YUYV, %u 字节, 位于%s",
                 w, h, (unsigned)s_yuyv_cap, yuyv_in_psram ? "PSRAM" : "内部RAM");
    }

    if (!s_face) s_face = new HumanFaceDetect();
    if (!s_ped)  s_ped  = new PedestrianDetect();

    /* 把两个模型的实际输入尺寸打出来：如果输入是固定的（比如 320x320），
     * 那么"降低采集分辨率"不会让推理变快，想提速只能换更小的模型。 */
    {
        auto dump_shape = [](const char *name, dl::Model *m) {
            if (!m) return;
            dl::TensorBase *in = m->get_input();
            if (!in) {
                ESP_LOGW(TAG, "%s 模型: 取不到输入张量", name);
                return;
            }
            std::string s;
            for (size_t i = 0; i < in->shape.size(); ++i) {
                if (i) s += "x";
                s += std::to_string(in->shape[i]);
            }
            ESP_LOGI(TAG, "%s 模型输入: %s (%s)", name, s.c_str(), in->get_dtype_string());
        };
        dump_shape("人脸", s_face ? s_face->get_raw_model(0) : nullptr);
        dump_shape("人体", s_ped  ? s_ped->get_raw_model(0)  : nullptr);
    }

    const size_t internal_free = heap_caps_get_free_size(MALLOC_CAP_INTERNAL);
    const size_t internal_largest = heap_caps_get_largest_free_block(MALLOC_CAP_INTERNAL);
    ESP_LOGI(TAG, "内部堆 free=%u 最大块=%u", (unsigned)internal_free, (unsigned)internal_largest);

    s_run = true;
    /* 检测推理放 CPU0：core1 被 JPEG 编码任务(prio5)持续占用，同核会被反复抢占，
     * 推理耗时被放大数倍；core0 上 Wi-Fi/HTTP 多为空闲等待，推理可独占调度。 */
    BaseType_t ok = xTaskCreatePinnedToCore(detect_loop, "detect_task", 24 * 1024,
                                            nullptr, 4, &s_task, 0);
    if (ok != pdPASS) {
        ESP_LOGE(TAG, "检测任务创建失败");
        s_run = false;
        s_task = nullptr;
        return;
    }
    ESP_LOGI(TAG, "检测任务启动，free heap=%u PSRAM=%u",
             (unsigned)esp_get_free_heap_size(),
             (unsigned)heap_caps_get_free_size(MALLOC_CAP_SPIRAM));
}

void detect_task_stop(void)
{
    s_run = false;
    if (s_task) vTaskDelay(pdMS_TO_TICKS(100));
    if (s_face) { delete s_face; s_face = nullptr; }
    if (s_ped)  { delete s_ped;  s_ped  = nullptr; }
}

void detect_get_status(detect_status_t *out)
{
    if (!out) return;
    xSemaphoreTake(s_status_lock, portMAX_DELAY);
    *out = s_status;
    xSemaphoreGive(s_status_lock);
}

void detect_trigger_test(void)
{
    app_config_t cfg;
    config_store_get(&cfg);
    if (!cfg.ble_enable) {
        ESP_LOGW(TAG, "蓝牙已关闭，测试触发未执行");
        return;
    }
    ble_hid_kbd_send_preset(cfg.trigger);
    status_led_flash_trigger();   /* 手动测试也闪一次，方便确认灯是好的 */
}
