#include "tag_service.h"
#include "link.h"
#include "motion.h"

#include <zephyr/kernel.h>
#include <zephyr/sys/byteorder.h>
#include <zephyr/bluetooth/bluetooth.h>
#include <zephyr/bluetooth/gatt.h>
#include <zephyr/logging/log.h>

LOG_MODULE_REGISTER(tag_service, LOG_LEVEL_INF);

static const struct bt_uuid_128 service_uuid = BT_UUID_INIT_128(TAG_SERVICE_UUID_VAL);
static const struct bt_uuid_128 motion_uuid = BT_UUID_INIT_128(TAG_MOTION_UUID_VAL);
static const struct bt_uuid_128 info_uuid = BT_UUID_INIT_128(TAG_INFO_UUID_VAL);
static const struct bt_uuid_128 control_uuid = BT_UUID_INIT_128(TAG_CONTROL_UUID_VAL);
static const struct bt_uuid_128 event_uuid = BT_UUID_INIT_128(TAG_EVENT_UUID_VAL);

#define MOTION_VALUE_LEN 9
#define EVENT_VALUE_LEN 4

#define PERM_CCC (BT_GATT_PERM_READ_ENCRYPT | BT_GATT_PERM_WRITE_ENCRYPT)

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
	return bt_gatt_attr_read(conn, attr, buf, len, offset, value, sizeof(value));
}

static ssize_t read_info(struct bt_conn *conn, const struct bt_gatt_attr *attr,
			 void *buf, uint16_t len, uint16_t offset)
{
	struct link_info info;

	link_get_info(&info);

	const uint8_t value[] = {
		LINK_PROTOCOL_VERSION,
		(motion_is_available() ? BIT(0) : 0) | (info.pairing_open ? BIT(1) : 0),
		info.mode,
		(uint8_t)info.guard_tx_dbm,
		info.bonds,
		CONFIG_BT_MAX_PAIRED,
		info.last_disconnect_reason,
		0,
	};

	return bt_gatt_attr_read(conn, attr, buf, len, offset, value, sizeof(value));
}

static void encode_event(uint8_t out[EVENT_VALUE_LEN])
{
	struct link_event_value ev;

	link_get_event(&ev);
	out[0] = ev.type;
	sys_put_le16(ev.seq, &out[1]);
	out[3] = ev.acked ? 1 : 0;
}

static ssize_t read_event(struct bt_conn *conn, const struct bt_gatt_attr *attr,
			  void *buf, uint16_t len, uint16_t offset)
{
	uint8_t value[EVENT_VALUE_LEN];

	encode_event(value);
	return bt_gatt_attr_read(conn, attr, buf, len, offset, value, sizeof(value));
}

static ssize_t write_control(struct bt_conn *conn, const struct bt_gatt_attr *attr,
			     const void *buf, uint16_t len, uint16_t offset, uint8_t flags)
{
	ARG_UNUSED(attr);

	if (flags & BT_GATT_WRITE_FLAG_PREPARE) {
		return 0;
	}
	if (offset != 0) {
		return BT_GATT_ERR(BT_ATT_ERR_INVALID_OFFSET);
	}
	switch (link_control(conn, buf, len)) {
	case 0:
		return len;
	case -EINVAL:
		return BT_GATT_ERR(BT_ATT_ERR_INVALID_ATTRIBUTE_LEN);
	default:
		return BT_GATT_ERR(BT_ATT_ERR_INSUFFICIENT_RESOURCES);
	}
}

BT_GATT_SERVICE_DEFINE(tag_svc,
	BT_GATT_PRIMARY_SERVICE(&service_uuid),
	BT_GATT_CHARACTERISTIC(&motion_uuid.uuid,
			       BT_GATT_CHRC_READ | BT_GATT_CHRC_NOTIFY,
			       BT_GATT_PERM_READ_ENCRYPT, read_motion, NULL, NULL),
	BT_GATT_CCC(NULL, PERM_CCC),
	BT_GATT_CHARACTERISTIC(&info_uuid.uuid,
			       BT_GATT_CHRC_READ,
			       BT_GATT_PERM_READ_ENCRYPT, read_info, NULL, NULL),
	BT_GATT_CHARACTERISTIC(&control_uuid.uuid,
			       BT_GATT_CHRC_WRITE,
			       BT_GATT_PERM_WRITE_ENCRYPT, NULL, write_control, NULL),
	BT_GATT_CHARACTERISTIC(&event_uuid.uuid,
			       BT_GATT_CHRC_READ | BT_GATT_CHRC_NOTIFY,
			       BT_GATT_PERM_READ_ENCRYPT, read_event, NULL, NULL),
	BT_GATT_CCC(NULL, PERM_CCC),
);

void tag_service_notify_motion(void)
{
	uint8_t value[MOTION_VALUE_LEN];
	int err;

	encode_motion(value);
	/* 購読している機器だけに届く。誰も購読していなければ -ENOTCONN が返る */
	err = bt_gatt_notify_uuid(NULL, &motion_uuid.uuid, tag_svc.attrs, value, sizeof(value));
	if (err && err != -ENOTCONN) {
		LOG_WRN("motion notify failed (%d)", err);
	}
}

int tag_service_notify_event(struct bt_conn *conn)
{
	uint8_t value[EVENT_VALUE_LEN];
	int err;

	encode_event(value);
	err = bt_gatt_notify_uuid(conn, &event_uuid.uuid, tag_svc.attrs, value, sizeof(value));
	if (err) {
		LOG_WRN("event notify failed (%d)", err);
	}
	return err;
}
