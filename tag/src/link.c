/*
 * 接続・登録・見守りの状態と、送信電力の管理 (link.h)
 *
 * Bluetooth のコールバックは受信スレッドで呼ばれ、そこで HCI の応答を待つと止まる。
 * コールバックはメッセージを積むだけにし、状態は link_wq の中でだけ変える。
 */
#include "link.h"
#include "led.h"
#include "tag_service.h"

#include <stdio.h>
#include <string.h>

#include <zephyr/kernel.h>
#include <zephyr/bluetooth/bluetooth.h>
#include <zephyr/bluetooth/hci.h>
#include <zephyr/bluetooth/hci_vs.h>
#include <zephyr/logging/log.h>
#include <zephyr/settings/settings.h>
#include <zephyr/sys/byteorder.h>

LOG_MODULE_REGISTER(link, LOG_LEVEL_INF);

#define ADV_SLACK_MS 20

/* 保存先が無いと、電源を切るたびに登録と見守りの状態が消える。
 * tag/boards/ の .conf を足した後は、ビルドを最初からやり直す (west build -p)
 */
BUILD_ASSERT(!IS_ENABLED(CONFIG_SETTINGS_NONE), "no settings backend: do a pristine build");

/* ── メッセージ ───────────────────────── */

enum msg_type {
	MSG_CONNECTED,
	MSG_DISCONNECTED,
	MSG_RECYCLED,
	MSG_SECURED,
	MSG_BONDS_CHANGED,
	MSG_CONTROL,
};

struct msg {
	enum msg_type type;
	struct bt_conn *conn; /* 参照を持つ。処理した側が返す */
	uint8_t reason;
	uint8_t len;
	uint8_t data[LINK_CONTROL_MAX_LEN];
};

K_MSGQ_DEFINE(msgq, sizeof(struct msg), 16, 4);
K_THREAD_STACK_DEFINE(link_stack, CONFIG_TAG_LINK_STACK_SIZE);

static struct k_work_q link_wq;
static struct k_work msg_work;
static struct k_work_delayable pairing_end_work;
static struct k_work_delayable guardian_missing_work;
static struct k_work_delayable ack_timeout_work;
static struct k_work_delayable near_check_work;
static struct k_work_delayable trial_event_work;

/* ── 状態 (link_wq の中でだけ変える) ────── */

struct peer {
	struct bt_conn *conn;
	bool secured;
	bool forget;
	struct k_work_delayable secure_timeout_work;
};

static struct peer peers[CONFIG_BT_MAX_CONN];

static enum link_mode mode = LINK_MODE_REST;
static bt_addr_le_t guardian;
static int8_t guard_tx_dbm = CONFIG_TAG_TX_GUARD_DBM;

/* 受信スレッドの pairing_accept からも読む */
static atomic_t pairing_open;
static atomic_t bond_count;
static uint8_t last_disconnect_reason;

static uint8_t event_type;
static uint16_t event_seq;
static bool event_acked = true;
static int near_count;
/* わざと切断した。再接続してくるはずなので、すぐには「離れた」としない */
static bool woke_by_disconnect;

static const char *mode_name(enum link_mode m)
{
	return m == LINK_MODE_GUARD ? "guard" : m == LINK_MODE_AWAY ? "away" : "rest";
}

/* ── 保存 ─────────────────────────────── */

static int link_settings_set(const char *name, size_t len, settings_read_cb read_cb, void *cb_arg)
{
	uint8_t m;

	if (!strcmp(name, "mode") && len == sizeof(m)) {
		if (read_cb(cb_arg, &m, sizeof(m)) == sizeof(m) && m <= LINK_MODE_AWAY) {
			mode = m;
		}
		return 0;
	}
	if (!strcmp(name, "guardian") && len == sizeof(guardian)) {
		return read_cb(cb_arg, &guardian, sizeof(guardian)) < 0 ? -EIO : 0;
	}
	if (!strcmp(name, "tx") && len == sizeof(guard_tx_dbm)) {
		return read_cb(cb_arg, &guard_tx_dbm, sizeof(guard_tx_dbm)) < 0 ? -EIO : 0;
	}
	return -ENOENT;
}

