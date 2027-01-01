/*
 * 動き検知 — LSM6DS3TR-C の wake-up 割り込みで「静止 → 移動」の立ち上がりを捉える
 */
#ifndef TURETETTE_MOTION_H_
#define TURETETTE_MOTION_H_

#include <stdbool.h>
#include <stdint.h>

/* 状態が変わったときだけ呼ばれる (立ち上がり 1 回 / 静止に戻ったとき 1 回) */
typedef void (*motion_changed_cb_t)(bool moving);

int motion_init(motion_changed_cb_t cb);

/* 動きセンサが応答したか。無印の基板では false */
bool motion_is_available(void);

bool motion_is_moving(void);

/* 起動からの wake-up 割り込みの累計 (遮断中の動きを再接続後に知るため) */
uint32_t motion_event_count(void);

/* 最後に状態が変わってからの秒数 */
uint32_t motion_seconds_since_change(void);

#endif /* TURETETTE_MOTION_H_ */
