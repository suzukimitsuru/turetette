/*
 * LED による状態表示 (docs/specification.md §7)
 *
 * 状態表示の LED (別名 status-led。XIAO nRF54L15 は P2.00、XIAO nRF52840 は緑 P0.30) だけを使い、
 * 全機種で同じ表示にする。上ほど優先する。普段は消灯。
 *
 *   状態              点滅
 *   ────────────────  ─────────────────────────────
 *   ペアリング中      1 秒に 1 回 (100 ms 点灯)
 *   「探す」の操作中  速い点滅 (100 ms 点灯 / 100 ms 消灯)
 *   電池残量が少ない  5 秒に 2 回 (200 ms ずつ)
 *
 *   「探す」は Immediate Alert (1802) の Alert Level (2A06) に 1 か 2 を書く。0 で止まる
 */
#ifndef TURETETTE_LED_H_
#define TURETETTE_LED_H_

#include <stdbool.h>

int led_init(void);

void led_set_pairing(bool on);
void led_set_finding(bool on);
void led_set_low_battery(bool low);

#endif /* TURETETTE_LED_H_ */
