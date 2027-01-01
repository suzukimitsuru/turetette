#include "led.h"

#include <zephyr/kernel.h>
#include <zephyr/drivers/gpio.h>
#include <zephyr/sys/atomic.h>
#include <zephyr/logging/log.h>

LOG_MODULE_REGISTER(led, LOG_LEVEL_INF);

/*
 * LED はボードごとに tag/boards/ のボード別の .overlay の別名で選ぶ。
 *   status-led        状態表示 (必須)
 *   charge-led        充電の状態 (任意。XIAO nRF52840 は青)
 *   low-battery-led   電池残量が少ない (任意。XIAO nRF52840 は赤)
 * 電池用の LED が無いボードは、電池残量が少ないことを status-led で示す。
 */
#define HAS_BATTERY_LEDS (DT_NODE_EXISTS(DT_ALIAS(charge_led)) && \
			  DT_NODE_EXISTS(DT_ALIAS(low_battery_led)))

/* 点灯・消灯の時間 (ms) を交互に並べたもの。点灯から始まり、最後まで行ったら繰り返す */
struct pattern {
	const char *name;
	const uint16_t *steps;
	size_t len;
};

#define PATTERN(n, ...)                                                                            \
	static const uint16_t n##_steps[] = {__VA_ARGS__};                                         \
	static const struct pattern n = {#n, n##_steps, ARRAY_SIZE(n##_steps)}

PATTERN(alert_high, 100, 100);
PATTERN(alert_mild, 500, 500);
/* 電池の表示は、状態表示の短い点灯 (30 ms) と見分けられるよう長く光らせ、周期も変える */
PATTERN(low_battery, 200, 200, 200, 200, 200, 9000);
PATTERN(connected, 30, 150, 30, 4790);
PATTERN(advertising, 30, 1970);
#if HAS_BATTERY_LEDS
/* 充電中は「動いている」ので点滅、満充電は「止まった」ので点灯したまま */
PATTERN(charging, 1000, 1000);
/* 点灯したまま (消灯の時間 0 は飛ばす) */
PATTERN(steady, 60000, 0);
/* 消灯したまま */
PATTERN(off, 0, 60000);
#endif

#define MOVING_FLASH_MS 300

/* LED 1 つ分の点滅の状態。current / step は自分の work の中でだけ触る */
struct blinker {
	struct gpio_dt_spec gpio;
	const struct pattern *(*choose)(void);
	const struct pattern *current;
	size_t step;
	atomic_t restart_pending;
	struct k_work_delayable work;
};

static atomic_t alert;
static atomic_t is_connected;
static atomic_t is_low_battery;
static atomic_t charge_state = LED_CHARGE_UNKNOWN;
static atomic_t moving_pending;

static const struct pattern *choose_status(void)
{
	switch (atomic_get(&alert)) {
	case LED_ALERT_HIGH:
		return &alert_high;
	case LED_ALERT_MILD:
		return &alert_mild;
	default:
		break;
	}
	if (!HAS_BATTERY_LEDS && atomic_get(&is_low_battery)) {
		return &low_battery;
	}
	return atomic_get(&is_connected) ? &connected : &advertising;
}

static struct blinker status = {
	.gpio = GPIO_DT_SPEC_GET(DT_ALIAS(status_led), gpios),
	.choose = choose_status,
};

#if HAS_BATTERY_LEDS
static const struct pattern *choose_charge(void)
{
	switch (atomic_get(&charge_state)) {
	case LED_CHARGE_CHARGING:
		return &charging;
	case LED_CHARGE_FULL:
		return &steady;
	default:
		return &off;
	}
}

static const struct pattern *choose_low_battery(void)
{
	/* 充電中・満充電 (USB 給電中) は電池残量を気にしなくてよい */
	bool on_battery = atomic_get(&charge_state) == LED_CHARGE_DISCHARGING;

	return (on_battery && atomic_get(&is_low_battery)) ? &low_battery : &off;
}

static struct blinker charge = {
	.gpio = GPIO_DT_SPEC_GET(DT_ALIAS(charge_led), gpios),
	.choose = choose_charge,
};

static struct blinker low_batt = {
	.gpio = GPIO_DT_SPEC_GET(DT_ALIAS(low_battery_led), gpios),
	.choose = choose_low_battery,
};
#endif

static void blinker_step(struct blinker *b)
{
	const struct pattern *want = b->choose();

	if (atomic_cas(&b->restart_pending, 1, 0) || want != b->current) {
		b->current = want;
		b->step = 0;
		LOG_DBG("pattern %s", want->name);
	}

	/* 時間 0 の段は飛ばす (点灯したまま / 消灯したまま) */
	while (b->current->steps[b->step] == 0) {
		b->step = (b->step + 1) % b->current->len;
	}

	/* 偶数番目が点灯、奇数番目が消灯 */
	gpio_pin_set_dt(&b->gpio, (b->step % 2) == 0);
	uint16_t ms = b->current->steps[b->step];

	b->step = (b->step + 1) % b->current->len;
	k_work_reschedule(&b->work, K_MSEC(ms));
}

static void status_work_handler(struct k_work *work)
{
	ARG_UNUSED(work);

	/* 動き出しは、呼び出し中でなければ割り込んで光らせる */
	if (atomic_cas(&moving_pending, 1, 0) && atomic_get(&alert) == LED_ALERT_NONE) {
		gpio_pin_set_dt(&status.gpio, 1);
		atomic_set(&status.restart_pending, 1); /* 次回は表示を最初から */
		k_work_reschedule(&status.work, K_MSEC(MOVING_FLASH_MS));
		return;
	}
	blinker_step(&status);
}

#if HAS_BATTERY_LEDS
static void charge_work_handler(struct k_work *work)
{
	ARG_UNUSED(work);
	blinker_step(&charge);
}

static void low_batt_work_handler(struct k_work *work)
{
	ARG_UNUSED(work);
	blinker_step(&low_batt);
}
#endif

/* 状態が変わったら、いまの点滅を打ち切って新しい表示を最初から始める */
static void restart(struct blinker *b)
{
	atomic_set(&b->restart_pending, 1);
	k_work_reschedule(&b->work, K_NO_WAIT);
}

static int blinker_init(struct blinker *b, k_work_handler_t handler)
{
	int err;

	if (!gpio_is_ready_dt(&b->gpio)) {
		return -ENODEV;
	}
	err = gpio_pin_configure_dt(&b->gpio, GPIO_OUTPUT_INACTIVE);
	if (err) {
		return err;
	}
	k_work_init_delayable(&b->work, handler);
	restart(b);
	return 0;
}

int led_init(void)
{
	int err = blinker_init(&status, status_work_handler);

#if HAS_BATTERY_LEDS
	err = err ?: blinker_init(&charge, charge_work_handler);
	err = err ?: blinker_init(&low_batt, low_batt_work_handler);
	LOG_INF("battery state on charge-led / low-battery-led");
#endif
	return err;
}

void led_set_alert(enum led_alert a)
{
	if (atomic_set(&alert, a) != (atomic_val_t)a) {
		restart(&status);
	}
}

void led_set_connected(bool c)
{
	if (atomic_set(&is_connected, c) != (atomic_val_t)c) {
		restart(&status);
	}
}

void led_set_battery(enum led_charge charge_now, bool low)
{
	bool low_changed = atomic_set(&is_low_battery, low) != (atomic_val_t)low;
	bool charge_changed = atomic_set(&charge_state, charge_now) != (atomic_val_t)charge_now;

	if (!low_changed && !charge_changed) {
		return;
	}
#if HAS_BATTERY_LEDS
	restart(&charge);
	restart(&low_batt);
#else
	restart(&status);
#endif
}

void led_notify_moving(void)
{
	atomic_set(&moving_pending, 1);
	k_work_reschedule(&status.work, K_NO_WAIT);
}
