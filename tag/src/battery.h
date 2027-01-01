/*
 * 電池電圧の測定と充電状態
 *
 * 電池電圧を定期的に測って残量 (%) にし、USB 給電の有無と合わせて充電状態を出す。
 *
 * XIAO nRF54L15: 充電 IC (SGM40567) の充電状態の信号が nRF54L15 に来ていないので、電圧から推定する。
 * XIAO nRF52840: 充電 IC (BQ25101) の充電状態 (P0.17) を直接読む。
 * 詳細は docs/tag-design.md §7.3。
 */
#ifndef TURETETTE_BATTERY_H_
#define TURETETTE_BATTERY_H_

#include <stdbool.h>
#include <stdint.h>

enum battery_charge_state {
	BATTERY_CHARGE_UNKNOWN,     /* まだ測っていない */
	BATTERY_DISCHARGING,        /* USB なし。電池で動いている */
	BATTERY_CHARGING,           /* USB あり、満充電の電圧に達していない */
	BATTERY_FULL,               /* USB あり、満充電の電圧に達している (電池なしもここに入る) */
};

struct battery_status {
	uint16_t millivolts;
	uint8_t percent;
	bool usb_powered;
	enum battery_charge_state charge;
};

/* 測るたびと、USB の抜き差しを見つけたときに呼ばれる */
typedef void (*battery_cb_t)(const struct battery_status *status);

int battery_init(battery_cb_t cb);

/* 最後に測った状態 */
void battery_get_status(struct battery_status *out);

/* USB 給電中か (いまのピンの状態) */
bool battery_is_usb_powered(void);

/* 充電中か (最後に測った状態。ボードによっては推定) */
bool battery_is_charging(void);

const char *battery_charge_state_str(enum battery_charge_state state);

#endif /* TURETETTE_BATTERY_H_ */
