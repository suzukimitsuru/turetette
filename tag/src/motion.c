/*
 * 動き検知 — LSM6DS3TR-C (I2C 0x6A, INT1 = P0.02)
 *
 * 加速度だけを低電力モード 26 Hz で動かし、ジャイロは止める。
 * 動きは IMU 内蔵の wake-up 機能で検出し、INT1 の割り込みで MCU を起こす。
 * MCU は動いている間ずっと加速度を読んだりしない。
 *
 *   静止 ──(wake-up 割り込み)──▶ 移動 … ここで 1 回だけ通知
 *   移動 ──(TAG_STILL_TIMEOUT_S 秒 割り込み無し)──▶ 静止 … ここで再武装
 *
 * レジスタは ST のデータシート (LSM6DS3TR-C, DocID 030071) による。
 */
#include "motion.h"

#include <zephyr/kernel.h>
#include <zephyr/device.h>
#include <zephyr/drivers/gpio.h>
#include <zephyr/drivers/i2c.h>
#include <zephyr/logging/log.h>

LOG_MODULE_REGISTER(motion, LOG_LEVEL_INF);

#define IMU_NODE DT_NODELABEL(lsm6ds3tr_c)

/* ビルド構成のボードを取り違えると、IMU のノードが無く長いマクロのエラーになる。
 * 先に分かりやすいエラーで止める (tag/README.md §4)。
 */
#if !DT_NODE_EXISTS(IMU_NODE)
#error "tag は xiao_nrf54l15/nrf54l15/cpuapp または xiao_ble/nrf52840/sense 用です。ビルド構成のボード(Board target)を確認してください"
#endif

static const struct i2c_dt_spec imu = I2C_DT_SPEC_GET(IMU_NODE);
static const struct gpio_dt_spec imu_int = GPIO_DT_SPEC_GET(IMU_NODE, irq_gpios);

/* ── LSM6DS3TR-C のレジスタ ───────────────── */
#define REG_WHO_AM_I    0x0F
#define REG_CTRL1_XL    0x10
#define REG_CTRL2_G     0x11
#define REG_CTRL3_C     0x12
#define REG_CTRL6_C     0x15
#define REG_WAKE_UP_SRC 0x1B
#define REG_TAP_CFG     0x58
#define REG_WAKE_UP_THS 0x5B
#define REG_WAKE_UP_DUR 0x5C
#define REG_MD1_CFG     0x5E

#define WHO_AM_I_VALUE  0x6A

#define CTRL1_XL_26HZ_2G   0x20 /* ODR_XL = 26 Hz, FS = ±2 g */
#define CTRL2_G_OFF        0x00 /* ジャイロは power-down */
#define CTRL3_C_SW_RESET   BIT(0)
#define CTRL3_C_IF_INC     BIT(2)
#define CTRL3_C_BDU        BIT(6)
#define CTRL6_C_XL_HM_OFF  BIT(4) /* 高性能モードを切り、低電力モードにする */
#define TAP_CFG_INT_EN     BIT(7)
#define TAP_CFG_LIR        BIT(0) /* 割り込みをラッチ (WAKE_UP_SRC を読むまで保持) */
#define MD1_CFG_INT1_WU    BIT(5)
#define WAKE_UP_SRC_WU_IA  BIT(3)

static motion_changed_cb_t changed_cb;
static bool available;
static atomic_t moving;
static atomic_t event_count;
static int64_t last_change_ms;

static struct gpio_callback int_cb_data;
static struct k_work wakeup_work;
static struct k_work_delayable still_work;

static int reg_write(uint8_t reg, uint8_t val)
{
	int err = i2c_reg_write_byte_dt(&imu, reg, val);

	if (err) {
		LOG_ERR("I2C write 0x%02x failed (%d)", reg, err);
	}
	return err;
}

static void set_moving(bool now_moving)
{
	if (atomic_set(&moving, now_moving) == (atomic_val_t)now_moving) {
		return; /* 変化なし — 通知しない */
	}
	last_change_ms = k_uptime_get();
	LOG_INF("%s", now_moving ? "moving" : "still");
	if (changed_cb) {
		changed_cb(now_moving);
	}
}

