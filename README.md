# XLX RADIO：リフレクターを聞き続ける ESP32 / ESP32-S3 ラジオ

電源を入れると Wi-Fi につながり、D-STAR のリフレクターの 1 つのモジュール（既定は **XRF076 B**、`xrf076.xreflector-jp.org`）にリンクし、
届いた交信をスピーカーで鳴らし続けます。PC も AMBE チップもいりません。
マイクと PTT ボタンをつなぎ、コールサインを設定すれば、PTT を押している間だけ**送信**もできます（コールサインなし＝NOCALL のときは受信専用）。

```
 XRF076 (xrf076.xreflector-jp.org) ──DExtra UDP 30001──→ ESP32-S3 ─ link   : refl.c（リンク、3 秒ごとのキープアライブ、30 秒途切れたら再リンク）
                                                     ├ player : 揺れ吸収バッファー（300 ms）→ AMBE 復号（ambe_codec.c, mbelib-neo 2.6.8）→ I2S
                                                     ├ ui     : SSD1306（任意）、ロータリーエンコーダー（任意）
                                                     ├ tx     : マイク（ADC 24 kHz → 8 kHz）→ AMBE 符号化 → link が送る（PTT を GND に落としている間）
                                                     └ console: USB シリアルで設定（Wi-Fi・コールサイン・接続先・音量・マイク）
                                        I2S ──→ D/A ＋ アンプ（MAX98357A / PCM5102A など）──→ スピーカー
```