SETTINGS_STATIC_HANDLER_DEFINE(tag_link, "tag", NULL, link_settings_set, NULL, NULL);

static void save(const char *key, const void *val, size_t len)
{
	int err = settings_save_one(key, val, len);

	if (err) {
		LOG_ERR("save %s failed (%d)", key, err);
	}
}

/* ── 送信電力と電波強度 ───────────────── */

static int8_t wanted_tx_dbm(void)
{
	switch (mode) {
	case LINK_MODE_GUARD:
		return guard_tx_dbm;
	case LINK_MODE_AWAY:
		return CONFIG_TAG_TX_AWAY_DBM;
	default:
		return 0;
	}
}

static void set_tx_power(uint8_t handle_type, uint16_t handle, int8_t dbm)
{
	struct bt_hci_cp_vs_write_tx_power_level *cp;
	struct bt_hci_rp_vs_write_tx_power_level *rp;
	struct net_buf *buf, *rsp = NULL;
	int err;

	buf = bt_hci_cmd_alloc(K_SECONDS(1));
	if (!buf) {
		LOG_ERR("no HCI buffer for tx power");
		return;
	}
	cp = net_buf_add(buf, sizeof(*cp));
	cp->handle_type = handle_type;
	cp->handle = sys_cpu_to_le16(handle);
	cp->tx_power_level = dbm;

	err = bt_hci_cmd_send_sync(BT_HCI_OP_VS_WRITE_TX_POWER_LEVEL, buf, &rsp);
	if (err) {
		LOG_ERR("tx power %d dBm failed (%d)", dbm, err);
		return;
	}
	rp = (void *)rsp->data;
	LOG_INF("tx power %s: %d dBm (asked %d)",
		handle_type == BT_HCI_VS_LL_HANDLE_TYPE_ADV ? "adv" : "conn",
		rp->selected_tx_power, dbm);
	net_buf_unref(rsp);
}

static void set_conn_tx_power(struct bt_conn *conn)
{
	uint16_t handle;

	if (!bt_hci_get_conn_handle(conn, &handle)) {
		set_tx_power(BT_HCI_VS_LL_HANDLE_TYPE_CONN, handle, wanted_tx_dbm());
	}
}

static int read_rssi(struct bt_conn *conn, int8_t *rssi)
{
	struct bt_hci_cp_read_rssi *cp;
	struct bt_hci_rp_read_rssi *rp;
	struct net_buf *buf, *rsp = NULL;
	uint16_t handle;
	int err = bt_hci_get_conn_handle(conn, &handle);

	if (err) {
		return err;
	}
	buf = bt_hci_cmd_alloc(K_SECONDS(1));
	if (!buf) {
		return -ENOBUFS;
	}
	cp = net_buf_add(buf, sizeof(*cp));
	cp->handle = sys_cpu_to_le16(handle);
	err = bt_hci_cmd_send_sync(BT_HCI_OP_READ_RSSI, buf, &rsp);
	if (err) {
		return err;
	}
	rp = (void *)rsp->data;
	*rssi = rp->rssi;
	net_buf_unref(rsp);
	return 0;
}

/* ── アドバタイズ ─────────────────────── */

static void add_to_accept_list(const struct bt_bond_info *info, void *user_data)
{
	int err = bt_le_filter_accept_list_add(&info->addr);

	ARG_UNUSED(user_data);
	if (err) {
		LOG_ERR("accept list add failed (%d)", err);
	}
}

static void count_bond(const struct bt_bond_info *info, void *user_data)
{
	ARG_UNUSED(info);
	(*(int *)user_data)++;
}

static void update_bond_count(void)
{
	int n = 0;

	bt_foreach_bond(BT_ID_DEFAULT, count_bond, &n);
	atomic_set(&bond_count, n);
}

static int connected_count(void)
{
	int n = 0;

	ARRAY_FOR_EACH(peers, i) {
		n += peers[i].conn != NULL;
	}
	return n;
}

