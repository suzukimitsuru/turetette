/*
 * Turetette Tag Service (独自 GATT サービス)
 *
 *   Service   C1760001-C9D7-454C-B74F-E46CA7928946
 *   Motion    C1760002-C9D7-454C-B74F-E46CA7928946  Read / Notify
 *
 * Motion の値 (9 バイト, リトルエンディアン):
 *   [0]    uint8  state           0 = 静止, 1 = 移動
 *   [1..4] uint32 event_count     起動からの wake-up 割り込みの累計
 *   [5..8] uint32 seconds_since   最後に state が変わってからの秒数
 *
 * notify は state が変わったときだけ送る (立ち上がり 1 回 + 静止へ戻る 1 回)。
 * 詳細は docs/tag-design.md §5。
 */
#ifndef TURETETTE_TAG_SERVICE_H_
#define TURETETTE_TAG_SERVICE_H_

#include <stdbool.h>
#include <zephyr/bluetooth/uuid.h>

#define TAG_UUID_BASE(n) BT_UUID_128_ENCODE(0xC1760000 | (n), 0xC9D7, 0x454C, 0xB74F, 0xE46CA7928946)

#define TAG_SERVICE_UUID_VAL TAG_UUID_BASE(0x0001)
#define TAG_MOTION_UUID_VAL  TAG_UUID_BASE(0x0002)

/* 状態が変わったら呼ぶ。購読されていれば notify する */
void tag_service_notify_motion(void);

#endif /* TURETETTE_TAG_SERVICE_H_ */
