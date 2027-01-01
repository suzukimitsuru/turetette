/*
 * 接続・登録 (ペアリング)・見守りの状態と、送信電力の管理 (docs/specification.md §3〜§5)
 *
 *   休み     見守りをしていない。切断しても何もしない
 *   見守り   見守り役 (Apple Watch) とつながっている。弱い電波を使う
 *   離れた   見守り役と切れた。電波を最大にして再接続を待つ。電源が切れても覚えておく
 *
 *   休み ──(見守り開始)──▶ 見守り ──(見守り役と切断)──▶ 離れた
 *                             ▲                              │
 *                             └─(再接続し、電波が近い状態が続く / 「見つけた」)
 */
#ifndef TURETETTE_LINK_H_
#define TURETETTE_LINK_H_

#include <stdbool.h>
#include <stdint.h>

#include <zephyr/bluetooth/conn.h>

/* 通信の形式の版。Info の先頭に入れる */
#define LINK_PROTOCOL_VERSION 1

enum link_mode {
	LINK_MODE_REST = 0,
	LINK_MODE_GUARD = 1,
	LINK_MODE_AWAY = 2,
};

enum link_event {
	LINK_EVENT_NONE = 0,
	LINK_EVENT_CARRIED = 1, /* 持ち去りと見なす動き (判定は本実装で加える) */
	LINK_EVENT_TRIAL = 2,   /* 試験用 */
};

/* Control に書く命令。1 バイト目が命令、2 バイト目からが値 */
enum link_op {
	LINK_OP_GUARD = 0x01,  /* 書いた機器を見守り役にして、見守りを始める */
	LINK_OP_REST = 0x02,   /* 見守りを休む */
	LINK_OP_ACK = 0x03,    /* uint16 seq: Event を受け取った */
	LINK_OP_FOUND = 0x04,  /* 見つけた。弱い電波に戻す */
	LINK_OP_RENAME = 0x05, /* UTF-8 の名前 (1〜29 バイト) */
	LINK_OP_FORGET = 0x06, /* 書いた機器の登録を消す */
	/* ここから下は試験用 (CONFIG_TAG_TRIAL) */
	LINK_OP_TRIAL_EVENT = 0x10, /* uint8 秒: その秒数の後に LINK_EVENT_TRIAL を出す */
	LINK_OP_TRIAL_TX = 0x11,    /* int8 dBm: 見守り中の送信電力 */
};

#define LINK_CONTROL_MAX_LEN 30

struct link_info {
	enum link_mode mode;
	bool pairing_open;
	int8_t guard_tx_dbm;
	uint8_t bonds;
	uint8_t last_disconnect_reason;
};

struct link_event_value {
	uint8_t type;
	uint16_t seq;
	bool acked;
};

/* bt_enable() と settings_load() の後に呼ぶ */
int link_start(void);

/* GATT の書き込みから呼ぶ。中身は専用のワークキューで処理する */
int link_control(struct bt_conn *conn, const uint8_t *data, uint16_t len);

void link_get_info(struct link_info *out);
void link_get_event(struct link_event_value *out);

#endif /* TURETETTE_LINK_H_ */
