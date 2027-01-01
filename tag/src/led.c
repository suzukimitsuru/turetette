#include "led.h"

#include <zephyr/kernel.h>
#include <zephyr/drivers/gpio.h>
#include <zephyr/sys/atomic.h>

/* 点灯・消灯の時間 (ms) を交互に並べたもの。点灯から始まり、最後まで行ったら繰り返す */
struct pattern {
	const uint16_t *steps;
	size_t len;
};

#define PATTERN(n, ...)                                                                            \
	static const uint16_t n##_steps[] = {__VA_ARGS__};                                         \
	static const struct pattern n = {n##_steps, ARRAY_SIZE(n##_steps)}

PATTERN(pairing_pattern, 100, 900);
PATTERN(finding_pattern, 100, 100);
PATTERN(low_battery_pattern, 200, 200, 200, 4400);

static const struct gpio_dt_spec led = GPIO_DT_SPEC_GET(DT_ALIAS(status_led), gpios);

static atomic_t pairing;
static atomic_t finding;
static atomic_t low_battery;
static atomic_t restart_pending;

/* ここから下の 2 つは blink_work の中でだけ触る */
static const struct pattern *current;
static size_t step;
static struct k_work_delayable blink_work;

static const struct pattern *choose(void)
{
	if (atomic_get(&pairing)) {
		return &pairing_pattern;
	}
	if (atomic_get(&finding)) {
		return &finding_pattern;
	}
	return atomic_get(&low_battery) ? &low_battery_pattern : NULL;
}

static void blink_work_handler(struct k_work *work)
{
	const struct pattern *want = choose();

	ARG_UNUSED(work);
	if (atomic_cas(&restart_pending, 1, 0) || want != current) {
		current = want;
		step = 0;
	}
	if (!current) {
		gpio_pin_set_dt(&led, 0);
		return; /* 消灯中は MCU を起こさない。次の変化で restart() が呼ばれる */
	}
	/* 偶数番目が点灯、奇数番目が消灯 */
	gpio_pin_set_dt(&led, (step % 2) == 0);
	k_work_reschedule(&blink_work, K_MSEC(current->steps[step]));
	step = (step + 1) % current->len;
}

static void set(atomic_t *state, bool on)
{
	if (atomic_set(state, on) != (atomic_val_t)on) {
		atomic_set(&restart_pending, 1);
		k_work_reschedule(&blink_work, K_NO_WAIT);
	}
}

int led_init(void)
{
	if (!gpio_is_ready_dt(&led)) {
		return -ENODEV;
	}
	k_work_init_delayable(&blink_work, blink_work_handler);
	return gpio_pin_configure_dt(&led, GPIO_OUTPUT_INACTIVE);
}

void led_set_pairing(bool on)
{
	set(&pairing, on);
}

void led_set_finding(bool on)
{
	set(&finding, on);
}

void led_set_low_battery(bool low)
{
	set(&low_battery, low);
}
