/*
 * 電池電圧の測定と充電状態
 *
 * ボードごとの違いは tag/boards/ のボード別の .overlay の zephyr,user に書き、ここは共通にする。
 *
 *   io-channels           電池電圧を測る ADC のチャンネル
 *   vbat-divider          分圧回路の比 <分子 分母> (BAT = ADC の電圧 × 分子 / 分母)
 *   vbat_pwr (ノード名)   分圧回路をつなぐスイッチ。測る間だけ入れる (常時 ON のボードもある)
 *   usb-detect-gpios      USB 給電の有無を読むピン (XIAO nRF54L15)
 *   charge-status-gpios   充電 IC の充電状態のピン。有効 = 充電中 (XIAO nRF52840)
 *
 * USB 給電の有無は、usb-detect-gpios があればそのピンで、USB を持つ nRF52 系 (nRF52840 など) なら
 * SoC の VBUS 検出で読む。どちらでもないボードは「USB なし」になる。
 * 充電状態は、charge-status-gpios があれば直接読み、無ければ電圧から推定する。
 *   USB なし                       → 放電中
 *   USB あり・充電中 (直接 / 電圧が満充電未満) → 充電中
 *   USB あり・それ以外             → 満充電 (電池が無いときもここに入りうる)
 * USB の抜き差しは CONFIG_TAG_USB_POLL_S 秒ごとに確かめ、見つけたらすぐ測り直す。
 *
 * 残量 (%) はリチウムポリマー電池の放電曲線を折れ線で近似した目安。
 * USB 給電で電池が無いときは、充電回路の出力を測るので高めに見える。
 */
#include "battery.h"

#include <zephyr/kernel.h>
#include <zephyr/device.h>
#include <zephyr/drivers/adc.h>
#include <zephyr/drivers/gpio.h>
#include <zephyr/drivers/regulator.h>
#include <zephyr/logging/log.h>
#if defined(CONFIG_SOC_SERIES_NRF52)
/* nRF52840 などは SoC 自身が USB の VBUS を検出できる (POWER.USBREGSTATUS) */
#include <hal/nrf_power.h>
#endif

LOG_MODULE_REGISTER(battery, LOG_LEVEL_INF);

static const struct adc_dt_spec vbat_adc = ADC_DT_SPEC_GET_BY_IDX(DT_PATH(zephyr_user), 0);
static const struct device *const vbat_switch = DEVICE_DT_GET(DT_NODELABEL(vbat_pwr));

#define USER_NODE DT_PATH(zephyr_user)

#if DT_NODE_HAS_PROP(USER_NODE, usb_detect_gpios)
#define HAS_USB_DETECT_PIN 1
static const struct gpio_dt_spec usb_detect = GPIO_DT_SPEC_GET(USER_NODE, usb_detect_gpios);
#endif

#if DT_NODE_HAS_PROP(USER_NODE, charge_status_gpios)
#define HAS_CHARGE_STATUS_PIN 1
static const struct gpio_dt_spec charge_status = GPIO_DT_SPEC_GET(USER_NODE, charge_status_gpios);
#endif

/* これ以上なら満充電と見なす (充電 IC の満充電電圧は 4.2 V) */
#define FULL_MV CONFIG_TAG_BATTERY_FULL_MV

/* 分圧回路の比 (BAT = ADC の電圧 × 分子 / 分母) */
#define VBAT_DIV_NUM DT_PROP_BY_IDX(USER_NODE, vbat_divider, 0)
#define VBAT_DIV_DEN DT_PROP_BY_IDX(USER_NODE, vbat_divider, 1)

/* 電圧 (mV) → 残量 (%) の折れ線。電圧の高い順 */
static const struct {
	uint16_t mv;
	uint8_t pct;
} curve[] = {
	{ 4200, 100 },
	{ 4100, 90 },
	{ 3950, 75 },
	{ 3800, 50 },
	{ 3700, 25 },
	{ 3600, 10 },
	{ 3500, 5 },
	{ 3300, 0 },
};

static battery_cb_t battery_cb;
static struct k_work_delayable measure_work;
static struct k_work_delayable usb_poll_work;

static struct k_spinlock status_lock;
static struct battery_status status = {.charge = BATTERY_CHARGE_UNKNOWN};
static bool last_usb;

static uint8_t millivolts_to_percent(int32_t mv)
{
	if (mv >= curve[0].mv) {
		return 100;
	}
	for (size_t i = 1; i < ARRAY_SIZE(curve); i++) {
		if (mv >= curve[i].mv) {
			int32_t span_mv = curve[i - 1].mv - curve[i].mv;
			int32_t span_pct = curve[i - 1].pct - curve[i].pct;

			return curve[i].pct + (mv - curve[i].mv) * span_pct / span_mv;
		}
	}
	return 0;
}

static int measure(int32_t *out_mv)
{
	int16_t raw = 0;
	struct adc_sequence seq = {
		.buffer = &raw,
		.buffer_size = sizeof(raw),
	};
	int err;

	err = regulator_enable(vbat_switch);
	if (err) {
		LOG_ERR("vbat switch on failed (%d)", err);
		return err;
	}
	k_msleep(100);

	err = adc_sequence_init_dt(&vbat_adc, &seq);
	err = err ?: adc_read_dt(&vbat_adc, &seq);
	regulator_disable(vbat_switch);
	if (err) {
		LOG_ERR("adc read failed (%d)", err);
		return err;
	}

	int32_t mv = raw;

	err = adc_raw_to_millivolts_dt(&vbat_adc, &mv);
	if (err) {
		return err;
	}
	*out_mv = mv * VBAT_DIV_NUM / VBAT_DIV_DEN;
	return 0;
}

