# Walkman Transfer 1.0.0

C++17 + Qt6 Widgets。ソースは `src/main.cpp` の 1 本だけです(ブラウザの AppImage ビルダーでそのままコンパイルできる形)。
見た目・機能・設定ファイル・CLI は 0.7.0 (Python + GTK4) と同じです。

## 機能
- **デバイス判定**: 接続中のストレージが Walkman かを自動で確認します。
  1. ルートに `DevIcon.fil` / `capability_00.xml` があれば **[Walkman]**(確認済み)
  2. 無い場合は名前(walkman / sony / nw-)から **[Walkman?]**(推定)
  3. どちらでもなければ **[その他]**(未確認)。自動選択されず、書き込み・削除の前に確認が出ます
  (「フォルダ指定…」で手動指定したものは確認なし。CLIは `--force` が必要)
- **転送**: PCのフォルダ/ファイルをWalkmanへ。音声・歌詞(.lrc)、Android機は動画/画像も。同サイズは省略、進捗は速度・残り時間つき。
- **ライブラリ(ファイルマネージャ)**: Walkman内のMUSIC等をフォルダ単位で表示。
  - パンくず / 戻る・進む・上へ / 列ソート(名前・サイズ・種類・更新日時) / 検索(入力で絞り込み、Enterで配下を再帰検索)
  - 右クリックメニュー、新規フォルダ、名前の変更(F2)、切り取り/コピー/貼り付け、ドラッグ&ドロップで移動、削除(Delete)、PCに保存、PCから追加、プロパティ
  - システム領域(System Volume Information 等)は表示せず、触りません
- **変換(動画 → 音声)**: 動画ファイルから音声だけを取り出して MP3 / AAC(.m4a) / WAV に変換、または元の音声をそのままコピー。
  変換後にライブラリ(Walkman)や転送リストへ追加できます。システムの `ffmpeg` / `ffprobe` を使います(下の「依存」参照)。
- **ライト/ダーク切替**: 上部バー右端の ☀ / ☾ ボタン(設定は `~/.config/walkman-transfer/config.json` に保存)。
  アイコンは SVG(`icons/sun.svg` / `icons/moon.svg`。ソースにも同じものを内蔵)。Qt の SVG プラグイン
  (`qt6-svg-plugins` / `qt6-qtsvg`)があればそれで表示し、無ければ同じ形を QPainter で描きます。

## キー操作(ライブラリ)
Enter 開く / BackSpace 上へ / Alt+←→ 戻る・進む / F2 名前変更 / Delete 削除 / Ctrl+C,X,V コピー・切取・貼付 / Ctrl+A 全選択 / Ctrl+Shift+N 新規フォルダ / F5 更新 / Esc 検索解除

## 使い方
- GUI: `walkman-transfer` (AppImage なら AppImage をそのまま実行)
- CLI:
  - `--cli --list-devices`  (判定結果と理由も表示)
  - 転送: `--cli -d <ストレージのルート> -s <フォルダ/ファイル...> [--profile NW-S766] [--layout tags|keep|flat] [--artist-tag artist|albumartist|composer] [--dry-run]`
  - 一覧: `--cli -d <ルート> --ls [--match 文字列]`
  - 保存: `--cli -d <ルート> --pull <PCの保存先> [--match 文字列]`
  - 削除: `--cli -d <ルート> --rm --match 文字列 --yes`  (`--yes` なしは対象表示のみ)
  - Walkmanと確認できないデバイスへの書き込み/削除は `--force` が必要
  - 音声の取り出し: `--extract-audio <動画...> [--format mp3|aac|wav|copy] [--bitrate 128|192|256|320] [--out <保存先フォルダ>]`
    (既定は MP3 256 kbps・動画と同じフォルダ。同名のファイルがあれば ` (1)` などを付け、上書きしません。デバイスの指定は不要)
  - `--help` / `--version`
- 調査用: `WALKMAN_DEBUG=1` で起動の各段階の時間を表示(「Qt 読み込み完了」「画面の組み立て完了」「最初の描画完了」「デバイス検出 開始/完了」)
- 窓の枠: GNOME 風の上部バー(─ □ ✕ のボタンつき)を自分で描きます。空いた所のドラッグで移動、ダブルクリックで最大化、
  縁のドラッグで大きさを変えられます。KDE の普段の枠を使いたいときは `WALKMAN_SYSTEM_TITLEBAR=1` で起動してください

