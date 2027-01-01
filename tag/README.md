# Turetette タグ — XIAO nRF54L15 Sense / XIAO nRF52840 のファームウェア

忘れ物防止・盗難防止タグのファームウェア。動作は [docs/specification.md](../docs/specification.md)、
設計は [docs/tag-design.md](../docs/tag-design.md)、いまの試験は [docs/trial-1.md](../docs/trial-1.md) を参照。
主に XIAO nRF54L15 Sense 向けで、XIAO nRF52840(無印・Sense)でも動く(§5)。以下は XIAO nRF54L15 Sense の手順。

| 項目     | 内容                                        |
| -------- | ------------------------------------------- |
| ハード   | Seeed Studio XIAO nRF54L15 Sense            |
| SDK      | nRF Connect SDK v3.4.2(Zephyr RTOS)         |
| ボード名 | `xiao_nrf54l15/nrf54l15/cpuapp`             |
| 書き込み | USB-C(基板上の SAMD11 = CMSIS-DAP)、OpenOCD |
| ログ     | USB の仮想シリアル(115200 bps)              |

## 1. 開発環境の構築(macOS)

### 1.1 VS Code の拡張機能

リポジトリ直下を VS Code で開くと、`.vscode/extensions.json` の推奨が出る。手で入れる場合:

```bash
code --install-extension nordic-semiconductor.nrf-connect-extension-pack
```

`ms-vscode.cmake-tools`(CMake Tools)は nRF Connect のビルドと衝突することがあるので、
このワークスペースでは無効にしておく(拡張機能の画面で「無効にする(ワークスペース)」)。

### 1.2 nrfutil と SDK

```bash
brew install --cask nrfutil
```

```bash
nrfutil install sdk-manager
```

```bash
nrfutil sdk-manager install v3.4.2
```

SDK と toolchain は `/opt/nordic/ncs/` に入る。VS Code の nRF Connect 拡張の
「Manage SDKs」「Manage toolchains」からも同じものを入れられる。

### 1.3 書き込み用の OpenOCD

ボード定義の既定の書き込み手段は OpenOCD(基板上の CMSIS-DAP を使う)。toolchain には入っていないので別に入れる。

```bash
brew install open-ocd
```

Homebrew の版(0.12.0)で書き込めることを実機で確かめた(2026-11-28)。
ボード定義の `support/openocd.cfg` が RRAM への書き込みを `load_image` で行うため、nRF54L 対応前の版でも書ける。

## 2. ビルドと書き込み

### 2.1 VS Code から

> **最初に一度ビルドする。** エディタの補完・エラー表示(IntelliSense)は、ビルドで生成される
> `tag/build_xiao_nrf54l15_sense/tag/compile_commands.json` から include パスを読む(`.vscode/settings.json`)。
> ビルド前は `zephyr/kernel.h` などが「開けません」と表示される。

タスクから(いちばん簡単):

1. コマンドパレット →「タスク: ビルド タスクの実行」(⇧⌘B)で `tag (nRF54L15): build` が走る
2. 書き込みは「タスク: タスクの実行」→ `tag (nRF54L15): flash`。やり直しは `tag (nRF54L15): pristine build`
3. ビルド後もエラー表示が残るときは、コマンドパレット →「C/C++: IntelliSense データベースのリセット」

nRF Connect のパネルから:

1. リポジトリ直下を VS Code で開く(`.vscode/settings.json` で `tag/` がアプリとして登録済み)
2. 左の nRF Connect のパネルで、APPLICATIONS の `tag` の「Add build configuration」を押す
3. SDK に v3.4.2、Board target に `xiao_nrf54l15/nrf54l15/cpuapp` を選び、「Generate and Build」
4. XIAO を USB-C でつなぎ、ACTIONS の「Flash」
5. ログは nRF Terminal で、XIAO の仮想シリアル(`/dev/cu.usbmodem*`)を 115200 bps で開く

### 2.2 ターミナルから

リポジトリ直下で、SDK の場所を `ZEPHYR_BASE` に入れてから toolchain 経由で `west` を起動する
(`.vscode/tasks.json` のタスクも同じ形):

