"""Walkman Transfer - GTK4 (PyGObject) 版の画面。

tkinter 版 (walkman_transfer.run_gui) と同じ見た目・機能を GTK4 で実装したもの。
処理(デバイス検出・転送・タグ読み取り・ファイル操作)は walkman_transfer 本体の関数をそのまま使う。

GTK4 は Wayland では text-input プロトコル / fcitx5 の GTK モジュールで日本語入力を行うため、
Tk(XIM)のように fcitx5 との組み合わせで起動や入力が重くなることがない。
"""
import os
import sys
import threading
import time
from pathlib import Path

AVAILABLE = False
HAVE_ADW = False
try:
    import gi
    gi.require_version("Gtk", "4.0")
    gi.require_version("Gdk", "4.0")
    from gi.repository import GLib
    GLib.set_prgname("walkman-transfer")       # Wayland の app_id = .desktop ファイル名 (タスクバーのアイコン用)
    GLib.set_application_name("Walkman Transfer")
    from gi.repository import Gdk, Gio, GObject, Gtk, Pango
    try:
        gi.require_version("Adw", "1")
        from gi.repository import Adw
        HAVE_ADW = True
    except (ValueError, ImportError):
        Adw = None
    AVAILABLE = True
except (ImportError, ValueError):
    pass

# walkman_transfer 本体から使う名前 (run_gtk で差し込む。処理を二重に持たないため)
_CORE_NAMES = (
    "APP_NAME", "VERSION", "THEMES", "PROFILES", "LAYOUTS", "LAYOUT_LABELS", "ARTIST_ORDERS", "ARTIST_LABELS",
    "UNKNOWN_ARTIST", "UNKNOWN_ALBUM", "SVG_FALLBACK_PNG", "tlog", "low_priority", "device_signature",
    "load_config", "save_setting", "pick_profile", "detect_devices", "Device", "collect", "plan_dest",
    "transfer", "library_roots", "list_dir", "walk_tree", "Entry", "unique_path", "copy_tree", "copy_file",
    "move_path", "is_inside", "safe_name", "fmt_size", "fmt_eta", "fmt_time", "natkey", "svg_source",
    "find_dir_ci", "ffmpeg_tools", "probe_media", "extract_audio", "fmt_duration", "CONVERT_IN_EXT", "CONVERT_FORMATS",
    "CONVERT_LABELS", "CONVERT_BITRATES", "CONVERT_DEFAULT_BITRATE", "FFMPEG_INSTALL",
)


def available():
    """GTK4 が使え、画面(Wayland/X11)にも接続できるか。"""
    if not AVAILABLE:
        return False
    try:
        if not Gtk.is_initialized():
            Gtk.init_check()
        return Gdk.Display.get_default() is not None
    except Exception:  # noqa: BLE001
        return False


# ---------------------------------------------------------------- CSS (THEMES の色から生成)
def make_css(C):
    return """
window.wt, window.wt-dialog { background: %(bg)s; color: %(fg)s; font-size: 10pt;
    font-family: "Noto Sans CJK JP", "Noto Sans JP", "Source Han Sans", "IPAexGothic", "IPAGothic", sans-serif; }
window.wt-dialog { background: %(card)s; }
headerbar.wt-head { background: %(head)s; color: %(fg)s; box-shadow: inset 0 -1px %(line)s; border: none;
    min-height: 46px; padding: 0 6px; }
headerbar.wt-head:backdrop { background: %(head)s; }
window.wt-dialog headerbar { background: %(head)s; color: %(fg)s; box-shadow: inset 0 -1px %(line)s; border: none; }
label.wt-headtitle { font-weight: bold; font-size: 11pt; color: %(fg)s; }
button.wt-themebtn { background: %(head)s; border: 1px solid %(head)s; border-radius: 4px; min-width: 32px;
    min-height: 28px; padding: 0; box-shadow: none; outline: none; }
button.wt-themebtn:hover { background: %(btn_h)s; border-color: %(btn_bd_h)s; }

.wt-side { background: %(side)s; }
.wt-vline { background: %(line)s; min-width: 1px; }
.wt-hline { background: %(line)s; min-height: 1px; }
.wt-sep { background: %(sep)s; min-height: 1px; }
.wt-vsep { background: %(frame)s; min-width: 1px; }
.wt-fline { background: %(frame)s; min-height: 1px; }
label.wt-brand { color: %(acc)s; font-weight: bold; font-size: 14pt; }
label.wt-mute { color: %(mute)s; }
label.wt-hint { color: %(mute)s; font-size: 9pt; }
label.wt-bold { font-weight: bold; }
label.wt-group { font-weight: bold; font-size: 11pt; }
label.wt-rowtitle { font-size: 10pt; }
label.wt-rowsub { color: %(mute)s; font-size: 9pt; }
label.wt-dlgtitle { font-weight: bold; font-size: 12pt; }
label.wt-ok { color: %(ok)s; } label.wt-warn { color: %(warn)s; } label.wt-dangerfg { color: %(danger)s; }
label.wt-acc { color: %(acc)s; }
label.wt-dot { font-weight: bold; }

.wt-navbox { border: 1px solid %(frame)s; background: %(side)s; }
button.wt-nav { background: %(side)s; color: %(fg)s; border: none; border-radius: 0; box-shadow: none;
    padding: 12px 18px; min-height: 0; font-size: 11pt; font-weight: normal; outline: none; }
button.wt-nav label { font-weight: normal; }
button.wt-nav:hover { background: %(btn_h)s; box-shadow: inset 4px 0 %(btn_h)s; }
button.wt-nav.active { background: %(card)s; color: %(acc)s; box-shadow: inset 4px 0 %(acc)s; }
button.wt-nav.active label { font-weight: bold; }

.wt-card { background: %(card)s; border: 1px solid %(frame)s; }
.wt-band-acc { background: %(acc)s; } .wt-band-band2 { background: %(band2)s; } .wt-band-warn { background: %(warn)s; }
label.wt-mono { font-family: monospace; font-size: 9.5pt; }
.wt-listcard.wt-dropcard { border-color: %(acc)s; background: %(drop)s; }
.wt-prefrow { background: %(card)s; padding: 5px 12px; min-height: 26px; }

button.wt-btn { background: %(btn)s; color: %(fg)s; border: 1px solid %(btn_bd)s; border-radius: 3px;
    box-shadow: none; padding: 7px 16px; min-height: 0; min-width: 0; font-weight: normal; outline: none;
    filter: none; opacity: 1; }
button.wt-btn label { font-weight: normal; }
button.wt-btn:hover { background: %(btn_h)s; border-color: %(btn_bd_h)s; }
button.wt-btn:active { background: %(btn_h)s; }
button.wt-btn:focus-visible { border-color: %(acc)s; }
button.wt-btn:disabled { background: %(btn_dis)s; color: %(dis)s; border-color: %(bd_dis)s; }
button.wt-btn:disabled label { color: %(dis)s; opacity: 1; filter: none; }
button.wt-tool { padding: 4px 7px; }
button.wt-accent { background: %(acc)s; color: %(acc_fg)s; border-color: #d9620c; padding: 8px 20px; }
button.wt-accent label { font-weight: bold; font-size: 11pt; color: %(acc_fg)s; }
button.wt-accent:hover, button.wt-accent:active { background: %(acc_h)s; border-color: #b8500a; }
button.wt-danger { background: %(danger_bg)s; color: %(danger_fg)s; border-color: %(danger)s; }
button.wt-danger label { color: %(danger_fg)s; }
button.wt-danger:hover, button.wt-danger:active { background: %(danger)s; border-color: %(danger)s; }
button.wt-danger:hover label, button.wt-danger:active label { color: #ffffff; }
button.wt-danger:disabled { background: %(btn_dis)s; border-color: %(bd_dis)s; }

dropdown.wt-dd > button { background: %(btn)s; color: %(fg)s; border: 1px solid %(btn_bd)s; border-radius: 3px;
    box-shadow: none; padding: 5px 8px; min-height: 0; font-weight: normal; outline: none; }
dropdown.wt-dd > button:hover { border-color: %(btn_bd_h)s; background: %(btn_h)s; }
dropdown.wt-dd > button:focus-visible, dropdown.wt-dd > button:checked { border-color: %(acc)s; }
dropdown.wt-dd:disabled > button { background: %(card2)s; color: %(dis)s; border-color: %(line)s; }
dropdown.wt-dd:disabled > button label { color: %(dis)s; }
dropdown.wt-dd label { font-weight: normal; }
dropdown.wt-dd popover > contents { background: %(card2)s; color: %(fg)s; }
dropdown.wt-dd popover listview, dropdown.wt-dd popover listview > row { background: transparent; color: %(fg)s; }
dropdown.wt-dd popover listview > row:hover, dropdown.wt-dd popover listview > row:selected {
    background: %(acc)s; color: %(acc_fg)s; }
dropdown.wt-dd popover listview > row:hover label, dropdown.wt-dd popover listview > row:selected label {
    color: %(acc_fg)s; }

entry.wt-entry { background: %(btn)s; color: %(fg)s; border: 1px solid %(btn_bd)s; border-radius: 3px;
    box-shadow: none; outline: none; padding: 0 7px; min-height: 32px; caret-color: %(fg)s; }
entry.wt-entry:hover { border-color: %(btn_bd_h)s; }
entry.wt-entry:focus-within { border-color: %(acc)s; }
entry.wt-entry > text > selection { background: %(acc)s; color: %(acc_fg)s; }

switch { background: %(sw_off)s; border: 1px solid %(btn_bd)s; box-shadow: none; outline: none; }
switch:hover { border-color: %(btn_bd_h)s; }
switch:checked { background: %(acc)s; border-color: %(acc_h)s; }
switch:checked:hover { background: %(acc_h)s; }
switch > slider { background: #ffffff; border: 1px solid %(btn_bd)s; box-shadow: none; }
switch:checked > slider { border-color: #ffffff; }
switch > image { color: transparent; }

progressbar.wt-bar > trough { background: %(card2)s; border: 1px solid %(btn_bd)s; border-radius: 0;
    min-height: 9px; }
progressbar.wt-bar > trough > progress { background: %(acc)s; border-radius: 0; min-height: 9px; border: none; margin: 0; min-width: 0; }
progressbar.wt-usage > trough { min-height: 7px; }
progressbar.wt-usage > trough > progress { min-height: 7px; }

.wt-listcard { background: %(card)s; border: 1px solid %(frame)s; }
listview.wt-list, listbox.wt-srclist { background: %(card)s; color: %(fg)s; }
listview.wt-list > row, listbox.wt-srclist > row { border-bottom: 1px solid %(sep)s; padding: 0; min-height: 31px;
    background: transparent; outline: none; border-radius: 0; margin: 0; }
listview.wt-list > row:hover, listbox.wt-srclist > row:hover { background: alpha(%(fg)s, 0.04); }
listview.wt-list > row:selected, listbox.wt-srclist > row:selected { background: %(sel)s; }
listview.wt-list > row:selected label, listbox.wt-srclist > row:selected label { color: %(sel_fg)s; }
listview.wt-list > row.wt-drop { background: %(drop)s; }
listview.wt-list label.wt-file { color: %(file_fg)s; }
listview.wt-list label.wt-cut, listview.wt-list > row:selected label.wt-cut { color: %(dis)s; }
label.wt-placeholder { color: %(mute)s; }
.wt-colhead { background: %(card2)s; }
button.wt-colbtn { background: %(card2)s; color: %(fg)s; border: none; border-radius: 0; box-shadow: none;
    padding: 7px 10px; min-height: 0; outline: none; }
button.wt-colbtn:hover { background: %(btn_h)s; }
button.wt-colbtn label { font-weight: bold; font-size: 9pt; }

.wt-crumbs { background: %(card2)s; border: 1px solid %(btn_bd)s; border-radius: 3px; min-height: 32px; }
button.wt-crumb { background: transparent; border: none; box-shadow: none; padding: 3px 7px; min-height: 0;
    min-width: 0; border-radius: 0; outline: none; }
button.wt-crumb label { color: %(mute)s; font-weight: normal; }
button.wt-crumb.last label { color: %(fg)s; font-weight: bold; }
button.wt-crumb:hover label { color: %(acc)s; }
button.wt-crumb.wt-drop { background: %(drop)s; }
label.wt-crumbsep { color: %(mute)s; }
label.wt-crumbsearch { color: %(acc)s; font-weight: bold; padding: 0 7px; }

textview.wt-log, textview.wt-log > text { background: %(card)s; color: %(mute)s; font-size: 9pt; }
.wt-logframe { border: 1px solid %(frame)s; background: %(card)s; }

popover.wt-menu > contents { background: %(card2)s; color: %(fg)s; padding: 3px 0; border-radius: 3px;
    border: 1px solid %(frame)s; }
popover.wt-menu > arrow { background: %(card2)s; }
button.wt-menuitem { background: transparent; color: %(fg)s; border: none; border-radius: 0; box-shadow: none;
    padding: 5px 18px; min-height: 0; outline: none; }
button.wt-menuitem label { font-weight: normal; color: %(fg)s; }
button.wt-menuitem:hover { background: %(acc)s; }
button.wt-menuitem:hover label { color: %(acc_fg)s; }
button.wt-menuitem:disabled label { color: %(dis)s; }
.wt-menusep { background: %(sep)s; min-height: 1px; margin: 3px 0; }
.wt-ghost { background: %(acc)s; color: %(acc_fg)s; padding: 4px 10px; }
tooltip, tooltip.background { background: %(card2)s; color: %(fg)s; border: 1px solid %(frame)s; }
tooltip label { color: %(fg)s; }
""" % C