## NW-S766 でのデバッグ手順
1. WalkmanをUSB接続。MTPの場合はファイルマネージャで一度開き gvfs にマウントさせる
   (`gvfs-backends` / `gvfs-mtp` と `gvfs-fuse` が必要。`ls /run/user/$UID/gvfs/` に `mtp:host=...` が出ればOK)。
2. `--list-devices` で検出と判定結果を確認。**MTPのストレージ直下に DevIcon.fil / capability_00.xml が見えるか**を教えてください
   (見えない場合は「推定」扱いになります)。
3. `--ls` でライブラリが読めるか → `--dry-run` で転送確認 → 実転送。
4. 機種ごとのフォルダ名の違いは `~/.config/walkman-transfer/config.json` で上書き可:
   `{"profiles": {"nw-s766": {"music_dir": "MUSIC", "kinds": ["audio","lyric"]}}}`
5. 確認してほしい点: MTP経由の 削除 / 名前変更 / 移動(gvfsが対応していない場合は、移動はコピー+削除で代替します)、日本語ファイル名、大きいWAV/FLAC。

## 依存
- 実行時: **Qt 6.2 以降の Core / Gui / Widgets** だけ(KDE Plasma 6 なら入っています)
  - Fedora: `qt6-qtbase-gui` / Debian・Ubuntu: `libqt6widgets6`
  - あれば: `qt6-qtsvg` (Fedora) / `qt6-svg-plugins` (Debian・Ubuntu) … ☀/☾ アイコンを SVG で表示(無くても同じ形で表示)
- MTP接続: gvfs-backends(gvfs-mtp), gvfs-fuse
- 「変換」ページ / `--extract-audio`: システムの **ffmpeg と ffprobe**(PATH から探します。同梱・ダウンロードはしません)
  - Fedora: `sudo dnf install ffmpeg-free`(または RPM Fusion の `ffmpeg`)
  - Debian / Ubuntu: `sudo apt install ffmpeg`
  - Arch: `sudo pacman -S ffmpeg`
  - パッケージでは「推奨」依存です(deb: `Recommends: ffmpeg` / rpm: `Recommends: ffmpeg-free`)。無くても他の機能は使えます
- 日本語表示: Noto Sans CJK JP / IPAゴシック 等のフォント(自動選択)
- Python・PyGObject・GTK4・tkinter は**不要**になりました

## ビルド
- **ブラウザの AppImage ビルダー**(おすすめ。手元にコンパイラ不要): 下の「1.0.0 の変更」を参照
- CMake: `cmake -S . -B build -DCMAKE_BUILD_TYPE=Release && cmake --build build` → `build/walkman-transfer`
  (必要: cmake / g++ か clang++ / `qt6-base-dev` (Debian・Ubuntu) または `qt6-qtbase-devel` (Fedora))
- 1 行で: `g++ -std=c++17 -O2 -fPIC src/main.cpp -o walkman-transfer $(pkg-config --cflags --libs Qt6Widgets)`

## パッケージ
- deb: `packaging/build-deb.sh`  → `dist/walkman-transfer_<版>_<arch>.deb`
  (`Depends: libqt6widgets6` ほか / `Recommends: ffmpeg, qt6-svg-plugins` ほか)
- rpm: `packaging/build-rpm.sh` (rpmbuild必要。`BuildRequires: qt6-qtbase-devel` / `Requires: qt6-qtbase-gui` / `Recommends: ffmpeg-free, qt6-qtsvg`)
- AppImage (手元でビルド): `packaging/build-appimage.sh` (appimagetool必要。Qt6 は同梱せず OS のものを使う軽量版)

## 1.0.0 の変更 (C++ / Qt6 で書き直し)
- **Python + GTK4 (PyGObject) / tkinter から、C++17 + Qt6 Widgets に書き直しました。** 機能・見た目・操作・CLI は 0.7.0 と同じです。
  - 3 つのページ(転送 / ライブラリ / 変換)、サイドバー、デバイスの一覧と「再検出」「フォルダ指定…」、
    gvfs の MTP (`/run/user/<UID>/gvfs/mtp:host=…`) と USB マスストレージの検出、確認済み / 推定 / 未確認の判定と書き込み前の確認、空き容量のバー
  - 転送(タグからの自動整理・同サイズの省略・速度と残り時間)、ライブラリの全操作(キー操作・右クリック・ドラッグ&ドロップ)、
    変換(ffmpeg / ffprobe を QProcess で実行。`-progress` で進み具合、「中止」で書きかけのファイルを削除、` (1)` の付け方、
    ライブラリ・転送リストへの追加、ファイルマネージャからのドロップ、ffmpeg が無いときのお知らせ)
  - 下部の状態表示・進捗バー・「中止」、ライト/ダーク(配色表は 0.7.0 と同じ)
