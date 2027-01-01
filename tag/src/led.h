/*
 * LED による状態表示
 *
 * 状態表示の LED (別名 status-led。XIAO nRF54L15 は P2.00、XIAO nRF52840 は緑 P0.30)。
 * 上ほど優先する。電池を減らさないよう、呼び出し中以外は短い点灯 (30 ms) だけにする。
 * 電池の表示は、この短い点灯と見分けられるよう長く (200 ms 以上) 光らせ、周期も変える。
 *
 *   状態                      点滅
 *   ───────────────────────  ─────────────────────────────
 *   呼び出し High             速い点滅 (100 ms 点灯 / 100 ms 消灯)
 *   呼び出し Mild             ゆっくり点滅 (500 ms / 500 ms)
 *   電池残量が少ない (*)      10 秒ごとに 3 回 (200 ms ずつ)
 *   接続中                    5 秒ごとに 2 回
 *   未接続 (アドバタイズ中)   2 秒ごとに 1 回
 *
 *   動き出したとき            上の表示に割り込んで 300 ms 点灯
 *
 *   (*) 電池用の LED が無いボード (XIAO nRF54L15) だけ
 *   呼び出しは Immediate Alert (1802) の Alert Level (2A06) に 2 = High、1 = Mild を書く
 *
 * 電池用の LED (別名 charge-led / low-battery-led。XIAO nRF52840 は青 P0.6 / 赤 P0.26):
 *
 *   LED  状態                                  点滅
 *   ───  ────────────────────────────────────  ──────────────────
 *   青   充電中                                2 秒ごとに 1 秒点灯
 *   青   満充電 (USB 給電中・充電は終わった)   点灯したまま
 *   赤   電池残量が少ない (電池で動作中)       10 秒ごとに 3 回 (200 ms ずつ)
 *   -    電池で動作中・残量は十分              どちらも消灯
 */
#ifndef TURETETTE_LED_H_
#define TURETETTE_LED_H_

#include <stdbool.h>

enum led_alert {
	LED_ALERT_NONE,
	LED_ALERT_MILD,
	LED_ALERT_HIGH,
};

enum led_charge {
	LED_CHARGE_UNKNOWN,
	LED_CHARGE_DISCHARGING,
	LED_CHARGE_CHARGING,
	LED_CHARGE_FULL,
};

int led_init(void);

void led_set_alert(enum led_alert alert);
void led_set_connected(bool connected);

/* 電池の状態。low は残量が少ないか (充電中でも true になりうる) */
void led_set_battery(enum led_charge charge, bool low);

/* 動き出したときに一度だけ光らせる */
void led_notify_moving(void);

#endif /* TURETETTE_LED_H_ */