/* ペアリング中だけ、名前とサービス UUID を出す */
static const struct bt_data open_ad[] = {
	BT_DATA_BYTES(BT_DATA_FLAGS, (BT_LE_AD_GENERAL | BT_LE_AD_NO_BREDR)),
	BT_DATA_BYTES(BT_DATA_UUID128_ALL, TAG_SERVICE_UUID_VAL),
};
static const struct bt_data closed_ad[] = {
	BT_DATA_BYTES(BT_DATA_FLAGS, BT_LE_AD_NO_BREDR),
};

/* いまの状態に合わせて、アドバタイズを止めて始め直す */
static void refresh_advertising(void)
{
	bool open = atomic_get(&pairing_open);
	uint32_t ms = open ? CONFIG_TAG_ADV_PAIRING_MS :
		      mode == LINK_MODE_AWAY ? CONFIG_TAG_ADV_AWAY_MS : CONFIG_TAG_ADV_INTERVAL_MS;
	uint32_t options = BT_LE_ADV_OPT_CONN | (open ? 0 : BT_LE_ADV_OPT_FILTER_CONN);
	int err;

	(void)bt_le_adv_stop();

	/* 登録済みの機器がすべてつながっていれば、待つ相手がいない */
	if (!open && atomic_get(&bond_count) <= connected_count()) {
		LOG_INF("advertising off (%d bonds, %d connected)", (int)atomic_get(&bond_count),
			connected_count());
		return;
	}
	if (!open) {
		(void)bt_le_filter_accept_list_clear();
		bt_foreach_bond(BT_ID_DEFAULT, add_to_accept_list, NULL);
	}

	const struct bt_le_adv_param param = {
		.id = BT_ID_DEFAULT,
		.options = options,
		.interval_min = BT_GAP_MS_TO_ADV_INTERVAL(ms),
		.interval_max = BT_GAP_MS_TO_ADV_INTERVAL(ms + ADV_SLACK_MS),
	};

	if (open) {
		const char *name = bt_get_name();
		const struct bt_data sd[] = {
			BT_DATA(BT_DATA_NAME_COMPLETE, name, strlen(name)),
		};

		err = bt_le_adv_start(&param, open_ad, ARRAY_SIZE(open_ad), sd, ARRAY_SIZE(sd));
	} else {
		err = bt_le_adv_start(&param, closed_ad, ARRAY_SIZE(closed_ad), NULL, 0);
	}
	if (err) {
		/* 接続オブジェクトが空いていないときは、解放されたときにやり直す */
		LOG_WRN("advertising failed (%d)", err);
		return;
	}
	LOG_INF("advertising %s, %u ms", open ? "pairing" : "bonded only", ms);
	set_tx_power(BT_HCI_VS_LL_HANDLE_TYPE_ADV, 0, wanted_tx_dbm());
}

/* ── 見守りの状態 ─────────────────────── */

static struct peer *find_guardian(void)
{
	ARRAY_FOR_EACH(peers, i) {
		if (peers[i].conn && peers[i].secured &&
		    bt_addr_le_eq(bt_conn_get_dst(peers[i].conn), &guardian)) {
			return &peers[i];
		}
	}
	return NULL;
}

static void set_mode(enum link_mode m)
{
	uint8_t v = m;

	if (mode == m) {
		return;
	}
	LOG_INF("mode %s -> %s", mode_name(mode), mode_name(m));
	mode = m;
	near_count = 0;
	save("tag/mode", &v, sizeof(v));
	ARRAY_FOR_EACH(peers, i) {
		if (peers[i].conn) {
			set_conn_tx_power(peers[i].conn);
		}
	}
	refresh_advertising();
}