- **設定ファイルはそのまま使えます**: 場所(`~/.config/walkman-transfer/config.json`、`XDG_CONFIG_HOME` も同じ)もキーも同じで、
  書き換えるのは変えた項目だけ。キーの並びも保ち、0.7.0 と同じ形(インデント 2・日本語はそのまま)で保存します。0.7.0 の `ui_font` などのキーも残します
- **CLI も同じ**です(引数・省略形・エラー表示・`--help`・終了コード)。0.7.0 と出力を突き合わせて確認しました
- 見た目: Qt の **Fusion スタイル + QSS** で GTK 版を再現しています(GNOME 風の平らな上部バー、色帯つきの枠付きグループ、行の区切り線、
  オレンジのアクセント、ライト/ダークの配色)。**KDE の Breeze などのテーマ設定に左右されず**、どの環境でも同じ見た目になります
- 起動が速く、メモリも少なくなりました(手元の計測で、最初の描画まで 0.7.0 の約半分、メモリ (RSS) も約半分)
- `WALKMAN_TK` / `WALKMAN_NO_IME`(0.7.0 の tkinter 用の切替)は不要になったため、指定しても何もしません。
  日本語入力は Qt の入力メソッド(fcitx5 など)をそのまま使います
- タグの文字コードの判定(UTF-8 → CP932 → Latin-1)は Python と同じ対応表で行います。`mutagen` による補完はなくなりました
- 実行時に何かをダウンロードすることはありません(ffmpeg もシステムのものを使います)

### ブラウザの AppImage ビルダーでのビルド
1. `walkman-transfer-1.0.0.tar.gz` を AppImage ビルダーに読み込みます(設定は変えなくてよいです)。
   「C/C++ のソースをブラウザ内でコンパイルする」がオンになっていることだけ確認してください(既定でオン)
2. ビルダーは次のように扱います:
   - `CMakeLists.txt` があり実行ファイルが入っていないので「C/C++ のソースプロジェクト」と判定
   - `add_executable(walkman-transfer src/main.cpp)` からソースは `src/main.cpp` の 1 本、`find_package(Qt6 … Widgets)` から Qt6 の Widgets / Gui / Core、
     `CMAKE_CXX_STANDARD 17`、`-Os` を読み取ります(moc・.ui・.qrc は使っていません。シグナルの接続はすべてラムダ式です)
   - `packaging/AppRun`・`packaging/walkman-transfer.desktop`・`packaging/walkman-transfer.svg` を AppImage のルートに使います
   - `AppRun` が起動する `usr/bin/walkman-transfer` が無いので、ブラウザ内(WASM 版 Clang 8 + LLD、Ubuntu 22.04 の Qt 6.2 ヘッダ)で
     コンパイルして `usr/bin/walkman-transfer` に置きます。ソース・CMakeLists.txt・packaging/ のスクリプトは AppImage に入りません
3. 「ビルド」を押すと AppImage ができます。コンパイルは 1 本で 1 分ほどです(初回のみコンパイラとヘッダ 約70MB を取得して保存)
4. 実行時は OS の Qt6 を使います(KDE Plasma 6 なら追加のインストールは不要)。ffmpeg は「変換」ページを使うときだけ必要です

## 保存先のフォルダ構成 (0.4)

既定では、音声ファイルのタグを読み取って次の形に整理して転送します。

    MUSIC/<アーティスト>/<アルバム名>/<元のファイル名.元の拡張子>
    (タグが無い場合) MUSIC/Unknown Artist/Unknown Album/<ファイル名>

