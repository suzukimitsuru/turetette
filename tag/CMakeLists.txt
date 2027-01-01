# Turetette タグ (Seeed Studio XIAO nRF54L15 Sense / XIAO nRF52840 Sense) のファームウェア
#
# ビルド: west build -b xiao_nrf54l15/nrf54l15/cpuapp tag
#         west build -b xiao_ble/nrf52840/sense tag
cmake_minimum_required(VERSION 3.20.0)

find_package(Zephyr REQUIRED HINTS $ENV{ZEPHYR_BASE})
project(turetette_tag)

# ビルド構成のボードを取り違えた(例: nrf54l15dk)ときは、コンパイル前に止める。
# 対応するのは IMU (LSM6DS3TR-C) を持ち、tag/boards/ に上書きがあるボードだけ。
#   xiao_nrf54l15/nrf54l15/cpuapp  (XIAO nRF54L15 Sense)
#   xiao_ble/nrf52840/sense        (XIAO nRF52840 Sense)
dt_nodelabel(imu_path NODELABEL lsm6ds3tr_c)
dt_alias(status_led_path PROPERTY status-led)
if(NOT DEFINED imu_path OR NOT DEFINED status_led_path)
  message(FATAL_ERROR
    "tag は xiao_nrf54l15/nrf54l15/cpuapp または xiao_ble/nrf52840/sense 用です "
    "(いまのボード: ${BOARD}/${BOARD_QUALIFIERS})。"
    "ビルド構成のボード(Board target)を確認してください。")
endif()

target_sources(app PRIVATE
  src/main.c
  src/link.c
  src/motion.c
  src/tag_service.c
  src/led.c
  src/battery.c
)