/* 強い電波では離れたままつながる。近い電波が続いたときだけ「戻った」とする */
static void near_check_handler(struct k_work *work)
{
	struct peer *g = find_guardian();
	int8_t rssi;

	ARG_UNUSED(work);
	if (mode != LINK_MODE_AWAY || !g) {
		return;
	}
	if (read_rssi(g->conn, &rssi) == 0) {
		near_count = rssi >= CONFIG_TAG_NEAR_RSSI_DBM ? near_count + 1 : 0;
		LOG_INF("away rssi %d dBm (near %d/%d)", rssi, near_count, CONFIG_TAG_NEAR_COUNT);
		if (near_count >= CONFIG_TAG_NEAR_COUNT) {
			set_mode(LINK_MODE_GUARD);
			return;
		}
	}
	k_work_reschedule_for_queue(&link_wq, &near_check_work, K_SECONDS(1));
}

/* ── Event ────────────────────────────── */

static void raise_event(enum link_event type)
{
	struct peer *g = find_guardian();

	event_type = type;
	event_seq++;
	event_acked = false;
	LOG_INF("event %u seq %u", event_type, event_seq);
	if (!g) {
		return; /* 再接続したときに読まれる */
	}
	(void)tag_service_notify_event(g->conn);
	k_work_reschedule_for_queue(&link_wq, &ack_timeout_work, K_SECONDS(CONFIG_TAG_ACK_TIMEOUT_S));
}

/* 通知で起きなかった。わざと切断して起こす。1 つの Event につき 1 回だけ */
static void ack_timeout_handler(struct k_work *work)
{
	struct peer *g = find_guardian();

	ARG_UNUSED(work);
	if (event_acked || !g) {
		return;
	}
	LOG_INF("no ack for seq %u, disconnecting to wake the watch", event_seq);
	woke_by_disconnect = bt_conn_disconnect(g->conn, BT_HCI_ERR_REMOTE_USER_TERM_CONN) == 0;
}

static void trial_event_handler(struct k_work *work)
{
	ARG_UNUSED(work);
	raise_event(LINK_EVENT_TRIAL);
}

/* ── 命令 ─────────────────────────────── */

static void handle_control(struct bt_conn *conn, const uint8_t *data, uint8_t len)
{
	const uint8_t *arg = &data[1];
	uint8_t arg_len = len - 1;

	LOG_INF("control 0x%02x", data[0]);

	switch (data[0]) {
	case LINK_OP_GUARD:
		if (!bt_addr_le_eq(&guardian, bt_conn_get_dst(conn))) {
			bt_addr_le_copy(&guardian, bt_conn_get_dst(conn));
			save("tag/guardian", &guardian, sizeof(guardian));
		}
		/* 離れている間の再接続では戻さない。near_check_handler が確かめる */
		if (mode == LINK_MODE_REST) {
			set_mode(LINK_MODE_GUARD);
		} else if (mode == LINK_MODE_AWAY) {
			k_work_reschedule_for_queue(&link_wq, &near_check_work, K_SECONDS(1));
		}
		break;
	case LINK_OP_REST:
		set_mode(LINK_MODE_REST);
		break;
	case LINK_OP_ACK:
		if (arg_len == 2 && sys_get_le16(arg) == event_seq) {
			event_acked = true;
			(void)k_work_cancel_delayable(&ack_timeout_work);
		}
		break;
	case LINK_OP_FOUND:
		if (mode == LINK_MODE_AWAY) {
			set_mode(LINK_MODE_GUARD);
		}
		break;
	case LINK_OP_RENAME: {
		char name[CONFIG_BT_DEVICE_NAME_MAX + 1];

		if (arg_len == 0 || arg_len >= sizeof(name)) {
			break;
		}
		memcpy(name, arg, arg_len);
		name[arg_len] = '\0';
		LOG_INF("rename: %d", bt_set_name(name)); /* 保存もされる */
		if (atomic_get(&pairing_open)) {
			refresh_advertising();
		}
		break;
	}
	case LINK_OP_FORGET:
		peers[bt_conn_index(conn)].forget = true;
		(void)bt_conn_disconnect(conn, BT_HCI_ERR_REMOTE_USER_TERM_CONN);
		break;
#if defined(CONFIG_TAG_TRIAL)
	case LINK_OP_TRIAL_EVENT:
		if (arg_len == 1) {
			k_work_reschedule_for_queue(&link_wq, &trial_event_work, K_SECONDS(arg[0]));
		}
		break;
	case LINK_OP_TRIAL_TX:
		if (arg_len == 1) {
			guard_tx_dbm = (int8_t)arg[0];
			save("tag/tx", &guard_tx_dbm, sizeof(guard_tx_dbm));
			ARRAY_FOR_EACH(peers, i) {
				if (peers[i].conn) {
					set_conn_tx_power(peers[i].conn);
				}
			}
		}
		break;
#endif
	default:
		LOG_WRN("unknown control 0x%02x", data[0]);
		break;
	}
}

