# Turetette（連れてって）

持ち物に付けたタグが離れたときや持ち去られたときに、Apple Watch で知らせるアプリとタグ。

**いまの段階**: 仕様書 [docs/specification.md](docs/specification.md)(第 7 版)を確定し、
試作 1(タグと Apple Watch の直接接続)をビルドできるようにした。次は実機で確かめる。
手順は [docs/trial-1.md](docs/trial-1.md)。

> いまの Apple Watch アプリは、起動すると本体ではなく「試作 1」の画面を表示する。
> `Trial/TrialLog.swift` の `TrialConfig.enabled` を `false` にすると本体に戻る。

## 概要

Apple Watch を装着したユーザーが、BLE接続したデバイス（例：スマートフォン、タグ）から離れた際に、手動で停止するまで鳴り続けるアラームを提供します。

## フォルダ構成

```text
turetette/
├── apple-watch/          # Apple Watch アプリ (watchOS / Swift)
│   └── TuretetteWatch/
│       ├── TuretetteWatch.xcodeproj/
│       └── TuretetteWatch/
│           ├── TuretetteWatchApp.swift   # アプリエントリポイント
│           ├── ContentView.swift         # メイン画面
│           ├── Managers/
│           │   ├── BLEManager.swift      # BLE管理・距離計算
│           │   ├── MotionManager.swift   # モーション検出
│           │   └── AlarmManager.swift    # アラーム管理
│           ├── Views/
│           │   ├── DeviceScanView.swift  # デバイスリスト画面
│           │   └── AlarmView.swift       # アラーム画面
│           ├── Spike/                    # G0 の計測用 (計測が済んだら削除)
│           ├── Trial/                    # 試作 1 の計測用 (同上)
│           ├── Assets.xcassets/
│           └── Info.plist
├── tag/                  # 忘れ物防止・盗難防止タグのファームウェア
│   ├── CMakeLists.txt    #   (XIAO nRF54L15 Sense・XIAO nRF52840 / nRF Connect SDK / C)
│   ├── Kconfig           #   しきい値などのアプリ設定
│   ├── prj.conf
│   ├── boards/           #   ボード別のデバイスツリーの上書き (.overlay) と設定 (.conf)
│   │   ├── xiao_nrf54l15_nrf54l15_cpuapp.overlay  # XIAO nRF54L15 Sense
│   │   └── xiao_ble_nrf52840_sense.overlay        # XIAO nRF52840 (無印・Sense)
│   ├── support/
│   │   └── rram-load.tcl #   OpenOCD の書き込み手順 (RRAM のバッファ確定)
│   └── src/
│       ├── main.c        #   起動・Immediate Alert・Battery Service
│       ├── link.c        #   ペアリング・接続・見守りの状態・送信電力
│       ├── motion.c      #   IMU (LSM6DS3TR-C) の動き出し検知
│       ├── tag_service.c #   独自のサービス (Motion・Info・Control・Event)
│       ├── battery.c     #   電池電圧の測定
│       └── led.c         #   LED による状態表示
├── ios/                  # (予定・今回の範囲外) iPhone アプリ (iOS / Swift)
└── android/              # (予定) Android アプリ (Kotlin / Java)
```

## Apple Watch アプリ機能

### BLE距離監視

- 周辺のBLEデバイスをスキャン・接続
- 1秒ごとに電波強度(RSSI)を取得
- RSSI → 距離変換: `distance = 10 ^ ((txPower - RSSI) / (10 × n))`
  (txPower = -59 dBm @ 1m、n = 2.0)
- 2m以上離れると `isOutOfRange = true`

### モーション検知トリガー

- `CMMotionActivityManager` で静止→歩行/走行の状態変化を検知
- 立ち上がり・歩き出しのタイミングでBLE距離チェックを実行

### アラーム

止めるまで鳴り続けるアラームを 3 段構えで実装しています(設計 §7)。

- BLE距離超過 × モーション検知で発動
- **ローカル通知の連投**(5 秒間隔 × 48 発)で、画面が消えていても鳴らし続ける
- **`WKExtendedRuntimeSession`** で、前面化した後は止めるまでハプティクスを継続
- 通知の「停止」アクションから、アプリを開かずに止められる
- 全画面アラーム表示(赤背景 + 停止ボタン)