- フォルダ名の基準は「アーティスト(既定)」「アルバムアーティスト」「作曲者」から選べます(`--artist-tag`)。指定したタグが空なら他のタグ → それも無ければ Unknown Artist。
- タグ読み取りは自前の実装(ID3v1/v2, FLAC, Ogg/Opus, MP4/M4A, WAV(INFO・id3), AIFF, DSF, APE, WMA)。0.7.0 までは `mutagen` があれば不足分を補っていました(1.0.0 では使いません)。
- `.lrc` は同名の曲と同じフォルダへ。同じ保存先になる別ファイルは `名前 (2).wav` になります。
- `--layout keep` で元のフォルダ構造のまま、`--layout flat` で MUSIC 直下に転送。

## 0.4.1 の変更 (見た目)
- GNOME 風の上部バー(少し灰色・フラット)。ページ名を中央、ライト/ダーク切替(SVG)を右端に表示
- 設定を枠つきのグループ(左の色帯・項目ごとの区切り線)に整理し、チェックボックスをオン/オフスイッチに変更
- ボタン・入力欄・コンボボックスに枠線を付けて見やすく。無効なボタンも形が分かる色に
- ライブラリと転送リストに行ごとの区切り線。カード・サイドバーにも枠線
- 見出しの太字・大きさが効いていなかった不具合(フォント指定の上書き)と、ログ欄がリストに重なる不具合を修正
- ブラウザの AppImage ビルダーでそのまま使えるよう、ルートに `AppRun` を追加

## 0.4.2 の変更
- 起動時: 画面を組み立て終え、最初のデバイス検出も反映してから一度に表示 (途中の描画を見せない)
- ライト/ダーク切替: 新しい背景色の幕で覆ってから全部を一度に変え、描き終えてから一斉に表示
- 切替時にリストを作り直さず、アイコンをその場で描き直すように (速く・ちらつかない)。両テーマの SVG アイコンは起動時に用意

## 0.5.0 の変更 (起動の高速化・軽量化)
- 画面はすぐ表示 (0.4.2 の「透明のまま待ってから表示」をやめた)。デバイス検出は表示後に行う
- 起動時のデバイス検出が2回走っていたのを1回に
- デバイスの監視: 3秒ごとの確認は gvfs の一覧と /proc/mounts を見るだけにし、MTP 機器そのものへの問い合わせは抜き差しを検知したとき・「再検出」・30秒ごとだけに (gvfs-mtp で PC 全体が重くなるのを防ぐ)
- 検出処理のスレッドは優先度を下げて動かす (入力などを妨げない)
- フォント一覧の取得は初回だけ (選んだフォントを config.json の `ui_font` に保存)
- AppRun: Python の2重起動 (tkinter の事前確認) をやめ、本体をモジュールとして読み込んでコンパイル結果を `~/.cache/walkman-transfer/pycache` に保存 → 2回目以降の起動が速い
- 調査用: `WALKMAN_DEBUG=1` で起動の各段階の時間を表示。`WALKMAN_NO_IME=1` で日本語入力(XIM)を使わずに起動

## 0.6.0 の変更 (GTK4 化)
- 画面を tkinter から **GTK4 (PyGObject)** に移しました。理由: tkinter は日本語入力に XIM を使うため、
  fcitx5 と組み合わせると **起動(最初の描画)が約 45 秒遅れ、PC 全体の入力も重くなる** 問題がありました
  (`XMODIFIERS=@im=none` では 0.9 秒で表示)。GTK4 は Wayland では text-input プロトコル / fcitx5 の GTK モジュールで
  入力するので、日本語入力はそのまま使え、起動も入力も速くなります(手元の計測で最初の描画まで約 0.3 秒)。
- **見た目と機能は 0.5.0 と同じ**です(上部バー・サイドバー・転送/ライブラリの各ページ・ダイアログ・キー操作・ライト/ダーク)。
  色は従来と同じ配色表から CSS を作っており、ライト/ダークの切替は一瞬で、ちらつきません。
- libadwaita があれば使います(無くても GTK4 だけで同じ見た目)。ファイル選択は GTK のダイアログ(ポータル経由)です。
- **GTK4 が無い環境では、従来の tkinter 版で起動**します。`WALKMAN_TK=1` で tkinter 版を強制できます。CLI は変更なし。
- AppRun はシステムの `/usr/bin/python3` を優先して使います(ディストリの PyGObject を使うため)。`GDK_BACKEND` は指定しません。
- パッケージの依存: rpm は `python3-gobject` + `gtk4`(任意: `libadwaita`, `python3-tkinter`)、
  deb は `python3-gi` + `gir1.2-gtk-4.0`(任意: `gir1.2-adw-1`, `python3-tk`)。実行時に何かをダウンロードすることはありません。