/* ── 接続の出入り ─────────────────────── */

static void secure_timeout_handler(struct k_work *work)
{
	struct peer *p = CONTAINER_OF(k_work_delayable_from_work(work), struct peer,
				      secure_timeout_work);

	if (p->conn && !p->secured) {
		LOG_WRN("not encrypted in time, disconnecting");
		(void)bt_conn_disconnect(p->conn, BT_HCI_ERR_AUTH_FAIL);
	}
}

static void handle_connected(struct bt_conn *conn)
{
	struct peer *p = &peers[bt_conn_index(conn)];

	p->conn = bt_conn_ref(conn);
	p->secured = false;
	p->forget = false;
	set_conn_tx_power(conn);
	k_work_reschedule_for_queue(&link_wq, &p->secure_timeout_work,
				    K_SECONDS(CONFIG_TAG_SECURE_TIMEOUT_S));
	refresh_advertising(); /* ほかの登録済みの機器も待つ */
}

static void handle_secured(struct bt_conn *conn)
{
	struct peer *p = &peers[bt_conn_index(conn)];

	if (p->conn != conn) {
		return;
	}
	p->secured = true;
	(void)k_work_cancel_delayable(&p->secure_timeout_work);
	update_bond_count();
	if (p == find_guardian() && mode == LINK_MODE_AWAY) {
		near_count = 0;
		k_work_reschedule_for_queue(&link_wq, &near_check_work, K_SECONDS(1));
	}
}

static void handle_disconnected(struct bt_conn *conn, uint8_t reason)
{
	struct peer *p = &peers[bt_conn_index(conn)];
	bt_addr_le_t addr;
	bool was_guardian;

	if (p->conn != conn) {
		return;
	}
	bt_addr_le_copy(&addr, bt_conn_get_dst(conn));
	was_guardian = p == find_guardian();
	last_disconnect_reason = reason;
	(void)k_work_cancel_delayable(&p->secure_timeout_work);
	bt_conn_unref(p->conn);
	p->conn = NULL;
	p->secured = false;

	if (p->forget) {
		LOG_INF("forget: %d", bt_unpair(BT_ID_DEFAULT, &addr));
		p->forget = false;
		update_bond_count();
		if (was_guardian) {
			set_mode(LINK_MODE_REST);
		}
	} else if (was_guardian && mode == LINK_MODE_GUARD) {
		if (woke_by_disconnect) {
			k_work_reschedule_for_queue(&link_wq, &guardian_missing_work,
						    K_SECONDS(CONFIG_TAG_GUARDIAN_RETURN_S));
		} else {
			set_mode(LINK_MODE_AWAY);
		}
	}
	if (was_guardian) {
		woke_by_disconnect = false;
	}
	refresh_advertising();
}

static void msg_work_handler(struct k_work *work)
{
	struct msg m;

	ARG_UNUSED(work);
	while (k_msgq_get(&msgq, &m, K_NO_WAIT) == 0) {
		switch (m.type) {
		case MSG_CONNECTED:
			handle_connected(m.conn);
			break;
		case MSG_DISCONNECTED:
			handle_disconnected(m.conn, m.reason);
			break;
		case MSG_SECURED:
			handle_secured(m.conn);
			break;
		case MSG_BONDS_CHANGED:
			update_bond_count();
			break;
		case MSG_RECYCLED:
			refresh_advertising();
			break;
		case MSG_CONTROL:
			/* 命令の後に切断していたら、もう扱わない */
			if (peers[bt_conn_index(m.conn)].conn == m.conn) {
				handle_control(m.conn, m.data, m.len);
			}
			break;
		}
		if (m.conn) {
			bt_conn_unref(m.conn);
		}
	}
}