```bash
export ZEPHYR_BASE=/opt/nordic/ncs/v3.4.2/zephyr
```

```bash
nrfutil sdk-manager toolchain launch --ncs-version v3.4.2 -- \
  west build -b xiao_nrf54l15/nrf54l15/cpuapp -d tag/build_xiao_nrf54l15_sense tag
```

```bash
nrfutil sdk-manager toolchain launch --ncs-version v3.4.2 -- west flash -d tag/build_xiao_nrf54l15_sense \
  --cmd-pre-load "source {$PWD/tag/support/rram-load.tcl}" --cmd-load=tag-load \
  --verify --cmd-verify=verify_image
```

書き込みにはボード定義の手順ではなく `tag/support/rram-load.tcl` を使う(§4 の「最後の数バイトが書かれない」)。
最後に `verified 148228 bytes` のように出れば、書き込んだ内容がファイルと一致している。

`-- bash -c '...'` のようにシェルで包むと、nrfutil が `Shell command "bash" used` と警告する。
何度も打つなら `nrfutil sdk-manager toolchain launch --ncs-version v3.4.2 --shell` で toolchain 入りのシェルを開き、
そこで `west build` / `west flash` を打ってもよい。

## 3. 動作の確かめ方

### 3.1 ログを見る

ログは USB の仮想シリアル(`/dev/cu.usbmodem<シリアル番号>3`、115200 bps)に出る。

- **VS Code のタスク** — 「タスク: タスクの実行」→ `tag (nRF54L15): log`。USB の ID が `2886:0066` のポートを自動で開く。終了は Ctrl-]
- **nRF Terminal** — コマンドパレット →「nRF Terminal: Start Terminal」→ XIAO のポートと `115200` を選ぶ
- **ターミナル** — `screen /dev/cu.usbmodem<シリアル番号>3 115200`(終了は Ctrl-A → K → y)

ポートは一度に 1 つのプログラムしか開けない。ほかで開いていると `tag (nRF54L15): log` は `Resource busy` で止まる。
起動時のログは開く前に流れてしまうので、開いてからリセットボタンを押すか、書き込み直す。

### 3.2 確かめること

| 確かめること     | 方法                                                                                                                              |
| ---------------- | --------------------------------------------------------------------------------------------------------------------------------- |
| 起動と IMU       | ログに `IMU ready` が出る。`IMU not responding` なら Sense 版でない                                                               |
| 動き出し         | タグを持ち上げると、ログに `moving` が出る(Sense のみ。LED は光らない)                                                            |
| 静止への復帰     | 120 秒置くとログに `still` が出る                                                                                                 |
| ペアリング       | 起動から 60 秒の間、スマートフォンの nRF Connect アプリで `Turetette-XXXX` が見える。独自のサービスを読むとペアリングが始まる     |
| ペアリング後     | 60 秒たつと名前が見えなくなり、登録済みの機器だけが接続できる                                                                     |
| 登録の保存       | リセットの後もログの `bonds` の数が残る                                                                                           |
| Motion の notify | Motion(`C1760002-…`)を購読し、静止(`still`)に戻るのを待ってから持ち上げる                                                         |
| タグを探す       | 登録した機器から Immediate Alert の Alert Level に 1 か 2 を書くと LED が速く点滅、0 で止まる                                     |
| 電池残量         | ログに `battery <mV> mV (<%>), usb <yes/no>, <充電状態>` が出る。Battery Service の Battery Level / Battery Level Status で読める |
| LED の表示       | 起動から 60 秒は 1 秒に 1 回光り、その後は消える(下の表)                                                                          |

LED の点滅の意味(全機種共通。上ほど優先。詳しくは [docs/tag-design.md](../docs/tag-design.md) §7.2):

| 点滅                  | 状態                         |
| --------------------- | ---------------------------- |
| 1 秒に 1 回           | ペアリング中(起動から 60 秒) |
| 速い点滅(100 ms ごと) | 「探す」の操作中             |
| 5 秒に 2 回           | 電池残量が少ない(20 % 以下)  |
| 消灯                  | それ以外                     |

スマートフォンの nRF Connect for Mobile での注意(2026-11-28 に iPhone で確認):