bool battery_is_usb_powered(void)
{
#if defined(HAS_USB_DETECT_PIN)
	return gpio_pin_get_dt(&usb_detect) == 1;
#elif defined(CONFIG_SOC_SERIES_NRF52) && NRF_POWER_HAS_USBREG
	return nrf_power_usbregstatus_vbusdet_get(NRF_POWER);
#else
	return false;
#endif
}

static enum battery_charge_state estimate(bool usb, int32_t mv)
{
	if (!usb) {
		return BATTERY_DISCHARGING;
	}
#if defined(HAS_CHARGE_STATUS_PIN)
	/* 充電 IC が直接知らせる */
	ARG_UNUSED(mv);
	return gpio_pin_get_dt(&charge_status) == 1 ? BATTERY_CHARGING : BATTERY_FULL;
#else
	/* 充電 IC の状態が読めないボードは、電圧から推定する */
	return mv >= FULL_MV ? BATTERY_FULL : BATTERY_CHARGING;
#endif
}

const char *battery_charge_state_str(enum battery_charge_state state)
{
	switch (state) {
	case BATTERY_DISCHARGING:
		return "discharging";
	case BATTERY_CHARGING:
		return "charging";
	case BATTERY_FULL:
		return "full";
	default:
		return "unknown";
	}
}

static void measure_work_handler(struct k_work *work)
{
	int32_t mv;

	ARG_UNUSED(work);

	bool usb = battery_is_usb_powered();

	last_usb = usb;
	if (measure(&mv) == 0) {
		struct battery_status now = {
			.millivolts = (uint16_t)CLAMP(mv, 0, UINT16_MAX),
			.percent = millivolts_to_percent(mv),
			.usb_powered = usb,
			.charge = estimate(usb, mv),
		};
		k_spinlock_key_t key = k_spin_lock(&status_lock);

		status = now;
		k_spin_unlock(&status_lock, key);

		LOG_INF("battery %u mV (%u%%), usb %s, %s", now.millivolts, now.percent,
			usb ? "yes" : "no", battery_charge_state_str(now.charge));
		if (battery_cb) {
			battery_cb(&now);
		}
	}
	k_work_reschedule(&measure_work, K_SECONDS(CONFIG_TAG_BATTERY_INTERVAL_S));
}

/* USB の抜き差しを見つけたら、定期の測定を待たずに測り直す */
static void usb_poll_work_handler(struct k_work *work)
{
	ARG_UNUSED(work);

	bool usb = battery_is_usb_powered();

	if (usb != last_usb) {
		LOG_INF("usb %s", usb ? "connected" : "disconnected");
		last_usb = usb;
		k_work_reschedule(&measure_work, K_NO_WAIT);
	}
	k_work_reschedule(&usb_poll_work, K_SECONDS(CONFIG_TAG_USB_POLL_S));
}

void battery_get_status(struct battery_status *out)
{
	k_spinlock_key_t key = k_spin_lock(&status_lock);

	*out = status;
	k_spin_unlock(&status_lock, key);
}

bool battery_is_charging(void)
{
	struct battery_status st;

	battery_get_status(&st);
	return st.charge == BATTERY_CHARGING;
}

int battery_init(battery_cb_t cb)
{
	int err;

	battery_cb = cb;
	k_work_init_delayable(&measure_work, measure_work_handler);
	k_work_init_delayable(&usb_poll_work, usb_poll_work_handler);

	if (!adc_is_ready_dt(&vbat_adc) || !device_is_ready(vbat_switch)) {
		LOG_ERR("ADC or vbat switch not ready");
		return -ENODEV;
	}
#if defined(HAS_USB_DETECT_PIN)
	err = gpio_is_ready_dt(&usb_detect) ? gpio_pin_configure_dt(&usb_detect, GPIO_INPUT)
					     : -ENODEV;
	if (err) {
		LOG_ERR("usb detect setup failed (%d)", err);
		return err;
	}
#endif
#if defined(HAS_USB_DETECT_PIN)
	LOG_INF("usb detect: pin");
#elif defined(CONFIG_SOC_SERIES_NRF52) && NRF_POWER_HAS_USBREG
	LOG_INF("usb detect: SoC VBUS");
#else
	LOG_WRN("usb detect: not available (always no)");
#endif
#if defined(HAS_CHARGE_STATUS_PIN)
	err = gpio_is_ready_dt(&charge_status) ? gpio_pin_configure_dt(&charge_status, GPIO_INPUT)
						: -ENODEV;
	if (err) {
		LOG_ERR("charge status setup failed (%d)", err);
		return err;
	}
	LOG_INF("charge state: read from charger");
#else
	LOG_INF("charge state: estimated from voltage");
#endif
	err = adc_channel_setup_dt(&vbat_adc);
	if (err) {
		LOG_ERR("adc setup failed (%d)", err);
		return err;
	}

	k_work_reschedule(&measure_work, K_NO_WAIT);
	k_work_reschedule(&usb_poll_work, K_SECONDS(CONFIG_TAG_USB_POLL_S));
	return 0;
}