static int post(struct msg *m, struct bt_conn *conn)
{
	m->conn = conn ? bt_conn_ref(conn) : NULL;
	if (k_msgq_put(&msgq, m, K_NO_WAIT)) {
		LOG_ERR("message queue full (type %d)", m->type);
		if (m->conn) {
			bt_conn_unref(m->conn);
		}
		return -ENOMEM;
	}
	k_work_submit_to_queue(&link_wq, &msg_work);
	return 0;
}

/* ── Bluetooth のコールバック (受信スレッド) ── */

static void on_connected(struct bt_conn *conn, uint8_t err)
{
	char addr[BT_ADDR_LE_STR_LEN];
	struct msg m = {.type = MSG_CONNECTED};

	bt_addr_le_to_str(bt_conn_get_dst(conn), addr, sizeof(addr));
	if (err) {
		LOG_WRN("connect to %s failed (0x%02x)", addr, err);
		return;
	}
	LOG_INF("connected %s", addr);
	(void)post(&m, conn);
}

static void on_disconnected(struct bt_conn *conn, uint8_t reason)
{
	struct msg m = {.type = MSG_DISCONNECTED, .reason = reason};

	LOG_INF("disconnected (reason 0x%02x)", reason);
	(void)post(&m, conn);
}

static void on_recycled(void)
{
	struct msg m = {.type = MSG_RECYCLED};

	(void)post(&m, NULL);
}

static void on_security_changed(struct bt_conn *conn, bt_security_t level, enum bt_security_err err)
{
	struct msg m = {.type = MSG_SECURED};

	if (err) {
		LOG_WRN("security failed (%d)", err);
		return;
	}
	LOG_INF("security level %d", level);
	if (level >= BT_SECURITY_L2) {
		(void)post(&m, conn);
	}
}

BT_CONN_CB_DEFINE(link_conn_callbacks) = {
	.connected = on_connected,
	.disconnected = on_disconnected,
	.recycled = on_recycled,
	.security_changed = on_security_changed,
};

static enum bt_security_err pairing_accept(struct bt_conn *conn,
					   const struct bt_conn_pairing_feat *const feat)
{
	ARG_UNUSED(conn);
	ARG_UNUSED(feat);

	if (!atomic_get(&pairing_open)) {
		LOG_WRN("pairing refused: window closed");
		return BT_SECURITY_ERR_PAIR_NOT_ALLOWED;
	}
	/* 満杯でも、登録済みの機器のやり直しは受ける。新しい機器は鍵の保存場所が無く失敗する */
	return BT_SECURITY_ERR_SUCCESS;
}

static const struct bt_conn_auth_cb auth_cb = {
	.pairing_accept = pairing_accept,
};

static void pairing_complete(struct bt_conn *conn, bool bonded)
{
	struct msg m = {.type = MSG_BONDS_CHANGED};

	ARG_UNUSED(conn);
	LOG_INF("pairing complete (bonded %d)", bonded);
	(void)post(&m, NULL);
}

static void pairing_failed(struct bt_conn *conn, enum bt_security_err reason)
{
	ARG_UNUSED(conn);
	LOG_WRN("pairing failed (%d)", reason);
}

static struct bt_conn_auth_info_cb auth_info_cb = {
	.pairing_complete = pairing_complete,
	.pairing_failed = pairing_failed,
};

/* ── 開始 ─────────────────────────────── */

static void pairing_end_handler(struct k_work *work)
{
	ARG_UNUSED(work);
	LOG_INF("pairing window closed");
	atomic_set(&pairing_open, 0);
	led_set_pairing(false);
	refresh_advertising();
}

/* 再起動、またはわざとした切断の後、見守り役が戻らない。切断と同じに扱い、ペアリングも閉じる */
static void guardian_missing_handler(struct k_work *work)
{
	ARG_UNUSED(work);
	if (mode != LINK_MODE_GUARD || find_guardian()) {
		return;
	}
	LOG_INF("guardian did not return");
	(void)k_work_cancel_delayable(&pairing_end_work);
	atomic_set(&pairing_open, 0);
	led_set_pairing(false);
	set_mode(LINK_MODE_AWAY);
}

