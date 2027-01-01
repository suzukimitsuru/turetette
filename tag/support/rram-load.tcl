# OpenOCD で nRF54L15 の RRAM に書き込む手順 (west flash の --cmd-load=tag-load で使う)
#
# ボード定義 (zephyr/boards/seeed/xiao_nrf54l15/support/openocd.cfg) の nrf54l-load は、
# RRAMC.CONFIG に 0x101 (書き込み可・バッファ 1 行) を書いてから load_image するだけで、
# 書き込みバッファを確定しない。そのため最後の 1 行が RRAM に書かれずに残る
# (2026-11-28 に verify_image で 0x00024310〜0x00024313 の 4 バイトが 0xff のままと確認)。
#
# ここでは load_image の後に TASKS_COMMITWRITEBUF を叩いてバッファを確定し、
# 書き込み許可を戻す。レジスタは nrfx の MDK (nrf54l15_types.h) による。
#
#   RRAMC (secure) 0x5004B000
#     TASKS_COMMITWRITEBUF  +0x008
#     CONFIG                +0x500  bit0 = WEN, bit8..13 = WRITEBUFSIZE

proc tag-load {file} {
	mww 0x5004b500 0x101
	load_image $file
	mww 0x5004b008 1
	sleep 10
	mww 0x5004b500 0
}
