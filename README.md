# Walkman Transfer

Sony Walkman に音楽・歌詞・動画などを簡単に転送・管理できる Linux 向けデスクトップアプリです（C++17 + Qt6 Widgets 製）。
Harkのhandoff AIにtar.gzを書かせて[localtk.pages.dev/appimage-builder](https://localtk.pages.dev/appimage-builder)でビルドしました。

## 主な機能

* **自動デバイス判定**: 接続されたストレージが Walkman かどうかを自動判別し、誤操作（別ドライブへの書き込み・削除）を防ぎます。
* **スマート転送**: 音声ファイルのタグ（アーティスト・アルバム名）を読み取り、`MUSIC/アーティスト/アルバム/` の形に自動整理して転送します（同サイズファイルのスキップ、歌詞 `.lrc` の同時転送にも対応）。
* **ファイルマネージャ**: Walkman 内のフォルダ閲覧、検索、リネーム、移動、削除などが PC 上のファイラーと同じ感覚（ショートカットキー対応）で行えます。
* **動画 → 音声変換**: 動画から音声だけを抽出し、MP3 / AAC / WAV に変換してそのまま転送リストへ追加できます（※システムに `ffmpeg` が必要です）。
* **ライト / ダークモード切替**: 画面右上のボタンからワンクリックでテーマを切り替えられます。

## インストール・起動方法

### 1. AppImage で使う（おすすめ・環境構築不要）

リリースページから AppImage をダウンロードし、実行権限を付与して起動します。  
*(※OS側に Qt6 ライブラリが必要です。KDE Plasma 6 環境なら追加インストールなしで動きます)*

### 2. ソースからビルドする

ソースコードは `src/main.cpp` の 1 ファイルのみです。

* **必要なもの**: C++17 コンパイラ (`g++` 等)、`Qt6 Widgets` 開発パッケージ (`qt6-base-dev` / `qt6-qtbase-devel`)

```bash
# CMake を使う場合
cmake -S . -B build -DCMAKE_BUILD_TYPE=Release
cmake --build build

# 1行で直接コンパイルする場合
g++ -std=c++17 -O2 -fPIC src/main.cpp -o walkman-transfer \$(pkg-config --cflags --libs Qt6Widgets)
```

*(※ブラウザの AppImage ビルダーにリポジトリの tar.gz を読み込ませるだけでもビルドできます)*

## 使い方

### GUI（通常起動）

```bash
./walkman-transfer
```

> **Note:** MTP接続（NW-S766 など）の場合は、一度 OS のファイルマネージャで Walkman を開いてマウントさせてから起動してください。

### CLI（コマンドライン操作）

```bash
# 接続中のデバイス一覧と判定結果を表示
walkman-transfer --cli --list-devices

# Walkman へフォルダ/ファイルを転送
walkman-transfer --cli -d <Walkmanのパス> -s <転送したいフォルダやファイル>

# 動画から音声を抽出（MP3 256kbps）
walkman-transfer --extract-audio <動画ファイル>
```

その他のオプションは `walkman-transfer --help` で確認できます。

## 動作環境・依存パッケージ

* **必須**: Qt 6.2 以降 (`libqt6widgets6` / `qt6-qtbase-gui`)
* **MTP接続時**: `gvfs-backends` (`gvfs-mtp`), `gvfs-fuse`
* **動画変換機能を使う場合**: `ffmpeg`
