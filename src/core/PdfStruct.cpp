#include "PdfStruct.h"

#include <QElapsedTimer>
#include <QFile>
#include <QFileInfo>
#include <QMutexLocker>
#include <QStringList>
#include <QtMath>
#include <algorithm>
#include <cmath>
#include <cstring>
#include <zlib.h>

namespace pdfstruct {

namespace {

inline bool isWs(char c) {
    return c == ' ' || c == '\n' || c == '\r' || c == '\t' || c == '\f' || c == '\0';
}
inline bool isDelim(char c) {
    return c == '(' || c == ')' || c == '<' || c == '>' || c == '[' || c == ']'
        || c == '{' || c == '}' || c == '/' || c == '%';
}
inline bool isReg(char c) { return !isWs(c) && !isDelim(c); }

void skipWs(const QByteArray& d, int* p) {
    int i = *p;
    const int n = d.size();
    while (i < n) {
        const char c = d[i];
        if (isWs(c)) { ++i; continue; }
        if (c == '%') {                       // chú thích tới hết dòng
            while (i < n && d[i] != '\n' && d[i] != '\r') ++i;
            continue;
        }
        break;
    }
    *p = i;
}

QByteArray readRegular(const QByteArray& d, int* p) {
    const int n = d.size();
    int i = *p;
    const int s = i;
    while (i < n && isReg(d[i])) ++i;
    *p = i;
    return d.mid(s, i - s);
}

// ── giải nén ────────────────────────────────────────────────────────────────
QByteArray inflateAll(const QByteArray& in, bool raw) {
    QByteArray out;
    if (in.isEmpty()) return out;
    z_stream zs{};
    if (inflateInit2(&zs, raw ? -15 : 15) != Z_OK) return out;
    zs.next_in  = reinterpret_cast<Bytef*>(const_cast<char*>(in.constData()));
    zs.avail_in = uInt(in.size());
    char buf[65536];
    for (int guard = 0; guard < 100000; ++guard) {
        zs.next_out  = reinterpret_cast<Bytef*>(buf);
        zs.avail_out = uInt(sizeof(buf));
        const int ret = inflate(&zs, Z_NO_FLUSH);
        const int got = int(sizeof(buf) - zs.avail_out);
        if (got > 0) out.append(buf, got);
        if (ret == Z_STREAM_END) break;
        if (ret != Z_OK && ret != Z_BUF_ERROR) break;
        if (zs.avail_in == 0 && got == 0) break;
    }
    inflateEnd(&zs);
    return out;
}

// Predictor PNG (>=10) / TIFF (2). Chỉ hỗ trợ bpc 8 và 1/2/4 theo bit.
QByteArray applyPredictor(const QByteArray& in, int predictor, int colors, int bpc, int columns) {
    if (predictor < 2 || columns <= 0) return in;
    const int bpp = qMax(1, (colors * bpc + 7) / 8);         // byte mỗi pixel
    const int rowBytes = (colors * bpc * columns + 7) / 8;
    if (rowBytes <= 0) return in;
    if (predictor == 2) {                                    // TIFF: cộng dồn theo chiều ngang
        if (bpc != 8) return in;
        QByteArray out = in;
        for (int r = 0; r + rowBytes <= out.size(); r += rowBytes) {
            for (int i = bpp; i < rowBytes; ++i)
                out[r + i] = char((uchar(out[r + i]) + uchar(out[r + i - bpp])) & 0xFF);
        }
        return out;
    }
    // PNG: mỗi hàng có 1 byte filter
    QByteArray out;
    out.reserve(in.size());
    QByteArray prev(rowBytes, '\0');
    int pos = 0;
    while (pos + 1 + rowBytes <= in.size()) {
        const int ft = uchar(in[pos]);
        const char* src = in.constData() + pos + 1;
        QByteArray row(rowBytes, '\0');
        for (int i = 0; i < rowBytes; ++i) {
            const int x = uchar(src[i]);
            const int a = (i >= bpp) ? uchar(row[i - bpp]) : 0;
            const int b = uchar(prev[i]);
            const int c = (i >= bpp) ? uchar(prev[i - bpp]) : 0;
            int v = x;
            switch (ft) {
            case 1: v = x + a; break;
            case 2: v = x + b; break;
            case 3: v = x + ((a + b) >> 1); break;
            case 4: {
                const int pa = std::abs(b - c), pb = std::abs(a - c), pc = std::abs(a + b - 2 * c);
                const int pr = (pa <= pb && pa <= pc) ? a : (pb <= pc ? b : c);
                v = x + pr;
                break;
            }
            default: break;
            }
            row[i] = char(v & 0xFF);
        }
        out.append(row);
        prev = row;
        pos += 1 + rowBytes;
    }
    return out;
}

QByteArray asciiHexDecode(const QByteArray& in) {
    QByteArray out;
    int hi = -1;
    for (char c : in) {
        int v = -1;
        if (c >= '0' && c <= '9') v = c - '0';
        else if (c >= 'a' && c <= 'f') v = c - 'a' + 10;
        else if (c >= 'A' && c <= 'F') v = c - 'A' + 10;
        else if (c == '>') break;
        else continue;
        if (hi < 0) { hi = v; continue; }
        out.append(char((hi << 4) | v));
        hi = -1;
    }
    if (hi >= 0) out.append(char(hi << 4));
    return out;
}

QByteArray ascii85Decode(const QByteArray& in) {
    QByteArray out;
    quint32 acc = 0;
    int n = 0;
    for (char c : in) {
        if (c == '~') break;
        if (c == 'z' && n == 0) { out.append(QByteArray(4, '\0')); continue; }
        if (c < '!' || c > 'u') continue;
        acc = acc * 85 + quint32(c - '!');
        if (++n == 5) {
            for (int i = 3; i >= 0; --i) out.append(char((acc >> (8 * i)) & 0xFF));
            acc = 0; n = 0;
        }
    }
    if (n > 1) {
        for (int i = n; i < 5; ++i) acc = acc * 85 + 84;
        QByteArray tmp;
        for (int i = 3; i >= 0; --i) tmp.append(char((acc >> (8 * i)) & 0xFF));
        out.append(tmp.left(n - 1));
    }
    return out;
}

// Ma trận 3×2 (a b c d e f) — nhân phải: kết quả = m × n, đúng thứ tự PDF.
struct Mat {
    double a = 1, b = 0, c = 0, d = 1, e = 0, f = 0;
    static Mat mul(const Mat& m, const Mat& n) {
        Mat r;
        r.a = m.a * n.a + m.b * n.c;
        r.b = m.a * n.b + m.b * n.d;
        r.c = m.c * n.a + m.d * n.c;
        r.d = m.c * n.b + m.d * n.d;
        r.e = m.e * n.a + m.f * n.c + n.e;
        r.f = m.e * n.b + m.f * n.d + n.f;
        return r;
    }
    QPointF apply(double x, double y) const { return QPointF(a * x + c * y + e, b * x + d * y + f); }
    double scaleX() const { return std::sqrt(a * a + b * b); }
    double scaleY() const { return std::sqrt(c * c + d * d); }
    double scale()  const { return (scaleX() + scaleY()) / 2.0; }
};

QString colorHex(const QColor& c) {
    if (!c.isValid()) return QString();
    return QStringLiteral("#%1%2%3")
        .arg(c.red(), 2, 16, QLatin1Char('0'))
        .arg(c.green(), 2, 16, QLatin1Char('0'))
        .arg(c.blue(), 2, 16, QLatin1Char('0'));
}

QColor cmykToColor(double c, double m, double y, double k) {
    const double r = 255.0 * (1 - c) * (1 - k);
    const double g = 255.0 * (1 - m) * (1 - k);
    const double b = 255.0 * (1 - y) * (1 - k);
    return QColor(int(std::lround(qBound(0.0, r, 255.0))), int(std::lround(qBound(0.0, g, 255.0))),
                  int(std::lround(qBound(0.0, b, 255.0))));
}

} // namespace

// ══════════════════════════════════════════════════════════════════════════════

ValuePtr Value::get(const char* key) const {
    auto it = dict.find(QByteArray(key));
    return it == dict.end() ? ValuePtr() : it.value();
}

RawDoc::RawDoc() = default;
RawDoc::~RawDoc() = default;

bool RawDoc::load(const QString& path, QString* err) {
    m_path = path;
    m_ok = false;
    m_objOffsets.clear();
    m_cache.clear();
    m_decoded.clear();
    m_pages.clear();
    m_pagesBuilt = false;

    QFile f(path);
    if (!f.open(QIODevice::ReadOnly)) {
        if (err) *err = QStringLiteral("cannot open: ") + f.errorString();
        return false;
    }
    // Trần 512 MB: bản vẽ lớn nhất từng gặp ~260 MB; quá nữa GB thì không đọc thô.
    const qint64 sz = f.size();
    if (sz <= 0 || sz > (512LL << 20)) {
        if (err) *err = QStringLiteral("file size out of range: %1").arg(sz);
        return false;
    }
    m_data = f.readAll();
    f.close();

    // %PDF-1.x ở đầu tệp (có thể lệch vài byte do rác BOM)
    const int hdr = m_data.indexOf("%PDF-");
    if (hdr >= 0 && hdr < 1024 && m_data.size() > hdr + 8) {
        m_verMajor = m_data[hdr + 5] - '0';
        m_verMinor = m_data[hdr + 7] - '0';
        if (m_verMajor < 1 || m_verMajor > 2) m_verMajor = 1;
        if (m_verMinor < 0 || m_verMinor > 9) m_verMinor = 4;
    }
    QString e;
    QElapsedTimer clk;                       // 🔴 đo để biết chỗ nào chậm trên tệp thật
    clk.start();
    if (!scanObjects(&e)) {
        if (err) *err = e;
        return false;
    }
    const qint64 tScan = clk.elapsed();
    expandObjectStreams();
    if (qEnvironmentVariableIsSet("TORREADER_RAW_DEBUG")) {
        fprintf(stderr, "[raw] %s bytes=%lld objs=%lld scan=%lldms expand=%lldms\n",
                qPrintable(QFileInfo(path).fileName()),
                static_cast<long long>(m_data.size()),
                static_cast<long long>(m_objOffsets.size()),
                static_cast<long long>(tScan), static_cast<long long>(clk.elapsed() - tScan));
        fflush(stderr);
    }
    m_ok = true;
    return true;
}

// Quét "N G obj" trên toàn tệp. Bản ghi SAU thắng (đúng luật incremental update).
bool RawDoc::scanObjects(QString* err) {
    const char* d = m_data.constData();
    const int n = m_data.size();
    int found = 0;
    for (int i = 0; i + 3 < n; ++i) {
        if (d[i] != 'o' || d[i + 1] != 'b' || d[i + 2] != 'j') continue;
        if (i + 3 < n && isReg(d[i + 3])) continue;
        // lùi lại: "N G obj"
        int p = i - 1;
        while (p >= 0 && isWs(d[p])) --p;
        int genEnd = p + 1;
        while (p >= 0 && d[p] >= '0' && d[p] <= '9') --p;
        if (p + 1 >= genEnd) continue;
        const int gen = QByteArray(d + p + 1, genEnd - p - 1).toInt();
        while (p >= 0 && isWs(d[p])) --p;
        int numEnd = p + 1;
        while (p >= 0 && d[p] >= '0' && d[p] <= '9') --p;
        if (p + 1 >= numEnd) continue;
        const int num = QByteArray(d + p + 1, numEnd - p - 1).toInt();
        if (num <= 0) continue;
        (void)gen;
        m_objOffsets.insert(num, i + 3);     // offset ngay sau "obj"
        ++found;
    }
    if (found == 0) {
        if (err) *err = QStringLiteral("no PDF objects found (not a PDF?)");
        return false;
    }
    return true;
}

bool RawDoc::expandObjectStreams() {
    // Object stream: /Type /ObjStm, /N số object, /First offset bảng (num,off)
    // 🔴 KHÔNG gọi obj() cho MỌI object: obj() giải nén ngay stream ⇒ với tệp 256 MB
    // sẽ giải nén toàn bộ ảnh chỉ để tìm ObjStm. Ngó 600 byte đầu của từng object
    // trước, chỉ object nào có chữ "ObjStm" mới parse.
    QVector<int> streams;
    for (auto it = m_objOffsets.constBegin(); it != m_objOffsets.constEnd(); ++it)
        if (it.value() >= 0) streams.append(it.key());
    std::sort(streams.begin(), streams.end());
    for (int num : streams) {
        auto offIt = m_objOffsets.constFind(num);
        if (offIt == m_objOffsets.constEnd()) continue;
        const int off = offIt.value();
        if (off < 0 || off >= m_data.size()) continue;
        const int probeLen = qMin(600, m_data.size() - off);
        if (m_data.mid(off, probeLen).indexOf("ObjStm") < 0) continue;
        ValuePtr v = obj(num);
        if (!v || v->type != VType::Stream) continue;
        ValuePtr type = v->get("Type");
        if (!type || type->name() != QLatin1String("ObjStm")) continue;
        ValuePtr nV = resolve(v->get("N"));
        ValuePtr firstV = resolve(v->get("First"));
        if (!nV || !firstV) continue;
        const int cnt = int(nV->toNum());
        const int first = int(firstV->toNum());
        if (cnt <= 0 || cnt > 100000 || first < 0 || first >= v->stream.size()) continue;
        // bảng header
        QVector<QPair<int, int>> entries;
        int p = 0;
        for (int i = 0; i < cnt; ++i) {
            skipWs(v->stream, &p);
            const int s1 = p;
            while (p < v->stream.size() && v->stream[p] >= '0' && v->stream[p] <= '9') ++p;
            const int onum = v->stream.mid(s1, p - s1).toInt();
            skipWs(v->stream, &p);
            const int s2 = p;
            while (p < v->stream.size() && v->stream[p] >= '0' && v->stream[p] <= '9') ++p;
            const int ooff = v->stream.mid(s2, p - s2).toInt();
            entries.append({ onum, ooff });
        }
        for (const auto& e : entries) {
            if (e.first <= 0) continue;
            if (m_objOffsets.contains(e.first)) continue;   // object trực tiếp thắng
            int pos = first + e.second;
            if (pos < 0 || pos >= v->stream.size()) continue;
            int endPos = pos;
            ValuePtr ov = parseObjectAt(pos, &endPos);
            if (!ov) continue;
            m_cache.insert(e.first, ov);
            m_objOffsets.insert(e.first, -1);               // đánh dấu "đã có"
        }
    }
    return true;
}

ValuePtr RawDoc::resolve(const ValuePtr& v) const {
    if (!v) return ValuePtr();
    if (v->type != VType::Ref) return v;
    return obj(v->refNum);
}

ValuePtr RawDoc::obj(int num) const {
    auto c = m_cache.constFind(num);
    if (c != m_cache.constEnd()) return c.value();
    auto o = m_objOffsets.constFind(num);
    if (o == m_objOffsets.constEnd()) return ValuePtr();
    const int pos = o.value();
    if (pos < 0) return ValuePtr();
    int endPos = pos;
    ValuePtr v = parseObjectAt(pos, &endPos);
    m_cache.insert(num, v);
    return v;
}

// ⚠️ Hàm này phân tích trên BẤT KỲ bộ đệm nào — KHÔNG dùng d. Bản đầu đọc
// thẳng d nên khi thông dịch content stream (bộ đệm riêng) nó đọc byte của
// TỆP ở vị trí của STREAM ⇒ hình học sai hoàn toàn (đo được: 14 đường kẻ thành 8
// đường rác 1×1 pt, bảng 6×5 không nhận ra).
static ValuePtr parseVal(const QByteArray& d, int* pos) {
    skipWs(d, pos);
    if (*pos >= d.size()) return ValuePtr();
    const char c = d[*pos];
    auto val = std::make_shared<Value>();

    if (c == '/') {                                  // Name
        ++(*pos);
        QByteArray nm;
        while (*pos < d.size() && isReg(d[*pos])) {
            if (d[*pos] == '#' && *pos + 2 < d.size()) {
                bool ok = false;
                const int hex = d.mid(*pos + 1, 2).toInt(&ok, 16);
                if (ok) { nm.append(char(hex)); *pos += 3; continue; }
            }
            nm.append(d[*pos]);
            ++(*pos);
        }
        val->type = VType::Name;
        val->bytes = nm;
        return val;
    }
    if (c == '(') {                                  // Literal string
        ++(*pos);
        QByteArray s;
        int depth = 1;
        while (*pos < d.size()) {
            const char ch = d[*pos];
            if (ch == '\\' && *pos + 1 < d.size()) {
                const char nx = d[*pos + 1];
                ++(*pos);
                switch (nx) {
                case 'n': s.append('\n'); break;
                case 'r': s.append('\r'); break;
                case 't': s.append('\t'); break;
                case 'b': s.append('\b'); break;
                case 'f': s.append('\f'); break;
                case '\n': break;
                case '\r': if (*pos + 1 < d.size() && d[*pos + 1] == '\n') ++(*pos); break;
                default:
                    if (nx >= '0' && nx <= '7') {
                        int v = nx - '0';
                        for (int k = 0; k < 2 && *pos + 1 < d.size()
                                        && d[*pos + 1] >= '0' && d[*pos + 1] <= '7'; ++k) {
                            ++(*pos);
                            v = v * 8 + (d[*pos] - '0');
                        }
                        s.append(char(v & 0xFF));
                    } else {
                        s.append(nx);
                    }
                }
                ++(*pos);
                continue;
            }
            if (ch == '(') { ++depth; s.append(ch); ++(*pos); continue; }
            if (ch == ')') {
                --depth;
                ++(*pos);
                if (depth == 0) break;
                s.append(ch);
                continue;
            }
            s.append(ch);
            ++(*pos);
        }
        val->type = VType::String;
        val->bytes = s;
        return val;
    }
    if (c == '<' && *pos + 1 < d.size() && d[*pos + 1] == '<') {   // Dict
        *pos += 2;
        val->type = VType::Dict;
        while (*pos < d.size()) {
            skipWs(d, pos);
            if (*pos + 1 < d.size() && d[*pos] == '>' && d[*pos + 1] == '>') {
                *pos += 2;
                break;
            }
            ValuePtr key = parseVal(d, pos);
            if (!key) break;
            if (key->type != VType::Name) {           // hỏng cú pháp ⇒ nhảy 1 byte
                ++(*pos);
                continue;
            }
            ValuePtr v = parseVal(d, pos);
            if (!v) break;
            val->dict.insert(key->bytes, v);
        }
        return val;
    }
    if (c == '<') {                                  // Hex string
        ++(*pos);
        const int s = *pos;
        while (*pos < d.size() && d[*pos] != '>') ++(*pos);
        val->type = VType::String;
        val->bytes = asciiHexDecode(d.mid(s, *pos - s));
        if (*pos < d.size()) ++(*pos);
        return val;
    }
    if (c == '[') {                                  // Array
        ++(*pos);
        val->type = VType::Array;
        while (*pos < d.size()) {
            skipWs(d, pos);
            if (*pos < d.size() && d[*pos] == ']') { ++(*pos); break; }
            ValuePtr v = parseVal(d, pos);
            if (!v) break;
            val->arr.append(v);
        }
        return val;
    }
    if ((c >= '0' && c <= '9') || c == '-' || c == '+' || c == '.') {   // Number (hoặc Ref)
        const int start = *pos;
        QByteArray tok = readRegular(d, pos);
        bool ok = false;
        const double num = tok.toDouble(&ok);
        if (!ok) { *pos = start + 1; return ValuePtr(); }
        // thử "num gen R"
        if (tok.indexOf('.') < 0 && tok.indexOf('-') < 0 && tok.indexOf('+') < 0) {
            int save = *pos;
            skipWs(d, &save);
            const int s2 = save;
            while (save < d.size() && d[save] >= '0' && d[save] <= '9') ++save;
            if (save > s2) {
                const int gen = d.mid(s2, save - s2).toInt();
                int save2 = save;
                skipWs(d, &save2);
                if (save2 < d.size() && d[save2] == 'R'
                    && (save2 + 1 >= d.size() || !isReg(d[save2 + 1]))) {
                    val->type = VType::Ref;
                    val->refNum = int(num);
                    val->refGen = gen;
                    *pos = save2 + 1;
                    return val;
                }
            }
        }
        val->type = VType::Number;
        val->num = num;
        return val;
    }
    // Keyword
    const QByteArray kw = readRegular(d, pos);
    if (kw.isEmpty()) { ++(*pos); return ValuePtr(); }
    if (kw == "true" || kw == "false") {
        val->type = VType::Bool;
        val->b = (kw == "true");
        return val;
    }
    if (kw == "null") { val->type = VType::Null; return val; }
    // toán tử lạ trong ngữ cảnh object ⇒ coi như null
    val->type = VType::Null;
    return val;
}

ValuePtr RawDoc::parseValueAt(int* pos) const { return parseVal(m_data, pos); }

ValuePtr RawDoc::parseObjectAt(int pos, int* endPos) const {
    int p = pos;
    ValuePtr v = parseValueAt(&p);
    if (endPos) *endPos = p;
    if (!v || !v->isDict()) return v;
    int q = p;
    skipWs(m_data, &q);
    if (q + 6 > m_data.size() || m_data.mid(q, 6) != "stream") return v;
    q += 6;
    if (q < m_data.size() && m_data[q] == '\r') ++q;
    if (q < m_data.size() && m_data[q] == '\n') ++q;
    const int dataStart = q;
    int len = -1;
    ValuePtr lenV = resolve(v->get("Length"));
    if (lenV && lenV->isNum()) len = int(lenV->toNum());
    int dataEnd = -1;
    if (len >= 0 && dataStart + len <= m_data.size()) {
        int after = dataStart + len;
        int probe = after;
        skipWs(m_data, &probe);
        if (probe + 9 <= m_data.size() && m_data.mid(probe, 9) == "endstream") dataEnd = after;
    }
    if (dataEnd < 0) {
        const int e = m_data.indexOf("endstream", dataStart);
        dataEnd = (e < 0) ? m_data.size() : e;
        // cắt bớt EOL trước "endstream"
        while (dataEnd > dataStart && (m_data[dataEnd - 1] == '\n' || m_data[dataEnd - 1] == '\r'))
            --dataEnd;
    }
    v->type = VType::Stream;
    v->stream = decodeStream(v, m_data.mid(dataStart, dataEnd - dataStart));
    if (endPos) {
        const int e = m_data.indexOf("endstream", dataEnd);
        *endPos = (e < 0) ? dataEnd : e + 9;
    }
    return v;
}

QByteArray RawDoc::decodeStream(const ValuePtr& d, const QByteArray& raw) const {
    if (!d) return QByteArray();
    QVector<QByteArray> filters;
    ValuePtr f = resolve(d->get("Filter"));
    if (f) {
        if (f->type == VType::Name) filters.append(f->bytes);
        else if (f->type == VType::Array)
            for (const ValuePtr& e : f->arr) {
                ValuePtr r = resolve(e);
                if (r && r->isName()) filters.append(r->bytes);
            }
    }
    QVector<ValuePtr> parms;
    ValuePtr dp = resolve(d->get("DecodeParms"));
    if (!dp) dp = resolve(d->get("DP"));
    if (dp) {
        if (dp->isDict()) parms.append(dp);
        else if (dp->type == VType::Array)
            for (const ValuePtr& e : dp->arr) parms.append(resolve(e));
    }
    QByteArray out = raw;
    for (int i = 0; i < filters.size(); ++i) {
        const QByteArray& fl = filters[i];
        if (fl == "FlateDecode" || fl == "Fl") {
            QByteArray dec = inflateAll(out, false);
            if (dec.isEmpty()) dec = inflateAll(out, true);       // deflate trần
            ValuePtr pm = (i < parms.size()) ? parms[i] : ValuePtr();
            if (pm && pm->isDict()) {
                ValuePtr pred = resolve(pm->get("Predictor"));
                ValuePtr col  = resolve(pm->get("Columns"));
                ValuePtr colr = resolve(pm->get("Colors"));
                ValuePtr bpc  = resolve(pm->get("BitsPerComponent"));
                const int pr = pred ? int(pred->toNum()) : 1;
                if (pr >= 2)
                    dec = applyPredictor(dec, pr,
                                         colr ? int(colr->toNum()) : 1,
                                         bpc ? int(bpc->toNum()) : 8,
                                         col ? int(col->toNum()) : 1);
            }
            out = dec;
        } else if (fl == "ASCIIHexDecode" || fl == "AHx") {
            out = asciiHexDecode(out);
        } else if (fl == "ASCII85Decode" || fl == "A85") {
            out = ascii85Decode(out);
        } else {
            return QByteArray();          // LZW/JPX/CCITT… không hỗ trợ ⇒ rỗng
        }
    }
    return out;
}

ValuePtr RawDoc::catalog() const {
    // /Root thường nằm trong trailer; quét thẳng object /Type /Catalog (rẻ, chịu lỗi).
    QVector<int> keys;
    for (auto it = m_objOffsets.constBegin(); it != m_objOffsets.constEnd(); ++it)
        keys.append(it.key());
    std::sort(keys.begin(), keys.end());
    for (int num : keys) {
        ValuePtr v = obj(num);
        if (!v || !v->isDict()) continue;
        ValuePtr t = resolve(v->get("Type"));
        if (t && t->isName() && t->bytes == "Catalog") return v;
    }
    return ValuePtr();
}

ValuePtr RawDoc::info() const {
    ValuePtr cat = catalog();
    if (!cat) return ValuePtr();
    return resolve(cat->get("Info"));
}

void RawDoc::collectPages(const ValuePtr& node, QVector<ValuePtr>* out, int depth) const {
    if (!node || depth > 64) return;
    ValuePtr t = resolve(node->get("Type"));
    const bool isPages = t && t->isName() && t->bytes == "Pages";
    if (!isPages) {
        // /Type /Page hoặc node không ghi Type nhưng có /MediaBox ⇒ coi là trang
        out->append(node);
        return;
    }
    ValuePtr kids = resolve(node->get("Kids"));
    if (!kids || kids->type != VType::Array) return;
    for (const ValuePtr& k : kids->arr) collectPages(resolve(k), out, depth + 1);
}

int RawDoc::pageCount() const {
    if (!m_pagesBuilt) {
        m_pagesBuilt = true;
        ValuePtr cat = catalog();
        if (cat) collectPages(resolve(cat->get("Pages")), &m_pages, 0);
    }
    return m_pages.size();
}

ValuePtr RawDoc::pageDict(int idx) const {
    if (idx < 0 || idx >= pageCount()) return ValuePtr();
    return m_pages[idx];
}

void RawDoc::inheritResources(const ValuePtr& node, ValuePtr* res, ValuePtr* mediaBox,
                              ValuePtr* cropBox, ValuePtr* rotate, int depth) const {
    if (!node || depth > 64) return;
    if (res && !*res)      { ValuePtr v = resolve(node->get("Resources")); if (v && v->isDict()) *res = v; }
    if (mediaBox && !*mediaBox) { ValuePtr v = resolve(node->get("MediaBox")); if (v && v->type == VType::Array) *mediaBox = v; }
    if (cropBox && !*cropBox)   { ValuePtr v = resolve(node->get("CropBox"));  if (v && v->type == VType::Array) *cropBox = v; }
    if (rotate && !*rotate)     { ValuePtr v = resolve(node->get("Rotate"));   if (v && v->isNum()) *rotate = v; }
    if (*res && *mediaBox && *cropBox && *rotate) return;
    ValuePtr parent = resolve(node->get("Parent"));
    if (parent) inheritResources(parent, res, mediaBox, cropBox, rotate, depth + 1);
}

ValuePtr RawDoc::pageResources(int idx) const {
    ValuePtr page = pageDict(idx);
    if (!page) return ValuePtr();
    ValuePtr res, mb, cb, rot;
    inheritResources(page, &res, &mb, &cb, &rot, 0);
    return res;
}

static QRectF rectFromArray(const ValuePtr& a, const QRectF& def) {
    if (!a || a->type != VType::Array || a->arr.size() < 4) return def;
    QVector<double> v;
    for (const ValuePtr& e : a->arr) v.append(e ? e->toNum() : 0.0);
    const double x0 = qMin(v[0], v[2]), y0 = qMin(v[1], v[3]);
    const double x1 = qMax(v[0], v[2]), y1 = qMax(v[1], v[3]);
    return QRectF(x0, y0, x1 - x0, y1 - y0);
}

QRectF RawDoc::mediaBox(int idx) const {
    ValuePtr page = pageDict(idx);
    if (!page) return QRectF(0, 0, 595, 842);
    ValuePtr res, mb, cb, rot;
    inheritResources(page, &res, &mb, &cb, &rot, 0);
    return rectFromArray(mb, QRectF(0, 0, 595, 842));
}

QRectF RawDoc::cropBox(int idx) const {
    ValuePtr page = pageDict(idx);
    if (!page) return mediaBox(idx);
    ValuePtr res, mb, cb, rot;
    inheritResources(page, &res, &mb, &cb, &rot, 0);
    const QRectF m = rectFromArray(mb, QRectF(0, 0, 595, 842));
    return rectFromArray(cb, m);
}

int RawDoc::rotate(int idx) const {
    ValuePtr page = pageDict(idx);
    if (!page) return 0;
    ValuePtr res, mb, cb, rot;
    inheritResources(page, &res, &mb, &cb, &rot, 0);
    int r = rot ? int(rot->toNum()) : 0;
    r %= 360;
    if (r < 0) r += 360;
    return r;
}

QByteArray RawDoc::pageContents(int idx) const {
    ValuePtr page = pageDict(idx);
    if (!page) return QByteArray();
    ValuePtr c = resolve(page->get("Contents"));
    QByteArray all;
    if (!c) return all;
    if (c->type == VType::Stream) return c->stream;
    if (c->type == VType::Array) {
        for (const ValuePtr& e : c->arr) {
            ValuePtr s = resolve(e);
            if (!s || s->type != VType::Stream) continue;
            all.append(s->stream);
            all.append('\n');
        }
    }
    return all;
}

// TR-AG7 muc 2 — cỡ NÉN của content stream, KHÔNG giải nén.
// 🔴 Bản đầu của hàm này đọc /Length rồi fallback về `stream.size()` — nhưng tệp
// Revit viết stream KHÔNG có /Length, và `stream` ở đây là dữ liệu ĐÃ giải nén
// ⇒ nó giải nén cả trang 58,8 MB chỉ để đo ⇒ càng chậm hơn cả quickStats.
// Nay: lấy offset của object trong dữ liệu thô rồi đo "stream…endstream".
qint64 RawDoc::rawContentBytes(int idx) const {
    ValuePtr page = pageDict(idx);
    if (!page) return 0;
    auto rawLenOf = [&](const ValuePtr& v) -> qint64 {
        if (!v) return 0;
        if (v->type == VType::Ref && v->refNum > 0) {
            const int off = m_objOffsets.value(v->refNum, -1);
            if (off > 0 && off < m_data.size()) {
                const int s = m_data.indexOf("stream", off);
                if (s > off && s - off < 4096) {          // "stream" phải ở ngay sau từ điển
                    const int e = m_data.indexOf("endstream", s + 6);
                    if (e > s) return qint64(e - s - 6);
                }
            }
        }
        ValuePtr r = resolve(v);
        if (r && r->type == VType::Stream) {
            ValuePtr L = resolve(r->get("Length"));
            if (L && L->isNum()) return qint64(L->num);
        }
        return 0;
    };
    ValuePtr c = page->get("Contents");
    if (!c) return 0;
    if (c->type == VType::Array) {
        qint64 total = 0;
        for (const ValuePtr& e : c->arr) total += rawLenOf(e);
        return total;
    }
    return rawLenOf(c);
}

QVector<LayerInfo> RawDoc::layers() const {
    QVector<LayerInfo> out;
    ValuePtr cat = catalog();
    if (!cat) return out;
    ValuePtr ocp = resolve(cat->get("OCProperties"));
    if (!ocp || !ocp->isDict()) return out;
    ValuePtr ocgs = resolve(ocp->get("OCGs"));
    QVector<ValuePtr> list;
    if (ocgs) {
        if (ocgs->type == VType::Array) {
            for (const ValuePtr& e : ocgs->arr) list.append(e);
        } else if (ocgs->isDict()) {
            list.append(ocgs);
        }
    }
    // /D (default config): /OFF, /ON, /BaseState
    QSet<int> off, on;
    QString baseState = QStringLiteral("ON");
    ValuePtr d = resolve(ocp->get("D"));
    if (d && d->isDict()) {
        ValuePtr bs = resolve(d->get("BaseState"));
        if (bs && bs->isName()) baseState = bs->name();
        ValuePtr offA = resolve(d->get("OFF"));
        if (offA && offA->type == VType::Array)
            for (const ValuePtr& e : offA->arr) if (e && e->type == VType::Ref) off.insert(e->refNum);
        ValuePtr onA = resolve(d->get("ON"));
        if (onA && onA->type == VType::Array)
            for (const ValuePtr& e : onA->arr) if (e && e->type == VType::Ref) on.insert(e->refNum);
    }
    for (const ValuePtr& e : list) {
        LayerInfo li;
        if (e && e->type == VType::Ref) li.objNum = e->refNum;
        ValuePtr ocg = resolve(e);
        if (!ocg || !ocg->isDict()) continue;
        ValuePtr nm = resolve(ocg->get("Name"));
        li.name = nm && nm->type == VType::String
                ? QString::fromUtf8(nm->bytes)
                : QStringLiteral("(unnamed layer %1)").arg(li.objNum);
        if (baseState == QLatin1String("OFF")) li.visible = on.contains(li.objNum);
        else li.visible = !off.contains(li.objNum);
        out.append(li);
    }
    return out;
}

QStringList RawDoc::pageLabels() const {
    QStringList out;
    ValuePtr cat = catalog();
    if (!cat) return out;
    ValuePtr pl = resolve(cat->get("PageLabels"));
    if (!pl || !pl->isDict()) return out;
    ValuePtr nums = resolve(pl->get("Nums"));
    if (!nums || nums->type != VType::Array) return out;
    struct Entry { int start; QByteArray style; QString prefix; int st; };
    QVector<Entry> ents;
    for (int i = 0; i + 1 < nums->arr.size(); i += 2) {
        const int start = int(nums->arr[i] ? nums->arr[i]->toNum() : 0);
        ValuePtr d = resolve(nums->arr[i + 1]);
        if (!d || !d->isDict()) continue;
        Entry e{ start, QByteArray("D"), QString(), 1 };
        ValuePtr s = resolve(d->get("S"));
        if (s && s->isName()) e.style = s->bytes;
        ValuePtr p = resolve(d->get("P"));
        if (p && p->type == VType::String) e.prefix = QString::fromUtf8(p->bytes);
        ValuePtr st = resolve(d->get("St"));
        if (st && st->isNum()) e.st = int(st->toNum());
        ents.append(e);
    }
    if (ents.isEmpty()) return out;
    const int n = pageCount();
    for (int p = 0; p < n; ++p) {
        int pick = -1;
        for (int i = 0; i < ents.size(); ++i) if (ents[i].start <= p) pick = i;
        if (pick < 0) { out.append(QString::number(p + 1)); continue; }
        const Entry& e = ents[pick];
        const int seq = e.st + (p - e.start);
        QString label;
        if (e.style == "D")      label = QString::number(seq);
        else if (e.style == "A") {                       // A, B, … Z, AA
            int v = seq; QString s;
            while (v > 0) { const int r = (v - 1) % 26; s.prepend(QChar('A' + r)); v = (v - 1) / 26; }
            label = s;
        } else if (e.style == "a") {
            int v = seq; QString s;
            while (v > 0) { const int r = (v - 1) % 26; s.prepend(QChar('a' + r)); v = (v - 1) / 26; }
            label = s;
        } else if (e.style == "R") {
            static const char* rn[] = { "M", "CM", "D", "CD", "C", "XC", "L", "XL", "X", "IX",
                                        "V", "IV", "I" };
            static const int rv[]   = { 1000, 900, 500, 400, 100, 90, 50, 40, 10, 9, 5, 4, 1 };
            int v = seq; QString s;
            for (int k = 0; k < 13 && v > 0; ++k) while (v >= rv[k]) { s += QLatin1String(rn[k]); v -= rv[k]; }
            label = s;
        } else if (e.style == "r") {
            label = QString::number(seq);   // la mã thường: hiếm, dùng số cho gọn
        } else {
            label = QString::number(seq);
        }
        out.append(e.prefix + label);
    }
    return out;
}

QByteArray RawDoc::xmp() const {
    ValuePtr cat = catalog();
    if (!cat) return QByteArray();
    ValuePtr md = resolve(cat->get("Metadata"));
    if (md && md->type == VType::Stream) return md->stream;
    return QByteArray();
}

// ── thông dịch content stream ────────────────────────────────────────────────
namespace {

struct GState {
    Mat ctm;
    double lineWidth = 1.0;
    QColor stroke = Qt::black;
    QColor fill = Qt::black;
    QString dash = QStringLiteral("solid");
    int cap = 0, join = 0;
    double alphaStroke = 1.0, alphaFill = 1.0;
    int fontIndex = 0;
    double fontSize = 12.0;
    QByteArray fontRes;      // TR-AG7: tên tài nguyên phông của lệnh Tf ("F1"…)
};

struct Interp {
    const RawDoc* doc = nullptr;
    RawDoc::PageGfx* gfx = nullptr;
    QVector<QString> layerStack;
    int ops = 0;
    static constexpr int kMaxOps = 400000;
    // 🔴 VÙNG CẦN ĐỌC (null = cả trang). Trang bản vẽ thật có content stream 11 MB:
    // đọc cả trang thì chạm trần 400 000 toán tử và MẤT PHẦN CUỐI — đúng chỗ khung
    // tên được vẽ (Revit vẽ khung tên sau cùng). Khi biết vùng cần đọc (khung tên),
    // ta vẫn duyệt hết stream nhưng chỉ GIỮ đối tượng trong vùng ⇒ trần ops nâng lên
    // rất cao mà bộ nhớ không tăng, nhờ vậy đọc được cả khung tên.
    QRectF clip;
    int maxOps = kMaxOps;
    bool keepBox(const QRectF& b) const {
        return clip.isNull() || (b.left() < clip.right() && b.right() > clip.left()
                                 && b.top() < clip.bottom() && b.bottom() > clip.top());
    }

