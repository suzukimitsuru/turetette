/*
 * Turetette タグ — Seeed Studio XIAO nRF54L15 Sense
 *
 * 役割 (docs/tag-design.md):
 *   - BLE ペリフェラルとしてアドバタイズし、Apple Watch (セントラル) に接続される。
 *     距離の目安 (RSSI) と切断は Watch 側で測る。
 *   - 6 軸 IMU で「静止 → 移動」を捉え、立ち上がりで 1 回だけ notify する。
 *     Watch 側のモーションと突き合わせて、置き忘れと盗難を区別する (§16.5 の 2×2 表)。
 *   - Immediate Alert Service で呼ばれたら LED を点滅させる (タグを探す)。
 *   - 電池残量と充電状態 (推定) を Battery Service で返す。
 *   - いまの状態 (未接続 / 接続中 / 電池残量が少ない / 呼び出し中) を LED の点滅で示す (led.h)。
 */
#include <zephyr/kernel.h>
#include <zephyr/bluetooth/bluetooth.h>
#include <zephyr/bluetooth/conn.h>
#include <zephyr/bluetooth/uuid.h>
#include <zephyr/bluetooth/services/ias.h>
#include <zephyr/bluetooth/services/bas.h>
#include <zephyr/logging/log.h>

#include "battery.h"
#include "led.h"
#include "motion.h"
#include "tag_service.h"

LOG_MODULE_REGISTER(main, LOG_LEVEL_INF);

#define ADV_INTERVAL BT_GAP_MS_TO_ADV_INTERVAL(CONFIG_TAG_ADV_INTERVAL_MS)

/* サービス UUID をアドバタイズに載せる。
 * watchOS の背景スキャンは scanForPeripherals(withServices:) で UUID を指定する必要がある。
 */
static const struct bt_data ad[] = {
	BT_DATA_BYTES(BT_DATA_FLAGS, (BT_LE_AD_GENERAL | BT_LE_AD_NO_BREDR)),
	BT_DATA_BYTES(BT_DATA_UUID128_ALL, TAG_SERVICE_UUID_VAL),
};

static const struct bt_data sd[] = {
	BT_DATA(BT_DATA_NAME_COMPLETE, CONFIG_BT_DEVICE_NAME, sizeof(CONFIG_BT_DEVICE_NAME) - 1),
};

static struct k_work adv_work;

static void adv_work_handler(struct k_work *work)
{
	ARG_UNUSED(work);

	int err = bt_le_adv_start(BT_LE_ADV_PARAM(BT_LE_ADV_OPT_CONN, ADV_INTERVAL,
						  ADV_INTERVAL + BT_GAP_MS_TO_ADV_INTERVAL(20), NULL),
				  ad, ARRAY_SIZE(ad), sd, ARRAY_SIZE(sd));

	if (err && err != -EALREADY) {
		LOG_ERR("advertising failed (%d)", err);
		return;
	}
	LOG_INF("advertising");
}

/* ── 接続 ─────────────────────────────── */

static void connected(struct bt_conn *conn, uint8_t err)
{
	char addr[BT_ADDR_LE_STR_LEN];

	bt_addr_le_to_str(bt_conn_get_dst(conn), addr, sizeof(addr));
	if (err) {
		LOG_WRN("connect to %s failed (0x%02x)", addr, err);
		return;
	}
	LOG_INF("connected %s", addr);
	led_set_connected(true);
}

static void disconnected(struct bt_conn *conn, uint8_t reason)
{
	ARG_UNUSED(conn);
	LOG_INF("disconnected (reason 0x%02x)", reason);
	led_set_connected(false);
}

static void recycled(void)
{
	/* 接続オブジェクトが解放されたら、再びアドバタイズする */
	k_work_submit(&adv_work);
}

BT_CONN_CB_DEFINE(conn_callbacks) = {
	.connected = connected,
	.disconnected = disconnected,
	.recycled = recycled,
};

/* ── Immediate Alert Service (タグを探す) ── */

static void ias_no_alert(void)
{
	LOG_INF("alert: none");
	led_set_alert(LED_ALERT_NONE);
}

static void ias_mild_alert(void)
{
	LOG_INF("alert: mild");
	led_set_alert(LED_ALERT_MILD);
}

static void ias_high_alert(void)
{
	LOG_INF("alert: high");
	led_set_alert(LED_ALERT_HIGH);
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

static enum led_charge to_led_charge(enum battery_charge_state c)
{
	switch (c) {
	case BATTERY_CHARGING:
		return LED_CHARGE_CHARGING;
	case BATTERY_FULL:
		return LED_CHARGE_FULL;
	case BATTERY_DISCHARGING:
		return LED_CHARGE_DISCHARGING;
	default:
		return LED_CHARGE_UNKNOWN;
	}
}

static void on_battery_measured(const struct battery_status *st)
{
	bool low = st->percent <= CONFIG_TAG_BATTERY_LOW_PERCENT;

	bt_bas_set_battery_level(st->percent);
	/* Battery Level Status (0x2BED): 外部電源の有無・充電状態・残量の段階 */
	bt_bas_bls_set_wired_external_power_source(st->usb_powered
							   ? BT_BAS_BLS_WIRED_POWER_CONNECTED
							   : BT_BAS_BLS_WIRED_POWER_NOT_CONNECTED);
	bt_bas_bls_set_battery_charge_state(to_bls_charge_state(st->charge));
	bt_bas_bls_set_battery_charge_level(low ? BT_BAS_BLS_CHARGE_LEVEL_LOW
						: BT_BAS_BLS_CHARGE_LEVEL_GOOD);
	led_set_battery(to_led_charge(st->charge), low);
}

/* ── 動き ─────────────────────────────── */

static void on_motion_changed(bool moving)
{
	if (moving) {
		led_notify_moving();
	}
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

	/* Battery Service の値を入れるので、Bluetooth を有効にした後で始める */
	err = battery_init(on_battery_measured);
	if (err) {
		LOG_WRN("battery measurement disabled (%d)", err);
	}

	k_work_init(&adv_work, adv_work_handler);
	k_work_submit(&adv_work);

	return 0;
}