- 独自のサービスには名前が付かず、UUID で表示される。サービスは `C1760001-…`(PRIMARY SERVICE)、
  その下の `C1760002-…`(Read, Notify)が Motion
- 読み出しは下向き矢印、購読は**下線付きの下向き矢印**のアイコン。購読するとログに `motion notify on` が出る
- **通知は状態が変わったときだけ届く。** すでに「移動中」のときに揺らしても届かない。机に置いて 2 分以上待ち、
  値の先頭が `00` に変わってから持ち上げると `01` が届く
- 読み出しと通知の値はログにも出る(`motion read` / `motion notify sent` の後の 9 バイト)

## 4. 困ったとき

- **ビルドが `no settings backend: do a pristine build` で止まる** — 登録の保存先の設定(`tag/boards/` の `.conf`)は、
  それより前に作ったビルド先には反映されない。タスクの `pristine build` を一度実行する
- **登録した機器が手元に無く、タグに登録し直せない** — `CONFIG_TAG_ERASE_BONDS_ON_BOOT=y` を付けて一度書き込み、
  通常のファームウェアに書き直す

- **nRF Connect の端末で「Environment may be misconfigured!」** — `~/.zshrc` / `~/.zprofile` が PATH の先頭に
  別の場所を足すと、toolchain のコマンドより先に使われる(例: `python3` が `/usr/local/bin` の 3.6 になる)。
  `.vscode/settings.json` の `nrf-connect.terminalProfile.shell` で、このワークスペースの nRF Connect 端末だけ
  設定ファイルを読まない `zsh -f` で開くようにしてある。そのため、その端末では普段のプロンプトやエイリアスは使えない

- **書き込みは成功と出るのに、最後の数バイトが書かれない** — ボード定義の書き込み手順(`nrf54l-load`)は
  RRAM の書き込みバッファを確定しないため、最後の 1 行が書かれずに残る(2026-11-28 に照合で確認。
  4 バイトが `0xff` のままだった)。`tag/support/rram-load.tcl` の `tag-load` で、書き込み後に
  `TASKS_COMMITWRITEBUF` を叩いて確定している。タスクとパネルの Flash はこれを使い、`verify_image` で照合する

- **Flash で「openocd doesn't support --dev-id option」** — 拡張の標準の書き込みは
  `west flash -i <シリアル>` を実行するが、OpenOCD は `-i` に対応しない。
  `.vscode/settings.json` の `nrf-connect.taskBindings` で、`tag/build_xiao_nrf54l15_sense` の
  Flash / Flash All Linked Devices / Erase and Flash To Board を `-i` を付けないタスク
  (`tag (nRF54L15): flash` / `tag (nRF54L15): erase and flash`)に置き換えてある。
  ビルド構成は `tag/build_xiao_nrf54l15_sense` の名前で作ること(別の名前だと置き換えが効かない)

- **「tag は xiao_nrf54l15/nrf54l15/cpuapp 用です」で止まる** — ビルド構成のボードが違う。
  「Add build configuration」の Board target の一覧は `nrf54l15dk/nrf54l15/cpuapp`(Nordic の評価ボード)が
  上に来やすく、そのまま選ぶと IMU の無いボード定義でビルドされる。ビルド構成を消し、
  一覧で `xiao` と入力して `xiao_nrf54l15/nrf54l15/cpuapp` を選び直す
- **`.vscode/settings.json` に `cmake.sourceDirectory` が増えた** — CMake Tools の問い合わせに答えると書き込まれる。
  この Mac の絶対パスになるので消す(`cmake.ignoreCMakeListsMissing` で問い合わせは出ないようにしてある)
- **ビルド時の `Experimental symbol BT_IAS` / `Deprecated symbol NRF_PLATFORM_LUMOS` の警告** — 前者は
  Immediate Alert Service が Zephyr で試験的扱いという通知、後者は SDK 内部の設定。どちらも動作に影響しない
- **nRF Connect のパネルが「Install SDK」「Install Toolchain」のまま** — VS Code を開いたまま
  `nrfutil sdk-manager install` で SDK を入れると、拡張が起動時の「未インストール」を覚えたままになる。
  コマンドパレット →「Developer: Reload Window」(または VS Code を終了して開き直す)で読み直させる。
  それでも出るときは「nRF Connect: Manage SDKs」に v3.4.2 が出ているかを見る。
  ビルドと書き込みはタスク(`tag (nRF54L15): build` / `tag (nRF54L15): flash`)からもできる

