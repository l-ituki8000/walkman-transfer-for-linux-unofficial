#!/usr/bin/env python3
"""Walkman Transfer - Linux用 軽量Walkman転送・管理ツール (標準ライブラリのみ)

対応する接続方式:
  * MTP  : gvfs経由でマウントされた /run/user/<uid>/gvfs/mtp:host=... を自動検出
  * MSC  : /run/media, /media, /mnt 以下にマウントされたUSBマスストレージ
  * 手動 : 任意のフォルダを転送先に指定

機能:
  * PC -> Walkman 転送 (フォルダ/ファイル、拡張子フィルタ、同サイズ省略)
  * Walkman内のライブラリ自動取得・一覧 (アーティスト/アルバム階層)
  * 選択した曲/フォルダのPCへのダウンロード、Walkmanからの削除
  * 動画ファイルから音声を取り出す (システムの ffmpeg / ffprobe を使用)

使い方:
  GUI : walkman-transfer
  CLI : walkman-transfer --cli --list-devices
        walkman-transfer --cli -d <デバイス> -s <フォルダ/ファイル>... [--flat] [--dry-run]
        walkman-transfer --cli -d <デバイス> --ls [--match 文字列]
        walkman-transfer --cli -d <デバイス> --pull <保存先> [--match 文字列]
        walkman-transfer --cli -d <デバイス> --rm --match 文字列 --yes
        walkman-transfer --extract-audio <動画>... [--format mp3|aac|wav|copy] [--bitrate N] [--out DIR]
"""
import argparse
import json
import os
import queue
import re
import shutil
import sys
import threading
import time
from pathlib import Path

APP_NAME = "Walkman Transfer"
VERSION = "0.7.0"

# ---------------------------------------------------------------- プロファイル
AUDIO_EXT = {
    ".mp3", ".m4a", ".aac", ".mp4a", ".flac", ".wav", ".wma", ".ogg", ".oga",
    ".opus", ".aif", ".aiff", ".alac", ".dsf", ".dff", ".ape", ".wv", ".3gp",
    ".amr", ".mka", ".lpcm",
}
VIDEO_EXT = {".mp4", ".m4v", ".mkv", ".avi", ".wmv", ".mov", ".3gp", ".webm"}
IMAGE_EXT = {".jpg", ".jpeg", ".png", ".gif", ".bmp", ".webp"}
LYRIC_EXT = {".lrc"}

# 機種ごとの既定値。キーは機種名の部分一致(大文字小文字無視)。
PROFILES = {
    "default": {"music_dir": "MUSIC", "video_dir": "VIDEO", "image_dir": "PICTURES",
                "kinds": ["audio", "lyric"]},
    "nw-s": {"music_dir": "MUSIC", "kinds": ["audio", "lyric"]},   # NW-S766 など
    "nw-a": {"music_dir": "MUSIC", "kinds": ["audio", "lyric"]},
    "nw-zx": {"music_dir": "MUSIC", "kinds": ["audio", "lyric"]},
    "nw-wm": {"music_dir": "MUSIC", "kinds": ["audio", "lyric"]},
    # Android搭載機 (NW-A100/ZX500系以降) は動画・画像も可
    "android": {"music_dir": "Music", "video_dir": "Movies", "image_dir": "Pictures",
                "kinds": ["audio", "lyric", "video", "image"]},
}

_T0 = time.monotonic()
_DEBUG = os.environ.get("WALKMAN_DEBUG") not in (None, "", "0")


def tlog(what):
    """WALKMAN_DEBUG=1 のとき、起動からの経過時間を表示する(遅い場所の調査用)。"""
    if _DEBUG:
        print(f"[{(time.monotonic() - _T0) * 1000:7.1f} ms] {what}", file=sys.stderr, flush=True)


def low_priority():
    """バックグラウンド処理のスレッドだけ優先度を下げ、PC全体(入力など)を重くしない。"""
    try:
        os.setpriority(os.PRIO_PROCESS, threading.get_native_id(), 15)
    except (AttributeError, OSError):
        pass


def device_signature():
    """デバイスの抜き差しを、機器そのものには触らずに安く調べる(gvfsの一覧と/proc/mounts だけ)。"""
    sig = []
    for root in (Path(f"/run/user/{os.getuid()}/gvfs"), Path.home() / ".gvfs"):
        try:
            sig += sorted(e.name for e in os.scandir(root) if e.name.startswith("mtp:"))
        except OSError:
            pass
    try:
        for line in Path("/proc/mounts").read_text().splitlines():
            parts = line.split()
            if len(parts) > 1 and parts[1].startswith(("/run/media/", "/media/", "/mnt/")):
                sig.append(parts[1])
    except OSError:
        pass
    return tuple(sig)


CONFIG_PATH = Path(os.environ.get("XDG_CONFIG_HOME", Path.home() / ".config")) / "walkman-transfer" / "config.json"


def load_config():
    """~/.config/walkman-transfer/config.json の profiles で上書き/追加できる。"""
    try:
        data = json.loads(CONFIG_PATH.read_text(encoding="utf-8"))
    except Exception:
        return {}
    for k, v in data.get("profiles", {}).items():
        base = dict(PROFILES.get("default", {}))
        base.update(v)
        PROFILES[k.lower()] = base
    return data


def pick_profile(name):
    n = (name or "").lower()
    best = "default"
    for key in PROFILES:
        if key != "default" and key in n and len(key) > len(best if best != "default" else ""):
            best = key
    return PROFILES[best]


def kind_of(path: Path):
    e = path.suffix.lower()
    if e in LYRIC_EXT:
        return "lyric"
    # .mp4 は動画として扱う(音声のみの許可設定なら対象外になる)
    if e in VIDEO_EXT and e != ".3gp":
        return "video"
    if e in AUDIO_EXT:
        return "audio"
    if e in IMAGE_EXT:
        return "image"
    return None


# ---------------------------------------------------------------- デバイス検出
# Walkman本体のルートにあるマーカーファイル(NW-S766で確認。大文字小文字は区別しない)。
WALKMAN_MARKERS = ("devicon.fil", "capability_00.xml")
_PROBE_CACHE = {}   # path -> (time, level, markers, reason)


def probe_walkman(path, name="", force=False):
    """ストレージのルートを調べて Walkman かどうかを判定する。
    戻り値: (level, 見つかったマーカー, 理由)
      level 2 = 確認済み : DevIcon.fil / capability_00.xml のどちらかがある
      level 1 = 推定     : マーカーは無いが、名前に walkman / sony / nw- を含む(Claude案のフォールバック)
      level 0 = 未確認   : どちらでもない(Walkman以外のUSB/MTP機器の可能性)
    """
    key = str(path)
    now = time.monotonic()
    hit = _PROBE_CACHE.get(key)
    if hit and not force and now - hit[0] < (120 if hit[1] > 0 else 20):
        return hit[1], hit[2], hit[3]
    try:
        names = {e.name.lower(): e.name for e in os.scandir(path)}
    except OSError:
        names = {}
    found = [names[m] for m in WALKMAN_MARKERS if m in names]
    if found:
        res = (2, found, "マーカーファイルを確認: " + ", ".join(found))
    elif any(k in (name + " " + key).lower() for k in ("walkman", "sony", "nw-")):
        res = (1, [], "マーカーファイルは無いが、名前から Walkman と推定")
    else:
        res = (0, [], "DevIcon.fil / capability_00.xml が見つからず、名前の手がかりもありません")
    _PROBE_CACHE[key] = (now,) + res
    return res


class Device:
    def __init__(self, name, path, kind, manual=False, has_music=False):
        self.name, self.path, self.kind = name, Path(path), kind  # kind: mtp / msc
        self.manual, self.has_music = manual, has_music
        self.level, self.markers, self.reason = 0, [], ""

    def probe(self, force=False):
        self.level, self.markers, self.reason = probe_walkman(self.path, self.name, force)
        return self

    @property
    def tag(self):
        if self.manual:
            return "手動"
        return {2: "Walkman", 1: "Walkman?", 0: "その他"}[self.level]

    @property
    def trusted(self):
        """書き込み/削除の前に確認が要らないデバイスか。"""
        return self.level >= 1 or self.manual

    def __str__(self):
        return f"[{self.tag}] {self.name}  ({self.path})"

    def score(self):
        """自動選択の優先度。未確認(level 0)は自動選択しない。"""
        return self.level * 10 + (2 if self.kind == "mtp" else 0) + (1 if self.has_music else 0)


def _mtp_storages():
    """gvfsのMTPマウント直下の各ストレージ(内蔵/SD)を返す。"""
    found = []
    roots = [Path(f"/run/user/{os.getuid()}/gvfs"), Path.home() / ".gvfs"]
    for root in roots:
        if not root.is_dir():
            continue
        try:
            entries = list(root.iterdir())
        except OSError:
            continue
        for d in entries:
            if not d.name.startswith("mtp:"):
                continue
            host = d.name.split("host=", 1)[-1]
            try:
                subs = [s for s in d.iterdir() if s.is_dir()]
            except OSError:
                subs = []
            for s in subs or [d]:
                found.append(Device(f"{host} / {s.name}" if s != d else host, s, "mtp"))
    return found


def _msc_mounts():
    """USBマスストレージ候補(/run/media, /media, /mnt 以下)。"""
    found, seen = [], set()
    try:
        lines = Path("/proc/mounts").read_text().splitlines()
    except OSError:
        return found
    for line in lines:
        parts = line.split()
        if len(parts) < 3:
            continue
        mp = parts[1].replace("\\040", " ")
        if not mp.startswith(("/run/media/", "/media/", "/mnt/")) or mp in seen:
            continue
        seen.add(mp)
        p = Path(mp)
        has_music = any((p / n).is_dir() for n in ("MUSIC", "Music", "music"))
        found.append(Device(p.name, p, "msc", has_music=has_music))
    return found


def detect_devices(force=False):
    """接続中のストレージを列挙し、それぞれ Walkman かどうかを判定して返す。"""
    if force:
        _PROBE_CACHE.clear()
    devs = _mtp_storages() + _msc_mounts()
    for d in devs:
        d.probe()
    return devs


# ---------------------------------------------------------------- 転送ロジック
def find_dir_ci(base: Path, name: str):
    """大文字小文字を無視して既存フォルダを探す(MUSIC/Music対策)。"""
    try:
        for e in base.iterdir():
            if e.is_dir() and e.name.lower() == name.lower():
                return e
    except OSError:
        pass
    return base / name


def resolve_target(dest: Path, kind: str, profile: dict):
    key = {"audio": "music_dir", "lyric": "music_dir", "video": "video_dir", "image": "image_dir"}[kind]
    folder = profile.get(key) or profile["music_dir"]
    return find_dir_ci(dest, folder)


def collect(sources, kinds):
    """(元ファイル, 基準フォルダ, 種別) のリストを返す。"""
    items = []
    for s in sources:
        s = Path(s)
        if s.is_file():
            k = kind_of(s)
            if k in kinds:
                items.append((s, s.parent, k))
        elif s.is_dir():
            for root, dirs, files in os.walk(s):
                dirs[:] = sorted(d for d in dirs if not d.startswith("."))
                for f in sorted(files):
                    if f.startswith("."):
                        continue
                    p = Path(root) / f
                    k = kind_of(p)
                    if k in kinds:
                        items.append((p, s.parent, k))
    return items


_BAD = '<>:"|?*\\'


def safe_name(n):
    return "".join("_" if c in _BAD or ord(c) < 32 else c for c in n).strip() or "_"


def copy_file(src: Path, dst: Path, bytes_cb=None, cancel=None):
    """チャンクコピー。gvfs/MTPはrename不可の事が多いので .part は使わず直接書く。
    中止された場合は書きかけのファイルを消して InterruptedError を送出する。"""
    dst.parent.mkdir(parents=True, exist_ok=True)
    chunk = 1024 * 1024
    try:
        with open(src, "rb") as fi, open(dst, "wb") as fo:
            while True:
                if cancel and cancel.is_set():
                    raise InterruptedError("中止")
                buf = fi.read(chunk)
                if not buf:
                    break
                fo.write(buf)
                if bytes_cb:
                    bytes_cb(len(buf))
            fo.flush()
    except InterruptedError:
        try:
            dst.unlink()
        except OSError:
            pass
        raise


def transfer(items, dest: Path, profile, flat=False, skip_existing=True,
             dry_run=False, progress=None, cancel=None, bytes_cb=None,
             layout=None, order=None, plan=None):
    """progress(done, total, name, status) を呼ぶ。戻り値: (ok, skipped, failed)
    layout: tags(既定: 作曲者/アルバム/ファイル名) / keep / flat。plan を渡すと再計算しない。"""
    if plan is None:
        plan, _ = plan_dest(items, layout or ("flat" if flat else "tags"),
                            order or ARTIST_ORDERS["artist"], cancel=cancel)
    ok = skipped = 0
    failed = []
    total = len(items)
    for i, (src, base, kind) in enumerate(items, 1):
        if cancel and cancel.is_set():
            break
        tdir = resolve_target(dest, kind, profile)
        rel = plan[i - 1]
        out = tdir.joinpath(*[safe_name(p) for p in rel.parts])
        try:
            size = src.stat().st_size
            if skip_existing and out.exists() and out.stat().st_size == size:
                skipped += 1
                status = "skip"
                if bytes_cb:
                    bytes_cb(size)
            elif dry_run:
                ok += 1
                status = "dry"
                if bytes_cb:
                    bytes_cb(size)
            else:
                copy_file(src, out, bytes_cb, cancel)
                ok += 1
                status = "ok"
        except InterruptedError:
            break
        except Exception as e:  # noqa: BLE001
            failed.append((src, str(e)))
            status = "ERR " + str(e)
        if progress:
            progress(i, total, str(rel), status)
    return ok, skipped, failed


# ---------------------------------------------------------------- タグ読み取り / 保存先の自動整理
# 転送先は  MUSIC/<アーティスト>/<アルバム>/<元のファイル名>  に揃える。
# タグが無ければ  MUSIC/Unknown Artist/Unknown Album/<元のファイル名>  (拡張子・ファイル名は元のまま)。
UNKNOWN_ARTIST, UNKNOWN_ALBUM = "Unknown Artist", "Unknown Album"
# フォルダ名に使う項目と、無い場合に順に使う代わりの項目
ARTIST_ORDERS = {
    "artist": ("artist", "albumartist", "composer"),
    "albumartist": ("albumartist", "artist", "composer"),
    "composer": ("composer", "artist", "albumartist"),
}
ARTIST_LABELS = {"artist": "アーティスト", "albumartist": "アルバムアーティスト", "composer": "作曲者"}
LAYOUTS = ("tags", "keep", "flat")
LAYOUT_LABELS = {"tags": "アーティスト/アルバムに自動整理(タグから)",
                 "keep": "元のフォルダ構造を保持",
                 "flat": "MUSIC直下にまとめる(フラット)"}


def _guess(b):
    """タグの文字コードは様々なので UTF-8 → CP932 → Latin-1 の順で試す。"""
    for enc in ("utf-8", "cp932"):
        try:
            return b.decode(enc)
        except UnicodeDecodeError:
            pass
    return b.decode("latin-1")


def _clean(v):
    return " ".join(str(v).replace("\x00", " ").split())


def _syncsafe(b):
    return (b[0] << 21) | (b[1] << 14) | (b[2] << 7) | b[3]


# ---- ID3
_ID3_MAP = {"TPE1": "artist", "TPE2": "albumartist", "TCOM": "composer", "TALB": "album",
            "TP1": "artist", "TP2": "albumartist", "TCM": "composer", "TAL": "album"}


def _id3_text(data):
    if not data:
        return ""
    enc, body = data[0], data[1:]
    if enc == 0:
        s = _guess(body)
    elif enc == 1:
        s = body.decode("utf-16", "replace")
    elif enc == 2:
        s = body.decode("utf-16-be", "replace")
    else:
        s = body.decode("utf-8", "replace")
    return _clean(s.split("\x00")[0])


def read_id3v2(f, pos=0):
    """pos にある ID3v2 を読む。戻り値: (tags, タグ全体の終端位置)。無ければ ({}, pos)。"""
    f.seek(pos)
    h = f.read(10)
    if len(h) < 10 or h[:3] != b"ID3":
        return {}, pos
    ver, flags, size = h[3], h[5], _syncsafe(h[6:10])
    end = pos + 10 + size
    tags = {}
    if ver not in (2, 3, 4) or size > 64 * 1024 * 1024:
        return tags, end
    data = f.read(size)
    if flags & 0x80 and ver < 4:                      # unsynchronisation
        data = data.replace(b"\xff\x00", b"\xff")
    i = 0
    if flags & 0x40 and ver >= 3 and len(data) >= 4:  # 拡張ヘッダ
        i = _syncsafe(data[:4]) if ver == 4 else int.from_bytes(data[:4], "big") + 4
    hl = 6 if ver == 2 else 10
    while i + hl <= len(data):
        if data[i] == 0:                              # パディング
            break
        if ver == 2:
            fid = data[i:i + 3].decode("latin-1")
            fsz = int.from_bytes(data[i + 3:i + 6], "big")
            body, fl = i + 6, b"\x00\x00"
        else:
            fid = data[i:i + 4].decode("latin-1")
            fsz = _syncsafe(data[i + 4:i + 8]) if ver == 4 else int.from_bytes(data[i + 4:i + 8], "big")
            body, fl = i + 10, data[i + 8:i + 10]
        key = _ID3_MAP.get(fid)
        if key and key not in tags:
            chunk = data[body:body + fsz]
            comp_enc = (fl[1] & 0x0C) if ver == 4 else (fl[1] & 0xC0 if ver == 3 else 0)
            if ver == 4 and fl[1] & 0x01:             # data length indicator
                chunk = chunk[4:]
            if not comp_enc:
                v = _id3_text(chunk)
                if v:
                    tags[key] = v
        i = body + fsz
    return tags, end


def read_id3v1(f, size):
    if size < 128:
        return {}
    f.seek(size - 128)
    b = f.read(128)
    if b[:3] != b"TAG":
        return {}
    def fld(x):
        return _clean(_guess(x.split(b"\x00")[0]))
    t = {"artist": fld(b[33:63]), "album": fld(b[63:93])}
    return {k: v for k, v in t.items() if v}


# ---- Vorbis comment (FLAC / Ogg Vorbis / Opus)
_VC_MAP = {"ARTIST": "artist", "ALBUMARTIST": "albumartist", "COMPOSER": "composer", "ALBUM": "album"}


def _vorbis_comment(buf):
    tags = {}
    try:
        i = 4 + int.from_bytes(buf[:4], "little")
        cnt = int.from_bytes(buf[i:i + 4], "little")
        i += 4
        for _ in range(cnt):
            n = int.from_bytes(buf[i:i + 4], "little")
            i += 4
            item = buf[i:i + n].decode("utf-8", "replace")
            i += n
            if "=" not in item:
                continue
            k, v = item.split("=", 1)
            key = _VC_MAP.get(k.upper().replace("_", "").replace(" ", ""))
            if key and key not in tags and _clean(v):
                tags[key] = _clean(v)
    except (IndexError, ValueError):
        pass
    return tags


def read_flac(f, pos=0):
    f.seek(pos)
    if f.read(4) != b"fLaC":
        return {}
    while True:
        h = f.read(4)
        if len(h) < 4:
            break
        last, typ, ln = h[0] & 0x80, h[0] & 0x7F, int.from_bytes(h[1:4], "big")
        if typ == 4:
            return _vorbis_comment(f.read(ln)) if ln < 16 * 1024 * 1024 else {}
        f.seek(ln, 1)
        if last:
            break
    return {}


def read_ogg(f):
    f.seek(0)
    packets, cur, total = [], b"", 0
    while total < 4 * 1024 * 1024 and len(packets) < 3:
        h = f.read(27)
        if len(h) < 27 or h[:4] != b"OggS":
            break
        lac = f.read(h[26])
        for ln in lac:
            cur += f.read(ln)
            total += ln
            if ln < 255:
                packets.append(cur)
                cur = b""
    for p in packets:
        if p[:7] == b"\x03vorbis":
            return _vorbis_comment(p[7:])
        if p[:8] == b"OpusTags":
            return _vorbis_comment(p[8:])
    return {}


# ---- MP4 / M4A / ALAC
def _mp4_atoms(buf, i, end):
    while i + 8 <= end:
        sz, typ, hdr = int.from_bytes(buf[i:i + 4], "big"), buf[i + 4:i + 8], 8
        if sz == 1:
            sz, hdr = int.from_bytes(buf[i + 8:i + 16], "big"), 16
        elif sz == 0:
            sz = end - i
        if sz < hdr:
            break
        yield typ, i + hdr, min(i + sz, end)
        i += sz


_MP4_MAP = {b"\xa9ART": "artist", b"aART": "albumartist", b"\xa9wrt": "composer", b"\xa9alb": "album"}


def _mp4_moov(b):
    tags = {}
    for t, s, e in _mp4_atoms(b, 0, len(b)):
        if t != b"udta":
            continue
        for t2, s2, e2 in _mp4_atoms(b, s, e):
            if t2 != b"meta":
                continue
            for t3, s3, e3 in _mp4_atoms(b, s2 + 4, e2):      # meta は先頭に4バイトのversion/flags
                if t3 != b"ilst":
                    continue
                for it, s4, e4 in _mp4_atoms(b, s3, e3):
                    key = _MP4_MAP.get(it)
                    if not key or key in tags:
                        continue
                    for dt, s5, e5 in _mp4_atoms(b, s4, e4):
                        if dt == b"data":
                            v = _clean(b[s5 + 8:e5].decode("utf-8", "replace"))
                            if v:
                                tags[key] = v
    return tags


