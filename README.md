# XLX RADIO：リフレクターを聞き続ける ESP32-S3 ラジオ

電源を入れると Wi-Fi につながり、D-STAR のリフレクターの 1 つのモジュール（既定は **XRF076 B**、`xrf076.xreflector-jp.org`）に**受信専用**でリンクし、
届いた交信をスピーカーで鳴らし続けます。PC も AMBE チップもいりません。

```
 XRF076 (xrf076.xreflector-jp.org) ──DExtra UDP 30001──→ ESP32-S3 ─ link   : refl.c（リンク、3 秒ごとのキープアライブ、30 秒途切れたら再リンク）
                                                     ├ player : 揺れ吸収バッファー（300 ms）→ AMBE 復号（ambe_codec.c, mbelib-neo 2.6.14）→ I2S
                                                     ├ ui     : SSD1306（任意）、ロータリーエンコーダー（任意）
                                                     └ console: USB シリアルで設定（Wi-Fi・コールサイン・接続先・音量）
                                        I2S ──→ D/A ＋ アンプ（MAX98357A など）──→ スピーカー
```

* 送信はしません。リフレクターに送るのはリンク・キープアライブ・リンク解除のパケット（中身はコールサイン）だけです。
* 復号とリフレクターのパケットは [esp32-ambeserver](https://github.com/okatu3/esp32-ambeserver)（v2）と同じコードです
  （`main/ambe_codec.c`・`refl.c`・`dstar.c`・`wifi_net.c`・`cfg_parse.c` を変えずに写し、mbelib-neo は `components/mbelib_neo`）。
  このリポジトリだけでビルドできます。
* 設計の資料（配線図入りの PDF）：[docs/XLX080B_radio_design.pdf](docs/XLX080B_radio_design.pdf)

## 部品
| 部品 | メモ |
|---|---|
| ESP32-S3 SuperMini（USB-C 1 つ）または ESP32-S3-DevKitC-1 | PSRAM は使いません（どの型でも同じファームウェア） |
| I2S の D/A ＋ アンプ（MAX98357A など） | BCLK・LRC（WS）・DIN の 3 本でつなぐ基板。ライン出力にするなら PCM5102A |
| スピーカー 4〜8 Ω、2〜3 W | |
| SSD1306 0.96 インチ I2C OLED（任意） | なくても動く |
| ロータリーエンコーダー EC11（押しボタン付き、任意） | 回す：音量、押す：ミュート、長押し：モジュールを選ぶ |

ESP32-S3 には D/A が内蔵されていないので、音は I2S の D/A 基板から出します。

## 配線

![配線図](docs/wiring.png)

（元の図は [docs/wiring.svg](docs/wiring.svg)）

### ピンの一覧（既定のピン。`idf.py menuconfig` →「XLX radio」→「Pins」で変えられる）
| つなぐ先 | ピン | ESP32-S3 |
|---|---|---|
| MAX98357A | VIN / GND | 5V / GND |
| | BCLK | GPIO 5 |
| | LRC | GPIO 6 |
| | DIN | GPIO 7 |
| | SD（任意） | GPIO 13：交信のないとき 3 秒でアンプを止め、「サー」という音を消す。つながなくても動く |
| | GAIN | つながない（9 dB） |
| PCM5102A のとき | BCK / LCK / DIN / XSMT | GPIO 5 / 6 / 7 / 13、SCK は GND、VIN 5V |
| SSD1306 | VCC / GND / SDA / SCL | 3V3 / GND / GPIO 8 / GPIO 9 |
| EC11 | A / B / 共通 C | GPIO 10 / GPIO 11 / GND（回す向きが逆なら A と B を入れ替える） |
| | 押しボタン | GPIO 12 と GND |

ESP32-S3 SuperMini の端子（GPIO 1〜13）だけで足ります。GPIO 0・3・45・46（起動の設定）、19・20（USB）は使っていません。

## 2 つの版：SIMPLE と SCAN
同じソースから 2 つのファームウェアを作ります。違いはスキャン機能があるかどうかだけです。

| 版 | 中身 |
|---|---|
| **SIMPLE** | 1 つのモジュールを聞き続ける（既定） |
| **SCAN** | SIMPLE ＋ スキャン（登録したチャンネルを順に回り、交信が来たら止まる） |

起動したときのシリアルの表示（`=== XLX radio SIMPLE ...` / `=== XLX radio SCAN ...`）で、どちらの版かわかります。

## かんたん書き込み（ブラウザー）
パソコンの Chrome か Edge でページを開き、USB でつないでボタンを押すだけで書き込めます。アプリは要りません。
Wi-Fi・コールサイン・接続先の設定も、同じページから送れます（SCAN 版のページでは、スキャンするモジュールも）。

| 版 | ページ |
|---|---|
| SIMPLE | `https://okatu3.github.io/XLX_RADIO/simple/` |
| SCAN | `https://okatu3.github.io/XLX_RADIO/scan/` |

* 2 つのページはおたがいにリンクしていません。買った版のアドレスだけをお知らせすれば、違う版を書き込むことはありません。
  設定を送るときに、ラジオに入っている版がページと違えば、注意を出して止まります。
* ページとファームウェアは GitHub Actions（`.github/workflows/web.yml`）が main への push のたびに作り、GitHub Pages に出します。
  最初に 1 回だけ、Settings → Pages → Source を「GitHub Actions」にしてください。
* ページのもとは `web/page.tmpl.html`、作るのは `tools/make_pages.py`。書き込みの部品は ESP Web Tools 10.1.0（`web/esp-web-tools/`、Apache-2.0）。
* 手元で試すとき：両方の版をビルドして `web/firmware/xlx_radio_simple.bin`・`xlx_radio_scan.bin`（`esptool.py merge_bin`）を置き、
  `python3 tools/make_pages.py` のあと `web/` を `python3 -m http.server` で開きます（localhost なら https でなくても書き込めます）。

## ビルドと書き込み
ESP-IDF 5.1.6 で、このリポジトリのいちばん上のフォルダーから：
```
idf.py -B build_simple -D SDKCONFIG=build_simple/sdkconfig -D "SDKCONFIG_DEFAULTS=sdkconfig.defaults;sdkconfig.simple" build
idf.py -B build_scan   -D SDKCONFIG=build_scan/sdkconfig   -D "SDKCONFIG_DEFAULTS=sdkconfig.defaults;sdkconfig.scan"   build
idf.py -B build_scan -D SDKCONFIG=build_scan/sdkconfig -p COMx flash monitor      ← 書き込み（SIMPLE なら build_simple）
```
版ごとに別のフォルダー（`build_simple` / `build_scan`）にでき、どちらも同時に置いておけます。
`menuconfig` の「XLX radio」→「Edition」でも選べます。

## 最初の設定（USB シリアル、115200 bps でなくてもよい）
書き込んだ USB-C のポートを TeraTerm などで開き、`xlx>` に続けて入れます。入れたものはすぐにフラッシュに保存されます。
```
wifi "自宅のSSID" パスワード
reboot
call JG4VMJ                ← 自分のコールサイン（持っていなければ入れなくてよい）
```
これで XRF076 B にリンクして鳴り始めます。

### コールサインがなくても聞ける（NOCALL）
コールサインは最初から **`NOCALL`**（コールサインなし・聞くだけ）になっています。Wi-Fi を設定するだけで聞けるので、
お子さんなど無線の免許がない人も使えます。リフレクターには「`NOCALL R`」（R は受信だけの印）と名乗ってつなぎ、画面の右下は「RX ONLY」になります。
自分のコールサインを入れたあとで戻すときは `call NOCALL`。書き込みのページでは「コールサインを持っていない（聞くだけ）」にチェックを入れます。

標準の xlxd（XLX のリフレクターのソフト）は `NOCALL` を受け付けます。ただし、リフレクターの管理者が「登録したコールサインだけ」などと
決めているところでは断られます。そのときは `status` の Link が `REFUSED` になるので、自分のコールサインを入れるか、ほかのリフレクターにしてください。
接続先を変えるときは：
```
refl XRF076 B xrf076.xreflector-jp.org dextra   ← リフレクター名、モジュール、アドレス、方式（dextra か dcs）
module C                              ← モジュールだけ変える
proto dcs                             ← DCS（UDP 30051）に変える
host xlx080.example.org               ← アドレスだけ変える（IP でも DNS 名でもよい）
```
アドレスは **IP アドレスでも DNS 名でもかまいません**（例 `refl XLX123 C xlx123.example.org dcs`）。DNS 名は、リンクするたびに
引き直します。30 秒たっても ACK が来ないときや、リンクが切れたときにも引き直すので、リフレクターのアドレスが変わっても
自動でつながり直します。リフレクター名を変えるときは、アドレスも一緒に入れてください（前のアドレスのままにならないように）。
`status` で、いまの DNS 名と引いた結果の IP アドレスを確かめられます。
そのほか：`show`（設定）、`status`（Wi-Fi・リンク・受信中の局・落ちたフレームの数）、`vol 0..20`、`mute`、`beep`（1 kHz を 1 秒、配線の確認）、
`wifiscan`（Wi-Fi の一覧）、`ip dhcp`／`ip 192.168.1.60 255.255.255.0 192.168.1.1`、`relink`、`factory`（設定を消す）。

## スキャン（SCAN 版だけ）
登録したチャンネル（リフレクター＋モジュール）を **1 秒ごと**に順に回り、交信が来たらそのチャンネルで止まります。
交信が終わってから 5 秒たっても次の交信がなければ、また回り始めます。
```
scan add XRF076 ABCDE                        ← XRF076 の A〜E をまとめて登録（アドレスは refl の設定から）
scan add XLX123 C xlx123.example.org dcs     ← ほかのリフレクター（アドレスは IP でも DNS 名でもよい）
scan on                                      ← 回り始める（scan off で refl のチャンネルに戻る）
scan                                         ← 一覧といまのチャンネル（> 印）
scan del 3 / scan clear                      ← 3 番を消す／全部消す
scan dwell 1000                              ← 1 チャンネルにいる時間（ミリ秒、300〜10000）
scan hang 5                                  ← 交信のあと止まっている時間（秒）
```
チャンネルは 12 個まで登録でき、フラッシュに保存されます。つまみを長押しして、Z の次の「SCAN」で押すと、スキャンの入／切ができます。
モジュールを選ぶとスキャンは止まります。

**しくみと注意**：1 つのチャンネルにいる間だけ、そのモジュールにリンクします。次のチャンネルに移るときに、リンクを解除してからつなぎ直します。
そのため、交信の始まりの部分を聞き逃すことがあります（その局が話している途中から聞こえ、相手のコールサインは「?」になることがあります）。
応答のないチャンネルは 2 秒で飛ばします。リフレクターに 1 秒ごとにリンクと解除を送るので、回るチャンネルは必要なものだけにしてください。

## 画面
```
XRF076 B          ← 接続先（大きい字）
LINKED      DExtra
JA1ABC            ← 受信中の局（大きい字）
ID31  12s         ← サフィックスと経過秒
メッセージ／レベル
VOL 14      JG4VMJ
```
交信がないときは「LAST 最後に聞いた局 何分前」か IP アドレスを出します。

## 動きの細かいところ
* リンク：5 秒ごとにリンクを要求し、ACK でリンク。3 秒ごとにキープアライブ。30 秒何も来なければリンクし直す。NAK のときは 60 秒後にもう一度。
* 受信：DExtra はヘッダーで交信の始まりを知る。途中から聞いたとき（ヘッダーがない）は相手を「?」として鳴らす。
  フレームの番号（0〜20）が飛んだら、その数（10 まで）だけ無音のフレームで埋める。1 秒届かなければ交信の終わり。
* 再生：300 ms（`menuconfig` で 60〜1000 ms）たまってから鳴らし始める。途中で空になったら、またためてから続ける。
  送り手と ESP32 の時計のずれでたまりすぎたら、1 フレーム飛ばす。I2S は 16 kHz（8 kHz の復号を直線補間）。
* 音量：0〜20（14 が 0 dB、1 段 2 dB）。つまみで変えた音量は、回し終わって 3 秒後に保存。

## ライセンス
GPL-2.0-or-later（[LICENSE](LICENSE)、[LICENSE-NOTICE.txt](LICENSE-NOTICE.txt)）。AMBE 方式には DVSI 社の特許がある国・地域があります。
使う・売る・配る前に、自分の国の法律を確かめてください。
