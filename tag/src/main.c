/*
 * Turetette タグ — XIAO nRF54L15 Sense / XIAO nRF52840
 *
 * 満たすべき動作は docs/specification.md、通信の形式は docs/tag-design.md §7。
 *   link.c         接続・登録・見守りの状態と、送信電力
 *   tag_service.c  独自の GATT サービス
 *   motion.c       動きセンサ (無い基板では、動き以外の機能だけで動く)
 *   battery.c      電池残量と充電状態
 *   led.c          LED の表示
 */
#include <zephyr/kernel.h>
#include <zephyr/bluetooth/bluetooth.h>
#include <zephyr/bluetooth/services/ias.h>
#include <zephyr/bluetooth/services/bas.h>
#include <zephyr/logging/log.h>
#include <zephyr/settings/settings.h>

#include "battery.h"
#include "led.h"
#include "link.h"
#include "motion.h"
#include "tag_service.h"

LOG_MODULE_REGISTER(main, LOG_LEVEL_INF);

/* ── Immediate Alert Service (タグを探す) ── */

static void ias_no_alert(void)
{
	LOG_INF("alert: none");
	led_set_finding(false);
}

static void ias_mild_alert(void)
{
	LOG_INF("alert: mild");
	led_set_finding(true);
}

static void ias_high_alert(void)
{
	LOG_INF("alert: high");
	led_set_finding(true);
}

BT_IAS_CB_DEFINE(ias_callbacks) = {
	.no_alert = ias_no_alert,
	.mild_alert = ias_mild_alert,
	.high_alert = ias_high_alert,
};

/* ── 電池 ─────────────────────────────── */

static enum bt_bas_bls_battery_charge_state to_bls_charge_state(enum battery_charge_state c)
{
	switch (c) {
	case BATTERY_CHARGING:
		return BT_BAS_BLS_CHARGE_STATE_CHARGING;
	case BATTERY_DISCHARGING:
		return BT_BAS_BLS_CHARGE_STATE_DISCHARGING_ACTIVE;
	case BATTERY_FULL:
		/* 外部電源で動いていて、電池は放電していない */
		return BT_BAS_BLS_CHARGE_STATE_DISCHARGING_INACTIVE;
	default:
		return BT_BAS_BLS_CHARGE_STATE_UNKNOWN;
	}
}

static void on_battery_measured(const struct battery_status *st)
{
	static bool low;

	/* 境目で表示が揺れないよう、少ないとしたら TAG_BATTERY_OK_PERCENT まで戻さない */
	low = st->percent <= (low ? CONFIG_TAG_BATTERY_OK_PERCENT - 1
				  : CONFIG_TAG_BATTERY_LOW_PERCENT);

	bt_bas_set_battery_level(st->percent);
	/* Battery Level Status (0x2BED): 外部電源の有無・充電状態・残量の段階 */
	bt_bas_bls_set_wired_external_power_source(st->usb_powered
							   ? BT_BAS_BLS_WIRED_POWER_CONNECTED
							   : BT_BAS_BLS_WIRED_POWER_NOT_CONNECTED);
	bt_bas_bls_set_battery_charge_state(to_bls_charge_state(st->charge));
	bt_bas_bls_set_battery_charge_level(low ? BT_BAS_BLS_CHARGE_LEVEL_LOW
						: BT_BAS_BLS_CHARGE_LEVEL_GOOD);
	led_set_low_battery(low);
}

/* ── 動き ─────────────────────────────── */

static void on_motion_changed(bool moving)
{
	ARG_UNUSED(moving);
	tag_service_notify_motion();
}

int main(void)
{
	int err;

	LOG_INF("Turetette tag starting");

	err = led_init();
	if (err) {
		LOG_ERR("LED init failed (%d)", err);
	}

	err = motion_init(on_motion_changed);
	if (err) {
		/* IMU が無くても BLE タグ (切断検知 / RSSI) としては動かす */
		LOG_WRN("motion disabled (%d)", err);
	}

	err = bt_enable(NULL);
	if (err) {
		LOG_ERR("Bluetooth init failed (%d)", err);
		return 0;
	}

	/* 登録・名前・見守りの状態を読み戻す */
	err = settings_load();
	if (err) {
		LOG_ERR("settings load failed (%d)", err);
	}

	/* Battery Service の値を入れるので、Bluetooth を有効にした後で始める */
	err = battery_init(on_battery_measured);
	if (err) {
		LOG_WRN("battery measurement disabled (%d)", err);
	}

	err = link_start();
	if (err) {
		LOG_ERR("link start failed (%d)", err);
	}

	return 0;
}