def read_mp4(f, size):
    pos = 0
    while pos + 8 <= size:                                    # mdat は seek で飛ばす(巨大でも速い)
        f.seek(pos)
        h = f.read(16)
        if len(h) < 8:
            break
        sz, typ, hdr = int.from_bytes(h[:4], "big"), h[4:8], 8
        if sz == 1:
            sz, hdr = int.from_bytes(h[8:16], "big"), 16
        elif sz == 0:
            sz = size - pos
        if sz < hdr:
            break
        if typ == b"moov":
            if sz > 64 * 1024 * 1024:
                return {}
            f.seek(pos + hdr)
            return _mp4_moov(f.read(sz - hdr))
        pos += sz
    return {}


# ---- WAV(RIFF INFO / id3 チャンク) / AIFF
_INFO_MAP = {b"IART": "artist", b"IPRD": "album", b"IMUS": "composer", b"IWRI": "composer", b"ICOM": "composer"}


def _riff_info(buf):
    tags, i = {}, 0
    while i + 8 <= len(buf):
        cid, sz = buf[i:i + 4], int.from_bytes(buf[i + 4:i + 8], "little")
        key = _INFO_MAP.get(cid)
        if key and key not in tags:
            v = _clean(_guess(buf[i + 8:i + 8 + sz].split(b"\x00")[0]))
            if v:
                tags[key] = v
        i += 8 + sz + (sz & 1)
    return tags


def read_riff(f, size):
    f.seek(0)
    h = f.read(12)
    if len(h) < 12:
        return {}
    if h[:4] in (b"RIFF", b"RF64") and h[8:12] == b"WAVE":
        order = "little"
    elif h[:4] == b"FORM" and h[8:12] in (b"AIFF", b"AIFC"):
        order = "big"
    else:
        return {}
    tags, pos = {}, 12
    while pos + 8 <= size:                                    # dataチャンクはseekで飛ばす(WAVの末尾のタグも読める)
        f.seek(pos)
        c = f.read(8)
        if len(c) < 8:
            break
        cid, sz = c[:4], int.from_bytes(c[4:8], order)
        body = pos + 8
        if cid in (b"id3 ", b"ID3 "):
            for k, v in read_id3v2(f, body)[0].items():
                tags.setdefault(k, v)
        elif cid == b"LIST" and order == "little" and 4 <= sz < 1 << 20:
            f.seek(body)
            if f.read(4) == b"INFO":
                for k, v in _riff_info(f.read(sz - 4)).items():
                    tags.setdefault(k, v)
        elif cid == b"AUTH" and order == "big" and sz < 4096:
            f.seek(body)
            v = _clean(_guess(f.read(sz)))
            if v:
                tags.setdefault("artist", v)
        if cid == b"data" and (sz == 0 or body + sz > size):
            break
        nxt = body + sz + (sz & 1)
        if sz == 0xFFFFFFFF or nxt <= pos:
            break
        pos = nxt
    return tags


def read_dsf(f, size):
    f.seek(0)
    h = f.read(28)
    if h[:4] != b"DSD " or len(h) < 28:
        return {}
    ptr = int.from_bytes(h[20:28], "little")
    return read_id3v2(f, ptr)[0] if 0 < ptr < size else {}


# ---- APEv2 (Monkey's Audio / WavPack など。末尾にある)
_APE_MAP = {"artist": "artist", "album artist": "albumartist", "albumartist": "albumartist",
            "composer": "composer", "album": "album"}


def read_ape(f, size):
    for off in (32, 160):                                      # 160 = 後ろに ID3v1 がある場合
        if size < off + 32:
            continue
        f.seek(size - off)
        foot = f.read(32)
        if foot[:8] != b"APETAGEX":
            continue
        tsize, cnt = int.from_bytes(foot[12:16], "little"), int.from_bytes(foot[16:20], "little")
        if tsize < 32 or tsize > size or tsize > 16 * 1024 * 1024:
            continue
        f.seek(size - off + 32 - tsize)
        data = f.read(tsize - 32)
        tags, i = {}, 0
        for _ in range(cnt):
            if i + 8 > len(data):
                break
            vl = int.from_bytes(data[i:i + 4], "little")
            j = data.find(b"\x00", i + 8)
            if j < 0:
                break
            key = _APE_MAP.get(data[i + 8:j].decode("utf-8", "replace").lower())
            val = data[j + 1:j + 1 + vl]
            i = j + 1 + vl
            if key and key not in tags:
                v = _clean(val.decode("utf-8", "replace"))
                if v:
                    tags[key] = v
        return tags
    return {}


# ---- WMA (ASF)
def read_asf(f, size):
    import uuid
    g_hdr = uuid.UUID("75B22630-668E-11CF-A6D9-00AA0062CE6C").bytes_le
    g_cd = uuid.UUID("75B22633-668E-11CF-A6D9-00AA0062CE6C").bytes_le
    g_ecd = uuid.UUID("D2D0A440-E307-11D2-97F0-00A0C95EA850").bytes_le
    f.seek(0)
    h = f.read(30)
    if len(h) < 30 or h[:16] != g_hdr:
        return {}
    nobj, hsize = int.from_bytes(h[24:28], "little"), int.from_bytes(h[16:24], "little")
    data = f.read(min(max(hsize - 30, 0), 16 * 1024 * 1024))
    tags, i = {}, 0
    for _ in range(nobj):
        if i + 24 > len(data):
            break
        guid, osz = data[i:i + 16], int.from_bytes(data[i + 16:i + 24], "little")
        body = data[i + 24:i + osz]
        if guid == g_cd and len(body) >= 10:
            tl, al = int.from_bytes(body[0:2], "little"), int.from_bytes(body[2:4], "little")
            v = _clean(body[10 + tl:10 + tl + al].decode("utf-16-le", "ignore"))
            if v:
                tags.setdefault("artist", v)
        elif guid == g_ecd and len(body) >= 2:
            cnt, j = int.from_bytes(body[:2], "little"), 2
            for _ in range(cnt):
                if j + 2 > len(body):
                    break
                nl = int.from_bytes(body[j:j + 2], "little")
                name = body[j + 2:j + 2 + nl].decode("utf-16-le", "ignore").strip("\x00")
                j += 2 + nl
                vt, vl = int.from_bytes(body[j:j + 2], "little"), int.from_bytes(body[j + 2:j + 4], "little")
                val = body[j + 4:j + 4 + vl]
                j += 4 + vl
                key = {"WM/AlbumTitle": "album", "WM/AlbumArtist": "albumartist", "WM/Composer": "composer",
                       "Author": "artist"}.get(name)
                if key and vt == 0:
                    v = _clean(val.decode("utf-16-le", "ignore"))
                    if v:
                        tags.setdefault(key, v)
        i += osz
    return tags


def _builtin_tags(path):
    p = Path(path)
    tags = {}

    def merge(t):
        for k, v in t.items():
            if v:
                tags.setdefault(k, v)
    with open(p, "rb") as f:
        size = p.stat().st_size
        head = f.read(12)
        f.seek(0)
        if head[:3] == b"ID3":
            t, end = read_id3v2(f, 0)
            merge(t)
            f.seek(end)
            if f.read(4) == b"fLaC":                          # ID3付きFLAC
                merge(read_flac(f, end))
        elif head[:4] == b"fLaC":
            merge(read_flac(f, 0))
        elif head[:4] == b"OggS":
            merge(read_ogg(f))
        elif head[4:8] == b"ftyp":
            merge(read_mp4(f, size))
        elif head[:4] in (b"RIFF", b"RF64", b"FORM"):
            merge(read_riff(f, size))
        elif head[:4] == b"DSD ":
            merge(read_dsf(f, size))
        elif head[:4] == b"\x30\x26\xb2\x75":
            merge(read_asf(f, size))
        if not (tags.get("artist") and tags.get("album")):    # 末尾のタグ(APEv2 / ID3v1)で補う
            merge(read_ape(f, size))
            merge(read_id3v1(f, size))
    return tags


def _mutagen_tags(path):
    """標準ライブラリで読めなかったときだけ、mutagen があれば使う(任意)。"""
    try:
        import mutagen
        mf = mutagen.File(str(path), easy=True)
    except Exception:  # noqa: BLE001
        return {}
    if not mf or not getattr(mf, "tags", None):
        return {}
    out = {}
    for k in ("artist", "albumartist", "composer", "album"):
        try:
            v = mf.tags.get(k)
        except Exception:  # noqa: BLE001
            v = None
        if isinstance(v, (list, tuple)):
            v = v[0] if v else ""
        if v and _clean(v):
            out[k] = _clean(v)
    return out


def read_tags(path):
    """音声ファイルから artist / albumartist / composer / album を読む(無い項目は含まれない)。"""
    try:
        tags = _builtin_tags(path)
    except (OSError, ValueError):
        tags = {}
    if not tags:
        tags = _mutagen_tags(path)
    return tags


def read_lrc_tags(path):
    """歌詞ファイル(.lrc)内の [ar:] [al:] を読む。"""
    t = {}
    try:
        with open(path, "rb") as f:
            text = _guess(f.read(8192))
    except OSError:
        return t
    for line in text.splitlines()[:40]:
        m = re.match(r"\s*\[(ar|al):(.*?)\]\s*$", line, re.I)
        if m and _clean(m.group(2)):
            t.setdefault({"ar": "artist", "al": "album"}[m.group(1).lower()], _clean(m.group(2)))
    return t


def folder_name(s, fallback):
    """タグの値をフォルダ名にする(FAT/exFATで使えない文字や末尾の . 空白を除く)。"""
    s = (s or "").strip()
    if not s:
        return fallback
    s = safe_name(s).replace("/", "_").rstrip(" .")
    return s[:120] or fallback


def tag_dir(tags, order):
    artist = next((tags[k] for k in order if tags.get(k)), "")
    return Path(folder_name(artist, UNKNOWN_ARTIST)) / folder_name(tags.get("album", ""), UNKNOWN_ALBUM)


def plan_dest(items, layout="keep", order=ARTIST_ORDERS["artist"], progress=None, cancel=None):
    """各ファイルの保存先(音楽/動画/画像フォルダからの相対パス)を決める。
    layout: tags = <アーティスト>/<アルバム>/<元のファイル名> / keep = 元のフォルダ構造 / flat = 直下
    戻り値: (plan=[Path...], 統計)"""
    plan = [None] * len(items)
    stats = {"artists": set(), "albums": set(), "no_artist": 0, "no_album": 0, "tagged": 0}
    if layout == "tags":
        audio_dir = {}
        for i, (src, base, kind) in enumerate(items):
            if cancel and cancel.is_set():
                break
            if kind != "audio":
                continue
            t = read_tags(src)
            d = tag_dir(t, order)
            plan[i] = d / src.name
            audio_dir[(src.parent, src.stem.casefold())] = d
            if any(t.get(k) for k in order):
                stats["tagged"] += 1
            else:
                stats["no_artist"] += 1
            if not t.get("album"):
                stats["no_album"] += 1
            stats["artists"].add(d.parts[0])
            stats["albums"].add(tuple(d.parts))
            if progress:
                progress(i + 1, len(items))
        for i, (src, base, kind) in enumerate(items):        # 歌詞は同名の曲と同じ場所へ
            if kind == "lyric":
                d = audio_dir.get((src.parent, src.stem.casefold())) or tag_dir(read_lrc_tags(src), order)
                plan[i] = d / src.name
    for i, (src, base, kind) in enumerate(items):
        if plan[i] is None:
            plan[i] = Path(src.name) if layout == "flat" else src.relative_to(base)
    seen = set()                                              # 同じ保存先になる場合は "名前 (2).拡張子" にする
    for i, p in enumerate(plan):
        grp = "music" if items[i][2] in ("audio", "lyric") else items[i][2]
        key, n = (grp, str(p).casefold()), 2
        while key in seen:
            p = p.with_name(f"{items[i][0].stem} ({n}){items[i][0].suffix}")
            key, n = (grp, str(p).casefold()), n + 1
        seen.add(key)
        plan[i] = p
    return plan, stats


# ---------------------------------------------------------------- ライブラリ(Walkman内の一覧/削除/取得)
class Track:
    """Walkman内のファイル1件。root=MUSIC等のフォルダ、rel=root からの相対パス。"""
    __slots__ = ("path", "root", "rel", "size", "kind")

    def __init__(self, path, root, size, kind):
        self.path, self.root, self.size, self.kind = path, root, size, kind
        self.rel = path.relative_to(root)

    @property
    def full(self):
        return Path(self.root.name) / self.rel


def library_roots(dest: Path, profile: dict):
    """デバイス内で実在する音楽/動画/画像フォルダ。システム領域(System Volume Information等)は含めない。"""
    roots, seen = [], set()
    for key in ("music_dir", "video_dir", "image_dir"):
        name = profile.get(key)
        if not name:
            continue
        d = find_dir_ci(dest, name)
        if d.is_dir() and d not in seen:
            seen.add(d)
            roots.append(d)
    return roots


def scan_library(dest: Path, profile: dict, progress=None, cancel=None):
    items = []
    for root in library_roots(dest, profile):
        stack = [root]
        while stack:
            if cancel and cancel.is_set():
                return items
            d = stack.pop()
            try:
                entries = list(os.scandir(d))
            except OSError:
                continue
            for e in entries:
                if e.name.startswith("."):
                    continue
                try:
                    if e.is_dir(follow_symlinks=False):
                        stack.append(Path(e.path))
                    elif e.is_file():
                        p = Path(e.path)
                        items.append(Track(p, root, e.stat().st_size, kind_of(p) or "other"))
                        if progress and len(items) % 25 == 0:
                            progress(len(items))
                except OSError:
                    continue
    items.sort(key=lambda t: (t.root.name.casefold(), [x.casefold() for x in t.rel.parts]))
    return items


def filter_tracks(tracks, text):
    q = (text or "").strip().casefold()
    if not q:
        return list(tracks)
    return [t for t in tracks if q in str(t.full).casefold()]


def delete_tracks(tracks, progress=None, cancel=None):
    """ファイルを削除し、空になったフォルダを(ルート直下まで)掃除する。(削除済みTrack, 失敗) を返す。"""
    done, failed = [], []
    for i, t in enumerate(tracks, 1):
        if cancel and cancel.is_set():
            break
        try:
            t.path.unlink()
            done.append(t)
            parent = t.path.parent
            while parent != t.root and t.root in parent.parents:
                try:
                    parent.rmdir()      # 空でなければ OSError
                except OSError:
                    break
                parent = parent.parent
            status = "ok"
        except Exception as e:  # noqa: BLE001
            failed.append((t, str(e)))
            status = "ERR " + str(e)
        if progress:
            progress(i, len(tracks), str(t.full), status)
    return done, failed


def pull_tracks(tracks, dest_dir: Path, skip_existing=True, progress=None, cancel=None, bytes_cb=None):
    """WalkmanからPCへコピー。複数のルート(MUSIC+VIDEO等)にまたがる場合のみルート名のフォルダを付ける。"""
    multi = len({t.root for t in tracks}) > 1
    ok = skipped = 0
    failed = []
    for i, t in enumerate(tracks, 1):
        if cancel and cancel.is_set():
            break
        rel = t.full if multi else t.rel
        out = Path(dest_dir).joinpath(*[safe_name(p) for p in rel.parts])
        try:
            if skip_existing and out.exists() and out.stat().st_size == t.size:
                skipped += 1
                status = "skip"
                if bytes_cb:
                    bytes_cb(t.size)
            else:
                copy_file(t.path, out, bytes_cb, cancel)
                ok += 1
                status = "ok"
        except InterruptedError:
            break
        except Exception as e:  # noqa: BLE001
            failed.append((t, str(e)))
            status = "ERR " + str(e)
        if progress:
            progress(i, len(tracks), str(rel), status)
    return ok, skipped, failed


def fmt_size(n):
    for u in ("B", "KB", "MB", "GB"):
        if n < 1024:
            return f"{n:.0f}{u}" if u == "B" else f"{n:.1f} {u}"
        n /= 1024
    return f"{n:.1f} TB"


def fmt_eta(sec):
    m, s = divmod(int(sec), 60)
    h, m = divmod(m, 60)
    return f"{h}:{m:02d}:{s:02d}" if h else f"{m}:{s:02d}"


# ---------------------------------------------------------------- ファイル操作(ファイルマネージャ用)
class Entry:
    """フォルダ内の1項目。disp は検索結果などで表示する相対パス。"""
    __slots__ = ("path", "name", "is_dir", "size", "mtime", "disp")

    def __init__(self, path, is_dir, size=0, mtime=0.0, disp=None):
        self.path = Path(path)
        self.name = self.path.name
        self.is_dir, self.size, self.mtime = is_dir, size, mtime
        self.disp = disp or self.name

    @classmethod
    def of(cls, path):
        p = Path(path)
        st = p.stat()
        return cls(p, p.is_dir(), 0 if p.is_dir() else st.st_size, st.st_mtime)

    @property
    def kind(self):
        return "dir" if self.is_dir else (kind_of(self.path) or "file")

    @property
    def ext(self):
        return "" if self.is_dir else self.path.suffix.lstrip(".").upper()


def list_dir(path):
    out = []
    with os.scandir(path) as it:
        for e in it:
            if e.name.startswith("."):
                continue
            try:
                isd = e.is_dir(follow_symlinks=False)
                st = e.stat()
                out.append(Entry(e.path, isd, 0 if isd else st.st_size, st.st_mtime))
            except OSError:
                continue
    return out


def walk_tree(paths):
    """配下を再帰的に調べる。戻り値: (files=[(Path, size)], dirs=[Path] ※親→子の順)"""
    files, dirs = [], []

    def rec(p):
        try:
            if p.is_dir() and not p.is_symlink():
                dirs.append(p)
                for n in sorted(os.listdir(p)):
                    rec(p / n)
            else:
                files.append((p, p.stat().st_size))
        except OSError:
            pass
    for p in paths:
        rec(Path(p))
    return files, dirs


def unique_path(p, is_dir=False):
    """既に存在する場合は 'name (2).ext' のように重複しない名前にする。"""
    p = Path(p)
    if not p.exists():
        return p
    stem, suf = (p.name, "") if is_dir else (p.stem, p.suffix)
    for i in range(2, 10000):
        q = p.with_name(f"{stem} ({i}){suf}")
        if not q.exists():
            return q
    return p


def copy_tree(src, dst, bytes_cb=None, cancel=None):
    src, dst = Path(src), Path(dst)
    if src.is_dir():
        dst.mkdir(parents=True, exist_ok=True)
        for n in sorted(os.listdir(src)):
            if cancel and cancel.is_set():
                raise InterruptedError("中止")
            copy_tree(src / n, dst / n, bytes_cb, cancel)
    else:
        copy_file(src, dst, bytes_cb, cancel)


def remove_tree(p):
    files, dirs = walk_tree([p])
    for f, _ in files:
        os.remove(f)
    for d in reversed(dirs):
        os.rmdir(d)


def move_path(src, dst, bytes_cb=None, cancel=None):
    """同一ストレージ内ならrename、できなければコピー+削除。"""
    try:
        os.rename(src, dst)
        return
    except OSError:
        pass
    copy_tree(src, dst, bytes_cb, cancel)
    remove_tree(src)


def is_inside(child, parent):
    child, parent = Path(child), Path(parent)
    return child == parent or parent in child.parents


# ---------------------------------------------------------------- 音声の取り出し (動画 → 音声。システムの ffmpeg / ffprobe を使う)
CONVERT_IN_EXT = (".mp4", ".mkv", ".webm", ".mov", ".avi", ".m4v", ".ts", ".flv", ".wmv")
CONVERT_FORMATS = ("mp3", "aac", "wav", "copy")
CONVERT_LABELS = {"mp3": "MP3", "aac": "AAC (.m4a)", "wav": "WAV (無圧縮)", "copy": "元の音声をそのままコピー"}
CONVERT_BITRATES = (128, 192, 256, 320)
CONVERT_DEFAULT_BITRATE = 256
COPY_EXT = {"aac": ".m4a", "mp3": ".mp3", "opus": ".opus", "vorbis": ".ogg", "flac": ".flac"}
FFMPEG_INSTALL = ("Fedora:           sudo dnf install ffmpeg-free   (または RPM Fusion の ffmpeg)\n"
                  "Debian / Ubuntu:  sudo apt install ffmpeg\n"
                  "Arch:             sudo pacman -S ffmpeg")


def ffmpeg_tools():
    """(ffmpeg, ffprobe) のパス。どちらかが無ければ None。PATH から探す(同梱はしない)。"""
    ff, fp = shutil.which("ffmpeg"), shutil.which("ffprobe")
    return (ff, fp) if ff and fp else None


def fmt_duration(sec):
    if sec is None:
        return "--:--"
    sec = int(round(sec))
    h, m, s = sec // 3600, sec // 60 % 60, sec % 60
    return f"{h}:{m:02d}:{s:02d}" if h else f"{m}:{s:02d}"