- **書き込みに失敗する** — 内部の書き込み保護が掛かっていることがある。
  Seeed の [platform-seeedboards](https://github.com/Seeed-Studio/platform-seeedboards) の
  `scripts/factory_reset/` で工場出荷状態に戻せる
- **基板裏に `v1.2` と印字された版** — 電池だけで給電すると SAMD11 が動かない。
  電池駆動のまま調べるときは、外部の SWD デバッガ(J-Link など)と RTT を使う

## 5. XIAO nRF52840 Sense で使う

同じソースを XIAO nRF52840 Sense(Zephyr のボード名 `xiao_ble/nrf52840/sense`)でもビルドできる。
ボードごとの違いは `tag/boards/` の上書き(`.overlay`)に分けてある。

| 項目           | XIAO nRF54L15 Sense             | XIAO nRF52840 Sense                                  |
| -------------- | ------------------------------- | ---------------------------------------------------- |
| ボード名       | `xiao_nrf54l15/nrf54l15/cpuapp` | `xiao_ble/nrf52840/sense`                            |
| ビルド先       | `tag/build_xiao_nrf54l15_sense` | `tag/build_xiao_nrf52840_sense`                      |
| 書き込み       | CMSIS-DAP + OpenOCD             | UF2(基板上の Adafruit nRF52 ブートローダ)            |
| ログ           | SAMD11 経由の仮想シリアル       | nRF52840 自身の USB(CDC ACM)                         |
| LED            | ユーザ LED(P2.00)               | 緑(P0.30)。青と赤は使わない                          |
| 登録の保存先   | ZMS(`storage_partition`)        | NVS(`storage_partition`)。UF2 の書き込みでは消えない |
| USB 給電の検出 | P1.08(SAMD11 の UART 送信線)    | SoC の VBUS 検出                                     |
| 充電状態       | 電圧から推定                    | 充電 IC(BQ25101)のピン P0.17 を直接読む              |

### 5.1 ビルドと書き込み

1. 「タスク: タスクの実行」→ `tag (nRF52840): build`(ボード名 `xiao_ble/nrf52840/sense`、`tag/build_xiao_nrf52840_sense` へ)
2. XIAO nRF52840 のリセットボタンを**素早く 2 回**押す。`XIAO-SENSE` のドライブが現れる
3. `tag/build_xiao_nrf52840_sense/tag/zephyr/zephyr.uf2` を `XIAO-SENSE` へコピーする。再起動してドライブが消えれば完了
   (macOS の「ディスクの不正な取り出し」の警告は UF2 では正常)

ドライブがマウントされていれば `tag (nRF52840): flash (UF2)`(`west flash -r uf2`)でもコピーできる。
nRF Connect パネルで `tag/build_xiao_nrf52840_sense` の Flash を押すと、このタスクが呼ばれる。
2026-11-29 の確認では、プログラムからはドライブをマウントできず(`diskutil mount` が失敗)、Finder でのコピーで書き込んだ。

### 5.2 ログと LED

- ログは「タスク: タスクの実行」→ `tag (nRF52840): log`(USB の ID `2FE3:0004` のポートを開く)
- LED の表示は XIAO nRF54L15 と同じ(§3.2)。充電中かどうかは、基板の充電 LED とログで分かる

### 5.3 注意

- **Arduino のスケッチは上書きされる。** ブートローダは残るので、Arduino IDE から書き込み直せば戻せる
- **IMU の無い XIAO nRF52840(無印)** に書き込むと、`IMU not responding (-5)` が出て動き検知だけが止まる。
  ほかの機能(アドバタイズ・接続・呼び出し・電池)は動く。2026-11-29 に無印の基板で確認
- 電池電圧の分圧回路のスイッチ(P0.14)は常に ON にしてある。Seeed の注意どおり、OFF にすると P0.31 に
  入力の上限に近い電圧がかかるため(約 3 µA 流れ続ける)