# ---------------------------------------------------------------- アイコン (外部画像なし。Tk 版と同じ点描を 2 倍で)
def _tex_rgba(w, h, rects, scale=2):
    W, H = w * scale, h * scale
    buf = bytearray(W * H * 4)
    for color, (x0, y0, x1, y1) in rects:
        c = color.lstrip("#")
        rgba = bytes((int(c[0:2], 16), int(c[2:4], 16), int(c[4:6], 16), 255))
        line = rgba * ((x1 - x0) * scale)
        for y in range(y0 * scale, y1 * scale):
            o = (y * W + x0 * scale) * 4
            buf[o:o + len(line)] = line
    return Gdk.MemoryTexture.new(W, H, Gdk.MemoryFormat.R8G8B8A8, GLib.Bytes.new(bytes(buf)), W * 4)


def type_icons(C):
    w = "#ffffff"
    folder = [("#d99a1a", (1, 3, 8, 5)), ("#f2b233", (1, 5, 17, 15)), ("#ffd166", (1, 5, 17, 6))]
    audio = [(C["acc"], (2, 2, 16, 16)), (w, (9, 5, 11, 12)), (w, (6, 11, 10, 14)), (w, (10, 5, 13, 7))]
    video = [("#4c8dff", (2, 3, 16, 15))] + [(w, (7, y, 7 + min(y - 5, 13 - y) + 1, y + 1)) for y in range(5, 14)]
    image = ([("#3fb950", (2, 3, 16, 15)), (w, (11, 5, 13, 7))]
             + [(w, (8 - (y - 8), y, 9 + (y - 8), y + 1)) for y in range(8, 12)] + [(w, (4, 12, 14, 13))])
    plain = [(C["mute"], (3, 1, 15, 17)), (C["card"], (4, 2, 14, 16)), (C["mute"], (6, 6, 12, 7)),
             (C["mute"], (6, 9, 12, 10)), (C["mute"], (6, 12, 10, 13))]
    pl = _tex_rgba(18, 18, plain)
    return {"dir": _tex_rgba(18, 18, folder), "audio": _tex_rgba(18, 18, audio), "video": _tex_rgba(18, 18, video),
            "image": _tex_rgba(18, 18, image), "lyric": pl, "file": pl}


def svg_texture(name, color, core_svg_source, fallback):
    """SVG → テクスチャ (gdk-pixbuf の SVG 読み込み → rsvg-convert → 同梱 PNG の順)。40px で作り 20px で表示。"""
    svg = core_svg_source(name).replace("currentColor", color).replace("COLOR", color).encode("utf-8")
    try:
        gi.require_version("GdkPixbuf", "2.0")
        from gi.repository import GdkPixbuf
        ld = GdkPixbuf.PixbufLoader()
        ld.set_size(40, 40)
        ld.write(svg)
        ld.close()
        pb = ld.get_pixbuf()
        if pb is not None:
            return Gdk.Texture.new_for_pixbuf(pb)
    except Exception:  # noqa: BLE001
        pass
    try:
        import shutil
        import subprocess
        if shutil.which("rsvg-convert"):
            png = subprocess.run(["rsvg-convert", "-w", "40", "-h", "40"], input=svg, stdout=subprocess.PIPE,
                                 stderr=subprocess.DEVNULL, timeout=5).stdout
            if png:
                return Gdk.Texture.new_from_bytes(GLib.Bytes.new(png))
    except Exception:  # noqa: BLE001
        pass
    if (name, color) in fallback:
        try:
            import base64
            return Gdk.Texture.new_from_bytes(GLib.Bytes.new(base64.b64decode(fallback[(name, color)])))
        except Exception:  # noqa: BLE001
            pass
    return None


def run_gtk(core, on_ready=None):
    """GTK4 版を起動する。core = walkman_transfer モジュール。on_ready(app) はテスト用。"""
    g = globals()
    for n in _CORE_NAMES:
        g[n] = getattr(core, n)
    tlog("GTK 読み込み完了")
    if HAVE_ADW:
        Adw.init()
    app = GtkApp(on_ready)
    app.loop.run()
    return app