def probe_media(path, tools=None):
    """ffprobe で長さ(秒)と最初の音声トラックのコーデックを調べる。
    戻り値: {"duration": float|None, "codec": str|None, "audio_tracks": int, "error": str|None}"""
    import subprocess
    tools = tools or ffmpeg_tools()
    info = {"duration": None, "codec": None, "audio_tracks": 0, "error": None}
    if not tools:
        info["error"] = "ffprobe が見つかりません"
        return info
    try:
        r = subprocess.run([tools[1], "-v", "error", "-print_format", "json", "-show_entries",
                            "format=duration:stream=index,codec_type,codec_name,duration", str(path)],
                           stdout=subprocess.PIPE, stderr=subprocess.PIPE, timeout=30)
        data = json.loads(r.stdout.decode("utf-8", "replace") or "{}")
    except Exception as e:  # noqa: BLE001
        info["error"] = str(e)
        return info
    if r.returncode != 0 and not data:
        info["error"] = r.stderr.decode("utf-8", "replace").strip().splitlines()[-1:] or ["ffprobe エラー"]
        info["error"] = info["error"][0]
        return info
    streams = [s for s in data.get("streams", []) if s.get("codec_type") == "audio"]
    info["audio_tracks"] = len(streams)
    if streams:
        info["codec"] = streams[0].get("codec_name")
    for v in (data.get("format", {}).get("duration"), streams[0].get("duration") if streams else None):
        try:
            d = float(v)
            if d > 0:
                info["duration"] = d
                break
        except (TypeError, ValueError):
            pass
    return info


def convert_ext(fmt, codec=None):
    if fmt == "mp3":
        return ".mp3"
    if fmt == "aac":
        return ".m4a"
    if fmt == "wav":
        return ".wav"
    return COPY_EXT.get((codec or "").lower(), ".mka")


def unique_out(p):
    """既にあれば 'name (1).ext', 'name (2).ext' … にする(上書きしない)。"""
    p = Path(p)
    if not p.exists():
        return p
    for i in range(1, 10000):
        q = p.with_name(f"{p.stem} ({i}){p.suffix}")
        if not q.exists():
            return q
    raise OSError(f"保存先の名前を決められません: {p}")


def convert_dest(src, fmt, codec=None, out_dir=None):
    src = Path(src)
    d = Path(out_dir) if out_dir else src.parent
    return unique_out(d / (src.stem + convert_ext(fmt, codec)))


def extract_cmd(ffmpeg, src, dst, fmt, bitrate=CONVERT_DEFAULT_BITRATE):
    cmd = [ffmpeg, "-hide_banner", "-nostdin", "-loglevel", "error", "-n", "-i", str(src),
           "-map", "0:a:0", "-vn", "-sn", "-dn", "-map_metadata", "0"]
    br = f"{int(bitrate or CONVERT_DEFAULT_BITRATE)}k"
    if fmt == "mp3":
        cmd += ["-c:a", "libmp3lame", "-b:a", br, "-id3v2_version", "3"]
    elif fmt == "aac":
        cmd += ["-c:a", "aac", "-b:a", br]
    elif fmt == "wav":
        cmd += ["-c:a", "pcm_s16le", "-ar", "44100"]
    else:
        cmd += ["-c:a", "copy"]
    cmd += ["-progress", "pipe:1", "-nostats", str(dst)]
    return cmd


def extract_audio(src, fmt="mp3", bitrate=CONVERT_DEFAULT_BITRATE, out_dir=None, progress=None, cancel=None,
                  info=None, tools=None):
    """動画から最初の音声トラックを取り出す。1件ずつ・呼び出し元のスレッドで実行。
    progress(割合 0..1 または None, 経過秒) / cancel: threading.Event (立てると ffmpeg を止めて途中のファイルを消す)
    戻り値: (状態, 出力パス|None, メッセージ)  状態 = "ok" / "skip" / "fail" / "cancel" """
    import collections
    import subprocess
    tools = tools or ffmpeg_tools()
    if not tools:
        return "fail", None, "ffmpeg / ffprobe が見つかりません"
    src = Path(src)
    if not src.is_file():
        return "fail", None, "ファイルがありません"
    info = info or probe_media(src, tools)
    if info.get("error") and not info.get("audio_tracks"):
        return "fail", None, info["error"]
    if not info.get("audio_tracks"):
        return "skip", None, "音声トラックがありません"
    try:
        dst = convert_dest(src, fmt, info.get("codec"), out_dir)
        dst.parent.mkdir(parents=True, exist_ok=True)
    except OSError as e:
        return "fail", None, str(e)
    dur = info.get("duration")
    proc = subprocess.Popen(extract_cmd(tools[0], src, dst, fmt, bitrate), stdin=subprocess.DEVNULL,
                            stdout=subprocess.PIPE, stderr=subprocess.PIPE)
    tail = collections.deque(maxlen=15)

    def read_err():
        for line in proc.stderr:
            t = line.decode("utf-8", "replace").rstrip()
            if t:
                tail.append(t)
    te = threading.Thread(target=read_err, daemon=True)
    te.start()
    stop = threading.Event()

    def watch():                      # 中止ボタン → ffmpeg を止める
        while not stop.is_set():
            if cancel is not None and cancel.wait(0.1):
                if proc.poll() is None:
                    proc.kill()
                return
            if cancel is None:
                stop.wait(0.1)
    tw = threading.Thread(target=watch, daemon=True)
    tw.start()
    try:
        for raw in proc.stdout:
            k, _, v = raw.decode("utf-8", "replace").strip().partition("=")
            if k in ("out_time_us", "out_time_ms") and progress:
                try:
                    sec = int(v) / 1_000_000          # out_time_ms も実際はマイクロ秒
                except ValueError:
                    continue
                progress(min(sec / dur, 1.0) if dur else None, sec)
        proc.wait()
    finally:
        stop.set()
        te.join(1)
    cancelled = cancel is not None and cancel.is_set()
    if cancelled or proc.returncode != 0:
        try:
            if dst.exists():
                dst.unlink()        # 途中のファイルは残さない
        except OSError:
            pass
        if cancelled:
            return "cancel", None, "中止しました"
        return "fail", None, "\n".join(tail) or f"ffmpeg の終了コード {proc.returncode}"
    if progress:
        progress(1.0, dur or 0)
    return "ok", dst, ""


def run_extract_cli(args):
    load_config()
    tools = ffmpeg_tools()
    if not tools:
        print("ffmpeg / ffprobe が見つかりません。次のコマンドでインストールしてください:\n" + FFMPEG_INSTALL, file=sys.stderr)
        return 3
    fmt = args.format
    br = args.bitrate or CONVERT_DEFAULT_BITRATE
    if args.out:
        Path(args.out).mkdir(parents=True, exist_ok=True)
    files = list(args.extract_audio)
    n = len(files)
    tty = sys.stdout.isatty()
    ok = sk = 0
    fl = []
    for i, f in enumerate(files, 1):
        name = Path(f).name
        info = probe_media(f, tools)
        last = [0.0]

        def prog(frac, sec, i=i, name=name):
            if tty and frac is not None and time.monotonic() - last[0] > 0.2:
                last[0] = time.monotonic()
                print(f"\r[{i}/{n}] 変換中 {int(frac * 100):3d}%  {name}", end="", flush=True)
        st, out, msg = extract_audio(f, fmt, br, args.out, progress=prog, info=info, tools=tools)
        if tty:
            print("\r", end="")
        if st == "ok":
            ok += 1
            print(f"[{i}/{n}] OK    {name} -> {out}  ({fmt_duration(info.get('duration'))})")
        elif st == "skip":
            sk += 1
            print(f"[{i}/{n}] SKIP  {name}  {msg}")
        else:
            fl.append((f, msg))
            print(f"[{i}/{n}] ERR   {name}")
        if fmt == "copy" and st == "ok":
            print(f"      元の音声 ({info.get('codec')}) をそのままコピーしました。Walkman で再生できない場合があります")
    print(f"完了: 成功 {ok} / スキップ {sk} / 失敗 {len(fl)}")
    for f, e in fl:
        print("  失敗:", f, file=sys.stderr)
        for line in e.splitlines()[-5:]:
            print("     ", line, file=sys.stderr)
    return 1 if fl else 0


# ---------------------------------------------------------------- CLI
def run_cli(args):
    load_config()
    if args.list_devices:
        devs = detect_devices()
        if not devs:
            print("デバイスが見つかりません。MTP接続ならファイルマネージャでWalkmanを一度開いてマウントしてください。")
        for d in devs:
            print(d)
            print(f"      判定: {d.reason}")
        return 0
    if not args.dest:
        print("-d <デバイス(ストレージのルート)> が必要です", file=sys.stderr)
        return 2
    dest = Path(args.dest)
    if not dest.is_dir():
        print(f"転送先が存在しません: {dest}", file=sys.stderr)
        return 2
    profile = pick_profile(args.profile)

    # --- Walkman判定 (DevIcon.fil / capability_00.xml。無ければ名前から推定)
    dev = Device(dest.name or str(dest), dest, "msc").probe(force=True)
    writes = bool(args.rm or args.source)
    if dev.level == 0 and not args.force:
        msg = ("このデバイスは Walkman と確認できません (DevIcon.fil / capability_00.xml なし)。"
               "続行するには --force を付けてください")
        if writes and not args.dry_run:
            print(msg, file=sys.stderr)
            return 2
        print("注意: " + msg, file=sys.stderr)

    # --- ライブラリ操作
    if args.ls or args.pull or args.rm:
        tracks = filter_tracks(scan_library(dest, profile), args.match)
        total = sum(t.size for t in tracks)
        if args.ls:
            for t in tracks:
                print(f"{fmt_size(t.size):>10}  {t.full}")
            print(f"-- {len(tracks)} 件 / {fmt_size(total)}")
            return 0
        if args.pull:
            out = Path(args.pull)
            out.mkdir(parents=True, exist_ok=True)
            ok, sk, fl = pull_tracks(tracks, out,
                                     progress=lambda i, n, name, st: print(f"[{i}/{n}] {st:5s} {name}"))
            print(f"完了: 成功 {ok} / スキップ {sk} / 失敗 {len(fl)}")
            for t, e in fl:
                print("  失敗:", t.full, e, file=sys.stderr)
            return 1 if fl else 0
        if args.rm:
            if not args.match:
                print("--rm には --match が必須です(全削除防止)", file=sys.stderr)
                return 2
            print(f"削除対象: {len(tracks)} 件 / {fmt_size(total)}")
            for t in tracks[:20]:
                print("  ", t.full)
            if len(tracks) > 20:
                print(f"   ... 他 {len(tracks) - 20} 件")
            if not args.yes:
                print("実行するには --yes を付けてください")
                return 0
            done, fl = delete_tracks(tracks, progress=lambda i, n, name, st: print(f"[{i}/{n}] {st:5s} {name}"))
            print(f"完了: 削除 {len(done)} / 失敗 {len(fl)}")
            return 1 if fl else 0

    # --- 転送
    if not args.source:
        print("-s <転送元> が必要です", file=sys.stderr)
        return 2
    kinds = set(args.kinds.split(",")) if args.kinds else set(profile["kinds"])
    items = collect(args.source, kinds)
    print(f"{len(items)} 件 / {fmt_size(sum(s.stat().st_size for s, _, _ in items))}")
    layout = "flat" if args.flat else args.layout
    plan, st = plan_dest(items, layout, ARTIST_ORDERS[args.artist_tag])
    if layout == "tags":
        print(f"整理: {len(st['artists'])} アーティスト / {len(st['albums'])} アルバム"
              f" (タグ無し {st['no_artist']} 件 → {UNKNOWN_ARTIST}/{UNKNOWN_ALBUM})")
    ok, sk, fl = transfer(items, dest, profile, dry_run=args.dry_run, plan=plan,
                          progress=lambda i, n, name, st: print(f"[{i}/{n}] {st:5s} {name}"))
    print(f"完了: 成功 {ok} / スキップ {sk} / 失敗 {len(fl)}")
    for s, e in fl:
        print("  失敗:", s, e, file=sys.stderr)
    return 1 if fl else 0


# ---------------------------------------------------------------- GUI
THEMES = {
    "dark": dict(bg="#13151a", side="#0e1014", card="#1b1e25", card2="#252a33", hover="#2f3541",
                 line="#2c323d", fg="#e9ecf1", mute="#8a92a0", acc="#ff7a1a", acc_h="#ff9440",
                 acc_fg="#1d1006", sel="#5a3a1c", sel_fg="#ffffff", danger="#e5484d",
                 danger_bg="#3a1d20", danger_fg="#ff8a8e", ok="#3fb950", err="#ff8a8e",
                 file_fg="#c3c9d4", dis="#6c7483", drop="#4a3220", warn="#e0a030",
                 head="#1f2229", frame="#8c8c8c", sep="#555555", btn="#2a2f39", btn_h="#363c48",
                 btn_bd="#7d8590", btn_bd_h="#b8bec8", sw_off="#4a505c", band2="#4c8dff", icon="#e9ecf1",
                 btn_dis="#22262e", bd_dis="#4a505b"),
    "light": dict(bg="#f3f4f7", side="#e8eaee", card="#ffffff", card2="#e3e6ec", hover="#d3d8e1",
                  line="#cdd2da", fg="#1c2129", mute="#6a7380", acc="#ff7a1a", acc_h="#ff9440",
                  acc_fg="#1d1006", sel="#ffe2c9", sel_fg="#1c2129", danger="#d92d33",
                  danger_bg="#fde7e8", danger_fg="#c0262c", ok="#1f8f3a", err="#c0262c",
                  file_fg="#2b323d", dis="#8f97a4", drop="#ffd2ad", warn="#b87400",
                  head="#e4e6ea", frame="#b9c0ca", sep="#dde1e7", btn="#ffffff", btn_h="#eef1f5",
                  btn_bd="#a3aab6", btn_bd_h="#6f7886", sw_off="#c3c8d0", band2="#2f6fdb", icon="#1c2129",
                  btn_dis="#f6f7f9", bd_dis="#cdd2da"),
}
COL = dict(THEMES["dark"])

# ライト/ダーク切替ボタンの SVG アイコン (COLOR は描画時に置き換え)。
# 同じフォルダの icons/sun.svg, icons/moon.svg があればそちらを使います。
SVG_ICONS = {
    "sun": ('<svg xmlns="http://www.w3.org/2000/svg" width="24" height="24" viewBox="0 0 24 24" fill="none" '
            'stroke="COLOR" stroke-width="2" stroke-linecap="round"><circle cx="12" cy="12" r="4.2" fill="COLOR"/>'
            '<path d="M12 2.5v2.2M12 19.3v2.2M2.5 12h2.2M19.3 12h2.2M5.3 5.3l1.6 1.6M17.1 17.1l1.6 1.6'
            'M5.3 18.7l1.6-1.6M17.1 6.9l1.6-1.6"/></svg>'),
    "moon": ('<svg xmlns="http://www.w3.org/2000/svg" width="24" height="24" viewBox="0 0 24 24">'
             '<path fill="COLOR" d="M20.6 14.6A8.6 8.6 0 0 1 9.4 3.4a8.8 8.8 0 1 0 11.2 11.2z"/></svg>'),
}
# Tk 8.6 は SVG を直接読めないため、rsvg-convert も無い環境用に同じ SVG から作った PNG を同梱
SVG_FALLBACK_PNG = {   # (name, color) -> base64 PNG (同じ SVG を rsvg-convert で 20px にしたもの)
    ('sun', '#e9ecf1'): (
        "iVBORw0KGgoAAAANSUhEUgAAABQAAAAUCAYAAACNiR0NAAAABmJLR0QA/wD/AP+gvaeTAAABpUlEQVQ4jcWUTU4bQRCFX7UtEzA/"
        "CwixfBTMIlKWHMDsOAOgkVBYZ5VInIEFQj5EJJQsuABnGPWfLU/zI4ziflk4Vganx3Y2ydvOq6/qqWsK+B8yLmTGhWwZr1qKKDyC"
        "8Oivgdbade2KQ5L1RYUk69oVh9ba9UpgrDUORHBtfLh6BaVcgnJZhhkfrkRwHWuNg0Vde8YXtH54BgBa66YZhI4ZhI7WugkA1g/P"
        "jC+oXdGbTSMpqPX3xwrxa1TqPchPAN78+vwMkXMV402E+rC7s3EhIj/mAqcyLpxC+AUkISLTdoAIBSet7a2LVF0SqLVuSn21D7AB"
        "yIyHBGQ0fnncbrfbT0mgcSGDsDvxS09quGXk96rpAQBK9jHGXrnu3dvNz8k9JMC5sIkp6ZkX2QNcSUdWz+OXh51U5OSErVbrESLn"
        "ExhLk0wfhR9TsCSQZN24kKkYbyg4AWRUCjSi4LgW+c24kC38o1KLnef5mhmEjumHvTzP14D5i/1Kuj/spoyz16bcWPeH3Upg1XEw"
        "vrgzvrhLpPnjOCylFLBKC8/UZJzfl+af6ye8nyo2MYVC4AAAAABJRU5ErkJggg=="
    ),
    ('moon', '#1c2129'): (
        "iVBORw0KGgoAAAANSUhEUgAAABQAAAAUCAYAAACNiR0NAAAABmJLR0QA/wD/AP+gvaeTAAABZ0lEQVQ4jdWUvUuCURTGf/d9I79K"
        "VBArjC5iQxrh6tDQ1hBIQVM0NURLNFRTNbX0H7Q3NwTR3BAE7aXDS+EQEREJYmnqe1oq1Ez8WOqZ7nnOc3/cc7lc+NeKRqOOTvf0"
        "NTO11s4q7r1i1R4A1nsCap3wVVTpDCQJrHZ6QqPRqKjSEZAEQPHcE3BUx1LA3Lchyt8TUBRr1BszvQAVyHRdV0kqGI8PdAUMh+N+"
        "wN3Q9zje7J2ugLbtLALyIyFshSOxpXaB5tcin38oe33BZRSBhowC5r2BoNvVP3JZKDyWWwFVbRGOTBwgbLfIvwDHIFeCkUMIKMWk"
        "03zftCyr9AM4NjYxXDXIAN42pgNAYP/+Lr37Vdc9m2w2/SAYKzS7y+awC5dZ3q/1zMZQPvd0M+gPXStkFmj1OZy4zPKiZVmvtab6"
        "La11fKhi2BsIC8D4p10AzkXJ4f1t5rSdKZoqFJryaJ3wdQ34U/oA42xf0e8XDCYAAAAASUVORK5CYII="
    ),
}


def svg_source(name):
    f = Path(__file__).resolve().parent / "icons" / f"{name}.svg"
    try:
        return f.read_text(encoding="utf-8")
    except OSError:
        return SVG_ICONS[name]


def save_setting(key, value):
    """config.json の一部の設定だけを書き換える(他のキーは保持)。"""
    try:
        data = json.loads(CONFIG_PATH.read_text(encoding="utf-8"))
    except Exception:
        data = {}
    data[key] = value
    try:
        CONFIG_PATH.parent.mkdir(parents=True, exist_ok=True)
        CONFIG_PATH.write_text(json.dumps(data, ensure_ascii=False, indent=2), encoding="utf-8")
    except OSError:
        pass


def natkey(s):
    return [int(t) if t.isdigit() else t for t in re.split(r"(\d+)", s.casefold())]


def fmt_time(ts):
    try:
        return time.strftime("%Y/%m/%d %H:%M", time.localtime(ts)) if ts > 0 else "-"
    except (OverflowError, OSError, ValueError):
        return "-"