    QString curLayer() const {
        for (int i = layerStack.size() - 1; i >= 0; --i)
            if (!layerStack[i].isEmpty()) return layerStack[i];
        return QString();
    }

    // Lấy tên lớp từ toán hạng /OC của BDC.
    QString layerNameFrom(const ValuePtr& oc, const ValuePtr& resources) {
        if (!oc) return QString();
        ValuePtr v = doc->resolve(oc);
        if (!v) return QString();
        if (v->isName()) {                        // /MC0 → Resources /Properties /MC0
            if (!resources) return QString();
            ValuePtr props = doc->resolve(resources->get("Properties"));
            if (!props || !props->isDict()) return QString();
            ValuePtr item = doc->resolve(props->get(v->bytes.constData()));
            if (!item) return QString();
            ValuePtr nm = doc->resolve(item->get("Name"));
            if (nm && nm->type == VType::String) return QString::fromUtf8(nm->bytes);
            return QStringLiteral("(unnamed layer)");
        }
        if (v->isDict()) {                        // << /OCGs [...] >>
            ValuePtr nm = doc->resolve(v->get("Name"));
            if (nm && nm->type == VType::String) return QString::fromUtf8(nm->bytes);
            ValuePtr ocgs = doc->resolve(v->get("OCGs"));
            if (ocgs && ocgs->type == VType::Array && !ocgs->arr.isEmpty()) {
                ValuePtr first = doc->resolve(ocgs->arr.first());
                if (first && first->isDict()) {
                    ValuePtr n2 = doc->resolve(first->get("Name"));
                    if (n2 && n2->type == VType::String) return QString::fromUtf8(n2->bytes);
                }
            }
            return QStringLiteral("(layer group)");
        }
        return QString();
    }
};

} // namespace

RawDoc::PageGfx RawDoc::interpretPage(int idx, const QRectF& clip, bool textOnly) const {
    PageGfx gfx;
    const QByteArray content = pageContents(idx);
    gfx.contentBytes = content.size();
    if (content.isEmpty()) { gfx.error = QStringLiteral("no content stream"); return gfx; }
    ValuePtr resources = pageResources(idx);

    Interp ip;
    ip.doc = this;
    ip.gfx = &gfx;
    ip.layerStack.append(QString());
    ip.clip = clip;
    // có vùng cần đọc ⇒ nới trần ops (bộ nhớ không tăng vì chỉ giữ đối tượng trong vùng)
    ip.maxOps = clip.isNull() ? Interp::kMaxOps : 20000000;

    GState gs;
    QVector<GState> stack;
    QVector<QVector<QPointF>> paths;
    QVector<QPointF> cur;
    QPointF curPt, startPt;
    bool hasCur = false;
    bool hasCurve = false;
    bool closed = false;
    Mat textMat;                     // Tm
    Mat textLineMat;                 // Tlm

    auto pushPathPoint = [&](const QPointF& p) {
        if (textOnly) return;          // TR-AG7 muc 1 — chỉ chữ: không gom điểm nét
        cur.append(p);
    };
    auto flushPath = [&](int op) {
        if (textOnly) {                // vẫn đếm để biết trang nặng, không dựng VecItem
            ++gfx.pathPaints;
            paths.clear(); cur.clear();
            hasCur = false; hasCurve = false; closed = false;
            return;
        }
        if (paths.isEmpty() && cur.isEmpty()) return;
        if (!cur.isEmpty()) paths.append(cur);
        VecItem it;
        it.op = op;
        it.paths = paths;
        it.lineWidth = qMax(0.0, gs.lineWidth * gs.ctm.scale());
        it.strokeColor = gs.stroke;
        it.fillColor = gs.fill;
        it.dash = gs.dash;
        it.layer = ip.curLayer();
        it.hasCurve = hasCurve;
        it.closed = closed;
        QRectF box;
        // 🔴 KHÔNG dùng box.isNull() để phát hiện "chưa có điểm": QRectF(x,y,0,0)
        // CŨNG là null (width==height==0) ⇒ mọi điểm đều ghi đè, hộp bao còn đúng
        // ĐIỂM CUỐI (đo được: bảng 6×5 ra 7 "đường" 1×1 pt). Dùng cờ riêng.
        bool haveBox = false;
        double bx0 = 0, by0 = 0, bx1 = 0, by1 = 0;
        for (const auto& sp : paths) for (const QPointF& p : sp) {
            if (!haveBox) { bx0 = bx1 = p.x(); by0 = by1 = p.y(); haveBox = true; }
            else {
                bx0 = qMin(bx0, p.x()); bx1 = qMax(bx1, p.x());
                by0 = qMin(by0, p.y()); by1 = qMax(by1, p.y());
            }
        }
        if (!haveBox) {
            paths.clear(); cur.clear();
            hasCur = false; hasCurve = false; closed = false;
            return;
        }
        box = QRectF(bx0, by0, bx1 - bx0, by1 - by0);
        const double pad = (op == 1) ? 0.0 : it.lineWidth / 2.0;
        box.adjust(-pad, -pad, pad, pad);
        it.box = box;
        if (!it.layer.isEmpty()) {
            gfx.layerOps[it.layer] = gfx.layerOps.value(it.layer) + 1;
        }
        if (ip.keepBox(it.box)) gfx.vecs.append(it);
        gfx.pathPaints++;
        paths.clear();
        cur.clear();
        hasCur = false;
        hasCurve = false;
        closed = false;
    };

    // ── vòng quét token ─────────────────────────────────────────────────────
    int p = 0;
    const int n = content.size();
    QVector<ValuePtr> operands;
    // 🔴 i PHẢI kiểm tra >= 0: toán tử thiếu tham số (stream hỏng) cho i âm, mà
    // QVector::operator[] với chỉ số âm là đọc ngoài mảng (Release không chặn)
    // ⇒ nuốt số rác từ bộ nhớ kề bên (đo được: đường kẻ 60,700 thành 0,0→60,780).
    auto num = [&](int i, double def = 0.0) {
        return (i >= 0 && i < operands.size() && operands[i] && operands[i]->isNum())
             ? operands[i]->num : def;
    };
    auto nameOp = [&](int i) -> QByteArray {
        return (i >= 0 && i < operands.size() && operands[i] && operands[i]->isName())
             ? operands[i]->bytes : QByteArray();
    };

    while (p < n) {
        if (++ip.ops > ip.maxOps) { gfx.truncated = true; break; }
        skipWs(content, &p);
        if (p >= n) break;
        const char c = content[p];
        if (c == '/' || c == '(' || c == '<' || c == '[' || c == ']'
            || (c >= '0' && c <= '9') || c == '-' || c == '+' || c == '.') {
            int save = p;
            ValuePtr v = parseVal(content, &save);
            if (v && save > p) { operands.append(v); p = save; }
            else ++p;
            if (operands.size() > 64) operands.clear();      // stream hỏng: đừng phình
            continue;
        }
        if (!isReg(c)) { ++p; continue; }

        const QByteArray op = readRegular(content, &p);

        if (op == "q") {
            stack.append(gs);
        } else if (op == "Q") {
            if (!stack.isEmpty()) gs = stack.takeLast();
        } else if (op == "cm") {
            if (operands.size() >= 6) {
                Mat m;
                m.a = num(operands.size() - 6); m.b = num(operands.size() - 5);
                m.c = num(operands.size() - 4); m.d = num(operands.size() - 3);
                m.e = num(operands.size() - 2); m.f = num(operands.size() - 1);
                gs.ctm = Mat::mul(m, gs.ctm);
            }
        } else if (op == "w") {
            gs.lineWidth = num(operands.size() - 1, 1.0);
        } else if (op == "d") {
            if (operands.size() >= 2 && operands[operands.size() - 2]
                && operands[operands.size() - 2]->type == VType::Array) {
                QStringList parts;
                for (const ValuePtr& e : operands[operands.size() - 2]->arr)
                    parts << QString::number(e ? e->toNum() : 0.0);
                gs.dash = parts.isEmpty() ? QStringLiteral("solid") : parts.join(QLatin1Char(' '));
            }
        } else if (op == "J") { gs.cap = int(num(operands.size() - 1));
        } else if (op == "j") { gs.join = int(num(operands.size() - 1));
        } else if (op == "RG") {
            gs.stroke = QColor(int(qBound(0.0, num(operands.size() - 3) * 255.0, 255.0)),
                               int(qBound(0.0, num(operands.size() - 2) * 255.0, 255.0)),
                               int(qBound(0.0, num(operands.size() - 1) * 255.0, 255.0)));
        } else if (op == "rg") {
            gs.fill = QColor(int(qBound(0.0, num(operands.size() - 3) * 255.0, 255.0)),
                             int(qBound(0.0, num(operands.size() - 2) * 255.0, 255.0)),
                             int(qBound(0.0, num(operands.size() - 1) * 255.0, 255.0)));
        } else if (op == "G") {
            const int g = int(qBound(0.0, num(operands.size() - 1) * 255.0, 255.0));
            gs.stroke = QColor(g, g, g);
        } else if (op == "g") {
            const int g = int(qBound(0.0, num(operands.size() - 1) * 255.0, 255.0));
            gs.fill = QColor(g, g, g);
        } else if (op == "K") {
            gs.stroke = cmykToColor(num(operands.size() - 4), num(operands.size() - 3),
                                    num(operands.size() - 2), num(operands.size() - 1));
        } else if (op == "k") {
            gs.fill = cmykToColor(num(operands.size() - 4), num(operands.size() - 3),
                                  num(operands.size() - 2), num(operands.size() - 1));
        } else if (op == "gs") {
            const QByteArray nm = nameOp(operands.size() - 1);
            if (!nm.isEmpty() && resources) {
                ValuePtr exg = resolve(resources->get("ExtGState"));
                if (exg && exg->isDict()) {
                    ValuePtr e = resolve(exg->get(nm.constData()));
                    if (e && e->isDict()) {
                        ValuePtr ca = resolve(e->get("ca"));
                        ValuePtr CA = resolve(e->get("CA"));
                        if (ca && ca->isNum()) gs.alphaFill = ca->num;
                        if (CA && CA->isNum()) gs.alphaStroke = CA->num;
                    }
                }
            }
        } else if (op == "m") {
            if (!cur.isEmpty()) { paths.append(cur); cur.clear(); }
            curPt = gs.ctm.apply(num(operands.size() - 2), num(operands.size() - 1));
            startPt = curPt;
            pushPathPoint(curPt);
            hasCur = true;
        } else if (op == "l") {
            curPt = gs.ctm.apply(num(operands.size() - 2), num(operands.size() - 1));
            pushPathPoint(curPt);
            hasCur = true;
        } else if (op == "c" || op == "v" || op == "y") {
            // 🔴 TR-AG6 A3b: RÚT ĐƯỜNG CONG THÀNH ĐOẠN THẲNG (8 bước/Bezier).
            // Trước đây chỉ đẩy 3 điểm điều khiển ⇒ điểm điều khiển nằm NGOÀI cung
            // (cách tâm ~1,14R với hằng số 0,5523) ⇒ không nhận được hình tròn và
            // polyline bị gãy khúc ở chỗ cong. Nay điểm nào cũng nằm TRÊN cung.
            const QPointF p0 = curPt;
            QPointF p1, p2, p3;
            if (op == "c") {
                p1 = gs.ctm.apply(num(operands.size() - 6), num(operands.size() - 5));
                p2 = gs.ctm.apply(num(operands.size() - 4), num(operands.size() - 3));
                p3 = gs.ctm.apply(num(operands.size() - 2), num(operands.size() - 1));
            } else if (op == "v") {          // điểm điều khiển đầu = điểm hiện tại
                p1 = p0;
                p2 = gs.ctm.apply(num(operands.size() - 4), num(operands.size() - 3));
                p3 = gs.ctm.apply(num(operands.size() - 2), num(operands.size() - 1));
            } else {                          // "y": điểm điều khiển cuối = điểm cuối
                p1 = gs.ctm.apply(num(operands.size() - 4), num(operands.size() - 3));
                p2 = gs.ctm.apply(num(operands.size() - 2), num(operands.size() - 1));
                p3 = p2;
            }
            const int kSteps = 8;
            for (int k = 1; k <= kSteps; ++k) {
                const double t = double(k) / kSteps;
                const double u = 1.0 - t;
                const double w0 = u * u * u, w1 = 3 * u * u * t, w2 = 3 * u * t * t, w3 = t * t * t;
                pushPathPoint(QPointF(w0 * p0.x() + w1 * p1.x() + w2 * p2.x() + w3 * p3.x(),
                                      w0 * p0.y() + w1 * p1.y() + w2 * p2.y() + w3 * p3.y()));
            }
            curPt = p3;
            hasCurve = true;
            hasCur = true;
        } else if (op == "re") {
            const double x = num(operands.size() - 4), y = num(operands.size() - 3);
            const double w = num(operands.size() - 2), h = num(operands.size() - 1);
            if (!cur.isEmpty()) { paths.append(cur); cur.clear(); }
            QVector<QPointF> r;
            r.append(gs.ctm.apply(x, y));
            r.append(gs.ctm.apply(x + w, y));
            r.append(gs.ctm.apply(x + w, y + h));
            r.append(gs.ctm.apply(x, y + h));
            paths.append(r);
            curPt = gs.ctm.apply(x, y);
            startPt = curPt;
            closed = true;
            hasCur = true;
        } else if (op == "h") {
            if (!cur.isEmpty()) { paths.append(cur); cur.clear(); }
            closed = true;
            curPt = startPt;
        } else if (op == "S") { flushPath(0);
        } else if (op == "s") { closed = true; flushPath(0);
        } else if (op == "f" || op == "F" || op == "f*") { flushPath(1);
        } else if (op == "B" || op == "B*") { flushPath(2);
        } else if (op == "b" || op == "b*") { closed = true; flushPath(2);
        } else if (op == "n") {
            paths.clear(); cur.clear(); hasCur = false; hasCurve = false; closed = false;
        } else if (op == "BDC" || op == "BMC") {
            QString layer;
            if (op == "BDC") {
                // toán hạng: /Tag /Prop  hoặc  /Tag <<…>>
                if (operands.size() >= 2) {
                    const ValuePtr& prop = operands.last();
                    if (prop && (prop->isName() || prop->isDict()))
                        layer = ip.layerNameFrom(prop, resources);
                }
            }
            ip.layerStack.append(layer);
            gfx.markedSections++;
        } else if (op == "EMC") {
            if (ip.layerStack.size() > 1) ip.layerStack.removeLast();
        } else if (op == "BT") {
            textMat = Mat();
            textLineMat = Mat();
        } else if (op == "ET") {
            // hết khối chữ
        } else if (op == "Tf") {
            gs.fontSize = num(operands.size() - 1, 12.0);
            // TR-AG7: nhớ TÊN phông — cần để tra bảng mã khi phông thiếu ToUnicode.
            gs.fontRes = nameOp(operands.size() - 2);
        } else if (op == "Tm") {
            if (operands.size() >= 6) {
                Mat m;
                m.a = num(operands.size() - 6); m.b = num(operands.size() - 5);
                m.c = num(operands.size() - 4); m.d = num(operands.size() - 3);
                m.e = num(operands.size() - 2); m.f = num(operands.size() - 1);
                textMat = m;
                textLineMat = m;
            }
        } else if (op == "Td" || op == "TD") {
            Mat tr;
            tr.e = num(operands.size() - 2);
            tr.f = num(operands.size() - 1);
            textLineMat = Mat::mul(tr, textLineMat);
            textMat = textLineMat;
        } else if (op == "T*") {
            Mat tr;
            tr.f = -gs.fontSize * 1.2;
            textLineMat = Mat::mul(tr, textLineMat);
            textMat = textLineMat;
        } else if (op == "Tj" || op == "TJ" || op == "'" || op == "\"") {
            gfx.textShows++;
            const QString L = ip.curLayer();
            if (!L.isEmpty()) gfx.layerTexts[L] = gfx.layerTexts.value(L) + 1;

            // ── TR-AG7 muc 3: giữ MÃ NGUYÊN VĂN của lần hiện chữ ──────────────
            // Chỉ giữ khi trang có nhu cầu (garbageText) — xem DocModel. Ở đây cứ
            // thu, rẻ: một QByteArray + một QRectF cho mỗi Tj/TJ.
            QByteArray bytes;
            if (op == "TJ") {
                for (const ValuePtr& e : operands) {
                    if (e && e->type == VType::String) bytes += e->bytes;
                    else if (e && e->type == VType::Array)
                        for (const ValuePtr& q : e->arr)
                            if (q && q->type == VType::String) bytes += q->bytes;
                }
            } else {
                for (int k = operands.size() - 1; k >= 0; --k)
                    if (operands[k] && operands[k]->type == VType::String) {
                        bytes = operands[k]->bytes;
                        break;
                    }
            }
            if (!bytes.isEmpty()) {
                const Mat full = Mat::mul(textMat, gs.ctm);
                const QPointF org = full.apply(0, 0);
                const double sy = full.scaleY() > 1e-9 ? full.scaleY() : full.scaleX();
                const double h = gs.fontSize * sy;
                const int nCh = bytes.size() / 2 > 0 ? bytes.size() / 2 : bytes.size();
                const double w = h * 0.55 * nCh;
                const bool vertical = qAbs(full.b) > qAbs(full.a);   // chữ xoay 90°
                TextRun tr;
                tr.box = vertical ? QRectF(org.x(), org.y(), h, w)
                                  : QRectF(org.x(), org.y(), w, h);
                tr.bytes = bytes;
                tr.fontRes = QString::fromLatin1(gs.fontRes);
                tr.fontSize = h;
                tr.angleDeg = qRadiansToDegrees(std::atan2(full.b, full.a));
                tr.layer = L;
                if (ip.keepBox(tr.box)) gfx.textRuns.append(tr);
            }
        } else if (op == "Do") {
            const QByteArray nm = nameOp(operands.size() - 1);
            if (nm.isEmpty() || !resources) { /* bỏ qua */ }
            else {
                ValuePtr xo = resolve(resources->get("XObject"));
                ValuePtr x = (xo && xo->isDict()) ? resolve(xo->get(nm.constData())) : ValuePtr();
                if (x && x->isDict()) {
                    ValuePtr sub = resolve(x->get("Subtype"));
                    const QByteArray subtype = (sub && sub->isName()) ? sub->bytes : QByteArray();
                    if (subtype == "Image") {
                        ImgItem im;
                        im.name = QString::fromLatin1(nm);
                        im.layer = ip.curLayer();
                        im.box = QRectF(gs.ctm.apply(0, 0), gs.ctm.apply(1, 1)).normalized();
                        ValuePtr wv = resolve(x->get("Width"));
                        ValuePtr hv = resolve(x->get("Height"));
                        im.pxW = wv ? int(wv->toNum()) : 0;
                        im.pxH = hv ? int(hv->toNum()) : 0;
                        if (ip.keepBox(im.box)) gfx.images.append(im);
                        gfx.imageDraws++;
                    } else if (subtype == "Form") {
                        // Form XObject: nhân thêm /Matrix, dùng /Resources riêng.
                        // Không đệ quy sâu (tránh trang CAD tự lồng 100 tầng).
                        ValuePtr mx = resolve(x->get("Matrix"));
                        Mat fm;
                        if (mx && mx->type == VType::Array && mx->arr.size() >= 6) {
                            fm.a = mx->arr[0]->toNum(); fm.b = mx->arr[1]->toNum();
                            fm.c = mx->arr[2]->toNum(); fm.d = mx->arr[3]->toNum();
                            fm.e = mx->arr[4]->toNum(); fm.f = mx->arr[5]->toNum();
                        }
                        gs.ctm = Mat::mul(fm, gs.ctm);
                        // đếm ảnh trong form (chỉ để phân loại trang)
                        ValuePtr fres = resolve(x->get("Resources"));
                        if (fres) {
                            ValuePtr fxo = resolve(fres->get("XObject"));
                            if (fxo && fxo->isDict()) gfx.imageDraws += fxo->dict.size() > 0 ? 1 : 0;
                        }
                    }
                }
            }
        } else if (op == "BI") {
            // ảnh nội tuyến: bỏ tới "ID", rồi tới "EI"
            int q = p;
            const int idPos = content.indexOf("ID", q);
            if (idPos > 0) {
                q = idPos + 2;
                if (q < n && isWs(content[q])) ++q;
                const int eiPos = content.indexOf("EI", q);
                p = (eiPos > 0) ? eiPos + 2 : n;
                ImgItem im;
                im.name = QStringLiteral("<inline>");
                im.layer = ip.curLayer();
                im.box = QRectF(gs.ctm.apply(0, 0), gs.ctm.apply(1, 1)).normalized();
                gfx.images.append(im);
                gfx.imageDraws++;
            } else {
                p = n;
            }
        }
        operands.clear();
    }
    if (qEnvironmentVariableIsSet("TORREADER_GFX_DEBUG")) {
        int n = 0;
        for (const VecItem& v : gfx.vecs) {
            fprintf(stderr, "[gfx] vec%d op=%d box=%.1f,%.1f,%.1f,%.1f paths=%d\n",
                    n++, v.op, v.box.left(), v.box.top(), v.box.width(), v.box.height(),
                    int(v.paths.size()));
        }
        fprintf(stderr, "[gfx] stop p=%d/%d next=[%.60s]\n", p, n,
                QByteArray(content.constData() + qBound(0, p - 20, n), qMin(60, n - p + 20)).constData());
        fprintf(stderr, "[gfx] total vecs=%d paints=%d ops=%d contentBytes=%d trunc=%d\n",
                int(gfx.vecs.size()), gfx.pathPaints, ip.ops, gfx.contentBytes, gfx.truncated ? 1 : 0);
    }
    return gfx;
}

RawDoc::QuickStats RawDoc::quickStats(int idx) const {
    QuickStats st;
    const QByteArray content = pageContents(idx);
    st.contentBytes = content.size();
    if (content.isEmpty()) return st;
    // Đếm thô theo mẫu toán tử — KHÔNG dựng hình học, đủ để phân loại trang.
    const int n = content.size();
    int p = 0;
    while (p < n) {
        skipWs(content, &p);
        if (p >= n) break;
        const char c = content[p];
        if (!isReg(c)) { ++p; continue; }
        const QByteArray op = readRegular(content, &p);
        if (op == "S" || op == "s" || op == "f" || op == "F" || op == "f*"
            || op == "B" || op == "B*" || op == "b" || op == "b*") ++st.pathPaints;
        else if (op == "Do") ++st.imageDraws;
        else if (op == "Tj" || op == "TJ" || op == "'" || op == "\"") ++st.textShows;
        else if (op == "BI") {
            const int eiPos = content.indexOf("EI", p);
            p = (eiPos > 0) ? eiPos + 2 : n;
            ++st.imageDraws;
        }
    }
    st.ok = true;
    return st;
}

// ══════════════════════════════════════════════════════════════════════════════
// TR-AG7 muc 3 — BẢNG MÃ PHÔNG (CMap dự phòng) khi tệp thiếu /ToUnicode
// ══════════════════════════════════════════════════════════════════════════════
// Đo trên tệp A (bộ bản vẽ Revit thật): cả 7 phông đều là Type0 / Identity-H,
// TrueType nhúng, KHÔNG có /ToUnicode. PDFium bỏ hẳn những dòng đó khỏi lớp chữ
// (không phải "ra chữ rác"): hàng "Com. date … DD_TW0_AR_GL_002" biến mất sạch.
// Với Identity-H và /CIDToGIDMap /Identity thì CID = glyph id, nên chỉ cần đọc
// bảng `cmap` của chính phông nhúng rồi tra ngược GID → Unicode.
namespace {

inline quint16 be16(const QByteArray& b, int o) {
    if (o < 0 || o + 2 > b.size()) return 0;
    return quint16((quint8(b[o]) << 8) | quint8(b[o + 1]));
}
inline quint32 be32(const QByteArray& b, int o) {
    if (o < 0 || o + 4 > b.size()) return 0;
    return (quint32(quint8(b[o])) << 24) | (quint32(quint8(b[o + 1])) << 16)
         | (quint32(quint8(b[o + 2])) << 8) | quint32(quint8(b[o + 3]));
}

// GID → chữ, ưu tiên mã thấp (ASCII) khi một glyph ứng với nhiều mã.
void putGid(QHash<int, QString>* m, quint32 gid, quint32 uni) {
    if (gid == 0 || uni == 0 || uni > 0x10FFFF) return;
    if (uni >= 0xD800 && uni <= 0xDFFF) return;
    if (m->contains(int(gid))) return;
    m->insert(int(gid), QString::fromUcs4(&uni, 1));
}

// format 4 — mảng đoạn, dạng phổ biến nhất của phông Windows.
void parseCmap4(const QByteArray& t, int off, QHash<int, QString>* m) {
    const int segX2 = be16(t, off + 6);
    const int seg = segX2 / 2;
    if (seg <= 0 || seg > 20000) return;
    const int endOff   = off + 14;
    const int startOff = endOff + segX2 + 2;
    const int deltaOff = startOff + segX2;
    const int rangeOff = deltaOff + segX2;
    for (int i = 0; i < seg; ++i) {
        const quint32 endC   = be16(t, endOff + i * 2);
        const quint32 startC = be16(t, startOff + i * 2);
        const qint16  delta  = qint16(be16(t, deltaOff + i * 2));
        const int     ro     = be16(t, rangeOff + i * 2);
        if (startC > endC || endC - startC > 65535) continue;
        for (quint32 c = startC; c <= endC; ++c) {
            quint32 gid = 0;
            if (ro == 0) {
                gid = (c + quint32(qint32(delta))) & 0xFFFF;
            } else {
                const int gi = rangeOff + i * 2 + ro + int((c - startC) * 2);
                const quint32 raw = be16(t, gi);
                if (raw == 0) continue;
                gid = (raw + quint32(qint32(delta))) & 0xFFFF;
            }
            putGid(m, gid, c);
            if (c == 0xFFFF) break;
        }
    }
}

// format 12 — nhóm 32 bit, cần cho chữ ngoài BMP (hiếm trong bản vẽ nhưng có).
void parseCmap12(const QByteArray& t, int off, QHash<int, QString>* m) {
    const quint32 nGroups = be32(t, off + 12);
    if (nGroups == 0 || nGroups > 200000) return;
    for (quint32 g = 0; g < nGroups; ++g) {
        const int r = off + 16 + int(g) * 12;
        const quint32 s = be32(t, r), e = be32(t, r + 4), sg = be32(t, r + 8);
        if (s > e || e - s > 70000) continue;
        for (quint32 c = s; c <= e; ++c) putGid(m, sg + (c - s), c);
    }
}

} // namespace

QString FontMap::decode(const QByteArray& bytes) const {
    QString out;
    if (!m_usable || m_gid2u.isEmpty()) return out;
    if (m_twoByte) {
        for (int i = 0; i + 1 < bytes.size(); i += 2) {
            const int cid = (int(quint8(bytes[i])) << 8) | int(quint8(bytes[i + 1]));
            auto it = m_gid2u.constFind(cid);
            if (it != m_gid2u.constEnd()) out += it.value();
            else out += QChar(0xFFFD);          // giữ chỗ: biết là có ký tự lạ
        }
    } else {
        for (int i = 0; i < bytes.size(); ++i) {
            auto it = m_gid2u.constFind(int(quint8(bytes[i])));
            if (it != m_gid2u.constEnd()) out += it.value();
        }
    }
    return out;
}

std::shared_ptr<FontMap> FontMap::build(const RawDoc& doc, const ValuePtr& fontDict) {
    auto fm = std::make_shared<FontMap>();
    auto bail = [&](const char* why) {
        qDebug().noquote() << "[fontmap-build] bo qua:" << why << "font=" << fm->m_name;
        return fm;
    };
    if (!fontDict || !fontDict->isDict()) return bail("khong phai tu dien");

    // 🔴 TR-AG7 muc 3/5 — CÓ /ToUnicode KHÔNG còn là lý do bỏ qua. Bản vẽ Revit
    // nhúng ToUnicode HỎNG: hoặc thiếu entry cho vài glyph (PDFium bỏ hẳn ký tự —
    // đúng ca số bản vẽ "DD_TW0_AR_GL_002" mất chữ '2'), hoặc map mọi glyph về 'l'.
    // Bảng cmap của chính phông là nguồn ĐÚNG, nên vẫn dựng; nơi dùng chỉ thay khi
    // chữ PDFium rõ ràng hỏng/thiếu (repairTextFromRuns).
    fm->m_hasToUnicode = doc.resolve(fontDict->get("ToUnicode")) != nullptr;

    ValuePtr sub = doc.resolve(fontDict->get("Subtype"));
    const QByteArray subtype = (sub && sub->isName()) ? sub->bytes : QByteArray();

    ValuePtr fd;
    if (subtype == "Type0") {
        ValuePtr enc = doc.resolve(fontDict->get("Encoding"));
        const QByteArray encName = (enc && enc->isName()) ? enc->bytes : QByteArray();
        fm->m_twoByte = encName.startsWith("Identity");
        if (!fm->m_twoByte) return bail("Encoding khong phai Identity");
        ValuePtr df = doc.resolve(fontDict->get("DescendantFonts"));
        if (df && df->type == VType::Array && !df->arr.isEmpty()) {
            ValuePtr cid = doc.resolve(df->arr.first());
            if (cid && cid->isDict()) {
                fd = doc.resolve(cid->get("FontDescriptor"));
                ValuePtr c2g = doc.resolve(cid->get("CIDToGIDMap"));
                // /CIDToGIDMap là stream ⇒ CID ≠ GID ⇒ bảng cmap không dùng thẳng được.
                if (c2g && c2g->type == VType::Stream) return bail("CIDToGIDMap la stream");
            }
        }
    } else {
        // Phông đơn (mã 1 byte): bảng cmap của phông là Unicode→GID, KHÔNG dùng
        // ngược được (mã byte không phải GID) ⇒ thôi, để OCR lo. Thà thiếu còn hơn
        // đoán bừa rồi gán sai chữ.
        return bail("phong don (1 byte): cmap khong dung nguoc duoc");
    }
    if (!fd || !fd->isDict()) return bail("khong co FontDescriptor");

    ValuePtr bf = doc.resolve(fd->get("FontName"));
    if (bf && bf->isName()) fm->m_name = QString::fromLatin1(bf->bytes);

    ValuePtr ff = doc.resolve(fd->get("FontFile2"));
    if (!ff || ff->type != VType::Stream) ff = doc.resolve(fd->get("FontFile3"));
    if (!ff || ff->type != VType::Stream || ff->stream.isEmpty())
        return bail("khong co FontFile2/3 (phong khong nhung)");
    const QByteArray& ttf = ff->stream;
    if (ttf.size() < 12) return bail("FontFile qua ngan");

    // ── bảng cmap trong sfnt ────────────────────────────────────────────────
    const int numTables = be16(ttf, 4);
    int cmapOff = -1;
    for (int i = 0; i < numTables && i < 512; ++i) {
        const int rec = 12 + i * 16;
        if (rec + 12 > ttf.size()) break;
        if (ttf.mid(rec, 4) == "cmap") { cmapOff = int(be32(ttf, rec + 8)); break; }
    }
    if (cmapOff <= 0 || cmapOff + 4 > ttf.size()) return bail("sfnt khong co bang cmap");

    const int nSub = be16(ttf, cmapOff + 2);
    int bestOff = -1, bestScore = -1;
    for (int i = 0; i < nSub && i < 64; ++i) {
        const int r = cmapOff + 4 + i * 8;
        if (r + 8 > ttf.size()) break;
        const int plat = be16(ttf, r), enc = be16(ttf, r + 2);
        const int so = int(be32(ttf, r + 4));
        if (so <= 0 || cmapOff + so + 4 > ttf.size()) continue;
        const int fmt = be16(ttf, cmapOff + so);
        int score = 0;
        if (plat == 3 && enc == 10 && fmt == 12) score = 4;      // Unicode đầy đủ
        else if (plat == 3 && enc == 1 && fmt == 4) score = 3;   // BMP Windows
        else if (plat == 0 && (fmt == 4 || fmt == 12)) score = 2;
        else if (fmt == 6) score = 1;
        if (score > bestScore) { bestScore = score; bestOff = cmapOff + so; }
    }
    if (bestOff < 0) return bail("cmap khong co bang con dung duoc");
    const int fmt = be16(ttf, bestOff);
    if (fmt == 4)       parseCmap4(ttf, bestOff, &fm->m_gid2u);
    else if (fmt == 12) parseCmap12(ttf, bestOff, &fm->m_gid2u);
    else if (fmt == 6) {
        const int first = be16(ttf, bestOff + 6), cnt = be16(ttf, bestOff + 8);
        for (int i = 0; i < cnt; ++i)
            putGid(&fm->m_gid2u, be16(ttf, bestOff + 10 + i * 2), quint32(first + i));
    }
    fm->m_usable = !fm->m_gid2u.isEmpty();
    fm->m_how = fm->m_usable ? QStringLiteral("cmap") : QString();
    return fm;
}

std::shared_ptr<FontMap> RawDoc::fontMap(int pageIdx, const QString& resName) const {
    if (resName.isEmpty()) return nullptr;
    const QString key = QStringLiteral("%1|%2").arg(pageIdx).arg(resName);
    {
        QMutexLocker lk(const_cast<QMutex*>(&m_fontMu));
        auto it = m_fontMaps.constFind(key);
        if (it != m_fontMaps.constEnd()) return it.value();
    }
    std::shared_ptr<FontMap> fm;
    ValuePtr res = pageResources(pageIdx);
    if (res) {
        ValuePtr fonts = resolve(res->get("Font"));
        if (fonts && fonts->isDict()) {
            const QByteArray nm = resName.toLatin1();
            ValuePtr fd = resolve(fonts->get(nm.constData()));
            if (fd && fd->isDict()) fm = FontMap::build(*this, fd);
        }
    }
    if (!fm) fm = std::make_shared<FontMap>();
    QMutexLocker lk(const_cast<QMutex*>(&m_fontMu));
    m_fontMaps.insert(key, fm);
    return fm;
}

} // namespace pdfstruct