static void set_default_name(void)
{
	bt_addr_le_t addr;
	size_t count = 1;
	char name[sizeof("Turetette-XXXX")];

	if (strcmp(bt_get_name(), CONFIG_BT_DEVICE_NAME)) {
		return; /* 保存された名前がある */
	}
	bt_id_get(&addr, &count);
	snprintf(name, sizeof(name), "Turetette-%02X%02X", addr.a.val[1], addr.a.val[0]);
	(void)bt_set_name(name);
}

int link_start(void)
{
	int err;

#if defined(CONFIG_TAG_ERASE_BONDS_ON_BOOT)
	LOG_WRN("erasing all bonds (CONFIG_TAG_ERASE_BONDS_ON_BOOT)");
	(void)bt_unpair(BT_ID_DEFAULT, BT_ADDR_LE_ANY);
	mode = LINK_MODE_REST;
	save("tag/mode", &(uint8_t){LINK_MODE_REST}, 1);
#endif

	k_work_queue_init(&link_wq);
	k_work_queue_start(&link_wq, link_stack, K_THREAD_STACK_SIZEOF(link_stack),
			   K_PRIO_PREEMPT(5), NULL);
	k_work_init(&msg_work, msg_work_handler);
	k_work_init_delayable(&pairing_end_work, pairing_end_handler);
	k_work_init_delayable(&guardian_missing_work, guardian_missing_handler);
	k_work_init_delayable(&ack_timeout_work, ack_timeout_handler);
	k_work_init_delayable(&near_check_work, near_check_handler);
	k_work_init_delayable(&trial_event_work, trial_event_handler);
	ARRAY_FOR_EACH(peers, i) {
		k_work_init_delayable(&peers[i].secure_timeout_work, secure_timeout_handler);
	}

	err = bt_conn_auth_cb_register(&auth_cb);
	err = err ?: bt_conn_auth_info_cb_register(&auth_info_cb);
	if (err) {
		return err;
	}

	set_default_name();
	update_bond_count();
	if (mode == LINK_MODE_GUARD) {
		k_work_schedule_for_queue(&link_wq, &guardian_missing_work,
					  K_SECONDS(CONFIG_TAG_GUARDIAN_RETURN_S));
	}
	LOG_INF("name \"%s\", mode %s, %d bonds", bt_get_name(), mode_name(mode),
		(int)atomic_get(&bond_count));

	/* 忘れ物・盗難モード中のリセットでは、ペアリングを受け付けない */
	if (mode == LINK_MODE_AWAY && atomic_get(&bond_count) > 0) {
		LOG_INF("away: pairing stays closed");
	} else {
		atomic_set(&pairing_open, 1);
		led_set_pairing(true);
		LOG_INF("pairing window open for %d s", CONFIG_TAG_PAIRING_WINDOW_S);
		k_work_schedule_for_queue(&link_wq, &pairing_end_work,
					  K_SECONDS(CONFIG_TAG_PAIRING_WINDOW_S));
	}

	on_recycled(); /* 最初のアドバタイズも link_wq で始める */
	return 0;
}

int link_control(struct bt_conn *conn, const uint8_t *data, uint16_t len)
{
	struct msg m = {.type = MSG_CONTROL, .len = len};

	if (len == 0 || len > sizeof(m.data)) {
		return -EINVAL;
	}
	memcpy(m.data, data, len);
	return post(&m, conn);
}

void link_get_info(struct link_info *out)
{
	out->mode = mode;
	out->pairing_open = atomic_get(&pairing_open);
	out->guard_tx_dbm = guard_tx_dbm;
	out->bonds = atomic_get(&bond_count);
	out->last_disconnect_reason = last_disconnect_reason;
}

void link_get_event(struct link_event_value *out)
{
	out->type = event_type;
	out->seq = event_seq;
	out->acked = event_acked;
}