> **既知の制限**: 集中モード(就寝モードを含む)を貫通するには
> Time Sensitive Notifications capability が必要ですが、
> **無料の Personal Team では付与できません**(有料の Apple Developer Program が必要)。
> 現状は**集中モード中にアラームが無音になります**。
> 詳細は [docs/watch-alarm-design.md](docs/watch-alarm-design.md) §2.4 と
> [docs/roadmap.html](docs/roadmap.html) の P1-4 を参照してください。
>
> `WKExtendedRuntimeSession` は本実装(P8-5)でやめ、停止するまで繰り返す通知に置き換えます。

## 設計ドキュメント

| ドキュメント                                               | 内容                                                                                                                                                                                                                                                                                                                                                                                                                                                              |
| ---------------------------------------------------------- | ----------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------- |
| [docs/specification.md](docs/specification.md)             | **仕様書(第 7 版)**。ペアリング、判定、アラーム、LED、タグの中継、合否の基準、変更の手順。ほかの文書より優先する                                                                                                                                                                                                                                                                                                                                                  |
| [docs/trial-1.md](docs/trial-1.md)                         | 試作 1(直接接続)の試験手順と結果の記録                                                                                                                                                                                                                                                                                                                                                                                                                            |
| [docs/watch-alarm-design.md](docs/watch-alarm-design.md)   | iPhone スリープ中に Apple Watch へ通知し、ユーザが止めるまでアラームを鳴らす方式の検討（BLE 切断検知 / GPS 距離比較 / GPS 方式の欠点 §12 / 移動開始で検出モードへ移る仕様 §13 / 歩行距離による遡及検出 §14 / iPhone 側のジオフェンスによる盗難検知 §15 / AirTag が使えない理由 §16 / BLE の実効レンジと切断条件 §17 / 背景実行能力の iOS・watchOS 対比 §18 / 背景での切断検知の可否と SDK 検証 §19 / タグ機器の選定(MESH-100AC・汎用紛失防止タグ・自作タグ) §20） |
| [docs/implementation-plan.md](docs/implementation-plan.md) | 上記の検討から起こした実装計画（フェーズ G0〜P9、試作 T1〜T3、完了条件、検証ゲート）                                                                                                                                                                                                                                                                                                                                                                              |
| [docs/spike-g0.md](docs/spike-g0.md)                       | G0 実機スパイクの手順と結果（第 1 回の途中経過で、G0-5 の `registerForConnectionEvents` が背景でも発火することを確認）                                                                                                                                                                                                                                                                                                                                            |
| [docs/tag-design.md](docs/tag-design.md)                   | XIAO nRF54L15 Sense を使うタグの設計(Bluetooth の電波強度の使い方 / 6 軸 IMU による動き出し検知 / 置き忘れと盗難の判定 / GATT 仕様 / 未検証事項)                                                                                                                                                                                                                                                                                                                  |
| [docs/roadmap.html](docs/roadmap.html)                     | ロードマップと現在位置（ブラウザで開く。進捗はファイル冒頭の `PLAN` で管理）                                                                                                                                                                                                                                                                                                                                                                                      |

## 開発環境

### Apple Watch アプリ(`apple-watch/`)

| 項目             | 内容                                         |
| ---------------- | -------------------------------------------- |
| 言語             | Swift 5.0                                    |
| プラットフォーム | watchOS 9.0+                                 |
| フレームワーク   | SwiftUI, CoreBluetooth, CoreMotion, WatchKit |
| IDE              | Xcode 14+                                    |

### タグ(`tag/`)

| 項目     | 内容                                                        |
| -------- | ----------------------------------------------------------- |
| ハード   | Seeed Studio XIAO nRF54L15 Sense(XIAO nRF52840 にも対応)    |
| 言語     | C(Zephyr RTOS)                                              |
| SDK      | nRF Connect SDK v3.4.2                                      |
| ボード名 | `xiao_nrf54l15/nrf54l15/cpuapp` / `xiao_ble/nrf52840/sense` |
| IDE      | VS Code + nRF Connect for VS Code Extension Pack            |

手順は [tag/README.md](tag/README.md) を参照してください。

## セットアップ

1. `apple-watch/TuretetteWatch/TuretetteWatch.xcodeproj` を Xcode で開く
2. Team / Bundle ID を設定（Signing & Capabilities）
3. Apple Watch 実機またはシミュレータで実行
4. 「デバイスをスキャン」からBLEデバイスを選択・接続

## 注意事項

- BLEスキャンは実機でのみ動作（シミュレータは制限あり）
- CoreMotionはシミュレータでも一部動作可
- BLE距離推定はあくまで目安（環境・デバイスにより誤差あり）

## ライセンス

[LICENSE](LICENSE) を参照してください。