def run_gui():
    try:
        import tkinter as tk
        import tkinter.font as tkfont
        from tkinter import filedialog, ttk
    except ImportError:
        print("tkinter が見つかりません。python3-tk (Debian/Ubuntu) / python3-tkinter (Fedora) を入れるか --cli を使ってください。",
              file=sys.stderr)
        if shutil.which("notify-send"):
            os.system('notify-send "Walkman Transfer" "python3-tkinter が必要です"')
        sys.exit(1)

    cfg = load_config()
    mode0 = cfg.get("theme") if cfg.get("theme") in THEMES else "dark"
    COL.update(THEMES[mode0])
    C = COL

    class NavButton(tk.Label):
        def __init__(self, master, text, command):
            super().__init__(master, text=text, anchor="w", padx=18, pady=12, cursor="hand2")
            self.command, self.active = command, False
            self.fam = tkfont.nametofont("TkDefaultFont").actual()["family"]
            self.bind("<Button-1>", lambda e: self.command())
            self.bind("<Enter>", lambda e: self._paint(True))
            self.bind("<Leave>", lambda e: self._paint(False))
            self._paint(False)

        def set_active(self, v):
            self.active = v
            self._paint(False)

        def _paint(self, hover):
            bar = getattr(self, "bar", None)
            if self.active:
                self.config(bg=C["card"], fg=C["acc"], font=(self.fam, 11, "bold"))
            else:
                self.config(bg=C["btn_h"] if hover else C["side"], fg=C["fg"], font=(self.fam, 11))
            if bar is not None:
                bar.config(bg=C["acc"] if self.active else (C["btn_h"] if hover else C["side"]))

    class Switch(tk.Canvas):
        """GNOME 風のオン/オフスイッチ (BooleanVar と連動)"""
        W, H = 46, 26

        def __init__(self, master, variable, command=None, bgkey="card"):
            super().__init__(master, width=self.W, height=self.H, highlightthickness=0, bd=0, cursor="hand2")
            self.var, self.command, self.bgkey, self.hover = variable, command, bgkey, False
            self.bind("<Button-1>", self._click)
            self.bind("<Enter>", lambda e: self._set_hover(True))
            self.bind("<Leave>", lambda e: self._set_hover(False))
            self.var.trace_add("write", lambda *a: self.paint())
            self.paint()

        def _set_hover(self, v):
            self.hover = v
            self.paint()

        def _click(self, e=None):
            self.var.set(not self.var.get())
            if self.command:
                self.command()

        def _pill(self, x0, y0, x1, y1, **kw):
            r = (y1 - y0) / 2
            self.create_oval(x0, y0, x0 + 2 * r, y1, **kw)
            self.create_oval(x1 - 2 * r, y0, x1, y1, **kw)
            self.create_rectangle(x0 + r, y0, x1 - r, y1, **kw)

        def paint(self):
            self.delete("all")
            self.configure(bg=C[self.bgkey])
            on = bool(self.var.get())
            W, H = self.W, self.H
            edge = C["acc_h"] if on else (C["btn_bd_h"] if self.hover else C["btn_bd"])
            self._pill(1, 1, W - 1, H - 1, fill=edge, outline="")
            self._pill(2, 2, W - 2, H - 2, fill=(C["acc_h"] if self.hover else C["acc"]) if on else C["sw_off"], outline="")
            k = H - 8
            x = W - 4 - k if on else 4
            self.create_oval(x, 4, x + k, 4 + k, fill="#ffffff", outline=C["btn_bd"] if not on else "#ffffff")

    class Tracker:
        """バイト単位の進捗・速度・残り時間。UI更新は0.1秒に1回に間引く。"""
        def __init__(self, app, total):
            self.app, self.total, self.done = app, max(total, 1), 0
            self.t0 = self.last = time.monotonic()

        def add(self, n):
            self.done += n
            now = time.monotonic()
            if now - self.last >= 0.1 or self.done >= self.total:
                self.last = now
                el = max(now - self.t0, 1e-6)
                sp = self.done / el
                eta = (self.total - self.done) / sp if sp > 0 else 0
                txt = f"{fmt_size(self.done)} / {fmt_size(self.total)}  ·  {fmt_size(sp)}/s  ·  残り {fmt_eta(eta)}"
                self.app.post(self.app.set_progress, self.done, self.total, txt)

    class Ctx:
        """バックグラウンド処理に渡す、中止フラグと進捗通知のまとめ。"""
        def __init__(self, app, cancel, tracker):
            self.app, self.cancel, self.tr = app, cancel, tracker

        def bytes(self, n):
            if self.tr:
                self.tr.add(n)

        def step(self, i, n, text):
            self.app.post(self.app.set_progress, i, n, text)

    class App:
        def __init__(self, root):
            self.root = root
            self.q = queue.Queue()
            self.mode = mode0
            self.devices, self.manual, self.dev_sig = [], [], None
            self.sources = []
            self.reg = []
            self.icons = {}
            self.cancel = threading.Event()
            self.busy = False
            self.polling = False
            self.shown = False
            self.dev_state = "none"
            # ライブラリ(ファイルマネージャ)
            self.cur, self.hist, self.hidx = None, [None], 0
            self.roots, self.entries, self.ent_of = [], [], {}
            self.sort_key, self.sort_rev = "name", False
            self.search_mode = False
            self.load_gen, self.auto_enter, self.sel_after = 0, True, None
            self.clip = None
            self.profile = PROFILES["default"]
            self.drag, self.ghost, self.drop_iid = None, None, None
            self.crumb_paths = {}
            self._menu_t = 0.0
            self._pop_job = None
            self.verified = set()

            root.title(f"{APP_NAME} {VERSION}")
            root.geometry("1140x760")
            root.minsize(960, 680)
            self.dev_cheap, self.dev_full_t = None, 0.0
            tlog("setup_theme 開始")
            self.fam = self.setup_theme()
            tlog("setup_theme 完了 / make_icons")
            self.make_icons()
            self.build()
            tlog("画面の組み立て完了")
            self.set_theme(self.mode, save=False)
            tlog("テーマ適用完了")
            self.poll_queue()
            # デバイス検出は画面が出てから(起動を待たせない)
            self.root.after(200, lambda: self.poll_devices(force=True))
            # 切替時に待たないよう、もう一方のテーマのアイコンは表示後の空き時間に用意
            self.root.after(1500, lambda: (self.theme_icon("sun", THEMES["dark"]["icon"]),
                                           self.theme_icon("moon", THEMES["light"]["icon"])))

        # ------------------------------------------------------------ テーマ
        def rw(self, w, **kw):
            """色キーで指定した素のtkウィジェットを登録(テーマ切替時に再適用)。"""
            self.reg.append((w, kw))
            self._apply(w, kw)
            return w

        @staticmethod
        def _apply(w, kw):
            try:
                w.configure(**{k: C[v] for k, v in kw.items()})
            except tk.TclError:
                pass

        def setup_theme(self):
            r = self.root
            fam = getattr(self, "fam", None) or cfg.get("ui_font")
            if not fam:
                fams = set(tkfont.families(r))   # 初回だけフォント一覧を調べ、結果を保存する
                fam = next(
                (f for f in ("Noto Sans CJK JP", "Noto Sans JP", "Source Han Sans", "IPAexGothic", "IPAGothic",
                             "Meiryo UI", "Yu Gothic UI", "Ubuntu", "Cantarell", "DejaVu Sans") if f in fams),
                tkfont.nametofont("TkDefaultFont").actual()["family"])
                cfg["ui_font"] = fam
                save_setting("ui_font", fam)
            for n in ("TkDefaultFont", "TkTextFont", "TkMenuFont", "TkHeadingFont", "TkCaptionFont", "TkTooltipFont"):
                try:
                    tkfont.nametofont(n).configure(family=fam, size=10)
                except tk.TclError:
                    pass
            # ttk の見出し等のフォント指定が効くよう、"*Font" は tk の素のウィジェットだけに限定する
            for cls in ("Label", "Text", "Listbox", "Menu", "Entry", "Button", "Checkbutton", "Radiobutton"):
                r.option_add(f"*{cls}.Font", (fam, 10))
            r.configure(bg=C["bg"])
            s = ttk.Style(r)
            s.theme_use("clam")
            s.configure(".", background=C["bg"], foreground=C["fg"], fieldbackground=C["card2"],
                        bordercolor=C["line"], lightcolor=C["bg"], darkcolor=C["bg"],
                        troughcolor=C["card2"], focuscolor=C["bg"], font=(fam, 10))
            s.configure("TFrame", background=C["bg"])
            s.configure("Card.TFrame", background=C["card"])
            s.configure("Side.TFrame", background=C["side"])
            s.configure("TLabel", background=C["bg"], foreground=C["fg"])
            s.configure("Card.TLabel", background=C["card"], foreground=C["fg"])
            s.configure("CardTitle.TLabel", background=C["card"], foreground=C["fg"], font=(fam, 12, "bold"))
            s.configure("Mute.TLabel", foreground=C["mute"])
            s.configure("CardMute.TLabel", background=C["card"], foreground=C["mute"])
            s.configure("Side.TLabel", background=C["side"], foreground=C["fg"])
            s.configure("SideMute.TLabel", background=C["side"], foreground=C["mute"])
            s.configure("Title.TLabel", font=(fam, 17, "bold"))
            s.configure("Brand.TLabel", background=C["side"], foreground=C["acc"], font=(fam, 14, "bold"))
            s.configure("Stat.TLabel", foreground=C["mute"], font=(fam, 10))

            def btn(name, bg, fg, active, pad=(16, 8), bd=None, bd_h=None):
                bd, bd_h = bd or C["btn_bd"], bd_h or C["btn_bd_h"]
                s.configure(name, background=bg, foreground=fg, borderwidth=1, relief="solid",
                            bordercolor=bd, lightcolor=bg, darkcolor=bg,
                            padding=pad, focusthickness=0, focuscolor=bg)
                s.map(name, background=[("disabled", C["btn_dis"]), ("pressed", active), ("active", active)],
                      lightcolor=[("disabled", C["btn_dis"]), ("pressed", active), ("active", active)],
                      darkcolor=[("disabled", C["btn_dis"]), ("pressed", active), ("active", active)],
                      bordercolor=[("disabled", C["bd_dis"]), ("active", bd_h), ("focus", C["acc"])],
                      foreground=[("disabled", C["dis"])])
            btn("TButton", C["btn"], C["fg"], C["btn_h"])
            btn("Tool.TButton", C["btn"], C["fg"], C["btn_h"], pad=(7, 5))
            btn("Accent.TButton", C["acc"], C["acc_fg"], C["acc_h"], pad=(20, 9), bd="#d9620c", bd_h="#b8500a")
            s.configure("Accent.TButton", font=(fam, 11, "bold"))
            btn("Danger.TButton", C["danger_bg"], C["danger_fg"], C["danger"], bd=C["danger"], bd_h=C["danger"])
            s.map("Danger.TButton", foreground=[("disabled", C["dis"]), ("active", "#ffffff")])
            btn("ToolDanger.TButton", C["danger_bg"], C["danger_fg"], C["danger"], pad=(7, 5), bd=C["danger"], bd_h=C["danger"])
            s.map("ToolDanger.TButton", foreground=[("disabled", C["dis"]), ("active", "#ffffff")])
            s.configure("Head.TFrame", background=C["head"])
            s.configure("HeadTitle.TLabel", background=C["head"], foreground=C["fg"], font=(fam, 11, "bold"))
            s.configure("Group.TLabel", foreground=C["fg"], font=(fam, 11, "bold"))
            s.configure("RowTitle.TLabel", background=C["card"], foreground=C["fg"], font=(fam, 10))
            s.configure("RowSub.TLabel", background=C["card"], foreground=C["mute"], font=(fam, 9))
            s.configure("Hint.TLabel", foreground=C["mute"], font=(fam, 9))

            for nm, bgc in (("TCheckbutton", C["bg"]), ("Card.TCheckbutton", C["card"])):
                s.configure(nm, background=bgc, foreground=C["fg"], padding=4, indicatorbackground=C["card"])
                s.map(nm, background=[("active", bgc)],
                      indicatorbackground=[("selected", C["acc"]), ("!selected", C["card"])],
                      indicatorforeground=[("selected", C["acc_fg"]), ("!selected", C["card"])],
                      bordercolor=[("!selected", C["mute"])])

            s.configure("TEntry", fieldbackground=C["btn"], foreground=C["fg"], insertcolor=C["fg"],
                        bordercolor=C["btn_bd"], lightcolor=C["btn"], darkcolor=C["btn"], padding=7)
            s.map("TEntry", bordercolor=[("focus", C["acc"]), ("hover", C["btn_bd_h"])],
                  lightcolor=[("focus", C["acc"])])
            s.configure("TCombobox", fieldbackground=C["btn"], background=C["btn"], foreground=C["fg"],
                        arrowcolor=C["fg"], bordercolor=C["btn_bd"], lightcolor=C["btn"], darkcolor=C["btn"],
                        padding=6, arrowsize=14, selectbackground=C["btn"], selectforeground=C["fg"])
            s.map("TCombobox", fieldbackground=[("readonly", C["btn"]), ("disabled", C["card2"])],
                  foreground=[("disabled", C["dis"]), ("readonly", C["fg"])],
                  bordercolor=[("disabled", C["line"]), ("focus", C["acc"]), ("hover", C["btn_bd_h"])],
                  background=[("active", C["btn_h"])], arrowcolor=[("disabled", C["dis"])])

            s.configure("Treeview", background=C["card"], fieldbackground=C["card"], foreground=C["fg"],
                        rowheight=32, borderwidth=0, relief="flat")
            s.map("Treeview", background=[("selected", C["sel"])], foreground=[("selected", C["sel_fg"])])
            s.layout("Treeview", [("Treeview.treearea", {"sticky": "nswe"})])
            # 行ごとの区切り線: 行の下端に 1px の線を描く画像要素を敷く
            if getattr(self, "_rowsep", None) is None:
                self._rowsep = tk.PhotoImage(master=r, width=8, height=1)
                s.element_create("Rowsep.line", "image", self._rowsep, sticky="ew")
            self._rowsep.put(C["sep"], to=(0, 0, 8, 1))
            s.layout("Treeview.Row", [("Rowsep.line", {"side": "bottom", "sticky": "ew"}),
                                      ("Treeitem.row", {"sticky": "nswe"})])
            s.configure("Treeview.Heading", background=C["card2"], foreground=C["fg"], relief="flat",
                        borderwidth=0, padding=(10, 8), font=(fam, 9, "bold"))
            s.map("Treeview.Heading", background=[("active", C["btn_h"])])
            for o, el in (("Vertical", "ns"), ("Horizontal", "ew")):
                s.layout(f"{o}.TScrollbar", [(f"{o}.Scrollbar.trough", {"sticky": el, "children": [
                    (f"{o}.Scrollbar.thumb", {"expand": "1", "sticky": "nswe"})]})])
            s.configure("TScrollbar", background=C["btn_bd"], troughcolor=C["card"], bordercolor=C["card"],
                        lightcolor=C["btn_bd"], darkcolor=C["btn_bd"], gripcount=0, relief="flat", width=10)
            s.map("TScrollbar", background=[("active", C["btn_bd_h"])])
            s.configure("Horizontal.TProgressbar", troughcolor=C["card2"], background=C["acc"],
                        bordercolor=C["btn_bd"], lightcolor=C["acc"], darkcolor=C["acc"], thickness=9)
            s.configure("Usage.Horizontal.TProgressbar", troughcolor=C["card2"], background=C["acc"],
                        bordercolor=C["btn_bd"], lightcolor=C["acc"], darkcolor=C["acc"], thickness=7)
            return fam

        def make_icons(self):
            """ファイルの種類別アイコンを小さなビットマップで描く(外部画像不要)。"""
            old = getattr(self, "icons", None) or {}

            def new(draw, key=None):
                # 既存の画像に描き直す → ツリーの行を作り直さなくても一斉に色が変わる
                img = old.get(key) or tk.PhotoImage(master=self.root, width=18, height=18)
                img.blank()
                draw(img.put)
                return img

            def folder(p):
                p("#d99a1a", to=(1, 3, 8, 5)); p("#f2b233", to=(1, 5, 17, 15)); p("#ffd166", to=(1, 5, 17, 6))

            def audio(p):
                p(C["acc"], to=(2, 2, 16, 16)); p("#ffffff", to=(9, 5, 11, 12)); p("#ffffff", to=(6, 11, 10, 14))
                p("#ffffff", to=(10, 5, 13, 7))

            def video(p):
                p("#4c8dff", to=(2, 3, 16, 15))
                for y in range(5, 14):
                    p("#ffffff", to=(7, y, 7 + min(y - 5, 13 - y) + 1, y + 1))

            def image(p):
                p("#3fb950", to=(2, 3, 16, 15)); p("#ffffff", to=(11, 5, 13, 7))
                for y in range(8, 12):
                    p("#ffffff", to=(8 - (y - 8), y, 9 + (y - 8), y + 1))
                p("#ffffff", to=(4, 12, 14, 13))

            def plain(p):
                p(C["mute"], to=(3, 1, 15, 17)); p(C["card"], to=(4, 2, 14, 16))
                p(C["mute"], to=(6, 6, 12, 7)); p(C["mute"], to=(6, 9, 12, 10)); p(C["mute"], to=(6, 12, 10, 13))
            self.icons = {"dir": new(folder, "dir"), "audio": new(audio, "audio"), "video": new(video, "video"),
                          "image": new(image, "image"), "lyric": new(plain, "lyric"), "file": new(plain, "file")}

        def set_theme(self, mode, save=True):
            """テーマ切替。途中の描き換えが見えないよう、新しい背景色の幕で覆ってから
            全部を一度に変え、描画が終わってから幕を外して一斉に表示する。"""
            cover = None
            if getattr(self, "shown", False):
                cover = tk.Frame(self.root, bg=THEMES[mode]["bg"], bd=0, highlightthickness=0)
                cover.place(x=0, y=0, relwidth=1, relheight=1)
                cover.lift()
                self.root.update_idletasks()
            try:
                self._set_theme(mode, save)
            finally:
                if cover is not None:
                    self.root.update_idletasks()      # 幕の下で全ウィジェットの再描画を済ませる
                    cover.destroy()
                    self.root.update_idletasks()

        def _set_theme(self, mode, save=True):
            self.mode = mode
            C.update(THEMES[mode])
            self.setup_theme()
            self.make_icons()
            for w, kw in self.reg:
                self._apply(w, kw)
            for b in self.nav.values():
                b._paint(False)
            for sw in self.switches:
                sw.paint()
            self.paint_theme_btn(False)
            self.logbox.tag_config("err", foreground=C["err"])
            self.logbox.tag_config("ok", foreground=C["ok"])
            self.style_tree()
            self.style_conv_tree()
            self.paint_dev_card()
            self.render_crumbs()
            for cb in (self.combo, getattr(self, "cb_layout", None), getattr(self, "cb_order", None),
                       getattr(self, "cb_cfmt", None), getattr(self, "cb_cbr", None), getattr(self, "cb_cout", None)):
                if cb is None:
                    continue
                try:   # コンボボックスの候補リストは作成済みなので直接色を変える
                    pd = self.root.tk.call("ttk::combobox::PopdownWindow", str(cb))
                    self.root.tk.call(f"{pd}.f.l", "configure", "-background", C["card2"], "-foreground", C["fg"],
                                      "-selectbackground", C["acc"], "-selectforeground", C["acc_fg"])
                except tk.TclError:
                    pass
            if save:
                save_setting("theme", mode)

        def theme_icon(self, name, color=None):
            """SVG を Tk の画像にする: Tk 8.7+/tksvg → rsvg-convert → 同梱 PNG の順に試す"""
            color = color or C["icon"]
            key = (name, color)
            if key in self.svg_cache:
                return self.svg_cache[key]
            svg = svg_source(name).replace("currentColor", color).replace("COLOR", color)
            img = None
            try:
                img = tk.PhotoImage(master=self.root, data=svg, format="svg -scaletoheight 20")
            except tk.TclError:
                img = None
            if img is None and shutil.which("rsvg-convert"):
                try:
                    import base64
                    import subprocess
                    png = subprocess.run(["rsvg-convert", "-w", "20", "-h", "20"], input=svg.encode("utf-8"),
                                         stdout=subprocess.PIPE, stderr=subprocess.DEVNULL, timeout=5).stdout
                    if png:
                        img = tk.PhotoImage(master=self.root, data=base64.b64encode(png).decode("ascii"))
                except Exception:  # noqa: BLE001
                    img = None
            if img is None and key in SVG_FALLBACK_PNG:
                try:
                    img = tk.PhotoImage(master=self.root, data=SVG_FALLBACK_PNG[key])
                except tk.TclError:
                    img = None
            self.svg_cache[key] = img
            return img

        def paint_theme_btn(self, hover):
            b = self.theme_btn
            img = self.theme_icon("sun" if self.mode == "dark" else "moon")
            bg = C["btn_h"] if hover else C["head"]
            if img is not None:
                b.config(image=img, text="", bg=bg)
            else:
                b.config(image="", text="☀" if self.mode == "dark" else "☾", fg=C["icon"], bg=bg)
            b.master.config(bg=bg)
            b.master.master.config(bg=C["btn_bd_h"] if hover else C["head"])
            self.theme_tip.config(text=("ライトモードにする" if self.mode == "dark" else "ダークモードにする") if hover else "")

        def toggle_theme(self):
            self.set_theme("light" if self.mode == "dark" else "dark")

        def style_tree(self):
            t = self.tree
            t.tag_configure("dir", foreground=C["fg"])
            t.tag_configure("file", foreground=C["file_fg"])
            t.tag_configure("cut", foreground=C["dis"])
            t.tag_configure("drop", background=C["drop"])

        # ------------------------------------------------------------ レイアウト
        def build(self):
            r = self.root
            r.columnconfigure(1, weight=1)
            r.rowconfigure(2, weight=1)
            self.switches = []
            self.svg_cache = {}

            # 上部バー (GNOME 風: 少し灰色・フラット・下に 1px の線)
            head = ttk.Frame(r, style="Head.TFrame", height=46)
            head.grid(row=0, column=0, columnspan=3, sticky="ew")
            head.grid_propagate(False)
            head.columnconfigure(1, weight=1)
            head.rowconfigure(0, weight=1)
            self.head_title = ttk.Label(head, text=APP_NAME, style="HeadTitle.TLabel")
            self.head_title.grid(row=0, column=1)
            self.theme_tip = self.rw(tk.Label(head, text="", font=(self.fam, 9)), bg="head", fg="mute")
            self.theme_tip.grid(row=0, column=2, sticky="e", padx=(0, 6))
            ring = tk.Frame(head, padx=1, pady=1)
            ring.grid(row=0, column=3, padx=(0, 10))
            box = tk.Frame(ring, width=34, height=30)
            box.pack()
            box.pack_propagate(False)
            self.theme_btn = tk.Label(box, cursor="hand2", bd=0, font=(self.fam, 14))
            self.theme_btn.pack(fill="both", expand=True)
            for w in (self.theme_btn,):
                w.bind("<Button-1>", lambda e: self.toggle_theme())
                w.bind("<Enter>", lambda e: self.paint_theme_btn(True))
                w.bind("<Leave>", lambda e: self.paint_theme_btn(False))
            self.rw(tk.Frame(r, height=1), bg="line").grid(row=1, column=0, columnspan=3, sticky="ew")

            side = ttk.Frame(r, style="Side.TFrame", width=220)
            side.grid(row=2, column=0, sticky="ns")
            side.grid_propagate(False)
            side.columnconfigure(0, weight=1)
            side.rowconfigure(10, weight=1)
            ttk.Label(side, text="WALKMAN", style="Brand.TLabel").grid(row=0, column=0, sticky="w", padx=20, pady=(22, 0))
            ttk.Label(side, text=f"Transfer  v{VERSION}", style="SideMute.TLabel").grid(row=1, column=0, sticky="w", padx=20, pady=(0, 22))
            self.nav = {}
            navbox = self.rw(tk.Frame(side, padx=1, pady=1), bg="frame")
            navbox.grid(row=2, column=0, sticky="ew", padx=12)
            navbox.columnconfigure(1, weight=1)
            for i, (key, label) in enumerate((("transfer", "転送"), ("library", "ライブラリ"), ("convert", "変換"))):
                if i:
                    self.rw(tk.Frame(navbox, height=1), bg="sep").grid(row=2 * i - 1, column=0, columnspan=2, sticky="ew")
                b = NavButton(navbox, label, lambda k=key: self.show(k))
                b.bar = tk.Frame(navbox, width=4)
                b.bar.grid(row=2 * i, column=0, sticky="ns")
                b.grid(row=2 * i, column=1, sticky="ew")
                self.nav[key] = b

            card = self.rw(tk.Frame(side, padx=12, pady=10, highlightthickness=1), bg="card",
                           highlightbackground="frame", highlightcolor="frame")
            card.grid(row=12, column=0, sticky="ew", padx=12, pady=14)
            card.columnconfigure(0, weight=1)
            self.dev_dot = self.rw(tk.Label(card, text="● 未接続", anchor="w", font=(self.fam, 10, "bold")), bg="card")
            self.dev_dot.grid(row=0, column=0, sticky="ew")
            self.dev_name = ttk.Label(card, text="", style="CardMute.TLabel", wraplength=170, justify="left")
            self.dev_name.grid(row=1, column=0, sticky="ew", pady=(2, 6))
            self.usage_bar = ttk.Progressbar(card, style="Usage.Horizontal.TProgressbar", maximum=100)
            self.usage_bar.grid(row=2, column=0, sticky="ew")
            self.usage_lbl = ttk.Label(card, text="", style="CardMute.TLabel")
            self.usage_lbl.grid(row=3, column=0, sticky="w", pady=(4, 0))

            self.rw(tk.Frame(r, width=1), bg="line").grid(row=2, column=1, sticky="ns")
            right = ttk.Frame(r)
            right.grid(row=2, column=2, sticky="nsew")
            r.columnconfigure(1, weight=0)
            r.columnconfigure(2, weight=1)
            right.columnconfigure(0, weight=1)
            right.rowconfigure(1, weight=1)

            top = ttk.Frame(right, padding=(24, 18, 24, 6))
            top.grid(row=0, column=0, sticky="ew")
            top.columnconfigure(1, weight=1)
            ttk.Label(top, text="デバイス", font=(self.fam, 10, "bold")).grid(row=0, column=0, padx=(0, 10))
            self.dev_var = tk.StringVar()
            self.combo = ttk.Combobox(top, textvariable=self.dev_var, state="readonly")
            self.combo.grid(row=0, column=1, sticky="ew")
            self.combo.bind("<<ComboboxSelected>>", lambda e: self.on_device_changed())
            ttk.Button(top, text="再検出", command=self.force_refresh).grid(row=0, column=2, padx=(10, 0))
            ttk.Button(top, text="フォルダ指定…", command=self.choose_dest).grid(row=0, column=3, padx=(6, 0))

            self.pages = ttk.Frame(right)
            self.pages.grid(row=1, column=0, sticky="nsew")
            self.pages.columnconfigure(0, weight=1)
            self.pages.rowconfigure(0, weight=1)
            self.page = {"transfer": self.build_transfer(), "library": self.build_library(),
                         "convert": self.build_convert()}
            for p in self.page.values():
                p.grid(row=0, column=0, sticky="nsew")

            bot = ttk.Frame(right, padding=(24, 8, 24, 16))
            bot.grid(row=2, column=0, sticky="ew")
            bot.columnconfigure(0, weight=1)
            self.status_lbl = ttk.Label(bot, text="待機中", style="Mute.TLabel")
            self.status_lbl.grid(row=0, column=0, sticky="w")
            self.stop_btn = ttk.Button(bot, text="中止", command=self.cancel.set, state="disabled")
            self.stop_btn.grid(row=0, column=1, rowspan=2, padx=(12, 0))
            self.bar = ttk.Progressbar(bot, style="Horizontal.TProgressbar", maximum=1)
            self.bar.grid(row=1, column=0, sticky="ew", pady=(6, 0))
            self.show("transfer")

        PAGE_TITLES = {"transfer": "PC から Walkman へ転送", "library": "Walkman のライブラリ",
                       "convert": "動画から音声を取り出す"}

        def page_header(self, parent, title, desc):
            """ページ名は上部バーに出すので、ここは説明文だけ"""
            f = ttk.Frame(parent)
            ttk.Label(f, text=desc, style="Mute.TLabel").pack(anchor="w")
            return f

        # ---- 設定項目 (枠・左の色帯・行ごとの区切り線)
        def pref_group(self, parent, title, band, col):
            wrap = ttk.Frame(parent)
            wrap.grid(row=0, column=col, sticky="nsew", padx=(0, 12) if col == 0 else (0, 0))
            wrap.columnconfigure(0, weight=1)
            t = ttk.Frame(wrap)
            t.grid(row=0, column=0, sticky="w", pady=(0, 6))
            self.rw(tk.Frame(t, width=10, height=10), bg=band).pack(side="left", padx=(0, 7))
            ttk.Label(t, text=title, style="Group.TLabel").pack(side="left")
            box = self.rw(tk.Frame(wrap, highlightthickness=1, bd=0), bg="card",
                          highlightbackground="frame", highlightcolor="frame")
            box.grid(row=1, column=0, sticky="nsew")
            wrap.rowconfigure(1, weight=1)
            box.columnconfigure(1, weight=1)
            self.rw(tk.Frame(box, width=4), bg=band).grid(row=0, column=0, rowspan=99, sticky="ns")
            box.n = 0
            return box

        def _pref_row(self, box, title, sub):
            if box.n:
                self.rw(tk.Frame(box, height=1), bg="sep").grid(row=2 * box.n - 1, column=1, sticky="ew")
            row = ttk.Frame(box, style="Card.TFrame", padding=(12, 5, 12, 5))
            row.grid(row=2 * box.n, column=1, sticky="ew")
            row.columnconfigure(0, weight=1)
            ttk.Label(row, text=title, style="RowTitle.TLabel").grid(row=0, column=0, sticky="w")
            if sub:
                ttk.Label(row, text=sub, style="RowSub.TLabel").grid(row=1, column=0, sticky="w")
            box.n += 1
            return row

        def pref_switch(self, box, title, sub, var, command=None):
            row = self._pref_row(box, title, sub)
            sw = Switch(row, var, command)
            sw.grid(row=0, column=1, rowspan=2, sticky="e", padx=(10, 0))
            self.switches.append(sw)
            for w in row.winfo_children():      # 行のどこを押しても切り替わる
                if w is not sw:
                    w.bind("<Button-1>", sw._click)
            row.bind("<Button-1>", sw._click)
            return sw

        def pref_combo(self, box, title, var, values, width):
            row = self._pref_row(box, title, None)
            cb = ttk.Combobox(row, textvariable=var, state="readonly", width=width, values=values)
            cb.grid(row=0, column=1, sticky="e", padx=(10, 0))
            return cb

        # ---- 転送ページ
        def build_transfer(self):
            p = ttk.Frame(self.pages, padding=(24, 10, 24, 0))
            p.columnconfigure(0, weight=1)
            p.rowconfigure(4, weight=1, minsize=150)
            self.page_header(p, "PC から Walkman へ転送", "フォルダやファイルを追加して「転送開始」を押します。").grid(row=0, column=0, sticky="w")
            self.v_audio, self.v_video, self.v_image = tk.BooleanVar(value=True), tk.BooleanVar(), tk.BooleanVar()
            self.v_skip = tk.BooleanVar(value=True)
            lay0 = cfg.get("layout") if cfg.get("layout") in LAYOUTS else "tags"
            ord0 = cfg.get("artist_tag") if cfg.get("artist_tag") in ARTIST_ORDERS else "artist"
            self.v_layout = tk.StringVar(value=LAYOUT_LABELS[lay0])
            self.v_order = tk.StringVar(value=ARTIST_LABELS[ord0])

            groups = ttk.Frame(p)
            groups.grid(row=1, column=0, sticky="ew", pady=(12, 0))
            groups.columnconfigure(0, weight=2, uniform="g")
            groups.columnconfigure(1, weight=3, uniform="g")
            g1 = self.pref_group(groups, "転送するファイル", "acc", 0)
            self.pref_switch(g1, "音声", "MP3・FLAC・WAV など + 歌詞 (.lrc)", self.v_audio, self.update_summary)
            self.pref_switch(g1, "動画  (Android 機のみ)", None, self.v_video, self.update_summary)
            self.pref_switch(g1, "画像  (Android 機のみ)", None, self.v_image, self.update_summary)
            g2 = self.pref_group(groups, "保存のしかた", "band2", 1)
            self.pref_switch(g2, "同じサイズのファイルは省略", "転送済みの曲を飛ばします", self.v_skip)
            self.cb_layout = self.pref_combo(g2, "フォルダ構成", self.v_layout, [LAYOUT_LABELS[k] for k in LAYOUTS], 30)
            self.cb_order = self.pref_combo(g2, "フォルダ名の基準", self.v_order, [ARTIST_LABELS[k] for k in ARTIST_ORDERS], 16)
            self.lay_hint = ttk.Label(p, style="Hint.TLabel")
            self.lay_hint.grid(row=3, column=0, sticky="w", pady=(6, 8))
            for cb in (self.cb_layout, self.cb_order):
                cb.bind("<<ComboboxSelected>>", lambda e: self.on_layout_changed())
            self.on_layout_changed(save=False)

            card = self.rw(tk.Frame(p, highlightthickness=1, padx=1, pady=1), bg="card",
                           highlightbackground="frame", highlightcolor="frame")
            card.grid(row=4, column=0, sticky="nsew")
            card.columnconfigure(0, weight=1)
            card.rowconfigure(0, weight=1)
            tb = ttk.Frame(card, style="Card.TFrame", padding=(10, 8))
            tb.grid(row=0, column=0, columnspan=2, sticky="ew")
            ttk.Label(tb, text="転送する項目", style="RowTitle.TLabel", font=(self.fam, 10, "bold")).pack(side="left", padx=(2, 12))
            for text, cmd, st in (("＋ フォルダ追加", self.add_folder, "Tool.TButton"), ("＋ ファイル追加", self.add_files, "Tool.TButton"),
                                  ("選択を削除", self.remove_src, "Tool.TButton"), ("クリア", self.clear_src, "ToolDanger.TButton")):
                ttk.Button(tb, text=text, command=cmd, style=st).pack(side="left", padx=(0, 6))
            self.rw(tk.Frame(card, height=1), bg="frame").grid(row=1, column=0, columnspan=2, sticky="ew")
            card.rowconfigure(0, weight=0)
            card.rowconfigure(2, weight=1)
            self.src_list = ttk.Treeview(card, columns=(), show="tree", selectmode="extended")
            self.src_list.column("#0", stretch=True)
            self.src_list.grid(row=2, column=0, sticky="nsew")
            sb = ttk.Scrollbar(card, command=self.src_list.yview)
            sb.grid(row=2, column=1, sticky="ns")
            self.src_list.config(yscrollcommand=sb.set)
            self.src_list.bind("<Delete>", lambda e: self.remove_src())
            self.src_empty = self.rw(tk.Label(card, text="ここにフォルダ/ファイルを追加してください\n(上の「＋ フォルダ追加」から)",
                                              justify="center"), bg="card", fg="mute")
            self.src_empty.place(relx=0.5, rely=0.6, anchor="center")
            foot = ttk.Frame(p)
            foot.grid(row=5, column=0, sticky="ew", pady=(10, 0))
            foot.columnconfigure(0, weight=1)
            self.summary = ttk.Label(foot, text="", font=(self.fam, 10, "bold"))
            self.summary.grid(row=0, column=0, sticky="w")
            self.go_btn = ttk.Button(foot, text="転送開始", style="Accent.TButton", command=self.start_transfer)
            self.go_btn.grid(row=0, column=1)
            self.logbox = self.rw(tk.Text(p, height=3, bd=0, highlightthickness=1, state="disabled",
                                          font=(self.fam, 9), padx=10, pady=6, wrap="word"), bg="card", fg="mute",
                                  highlightbackground="frame", highlightcolor="frame")
            self.logbox.grid(row=6, column=0, sticky="ew", pady=(10, 0))
            return p

        # ---- 変換ページ (動画 → 音声。GTK 版と同じ処理を簡易な画面で)
        def build_convert(self):
            p = ttk.Frame(self.pages, padding=(24, 10, 24, 0))
            p.columnconfigure(0, weight=1)
            p.rowconfigure(4, weight=1, minsize=60)
            self.conv_tools = ffmpeg_tools()
            self.conv_items = []
            self.page_header(p, "動画から音声を取り出す", "動画ファイルから音声だけを取り出します。ファイルを追加して「変換開始」を押します。").grid(row=0, column=0, sticky="w")
            if not self.conv_tools:
                nf = ttk.Frame(p)
                nf.grid(row=1, column=0, sticky="ew", pady=(12, 0))
                nf.columnconfigure(0, weight=1)
                g0 = self.pref_group(nf, "ffmpeg が見つかりません", "warn", 0)
                g0.master.grid_configure(padx=0)
                row = self._pref_row(g0, "変換にはシステムの ffmpeg / ffprobe が必要です。次のコマンドでインストールしてから、アプリを起動し直してください。", None)
                ttk.Label(row, text=FFMPEG_INSTALL, style="RowSub.TLabel", font=("monospace", 9), justify="left").grid(
                    row=1, column=0, sticky="w", pady=(4, 0))
            fmt0 = cfg.get("convert_format") if cfg.get("convert_format") in CONVERT_FORMATS else "mp3"
            br0 = cfg.get("convert_bitrate") if cfg.get("convert_bitrate") in CONVERT_BITRATES else CONVERT_DEFAULT_BITRATE
            self.conv_out_dir = cfg.get("convert_out_dir") or ""
            self.v_cfmt = tk.StringVar(value=CONVERT_LABELS[fmt0])
            self.v_cbr = tk.StringVar(value=f"{br0} kbps")
            self.v_cout = tk.StringVar(value="指定したフォルダ" if cfg.get("convert_out_mode") == "dir" and self.conv_out_dir
                                       else "動画と同じフォルダ")
            self.v_clib = tk.BooleanVar(value=cfg.get("convert_add_library", True) is not False)
            self.v_cq = tk.BooleanVar(value=bool(cfg.get("convert_add_queue", False)))
            groups = ttk.Frame(p)
            groups.grid(row=2, column=0, sticky="ew", pady=(12, 0))
            groups.columnconfigure(0, weight=2, uniform="g")
            groups.columnconfigure(1, weight=3, uniform="g")
            g1 = self.pref_group(groups, "出力形式", "acc", 0)
            self.cb_cfmt = self.pref_combo(g1, "形式", self.v_cfmt, [CONVERT_LABELS[k] for k in CONVERT_FORMATS], 24)
            self.cb_cbr = self.pref_combo(g1, "ビットレート", self.v_cbr, [f"{b} kbps" for b in CONVERT_BITRATES], 10)
            self.conv_br_row = self.cb_cbr.master
            self.conv_br_sep = g1.grid_slaves(row=1, column=1)
            g2 = self.pref_group(groups, "保存先と追加", "band2", 1)
            row = self._pref_row(g2, "保存先", " ")
            self.conv_out_sub = row.grid_slaves(row=1, column=0)[0]
            cb = ttk.Combobox(row, textvariable=self.v_cout, state="readonly", width=16,
                              values=["動画と同じフォルダ", "指定したフォルダ"])
            cb.grid(row=0, column=1, rowspan=2, sticky="e", padx=(10, 0))
            self.cb_cout = cb
            ttk.Button(row, text="選択…", style="Tool.TButton", command=self.choose_conv_dir).grid(
                row=0, column=2, rowspan=2, padx=(6, 0))
            self.pref_switch(g2, "変換後ライブラリに追加", "Walkman のライブラリで開いているフォルダ(未表示なら MUSIC)へコピー",
                             self.v_clib, lambda: save_setting("convert_add_library", bool(self.v_clib.get())))
            self.pref_switch(g2, "変換後 転送リストに追加", "「転送」ページの転送する項目に追加します",
                             self.v_cq, lambda: save_setting("convert_add_queue", bool(self.v_cq.get())))
            self.conv_hint = ttk.Label(p, style="Hint.TLabel", wraplength=820, justify="left")
            self.conv_hint.grid(row=3, column=0, sticky="w", pady=(6, 8))
            self.cb_cfmt.bind("<<ComboboxSelected>>", lambda e: self.on_conv_fmt_changed())
            self.cb_cbr.bind("<<ComboboxSelected>>", lambda e: self.on_conv_fmt_changed())
            cb.bind("<<ComboboxSelected>>", lambda e: self.on_conv_out_changed())
            self.on_conv_fmt_changed(save=False)
            self.on_conv_out_changed(save=False)
            if not self.conv_tools:       # tkinter 版は画面が狭いので、ffmpeg が無いときは設定を隠してお知らせだけ
                groups.grid_remove()
                self.conv_hint.grid_remove()

            card = self.rw(tk.Frame(p, highlightthickness=1, padx=1, pady=1), bg="card",
                           highlightbackground="frame", highlightcolor="frame")
            card.grid(row=4, column=0, sticky="nsew")
            card.columnconfigure(0, weight=1)
            card.rowconfigure(2, weight=1)
            tb = ttk.Frame(card, style="Card.TFrame", padding=(10, 8))
            tb.grid(row=0, column=0, columnspan=2, sticky="ew")
            ttk.Label(tb, text="変換する動画", style="RowTitle.TLabel", font=(self.fam, 10, "bold")).pack(side="left", padx=(2, 12))
            for text, cmd, st in (("＋ ファイル追加", self.add_conv_files, "Tool.TButton"),
                                  ("選択を削除", self.remove_conv, "Tool.TButton"),
                                  ("すべてクリア", self.clear_conv, "ToolDanger.TButton")):
                ttk.Button(tb, text=text, command=cmd, style=st).pack(side="left", padx=(0, 6))
            self.rw(tk.Frame(card, height=1), bg="frame").grid(row=1, column=0, columnspan=2, sticky="ew")
            t = ttk.Treeview(card, columns=("dur", "st"), show="tree headings", selectmode="extended", height=3)
            t.heading("#0", text="ファイル名", anchor="w")
            t.heading("dur", text="長さ", anchor="w")
            t.heading("st", text="状態", anchor="w")
            t.column("#0", stretch=True)
            t.column("dur", width=80, stretch=False)
            t.column("st", width=120, stretch=False)
            t.grid(row=2, column=0, sticky="nsew")
            sb = ttk.Scrollbar(card, command=t.yview)
            sb.grid(row=2, column=1, sticky="ns")
            t.config(yscrollcommand=sb.set)
            t.bind("<Delete>", lambda e: self.remove_conv())
            self.conv_tree = t
            self.style_conv_tree()
            foot = ttk.Frame(p)
            foot.grid(row=5, column=0, sticky="ew", pady=(10, 12))
            foot.columnconfigure(0, weight=1)
            self.conv_summary = ttk.Label(foot, text="", font=(self.fam, 10, "bold"))
            self.conv_summary.grid(row=0, column=0, sticky="w")
            self.conv_btn = ttk.Button(foot, text="変換開始", style="Accent.TButton", command=self.start_convert,
                                       state="normal" if self.conv_tools else "disabled")
            self.conv_btn.grid(row=0, column=1)
            return p

        def style_conv_tree(self):
            t = getattr(self, "conv_tree", None)
            if t is None:
                return
            for tag, key in (("wait", "mute"), ("run", "acc"), ("ok", "ok"), ("fail", "err"), ("skip", "warn")):
                t.tag_configure(tag, foreground=C[key])

        def conv_fmt(self):
            lab = {v: k for k, v in CONVERT_LABELS.items()}
            return lab.get(self.v_cfmt.get(), "mp3")

        def conv_bitrate(self):
            try:
                return int(self.v_cbr.get().split()[0])
            except (ValueError, IndexError):
                return CONVERT_DEFAULT_BITRATE

        def on_conv_fmt_changed(self, save=True):
            fmt = self.conv_fmt()
            if fmt in ("mp3", "aac"):
                self.conv_br_row.grid()
                for w in self.conv_br_sep:
                    w.grid()
            else:
                self.conv_br_row.grid_remove()
                for w in self.conv_br_sep:
                    w.grid_remove()
            self.conv_hint.config(text={
                "mp3": "MP3 (libmp3lame) に変換します。Walkman でそのまま再生できます。タイトルなどの情報は引き継ぎます。",
                "aac": "AAC (.m4a) に変換します。Walkman でそのまま再生できます。タイトルなどの情報は引き継ぎます。",
                "wav": "WAV (16 bit / 44.1 kHz・無圧縮) に変換します。ファイルは大きくなります。",
                "copy": "元の音声を再エンコードせずにそのまま取り出します(劣化なし・高速)。保存形式はコーデックで決まります"
                        "(AAC→.m4a / MP3→.mp3 / Opus→.opus / Vorbis→.ogg / FLAC→.flac / その他→.mka)。"
                        "※ Walkman で再生できない場合があります。"}[fmt])
            if save:
                save_setting("convert_format", fmt)
                save_setting("convert_bitrate", self.conv_bitrate())

        def conv_out_mode(self):
            return "dir" if self.v_cout.get() == "指定したフォルダ" else "same"

        def on_conv_out_changed(self, save=True):
            if self.conv_out_mode() == "dir" and not self.conv_out_dir:
                if save:
                    d = filedialog.askdirectory(title="音声の保存先フォルダを選択")
                    if d:
                        self.conv_out_dir = d
                        save_setting("convert_out_dir", d)
                if not self.conv_out_dir:
                    self.v_cout.set("動画と同じフォルダ")
                    return
            self.conv_out_sub.config(text=self.conv_out_dir if self.conv_out_mode() == "dir" else "動画ファイルと同じ場所に保存")
            if save:
                save_setting("convert_out_mode", self.conv_out_mode())

        def choose_conv_dir(self, d=None):
            d = d or filedialog.askdirectory(title="音声の保存先フォルダを選択")
            if not d:
                return
            self.conv_out_dir = d
            save_setting("convert_out_dir", d)
            self.v_cout.set("指定したフォルダ")
            self.on_conv_out_changed()

        def add_conv_files(self):
            pats = " ".join("*" + e for e in CONVERT_IN_EXT) + " " + " ".join("*" + e.upper() for e in CONVERT_IN_EXT)
            self.add_conv(list(filedialog.askopenfilenames(title="変換する動画ファイルを選択",
                                                           filetypes=[("動画ファイル", pats), ("すべてのファイル", "*")])))

        def add_conv(self, paths):
            have = {it["path"] for it in self.conv_items}
            for pth in paths:
                if not pth or pth in have or not os.path.isfile(pth):
                    continue
                have.add(pth)
                it = {"path": pth, "info": None, "state": "wait", "out": None, "removed": False, "msg": ""}
                it["iid"] = self.conv_tree.insert("", "end", text="  " + os.path.basename(pth), image=self.icons["video"],
                                                  values=("…", "待機"), tags=("wait",))
                self.conv_items.append(it)
                threading.Thread(target=lambda it=it: self.post(self._probed, it, probe_media(it["path"], self.conv_tools)
                                                                if self.conv_tools else {}), daemon=True).start()
            self.update_conv_summary()

        def _probed(self, it, info):
            it["info"] = info
            if it["removed"]:
                return
            self.conv_tree.set(it["iid"], "dur", fmt_duration(info.get("duration")))
            if self.conv_tools and it["state"] == "wait" and not info.get("audio_tracks"):
                self._conv_state(it, "fail" if info.get("error") else "skip", info.get("error") or "音声トラックがありません")
            self.update_conv_summary()

        def _conv_state(self, it, state, msg="", pct=None):
            it["state"], it["msg"] = state, msg or ""
            if it["removed"]:
                return
            text = {"wait": "待機", "run": "変換中", "ok": "完了", "fail": "失敗", "skip": "スキップ"}[state]
            if state == "run" and pct is not None:
                text = f"変換中 {pct}%"
            self.conv_tree.item(it["iid"], tags=(state,))
            self.conv_tree.set(it["iid"], "st", text)

        def remove_conv(self):
            sel = set(self.conv_tree.selection())
            for it in list(self.conv_items):
                if it["iid"] in sel and it["state"] != "run":
                    it["removed"] = True
                    self.conv_items.remove(it)
                    self.conv_tree.delete(it["iid"])
            self.update_conv_summary()

        def clear_conv(self):
            self.conv_tree.selection_set([it["iid"] for it in self.conv_items])
            self.remove_conv()

        def update_conv_summary(self):
            n = len(self.conv_items)
            durs = [it["info"].get("duration") for it in self.conv_items if it["info"] and it["info"].get("duration")]
            self.conv_summary.config(text=(f"{n} 件" + (f"  ·  合計 {fmt_duration(sum(durs))}" if durs else "")) if n else "")

        def start_convert(self):
            if self.busy or not self.conv_tools:
                return
            todo = [it for it in self.conv_items if it["state"] in ("wait", "fail")]
            if not todo:
                self.info(APP_NAME, "変換する動画がありません。「＋ ファイル追加」で追加してください。")
                return
            fmt, br = self.conv_fmt(), self.conv_bitrate()
            out_dir = self.conv_out_dir if self.conv_out_mode() == "dir" else None
            lib_dest = None
            if self.v_clib.get():
                dev = self.current_device()
                if not dev:
                    self.log("デバイスが選択されていないため、ライブラリには追加しません")
                elif self.device_ok():
                    if self.cur is not None and not self.search_mode and is_inside(self.cur, dev.path):
                        lib_dest = Path(self.cur)
                    else:
                        lib_dest = find_dir_ci(Path(dev.path), pick_profile(dev.name).get("music_dir") or "MUSIC")
            to_queue = bool(self.v_cq.get())
            self.log(f"変換開始: {len(todo)} 件 → {CONVERT_LABELS[fmt]}" + (f" {br} kbps" if fmt in ("mp3", "aac") else ""))
            self.begin("変換中…")
            cancel, tools, n = self.cancel, self.conv_tools, len(todo)

            def job():
                outs, ok, sk, fl = [], 0, 0, 0
                for i, it in enumerate(todo):
                    if cancel.is_set():
                        break
                    if it["removed"]:
                        continue
                    self.post(self._conv_state, it, "run", "", 0)
                    last = [0.0]

                    def prog(frac, sec, it=it, i=i):
                        now = time.monotonic()
                        if now - last[0] < 0.1 and frac != 1.0:
                            return
                        last[0] = now
                        pct = int((frac or 0) * 100)
                        self.post(self._conv_state, it, "run", "", pct if frac is not None else None)
                        self.post(self.set_progress, int((i + (frac or 0)) * 1000), n * 1000,
                                  f"変換中 {i + 1}/{n}  {Path(it['path']).name}  {pct}%")
                    st, out, msg = extract_audio(it["path"], fmt, br, out_dir, progress=prog, cancel=cancel,
                                                 info=it["info"], tools=tools)
                    it["out"] = out
                    if st == "ok":
                        ok += 1
                        outs.append(out)
                        self.post(self.log, f"完了: {Path(it['path']).name} → {out}")
                    elif st == "skip":
                        sk += 1
                    elif st == "fail":
                        fl += 1
                        self.post(self.log, f"失敗: {Path(it['path']).name}\n{msg}", "err")
                    self.post(self._conv_state, it, {"ok": "ok", "skip": "skip", "fail": "fail"}.get(st, "wait"), msg)
                added = 0
                if lib_dest is not None and outs and not cancel.is_set():
                    for src in outs:
                        dst = lib_dest / safe_name(src.name)
                        try:
                            if not (dst.exists() and dst.stat().st_size == src.stat().st_size):
                                copy_file(src, dst, None, cancel)
                            added += 1
                        except InterruptedError:
                            break
                        except Exception as ex:  # noqa: BLE001
                            self.post(self.log, f"失敗: ライブラリへの追加 {src.name}  {ex}", "err")
                self.post(self.conv_done, ok, sk, fl, cancel.is_set(), outs, lib_dest, added, to_queue)
            threading.Thread(target=job, daemon=True).start()

        def conv_done(self, ok, sk, fl, cancelled, outs, lib_dest, added, to_queue):
            msg = f"{'中止' if cancelled else '変換完了'}: 成功 {ok} / スキップ {sk} / 失敗 {fl}"
            if added:
                msg += f"  ·  ライブラリに {added} 件追加"
            self.log(msg, "err" if fl else "ok")
            self.end(msg)
            if not cancelled:
                self.bar.config(value=self.bar["maximum"])
            if to_queue and outs:
                self.add_src([str(o) for o in outs])
            if added:
                self.reload()
                self.refresh_usage()

        # ---- ライブラリ(ファイルマネージャ)ページ
        def build_library(self):
            p = ttk.Frame(self.pages, padding=(24, 10, 24, 0))
            p.columnconfigure(0, weight=1)
            p.rowconfigure(3, weight=1)
            head = ttk.Frame(p)
            head.grid(row=0, column=0, sticky="ew")
            head.columnconfigure(0, weight=1)
            self.page_header(head, "Walkman のライブラリ",
                             "フォルダ単位で表示します。右クリックやドラッグで整理できます。").grid(row=0, column=0, sticky="w")
            self.lib_summary = ttk.Label(head, text="", style="Stat.TLabel")
            self.lib_summary.grid(row=0, column=1, sticky="se")

            nav = ttk.Frame(p)
            nav.grid(row=1, column=0, sticky="ew", pady=(12, 6))
            nav.columnconfigure(3, weight=1)
            self.b_back = ttk.Button(nav, text="←", width=3, style="Tool.TButton", command=self.go_back)
            self.b_fwd = ttk.Button(nav, text="→", width=3, style="Tool.TButton", command=self.go_forward)
            self.b_up = ttk.Button(nav, text="↑", width=3, style="Tool.TButton", command=self.go_up)
            for i, b in enumerate((self.b_back, self.b_fwd, self.b_up)):
                b.grid(row=0, column=i, padx=(0, 4))
            self.crumbs = self.rw(tk.Frame(nav, highlightthickness=1), bg="card2",
                                  highlightbackground="btn_bd", highlightcolor="btn_bd")
            self.crumbs.grid(row=0, column=3, sticky="ew", padx=(6, 8), ipady=2)
            self.q_var = tk.StringVar()
            self.search = ttk.Entry(nav, textvariable=self.q_var, width=22)
            self.search.grid(row=0, column=4)
            self.search.bind("<KeyRelease>", self.on_search_key)
            self.search.bind("<Return>", self.do_search)
            self.search.bind("<Escape>", lambda e: self.leave_search(reload=True))
            ttk.Button(nav, text="更新", style="Tool.TButton", command=self.reload).grid(row=0, column=5, padx=(8, 0))

            bar = ttk.Frame(p)
            bar.grid(row=2, column=0, sticky="ew", pady=(0, 8))
            self.act = {}
            spec = (("newdir", "新規フォルダ", self.new_folder, "Tool.TButton"),
                    ("upload", "PCから追加", self.upload_menu, "Tool.TButton"),
                    ("|", None, None, None),
                    ("cut", "切り取り", lambda: self.set_clip("cut"), "Tool.TButton"),
                    ("copy", "コピー", lambda: self.set_clip("copy"), "Tool.TButton"),
                    ("paste", "貼り付け", self.paste, "Tool.TButton"),
                    ("|", None, None, None),
                    ("rename", "名前の変更", self.rename, "Tool.TButton"),
                    ("download", "PCに保存", self.download, "Tool.TButton"),
                    ("delete", "削除", self.delete, "ToolDanger.TButton"))
            for key, text, cmd, style in spec:
                if key == "|":
                    self.rw(tk.Frame(bar, width=1), bg="frame").pack(side="left", fill="y", padx=4, pady=2)
                    continue
                b = ttk.Button(bar, text=text, style=style, command=cmd)
                b.pack(side="left", padx=(0, 4))
                self.act[key] = b

            card = self.rw(tk.Frame(p, highlightthickness=1), bg="card",
                           highlightbackground="frame", highlightcolor="frame")
            card.grid(row=3, column=0, sticky="nsew")
            card.columnconfigure(0, weight=1)
            card.rowconfigure(0, weight=1)
            self.tree = ttk.Treeview(card, columns=("size", "type", "mtime"), selectmode="extended")
            for col, text, w, anc in (("#0", "名前", 430, "w"), ("size", "サイズ", 100, "e"),
                                      ("type", "種類", 80, "w"), ("mtime", "更新日時", 140, "w")):
                key = {"#0": "name"}.get(col, col)
                self.tree.heading(col, text=text, anchor=anc, command=lambda k=key: self.set_sort(k))
                self.tree.column(col, width=w, anchor=anc, stretch=(col == "#0"))
            sb = ttk.Scrollbar(card, command=self.tree.yview)
            self.tree.config(yscrollcommand=sb.set)
            self.tree.grid(row=0, column=0, sticky="nsew", padx=(1, 0), pady=(1, 1))
            sb.grid(row=0, column=1, sticky="ns", pady=1, padx=(0, 1))
            self.lib_empty = self.rw(tk.Label(card, text="", justify="center"), bg="card", fg="mute")
            self.lib_empty.place(relx=0.5, rely=0.5, anchor="center")

            t = self.tree
            t.bind("<ButtonPress-1>", self._press)
            t.bind("<B1-Motion>", self._motion)
            t.bind("<ButtonRelease-1>", self._release)
            t.bind("<Double-1>", self._double)
            t.bind("<ButtonPress-3>", self._rpress)
            t.bind("<ButtonRelease-3>", self._rrelease)   # ボタンを離してからメニューを出す
            t.bind("<<TreeviewSelect>>", lambda e: self.update_actions())
            t.bind("<Return>", lambda e: self.open_selection())
            t.bind("<BackSpace>", lambda e: self.go_up())
            t.bind("<Delete>", lambda e: self.delete())
            t.bind("<F2>", lambda e: self.rename())
            t.bind("<F5>", lambda e: self.reload())
            t.bind("<Control-a>", self.select_all)
            t.bind("<Control-c>", lambda e: self.set_clip("copy"))
            t.bind("<Control-x>", lambda e: self.set_clip("cut"))
            t.bind("<Control-v>", lambda e: self.paste())
            t.bind("<Control-N>", lambda e: self.new_folder())
            t.bind("<Alt-Left>", lambda e: self.go_back())
            t.bind("<Alt-Right>", lambda e: self.go_forward())
            t.bind("<Escape>", lambda e: self.leave_search(reload=True))

            foot = ttk.Frame(p)
            foot.grid(row=4, column=0, sticky="ew", pady=(10, 0))
            self.sel_lbl = ttk.Label(foot, text="", style="Mute.TLabel")
            self.sel_lbl.pack(side="left")
            self.style_tree()
            self.lib_msg("デバイスが選択されていません")
            return p

        # ------------------------------------------------------------ 共通
        def show(self, key):
            self.page[key].tkraise()
            self.head_title.config(text=self.PAGE_TITLES.get(key, APP_NAME))
            for k, b in self.nav.items():
                b.set_active(k == key)
            self.cur_page = key

        def post(self, fn, *a):
            self.q.put((fn, a))

        def poll_queue(self):
            try:
                while True:
                    fn, a = self.q.get_nowait()
                    try:
                        fn(*a)
                    except Exception as e:  # noqa: BLE001
                        print("UI error:", repr(e), file=sys.stderr)
            except queue.Empty:
                pass
            self.root.after(40, self.poll_queue)

        def log(self, msg, tag=None):
            self.logbox.config(state="normal")
            self.logbox.insert("end", msg + "\n", tag or ())
            self.logbox.see("end")
            self.logbox.config(state="disabled")

        def set_status(self, text):
            self.status_lbl.config(text=text)

        def set_progress(self, done, total, text):
            self.bar.config(maximum=max(total, 1), value=done)
            self.set_status(text)

        def begin(self, text):
            self.busy = True
            self.cancel.clear()
            self.bar.config(maximum=1, value=0)
            self.set_status(text)
            self.stop_btn.config(state="normal")
            self.go_btn.config(state="disabled")
            if hasattr(self, "conv_btn"):
                self.conv_btn.config(state="disabled")
            self.update_actions()

        def end(self, text):
            self.busy = False
            self.stop_btn.config(state="disabled")
            self.go_btn.config(state="normal")
            if hasattr(self, "conv_btn"):
                self.conv_btn.config(state="normal" if self.conv_tools else "disabled")
            self.set_status(text)
            self.update_actions()

        # ---- ダイアログ(テーマに合わせた自前描画)
        def _modal(self, title):
            dlg = tk.Toplevel(self.root)
            dlg.withdraw()
            dlg.title(title)
            dlg.configure(bg=C["card"])
            dlg.transient(self.root)
            dlg.resizable(False, False)
            body = ttk.Frame(dlg, style="Card.TFrame", padding=20)
            body.pack(fill="both", expand=True)
            return dlg, body

        def _run_modal(self, dlg, focus=None):
            dlg.update_idletasks()
            w, h = dlg.winfo_reqwidth(), dlg.winfo_reqheight()
            x = self.root.winfo_rootx() + max((self.root.winfo_width() - w) // 2, 0)
            y = self.root.winfo_rooty() + max((self.root.winfo_height() - h) // 3, 0)
            dlg.geometry(f"+{x}+{y}")
            dlg.deiconify()
            try:
                dlg.wait_visibility()
                dlg.grab_set()
            except tk.TclError:
                pass
            (focus or dlg).focus_set()
            self.root.wait_window(dlg)

        def confirm(self, title, msg, ok="OK", danger=False):
            dlg, body = self._modal(title)
            res = [False]
            ttk.Label(body, text=title, style="CardTitle.TLabel").pack(anchor="w")
            ttk.Label(body, text=msg, style="Card.TLabel", wraplength=440, justify="left").pack(anchor="w", pady=(8, 16))
            row = ttk.Frame(body, style="Card.TFrame")
            row.pack(anchor="e")

            def done(v):
                res[0] = v
                dlg.destroy()
            b_no = ttk.Button(row, text="キャンセル", command=lambda: done(False))
            b_no.pack(side="left", padx=(0, 8))
            b_ok = ttk.Button(row, text=ok, style="Danger.TButton" if danger else "Accent.TButton",
                              command=lambda: done(True))
            b_ok.pack(side="left")
            dlg.bind("<Escape>", lambda e: done(False))
            dlg.bind("<Return>", lambda e: done(not danger))   # 危険な操作のEnterは「キャンセル」
            dlg.protocol("WM_DELETE_WINDOW", lambda: done(False))
            self._run_modal(dlg, b_no if danger else b_ok)
            return res[0]

        def info(self, title, msg):
            dlg, body = self._modal(title)
            ttk.Label(body, text=title, style="CardTitle.TLabel").pack(anchor="w")
            ttk.Label(body, text=msg, style="Card.TLabel", wraplength=460, justify="left").pack(anchor="w", pady=(8, 16))
            b = ttk.Button(body, text="閉じる", style="Accent.TButton", command=dlg.destroy)
            b.pack(anchor="e")
            dlg.bind("<Escape>", lambda e: dlg.destroy())
            dlg.bind("<Return>", lambda e: dlg.destroy())
            self._run_modal(dlg, b)

        def ask_text(self, title, prompt, initial="", select_stem=False):
            dlg, body = self._modal(title)
            res = [None]
            ttk.Label(body, text=title, style="CardTitle.TLabel").pack(anchor="w")
            ttk.Label(body, text=prompt, style="CardMute.TLabel").pack(anchor="w", pady=(6, 8))
            var = tk.StringVar(value=initial)
            ent = ttk.Entry(body, textvariable=var, width=46)
            ent.pack(fill="x", pady=(0, 16))
            row = ttk.Frame(body, style="Card.TFrame")
            row.pack(anchor="e")

            def done(v):
                res[0] = v
                dlg.destroy()
            ttk.Button(row, text="キャンセル", command=lambda: done(None)).pack(side="left", padx=(0, 8))
            ttk.Button(row, text="OK", style="Accent.TButton",
                       command=lambda: done(var.get().strip() or None)).pack(side="left")
            dlg.bind("<Escape>", lambda e: done(None))
            dlg.bind("<Return>", lambda e: done(var.get().strip() or None))
            dlg.protocol("WM_DELETE_WINDOW", lambda: done(None))
            ent.selection_range(0, len(Path(initial).stem) if select_stem else "end")
            self._run_modal(dlg, ent)
            return res[0]

        # ------------------------------------------------------------ デバイス
        def current_device(self):
            i = self.combo.current()
            return self.devices[i] if 0 <= i < len(self.devices) else None

        def device_ok(self):
            """Walkmanと確認できないデバイスへの書き込み/削除は、1回確認する。"""
            dev = self.current_device()
            if not dev:
                return False
            if dev.trusted or str(dev.path) in self.verified:
                return True
            if self.confirm("Walkman と確認できません",
                            f"「{dev.name}」には DevIcon.fil / capability_00.xml が無く、名前からも Walkman と判断できません。\n"
                            "別のUSBメモリやスマホの可能性があります。このデバイスに書き込み・削除を行いますか？",
                            ok="続行する", danger=True):
                self.verified.add(str(dev.path))
                return True
            return False

        def force_refresh(self):
            self.dev_sig = None
            self.poll_devices(once=True, force=True)

        def poll_devices(self, once=False, force=False):
            """機器への問い合わせは、抜き差しを検知したとき・手動の再検出・30秒ごとだけ。
            それ以外の3秒ごとの確認は gvfs の一覧と /proc/mounts を見るだけ(MTP機器に触らない)。"""
            def job():
                low_priority()
                sig = device_signature()
                now = time.monotonic()
                if not force and sig == self.dev_cheap and now - self.dev_full_t < 30:
                    self.post(self._poll_idle)
                    return
                self.dev_cheap, self.dev_full_t = sig, now
                tlog("デバイス検出 開始")
                devs = detect_devices(force)
                tlog(f"デバイス検出 完了 ({len(devs)} 台)")
                self.post(self.apply_devices, devs)
            if not self.polling:
                self.polling = True
                threading.Thread(target=job, daemon=True).start()
            if not once and not getattr(self, "_poll_loop", False):
                self._poll_loop = True
                self._poll_tick()

        def _poll_tick(self):
            self.root.after(3000, lambda: (self.poll_devices(once=True), self._poll_tick()))

        def _poll_idle(self):
            self.polling = False

        def apply_devices(self, detected):
            self.polling = False
            known = {str(d.path) for d in detected}
            devs = detected + [m for m in self.manual if str(m.path) not in known]
            sig = [(d.kind, str(d.path), d.level) for d in devs]
            if sig == self.dev_sig:
                return
            self.dev_sig = sig
            cur = self.current_device()
            cur_path = str(cur.path) if cur else None
            self.devices = devs
            self.combo["values"] = [str(d) for d in devs]
            idx = next((i for i, d in enumerate(devs) if str(d.path) == cur_path), -1)
            if idx < 0 and devs:   # 未確認(level 0)のデバイスは自動選択しない
                best = max(range(len(devs)), key=lambda i: devs[i].score())
                if devs[best].level >= 1 or devs[best].manual:
                    idx = best
            if idx >= 0:
                self.combo.current(idx)
            else:
                self.combo.set("")
            new_path = str(devs[idx].path) if idx >= 0 else None
            if new_path != cur_path or (cur is not None and idx >= 0 and devs[idx].level != cur.level):
                self.on_device_changed()
            elif idx < 0:
                self.paint_dev_card()

        def choose_dest(self):
            d = filedialog.askdirectory(title="Walkman のストレージ(ルート)フォルダを選択")
            if d:
                dev = Device(Path(d).name or d, d, "msc", manual=True).probe(force=True)
                self.manual.append(dev)
                self.dev_sig = None
                self.devices.append(dev)
                self.combo["values"] = [str(x) for x in self.devices]
                self.combo.current(len(self.devices) - 1)
                self.on_device_changed()

        def paint_dev_card(self):
            dev = self.current_device()
            if not dev:
                n = len(self.devices)
                self.dev_dot.config(text="● 未接続" if not n else "● 未選択", fg=C["mute"])
                self.dev_name.config(text="MTP接続の場合はファイルマネージャでWalkmanを一度開いてください" if not n else
                                     f"Walkman と確認できたデバイスがありません。上の一覧から選んでください({n}台)")
                self.usage_bar.config(value=0)
                self.usage_lbl.config(text="")
                return
            if dev.manual:
                self.dev_dot.config(text="● 手動指定", fg=C["acc"])
            elif dev.level == 2:
                self.dev_dot.config(text="● Walkman 確認済み", fg=C["ok"])
            elif dev.level == 1:
                self.dev_dot.config(text="● Walkman と推定", fg=C["warn"])
            else:
                self.dev_dot.config(text="● 未確認のデバイス", fg=C["danger"])
            extra = ", ".join(dev.markers) if dev.markers else ("DevIcon.fil / capability_00.xml なし" if dev.level < 2 else "")
            self.dev_name.config(text=f"{dev.name}\n{extra}".strip())

        def on_device_changed(self):
            dev = self.current_device()
            self.paint_dev_card()
            self.cur, self.hist, self.hidx = None, [None], 0
            self.roots, self.entries = [], []
            self.auto_enter = True
            self.search_mode = False
            self.q_var.set("")
            if dev:
                self.profile = pick_profile(dev.name)
                threading.Thread(target=self.read_usage, args=(dev.path,), daemon=True).start()
            else:
                self.usage_bar.config(value=0)
                self.usage_lbl.config(text="")
            self.reload()

        def read_usage(self, path):
            try:
                u = shutil.disk_usage(path)
                if u.total <= 0:
                    raise OSError
                self.post(self.show_usage, u.used / u.total * 100, f"空き {fmt_size(u.free)} / {fmt_size(u.total)}")
            except Exception:  # noqa: BLE001
                self.post(self.show_usage, 0, "容量情報なし")

        def show_usage(self, pct, text):
            self.usage_bar.config(value=pct)
            self.usage_lbl.config(text=text)

        def refresh_usage(self):
            dev = self.current_device()
            if dev:
                threading.Thread(target=self.read_usage, args=(dev.path,), daemon=True).start()

        # ------------------------------------------------------------ 転送ページ
        def kinds(self):
            k = set()
            if self.v_audio.get():
                k |= {"audio", "lyric"}
            if self.v_video.get():
                k.add("video")
            if self.v_image.get():
                k.add("image")
            return k

        def update_summary(self):
            if self.sources:
                self.src_empty.place_forget()
            else:
                self.src_empty.place(relx=0.5, rely=0.6, anchor="center")
                self.summary.config(text="")
                return
            items = collect(self.sources, self.kinds())
            tot = 0
            for s, _, _ in items:
                try:
                    tot += s.stat().st_size
                except OSError:
                    pass
            self.summary.config(text=f"{len(items)} 件  ·  {fmt_size(tot)}")

        def add_src(self, paths):
            for p in paths:
                if p and p not in self.sources:
                    self.sources.append(p)
                    self._src_row(p)
            self.update_summary()

        def _src_row(self, p):
            self.src_list.insert("", "end", text="  " + p,
                                 image=self.icons["dir"] if os.path.isdir(p) else self.icons["audio"])

        def render_src(self):
            if not hasattr(self, "src_list"):
                return
            self.src_list.delete(*self.src_list.get_children())
            for p in self.sources:
                self._src_row(p)

        def add_folder(self):
            d = filedialog.askdirectory(title="転送するフォルダを選択")
            if d:
                self.add_src([d])

        def add_files(self):
            self.add_src(filedialog.askopenfilenames(title="転送するファイルを選択"))

        def remove_src(self):
            kids = list(self.src_list.get_children())
            for iid in self.src_list.selection():
                i = kids.index(iid)
                kids.pop(i)
                del self.sources[i]
                self.src_list.delete(iid)
            self.update_summary()

        def clear_src(self):
            self.src_list.delete(*self.src_list.get_children())
            self.sources.clear()
            self.update_summary()

        def layout_key(self):
            v = self.v_layout.get()
            return next((k for k in LAYOUTS if LAYOUT_LABELS[k] == v), "tags")

        def order_key(self):
            v = self.v_order.get()
            return next((k for k in ARTIST_ORDERS if ARTIST_LABELS[k] == v), "artist")

        def on_layout_changed(self, save=True):
            lay, od = self.layout_key(), self.order_key()
            if lay == "tags":
                self.cb_order.state(["!disabled"])
                self.lay_hint.config(text=f"保存先: MUSIC/<{ARTIST_LABELS[od]}>/<アルバム名>/<ファイル名>"
                                          f"   (タグが無い場合: MUSIC/{UNKNOWN_ARTIST}/{UNKNOWN_ALBUM}/<ファイル名>)")
            else:
                self.cb_order.state(["disabled"])
                self.lay_hint.config(text="保存先: MUSIC/<元のフォルダ構造>/<ファイル名>" if lay == "keep"
                                     else "保存先: MUSIC/<ファイル名>")
            if save:
                save_setting("layout", lay)
                save_setting("artist_tag", od)

        def start_transfer(self):
            dev = self.current_device()
            if self.busy:
                return
            if not dev or not self.sources:
                self.info(APP_NAME, "転送先デバイスと転送元を指定してください")
                return
            items = collect(self.sources, self.kinds())
            if not items:
                self.info(APP_NAME, "対象のファイルがありません")
                return
            if not self.device_ok():
                return
            total = sum(s.stat().st_size for s, _, _ in items)
            profile = pick_profile(dev.name)
            self.log(f"転送開始: {len(items)} 件 / {fmt_size(total)} → {dev.path}")
            self.begin("タグを読み取り中…" if self.layout_key() == "tags" else "転送中…")
            tr = Tracker(self, total)
            cancel, skip = self.cancel, self.v_skip.get()
            layout, order = self.layout_key(), ARTIST_ORDERS[self.order_key()]

            def prog(i, n, name, st):
                if st.startswith("ERR"):
                    self.post(self.log, f"失敗: {name}  {st[4:]}", "err")

            def job():
                plan, st = plan_dest(items, layout, order, cancel=cancel)
                if layout == "tags" and not cancel.is_set():
                    self.post(self.log, f"整理: {len(st['artists'])} アーティスト / {len(st['albums'])} アルバム"
                                        f" (タグ無し {st['no_artist']} 件 → {UNKNOWN_ARTIST}/{UNKNOWN_ALBUM})")
                    self.post(self.set_status, "転送中…")
                ok, sk, fl = transfer(items, dev.path, profile, skip_existing=skip, plan=plan,
                                      progress=prog, cancel=cancel, bytes_cb=tr.add)
                self.post(self.transfer_done, ok, sk, fl, cancel.is_set())
            threading.Thread(target=job, daemon=True).start()

        def transfer_done(self, ok, sk, fl, cancelled):
            msg = f"{'中止' if cancelled else '完了'}: 成功 {ok} / スキップ {sk} / 失敗 {len(fl)}"
            self.log(msg, "err" if fl else "ok")
            self.end(msg)
            if not cancelled:
                self.bar.config(value=self.bar["maximum"])
            self.reload()
            self.refresh_usage()

        # ------------------------------------------------------------ ライブラリ: 表示
        def lib_msg(self, text):
            self.lib_empty.config(text=text)
            if text:
                self.lib_empty.place(relx=0.5, rely=0.5, anchor="center")
            else:
                self.lib_empty.place_forget()

        def icon_for(self, e):
            return self.icons.get(e.kind, self.icons["file"])

        def row_tags(self, e):
            tags = ["dir" if e.is_dir else "file"]
            if self.clip and self.clip[0] == "cut" and e.path in self.clip[1]:
                tags.append("cut")
            return tuple(tags)

        def filter_text(self):
            return "" if self.search_mode else self.q_var.get().strip().casefold()

        def sorted_view(self):
            ents = list(self.entries)
            q = self.filter_text()
            if q:
                ents = [e for e in ents if q in e.name.casefold()]
            k = self.sort_key
            key = {"size": lambda e: (e.size, natkey(e.disp)), "mtime": lambda e: (e.mtime, natkey(e.disp)),
                   "type": lambda e: (e.ext, natkey(e.disp))}.get(k, lambda e: natkey(e.disp))
            dirs = sorted([e for e in ents if e.is_dir], key=key, reverse=self.sort_rev)
            files = sorted([e for e in ents if not e.is_dir], key=key, reverse=self.sort_rev)
            return dirs + files

        def set_sort(self, key):
            if self.sort_key == key:
                self.sort_rev = not self.sort_rev
            else:
                self.sort_key, self.sort_rev = key, False
            self.render()

        def render(self):
            t = self.tree
            keep = {self.ent_of[i].path for i in t.selection() if i in self.ent_of}
            if self.sel_after:
                keep = {self.sel_after}
                self.sel_after = None
            t.delete(*t.get_children())
            self.ent_of = {}
            view = self.sorted_view()
            for i, e in enumerate(view):
                iid = str(i)
                t.insert("", "end", iid=iid, text=e.disp, image=self.icon_for(e),
                         values=("" if e.is_dir else fmt_size(e.size),
                                 "フォルダ" if e.is_dir else (e.ext or "ファイル"), fmt_time(e.mtime)),
                         tags=self.row_tags(e))
                self.ent_of[iid] = e
            sel = [i for i, e in self.ent_of.items() if e.path in keep]
            if sel:
                t.selection_set(sel)
                t.see(sel[0])
            arrow = " ▼" if self.sort_rev else " ▲"
            for col, text, key in (("#0", "名前", "name"), ("size", "サイズ", "size"),
                                   ("type", "種類", "type"), ("mtime", "更新日時", "mtime")):
                t.heading(col, text=text + (arrow if self.sort_key == key else ""))
            nd = sum(1 for e in view if e.is_dir)
            nf = len(view) - nd
            self.lib_summary.config(text=f"{nd} フォルダ  ·  {nf} ファイル  ·  {fmt_size(sum(e.size for e in view))}")
            if not view:
                if self.entries:
                    self.lib_msg("一致する項目がありません")
            elif self.lib_empty.cget("text") == "一致する項目がありません":
                self.lib_msg("")
            self.update_actions()

        def render_crumbs(self):
            for w in self.crumbs.winfo_children():
                w.destroy()
            self.crumb_paths = {}
            chain = [("Walkman", None)]
            if self.cur is not None:
                root = next((r for r in self.roots if is_inside(self.cur, r)), None)
                if root is not None:
                    chain.append((root.name, root))
                    for part in self.cur.relative_to(root).parts:
                        chain.append((part, chain[-1][1] / part))
                else:
                    chain.append((self.cur.name, self.cur))
            labels = []
            for i, (name, path) in enumerate(chain):
                last = i == len(chain) - 1 and not self.search_mode
                lb = tk.Label(self.crumbs, text=name, bg=C["card2"], fg=C["fg"] if last else C["mute"],
                              padx=7, pady=3, cursor="hand2", font=(self.fam, 10, "bold" if last else "normal"))
                lb.bind("<Button-1>", lambda e, p=path: self.navigate(p))
                lb.bind("<Enter>", lambda e, w=lb: w.config(fg=C["acc"]))
                lb.bind("<Leave>", lambda e, w=lb, l=last: w.config(fg=C["fg"] if l else C["mute"]))
                lb.pack(side="left")
                self.crumb_paths[lb] = path
                if i < len(chain) - 1:
                    tk.Label(self.crumbs, text="›", bg=C["card2"], fg=C["mute"]).pack(side="left")
                labels.append(lb)
            if self.search_mode:
                tk.Label(self.crumbs, text="›", bg=C["card2"], fg=C["mute"]).pack(side="left")
                tk.Label(self.crumbs, text=f"検索結果: 「{self.q_var.get().strip()}」", bg=C["card2"],
                         fg=C["acc"], padx=7, font=(self.fam, 10, "bold")).pack(side="left")
                x = tk.Label(self.crumbs, text="✕", bg=C["card2"], fg=C["mute"], padx=6, cursor="hand2")
                x.bind("<Button-1>", lambda e: self.leave_search(reload=True))
                x.pack(side="left")

        # ------------------------------------------------------------ ライブラリ: 移動・読み込み
        def navigate(self, path, push=True, select=None):
            self.leave_search()
            if push and (self.hist[self.hidx] != path):
                self.hist = self.hist[:self.hidx + 1] + [path]
                self.hidx += 1
            self.cur = path
            self.reload(select=select)

        def go_back(self):
            if self.hidx > 0:
                self.hidx -= 1
                self.navigate(self.hist[self.hidx], push=False)

        def go_forward(self):
            if self.hidx < len(self.hist) - 1:
                self.hidx += 1
                self.navigate(self.hist[self.hidx], push=False)

        def go_up(self):
            if self.cur is None:
                return
            if self.cur in self.roots or not any(is_inside(self.cur, r) for r in self.roots):
                self.navigate(None)
            else:
                self.navigate(self.cur.parent)

        def reload(self, select=None):
            self.load_gen += 1
            gen = self.load_gen
            if select is not None:
                self.sel_after = select
            dev = self.current_device()
            self.render_crumbs()
            if not dev:
                self.entries = []
                self.render()
                self.lib_msg("デバイスが選択されていません\n(Walkman が見つからない場合は上の一覧から選んでください)")
                return
            self.lib_msg("読み込み中…")
            self.update_actions()
            cur, profile, dpath = self.cur, self.profile, dev.path

            def job():
                roots, err = None, None
                try:
                    if cur is None:
                        roots = library_roots(dpath, profile)
                        ents = []
                        for r in roots:
                            try:
                                ents.append(Entry(r, True, 0, r.stat().st_mtime))
                            except OSError:
                                ents.append(Entry(r, True))
                    else:
                        ents = list_dir(cur)
                except OSError as ex:
                    ents, err = [], str(ex)
                self.post(self.loaded, gen, ents, roots, err)
            threading.Thread(target=job, daemon=True).start()

        def loaded(self, gen, ents, roots, err):
            if gen != self.load_gen:
                return
            if roots is not None:
                self.roots = roots
                if self.auto_enter and len(roots) == 1:
                    self.auto_enter = False
                    self.navigate(roots[0])
                    return
            self.auto_enter = False
            self.entries = ents
            self.render_crumbs()
            if err:
                self.lib_msg(f"フォルダを開けません\n{err}")
            elif not ents:
                self.lib_msg("MUSIC などのフォルダが見つかりません" if self.cur is None else "このフォルダは空です")
            else:
                self.lib_msg("")
            self.render()

        # ---- 検索
        def on_search_key(self, e):
            if e.keysym in ("Return", "Escape", "Tab", "Up", "Down", "Left", "Right", "Shift_L", "Shift_R",
                            "Control_L", "Control_R", "Alt_L", "Alt_R"):
                return
            if self.search_mode:
                return
            if self._pop_job:
                self.root.after_cancel(self._pop_job)
            self._pop_job = self.root.after(150, self.render)

        def leave_search(self, reload=False):
            if self.search_mode:
                self.search_mode = False
                self.q_var.set("")
                if reload:
                    self.reload()
            elif reload and self.q_var.get():
                self.q_var.set("")
                self.render()

        def do_search(self, e=None):
            q = self.q_var.get().strip()
            if not q:
                self.leave_search(reload=True)
                return
            starts = [self.cur] if self.cur is not None else list(self.roots)
            if not starts:
                return
            self.load_gen += 1
            gen = self.load_gen
            self.search_mode = True
            self.render_crumbs()
            self.lib_msg("検索中…")
            ql = q.casefold()
            base_of = (lambda p: self.cur) if self.cur is not None else (lambda p: next(r.parent for r in starts if is_inside(p, r)))

            def job():
                out, limit = [], 2000
                for s in starts:
                    for dirpath, dirs, files in os.walk(s):
                        if gen != self.load_gen:
                            return
                        dirs[:] = [d for d in dirs if not d.startswith(".")]
                        for n, isd in [(d, True) for d in dirs] + [(f, False) for f in files]:
                            if ql in n.casefold() and not n.startswith("."):
                                p = Path(dirpath) / n
                                try:
                                    st = p.stat()
                                except OSError:
                                    continue
                                out.append(Entry(p, isd, 0 if isd else st.st_size, st.st_mtime,
                                                 disp=str(p.relative_to(base_of(p)))))
                                if len(out) >= limit:
                                    break
                        if len(out) >= limit:
                            break
                self.post(self.search_done, gen, out, len(out) >= limit)
            threading.Thread(target=job, daemon=True).start()

        def search_done(self, gen, ents, truncated):
            if gen != self.load_gen or not self.search_mode:
                return
            self.entries = ents
            self.lib_msg("" if ents else "一致する項目がありません")
            self.render()
            if truncated:
                self.set_status("検索結果が多いため先頭2000件のみ表示しています")

        # ------------------------------------------------------------ ライブラリ: 選択・操作状態
        def sel_entries(self):
            return [self.ent_of[i] for i in self.tree.selection() if i in self.ent_of]

        def select_all(self, e=None):
            self.tree.selection_set(self.tree.get_children())
            return "break"

        def update_actions(self):
            if not hasattr(self, "act"):
                return
            sel = self.sel_entries()
            at_item = self.cur is not None
            here = at_item and not self.search_mode
            idle = not self.busy
            can = {"newdir": here, "upload": here, "cut": bool(sel) and at_item, "copy": bool(sel) and at_item,
                   "paste": here and bool(self.clip), "rename": len(sel) == 1 and at_item,
                   "download": bool(sel) and at_item, "delete": bool(sel) and at_item}
            for k, b in self.act.items():
                b.config(state="normal" if idle and can[k] else "disabled")
            self.b_back.config(state="normal" if self.hidx > 0 else "disabled")
            self.b_fwd.config(state="normal" if self.hidx < len(self.hist) - 1 else "disabled")
            self.b_up.config(state="normal" if self.cur is not None else "disabled")
            if sel:
                nf = sum(1 for e in sel if not e.is_dir)
                nd = len(sel) - nf
                parts = ([f"{nd} フォルダ"] if nd else []) + ([f"{nf} ファイル  ({fmt_size(sum(e.size for e in sel))})"] if nf else [])
                self.sel_lbl.config(text="選択中: " + "  ·  ".join(parts))
            else:
                self.sel_lbl.config(text="")

        # ------------------------------------------------------------ ライブラリ: マウス操作(クリック/ドラッグ/右クリック)
        def _press(self, e):
            t = self.tree
            t.focus_set()
            self.drag = {"x": e.x, "y": e.y, "iid": None, "active": False, "defer": False}
            if t.identify_region(e.x, e.y) not in ("tree", "cell", "nothing"):
                return
            iid = t.identify_row(e.y)
            if not iid:                      # 余白クリックで選択解除
                t.selection_remove(t.selection())
                self.drag = None
                return "break"
            self.drag["iid"] = iid
            if iid in t.selection() and not (e.state & 0x0005):   # 選択済みの行は、ドラッグできるよう離すまで選択を保つ
                self.drag["defer"] = True
                return "break"

        def _motion(self, e):
            d = self.drag
            if not d or not d["iid"]:
                return
            t = self.tree
            if not d["active"]:
                if abs(e.x - d["x"]) + abs(e.y - d["y"]) < 8 or self.cur is None or self.busy:
                    return
                if d["iid"] not in t.selection():
                    t.selection_set(d["iid"])
                d["ents"] = self.sel_entries()
                if not d["ents"]:
                    return
                d["active"] = True
                self.ghost = tk.Toplevel(self.root)
                self.ghost.overrideredirect(True)
                try:
                    self.ghost.attributes("-topmost", True)
                except tk.TclError:
                    pass
                tk.Label(self.ghost, text=f"{len(d['ents'])} 個の項目を移動", bg=C["acc"], fg=C["acc_fg"],
                         padx=10, pady=4).pack()
                t.config(cursor="hand2")
            self.ghost.geometry(f"+{e.x_root + 14}+{e.y_root + 14}")
            self._set_drop(self._target_at(e, d["ents"], want_iid=True))
            return "break"

        def _target_at(self, e, ents, want_iid=False):
            w = self.root.winfo_containing(e.x_root, e.y_root)
            if w is self.tree:
                iid = self.tree.identify_row(e.y_root - self.tree.winfo_rooty())
                ent = self.ent_of.get(iid)
                if ent and ent.is_dir and ent not in ents:
                    return iid if want_iid else ent.path
                return None
            if w in self.crumb_paths:
                return None if want_iid else self.crumb_paths[w]
            return None

        def _set_drop(self, iid):
            if iid == self.drop_iid:
                return
            if self.drop_iid and self.tree.exists(self.drop_iid):
                self.tree.item(self.drop_iid, tags=self.row_tags(self.ent_of[self.drop_iid]))
            self.drop_iid = iid
            if iid and self.tree.exists(iid):
                self.tree.item(iid, tags=self.row_tags(self.ent_of[iid]) + ("drop",))

        def _release(self, e):
            d, self.drag = self.drag, None
            if not d:
                return
            if d.get("active"):
                target = self._target_at(e, d["ents"])
                self._set_drop(None)
                if self.ghost:
                    self.ghost.destroy()
                    self.ghost = None
                self.tree.config(cursor="")
                if target is not None:
                    self.move_entries(d["ents"], target)
                return "break"
            if d.get("defer") and d.get("iid") and self.tree.exists(d["iid"]):
                self.tree.selection_set(d["iid"])

        def _double(self, e):
            iid = self.tree.identify_row(e.y)
            if iid:
                self.tree.selection_set(iid)
                self.open_selection()

        def _rpress(self, e):
            t = self.tree
            t.focus_set()
            iid = t.identify_row(e.y)
            if iid:
                if iid not in t.selection():
                    t.selection_set(iid)
            else:
                t.selection_remove(t.selection())
            return "break"

        def _rrelease(self, e):
            """右クリックはボタンを離してからメニューを出す(押した位置の真下の項目が実行されるのを防ぐ)。"""
            self.show_menu(e.x_root, e.y_root)
            return "break"

        def guard(self, fn):
            """メニュー表示直後(0.3秒以内)に届いた誤クリックは無視する。"""
            def run():
                if time.monotonic() - self._menu_t < 0.3:
                    return
                fn()
            return run

        def show_menu(self, x, y):
            ents = self.sel_entries()
            g = self.guard
            m = tk.Menu(self.root, tearoff=0, bg=C["card2"], fg=C["fg"], activebackground=C["acc"],
                        activeforeground=C["acc_fg"], disabledforeground=C["dis"], bd=0, relief="flat",
                        font=(self.fam, 10))
            here = self.cur is not None and not self.search_mode
            if ents:
                if len(ents) == 1 and ents[0].is_dir:
                    m.add_command(label="開く", command=g(lambda: self.navigate(ents[0].path)))
                elif len(ents) == 1 and self.search_mode:
                    m.add_command(label="含まれるフォルダを開く", command=g(self.open_selection))
                if self.cur is not None:
                    m.add_command(label="PCに保存…", command=g(self.download))
                    m.add_separator()
                    m.add_command(label="切り取り", command=g(lambda: self.set_clip("cut")))
                    m.add_command(label="コピー", command=g(lambda: self.set_clip("copy")))
                    if self.clip and len(ents) == 1 and ents[0].is_dir:
                        m.add_command(label="このフォルダに貼り付け", command=g(lambda: self.paste(ents[0].path)))
                    elif self.clip and here:
                        m.add_command(label="貼り付け", command=g(self.paste))
                    m.add_separator()
                    if len(ents) == 1:
                        m.add_command(label="名前の変更", command=g(self.rename))
                    m.add_command(label="削除…", command=g(self.delete))
                m.add_separator()
                m.add_command(label="プロパティ", command=g(self.properties))
            else:
                m.add_command(label="新しいフォルダ", state="normal" if here else "disabled", command=g(self.new_folder))
                m.add_command(label="貼り付け", state="normal" if (here and self.clip) else "disabled", command=g(self.paste))
                m.add_separator()
                m.add_command(label="PCからファイルを追加…", state="normal" if here else "disabled",
                              command=g(lambda: self.upload("files")))
                m.add_command(label="PCからフォルダを追加…", state="normal" if here else "disabled",
                              command=g(lambda: self.upload("folder")))
                m.add_separator()
                m.add_command(label="更新", command=g(self.reload))
            self._menu_t = time.monotonic()
            self.menu = m
            try:
                m.tk_popup(x + 2, y + 2)
            finally:
                m.grab_release()

        def upload_menu(self):
            m = tk.Menu(self.root, tearoff=0, bg=C["card2"], fg=C["fg"], activebackground=C["acc"],
                        activeforeground=C["acc_fg"], bd=0, relief="flat", font=(self.fam, 10))
            m.add_command(label="ファイルを追加…", command=lambda: self.upload("files"))
            m.add_command(label="フォルダを追加…", command=lambda: self.upload("folder"))
            b = self.act["upload"]
            try:
                m.tk_popup(b.winfo_rootx(), b.winfo_rooty() + b.winfo_height())
            finally:
                m.grab_release()

        # ------------------------------------------------------------ ライブラリ: ファイル操作
        def run_job(self, title, work, total_bytes=0, select=None):
            if self.busy:
                return
            self.begin(title)
            ctx = Ctx(self, self.cancel, Tracker(self, total_bytes) if total_bytes else None)

            def job():
                try:
                    res = work(ctx)
                except InterruptedError:
                    res = {"msg": "中止しました", "errs": []}
                except Exception as ex:  # noqa: BLE001
                    res = {"msg": f"エラー: {ex}", "errs": []}
                self.post(self.job_done, res, select)
            threading.Thread(target=job, daemon=True).start()

        def job_done(self, res, select):
            for p, m in res.get("errs", []):
                self.log(f"失敗: {Path(p).name}  {m}", "err")
            self.log(res["msg"], "err" if res.get("errs") else "ok")
            self.end(res["msg"])
            self.bar.config(value=self.bar["maximum"])
            self.reload(select=select)
            self.refresh_usage()

        def with_scan(self, entries, then):
            """配下のファイル数・サイズを裏で数えてから then(結果) を呼ぶ(MTPでも画面を固めない)。"""
            self.set_status("確認中…")

            def job():
                res = []
                for e in entries:
                    f, d = walk_tree([e.path])
                    res.append((e, f, d))
                self.post(then, res)
            threading.Thread(target=job, daemon=True).start()

        def open_selection(self):
            ents = self.sel_entries()
            if len(ents) != 1:
                return
            e = ents[0]
            if e.is_dir:
                self.navigate(e.path)
            elif self.search_mode:
                self.navigate(e.path.parent, select=e.path)
            else:
                self.properties()

        def set_clip(self, mode):
            ents = self.sel_entries()
            if not ents or self.cur is None:
                return
            self.clip = (mode, [e.path for e in ents])
            self.set_status(f"{len(ents)} 個の項目を{'切り取り' if mode == 'cut' else 'コピー'}しました(貼り付けで実行)")
            self.render()

        def new_folder(self):
            if self.cur is None or self.search_mode or self.busy or not self.device_ok():
                return
            name = self.ask_text("新しいフォルダ", "フォルダ名", "新しいフォルダ")
            if not name:
                return
            dst = unique_path(self.cur / safe_name(name), is_dir=True)

            def work(ctx):
                os.mkdir(dst)
                return {"msg": f"フォルダを作成しました: {dst.name}", "errs": []}
            self.run_job("フォルダを作成中…", work, select=dst)

        def rename(self):
            ents = self.sel_entries()
            if len(ents) != 1 or self.busy or not self.device_ok():
                return
            e = ents[0]
            name = self.ask_text("名前の変更", "新しい名前", e.name, select_stem=not e.is_dir)
            if not name or name == e.name:
                return
            dst = e.path.with_name(safe_name(name))
            if dst.exists():
                self.info("名前を変更できません", f"「{dst.name}」は既に存在します。")
                return

            def work(ctx):
                os.rename(e.path, dst)
                return {"msg": f"名前を変更しました: {e.name} → {dst.name}", "errs": []}
            self.run_job("名前を変更中…", work, select=dst)

        def delete(self):
            ents = self.sel_entries()
            if not ents or self.busy or self.cur is None or not self.device_ok():
                return

            def after(res):
                files = [f for _, fs, _ in res for f in fs]
                dirs = [d for _, _, ds in res for d in ds]
                tot = sum(s for _, s in files)
                names = "\n".join(f"  ・{e.disp}" for e in ents[:6]) + (f"\n  …他 {len(ents) - 6} 件" if len(ents) > 6 else "")
                self.set_status("待機中")
                if not self.confirm("削除の確認",
                                    f"Walkman から {len(ents)} 個の項目({len(files)} ファイル / {len(dirs)} フォルダ、{fmt_size(tot)})を削除します。\n"
                                    f"この操作は元に戻せません。\n\n{names}", ok="削除する", danger=True):
                    return

                def work(ctx):
                    errs, n = [], len(files)
                    for i, (f, _) in enumerate(files, 1):
                        if ctx.cancel.is_set():
                            break
                        try:
                            os.remove(f)
                        except OSError as ex:
                            errs.append((f, str(ex)))
                        ctx.step(i, n, f"削除中… {i}/{n}  {f.name}")
                    for d in reversed(dirs):
                        try:
                            os.rmdir(d)
                        except OSError:
                            pass
                    return {"msg": f"削除完了: {n - len(errs)} / {n} ファイル", "errs": errs}
                self.run_job("削除中…", work)
            self.with_scan(ents, after)

        def download(self):
            ents = self.sel_entries()
            if not ents or self.busy or self.cur is None:
                return
            d = filedialog.askdirectory(title="保存先フォルダを選択")
            if not d:
                return
            dest = Path(d)

            def after(res):
                total = sum(s for _, fs, _ in res for _, s in fs)
                self.log(f"PCへ保存: {len(ents)} 項目 / {fmt_size(total)} → {dest}")

                def work(ctx):
                    ok = sk = 0
                    errs = []
                    for e, files, dirs in res:
                        base = e.path.parent
                        for dd in dirs:
                            (dest.joinpath(*[safe_name(x) for x in dd.relative_to(base).parts])).mkdir(parents=True, exist_ok=True)
                        for f, size in files:
                            if ctx.cancel.is_set():
                                raise InterruptedError
                            out = dest.joinpath(*[safe_name(x) for x in f.relative_to(base).parts])
                            try:
                                if out.exists() and out.stat().st_size == size:
                                    sk += 1
                                    ctx.bytes(size)
                                else:
                                    copy_file(f, out, ctx.bytes, ctx.cancel)
                                    ok += 1
                            except InterruptedError:
                                raise
                            except Exception as ex:  # noqa: BLE001
                                errs.append((f, str(ex)))
                    return {"msg": f"保存完了: 成功 {ok} / スキップ {sk} / 失敗 {len(errs)}", "errs": errs}
                self.run_job("保存中…", work, total_bytes=total)
            self.with_scan(ents, after)

        def upload(self, kind):
            if self.cur is None or self.search_mode or self.busy:
                return
            if kind == "files":
                paths = list(filedialog.askopenfilenames(title="追加するファイルを選択"))
            else:
                d = filedialog.askdirectory(title="追加するフォルダを選択")
                paths = [d] if d else []
            if not paths or not self.device_ok():
                return
            dest = self.cur
            ents = []
            for p in paths:
                try:
                    ents.append(Entry.of(p))
                except OSError:
                    pass

            def after(res):
                total = sum(s for _, fs, _ in res for _, s in fs)
                self.log(f"PCから追加: {len(ents)} 項目 / {fmt_size(total)} → {dest}")

                def work(ctx):
                    ok = sk = 0
                    errs = []
                    for e, files, dirs in res:
                        base = e.path.parent
                        for dd in dirs:
                            dest.joinpath(*[safe_name(x) for x in dd.relative_to(base).parts]).mkdir(parents=True, exist_ok=True)
                        for f, size in files:
                            if ctx.cancel.is_set():
                                raise InterruptedError
                            out = dest.joinpath(*[safe_name(x) for x in f.relative_to(base).parts])
                            try:
                                if out.exists() and out.stat().st_size == size:
                                    sk += 1
                                    ctx.bytes(size)
                                else:
                                    copy_file(f, out, ctx.bytes, ctx.cancel)
                                    ok += 1
                            except InterruptedError:
                                raise
                            except Exception as ex:  # noqa: BLE001
                                errs.append((f, str(ex)))
                    return {"msg": f"追加完了: 成功 {ok} / スキップ {sk} / 失敗 {len(errs)}", "errs": errs}
                self.run_job("追加中…", work, total_bytes=total)
            self.with_scan(ents, after)

        def paste(self, target=None):
            if not self.clip or self.busy:
                return
            target = Path(target) if target else self.cur
            if target is None or (self.search_mode and target == self.cur) or not self.device_ok():
                return
            mode, paths = self.clip
            ents = []
            for p in paths:
                try:
                    ents.append(Entry.of(p))
                except OSError:
                    pass
            if mode == "cut":
                self.move_entries(ents, target, from_clip=True)
                return

            def after(res):
                total = sum(s for _, fs, _ in res for _, s in fs)

                def work(ctx):
                    errs, n = [], 0
                    for e, _, _ in res:
                        if ctx.cancel.is_set():
                            raise InterruptedError
                        if e.is_dir and is_inside(target, e.path):
                            errs.append((e.path, "自分自身の中にはコピーできません"))
                            continue
                        try:
                            copy_tree(e.path, unique_path(target / e.name, e.is_dir), ctx.bytes, ctx.cancel)
                            n += 1
                        except InterruptedError:
                            raise
                        except Exception as ex:  # noqa: BLE001
                            errs.append((e.path, str(ex)))
                    return {"msg": f"コピー完了: {n} / {len(ents)} 項目", "errs": errs}
                self.run_job("コピー中…", work, total_bytes=total)
            self.with_scan(ents, after)

        def move_entries(self, ents, target, from_clip=False):
            """切り取り→貼り付け、およびドラッグ&ドロップによる移動。"""
            if self.busy or not self.device_ok():
                return
            target = Path(target)
            ents = [e for e in ents if e.path.parent != target]
            if not ents:
                self.set_status("同じフォルダには移動できません")
                return

            def work(ctx):
                errs, n = [], 0
                for i, e in enumerate(ents, 1):
                    if ctx.cancel.is_set():
                        raise InterruptedError
                    ctx.step(i, len(ents), f"移動中… {i}/{len(ents)}  {e.name}")
                    if is_inside(target, e.path):
                        errs.append((e.path, "自分自身の中には移動できません"))
                        continue
                    try:
                        move_path(e.path, unique_path(target / e.name, e.is_dir), ctx.bytes, ctx.cancel)
                        n += 1
                    except InterruptedError:
                        raise
                    except Exception as ex:  # noqa: BLE001
                        errs.append((e.path, str(ex)))
                return {"msg": f"移動完了: {n} / {len(ents)} 項目 → {target.name}", "errs": errs}
            if from_clip:
                self.clip = None
            self.run_job("移動中…", work)

        def properties(self):
            ents = self.sel_entries() or ([Entry.of(self.cur)] if self.cur is not None else [])
            if not ents:
                return

            def after(res):
                files = [f for _, fs, _ in res for f in fs]
                dirs = [d for _, _, ds in res for d in ds]
                tot = sum(s for _, s in files)
                self.set_status("待機中")
                if len(ents) == 1:
                    e = ents[0]
                    kind = "フォルダ" if e.is_dir else (e.ext + " ファイル" if e.ext else "ファイル")
                    lines = [f"名前: {e.name}", f"場所: {e.path.parent}", f"種類: {kind}",
                             f"サイズ: {fmt_size(tot)} ({tot:,} バイト)"]
                    if e.is_dir:
                        lines.append(f"内容: {len(files)} ファイル、{len(dirs) - 1} フォルダ")
                    lines.append(f"更新日時: {fmt_time(e.mtime)}")
                    self.info("プロパティ", "\n".join(lines))
                else:
                    self.info("プロパティ", f"{len(ents)} 個の項目\n合計サイズ: {fmt_size(tot)} ({tot:,} バイト)\n"
                                           f"内容: {len(files)} ファイル、{len([d for d in dirs]) } フォルダ")
            self.with_scan(ents, after)

    tlog("tkinter 読み込み完了")
    root = tk.Tk()
    tlog("Tk 起動完了")
    root.withdraw()          # 組み立てが終わるまで隠す (待ち時間はなし)
    app = App(root)
    root.app = app
    root.deiconify()
    app.shown = True
    root.after_idle(lambda: tlog("最初の描画完了"))
    root.mainloop()


def main():
    ap = argparse.ArgumentParser(description=APP_NAME)
    ap.add_argument("--cli", action="store_true", help="CLIモード")
    ap.add_argument("--list-devices", action="store_true", help="接続中のデバイスを列挙")
    ap.add_argument("-d", "--dest", help="デバイス(ストレージのルート)")
    ap.add_argument("-s", "--source", nargs="+", help="転送元のファイル/フォルダ")
    ap.add_argument("--profile", default="", help="機種名 (例: NW-S766)")
    ap.add_argument("--kinds", help="audio,lyric,video,image のカンマ区切り")
    ap.add_argument("--flat", action="store_true", help="--layout flat と同じ")
    ap.add_argument("--layout", choices=LAYOUTS, default="tags",
                    help="tags=MUSIC/作曲者/アルバム/ファイル名(既定) keep=元の構造 flat=直下")
    ap.add_argument("--artist-tag", choices=list(ARTIST_ORDERS), default="artist",
                    help="フォルダ名に使うタグ: artist(既定) / albumartist / composer(作曲者)")
    ap.add_argument("--dry-run", action="store_true")
    ap.add_argument("--ls", action="store_true", help="Walkman内のファイル一覧")
    ap.add_argument("--pull", metavar="DIR", help="Walkman内のファイルをPCの DIR へ保存")
    ap.add_argument("--rm", action="store_true", help="Walkman内のファイルを削除 (--match 必須, --yes で実行)")
    ap.add_argument("--match", help="--ls/--pull/--rm の絞り込み(パスの部分一致、大文字小文字無視)")
    ap.add_argument("--yes", action="store_true", help="確認なしで実行")
    ap.add_argument("--force", action="store_true", help="Walkman と確認できないデバイスにも書き込み/削除する")
    ap.add_argument("--extract-audio", nargs="+", metavar="FILE",
                    help="動画ファイルから音声を取り出す (システムの ffmpeg を使用。GUI の「変換」ページと同じ処理)")
    ap.add_argument("--format", choices=CONVERT_FORMATS, default="mp3",
                    help="--extract-audio の出力形式: mp3(既定) / aac(.m4a) / wav / copy(元の音声をそのままコピー)")
    ap.add_argument("--bitrate", type=int, choices=CONVERT_BITRATES, metavar="N",
                    help="mp3/aac のビットレート kbps: 128 / 192 / 256(既定) / 320")
    ap.add_argument("--out", metavar="DIR", help="--extract-audio の保存先フォルダ (既定: 動画と同じフォルダ)")
    ap.add_argument("--version", action="version", version=VERSION)
    args = ap.parse_args()
    if args.extract_audio:
        sys.exit(run_extract_cli(args))
    if args.cli or args.list_devices or args.ls or args.pull or args.rm:
        sys.exit(run_cli(args))
    # GUI: GTK4 (PyGObject) が使えればそちら、無ければ従来の tkinter 版。WALKMAN_TK=1 で tkinter を強制。
    # GTK4 は Wayland では text-input / fcitx5 の GTK モジュールで日本語入力するため、
    # Tk(XIM) + fcitx5 で起きる「起動が遅い・入力が重い」問題が起きない。
    if os.environ.get("WALKMAN_TK") in (None, "", "0"):
        here = os.path.dirname(os.path.abspath(__file__))
        if here not in sys.path:
            sys.path.insert(0, here)
        try:
            import gtk_ui
            ok = gtk_ui.available()
        except Exception as e:  # noqa: BLE001
            tlog(f"GTK4 を使えません: {e!r}")
            ok = False
        if ok:
            gtk_ui.run_gtk(sys.modules[__name__])
            return
        tlog("GTK4 が無いため tkinter 版で起動")
    run_gui()


if __name__ == "__main__":
    main()
