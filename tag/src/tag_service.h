/*
 * Turetette Tag Service (独自 GATT サービス)
 *
 *   Service   C1760001-C9D7-454C-B74F-E46CA7928946
 *   Motion    C1760002-C9D7-454C-B74F-E46CA7928946  Read / Notify
 *   Info      C1760003-C9D7-454C-B74F-E46CA7928946  Read
 *   Control   C1760004-C9D7-454C-B74F-E46CA7928946  Write
 *   Event     C1760005-C9D7-454C-B74F-E46CA7928946  Read / Notify
 *
 * すべて暗号化した接続だけで使える。最初の読み書きで、相手の機器がペアリングを始める。
 *
 * Motion の値 (9 バイト, リトルエンディアン):
 *   [0]    uint8  state           0 = 静止, 1 = 移動
 *   [1..4] uint32 event_count     起動からの wake-up 割り込みの累計
 *   [5..8] uint32 seconds_since   最後に state が変わってからの秒数
 *
 * Info の値 (8 バイト):
 *   [0] uint8 通信の形式の版   [1] uint8 bit0 = 動きセンサあり, bit1 = ペアリング中
 *   [2] uint8 0 = 休み, 1 = 見守り, 2 = 離れた   [3] int8 見守り中の送信電力 (dBm)
 *   [4] uint8 登録数   [5] uint8 登録の上限   [6] uint8 最後の切断の理由   [7] uint8 予備
 *
 * Event の値 (4 バイト): [0] uint8 種類   [1..2] uint16 番号   [3] uint8 1 = 応答済み
 * Control の命令は link.h の enum link_op。
 *
 * Motion の notify は state が変わったときだけ送る (立ち上がり 1 回 + 静止へ戻る 1 回)。
 * 詳細は docs/tag-design.md §5。
 */
#ifndef TURETETTE_TAG_SERVICE_H_
#define TURETETTE_TAG_SERVICE_H_

#include <stdbool.h>
#include <zephyr/bluetooth/conn.h>
#include <zephyr/bluetooth/uuid.h>

#define TAG_UUID_BASE(n) BT_UUID_128_ENCODE(0xC1760000 | (n), 0xC9D7, 0x454C, 0xB74F, 0xE46CA7928946)

#define TAG_SERVICE_UUID_VAL TAG_UUID_BASE(0x0001)
#define TAG_MOTION_UUID_VAL  TAG_UUID_BASE(0x0002)
#define TAG_INFO_UUID_VAL    TAG_UUID_BASE(0x0003)
#define TAG_CONTROL_UUID_VAL TAG_UUID_BASE(0x0004)
#define TAG_EVENT_UUID_VAL   TAG_UUID_BASE(0x0005)

/* 状態が変わったら呼ぶ。購読されていれば notify する */
void tag_service_notify_motion(void);

/* Event を 1 台へ notify する */
int tag_service_notify_event(struct bt_conn *conn);

#endif /* TURETETTE_TAG_SERVICE_H_ */