* 送信は PTT を押している間だけです。それ以外にリフレクターに送るのは、リンク・キープアライブ・リンク解除のパケット（中身はコールサイン）だけです。
* 復号とリフレクターのパケットは [esp32-ambeserver](https://github.com/okatu3/esp32-ambeserver)（v2）と同じコードです
  （`refl.c`・`dstar.c`・`wifi_net.c`・`cfg_parse.c` を変えずに写し、`main/ambe_codec.c` は符号化と復号を別のタスクから呼べるよう排他を足しただけ。mbelib-neo は `components/mbelib_neo`）。
  このリポジトリだけでビルドできます。
* 設計の資料（配線図入りの PDF）：[docs/XLX080B_radio_design.pdf](docs/XLX080B_radio_design.pdf)

## 部品
| 部品 | メモ |
|---|---|
| ESP32-S3 SuperMini（USB-C 1 つ）、ESP32-S3-DevKitC-1、または通常の ESP32（DevKit / WROOM-32） | PSRAM は使いません。ESP32 と ESP32-S3 はファームウェアが別（ブラウザー書き込みは自動で選ぶ） |
| I2S の D/A ＋ アンプ（MAX98357A など） | BCLK・LRC（WS）・DIN の 3 本でつなぐ基板 |
| または PCM5102A の D/A 基板 | ライン出力（最大 2.1 Vrms）。アンプ付きスピーカーやイヤホンへ |
| マイク基板 MAX9814（おすすめ）か MAX4466（送信するとき） | 出力が電源の半分を中心に振れるアナログのマイクアンプ |
| 押しボタン、またはハンドマイクの PTT スイッチ（送信するとき） | 押すと GND につながればよい |
| スピーカー 4〜8 Ω、2〜3 W | |
| SSD1306 0.96 インチ I2C OLED（任意） | なくても動く |
| ロータリーエンコーダー EC11（押しボタン付き、任意） | 回す：音量、押す：ミュート、長押し：モジュールを選ぶ |

ESP32-S3 には D/A が内蔵されていないので、音は I2S の D/A 基板から出します。

## 配線

![配線図](docs/wiring.png)

（元の図は [docs/wiring.svg](docs/wiring.svg)）

### ピンの一覧（既定のピン。`idf.py menuconfig` →「XLX radio」→「Pins」で変えられる）
| つなぐ先 | ピン | ESP32-S3 | ESP32（通常） |
|---|---|---|---|
| MAX98357A | VIN / GND | 5V / GND | 5V / GND |
| | BCLK | GPIO 5 | GPIO 26 |
| | LRC | GPIO 6 | GPIO 25 |
| | DIN | GPIO 7 | GPIO 27 |
| | SD（任意） | GPIO 13 | GPIO 13 |
| | GAIN | つながない（9 dB） | つながない |
| PCM5102A | VIN / GND | 5V（または 3.3V）/ GND | 同じ |
| | BCK / LCK / DIN | GPIO 5 / 6 / 7 | GPIO 26 / 25 / 27 |
| | XSMT（ミュート解除） | GPIO 13（または 3.3V） | GPIO 13（または 3.3V） |
| | SCK | **GND**（BCK から内部で作る） | **GND** |
| | FMT / FLT / DEMP | GND（I2S・通常フィルター・デエンファシスなし） | 同じ |
| SSD1306 | VCC / GND / SDA / SCL | 3V3 / GND / GPIO 8 / GPIO 9 | 3V3 / GND / GPIO 21 / GPIO 22 |
| EC11 | A / B / 共通 C | GPIO 10 / GPIO 11 / GND | GPIO 32 / GPIO 33 / GND |
| | 押しボタン | GPIO 12 と GND | GPIO 18 と GND |
| マイク基板（MAX9814 など） | VDD / GND / OUT | 3V3 / GND / **GPIO 1** | 3V3 / GND / **GPIO 36（VP）** |
| PTT | ボタンの両端 | **GPIO 2** と GND | **GPIO 4** と GND |

* SD / XSMT：交信のないとき 3 秒でアンプ（D/A）を止め、「サー」という音を消します。つながなくても動きます（PCM5102A はそのとき XSMT を 3.3V に）。
* PCM5102A の紫の基板（GY-PCM5102 など）は、裏のはんだジャンパー H1〜H4 を **L 側**（FLT・DEMP・XSMT・FMT）にしておくと、
  XSMT 以外は配線しなくて済みます。SCK の端子は必ず GND へ（つなぎ忘れると音が出ないか、ひずみます）。
* I2S は 32 ビットで、ESP32-S3 は 48 kHz、通常の ESP32 は 24 kHz（RAM を節約）。MAX98357A でも PCM5102A でも同じファームウェアで鳴ります。
* マイクは ADC1 のピンだけ使えます（ADC2 は Wi-Fi と同時に使えない）。MAX9814 は GAIN を VDD につなぐと 40 dB、GND で 50 dB、
  つながないと 60 dB です（AGC 付きなので、まずは 40 dB で）。レベルは `mic` コマンドで見て合わせます（下の「送信」）。
* ESP32-S3 SuperMini の端子（GPIO 1〜13）だけで足ります。GPIO 0・3・45・46（起動の設定）、19・20（USB）は使っていません。
* 通常の ESP32 では、GPIO 6〜11 はフラッシュ用、0・2・5・12・15 は起動の設定に使うので避けています。
  マイクの ADC が I2S0 を使うため、スピーカーの I2S は I2S1 で出します（設定は要りません）。

### ES8388 版（M5Stack Module Audio：マイクもヘッドホンもコーデックで）
ESP32 内蔵 ADC の雑音を避けるための試験版です。ビルドは `"SDKCONFIG_DEFAULTS=sdkconfig.defaults;sdkconfig.simple;sdkconfig.es8388"`。
I2S は 8 kHz の全二重、ES8388 の設定は OLED と同じ I2C で行います。Module Audio の S1 スイッチは A 側にします。

| 信号 | Module Audio（M5-Bus のピン番号） | 通常の ESP32 |
|---|---|---|
| 3.3V / GND | 12 / 1 | 3V3 / GND |
| SDA / SCL | 17 / 18 | GPIO 21 / 22（OLED と共用） |
| MCLK | 24 | **GPIO 0**（ESP32 で MCLK を出せるのは 0・1・3 だけ） |
| BCLK | 22 | GPIO 26 |
| LRCK | 21 | GPIO 25 |
| I2S_OUT（ESP32 → ヘッドホン） | 23 | GPIO 27 |
| I2S_IN（マイク → ESP32） | 26 | GPIO 34 |
| PTT | — | GPIO 4 と GND |

音はモジュールのヘッドホン端子から。マイクは MIC/LINE 端子（`esmic jack`、既定）か 4 極ヘッドセット（`esmic headset`）。
マイクの前段の増幅は `esgain 0〜8`（3 dB 刻み、既定 8 = +24 dB。保存はされません）、あとは今までどおり `mic` と `micgate`。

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
* 1 つのページで ESP32-S3 と通常の ESP32 の両方を書き込めます（つないだチップに合うファームウェアを ESP Web Tools が選ぶ）。
* 手元で試すとき：両方の版をビルドして `web/firmware/xlx_radio_simple.bin`・`xlx_radio_scan.bin`
  （通常の ESP32 用は `xlx_radio_simple_esp32.bin`・`xlx_radio_scan_esp32.bin`、どれも `esptool.py merge_bin`）を置き、
  `python3 tools/make_pages.py` のあと `web/` を `python3 -m http.server` で開きます（localhost なら https でなくても書き込めます）。

## ビルドと書き込み
ESP-IDF 5.1.6 で、このリポジトリのいちばん上のフォルダーから：
```
idf.py -B build_simple -D SDKCONFIG=build_simple/sdkconfig -D "SDKCONFIG_DEFAULTS=sdkconfig.defaults;sdkconfig.simple" build
idf.py -B build_scan   -D SDKCONFIG=build_scan/sdkconfig   -D "SDKCONFIG_DEFAULTS=sdkconfig.defaults;sdkconfig.scan"   build
idf.py -B build_scan -D SDKCONFIG=build_scan/sdkconfig -p COMx flash monitor      ← 書き込み（SIMPLE なら build_simple）
```
通常の ESP32 のときは `-D IDF_TARGET=esp32` を足し、フォルダーも分けます（`sdkconfig.defaults.esp32` が自動で足され、コンソールは UART0）：
```
idf.py -B build_simple_esp32 -D IDF_TARGET=esp32 -D SDKCONFIG=build_simple_esp32/sdkconfig -D "SDKCONFIG_DEFAULTS=sdkconfig.defaults;sdkconfig.simple" build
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
予備の Wi-Fi をもう 1 つ登録できます（`wifi2 "SSID" パスワード`、消すときは `wifi2 -`、どちらも `reboot` のあとから）。
1 つ目に 5 回続けてつながらない（切れて戻らない）と 2 つ目に切り替え、2 つ目もだめならまた 1 つ目へ、と交互に試します。
2 つ目はいつも DHCP です（`ip` の固定アドレスは 1 つ目だけに使う）。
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

## 送信（マイクと PTT）
1. 自分のコールサインを入れる：`call JG4VMJ`（`NOCALL` のままだと PTT を押しても送信しません）
   リンクのときの自分のモジュール（サフィックス、既定 D）を変えるときは `call JG4VMJ G` のように 2 つ目に 1 文字を付けます。
2. `mic` で 10 秒間マイクのレベルが出ます。普通に話して **-20 dBFS 前後**（大きい声でも -6 より下）になるよう、
   `mic <-12〜30>`（dB）で合わせます。既定は 0 dB。
3. PTT（S3 は GPIO 2、ESP32 は GPIO 4）を GND に落としている間、リンク中のモジュールへ送信します。離すと終わり。
4. 送信と一緒に流す 20 文字のメッセージ：`txmsg "XLX RADIO"`（消すときは `txmsg -`）
5. 電波に出さずに自分の声を確かめる：`mictest raw`（マイクそのまま）か `mictest codec`（AMBE を通した音）にして
   PTT を押すと、自分のスピーカーから聞こえます。`mictest off` で送信に戻ります（電源を切っても off に戻ります）。
   PTT を離すとログに ADC の振れ幅、ピーク、クリップ数が出ます。
6. ノイズゲート：話していないあいだの部屋の雑音は AMBE でキュルキュル音になるので、`micgate`（既定 -45 dBFS）より
   小さい音は無音として送ります。声の頭が切れるときは `micgate -55`、雑音が残るときは `micgate -40`、使わないときは `micgate off`。
7. オーバーサンプリング：ESP32 の ADC を 4 倍の速さで読み、4 つずつ平均して ADC 自体の雑音（ザラザラ）を下げます（既定 `micos 4`）。
   `micos 1`（従来どおり）や `micos 2` と聞き比べられます。変更は `reboot` 後に効きます。ESP32-S3 は最大 2 倍です。
8. 声のなめらかさ：`micvoice 0〜3`（既定 2）。マイクの雑音があると AMBE は声の高い帯域を「雑音」として送り、ザラザラ聞こえます。
   数字を上げるほど母音を「声」として送ります（0 = mbelib-neo そのまま、3 = 最大。上げすぎるとブーという機械的な音に）。すぐ効きます。
9. 音声処理：`micproc 1`（既定）は dstar_pc と同じ前処理（150 Hz 低域カット → 自動ノイズゲート → 雑音抑圧＋自動イコライザー → 音色 → AGC -16 dBFS＋リミッター。`main/audio_pre.c`、`main/noise_reduce.c`）。
   `micproc 0` で従来の 250 Hz 低域カット＋`micgate` に戻ります。すぐ効きます。
   250 Hz 以下（ハム・低い雑音）も送る前に削ります。

* 送らないとき：リンクしていない、だれかの交信を受けている（リフレクターの 1 つのモジュールは同時に 1 局だけ）、
  コールサインがない。画面に「PTT: NO TX」と理由（NO CALLSIGN / NOT LINKED / BUSY）が 3 秒出ます。
* 送信中は画面に「** TX **」、経過秒、マイクのレベル。`menuconfig` の「Transmit time-out」（既定 180 秒）で自動的に止めます。
  もう一度送るには PTT をいったん離します。
* 音声はマイク → ADC（24 kHz）→ 直流カット・低域フィルター → 8 kHz → mbelib-neo の AMBE 符号化（D-STAR 3600x2400）。
  DExtra はヘッダーを 3 回送ってから音声、DCS は毎パケットにヘッダー。ストリーム ID は送信ごとにランダム。
* アマチュア無線の免許とリフレクターの決まりに従って使ってください。

## 画面
```
XRF076 B          ← 接続先（大きい字）
LINKED      DExtra
JA1ABC            ← 受信中の局（大きい字）
ID31  12s         ← サフィックスと経過秒
メッセージ／レベル
VOL 14      JG4VMJ
```
送信中は 3〜6 行目が「** TX **」、自分のコールサインと経過秒、マイクのレベルになります。
交信がないときは「LAST 最後に聞いた局 何分前」か IP アドレスを出します。

## 動きの細かいところ
* リンク：5 秒ごとにリンクを要求し、ACK でリンク。3 秒ごとにキープアライブ。30 秒何も来なければリンクし直す。NAK のときは 60 秒後にもう一度。
* 受信：DExtra はヘッダーで交信の始まりを知る。途中から聞いたとき（ヘッダーがない）は相手を「?」として鳴らす。
  フレームの番号（0〜20）が飛んだら、その数（10 まで）だけ無音のフレームで埋める。1 秒届かなければ交信の終わり。
* 再生：300 ms（`menuconfig` で 60〜1000 ms）たまってから鳴らし始める。途中で空になったら、またためてから続ける。
  送り手と ESP32 の時計のずれでたまりすぎたら、1 フレーム飛ばす。I2S は 48 kHz・32 ビット（8 kHz の復号を 3.5 kHz の低域フィルターで 6 倍に補間）。
* 音量：0〜20（14 が 0 dB、1 段 2 dB）。つまみで変えた音量は、回し終わって 3 秒後に保存。

## ライセンス
GPL-2.0-or-later（[LICENSE](LICENSE)、[LICENSE-NOTICE.txt](LICENSE-NOTICE.txt)）。AMBE 方式には DVSI 社の特許がある国・地域があります。
使う・売る・配る前に、自分の国の法律を確かめてください。
