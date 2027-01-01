#include "tag_service.h"
#include "motion.h"

#include <zephyr/kernel.h>
#include <zephyr/sys/byteorder.h>
#include <zephyr/bluetooth/bluetooth.h>
#include <zephyr/bluetooth/gatt.h>
#include <zephyr/logging/log.h>

LOG_MODULE_REGISTER(tag_service, LOG_LEVEL_INF);

static const struct bt_uuid_128 service_uuid = BT_UUID_INIT_128(TAG_SERVICE_UUID_VAL);
static const struct bt_uuid_128 motion_uuid = BT_UUID_INIT_128(TAG_MOTION_UUID_VAL);

static bool notify_enabled;

#define MOTION_VALUE_LEN 9

static void encode_motion(uint8_t out[MOTION_VALUE_LEN])
{
	out[0] = motion_is_moving() ? 1 : 0;
	sys_put_le32(motion_event_count(), &out[1]);
	sys_put_le32(motion_seconds_since_change(), &out[5]);
}

static ssize_t read_motion(struct bt_conn *conn, const struct bt_gatt_attr *attr,
			   void *buf, uint16_t len, uint16_t offset)
{
	uint8_t value[MOTION_VALUE_LEN];

	encode_motion(value);
	if (offset == 0) {
		LOG_HEXDUMP_INF(value, sizeof(value), "motion read");
	}
	return bt_gatt_attr_read(conn, attr, buf, len, offset, value, sizeof(value));
}

static void motion_ccc_changed(const struct bt_gatt_attr *attr, uint16_t value)
{
	ARG_UNUSED(attr);
	notify_enabled = (value == BT_GATT_CCC_NOTIFY);
	LOG_INF("motion notify %s", notify_enabled ? "on" : "off");
}

BT_GATT_SERVICE_DEFINE(tag_svc,
	BT_GATT_PRIMARY_SERVICE(&service_uuid),
	BT_GATT_CHARACTERISTIC(&motion_uuid.uuid,
			       BT_GATT_CHRC_READ | BT_GATT_CHRC_NOTIFY,
			       BT_GATT_PERM_READ, read_motion, NULL, NULL),
	BT_GATT_CCC(motion_ccc_changed, BT_GATT_PERM_READ | BT_GATT_PERM_WRITE),
);

void tag_service_notify_motion(void)
{
	uint8_t value[MOTION_VALUE_LEN];

	if (!notify_enabled) {
		return;
	}
	encode_motion(value);
	/* attrs[1] = characteristic 宣言, attrs[2] = 値 */
	int err = bt_gatt_notify(NULL, &tag_svc.attrs[2], value, sizeof(value));

	if (err) {
		LOG_WRN("motion notify failed (%d)", err);
	} else {
		LOG_HEXDUMP_INF(value, sizeof(value), "motion notify sent");
	}
}