- `WALKMAN_DEBUG=1` で起動の各段階の時間を表示(GTK 版: 「GTK 読み込み完了」「画面の組み立て完了」「最初の描画完了」)。

## 0.7.0 の変更 (「変換」ページ)
- サイドバーに 3 つ目のページ **「変換」** を追加しました(順番は 転送 / ライブラリ / 変換)。動画ファイルから音声トラックを取り出します。
  - 追加: 「＋ ファイル追加」(複数選択可。動画ファイルの絞り込みと「すべてのファイル」) またはファイルマネージャからのドラッグ&ドロップ。
    対応する主な拡張子: mp4 / mkv / webm / mov / avi / m4v / ts / flv / wmv(それ以外のファイルも追加できます)
  - 一覧にはファイル名・長さ(ffprobe で取得)・状態(待機 / 変換中 xx% / 完了 / 失敗 / スキップ)と「✕」(一覧から外す)、「すべてクリア」
  - 音声トラックの無い動画は「スキップ」、読めないファイルや ffmpeg のエラーは「失敗」。失敗の理由(ffmpeg の出力の最後の数行)は
    状態にマウスを乗せると表示され、転送ページのログにも残ります
- 出力形式:
  - **MP3**(既定。libmp3lame、128 / 192 / 256 / 320 kbps、既定 256 kbps)
  - **AAC (.m4a)**(128 / 192 / 256 / 320 kbps、既定 256 kbps)
  - **WAV**(16 bit / 44.1 kHz の無圧縮)
  - **元の音声をそのままコピー**(再エンコードなし・劣化なし。保存形式はコーデックで決まります:
    AAC→.m4a / MP3→.mp3 / Opus→.opus / Vorbis→.ogg / FLAC→.flac / その他→.mka)。**Walkman で再生できない場合があります**
  - WAV とコピーではビットレートの項目を隠します
  - 映像は捨て(`-vn`)、タイトルなどの情報は引き継ぎます(`-map_metadata 0`)。音声トラックが複数ある場合は最初のトラックを使います(`-map 0:a:0`)
- 保存先: 「動画と同じフォルダ」(既定) か「指定したフォルダ」。選んだ設定は `config.json` に保存します
  (`convert_format` / `convert_bitrate` / `convert_out_mode` / `convert_out_dir` / `convert_add_library` / `convert_add_queue`)。
  同じ名前のファイルがあれば `名前 (1).mp3`、`名前 (2).mp3` … とし、**上書きはしません**
- **「変換後ライブラリに追加」**(既定オン): 変換したファイルを、ライブラリページの「PCから追加」と同じ方法で Walkman にコピーします。
  コピー先はライブラリで開いているフォルダ(まだ開いていなければ MUSIC)。Walkman と確認できないデバイスでは従来どおり確認が出ます。
  デバイスが無いときは変換だけ行います
- **「変換後 転送リストに追加」**(既定オフ): 変換したファイルを「転送」ページの転送する項目に追加します
- 変換は 1 件ずつ裏で行い、進み具合(`-progress`)を一覧の行と下部の状態表示・進捗バーに表示します。
  **「中止」** で ffmpeg を止め、書きかけのファイルは削除します
- ffmpeg / ffprobe が見つからない場合は、ページ上部にインストール方法を枠つきで表示し、「変換開始」を押せないようにします
  (インストール後にアプリを起動し直してください)
- CLI: `--extract-audio FILE... [--format mp3|aac|wav|copy] [--bitrate N] [--out DIR]` を追加(`--help` にも記載)。
  ffmpeg が無い場合はインストール方法を表示して終了コード 3 で終わります
- tkinter 版(GTK4 が無い環境 / `WALKMAN_TK=1`)にも同じ「変換」ページを追加しました(簡易版: ドラッグ&ドロップには対応していません。
  一覧から外すのは「選択を削除」または Delete キー。ffmpeg が無いときは設定欄を隠してお知らせだけを表示します)
- パッケージ: deb は `Recommends: ffmpeg`、rpm は `Recommends: ffmpeg-free` を追加。ライブラリの同梱・コンパイル・実行時のダウンロードはありません
- 転送・ライブラリの動作は変更していません