static void wakeup_work_handler(struct k_work *work)
{
	uint8_t src = 0;

	ARG_UNUSED(work);

	/* 読むとラッチが解除され、INT1 が下がる */
	if (i2c_reg_read_byte_dt(&imu, REG_WAKE_UP_SRC, &src)) {
		return;
	}
	if (!(src & WAKE_UP_SRC_WU_IA)) {
		return;
	}

	atomic_inc(&event_count);
	set_moving(true);
	k_work_reschedule(&still_work, K_SECONDS(CONFIG_TAG_STILL_TIMEOUT_S));
}

static void still_work_handler(struct k_work *work)
{
	ARG_UNUSED(work);
	set_moving(false);
}

static void imu_int_handler(const struct device *dev, struct gpio_callback *cb, uint32_t pins)
{
	ARG_UNUSED(dev);
	ARG_UNUSED(cb);
	ARG_UNUSED(pins);
	/* 割り込み文脈では I2C を使えないので、ワークキューへ回す */
	k_work_submit(&wakeup_work);
}

static int imu_configure(void)
{
	uint8_t who = 0;
	int err;

	err = i2c_reg_read_byte_dt(&imu, REG_WHO_AM_I, &who);
	if (err) {
		LOG_ERR("IMU not responding (%d) — Sense 版でない可能性", err);
		return err;
	}
	if (who != WHO_AM_I_VALUE) {
		LOG_ERR("unexpected WHO_AM_I 0x%02x", who);
		return -ENODEV;
	}

	err = reg_write(REG_CTRL3_C, CTRL3_C_SW_RESET);
	if (err) {
		return err;
	}
	k_msleep(10);

	err = reg_write(REG_CTRL3_C, CTRL3_C_BDU | CTRL3_C_IF_INC);
	err = err ?: reg_write(REG_CTRL2_G, CTRL2_G_OFF);
	err = err ?: reg_write(REG_CTRL6_C, CTRL6_C_XL_HM_OFF);
	err = err ?: reg_write(REG_CTRL1_XL, CTRL1_XL_26HZ_2G);
	/* WAKE_DUR = 0 (1 サンプル超えで発火) / SLEEP_DUR = 0 */
	err = err ?: reg_write(REG_WAKE_UP_DUR, 0x00);
	err = err ?: reg_write(REG_WAKE_UP_THS, CONFIG_TAG_WAKE_THRESHOLD & 0x3F);
	/* SLOPE_FDS = 0: 傾き(slope)フィルタで重力分を除いた変化を見る */
	err = err ?: reg_write(REG_TAP_CFG, TAP_CFG_INT_EN | TAP_CFG_LIR);
	err = err ?: reg_write(REG_MD1_CFG, MD1_CFG_INT1_WU);

	return err;
}

int motion_init(motion_changed_cb_t cb)
{
	int err;

	changed_cb = cb;
	last_change_ms = k_uptime_get();
	k_work_init(&wakeup_work, wakeup_work_handler);
	k_work_init_delayable(&still_work, still_work_handler);

	if (!i2c_is_ready_dt(&imu) || !gpio_is_ready_dt(&imu_int)) {
		LOG_ERR("I2C or GPIO not ready");
		return -ENODEV;
	}

	/* 電源 (pdm_imu_pwr) の startup-delay-us = 5000 を待つ */
	k_msleep(10);

	err = imu_configure();
	if (err) {
		return err;
	}

	err = gpio_pin_configure_dt(&imu_int, GPIO_INPUT);
	err = err ?: gpio_pin_interrupt_configure_dt(&imu_int, GPIO_INT_EDGE_TO_ACTIVE);
	if (err) {
		LOG_ERR("INT1 setup failed (%d)", err);
		return err;
	}
	gpio_init_callback(&int_cb_data, imu_int_handler, BIT(imu_int.pin));
	gpio_add_callback_dt(&imu_int, &int_cb_data);

	/* 起動前にラッチされた割り込みを捨てる */
	k_work_submit(&wakeup_work);

	available = true;
	LOG_INF("IMU ready (threshold %d, still after %d s)",
		CONFIG_TAG_WAKE_THRESHOLD, CONFIG_TAG_STILL_TIMEOUT_S);
	return 0;
}

bool motion_is_available(void)
{
	return available;
}

bool motion_is_moving(void)
{
	return atomic_get(&moving) != 0;
}

uint32_t motion_event_count(void)
{
	return (uint32_t)atomic_get(&event_count);
}

uint32_t motion_seconds_since_change(void)
{
	return (uint32_t)((k_uptime_get() - last_change_ms) / MSEC_PER_SEC);
}
