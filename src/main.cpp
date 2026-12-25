// Walkman Transfer 1.0.0 - Linux 用 軽量 Walkman 転送・管理ツール (C++17 / Qt6 Widgets)
//
// 0.7.0 (Python + GTK4 / tkinter) を C++ と Qt6 Widgets で書き直したもの。機能・設定ファイル・CLI は 0.7.0 と同じ。
//
// 対応する接続方式:
//   * MTP  : gvfs 経由でマウントされた /run/user/<uid>/gvfs/mtp:host=... を自動検出
//   * MSC  : /run/media, /media, /mnt 以下にマウントされた USB マスストレージ
//   * 手動 : 任意のフォルダを転送先に指定
//
// ビルドの制約 (ブラウザ内の AppImage ビルダー: WASM 版 Clang 8 + Ubuntu 22.04 の Qt 6.2 ヘッダ):
//   * moc を使わない (メタオブジェクト用マクロ・独自シグナル/スロット・.ui・.qrc なし。connect はラムダのみ)
//   * Qt 6.2 にある API だけ。C++17 (Clang 8 で通る範囲)。使うモジュールは Core / Gui / Widgets のみ
//   * QtSvg は使わない (アイコンは QPainter で描く。SVG は実行時の svg プラグインがあれば使う)
//
// 使い方:
//   GUI : walkman-transfer
//   CLI : walkman-transfer --cli --list-devices
//         walkman-transfer --cli -d <デバイス> -s <フォルダ/ファイル>... [--flat] [--dry-run]
//         walkman-transfer --cli -d <デバイス> --ls [--match 文字列]
//         walkman-transfer --cli -d <デバイス> --pull <保存先> [--match 文字列]
//         walkman-transfer --cli -d <デバイス> --rm --match 文字列 --yes
//         walkman-transfer --extract-audio <動画>... [--format mp3|aac|wav|copy] [--bitrate N] [--out DIR]

#include <QtCore/QByteArray>
#include <QtCore/QCoreApplication>
#include <QtCore/QDateTime>
#include <QtCore/QDir>
#include <QtCore/QElapsedTimer>
#include <QtCore/QFile>
#include <QtCore/QFileInfo>
#include <QtCore/QJsonArray>
#include <QtCore/QJsonDocument>
#include <QtCore/QJsonObject>
#include <QtCore/QJsonValue>
#include <QtCore/QMap>
#include <QtCore/QMimeData>
#include <QtCore/QPointer>
#include <QtCore/QProcess>
#include <QtCore/QRegularExpression>
#include <QtCore/QSet>
#include <QtCore/QStandardPaths>
#include <QtCore/QString>
#include <QtCore/QStringList>
#include <QtCore/QTimer>
#include <QtCore/QUrl>
#include <QtCore/QEventLoop>
#include <QtCore/QBuffer>

#include <QtGui/QClipboard>
#include <QtGui/QColor>
#include <QtGui/QDrag>
#include <QtGui/QFont>
#include <QtGui/QFontDatabase>
#include <QtGui/QFontMetrics>
#include <QtGui/QIcon>
#include <QtGui/QImage>
#include <QtGui/QImageReader>
#include <QtGui/QKeyEvent>
#include <QtGui/QMouseEvent>
#include <QtGui/QPainter>
#include <QtGui/QPainterPath>
#include <QtGui/QPalette>
#include <QtGui/QPixmap>
#include <QtGui/QScreen>
#include <QtGui/QTextCursor>
#include <QtGui/QTextCharFormat>
#include <QtGui/QWindow>
#include <QtGui/QGuiApplication>

#include <QtWidgets/QAbstractItemView>
#include <QtWidgets/QApplication>
#include <QtWidgets/QBoxLayout>
#include <QtWidgets/QComboBox>
#include <QtWidgets/QDialog>
#include <QtWidgets/QFileDialog>
#include <QtWidgets/QFrame>
#include <QtWidgets/QGridLayout>
#include <QtWidgets/QLabel>
#include <QtWidgets/QLineEdit>
#include <QtWidgets/QListView>
#include <QtWidgets/QListWidget>
#include <QtWidgets/QMenu>
#include <QtWidgets/QPlainTextEdit>
#include <QtWidgets/QPushButton>
#include <QtWidgets/QScrollBar>
#include <QtWidgets/QStackedWidget>
#include <QtWidgets/QStyle>
#include <QtWidgets/QStyleFactory>
#include <QtWidgets/QStyleOption>
#include <QtWidgets/QStyledItemDelegate>
#include <QtWidgets/QStylePainter>
#include <QtWidgets/QTextEdit>
#include <QtWidgets/QToolTip>
#include <QtWidgets/QWidget>

#include <algorithm>
#include <atomic>
#include <cerrno>
#include <cmath>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <deque>
#include <functional>
#include <map>
#include <memory>
#include <mutex>
#include <set>
#include <string>
#include <thread>
#include <utility>
#include <vector>

#include <dirent.h>
#include <fcntl.h>
#include <sys/ioctl.h>
#include <sys/resource.h>
#include <sys/stat.h>
#include <sys/statvfs.h>
#include <sys/syscall.h>
#include <sys/types.h>
#include <time.h>
#include <unistd.h>

static const char *const APP_NAME = "Walkman Transfer";
static const char *const VERSION = "1.0.0";

static inline QString S(const char *s) { return QString::fromUtf8(s); }

// ---------------------------------------------------------------- 起動時間ログ (WALKMAN_DEBUG=1)
static double g_t0 = [] { timespec t; clock_gettime(CLOCK_MONOTONIC, &t); return t.tv_sec + t.tv_nsec / 1e9; }();
static double monotonic() { timespec t; clock_gettime(CLOCK_MONOTONIC, &t); return t.tv_sec + t.tv_nsec / 1e9; }
static bool g_debug = [] { const char *v = getenv("WALKMAN_DEBUG"); return v && *v && strcmp(v, "0") != 0; }();
static std::mutex g_log_mu;
static void tlog(const QString &what) {
    if (!g_debug) return;
    std::lock_guard<std::mutex> lk(g_log_mu);
    fprintf(stderr, "[%7.1f ms] %s\n", (monotonic() - g_t0) * 1000.0, what.toUtf8().constData());
    fflush(stderr);
}

static void low_priority() {
    // バックグラウンド処理のスレッドだけ優先度を下げ、PC全体(入力など)を重くしない
    setpriority(PRIO_PROCESS, (id_t)syscall(SYS_gettid), 15);
}

// ---------------------------------------------------------------- パス (Python の pathlib と同じ規則)
static QByteArray fsenc(const QString &p) { return QFile::encodeName(p); }
static QString fsdec(const char *s) { return QFile::decodeName(QByteArray(s)); }

static QString normPath(const QString &p) {
    if (p.isEmpty()) return S(".");
    bool abs = p.startsWith(QLatin1Char('/'));
    QStringList out;
    for (const QString &s : p.split(QLatin1Char('/'), Qt::SkipEmptyParts))
        if (s != S(".")) out << s;
    QString r = (abs ? S("/") : QString()) + out.join(QLatin1Char('/'));
    if (r.isEmpty()) r = abs ? S("/") : S(".");
    return r;
}
static QString pname(const QString &p) {           // Path.name
    if (p == S("/") || p == S(".")) return QString();
    int i = p.lastIndexOf(QLatin1Char('/'));
    return i < 0 ? p : p.mid(i + 1);
}
static QString pparent(const QString &p) {         // Path.parent
    if (p == S("/")) return p;
    int i = p.lastIndexOf(QLatin1Char('/'));
    if (i < 0) return S(".");
    if (i == 0) return S("/");
    return p.left(i);
}
static QString psuffix(const QString &name) {
    int i = name.lastIndexOf(QLatin1Char('.'));
    if (i > 0 && i < name.size() - 1) return name.mid(i);
    return QString();
}
static QString pstem(const QString &name) {
    int i = name.lastIndexOf(QLatin1Char('.'));
    if (i > 0 && i < name.size() - 1) return name.left(i);
    return name;
}
static QString pjoin(const QString &a, const QString &b) {
    if (b.startsWith(QLatin1Char('/'))) return normPath(b);
    if (a == S(".")) return normPath(b);
    return normPath(a + S("/") + b);
}
static QString pjoinParts(const QString &a, const QStringList &parts) {
    QString r = a;
    for (const QString &s : parts) r = pjoin(r, s);
    return r;
}
static QStringList pparts(const QString &rel) {    // 相対パスの parts
    QStringList r;
    for (const QString &s : rel.split(QLatin1Char('/'), Qt::SkipEmptyParts)) if (s != S(".")) r << s;
    return r;
}
static bool isInside(const QString &child, const QString &parent) {
    if (child == parent) return true;
    if (parent == S("/")) return child.startsWith(QLatin1Char('/')) && child != parent;
    return child.startsWith(parent + S("/"));
}
static QString relTo(const QString &p, const QString &base) {
    if (p == base) return S(".");
    if (base == S("/")) return p.mid(1);
    if (p.startsWith(base + S("/"))) return p.mid(base.size() + 1);
    return p;
}
static QString pwithName(const QString &p, const QString &name) {
    QString par = pparent(p);
    if (!p.contains(QLatin1Char('/'))) return name;
    return pjoin(par, name);
}

// ---------------------------------------------------------------- stat 系
struct St { bool ok = false; bool dir = false; bool reg = false; bool lnk = false; qint64 size = 0; double mtime = 0; int err = 0; };
static St pstat(const QString &p, bool follow = true) {
    St r;
    struct stat st;
    int rc = follow ? stat(fsenc(p).constData(), &st) : lstat(fsenc(p).constData(), &st);
    if (rc != 0) { r.err = errno; return r; }
    r.ok = true;
    r.dir = S_ISDIR(st.st_mode);
    r.reg = S_ISREG(st.st_mode);
    r.lnk = S_ISLNK(st.st_mode);
    r.size = st.st_size;
    r.mtime = st.st_mtim.tv_sec + st.st_mtim.tv_nsec / 1e9;
    return r;
}
static bool isDir(const QString &p) { St s = pstat(p); return s.ok && s.dir; }
static bool isFile(const QString &p) { St s = pstat(p); return s.ok && s.reg; }
static bool exists(const QString &p) { return pstat(p).ok; }
static bool isLink(const QString &p) { St s = pstat(p, false); return s.ok && s.lnk; }

// readdir (順番は OS のまま = Python の os.scandir / iterdir と同じ)
struct DEnt { QString name; unsigned char type; };
static std::vector<DEnt> readDir(const QString &p, int *err = nullptr) {
    std::vector<DEnt> out;
    DIR *d = opendir(fsenc(p).constData());
    if (!d) { if (err) *err = errno; return out; }
    if (err) *err = 0;
    while (dirent *e = readdir(d)) {
        if (!strcmp(e->d_name, ".") || !strcmp(e->d_name, "..")) continue;
        out.push_back({fsdec(e->d_name), e->d_type});
    }
    closedir(d);
    return out;
}

// ---------------------------------------------------------------- Python と同じ形の文字列
static QString pyrepr(const QString &s) {
    bool hasSq = s.contains(QLatin1Char('\'')), hasDq = s.contains(QLatin1Char('"'));
    QChar q = (hasSq && !hasDq) ? QLatin1Char('"') : QLatin1Char('\'');
    QString r = q;
    for (QChar c : s) {
        ushort u = c.unicode();
        if (c == q || c == QLatin1Char('\\')) { r += QLatin1Char('\\'); r += c; }
        else if (u == '\n') r += S("\\n");
        else if (u == '\r') r += S("\\r");
        else if (u == '\t') r += S("\\t");
        else if (u < 0x20 || u == 0x7f) r += QString::asprintf("\\x%02x", u);
        else r += c;
    }
    return r + q;
}
static QString oserr(int e, const QString &path) {   // str(OSError)
    return QString::asprintf("[Errno %d] ", e) + S(strerror(e)) + S(": ") + pyrepr(path);
}
static QString oserr2(int e, const QString &a, const QString &b) {
    return QString::asprintf("[Errno %d] ", e) + S(strerror(e)) + S(": ") + pyrepr(a) + S(" -> ") + pyrepr(b);
}
struct OSErr { QString msg; int no; };
struct Interrupted {};   // InterruptedError("中止")

static bool pyIsSpace(uint c) {
    return (c >= 9 && c <= 13) || (c >= 0x1c && c <= 0x20) || c == 0x85 || c == 0xa0 || c == 0x1680 ||
           (c >= 0x2000 && c <= 0x200a) || c == 0x2028 || c == 0x2029 || c == 0x202f || c == 0x205f || c == 0x3000;
}
static QStringList pysplit(const QString &s) {       // str.split()
    QStringList out; QString cur;
    for (QChar c : s) {
        if (pyIsSpace(c.unicode())) { if (!cur.isEmpty()) { out << cur; cur.clear(); } }
        else cur += c;
    }
    if (!cur.isEmpty()) out << cur;
    return out;
}
static QString pystrip(const QString &s) {
    int a = 0, b = s.size();
    while (a < b && pyIsSpace(s[a].unicode())) a++;
    while (b > a && pyIsSpace(s[b - 1].unicode())) b--;
    return s.mid(a, b - a);
}
static QStringList pysplitlines(const QString &s) {
    QStringList out; QString cur;
    for (int i = 0; i < s.size(); i++) {
        ushort c = s[i].unicode();
        if (c == '\n' || c == '\r' || c == 0x0b || c == 0x0c || c == 0x1c || c == 0x1d || c == 0x1e || c == 0x85 || c == 0x2028 || c == 0x2029) {
            out << cur; cur.clear();
            if (c == '\r' && i + 1 < s.size() && s[i + 1] == QLatin1Char('\n')) i++;
        } else cur += s[i];
    }
    if (!cur.isEmpty()) out << cur;
    return out;
}
static QString cpLeft(const QString &s, int n) {    // s[:n] (コードポイント単位)
    int i = 0, cnt = 0;
    while (i < s.size() && cnt < n) { i += (s[i].isHighSurrogate() && i + 1 < s.size() && s[i + 1].isLowSurrogate()) ? 2 : 1; cnt++; }
    return s.left(i);
}
static int cpLen(const QString &s) { return (int)s.toUcs4().size(); }
static QString casefold(const QString &s) { return s.toCaseFolded(); }

// 数字を数として比べる並べ替えキー (Python の natkey と同じ)
struct NatPart { bool num; QString s; };
static std::vector<NatPart> natkey(const QString &in) {
    QString s = casefold(in);
    std::vector<NatPart> out;
    QString cur; bool num = false;
    out.push_back({false, QString()});
    for (QChar c : s) {
        bool d = c.isDigit();
        if (d != num) {
            if (num) { out.push_back({true, cur}); } else { out.back().s = cur; }
            if (!d) out.push_back({false, QString()});
            cur.clear(); num = d;
        }
        cur += c;
    }
    if (num) { out.push_back({true, cur}); out.push_back({false, QString()}); }
    else out.back().s = cur;
    return out;
}
static int natNumCmp(const QString &a, const QString &b) {
    auto digits = [](const QString &x) { QString r; for (QChar c : x) r += QChar('0' + c.digitValue()); int i = 0; while (i < r.size() - 1 && r[i] == '0') i++; return r.mid(i); };
    QString x = digits(a), y = digits(b);
    if (x.size() != y.size()) return x.size() < y.size() ? -1 : 1;
    return x.compare(y);
}
static int natCmp(const std::vector<NatPart> &a, const std::vector<NatPart> &b) {
    size_t n = std::min(a.size(), b.size());
    for (size_t i = 0; i < n; i++) {
        int c = a[i].num ? natNumCmp(a[i].s, b[i].s) : a[i].s.compare(b[i].s);
        if (c) return c < 0 ? -1 : 1;
    }
    if (a.size() == b.size()) return 0;
    return a.size() < b.size() ? -1 : 1;
}

static QString fmt_size(double n) {
    const char *u[] = {"B", "KB", "MB", "GB"};
    for (int i = 0; i < 4; i++) {
        if (n < 1024) return i == 0 ? QString::asprintf("%.0f%s", n, u[i]) : QString::asprintf("%.1f %s", n, u[i]);
        n /= 1024;
    }
    return QString::asprintf("%.1f TB", n);
}
static QString fmt_eta(double sec) {
    long s = (long)sec, m = s / 60; s %= 60;
    long h = m / 60; m %= 60;
    return h ? QString::asprintf("%ld:%02ld:%02ld", h, m, s) : QString::asprintf("%ld:%02ld", m, s);
}
static QString fmt_duration(double sec, bool has) {
    if (!has) return S("--:--");
    long v = (long)std::nearbyint(sec);   // round() は偶数丸め (Python と同じ)
    long h = v / 3600, m = v / 60 % 60, s = v % 60;
    return h ? QString::asprintf("%ld:%02ld:%02ld", h, m, s) : QString::asprintf("%ld:%02ld", m, s);
}
static QString fmt_time(double ts) {
    if (!(ts > 0)) return S("-");
    time_t t = (time_t)ts;
    struct tm tmv;
    if (!localtime_r(&t, &tmv)) return S("-");
    char buf[64];
    strftime(buf, sizeof buf, "%Y/%m/%d %H:%M", &tmv);
    return S(buf);
}
static QString commas(qint64 v) {
    QString s = QString::number(v < 0 ? -v : v);
    for (int i = s.size() - 3; i > 0; i -= 3) s.insert(i, QLatin1Char(','));
    return v < 0 ? S("-") + s : s;
}

// ---------------------------------------------------------------- 設定 (config.json。0.7.0 と同じ場所・キー)
static QString config_path() {
    QByteArray x = qgetenv("XDG_CONFIG_HOME");
    QString base = x.isEmpty() ? QDir::homePath() + S("/.config") : QString::fromUtf8(x);
    return normPath(base + S("/walkman-transfer/config.json"));
}

// 順番を保つ小さな JSON (保存時にキーの並びを変えないため)。値は Python の json.dumps(indent=2, ensure_ascii=False) と同じ形で書く
struct JV {
    enum T { Null, Bool, Num, Str, Arr, Obj } t = Null;
    bool b = false; QString s;   // Num は元の数字の文字列
    std::vector<JV> a; std::vector<std::pair<QString, JV>> o;
};
struct JParser {
    const QString &x; int i = 0; bool bad = false;
    explicit JParser(const QString &s) : x(s) {}
    void ws() { while (i < x.size() && (x[i] == ' ' || x[i] == '\t' || x[i] == '\n' || x[i] == '\r')) i++; }
    bool lit(const char *w) { int n = (int)strlen(w); if (x.mid(i, n) == QLatin1String(w)) { i += n; return true; } return false; }
    QString str() {
        QString r; i++;
        while (i < x.size()) {
            QChar c = x[i++];
            if (c == '"') return r;
            if (c == '\\') {
                if (i >= x.size()) break;
                QChar e = x[i++];
                switch (e.unicode()) {
                case '"': r += '"'; break; case '\\': r += '\\'; break; case '/': r += '/'; break;
                case 'b': r += '\b'; break; case 'f': r += '\f'; break; case 'n': r += '\n'; break;
                case 'r': r += '\r'; break; case 't': r += '\t'; break;
                case 'u': { bool ok; ushort u = x.mid(i, 4).toUShort(&ok, 16); if (!ok) { bad = true; return r; } i += 4; r += QChar(u); break; }
                default: bad = true; return r;
                }
            } else if (c.unicode() < 0x20) { bad = true; return r; }
            else r += c;
        }
        bad = true; return r;
    }
    JV val() {
        ws(); JV v;
        if (i >= x.size()) { bad = true; return v; }
        QChar c = x[i];
        if (c == '{') {
            v.t = JV::Obj; i++; ws();
            if (i < x.size() && x[i] == '}') { i++; return v; }
            for (;;) {
                ws(); if (i >= x.size() || x[i] != '"') { bad = true; return v; }
                QString k = str(); ws();
                if (i >= x.size() || x[i] != ':') { bad = true; return v; }
                i++; JV e = val(); if (bad) return v;
                bool found = false;
                for (auto &kv : v.o) if (kv.first == k) { kv.second = e; found = true; }
                if (!found) v.o.push_back({k, e});
                ws(); if (i < x.size() && x[i] == ',') { i++; continue; }
                if (i < x.size() && x[i] == '}') { i++; return v; }
                bad = true; return v;
            }
        }
        if (c == '[') {
            v.t = JV::Arr; i++; ws();
            if (i < x.size() && x[i] == ']') { i++; return v; }
            for (;;) {
                JV e = val(); if (bad) return v; v.a.push_back(e); ws();
                if (i < x.size() && x[i] == ',') { i++; continue; }
                if (i < x.size() && x[i] == ']') { i++; return v; }
                bad = true; return v;
            }
        }
        if (c == '"') { v.t = JV::Str; v.s = str(); return v; }
        if (lit("true")) { v.t = JV::Bool; v.b = true; return v; }
        if (lit("false")) { v.t = JV::Bool; v.b = false; return v; }
        if (lit("null")) { return v; }
        int st = i;
        while (i < x.size() && (x[i].isDigit() || x[i] == '-' || x[i] == '+' || x[i] == '.' || x[i] == 'e' || x[i] == 'E')) i++;
        if (st == i) { bad = true; return v; }
        v.t = JV::Num; v.s = x.mid(st, i - st);
        bool ok; v.s.toDouble(&ok); if (!ok) bad = true;
        return v;
    }
};
static QString jsonStr(const QString &s) {
    QString r = S("\"");
    for (QChar c : s) {
        ushort u = c.unicode();
        if (c == '"') r += S("\\\""); else if (c == '\\') r += S("\\\\");
        else if (u == '\n') r += S("\\n"); else if (u == '\r') r += S("\\r"); else if (u == '\t') r += S("\\t");
        else if (u == '\b') r += S("\\b"); else if (u == '\f') r += S("\\f");
        else if (u < 0x20) r += QString::asprintf("\\u%04x", u);
        else r += c;
    }
    return r + S("\"");
}
static QString jsonNum(const QString &t) {
    if (!t.contains(QLatin1Char('.')) && !t.contains(QLatin1Char('e')) && !t.contains(QLatin1Char('E'))) return t;
    double d = t.toDouble();
    QString r = QString::number(d, 'g', QLocale::FloatingPointShortest);
    if (!r.contains(QLatin1Char('.')) && !r.contains(QLatin1Char('e')) && !r.contains(S("inf")) && !r.contains(S("nan"))) r += S(".0");
    return r;
}
static QString jsonDump(const JV &v, int ind) {
    QString pad(ind + 2, QLatin1Char(' ')), end(ind, QLatin1Char(' '));
    switch (v.t) {
    case JV::Null: return S("null");
    case JV::Bool: return v.b ? S("true") : S("false");
    case JV::Num: return jsonNum(v.s);
    case JV::Str: return jsonStr(v.s);
    case JV::Arr: {
        if (v.a.empty()) return S("[]");
        QStringList it; for (const JV &e : v.a) it << pad + jsonDump(e, ind + 2);
        return S("[\n") + it.join(S(",\n")) + S("\n") + end + S("]");
    }
    case JV::Obj: {
        if (v.o.empty()) return S("{}");
        QStringList it; for (const auto &kv : v.o) it << pad + jsonStr(kv.first) + S(": ") + jsonDump(kv.second, ind + 2);
        return S("{\n") + it.join(S(",\n")) + S("\n") + end + S("}");
    }
    }
    return S("null");
}
static QByteArray readAll(const QString &p, bool *ok = nullptr) {
    QFile f(p);
    if (!f.open(QIODevice::ReadOnly)) { if (ok) *ok = false; return QByteArray(); }
    if (ok) *ok = true;
    return f.readAll();
}
static bool strictUtf8(const QByteArray &b);
static QJsonObject g_cfg_cache;
static std::mutex g_cfg_mu;

static QJsonObject read_config_json() {
    bool ok;
    QByteArray raw = readAll(config_path(), &ok);
    if (!ok || !strictUtf8(raw)) return QJsonObject();
    QJsonParseError pe;
    QJsonDocument d = QJsonDocument::fromJson(raw, &pe);
    if (pe.error != QJsonParseError::NoError || !d.isObject()) return QJsonObject();
    return d.object();
}
static void save_setting(const QString &key, const JV &value) {
    // config.json の一部の設定だけを書き換える(他のキーは保持)
    std::lock_guard<std::mutex> lk(g_cfg_mu);
    QString path = config_path();
    JV data; data.t = JV::Obj;
    bool ok;
    QByteArray raw = readAll(path, &ok);
    if (ok && strictUtf8(raw)) {
        QString txt = QString::fromUtf8(raw);
        if (txt.startsWith(QChar(0xfeff))) txt.clear();          // Python の json.loads も BOM は失敗
        JParser p(txt); JV v = p.val(); p.ws();
        if (!p.bad && p.i == txt.size() && v.t == JV::Obj) data = v;
    }
    bool found = false;
    for (auto &kv : data.o) if (kv.first == key) { kv.second = value; found = true; }
    if (!found) data.o.push_back({key, value});
    QDir().mkpath(pparent(path));
    QFile f(path);
    if (f.open(QIODevice::WriteOnly | QIODevice::Truncate)) f.write(jsonDump(data, 0).toUtf8());
}
static JV jStr(const QString &s) { JV v; v.t = JV::Str; v.s = s; return v; }
static JV jBool(bool b) { JV v; v.t = JV::Bool; v.b = b; return v; }
static JV jInt(int n) { JV v; v.t = JV::Num; v.s = QString::number(n); return v; }
static bool pyTruthy(const QJsonValue &v) {
    if (v.isBool()) return v.toBool();
    if (v.isDouble()) return v.toDouble() != 0;
    if (v.isString()) return !v.toString().isEmpty();
    if (v.isArray()) return !v.toArray().isEmpty();
    if (v.isObject()) return !v.toObject().isEmpty();
    return false;
}

// ---------------------------------------------------------------- プロファイル
static const QSet<QString> AUDIO_EXT = {".mp3", ".m4a", ".aac", ".mp4a", ".flac", ".wav", ".wma", ".ogg", ".oga",
    ".opus", ".aif", ".aiff", ".alac", ".dsf", ".dff", ".ape", ".wv", ".3gp", ".amr", ".mka", ".lpcm"};
static const QSet<QString> VIDEO_EXT = {".mp4", ".m4v", ".mkv", ".avi", ".wmv", ".mov", ".3gp", ".webm"};
static const QSet<QString> IMAGE_EXT = {".jpg", ".jpeg", ".png", ".gif", ".bmp", ".webp"};

struct Profile { QString music_dir, video_dir, image_dir; QStringList kinds; };
// 機種ごとの既定値。キーは機種名の部分一致(大文字小文字無視)。並び順も 0.7.0 と同じ
static std::vector<std::pair<QString, Profile>> PROFILES = {
    {"default", {"MUSIC", "VIDEO", "PICTURES", {"audio", "lyric"}}},
    {"nw-s", {"MUSIC", "", "", {"audio", "lyric"}}},      // NW-S766 など
    {"nw-a", {"MUSIC", "", "", {"audio", "lyric"}}},
    {"nw-zx", {"MUSIC", "", "", {"audio", "lyric"}}},
    {"nw-wm", {"MUSIC", "", "", {"audio", "lyric"}}},
    // Android搭載機 (NW-A100/ZX500系以降) は動画・画像も可
    {"android", {"Music", "Movies", "Pictures", {"audio", "lyric", "video", "image"}}},
};
static std::mutex g_prof_mu;
static Profile *findProfile(const QString &k) { for (auto &p : PROFILES) if (p.first == k) return &p.second; return nullptr; }

static QJsonObject load_config() {
    // ~/.config/walkman-transfer/config.json の profiles で上書き/追加できる
    QJsonObject data = read_config_json();
    QJsonValue pv = data.value(S("profiles"));
    if (pv.isObject()) {
        std::lock_guard<std::mutex> lk(g_prof_mu);
        QJsonObject po = pv.toObject();
        // QJsonObject はキーを並べ替えるため、元の順番は順番を保つパーサで取る
        QStringList order;
        bool ok; QByteArray raw = readAll(config_path(), &ok);
        JParser jp(QString::fromUtf8(raw)); JV root = jp.val();
        if (!jp.bad && root.t == JV::Obj) for (auto &kv : root.o) if (kv.first == S("profiles") && kv.second.t == JV::Obj) for (auto &e : kv.second.o) order << e.first;
        for (const QString &k : po.keys()) if (!order.contains(k)) order << k;
        for (const QString &k : order) {
            QJsonValue v = po.value(k);
            if (!v.isObject()) continue;
            QJsonObject o = v.toObject();
            Profile base = *findProfile(S("default"));
            if (o.contains(S("music_dir"))) base.music_dir = o.value(S("music_dir")).toString();
            if (o.contains(S("video_dir"))) base.video_dir = o.value(S("video_dir")).toString();
            if (o.contains(S("image_dir"))) base.image_dir = o.value(S("image_dir")).toString();
            if (o.contains(S("kinds"))) { base.kinds.clear(); for (const QJsonValue &x : o.value(S("kinds")).toArray()) base.kinds << x.toString(); }
            QString key = k.toLower();
            if (Profile *p = findProfile(key)) *p = base; else PROFILES.push_back({key, base});
        }
    }
    return data;
}
static Profile pick_profile(const QString &name) {
    std::lock_guard<std::mutex> lk(g_prof_mu);
    QString n = name.toLower();
    QString best = S("default");
    for (auto &kv : PROFILES) {
        const QString &key = kv.first;
        if (key != S("default") && n.contains(key) && key.size() > (best != S("default") ? best.size() : 0)) best = key;
    }
    return *findProfile(best);
}
static QString kind_of(const QString &path) {
    QString e = psuffix(pname(path)).toLower();
    if (e == S(".lrc")) return S("lyric");
    // .mp4 は動画として扱う(音声のみの許可設定なら対象外になる)
    if (VIDEO_EXT.contains(e) && e != S(".3gp")) return S("video");
    if (AUDIO_EXT.contains(e)) return S("audio");
    if (IMAGE_EXT.contains(e)) return S("image");
    return QString();
}

// ---------------------------------------------------------------- デバイス検出
static QString gvfs_root() { return QString::asprintf("/run/user/%u/gvfs", (unsigned)getuid()); }
static QString home_gvfs() { return normPath(QDir::homePath() + S("/.gvfs")); }

static QStringList device_signature() {
    // デバイスの抜き差しを、機器そのものには触らずに安く調べる(gvfsの一覧と/proc/mounts だけ)
    QStringList sig;
    for (const QString &root : {gvfs_root(), home_gvfs()}) {
        int err;
        auto ents = readDir(root, &err);
        if (err) continue;
        QStringList n;
        for (auto &e : ents) if (e.name.startsWith(S("mtp:"))) n << e.name;
        std::sort(n.begin(), n.end());
        sig << n;
    }
    bool ok; QByteArray m = readAll(S("/proc/mounts"), &ok);
    if (ok) for (const QString &line : pysplitlines(QString::fromUtf8(m))) {
        QStringList parts = pysplit(line);
        if (parts.size() > 1 && (parts[1].startsWith(S("/run/media/")) || parts[1].startsWith(S("/media/")) || parts[1].startsWith(S("/mnt/")))) sig << parts[1];
    }
    return sig;
}

// Walkman本体のルートにあるマーカーファイル(NW-S766で確認。大文字小文字は区別しない)
static const char *WALKMAN_MARKERS[] = {"devicon.fil", "capability_00.xml"};
struct ProbeRes { int level; QStringList markers; QString reason; };
static std::map<QString, std::pair<double, ProbeRes>> g_probe_cache;
static std::mutex g_probe_mu;

static ProbeRes probe_walkman(const QString &path, const QString &name, bool force) {
    // level 2 = 確認済み / 1 = 推定 (名前に walkman / sony / nw-) / 0 = 未確認
    double now = monotonic();
    {
        std::lock_guard<std::mutex> lk(g_probe_mu);
        auto it = g_probe_cache.find(path);
        if (it != g_probe_cache.end() && !force && now - it->second.first < (it->second.second.level > 0 ? 120 : 20)) return it->second.second;
    }
    std::map<QString, QString> names;
    int err;
    for (auto &e : readDir(path, &err)) names[e.name.toLower()] = e.name;
    QStringList found;
    for (const char *m : WALKMAN_MARKERS) { auto it = names.find(S(m)); if (it != names.end()) found << it->second; }
    ProbeRes res;
    QString hay = (name + S(" ") + path).toLower();
    if (!found.isEmpty()) res = {2, found, S("マーカーファイルを確認: ") + found.join(S(", "))};
    else if (hay.contains(S("walkman")) || hay.contains(S("sony")) || hay.contains(S("nw-"))) res = {1, {}, S("マーカーファイルは無いが、名前から Walkman と推定")};
    else res = {0, {}, S("DevIcon.fil / capability_00.xml が見つからず、名前の手がかりもありません")};
    std::lock_guard<std::mutex> lk(g_probe_mu);
    g_probe_cache[path] = {now, res};
    return res;
}

struct Device {
    QString name, path, kind;   // kind: mtp / msc
    bool manual = false, has_music = false;
    int level = 0; QStringList markers; QString reason;
    Device() {}
    Device(const QString &n, const QString &p, const QString &k, bool man = false, bool music = false)
        : name(n), path(normPath(p)), kind(k), manual(man), has_music(music) {}
    Device &probe(bool force = false) { ProbeRes r = probe_walkman(path, name, force); level = r.level; markers = r.markers; reason = r.reason; return *this; }
    QString tag() const { if (manual) return S("手動"); return level == 2 ? S("Walkman") : level == 1 ? S("Walkman?") : S("その他"); }
    bool trusted() const { return level >= 1 || manual; }     // 書き込み/削除の前に確認が要らないデバイスか
    QString str() const { return S("[") + tag() + S("] ") + name + S("  (") + path + S(")"); }
    int score() const { return level * 10 + (kind == S("mtp") ? 2 : 0) + (has_music ? 1 : 0); }
};

static std::vector<Device> mtp_storages() {
    // gvfsのMTPマウント直下の各ストレージ(内蔵/SD)を返す
    std::vector<Device> found;
    for (const QString &root : {gvfs_root(), home_gvfs()}) {
        if (!isDir(root)) continue;
        int err;
        auto entries = readDir(root, &err);
        if (err) continue;
        for (auto &e : entries) {
            if (!e.name.startsWith(S("mtp:"))) continue;
            QString d = pjoin(root, e.name);
            int i = e.name.indexOf(S("host="));
            QString host = i < 0 ? e.name : e.name.mid(i + 5);
            std::vector<QString> subs;
            for (auto &s : readDir(d, &err)) { QString sp = pjoin(d, s.name); if (isDir(sp)) subs.push_back(sp); }
            if (subs.empty()) found.emplace_back(host, d, S("mtp"));
            else for (auto &s : subs) found.emplace_back(host + S(" / ") + pname(s), s, S("mtp"));
        }
    }
    return found;
}
static std::vector<Device> msc_mounts() {
    // USBマスストレージ候補(/run/media, /media, /mnt 以下)
    std::vector<Device> found;
    QSet<QString> seen;
    bool ok; QByteArray m = readAll(S("/proc/mounts"), &ok);
    if (!ok) return found;
    for (const QString &line : pysplitlines(QString::fromUtf8(m))) {
        QStringList parts = pysplit(line);
        if (parts.size() < 3) continue;
        QString mp = parts[1].replace(S("\\040"), S(" "));
        if (!(mp.startsWith(S("/run/media/")) || mp.startsWith(S("/media/")) || mp.startsWith(S("/mnt/"))) || seen.contains(mp)) continue;
        seen.insert(mp);
        QString p = normPath(mp);
        bool music = isDir(pjoin(p, S("MUSIC"))) || isDir(pjoin(p, S("Music"))) || isDir(pjoin(p, S("music")));
        found.emplace_back(pname(p), p, S("msc"), false, music);
    }
    return found;
}
static std::vector<Device> detect_devices(bool force = false) {
    if (force) { std::lock_guard<std::mutex> lk(g_probe_mu); g_probe_cache.clear(); }
    std::vector<Device> devs = mtp_storages();
    for (auto &d : msc_mounts()) devs.push_back(d);
    for (auto &d : devs) d.probe();
    return devs;
}

// ---------------------------------------------------------------- 文字コード (Python の utf-8 / cp932 / latin-1 / utf-16 と同じ判定)
// CP932 (Python の cp932 コーデックと同じ対応表。tools/gen で生成)
static const unsigned short CP932_SINGLE[128] = {128,0,0,0,0,0,0,0,0,0,0,0,0,0,0,0,0,0,0,0,0,0,0,0,0,0,0,0,0,0,0,0,63728,65377,65378,65379,65380,65381,65382,65383,65384,65385,65386,65387,65388,65389,65390,65391,65392,65393,65394,65395,65396,65397,65398,65399,65400,65401,65402,65403,65404,65405,65406,65407,65408,65409,65410,65411,65412,65413,65414,65415,65416,65417,65418,65419,65420,65421,65422,65423,65424,65425,65426,65427,65428,65429,65430,65431,65432,65433,65434,65435,65436,65437,65438,65439,0,0,0,0,0,0,0,0,0,0,0,0,0,0,0,0,0,0,0,0,0,0,0,0,0,0,0,0,0,63729,63730,63731};
static const unsigned char CP932_LEADS[60] = {129,130,131,132,133,134,135,136,137,138,139,140,141,142,143,144,145,146,147,148,149,150,151,152,153,154,155,156,157,158,159,224,225,226,227,228,229,230,231,232,233,234,235,236,237,238,239,240,241,242,243,244,245,246,247,248,249,250,251,252};
// 先頭バイトごとに 2 バイト目 0x40..0xFF の 192 個。0 = 対応なし
static const char CP932_HEX[] =
"300030013002ff0cff0e30fbff1aff1bff1fff01309b309c00b4ff4000a8ff3effe3ff3f30fd30fe309d309e30034edd30053006300730fc20152010ff0fff3cff5e2225ff5c2026202520182019201c201dff08ff0930143015ff3bff3dff5b"
"ff5d30083009300a300b300c300d300e300f30103011ff0bff0d00b100d7000000f7ff1d2260ff1cff1e22662267221e22342642264000b0203220332103ffe5ff04ffe0ffe1ff05ff03ff06ff0aff2000a72606260525cb25cf25ce25c725c6"
"25a125a025b325b225bd25bc203b301221922190219121933013000000000000000000000000000000000000000000002208220b2286228722822283222a22290000000000000000000000000000000022272228ffe221d221d4220022030000"
"0000000000000000000000000000000000000000222022a523122202220722612252226a226b221a223d221d2235222b222c0000000000000000000000000000212b2030266f266d266a2020202100b6000000000000000025ef000000000000"
"000000000000000000000000000000000000000000000000000000000000ff10ff11ff12ff13ff14ff15ff16ff17ff18ff190000000000000000000000000000ff21ff22ff23ff24ff25ff26ff27ff28ff29ff2aff2bff2cff2dff2eff2fff30"
"ff31ff32ff33ff34ff35ff36ff37ff38ff39ff3a0000000000000000000000000000ff41ff42ff43ff44ff45ff46ff47ff48ff49ff4aff4bff4cff4dff4eff4fff50ff51ff52ff53ff54ff55ff56ff57ff58ff59ff5a00000000000000003041"
"30423043304430453046304730483049304a304b304c304d304e304f3050305130523053305430553056305730583059305a305b305c305d305e305f3060306130623063306430653066306730683069306a306b306c306d306e306f30703071"
"30723073307430753076307730783079307a307b307c307d307e307f3080308130823083308430853086308730883089308a308b308c308d308e308f309030913092309300000000000000000000000000000000000000000000000000000000"
"30a130a230a330a430a530a630a730a830a930aa30ab30ac30ad30ae30af30b030b130b230b330b430b530b630b730b830b930ba30bb30bc30bd30be30bf30c030c130c230c330c430c530c630c730c830c930ca30cb30cc30cd30ce30cf30d0"
"30d130d230d330d430d530d630d730d830d930da30db30dc30dd30de30df000030e030e130e230e330e430e530e630e730e830e930ea30eb30ec30ed30ee30ef30f030f130f230f330f430f530f6000000000000000000000000000000000391"
"03920393039403950396039703980399039a039b039c039d039e039f03a003a103a303a403a503a603a703a803a90000000000000000000000000000000003b103b203b303b403b503b603b703b803b903ba03bb03bc03bd03be03bf03c003c1"
"03c303c403c503c603c703c803c900000000000000000000000000000000000000000000000000000000000000000000000000000000000000000000000000000000000000000000000000000000000000000000000000000000000000000000"
"04100411041204130414041504010416041704180419041a041b041c041d041e041f0420042104220423042404250426042704280429042a042b042c042d042e042f000000000000000000000000000000000000000000000000000000000000"
"04300431043204330434043504510436043704380439043a043b043c043d0000043e043f0440044104420443044404450446044704480449044a044b044c044d044e044f00000000000000000000000000000000000000000000000000002500"
"2502250c251025182514251c252c25242534253c25012503250f2513251b251725232533252b253b254b2520252f25282537253f251d253025252538254200000000000000000000000000000000000000000000000000000000000000000000"
"000000000000000000000000000000000000000000000000000000000000000000000000000000000000000000000000000000000000000000000000000000000000000000000000000000000000000000000000000000000000000000000000"
"000000000000000000000000000000000000000000000000000000000000000000000000000000000000000000000000000000000000000000000000000000000000000000000000000000000000000000000000000000000000000000000000"
"000000000000000000000000000000000000000000000000000000000000000000000000000000000000000000000000000000000000000000000000000000000000000000000000000000000000000000000000000000000000000000000000"
"000000000000000000000000000000000000000000000000000000000000000000000000000000000000000000000000000000000000000000000000000000000000000000000000000000000000000000000000000000000000000000000000"
"000000000000000000000000000000000000000000000000000000000000000000000000000000000000000000000000000000000000000000000000000000000000000000000000000000000000000000000000000000000000000000000000"
"000000000000000000000000000000000000000000000000000000000000000000000000000000000000000000000000000000000000000000000000000000000000000000000000000000000000000000000000000000000000000000000000"
"000000000000000000000000000000000000000000000000000000000000000000000000000000000000000000000000000000000000000000000000000000000000000000000000000000000000000000000000000000000000000000000000"
"000000000000000000000000000000000000000000000000000000000000000000000000000000000000000000000000000000000000000000000000000000000000000000000000000000000000000000000000000000000000000000000000"
"000000000000000000000000000000000000000000000000000000000000000000000000000000000000000000000000000000000000000000000000000000000000000000000000000000000000000000000000000000000000000000000000"
"2460246124622463246424652466246724682469246a246b246c246d246e246f247024712472247321602161216221632164216521662167216821690000334933143322334d331833273303333633513357330d33263323332b334a333b339c"
"339d339e338e338f33c433a100000000000000000000000000000000337b0000301d301f211633cd212132a432a532a632a732a8323132323239337e337d337c22522261222b222e2211221a22a52220221f22bf22352229222a000000000000"
"000000000000000000000000000000000000000000000000000000000000000000000000000000000000000000000000000000000000000000000000000000000000000000000000000000000000000000000000000000000000000000000000"
"000000000000000000000000000000000000000000000000000000000000000000000000000000000000000000000000000000000000000000000000000000000000000000000000000000000000000000000000000000000000000000000000"
"000000000000000000000000000000000000000000000000000000000000000000000000000000000000000000000000000000000000000000000000000000000000000000000000000000000000000000000000000000000000000000000000"
"000000000000000000000000000000000000000000000000000000000000000000000000000000000000000000000000000000000000000000000000000000000000000000000000000000000000000000000000000000000000000000004e9c"
"55165a03963f54c0611b632859f690228475831c7a5060aa63e16e2565ed846682a69bf56893572765a162715b9b59d0867b98f47d627dbe9b8e62167c9f88b75b895eb563096697684895c7978d674f4ee54f0a4f4d4f9d504956f2593759d4"
"5a015c0960df610f61706613690570ba754f757079fb7dad7def80c3840e88638b029055907a533b4e954ea557df80b290c178ef4e0058f16ea290387a328328828b9c2f5141537054bd54e156e059fb5f1598f26deb80e4852d000000000000"
"9662967096a097fb540b53f35b8770cf7fbd8fc296e8536f9d5c7aba4e11789381fc6e26561855046b1d851a9c3b59e553a96d6674dc958f56424e91904b96f2834f990c53e155b65b305f71662066f368046c386cf36d29745b76c87a4e9834"
"82f1885b8a6092ed6db275ab76ca99c560a68b018d8a95b2698e53ad518600005712583059445bb45ef6602863a963f46cbf6f14708e7114715971d5733f7e01827682d185979060925b9d1b586965bc6c5a752551f9592e59655f805fdc62bc"
"65fa6a2a6b276bb4738b7fc189569d2c9d0e9ec45ca16c96837b51045c4b61b681c6687672614e594ffa537860696e297a4f97f34e0b53164eee4f554f3d4fa14f7352a053ef5609590f5ac15bb65be179d16687679c67b66b4c6cb3706b73c2"
"798d79be7a3c7b8782b182db8304837783ef83d387668ab256298ca88fe6904e971e868a4fc45ce862117259753b81e582bd86fe8cc096c5991399d54ecb4f1a89e356de584a58ca5efb5feb602a6094606261d0621262d06539000000000000"
"9b41666668b06d777070754c76867d7582a587f9958b968e8c9d51f152be591654b35bb35d16616869826daf788d84cb88578a7293a79ab86d6c99a886d957a367ff86ce920e5283568754045ed362e164b9683c68386bbb737278ba7a6b899a"
"89d28d6b8f0390ed95a3969497695b665cb3697d984d984e639b7b206a2b00006a7f68b69c0d6f5f5272559d607062ec6d3b6e076ed1845b89108f444e149c3953f6691b6a3a9784682a515c7ac384b291dc938c565b9d286822830584317ca5"
"520882c574e64e7e4f8351a05bd2520a52d852e75dfb559a582a59e65b8c5b985bdb5e725e7960a3611f616361be63db656267d1685368fa6b3e6b536c576f226f976f4574b0751876e3770b7aff7ba17c217de97f367ff0809d8266839e89b3"
"8acc8cab908494519593959195a2966597d3992882184e38542b5cb85dcc73a9764c773c5ca97feb8d0b96c19811985498584f014f0e5371559c566857fa59475b095bc45c905e0c5e7e5fcc63ee673a65d765e2671f68cb68c4000000000000"
"6a5f5e306bc56c176c7d757f79485b637a007d005fbd898f8a188cb48d778ecc8f1d98e29a0e9b3c4e80507d510059935b9c622f628064ec6b3a72a0759179477fa987fb8abc8b7063ac83ca97a05409540355ab68546a588a70782767759ecd"
"53745ba2811a865090064e184e454ec74f1153ca54385bae5f13602565510000673d6c426c726ce3707874037a767aae7b087d1a7cfe7d6665e7725b53bb5c455de862d262e063196e20865a8a318ddd92f86f0179a69b5a4ea84eab4eac4f9b"
"4fa050d151477af6517151f653545321537f53eb55ac58835ce15f375f4a602f6050606d631f65596a4b6cc172c272ed77ef80f881058208854e90f793e197ff99579a5a4ef051dd5c2d6681696d5c4066f26975738968507c8150c552e45747"
"5dfe932665a46b236b3d7434798179bd7b4b7dca82b983cc887f895f8b398fd191d1541f92804e5d503653e5533a72d7739677e982e68eaf99c699c899d25177611a865e55b07a7a50765bd3904796854e326adb91e75c515c48000000000000"
"63987a9f6c9397748f617aaa718a96887c8268177e706851936c52f2541b85ab8a137fa48ecd90e15366888879414fc250be521151445553572d73ea578b59515f625f8460756176616761a963b2643a656c666f68426e1375667a3d7cfb7d4c"
"7d997e4b7f6b830e834a86cd8a088a638b668efd981a9d8f82b88fce9be800005287621f64836fc09699684150916b206c7a6f547a747d5088408a2367084ef6503950265065517c5238526355a7570f58055acc5efa61b261f862f36372691c"
"6a29727d72ac732e7814786f7d79770c80a9898b8b198ce28ed290639375967a98559a139e785143539f53b35e7b5f266e1b6e90738473fe7d4382378a008afa96504e4e500b53e4547c56fa59d15b645df15eab5f276238654567af6e5672d0"
"7cca88b480a180e183f0864e8a878de8923796c798679f134e944e924f0d53485449543e5a2f5f8c5fa1609f68a76a8e745a78818a9e8aa48b7791904e5e9bc94ea44f7c4faf501950165149516c529f52b952fe539a53e35411000000000000"
"540e5589575157a2597d5b545b5d5b8f5de55de75df75e785e835e9a5eb75f186052614c629762d863a7653b6602664366f4676d6821689769cb6c5f6d2a6d696e2f6e9d75327687786c7a3f7ce07d057d187d5e7db18015800380af80b18154"
"818f822a8352884c88618b1b8ca28cfc90ca91759271783f92fc95a4964d0000980599999ad89d3b525b52ab53f7540858d562f76fe08c6a8f5f9eb9514b523b544a56fd7a4091779d609ed273446f09817075115ffd60da9aa872db8fbc6b64"
"98034eca56f0576458be5a5a606861c7660f6606683968b16df775d57d3a826e9b424e9b4f5053c955065d6f5de65dee67fb6c99747378028a50939688df57505ea7632b50b550ac518d670054c9585e59bb5bb05f69624d63a1683d6b736e08"
"707d91c7728078157826796d658e7d3083dc88c18f09969b5264572867507f6a8ca151b45742962a583a698a80b454b25d0e57fc78959dfa4f5c524a548b643e6628671467f57a847b567d22932f685c9bad7b395319518a5237000000000000"
"5bdf62f664ae64e6672d6bba85a996d176909bd6634c93069bab76bf66524e09509853c25c7160e864926563685f71e673ca75237b977e8286958b838cdb9178991065ac66ab6b8b4ed54ed44f3a4f7f523a53f853f255e356db58eb59cb59c9"
"59ff5b505c4d5e025e2b5fd7601d6307652f5b5c65af65bd65e8679d6b6200006b7b6c0f7345794979c17cf87d197d2b80a2810281f389968a5e8a698a668a8c8aee8cc78cdc96cc98fc6b6f4e8b4f3c4f8d51505b575bfa6148630166426b21"
"6ecb6cbb723e74bd75d478c1793a800c803381ea84948f9e6c509e7f5f0f8b589d2b7afa8ef85b8d96eb4e0353f157f759315ac95ba460896e7f6f0675be8cea5b9f85007be0507267f4829d5c61854a7e1e820e51995c0463688d66659c716e"
"793e7d1780058b1d8eca906e86c790aa501f52fa5c3a6753707c7235914c91c8932b82e55bc25f3160f94e3b53d65b88624b67316b8a72e973e07a2e816b8da391529996511253d7546a5bff63886a397dac970056da53ce5468000000000000"
"5b975c315dde4fee610162fe6d3279c079cb7d427e4d7fd281ed821f8490884689728b908e748f2f9031914b916c96c6919c4ec04f4f514553415f93620e67d46c416e0b73637e2691cd928353d459195bbf6dd1795d7e2e7c9b587e719f51fa"
"88538ff04fca5cfb662577ac7ae3821c99ff51c65faa65ec696f6b896df300006e966f6476fe7d145de190759187980651e6521d6240669166d96e1a5eb67dd27f7266f885af85f78af852a953d959735e8f5f90605592e4966450b7511f52dd"
"5320534753ec54e8554655315617596859be5a3c5bb55c065c0f5c115c1a5e845e8a5ee05f70627f628462db638c63776607660c662d6676677e68a26a1f6a356cbc6d886e096e58713c7126716775c77701785d7901796579f07ae07b117ca7"
"7d39809683d6848b8549885d88f38a1f8a3c8a548a738c618cde91a49266937e9418969c97984e0a4e084e1e4e575197527057ce583458cc5b225e3860c564fe676167566d4472b675737a6384b88b7291b89320563157f498fe000000000000"
"62ed690d6b9671ed7e548077827289e698df87558fb15c3b4f384fe14fb555075a205bdd5be95fc3614e632f65b0664b68ee699b6d786df1753375b9771f795e79e67d3381e382af85aa89aa8a3a8eab8f9b903291dd97074eba4ec152035875"
"58ec5c0b751a5c3d814e8a0a8fc59663976d7b258acf9808916256f353a800009017543957825e2563a86c34708a77617c8b7fe088709042915493109318968f745e9ac45d075d69657067a28da896db636e6749691983c5981796c088fe6f84"
"647a5bf84e16702c755d662f51c4523652e259d35f8160276210653f6574661f667468f268166b636e057272751f76db7cbe805658f088fd897f8aa08a938acb901d91929752975965897a0e810696bb5e2d60dc621a65a56614679077f37a4d"
"7c4d7e3e810a8cac8d648de18e5f78a9520762d963a5644262988a2d7a837bc08aac96ea7d76820c87494ed95148534353605ba35c025c165ddd6226624764b0681368346cc96d456d1767d36f5c714e717d65cb7a7f7bad7dda000000000000"
"7e4a7fa8817a821b823985a68a6e8cce8df59078907792ad929195839bae524d55846f387136516879857e5581b37cce564c58515ca863aa66fe66fd695a72d9758f758e790e795679df7c977d207d4486078a34963b90619f2050e7527553cc"
"53e2500955aa58ee594f723d5b8b5c64531d60e360f3635c6383633f63bb000064cd65e966f95de369cd69fd6f1571e54e8975e976f87a937cdf7dcf7d9c806183498358846c84bc85fb88c58d709001906d9397971c9a1250cf5897618e81d3"
"85358d0890204fc3507452475373606f6349675f6e2c8db3901f4fd75c5e8cca65cf7d9a53528896517663c35b585b6b5c0a640d6751905c4ed6591a592a6c708a51553e581559a560f0625367c182356955964099c49a284f5358065bfe8010"
"5cb15e2f5f856020614b623466ff6cf06ede80ce817f82d4888b8cb89000902e968a9edb9bdb4ee353f059277b2c918d984c9df96edd7027535355445b856258629e62d36ca26fef74228a1794386fc18afe833851e786f853ea000000000000"
"53e94f4690548fb0596a81315dfd7aea8fbf68da8c3772f89c486a3d8ab04e3953585606576662c563a265e66b4e6de16e5b70ad77ed7aef7baa7dbb803d80c686cb8a95935b56e358c75f3e65ad66966a806bb575378ac7502477e557305f1b"
"6065667a6c6075f47a1a7f6e81f48718904599b37bc9755c7af97b5184c40000901079e97a9283365ae177404e2d4ef25b995fe062bd663c67f16ce8866b88778a3b914e92f399d06a177026732a82e784578caf4e01514651cb558b5bf55e16"
"5e335e815f145f355f6b5fb461f2631166a2671d6f6e7252753a773a80748139817887768abf8adc8d858df3929a957798029ce552c5635776f467156c8873cd8cc393ae96736d25589c690e69cc8ffd939a75db901a585a680263b469fb4f43"
"6f2c67d88fbb85267db49354693f6f70576a58f75b2c7d2c722a540a91e39db44ead4f4e505c507552438c9e544858245b9a5e1d5e955ead5ef75f1f608c62b5633a63d068af6c407887798e7a0b7de082478a028ae68e449013000000000000"
"90b8912d91d89f0e6ce5645864e265756ef476847b1b906993d16eba54f25fb964a48f4d8fed92445178586b59295c555e976dfb7e8f751c8cbc8ee2985b70b94f1d6bbf6fb1753096fb514e54105835585759ac5c605f926597675c6e21767b"
"83df8ced901490fd934d7825783a52aa5ea6571f597460125012515a51ac000051cd520055105854585859575b955cf65d8b60bc6295642d6771684368bc68df76d76dd86e6f6d9b706f71c85f5375d879777b497b547b527cd67d7152308463"
"856985e48a0e8b048c468e0f9003900f94199676982d9a3095d850cd52d5540c58025c0e61a7649e6d1e77b37ae580f48404905392855ce09d07533f5f975fb36d9c7279776379bf7be46bd272ec8aad68036a6151f87a8169345c4a9cf682eb"
"5bc59149701e56785c6f60c765666c8c8c5a90419813545166c7920d594890a351854e4d51ea85998b0e7058637a934b696299b47e047577535769608edf96e36c5d4e8c5c3c5f108fe953028cd1808986795eff65e54e735165000000000000"
"59825c3f97ee4efb598a5fcd8a8d6fe179b079625be78471732b71b15e745ff5637b649a71c37c984e435efc4e4b57dc56a260a96fc37d0d80fd813381bf8fb2899786a45df4628a64ad898767776ce26d3e743678345a467f7582ad99ac4ff3"
"5ec362dd63926557676f76c3724c80cc80ba8f29914d500d57f95a92688500006973716472fd8cb758f28ce0966a9019877f79e477e784294f2f5265535a62cd67cf6cca767d7b947c95823685848feb66dd6f2072067e1b83ab99c19ea651fd"
"7bb178727bb880877b486ae85e61808c75517560516b92626e8c767a91979aea4f107f70629c7b4f95a59ce9567a585986e496bc4f345224534a53cd53db5e06642c6591677f6c3e6c4e724872af73ed75547e41822c85e98ca97bc491c67169"
"981298ef633d6669756a76e478d0854386ee532a5351542659835e875f7c60b26249627962ab65906bd46ccc75b276ae789179d87dcb7f7780a588ab8ab98cbb907f975e98db6a0b7c3850995c3e5fae67876bd8743577097f8e000000000000"
"9f3b67ca7a175339758b9aed5f66819d83f180985f3c5fc575627b46903c686759eb5a9b7d10767e8b2c4ff55f6a6a196c376f0274e2796888688a558c795edf63cf75c579d282d7932892f2849c86ed9c2d54c15f6c658c6d5c70158ca78cd3"
"983b654f74f64e0d4ed857e0592b5a665bcc51a85e035e9c601662766577000065a7666e6d6e72367b268150819a82998b5c8ca08ce68d74961c96444fae64ab6b66821e8461856a90e85c01695398a8847a85574f0f526f5fa95e45670d798f"
"8179890789866df55f1762556cb84ecf72699b925206543b567458b361a4626e711a596e7c897cde7d1b96f06587805e4e194f75517558405e635e735f0a67c44e26853d9589965b7c73980150fb58c1765678a7522577a585117b86504f5909"
"72477bc77de88fba8fd4904d4fbf52c95a295f0197ad4fdd821792ea570363556b69752b88dc8f147a4252df58936155620a66ae6bcd7c3f83e950234ff853055446583159495b9d5cf05cef5d295e9662b16367653e65b9670b000000000000"
"6cd56ce170f978327e2b80de82b3840c84ec870289128a2a8c4a90a692d298fd9cf39d6c4e4f4ea1508d5256574a59a85e3d5fd85fd9623f66b4671b67d068d251927d2180aa81a88b008c8c8cbf927e96325420982c531750d5535c58a864b2"
"6734726777667a4691e652c36ca16b8658005e4c5954672c7ffb51e176c60000646978e89b549ebb57cb59b96627679a6bce54e969d95e55819c67959baa67fe9c52685d4ea64fe353c862b9672b6cab8fc44fad7e6d9ebf4e0761626e806f2b"
"85135473672a9b455df37b955cac5bc6871c6e4a84d17a14810859997c8d6c11772052d959227121725f77db97279d61690b5a7f5a1851a5540d547d660e76df8ff792989cf459ea725d6ec5514d68c97dbf7dec97629eba64786a2183025984"
"5b5f6bdb731b76f27db280178499513267289ed976ee676252ff99055c24623b7c7e8cb0554f60b67d0b958053014e5f51b6591c723a803691ce5f2577e253845f797d0485ac8a338e8d975667f385ae9453610961086cb97652000000000000"
"8aed8f38552f4f51512a52c753cb5ba55e7d60a0618263d6670967da6e676d8c733673377531795088d58a98904a909190f596c4878d59154e884f594e0e8a898f3f981050ad5e7c59965bb95eb863da63fa64c166dc694a69d86d0b6eb67194"
"75287aaf7f8a8000844984c989818b218e0a9065967d990a617e62916b3200006c836d747fcc7ffc6dc07f8587ba88f8676583b1983c96f76d1b7d61843d916a4e7153755d506b046feb85cd862d89a75229540f5c65674e68a87406748375e2"
"88cf88e191cc96e296785f8b73877acb844e63a0756552896d416e9c74097559786b7c9296867adc9f8d4fb6616e65c5865c4e864eae50da4e2151cc5bee659968816dbc731f764277ad7a1c7ce7826f8ad2907c91cf96759818529b7dd1502b"
"539867976dcb71d0743381e88f2a96a39c579e9f746058416d997d2f985e4ee44f364f8b51b752b15dba601c73b2793c82d3923496b796f6970a9e979f6266a66b74521752a370c888c25ec9604b61906f2371497c3e7df4806f000000000000"
"84ee9023932c54429b6f6ad370898cc28def973252b45a415eca5f046717697c69946d6a6f0f726272fc7bed8001807e874b90ce516d9e937984808b93328ad6502d548c8a716b6a8cc4810760d167a09df24e994e989c108a6b85c185686900"
"6e7e78978155000000000000000000000000000000000000000000000000000000000000000000000000000000000000000000000000000000000000000000000000000000000000000000000000000000000000000000000000000000005f0c"
"4e104e154e2a4e314e364e3c4e3f4e424e564e584e824e858c6b4e8a82125f0d4e8e4e9e4e9f4ea04ea24eb04eb34eb64ece4ecd4ec44ec64ec24ed74ede4eed4edf4ef74f094f5a4f304f5b4f5d4f574f474f764f884f8f4f984f7b4f694f70"
"4f914f6f4f864f9651184fd44fdf4fce4fd84fdb4fd14fda4fd04fe44fe5501a50285014502a502550054f1c4ff650215029502c4ffe4fef50115006504350476703505550505048505a5056506c50785080509a508550b450b2000000000000"
"50c950ca50b350c250d650de50e550ed50e350ee50f950f5510951015102511651155114511a5121513a5137513c513b513f51405152514c515451627af85169516a516e5180518256d8518c5189518f519151935195519651a451a651a251a9"
"51aa51ab51b351b151b251b051b551bd51c551c951db51e0865551e951ed000051f051f551fe5204520b5214520e5227522a522e52335239524f5244524b524c525e5254526a527452695273527f527d528d529452925271528852918fa88fa7"
"52ac52ad52bc52b552c152cd52d752de52e352e698ed52e052f352f552f852f9530653087538530d5310530f5315531a5323532f5331533353385340534653454e175349534d51d6535e5369536e5918537b53775382539653a053a653a553ae"
"53b053b653c37c1296d953df66fc71ee53ee53e853ed53fa5401543d5440542c542d543c542e54365429541d544e548f5475548e545f5471547754705492547b5480547654845490548654c754a254b854a554ac54c454c854a8000000000000"
"54ab54c254a454be54bc54d854e554e6550f551454fd54ee54ed54fa54e2553955405563554c552e555c55455556555755385533555d5599558054af558a559f557b557e5598559e55ae557c558355a9558755a855da55c555df55c455dc55e4"
"55d4561455f7561655fe55fd561b55f9564e565071df56345636563256380000566b5664562f566c566a56865680568a56a05694568f56a556ae56b656b456c256bc56c156c356c056c856ce56d156d356d756ee56f9570056ff570457095708"
"570b570d57135718571655c7571c572657375738574e573b5740574f576957c057885761577f5789579357a057b357a457aa57b057c357c657d457d257d3580a57d657e3580b5819581d587258215862584b58706bc05852583d5879588558b9"
"589f58ab58ba58de58bb58b858ae58c558d358d158d758d958d858e558dc58e458df58ef58fa58f958fb58fc58fd5902590a5910591b68a65925592c592d59325938593e7ad259555950594e595a5958596259605967596c5969000000000000"
"59785981599d4f5e4fab59a359b259c659e859dc598d59d959da5a255a1f5a115a1c5a095a1a5a405a6c5a495a355a365a625a6a5a9a5abc5abe5acb5ac25abd5ae35ad75ae65ae95ad65afa5afb5b0c5b0b5b165b325ad05b2a5b365b3e5b43"
"5b455b405b515b555b5a5b5b5b655b695b705b735b755b7865885b7a5b8000005b835ba65bb85bc35bc75bc95bd45bd05be45be65be25bde5be55beb5bf05bf65bf35c055c075c085c0d5c135c205c225c285c385c395c415c465c4e5c535c50"
"5c4f5b715c6c5c6e4e625c765c795c8c5c915c94599b5cab5cbb5cb65cbc5cb75cc55cbe5cc75cd95ce95cfd5cfa5ced5d8c5cea5d0b5d155d175d5c5d1f5d1b5d115d145d225d1a5d195d185d4c5d525d4e5d4b5d6c5d735d765d875d845d82"
"5da25d9d5dac5dae5dbd5d905db75dbc5dc95dcd5dd35dd25dd65ddb5deb5df25df55e0b5e1a5e195e115e1b5e365e375e445e435e405e4e5e575e545e5f5e625e645e475e755e765e7a9ebc5e7f5ea05ec15ec25ec85ed05ecf000000000000"
"5ed65ee35edd5eda5edb5ee25ee15ee85ee95eec5ef15ef35ef05ef45ef85efe5f035f095f5d5f5c5f0b5f115f165f295f2d5f385f415f485f4c5f4e5f2f5f515f565f575f595f615f6d5f735f775f835f825f7f5f8a5f885f915f875f9e5f99"
"5f985fa05fa85fad5fbc5fd65ffb5fe45ff85ff15fdd60b35fff602160600000601960106029600e6031601b6015602b6026600f603a605a6041606a6077605f604a6046604d6063604360646042606c606b60596081608d60e76083609a6084"
"609b60966097609260a7608b60e160b860e060d360b45ff060bd60c660b560d8614d6115610660f660f7610060f460fa6103612160fb60f1610d610e6147613e61286127614a613f613c612c6134613d614261446173617761586159615a616b"
"6174616f61656171615f615d6153617561996196618761ac6194619a618a619161ab61ae61cc61ca61c961f761c861c361c661ba61cb7f7961cd61e661e361f661fa61f461ff61fd61fc61fe620062086209620d620c6214621b000000000000"
"621e6221622a622e6230623262336241624e625e6263625b62606268627c62826289627e62926293629662d46283629462d762d162bb62cf62ff62c664d462c862dc62cc62ca62c262c7629b62c9630c62ee62f163276302630862ef62f56350"
"633e634d641c634f6396638e638063ab637663a3638f6389639f63b5636b0000636963be63e963c063c663e363c963d263f663c4641664346406641364266436651d64176428640f6467646f6476644e652a6495649364a564a9648864bc64da"
"64d264c564c764bb64d864c264f164e7820964e064e162ac64e364ef652c64f664f464f264fa650064fd6518651c650565246523652b65346535653765366538754b654865566555654d6558655e655d65726578658265838b8a659b659f65ab"
"65b765c365c665c165c465cc65d265db65d965e065e165f16772660a660365fb6773663566366634661c664f664466496641665e665d666466676668665f6662667066836688668e668966846698669d66c166b966c966be66bc000000000000"
"66c466b866d666da66e0663f66e666e966f066f566f7670f6716671e672667279738672e673f67366741673867376746675e67606759676367646789677067a9677c676a678c678b67a667a1678567b767ef67b467ec67b367e967b867e467de"
"67dd67e267ee67b967ce67c667e76a9c681e684668296840684d6832684e000068b3682b685968636877687f689f688f68ad6894689d689b68836aae68b9687468b568a068ba690f688d687e690168ca690868d86922692668e1690c68cd68d4"
"68e768d569366912690468d768e3692568f968e068ef6928692a691a6923692168c669796977695c6978696b6954697e696e69396974693d695969306961695e695d6981696a69b269ae69d069bf69c169d369be69ce5be869ca69dd69bb69c3"
"69a76a2e699169a0699c699569b469de69e86a026a1b69ff6b0a69f969f269e76a0569b16a1e69ed6a1469eb6a0a6a126ac16a236a136a446a0c6a726a366a786a476a626a596a666a486a386a226a906a8d6aa06a846aa26aa3000000000000"
"6a9786176abb6ac36ac26ab86ab36aac6ade6ad16adf6aaa6ada6aea6afb6b0586166afa6b126b169b316b1f6b386b3776dc6b3998ee6b476b436b496b506b596b546b5b6b5f6b616b786b796b7f6b806b846b836b8d6b986b956b9e6ba46baa"
"6bab6baf6bb26bb16bb36bb76bbc6bc66bcb6bd36bdf6bec6beb6bf36bef00009ebe6c086c136c146c1b6c246c236c5e6c556c626c6a6c826c8d6c9a6c816c9b6c7e6c686c736c926c906cc46cf16cd36cbd6cd76cc56cdd6cae6cb16cbe6cba"
"6cdb6cef6cd96cea6d1f884d6d366d2b6d3d6d386d196d356d336d126d0c6d636d936d646d5a6d796d596d8e6d956fe46d856df96e156e0a6db56dc76de66db86dc66dec6dde6dcc6de86dd26dc56dfa6dd96de46dd56dea6dee6e2d6e6e6e2e"
"6e196e726e5f6e3e6e236e6b6e2b6e766e4d6e1f6e436e3a6e4e6e246eff6e1d6e386e826eaa6e986ec96eb76ed36ebd6eaf6ec46eb26ed46ed56e8f6ea56ec26e9f6f416f11704c6eec6ef86efe6f3f6ef26f316eef6f326ecc000000000000"
"6f3e6f136ef76f866f7a6f786f816f806f6f6f5b6ff36f6d6f826f7c6f586f8e6f916fc26f666fb36fa36fa16fa46fb96fc66faa6fdf6fd56fec6fd46fd86ff16fee6fdb7009700b6ffa70117001700f6ffe701b701a6f74701d7018701f7030"
"703e7032705170637099709270af70f170ac70b870b370ae70df70cb70dd000070d9710970fd711c711971657155718871667162714c7156716c718f71fb7184719571a871ac71d771b971be71d271c971d471ce71e071ec71e771f571fc71f9"
"71ff720d7210721b7228722d722c72307232723b723c723f72407246724b72587274727e7282728172877292729672a272a772b972b272c372c672c472ce72d272e272e072e172f972f7500f7317730a731c7316731d7334732f73297325733e"
"734e734f9ed87357736a7368737073787375737b737a73c873b373ce73bb73c073e573ee73de74a27405746f742573f87432743a7455743f745f74597441745c746974707463746a7476747e748b749e74a774ca74cf74d473f1000000000000"
"74e074e374e774e974ee74f274f074f174f874f7750475037505750c750e750d75157513751e7526752c753c7544754d754a7549755b7546755a756975647567756b756d75787576758675877574758a758975827594759a759d75a575a375c2"
"75b375c375b575bd75b875bc75b175cd75ca75d275d975e375de75fe75ff000075fc760175f075fa75f275f3760b760d7609761f7627762076217622762476347630763b764776487646765c76587661766276687669766a7667766c76707672"
"76767678767c768076837688768b768e769676937699769a76b076b476b876b976ba76c276cd76d676d276de76e176e576e776ea862f76fb77087707770477297724771e77257726771b773777387747775a7768776b775b7765777f777e7779"
"778e778b779177a0779e77b077b677b977bf77bc77bd77bb77c777cd77d777da77dc77e377ee77fc780c781279267820792a7845788e78747886787c789a788c78a378b578aa78af78d178c678cb78d478be78bc78c578ca78ec000000000000"
"78e778da78fd78f47907791279117919792c792b794079607957795f795a79557953797a797f798a799d79a79f4b79aa79ae79b379b979ba79c979d579e779ec79e179e37a087a0d7a187a197a207a1f79807a317a3b7a3e7a377a437a577a49"
"7a617a627a699f9d7a707a797a7d7a887a977a957a987a967aa97ac87ab000007ab67ac57ac47abf90837ac77aca7acd7acf7ad57ad37ad97ada7add7ae17ae27ae67aed7af07b027b0f7b0a7b067b337b187b197b1e7b357b287b367b507b7a"
"7b047b4d7b0b7b4c7b457b757b657b747b677b707b717b6c7b6e7b9d7b987b9f7b8d7b9c7b9a7b8b7b927b8f7b5d7b997bcb7bc17bcc7bcf7bb47bc67bdd7be97c117c147be67be57c607c007c077c137bf37bf77c177c0d7bf67c237c277c2a"
"7c1f7c377c2b7c3d7c4c7c437c547c4f7c407c507c587c5f7c647c567c657c6c7c757c837c907ca47cad7ca27cab7ca17ca87cb37cb27cb17cae7cb97cbd7cc07cc57cc27cd87cd27cdc7ce29b3b7cef7cf27cf47cf67cfa7d06000000000000"
"7d027d1c7d157d0a7d457d4b7d2e7d327d3f7d357d467d737d567d4e7d727d687d6e7d4f7d637d937d897d5b7d8f7d7d7d9b7dba7dae7da37db57dc77dbd7dab7e3d7da27daf7ddc7db87d9f7db07dd87ddd7de47dde7dfb7df27de17e057e0a"
"7e237e217e127e317e1f7e097e0b7e227e467e667e3b7e357e397e437e3700007e327e3a7e677e5d7e567e5e7e597e5a7e797e6a7e697e7c7e7b7e837dd57e7d8fae7e7f7e887e897e8c7e927e907e937e947e967e8e7e9b7e9c7f387f3a7f45"
"7f4c7f4d7f4e7f507f517f557f547f587f5f7f607f687f697f677f787f827f867f837f887f877f8c7f947f9e7f9d7f9a7fa37faf7fb27fb97fae7fb67fb88b717fc57fc67fca7fd57fd47fe17fe67fe97ff37ff998dc80068004800b80128018"
"8019801c80218028803f803b804a804680528058805a805f8062806880738072807080768079807d807f808480868085809b8093809a80ad519080ac80db80e580d980dd80c480da80d6810980ef80f1811b81298123812f814b000000000000"
"968b8146813e8153815180fc8171816e81658166817481838188818a8180818281a0819581a481a3815f819381a981b081b581be81b881bd81c081c281ba81c981cd81d181d981d881c881da81df81e081e781fa81fb81fe8201820282058207"
"820a820d821082168229822b82388233824082598258825d825a825f8264000082628268826a826b822e827182778278827e828d829282ab829f82bb82ac82e182e382df82d282f482f382fa8393830382fb82f982de830682dc830982d98335"
"83348316833283318340833983508345832f832b831783188385839a83aa839f83a283968323838e8387838a837c83b58373837583a0838983a883f4841383eb83ce83fd840383d8840b83c183f7840783e083f2840d8422842083bd84388506"
"83fb846d842a843c855a84848477846b84ad846e848284698446842c846f8479843584ca846284b984bf849f84d984cd84bb84da84d084c184c684d684a1852184ff84f485178518852c851f8515851484fc8540856385588548000000000000"
"85418602854b8555858085a485888591858a85a8856d8594859b85ea8587859c8577857e859085c985ba85cf85b985d085d585dd85e585dc85f9860a8613860b85fe85fa86068622861a8630863f864d4e558654865f86678671869386a386a9"
"86aa868b868c86b686af86c486c686b086c9882386ab86d486de86e986ec000086df86db86ef8712870687088700870386fb87118709870d86f9870a8734873f8737873b87258729871a8760875f8778874c874e877487578768876e87598753"
"8763876a880587a2879f878287af87cb87bd87c087d096d687ab87c487b387c787c687bb87ef87f287e0880f880d87fe87f687f7880e87d2881188168815882288218831883688398827883b8844884288528859885e8862886b8881887e889e"
"8875887d88b5887288828897889288ae889988a2888d88a488b088bf88b188c388c488d488d888d988dd88f9890288fc88f488e888f28904890c890a89138943891e8925892a892b89418944893b89368938894c891d8960895e000000000000"
"89668964896d896a896f89748977897e89838988898a8993899889a189a989a689ac89af89b289ba89bd89bf89c089da89dc89dd89e789f489f88a038a168a108a0c8a1b8a1d8a258a368a418a5b8a528a468a488a7c8a6d8a6c8a628a858a82"
"8a848aa88aa18a918aa58aa68a9a8aa38ac48acd8ac28ada8aeb8af38ae700008ae48af18b148ae08ae28af78ade8adb8b0c8b078b1a8ae18b168b108b178b208b3397ab8b268b2b8b3e8b288b418b4c8b4f8b4e8b498b568b5b8b5a8b6b8b5f"
"8b6c8b6f8b748b7d8b808b8c8b8e8b928b938b968b998b9a8c3a8c418c3f8c488c4c8c4e8c508c558c628c6c8c788c7a8c828c898c858c8a8c8d8c8e8c948c7c8c98621d8cad8caa8cbd8cb28cb38cae8cb68cc88cc18ce48ce38cda8cfd8cfa"
"8cfb8d048d058d0a8d078d0f8d0d8d109f4e8d138ccd8d148d168d678d6d8d718d738d818d998dc28dbe8dba8dcf8dda8dd68dcc8ddb8dcb8dea8deb8ddf8de38dfc8e088e098dff8e1d8e1e8e108e1f8e428e358e308e348e4a000000000000"
"8e478e498e4c8e508e488e598e648e608e2a8e638e558e768e728e7c8e818e878e858e848e8b8e8a8e938e918e948e998eaa8ea18eac8eb08ec68eb18ebe8ec58ec88ecb8edb8ee38efc8efb8eeb8efe8f0a8f058f158f128f198f138f1c8f1f"
"8f1b8f0c8f268f338f3b8f398f458f428f3e8f4c8f498f468f4e8f578f5c00008f628f638f648f9c8f9f8fa38fad8faf8fb78fda8fe58fe28fea8fef90878ff490058ff98ffa901190159021900d901e9016900b90279036903590398ff8904f"
"905090519052900e9049903e90569058905e9068906f907696a890729082907d90819080908a9089908f90a890af90b190b590e290e4624890db91029112911991329130914a9156915891639165916991739172918b9189918291a291ab91af"
"91aa91b591b491ba91c091c191c991cb91d091d691df91e191db91fc91f591f6921e91ff9214922c92159211925e925792459249926492489295923f924b9250929c92969293929b925a92cf92b992b792e9930f92fa9344932e000000000000"
"93199322931a9323933a9335933b935c9360937c936e935693b093ac93ad939493b993d693d793e893e593d893c393dd93d093c893e4941a941494139403940794109436942b94359421943a944194529444945b94609462945e946a92299470"
"94759477947d945a947c947e9481947f95829587958a9594959695989599000095a095a895a795ad95bc95bb95b995be95ca6ff695c395cd95cc95d595d495d695dc95e195e595e296219628962e962f9642964c964f964b9677965c965e965d"
"965f96669672966c968d96989695969796aa96a796b196b296b096b496b696b896b996ce96cb96c996cd894d96dc970d96d596f99704970697089713970e9711970f971697199724972a97309739973d973e97449746974897429749975c9760"
"97649766976852d2976b977197799785977c9781977a9786978b978f9790979c97a897a697a397b397b497c397c697c897cb97dc97ed9f4f97f27adf97f697f5980f980c9838982498219837983d9846984f984b986b986f9870000000000000"
"98719874987398aa98af98b198b698c498c398c698e998eb990399099912991499189921991d991e99249920992c992e993d993e9942994999459950994b99519952994c99559997999899a599ad99ae99bc99df99db99dd99d899d199ed99ee"
"99f199f299fb99f89a019a0f9a0599e29a199a2b9a379a459a429a409a4300009a3e9a559a4d9a5b9a579a5f9a629a659a649a699a6b9a6a9aad9ab09abc9ac09acf9ad19ad39ad49ade9adf9ae29ae39ae69aef9aeb9aee9af49af19af79afb"
"9b069b189b1a9b1f9b229b239b259b279b289b299b2a9b2e9b2f9b329b449b439b4f9b4d9b4e9b519b589b749b939b839b919b969b979b9f9ba09ba89bb49bc09bca9bb99bc69bcf9bd19bd29be39be29be49bd49be19c3a9bf29bf19bf09c15"
"9c149c099c139c0c9c069c089c129c0a9c049c2e9c1b9c259c249c219c309c479c329c469c3e9c5a9c609c679c769c789ce79cec9cf09d099d089ceb9d039d069d2a9d269daf9d239d1f9d449d159d129d419d3f9d3e9d469d48000000000000"
"9d5d9d5e9d649d519d509d599d729d899d879dab9d6f9d7a9d9a9da49da99db29dc49dc19dbb9db89dba9dc69dcf9dc29dd99dd39df89de69ded9def9dfd9e1a9e1b9e1e9e759e799e7d9e819e889e8b9e8c9e929e959e919e9d9ea59ea99eb8"
"9eaa9ead97619ecc9ece9ecf9ed09ed49edc9ede9edd9ee09ee59ee89eef00009ef49ef69ef79ef99efb9efc9efd9f079f0876b79f159f219f2c9f3e9f4a9f529f549f639f5f9f609f619f669f679f6c9f6a9f779f729f769f959f9c9fa0582f"
"69c79059746451dc71990000000000000000000000000000000000000000000000000000000000000000000000000000000000000000000000000000000000000000000000000000000000000000000000000000000000000000000000000000"
"000000000000000000000000000000000000000000000000000000000000000000000000000000000000000000000000000000000000000000000000000000000000000000000000000000000000000000000000000000000000000000000000"
"000000000000000000000000000000000000000000000000000000000000000000000000000000000000000000000000000000000000000000000000000000000000000000000000000000000000000000000000000000000000000000000000"
"000000000000000000000000000000000000000000000000000000000000000000000000000000000000000000000000000000000000000000000000000000000000000000000000000000000000000000000000000000000000000000000000"
"000000000000000000000000000000000000000000000000000000000000000000000000000000000000000000000000000000000000000000000000000000000000000000000000000000000000000000000000000000000000000000000000"
"000000000000000000000000000000000000000000000000000000000000000000000000000000000000000000000000000000000000000000000000000000000000000000000000000000000000000000000000000000000000000000000000"
"000000000000000000000000000000000000000000000000000000000000000000000000000000000000000000000000000000000000000000000000000000000000000000000000000000000000000000000000000000000000000000000000"
"000000000000000000000000000000000000000000000000000000000000000000000000000000000000000000000000000000000000000000000000000000000000000000000000000000000000000000000000000000000000000000000000"
"000000000000000000000000000000000000000000000000000000000000000000000000000000000000000000000000000000000000000000000000000000000000000000000000000000000000000000000000000000000000000000000000"
"000000000000000000000000000000000000000000000000000000000000000000000000000000000000000000000000000000000000000000000000000000000000000000000000000000000000000000000000000000000000000000000000"
"7e8a891c9348928884dc4fc970bb663168c892f966fb5f454e284ee14efc4f004f034f394f564f924f8a4f9a4f944fcd504050224fff501e504650705042509450f450d8514a5164519d51be51ec5215529c52a652c052db5300530753245372"
"539353b253ddfa0e549c548a54a954ff55865759576557ac57c857c7fa0f0000fa10589e58b2590b5953595b595d596359a459ba5b565bc0752f5bd85bec5c1e5ca65cba5cf55d275d53fa115d425d6d5db85db95dd05f215f345f675fb75fde"
"605d6085608a60de60d5612060f26111613761306198621362a663f56460649d64ce654e66006615663b6609662e661e6624666566576659fa126673669966a066b266bf66fa670ef929676667bb685267c06801684468cffa136968fa146998"
"69e26a306a6b6a466a736a7e6ae26ae46bd66c3f6c5c6c866c6f6cda6d046d876d6f6d966dac6dcf6df86df26dfc6e396e5c6e276e3c6ebf6f886fb56ff5700570077028708570ab710f7104715c71467147fa1571c171fe72b1000000000000"
"72be7324fa16737773bd73c973d673e373d2740773f57426742a7429742e74627489749f7501756f7682769c769e769b76a6fa17774652af7821784e7864787a7930fa18fa19fa1a7994fa1b799b7ad17ae7fa1c7aeb7b9efa1d7d487d5c7db7"
"7da07dd67e527f477fa1fa1e83018362837f83c783f6844884b4855385590000856bfa1f85b0fa20fa21880788f58a128a378a798aa78abe8adffa228af68b538b7f8cf08cf48d128d76fa238ecffa24fa25906790defa269115912791da91d7"
"91de91ed91ee91e491e592069210920a923a9240923c924e925992519239926792a79277927892e792d792d992d0fa2792d592e092d39325932192fbfa28931e92ff931d93029370935793a493c693de93f89431944594489592f9dcfa29969d"
"96af9733973b9743974d974f9751975598579865fa2afa2b9927fa2c999e9a4e9ad99adc9b759b729b8f9bb19bbb9c009d709d6bfa2d9e199ed1000000002170217121722173217421752176217721782179ffe2ffe4ff07ff02000000000000"
"000000000000000000000000000000000000000000000000000000000000000000000000000000000000000000000000000000000000000000000000000000000000000000000000000000000000000000000000000000000000000000000000"
"000000000000000000000000000000000000000000000000000000000000000000000000000000000000000000000000000000000000000000000000000000000000000000000000000000000000000000000000000000000000000000000000"
"000000000000000000000000000000000000000000000000000000000000000000000000000000000000000000000000000000000000000000000000000000000000000000000000000000000000000000000000000000000000000000000000"
"000000000000000000000000000000000000000000000000000000000000000000000000000000000000000000000000000000000000000000000000000000000000000000000000000000000000000000000000000000000000000000000000"
"e000e001e002e003e004e005e006e007e008e009e00ae00be00ce00de00ee00fe010e011e012e013e014e015e016e017e018e019e01ae01be01ce01de01ee01fe020e021e022e023e024e025e026e027e028e029e02ae02be02ce02de02ee02f"
"e030e031e032e033e034e035e036e037e038e039e03ae03be03ce03de03e0000e03fe040e041e042e043e044e045e046e047e048e049e04ae04be04ce04de04ee04fe050e051e052e053e054e055e056e057e058e059e05ae05be05ce05de05e"
"e05fe060e061e062e063e064e065e066e067e068e069e06ae06be06ce06de06ee06fe070e071e072e073e074e075e076e077e078e079e07ae07be07ce07de07ee07fe080e081e082e083e084e085e086e087e088e089e08ae08be08ce08de08e"
"e08fe090e091e092e093e094e095e096e097e098e099e09ae09be09ce09de09ee09fe0a0e0a1e0a2e0a3e0a4e0a5e0a6e0a7e0a8e0a9e0aae0abe0ace0ade0aee0afe0b0e0b1e0b2e0b3e0b4e0b5e0b6e0b7e0b8e0b9e0bae0bb000000000000"
"e0bce0bde0bee0bfe0c0e0c1e0c2e0c3e0c4e0c5e0c6e0c7e0c8e0c9e0cae0cbe0cce0cde0cee0cfe0d0e0d1e0d2e0d3e0d4e0d5e0d6e0d7e0d8e0d9e0dae0dbe0dce0dde0dee0dfe0e0e0e1e0e2e0e3e0e4e0e5e0e6e0e7e0e8e0e9e0eae0eb"
"e0ece0ede0eee0efe0f0e0f1e0f2e0f3e0f4e0f5e0f6e0f7e0f8e0f9e0fa0000e0fbe0fce0fde0fee0ffe100e101e102e103e104e105e106e107e108e109e10ae10be10ce10de10ee10fe110e111e112e113e114e115e116e117e118e119e11a"
"e11be11ce11de11ee11fe120e121e122e123e124e125e126e127e128e129e12ae12be12ce12de12ee12fe130e131e132e133e134e135e136e137e138e139e13ae13be13ce13de13ee13fe140e141e142e143e144e145e146e147e148e149e14a"
"e14be14ce14de14ee14fe150e151e152e153e154e155e156e157e158e159e15ae15be15ce15de15ee15fe160e161e162e163e164e165e166e167e168e169e16ae16be16ce16de16ee16fe170e171e172e173e174e175e176e177000000000000"
"e178e179e17ae17be17ce17de17ee17fe180e181e182e183e184e185e186e187e188e189e18ae18be18ce18de18ee18fe190e191e192e193e194e195e196e197e198e199e19ae19be19ce19de19ee19fe1a0e1a1e1a2e1a3e1a4e1a5e1a6e1a7"
"e1a8e1a9e1aae1abe1ace1ade1aee1afe1b0e1b1e1b2e1b3e1b4e1b5e1b60000e1b7e1b8e1b9e1bae1bbe1bce1bde1bee1bfe1c0e1c1e1c2e1c3e1c4e1c5e1c6e1c7e1c8e1c9e1cae1cbe1cce1cde1cee1cfe1d0e1d1e1d2e1d3e1d4e1d5e1d6"
"e1d7e1d8e1d9e1dae1dbe1dce1dde1dee1dfe1e0e1e1e1e2e1e3e1e4e1e5e1e6e1e7e1e8e1e9e1eae1ebe1ece1ede1eee1efe1f0e1f1e1f2e1f3e1f4e1f5e1f6e1f7e1f8e1f9e1fae1fbe1fce1fde1fee1ffe200e201e202e203e204e205e206"
"e207e208e209e20ae20be20ce20de20ee20fe210e211e212e213e214e215e216e217e218e219e21ae21be21ce21de21ee21fe220e221e222e223e224e225e226e227e228e229e22ae22be22ce22de22ee22fe230e231e232e233000000000000"
"e234e235e236e237e238e239e23ae23be23ce23de23ee23fe240e241e242e243e244e245e246e247e248e249e24ae24be24ce24de24ee24fe250e251e252e253e254e255e256e257e258e259e25ae25be25ce25de25ee25fe260e261e262e263"
"e264e265e266e267e268e269e26ae26be26ce26de26ee26fe270e271e2720000e273e274e275e276e277e278e279e27ae27be27ce27de27ee27fe280e281e282e283e284e285e286e287e288e289e28ae28be28ce28de28ee28fe290e291e292"
"e293e294e295e296e297e298e299e29ae29be29ce29de29ee29fe2a0e2a1e2a2e2a3e2a4e2a5e2a6e2a7e2a8e2a9e2aae2abe2ace2ade2aee2afe2b0e2b1e2b2e2b3e2b4e2b5e2b6e2b7e2b8e2b9e2bae2bbe2bce2bde2bee2bfe2c0e2c1e2c2"
"e2c3e2c4e2c5e2c6e2c7e2c8e2c9e2cae2cbe2cce2cde2cee2cfe2d0e2d1e2d2e2d3e2d4e2d5e2d6e2d7e2d8e2d9e2dae2dbe2dce2dde2dee2dfe2e0e2e1e2e2e2e3e2e4e2e5e2e6e2e7e2e8e2e9e2eae2ebe2ece2ede2eee2ef000000000000"
"e2f0e2f1e2f2e2f3e2f4e2f5e2f6e2f7e2f8e2f9e2fae2fbe2fce2fde2fee2ffe300e301e302e303e304e305e306e307e308e309e30ae30be30ce30de30ee30fe310e311e312e313e314e315e316e317e318e319e31ae31be31ce31de31ee31f"
"e320e321e322e323e324e325e326e327e328e329e32ae32be32ce32de32e0000e32fe330e331e332e333e334e335e336e337e338e339e33ae33be33ce33de33ee33fe340e341e342e343e344e345e346e347e348e349e34ae34be34ce34de34e"
"e34fe350e351e352e353e354e355e356e357e358e359e35ae35be35ce35de35ee35fe360e361e362e363e364e365e366e367e368e369e36ae36be36ce36de36ee36fe370e371e372e373e374e375e376e377e378e379e37ae37be37ce37de37e"
"e37fe380e381e382e383e384e385e386e387e388e389e38ae38be38ce38de38ee38fe390e391e392e393e394e395e396e397e398e399e39ae39be39ce39de39ee39fe3a0e3a1e3a2e3a3e3a4e3a5e3a6e3a7e3a8e3a9e3aae3ab000000000000"
"e3ace3ade3aee3afe3b0e3b1e3b2e3b3e3b4e3b5e3b6e3b7e3b8e3b9e3bae3bbe3bce3bde3bee3bfe3c0e3c1e3c2e3c3e3c4e3c5e3c6e3c7e3c8e3c9e3cae3cbe3cce3cde3cee3cfe3d0e3d1e3d2e3d3e3d4e3d5e3d6e3d7e3d8e3d9e3dae3db"
"e3dce3dde3dee3dfe3e0e3e1e3e2e3e3e3e4e3e5e3e6e3e7e3e8e3e9e3ea0000e3ebe3ece3ede3eee3efe3f0e3f1e3f2e3f3e3f4e3f5e3f6e3f7e3f8e3f9e3fae3fbe3fce3fde3fee3ffe400e401e402e403e404e405e406e407e408e409e40a"
"e40be40ce40de40ee40fe410e411e412e413e414e415e416e417e418e419e41ae41be41ce41de41ee41fe420e421e422e423e424e425e426e427e428e429e42ae42be42ce42de42ee42fe430e431e432e433e434e435e436e437e438e439e43a"
"e43be43ce43de43ee43fe440e441e442e443e444e445e446e447e448e449e44ae44be44ce44de44ee44fe450e451e452e453e454e455e456e457e458e459e45ae45be45ce45de45ee45fe460e461e462e463e464e465e466e467000000000000"
"e468e469e46ae46be46ce46de46ee46fe470e471e472e473e474e475e476e477e478e479e47ae47be47ce47de47ee47fe480e481e482e483e484e485e486e487e488e489e48ae48be48ce48de48ee48fe490e491e492e493e494e495e496e497"
"e498e499e49ae49be49ce49de49ee49fe4a0e4a1e4a2e4a3e4a4e4a5e4a60000e4a7e4a8e4a9e4aae4abe4ace4ade4aee4afe4b0e4b1e4b2e4b3e4b4e4b5e4b6e4b7e4b8e4b9e4bae4bbe4bce4bde4bee4bfe4c0e4c1e4c2e4c3e4c4e4c5e4c6"
"e4c7e4c8e4c9e4cae4cbe4cce4cde4cee4cfe4d0e4d1e4d2e4d3e4d4e4d5e4d6e4d7e4d8e4d9e4dae4dbe4dce4dde4dee4dfe4e0e4e1e4e2e4e3e4e4e4e5e4e6e4e7e4e8e4e9e4eae4ebe4ece4ede4eee4efe4f0e4f1e4f2e4f3e4f4e4f5e4f6"
"e4f7e4f8e4f9e4fae4fbe4fce4fde4fee4ffe500e501e502e503e504e505e506e507e508e509e50ae50be50ce50de50ee50fe510e511e512e513e514e515e516e517e518e519e51ae51be51ce51de51ee51fe520e521e522e523000000000000"
"e524e525e526e527e528e529e52ae52be52ce52de52ee52fe530e531e532e533e534e535e536e537e538e539e53ae53be53ce53de53ee53fe540e541e542e543e544e545e546e547e548e549e54ae54be54ce54de54ee54fe550e551e552e553"
"e554e555e556e557e558e559e55ae55be55ce55de55ee55fe560e561e5620000e563e564e565e566e567e568e569e56ae56be56ce56de56ee56fe570e571e572e573e574e575e576e577e578e579e57ae57be57ce57de57ee57fe580e581e582"
"e583e584e585e586e587e588e589e58ae58be58ce58de58ee58fe590e591e592e593e594e595e596e597e598e599e59ae59be59ce59de59ee59fe5a0e5a1e5a2e5a3e5a4e5a5e5a6e5a7e5a8e5a9e5aae5abe5ace5ade5aee5afe5b0e5b1e5b2"
"e5b3e5b4e5b5e5b6e5b7e5b8e5b9e5bae5bbe5bce5bde5bee5bfe5c0e5c1e5c2e5c3e5c4e5c5e5c6e5c7e5c8e5c9e5cae5cbe5cce5cde5cee5cfe5d0e5d1e5d2e5d3e5d4e5d5e5d6e5d7e5d8e5d9e5dae5dbe5dce5dde5dee5df000000000000"
"e5e0e5e1e5e2e5e3e5e4e5e5e5e6e5e7e5e8e5e9e5eae5ebe5ece5ede5eee5efe5f0e5f1e5f2e5f3e5f4e5f5e5f6e5f7e5f8e5f9e5fae5fbe5fce5fde5fee5ffe600e601e602e603e604e605e606e607e608e609e60ae60be60ce60de60ee60f"
"e610e611e612e613e614e615e616e617e618e619e61ae61be61ce61de61e0000e61fe620e621e622e623e624e625e626e627e628e629e62ae62be62ce62de62ee62fe630e631e632e633e634e635e636e637e638e639e63ae63be63ce63de63e"
"e63fe640e641e642e643e644e645e646e647e648e649e64ae64be64ce64de64ee64fe650e651e652e653e654e655e656e657e658e659e65ae65be65ce65de65ee65fe660e661e662e663e664e665e666e667e668e669e66ae66be66ce66de66e"
"e66fe670e671e672e673e674e675e676e677e678e679e67ae67be67ce67de67ee67fe680e681e682e683e684e685e686e687e688e689e68ae68be68ce68de68ee68fe690e691e692e693e694e695e696e697e698e699e69ae69b000000000000"
"e69ce69de69ee69fe6a0e6a1e6a2e6a3e6a4e6a5e6a6e6a7e6a8e6a9e6aae6abe6ace6ade6aee6afe6b0e6b1e6b2e6b3e6b4e6b5e6b6e6b7e6b8e6b9e6bae6bbe6bce6bde6bee6bfe6c0e6c1e6c2e6c3e6c4e6c5e6c6e6c7e6c8e6c9e6cae6cb"
"e6cce6cde6cee6cfe6d0e6d1e6d2e6d3e6d4e6d5e6d6e6d7e6d8e6d9e6da0000e6dbe6dce6dde6dee6dfe6e0e6e1e6e2e6e3e6e4e6e5e6e6e6e7e6e8e6e9e6eae6ebe6ece6ede6eee6efe6f0e6f1e6f2e6f3e6f4e6f5e6f6e6f7e6f8e6f9e6fa"
"e6fbe6fce6fde6fee6ffe700e701e702e703e704e705e706e707e708e709e70ae70be70ce70de70ee70fe710e711e712e713e714e715e716e717e718e719e71ae71be71ce71de71ee71fe720e721e722e723e724e725e726e727e728e729e72a"
"e72be72ce72de72ee72fe730e731e732e733e734e735e736e737e738e739e73ae73be73ce73de73ee73fe740e741e742e743e744e745e746e747e748e749e74ae74be74ce74de74ee74fe750e751e752e753e754e755e756e757000000000000"
"21702171217221732174217521762177217821792160216121622163216421652166216721682169ffe2ffe4ff07ff0232312116212122357e8a891c9348928884dc4fc970bb663168c892f966fb5f454e284ee14efc4f004f034f394f564f92"
"4f8a4f9a4f944fcd504050224fff501e504650705042509450f450d8514a00005164519d51be51ec5215529c52a652c052db5300530753245372539353b253ddfa0e549c548a54a954ff55865759576557ac57c857c7fa0ffa10589e58b2590b"
"5953595b595d596359a459ba5b565bc0752f5bd85bec5c1e5ca65cba5cf55d275d53fa115d425d6d5db85db95dd05f215f345f675fb75fde605d6085608a60de60d5612060f26111613761306198621362a663f56460649d64ce654e66006615"
"663b6609662e661e6624666566576659fa126673669966a066b266bf66fa670ef929676667bb685267c06801684468cffa136968fa14699869e26a306a6b6a466a736a7e6ae26ae46bd66c3f6c5c6c866c6f6cda6d046d876d6f000000000000"
"6d966dac6dcf6df86df26dfc6e396e5c6e276e3c6ebf6f886fb56ff5700570077028708570ab710f7104715c71467147fa1571c171fe72b172be7324fa16737773bd73c973d673e373d2740773f57426742a7429742e74627489749f7501756f"
"7682769c769e769b76a6fa17774652af7821784e7864787a7930fa18fa190000fa1a7994fa1b799b7ad17ae7fa1c7aeb7b9efa1d7d487d5c7db77da07dd67e527f477fa1fa1e83018362837f83c783f6844884b485538559856bfa1f85b0fa20"
"fa21880788f58a128a378a798aa78abe8adffa228af68b538b7f8cf08cf48d128d76fa238ecffa24fa25906790defa269115912791da91d791de91ed91ee91e491e592069210920a923a9240923c924e925992519239926792a79277927892e7"
"92d792d992d0fa2792d592e092d39325932192fbfa28931e92ff931d93029370935793a493c693de93f89431944594489592f9dcfa29969d96af9733973b9743974d974f9751975598579865fa2afa2b9927fa2c999e9a4e9ad9000000000000"
"9adc9b759b729b8f9bb19bbb9c009d709d6bfa2d9e199ed1000000000000000000000000000000000000000000000000000000000000000000000000000000000000000000000000000000000000000000000000000000000000000000000000"
"000000000000000000000000000000000000000000000000000000000000000000000000000000000000000000000000000000000000000000000000000000000000000000000000000000000000000000000000000000000000000000000000"
"000000000000000000000000000000000000000000000000000000000000000000000000000000000000000000000000000000000000000000000000000000000000000000000000000000000000000000000000000000000000000000000000"
"000000000000000000000000000000000000000000000000000000000000000000000000000000000000000000000000000000000000000000000000000000000000000000000000000000000000000000000000000000000000000000000000"
;

static bool strictUtf8(const QByteArray &b) {
    const unsigned char *p = (const unsigned char *)b.constData();
    int n = b.size(), i = 0;
    while (i < n) {
        unsigned c = p[i];
        if (c < 0x80) { i++; continue; }
        int len; unsigned cp, min;
        if ((c & 0xe0) == 0xc0) { len = 2; cp = c & 0x1f; min = 0x80; }
        else if ((c & 0xf0) == 0xe0) { len = 3; cp = c & 0x0f; min = 0x800; }
        else if ((c & 0xf8) == 0xf0) { len = 4; cp = c & 0x07; min = 0x10000; }
        else return false;
        if (i + len > n) return false;
        for (int k = 1; k < len; k++) { if ((p[i + k] & 0xc0) != 0x80) return false; cp = (cp << 6) | (p[i + k] & 0x3f); }
        if (cp < min || cp > 0x10ffff || (cp >= 0xd800 && cp <= 0xdfff)) return false;
        i += len;
    }
    return true;
}
static std::vector<unsigned short> g_cp932;
static int cp932Lead(unsigned char b) { for (int i = 0; i < (int)sizeof(CP932_LEADS); i++) if (CP932_LEADS[i] == b) return i; return -1; }
static bool decodeCp932(const QByteArray &b, QString *out) {
    if (g_cp932.empty()) {
        size_t n = strlen(CP932_HEX) / 4;
        g_cp932.resize(n);
        for (size_t i = 0; i < n; i++) { char t[5] = {CP932_HEX[i * 4], CP932_HEX[i * 4 + 1], CP932_HEX[i * 4 + 2], CP932_HEX[i * 4 + 3], 0}; g_cp932[i] = (unsigned short)strtoul(t, nullptr, 16); }
    }
    QString r;
    const unsigned char *p = (const unsigned char *)b.constData();
    int n = b.size();
    for (int i = 0; i < n; i++) {
        unsigned char c = p[i];
        if (c < 0x80) { r += QChar(c); continue; }
        int L = cp932Lead(c);
        if (L < 0) { unsigned short u = CP932_SINGLE[c - 0x80]; if (!u) return false; r += QChar(u); continue; }
        if (i + 1 >= n) return false;
        unsigned char t = p[i + 1];
        if (t < 0x40) return false;
        unsigned short u = g_cp932[L * 192 + (t - 0x40)];
        if (!u) return false;
        r += QChar(u); i++;
    }
    *out = r;
    return true;
}
static QString latin1(const QByteArray &b) { return QString::fromLatin1(b); }
static QString guessText(const QByteArray &b) {     // UTF-8 → CP932 → Latin-1 の順で試す
    if (strictUtf8(b)) return QString::fromUtf8(b);
    QString s;
    if (decodeCp932(b, &s)) return s;
    return latin1(b);
}
// mode: 0 = utf-16 (BOM、無ければ LE), 1 = utf-16-be, 2 = utf-16-le。replace = 不正な所を U+FFFD に (false なら捨てる)
static QString utf16(const QByteArray &b, int mode, bool replace) {
    const unsigned char *p = (const unsigned char *)b.constData();
    int n = b.size(), i = 0;
    bool be = mode == 1;
    if (mode == 0 && n >= 2) {
        if (p[0] == 0xff && p[1] == 0xfe) { be = false; i = 2; }
        else if (p[0] == 0xfe && p[1] == 0xff) { be = true; i = 2; }
    }
    QString r;
    std::vector<ushort> u;
    for (; i + 1 < n; i += 2) u.push_back(be ? (ushort)((p[i] << 8) | p[i + 1]) : (ushort)((p[i + 1] << 8) | p[i]));
    for (size_t k = 0; k < u.size(); k++) {
        ushort c = u[k];
        if (c >= 0xd800 && c <= 0xdbff) {
            if (k + 1 < u.size() && u[k + 1] >= 0xdc00 && u[k + 1] <= 0xdfff) { r += QChar(c); r += QChar(u[k + 1]); k++; }
            else if (replace) r += QChar(0xfffd);
        } else if (c >= 0xdc00 && c <= 0xdfff) { if (replace) r += QChar(0xfffd); }
        else r += QChar(c);
    }
    if ((n - i) % 2 == 1 && i < n && replace) r += QChar(0xfffd);
    return r;
}
static QString clean(const QString &v) { QString s = v; s.replace(QChar(0), QLatin1Char(' ')); return pysplit(s).join(QLatin1Char(' ')); }
static QString nullHead(const QString &s) { int i = s.indexOf(QChar(0)); return i < 0 ? s : s.left(i); }
static QByteArray nullHeadB(const QByteArray &b) { int i = b.indexOf('\0'); return i < 0 ? b : b.left(i); }

// ---------------------------------------------------------------- タグ読み取り
typedef std::map<QString, QString> Tags;
static void setdef(Tags &t, const QString &k, const QString &v) { if (!t.count(k)) t[k] = v; }

struct RFile {
    FILE *f = nullptr; qint64 size = 0;
    explicit RFile(const QString &p) { f = fopen(fsenc(p).constData(), "rb"); if (f) { struct stat st; if (fstat(fileno(f), &st) == 0) size = st.st_size; } }
    ~RFile() { if (f) fclose(f); }
    void seek(qint64 pos, int whence = SEEK_SET) { fseeko(f, pos, whence); }
    qint64 tell() { return ftello(f); }
    QByteArray read(qint64 n) {
        if (n <= 0) return QByteArray();
        qint64 left = size - tell();
        if (left <= 0) return QByteArray();
        if (n > left) n = left;
        QByteArray b((int)n, '\0');
        size_t got = fread(b.data(), 1, (size_t)n, f);
        b.resize((int)got);
        return b;
    }
};
static QByteArray sl(const QByteArray &b, qint64 i, qint64 j) {   // b[i:j]
    if (i < 0) i = 0;
    if (j > b.size()) j = b.size();
    if (i >= j) return QByteArray();
    return b.mid((int)i, (int)(j - i));
}
static quint64 beInt(const QByteArray &b) { quint64 v = 0; for (unsigned char c : b) v = (v << 8) | c; return v; }
static quint64 leInt(const QByteArray &b) { quint64 v = 0; for (int i = b.size() - 1; i >= 0; i--) v = (v << 8) | (unsigned char)b[i]; return v; }
static quint64 syncsafe(const QByteArray &b) {
    auto at = [&](int i) -> quint64 { return i < b.size() ? (unsigned char)b[i] : 0; };
    return (at(0) << 21) | (at(1) << 14) | (at(2) << 7) | at(3);
}
static unsigned char ub(const QByteArray &b, int i) { return (unsigned char)b[i]; }

static QString id3_text(const QByteArray &data) {
    if (data.isEmpty()) return QString();
    unsigned char enc = ub(data, 0);
    QByteArray body = data.mid(1);
    QString s;
    if (enc == 0) s = guessText(body);
    else if (enc == 1) s = utf16(body, 0, true);
    else if (enc == 2) s = utf16(body, 1, true);
    else s = QString::fromUtf8(body);
    return clean(nullHead(s));
}
static const std::map<QString, QString> ID3_MAP = {{"TPE1", "artist"}, {"TPE2", "albumartist"}, {"TCOM", "composer"}, {"TALB", "album"},
    {"TP1", "artist"}, {"TP2", "albumartist"}, {"TCM", "composer"}, {"TAL", "album"}};

static Tags read_id3v2(RFile &f, qint64 pos, qint64 *endOut) {
    f.seek(pos);
    QByteArray h = f.read(10);
    *endOut = pos;
    if (h.size() < 10 || h.left(3) != "ID3") return Tags();
    int ver = ub(h, 3), flags = ub(h, 5);
    qint64 size = (qint64)syncsafe(h.mid(6, 4));
    qint64 end = pos + 10 + size;
    *endOut = end;
    Tags tags;
    if ((ver != 2 && ver != 3 && ver != 4) || size > 64 * 1024 * 1024) return tags;
    QByteArray data = f.read(size);
    if ((flags & 0x80) && ver < 4) data.replace(QByteArray("\xff\x00", 2), QByteArray("\xff", 1));   // unsynchronisation
    qint64 i = 0;
    if ((flags & 0x40) && ver >= 3 && data.size() >= 4)                                              // 拡張ヘッダ
        i = ver == 4 ? (qint64)syncsafe(data.left(4)) : (qint64)beInt(data.left(4)) + 4;
    int hl = ver == 2 ? 6 : 10;
    while (i + hl <= data.size()) {
        if (ub(data, (int)i) == 0) break;                                                           // パディング
        QString fid; qint64 fsz, body; QByteArray fl;
        if (ver == 2) { fid = latin1(sl(data, i, i + 3)); fsz = (qint64)beInt(sl(data, i + 3, i + 6)); body = i + 6; fl = QByteArray(2, '\0'); }
        else {
            fid = latin1(sl(data, i, i + 4));
            fsz = ver == 4 ? (qint64)syncsafe(sl(data, i + 4, i + 8)) : (qint64)beInt(sl(data, i + 4, i + 8));
            body = i + 10; fl = sl(data, i + 8, i + 10);
        }
        auto km = ID3_MAP.find(fid);
        if (km != ID3_MAP.end() && !tags.count(km->second)) {
            QByteArray chunk = sl(data, body, body + fsz);
            int f1 = (unsigned char)fl[1];
            int comp_enc = ver == 4 ? (f1 & 0x0C) : (ver == 3 ? (f1 & 0xC0) : 0);
            if (ver == 4 && (f1 & 0x01)) chunk = chunk.mid(4);                                       // data length indicator
            if (!comp_enc) { QString v = id3_text(chunk); if (!v.isEmpty()) tags[km->second] = v; }
        }
        i = body + fsz;
    }
    return tags;
}
static Tags read_id3v1(RFile &f, qint64 size) {
    if (size < 128) return Tags();
    f.seek(size - 128);
    QByteArray b = f.read(128);
    if (b.left(3) != "TAG") return Tags();
    auto fld = [](const QByteArray &x) { return clean(guessText(nullHeadB(x))); };
    Tags t;
    QString a = fld(sl(b, 33, 63)), al = fld(sl(b, 63, 93));
    if (!a.isEmpty()) t[S("artist")] = a;
    if (!al.isEmpty()) t[S("album")] = al;
    return t;
}
static Tags vorbis_comment(const QByteArray &buf) {
    static const std::map<QString, QString> VC = {{"ARTIST", "artist"}, {"ALBUMARTIST", "albumartist"}, {"COMPOSER", "composer"}, {"ALBUM", "album"}};
    Tags tags;
    qint64 i = 4 + (qint64)leInt(sl(buf, 0, 4));
    quint64 cnt = leInt(sl(buf, i, i + 4));
    i += 4;
    for (quint64 c = 0; c < cnt; c++) {
        if (i >= buf.size()) break;      // 残りは空の項目なので結果は同じ
        qint64 n = (qint64)leInt(sl(buf, i, i + 4));
        i += 4;
        QString item = QString::fromUtf8(sl(buf, i, i + n));
        i += n;
        int eq = item.indexOf(QLatin1Char('='));
        if (eq < 0) continue;
        QString k = item.left(eq).toUpper().remove(QLatin1Char('_')).remove(QLatin1Char(' '));
        QString v = clean(item.mid(eq + 1));
        auto it = VC.find(k);
        if (it != VC.end() && !tags.count(it->second) && !v.isEmpty()) tags[it->second] = v;
    }
    return tags;
}
static Tags read_flac(RFile &f, qint64 pos) {
    f.seek(pos);
    if (f.read(4) != "fLaC") return Tags();
    for (;;) {
        QByteArray h = f.read(4);
        if (h.size() < 4) break;
        int last = ub(h, 0) & 0x80, typ = ub(h, 0) & 0x7F;
        qint64 ln = (qint64)beInt(h.mid(1, 3));
        if (typ == 4) return ln < 16 * 1024 * 1024 ? vorbis_comment(f.read(ln)) : Tags();
        f.seek(ln, SEEK_CUR);
        if (last) break;
    }
    return Tags();
}
static Tags read_ogg(RFile &f) {
    f.seek(0);
    std::vector<QByteArray> packets; QByteArray cur; qint64 total = 0;
    while (total < 4 * 1024 * 1024 && packets.size() < 3) {
        QByteArray h = f.read(27);
        if (h.size() < 27 || h.left(4) != "OggS") break;
        QByteArray lac = f.read(ub(h, 26));
        for (unsigned char ln : lac) {
            cur += f.read(ln);
            total += ln;
            if (ln < 255) { packets.push_back(cur); cur.clear(); }
        }
    }
    for (auto &p : packets) {
        if (p.left(7) == QByteArray("\x03vorbis", 7)) return vorbis_comment(p.mid(7));
        if (p.left(8) == "OpusTags") return vorbis_comment(p.mid(8));
    }
    return Tags();
}
struct Atom { QByteArray typ; qint64 s, e; };
static std::vector<Atom> mp4_atoms(const QByteArray &buf, qint64 i, qint64 end) {
    std::vector<Atom> out;
    while (i + 8 <= end) {
        qint64 sz = (qint64)beInt(sl(buf, i, i + 4)), hdr = 8;
        QByteArray typ = sl(buf, i + 4, i + 8);
        if (sz == 1) { sz = (qint64)beInt(sl(buf, i + 8, i + 16)); hdr = 16; }
        else if (sz == 0) sz = end - i;
        if (sz < hdr) break;
        out.push_back({typ, i + hdr, std::min(i + sz, end)});
        i += sz;
    }
    return out;
}
static Tags mp4_moov(const QByteArray &b) {
    static const std::map<QByteArray, QString> M = {{QByteArray("\xa9" "ART"), "artist"}, {QByteArray("aART"), "albumartist"},
        {QByteArray("\xa9" "wrt"), "composer"}, {QByteArray("\xa9" "alb"), "album"}};
    Tags tags;
    for (auto &a : mp4_atoms(b, 0, b.size())) {
        if (a.typ != "udta") continue;
        for (auto &a2 : mp4_atoms(b, a.s, a.e)) {
            if (a2.typ != "meta") continue;
            for (auto &a3 : mp4_atoms(b, a2.s + 4, a2.e)) {          // meta は先頭に4バイトのversion/flags
                if (a3.typ != "ilst") continue;
                for (auto &a4 : mp4_atoms(b, a3.s, a3.e)) {
                    auto it = M.find(a4.typ);
                    if (it == M.end() || tags.count(it->second)) continue;
                    for (auto &a5 : mp4_atoms(b, a4.s, a4.e))
                        if (a5.typ == "data") { QString v = clean(QString::fromUtf8(sl(b, a5.s + 8, a5.e))); if (!v.isEmpty()) tags[it->second] = v; }
                }
            }
        }
    }
    return tags;
}
static Tags read_mp4(RFile &f, qint64 size) {
    qint64 pos = 0;
    while (pos + 8 <= size) {                    // mdat は seek で飛ばす(巨大でも速い)
        f.seek(pos);
        QByteArray h = f.read(16);
        if (h.size() < 8) break;
        qint64 sz = (qint64)beInt(h.left(4)), hdr = 8;
        QByteArray typ = h.mid(4, 4);
        if (sz == 1) { sz = (qint64)beInt(sl(h, 8, 16)); hdr = 16; }
        else if (sz == 0) sz = size - pos;
        if (sz < hdr) break;
        if (typ == "moov") {
            if (sz > 64 * 1024 * 1024) return Tags();
            f.seek(pos + hdr);
            return mp4_moov(f.read(sz - hdr));
        }
        pos += sz;
    }
    return Tags();
}
static Tags riff_info(const QByteArray &buf) {
    static const std::map<QByteArray, QString> M = {{"IART", "artist"}, {"IPRD", "album"}, {"IMUS", "composer"}, {"IWRI", "composer"}, {"ICOM", "composer"}};
    Tags tags; qint64 i = 0;
    while (i + 8 <= buf.size()) {
        QByteArray cid = sl(buf, i, i + 4);
        qint64 sz = (qint64)leInt(sl(buf, i + 4, i + 8));
        auto it = M.find(cid);
        if (it != M.end() && !tags.count(it->second)) {
            QString v = clean(guessText(nullHeadB(sl(buf, i + 8, i + 8 + sz))));
            if (!v.isEmpty()) tags[it->second] = v;
        }
        i += 8 + sz + (sz & 1);
    }
    return tags;
}
static Tags read_riff(RFile &f, qint64 size) {
    f.seek(0);
    QByteArray h = f.read(12);
    if (h.size() < 12) return Tags();
    bool little;
    QByteArray a = h.left(4), w = h.mid(8, 4);
    if ((a == "RIFF" || a == "RF64") && w == "WAVE") little = true;
    else if (a == "FORM" && (w == "AIFF" || w == "AIFC")) little = false;
    else return Tags();
    Tags tags; qint64 pos = 12;
    while (pos + 8 <= size) {                    // dataチャンクはseekで飛ばす(WAVの末尾のタグも読める)
        f.seek(pos);
        QByteArray c = f.read(8);
        if (c.size() < 8) break;
        QByteArray cid = c.left(4);
        qint64 sz = (qint64)(little ? leInt(c.mid(4, 4)) : beInt(c.mid(4, 4)));
        qint64 body = pos + 8;
        if (cid == "id3 " || cid == "ID3 ") {
            qint64 e; for (auto &kv : read_id3v2(f, body, &e)) setdef(tags, kv.first, kv.second);
        } else if (cid == "LIST" && little && sz >= 4 && sz < (1 << 20)) {
            f.seek(body);
            if (f.read(4) == "INFO") for (auto &kv : riff_info(f.read(sz - 4))) setdef(tags, kv.first, kv.second);
        } else if (cid == "AUTH" && !little && sz < 4096) {
            f.seek(body);
            QString v = clean(guessText(f.read(sz)));
            if (!v.isEmpty()) setdef(tags, S("artist"), v);
        }
        if (cid == "data" && (sz == 0 || body + sz > size)) break;
        qint64 nxt = body + sz + (sz & 1);
        if (sz == 0xFFFFFFFFLL || nxt <= pos) break;
        pos = nxt;
    }
    return tags;
}
static Tags read_dsf(RFile &f, qint64 size) {
    f.seek(0);
    QByteArray h = f.read(28);
    if (h.left(4) != "DSD " || h.size() < 28) return Tags();
    qint64 ptr = (qint64)leInt(h.mid(20, 8));
    qint64 e;
    return (0 < ptr && ptr < size) ? read_id3v2(f, ptr, &e) : Tags();
}
static Tags read_ape(RFile &f, qint64 size) {
    static const std::map<QString, QString> M = {{"artist", "artist"}, {"album artist", "albumartist"}, {"albumartist", "albumartist"}, {"composer", "composer"}, {"album", "album"}};
    for (qint64 off : {32, 160}) {               // 160 = 後ろに ID3v1 がある場合
        if (size < off + 32) continue;
        f.seek(size - off);
        QByteArray foot = f.read(32);
        if (foot.left(8) != "APETAGEX") continue;
        qint64 tsize = (qint64)leInt(sl(foot, 12, 16));
        quint64 cnt = leInt(sl(foot, 16, 20));
        if (tsize < 32 || tsize > size || tsize > 16 * 1024 * 1024) continue;
        f.seek(size - off + 32 - tsize);
        QByteArray data = f.read(tsize - 32);
        Tags tags; qint64 i = 0;
        for (quint64 c = 0; c < cnt; c++) {
            if (i + 8 > data.size()) break;
            qint64 vl = (qint64)leInt(sl(data, i, i + 4));
            int j = data.indexOf('\0', (int)(i + 8));
            if (j < 0) break;
            auto it = M.find(QString::fromUtf8(sl(data, i + 8, j)).toLower());
            QByteArray val = sl(data, j + 1, j + 1 + vl);
            i = j + 1 + vl;
            if (it != M.end() && !tags.count(it->second)) { QString v = clean(QString::fromUtf8(val)); if (!v.isEmpty()) tags[it->second] = v; }
        }
        return tags;
    }
    return Tags();
}
static Tags read_asf(RFile &f, qint64) {
    static const QByteArray g_hdr("\x30\x26\xB2\x75\x8E\x66\xCF\x11\xA6\xD9\x00\xAA\x00\x62\xCE\x6C", 16);
    static const QByteArray g_cd("\x33\x26\xB2\x75\x8E\x66\xCF\x11\xA6\xD9\x00\xAA\x00\x62\xCE\x6C", 16);
    static const QByteArray g_ecd("\x40\xA4\xD0\xD2\x07\xE3\xD2\x11\x97\xF0\x00\xA0\xC9\x5E\xA8\x50", 16);
    f.seek(0);
    QByteArray h = f.read(30);
    if (h.size() < 30 || h.left(16) != g_hdr) return Tags();
    quint64 nobj = leInt(h.mid(24, 4));
    qint64 hsize = (qint64)leInt(h.mid(16, 8));
    QByteArray data = f.read(std::min(std::max(hsize - 30, (qint64)0), (qint64)16 * 1024 * 1024));
    Tags tags; qint64 i = 0;
    for (quint64 o = 0; o < nobj; o++) {
        if (i + 24 > data.size()) break;
        QByteArray guid = sl(data, i, i + 16);
        qint64 osz = (qint64)leInt(sl(data, i + 16, i + 24));
        QByteArray body = sl(data, i + 24, i + osz);
        if (guid == g_cd && body.size() >= 10) {
            qint64 tl = (qint64)leInt(sl(body, 0, 2)), al = (qint64)leInt(sl(body, 2, 4));
            QString v = clean(utf16(sl(body, 10 + tl, 10 + tl + al), 2, false));
            if (!v.isEmpty()) setdef(tags, S("artist"), v);
        } else if (guid == g_ecd && body.size() >= 2) {
            quint64 cnt = leInt(sl(body, 0, 2)); qint64 j = 2;
            for (quint64 c = 0; c < cnt; c++) {
                if (j + 2 > body.size()) break;
                qint64 nl = (qint64)leInt(sl(body, j, j + 2));
                QString name = utf16(sl(body, j + 2, j + 2 + nl), 2, false);
                while (name.endsWith(QChar(0))) name.chop(1);
                while (name.startsWith(QChar(0))) name.remove(0, 1);
                j += 2 + nl;
                qint64 vt = (qint64)leInt(sl(body, j, j + 2)), vl = (qint64)leInt(sl(body, j + 2, j + 4));
                QByteArray val = sl(body, j + 4, j + 4 + vl);
                j += 4 + vl;
                QString key = name == S("WM/AlbumTitle") ? S("album") : name == S("WM/AlbumArtist") ? S("albumartist") :
                              name == S("WM/Composer") ? S("composer") : name == S("Author") ? S("artist") : QString();
                if (!key.isEmpty() && vt == 0) { QString v = clean(utf16(val, 2, false)); if (!v.isEmpty()) setdef(tags, key, v); }
            }
        }
        i += osz;
        if (osz <= 0) break;
    }
    return tags;
}
static Tags read_tags(const QString &path) {
    // 音声ファイルから artist / albumartist / composer / album を読む(無い項目は含まれない)
    Tags tags;
    RFile f(path);
    if (!f.f) return tags;
    auto merge = [&](const Tags &t) { for (auto &kv : t) if (!kv.second.isEmpty()) setdef(tags, kv.first, kv.second); };
    qint64 size = f.size;
    QByteArray head = f.read(12);
    f.seek(0);
    if (head.left(3) == "ID3") {
        qint64 end; merge(read_id3v2(f, 0, &end));
        f.seek(end);
        if (f.read(4) == "fLaC") merge(read_flac(f, end));            // ID3付きFLAC
    } else if (head.left(4) == "fLaC") merge(read_flac(f, 0));
    else if (head.left(4) == "OggS") merge(read_ogg(f));
    else if (sl(head, 4, 8) == "ftyp") merge(read_mp4(f, size));
    else if (head.left(4) == "RIFF" || head.left(4) == "RF64" || head.left(4) == "FORM") merge(read_riff(f, size));
    else if (head.left(4) == "DSD ") merge(read_dsf(f, size));
    else if (head.left(4) == QByteArray("\x30\x26\xb2\x75", 4)) merge(read_asf(f, size));
    if (!(tags.count(S("artist")) && tags.count(S("album")))) { merge(read_ape(f, size)); merge(read_id3v1(f, size)); }   // 末尾のタグ(APEv2 / ID3v1)で補う
    return tags;
}
static Tags read_lrc_tags(const QString &path) {
    // 歌詞ファイル(.lrc)内の [ar:] [al:] を読む
    Tags t;
    QFile f(path);
    if (!f.open(QIODevice::ReadOnly)) return t;
    QString text = guessText(f.read(8192));
    static const QRegularExpression re(S("^\\s*\\[(ar|al):(.*?)\\]\\s*$"), QRegularExpression::CaseInsensitiveOption);
    QStringList lines = pysplitlines(text);
    for (int i = 0; i < lines.size() && i < 40; i++) {
        auto m = re.match(lines[i]);
        if (m.hasMatch() && !clean(m.captured(2)).isEmpty())
            setdef(t, m.captured(1).toLower() == S("ar") ? S("artist") : S("album"), clean(m.captured(2)));
    }
    return t;
}

// ---------------------------------------------------------------- 転送ロジック
static const QString BAD_CHARS = S("<>:\"|?*\\");
static QString safe_name(const QString &n) {
    QString r;
    for (QChar c : n) r += (BAD_CHARS.contains(c) || c.unicode() < 32) ? QLatin1Char('_') : c;
    r = pystrip(r);
    return r.isEmpty() ? S("_") : r;
}
static QString find_dir_ci(const QString &base, const QString &name) {
    // 大文字小文字を無視して既存フォルダを探す(MUSIC/Music対策)
    int err;
    for (auto &e : readDir(base, &err)) {
        QString p = pjoin(base, e.name);
        if (e.name.toLower() == name.toLower() && isDir(p)) return p;
    }
    return pjoin(base, name);
}
static QString resolve_target(const QString &dest, const QString &kind, const Profile &pr) {
    QString folder = kind == S("video") ? pr.video_dir : kind == S("image") ? pr.image_dir : pr.music_dir;
    if (folder.isEmpty()) folder = pr.music_dir;
    return find_dir_ci(dest, folder);
}
struct Item { QString src, base, kind; };
static void walkSorted(const QString &dir, const QSet<QString> &kinds, const QString &base, std::vector<Item> &items) {
    // os.walk と同じ: dirs と files はそれぞれ名前順、隠しは除く、シンボリックリンクのフォルダには入らない
    int err;
    auto ents = readDir(dir, &err);
    if (err) return;
    QStringList dirs, files;
    for (auto &e : ents) {
        QString p = pjoin(dir, e.name);
        St s = pstat(p);
        if (s.ok && s.dir) dirs << e.name; else files << e.name;
    }
    std::sort(dirs.begin(), dirs.end());
    std::sort(files.begin(), files.end());
    for (const QString &f : files) {
        if (f.startsWith(QLatin1Char('.'))) continue;
        QString p = pjoin(dir, f);
        QString k = kind_of(p);
        if (!k.isEmpty() && kinds.contains(k)) items.push_back({p, base, k});
    }
    for (const QString &d : dirs) {
        if (d.startsWith(QLatin1Char('.'))) continue;
        QString p = pjoin(dir, d);
        if (isLink(p)) continue;
        walkSorted(p, kinds, base, items);
    }
}
static std::vector<Item> collect(const QStringList &sources, const QSet<QString> &kinds) {
    // (元ファイル, 基準フォルダ, 種別) のリストを返す
    std::vector<Item> items;
    for (const QString &s0 : sources) {
        QString s = normPath(s0);
        if (isFile(s)) {
            QString k = kind_of(s);
            if (!k.isEmpty() && kinds.contains(k)) items.push_back({s, pparent(s), k});
        } else if (isDir(s)) walkSorted(s, kinds, pparent(s), items);
    }
    return items;
}
static void mkdirs(const QString &p) {     // mkdir(parents=True, exist_ok=True)
    St s = pstat(p);
    if (s.ok) { if (s.dir) return; throw OSErr{oserr(EEXIST, p), EEXIST}; }
    QString par = pparent(p);
    if (par != p) mkdirs(par);
    if (mkdir(fsenc(p).constData(), 0777) != 0 && errno != EEXIST) { int e = errno; throw OSErr{oserr(e, p), e}; }
}
typedef std::function<void(qint64)> BytesCb;
static void copy_file(const QString &src, const QString &dst, const BytesCb &bytes_cb, const std::atomic<bool> *cancel) {
    // チャンクコピー。gvfs/MTPはrename不可の事が多いので .part は使わず直接書く。中止されたら書きかけのファイルを消す
    mkdirs(pparent(dst));
    int fi = open(fsenc(src).constData(), O_RDONLY | O_CLOEXEC);
    if (fi < 0) { int e = errno; throw OSErr{oserr(e, src), e}; }
    int fo = open(fsenc(dst).constData(), O_WRONLY | O_CREAT | O_TRUNC | O_CLOEXEC, 0666);
    if (fo < 0) { int e = errno; close(fi); throw OSErr{oserr(e, dst), e}; }
    const size_t chunk = 1024 * 1024;
    std::vector<char> buf(chunk);
    try {
        for (;;) {
            if (cancel && cancel->load()) throw Interrupted();
            ssize_t n = read(fi, buf.data(), chunk);
            if (n < 0) { if (errno == EINTR) continue; int e = errno; throw OSErr{QString::asprintf("[Errno %d] ", e) + S(strerror(e)), e}; }
            if (n == 0) break;
            ssize_t off = 0;
            while (off < n) {
                ssize_t w = write(fo, buf.data() + off, (size_t)(n - off));
                if (w < 0) { if (errno == EINTR) continue; int e = errno; throw OSErr{QString::asprintf("[Errno %d] ", e) + S(strerror(e)), e}; }
                off += w;
            }
            if (bytes_cb) bytes_cb(n);
        }
    } catch (Interrupted &) {
        close(fi); close(fo);
        unlink(fsenc(dst).constData());
        throw;
    } catch (...) { close(fi); close(fo); throw; }
    close(fi);
    if (close(fo) != 0) { int e = errno; throw OSErr{QString::asprintf("[Errno %d] ", e) + S(strerror(e)), e}; }
}

// ---------------------------------------------------------------- 保存先の自動整理
// 転送先は MUSIC/<アーティスト>/<アルバム>/<元のファイル名>。タグが無ければ MUSIC/Unknown Artist/Unknown Album/<元のファイル名>
static const char *UNKNOWN_ARTIST = "Unknown Artist";
static const char *UNKNOWN_ALBUM = "Unknown Album";
static const QStringList LAYOUTS = {"tags", "keep", "flat"};
static const QStringList ARTIST_KEYS = {"artist", "albumartist", "composer"};
static QStringList artist_order(const QString &k) {
    if (k == S("albumartist")) return {"albumartist", "artist", "composer"};
    if (k == S("composer")) return {"composer", "artist", "albumartist"};
    return {"artist", "albumartist", "composer"};
}
static QString artist_label(const QString &k) {
    return k == S("albumartist") ? S("アルバムアーティスト") : k == S("composer") ? S("作曲者") : S("アーティスト");
}
static QString layout_label(const QString &k) {
    return k == S("keep") ? S("元のフォルダ構造を保持") : k == S("flat") ? S("MUSIC直下にまとめる(フラット)") : S("アーティスト/アルバムに自動整理(タグから)");
}
static QString folder_name(const QString &s0, const QString &fallback) {
    // タグの値をフォルダ名にする(FAT/exFATで使えない文字や末尾の . 空白を除く)
    QString s = pystrip(s0);
    if (s.isEmpty()) return fallback;
    s = safe_name(s).replace(QLatin1Char('/'), QLatin1Char('_'));
    while (!s.isEmpty() && (s.endsWith(QLatin1Char(' ')) || s.endsWith(QLatin1Char('.')))) s.chop(1);
    s = cpLeft(s, 120);
    return s.isEmpty() ? fallback : s;
}
static QString tag_dir(const Tags &tags, const QStringList &order) {
    QString artist;
    for (const QString &k : order) { auto it = tags.find(k); if (it != tags.end() && !it->second.isEmpty()) { artist = it->second; break; } }
    auto al = tags.find(S("album"));
    return folder_name(artist, S(UNKNOWN_ARTIST)) + S("/") + folder_name(al != tags.end() ? al->second : QString(), S(UNKNOWN_ALBUM));
}
struct PlanStats { QSet<QString> artists, albums; int no_artist = 0, no_album = 0, tagged = 0; };
static std::vector<QString> plan_dest(const std::vector<Item> &items, const QString &layout, const QStringList &order, PlanStats *stats,
                                      const std::atomic<bool> *cancel = nullptr) {
    // 各ファイルの保存先(音楽/動画/画像フォルダからの相対パス)を決める
    std::vector<QString> plan(items.size());
    std::vector<bool> has(items.size(), false);
    PlanStats st;
    if (layout == S("tags")) {
        std::map<std::pair<QString, QString>, QString> audio_dir;
        for (size_t i = 0; i < items.size(); i++) {
            if (cancel && cancel->load()) break;
            const Item &it = items[i];
            if (it.kind != S("audio")) continue;
            Tags t = read_tags(it.src);
            QString d = tag_dir(t, order);
            plan[i] = d + S("/") + pname(it.src); has[i] = true;
            audio_dir[{pparent(it.src), casefold(pstem(pname(it.src)))}] = d;
            bool any = false; for (const QString &k : order) if (t.count(k) && !t[k].isEmpty()) any = true;
            if (any) st.tagged++; else st.no_artist++;
            if (!t.count(S("album")) || t[S("album")].isEmpty()) st.no_album++;
            st.artists.insert(d.section(QLatin1Char('/'), 0, 0));
            st.albums.insert(d);
        }
        for (size_t i = 0; i < items.size(); i++) {         // 歌詞は同名の曲と同じ場所へ
            const Item &it = items[i];
            if (it.kind != S("lyric")) continue;
            auto f = audio_dir.find({pparent(it.src), casefold(pstem(pname(it.src)))});
            QString d = f != audio_dir.end() ? f->second : tag_dir(read_lrc_tags(it.src), order);
            plan[i] = d + S("/") + pname(it.src); has[i] = true;
        }
    }
    for (size_t i = 0; i < items.size(); i++)
        if (!has[i]) plan[i] = layout == S("flat") ? pname(items[i].src) : relTo(items[i].src, items[i].base);
    QSet<QString> seen;   // 同じ保存先になる場合は "名前 (2).拡張子" にする
    for (size_t i = 0; i < items.size(); i++) {
        QString grp = (items[i].kind == S("audio") || items[i].kind == S("lyric")) ? S("music") : items[i].kind;
        QString p = plan[i];
        QString key = grp + QChar(1) + casefold(p);
        int n = 2;
        QString nm = pname(items[i].src);
        while (seen.contains(key)) {
            p = pwithName(p, pstem(nm) + QString::asprintf(" (%d)", n) + psuffix(nm));
            key = grp + QChar(1) + casefold(p); n++;
        }
        seen.insert(key);
        plan[i] = p;
    }
    if (stats) *stats = st;
    return plan;
}
typedef std::function<void(int, int, const QString &, const QString &)> ProgCb;
struct Failure { QString what, err; };
static void transfer(const std::vector<Item> &items, const QString &dest, const Profile &profile, const std::vector<QString> &plan,
                     bool skip_existing, bool dry_run, const ProgCb &progress, const std::atomic<bool> *cancel, const BytesCb &bytes_cb,
                     int *ok, int *skipped, std::vector<Failure> *failed) {
    *ok = *skipped = 0;
    int total = (int)items.size();
    for (int i = 1; i <= total; i++) {
        if (cancel && cancel->load()) break;
        const Item &it = items[i - 1];
        QString tdir = resolve_target(dest, it.kind, profile);
        const QString &rel = plan[i - 1];
        QStringList ps; for (const QString &x : pparts(rel)) ps << safe_name(x);
        QString out = pjoinParts(tdir, ps);
        QString status;
        try {
            St ss = pstat(it.src);
            if (!ss.ok) throw OSErr{oserr(ss.err, it.src), ss.err};
            qint64 size = ss.size;
            St os = pstat(out);
            if (skip_existing && os.ok && os.size == size) { (*skipped)++; status = S("skip"); if (bytes_cb) bytes_cb(size); }
            else if (dry_run) { (*ok)++; status = S("dry"); if (bytes_cb) bytes_cb(size); }
            else { copy_file(it.src, out, bytes_cb, cancel); (*ok)++; status = S("ok"); }
        } catch (Interrupted &) { break; }
        catch (OSErr &e) { failed->push_back({it.src, e.msg}); status = S("ERR ") + e.msg; }
        if (progress) progress(i, total, rel, status);
    }
}

// ---------------------------------------------------------------- ライブラリ(Walkman内の一覧/削除/取得)
struct Track { QString path, root, rel; qint64 size; QString kind; QString full() const { return pname(root) + S("/") + rel; } };
static QStringList library_roots(const QString &dest, const Profile &pr) {
    // デバイス内で実在する音楽/動画/画像フォルダ。システム領域(System Volume Information等)は含めない
    QStringList roots;
    for (const QString &name : {pr.music_dir, pr.video_dir, pr.image_dir}) {
        if (name.isEmpty()) continue;
        QString d = find_dir_ci(dest, name);
        if (isDir(d) && !roots.contains(d)) roots << d;
    }
    return roots;
}
static std::vector<Track> scan_library(const QString &dest, const Profile &pr) {
    std::vector<Track> items;
    for (const QString &root : library_roots(dest, pr)) {
        std::vector<QString> stack{root};
        while (!stack.empty()) {
            QString d = stack.back(); stack.pop_back();
            int err;
            auto entries = readDir(d, &err);
            if (err) continue;
            for (auto &e : entries) {
                if (e.name.startsWith(QLatin1Char('.'))) continue;
                QString p = pjoin(d, e.name);
                St l = pstat(p, false);
                if (!l.ok) continue;
                if (l.dir) { stack.push_back(p); continue; }
                St s = l.lnk ? pstat(p) : l;
                if (s.ok && s.reg) { QString k = kind_of(p); items.push_back({p, root, relTo(p, root), s.size, k.isEmpty() ? S("other") : k}); }
            }
        }
    }
    std::stable_sort(items.begin(), items.end(), [](const Track &a, const Track &b) {
        int c = casefold(pname(a.root)).compare(casefold(pname(b.root)));
        if (c) return c < 0;
        QStringList pa = pparts(a.rel), pb = pparts(b.rel);
        for (int i = 0; i < std::min(pa.size(), pb.size()); i++) { int k = casefold(pa[i]).compare(casefold(pb[i])); if (k) return k < 0; }
        return pa.size() < pb.size();
    });
    return items;
}
static std::vector<Track> filter_tracks(const std::vector<Track> &tracks, const QString &text) {
    QString q = casefold(pystrip(text));
    if (q.isEmpty()) return tracks;
    std::vector<Track> out;
    for (auto &t : tracks) if (casefold(t.full()).contains(q)) out.push_back(t);
    return out;
}

// ---------------------------------------------------------------- ファイル操作(ファイルマネージャ用)
struct Entry {
    QString path, name; bool is_dir = false; qint64 size = 0; double mtime = 0; QString disp;
    Entry() {}
    Entry(const QString &p, bool d, qint64 sz = 0, double mt = 0, const QString &ds = QString())
        : path(normPath(p)), name(pname(normPath(p))), is_dir(d), size(sz), mtime(mt), disp(ds.isEmpty() ? pname(normPath(p)) : ds) {}
    static bool of(const QString &p, Entry *out) {
        St s = pstat(p);
        if (!s.ok) return false;
        *out = Entry(p, s.dir, s.dir ? 0 : s.size, s.mtime);
        return true;
    }
    QString kind() const { if (is_dir) return S("dir"); QString k = kind_of(path); return k.isEmpty() ? S("file") : k; }
    QString ext() const { return is_dir ? QString() : psuffix(name).mid(1).toUpper(); }
};
static std::vector<Entry> list_dir(const QString &path, QString *err) {
    std::vector<Entry> out;
    int e;
    auto ents = readDir(path, &e);
    if (e) { *err = oserr(e, path); return out; }
    for (auto &d : ents) {
        if (d.name.startsWith(QLatin1Char('.'))) continue;
        QString p = pjoin(path, d.name);
        St l = pstat(p, false);
        if (!l.ok) continue;
        St s = l.lnk ? pstat(p) : l;
        if (!s.ok) continue;
        bool isd = l.dir;
        out.emplace_back(p, isd, isd ? 0 : s.size, s.mtime);
    }
    return out;
}
struct FileSz { QString path; qint64 size; };
static void walk_tree(const QStringList &paths, std::vector<FileSz> &files, std::vector<QString> &dirs) {
    // 配下を再帰的に調べる。dirs は親→子の順
    std::function<void(const QString &)> rec = [&](const QString &p) {
        St l = pstat(p, false);
        St s = pstat(p);
        if (s.ok && s.dir && !(l.ok && l.lnk)) {
            dirs.push_back(p);
            int err;
            auto ents = readDir(p, &err);
            if (err) return;
            QStringList names; for (auto &e : ents) names << e.name;
            std::sort(names.begin(), names.end());
            for (const QString &n : names) rec(pjoin(p, n));
        } else if (s.ok) files.push_back({p, s.size});
    };
    for (const QString &p : paths) rec(normPath(p));
}
static QString unique_path(const QString &p, bool is_dir = false) {
    // 既に存在する場合は 'name (2).ext' のように重複しない名前にする
    if (!exists(p)) return p;
    QString nm = pname(p);
    QString stem = is_dir ? nm : pstem(nm), suf = is_dir ? QString() : psuffix(nm);
    for (int i = 2; i < 10000; i++) {
        QString q = pwithName(p, stem + QString::asprintf(" (%d)", i) + suf);
        if (!exists(q)) return q;
    }
    return p;
}
static void copy_tree(const QString &src, const QString &dst, const BytesCb &cb, const std::atomic<bool> *cancel) {
    if (isDir(src)) {
        mkdirs(dst);
        int err;
        auto ents = readDir(src, &err);
        if (err) throw OSErr{oserr(err, src), err};
        QStringList names; for (auto &e : ents) names << e.name;
        std::sort(names.begin(), names.end());
        for (const QString &n : names) {
            if (cancel && cancel->load()) throw Interrupted();
            copy_tree(pjoin(src, n), pjoin(dst, n), cb, cancel);
        }
    } else copy_file(src, dst, cb, cancel);
}
static void remove_tree(const QString &p) {
    std::vector<FileSz> files; std::vector<QString> dirs;
    walk_tree({p}, files, dirs);
    for (auto &f : files) if (unlink(fsenc(f.path).constData()) != 0) { int e = errno; throw OSErr{oserr(e, f.path), e}; }
    for (auto it = dirs.rbegin(); it != dirs.rend(); ++it) if (rmdir(fsenc(*it).constData()) != 0) { int e = errno; throw OSErr{oserr(e, *it), e}; }
}
static void move_path(const QString &src, const QString &dst, const BytesCb &cb, const std::atomic<bool> *cancel) {
    // 同一ストレージ内ならrename、できなければコピー+削除
    if (rename(fsenc(src).constData(), fsenc(dst).constData()) == 0) return;
    copy_tree(src, dst, cb, cancel);
    remove_tree(src);
}

static void delete_tracks(const std::vector<Track> &tracks, const ProgCb &progress, std::vector<Track> *done, std::vector<Failure> *failed) {
    // ファイルを削除し、空になったフォルダを(ルート直下まで)掃除する
    int n = (int)tracks.size();
    for (int i = 1; i <= n; i++) {
        const Track &t = tracks[i - 1];
        QString status;
        if (unlink(fsenc(t.path).constData()) == 0) {
            done->push_back(t);
            QString parent = pparent(t.path);
            while (parent != t.root && isInside(parent, t.root) && parent != t.root) {
                if (rmdir(fsenc(parent).constData()) != 0) break;   // 空でなければ失敗
                parent = pparent(parent);
            }
            status = S("ok");
        } else {
            int e = errno;
            QString m = oserr(e, t.path);
            failed->push_back({t.full(), m});
            status = S("ERR ") + m;
        }
        if (progress) progress(i, n, t.full(), status);
    }
}
static void pull_tracks(const std::vector<Track> &tracks, const QString &dest_dir, const ProgCb &progress, int *ok, int *skipped, std::vector<Failure> *failed) {
    // WalkmanからPCへコピー。複数のルート(MUSIC+VIDEO等)にまたがる場合のみルート名のフォルダを付ける
    QSet<QString> rs; for (auto &t : tracks) rs.insert(t.root);
    bool multi = rs.size() > 1;
    *ok = *skipped = 0;
    int n = (int)tracks.size();
    for (int i = 1; i <= n; i++) {
        const Track &t = tracks[i - 1];
        QString rel = multi ? t.full() : t.rel;
        QStringList ps; for (const QString &x : pparts(rel)) ps << safe_name(x);
        QString out = pjoinParts(normPath(dest_dir), ps);
        QString status;
        try {
            St os = pstat(out);
            if (os.ok && os.size == t.size) { (*skipped)++; status = S("skip"); }
            else { copy_file(t.path, out, nullptr, nullptr); (*ok)++; status = S("ok"); }
        } catch (Interrupted &) { break; }
        catch (OSErr &e) { failed->push_back({t.full(), e.msg}); status = S("ERR ") + e.msg; }
        if (progress) progress(i, n, rel, status);
    }
}

// ---------------------------------------------------------------- 音声の取り出し (動画 → 音声。システムの ffmpeg / ffprobe を QProcess で使う)
static const QStringList CONVERT_IN_EXT = {".mp4", ".mkv", ".webm", ".mov", ".avi", ".m4v", ".ts", ".flv", ".wmv"};
static const QStringList CONVERT_FORMATS = {"mp3", "aac", "wav", "copy"};
static const std::vector<int> CONVERT_BITRATES = {128, 192, 256, 320};
static const int CONVERT_DEFAULT_BITRATE = 256;
static QString convert_label(const QString &f) {
    return f == S("mp3") ? S("MP3") : f == S("aac") ? S("AAC (.m4a)") : f == S("wav") ? S("WAV (無圧縮)") : S("元の音声をそのままコピー");
}
static const char *FFMPEG_INSTALL =
    "Fedora:           sudo dnf install ffmpeg-free   (または RPM Fusion の ffmpeg)\n"
    "Debian / Ubuntu:  sudo apt install ffmpeg\n"
    "Arch:             sudo pacman -S ffmpeg";

struct Tools { QString ffmpeg, ffprobe; bool ok() const { return !ffmpeg.isEmpty() && !ffprobe.isEmpty(); } };
static Tools ffmpeg_tools() {
    // (ffmpeg, ffprobe) のパス。PATH から探す(同梱はしない)
    Tools t;
    QString ff = QStandardPaths::findExecutable(S("ffmpeg")), fp = QStandardPaths::findExecutable(S("ffprobe"));
    if (!ff.isEmpty() && !fp.isEmpty()) { t.ffmpeg = ff; t.ffprobe = fp; }
    return t;
}
struct MediaInfo { bool has_dur = false; double duration = 0; QString codec; int audio_tracks = 0; QString error; bool has_error = false; };

static QString pylist(const QStringList &a) {   // str(list)
    QStringList r; for (const QString &x : a) r << pyrepr(x);
    return S("[") + r.join(S(", ")) + S("]");
}
static QString lastLine(const QByteArray &err) {
    QStringList lines = pysplitlines(pystrip(QString::fromUtf8(err)));
    return lines.isEmpty() ? QString() : lines.last();
}
static MediaInfo parse_probe(int code, const QByteArray &out, const QByteArray &err) {
    MediaInfo info;
    QString txt = QString::fromUtf8(out);
    if (txt.isEmpty()) txt = S("{}");
    QJsonParseError pe;
    QJsonDocument d = QJsonDocument::fromJson(txt.toUtf8(), &pe);
    if (pe.error != QJsonParseError::NoError) { info.has_error = true; info.error = pe.errorString(); return info; }
    QJsonObject data = d.object();
    if (code != 0 && data.isEmpty()) {
        info.has_error = true;
        info.error = lastLine(err);
        if (info.error.isEmpty()) info.error = S("ffprobe エラー");
        return info;
    }
    std::vector<QJsonObject> streams;
    for (const QJsonValue &s : data.value(S("streams")).toArray()) if (s.toObject().value(S("codec_type")).toString() == S("audio")) streams.push_back(s.toObject());
    info.audio_tracks = (int)streams.size();
    if (!streams.empty()) info.codec = streams[0].value(S("codec_name")).toString();
    QList<QJsonValue> cands = {data.value(S("format")).toObject().value(S("duration"))};
    if (!streams.empty()) cands << streams[0].value(S("duration"));
    for (const QJsonValue &v : cands) {
        bool ok = false; double dd = 0;
        if (v.isString()) dd = pystrip(v.toString()).toDouble(&ok);
        else if (v.isDouble()) { dd = v.toDouble(); ok = true; }
        if (ok && dd > 0) { info.has_dur = true; info.duration = dd; break; }
    }
    return info;
}
// ffprobe で長さ(秒)と最初の音声トラックのコーデックを調べる (非同期。done はメインスレッドで呼ばれる)
static void probe_media_async(const QString &path, const Tools &tools, QObject *ctx, std::function<void(MediaInfo)> done) {
    if (!tools.ok()) { MediaInfo i; i.has_error = true; i.error = S("ffprobe が見つかりません"); done(i); return; }
    QStringList args = {"-v", "error", "-print_format", "json", "-show_entries", "format=duration:stream=index,codec_type,codec_name,duration", normPath(path)};
    auto *p = new QProcess(ctx);
    auto *timer = new QTimer(p);
    auto fired = std::make_shared<bool>(false);
    auto finish = [p, done, fired](MediaInfo i) { if (*fired) return; *fired = true; p->deleteLater(); done(i); };
    p->setStandardInputFile(QProcess::nullDevice());
    timer->setSingleShot(true);
    QObject::connect(timer, &QTimer::timeout, p, [p, tools, args, finish] {
        p->kill(); p->waitForFinished(1000);
        MediaInfo i; i.has_error = true; i.error = S("Command '") + pylist(QStringList{tools.ffprobe} + args) + S("' timed out after 30 seconds");
        finish(i);
    });
    QObject::connect(p, &QProcess::errorOccurred, p, [p, tools, finish](QProcess::ProcessError e) {
        if (e != QProcess::FailedToStart) return;
        MediaInfo i; i.has_error = true; i.error = oserr(ENOENT, tools.ffprobe); finish(i); (void)p;
    });
    QObject::connect(p, QOverload<int, QProcess::ExitStatus>::of(&QProcess::finished), p, [p, finish](int code, QProcess::ExitStatus st) {
        finish(parse_probe(st == QProcess::NormalExit ? code : -9, p->readAllStandardOutput(), p->readAllStandardError()));
    });
    p->start(tools.ffprobe, args);
    timer->start(30000);
}
static QString convert_ext(const QString &fmt, const QString &codec) {
    if (fmt == S("mp3")) return S(".mp3");
    if (fmt == S("aac")) return S(".m4a");
    if (fmt == S("wav")) return S(".wav");
    QString c = codec.toLower();
    if (c == S("aac")) return S(".m4a");
    if (c == S("mp3")) return S(".mp3");
    if (c == S("opus")) return S(".opus");
    if (c == S("vorbis")) return S(".ogg");
    if (c == S("flac")) return S(".flac");
    return S(".mka");
}
static QString unique_out(const QString &p) {
    // 既にあれば 'name (1).ext', 'name (2).ext' … にする(上書きしない)
    if (!exists(p)) return p;
    QString nm = pname(p);
    for (int i = 1; i < 10000; i++) {
        QString q = pwithName(p, pstem(nm) + QString::asprintf(" (%d)", i) + psuffix(nm));
        if (!exists(q)) return q;
    }
    throw OSErr{S("保存先の名前を決められません: ") + p, 0};
}
static QString convert_dest(const QString &src0, const QString &fmt, const QString &codec, const QString &out_dir) {
    QString src = normPath(src0);
    QString d = out_dir.isEmpty() ? pparent(src) : normPath(out_dir);
    return unique_out(pjoin(d, pstem(pname(src)) + convert_ext(fmt, codec)));
}
static QStringList extract_args(const QString &src, const QString &dst, const QString &fmt, int bitrate) {
    QStringList cmd = {"-hide_banner", "-nostdin", "-loglevel", "error", "-n", "-i", src, "-map", "0:a:0", "-vn", "-sn", "-dn", "-map_metadata", "0"};
    QString br = QString::number(bitrate ? bitrate : CONVERT_DEFAULT_BITRATE) + S("k");
    if (fmt == S("mp3")) cmd << "-c:a" << "libmp3lame" << "-b:a" << br << "-id3v2_version" << "3";
    else if (fmt == S("aac")) cmd << "-c:a" << "aac" << "-b:a" << br;
    else if (fmt == S("wav")) cmd << "-c:a" << "pcm_s16le" << "-ar" << "44100";
    else cmd << "-c:a" << "copy";
    cmd << "-progress" << "pipe:1" << "-nostats" << dst;
    return cmd;
}
// 結果: 状態 = "ok" / "skip" / "fail" / "cancel"
struct ExtractResult { QString state, out, msg; };
typedef std::function<void(bool hasFrac, double frac, double sec)> ConvProg;

// 動画から最初の音声トラックを取り出す。1件ずつ。cancel を立てると ffmpeg を止めて途中のファイルを消す
static void extract_audio_async(const QString &src0, const QString &fmt, int bitrate, const QString &out_dir, const Tools &tools,
                                std::shared_ptr<MediaInfo> info, std::shared_ptr<std::atomic<bool>> cancel, QObject *ctx,
                                ConvProg progress, std::function<void(ExtractResult)> done) {
    if (!tools.ok()) { done({S("fail"), QString(), S("ffmpeg / ffprobe が見つかりません")}); return; }
    QString src = normPath(src0);
    if (!isFile(src)) { done({S("fail"), QString(), S("ファイルがありません")}); return; }
    if (!info) {
        probe_media_async(src, tools, ctx, [=](MediaInfo i) {
            extract_audio_async(src, fmt, bitrate, out_dir, tools, std::make_shared<MediaInfo>(i), cancel, ctx, progress, done);
        });
        return;
    }
    if (info->has_error && !info->audio_tracks) { done({S("fail"), QString(), info->error}); return; }
    if (!info->audio_tracks) { done({S("skip"), QString(), S("音声トラックがありません")}); return; }
    QString dst;
    try { dst = convert_dest(src, fmt, info->codec, out_dir); mkdirs(pparent(dst)); }
    catch (OSErr &e) { done({S("fail"), QString(), e.msg}); return; }
    bool hasDur = info->has_dur; double dur = info->duration;
    auto *p = new QProcess(ctx);
    p->setStandardInputFile(QProcess::nullDevice());
    auto tail = std::make_shared<std::deque<QString>>();
    auto obuf = std::make_shared<QByteArray>(), ebuf = std::make_shared<QByteArray>();
    auto killed = std::make_shared<bool>(false), fired = std::make_shared<bool>(false);
    auto *watch = new QTimer(p);
    auto onOut = [=] {
        *obuf += p->readAllStandardOutput();
        int nl;
        while ((nl = obuf->indexOf('\n')) >= 0) {
            QString line = pystrip(QString::fromUtf8(obuf->left(nl)));
            obuf->remove(0, nl + 1);
            int eq = line.indexOf(QLatin1Char('='));
            QString k = eq < 0 ? line : line.left(eq), v = eq < 0 ? QString() : line.mid(eq + 1);
            if ((k == S("out_time_us") || k == S("out_time_ms")) && progress) {
                bool ok; qlonglong us = v.toLongLong(&ok);   // out_time_ms も実際はマイクロ秒
                if (!ok) continue;
                double sec = us / 1000000.0;
                if (hasDur && dur) progress(true, std::min(sec / dur, 1.0), sec); else progress(false, 0, sec);
            }
        }
    };
    auto onErr = [=] {
        *ebuf += p->readAllStandardError();
        int nl;
        while ((nl = ebuf->indexOf('\n')) >= 0) {
            QString t = QString::fromUtf8(ebuf->left(nl));
            while (!t.isEmpty() && pyIsSpace(t.back().unicode())) t.chop(1);
            ebuf->remove(0, nl + 1);
            if (!t.isEmpty()) { tail->push_back(t); if (tail->size() > 15) tail->pop_front(); }
        }
    };
    auto finish = [=](int code) {
        if (*fired) return;
        *fired = true;
        watch->stop();
        onOut();
        if (!ebuf->isEmpty()) { *ebuf += '\n'; onErr(); }
        bool cancelled = cancel && cancel->load();
        p->deleteLater();
        if (cancelled || code != 0) {
            if (exists(dst)) unlink(fsenc(dst).constData());        // 途中のファイルは残さない
            if (cancelled) { done({S("cancel"), QString(), S("中止しました")}); return; }
            QStringList t(tail->begin(), tail->end());
            QString m = t.join(S("\n"));
            done({S("fail"), QString(), m.isEmpty() ? S("ffmpeg の終了コード ") + QString::number(code) : m});
            return;
        }
        if (progress) progress(true, 1.0, hasDur ? dur : 0);
        done({S("ok"), dst, QString()});
    };
    QObject::connect(p, &QProcess::readyReadStandardOutput, p, onOut);
    QObject::connect(p, &QProcess::readyReadStandardError, p, onErr);
    QObject::connect(p, QOverload<int, QProcess::ExitStatus>::of(&QProcess::finished), p, [=](int code, QProcess::ExitStatus st) {
        finish(st == QProcess::NormalExit ? code : -9);
    });
    QObject::connect(p, &QProcess::errorOccurred, p, [=](QProcess::ProcessError e) {
        if (e == QProcess::FailedToStart) { tail->push_back(oserr(ENOENT, tools.ffmpeg)); finish(-1); }
    });
    QObject::connect(watch, &QTimer::timeout, p, [=] {     // 中止ボタン → ffmpeg を止める
        if (cancel && cancel->load() && !*killed && p->state() != QProcess::NotRunning) { *killed = true; p->kill(); }
    });
    watch->start(100);
    p->start(tools.ffmpeg, extract_args(src, dst, fmt, bitrate));
}

// ---------------------------------------------------------------- CLI の引数 (Python 3.13 の argparse と同じ解釈・表示)
struct ArgOpt {
    QStringList strs; QString dest; int kind;   // 0 フラグ / 1 値1つ / 2 値1つ以上 / 3 help / 4 version
    QString metavar; QStringList choices; bool isInt; QString help;
};
static std::vector<ArgOpt> g_opts;
struct Args {
    bool cli = false, list_devices = false, flat = false, dry_run = false, ls = false, rm = false, yes = false, force = false;
    bool has_dest = false, has_source = false, has_kinds = false, has_pull = false, has_match = false, has_out = false, has_extract = false, has_bitrate = false;
    QString dest, profile, kinds, layout = S("tags"), artist_tag = S("artist"), pull, match, format = S("mp3"), out;
    QStringList source, extract_audio; int bitrate = 0;
};
static void init_opts() {
    if (!g_opts.empty()) return;
    auto O = [](QStringList s, QString d, int k, QString mv, QStringList ch, bool isInt, const char *h) { g_opts.push_back({s, d, k, mv, ch, isInt, S(h)}); };
    O({"-h", "--help"}, "help", 3, "", {}, false, "show this help message and exit");
    O({"--cli"}, "cli", 0, "", {}, false, "CLIモード");
    O({"--list-devices"}, "list_devices", 0, "", {}, false, "接続中のデバイスを列挙");
    O({"-d", "--dest"}, "dest", 1, "DEST", {}, false, "デバイス(ストレージのルート)");
    O({"-s", "--source"}, "source", 2, "SOURCE", {}, false, "転送元のファイル/フォルダ");
    O({"--profile"}, "profile", 1, "PROFILE", {}, false, "機種名 (例: NW-S766)");
    O({"--kinds"}, "kinds", 1, "KINDS", {}, false, "audio,lyric,video,image のカンマ区切り");
    O({"--flat"}, "flat", 0, "", {}, false, "--layout flat と同じ");
    O({"--layout"}, "layout", 1, "", LAYOUTS, false, "tags=MUSIC/作曲者/アルバム/ファイル名(既定) keep=元の構造 flat=直下");
    O({"--artist-tag"}, "artist_tag", 1, "", ARTIST_KEYS, false, "フォルダ名に使うタグ: artist(既定) / albumartist / composer(作曲者)");
    O({"--dry-run"}, "dry_run", 0, "", {}, false, "");
    O({"--ls"}, "ls", 0, "", {}, false, "Walkman内のファイル一覧");
    O({"--pull"}, "pull", 1, "DIR", {}, false, "Walkman内のファイルをPCの DIR へ保存");
    O({"--rm"}, "rm", 0, "", {}, false, "Walkman内のファイルを削除 (--match 必須, --yes で実行)");
    O({"--match"}, "match", 1, "MATCH", {}, false, "--ls/--pull/--rm の絞り込み(パスの部分一致、大文字小文字無視)");
    O({"--yes"}, "yes", 0, "", {}, false, "確認なしで実行");
    O({"--force"}, "force", 0, "", {}, false, "Walkman と確認できないデバイスにも書き込み/削除する");
    O({"--extract-audio"}, "extract_audio", 2, "FILE", {}, false, "動画ファイルから音声を取り出す (システムの ffmpeg を使用。GUI の「変換」ページと同じ処理)");
    O({"--format"}, "format", 1, "", CONVERT_FORMATS, false, "--extract-audio の出力形式: mp3(既定) / aac(.m4a) / wav / copy(元の音声をそのままコピー)");
    O({"--bitrate"}, "bitrate", 1, "N", {"128", "192", "256", "320"}, true, "mp3/aac のビットレート kbps: 128 / 192 / 256(既定) / 320");
    O({"--out"}, "out", 1, "DIR", {}, false, "--extract-audio の保存先フォルダ (既定: 動画と同じフォルダ)");
    O({"--version"}, "version", 4, "", {}, false, "show program's version number and exit");
}
static QString g_prog = S("walkman-transfer");
static int term_width() {
    QByteArray c = qgetenv("COLUMNS");
    bool ok; int n = c.toInt(&ok);
    if (!ok || n <= 0) {
        struct winsize ws;
        if (ioctl(1, TIOCGWINSZ, &ws) == 0 && ws.ws_col > 0) n = ws.ws_col; else n = 80;
    }
    return n - 2;
}
static QString opt_metavar(const ArgOpt &o) { return (o.choices.isEmpty() || !o.metavar.isEmpty()) ? o.metavar : S("{") + o.choices.join(S(",")) + S("}"); }
static QString opt_args(const ArgOpt &o) {
    QString mv = opt_metavar(o);
    if (o.kind == 1) return mv;
    if (o.kind == 2) return mv + S(" [") + mv + S(" ...]");
    return QString();
}
static QString format_usage() {
    int text_width = term_width();
    QStringList parts;
    for (auto &o : g_opts) { QString a = opt_args(o); parts << S("[") + o.strs[0] + (a.isEmpty() ? QString() : S(" ") + a) + S("]"); }
    QString prefix = S("usage: ");
    QString usage = g_prog + S(" ") + parts.join(S(" "));
    if (prefix.size() + usage.size() > text_width) {
        auto get_lines = [&](QStringList ps, QString indent, bool withPrefix) {
            QStringList lines, line;
            int line_len = withPrefix ? prefix.size() - 1 : indent.size() - 1;
            for (const QString &part : ps) {
                if (line_len + 1 + part.size() > text_width && !line.isEmpty()) { lines << indent + line.join(S(" ")); line.clear(); line_len = indent.size() - 1; }
                line << part; line_len += part.size() + 1;
            }
            if (!line.isEmpty()) lines << indent + line.join(S(" "));
            if (withPrefix && !lines.isEmpty()) lines[0] = lines[0].mid(indent.size());
            return lines;
        };
        QStringList lines;
        if (prefix.size() + g_prog.size() <= 0.75 * text_width) {
            QString indent(prefix.size() + g_prog.size() + 1, QLatin1Char(' '));
            lines = get_lines(QStringList{g_prog} + parts, indent, true);
        } else {
            QString indent(prefix.size(), QLatin1Char(' '));
            lines = get_lines(parts, indent, false);
            lines.prepend(g_prog);
        }
        usage = lines.join(S("\n"));
    }
    return prefix + usage + S("\n");
}
static QStringList wrap(const QString &text, int width) {     // textwrap.wrap (空白で折り返し、長すぎる語は切る)
    QStringList words = pysplit(text), lines;
    QString cur;
    for (QString w : words) {
        while (cpLen(w) > width) {
            if (!cur.isEmpty()) { lines << cur; cur.clear(); }
            lines << cpLeft(w, width); w = w.mid(cpLeft(w, width).size());
        }
        if (cur.isEmpty()) cur = w;
        else if (cpLen(cur) + 1 + cpLen(w) <= width) cur += S(" ") + w;
        else { lines << cur; cur = w; }
    }
    if (!cur.isEmpty()) lines << cur;
    return lines;
}
static QString format_help() {
    int width = term_width();
    int max_help_position = std::min(24, std::max(width - 20, 4));
    int maxlen = 0;
    auto invocation = [](const ArgOpt &o) { QString a = opt_args(o); return o.strs.join(S(", ")) + (a.isEmpty() ? QString() : S(" ") + a); };
    for (auto &o : g_opts) maxlen = std::max(maxlen, cpLen(invocation(o)) + 2);
    int help_position = std::min(maxlen + 2, max_help_position);
    int help_width = std::max(width - help_position, 11);
    int action_width = help_position - 2 - 2;
    QString out = format_usage() + S("\n") + S(APP_NAME) + S("\n\noptions:\n");
    for (auto &o : g_opts) {
        QString h = invocation(o);
        if (o.help.isEmpty()) { out += S("  ") + h + S("\n"); continue; }
        int indent_first;
        if (cpLen(h) <= action_width) { out += S("  ") + h + QString(action_width - cpLen(h), QLatin1Char(' ')) + S("  "); indent_first = 0; }
        else { out += S("  ") + h + S("\n"); indent_first = help_position; }
        QStringList lines = wrap(o.help, help_width);
        out += QString(indent_first, QLatin1Char(' ')) + lines.value(0) + S("\n");
        for (int i = 1; i < lines.size(); i++) out += QString(help_position, QLatin1Char(' ')) + lines[i] + S("\n");
    }
    return out;
}
static void outw(FILE *f, const QString &s) { QByteArray b = s.toUtf8(); fwrite(b.constData(), 1, b.size(), f); }
static void outln(const QString &s) { outw(stdout, s + S("\n")); }
static void errln(const QString &s) { outw(stderr, s + S("\n")); }
[[noreturn]] static void arg_error(const QString &msg) {
    fflush(stdout);
    outw(stderr, format_usage());
    outw(stderr, g_prog + S(": error: ") + msg + S("\n"));
    fflush(stderr);
    exit(2);
}
static Args parse_args(const QStringList &argv) {
    init_opts();
    Args a;
    // 文字列の分類 ('O' = オプション, 'A' = 値)。"--" 以降はすべて値
    struct Tok { QString s; bool opt; const ArgOpt *o; QString explicitArg; bool hasExplicit; };
    std::vector<Tok> toks;
    auto find = [](const QString &s) -> const ArgOpt * { for (auto &o : g_opts) for (auto &x : o.strs) if (x == s) return &o; return nullptr; };
    static const QRegularExpression neg(S("^-\\d+$|^-\\d*\\.\\d+$"));
    bool dd = false;
    for (const QString &s : argv) {
        if (dd) { toks.push_back({s, false, nullptr, QString(), false}); continue; }
        if (s == S("--")) { dd = true; continue; }
        if (s.isEmpty() || s[0] != QLatin1Char('-')) { toks.push_back({s, false, nullptr, QString(), false}); continue; }
        if (const ArgOpt *o = find(s)) { toks.push_back({s, true, o, QString(), false}); continue; }
        if (s.size() == 1) { toks.push_back({s, false, nullptr, QString(), false}); continue; }
        if (s.contains(QLatin1Char('='))) {
            QString os = s.section(QLatin1Char('='), 0, 0), ex = s.mid(os.size() + 1);
            if (const ArgOpt *o = find(os)) { toks.push_back({os, true, o, ex, true}); continue; }
        }
        // 省略形
        struct M { const ArgOpt *o; QString os; QString ex; bool hasEx; };
        std::vector<M> ms;
        if (s.startsWith(S("--"))) {
            QString pre = s, ex; bool hasEx = false;
            if (s.contains(QLatin1Char('='))) { pre = s.section(QLatin1Char('='), 0, 0); ex = s.mid(pre.size() + 1); hasEx = true; }
            for (auto &o : g_opts) for (auto &x : o.strs) if (x.startsWith(pre)) ms.push_back({&o, x, ex, hasEx});
        } else {
            QString shortp = s.left(2), shortex = s.mid(2);
            for (auto &o : g_opts) for (auto &x : o.strs) {
                if (x == shortp) ms.push_back({&o, x, shortex, true});
                else if (x.startsWith(s)) ms.push_back({&o, x, QString(), false});
            }
        }
        if (ms.size() > 1) {
            QStringList names; for (auto &m : ms) names << m.os;
            arg_error(S("ambiguous option: ") + (s.contains(QLatin1Char('=')) && s.startsWith(S("--")) ? s.section(QLatin1Char('='), 0, 0) : s) + S(" could match ") + names.join(S(", ")));
        }
        if (ms.size() == 1) { toks.push_back({ms[0].os, true, ms[0].o, ms[0].ex, ms[0].hasEx}); continue; }
        if (neg.match(s).hasMatch() || s.contains(QLatin1Char(' '))) { toks.push_back({s, false, nullptr, QString(), false}); continue; }
        toks.push_back({s, true, nullptr, QString(), false});
    }
    QStringList extras;
    auto name = [](const ArgOpt *o) { return o->strs.join(S("/")); };
    auto store = [&](const ArgOpt *o, const QStringList &vals) {
        for (const QString &v : vals) if (!o->choices.isEmpty()) {
            if (o->isInt) {
                bool ok; v.toInt(&ok);
                QString t = pystrip(v); bool ok2; int n = t.toInt(&ok2);
                if (!ok2) arg_error(S("argument ") + name(o) + S(": invalid int value: ") + pyrepr(v));
                if (!o->choices.contains(QString::number(n))) arg_error(S("argument ") + name(o) + S(": invalid choice: ") + pyrepr(QString::number(n)) + S(" (choose from ") + o->choices.join(S(", ")) + S(")"));
            } else if (!o->choices.contains(v)) arg_error(S("argument ") + name(o) + S(": invalid choice: ") + pyrepr(v) + S(" (choose from ") + o->choices.join(S(", ")) + S(")"));
        }
        const QString &d = o->dest;
        QString v = vals.value(0);
        if (d == S("dest")) { a.dest = v; a.has_dest = true; }
        else if (d == S("source")) { a.source = vals; a.has_source = true; }
        else if (d == S("profile")) a.profile = v;
        else if (d == S("kinds")) { a.kinds = v; a.has_kinds = true; }
        else if (d == S("layout")) a.layout = v;
        else if (d == S("artist_tag")) a.artist_tag = v;
        else if (d == S("pull")) { a.pull = v; a.has_pull = true; }
        else if (d == S("match")) { a.match = v; a.has_match = true; }
        else if (d == S("extract_audio")) { a.extract_audio = vals; a.has_extract = true; }
        else if (d == S("format")) a.format = v;
        else if (d == S("bitrate")) { a.bitrate = pystrip(v).toInt(); a.has_bitrate = true; }
        else if (d == S("out")) { a.out = v; a.has_out = true; }
    };
    auto flag = [&](const ArgOpt *o) {
        const QString &d = o->dest;
        if (d == S("help")) { fflush(stderr); outw(stdout, format_help()); fflush(stdout); exit(0); }
        if (d == S("version")) { outw(stdout, S(VERSION) + S("\n")); fflush(stdout); exit(0); }
        if (d == S("cli")) a.cli = true; else if (d == S("list_devices")) a.list_devices = true; else if (d == S("flat")) a.flat = true;
        else if (d == S("dry_run")) a.dry_run = true; else if (d == S("ls")) a.ls = true; else if (d == S("rm")) a.rm = true;
        else if (d == S("yes")) a.yes = true; else if (d == S("force")) a.force = true;
    };
    for (size_t i = 0; i < toks.size(); i++) {
        Tok &t = toks[i];
        if (!t.opt) { extras << t.s; continue; }
        if (!t.o) { extras << t.s; continue; }
        const ArgOpt *o = t.o;
        if (o->kind == 0 || o->kind == 3 || o->kind == 4) {
            if (t.hasExplicit && !t.explicitArg.isEmpty()) {
                if (!t.s.startsWith(S("--"))) {     // -hX のような短いオプションのまとめ書き
                    flag(o);
                    QString rest = t.explicitArg;
                    bool took = false;
                    while (!rest.isEmpty()) {
                        const ArgOpt *n = find(S("-") + rest.left(1));
                        if (!n) { extras << S("-") + rest; break; }
                        if (n->kind == 1 || n->kind == 2) {
                            QString v = rest.mid(1);
                            if (v.isEmpty()) { t.o = n; t.hasExplicit = false; o = n; took = true; break; }
                            store(n, {v});
                            rest.clear();
                            break;
                        }
                        flag(n); rest = rest.mid(1);
                    }
                    if (took) goto takeval;
                    continue;
                }
                arg_error(S("argument ") + name(o) + S(": ignored explicit argument ") + pyrepr(t.explicitArg));
            }
            if (t.hasExplicit && t.s.startsWith(S("--"))) arg_error(S("argument ") + name(o) + S(": ignored explicit argument ") + pyrepr(t.explicitArg));
            flag(o);
            continue;
        }
    takeval:
        if (t.hasExplicit) {
            if (t.explicitArg.isEmpty() && !t.s.startsWith(S("--")) && t.s.size() == 2) {}   // "-d" の後ろが空 → 次の引数
            else { store(o, {t.explicitArg}); continue; }
        }
        QStringList vals;
        size_t j = i + 1;
        while (j < toks.size() && !toks[j].opt) { vals << toks[j].s; j++; if (o->kind == 1) break; }
        if (vals.isEmpty()) arg_error(S("argument ") + name(o) + (o->kind == 1 ? S(": expected one argument") : S(": expected at least one argument")));
        store(o, vals);
        i = j - 1;
    }
    if (!extras.isEmpty()) arg_error(S("unrecognized arguments: ") + extras.join(S(" ")));
    return a;
}

// ---------------------------------------------------------------- CLI の実行
static int run_extract_cli(const Args &args) {
    load_config();
    Tools tools = ffmpeg_tools();
    if (!tools.ok()) { errln(S("ffmpeg / ffprobe が見つかりません。次のコマンドでインストールしてください:\n") + S(FFMPEG_INSTALL)); return 3; }
    QString fmt = args.format;
    int br = args.bitrate ? args.bitrate : CONVERT_DEFAULT_BITRATE;
    if (!args.out.isEmpty()) { try { mkdirs(normPath(args.out)); } catch (OSErr &e) { errln(S("OSError: ") + e.msg); return 1; } }
    int n = args.extract_audio.size();
    bool tty = isatty(1);
    int ok = 0, sk = 0;
    std::vector<std::pair<QString, QString>> fl;
    QObject ctx;
    for (int i = 1; i <= n; i++) {
        const QString &f = args.extract_audio[i - 1];
        QString nm = pname(normPath(f));
        QEventLoop loop;
        std::shared_ptr<MediaInfo> info;
        probe_media_async(f, tools, &ctx, [&](MediaInfo m) { info = std::make_shared<MediaInfo>(m); loop.quit(); });
        if (!info) loop.exec();
        double last = 0;
        ExtractResult res;
        bool fin = false;
        QEventLoop loop2;
        extract_audio_async(f, fmt, br, args.out, tools, info, nullptr, &ctx,
            [&](bool hasFrac, double frac, double) {
                if (tty && hasFrac && monotonic() - last > 0.2) {
                    last = monotonic();
                    outw(stdout, QString::asprintf("\r[%d/%d] 変換中 %3d%%  ", i, n, (int)(frac * 100)) + nm); fflush(stdout);
                }
            },
            [&](ExtractResult r) { res = r; fin = true; loop2.quit(); });
        if (!fin) loop2.exec();
        if (tty) outw(stdout, S("\r"));
        if (res.state == S("ok")) { ok++; outln(QString::asprintf("[%d/%d] OK    ", i, n) + nm + S(" -> ") + res.out + S("  (") + fmt_duration(info->duration, info->has_dur) + S(")")); }
        else if (res.state == S("skip")) { sk++; outln(QString::asprintf("[%d/%d] SKIP  ", i, n) + nm + S("  ") + res.msg); }
        else { fl.push_back({f, res.msg}); outln(QString::asprintf("[%d/%d] ERR   ", i, n) + nm); }
        if (fmt == S("copy") && res.state == S("ok"))
            outln(S("      元の音声 (") + (info->codec.isEmpty() ? S("None") : info->codec) + S(") をそのままコピーしました。Walkman で再生できない場合があります"));
        fflush(stdout);
    }
    outln(QString::asprintf("完了: 成功 %d / スキップ %d / 失敗 %d", ok, sk, (int)fl.size()));
    fflush(stdout);
    for (auto &e : fl) {
        errln(S("  失敗: ") + e.first);
        QStringList lines = pysplitlines(e.second);
        for (int k = std::max(0, (int)lines.size() - 5); k < lines.size(); k++) errln(S("      ") + lines[k]);
    }
    return fl.empty() ? 0 : 1;
}
static QString padLeft(const QString &s, int w) { int n = cpLen(s); return n >= w ? s : QString(w - n, QLatin1Char(' ')) + s; }
static QString padRight(const QString &s, int w) { int n = cpLen(s); return n >= w ? s : s + QString(w - n, QLatin1Char(' ')); }
static int run_cli(const Args &args) {
    load_config();
    if (args.list_devices) {
        auto devs = detect_devices();
        if (devs.empty()) outln(S("デバイスが見つかりません。MTP接続ならファイルマネージャでWalkmanを一度開いてマウントしてください。"));
        for (auto &d : devs) { outln(d.str()); outln(S("      判定: ") + d.reason); }
        return 0;
    }
    if (args.dest.isEmpty()) { errln(S("-d <デバイス(ストレージのルート)> が必要です")); return 2; }
    QString dest = normPath(args.dest);
    if (!isDir(dest)) { errln(S("転送先が存在しません: ") + dest); return 2; }
    Profile profile = pick_profile(args.profile);

    // --- Walkman判定 (DevIcon.fil / capability_00.xml。無ければ名前から推定)
    Device dev(pname(dest).isEmpty() ? dest : pname(dest), dest, S("msc"));
    dev.probe(true);
    bool writes = args.rm || (args.has_source && !args.source.isEmpty());
    if (dev.level == 0 && !args.force) {
        QString msg = S("このデバイスは Walkman と確認できません (DevIcon.fil / capability_00.xml なし)。続行するには --force を付けてください");
        if (writes && !args.dry_run) { errln(msg); return 2; }
        errln(S("注意: ") + msg);
    }
    auto line = [](int i, int n, const QString &name, const QString &st) { outln(QString::asprintf("[%d/%d] ", i, n) + padRight(st, 5) + S(" ") + name); };

    // --- ライブラリ操作
    if (args.ls || !args.pull.isEmpty() || args.rm) {
        auto tracks = filter_tracks(scan_library(dest, profile), args.match);
        qint64 total = 0; for (auto &t : tracks) total += t.size;
        if (args.ls) {
            for (auto &t : tracks) outln(padLeft(fmt_size(t.size), 10) + S("  ") + t.full());
            outln(QString::asprintf("-- %d 件 / ", (int)tracks.size()) + fmt_size(total));
            return 0;
        }
        if (!args.pull.isEmpty()) {
            QString out = normPath(args.pull);
            try { mkdirs(out); } catch (OSErr &e) { errln(S("OSError: ") + e.msg); return 1; }
            int ok, sk; std::vector<Failure> fl;
            pull_tracks(tracks, out, line, &ok, &sk, &fl);
            outln(QString::asprintf("完了: 成功 %d / スキップ %d / 失敗 %d", ok, sk, (int)fl.size()));
            fflush(stdout);
            for (auto &f : fl) errln(S("  失敗: ") + f.what + S(" ") + f.err);
            return fl.empty() ? 0 : 1;
        }
        if (args.rm) {
            if (args.match.isEmpty()) { errln(S("--rm には --match が必須です(全削除防止)")); return 2; }
            outln(QString::asprintf("削除対象: %d 件 / ", (int)tracks.size()) + fmt_size(total));
            for (size_t i = 0; i < tracks.size() && i < 20; i++) outln(S("   ") + tracks[i].full());
            if (tracks.size() > 20) outln(QString::asprintf("   ... 他 %d 件", (int)tracks.size() - 20));
            if (!args.yes) { outln(S("実行するには --yes を付けてください")); return 0; }
            std::vector<Track> done; std::vector<Failure> fl;
            delete_tracks(tracks, line, &done, &fl);
            outln(QString::asprintf("完了: 削除 %d / 失敗 %d", (int)done.size(), (int)fl.size()));
            return fl.empty() ? 0 : 1;
        }
    }
    // --- 転送
    if (args.source.isEmpty()) { errln(S("-s <転送元> が必要です")); return 2; }
    QSet<QString> kinds;
    if (!args.kinds.isEmpty()) { for (const QString &k : args.kinds.split(QLatin1Char(','))) kinds.insert(k); }
    else for (const QString &k : profile.kinds) kinds.insert(k);
    auto items = collect(args.source, kinds);
    qint64 tot = 0; for (auto &it : items) tot += pstat(it.src).size;
    outln(QString::asprintf("%d 件 / ", (int)items.size()) + fmt_size(tot));
    QString layout = args.flat ? S("flat") : args.layout;
    PlanStats st;
    auto plan = plan_dest(items, layout, artist_order(args.artist_tag), &st);
    if (layout == S("tags"))
        outln(QString::asprintf("整理: %d アーティスト / %d アルバム (タグ無し %d 件 → ", (int)st.artists.size(), (int)st.albums.size(), st.no_artist) +
              S(UNKNOWN_ARTIST) + S("/") + S(UNKNOWN_ALBUM) + S(")"));
    int ok, sk; std::vector<Failure> fl;
    transfer(items, dest, profile, plan, true, args.dry_run, line, nullptr, nullptr, &ok, &sk, &fl);
    outln(QString::asprintf("完了: 成功 %d / スキップ %d / 失敗 %d", ok, sk, (int)fl.size()));
    fflush(stdout);
    for (auto &f : fl) errln(S("  失敗: ") + f.what + S(" ") + f.err);
    return fl.empty() ? 0 : 1;
}

// ================================================================ GUI (Qt6 Widgets + Fusion + QSS。0.7.0 の GTK 版と同じ見た目)
struct Theme { std::map<QString, QString> c; QString operator[](const char *k) const { auto it = c.find(S(k)); return it == c.end() ? S("#ff00ff") : it->second; } };
static Theme theme_of(const QString &mode) {
    Theme t;
    if (mode == S("light")) t.c = {
        {"bg", "#f3f4f7"}, {"side", "#e8eaee"}, {"card", "#ffffff"}, {"card2", "#e3e6ec"}, {"hover", "#d3d8e1"},
        {"line", "#cdd2da"}, {"fg", "#1c2129"}, {"mute", "#6a7380"}, {"acc", "#ff7a1a"}, {"acc_h", "#ff9440"},
        {"acc_fg", "#1d1006"}, {"sel", "#ffe2c9"}, {"sel_fg", "#1c2129"}, {"danger", "#d92d33"},
        {"danger_bg", "#fde7e8"}, {"danger_fg", "#c0262c"}, {"ok", "#1f8f3a"}, {"err", "#c0262c"},
        {"file_fg", "#2b323d"}, {"dis", "#8f97a4"}, {"drop", "#ffd2ad"}, {"warn", "#b87400"},
        {"head", "#e4e6ea"}, {"frame", "#b9c0ca"}, {"sep", "#dde1e7"}, {"btn", "#ffffff"}, {"btn_h", "#eef1f5"},
        {"btn_bd", "#a3aab6"}, {"btn_bd_h", "#6f7886"}, {"sw_off", "#c3c8d0"}, {"band2", "#2f6fdb"}, {"icon", "#1c2129"},
        {"btn_dis", "#f6f7f9"}, {"bd_dis", "#cdd2da"}, {"wctl", "#d0d2d7"}, {"wctl_h", "#c4c7cd"}, {"list_bg", "#ffffff"}};
    else t.c = {
        {"bg", "#13151a"}, {"side", "#0e1014"}, {"card", "#1b1e25"}, {"card2", "#252a33"}, {"hover", "#2f3541"},
        {"line", "#2c323d"}, {"fg", "#e9ecf1"}, {"mute", "#8a92a0"}, {"acc", "#ff7a1a"}, {"acc_h", "#ff9440"},
        {"acc_fg", "#1d1006"}, {"sel", "#5a3a1c"}, {"sel_fg", "#ffffff"}, {"danger", "#e5484d"},
        {"danger_bg", "#3a1d20"}, {"danger_fg", "#ff8a8e"}, {"ok", "#3fb950"}, {"err", "#ff8a8e"},
        {"file_fg", "#c3c9d4"}, {"dis", "#6c7483"}, {"drop", "#4a3220"}, {"warn", "#e0a030"},
        {"head", "#1f2229"}, {"frame", "#8c8c8c"}, {"sep", "#555555"}, {"btn", "#2a2f39"}, {"btn_h", "#363c48"},
        {"btn_bd", "#7d8590"}, {"btn_bd_h", "#b8bec8"}, {"sw_off", "#4a505c"}, {"band2", "#4c8dff"}, {"icon", "#e9ecf1"},
        {"btn_dis", "#22262e"}, {"bd_dis", "#4a505b"}, {"wctl", "#33363d"}, {"wctl_h", "#41454e"}, {"list_bg", "#1d1d20"}};
    return t;
}
static Theme C = theme_of(S("dark"));
static QColor col(const char *k) { return QColor(C[k]); }

static QString make_qss(const Theme &c) {
    QString s = S(R"QSS(
QWidget#wtRoot { background: %bg%; }
QWidget#wtRootFrame { background: %bg%; border: 1px solid %frame%; }
QDialog[cls~="wt-dialog"] { background: %card%; }
QToolTip { background: %card2%; color: %fg%; border: 1px solid %frame%; padding: 3px; }
QLabel { color: %fg%; background: transparent; min-height: 20px; }
QFrame[cls~="wt-head"] { background: %head%; border: none; border-bottom: 1px solid %line%; }
QLabel[cls~="wt-headtitle"] { font-weight: bold; font-size: 11pt; color: %fg%; }
QPushButton[cls~="wt-themebtn"] { background: %head%; border: 1px solid %head%; border-radius: 4px; padding: 0; }
QPushButton[cls~="wt-themebtn"]:hover { background: %btn_h%; border-color: %btn_bd_h%; }
QFrame[cls~="wt-side"] { background: %side%; }
QFrame[cls~="wt-vline"] { background: %line%; min-width: 1px; max-width: 1px; }
QFrame[cls~="wt-sep"] { background: %sep%; min-height: 1px; max-height: 1px; }
QFrame[cls~="wt-vsep"] { background: %frame%; min-width: 1px; max-width: 1px; }
QFrame[cls~="wt-fline"] { background: %frame%; min-height: 1px; max-height: 1px; }
QLabel[cls~="wt-brand"] { color: %acc%; font-weight: bold; font-size: 14pt; min-height: 28px; }
QLabel[cls~="wt-mute"] { color: %mute%; }
QLabel[cls~="wt-hint"] { color: %mute%; font-size: 9pt; min-height: 18px; }
QLabel[cls~="wt-bold"] { font-weight: bold; }
QLabel[cls~="wt-group"] { font-weight: bold; font-size: 11pt; min-height: 22px; }
QLabel[cls~="wt-rowtitle"] { font-size: 10pt; }
QLabel[cls~="wt-rowsub"] { color: %mute%; font-size: 9pt; min-height: 18px; }
QLabel[cls~="wt-dlgtitle"] { font-weight: bold; font-size: 12pt; min-height: 24px; }
QLabel[cls~="wt-ok"] { color: %ok%; }
QLabel[cls~="wt-warn"] { color: %warn%; }
QLabel[cls~="wt-dangerfg"] { color: %danger%; }
QLabel[cls~="wt-acc"] { color: %acc%; }
QLabel[cls~="wt-dot"] { font-weight: bold; }
QLabel[cls~="wt-placeholder"] { color: %mute%; }
QLabel[cls~="wt-mono"] { font-family: "Noto Sans Mono CJK JP", "DejaVu Sans Mono", monospace; font-size: 9.5pt; min-height: 0; }
QLabel[cls~="wt-ghost"] { background: %acc%; color: %acc_fg%; padding: 4px 10px; min-height: 0; }

QFrame[cls~="wt-navbox"] { border: 1px solid %frame%; background: %side%; }
QPushButton[cls~="wt-nav"] { background: %side%; color: %fg%; border: none; border-radius: 0; padding: 12px 18px; font-size: 11pt; text-align: left; min-height: 22px; }
QPushButton[cls~="wt-nav"]:hover { background: %btn_h%; border-left: 4px solid %btn_h%; padding-left: 14px; }
QPushButton[cls~="wt-nav"][cls~="active"] { background: %card%; color: %acc%; border-left: 4px solid %acc%; padding-left: 14px; font-weight: bold; }

QFrame[cls~="wt-card"] { background: %card%; border: 1px solid %frame%; }
QFrame[cls~="wt-band-acc"] { background: %acc%; border: none; }
QFrame[cls~="wt-band-band2"] { background: %band2%; border: none; }
QFrame[cls~="wt-band-warn"] { background: %warn%; border: none; }
QFrame[cls~="wt-prefrow"] { background: %card%; border: none; }
QFrame[cls~="wt-listcard"] { background: %card%; border: 1px solid %frame%; }
QFrame[cls~="wt-listcard"][cls~="wt-dropcard"] { border-color: %acc%; background: %drop%; }
QFrame[cls~="wt-colhead"] { background: %card2%; border: none; }
QFrame[cls~="wt-logframe"] { border: 1px solid %frame%; background: %card%; }
QFrame[cls~="wt-crumbs"] { background: %card2%; border: 1px solid %btn_bd%; border-radius: 3px; min-height: 32px; }

QPushButton[cls~="wt-btn"] { background: %btn%; color: %fg%; border: 1px solid %btn_bd%; border-radius: 3px; padding: 7px 16px; font-weight: normal; min-height: 20px; }
QPushButton[cls~="wt-btn"]:hover { background: %btn_h%; border-color: %btn_bd_h%; }
QPushButton[cls~="wt-btn"]:pressed { background: %btn_h%; }
QPushButton[cls~="wt-btn"]:focus { outline: none; }
QPushButton[cls~="wt-btn"]:disabled { background: %btn_dis%; color: %dis%; border-color: %bd_dis%; }
QPushButton[cls~="wt-tool"] { padding: 4px 7px; }
QPushButton[cls~="wt-accent"] { background: %acc%; color: %acc_fg%; border-color: #d9620c; padding: 8px 20px; font-weight: bold; font-size: 11pt; }
QPushButton[cls~="wt-accent"]:hover, QPushButton[cls~="wt-accent"]:pressed { background: %acc_h%; border-color: #b8500a; }
QPushButton[cls~="wt-accent"]:disabled { background: %btn_dis%; color: %dis%; border-color: %bd_dis%; }
QPushButton[cls~="wt-danger"] { background: %danger_bg%; color: %danger_fg%; border-color: %danger%; }
QPushButton[cls~="wt-danger"]:hover, QPushButton[cls~="wt-danger"]:pressed { background: %danger%; border-color: %danger%; color: #ffffff; }
QPushButton[cls~="wt-danger"]:disabled { background: %btn_dis%; color: %dis%; border-color: %bd_dis%; }

QComboBox[cls~="wt-dd"] { background: %btn%; color: %fg%; border: 1px solid %btn_bd%; border-radius: 3px; padding: 5px 30px 5px 8px; }
QComboBox[cls~="wt-dd"]:hover { border-color: %btn_bd_h%; background: %btn_h%; }
QComboBox[cls~="wt-dd"]:focus, QComboBox[cls~="wt-dd"]:on { border-color: %acc%; }
QComboBox[cls~="wt-dd"]:disabled { background: %card2%; color: %dis%; border-color: %line%; }
QComboBox[cls~="wt-dd"]::drop-down { border: none; width: 0px; }
QComboBox[cls~="wt-dd"]::down-arrow { image: none; width: 0px; height: 0px; }
QComboBox QAbstractItemView { background: %card2%; color: %fg%; border: 1px solid %frame%; outline: 0; padding: 3px 0; selection-background-color: %acc%; selection-color: %acc_fg%; }
QComboBox QAbstractItemView::item { padding: 5px 10px; min-height: 20px; border: none; }
QComboBox QAbstractItemView::item:hover, QComboBox QAbstractItemView::item:selected { background: %acc%; color: %acc_fg%; }

QLineEdit[cls~="wt-entry"] { background: %btn%; color: %fg%; border: 1px solid %btn_bd%; border-radius: 3px; padding: 0 7px; min-height: 32px; selection-background-color: %acc%; selection-color: %acc_fg%; }
QLineEdit[cls~="wt-entry"]:hover { border-color: %btn_bd_h%; }
QLineEdit[cls~="wt-entry"]:focus { border-color: %acc%; }

QListView[cls~="wt-list"] { background: %card%; color: %fg%; border: none; outline: 0; }
QListWidget[cls~="wt-srclist"] { background: %list_bg%; color: %fg%; border: none; outline: 0; }
QListWidget[cls~="wt-srclist"]::item { border: none; padding: 0; margin: 0; background: transparent; color: %fg%; }
QListWidget[cls~="wt-srclist"]::item:hover { background: %hover_a%; }
QListWidget[cls~="wt-srclist"]::item:selected { background: %sel%; color: %sel_fg%; }
QPushButton[cls~="wt-colbtn"] { background: %card2%; color: %fg%; border: none; border-radius: 0; padding: 7px 10px; font-weight: bold; font-size: 9pt; min-height: 18px; }
QPushButton[cls~="wt-colbtn"]:hover { background: %btn_h%; }

QPushButton[cls~="wt-crumb"] { background: transparent; border: none; padding: 3px 7px; color: %mute%; font-weight: normal; border-radius: 0; min-height: 20px; }
QPushButton[cls~="wt-crumb"][cls~="last"] { color: %fg%; font-weight: bold; }
QPushButton[cls~="wt-crumb"]:hover { color: %acc%; }
QPushButton[cls~="wt-crumb"][cls~="wt-drop"] { background: %drop%; }
QLabel[cls~="wt-crumbsep"] { color: %mute%; }
QLabel[cls~="wt-crumbsearch"] { color: %acc%; font-weight: bold; padding: 0 7px; }

QTextEdit[cls~="wt-log"] { background: %card%; color: %mute%; font-size: 9pt; border: none; }

QMenu { background: %card2%; color: %fg%; border: 1px solid %frame%; border-radius: 3px; padding: 3px 0; }
QMenu::item { background: transparent; color: %fg%; padding: 5px 18px; }
QMenu::item:selected { background: %acc%; color: %acc_fg%; }
QMenu::item:disabled { color: %dis%; background: transparent; }
QMenu::separator { background: %sep%; height: 1px; margin: 3px 0; }

QScrollBar:vertical { background: transparent; width: 10px; margin: 0; border: none; }
QScrollBar::handle:vertical { background: %btn_bd%; min-height: 24px; border-radius: 3px; margin: 2px 3px; }
QScrollBar::handle:vertical:hover { background: %btn_bd_h%; margin: 2px 2px; }
QScrollBar:horizontal { background: transparent; height: 10px; margin: 0; border: none; }
QScrollBar::handle:horizontal { background: %btn_bd%; min-width: 24px; border-radius: 3px; margin: 3px 2px; }
QScrollBar::add-line, QScrollBar::sub-line { width: 0; height: 0; border: none; background: transparent; }
QScrollBar::add-page, QScrollBar::sub-page { background: transparent; }
)QSS");
    for (auto &kv : c.c) s.replace(S("%") + kv.first + S("%"), kv.second);
    QColor fg(c["fg"]);
    s.replace(S("%hover_a%"), QString::asprintf("rgba(%d,%d,%d,10)", fg.red(), fg.green(), fg.blue()));
    return s;
}

// ---- 小さな部品
static void setCls(QWidget *w, const QStringList &cls) { w->setProperty("cls", cls); }
static void addCls(QWidget *w, const QString &c) {
    QStringList l = w->property("cls").toStringList();
    if (!l.contains(c)) { l << c; w->setProperty("cls", l); w->style()->unpolish(w); w->style()->polish(w); w->update(); }
}
static void delCls(QWidget *w, const QString &c) {
    QStringList l = w->property("cls").toStringList();
    if (l.removeAll(c)) { w->setProperty("cls", l); w->style()->unpolish(w); w->style()->polish(w); w->update(); }
}
static double g_cw = 7.0;   // 1 文字の幅の目安 (Pango の approximate_char_width 相当)

static QFrame *frame(const char *cls = nullptr) { auto *f = new QFrame; if (cls) setCls(f, QStringList{S(cls)}); return f; }
static QBoxLayout *vbox(QWidget *w, int spacing = 0) { auto *l = new QVBoxLayout(w); l->setContentsMargins(0, 0, 0, 0); l->setSpacing(spacing); return l; }
static QBoxLayout *hbox(QWidget *w, int spacing = 0) { auto *l = new QHBoxLayout(w); l->setContentsMargins(0, 0, 0, 0); l->setSpacing(spacing); return l; }
// GTK の margin を真似るための包み
static QWidget *margins(QWidget *w, int l, int t, int r, int b) {
    if (!l && !t && !r && !b) return w;
    auto *wrap = new QWidget;
    auto *lay = new QVBoxLayout(wrap);
    lay->setContentsMargins(l, t, r, b);
    lay->setSpacing(0);
    lay->addWidget(w);
    wrap->setSizePolicy(w->sizePolicy());
    return wrap;
}
static QLabel *label(const QString &text, const QStringList &cls = {}) {
    auto *lb = new QLabel(text);
    setCls(lb, cls);
    lb->setTextFormat(Qt::PlainText);
    return lb;
}
static QFrame *hline(const char *cls) { auto *f = frame(cls); f->setFixedHeight(1); return f; }

// 省略表示のラベル (GTK の ellipsize)
class ElideLabel : public QLabel {
public:
    Qt::TextElideMode mode;
    QString full;
    ElideLabel(const QString &t, Qt::TextElideMode m, const QStringList &cls = {}) : QLabel(), mode(m) { setCls(this, cls); setText(t); setMinimumWidth(1); }
    void setText(const QString &t) { full = t; QLabel::setText(t); setToolTipDuty(); updateGeometry(); update(); }
    QString text() const { return full; }
    QSize minimumSizeHint() const override { QSize s = QLabel::minimumSizeHint(); return QSize(1, s.height()); }
    QSize sizeHint() const override { QSize s = QLabel::sizeHint(); return QSize(std::min(s.width(), 10000), s.height()); }
    void setToolTipDuty() {}
protected:
    void paintEvent(QPaintEvent *) override {
        QPainter p(this);
        QRect r = contentsRect();
        p.setFont(font());
        p.setPen(palette().color(foregroundRole()));
        QString t = fontMetrics().elidedText(full, mode, r.width());
        p.drawText(r, (int)alignment() | Qt::TextSingleLine, t);
    }
};

// GTK 風のスイッチ
class Switch : public QAbstractButton {
public:
    bool hover = false;
    explicit Switch(bool on) { setCheckable(true); setChecked(on); setCursor(Qt::PointingHandCursor); setFixedSize(52, 30); setFocusPolicy(Qt::TabFocus); }
    QSize sizeHint() const override { return QSize(52, 30); }
protected:
    void enterEvent(QEnterEvent *) override { hover = true; update(); }
    void leaveEvent(QEvent *) override { hover = false; update(); }
    void paintEvent(QPaintEvent *) override {
        QPainter p(this);
        p.setRenderHint(QPainter::Antialiasing);
        bool on = isChecked();
        QRectF r(0.5, 0.5, width() - 1, height() - 1);
        QColor edge = on ? col("acc_h") : (hover ? col("btn_bd_h") : col("btn_bd"));
        QColor fill = on ? (hover ? col("acc_h") : col("acc")) : col("sw_off");
        p.setPen(QPen(edge, 1));
        p.setBrush(fill);
        p.drawRoundedRect(r, r.height() / 2, r.height() / 2);
        double k = height() - 8;
        double x = on ? width() - 4 - k : 4;
        p.setPen(QPen(on ? QColor("#ffffff") : col("btn_bd"), 1));
        p.setBrush(QColor("#ffffff"));
        p.drawEllipse(QRectF(x, 4, k, k));
    }
};

// 進捗バー (GTK の progressbar.wt-bar と同じ: 枠つき・角なし。pulse も GTK と同じく 1 回で 10% ずつ動く)
class Bar : public QWidget {
public:
    double frac = 0; bool pulsing = false; double ppos = 0; int dir = 1;
    explicit Bar(int h) { setFixedHeight(h); setSizePolicy(QSizePolicy::Expanding, QSizePolicy::Fixed); }
    void setFraction(double f) { pulsing = false; frac = std::max(0.0, std::min(1.0, f)); update(); }
    void pulse() {
        if (!pulsing) { pulsing = true; ppos = 0; dir = 1; }
        ppos += 0.1 * dir;
        if (ppos >= 0.75) { ppos = 0.75; dir = -1; } else if (ppos <= 0) { ppos = 0; dir = 1; }
        update();
    }
protected:
    void paintEvent(QPaintEvent *) override {
        QPainter p(this);
        p.setPen(QPen(col("btn_bd"), 1));
        p.setBrush(col("card2"));
        p.drawRect(QRectF(0.5, 0.5, width() - 1, height() - 1));
        double inner = width() - 2;
        p.setPen(Qt::NoPen);
        p.setBrush(col("acc"));
        if (pulsing) p.drawRect(QRectF(1 + inner * ppos, 1, inner * 0.25, height() - 2));
        else if (frac > 0) p.drawRect(QRectF(1, 1, inner * frac, height() - 2));
    }
};

// ドロップダウン (GTK の DropDown: 選んでいる項目の幅で、最大 max_chars 文字。三角の矢印は自前で描く)
class Combo : public QComboBox {
public:
    int maxChars;
    explicit Combo(const QStringList &items, int maxc) : maxChars(maxc) {
        setCls(this, {"wt-dd"});
        addItems(items);
        setItemDelegate(new QStyledItemDelegate(this));    // QSS の ::item を効かせる
        setSizeAdjustPolicy(QComboBox::AdjustToContentsOnFirstShow);
        setCursor(Qt::ArrowCursor);
        setFocusPolicy(Qt::TabFocus);
        connect(this, QOverload<int>::of(&QComboBox::currentIndexChanged), this, [this](int) { updateGeometry(); });
    }
    int textW() const {
        QString t = currentText();
        int w = fontMetrics().horizontalAdvance(t);
        return std::max((int)std::lround(std::min(8, maxChars) * g_cw), std::min(w, (int)std::lround(maxChars * g_cw)));
    }
    QSize sizeHint() const override { return QSize(textW() + 8 + 30 + 2 + 3, 36); }
    QSize minimumSizeHint() const override { return QSize((int)std::lround(std::min(8, maxChars) * g_cw) + 40, sizeHint().height()); }
protected:
    void paintEvent(QPaintEvent *) override {
        QStylePainter p(this);
        QStyleOptionComboBox opt;
        initStyleOption(&opt);
        QRect tr = style()->subControlRect(QStyle::CC_ComboBox, &opt, QStyle::SC_ComboBoxEditField, this);
        opt.currentText = fontMetrics().elidedText(currentText(), Qt::ElideRight, std::max(10, width() - 8 - 30 - 2));
        p.drawComplexControl(QStyle::CC_ComboBox, opt);
        p.setPen(palette().color(QPalette::ButtonText));
        QRect r = rect().adjusted(9, 0, -30, 0);
        p.setPen(isEnabled() ? col("fg") : col("dis"));
        p.drawText(r, Qt::AlignVCenter | Qt::AlignLeft | Qt::TextSingleLine, opt.currentText);
        (void)tr;
        // 矢印 (GTK の pan-down-symbolic と同じ ▼)
        p.setRenderHint(QPainter::Antialiasing);
        p.setPen(Qt::NoPen);
        p.setBrush(isEnabled() ? col("fg") : col("dis"));
        double cx = width() - 17.5, cy = height() / 2.0 + 0.5;
        QPolygonF tri; tri << QPointF(cx - 5.5, cy - 3) << QPointF(cx + 5.5, cy - 3) << QPointF(cx, cy + 3);
        p.drawPolygon(tri);
    }
};

// ---- アイコン (外部画像なし。GTK 版と同じ点描を 2 倍の解像度で)
typedef std::vector<std::pair<QString, QRect>> Rects;
static QPixmap texIcon(const Rects &rects) {
    QImage img(36, 36, QImage::Format_ARGB32);
    img.fill(Qt::transparent);
    QPainter p(&img);
    for (auto &r : rects) p.fillRect(QRect(r.second.x() * 2, r.second.y() * 2, r.second.width() * 2, r.second.height() * 2), QColor(r.first));
    p.end();
    QPixmap pm = QPixmap::fromImage(img);
    pm.setDevicePixelRatio(2.0);
    return pm;
}
static QRect R(int x0, int y0, int x1, int y1) { return QRect(x0, y0, x1 - x0, y1 - y0); }
static std::map<QString, QPixmap> type_icons() {
    QString w = S("#ffffff");
    Rects folder = {{"#d99a1a", R(1, 3, 8, 5)}, {"#f2b233", R(1, 5, 17, 15)}, {"#ffd166", R(1, 5, 17, 6)}};
    Rects audio = {{C["acc"], R(2, 2, 16, 16)}, {w, R(9, 5, 11, 12)}, {w, R(6, 11, 10, 14)}, {w, R(10, 5, 13, 7)}};
    Rects video = {{"#4c8dff", R(2, 3, 16, 15)}};
    for (int y = 5; y < 14; y++) video.push_back({w, R(7, y, 7 + std::min(y - 5, 13 - y) + 1, y + 1)});
    Rects image = {{"#3fb950", R(2, 3, 16, 15)}, {w, R(11, 5, 13, 7)}};
    for (int y = 8; y < 12; y++) image.push_back({w, R(8 - (y - 8), y, 9 + (y - 8), y + 1)});
    image.push_back({w, R(4, 12, 14, 13)});
    Rects plain = {{C["mute"], R(3, 1, 15, 17)}, {C["card"], R(4, 2, 14, 16)}, {C["mute"], R(6, 6, 12, 7)}, {C["mute"], R(6, 9, 12, 10)}, {C["mute"], R(6, 12, 10, 13)}};
    QPixmap pl = texIcon(plain);
    return {{"dir", texIcon(folder)}, {"audio", texIcon(audio)}, {"video", texIcon(video)}, {"image", texIcon(image)}, {"lyric", pl}, {"file", pl}};
}
// ライト/ダーク切替ボタンの SVG (COLOR は描画時に置き換え)。実行ファイルと同じ所の icons/sun.svg, icons/moon.svg があればそちら
static const char *SVG_SUN = "<svg xmlns=\"http://www.w3.org/2000/svg\" width=\"24\" height=\"24\" viewBox=\"0 0 24 24\" fill=\"none\" "
    "stroke=\"COLOR\" stroke-width=\"2\" stroke-linecap=\"round\"><circle cx=\"12\" cy=\"12\" r=\"4.2\" fill=\"COLOR\"/>"
    "<path d=\"M12 2.5v2.2M12 19.3v2.2M2.5 12h2.2M19.3 12h2.2M5.3 5.3l1.6 1.6M17.1 17.1l1.6 1.6M5.3 18.7l1.6-1.6M17.1 6.9l1.6-1.6\"/></svg>";
static const char *SVG_MOON = "<svg xmlns=\"http://www.w3.org/2000/svg\" width=\"24\" height=\"24\" viewBox=\"0 0 24 24\">"
    "<path fill=\"COLOR\" d=\"M20.6 14.6A8.6 8.6 0 0 1 9.4 3.4a8.8 8.8 0 1 0 11.2 11.2z\"/></svg>";
static const char *SVG_APP = "<svg xmlns=\"http://www.w3.org/2000/svg\" width=\"128\" height=\"128\" viewBox=\"0 0 128 128\"><rect x=\"34\" y=\"8\" width=\"60\" height=\"112\" rx=\"10\" fill=\"#e8660b\"/><rect x=\"42\" y=\"18\" width=\"44\" height=\"40\" rx=\"3\" fill=\"#1b1b1b\"/><circle cx=\"64\" cy=\"88\" r=\"16\" fill=\"#1b1b1b\"/><path d=\"M58 80l14 8-14 8z\" fill=\"#fff\"/></svg>";

static QString svg_source(const QString &name) {
    QString dir = QCoreApplication::applicationDirPath();
    for (const QString &d : {dir + S("/icons"), dir + S("/../share/walkman-transfer/icons"), dir + S("/../lib/walkman-transfer/icons")}) {
        QFile f(d + S("/") + name + S(".svg"));
        if (f.open(QIODevice::ReadOnly)) return QString::fromUtf8(f.readAll());
    }
    return S(name == S("sun") ? SVG_SUN : SVG_MOON);
}
static QImage svgImage(const QString &svg, int px) {
    // 実行時に Qt の svg プラグイン (qt6-svg-plugins / qt6-qtsvg) があればそれで描く。無ければ空の画像
    if (!QImageReader::supportedImageFormats().contains("svg")) return QImage();
    QByteArray data = svg.toUtf8();
    QBuffer buf(&data);
    buf.open(QIODevice::ReadOnly);
    QImageReader rd(&buf, "svg");
    rd.setScaledSize(QSize(px, px));
    return rd.read();
}
static QPixmap themeIcon(const QString &name, const QString &color, qreal dpr) {
    int px = (int)std::lround(24 * dpr);
    QImage img = svgImage(svg_source(name).replace(S("currentColor"), color).replace(S("COLOR"), color), px);
    if (img.isNull()) {
        // svg プラグインが無いときは同じ形を QPainter で描く
        img = QImage(px, px, QImage::Format_ARGB32_Premultiplied);
        img.fill(Qt::transparent);
        QPainter p(&img);
        p.setRenderHint(QPainter::Antialiasing);
        p.scale(px / 24.0, px / 24.0);
        QColor c(color);
        if (name == S("sun")) {
            p.setPen(Qt::NoPen); p.setBrush(c);
            p.drawEllipse(QPointF(12, 12), 4.2, 4.2);
            QPen pen(c, 2); pen.setCapStyle(Qt::RoundCap); p.setPen(pen);
            double L[8][4] = {{12, 2.5, 12, 4.7}, {12, 19.3, 12, 21.5}, {2.5, 12, 4.7, 12}, {19.3, 12, 21.5, 12},
                              {5.3, 5.3, 6.9, 6.9}, {17.1, 17.1, 18.7, 18.7}, {5.3, 18.7, 6.9, 17.1}, {17.1, 6.9, 18.7, 5.3}};
            for (auto &l : L) p.drawLine(QPointF(l[0], l[1]), QPointF(l[2], l[3]));
        } else {
            QPainterPath body, bite;
            body.addEllipse(QPointF(12.29, 11.71), 8.8, 8.8);
            bite.addEllipse(QPointF(17.37, 6.63), 8.6, 8.6);
            p.setPen(Qt::NoPen); p.setBrush(c);
            p.drawPath(body.subtracted(bite));
        }
    }
    QPixmap pm = QPixmap::fromImage(img);
    pm.setDevicePixelRatio(dpr);
    return pm;
}
static QIcon appIcon() {
    QIcon ic = QIcon::fromTheme(S("walkman-transfer"));
    if (!ic.isNull()) return ic;
    QIcon out;
    for (int px : {32, 64, 128, 256}) {
        QImage img = svgImage(S(SVG_APP), px);
        if (img.isNull()) {
            img = QImage(px, px, QImage::Format_ARGB32_Premultiplied);
            img.fill(Qt::transparent);
            QPainter p(&img);
            p.setRenderHint(QPainter::Antialiasing);
            p.scale(px / 128.0, px / 128.0);
            p.setPen(Qt::NoPen);
            p.setBrush(QColor("#e8660b")); p.drawRoundedRect(QRectF(34, 8, 60, 112), 10, 10);
            p.setBrush(QColor("#1b1b1b")); p.drawRoundedRect(QRectF(42, 18, 44, 40), 3, 3);
            p.drawEllipse(QPointF(64, 88), 16, 16);
            p.setBrush(QColor("#ffffff"));
            QPolygonF t; t << QPointF(58, 80) << QPointF(72, 88) << QPointF(58, 96); p.drawPolygon(t);
        }
        out.addPixmap(QPixmap::fromImage(img));
    }
    return out;
}

// ---- 窓のボタン (GNOME 風の丸い ─ □ ✕)。枠なしウィンドウのとき上部バーに出す
class WinButton : public QAbstractButton {
public:
    int kind; bool hover = false;   // 0 最小化 1 最大化 2 閉じる
    explicit WinButton(int k) : kind(k) { setFixedSize(32, 32); setCursor(Qt::ArrowCursor); setFocusPolicy(Qt::NoFocus); }
protected:
    void enterEvent(QEnterEvent *) override { hover = true; update(); }
    void leaveEvent(QEvent *) override { hover = false; update(); }
    void paintEvent(QPaintEvent *) override {
        QPainter p(this);
        p.setRenderHint(QPainter::Antialiasing);
        p.setPen(Qt::NoPen);
        p.setBrush(hover || isDown() ? col("wctl_h") : col("wctl"));
        QPointF c(width() / 2.0, height() / 2.0);
        p.drawEllipse(c, 12, 12);
        QPen pen(col("fg"), 2.0);
        pen.setCapStyle(Qt::FlatCap);
        p.setPen(pen);
        p.setBrush(Qt::NoBrush);
        if (kind == 0) p.drawLine(QPointF(c.x() - 4, c.y() + 3.5), QPointF(c.x() + 4, c.y() + 3.5));
        else if (kind == 1) {
            bool mx = window()->isMaximized();
            if (mx) { p.drawRect(QRectF(c.x() - 3, c.y() - 3, 6, 6)); }
            else p.drawRect(QRectF(c.x() - 4, c.y() - 4, 8, 8));
        } else {
            pen.setWidthF(1.6); p.setPen(pen);
            p.drawLine(QPointF(c.x() - 4, c.y() - 4), QPointF(c.x() + 4, c.y() + 4));
            p.drawLine(QPointF(c.x() + 4, c.y() - 4), QPointF(c.x() - 4, c.y() + 4));
        }
    }
};

// 上部バー: GNOME 風。ページ名は中央、右にテーマ切替 (+ 枠なしのときは窓のボタン)。空いた所をドラッグで移動・ダブルクリックで最大化
class HeadBar : public QFrame {
public:
    QLabel *title; QWidget *right;
    HeadBar() {
        setCls(this, {"wt-head"});
        setFixedHeight(46);
        title = label(S(APP_NAME), {"wt-headtitle"});
        title->setParent(this);
        title->setAlignment(Qt::AlignCenter);
        title->setAttribute(Qt::WA_TransparentForMouseEvents);
        right = new QWidget(this);
        auto *l = hbox(right, 5);
        l->setContentsMargins(0, 0, 0, 0);
        (void)l;
    }
    void resizeEvent(QResizeEvent *) override {
        QSize rs = right->sizeHint();
        right->setGeometry(width() - 6 - rs.width() - 6, (height() - rs.height()) / 2, rs.width(), rs.height());
        title->setGeometry(0, 0, width(), height() - 1);
        title->lower();
    }
    void relayout() { resizeEvent(nullptr); }
protected:
    void mousePressEvent(QMouseEvent *e) override {
        if (e->button() == Qt::LeftButton && (window()->windowFlags() & Qt::FramelessWindowHint) && window()->windowHandle())
            window()->windowHandle()->startSystemMove();
        QFrame::mousePressEvent(e);
    }
    void mouseDoubleClickEvent(QMouseEvent *e) override {
        if (e->button() == Qt::LeftButton && (window()->windowFlags() & Qt::FramelessWindowHint)) {
            if (window()->isMaximized()) window()->showNormal(); else window()->showMaximized();
        }
    }
};

// ================================================================ メインウィンドウ
class App;
static App *g_app = nullptr;

struct ConvItem {
    QString path; std::shared_ptr<MediaInfo> info; QString state = S("wait"); QString out; bool removed = false;
    QListWidgetItem *row = nullptr; QWidget *roww = nullptr; QLabel *w_img = nullptr; QLabel *w_dur = nullptr;
    ElideLabel *w_st = nullptr; QPushButton *w_rm = nullptr; ElideLabel *w_name = nullptr;
};
typedef std::shared_ptr<ConvItem> ConvP;
typedef std::shared_ptr<std::atomic<bool>> CancelP;
struct ScanRes { Entry e; std::vector<FileSz> files; std::vector<QString> dirs; };
struct JobRes { QString msg; std::vector<std::pair<QString, QString>> errs; };

// 行の中のマウス操作で行のスイッチを切り替える設定項目の行
class PrefRow : public QFrame {
public:
    Switch *sw = nullptr;
    PrefRow() { setCls(this, {"wt-prefrow"}); }
protected:
    void mouseReleaseEvent(QMouseEvent *e) override {
        if (sw && e->button() == Qt::LeftButton && rect().contains(e->pos())) sw->toggle();
        QFrame::mouseReleaseEvent(e);
    }
};
struct Group { QWidget *wrap; QBoxLayout *rows; int n = 0; QWidget *card; };
struct Row { PrefRow *row; QBoxLayout *lay; QWidget *texts; QBoxLayout *tl; QLabel *title; QLabel *sub; QFrame *sepBefore; };

class LibModel : public QAbstractListModel {
public:
    std::vector<Entry> *view = nullptr;
    int rowCount(const QModelIndex &p = QModelIndex()) const override { return p.isValid() || !view ? 0 : (int)view->size(); }
    QVariant data(const QModelIndex &, int) const override { return QVariant(); }
    Qt::ItemFlags flags(const QModelIndex &i) const override { return i.isValid() ? Qt::ItemIsEnabled | Qt::ItemIsSelectable : Qt::NoItemFlags; }
    void reset() { beginResetModel(); endResetModel(); }
};
class LibView;
class CrumbButton;

class App : public QWidget {
public:
    QJsonObject cfg;
    QString mode;
    std::map<QString, QPixmap> icons;
    std::vector<Device> devices, manual;
    QStringList dev_sig; bool dev_sig_none = true;
    QStringList dev_cheap; bool dev_cheap_none = true; double dev_full_t = 0;
    QStringList sources;
    CancelP cancel = std::make_shared<std::atomic<bool>>(false);
    bool busy = false, polling = false, poll_loop = false, quiet = false;
    QString cur; std::vector<QString> hist{QString()}; int hidx = 0;
    QStringList roots; std::vector<Entry> entries, view;
    QString sort_key = S("name"); bool sort_rev = false; bool search_mode = false;
    int load_gen = 0; bool auto_enter = true; QString sel_after; bool has_sel_after = false;
    QString clip_mode; QStringList clip_paths;
    Profile profile;
    QSet<QString> verified;
    QTimer *pop_job = nullptr;
    std::vector<Entry> drag_ents; int drop_row = -1;
    QString cur_page = S("transfer");
    std::vector<ConvP> conv_items;
    Tools conv_tools;
    QString conv_out_dir;
    std::vector<std::pair<QString, QString>> logs;
    bool frameless = true;
    bool first_paint_logged = false;
    // テスト用 (WALKMAN_TEST_SCRIPT)
    bool testing = false; std::map<QString, std::deque<QString>> answers; QStringList dialogs_seen;

    // 部品
    HeadBar *head; QPushButton *theme_btn; QWidget *winbtns = nullptr;
    std::map<QString, QPushButton *> nav;
    QLabel *dev_dot, *dev_name, *usage_lbl; Bar *usage_bar;
    Combo *combo; QStackedWidget *pages; std::map<QString, int> page_idx;
    ElideLabel *status_lbl; Bar *bar; QPushButton *stop_btn;
    // 転送
    Switch *sw_audio, *sw_video, *sw_image, *sw_skip; Combo *cb_layout, *cb_order; ElideLabel *lay_hint;
    QListWidget *src_list; QLabel *src_empty; ElideLabel *summary; QPushButton *go_btn; QTextEdit *logbox;
    // ライブラリ
    QLabel *lib_summary; QPushButton *b_back, *b_fwd, *b_up; QFrame *crumbs; QBoxLayout *crumbs_l; QLineEdit *search;
    std::map<QString, QPushButton *> act; std::map<QString, QPushButton *> col_btns; std::map<QString, QString> col_text;
    LibModel *store; LibView *lv; QLabel *lib_empty; QLabel *sel_lbl;
    // 変換
    QWidget *conv_page; Group conv_notice; Combo *cb_conv_fmt, *cb_conv_br, *cb_conv_out; QWidget *conv_br_row; QFrame *conv_br_sep;
    ElideLabel *conv_out_sub; QPushButton *conv_pick_btn; Switch *sw_conv_lib, *sw_conv_queue; QLabel *conv_hint;
    QFrame *conv_card; QPushButton *conv_add_btn, *conv_clear_btn; QListWidget *conv_list; QLabel *conv_empty; QLabel *conv_summary; QPushButton *conv_btn;

    App();
    void post(std::function<void()> fn) { QMetaObject::invokeMethod(this, [fn] { fn(); }, Qt::QueuedConnection); }

    // ---------------------------------------------------------------- テーマ
    void apply_palette() {
        QPalette pal = QApplication::palette();
        auto set = [&](QPalette::ColorRole r, const char *k) { pal.setColor(QPalette::All, r, col(k)); };
        set(QPalette::Window, "bg"); set(QPalette::WindowText, "fg"); set(QPalette::Base, "card"); set(QPalette::AlternateBase, "card2");
        set(QPalette::Text, "fg"); set(QPalette::Button, "btn"); set(QPalette::ButtonText, "fg"); set(QPalette::Highlight, "acc");
        set(QPalette::HighlightedText, "acc_fg"); set(QPalette::ToolTipBase, "card2"); set(QPalette::ToolTipText, "fg"); set(QPalette::PlaceholderText, "mute");
        set(QPalette::Light, "btn_h"); set(QPalette::Midlight, "btn_h"); set(QPalette::Mid, "btn_bd"); set(QPalette::Dark, "frame"); set(QPalette::Shadow, "line");
        pal.setColor(QPalette::Disabled, QPalette::WindowText, col("dis")); pal.setColor(QPalette::Disabled, QPalette::Text, col("dis")); pal.setColor(QPalette::Disabled, QPalette::ButtonText, col("dis"));
        QApplication::setPalette(pal);
        qApp->setStyleSheet(make_qss(C));
    }
    void paint_theme_btn() {
        QString name = mode == S("dark") ? S("sun") : S("moon");
        theme_btn->setIcon(QIcon(themeIcon(name, C["icon"], devicePixelRatioF() > 1 ? devicePixelRatioF() : 2.0)));
        theme_btn->setIconSize(QSize(24, 24));
        theme_btn->setToolTip(mode == S("dark") ? S("ライトモードにする") : S("ダークモードにする"));
    }
    void set_theme(const QString &m, bool save = true) {
        // QSS を差し替えて全体を一度に描き直す
        setUpdatesEnabled(false);
        mode = m;
        C = theme_of(m);
        apply_palette();
        icons = type_icons();
        for (int i = 0; i < src_list->count(); i++) src_list->item(i)->setData(Qt::DecorationRole, QVariant());
        for (auto &it : conv_items) it->w_img->setPixmap(icons[S("video")]);
        render_log();
        paint_theme_btn();
        paint_dev_card();
        setUpdatesEnabled(true);
        update();
        if (save) save_setting(S("theme"), jStr(m));
    }
    void toggle_theme() { set_theme(mode == S("dark") ? S("light") : S("dark")); }

    // ---------------------------------------------------------------- 設定項目 (枠・左の色帯・行ごとの区切り線)
    Group pref_group(const QString &title, const char *band) {
        Group g;
        auto *wrap = new QWidget;
        auto *wl = vbox(wrap);
        auto *t = new QWidget;
        auto *tl = hbox(t, 7);
        tl->setContentsMargins(0, 0, 0, 6);
        auto *sq = frame((S("wt-band-") + S(band)).toUtf8().constData());
        sq->setFixedSize(10, 10);
        tl->addWidget(sq, 0, Qt::AlignVCenter);
        tl->addWidget(label(title, {"wt-group"}));
        tl->addStretch(1);
        wl->addWidget(t);
        auto *box = frame("wt-card");
        auto *bl = hbox(box);
        bl->setContentsMargins(1, 1, 1, 1);
        auto *strip = frame((S("wt-band-") + S(band)).toUtf8().constData());
        strip->setFixedWidth(4);
        bl->addWidget(strip);
        auto *rowsw = new QWidget;
        auto *rl = vbox(rowsw);
        bl->addWidget(rowsw, 1);
        rl->addStretch(1);
        wl->addWidget(box, 1);
        g.wrap = wrap; g.rows = rl; g.card = box;
        return g;
    }
    Row pref_row(Group &g, const QString &title, const QString &sub) {
        Row r{};
        if (g.n) { r.sepBefore = hline("wt-sep"); g.rows->insertWidget(g.rows->count() - 1, r.sepBefore); }
        auto *row = new PrefRow;
        auto *lay = hbox(row);
        lay->setContentsMargins(12, 5, 12, 5);
        row->setMinimumHeight(36);
        auto *texts = new QWidget;
        auto *tl = vbox(texts);
        r.title = label(title, {"wt-rowtitle"});
        tl->addWidget(r.title);
        if (!sub.isNull()) { r.sub = label(sub, {"wt-rowsub"}); tl->addWidget(r.sub); }
        lay->addWidget(texts, 1, Qt::AlignVCenter);
        g.rows->insertWidget(g.rows->count() - 1, row);
        g.n++;
        r.row = row; r.lay = lay; r.texts = texts; r.tl = tl;
        return r;
    }
    Switch *pref_switch(Group &g, const QString &title, const QString &sub, bool active, std::function<void()> cmd = nullptr) {
        Row r = pref_row(g, title, sub);
        auto *sw = new Switch(active);
        r.lay->addSpacing(10);
        r.lay->addWidget(sw, 0, Qt::AlignVCenter);
        r.row->sw = sw;
        r.row->setCursor(Qt::PointingHandCursor);
        if (cmd) connect(sw, &QAbstractButton::toggled, this, [cmd](bool) { cmd(); });
        return sw;
    }
    Combo *pref_combo(Group &g, const QString &title, const QStringList &labels, const QString &current, int maxc) {
        Row r = pref_row(g, title, QString());
        auto *dd = new Combo(labels, maxc);
        dd->setCurrentIndex(std::max(0, (int)labels.indexOf(current)));
        r.lay->addSpacing(10);
        r.lay->addWidget(dd, 0, Qt::AlignVCenter);
        return dd;
    }
    QPushButton *button(const QString &text, std::function<void()> cmd, const QStringList &extra = {}) {
        auto *b = new QPushButton(text);
        setCls(b, QStringList{"wt-btn"} + extra);
        b->setFocusPolicy(Qt::TabFocus);
        b->setCursor(Qt::ArrowCursor);
        if (cmd) connect(b, &QPushButton::clicked, this, [cmd] { cmd(); });
        return b;
    }
    QWidget *gridGroups(Group &g1, Group &g2) {
        // GTK の column_homogeneous (5 列) と同じ幅: g1 = 2 列, g2 = 3 列, 間隔 12
        auto *w = new QWidget;
        auto *gl = new QGridLayout(w);
        gl->setContentsMargins(0, 12, 0, 0);
        gl->setHorizontalSpacing(12);
        gl->setVerticalSpacing(0);
        for (int i = 0; i < 5; i++) gl->setColumnStretch(i, 1);
        for (QWidget *x : {g1.wrap, g2.wrap}) { QSizePolicy sp = x->sizePolicy(); sp.setHorizontalPolicy(QSizePolicy::Ignored); x->setSizePolicy(sp); x->setMinimumWidth(0); }
        gl->addWidget(g1.wrap, 0, 0, 1, 2);
        gl->addWidget(g2.wrap, 0, 2, 1, 3);
        return w;
    }
    QWidget *listCardPlaceholder(QWidget *list, QLabel *ph) {
        auto *ov = new QWidget;
        auto *g = new QGridLayout(ov);
        g->setContentsMargins(0, 0, 0, 0);
        g->addWidget(list, 0, 0);
        g->addWidget(ph, 0, 0, Qt::AlignCenter);
        ph->setAttribute(Qt::WA_TransparentForMouseEvents);
        ph->setAlignment(Qt::AlignCenter);
        return ov;
    }

    // ---------------------------------------------------------------- 画面
    void build();
    QWidget *build_transfer();
    QWidget *build_library();
    QWidget *build_convert();

    void show_page(const QString &key) {
        pages->setCurrentIndex(page_idx[key]);
        static const std::map<QString, QString> T = {{"transfer", "PC から Walkman へ転送"}, {"library", "Walkman のライブラリ"}, {"convert", "動画から音声を取り出す"}};
        auto it = T.find(key);
        head->title->setText(it == T.end() ? S(APP_NAME) : it->second);
        for (auto &kv : nav) { if (kv.first == key) addCls(kv.second, S("active")); else delCls(kv.second, S("active")); }
        cur_page = key;
    }
    void log(const QString &msg, const QString &tag = QString()) {
        logs.push_back({msg, tag});
        append_log(msg, tag);
    }
    void append_log(const QString &msg, const QString &tag) {
        QTextCursor c(logbox->document());
        c.movePosition(QTextCursor::End);
        QTextCharFormat f;
        f.setForeground(tag == S("err") ? col("err") : tag == S("ok") ? col("ok") : col("mute"));
        c.insertText(msg + S("\n"), f);
        logbox->verticalScrollBar()->setValue(logbox->verticalScrollBar()->maximum());
    }
    void render_log() {
        logbox->clear();
        for (auto &l : logs) append_log(l.first, l.second);
    }
    QString log_text() { QString s; for (auto &l : logs) s += l.first + S("\n"); return s; }
    void set_status(const QString &t) { status_lbl->setText(t); }
    void set_progress(double done, double total, const QString &text) {
        bar->setFraction(std::min(std::max(done / std::max(total, 1.0), 0.0), 1.0));
        set_status(text);
    }
    void begin(const QString &text) {
        busy = true;
        cancel->store(false);
        bar->setFraction(0);
        set_status(text);
        stop_btn->setEnabled(true);
        go_btn->setEnabled(false);
        conv_btn->setEnabled(false);
        update_actions();
    }
    void end(const QString &text) {
        busy = false;
        stop_btn->setEnabled(false);
        go_btn->setEnabled(true);
        conv_btn->setEnabled(conv_tools.ok());
        set_status(text);
        update_actions();
    }

    // ---------------------------------------------------------------- ダイアログ (テーマに合わせた自前描画。結果を待って返す)
    bool test_answer(const QString &type, QString *val) {
        if (!testing) return false;
        auto &q = answers[type];
        if (q.empty()) { *val = QString(); return true; }
        *val = q.front(); q.pop_front();
        return true;
    }
    QDialog *modal(const QString &title, QBoxLayout **body) {
        auto *dlg = new QDialog(this);
        dlg->setWindowTitle(title);
        setCls(dlg, {"wt-dialog"});
        dlg->setModal(true);
        auto *l = vbox(dlg);
        l->setContentsMargins(20, 20, 20, 20);
        l->setSizeConstraint(QLayout::SetFixedSize);
        *body = l;
        return dlg;
    }
    QBoxLayout *dlg_buttons(QBoxLayout *body) {
        auto *row = new QWidget;
        auto *l = hbox(row, 8);
        l->addStretch(1);
        body->addWidget(row);
        return l;
    }
    QLabel *dlg_msg(const QString &msg, int maxChars) {
        auto *m = label(msg);
        m->setWordWrap(true);
        int w = 0;
        for (const QString &ln : msg.split(QLatin1Char('\n'))) w = std::max(w, m->fontMetrics().horizontalAdvance(ln));
        m->setFixedWidth(std::min(w + 2, (int)std::lround(maxChars * g_cw * 1.9)));
        return m;
    }
    int exec_shot(QDialog *dlg, const QString &shot) {
        if (!shot.isEmpty()) {
            dlg->show();
            QApplication::processEvents();
            QTimer::singleShot(150, dlg, [dlg, shot] { dlg->grab().save(shot); dlg->done(-5); });
        }
        return dlg->exec();
    }
    bool confirm(const QString &title, const QString &msg, const QString &ok = S("OK"), bool danger = false) {
        dialogs_seen << title;
        QString ans; QString shot;
        if (test_answer(S("confirm"), &ans)) {
            if (ans.startsWith(S("shot:"))) { shot = ans.mid(5).section(QLatin1Char('|'), 0, 0); ans = ans.section(QLatin1Char('|'), 1); }
            if (shot.isEmpty()) return ans == S("yes");
        }
        QBoxLayout *body;
        QDialog *dlg = modal(title, &body);
        body->addWidget(label(title, {"wt-dlgtitle"}));
        body->addSpacing(8);
        body->addWidget(dlg_msg(msg, 62));
        body->addSpacing(16);
        auto *row = dlg_buttons(body);
        auto *b_no = button(S("キャンセル"), [dlg] { dlg->reject(); });
        auto *b_ok = button(ok, [dlg] { dlg->accept(); }, {danger ? S("wt-danger") : S("wt-accent")});
        row->addWidget(b_no); row->addWidget(b_ok);
        b_no->setAutoDefault(danger); b_ok->setAutoDefault(!danger);
        (danger ? b_no : b_ok)->setDefault(true);      // 危険な操作の Enter は「キャンセル」
        (danger ? b_no : b_ok)->setFocus();
        int r = exec_shot(dlg, shot);
        dlg->deleteLater();
        if (!shot.isEmpty()) return ans == S("yes");
        return r == QDialog::Accepted;
    }
    void info(const QString &title, const QString &msg) {
        dialogs_seen << title + S(": ") + msg;
        QString ans;
        if (test_answer(S("info"), &ans)) {
            if (!ans.startsWith(S("shot:"))) return;
        }
        QBoxLayout *body;
        QDialog *dlg = modal(title, &body);
        body->addWidget(label(title, {"wt-dlgtitle"}));
        body->addSpacing(8);
        body->addWidget(dlg_msg(msg, 66));
        body->addSpacing(16);
        auto *row = dlg_buttons(body);
        auto *b = button(S("閉じる"), [dlg] { dlg->accept(); }, {"wt-accent"});
        b->setDefault(true);
        row->addWidget(b);
        b->setFocus();
        exec_shot(dlg, ans.startsWith(S("shot:")) ? ans.mid(5) : QString());
        dlg->deleteLater();
    }
    QString ask_text(const QString &title, const QString &prompt, const QString &initial = QString(), bool select_stem = false) {
        dialogs_seen << title;
        QString ans;
        QString shot;
        if (test_answer(S("text"), &ans)) {
            if (ans.startsWith(S("shot:"))) { shot = ans.mid(5).section(QLatin1Char('|'), 0, 0); ans = ans.section(QLatin1Char('|'), 1); }
            if (shot.isEmpty()) return pystrip(ans);
        }
        QBoxLayout *body;
        QDialog *dlg = modal(title, &body);
        body->addWidget(label(title, {"wt-dlgtitle"}));
        body->addSpacing(6);
        body->addWidget(label(prompt, {"wt-mute"}));
        body->addSpacing(8);
        auto *ent = new QLineEdit(initial);
        setCls(ent, {"wt-entry"});
        ent->setMinimumWidth((int)std::lround(46 * g_cw) + 16);
        body->addWidget(ent);
        body->addSpacing(16);
        auto *row = dlg_buttons(body);
        row->addWidget(button(S("キャンセル"), [dlg] { dlg->reject(); }));
        auto *ok = button(S("OK"), [dlg] { dlg->accept(); }, {"wt-accent"});
        ok->setDefault(true);
        row->addWidget(ok);
        connect(ent, &QLineEdit::returnPressed, dlg, &QDialog::accept);
        int end = select_stem ? pstem(initial).size() : initial.size();
        ent->setFocus();
        QTimer::singleShot(0, ent, [ent, end] { ent->setSelection(0, end); });
        ent->setSelection(0, end);
        if (!shot.isEmpty()) {
            dlg->show(); QApplication::processEvents(); ent->setSelection(0, end);
            QTimer::singleShot(150, dlg, [dlg, shot, ent] { std::printf("SELECTION %d %d\n", ent->selectionStart(), ent->selectionStart() + (int)ent->selectedText().size()); fflush(stdout); dlg->grab().save(shot); dlg->done(-5); });
            dlg->exec(); dlg->deleteLater();
            return pystrip(ans);
        }
        int r = dlg->exec();
        QString t = pystrip(ent->text());
        dlg->deleteLater();
        return r == QDialog::Accepted && !t.isEmpty() ? t : QString();
    }
    QString ask_directory(const QString &title) {
        QString ans;
        if (test_answer(S("dir"), &ans)) return ans;
        return QFileDialog::getExistingDirectory(this, title);
    }
    QStringList ask_files(const QString &title, const QString &filter = QString()) {
        QString ans;
        if (test_answer(S("files"), &ans)) return ans.isEmpty() ? QStringList() : ans.split(QLatin1Char('|'));
        return QFileDialog::getOpenFileNames(this, title, QString(), filter);
    }

    // ---------------------------------------------------------------- デバイス
    Device *current_device() {
        int i = combo->currentIndex();
        return (i >= 0 && i < (int)devices.size()) ? &devices[i] : nullptr;
    }
    void set_combo(const QStringList &labels, int idx) {
        quiet = true;
        combo->clear();
        combo->addItems(labels);
        combo->setCurrentIndex(idx);
        combo->updateGeometry();
        quiet = false;
    }
    bool device_ok() {
        // Walkmanと確認できないデバイスへの書き込み/削除は、1回確認する
        Device *dev = current_device();
        if (!dev) return false;
        if (dev->trusted() || verified.contains(dev->path)) return true;
        if (confirm(S("Walkman と確認できません"),
                    S("「") + dev->name + S("」には DevIcon.fil / capability_00.xml が無く、名前からも Walkman と判断できません。\n"
                    "別のUSBメモリやスマホの可能性があります。このデバイスに書き込み・削除を行いますか？"), S("続行する"), true)) {
            verified.insert(dev->path);
            return true;
        }
        return false;
    }
    void force_refresh() { dev_sig_none = true; poll_devices(true, true); }
    void poll_devices(bool once = false, bool force = false) {
        // 機器への問い合わせは、抜き差しを検知したとき・手動の再検出・30秒ごとだけ。それ以外の3秒ごとの確認は gvfs の一覧と /proc/mounts だけ
        if (!polling) {
            polling = true;
            QStringList cheap = dev_cheap; bool cheapNone = dev_cheap_none; double full_t = dev_full_t;
            std::thread([this, force, cheap, cheapNone, full_t] {
                low_priority();
                QStringList sig = device_signature();
                double now = monotonic();
                if (!force && !cheapNone && sig == cheap && now - full_t < 30) { post([this] { polling = false; }); return; }
                tlog(S("デバイス検出 開始"));
                auto devs = detect_devices(force);
                tlog(QString::asprintf("デバイス検出 完了 (%d 台)", (int)devs.size()));
                post([this, devs, sig, now] { dev_cheap = sig; dev_cheap_none = false; dev_full_t = now; apply_devices(devs); });
            }).detach();
        }
        if (!once && !poll_loop) {
            poll_loop = true;
            auto *t = new QTimer(this);
            connect(t, &QTimer::timeout, this, [this] { poll_devices(true); });
            t->start(3000);
        }
    }
    void apply_devices(const std::vector<Device> &detected) {
        polling = false;
        QSet<QString> known; for (auto &d : detected) known.insert(d.path);
        std::vector<Device> devs = detected;
        for (auto &m : manual) if (!known.contains(m.path)) devs.push_back(m);
        QStringList sig; for (auto &d : devs) sig << d.kind + QChar(1) + d.path + QChar(1) + QString::number(d.level);
        if (!dev_sig_none && sig == dev_sig) return;
        dev_sig = sig; dev_sig_none = false;
        Device *cur0 = current_device();
        bool hadCur = cur0 != nullptr;
        QString cur_path = hadCur ? cur0->path : QString(); int cur_level = hadCur ? cur0->level : -1;
        devices = devs;
        int idx = -1;
        for (int i = 0; i < (int)devs.size(); i++) if (hadCur && devs[i].path == cur_path) { idx = i; break; }
        if (idx < 0 && !devs.empty()) {      // 未確認(level 0)のデバイスは自動選択しない
            int best = 0;
            for (int i = 1; i < (int)devs.size(); i++) if (devs[i].score() > devs[best].score()) best = i;
            if (devs[best].level >= 1 || devs[best].manual) idx = best;
        }
        QStringList labels; for (auto &d : devs) labels << d.str();
        set_combo(labels, idx);
        QString new_path = idx >= 0 ? devs[idx].path : QString();
        if (new_path != cur_path || (hadCur && idx >= 0 && devs[idx].level != cur_level) || (idx >= 0) != hadCur) on_device_changed();
        else if (idx < 0) paint_dev_card();
    }
    void choose_dest() {
        QString d = ask_directory(S("Walkman のストレージ(ルート)フォルダを選択"));
        if (d.isEmpty()) return;
        d = normPath(d);
        Device dev(pname(d).isEmpty() ? d : pname(d), d, S("msc"), true);
        dev.probe(true);
        manual.push_back(dev);
        dev_sig_none = true;
        devices.push_back(dev);
        QStringList labels; for (auto &x : devices) labels << x.str();
        set_combo(labels, (int)devices.size() - 1);
        on_device_changed();
    }
    void dot(const QString &text, const QString &cls) { dev_dot->setText(text); setCls(dev_dot, {"wt-dot", cls}); dev_dot->style()->unpolish(dev_dot); dev_dot->style()->polish(dev_dot); }
    void paint_dev_card() {
        Device *dev = current_device();
        if (!dev) {
            int n = (int)devices.size();
            dot(n ? S("● 未選択") : S("● 未接続"), S("wt-mute"));
            dev_name->setText(!n ? S("MTP接続の場合はファイルマネージャでWalkmanを一度開いてください")
                                 : QString::asprintf("Walkman と確認できたデバイスがありません。上の一覧から選んでください(%d台)", n));
            usage_bar->setFraction(0);
            usage_lbl->setText(QString());
            return;
        }
        if (dev->manual) dot(S("● 手動指定"), S("wt-acc"));
        else if (dev->level == 2) dot(S("● Walkman 確認済み"), S("wt-ok"));
        else if (dev->level == 1) dot(S("● Walkman と推定"), S("wt-warn"));
        else dot(S("● 未確認のデバイス"), S("wt-dangerfg"));
        QString extra = !dev->markers.isEmpty() ? dev->markers.join(S(", ")) : (dev->level < 2 ? S("DevIcon.fil / capability_00.xml なし") : QString());
        dev_name->setText(pystrip(dev->name + S("\n") + extra));
    }
    void on_device_changed() {
        Device *dev = current_device();
        paint_dev_card();
        cur.clear(); hist = {QString()}; hidx = 0;
        roots.clear(); entries.clear();
        auto_enter = true;
        search_mode = false;
        set_query(QString());
        if (dev) { profile = pick_profile(dev->name); read_usage(dev->path); }
        else { usage_bar->setFraction(0); usage_lbl->setText(QString()); }
        reload();
    }
    void read_usage(const QString &path) {
        std::thread([this, path] {
            struct statvfs s;
            if (statvfs(fsenc(path).constData(), &s) == 0 && s.f_blocks > 0) {
                double total = (double)s.f_frsize * s.f_blocks, freeb = (double)s.f_frsize * s.f_bavail, used = (double)s.f_frsize * (s.f_blocks - s.f_bfree);
                QString t = S("空き ") + fmt_size(freeb) + S(" / ") + fmt_size(total);
                post([this, used, total, t] { show_usage(used / total * 100, t); });
            } else post([this] { show_usage(0, S("容量情報なし")); });
        }).detach();
    }
    void show_usage(double pct, const QString &text) { usage_bar->setFraction(std::max(0.0, std::min(pct / 100.0, 1.0))); usage_lbl->setText(text); }
    void refresh_usage() { if (Device *d = current_device()) read_usage(d->path); }

    // ---------------------------------------------------------------- 転送ページ
    QSet<QString> kinds() {
        QSet<QString> k;
        if (sw_audio->isChecked()) { k.insert(S("audio")); k.insert(S("lyric")); }
        if (sw_video->isChecked()) k.insert(S("video"));
        if (sw_image->isChecked()) k.insert(S("image"));
        return k;
    }
    void update_summary() {
        if (sources.isEmpty()) { src_empty->setVisible(true); summary->setText(QString()); return; }
        src_empty->setVisible(false);
        auto items = collect(sources, kinds());
        qint64 tot = 0; for (auto &it : items) { St s = pstat(it.src); if (s.ok) tot += s.size; }
        summary->setText(QString::asprintf("%d 件  ·  ", (int)items.size()) + fmt_size(tot));
    }
    void add_src(const QStringList &paths) {
        for (const QString &p : paths) {
            if (p.isEmpty() || sources.contains(p)) continue;
            sources << p;
            auto *it = new QListWidgetItem;
            it->setData(Qt::UserRole, p);
            it->setSizeHint(QSize(10, 31));
            src_list->addItem(it);
        }
        update_summary();
    }
    void add_folder() { QString d = ask_directory(S("転送するフォルダを選択")); if (!d.isEmpty()) add_src({d}); }
    void add_files() { add_src(ask_files(S("転送するファイルを選択"))); }
    void remove_src() {
        for (QListWidgetItem *it : src_list->selectedItems()) { sources.removeAll(it->data(Qt::UserRole).toString()); delete it; }
        update_summary();
    }
    void clear_src() { src_list->clear(); sources.clear(); update_summary(); }
    QString layout_key() { int i = cb_layout->currentIndex(); return i >= 0 && i < LAYOUTS.size() ? LAYOUTS[i] : S("tags"); }
    QString order_key() { int i = cb_order->currentIndex(); return i >= 0 && i < ARTIST_KEYS.size() ? ARTIST_KEYS[i] : S("artist"); }
    void on_layout_changed(bool save = true) {
        QString lay = layout_key(), od = order_key();
        if (lay == S("tags")) {
            cb_order->setEnabled(true);
            lay_hint->setText(S("保存先: MUSIC/<") + artist_label(od) + S(">/<アルバム名>/<ファイル名>   (タグが無い場合: MUSIC/") + S(UNKNOWN_ARTIST) + S("/") + S(UNKNOWN_ALBUM) + S("/<ファイル名>)"));
        } else {
            cb_order->setEnabled(false);
            lay_hint->setText(lay == S("keep") ? S("保存先: MUSIC/<元のフォルダ構造>/<ファイル名>") : S("保存先: MUSIC/<ファイル名>"));
        }
        if (save) { save_setting(S("layout"), jStr(lay)); save_setting(S("artist_tag"), jStr(od)); }
    }
    void start_transfer();
    void transfer_done(int ok, int sk, int nfail, bool cancelled) {
        QString msg = QString::asprintf("%s: 成功 %d / スキップ %d / 失敗 %d", cancelled ? "中止" : "完了", ok, sk, nfail);
        log(msg, nfail ? S("err") : S("ok"));
        end(msg);
        if (!cancelled) bar->setFraction(1.0);
        reload();
        refresh_usage();
    }

    // ---------------------------------------------------------------- 変換ページ
    QString conv_fmt() { int i = cb_conv_fmt->currentIndex(); return i >= 0 && i < CONVERT_FORMATS.size() ? CONVERT_FORMATS[i] : S("mp3"); }
    int conv_bitrate() { int i = cb_conv_br->currentIndex(); return i >= 0 && i < (int)CONVERT_BITRATES.size() ? CONVERT_BITRATES[i] : CONVERT_DEFAULT_BITRATE; }
    void on_conv_fmt_changed(bool save = true) {
        QString fmt = conv_fmt();
        bool lossy = fmt == S("mp3") || fmt == S("aac");
        conv_br_row->setVisible(lossy);
        if (conv_br_sep) conv_br_sep->setVisible(lossy);
        conv_hint->setText(fmt == S("mp3") ? S("MP3 (libmp3lame) に変換します。Walkman でそのまま再生できます。タイトルなどの情報は引き継ぎます。")
                         : fmt == S("aac") ? S("AAC (.m4a) に変換します。Walkman でそのまま再生できます。タイトルなどの情報は引き継ぎます。")
                         : fmt == S("wav") ? S("WAV (16 bit / 44.1 kHz・無圧縮) に変換します。ファイルは大きくなります。")
                         : S("元の音声を再エンコードせずにそのまま取り出します(劣化なし・高速)。保存形式はコーデックで決まります"
                             "(AAC→.m4a / MP3→.mp3 / Opus→.opus / Vorbis→.ogg / FLAC→.flac / その他→.mka)。※ Walkman で再生できない場合があります。"));
        if (save) { save_setting(S("convert_format"), jStr(fmt)); save_setting(S("convert_bitrate"), jInt(conv_bitrate())); }
    }
    QString conv_out_mode() { return cb_conv_out->currentIndex() == 1 ? S("dir") : S("same"); }
    void on_conv_out_changed(bool save = true) {
        if (conv_out_mode() == S("dir") && conv_out_dir.isEmpty()) {
            if (save) {
                QString d = ask_directory(S("音声の保存先フォルダを選択"));
                if (!d.isEmpty()) { conv_out_dir = d; save_setting(S("convert_out_dir"), jStr(d)); }
            }
            if (conv_out_dir.isEmpty()) { cb_conv_out->setCurrentIndex(0); return; }
        }
        bool dirmode = conv_out_mode() == S("dir");
        conv_out_sub->setText(dirmode ? conv_out_dir : S("動画ファイルと同じ場所に保存"));
        conv_out_sub->setToolTip(dirmode ? conv_out_dir : QString());
        if (save) save_setting(S("convert_out_mode"), jStr(conv_out_mode()));
    }
    void choose_conv_dir() {
        QString d = ask_directory(S("音声の保存先フォルダを選択"));
        if (d.isEmpty()) return;
        conv_out_dir = d;
        save_setting(S("convert_out_dir"), jStr(d));
        if (cb_conv_out->currentIndex() != 1) cb_conv_out->setCurrentIndex(1);    // → on_conv_out_changed で保存
        else on_conv_out_changed();
    }
    QString video_filter() {
        QStringList pat; for (const QString &e : CONVERT_IN_EXT) pat << S("*") + e << S("*") + e.toUpper();
        return S("動画ファイル (") + pat.join(S(" ")) + S(");;すべてのファイル (*)");
    }
    void add_conv_files() { add_conv(ask_files(S("変換する動画ファイルを選択"), video_filter())); }
    void conv_drop(const QList<QUrl> &urls) {
        QStringList paths;
        for (const QUrl &u : urls) {
            QString p = u.toLocalFile();
            if (p.isEmpty()) continue;
            if (isDir(p)) {        // フォルダは中の動画だけ
                std::function<void(const QString &)> walk = [&](const QString &d) {
                    int err; auto ents = readDir(d, &err);
                    QStringList dirs, files;
                    for (auto &e : ents) { QString x = pjoin(d, e.name); if (isDir(x)) dirs << e.name; else files << e.name; }
                    std::stable_sort(files.begin(), files.end(), [](const QString &a, const QString &b) { return natCmp(natkey(a), natkey(b)) < 0; });
                    for (const QString &f : files) if (CONVERT_IN_EXT.contains(psuffix(f).toLower())) paths << pjoin(d, f);
                    for (const QString &x : dirs) { QString dp = pjoin(d, x); if (!isLink(dp)) walk(dp); }
                };
                walk(normPath(p));
            } else paths << p;
        }
        add_conv(paths);
    }
    void add_conv(const QStringList &paths) {
        QSet<QString> have; for (auto &it : conv_items) have.insert(it->path);
        for (const QString &p : paths) {
            if (p.isEmpty() || have.contains(p) || !isFile(p)) continue;
            have.insert(p);
            auto it = std::make_shared<ConvItem>();
            it->path = p;
            conv_items.push_back(it);
            conv_row(it);
            if (conv_tools.ok()) probe_media_async(p, conv_tools, this, [this, it](MediaInfo i) { probed(it, i); });
            else QTimer::singleShot(0, this, [this, it] { probed(it, MediaInfo()); });
        }
        update_conv_summary();
    }
    void probed(ConvP it, MediaInfo info) {
        it->info = std::make_shared<MediaInfo>(info);
        it->w_dur->setText(conv_tools.ok() ? fmt_duration(info.duration, info.has_dur) : S("--:--"));
        if (conv_tools.ok() && it->state == S("wait") && !info.audio_tracks) {
            if (info.has_error) conv_state(it, S("fail"), info.error);
            else conv_state(it, S("skip"), S("音声トラックがありません"));
        }
        update_conv_summary();
    }
    void conv_row(ConvP it) {
        auto *box = new QWidget;
        auto *l = hbox(box);
        box->setFixedHeight(35);
        auto *img = new QLabel; img->setPixmap(icons[S("video")]); img->setFixedSize(18, 18);
        l->addSpacing(10); l->addWidget(img); l->addSpacing(8);
        auto *name = new ElideLabel(pname(it->path), Qt::ElideMiddle);
        name->setToolTip(it->path);
        name->setAlignment(Qt::AlignVCenter | Qt::AlignLeft);
        l->addWidget(name, 1);
        auto *dur = label(S("…"), {"wt-mute"}); dur->setFixedWidth(64);
        l->addWidget(dur);
        auto *st = new ElideLabel(S("待機"), Qt::ElideRight, {"wt-mute"}); st->setFixedWidth(104);
        st->setAlignment(Qt::AlignVCenter | Qt::AlignLeft);
        l->addWidget(st);
        auto *rm = button(S("✕"), [this, it] { remove_conv(it); }, {"wt-tool"});
        rm->setToolTip(S("一覧から外す"));
        rm->setFixedSize(30, 30);
        l->addWidget(rm, 0, Qt::AlignVCenter);
        l->addSpacing(8);
        auto *row = new QListWidgetItem;
        row->setSizeHint(QSize(10, 35));
        row->setFlags(Qt::ItemIsEnabled);
        conv_list->addItem(row);
        conv_list->setItemWidget(row, box);
        it->row = row; it->roww = box; it->w_img = img; it->w_dur = dur; it->w_st = st; it->w_rm = rm; it->w_name = name;
    }
    void conv_state(ConvP it, const QString &state, const QString &msg = QString(), int pct = -1) {
        it->state = state;
        static const std::map<QString, std::pair<QString, QString>> T = {{"wait", {"待機", "wt-mute"}}, {"run", {"変換中", "wt-acc"}},
            {"ok", {"完了", "wt-ok"}}, {"fail", {"失敗", "wt-dangerfg"}}, {"skip", {"スキップ", "wt-warn"}}};
        auto t = T.at(state);
        QString text = t.first;
        if (state == S("run") && pct >= 0) text = QString::asprintf("変換中 %d%%", pct);
        it->w_st->setText(text);
        setCls(it->w_st, {t.second}); it->w_st->style()->unpolish(it->w_st); it->w_st->style()->polish(it->w_st);
        QString tip;
        if (state == S("fail")) tip = S("失敗の理由 (ffmpeg の出力):\n") + msg;
        else if (state == S("ok") && !it->out.isEmpty()) tip = S("保存先: ") + it->out;
        else if (state == S("skip")) tip = msg;
        it->w_st->setToolTip(tip);
        it->roww->setToolTip(tip);
        it->w_rm->setEnabled(state != S("run"));
    }
    void remove_conv(ConvP it) {
        if (it->state == S("run")) return;
        it->removed = true;
        conv_items.erase(std::remove(conv_items.begin(), conv_items.end(), it), conv_items.end());
        delete it->row;
        update_conv_summary();
    }
    void clear_conv() { auto copy = conv_items; for (auto &it : copy) remove_conv(it); }
    void update_conv_summary() {
        int n = (int)conv_items.size();
        conv_empty->setVisible(n == 0);
        if (!n) conv_summary->setText(QString());
        else {
            double sum = 0; bool any = false; int done = 0;
            for (auto &it : conv_items) { if (it->info && it->info->has_dur && it->info->duration) { sum += it->info->duration; any = true; } if (it->state == S("ok")) done++; }
            conv_summary->setText(QString::asprintf("%d 件", n) + (any ? S("  ·  合計 ") + fmt_duration(sum, true) : QString()) + (done ? QString::asprintf("  ·  完了 %d", done) : QString()));
        }
        conv_btn->setEnabled(conv_tools.ok() && !busy);
    }
    QString conv_library_dest(QString *why) {
        // 変換後にコピーするライブラリのフォルダ(ライブラリページの「PCから追加」と同じ先)
        Device *dev = current_device();
        if (!dev) { *why = S("デバイスが選択されていないため、ライブラリには追加しません"); return QString(); }
        if (!cur.isEmpty() && !search_mode && isInside(cur, dev->path)) return cur;
        Profile pr = pick_profile(dev->name);
        return find_dir_ci(dev->path, pr.music_dir.isEmpty() ? S("MUSIC") : pr.music_dir);
    }
    struct ConvJob { std::vector<ConvP> todo; size_t i = 0; std::vector<QString> outs; int ok = 0, sk = 0, fl = 0; QString lib_dest; bool to_queue; QString fmt; int br; QString out_dir; double last = 0; };
    void start_convert() {
        if (busy || !conv_tools.ok()) return;
        auto job = std::make_shared<ConvJob>();
        for (auto &it : conv_items) if (it->state == S("wait") || it->state == S("fail")) job->todo.push_back(it);
        if (job->todo.empty()) { info(S(APP_NAME), S("変換する動画がありません。「＋ ファイル追加」かドラッグ&ドロップで追加してください。")); return; }
        job->fmt = conv_fmt(); job->br = conv_bitrate();
        job->out_dir = conv_out_mode() == S("dir") ? conv_out_dir : QString();
        if (sw_conv_lib->isChecked()) {
            QString why;
            job->lib_dest = conv_library_dest(&why);
            if (!why.isEmpty()) log(why);
            else if (!device_ok()) { job->lib_dest.clear(); log(S("ライブラリへの追加は取りやめました")); }
        }
        job->to_queue = sw_conv_queue->isChecked();
        QString lab = convert_label(job->fmt) + ((job->fmt == S("mp3") || job->fmt == S("aac")) ? QString::asprintf(" %d kbps", job->br) : QString());
        log(QString::asprintf("変換開始: %d 件 → ", (int)job->todo.size()) + lab + (job->out_dir.isEmpty() ? QString() : S(" / 保存先 ") + job->out_dir));
        begin(S("変換中…"));
        conv_btn->setEnabled(false);
        conv_next(job);
    }
    void conv_next(std::shared_ptr<ConvJob> job) {
        CancelP cn = cancel;
        size_t n = job->todo.size();
        while (job->i < n) {
            if (cn->load()) break;
            ConvP it = job->todo[job->i];
            if (it->removed) { job->i++; continue; }
            conv_state(it, S("run"), QString(), 0);
            job->last = 0;
            size_t i = job->i;
            extract_audio_async(it->path, job->fmt, job->br, job->out_dir, conv_tools, it->info, cn, this,
                [this, job, it, i, n](bool hasFrac, double frac, double sec) {
                    double now = monotonic();
                    if (now - job->last < 0.1 && !(hasFrac && frac == 1.0)) return;
                    job->last = now;
                    conv_progress(it, hasFrac, frac, sec, (int)i, (int)n);
                },
                [this, job, it](ExtractResult r) {
                    it->out = r.out;
                    if (r.state == S("ok")) { job->ok++; job->outs.push_back(r.out); conv_state(it, S("ok")); log(S("完了: ") + pname(it->path) + S(" → ") + r.out); }
                    else if (r.state == S("skip")) { job->sk++; conv_state(it, S("skip"), r.msg); log(S("スキップ: ") + pname(it->path) + S("  ") + r.msg); }
                    else if (r.state == S("cancel")) conv_state(it, S("wait"));
                    else {
                        job->fl++; conv_state(it, S("fail"), r.msg);
                        QStringList ls = pysplitlines(r.msg);
                        log(S("失敗: ") + pname(it->path) + S("  ") + (ls.isEmpty() ? QString() : ls.last()), S("err"));
                    }
                    job->i++;
                    conv_next(job);
                });
            return;
        }
        // ライブラリへの追加 (裏のスレッドでコピー)
        if (!job->lib_dest.isEmpty() && !job->outs.empty() && !cn->load()) {
            set_status(S("ライブラリに追加中…"));
            std::thread([this, job, cn] {
                int added = 0; std::vector<std::pair<QString, QString>> errs;
                int total = (int)job->outs.size();
                for (int j = 1; j <= total; j++) {
                    if (cn->load()) break;
                    const QString &src = job->outs[j - 1];
                    QString dst = pjoin(job->lib_dest, safe_name(pname(src)));
                    try {
                        St s = pstat(src);
                        if (!s.ok) throw OSErr{oserr(s.err, src), s.err};
                        St d = pstat(dst);
                        if (!(d.ok && d.size == s.size)) copy_file(src, dst, nullptr, cn.get());
                        added++;
                    } catch (Interrupted &) { break; }
                    catch (OSErr &e) { errs.push_back({src, e.msg}); }
                    QString t = QString::asprintf("ライブラリに追加中… %d/%d  ", j, total) + pname(src);
                    post([this, j, total, t] { set_progress(j, total, t); });
                }
                post([this, job, added, errs, cn] { conv_done(job, cn->load(), added, errs); });
            }).detach();
        } else conv_done(job, cn->load(), 0, {});
    }
    void conv_progress(ConvP it, bool hasFrac, double frac, double sec, int i, int n) {
        if (!hasFrac) {
            conv_state(it, S("run"));
            set_status(QString::asprintf("変換中 %d/%d  ", i + 1, n) + pname(it->path) + S("  (") + fmt_duration(sec, true) + S(")"));
            bar->pulse();
            return;
        }
        int pct = (int)(frac * 100);
        conv_state(it, S("run"), QString(), pct);
        bool hd = it->info && it->info->has_dur;
        set_progress(i + frac, n, QString::asprintf("変換中 %d/%d  ", i + 1, n) + pname(it->path) + QString::asprintf("  %d%%", pct) +
                     S("  (") + fmt_duration(sec, true) + S(" / ") + fmt_duration(hd ? it->info->duration : 0, hd) + S(")"));
    }
    void conv_done(std::shared_ptr<ConvJob> job, bool cancelled, int added, const std::vector<std::pair<QString, QString>> &errs) {
        for (auto &e : errs) log(S("失敗: ライブラリへの追加 ") + pname(e.first) + S("  ") + e.second, S("err"));
        QString msg = QString::asprintf("%s: 成功 %d / スキップ %d / 失敗 %d", cancelled ? "中止" : "変換完了", job->ok, job->sk, job->fl);
        bool lib = !job->lib_dest.isEmpty();
        if (lib && added) msg += QString::asprintf("  ·  ライブラリに %d 件追加", added);
        log(msg + (lib && added ? S(" (") + job->lib_dest + S(")") : QString()), (job->fl || !errs.empty()) ? S("err") : S("ok"));
        end(msg);
        if (!cancelled) bar->setFraction(1.0);
        if (job->to_queue && !job->outs.empty()) { QStringList o; for (auto &x : job->outs) o << x; add_src(o); }
        if (lib && added) { reload(); refresh_usage(); }
        update_conv_summary();
    }

    // ---------------------------------------------------------------- ライブラリ: 表示
    void lib_msg(const QString &t) { lib_empty->setText(t); lib_empty->setVisible(!t.isEmpty()); }
    QPixmap icon_for(const Entry &e) { auto it = icons.find(e.kind()); return it == icons.end() ? icons[S("file")] : it->second; }
    QString query() { return search->text(); }
    void set_query(const QString &t) { quiet = true; search->setText(t); quiet = false; }
    QString filter_text() { return search_mode ? QString() : casefold(pystrip(query())); }
    std::vector<Entry> sorted_view() {
        std::vector<Entry> ents;
        QString q = filter_text();
        for (auto &e : entries) if (q.isEmpty() || casefold(e.name).contains(q)) ents.push_back(e);
        struct K { std::vector<NatPart> nk; const Entry *e; };
        auto sortv = [&](std::vector<Entry> v) {
            std::vector<K> ks; ks.reserve(v.size());
            for (auto &e : v) ks.push_back({natkey(e.disp), &e});
            QString k = sort_key; bool rev = sort_rev;
            auto less = [&](const K &a, const K &b) {
                int c = 0;
                if (k == S("size")) c = a.e->size < b.e->size ? -1 : a.e->size > b.e->size ? 1 : 0;
                else if (k == S("mtime")) c = a.e->mtime < b.e->mtime ? -1 : a.e->mtime > b.e->mtime ? 1 : 0;
                else if (k == S("type")) c = a.e->ext().compare(b.e->ext());
                if (!c) c = natCmp(a.nk, b.nk);
                return rev ? c > 0 : c < 0;
            };
            std::stable_sort(ks.begin(), ks.end(), less);
            std::vector<Entry> out; out.reserve(v.size());
            for (auto &x : ks) out.push_back(*x.e);
            return out;
        };
        std::vector<Entry> dirs, files;
        for (auto &e : ents) (e.is_dir ? dirs : files).push_back(e);
        std::vector<Entry> out = sortv(dirs);
        for (auto &e : sortv(files)) out.push_back(e);
        return out;
    }
    void set_sort(const QString &key) {
        if (sort_key == key) sort_rev = !sort_rev; else { sort_key = key; sort_rev = false; }
        render();
    }
    std::vector<Entry> sel_entries();
    void render();
    void render_crumbs();
    void update_actions();
    void navigate(const QString &path, bool push = true, const QString &select = QString()) {
        leave_search();
        if (push && hist[hidx] != path) { hist.resize(hidx + 1); hist.push_back(path); hidx++; }
        cur = path;
        reload(select);
    }
    void go_back() { if (hidx > 0) { hidx--; navigate(hist[hidx], false); } }
    void go_forward() { if (hidx < (int)hist.size() - 1) { hidx++; navigate(hist[hidx], false); } }
    void go_up() {
        if (cur.isEmpty()) return;
        bool inside = false; for (auto &r : roots) if (isInside(cur, r)) inside = true;
        if (roots.contains(cur) || !inside) navigate(QString()); else navigate(pparent(cur));
    }
    void reload(const QString &select = QString()) {
        load_gen++;
        int gen = load_gen;
        if (!select.isEmpty()) { sel_after = select; has_sel_after = true; }
        Device *dev = current_device();
        render_crumbs();
        if (!dev) {
            entries.clear();
            render();
            lib_msg(S("デバイスが選択されていません\n(Walkman が見つからない場合は上の一覧から選んでください)"));
            return;
        }
        lib_msg(S("読み込み中…"));
        update_actions();
        QString c = cur, dpath = dev->path; Profile pr = profile;
        std::thread([this, gen, c, dpath, pr] {
            QStringList rts; bool hasRoots = false; QString err;
            std::vector<Entry> ents;
            if (c.isEmpty()) {
                rts = library_roots(dpath, pr); hasRoots = true;
                for (auto &r : rts) { St s = pstat(r); ents.emplace_back(r, true, 0, s.ok ? s.mtime : 0); }
            } else ents = list_dir(c, &err);
            post([this, gen, ents, rts, hasRoots, err] { loaded(gen, ents, rts, hasRoots, err); });
        }).detach();
    }
    void loaded(int gen, const std::vector<Entry> &ents, const QStringList &rts, bool hasRoots, const QString &err) {
        if (gen != load_gen) return;
        if (hasRoots) {
            roots = rts;
            if (auto_enter && rts.size() == 1) { auto_enter = false; navigate(rts[0]); return; }
        }
        auto_enter = false;
        entries = ents;
        render_crumbs();
        if (!err.isEmpty()) lib_msg(S("フォルダを開けません\n") + err);
        else if (ents.empty()) lib_msg(cur.isEmpty() ? S("MUSIC などのフォルダが見つかりません") : S("このフォルダは空です"));
        else lib_msg(QString());
        render();
    }
    // 検索 (入力で絞り込み、Enter で配下を再帰検索、Esc で解除)
    void on_search_changed() {
        if (quiet || search_mode) return;
        pop_job->start(150);
    }
    void leave_search(bool reload_ = false) {
        if (search_mode) { search_mode = false; set_query(QString()); if (reload_) reload(); }
        else if (reload_ && !query().isEmpty()) { set_query(QString()); render(); }
    }
    void do_search() {
        QString q = pystrip(query());
        if (q.isEmpty()) { leave_search(true); return; }
        QStringList starts = !cur.isEmpty() ? QStringList{cur} : roots;
        if (starts.isEmpty()) return;
        pop_job->stop();
        load_gen++;
        int gen = load_gen;
        search_mode = true;
        render_crumbs();
        lib_msg(S("検索中…"));
        QString ql = casefold(q), c = cur;
        std::atomic<int> *genp = nullptr; (void)genp;
        std::thread([this, gen, starts, ql, c] {
            std::vector<Entry> out; const size_t limit = 2000;
            auto base_of = [&](const QString &p) -> QString {
                if (!c.isEmpty()) return c;
                for (auto &r : starts) if (isInside(p, r)) return pparent(r);
                return QString();
            };
            bool stop = false;
            std::function<void(const QString &)> walk = [&](const QString &dir) {
                if (stop) return;
                int err; auto ents = readDir(dir, &err);
                if (err) return;
                QStringList dirs, files;
                for (auto &e : ents) { St s = pstat(pjoin(dir, e.name)); if (s.ok && s.dir) dirs << e.name; else files << e.name; }
                QStringList kept; for (auto &d : dirs) if (!d.startsWith(QLatin1Char('.'))) kept << d;
                std::vector<std::pair<QString, bool>> all;
                for (auto &d : kept) all.push_back({d, true});
                for (auto &f : files) all.push_back({f, false});
                for (auto &nb : all) {
                    if (casefold(nb.first).contains(ql) && !nb.first.startsWith(QLatin1Char('.'))) {
                        QString p = pjoin(dir, nb.first);
                        St s = pstat(p);
                        if (!s.ok) continue;
                        out.emplace_back(p, nb.second, nb.second ? 0 : s.size, s.mtime, relTo(p, base_of(p)));
                        if (out.size() >= limit) break;
                    }
                }
                if (out.size() >= limit) { stop = true; return; }
                for (auto &d : kept) { QString p = pjoin(dir, d); if (!isLink(p)) walk(p); if (stop) return; }
            };
            for (auto &s : starts) { walk(s); if (stop) break; }
            bool trunc = out.size() >= limit;
            post([this, gen, out, trunc] { search_done(gen, out, trunc); });
        }).detach();
    }
    void search_done(int gen, const std::vector<Entry> &ents, bool truncated) {
        if (gen != load_gen || !search_mode) return;
        entries = ents;
        lib_msg(ents.empty() ? S("一致する項目がありません") : QString());
        render();
        if (truncated) set_status(S("検索結果が多いため先頭2000件のみ表示しています"));
    }
    void select_all();
    void open_selection() {
        auto ents = sel_entries();
        if (ents.size() != 1) return;
        const Entry e = ents[0];
        if (e.is_dir) navigate(e.path);
        else if (search_mode) navigate(pparent(e.path), true, e.path);
        else properties();
    }
    void set_clip(const QString &m) {
        auto ents = sel_entries();
        if (ents.empty() || cur.isEmpty()) return;
        clip_mode = m; clip_paths.clear();
        for (auto &e : ents) clip_paths << e.path;
        set_status(QString::asprintf("%d 個の項目を", (int)ents.size()) + (m == S("cut") ? S("切り取り") : S("コピー")) + S("しました(貼り付けで実行)"));
        render();
    }
    // ---- 右クリックメニュー / PCから追加メニュー
    struct MI { QString label; std::function<void()> cmd; bool enabled; bool sep; };
    void popup(const QPoint &global, const std::vector<MI> &spec) {
        auto *m = new QMenu(this);
        m->setAttribute(Qt::WA_DeleteOnClose);
        for (auto &it : spec) {
            if (it.sep) { m->addSeparator(); continue; }
            QAction *a = m->addAction(it.label);
            a->setEnabled(it.enabled);
            auto cmd = it.cmd;
            connect(a, &QAction::triggered, this, [this, cmd] { QTimer::singleShot(0, this, [cmd] { cmd(); }); });
        }
        if (testing) { last_menu.clear(); for (auto &it : spec) last_menu << (it.sep ? S("---") : it.label + (it.enabled ? QString() : S(" (無効)"))); }
        m->popup(global);
        menu = m;
    }
    QStringList last_menu; QPointer<QMenu> menu;
    std::vector<MI> menu_spec();
    void show_menu(const QPoint &viewportPos);
    void upload_menu() {
        QPushButton *b = act[S("upload")];
        popup(b->mapToGlobal(QPoint(0, b->height())), {{S("ファイルを追加…"), [this] { upload(S("files")); }, true, false},
                                                       {S("フォルダを追加…"), [this] { upload(S("folder")); }, true, false}});
    }
    // ---- ライブラリ: ファイル操作
    typedef std::function<JobRes(std::function<void(qint64)> bytes, std::function<void(int, int, QString)> step, CancelP cancel)> Work;
    void run_job(const QString &title, Work work, qint64 total_bytes = 0, const QString &select = QString()) {
        if (busy) return;
        begin(title);
        CancelP cn = cancel;
        std::thread([this, work, total_bytes, select, cn] {
            double t0 = monotonic(), last = t0; qint64 done = 0; qint64 total = std::max<qint64>(total_bytes, 1);
            auto bytes = [&](qint64 n) {
                if (!total_bytes) return;
                done += n;
                double now = monotonic();
                if (now - last >= 0.1 || done >= total) {
                    last = now;
                    double el = std::max(now - t0, 1e-6), sp = done / el, eta = sp > 0 ? (total - done) / sp : 0;
                    QString txt = fmt_size(done) + S(" / ") + fmt_size(total) + S("  ·  ") + fmt_size(sp) + S("/s  ·  残り ") + fmt_eta(eta);
                    qint64 d = done;
                    post([this, d, total, txt] { set_progress(d, total, txt); });
                }
            };
            auto step = [this](int i, int n, QString text) { post([this, i, n, text] { set_progress(i, n, text); }); };
            JobRes res;
            try { res = work(bytes, step, cn); }
            catch (Interrupted &) { res = {S("中止しました"), {}}; }
            catch (OSErr &e) { res = {S("エラー: ") + e.msg, {}}; }
            catch (std::exception &e) { res = {S("エラー: ") + S(e.what()), {}}; }
            post([this, res, select] { job_done(res, select); });
        }).detach();
    }
    void job_done(const JobRes &res, const QString &select) {
        for (auto &e : res.errs) log(S("失敗: ") + pname(e.first) + S("  ") + e.second, S("err"));
        log(res.msg, res.errs.empty() ? S("ok") : S("err"));
        end(res.msg);
        bar->setFraction(1.0);
        reload(select);
        refresh_usage();
    }
    void with_scan(const std::vector<Entry> &ents, std::function<void(std::vector<ScanRes>)> then) {
        // 配下のファイル数・サイズを裏で数えてから then(結果) を呼ぶ(MTPでも画面を固めない)
        set_status(S("確認中…"));
        std::thread([this, ents, then] {
            std::vector<ScanRes> res;
            for (auto &e : ents) { ScanRes r; r.e = e; walk_tree({e.path}, r.files, r.dirs); res.push_back(r); }
            post([then, res] { then(res); });
        }).detach();
    }
    void new_folder() {
        if (cur.isEmpty() || search_mode || busy || !device_ok()) return;
        QString name = ask_text(S("新しいフォルダ"), S("フォルダ名"), S("新しいフォルダ"));
        if (name.isEmpty()) return;
        QString dst = unique_path(pjoin(cur, safe_name(name)), true);
        run_job(S("フォルダを作成中…"), [dst](auto, auto, CancelP) -> JobRes {
            if (mkdir(fsenc(dst).constData(), 0777) != 0) { int e = errno; throw OSErr{oserr(e, dst), e}; }
            return {S("フォルダを作成しました: ") + pname(dst), {}};
        }, 0, dst);
    }
    void rename_sel() {
        auto ents = sel_entries();
        if (ents.size() != 1 || busy || !device_ok()) return;
        Entry e = ents[0];
        QString name = ask_text(S("名前の変更"), S("新しい名前"), e.name, !e.is_dir);
        if (name.isEmpty() || name == e.name) return;
        QString dst = pwithName(e.path, safe_name(name));
        if (exists(dst)) { info(S("名前を変更できません"), S("「") + pname(dst) + S("」は既に存在します。")); return; }
        run_job(S("名前を変更中…"), [e, dst](auto, auto, CancelP) -> JobRes {
            if (rename(fsenc(e.path).constData(), fsenc(dst).constData()) != 0) { int er = errno; throw OSErr{oserr2(er, e.path, dst), er}; }
            return {S("名前を変更しました: ") + e.name + S(" → ") + pname(dst), {}};
        }, 0, dst);
    }
    void delete_sel() {
        auto ents = sel_entries();
        if (ents.empty() || busy || cur.isEmpty() || !device_ok()) return;
        with_scan(ents, [this, ents](std::vector<ScanRes> res) {
            std::vector<FileSz> files; std::vector<QString> dirs; qint64 tot = 0;
            for (auto &r : res) { for (auto &f : r.files) { files.push_back(f); tot += f.size; } for (auto &d : r.dirs) dirs.push_back(d); }
            QStringList nm; for (size_t i = 0; i < ents.size() && i < 6; i++) nm << S("  ・") + ents[i].disp;
            QString names = nm.join(S("\n")) + (ents.size() > 6 ? QString::asprintf("\n  …他 %d 件", (int)ents.size() - 6) : QString());
            set_status(S("待機中"));
            if (!confirm(S("削除の確認"), QString::asprintf("Walkman から %d 個の項目(%d ファイル / %d フォルダ、", (int)ents.size(), (int)files.size(), (int)dirs.size()) +
                         fmt_size(tot) + S(")を削除します。\nこの操作は元に戻せません。\n\n") + names, S("削除する"), true)) return;
            run_job(S("削除中…"), [files, dirs](auto, std::function<void(int, int, QString)> step, CancelP cn) -> JobRes {
                std::vector<std::pair<QString, QString>> errs; int n = (int)files.size();
                for (int i = 1; i <= n; i++) {
                    if (cn->load()) break;
                    const QString &f = files[i - 1].path;
                    if (unlink(fsenc(f).constData()) != 0) { int e = errno; errs.push_back({f, oserr(e, f)}); }
                    step(i, n, QString::asprintf("削除中… %d/%d  ", i, n) + pname(f));
                }
                for (auto it = dirs.rbegin(); it != dirs.rend(); ++it) rmdir(fsenc(*it).constData());
                return {QString::asprintf("削除完了: %d / %d ファイル", n - (int)errs.size(), n), errs};
            });
        });
    }
    static void copy_out(const std::vector<ScanRes> &res, const QString &dest, std::function<void(qint64)> bytes, CancelP cn, int *ok, int *sk, std::vector<std::pair<QString, QString>> *errs) {
        *ok = *sk = 0;
        for (auto &r : res) {
            QString base = pparent(r.e.path);
            for (auto &dd : r.dirs) { QStringList ps; for (auto &x : pparts(relTo(dd, base))) ps << safe_name(x); mkdirs(pjoinParts(dest, ps)); }
            for (auto &f : r.files) {
                if (cn->load()) throw Interrupted();
                QStringList ps; for (auto &x : pparts(relTo(f.path, base))) ps << safe_name(x);
                QString out = pjoinParts(dest, ps);
                try {
                    St s = pstat(out);
                    if (s.ok && s.size == f.size) { (*sk)++; bytes(f.size); }
                    else { copy_file(f.path, out, bytes, cn.get()); (*ok)++; }
                } catch (OSErr &e) { errs->push_back({f.path, e.msg}); }
            }
        }
    }
    void download() {
        auto ents = sel_entries();
        if (ents.empty() || busy || cur.isEmpty()) return;
        QString d = ask_directory(S("保存先フォルダを選択"));
        if (d.isEmpty()) return;
        QString dest = normPath(d);
        with_scan(ents, [this, ents, dest](std::vector<ScanRes> res) {
            qint64 total = 0; for (auto &r : res) for (auto &f : r.files) total += f.size;
            log(QString::asprintf("PCへ保存: %d 項目 / ", (int)ents.size()) + fmt_size(total) + S(" → ") + dest);
            run_job(S("保存中…"), [res, dest](std::function<void(qint64)> bytes, auto, CancelP cn) -> JobRes {
                int ok, sk; std::vector<std::pair<QString, QString>> errs;
                copy_out(res, dest, bytes, cn, &ok, &sk, &errs);
                return {QString::asprintf("保存完了: 成功 %d / スキップ %d / 失敗 %d", ok, sk, (int)errs.size()), errs};
            }, total);
        });
    }
    void upload(const QString &kind) {
        if (cur.isEmpty() || search_mode || busy) return;
        QStringList paths;
        if (kind == S("files")) paths = ask_files(S("追加するファイルを選択"));
        else { QString d = ask_directory(S("追加するフォルダを選択")); if (!d.isEmpty()) paths << d; }
        if (paths.isEmpty() || !device_ok()) return;
        QString dest = cur;
        std::vector<Entry> ents;
        for (auto &p : paths) { Entry e; if (Entry::of(p, &e)) ents.push_back(e); }
        with_scan(ents, [this, ents, dest](std::vector<ScanRes> res) {
            qint64 total = 0; for (auto &r : res) for (auto &f : r.files) total += f.size;
            log(QString::asprintf("PCから追加: %d 項目 / ", (int)ents.size()) + fmt_size(total) + S(" → ") + dest);
            run_job(S("追加中…"), [res, dest](std::function<void(qint64)> bytes, auto, CancelP cn) -> JobRes {
                int ok, sk; std::vector<std::pair<QString, QString>> errs;
                copy_out(res, dest, bytes, cn, &ok, &sk, &errs);
                return {QString::asprintf("追加完了: 成功 %d / スキップ %d / 失敗 %d", ok, sk, (int)errs.size()), errs};
            }, total);
        });
    }
    void paste(const QString &target0 = QString()) {
        if (clip_mode.isEmpty() || busy) return;
        QString target = target0.isEmpty() ? cur : normPath(target0);
        if (target.isEmpty() || (search_mode && target == cur) || !device_ok()) return;
        std::vector<Entry> ents;
        for (auto &p : clip_paths) { Entry e; if (Entry::of(p, &e)) ents.push_back(e); }
        if (clip_mode == S("cut")) { move_entries(ents, target, true); return; }
        with_scan(ents, [this, ents, target](std::vector<ScanRes> res) {
            qint64 total = 0; for (auto &r : res) for (auto &f : r.files) total += f.size;
            int nents = (int)ents.size();
            run_job(S("コピー中…"), [res, target, nents](std::function<void(qint64)> bytes, auto, CancelP cn) -> JobRes {
                std::vector<std::pair<QString, QString>> errs; int n = 0;
                for (auto &r : res) {
                    if (cn->load()) throw Interrupted();
                    if (r.e.is_dir && isInside(target, r.e.path)) { errs.push_back({r.e.path, S("自分自身の中にはコピーできません")}); continue; }
                    try { copy_tree(r.e.path, unique_path(pjoin(target, r.e.name), r.e.is_dir), bytes, cn.get()); n++; }
                    catch (OSErr &e) { errs.push_back({r.e.path, e.msg}); }
                }
                return {QString::asprintf("コピー完了: %d / %d 項目", n, nents), errs};
            }, total);
        });
    }
    void move_entries(std::vector<Entry> ents0, const QString &target0, bool from_clip = false) {
        // 切り取り→貼り付け、およびドラッグ&ドロップによる移動
        if (busy || !device_ok()) return;
        QString target = normPath(target0);
        std::vector<Entry> ents;
        for (auto &e : ents0) if (pparent(e.path) != target) ents.push_back(e);
        if (ents.empty()) { set_status(S("同じフォルダには移動できません")); return; }
        if (from_clip) { clip_mode.clear(); clip_paths.clear(); }
        run_job(S("移動中…"), [ents, target](std::function<void(qint64)> bytes, std::function<void(int, int, QString)> step, CancelP cn) -> JobRes {
            std::vector<std::pair<QString, QString>> errs; int n = 0, total = (int)ents.size();
            for (int i = 1; i <= total; i++) {
                if (cn->load()) throw Interrupted();
                const Entry &e = ents[i - 1];
                step(i, total, QString::asprintf("移動中… %d/%d  ", i, total) + e.name);
                if (isInside(target, e.path)) { errs.push_back({e.path, S("自分自身の中には移動できません")}); continue; }
                try { move_path(e.path, unique_path(pjoin(target, e.name), e.is_dir), bytes, cn.get()); n++; }
                catch (OSErr &ex) { errs.push_back({e.path, ex.msg}); }
            }
            return {QString::asprintf("移動完了: %d / %d 項目 → ", n, total) + pname(target), errs};
        });
    }
    void properties() {
        auto ents = sel_entries();
        if (ents.empty() && !cur.isEmpty()) { Entry e; if (Entry::of(cur, &e)) ents.push_back(e); }
        if (ents.empty()) return;
        with_scan(ents, [this, ents](std::vector<ScanRes> res) {
            int nf = 0, nd = 0; qint64 tot = 0;
            for (auto &r : res) { nf += (int)r.files.size(); nd += (int)r.dirs.size(); for (auto &f : r.files) tot += f.size; }
            set_status(S("待機中"));
            if (ents.size() == 1) {
                const Entry &e = ents[0];
                QString kind = e.is_dir ? S("フォルダ") : (!e.ext().isEmpty() ? e.ext() + S(" ファイル") : S("ファイル"));
                QStringList lines = {S("名前: ") + e.name, S("場所: ") + pparent(e.path), S("種類: ") + kind,
                                     S("サイズ: ") + fmt_size(tot) + S(" (") + commas(tot) + S(" バイト)")};
                if (e.is_dir) lines << QString::asprintf("内容: %d ファイル、%d フォルダ", nf, nd - 1);
                lines << S("更新日時: ") + fmt_time(e.mtime);
                info(S("プロパティ"), lines.join(S("\n")));
            } else
                info(S("プロパティ"), QString::asprintf("%d 個の項目\n合計サイズ: ", (int)ents.size()) + fmt_size(tot) + S(" (") + commas(tot) +
                     QString::asprintf(" バイト)\n内容: %d ファイル、%d フォルダ", nf, nd));
        });
    }

    // テスト
    void run_test(const QString &path);
    QString dump();
    bool eventFilter(QObject *o, QEvent *e) override;
    void closeEvent(QCloseEvent *e) override;
    void changeEvent(QEvent *e) override;
    void paintEvent(QPaintEvent *e) override;
    int edgeAt(const QPoint &global);
    bool edgeCursor = false;
};

// ---------------------------------------------------------------- 一覧の行の描画
class LibDelegate : public QStyledItemDelegate {
public:
    App *app;
    explicit LibDelegate(App *a) : app(a) {}
    QSize sizeHint(const QStyleOptionViewItem &, const QModelIndex &) const override { return QSize(100, 32); }
    void paint(QPainter *p, const QStyleOptionViewItem &opt, const QModelIndex &idx) const override {
        int r = idx.row();
        if (r < 0 || r >= (int)app->view.size()) return;
        const Entry &e = app->view[r];
        QRect rc = opt.rect;
        bool sel = opt.state & QStyle::State_Selected;
        bool hov = opt.state & QStyle::State_MouseOver;
        p->save();
        QColor bg = col("card");
        if (r == app->drop_row) bg = col("drop");
        else if (sel) bg = col("sel");
        else if (hov) { QColor f = col("fg"); f.setAlphaF(0.04); p->fillRect(rc, col("card")); bg = f; }
        p->fillRect(rc, bg);
        p->fillRect(QRect(rc.left(), rc.bottom(), rc.width(), 1), col("sep"));
        QRect body(rc.left(), rc.top(), rc.width(), rc.height() - 1);
        p->drawPixmap(QRect(body.left() + 10, body.top() + (body.height() - 18) / 2, 18, 18), app->icon_for(e));
        bool cut = app->clip_mode == S("cut") && app->clip_paths.contains(e.path);
        QColor fg = cut ? col("dis") : (sel ? col("sel_fg") : (e.is_dir ? col("fg") : col("file_fg")));
        p->setPen(fg);
        p->setFont(opt.font);
        QFontMetrics fm(opt.font);
        int right = body.right() + 1;
        QRect mt(right - 130, body.top(), 120, body.height());
        QRect ty(right - 140 - 70, body.top(), 60, body.height());
        QRect sz(right - 140 - 80 - 90, body.top(), 80, body.height());
        QRect nm(body.left() + 34, body.top(), sz.left() - 10 - (body.left() + 34), body.height());
        p->drawText(nm, Qt::AlignVCenter | Qt::AlignLeft, fm.elidedText(e.disp, Qt::ElideRight, nm.width()));
        p->drawText(sz, Qt::AlignVCenter | Qt::AlignRight, e.is_dir ? QString() : fmt_size(e.size));
        p->drawText(ty, Qt::AlignVCenter | Qt::AlignLeft, fm.elidedText(e.is_dir ? S("フォルダ") : (e.ext().isEmpty() ? S("ファイル") : e.ext()), Qt::ElideRight, ty.width()));
        p->drawText(mt, Qt::AlignVCenter | Qt::AlignLeft, fmt_time(e.mtime));
        p->restore();
    }
};
class SrcDelegate : public QStyledItemDelegate {
public:
    App *app;
    explicit SrcDelegate(App *a) : app(a) {}
    QSize sizeHint(const QStyleOptionViewItem &, const QModelIndex &) const override { return QSize(100, 31); }
    void paint(QPainter *p, const QStyleOptionViewItem &opt, const QModelIndex &idx) const override {
        QString path = idx.data(Qt::UserRole).toString();
        QRect rc = opt.rect;
        bool sel = opt.state & QStyle::State_Selected, hov = opt.state & QStyle::State_MouseOver;
        p->save();
        p->fillRect(rc, col("list_bg"));
        if (sel) p->fillRect(rc, col("sel"));
        else if (hov) { QColor f = col("fg"); f.setAlphaF(0.04); p->fillRect(rc, f); }
        QRect body = rc;
        p->drawPixmap(QRect(body.left() + 10, body.top() + (body.height() - 18) / 2, 18, 18), app->icons[isDir(path) ? S("dir") : S("audio")]);
        p->setPen(sel ? col("sel_fg") : col("fg"));
        p->setFont(opt.font);
        QRect t(body.left() + 36, body.top(), body.width() - 36 - 4, body.height());
        p->drawText(t, Qt::AlignVCenter | Qt::AlignLeft, QFontMetrics(opt.font).elidedText(path, Qt::ElideLeft, t.width()));   // 長いパスは先頭を省略
        p->restore();
    }
};
static const char *MIME_DRAG = "application/x-walkman-transfer-paths";

class LibView : public QListView {
public:
    QSize sizeHint() const override { return QSize(100, 40); }
    QSize minimumSizeHint() const override { return QSize(10, 10); }
    App *app; QPoint pressPos; bool pressing = false; QModelIndex pressIdx;
    explicit LibView(App *a) : app(a) {
        setSelectionMode(QAbstractItemView::ExtendedSelection);
        setUniformItemSizes(true);
        setMouseTracking(true);
        setAcceptDrops(true);
        viewport()->setAcceptDrops(true);
        setDragEnabled(false);
        setFrameShape(QFrame::NoFrame);
        setVerticalScrollMode(QAbstractItemView::ScrollPerPixel);
        setHorizontalScrollBarPolicy(Qt::ScrollBarAlwaysOff);
    }
    Entry *entryAt(const QPoint &pos, int *row = nullptr) {
        QModelIndex i = indexAt(pos);
        if (!i.isValid() || i.row() >= (int)app->view.size()) return nullptr;
        if (row) *row = i.row();
        return &app->view[i.row()];
    }
    QString dropDirOf(const QPoint &pos, int *row) {
        Entry *e = entryAt(pos, row);
        if (!e || app->drag_ents.empty()) return QString();
        if (!e->is_dir) return QString();
        for (auto &d : app->drag_ents) if (d.path == e->path) return QString();
        return e->path;
    }
    void selectOnly(int row) {
        selectionModel()->select(model()->index(row, 0), QItemSelectionModel::ClearAndSelect);
        selectionModel()->setCurrentIndex(model()->index(row, 0), QItemSelectionModel::NoUpdate);
    }
protected:
    void mousePressEvent(QMouseEvent *e) override {
        setFocus();
        if (e->button() == Qt::RightButton) {
            int row; Entry *en = entryAt(e->pos(), &row);
            if (en) { if (!selectionModel()->isRowSelected(row, QModelIndex())) selectOnly(row); }
            else clearSelection();
            e->accept();
            return;
        }
        if (e->button() == Qt::LeftButton) { pressPos = e->pos(); pressIdx = indexAt(e->pos()); pressing = pressIdx.isValid(); }
        // 選択済みの行を押したときは、ドラッグできるように選択を変えない (離したときに単独選択にする)
        if (e->button() == Qt::LeftButton && pressIdx.isValid() && selectionModel()->isRowSelected(pressIdx.row(), QModelIndex()) &&
            !(e->modifiers() & (Qt::ControlModifier | Qt::ShiftModifier))) { e->accept(); return; }
        QListView::mousePressEvent(e);
    }
    void mouseReleaseEvent(QMouseEvent *e) override {
        if (e->button() == Qt::RightButton) { app->show_menu(e->pos()); e->accept(); return; }
        if (e->button() == Qt::LeftButton && pressing && pressIdx.isValid() && indexAt(e->pos()) == pressIdx &&
            !(e->modifiers() & (Qt::ControlModifier | Qt::ShiftModifier)) && selectionModel()->isRowSelected(pressIdx.row(), QModelIndex()))
            selectOnly(pressIdx.row());
        pressing = false;
        QListView::mouseReleaseEvent(e);
    }
    void mouseMoveEvent(QMouseEvent *e) override {
        if (pressing && (e->buttons() & Qt::LeftButton) && (e->pos() - pressPos).manhattanLength() >= QApplication::startDragDistance()) {
            pressing = false;
            startMove();
            return;
        }
        QListView::mouseMoveEvent(e);
    }
    void startMove() {
        if (app->cur.isEmpty() || app->busy || !pressIdx.isValid()) return;
        if (!selectionModel()->isRowSelected(pressIdx.row(), QModelIndex())) selectOnly(pressIdx.row());
        auto ents = app->sel_entries();
        if (ents.empty()) return;
        app->drag_ents = ents;
        auto *mime = new QMimeData;
        QStringList ps; for (auto &x : ents) ps << x.path;
        mime->setData(S(MIME_DRAG), ps.join(S("\n")).toUtf8());
        auto *drag = new QDrag(this);
        drag->setMimeData(mime);
        QLabel ghost(QString::asprintf("%d 個の項目を移動", (int)ents.size()));
        setCls(&ghost, {"wt-ghost"});
        ghost.ensurePolished();
        ghost.adjustSize();
        drag->setPixmap(ghost.grab());
        drag->exec(Qt::MoveAction);
        QTimer::singleShot(300, app, [a = app] { a->drag_ents.clear(); a->drop_row = -1; });
    }
    void dragEnterEvent(QDragEnterEvent *e) override { if (e->mimeData()->hasFormat(S(MIME_DRAG)) && !app->drag_ents.empty()) e->acceptProposedAction(); else e->ignore(); }
    void dragMoveEvent(QDragMoveEvent *e) override {
        int row = -1;
        QString t = dropDirOf(e->position().toPoint(), &row);
        int nr = t.isEmpty() ? -1 : row;
        if (nr != app->drop_row) { app->drop_row = nr; viewport()->update(); }
        if (t.isEmpty()) e->ignore(); else { e->setDropAction(Qt::MoveAction); e->accept(); }
    }
    void dragLeaveEvent(QDragLeaveEvent *) override { app->drop_row = -1; viewport()->update(); }
    void dropEvent(QDropEvent *e) override {
        int row;
        QString t = dropDirOf(e->position().toPoint(), &row);
        app->drop_row = -1; viewport()->update();
        auto ents = app->drag_ents;
        if (t.isEmpty() || ents.empty()) { e->ignore(); return; }
        e->setDropAction(Qt::MoveAction); e->accept();
        QTimer::singleShot(0, app, [a = app, ents, t] { a->move_entries(ents, t); });
    }
    void mouseDoubleClickEvent(QMouseEvent *e) override {
        QModelIndex i = indexAt(e->pos());
        if (e->button() == Qt::LeftButton && i.isValid()) {
            if (!selectionModel()->isRowSelected(i.row(), QModelIndex())) selectOnly(i.row());
            app->open_selection();
            return;
        }
        QListView::mouseDoubleClickEvent(e);
    }
    void keyPressEvent(QKeyEvent *e) override {
        Qt::KeyboardModifiers m = e->modifiers();
        bool ctrl = m & Qt::ControlModifier, shift = m & Qt::ShiftModifier, alt = m & Qt::AltModifier;
        int k = e->key();
        std::function<void()> fn;
        App *a = app;
        if ((k == Qt::Key_Return || k == Qt::Key_Enter) && !(ctrl || alt)) fn = [a] { a->open_selection(); };
        else if (k == Qt::Key_Backspace) fn = [a] { a->go_up(); };
        else if (k == Qt::Key_Delete) fn = [a] { a->delete_sel(); };
        else if (k == Qt::Key_F2) fn = [a] { a->rename_sel(); };
        else if (k == Qt::Key_F5) fn = [a] { a->reload(); };
        else if (k == Qt::Key_Escape) fn = [a] { a->leave_search(true); };
        else if (alt && k == Qt::Key_Left) fn = [a] { a->go_back(); };
        else if (alt && k == Qt::Key_Right) fn = [a] { a->go_forward(); };
        else if (ctrl && shift && k == Qt::Key_N) fn = [a] { a->new_folder(); };
        else if (ctrl && !shift && k == Qt::Key_A) fn = [a] { a->select_all(); };
        else if (ctrl && !shift && k == Qt::Key_C) fn = [a] { a->set_clip(S("copy")); };
        else if (ctrl && !shift && k == Qt::Key_X) fn = [a] { a->set_clip(S("cut")); };
        else if (ctrl && !shift && k == Qt::Key_V) fn = [a] { a->paste(); };
        if (!fn) { QListView::keyPressEvent(e); return; }
        e->accept();
        QTimer::singleShot(0, app, fn);     // ダイアログを開く操作もあるので、キー処理を終えてから
    }
};
// パンくずのボタン (ドラッグした項目をここへ移動できる)
class CrumbButton : public QPushButton {
public:
    App *app; QString path; bool target;
    CrumbButton(App *a, const QString &text, const QString &p, bool t) : QPushButton(text), app(a), path(p), target(t) { setAcceptDrops(t); }
protected:
    void dragEnterEvent(QDragEnterEvent *e) override {
        if (target && e->mimeData()->hasFormat(S(MIME_DRAG)) && !app->drag_ents.empty()) { addCls(this, S("wt-drop")); e->setDropAction(Qt::MoveAction); e->accept(); }
        else e->ignore();
    }
    void dragLeaveEvent(QDragLeaveEvent *) override { delCls(this, S("wt-drop")); }
    void dropEvent(QDropEvent *e) override {
        delCls(this, S("wt-drop"));
        auto ents = app->drag_ents;
        if (ents.empty()) { e->ignore(); return; }
        e->setDropAction(Qt::MoveAction); e->accept();
        QString p = path;
        QTimer::singleShot(0, app, [a = app, ents, p] { a->move_entries(ents, p); });
    }
};
// 変換ページ: ファイルマネージャからのドロップを受ける
class DropPage : public QWidget {
public:
    std::function<void(bool)> hl; std::function<void(QList<QUrl>)> dropped;
protected:
    void dragEnterEvent(QDragEnterEvent *e) override { if (e->mimeData()->hasUrls()) { e->setDropAction(Qt::CopyAction); e->accept(); if (hl) hl(true); } else e->ignore(); }
    void dragMoveEvent(QDragMoveEvent *e) override { if (e->mimeData()->hasUrls()) { e->setDropAction(Qt::CopyAction); e->accept(); } }
    void dragLeaveEvent(QDragLeaveEvent *) override { if (hl) hl(false); }
    void dropEvent(QDropEvent *e) override { if (hl) hl(false); if (dropped) { QList<QUrl> u = e->mimeData()->urls(); e->acceptProposedAction(); QTimer::singleShot(0, this, [this, u] { dropped(u); }); } }
};
class LogEdit : public QTextEdit {
public:
    void setViewportMargins(int l, int t, int r, int b) { QTextEdit::setViewportMargins(l, t, r, b); }
};
// GTK の Box と同じ配分: 余った高さを「広がる」子どうしで等分する (Qt の stretch は全体を比例配分するため)
class GtkVBox : public QWidget {
public:
    struct It { QWidget *w; bool expand; int minh; };
    std::vector<It> items;
    void add(QWidget *w, bool expand, int minh = 0) { w->setParent(this); items.push_back({w, expand, minh}); updateGeometry(); }
    int nat(const It &i) const { int h = i.w->hasHeightForWidth() ? i.w->heightForWidth(width()) : i.w->sizeHint().height(); return std::max({h, i.minh, i.w->minimumSizeHint().height()}); }
    QSize sizeHint() const override { int h = 0, w = 0; for (auto &i : items) if (!i.w->isHidden()) { h += nat(i); w = std::max(w, i.w->sizeHint().width()); } return QSize(w, h); }
    QSize minimumSizeHint() const override { int h = 0, w = 0; for (auto &i : items) if (!i.w->isHidden()) { h += nat(i); w = std::max(w, i.w->minimumSizeHint().width()); } return QSize(w, h); }
protected:
    void resizeEvent(QResizeEvent *) override {
        int total = 0, nexp = 0;
        for (auto &i : items) if (!i.w->isHidden()) { total += nat(i); if (i.expand) nexp++; }
        int extra = std::max(0, height() - total), y = 0, k = 0;
        for (auto &i : items) {
            if (i.w->isHidden()) continue;
            int h = nat(i);
            if (i.expand && nexp) { int share = extra / nexp + (k < extra % nexp ? 1 : 0); h += share; k++; }
            i.w->setGeometry(0, y, width(), h);
            y += h;
        }
    }
};
// 転送元一覧 (Delete キーで選択を外す)
class SrcList : public QListWidget {
public:
    std::function<void()> onDelete;
    QSize sizeHint() const override { return QSize(100, 40); }
    QSize minimumSizeHint() const override { return QSize(10, 10); }
protected:
    void keyPressEvent(QKeyEvent *e) override { if (e->key() == Qt::Key_Delete && onDelete) { onDelete(); return; } QListWidget::keyPressEvent(e); }
};

// ---------------------------------------------------------------- 画面の組み立て
App::App() {
    g_app = this;
    cfg = load_config();
    QString m = cfg.value(S("theme")).toString();
    mode = (m == S("light") || m == S("dark")) ? m : S("dark");
    C = theme_of(mode);
    profile = pick_profile(QString());
    apply_palette();
    icons = type_icons();
    tlog(S("QSS / アイコン準備完了"));
    build();
    tlog(S("画面の組み立て完了"));
}

void App::build() {
    setObjectName(S("wtRoot"));
    setAttribute(Qt::WA_StyledBackground);
    setWindowTitle(S(APP_NAME) + S(" ") + S(VERSION));
    setWindowIcon(appIcon());
    resize(1140, 760);
    setMinimumSize(960, 680);
    QByteArray nat = qgetenv("WALKMAN_SYSTEM_TITLEBAR");
    frameless = !(nat.size() && nat != "0");
    if (frameless) setWindowFlags(Qt::Window | Qt::FramelessWindowHint);

    auto *outer = vbox(this);
    // 上部バー (GNOME 風: 少し灰色・フラット・下に 1px の線)。ページ名は中央、テーマ切替は右端
    head = new HeadBar;
    outer->addWidget(head);
    theme_btn = new QPushButton;
    setCls(theme_btn, {"wt-themebtn"});
    theme_btn->setCursor(Qt::PointingHandCursor);
    theme_btn->setFocusPolicy(Qt::NoFocus);
    theme_btn->setFixedSize(34, 30);
    connect(theme_btn, &QPushButton::clicked, this, [this] { toggle_theme(); });
    auto *rl = static_cast<QBoxLayout *>(head->right->layout());
    rl->addWidget(theme_btn, 0, Qt::AlignVCenter);
    if (frameless) {
        rl->addSpacing(7);
        for (int k = 0; k < 3; k++) {
            auto *wb = new WinButton(k);
            rl->addWidget(wb, 0, Qt::AlignVCenter);
            if (k < 2) rl->addSpacing(0);
            connect(wb, &QAbstractButton::clicked, this, [this, k] {
                if (k == 0) showMinimized();
                else if (k == 1) { if (isMaximized()) showNormal(); else showMaximized(); }
                else close();
            });
        }
    }
    paint_theme_btn();

    auto *mainw = new QWidget;
    outer->addWidget(mainw, 1);
    auto *ml = hbox(mainw);

    // ---- サイドバー
    auto *side = frame("wt-side");
    side->setFixedWidth(220);
    ml->addWidget(side);
    auto *sl = vbox(side);
    sl->addWidget(margins(label(S("WALKMAN"), {"wt-brand"}), 20, 22, 20, 0));
    sl->addWidget(margins(label(S("Transfer  v") + S(VERSION), {"wt-mute"}), 20, 0, 20, 22));
    auto *navbox = frame("wt-navbox");
    auto *nl = vbox(navbox);
    nl->setContentsMargins(1, 1, 1, 1);
    const char *keys[3][2] = {{"transfer", "転送"}, {"library", "ライブラリ"}, {"convert", "変換"}};
    for (int i = 0; i < 3; i++) {
        if (i) nl->addWidget(hline("wt-sep"));
        auto *b = new QPushButton(S(keys[i][1]));
        setCls(b, {"wt-nav"});
        b->setCursor(Qt::PointingHandCursor);
        b->setFocusPolicy(Qt::TabFocus);
        QString k = S(keys[i][0]);
        connect(b, &QPushButton::clicked, this, [this, k] { show_page(k); });
        nl->addWidget(b);
        nav[k] = b;
    }
    sl->addWidget(margins(navbox, 12, 0, 12, 0));
    sl->addStretch(1);
    auto *card = frame("wt-card");
    auto *cl = vbox(card);
    cl->setContentsMargins(13, 11, 13, 11);
    dev_dot = label(S("● 未接続"), {"wt-dot", "wt-mute"});
    cl->addWidget(dev_dot);
    dev_name = label(QString(), {"wt-mute"});
    dev_name->setWordWrap(true);
    dev_name->setMinimumWidth(1);
    cl->addSpacing(2);
    cl->addWidget(dev_name);
    cl->addSpacing(6);
    usage_bar = new Bar(7);
    cl->addWidget(usage_bar);
    usage_lbl = label(QString(), {"wt-mute"});
    cl->addSpacing(4);
    cl->addWidget(usage_lbl);
    sl->addWidget(margins(card, 12, 14, 12, 14));

    ml->addWidget(frame("wt-vline"));

    // ---- 右側
    auto *right = new QWidget;
    ml->addWidget(right, 1);
    auto *rv = vbox(right);
    auto *top = new QWidget;
    auto *tl = hbox(top);
    tl->setContentsMargins(24, 18, 24, 6);
    tl->addWidget(label(S("デバイス"), {"wt-bold"}));
    tl->addSpacing(10);
    combo = new Combo({}, 10);
    combo->setSizePolicy(QSizePolicy::Expanding, QSizePolicy::Fixed);
    connect(combo, QOverload<int>::of(&QComboBox::currentIndexChanged), this, [this](int) { if (!quiet) on_device_changed(); });
    tl->addWidget(combo, 1);
    tl->addSpacing(10);
    tl->addWidget(button(S("再検出"), [this] { force_refresh(); }));
    tl->addSpacing(6);
    tl->addWidget(button(S("フォルダ指定…"), [this] { choose_dest(); }));
    rv->addWidget(top);

    pages = new QStackedWidget;
    rv->addWidget(pages, 1);
    page_idx[S("transfer")] = pages->addWidget(build_transfer());
    page_idx[S("library")] = pages->addWidget(build_library());
    page_idx[S("convert")] = pages->addWidget(build_convert());

    auto *bot = new QWidget;
    auto *bg = new QGridLayout(bot);
    bg->setContentsMargins(24, 8, 24, 16);
    bg->setHorizontalSpacing(0);
    bg->setVerticalSpacing(0);
    status_lbl = new ElideLabel(S("待機中"), Qt::ElideRight, {"wt-mute"});
    status_lbl->setSizePolicy(QSizePolicy::Expanding, QSizePolicy::Preferred);
    bg->addWidget(status_lbl, 0, 0);
    bar = new Bar(9);
    bg->addWidget(margins(bar, 0, 6, 0, 0), 1, 0);
    stop_btn = button(S("中止"), [this] { cancel->store(true); });
    stop_btn->setFixedWidth(124);
    stop_btn->setEnabled(false);
    bg->addWidget(margins(stop_btn, 12, 0, 0, 0), 0, 1, 2, 1, Qt::AlignBottom);
    rv->addWidget(bot);
    show_page(S("transfer"));
    update_actions();
}

QWidget *App::build_transfer() {
    auto *p = new QWidget;
    auto *pl = vbox(p);
    pl->setContentsMargins(24, 10, 24, 0);
    pl->addWidget(label(S("フォルダやファイルを追加して「転送開始」を押します。"), {"wt-mute"}));
    QString lay0 = LAYOUTS.contains(cfg.value(S("layout")).toString()) ? cfg.value(S("layout")).toString() : S("tags");
    QString ord0 = ARTIST_KEYS.contains(cfg.value(S("artist_tag")).toString()) ? cfg.value(S("artist_tag")).toString() : S("artist");
    Group g1 = pref_group(S("転送するファイル"), "acc");
    sw_audio = pref_switch(g1, S("音声"), S("MP3・FLAC・WAV など + 歌詞 (.lrc)"), true, [this] { update_summary(); });
    sw_video = pref_switch(g1, S("動画  (Android 機のみ)"), QString(), false, [this] { update_summary(); });
    sw_image = pref_switch(g1, S("画像  (Android 機のみ)"), QString(), false, [this] { update_summary(); });
    Group g2 = pref_group(S("保存のしかた"), "band2");
    sw_skip = pref_switch(g2, S("同じサイズのファイルは省略"), S("転送済みの曲を飛ばします"), true);
    QStringList ll; for (auto &k : LAYOUTS) ll << layout_label(k);
    cb_layout = pref_combo(g2, S("フォルダ構成"), ll, layout_label(lay0), 30);
    QStringList al; for (auto &k : ARTIST_KEYS) al << artist_label(k);
    cb_order = pref_combo(g2, S("フォルダ名の基準"), al, artist_label(ord0), 14);
    auto *mid = new GtkVBox;
    mid->add(gridGroups(g1, g2), true);
    lay_hint = new ElideLabel(QString(), Qt::ElideRight, {"wt-hint"});
    mid->add(margins(lay_hint, 0, 6, 0, 8), false);
    for (Combo *cb : {cb_layout, cb_order}) connect(cb, QOverload<int>::of(&QComboBox::currentIndexChanged), this, [this](int) { on_layout_changed(); });
    on_layout_changed(false);

    auto *card = frame("wt-listcard");
    card->setMinimumHeight(150);
    auto *cv = vbox(card);
    cv->setContentsMargins(1, 1, 1, 1);
    auto *tb = new QWidget;
    auto *tbl = hbox(tb, 6);
    tbl->setContentsMargins(10, 8, 10, 8);
    tbl->addWidget(margins(label(S("転送する項目"), {"wt-rowtitle", "wt-bold"}), 2, 0, 6, 0));
    tbl->addWidget(button(S("＋ フォルダ追加"), [this] { add_folder(); }, {"wt-tool"}));
    tbl->addWidget(button(S("＋ ファイル追加"), [this] { add_files(); }, {"wt-tool"}));
    tbl->addWidget(button(S("選択を削除"), [this] { remove_src(); }, {"wt-tool"}));
    tbl->addWidget(button(S("クリア"), [this] { clear_src(); }, {"wt-tool", "wt-danger"}));
    tbl->addStretch(1);
    cv->addWidget(tb);
    cv->addWidget(hline("wt-fline"));
    auto *sll = new SrcList;
    src_list = sll;
    sll->onDelete = [this] { remove_src(); };
    setCls(src_list, {"wt-srclist"});
    src_list->setSelectionMode(QAbstractItemView::ExtendedSelection);
    src_list->setItemDelegate(new SrcDelegate(this));
    src_list->setFrameShape(QFrame::NoFrame);
    src_list->setHorizontalScrollBarPolicy(Qt::ScrollBarAlwaysOff);
    src_list->setMouseTracking(true);
    src_empty = label(S("ここにフォルダ/ファイルを追加してください\n(上の「＋ フォルダ追加」から)"), {"wt-placeholder"});
    cv->addWidget(listCardPlaceholder(src_list, src_empty), 1);
    mid->add(card, true, 150);
    pl->addWidget(mid, 1);

    auto *foot = new QWidget;
    auto *fl = hbox(foot);
    fl->setContentsMargins(0, 10, 0, 0);
    summary = new ElideLabel(QString(), Qt::ElideRight, {"wt-bold"});
    summary->setSizePolicy(QSizePolicy::Expanding, QSizePolicy::Preferred);
    fl->addWidget(summary, 1);
    go_btn = button(S("転送開始"), [this] { start_transfer(); }, {"wt-accent"});
    fl->addWidget(go_btn);
    pl->addWidget(foot);

    auto *lf = frame("wt-logframe");
    auto *lfl = vbox(lf);
    lfl->setContentsMargins(1, 1, 1, 1);
    logbox = new LogEdit;
    setCls(logbox, {"wt-log"});
    logbox->setReadOnly(true);
    logbox->setFrameShape(QFrame::NoFrame);
    logbox->setLineWrapMode(QTextEdit::WidgetWidth);
    logbox->setWordWrapMode(QTextOption::WrapAtWordBoundaryOrAnywhere);
    logbox->setFixedHeight(68);
    logbox->setHorizontalScrollBarPolicy(Qt::ScrollBarAlwaysOff);
    logbox->setTextInteractionFlags(Qt::TextSelectableByMouse);
    logbox->document()->setDocumentMargin(0);
    static_cast<LogEdit *>(logbox)->setViewportMargins(10, 6, 10, 6);
    lfl->addWidget(logbox);
    pl->addWidget(margins(lf, 0, 10, 0, 0));
    update_summary();
    return p;
}

QWidget *App::build_library() {
    auto *p = new QWidget;
    auto *pl = vbox(p);
    pl->setContentsMargins(24, 10, 24, 0);
    auto *hd = new QWidget;
    auto *hl = hbox(hd);
    hl->addWidget(label(S("フォルダ単位で表示します。右クリックやドラッグで整理できます。"), {"wt-mute"}), 1);
    lib_summary = label(QString(), {"wt-mute"});
    lib_summary->setAlignment(Qt::AlignRight | Qt::AlignBottom);
    hl->addWidget(lib_summary, 0, Qt::AlignBottom);
    pl->addWidget(hd);

    auto *navw = new QWidget;
    auto *nvl = hbox(navw);
    nvl->setContentsMargins(0, 12, 0, 6);
    b_back = button(S("←"), [this] { go_back(); }, {"wt-tool"});
    b_fwd = button(S("→"), [this] { go_forward(); }, {"wt-tool"});
    b_up = button(S("↑"), [this] { go_up(); }, {"wt-tool"});
    for (QPushButton *b : {b_back, b_fwd, b_up}) {
        b->setFixedWidth(42);
        b->setSizePolicy(QSizePolicy::Fixed, QSizePolicy::Preferred);
        nvl->addWidget(b);
        nvl->addSpacing(4);
    }
    crumbs = frame("wt-crumbs");
    crumbs_l = hbox(crumbs);
    crumbs_l->setContentsMargins(1, 1, 1, 1);
    crumbs->setSizePolicy(QSizePolicy::Expanding, QSizePolicy::Preferred);
    nvl->addSpacing(2);
    nvl->addWidget(crumbs, 1);
    nvl->addSpacing(8);
    search = new QLineEdit;
    setCls(search, {"wt-entry"});
    search->setFixedWidth((int)std::lround(22 * g_cw) + 16);
    search->setSizePolicy(QSizePolicy::Fixed, QSizePolicy::Preferred);
    connect(search, &QLineEdit::textChanged, this, [this](const QString &) { on_search_changed(); });
    connect(search, &QLineEdit::returnPressed, this, [this] { do_search(); });
    pop_job = new QTimer(this);
    pop_job->setSingleShot(true);
    connect(pop_job, &QTimer::timeout, this, [this] { render(); });
    search->installEventFilter(this);
    nvl->addWidget(search);
    nvl->addSpacing(8);
    auto *rb = button(S("更新"), [this] { reload(); }, {"wt-tool"});
    rb->setSizePolicy(QSizePolicy::Minimum, QSizePolicy::Preferred);
    nvl->addWidget(rb);
    pl->addWidget(navw);

    auto *barw = new QWidget;
    auto *bl = hbox(barw);
    bl->setContentsMargins(0, 0, 0, 8);
    struct Spec { const char *key, *text; std::function<void()> cmd; bool danger; };
    std::vector<Spec> spec = {{"newdir", "新規フォルダ", [this] { new_folder(); }, false}, {"upload", "PCから追加", [this] { upload_menu(); }, false},
        {"|", nullptr, nullptr, false}, {"cut", "切り取り", [this] { set_clip(S("cut")); }, false}, {"copy", "コピー", [this] { set_clip(S("copy")); }, false},
        {"paste", "貼り付け", [this] { paste(); }, false}, {"|", nullptr, nullptr, false}, {"rename", "名前の変更", [this] { rename_sel(); }, false},
        {"download", "PCに保存", [this] { download(); }, false}, {"delete", "削除", [this] { delete_sel(); }, true}};
    for (auto &s : spec) {
        if (S(s.key) == S("|")) {
            auto *sep = frame("wt-vsep");
            bl->addSpacing(4);
            bl->addWidget(margins(sep, 0, 2, 0, 2));
            bl->addSpacing(8);
            continue;
        }
        auto *b = button(S(s.text), s.cmd, s.danger ? QStringList{"wt-tool", "wt-danger"} : QStringList{"wt-tool"});
        b->setFixedWidth(106);
        bl->addWidget(b);
        bl->addSpacing(4);
        act[S(s.key)] = b;
    }
    bl->addStretch(1);
    pl->addWidget(barw);

    auto *card = frame("wt-listcard");
    auto *cv = vbox(card);
    cv->setContentsMargins(1, 1, 1, 1);
    auto *hdr = frame("wt-colhead");
    auto *hdl = hbox(hdr);
    struct ColSpec { const char *key, *text; int w; bool right; };
    for (auto &c : std::vector<ColSpec>{{"name", "名前", -1, false}, {"size", "サイズ", 100, true}, {"type", "種類", 80, false}, {"mtime", "更新日時", 140, false}}) {
        auto *b = new QPushButton(S(c.text));
        setCls(b, {"wt-colbtn"});
        b->setFocusPolicy(Qt::NoFocus);
        b->setStyleSheet(c.right ? S("text-align: right;") : S("text-align: left;"));
        if (c.w > 0) b->setFixedWidth(c.w); else b->setSizePolicy(QSizePolicy::Expanding, QSizePolicy::Fixed);
        QString k = S(c.key);
        connect(b, &QPushButton::clicked, this, [this, k] { set_sort(k); });
        hdl->addWidget(b, c.w > 0 ? 0 : 1);
        col_btns[k] = b; col_text[k] = S(c.text);
    }
    cv->addWidget(hdr);
    store = new LibModel;
    store->view = &view;
    lv = new LibView(this);
    setCls(lv, {"wt-list"});
    lv->setModel(store);
    lv->setItemDelegate(new LibDelegate(this));
    connect(lv->selectionModel(), &QItemSelectionModel::selectionChanged, this, [this](const QItemSelection &, const QItemSelection &) { update_actions(); });
    lib_empty = label(QString(), {"wt-placeholder"});
    cv->addWidget(listCardPlaceholder(lv, lib_empty), 1);
    pl->addWidget(card, 1);

    auto *foot = new QWidget;
    auto *fl = hbox(foot);
    fl->setContentsMargins(0, 10, 0, 0);
    sel_lbl = label(QString(), {"wt-mute"});
    fl->addWidget(sel_lbl, 1);
    pl->addWidget(foot);
    lib_msg(S("デバイスが選択されていません"));
    return p;
}

QWidget *App::build_convert() {
    conv_tools = ffmpeg_tools();
    QString fmt0 = CONVERT_FORMATS.contains(cfg.value(S("convert_format")).toString()) ? cfg.value(S("convert_format")).toString() : S("mp3");
    int br0 = CONVERT_DEFAULT_BITRATE;
    QJsonValue bv = cfg.value(S("convert_bitrate"));
    if (bv.isDouble()) for (int b : CONVERT_BITRATES) if (bv.toDouble() == b) br0 = b;
    conv_out_dir = cfg.value(S("convert_out_dir")).isString() ? cfg.value(S("convert_out_dir")).toString() : QString();
    QString out0 = (cfg.value(S("convert_out_mode")).toString() == S("dir") && !conv_out_dir.isEmpty()) ? S("dir") : S("same");

    auto *dp = new DropPage;
    dp->setAcceptDrops(true);
    conv_page = dp;
    auto *pl = vbox(dp);
    pl->setContentsMargins(24, 10, 24, 0);
    pl->addWidget(label(S("動画ファイルから音声だけを取り出します。ファイルを追加(またはドロップ)して「変換開始」を押します。"), {"wt-mute"}));

    // ffmpeg が無いときのお知らせ (枠つき・警告色の帯)
    conv_notice = pref_group(S("ffmpeg が見つかりません"), "warn");
    Row nr = pref_row(conv_notice, S("変換にはシステムの ffmpeg / ffprobe が必要です。次のコマンドでインストールしてから、アプリを起動し直してください。"), QString());
    nr.title->setWordWrap(true);
    auto *cmds = label(S(FFMPEG_INSTALL), {"wt-mono"});
    cmds->setTextInteractionFlags(Qt::TextSelectableByMouse);
    cmds->setFocusPolicy(Qt::NoFocus);
    nr.tl->addSpacing(4);
    nr.tl->addWidget(cmds);
    nr.row->setCursor(Qt::ArrowCursor);
    conv_notice.rows->takeAt(conv_notice.rows->count() - 1);   // お知らせは高さを広げない
    pl->addWidget(margins(conv_notice.wrap, 0, 12, 0, 0));
    QWidget *noticeWrap = conv_notice.wrap->parentWidget() ? conv_notice.wrap->parentWidget() : conv_notice.wrap;
    noticeWrap->setVisible(!conv_tools.ok());
    conv_notice.wrap = noticeWrap;

    Group g1 = pref_group(S("出力形式"), "acc");
    QStringList fl; for (auto &k : CONVERT_FORMATS) fl << convert_label(k);
    cb_conv_fmt = pref_combo(g1, S("形式"), fl, convert_label(fmt0), 22);
    cb_conv_fmt->setFixedWidth(214);
    QStringList bl; for (int b : CONVERT_BITRATES) bl << QString::asprintf("%d kbps", b);
    cb_conv_br = pref_combo(g1, S("ビットレート"), bl, QString::asprintf("%d kbps", br0), 10);
    conv_br_row = cb_conv_br->parentWidget();
    {   // ビットレート行の前の区切り線
        int i = g1.rows->indexOf(conv_br_row);
        conv_br_sep = i > 0 ? qobject_cast<QFrame *>(g1.rows->itemAt(i - 1)->widget()) : nullptr;
    }
    Group g2 = pref_group(S("保存先と追加"), "band2");
    Row orow = pref_row(g2, S("保存先"), S("動画ファイルと同じ場所に保存"));
    delete orow.sub;
    conv_out_sub = new ElideLabel(S("動画ファイルと同じ場所に保存"), Qt::ElideLeft, {"wt-rowsub"});
    conv_out_sub->setMaximumWidth((int)std::lround(20 * g_cw * 1.9));
    orow.tl->addWidget(conv_out_sub);
    cb_conv_out = new Combo({S("動画と同じフォルダ"), S("指定したフォルダ")}, 16);
    cb_conv_out->setCurrentIndex(out0 == S("dir") ? 1 : 0);
    cb_conv_out->setFixedWidth(172);
    orow.lay->addSpacing(10);
    orow.lay->addWidget(cb_conv_out, 0, Qt::AlignVCenter);
    conv_pick_btn = button(S("選択…"), [this] { choose_conv_dir(); }, {"wt-tool"});
    orow.lay->addSpacing(6);
    orow.lay->addWidget(conv_pick_btn, 0, Qt::AlignVCenter);
    sw_conv_lib = pref_switch(g2, S("変換後ライブラリに追加"), S("Walkman のライブラリで開いているフォルダ(未表示なら MUSIC)へコピー"),
                              !(cfg.value(S("convert_add_library")).isBool() && !cfg.value(S("convert_add_library")).toBool()),
                              [this] { save_setting(S("convert_add_library"), jBool(sw_conv_lib->isChecked())); });
    sw_conv_queue = pref_switch(g2, S("変換後 転送リストに追加"), S("「転送」ページの転送する項目に追加します"), pyTruthy(cfg.value(S("convert_add_queue"))),
                                [this] { save_setting(S("convert_add_queue"), jBool(sw_conv_queue->isChecked())); });
    pl->addWidget(gridGroups(g1, g2));
    conv_hint = label(QString(), {"wt-hint"});
    conv_hint->setWordWrap(true);
    pl->addWidget(margins(conv_hint, 0, 6, 0, 8));
    connect(cb_conv_fmt, QOverload<int>::of(&QComboBox::currentIndexChanged), this, [this](int) { on_conv_fmt_changed(); });
    connect(cb_conv_br, QOverload<int>::of(&QComboBox::currentIndexChanged), this, [this](int) { on_conv_fmt_changed(); });
    connect(cb_conv_out, QOverload<int>::of(&QComboBox::currentIndexChanged), this, [this](int) { on_conv_out_changed(); });
    on_conv_fmt_changed(false);
    on_conv_out_changed(false);

    conv_card = frame("wt-listcard");
    conv_card->setMinimumHeight(80);
    auto *cv = vbox(conv_card);
    cv->setContentsMargins(1, 1, 1, 1);
    auto *tb = new QWidget;
    auto *tbl = hbox(tb, 6);
    tbl->setContentsMargins(10, 8, 10, 8);
    tbl->addWidget(margins(label(S("変換する動画"), {"wt-rowtitle", "wt-bold"}), 2, 0, 6, 0));
    conv_add_btn = button(S("＋ ファイル追加"), [this] { add_conv_files(); }, {"wt-tool"});
    tbl->addWidget(conv_add_btn);
    conv_clear_btn = button(S("すべてクリア"), [this] { clear_conv(); }, {"wt-tool", "wt-danger"});
    tbl->addWidget(conv_clear_btn);
    tbl->addStretch(1);
    auto *hb = new QWidget;
    auto *hbl = hbox(hb);
    for (auto &h : std::vector<std::pair<const char *, int>>{{"長さ", 64}, {"状態", 104}, {"", 28}}) {
        auto *lb = label(S(h.first), {"wt-rowsub"});
        lb->setFixedWidth(h.second);
        hbl->addWidget(lb);
    }
    tbl->addWidget(hb, 0, Qt::AlignVCenter);
    cv->addWidget(tb);
    cv->addWidget(hline("wt-fline"));
    conv_list = new SrcList;
    setCls(conv_list, {"wt-srclist"});
    conv_list->setSelectionMode(QAbstractItemView::NoSelection);
    conv_list->setFrameShape(QFrame::NoFrame);
    conv_list->setFocusPolicy(Qt::NoFocus);
    conv_list->setHorizontalScrollBarPolicy(Qt::ScrollBarAlwaysOff);
    conv_list->setVerticalScrollMode(QAbstractItemView::ScrollPerPixel);
    conv_empty = label(S("ここに動画ファイルをドロップしてください\n(または上の「＋ ファイル追加」から)"), {"wt-placeholder"});
    cv->addWidget(listCardPlaceholder(conv_list, conv_empty), 1);
    pl->addWidget(conv_card, 1);
    // ドラッグ&ドロップ (ファイルマネージャから)
    dp->hl = [this](bool on) { if (on) addCls(conv_card, S("wt-dropcard")); else delCls(conv_card, S("wt-dropcard")); };
    dp->dropped = [this](QList<QUrl> u) { conv_drop(u); };

    auto *foot = new QWidget;
    auto *ftl = hbox(foot);
    ftl->setContentsMargins(0, 10, 0, 12);
    conv_summary = label(QString(), {"wt-bold"});
    ftl->addWidget(conv_summary, 1);
    conv_btn = button(S("変換開始"), [this] { start_convert(); }, {"wt-accent"});
    ftl->addWidget(conv_btn);
    pl->addWidget(foot);
    update_conv_summary();
    return dp;
}

// ---------------------------------------------------------------- 転送開始
void App::start_transfer() {
    Device *dev = current_device();
    if (busy) return;
    if (!dev || sources.isEmpty()) { info(S(APP_NAME), S("転送先デバイスと転送元を指定してください")); return; }
    auto items = collect(sources, kinds());
    if (items.empty()) { info(S(APP_NAME), S("対象のファイルがありません")); return; }
    if (!device_ok()) return;
    dev = current_device();
    qint64 total = 0; for (auto &it : items) total += pstat(it.src).size;
    Profile prof = pick_profile(dev->name);
    QString dpath = dev->path;
    log(QString::asprintf("転送開始: %d 件 / ", (int)items.size()) + fmt_size(total) + S(" → ") + dpath);
    QString layout = layout_key();
    begin(layout == S("tags") ? S("タグを読み取り中…") : S("転送中…"));
    CancelP cn = cancel;
    bool skip = sw_skip->isChecked();
    QStringList order = artist_order(order_key());
    std::thread([this, items, total, prof, dpath, layout, cn, skip, order] {
        PlanStats st;
        auto plan = plan_dest(items, layout, order, &st, cn.get());
        if (layout == S("tags") && !cn->load()) {
            QString m = QString::asprintf("整理: %d アーティスト / %d アルバム (タグ無し %d 件 → ", (int)st.artists.size(), (int)st.albums.size(), st.no_artist) + S(UNKNOWN_ARTIST) + S("/") + S(UNKNOWN_ALBUM) + S(")");
            post([this, m] { log(m); set_status(S("転送中…")); });
        }
        double t0 = monotonic(), last = t0; qint64 done = 0; qint64 tot = std::max<qint64>(total, 1);
        auto bytes = [&](qint64 n) {
            done += n;
            double now = monotonic();
            if (now - last >= 0.1 || done >= tot) {
                last = now;
                double el = std::max(now - t0, 1e-6), sp = done / el, eta = sp > 0 ? (tot - done) / sp : 0;
                QString txt = fmt_size(done) + S(" / ") + fmt_size(tot) + S("  ·  ") + fmt_size(sp) + S("/s  ·  残り ") + fmt_eta(eta);
                qint64 d = done;
                post([this, d, tot, txt] { set_progress(d, tot, txt); });
            }
        };
        auto prog = [this](int, int, const QString &name, const QString &s) {
            if (s.startsWith(S("ERR"))) { QString m = S("失敗: ") + name + S("  ") + s.mid(4); post([this, m] { log(m, S("err")); }); }
        };
        int ok, sk; std::vector<Failure> fl;
        transfer(items, dpath, prof, plan, skip, false, prog, cn.get(), bytes, &ok, &sk, &fl);
        int nf = (int)fl.size(); bool c = cn->load();
        post([this, ok, sk, nf, c] { transfer_done(ok, sk, nf, c); });
    }).detach();
}

// ---------------------------------------------------------------- ライブラリ: 描画・状態
std::vector<Entry> App::sel_entries() {
    std::vector<int> rows;
    for (const QModelIndex &i : lv->selectionModel()->selectedRows()) rows.push_back(i.row());
    std::sort(rows.begin(), rows.end());
    std::vector<Entry> out;
    for (int r : rows) if (r < (int)view.size()) out.push_back(view[r]);
    return out;
}
void App::select_all() { lv->selectAll(); }
void App::render() {
    QSet<QString> keep;
    for (auto &e : sel_entries()) keep.insert(e.path);
    if (has_sel_after) { keep = {sel_after}; has_sel_after = false; sel_after.clear(); }
    view = sorted_view();
    store->reset();
    QItemSelection selection;
    int first = -1;
    for (int i = 0; i < (int)view.size(); i++) if (keep.contains(view[i].path)) { selection.select(store->index(i), store->index(i)); if (first < 0) first = i; }
    if (!selection.isEmpty()) {
        lv->selectionModel()->select(selection, QItemSelectionModel::ClearAndSelect);
        int f = first;
        QTimer::singleShot(0, this, [this, f] { if (f < store->rowCount()) lv->scrollTo(store->index(f)); });
    }
    QString arrow = sort_rev ? S(" ▼") : S(" ▲");
    for (auto &kv : col_btns) kv.second->setText(col_text[kv.first] + (sort_key == kv.first ? arrow : QString()));
    int nd = 0; qint64 tot = 0;
    for (auto &e : view) { if (e.is_dir) nd++; tot += e.size; }
    lib_summary->setText(QString::asprintf("%d フォルダ  ·  %d ファイル  ·  ", nd, (int)view.size() - nd) + fmt_size(tot));
    if (view.empty()) { if (!entries.empty()) lib_msg(S("一致する項目がありません")); }
    else if (lib_empty->text() == S("一致する項目がありません")) lib_msg(QString());
    lv->viewport()->update();
    update_actions();
}
void App::render_crumbs() {
    while (QLayoutItem *it = crumbs_l->takeAt(0)) { if (it->widget()) it->widget()->deleteLater(); delete it; }
    std::vector<std::pair<QString, QString>> chain = {{S("Walkman"), QString()}};
    if (!cur.isEmpty()) {
        QString root;
        for (auto &r : roots) if (isInside(cur, r)) { root = r; break; }
        if (!root.isEmpty()) {
            chain.push_back({pname(root), root});
            for (auto &part : pparts(relTo(cur, root))) chain.push_back({part, pjoin(chain.back().second, part)});
        } else chain.push_back({pname(cur), cur});
    }
    for (size_t i = 0; i < chain.size(); i++) {
        bool last = i == chain.size() - 1 && !search_mode;
        auto *b = new CrumbButton(this, chain[i].first, chain[i].second, !chain[i].second.isNull());
        setCls(b, last ? QStringList{"wt-crumb", "last"} : QStringList{"wt-crumb"});
        b->setCursor(Qt::PointingHandCursor);
        b->setFocusPolicy(Qt::NoFocus);
        QString p = chain[i].second;
        connect(b, &QPushButton::clicked, this, [this, p] { navigate(p); });
        crumbs_l->addWidget(b, 0, Qt::AlignVCenter);
        if (i < chain.size() - 1) crumbs_l->addWidget(label(S("›"), {"wt-crumbsep"}), 0, Qt::AlignVCenter);
    }
    if (search_mode) {
        crumbs_l->addWidget(label(S("›"), {"wt-crumbsep"}), 0, Qt::AlignVCenter);
        crumbs_l->addWidget(label(S("検索結果: 「") + pystrip(query()) + S("」"), {"wt-crumbsearch"}), 0, Qt::AlignVCenter);
        auto *x = new QPushButton(S("✕"));
        setCls(x, {"wt-crumb"});
        x->setFocusPolicy(Qt::NoFocus);
        connect(x, &QPushButton::clicked, this, [this] { leave_search(true); });
        crumbs_l->addWidget(x, 0, Qt::AlignVCenter);
    }
    crumbs_l->addStretch(1);
}
void App::update_actions() {
    if (act.empty()) return;
    auto sel = sel_entries();
    bool at_item = !cur.isEmpty(), here = at_item && !search_mode, idle = !busy;
    std::map<QString, bool> can = {{"newdir", here}, {"upload", here}, {"cut", !sel.empty() && at_item}, {"copy", !sel.empty() && at_item},
        {"paste", here && !clip_mode.isEmpty()}, {"rename", sel.size() == 1 && at_item}, {"download", !sel.empty() && at_item}, {"delete", !sel.empty() && at_item}};
    for (auto &kv : act) kv.second->setEnabled(idle && can[kv.first]);
    b_back->setEnabled(hidx > 0);
    b_fwd->setEnabled(hidx < (int)hist.size() - 1);
    b_up->setEnabled(!cur.isEmpty());
    if (!sel.empty()) {
        int nf = 0; qint64 sz = 0;
        for (auto &e : sel) if (!e.is_dir) { nf++; sz += e.size; }
        int nd = (int)sel.size() - nf;
        QStringList parts;
        if (nd) parts << QString::asprintf("%d フォルダ", nd);
        if (nf) parts << QString::asprintf("%d ファイル  (", nf) + fmt_size(sz) + S(")");
        sel_lbl->setText(S("選択中: ") + parts.join(S("  ·  ")));
    } else sel_lbl->setText(QString());
}
std::vector<App::MI> App::menu_spec() {
    auto ents = sel_entries();
    bool here = !cur.isEmpty() && !search_mode;
    std::vector<MI> m;
    MI sep{QString(), nullptr, true, true};
    if (!ents.empty()) {
        if (ents.size() == 1 && ents[0].is_dir) { QString p = ents[0].path; m.push_back({S("開く"), [this, p] { navigate(p); }, true, false}); }
        else if (ents.size() == 1 && search_mode) m.push_back({S("含まれるフォルダを開く"), [this] { open_selection(); }, true, false});
        if (!cur.isEmpty()) {
            m.push_back({S("PCに保存…"), [this] { download(); }, true, false});
            m.push_back(sep);
            m.push_back({S("切り取り"), [this] { set_clip(S("cut")); }, true, false});
            m.push_back({S("コピー"), [this] { set_clip(S("copy")); }, true, false});
            if (!clip_mode.isEmpty() && ents.size() == 1 && ents[0].is_dir) { QString p = ents[0].path; m.push_back({S("このフォルダに貼り付け"), [this, p] { paste(p); }, true, false}); }
            else if (!clip_mode.isEmpty() && here) m.push_back({S("貼り付け"), [this] { paste(); }, true, false});
            m.push_back(sep);
            if (ents.size() == 1) m.push_back({S("名前の変更"), [this] { rename_sel(); }, true, false});
            m.push_back({S("削除…"), [this] { delete_sel(); }, true, false});
        }
        m.push_back(sep);
        m.push_back({S("プロパティ"), [this] { properties(); }, true, false});
    } else {
        m.push_back({S("新しいフォルダ"), [this] { new_folder(); }, here, false});
        m.push_back({S("貼り付け"), [this] { paste(); }, here && !clip_mode.isEmpty(), false});
        m.push_back(sep);
        m.push_back({S("PCからファイルを追加…"), [this] { upload(S("files")); }, here, false});
        m.push_back({S("PCからフォルダを追加…"), [this] { upload(S("folder")); }, here, false});
        m.push_back(sep);
        m.push_back({S("更新"), [this] { reload(); }, true, false});
    }
    while (!m.empty() && m[0].sep) m.erase(m.begin());
    return m;
}
void App::show_menu(const QPoint &pos) {
    // 右クリックはボタンを離してからメニューを出す(押した位置の真下の項目が実行されるのを防ぐ)
    popup(lv->viewport()->mapToGlobal(pos + QPoint(2, 2)), menu_spec());
}

// ---------------------------------------------------------------- 窓: 枠なしのときの縁 (ドラッグでサイズ変更)・初回描画のログ・閉じる
int App::edgeAt(const QPoint &g) {
    if (!frameless || isMaximized() || isFullScreen()) return 0;
    QRect r = frameGeometry();
    const int m = 6;
    int e = 0;
    if (g.x() >= r.left() && g.x() < r.left() + m) e |= Qt::LeftEdge;
    if (g.x() <= r.right() && g.x() > r.right() - m) e |= Qt::RightEdge;
    if (g.y() >= r.top() && g.y() < r.top() + m) e |= Qt::TopEdge;
    if (g.y() <= r.bottom() && g.y() > r.bottom() - m) e |= Qt::BottomEdge;
    if (!r.contains(g)) return 0;
    return e;
}
bool App::eventFilter(QObject *o, QEvent *e) {
    if (o == search && e->type() == QEvent::KeyPress && static_cast<QKeyEvent *>(e)->key() == Qt::Key_Escape) { leave_search(true); return true; }
    if (o == this && e->type() == QEvent::Paint && !first_paint_logged) {
        first_paint_logged = true;
        QTimer::singleShot(0, this, [] { tlog(S("最初の描画完了")); });
    }
    if (frameless && (e->type() == QEvent::MouseMove || e->type() == QEvent::MouseButtonPress || e->type() == QEvent::HoverMove)) {
        QWidget *w = qobject_cast<QWidget *>(o);
        if (w && w->window() == this) {
            QPoint g = QCursor::pos();
            if (e->type() == QEvent::MouseMove || e->type() == QEvent::MouseButtonPress) g = static_cast<QMouseEvent *>(e)->globalPosition().toPoint();
            int ed = edgeAt(g);
            if (e->type() == QEvent::MouseButtonPress && ed && static_cast<QMouseEvent *>(e)->button() == Qt::LeftButton && windowHandle()) {
                windowHandle()->startSystemResize(Qt::Edges(ed));
                return true;
            }
            if (ed && !(static_cast<QMouseEvent *>(e)->buttons())) {
                Qt::CursorShape cs = (ed == int(Qt::LeftEdge | Qt::TopEdge) || ed == int(Qt::RightEdge | Qt::BottomEdge)) ? Qt::SizeFDiagCursor
                                   : (ed == int(Qt::RightEdge | Qt::TopEdge) || ed == int(Qt::LeftEdge | Qt::BottomEdge)) ? Qt::SizeBDiagCursor
                                   : (ed & (Qt::LeftEdge | Qt::RightEdge)) ? Qt::SizeHorCursor : Qt::SizeVerCursor;
                if (edgeCursor) QGuiApplication::changeOverrideCursor(QCursor(cs)); else QGuiApplication::setOverrideCursor(QCursor(cs));
                edgeCursor = true;
            } else if (edgeCursor && !ed) { QGuiApplication::restoreOverrideCursor(); edgeCursor = false; }
        }
    }
    return QWidget::eventFilter(o, e);
}
void App::closeEvent(QCloseEvent *e) { cancel->store(true); QWidget::closeEvent(e); }
void App::changeEvent(QEvent *e) {
    if (e->type() == QEvent::WindowStateChange && frameless) {
        int m = (isMaximized() || isFullScreen()) ? 0 : 1;
        layout()->setContentsMargins(m, m, m, m);
        update();
    }
    QWidget::changeEvent(e);
}
void App::paintEvent(QPaintEvent *e) {
    QWidget::paintEvent(e);
    QPainter p(this);
    p.fillRect(rect(), col("bg"));
    if (frameless && !isMaximized() && !isFullScreen()) {
        p.setPen(col("frame"));
        p.drawRect(rect().adjusted(0, 0, -1, -1));
    }
}

// ---------------------------------------------------------------- テスト用の隠しフック
// WALKMAN_TEST_SCRIPT=<ファイル> で、1行1命令の台本を実行する (自動テスト・スクリーンショット用。通常の利用では使わない)
static QString jsq(const QString &s) { return jsonStr(s); }
QString App::dump() {
    QStringList f;
    auto add = [&](const char *k, const QString &v) { f << jsq(S(k)) + S(": ") + v; };
    auto str = [&](const char *k, const QString &v) { add(k, jsq(v)); };
    auto bl = [&](const char *k, bool v) { add(k, v ? S("true") : S("false")); };
    auto arr = [](const QStringList &l) { QStringList o; for (auto &x : l) o << jsq(x); return S("[") + o.join(S(", ")) + S("]"); };
    str("page", cur_page); str("mode", mode); str("title", head->title->text()); str("window_title", windowTitle());
    str("dev_dot", dev_dot->text()); str("dev_dot_cls", dev_dot->property("cls").toStringList().join(S(" "))); str("dev_name", dev_name->text());
    str("usage", usage_lbl->text()); add("usage_frac", QString::number(usage_bar->frac, 'f', 4));
    str("status", status_lbl->text()); add("bar", QString::number(bar->frac, 'f', 4)); bl("busy", busy);
    bl("stop_enabled", stop_btn->isEnabled()); bl("go_enabled", go_btn->isEnabled());
    QStringList ci; for (int i = 0; i < combo->count(); i++) ci << combo->itemText(i);
    add("combo", arr(ci)); add("combo_index", QString::number(combo->currentIndex()));
    str("summary", summary->text()); add("sources", arr(sources)); bl("src_empty", src_empty->isVisible() || (!src_empty->isHidden() && !isVisible()));
    str("lay_hint", lay_hint->text()); bl("order_enabled", cb_order->isEnabled());
    str("layout", layout_key()); str("order", order_key());
    str("cur", cur); QStringList vn; for (auto &e : view) vn << e.disp; add("view", arr(vn));
    QStringList sn; for (auto &e : sel_entries()) sn << e.disp; add("selected", arr(sn));
    str("lib_summary", lib_summary->text()); str("sel_lbl", sel_lbl->text()); str("lib_empty", lib_empty->isHidden() ? QString() : lib_empty->text());
    QStringList cr; for (int i = 0; i < crumbs_l->count(); i++) if (auto *w = crumbs_l->itemAt(i)->widget()) { if (auto *b = qobject_cast<QPushButton *>(w)) cr << b->text(); else if (auto *l = qobject_cast<QLabel *>(w)) cr << l->text(); }
    add("crumbs", arr(cr));
    QStringList ch; for (auto &kv : col_btns) ch << kv.first + S("=") + kv.second->text(); add("cols", arr(ch));
    QStringList ac; for (auto &kv : act) ac << kv.first + S("=") + (kv.second->isEnabled() ? S("1") : S("0")); add("actions", arr(ac));
    bl("back", b_back->isEnabled()); bl("fwd", b_fwd->isEnabled()); bl("up", b_up->isEnabled());
    str("clip", clip_mode); add("clip_paths", arr(clip_paths));
    QStringList cv; for (auto &it : conv_items) cv << pname(it->path) + S("|") + it->w_dur->text() + S("|") + it->w_st->text() + S("|") + it->state + S("|") + it->w_st->toolTip().replace(QLatin1Char('\n'), S(" / "));
    add("conv", arr(cv)); str("conv_summary", conv_summary->text()); bl("conv_btn", conv_btn->isEnabled());
    bl("notice", !conv_notice.wrap->isHidden()); bl("br_row", !conv_br_row->isHidden()); str("conv_hint", conv_hint->text()); str("conv_out_sub", conv_out_sub->text());
    str("conv_fmt", conv_fmt()); add("conv_br", QString::number(conv_bitrate())); str("conv_out_mode", conv_out_mode());
    bl("conv_lib", sw_conv_lib->isChecked()); bl("conv_queue", sw_conv_queue->isChecked()); bl("conv_empty", !conv_empty->isHidden());
    str("log", log_text()); add("dialogs", arr(dialogs_seen)); add("menu", arr(last_menu)); str("theme_tip", theme_btn->toolTip());
    add("geometry", QString::asprintf("[%d, %d, %d, %d]", geometry().x(), geometry().y(), width(), height()));
    return S("{") + f.join(S(", ")) + S("}");
}
void App::run_test(const QString &path) {
    testing = true;
    bool ok;
    QStringList lines = QString::fromUtf8(readAll(path, &ok)).split(QLatin1Char('\n'));
    auto pc = std::make_shared<int>(0);
    auto ls = std::make_shared<QStringList>(lines);
    auto step = std::make_shared<std::function<void()>>();
    auto out = [](const QString &s) { outw(stdout, s + S("\n")); fflush(stdout); };
    auto findRow = [this](const QString &name) { for (int i = 0; i < (int)view.size(); i++) if (view[i].disp == name || view[i].name == name) return i; return -1; };
    *step = [=] {
        while (*pc < ls->size()) {
            QString line = pystrip((*ls)[*pc]); (*pc)++;
            if (line.isEmpty() || line.startsWith(QLatin1Char('#'))) continue;
            QStringList a = line.split(QLatin1Char(' '));
            QString cmd = a.takeFirst(), rest = a.join(QLatin1Char(' '));
            auto next = [step](int ms) { QTimer::singleShot(ms, g_app, [step] { (*step)(); }); };
            if (cmd == S("wait")) { next(rest.toInt()); return; }
            if (cmd == S("waitidle") || cmd == S("waitdev") || cmd == S("waitprobe")) {
                double limit = monotonic() + (rest.isEmpty() ? 30 : rest.toDouble());
                auto chk = std::make_shared<std::function<void()>>();
                *chk = [=] {
                    bool done;
                    if (cmd == S("waitdev")) done = current_device() != nullptr;
                    else if (cmd == S("waitprobe")) { done = true; for (auto &it : conv_items) if (!it->info) done = false; }
                    else done = !busy && lib_empty->text() != S("読み込み中…") && lib_empty->text() != S("検索中…") && !polling;
                    if (done || monotonic() > limit) { if (!done) out(S("TIMEOUT ") + cmd); QTimer::singleShot(50, g_app, [step] { (*step)(); }); }
                    else QTimer::singleShot(50, g_app, [chk] { (*chk)(); });
                };
                (*chk)();
                return;
            }
            if (cmd == S("echo")) out(rest);
            else if (cmd == S("tree")) {      // tree <ラベル> <パス>: 配下のファイル一覧
                QString label = a.value(0), root = normPath(a.mid(1).join(QLatin1Char(' ')));
                std::vector<FileSz> fs; std::vector<QString> ds; walk_tree({root}, fs, ds);
                QStringList names; for (auto &x : fs) names << jsonStr(relTo(x.path, root)); for (auto &x : ds) if (x != root) names << jsonStr(relTo(x, root) + S("/"));
                std::sort(names.begin(), names.end());
                out(S("TREE ") + label + S(" [") + names.join(S(", ")) + S("]"));
            }
            else if (cmd == S("dump")) out(S("DUMP ") + rest + S(" ") + dump());
            else if (cmd == S("fonts")) { for (QLabel *l : findChildren<QLabel *>()) if (l->isVisible()) { QFontInfo fi(l->font()); out(S("FONT ") + l->text().left(20) + QString::asprintf(" w=%d fiw=%d pt=%.1f ", (int)l->font().weight(), (int)fi.weight(), fi.pointSizeF()) + fi.styleName() + S(" ") + l->property("cls").toStringList().join(S(","))); } }
            else if (cmd == S("page")) show_page(rest);
            else if (cmd == S("theme")) set_theme(rest);
            else if (cmd == S("shot")) { grab().save(rest); out(S("SHOT ") + rest); }
            else if (cmd == S("shotscreen")) { QGuiApplication::primaryScreen()->grabWindow(0).save(rest); out(S("SHOT ") + rest); }
            else if (cmd == S("resize")) resize(a.value(0).toInt(), a.value(1).toInt());
            else if (cmd == S("move")) move(a.value(0).toInt(), a.value(1).toInt());
            else if (cmd == S("answer")) answers[a.value(0)].push_back(a.mid(1).join(QLatin1Char(' ')));
            else if (cmd == S("quit")) { fflush(stdout); QApplication::quit(); return; }
            else if (cmd == S("rowrect")) {
                int r = findRow(rest);
                if (r >= 0) { QRect rr = lv->visualRect(store->index(r)); QPoint g = lv->viewport()->mapToGlobal(rr.center()); out(QString::asprintf("ROWRECT %d %d", g.x(), g.y())); }
                else out(S("ROWRECT none"));
            } else if (cmd == S("call")) {
                QString n = a.value(0); QStringList x = a.mid(1); QString xs = x.join(QLatin1Char(' '));
                QStringList px = xs.split(QLatin1Char('|'), Qt::SkipEmptyParts);
                if (n == S("add_src")) add_src(px);
                else if (n == S("clear_src")) clear_src();
                else if (n == S("select_src")) { src_list->clearSelection(); for (int i = 0; i < src_list->count(); i++) if (px.contains(src_list->item(i)->data(Qt::UserRole).toString())) src_list->item(i)->setSelected(true); }
                else if (n == S("remove_src")) remove_src();
                else if (n == S("start_transfer")) start_transfer();
                else if (n == S("cancel")) cancel->store(true);
                else if (n == S("navigate")) navigate(xs == S("None") ? QString() : normPath(xs));
                else if (n == S("back")) go_back(); else if (n == S("fwd")) go_forward(); else if (n == S("up")) go_up();
                else if (n == S("reload")) reload(); else if (n == S("sort")) set_sort(xs);
                else if (n == S("search")) search->setText(xs);
                else if (n == S("search_enter")) do_search();
                else if (n == S("search_esc")) leave_search(true);
                else if (n == S("select")) { lv->clearSelection(); for (auto &nm : px) { int r = findRow(nm); if (r >= 0) lv->selectionModel()->select(store->index(r), QItemSelectionModel::Select); } }
                else if (n == S("select_all")) select_all();
                else if (n == S("newdir")) new_folder(); else if (n == S("rename")) rename_sel(); else if (n == S("delete")) delete_sel();
                else if (n == S("cut")) set_clip(S("cut")); else if (n == S("copy")) set_clip(S("copy"));
                else if (n == S("paste")) paste(xs);
                else if (n == S("download")) download(); else if (n == S("upload")) upload(xs); else if (n == S("props")) properties();
                else if (n == S("open")) open_selection();
                else if (n == S("move")) { auto s = sel_entries(); move_entries(s, xs); }
                else if (n == S("menu")) { int r = findRow(xs); QRect rr = r >= 0 ? lv->visualRect(store->index(r)) : QRect(20, lv->viewport()->height() - 20, 1, 1);
                    if (r >= 0) { if (!lv->selectionModel()->isRowSelected(r, QModelIndex())) lv->selectOnly(r); } else lv->clearSelection();
                    show_menu(rr.center()); }
                else if (n == S("menuclose")) { if (menu) menu->close(); }
                else if (n == S("upload_menu")) upload_menu();
                else if (n == S("key")) {
                    int k = x.value(0) == S("Delete") ? Qt::Key_Delete : x.value(0) == S("F2") ? Qt::Key_F2 : x.value(0) == S("F5") ? Qt::Key_F5 : x.value(0) == S("BackSpace") ? Qt::Key_Backspace :
                            x.value(0) == S("Return") ? Qt::Key_Return : x.value(0) == S("Escape") ? Qt::Key_Escape : x.value(0) == S("Left") ? Qt::Key_Left : x.value(0) == S("Right") ? Qt::Key_Right :
                            x.value(0).size() == 1 ? (int)x.value(0).toUpper()[0].unicode() : 0;
                    Qt::KeyboardModifiers mods; for (auto &mm : x.mid(1)) { if (mm == S("ctrl")) mods |= Qt::ControlModifier; if (mm == S("shift")) mods |= Qt::ShiftModifier; if (mm == S("alt")) mods |= Qt::AltModifier; }
                    lv->setFocus();
                    QKeyEvent ev(QEvent::KeyPress, k, mods); QApplication::sendEvent(lv, &ev);
                }
                else if (n == S("add_conv")) add_conv(px);
                else if (n == S("drop_conv")) { QList<QUrl> u; for (auto &p : px) u << QUrl::fromLocalFile(p); conv_drop(u); }
                else if (n == S("start_convert")) start_convert();
                else if (n == S("clear_conv")) clear_conv();
                else if (n == S("remove_conv")) { for (auto &it : conv_items) if (pname(it->path) == xs) { remove_conv(it); break; } }
                else if (n == S("conv_fmt")) cb_conv_fmt->setCurrentIndex(CONVERT_FORMATS.indexOf(xs));
                else if (n == S("conv_br")) { for (int i = 0; i < (int)CONVERT_BITRATES.size(); i++) if (CONVERT_BITRATES[i] == xs.toInt()) cb_conv_br->setCurrentIndex(i); }
                else if (n == S("conv_out")) cb_conv_out->setCurrentIndex(xs.toInt());
                else if (n == S("conv_pick")) choose_conv_dir();
                else if (n == S("switch")) {
                    Switch *sw = xs.startsWith(S("audio")) ? sw_audio : xs.startsWith(S("video")) ? sw_video : xs.startsWith(S("image")) ? sw_image : xs.startsWith(S("skip")) ? sw_skip :
                                 xs.startsWith(S("conv_lib")) ? sw_conv_lib : sw_conv_queue;
                    sw->setChecked(xs.endsWith(S("1")));
                }
                else if (n == S("layout")) cb_layout->setCurrentIndex(LAYOUTS.indexOf(xs));
                else if (n == S("order")) cb_order->setCurrentIndex(ARTIST_KEYS.indexOf(xs));
                else if (n == S("combo")) combo->setCurrentIndex(xs.toInt());
                else if (n == S("refresh")) force_refresh();
                else if (n == S("choose_dest")) choose_dest();
                else if (n == S("toggle_theme")) toggle_theme();
                else if (n == S("crumb")) { int want = xs.toInt(), k = 0; for (int i = 0; i < crumbs_l->count(); i++) if (auto *b = qobject_cast<QPushButton *>(crumbs_l->itemAt(i)->widget())) { if (k++ == want) { b->click(); break; } } }
                else if (n == S("press")) {   // ボタンを文字で探して押す
                    for (QPushButton *b : findChildren<QPushButton *>()) if (b->text() == xs && b->isVisible()) { b->click(); break; }
                }
                else out(S("UNKNOWN call ") + n);
            } else out(S("UNKNOWN ") + cmd);
        }
        fflush(stdout);
    };
    (*step)();
}

// ---------------------------------------------------------------- main
int main(int argc, char **argv) {
    QStringList args;
    for (int i = 1; i < argc; i++) args << QString::fromLocal8Bit(argv[i]);
    g_prog = pname(QString::fromLocal8Bit(argv[0]));
    if (g_prog.isEmpty()) g_prog = S("walkman-transfer");
    Args a = parse_args(args);
    if (a.has_extract) { QCoreApplication app(argc, argv); int rc = run_extract_cli(a); fflush(stdout); fflush(stderr); return rc; }
    if (a.cli || a.list_devices || a.ls || !a.pull.isEmpty() || a.rm) { QCoreApplication app(argc, argv); int rc = run_cli(a); fflush(stdout); fflush(stderr); return rc; }
    // WALKMAN_TK / WALKMAN_NO_IME は 0.7.0 の Python 版の切替用。1.0.0 では何もしない (指定されていても無視)
    if (qgetenv("DISPLAY").isEmpty() && qgetenv("WAYLAND_DISPLAY").isEmpty() && qgetenv("QT_QPA_PLATFORM").isEmpty()) {
        errln(S("画面 (Wayland / X11) に接続できません。CLI は --cli を付けて使ってください (--help で一覧)。"));
        return 1;
    }
    QGuiApplication::setDesktopFileName(S("walkman-transfer"));   // Wayland の app_id = .desktop ファイル名 (タスクバーのアイコン用)
    QApplication app(argc, argv);
    QApplication::setApplicationName(S("walkman-transfer"));
    QApplication::setStyle(QStyleFactory::create(S("Fusion")));    // KDE の Breeze などに左右されず同じ見た目にする
    QFont f;
    f.setFamilies({S("Noto Sans CJK JP"), S("Noto Sans JP"), S("Source Han Sans"), S("IPAexGothic"), S("IPAGothic"), S("sans-serif")});
    f.setPointSizeF(10);
    QApplication::setFont(f);
    {
        QFontMetricsF m(f);
        g_cw = (m.horizontalAdvance(S("abcdefghijklmnopqrstuvwxyz")) / 26.0 + m.horizontalAdvance(S("0123456789")) / 10.0) / 2.0;
        if (!(g_cw > 3 && g_cw < 20)) g_cw = 7.0;
    }
    tlog(S("Qt 読み込み完了"));
    App *w = new App;
    app.installEventFilter(w);
    w->installEventFilter(w);
    w->show();
    // デバイス検出は画面が出てから(起動を待たせない)
    QTimer::singleShot(200, w, [w] { w->poll_devices(false, true); });
    QByteArray ts = qgetenv("WALKMAN_TEST_SCRIPT");
    if (!ts.isEmpty()) QTimer::singleShot(300, w, [w, ts] { w->run_test(QString::fromLocal8Bit(ts)); });
    int rc = app.exec();
    fflush(stdout); fflush(stderr);
    _exit(rc);     // 裏のスレッド (MTP の一覧など) を待たずに終わる (0.7.0 の daemon スレッドと同じ)
}