if AVAILABLE:
    class Item(GObject.Object):
        """ListView 用に Entry を包む。"""
        __gtype_name__ = "WalkmanTransferItem"

        def __init__(self, e):
            super().__init__()
            self.e = e

    def _clear(box):
        c = box.get_first_child()
        while c is not None:
            n = c.get_next_sibling()
            box.remove(c)
            c = n

    def _label(text="", *classes, xalign=0.0, **kw):
        lb = Gtk.Label(label=text, xalign=xalign, **kw)
        for c in classes:
            lb.add_css_class(c)
        return lb

    def _button(text, cmd, *classes):
        b = Gtk.Button(label=text)
        b.add_css_class("wt-btn")
        for c in classes:
            b.add_css_class(c)
        if cmd is not None:
            b.connect("clicked", lambda *_: cmd())
        return b

    def _box(vertical=False, spacing=0, *classes):
        b = Gtk.Box(orientation=Gtk.Orientation.VERTICAL if vertical else Gtk.Orientation.HORIZONTAL, spacing=spacing)
        for c in classes:
            b.add_css_class(c)
        return b

    def _margins(w, l=0, t=0, r=0, b=0):
        w.set_margin_start(l)
        w.set_margin_top(t)
        w.set_margin_end(r)
        w.set_margin_bottom(b)
        return w

    def _line(cls, vertical=False):
        w = Gtk.Box()
        w.add_css_class(cls)
        if vertical:
            w.set_vexpand(False)
        return w

    def _dropdown(labels, max_chars):
        model = Gtk.StringList.new(list(labels))
        dd = Gtk.DropDown(model=model)
        dd.add_css_class("wt-dd")

        def setup(f, li, ell):
            lb = Gtk.Label(xalign=0)
            if ell:
                lb.set_ellipsize(Pango.EllipsizeMode.END)
                lb.set_max_width_chars(max_chars)
                lb.set_width_chars(min(max_chars, 8))
                lb.set_hexpand(True)
            li.set_child(lb)

        def bind(f, li):
            it = li.get_item()
            li.get_child().set_text(it.get_string() if it is not None else "")
        f1 = Gtk.SignalListItemFactory()
        f1.connect("setup", setup, True)
        f1.connect("bind", bind)
        f2 = Gtk.SignalListItemFactory()
        f2.connect("setup", setup, False)
        f2.connect("bind", bind)
        dd.set_factory(f1)
        if hasattr(dd, "set_list_factory"):
            dd.set_list_factory(f2)
        return dd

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

    class ConvItem:
        """変換ページの1件 (動画ファイル)。"""
        def __init__(self, path):
            self.path, self.info, self.state, self.out, self.removed = path, None, "wait", None, False

    class GtkApp:
        PAGE_TITLES = {"transfer": "PC から Walkman へ転送", "library": "Walkman のライブラリ",
                       "convert": "動画から音声を取り出す"}

        def __init__(self, on_ready=None):
            self.loop = GLib.MainLoop()
            self.cfg = load_config()
            self.mode = self.cfg.get("theme") if self.cfg.get("theme") in THEMES else "dark"
            self.C = dict(THEMES[self.mode])
            self.devices, self.manual, self.dev_sig = [], [], None
            self.sources = []
            self.cancel = threading.Event()
            self.busy = False
            self.polling = False
            self.cur, self.hist, self.hidx = None, [None], 0
            self.roots, self.entries = [], []
            self.item_of = {}
            self.sort_key, self.sort_rev = "name", False
            self.search_mode = False
            self.load_gen, self.auto_enter, self.sel_after = 0, True, None
            self.clip = None
            self.profile = PROFILES["default"]
            self.verified = set()
            self.dev_cheap, self.dev_full_t = None, 0.0
            self._pop_job = None
            self._quiet = False
            self._drag_ents = None
            self.rows = []           # ListView の行ウィジェット(テーマ切替でアイコンを差し替える)
            self.on_ready = on_ready
            self.cur_page = "transfer"
            self.combo_off = 0

            disp = Gdk.Display.get_default()
            self.css = Gtk.CssProvider()
            self._load_css()
            add = getattr(Gtk, "style_context_add_provider_for_display", None) or \
                Gtk.StyleContext.add_provider_for_display
            add(disp, self.css, Gtk.STYLE_PROVIDER_PRIORITY_APPLICATION + 1)
            self._apply_scheme()
            self.icons = type_icons(self.C)
            self.svg_cache = {}
            tlog("CSS / アイコン準備完了")
            self.build()
            tlog("画面の組み立て完了")
            self.win.connect("map", self._on_map)
            self.win.present()

        # ------------------------------------------------------------ テーマ
        def _load_css(self):
            css = make_css(self.C)
            if hasattr(self.css, "load_from_string"):
                self.css.load_from_string(css)
            else:
                try:
                    self.css.load_from_data(css, -1)
                except TypeError:
                    self.css.load_from_data(css.encode("utf-8"))

        def _apply_scheme(self):
            dark = self.mode == "dark"
            if HAVE_ADW:
                Adw.StyleManager.get_default().set_color_scheme(
                    Adw.ColorScheme.FORCE_DARK if dark else Adw.ColorScheme.FORCE_LIGHT)
            else:
                st = Gtk.Settings.get_default()
                if st is not None:
                    st.set_property("gtk-application-prefer-dark-theme", dark)

        def theme_icon(self, name, color):
            key = (name, color)
            if key not in self.svg_cache:
                self.svg_cache[key] = svg_texture(name, color, svg_source, SVG_FALLBACK_PNG)
            return self.svg_cache[key]

        def paint_theme_btn(self):
            name = "sun" if self.mode == "dark" else "moon"
            tex = self.theme_icon(name, self.C["icon"])
            if tex is not None:
                img = Gtk.Image.new_from_paintable(tex)
                img.set_pixel_size(20)
                self.theme_btn.set_child(img)
            else:
                self.theme_btn.set_child(Gtk.Label(label="☀" if self.mode == "dark" else "☾"))
            self.theme_btn.set_tooltip_text("ライトモードにする" if self.mode == "dark" else "ダークモードにする")

        def set_theme(self, mode, save=True):
            """CSS を差し替えるだけ。GTK は次のフレームで全体を一度に描き直すので、ちらつかない。"""
            self.mode = mode
            self.C.clear()
            self.C.update(THEMES[mode])
            self._load_css()
            self._apply_scheme()
            self.icons = type_icons(self.C)
            for row in self.rows:
                li = getattr(row, "_li", None)
                it = li.get_item() if li is not None else None
                if it is not None:
                    row._img.set_from_paintable(self.icon_for(it.e))
            for row in self.src_rows():
                row._img.set_from_paintable(self.icons["dir"] if os.path.isdir(row._path) else self.icons["audio"])
            for it in getattr(self, "conv_items", []):
                it.w_img.set_from_paintable(self.icons["video"])
            self.tag_err.set_property("foreground", self.C["err"])
            self.tag_ok.set_property("foreground", self.C["ok"])
            self.paint_theme_btn()
            self.paint_dev_card()
            if save:
                save_setting("theme", mode)

        def toggle_theme(self):
            self.set_theme("light" if self.mode == "dark" else "dark")

        # ------------------------------------------------------------ レイアウト
        def build(self):
            win = Gtk.Window(title=f"{APP_NAME} {VERSION}")
            win.add_css_class("wt")
            win.set_default_size(1140, 760)
            win.set_size_request(960, 680)
            try:
                win.set_icon_name("walkman-transfer")
            except Exception:  # noqa: BLE001
                pass
            win.connect("close-request", self._on_close)
            self.win = win

            # 上部バー (GNOME 風: 少し灰色・フラット・下に 1px の線)。ページ名は中央、テーマ切替は右端
            head = Gtk.HeaderBar()
            head.add_css_class("wt-head")
            self.head_title = _label(APP_NAME, "wt-headtitle", xalign=0.5)
            head.set_title_widget(self.head_title)
            self.theme_btn = Gtk.Button()
            self.theme_btn.add_css_class("wt-themebtn")
            self.theme_btn.set_valign(Gtk.Align.CENTER)
            self.theme_btn.set_cursor_from_name("pointer")
            self.theme_btn.connect("clicked", lambda *_: self.toggle_theme())
            head.pack_end(self.theme_btn)
            win.set_titlebar(head)
            self.paint_theme_btn()

            main = _box(False)
            win.set_child(main)

            # ---- サイドバー
            side = _box(True, 0, "wt-side")
            side.set_size_request(220, -1)
            main.append(side)
            side.append(_margins(_label("WALKMAN", "wt-brand"), 20, 22, 20, 0))
            side.append(_margins(_label(f"Transfer  v{VERSION}", "wt-mute"), 20, 0, 20, 22))
            navbox = _box(True, 0, "wt-navbox")
            _margins(navbox, 12, 0, 12, 0)
            side.append(navbox)
            self.nav = {}
            for i, (key, label) in enumerate((("transfer", "転送"), ("library", "ライブラリ"), ("convert", "変換"))):
                if i:
                    navbox.append(_line("wt-sep"))
                b = Gtk.Button()
                b.set_child(_label(label))
                b.add_css_class("wt-nav")
                b.set_cursor_from_name("pointer")
                b.connect("clicked", lambda *_, k=key: self.show(k))
                navbox.append(b)
                self.nav[key] = b
            spacer = Gtk.Box()
            spacer.set_vexpand(True)
            side.append(spacer)
            card = _box(True, 0, "wt-card")
            _margins(card, 12, 14, 12, 14)
            inner = _margins(_box(True, 0), 12, 10, 12, 10)
            card.append(inner)
            side.append(card)
            self.dev_dot = _label("● 未接続", "wt-dot", "wt-mute")
            inner.append(self.dev_dot)
            self.dev_name = _label("", "wt-mute", wrap=True)
            self.dev_name.set_wrap_mode(Pango.WrapMode.WORD_CHAR)
            self.dev_name.set_max_width_chars(1)
            self.dev_name.set_width_chars(1)
            _margins(self.dev_name, 0, 2, 0, 6)
            inner.append(self.dev_name)
            self.usage_bar = Gtk.ProgressBar()
            self.usage_bar.add_css_class("wt-bar")
            self.usage_bar.add_css_class("wt-usage")
            inner.append(self.usage_bar)
            self.usage_lbl = _margins(_label("", "wt-mute"), 0, 4, 0, 0)
            inner.append(self.usage_lbl)

            main.append(_line("wt-vline"))

            # ---- 右側
            right = _box(True, 0)
            right.set_hexpand(True)
            main.append(right)
            top = _margins(_box(False, 0), 24, 18, 24, 6)
            right.append(top)
            top.append(_margins(_label("デバイス", "wt-bold"), 0, 0, 10, 0))
            self.combo = _dropdown([], 10)
            self.combo.set_hexpand(True)
            self.combo.connect("notify::selected", self._combo_changed)
            top.append(self.combo)
            top.append(_margins(_button("再検出", self.force_refresh), 10, 0, 0, 0))
            top.append(_margins(_button("フォルダ指定…", self.choose_dest), 6, 0, 0, 0))

            self.pages = Gtk.Stack()
            self.pages.set_transition_type(Gtk.StackTransitionType.NONE)
            self.pages.set_vexpand(True)
            right.append(self.pages)
            self.pages.add_named(self.build_transfer(), "transfer")
            self.pages.add_named(self.build_library(), "library")
            self.pages.add_named(self.build_convert(), "convert")

            bot = Gtk.Grid()
            _margins(bot, 24, 8, 24, 16)
            right.append(bot)
            self.status_lbl = _label("待機中", "wt-mute", ellipsize=Pango.EllipsizeMode.END, hexpand=True)
            bot.attach(self.status_lbl, 0, 0, 1, 1)
            self.bar = Gtk.ProgressBar()
            self.bar.add_css_class("wt-bar")
            self.bar.set_hexpand(True)
            _margins(self.bar, 0, 6, 0, 0)
            bot.attach(self.bar, 0, 1, 1, 1)
            self.stop_btn = _button("中止", self.cancel.set)
            self.stop_btn.set_size_request(124, -1)
            self.stop_btn.set_sensitive(False)
            self.stop_btn.set_valign(Gtk.Align.END)
            _margins(self.stop_btn, 12, 0, 0, 0)
            bot.attach(self.stop_btn, 1, 0, 1, 2)
            self.show("transfer")

        def page_header(self, desc):
            """ページ名は上部バーに出すので、ここは説明文だけ"""
            return _label(desc, "wt-mute")

        # ---- 設定項目 (枠・左の色帯・行ごとの区切り線)
        def pref_group(self, title, band):
            wrap = _box(True, 0)
            wrap.set_hexpand(True)
            t = _margins(_box(False, 7), 0, 0, 0, 6)
            sq = Gtk.Box()
            sq.add_css_class(f"wt-band-{band}")
            sq.set_size_request(10, 10)
            sq.set_valign(Gtk.Align.CENTER)
            t.append(sq)
            t.append(_label(title, "wt-group"))
            wrap.append(t)
            box = _box(False, 0, "wt-card")
            box.set_vexpand(True)
            strip = Gtk.Box()
            strip.add_css_class(f"wt-band-{band}")
            strip.set_size_request(4, -1)
            box.append(strip)
            rows = _box(True, 0)
            rows.set_hexpand(True)
            box.append(rows)
            wrap.append(box)
            rows.n = 0
            wrap.rows = rows
            return wrap

        def _pref_row(self, group, title, sub):
            rows = group.rows
            if rows.n:
                rows.append(_line("wt-sep"))
            row = _box(False, 0, "wt-prefrow")
            texts = _box(True, 0)
            texts.set_hexpand(True)
            texts.set_valign(Gtk.Align.CENTER)
            texts.append(_label(title, "wt-rowtitle"))
            if sub:
                texts.append(_label(sub, "wt-rowsub"))
            row.append(texts)
            rows.append(row)
            rows.n += 1
            return row

        def pref_switch(self, group, title, sub, active, command=None):
            row = self._pref_row(group, title, sub)
            sw = Gtk.Switch(active=active)
            sw.set_valign(Gtk.Align.CENTER)
            _margins(sw, 10, 0, 0, 0)
            sw.set_cursor_from_name("pointer")
            row.append(sw)
            if command:
                sw.connect("notify::active", lambda *_: command())
            gc = Gtk.GestureClick()       # 行のどこを押しても切り替わる

            def click(gest, n, x, y):
                w = row.pick(x, y, Gtk.PickFlags.DEFAULT)
                while w is not None and w is not row:
                    if w is sw:
                        return
                    w = w.get_parent()
                sw.set_active(not sw.get_active())
            gc.connect("released", click)
            row.add_controller(gc)
            row.set_cursor_from_name("pointer")
            return sw

        def pref_combo(self, group, title, labels, current, max_chars):
            row = self._pref_row(group, title, None)
            dd = _dropdown(labels, max_chars)
            dd.set_selected(list(labels).index(current))
            dd.set_valign(Gtk.Align.CENTER)
            _margins(dd, 10, 0, 0, 0)
            row.append(dd)
            return dd

        # ---- 転送ページ
        def build_transfer(self):
            cfg = self.cfg
            p = _margins(_box(True, 0), 24, 10, 24, 0)
            p.append(self.page_header("フォルダやファイルを追加して「転送開始」を押します。"))
            lay0 = cfg.get("layout") if cfg.get("layout") in LAYOUTS else "tags"
            ord0 = cfg.get("artist_tag") if cfg.get("artist_tag") in ARTIST_ORDERS else "artist"

            groups = Gtk.Grid(column_homogeneous=True, column_spacing=12)
            _margins(groups, 0, 12, 0, 0)
            p.append(groups)
            g1 = self.pref_group("転送するファイル", "acc")
            self.sw_audio = self.pref_switch(g1, "音声", "MP3・FLAC・WAV など + 歌詞 (.lrc)", True, self.update_summary)
            self.sw_video = self.pref_switch(g1, "動画  (Android 機のみ)", None, False, self.update_summary)
            self.sw_image = self.pref_switch(g1, "画像  (Android 機のみ)", None, False, self.update_summary)
            groups.attach(g1, 0, 0, 2, 1)
            g2 = self.pref_group("保存のしかた", "band2")
            self.sw_skip = self.pref_switch(g2, "同じサイズのファイルは省略", "転送済みの曲を飛ばします", True)
            self.cb_layout = self.pref_combo(g2, "フォルダ構成", [LAYOUT_LABELS[k] for k in LAYOUTS],
                                             LAYOUT_LABELS[lay0], 30)
            self.cb_order = self.pref_combo(g2, "フォルダ名の基準", [ARTIST_LABELS[k] for k in ARTIST_ORDERS],
                                            ARTIST_LABELS[ord0], 14)
            groups.attach(g2, 2, 0, 3, 1)
            self.lay_hint = _margins(_label("", "wt-hint", ellipsize=Pango.EllipsizeMode.END), 0, 6, 0, 8)
            p.append(self.lay_hint)
            for cb in (self.cb_layout, self.cb_order):
                cb.connect("notify::selected", lambda *_: self.on_layout_changed())
            self.on_layout_changed(save=False)

            card = _box(True, 0, "wt-listcard")
            card.set_vexpand(True)
            card.set_size_request(-1, 150)
            p.append(card)
            tb = _margins(_box(False, 6), 10, 8, 10, 8)
            tb.append(_margins(_label("転送する項目", "wt-rowtitle", "wt-bold"), 2, 0, 6, 0))
            for text, cmd, danger in (("＋ フォルダ追加", self.add_folder, False), ("＋ ファイル追加", self.add_files, False),
                                      ("選択を削除", self.remove_src, False), ("クリア", self.clear_src, True)):
                b = _button(text, cmd, "wt-tool", *(["wt-danger"] if danger else []))
                tb.append(b)
            card.append(tb)
            card.append(_line("wt-fline"))
            ov = Gtk.Overlay()
            ov.set_vexpand(True)
            sc = Gtk.ScrolledWindow()
            sc.add_css_class("wt-scroll")
            sc.set_policy(Gtk.PolicyType.NEVER, Gtk.PolicyType.AUTOMATIC)
            self.src_list = Gtk.ListBox()
            self.src_list.add_css_class("wt-srclist")
            self.src_list.set_selection_mode(Gtk.SelectionMode.MULTIPLE)
            sc.set_child(self.src_list)
            ov.set_child(sc)
            kc = Gtk.EventControllerKey()
            kc.connect("key-pressed", lambda c, kv, kcode, st: (self.remove_src(), True)[1]
                       if kv in (Gdk.KEY_Delete, Gdk.KEY_KP_Delete) else False)
            self.src_list.add_controller(kc)
            self.src_empty = _label("ここにフォルダ/ファイルを追加してください\n(上の「＋ フォルダ追加」から)",
                                    "wt-placeholder", xalign=0.5, justify=Gtk.Justification.CENTER)
            self.src_empty.set_halign(Gtk.Align.CENTER)
            self.src_empty.set_valign(Gtk.Align.CENTER)
            self.src_empty.set_can_target(False)
            ov.add_overlay(self.src_empty)
            card.append(ov)

            foot = _margins(_box(False, 0), 0, 10, 0, 0)
            self.summary = _label("", "wt-bold", hexpand=True)
            foot.append(self.summary)
            self.go_btn = _button("転送開始", self.start_transfer, "wt-accent")
            foot.append(self.go_btn)
            p.append(foot)

            lf = _margins(_box(True, 0, "wt-logframe"), 0, 10, 0, 0)
            lsc = Gtk.ScrolledWindow()
            lsc.add_css_class("wt-scroll")
            lsc.set_policy(Gtk.PolicyType.NEVER, Gtk.PolicyType.AUTOMATIC)
            lsc.set_size_request(-1, 68)
            self.logbox = Gtk.TextView(editable=False, cursor_visible=False, wrap_mode=Gtk.WrapMode.WORD_CHAR)
            self.logbox.add_css_class("wt-log")
            for f in ("left", "right"):
                getattr(self.logbox, f"set_{f}_margin")(10)
            self.logbox.set_top_margin(6)
            self.logbox.set_bottom_margin(6)
            buf = self.logbox.get_buffer()
            self.tag_err = buf.create_tag("err", foreground=self.C["err"])
            self.tag_ok = buf.create_tag("ok", foreground=self.C["ok"])
            lsc.set_child(self.logbox)
            lf.append(lsc)
            p.append(lf)
            return p

        # ---- ライブラリ(ファイルマネージャ)ページ
        def build_library(self):
            p = _margins(_box(True, 0), 24, 10, 24, 0)
            head = _box(False, 0)
            d = self.page_header("フォルダ単位で表示します。右クリックやドラッグで整理できます。")
            d.set_hexpand(True)
            head.append(d)
            self.lib_summary = _label("", "wt-mute", xalign=1)
            self.lib_summary.set_valign(Gtk.Align.END)
            head.append(self.lib_summary)
            p.append(head)

            nav = _margins(_box(False, 0), 0, 12, 0, 6)
            p.append(nav)
            self.b_back = _button("←", self.go_back, "wt-tool")
            self.b_fwd = _button("→", self.go_forward, "wt-tool")
            self.b_up = _button("↑", self.go_up, "wt-tool")
            for b in (self.b_back, self.b_fwd, self.b_up):
                b.set_size_request(42, -1)
                nav.append(_margins(b, 0, 0, 4, 0))
            self.crumbs = _box(False, 0, "wt-crumbs")
            self.crumbs.set_hexpand(True)
            _margins(self.crumbs, 6, 0, 8, 0)
            nav.append(self.crumbs)
            self.search = Gtk.Entry()
            self.search.add_css_class("wt-entry")
            self.search.set_width_chars(22)
            self.search.connect("changed", self.on_search_changed)
            self.search.connect("activate", self.do_search)
            kc = Gtk.EventControllerKey()
            kc.connect("key-pressed", self._search_key)
            self.search.add_controller(kc)
            nav.append(self.search)
            nav.append(_margins(_button("更新", self.reload, "wt-tool"), 8, 0, 0, 0))

            bar = _margins(_box(False, 0), 0, 0, 0, 8)
            p.append(bar)
            self.act = {}
            spec = (("newdir", "新規フォルダ", self.new_folder, False),
                    ("upload", "PCから追加", self.upload_menu, False),
                    ("|", None, None, None),
                    ("cut", "切り取り", lambda: self.set_clip("cut"), False),
                    ("copy", "コピー", lambda: self.set_clip("copy"), False),
                    ("paste", "貼り付け", self.paste, False),
                    ("|", None, None, None),
                    ("rename", "名前の変更", self.rename, False),
                    ("download", "PCに保存", self.download, False),
                    ("delete", "削除", self.delete, True))
            for key, text, cmd, danger in spec:
                if key == "|":
                    sep = _margins(Gtk.Box(), 4, 2, 8, 2)
                    sep.add_css_class("wt-vsep")
                    bar.append(sep)
                    continue
                b = _button(text, cmd, "wt-tool", *(["wt-danger"] if danger else []))
                b.set_size_request(106, -1)
                bar.append(_margins(b, 0, 0, 4, 0))
                self.act[key] = b

            card = _box(True, 0, "wt-listcard")
            card.set_vexpand(True)
            p.append(card)
            hdr = _box(False, 0, "wt-colhead")
            self.col_btns = {}
            for key, text, w, xa in (("name", "名前", -1, 0.0), ("size", "サイズ", 100, 1.0),
                                     ("type", "種類", 80, 0.0), ("mtime", "更新日時", 140, 0.0)):
                b = Gtk.Button()
                b.add_css_class("wt-colbtn")
                lb = _label(text, xalign=xa)
                b.set_child(lb)
                b._lbl, b._text = lb, text
                if w > 0:
                    b.set_size_request(w, -1)
                else:
                    b.set_hexpand(True)
                b.connect("clicked", lambda *_, k=key: self.set_sort(k))
                hdr.append(b)
                self.col_btns[key] = b
            card.append(hdr)

            self.store = Gio.ListStore(item_type=Item)
            self.sel = Gtk.MultiSelection.new(self.store)
            self.sel.connect("selection-changed", lambda *_: self.update_actions())
            fac = Gtk.SignalListItemFactory()
            fac.connect("setup", self._row_setup)
            fac.connect("bind", self._row_bind)
            fac.connect("unbind", self._row_unbind)
            self.lv = Gtk.ListView(model=self.sel, factory=fac)
            self.lv.add_css_class("wt-list")
            self.lv.connect("activate", self._activate)
            ov = Gtk.Overlay()
            ov.set_vexpand(True)
            sc = Gtk.ScrolledWindow()
            sc.add_css_class("wt-scroll")
            sc.set_policy(Gtk.PolicyType.NEVER, Gtk.PolicyType.AUTOMATIC)
            sc.set_child(self.lv)
            ov.set_child(sc)
            self.lib_empty = _label("", "wt-placeholder", xalign=0.5, justify=Gtk.Justification.CENTER)
            self.lib_empty.set_halign(Gtk.Align.CENTER)
            self.lib_empty.set_valign(Gtk.Align.CENTER)
            self.lib_empty.set_can_target(False)
            ov.add_overlay(self.lib_empty)
            card.append(ov)

            # マウス: 余白クリックで選択解除 / 右クリックで選択してから、離したときにメニュー
            gl = Gtk.GestureClick()
            gl.set_button(1)
            gl.connect("pressed", self._lpress)
            self.lv.add_controller(gl)
            gr = Gtk.GestureClick()
            gr.set_button(3)
            gr.set_propagation_phase(Gtk.PropagationPhase.CAPTURE)
            gr.connect("pressed", self._rpress)
            gr.connect("released", self._rrelease)
            self.lv.add_controller(gr)
            kc = Gtk.EventControllerKey()
            kc.set_propagation_phase(Gtk.PropagationPhase.CAPTURE)
            kc.connect("key-pressed", self._lib_key)
            self.lv.add_controller(kc)

            foot = _margins(_box(False, 0), 0, 10, 0, 0)
            self.sel_lbl = _label("", "wt-mute")
            foot.append(self.sel_lbl)
            p.append(foot)
            self.lib_msg("デバイスが選択されていません")
            return p

        # ---- ライブラリの行
        def _row_setup(self, f, li):
            row = _box(False, 0)
            row.set_size_request(-1, 31)
            img = Gtk.Image()
            img.set_pixel_size(18)
            _margins(img, 10, 0, 6, 0)
            name = _label("", ellipsize=Pango.EllipsizeMode.END, hexpand=True)
            size = _margins(_label("", xalign=1), 10, 0, 10, 0)
            size.set_size_request(80, -1)
            typ = _margins(_label(""), 10, 0, 10, 0)
            typ.set_size_request(60, -1)
            typ.set_ellipsize(Pango.EllipsizeMode.END)
            mt = _margins(_label(""), 10, 0, 10, 0)
            mt.set_size_request(120, -1)
            for w in (img, name, size, typ, mt):
                row.append(w)
            row._img, row._labels, row._li = img, (name, size, typ, mt), li
            ds = Gtk.DragSource()
            ds.set_actions(Gdk.DragAction.MOVE)
            ds.connect("prepare", self._drag_prepare, row)
            ds.connect("drag-begin", self._drag_begin)
            ds.connect("drag-end", self._drag_end)
            row.add_controller(ds)
            dt = Gtk.DropTarget.new(GObject.TYPE_STRING, Gdk.DragAction.MOVE)
            dt.connect("enter", self._drop_enter_row, row)
            dt.connect("motion", self._drop_enter_row, row)
            dt.connect("leave", self._drop_leave_row, row)
            dt.connect("drop", self._drop_row, row)
            row.add_controller(dt)
            li.set_child(row)
            self.rows.append(row)

        def _row_bind(self, f, li):
            row = li.get_child()
            e = li.get_item().e
            row._img.set_from_paintable(self.icon_for(e))
            name, size, typ, mt = row._labels
            name.set_text(e.disp)
            size.set_text("" if e.is_dir else fmt_size(e.size))
            typ.set_text("フォルダ" if e.is_dir else (e.ext or "ファイル"))
            mt.set_text(fmt_time(e.mtime))
            cut = bool(self.clip and self.clip[0] == "cut" and e.path in self.clip[1])
            for lb in row._labels:
                lb.remove_css_class("wt-file")
                lb.remove_css_class("wt-cut")
                lb.remove_css_class("wt-dirfg")
                lb.add_css_class("wt-cut" if cut else ("wt-file" if not e.is_dir else "wt-dirfg"))

        def _row_unbind(self, f, li):
            row = li.get_child()
            par = row.get_parent()
            if par is not None:
                par.remove_css_class("wt-drop")

        def _row_at(self, x, y):
            w = self.lv.pick(x, y, Gtk.PickFlags.DEFAULT)
            while w is not None and w is not self.lv:
                if getattr(w, "_li", None) is not None and w in self.rows:
                    return w
                w = w.get_parent()
            return None

        # ------------------------------------------------------------ 共通
        def _on_map(self, *_):
            clock = self.win.get_frame_clock()
            if clock is not None:
                hid = [0]

                def painted(c):
                    c.disconnect(hid[0])
                    tlog("最初の描画完了")
                hid[0] = clock.connect("after-paint", painted)
            # デバイス検出は画面が出てから(起動を待たせない)
            GLib.timeout_add(200, lambda: (self.poll_devices(force=True), False)[1])
            if self.on_ready:
                GLib.timeout_add(300, lambda: (self.on_ready(self), False)[1])

        def _on_close(self, *_):
            self.cancel.set()
            self.loop.quit()
            return False

        def show(self, key):
            self.pages.set_visible_child_name(key)
            self.head_title.set_text(self.PAGE_TITLES.get(key, APP_NAME))
            for k, b in self.nav.items():
                if k == key:
                    b.add_css_class("active")
                else:
                    b.remove_css_class("active")
            self.cur_page = key

        def post(self, fn, *a):
            def run():
                try:
                    fn(*a)
                except Exception as e:  # noqa: BLE001
                    print("UI error:", repr(e), file=sys.stderr)
                return False
            GLib.idle_add(run)

        def log(self, msg, tag=None):
            buf = self.logbox.get_buffer()
            end = buf.get_end_iter()
            if tag:
                buf.insert_with_tags_by_name(end, msg + "\n", tag)
            else:
                buf.insert(end, msg + "\n")
            mark = buf.create_mark(None, buf.get_end_iter(), False)
            self.logbox.scroll_mark_onscreen(mark)
            buf.delete_mark(mark)

        def log_text(self):
            buf = self.logbox.get_buffer()
            return buf.get_text(buf.get_start_iter(), buf.get_end_iter(), False)

        def set_status(self, text):
            self.status_lbl.set_text(text)

        def set_progress(self, done, total, text):
            self.bar.set_fraction(min(max(done / max(total, 1), 0.0), 1.0))
            self.set_status(text)

        def begin(self, text):
            self.busy = True
            self.cancel.clear()
            self.bar.set_fraction(0)
            self.set_status(text)
            self.stop_btn.set_sensitive(True)
            self.go_btn.set_sensitive(False)
            if hasattr(self, "conv_btn"):
                self.conv_btn.set_sensitive(False)
            self.update_actions()

        def end(self, text):
            self.busy = False
            self.stop_btn.set_sensitive(False)
            self.go_btn.set_sensitive(True)
            if hasattr(self, "conv_btn"):
                self.conv_btn.set_sensitive(bool(self.conv_tools))
            self.set_status(text)
            self.update_actions()

        # ---- ダイアログ(テーマに合わせた自前描画。呼び出し側は Tk 版と同じく結果を待つ)
        def _modal(self, title):
            dlg = Gtk.Window(title=title, transient_for=self.win, modal=True, resizable=False)
            dlg.add_css_class("wt-dialog")
            body = _margins(_box(True, 0), 20, 20, 20, 20)
            dlg.set_child(body)
            return dlg, body

        def _run_modal(self, dlg, focus, keys, after=None):
            loop = GLib.MainLoop()

            def quit_(*_):
                if loop.is_running():
                    loop.quit()
            # destroy() で閉じても、×で閉じても、ネストしたループを必ず抜ける
            dlg.connect("unmap", quit_)
            dlg.connect("destroy", quit_)
            kc = Gtk.EventControllerKey()

            def key(c, kv, kcode, st):
                fn = keys.get(kv)
                if fn is None and kv == Gdk.KEY_KP_Enter:
                    fn = keys.get(Gdk.KEY_Return)
                if fn:
                    fn()
                    return True
                return False
            kc.connect("key-pressed", key)
            dlg.add_controller(kc)
            self._dlg = dlg
            dlg.present()
            focus.grab_focus()
            if after:                       # フォーカス時の「全選択」の後で選択範囲を決める
                after()
                GLib.idle_add(after)
            loop.run()
            self._dlg = None

        def _dlg_buttons(self, body):
            row = _box(False, 8)
            row.set_halign(Gtk.Align.END)
            body.append(row)
            return row

        def confirm(self, title, msg, ok="OK", danger=False):
            dlg, body = self._modal(title)
            res = [False]
            body.append(_label(title, "wt-dlgtitle"))
            m = _margins(_label(msg, wrap=True, wrap_mode=Pango.WrapMode.WORD_CHAR), 0, 8, 0, 16)
            m.set_max_width_chars(62)
            body.append(m)
            row = self._dlg_buttons(body)

            def done(v):
                res[0] = v
                dlg.destroy()
            b_no = _button("キャンセル", lambda: done(False))
            b_ok = _button(ok, lambda: done(True), "wt-danger" if danger else "wt-accent")
            row.append(b_no)
            row.append(b_ok)
            dlg.connect("close-request", lambda *_: (res.__setitem__(0, False), False)[1])
            self._run_modal(dlg, b_no if danger else b_ok,
                            {Gdk.KEY_Escape: lambda: done(False),
                             Gdk.KEY_Return: lambda: done(not danger)})   # 危険な操作のEnterは「キャンセル」
            return res[0]

        def info(self, title, msg):
            dlg, body = self._modal(title)
            body.append(_label(title, "wt-dlgtitle"))
            m = _margins(_label(msg, wrap=True, wrap_mode=Pango.WrapMode.WORD_CHAR), 0, 8, 0, 16)
            m.set_max_width_chars(66)
            body.append(m)
            row = self._dlg_buttons(body)
            b = _button("閉じる", dlg.destroy, "wt-accent")
            row.append(b)
            self._run_modal(dlg, b, {Gdk.KEY_Escape: dlg.destroy, Gdk.KEY_Return: dlg.destroy})

        def ask_text(self, title, prompt, initial="", select_stem=False):
            dlg, body = self._modal(title)
            res = [None]
            body.append(_label(title, "wt-dlgtitle"))
            body.append(_margins(_label(prompt, "wt-mute"), 0, 6, 0, 8))
            ent = Gtk.Entry(text=initial)
            ent.add_css_class("wt-entry")
            ent.set_width_chars(46)
            _margins(ent, 0, 0, 0, 16)
            body.append(ent)
            row = self._dlg_buttons(body)

            def done(v):
                res[0] = v
                dlg.destroy()
            row.append(_button("キャンセル", lambda: done(None)))
            row.append(_button("OK", lambda: done(ent.get_text().strip() or None), "wt-accent"))
            ent.connect("activate", lambda *_: done(ent.get_text().strip() or None))
            end = len(Path(initial).stem) if select_stem else -1

            def sel():
                ent.select_region(0, end)
                return False
            self._run_modal(dlg, ent, {Gdk.KEY_Escape: lambda: done(None)}, after=sel)
            return res[0]

        # ---- ファイル選択 (Gtk.FileDialog があればそれ、無ければ FileChooserNative。結果を待って返す)
        def _pick(self, title, folder, multiple=False, filters=None):
            loop = GLib.MainLoop()
            out = []
            if hasattr(Gtk, "FileDialog"):
                fd = Gtk.FileDialog(title=title, modal=True)
                if filters:
                    st = Gio.ListStore.new(Gtk.FileFilter)
                    for f in filters:
                        st.append(f)
                    fd.set_filters(st)
                    fd.set_default_filter(filters[0])

                def cb(d, r):
                    try:
                        if folder:
                            f = d.select_folder_finish(r)
                            files = [f] if f else []
                        elif multiple:
                            lm = d.open_multiple_finish(r)
                            files = [lm.get_item(i) for i in range(lm.get_n_items())] if lm else []
                        else:
                            f = d.open_finish(r)
                            files = [f] if f else []
                        out.extend(x.get_path() for x in files if x is not None and x.get_path())
                    except GLib.Error:
                        pass
                    loop.quit()
                if folder:
                    fd.select_folder(self.win, None, cb)
                elif multiple:
                    fd.open_multiple(self.win, None, cb)
                else:
                    fd.open(self.win, None, cb)
            else:
                act = Gtk.FileChooserAction.SELECT_FOLDER if folder else Gtk.FileChooserAction.OPEN
                fc = Gtk.FileChooserNative.new(title, self.win, act, "選択", "キャンセル")
                fc.set_select_multiple(multiple)
                fc.set_modal(True)
                for f in filters or []:
                    fc.add_filter(f)

                def resp(d, r):
                    if r == Gtk.ResponseType.ACCEPT:
                        lm = d.get_files()
                        out.extend(lm.get_item(i).get_path() for i in range(lm.get_n_items()))
                    d.destroy()
                    loop.quit()
                fc.connect("response", resp)
                fc.show()
                self._fc = fc
            loop.run()
            return out

        def ask_directory(self, title):
            r = self._pick(title, True)
            return r[0] if r else ""

        def ask_files(self, title):
            return self._pick(title, False, True)

        # ------------------------------------------------------------ デバイス
        def current_device(self):
            i = self.combo.get_selected()
            if i == Gtk.INVALID_LIST_POSITION:
                return None
            i -= self.combo_off
            return self.devices[i] if 0 <= i < len(self.devices) else None

        def _set_combo(self, labels, idx):
            """Gtk.DropDown は項目があると必ずどれかを選ぶので、未選択のときは先頭に空の項目を置く。"""
            self._quiet = True
            try:
                self.combo_off = 1 if (idx < 0 and labels) else 0
                m = self.combo.get_model()
                m.splice(0, m.get_n_items(), ([""] if self.combo_off else []) + list(labels))
                self.combo.set_selected(idx + self.combo_off if idx >= 0 else 0)
            finally:
                self._quiet = False

        def _combo_changed(self, *_):
            if not self._quiet:
                self.on_device_changed()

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
                GLib.timeout_add(3000, self._poll_tick)

        def _poll_tick(self):
            self.poll_devices(once=True)
            return True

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
            idx = next((i for i, d in enumerate(devs) if str(d.path) == cur_path), -1)
            if idx < 0 and devs:   # 未確認(level 0)のデバイスは自動選択しない
                best = max(range(len(devs)), key=lambda i: devs[i].score())
                if devs[best].level >= 1 or devs[best].manual:
                    idx = best
            self._set_combo([str(d) for d in devs], idx)
            new_path = str(devs[idx].path) if idx >= 0 else None
            if new_path != cur_path or (cur is not None and idx >= 0 and devs[idx].level != cur.level):
                self.on_device_changed()
            elif idx < 0:
                self.paint_dev_card()

        def choose_dest(self):
            d = self.ask_directory("Walkman のストレージ(ルート)フォルダを選択")
            if d:
                dev = Device(Path(d).name or d, d, "msc", manual=True).probe(force=True)
                self.manual.append(dev)
                self.dev_sig = None
                self.devices.append(dev)
                self._set_combo([str(x) for x in self.devices], len(self.devices) - 1)
                self.on_device_changed()

        def _dot(self, text, cls):
            self.dev_dot.set_text(text)
            for c in ("wt-mute", "wt-acc", "wt-ok", "wt-warn", "wt-dangerfg"):
                self.dev_dot.remove_css_class(c)
            self.dev_dot.add_css_class(cls)

        def paint_dev_card(self):
            dev = self.current_device()
            if not dev:
                n = len(self.devices)
                self._dot("● 未接続" if not n else "● 未選択", "wt-mute")
                self.dev_name.set_text("MTP接続の場合はファイルマネージャでWalkmanを一度開いてください" if not n else
                                       f"Walkman と確認できたデバイスがありません。上の一覧から選んでください({n}台)")
                self.usage_bar.set_fraction(0)
                self.usage_lbl.set_text("")
                return
            if dev.manual:
                self._dot("● 手動指定", "wt-acc")
            elif dev.level == 2:
                self._dot("● Walkman 確認済み", "wt-ok")
            elif dev.level == 1:
                self._dot("● Walkman と推定", "wt-warn")
            else:
                self._dot("● 未確認のデバイス", "wt-dangerfg")
            extra = ", ".join(dev.markers) if dev.markers else ("DevIcon.fil / capability_00.xml なし" if dev.level < 2 else "")
            self.dev_name.set_text(f"{dev.name}\n{extra}".strip())

        def on_device_changed(self):
            dev = self.current_device()
            self.paint_dev_card()
            self.cur, self.hist, self.hidx = None, [None], 0
            self.roots, self.entries = [], []
            self.auto_enter = True
            self.search_mode = False
            self.set_query("")
            if dev:
                self.profile = pick_profile(dev.name)
                threading.Thread(target=self.read_usage, args=(dev.path,), daemon=True).start()
            else:
                self.usage_bar.set_fraction(0)
                self.usage_lbl.set_text("")
            self.reload()

        def read_usage(self, path):
            import shutil
            try:
                u = shutil.disk_usage(path)
                if u.total <= 0:
                    raise OSError
                self.post(self.show_usage, u.used / u.total * 100, f"空き {fmt_size(u.free)} / {fmt_size(u.total)}")
            except Exception:  # noqa: BLE001
                self.post(self.show_usage, 0, "容量情報なし")

        def show_usage(self, pct, text):
            self.usage_bar.set_fraction(max(0.0, min(pct / 100.0, 1.0)))
            self.usage_lbl.set_text(text)

        def refresh_usage(self):
            dev = self.current_device()
            if dev:
                threading.Thread(target=self.read_usage, args=(dev.path,), daemon=True).start()

        # ------------------------------------------------------------ 転送ページ
        def kinds(self):
            k = set()
            if self.sw_audio.get_active():
                k |= {"audio", "lyric"}
            if self.sw_video.get_active():
                k.add("video")
            if self.sw_image.get_active():
                k.add("image")
            return k

        def update_summary(self):
            if self.sources:
                self.src_empty.set_visible(False)
            else:
                self.src_empty.set_visible(True)
                self.summary.set_text("")
                return
            items = collect(self.sources, self.kinds())
            tot = 0
            for s, _, _ in items:
                try:
                    tot += s.stat().st_size
                except OSError:
                    pass
            self.summary.set_text(f"{len(items)} 件  ·  {fmt_size(tot)}")

        def src_rows(self):
            out, r = [], self.src_list.get_first_child()
            while r is not None:
                if hasattr(r, "_path"):
                    out.append(r)
                r = r.get_next_sibling()
            return out

        def add_src(self, paths):
            for p in paths:
                if p and p not in self.sources:
                    self.sources.append(p)
                    self._src_row(p)
            self.update_summary()

        def _src_row(self, p):
            box = _box(False, 0)
            box.set_size_request(-1, 31)
            img = Gtk.Image.new_from_paintable(self.icons["dir"] if os.path.isdir(p) else self.icons["audio"])
            img.set_pixel_size(18)
            _margins(img, 10, 0, 8, 0)
            box.append(img)
            box.append(_label(p, ellipsize=Pango.EllipsizeMode.START, hexpand=True))   # 長いパスは先頭を省略
            row = Gtk.ListBoxRow()
            row.set_child(box)
            row._path, row._img = p, img
            self.src_list.append(row)

        def add_folder(self):
            d = self.ask_directory("転送するフォルダを選択")
            if d:
                self.add_src([d])

        def add_files(self):
            self.add_src(self.ask_files("転送するファイルを選択"))

        def remove_src(self):
            for row in self.src_list.get_selected_rows():
                if row._path in self.sources:
                    self.sources.remove(row._path)
                self.src_list.remove(row)
            self.update_summary()

        def clear_src(self):
            for row in self.src_rows():
                self.src_list.remove(row)
            self.sources.clear()
            self.update_summary()

        def layout_key(self):
            i = self.cb_layout.get_selected()
            return LAYOUTS[i] if 0 <= i < len(LAYOUTS) else "tags"

        def order_key(self):
            keys = list(ARTIST_ORDERS)
            i = self.cb_order.get_selected()
            return keys[i] if 0 <= i < len(keys) else "artist"

        def on_layout_changed(self, save=True):
            lay, od = self.layout_key(), self.order_key()
            if lay == "tags":
                self.cb_order.set_sensitive(True)
                self.lay_hint.set_text(f"保存先: MUSIC/<{ARTIST_LABELS[od]}>/<アルバム名>/<ファイル名>"
                                       f"   (タグが無い場合: MUSIC/{UNKNOWN_ARTIST}/{UNKNOWN_ALBUM}/<ファイル名>)")
            else:
                self.cb_order.set_sensitive(False)
                self.lay_hint.set_text("保存先: MUSIC/<元のフォルダ構造>/<ファイル名>" if lay == "keep"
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
            cancel, skip = self.cancel, self.sw_skip.get_active()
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
                self.bar.set_fraction(1.0)
            self.reload()
            self.refresh_usage()

        # ------------------------------------------------------------ 変換ページ (動画 → 音声。システムの ffmpeg)
        def build_convert(self):
            cfg = self.cfg
            self.conv_items = []
            self.conv_tools = ffmpeg_tools()
            fmt0 = cfg.get("convert_format") if cfg.get("convert_format") in CONVERT_FORMATS else "mp3"
            br0 = cfg.get("convert_bitrate") if cfg.get("convert_bitrate") in CONVERT_BITRATES else CONVERT_DEFAULT_BITRATE
            self.conv_out_dir = cfg.get("convert_out_dir") or ""
            out0 = "dir" if cfg.get("convert_out_mode") == "dir" and self.conv_out_dir else "same"

            p = _margins(_box(True, 0), 24, 10, 24, 0)
            self.conv_page = p
            p.append(self.page_header("動画ファイルから音声だけを取り出します。ファイルを追加(またはドロップ)して「変換開始」を押します。"))

            # ffmpeg が無いときのお知らせ (枠つき・警告色の帯)
            self.conv_notice = self.pref_group("ffmpeg が見つかりません", "warn")
            _margins(self.conv_notice, 0, 12, 0, 0)
            row = self._pref_row(self.conv_notice, "変換にはシステムの ffmpeg / ffprobe が必要です。次のコマンドでインストールしてから、"
                                 "アプリを起動し直してください。", None)
            texts = row.get_first_child()
            texts.get_first_child().set_wrap(True)
            cmds = _margins(_label(FFMPEG_INSTALL, "wt-mono", selectable=True), 0, 4, 0, 0)
            cmds.set_can_focus(False)
            texts.append(cmds)
            self.conv_notice.set_vexpand(False)
            self.conv_notice.set_visible(not self.conv_tools)
            p.append(self.conv_notice)

            groups = Gtk.Grid(column_homogeneous=True, column_spacing=12)
            groups.set_vexpand(False)           # 余った高さは下の一覧に回す
            _margins(groups, 0, 12, 0, 0)
            p.append(groups)
            g1 = self.pref_group("出力形式", "acc")
            self.cb_conv_fmt = self.pref_combo(g1, "形式", [CONVERT_LABELS[k] for k in CONVERT_FORMATS],
                                               CONVERT_LABELS[fmt0], 22)
            self.cb_conv_fmt.set_size_request(214, -1)
            self.cb_conv_br = self.pref_combo(g1, "ビットレート", [f"{b} kbps" for b in CONVERT_BITRATES], f"{br0} kbps", 10)
            self.conv_br_row = self.cb_conv_br.get_parent()
            self.conv_br_sep = self.conv_br_row.get_prev_sibling()
            groups.attach(g1, 0, 0, 2, 1)
            g2 = self.pref_group("保存先と追加", "band2")
            row = self._pref_row(g2, "保存先", "動画ファイルと同じ場所に保存")
            self.conv_out_sub = row.get_first_child().get_last_child()
            self.conv_out_sub.set_ellipsize(Pango.EllipsizeMode.START)
            self.conv_out_sub.set_max_width_chars(20)
            self.cb_conv_out = _dropdown(["動画と同じフォルダ", "指定したフォルダ"], 16)
            self.cb_conv_out.set_selected(1 if out0 == "dir" else 0)
            self.cb_conv_out.set_size_request(172, -1)
            self.cb_conv_out.set_valign(Gtk.Align.CENTER)
            _margins(self.cb_conv_out, 10, 0, 0, 0)
            row.append(self.cb_conv_out)
            self.conv_pick_btn = _button("選択…", self.choose_conv_dir, "wt-tool")
            self.conv_pick_btn.set_valign(Gtk.Align.CENTER)
            _margins(self.conv_pick_btn, 6, 0, 0, 0)
            row.append(self.conv_pick_btn)
            self.sw_conv_lib = self.pref_switch(g2, "変換後ライブラリに追加", "Walkman のライブラリで開いているフォルダ(未表示なら MUSIC)へコピー",
                                                cfg.get("convert_add_library", True) is not False,
                                                lambda: save_setting("convert_add_library", self.sw_conv_lib.get_active()))
            self.sw_conv_queue = self.pref_switch(g2, "変換後 転送リストに追加", "「転送」ページの転送する項目に追加します",
                                                  bool(cfg.get("convert_add_queue", False)),
                                                  lambda: save_setting("convert_add_queue", self.sw_conv_queue.get_active()))
            groups.attach(g2, 2, 0, 3, 1)
            self.conv_hint = _margins(_label("", "wt-hint", wrap=True, wrap_mode=Pango.WrapMode.WORD_CHAR), 0, 6, 0, 8)
            p.append(self.conv_hint)
            self.cb_conv_fmt.connect("notify::selected", lambda *_: self.on_conv_fmt_changed())
            self.cb_conv_br.connect("notify::selected", lambda *_: self.on_conv_fmt_changed())
            self.cb_conv_out.connect("notify::selected", lambda *_: self.on_conv_out_changed())
            self.on_conv_fmt_changed(save=False)
            self.on_conv_out_changed(save=False)

            card = _box(True, 0, "wt-listcard")
            self.conv_card = card
            card.set_vexpand(True)
            card.set_size_request(-1, 80)
            p.append(card)
            tb = _margins(_box(False, 6), 10, 8, 10, 8)
            tb.append(_margins(_label("変換する動画", "wt-rowtitle", "wt-bold"), 2, 0, 6, 0))
            self.conv_add_btn = _button("＋ ファイル追加", self.add_conv_files, "wt-tool")
            tb.append(self.conv_add_btn)
            self.conv_clear_btn = _button("すべてクリア", self.clear_conv, "wt-tool", "wt-danger")
            tb.append(self.conv_clear_btn)
            sp = Gtk.Box()
            sp.set_hexpand(True)
            tb.append(sp)
            hb = _box(False, 0)                 # 列見出し (行の「長さ」「状態」と位置を揃える)
            hb.set_valign(Gtk.Align.CENTER)
            for text, w in (("長さ", 64), ("状態", 104), ("", 28)):
                lb = _label(text, "wt-rowsub", xalign=0.0)
                lb.set_size_request(w, -1)
                hb.append(lb)
            tb.append(hb)
            card.append(tb)
            card.append(_line("wt-fline"))
            ov = Gtk.Overlay()
            ov.set_vexpand(True)
            sc = Gtk.ScrolledWindow()
            sc.add_css_class("wt-scroll")
            sc.set_policy(Gtk.PolicyType.NEVER, Gtk.PolicyType.AUTOMATIC)
            self.conv_list = Gtk.ListBox()
            self.conv_list.add_css_class("wt-srclist")
            self.conv_list.set_selection_mode(Gtk.SelectionMode.NONE)
            sc.set_child(self.conv_list)
            ov.set_child(sc)
            self.conv_empty = _label("ここに動画ファイルをドロップしてください\n(または上の「＋ ファイル追加」から)",
                                     "wt-placeholder", xalign=0.5, justify=Gtk.Justification.CENTER)
            self.conv_empty.set_halign(Gtk.Align.CENTER)
            self.conv_empty.set_valign(Gtk.Align.CENTER)
            self.conv_empty.set_can_target(False)
            ov.add_overlay(self.conv_empty)
            card.append(ov)

            # ドラッグ&ドロップ (ファイルマネージャから)
            dt = Gtk.DropTarget.new(Gdk.FileList, Gdk.DragAction.COPY)
            dt.connect("enter", lambda *_: (card.add_css_class("wt-dropcard"), Gdk.DragAction.COPY)[1])
            dt.connect("leave", lambda *_: card.remove_css_class("wt-dropcard"))
            dt.connect("drop", self._conv_drop)
            p.add_controller(dt)

            foot = _margins(_box(False, 0), 0, 10, 0, 12)
            self.conv_summary = _label("", "wt-bold", hexpand=True)
            foot.append(self.conv_summary)
            self.conv_btn = _button("変換開始", self.start_convert, "wt-accent")
            foot.append(self.conv_btn)
            p.append(foot)
            self.update_conv_summary()
            return p

        def conv_fmt(self):
            i = self.cb_conv_fmt.get_selected()
            return CONVERT_FORMATS[i] if 0 <= i < len(CONVERT_FORMATS) else "mp3"

        def conv_bitrate(self):
            i = self.cb_conv_br.get_selected()
            return CONVERT_BITRATES[i] if 0 <= i < len(CONVERT_BITRATES) else CONVERT_DEFAULT_BITRATE

        def on_conv_fmt_changed(self, save=True):
            fmt = self.conv_fmt()
            lossy = fmt in ("mp3", "aac")
            self.conv_br_row.set_visible(lossy)
            if self.conv_br_sep is not None:
                self.conv_br_sep.set_visible(lossy)
            self.conv_hint.set_text({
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
            return "dir" if self.cb_conv_out.get_selected() == 1 else "same"

        def on_conv_out_changed(self, save=True):
            if self.conv_out_mode() == "dir" and not self.conv_out_dir:
                if save:
                    d = self.ask_directory("音声の保存先フォルダを選択")
                    if d:
                        self.conv_out_dir = d
                        save_setting("convert_out_dir", d)
                if not self.conv_out_dir:
                    self.cb_conv_out.set_selected(0)
                    return
            dirmode = self.conv_out_mode() == "dir"
            self.conv_out_sub.set_text(self.conv_out_dir if dirmode else "動画ファイルと同じ場所に保存")
            self.conv_out_sub.set_tooltip_text(self.conv_out_dir if dirmode else None)
            if save:
                save_setting("convert_out_mode", self.conv_out_mode())

        def choose_conv_dir(self):
            d = self.ask_directory("音声の保存先フォルダを選択")
            if not d:
                return
            self.conv_out_dir = d
            save_setting("convert_out_dir", d)
            if self.cb_conv_out.get_selected() != 1:
                self.cb_conv_out.set_selected(1)      # → on_conv_out_changed で保存
            else:
                self.on_conv_out_changed()

        def video_filters(self):
            f1 = Gtk.FileFilter()
            f1.set_name("動画ファイル")
            for ext in CONVERT_IN_EXT:
                if hasattr(f1, "add_suffix"):
                    f1.add_suffix(ext[1:])          # 大文字小文字を区別しない
                else:
                    f1.add_pattern("*" + ext)
                    f1.add_pattern("*" + ext.upper())
            f2 = Gtk.FileFilter()
            f2.set_name("すべてのファイル")
            f2.add_pattern("*")
            return [f1, f2]

        def add_conv_files(self):
            self.add_conv(self._pick("変換する動画ファイルを選択", False, True, filters=self.video_filters()))

        def _conv_drop(self, target, value, x, y):
            self.conv_card.remove_css_class("wt-dropcard")
            try:
                files = value.get_files()
            except Exception:  # noqa: BLE001
                return False
            paths = []
            for f in files:
                pth = f.get_path()
                if not pth:
                    continue
                if os.path.isdir(pth):        # フォルダは中の動画だけ
                    for dp, _, fs in os.walk(pth):
                        paths += [os.path.join(dp, n) for n in sorted(fs, key=natkey)
                                  if os.path.splitext(n)[1].lower() in CONVERT_IN_EXT]
                else:
                    paths.append(pth)
            self.add_conv(paths)
            return bool(paths)

        def add_conv(self, paths):
            have = {it.path for it in self.conv_items}
            for pth in paths:
                if not pth or pth in have or not os.path.isfile(pth):
                    continue
                have.add(pth)
                it = ConvItem(pth)
                self.conv_items.append(it)
                self._conv_row(it)
                threading.Thread(target=self._probe_job, args=(it,), daemon=True).start()
            self.update_conv_summary()

        def _probe_job(self, it):
            info = probe_media(it.path, self.conv_tools) if self.conv_tools else {"duration": None, "codec": None,
                                                                                  "audio_tracks": 0, "error": None}
            self.post(self._probed, it, info)

        def _probed(self, it, info):
            it.info = info
            it.w_dur.set_text(fmt_duration(info.get("duration")) if self.conv_tools else "--:--")
            if self.conv_tools and it.state == "wait" and not info.get("audio_tracks"):
                if info.get("error"):
                    self._conv_state(it, "fail", info["error"])
                else:
                    self._conv_state(it, "skip", "音声トラックがありません")
            self.update_conv_summary()

        def _conv_row(self, it):
            box = _box(False, 0)
            box.set_size_request(-1, 31)
            img = Gtk.Image.new_from_paintable(self.icons["video"])
            img.set_pixel_size(18)
            _margins(img, 10, 0, 8, 0)
            box.append(img)
            name = _label(os.path.basename(it.path), ellipsize=Pango.EllipsizeMode.MIDDLE, hexpand=True)
            name.set_tooltip_text(it.path)
            box.append(name)
            dur = _label("…", "wt-mute")
            dur.set_size_request(64, -1)
            box.append(dur)
            st = _label("待機", "wt-mute", ellipsize=Pango.EllipsizeMode.END)
            st.set_size_request(104, -1)
            box.append(st)
            rm = _button("✕", lambda: self.remove_conv(it), "wt-tool")
            rm.set_tooltip_text("一覧から外す")
            rm.set_size_request(30, -1)
            rm.set_valign(Gtk.Align.CENTER)
            _margins(rm, 0, 2, 8, 2)
            box.append(rm)
            row = Gtk.ListBoxRow()
            row.set_child(box)
            row.set_activatable(False)
            it.row, it.w_img, it.w_dur, it.w_st, it.w_rm = row, img, dur, st, rm
            self.conv_list.append(row)

        STATE_TEXT = {"wait": ("待機", "wt-mute"), "run": ("変換中", "wt-acc"), "ok": ("完了", "wt-ok"),
                      "fail": ("失敗", "wt-dangerfg"), "skip": ("スキップ", "wt-warn")}

        def _conv_state(self, it, state, msg=None, pct=None):
            it.state = state
            text, cls = self.STATE_TEXT[state]
            if state == "run" and pct is not None:
                text = f"変換中 {pct}%"
            it.w_st.set_text(text)
            for c in ("wt-mute", "wt-acc", "wt-ok", "wt-dangerfg", "wt-warn"):
                it.w_st.remove_css_class(c)
            it.w_st.add_css_class(cls)
            if state == "fail":
                tip = "失敗の理由 (ffmpeg の出力):\n" + (msg or "")
            elif state == "ok" and it.out:
                tip = f"保存先: {it.out}"
            elif state == "skip":
                tip = msg
            else:
                tip = None
            it.w_st.set_tooltip_text(tip)
            it.row.set_tooltip_text(tip)
            it.w_rm.set_sensitive(state != "run")

        def remove_conv(self, it):
            if it.state == "run":
                return
            it.removed = True
            if it in self.conv_items:
                self.conv_items.remove(it)
            self.conv_list.remove(it.row)
            self.update_conv_summary()

        def clear_conv(self):
            for it in list(self.conv_items):
                self.remove_conv(it)

        def update_conv_summary(self):
            n = len(self.conv_items)
            self.conv_empty.set_visible(n == 0)
            if not n:
                self.conv_summary.set_text("")
            else:
                durs = [it.info.get("duration") for it in self.conv_items if it.info and it.info.get("duration")]
                done = sum(1 for it in self.conv_items if it.state == "ok")
                self.conv_summary.set_text(f"{n} 件" + (f"  ·  合計 {fmt_duration(sum(durs))}" if durs else "")
                                           + (f"  ·  完了 {done}" if done else ""))
            self.conv_btn.set_sensitive(bool(self.conv_tools) and not self.busy)

        def conv_library_dest(self):
            """変換後にコピーするライブラリのフォルダ(ライブラリページの「PCから追加」と同じ先)。"""
            dev = self.current_device()
            if not dev:
                return None, "デバイスが選択されていないため、ライブラリには追加しません"
            if self.cur is not None and not self.search_mode and is_inside(self.cur, dev.path):
                return Path(self.cur), None
            prof = pick_profile(dev.name)
            return find_dir_ci(Path(dev.path), prof.get("music_dir") or "MUSIC"), None

        def start_convert(self):
            if self.busy or not self.conv_tools:
                return
            todo = [it for it in self.conv_items if it.state in ("wait", "fail")]
            if not todo:
                self.info(APP_NAME, "変換する動画がありません。「＋ ファイル追加」かドラッグ&ドロップで追加してください。")
                return
            fmt, br = self.conv_fmt(), self.conv_bitrate()
            out_dir = self.conv_out_dir if self.conv_out_mode() == "dir" else None
            lib_dest = None
            if self.sw_conv_lib.get_active():
                lib_dest, why = self.conv_library_dest()
                if why:
                    self.log(why)
                elif not self.device_ok():
                    lib_dest = None
                    self.log("ライブラリへの追加は取りやめました")
            to_queue = self.sw_conv_queue.get_active()
            label = CONVERT_LABELS[fmt] + (f" {br} kbps" if fmt in ("mp3", "aac") else "")
            self.log(f"変換開始: {len(todo)} 件 → {label}" + (f" / 保存先 {out_dir}" if out_dir else ""))
            self.begin("変換中…")
            self.conv_btn.set_sensitive(False)
            cancel, tools, n = self.cancel, self.conv_tools, len(todo)

            def job():
                outs, ok, sk, fl = [], 0, 0, 0
                for i, it in enumerate(todo):
                    if cancel.is_set():
                        break
                    if it.removed:
                        continue
                    self.post(self._conv_state, it, "run", None, 0)
                    last = [0.0]

                    def prog(frac, sec, it=it, i=i):
                        now = time.monotonic()
                        if now - last[0] < 0.1 and frac != 1.0:
                            return
                        last[0] = now
                        self.post(self._conv_progress, it, frac, sec, i, n)
                    st, out, msg = extract_audio(it.path, fmt, br, out_dir, progress=prog, cancel=cancel,
                                                 info=it.info, tools=tools)
                    it.out = out
                    if st == "ok":
                        ok += 1
                        outs.append(out)
                        self.post(self._conv_state, it, "ok")
                        self.post(self.log, f"完了: {Path(it.path).name} → {out}")
                    elif st == "skip":
                        sk += 1
                        self.post(self._conv_state, it, "skip", msg)
                        self.post(self.log, f"スキップ: {Path(it.path).name}  {msg}")
                    elif st == "cancel":
                        self.post(self._conv_state, it, "wait")
                    else:
                        fl += 1
                        self.post(self._conv_state, it, "fail", msg)
                        self.post(self.log, f"失敗: {Path(it.path).name}  {msg.splitlines()[-1] if msg else ''}", "err")
                added, errs = 0, []
                if lib_dest is not None and outs and not cancel.is_set():
                    self.post(self.set_status, "ライブラリに追加中…")
                    for j, src in enumerate(outs, 1):
                        if cancel.is_set():
                            break
                        dst = lib_dest / safe_name(src.name)
                        try:
                            sz = src.stat().st_size
                            if not (dst.exists() and dst.stat().st_size == sz):
                                copy_file(src, dst, None, cancel)
                            added += 1
                        except InterruptedError:
                            break
                        except Exception as ex:  # noqa: BLE001
                            errs.append((src, str(ex)))
                        self.post(self.set_progress, j, len(outs), f"ライブラリに追加中… {j}/{len(outs)}  {src.name}")
                self.post(self.conv_done, ok, sk, fl, cancel.is_set(), outs, lib_dest, added, errs, to_queue)
            threading.Thread(target=job, daemon=True).start()

        def _conv_progress(self, it, frac, sec, i, n):
            if frac is None:
                self._conv_state(it, "run")
                self.set_status(f"変換中 {i + 1}/{n}  {Path(it.path).name}  ({fmt_duration(sec)})")
                self.bar.pulse()
                return
            pct = int(frac * 100)
            self._conv_state(it, "run", None, pct)
            dur = it.info.get("duration") if it.info else None
            self.set_progress(i + frac, n, f"変換中 {i + 1}/{n}  {Path(it.path).name}  {pct}%"
                                           f"  ({fmt_duration(sec)} / {fmt_duration(dur)})")

        def conv_done(self, ok, sk, fl, cancelled, outs, lib_dest, added, errs, to_queue):
            for pth, m in errs:
                self.log(f"失敗: ライブラリへの追加 {Path(pth).name}  {m}", "err")
            msg = f"{'中止' if cancelled else '変換完了'}: 成功 {ok} / スキップ {sk} / 失敗 {fl}"
            if lib_dest is not None and added:
                msg += f"  ·  ライブラリに {added} 件追加"
            self.log(msg + (f" ({lib_dest})" if lib_dest is not None and added else ""), "err" if fl or errs else "ok")
            self.end(msg)
            if not cancelled:
                self.bar.set_fraction(1.0)
            if to_queue and outs:
                self.add_src([str(o) for o in outs])
            if lib_dest is not None and added:
                self.reload()
                self.refresh_usage()
            self.update_conv_summary()

        # ------------------------------------------------------------ ライブラリ: 表示
        def lib_msg(self, text):
            self.lib_empty.set_text(text)
            self.lib_empty.set_visible(bool(text))

        def icon_for(self, e):
            return self.icons.get(e.kind, self.icons["file"])

        def query(self):
            return self.search.get_text()

        def set_query(self, text):
            self._quiet = True
            try:
                self.search.set_text(text)
            finally:
                self._quiet = False

        def filter_text(self):
            return "" if self.search_mode else self.query().strip().casefold()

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

        def _item(self, e):
            it = self.item_of.get(id(e))
            if it is None or it.e is not e:
                it = Item(e)
                self.item_of[id(e)] = it
            return it

        def render(self):
            keep = {e.path for e in self.sel_entries()}
            if self.sel_after:
                keep = {self.sel_after}
                self.sel_after = None
            view = self.sorted_view()
            self.view = view
            self.store.splice(0, self.store.get_n_items(), [self._item(e) for e in view])
            sel = [i for i, e in enumerate(view) if e.path in keep]
            if sel:
                bs = Gtk.Bitset.new_empty()
                for i in sel:
                    bs.add(i)
                self.sel.set_selection(bs, Gtk.Bitset.new_range(0, len(view)))
                if hasattr(self.lv, "scroll_to"):
                    GLib.idle_add(lambda: (self.lv.scroll_to(sel[0], Gtk.ListScrollFlags.NONE, None), False)[1])
            arrow = " ▼" if self.sort_rev else " ▲"
            for key, b in self.col_btns.items():
                b._lbl.set_text(b._text + (arrow if self.sort_key == key else ""))
            nd = sum(1 for e in view if e.is_dir)
            nf = len(view) - nd
            self.lib_summary.set_text(f"{nd} フォルダ  ·  {nf} ファイル  ·  {fmt_size(sum(e.size for e in view))}")
            if not view:
                if self.entries:
                    self.lib_msg("一致する項目がありません")
            elif self.lib_empty.get_text() == "一致する項目がありません":
                self.lib_msg("")
            self.update_actions()

        def render_crumbs(self):
            _clear(self.crumbs)
            chain = [("Walkman", None)]
            if self.cur is not None:
                root = next((r for r in self.roots if is_inside(self.cur, r)), None)
                if root is not None:
                    chain.append((root.name, root))
                    for part in self.cur.relative_to(root).parts:
                        chain.append((part, chain[-1][1] / part))
                else:
                    chain.append((self.cur.name, self.cur))
            for i, (name, path) in enumerate(chain):
                last = i == len(chain) - 1 and not self.search_mode
                b = Gtk.Button(label=name)
                b.add_css_class("wt-crumb")
                if last:
                    b.add_css_class("last")
                b.set_valign(Gtk.Align.CENTER)
                b.set_cursor_from_name("pointer")
                b.connect("clicked", lambda *_, p=path: self.navigate(p))
                if path is not None:
                    dt = Gtk.DropTarget.new(GObject.TYPE_STRING, Gdk.DragAction.MOVE)
                    dt.connect("enter", lambda t, x, y, w=b: (w.add_css_class("wt-drop"), Gdk.DragAction.MOVE)[1])
                    dt.connect("leave", lambda t, w=b: w.remove_css_class("wt-drop"))
                    dt.connect("drop", self._drop_crumb, path)
                    b.add_controller(dt)
                self.crumbs.append(b)
                if i < len(chain) - 1:
                    self.crumbs.append(_label("›", "wt-crumbsep"))
            if self.search_mode:
                self.crumbs.append(_label("›", "wt-crumbsep"))
                self.crumbs.append(_label(f"検索結果: 「{self.query().strip()}」", "wt-crumbsearch"))
                x = Gtk.Button(label="✕")
                x.add_css_class("wt-crumb")
                x.set_valign(Gtk.Align.CENTER)
                x.connect("clicked", lambda *_: self.leave_search(reload=True))
                self.crumbs.append(x)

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
            self.item_of = {}
            self.render_crumbs()
            if err:
                self.lib_msg(f"フォルダを開けません\n{err}")
            elif not ents:
                self.lib_msg("MUSIC などのフォルダが見つかりません" if self.cur is None else "このフォルダは空です")
            else:
                self.lib_msg("")
            self.render()

        # ---- 検索 (入力で絞り込み、Enter で配下を再帰検索、Esc で解除)
        def on_search_changed(self, *_):
            if self._quiet or self.search_mode:
                return
            if self._pop_job:
                GLib.source_remove(self._pop_job)
            self._pop_job = GLib.timeout_add(150, self._search_tick)

        def _search_tick(self):
            self._pop_job = None
            self.render()
            return False

        def _search_key(self, c, kv, kcode, st):
            if kv == Gdk.KEY_Escape:
                self.leave_search(reload=True)
                return True
            return False

        def leave_search(self, reload=False):
            if self.search_mode:
                self.search_mode = False
                self.set_query("")
                if reload:
                    self.reload()
            elif reload and self.query():
                self.set_query("")
                self.render()

        def do_search(self, *_):
            q = self.query().strip()
            if not q:
                self.leave_search(reload=True)
                return
            starts = [self.cur] if self.cur is not None else list(self.roots)
            if not starts:
                return
            if self._pop_job:
                GLib.source_remove(self._pop_job)
                self._pop_job = None
            self.load_gen += 1
            gen = self.load_gen
            self.search_mode = True
            self.render_crumbs()
            self.lib_msg("検索中…")
            ql = q.casefold()
            cur = self.cur
            base_of = (lambda p: cur) if cur is not None else (lambda p: next(r.parent for r in starts if is_inside(p, r)))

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
            self.item_of = {}
            self.lib_msg("" if ents else "一致する項目がありません")
            self.render()
            if truncated:
                self.set_status("検索結果が多いため先頭2000件のみ表示しています")

        # ------------------------------------------------------------ ライブラリ: 選択・操作状態
        def sel_positions(self):
            bs = self.sel.get_selection()
            return [bs.get_nth(i) for i in range(bs.get_size())]

        def sel_entries(self):
            n = self.store.get_n_items()
            return [self.store.get_item(i).e for i in self.sel_positions() if i < n]

        def select_only(self, pos):
            self.sel.select_item(pos, True)

        def select_all(self):
            self.sel.select_all()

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
                b.set_sensitive(idle and can[k])
            self.b_back.set_sensitive(self.hidx > 0)
            self.b_fwd.set_sensitive(self.hidx < len(self.hist) - 1)
            self.b_up.set_sensitive(self.cur is not None)
            if sel:
                nf = sum(1 for e in sel if not e.is_dir)
                nd = len(sel) - nf
                parts = ([f"{nd} フォルダ"] if nd else []) + ([f"{nf} ファイル  ({fmt_size(sum(e.size for e in sel))})"] if nf else [])
                self.sel_lbl.set_text("選択中: " + "  ·  ".join(parts))
            else:
                self.sel_lbl.set_text("")

        # ------------------------------------------------------------ ライブラリ: マウス・キー操作
        def _activate(self, lv, pos):
            if pos not in self.sel_positions():
                self.select_only(pos)
            self.open_selection()

        def _lpress(self, gest, n, x, y):
            self.lv.grab_focus()
            if self._row_at(x, y) is None:      # 余白クリックで選択解除
                self.sel.unselect_all()

        def _rpress(self, gest, n, x, y):
            self.lv.grab_focus()
            row = self._row_at(x, y)
            if row is not None:
                pos = row._li.get_position()
                if pos not in self.sel_positions():
                    self.select_only(pos)
            else:
                self.sel.unselect_all()
            gest.set_state(Gtk.EventSequenceState.CLAIMED)

        def _rrelease(self, gest, n, x, y):
            """右クリックはボタンを離してからメニューを出す(押した位置の真下の項目が実行されるのを防ぐ)。"""
            self.show_menu(x, y)

        def _lib_key(self, c, kv, kcode, st):
            ctrl = bool(st & Gdk.ModifierType.CONTROL_MASK)
            shift = bool(st & Gdk.ModifierType.SHIFT_MASK)
            alt = bool(st & Gdk.ModifierType.ALT_MASK)
            low = Gdk.keyval_to_lower(kv)
            fn = None
            if kv in (Gdk.KEY_Return, Gdk.KEY_KP_Enter) and not (ctrl or alt):
                fn = self.open_selection
            elif kv == Gdk.KEY_BackSpace:
                fn = self.go_up
            elif kv in (Gdk.KEY_Delete, Gdk.KEY_KP_Delete):
                fn = self.delete
            elif kv == Gdk.KEY_F2:
                fn = self.rename
            elif kv == Gdk.KEY_F5:
                fn = self.reload
            elif kv == Gdk.KEY_Escape:
                fn = lambda: self.leave_search(reload=True)  # noqa: E731
            elif alt and kv in (Gdk.KEY_Left, Gdk.KEY_KP_Left):
                fn = self.go_back
            elif alt and kv in (Gdk.KEY_Right, Gdk.KEY_KP_Right):
                fn = self.go_forward
            elif ctrl and shift and low == Gdk.KEY_n:
                fn = self.new_folder
            elif ctrl and not shift and low == Gdk.KEY_a:
                fn = self.select_all
            elif ctrl and not shift and low == Gdk.KEY_c:
                fn = lambda: self.set_clip("copy")  # noqa: E731
            elif ctrl and not shift and low == Gdk.KEY_x:
                fn = lambda: self.set_clip("cut")  # noqa: E731
            elif ctrl and not shift and low == Gdk.KEY_v:
                fn = self.paste
            if fn is None:
                return False
            GLib.idle_add(lambda: (fn(), False)[1])   # ダイアログを開く操作もあるので、キー処理を終えてから
            return True

        # ---- 右クリックメニュー / PCから追加メニュー (テーマ色のポップオーバー)
        def _popup(self, parent, rect, spec):
            pop = Gtk.Popover()
            pop.add_css_class("wt-menu")
            pop.set_has_arrow(False)
            pop.set_position(Gtk.PositionType.BOTTOM)
            pop.set_halign(Gtk.Align.START)
            box = _box(True, 0)
            pop.set_child(box)
            for it in spec:
                if it is None:
                    s = Gtk.Box()
                    s.add_css_class("wt-menusep")
                    box.append(s)
                    continue
                label, cmd, enabled = it
                b = Gtk.Button()
                b.set_child(_label(label))
                b.add_css_class("wt-menuitem")
                b.set_sensitive(enabled)

                def click(_b, c=cmd):
                    pop.popdown()
                    GLib.idle_add(lambda: (c(), False)[1])
                b.connect("clicked", click)
                box.append(b)
            pop.set_parent(parent)
            if rect is not None:
                pop.set_pointing_to(rect)
            pop.connect("closed", lambda p: GLib.idle_add(lambda: (p.unparent(), False)[1]))
            self.menu = pop
            pop.popup()
            return pop

        def menu_spec(self):
            ents = self.sel_entries()
            here = self.cur is not None and not self.search_mode
            m = []
            if ents:
                if len(ents) == 1 and ents[0].is_dir:
                    m.append(("開く", lambda: self.navigate(ents[0].path), True))
                elif len(ents) == 1 and self.search_mode:
                    m.append(("含まれるフォルダを開く", self.open_selection, True))
                if self.cur is not None:
                    m += [("PCに保存…", self.download, True), None,
                          ("切り取り", lambda: self.set_clip("cut"), True),
                          ("コピー", lambda: self.set_clip("copy"), True)]
                    if self.clip and len(ents) == 1 and ents[0].is_dir:
                        m.append(("このフォルダに貼り付け", lambda: self.paste(ents[0].path), True))
                    elif self.clip and here:
                        m.append(("貼り付け", self.paste, True))
                    m.append(None)
                    if len(ents) == 1:
                        m.append(("名前の変更", self.rename, True))
                    m.append(("削除…", self.delete, True))
                m += [None, ("プロパティ", self.properties, True)]
            else:
                m += [("新しいフォルダ", self.new_folder, here),
                      ("貼り付け", self.paste, bool(here and self.clip)), None,
                      ("PCからファイルを追加…", lambda: self.upload("files"), here),
                      ("PCからフォルダを追加…", lambda: self.upload("folder"), here), None,
                      ("更新", self.reload, True)]
            while m and m[0] is None:
                m.pop(0)
            return m

        def show_menu(self, x, y):
            r = Gdk.Rectangle()
            r.x, r.y, r.width, r.height = int(x) + 2, int(y) + 2, 1, 1
            self._popup(self.lv, r, self.menu_spec())

        def upload_menu(self):
            self._popup(self.act["upload"], None, [("ファイルを追加…", lambda: self.upload("files"), True),
                                                   ("フォルダを追加…", lambda: self.upload("folder"), True)])

        # ---- ドラッグ&ドロップで移動
        def _drag_prepare(self, src, x, y, row):
            if self.cur is None or self.busy:
                return None
            pos = row._li.get_position()
            if pos == Gtk.INVALID_LIST_POSITION:
                return None
            if pos not in self.sel_positions():
                self.select_only(pos)
            ents = self.sel_entries()
            if not ents:
                return None
            self._drag_ents = ents
            return Gdk.ContentProvider.new_for_value("\n".join(str(e.path) for e in ents))

        def _drag_begin(self, src, drag):
            n = len(self._drag_ents or [])
            lb = _label(f"{n} 個の項目を移動", "wt-ghost")
            Gtk.DragIcon.get_for_drag(drag).set_child(lb)

        def _drag_end(self, src, drag, delete):
            GLib.timeout_add(300, lambda: (setattr(self, "_drag_ents", None), False)[1])

        def _drop_dir_of(self, row):
            it = row._li.get_item() if row._li is not None else None
            if it is None or not self._drag_ents:
                return None
            e = it.e
            if e.is_dir and all(e.path != d.path for d in self._drag_ents):
                return e.path
            return None

        def _drop_enter_row(self, t, x, y, row):
            par = row.get_parent()
            if self._drop_dir_of(row) is None:
                if par is not None:
                    par.remove_css_class("wt-drop")
                return 0
            if par is not None:
                par.add_css_class("wt-drop")
            return Gdk.DragAction.MOVE

        def _drop_leave_row(self, t, row):
            par = row.get_parent()
            if par is not None:
                par.remove_css_class("wt-drop")

        def _drop_row(self, t, value, x, y, row):
            self._drop_leave_row(t, row)
            target = self._drop_dir_of(row)
            ents = self._drag_ents
            if target is None or not ents:
                return False
            GLib.idle_add(lambda: (self.move_entries(ents, target), False)[1])
            return True

        def _drop_crumb(self, t, value, x, y, path):
            t.get_widget().remove_css_class("wt-drop")
            ents = self._drag_ents
            if not ents:
                return False
            GLib.idle_add(lambda: (self.move_entries(ents, path), False)[1])
            return True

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
            self.bar.set_fraction(1.0)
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

        def _copy_out(self, res, dest, ctx):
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
            return ok, sk, errs

        def download(self):
            ents = self.sel_entries()
            if not ents or self.busy or self.cur is None:
                return
            d = self.ask_directory("保存先フォルダを選択")
            if not d:
                return
            dest = Path(d)

            def after(res):
                total = sum(s for _, fs, _ in res for _, s in fs)
                self.log(f"PCへ保存: {len(ents)} 項目 / {fmt_size(total)} → {dest}")

                def work(ctx):
                    ok, sk, errs = self._copy_out(res, dest, ctx)
                    return {"msg": f"保存完了: 成功 {ok} / スキップ {sk} / 失敗 {len(errs)}", "errs": errs}
                self.run_job("保存中…", work, total_bytes=total)
            self.with_scan(ents, after)

        def upload(self, kind):
            if self.cur is None or self.search_mode or self.busy:
                return
            if kind == "files":
                paths = self.ask_files("追加するファイルを選択")
            else:
                d = self.ask_directory("追加するフォルダを選択")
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
                    ok, sk, errs = self._copy_out(res, dest, ctx)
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
                                           f"内容: {len(files)} ファイル、{len(dirs)} フォルダ")
            self.with_scan(ents, after)
