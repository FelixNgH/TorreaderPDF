#include "CrossCheckProject.h"
#include <QCryptographicHash>
#include <QDir>
#include <QFile>
#include <QFileInfo>
#include <QJsonArray>
#include <QJsonDocument>
#include <QMap>
#include <QSaveFile>
#include <QSet>
#include <QTemporaryDir>
#include <QtEndian>
#include <zlib.h>
#include <qpdf/QPDF.hh>
#include <qpdf/QPDFPageDocumentHelper.hh>
#include <qpdf/QPDFWriter.hh>
#include <cmath>
#include <algorithm>
#include <stdexcept>

namespace crosscheck {
QString statusName(Status s) {
    return s == Status::Match ? QStringLiteral("Match") :
           s == Status::Mismatch ? QStringLiteral("Mismatch") : QStringLiteral("Needs review");
}
QColor statusColor(Status s) {
    return s == Status::Match ? QColor("#15803d") :
           s == Status::Mismatch ? QColor("#dc2626") : QColor("#7c3aed");
}
namespace {
constexpr qsizetype MaxEntry = 512 * 1024 * 1024;
using Files = QMap<QString, QByteArray>;
void fail(const QString& message) { throw std::runtime_error(message.toUtf8().constData()); }
QByteArray readFile(const QString& path) {
    QFile file(path);
    if (!file.open(QIODevice::ReadOnly) || file.size() > MaxEntry) fail("Cannot read file: " + path);
    const auto data = file.readAll();
    if (data.size() != file.size()) fail("Incomplete read: " + path);
    return data;
}
void writeFile(const QString& path, const QByteArray& data) {
    QSaveFile file(path);
    if (!file.open(QIODevice::WriteOnly) || file.write(data) != data.size() || !file.commit())
        fail("Cannot save file: " + path);
}
QString sha(const QByteArray& data) { return QString::fromLatin1(QCryptographicHash::hash(data, QCryptographicHash::Sha256).toHex()); }
bool sameFile(const QString& a, const QString& b) {
    const QFileInfo fa(a), fb(b);
    const auto ca = fa.canonicalFilePath(), cb = fb.canonicalFilePath();
#ifdef _WIN32
    const auto sensitivity = Qt::CaseInsensitive;
#else
    const auto sensitivity = Qt::CaseSensitive;
#endif
    return fa.absoluteFilePath().compare(fb.absoluteFilePath(), sensitivity) == 0 ||
        (!ca.isEmpty() && !cb.isEmpty() && ca.compare(cb, sensitivity) == 0);
}
void u16(QByteArray& out, quint16 n) { const auto le = qToLittleEndian(n); out.append(reinterpret_cast<const char*>(&le), 2); }
void u32(QByteArray& out, quint32 n) { const auto le = qToLittleEndian(n); out.append(reinterpret_cast<const char*>(&le), 4); }
quint16 r16(const QByteArray& in, qsizetype p) {
    if (p < 0 || p + 2 > in.size()) fail("Truncated ZIP");
    return qFromLittleEndian<quint16>(in.constData() + p);
}
quint32 r32(const QByteArray& in, qsizetype p) {
    if (p < 0 || p + 4 > in.size()) fail("Truncated ZIP");
    return qFromLittleEndian<quint32>(in.constData() + p);
}
// Small ZIP32 store writer, no private Qt APIs or extra deployment dependency.
QByteArray zip(const Files& files) {
    QByteArray out, central;
    for (auto it = files.begin(); it != files.end(); ++it) {
        const auto name = it.key().toUtf8();
        const auto& data = it.value();
        const quint32 crc = crc32(0, reinterpret_cast<const Bytef*>(data.constData()), uInt(data.size()));
        const quint32 offset = quint32(out.size()), size = quint32(data.size());
        u32(out, 0x04034b50); u16(out, 20); u16(out, 0x800); u16(out, 0);
        u16(out, 0); u16(out, 0x21); u32(out, crc); u32(out, size); u32(out, size);
        u16(out, quint16(name.size())); u16(out, 0); out += name; out += data;
        u32(central, 0x02014b50); u16(central, 20); u16(central, 20); u16(central, 0x800); u16(central, 0);
        u16(central, 0); u16(central, 0x21); u32(central, crc); u32(central, size); u32(central, size);
        u16(central, quint16(name.size())); u16(central, 0); u16(central, 0); u16(central, 0); u16(central, 0);
        u32(central, 0); u32(central, offset); central += name;
    }
    const quint32 start = quint32(out.size()); out += central;
    u32(out, 0x06054b50); u16(out, 0); u16(out, 0); u16(out, quint16(files.size())); u16(out, quint16(files.size()));
    u32(out, quint32(central.size())); u32(out, start); u16(out, 0);
    return out;
}
Files unzip(const QByteArray& data) {
    qsizetype end = data.size() - 22;
    while (end >= std::max(qsizetype(0), data.size() - 65557) && r32(data, end) != 0x06054b50) --end;
    if (end < 0 || r32(data, end) != 0x06054b50 || end + 22 + r16(data, end + 20) != data.size()) fail("Invalid ZIP directory");
    if (r16(data, end + 4) || r16(data, end + 6) || r16(data, end + 8) != r16(data, end + 10)) fail("Multipart ZIP is unsupported");
    const int count = r16(data, end + 10);
    if (count != 3) fail("A .pdft project must contain exactly two PDFs and pins.json");
    qsizetype p = r32(data, end + 16), total = 0;
    Files files;
    for (int i = 0; i < count; ++i) {
        if (r32(data, p) != 0x02014b50 || (r16(data, p + 8) & 1)) fail("Invalid or encrypted ZIP entry");
        const auto method = r16(data, p + 10);
        const quint32 crc = r32(data, p + 16), packed = r32(data, p + 20), size = r32(data, p + 24);
        const auto n = r16(data, p + 28), extra = r16(data, p + 30), comment = r16(data, p + 32);
        const qsizetype local = r32(data, p + 42);
        if (p + 46 + n + extra + comment > end || size > MaxEntry || packed > MaxEntry || (total += size) > 2 * MaxEntry) fail("ZIP size limit exceeded");
        const QString name = QString::fromUtf8(data.mid(p + 46, n));
        if ((name != "A.pdf" && name != "B.pdf" && name != "pins.json") || files.contains(name)) fail("Unexpected or duplicate ZIP entry");
        if (r32(data, local) != 0x04034b50) fail("Invalid ZIP local header");
        const qsizetype start = local + 30 + r16(data, local + 26) + r16(data, local + 28);
        if (start + packed > r32(data, end + 16)) fail("Invalid ZIP offset");
        QByteArray bytes;
        if (method == 0 && packed == size) bytes = data.mid(start, size);
        else if (method == 8) {
            bytes.resize(size);
            z_stream s{}; s.next_in = reinterpret_cast<Bytef*>(const_cast<char*>(data.constData() + start));
            s.avail_in = packed; s.next_out = reinterpret_cast<Bytef*>(bytes.data()); s.avail_out = size;
            if (inflateInit2(&s, -MAX_WBITS) != Z_OK) fail("Cannot initialize ZIP inflater");
            const int result = inflate(&s, Z_FINISH); inflateEnd(&s);
            if (result != Z_STREAM_END || s.total_out != size || s.total_in != packed) fail("Invalid compressed ZIP entry");
        } else fail("Unsupported ZIP compression");
        if (crc32(0, reinterpret_cast<const Bytef*>(bytes.constData()), uInt(bytes.size())) != crc) fail("ZIP checksum mismatch");
        files.insert(name, bytes); p += 46 + n + extra + comment;
    }
    return files;
}
QJsonValue pinJson(const Pin& p) {
    if (!p.present()) return QJsonValue::Null;
    return QJsonObject{{"page", p.page}, {"x", p.point.x()}, {"y", p.point.y()}};
}
QJsonObject viewJson(const ViewState& v) {
    return {{"page", v.page}, {"zoom", v.zoom}, {"centerX", v.center.x()}, {"centerY", v.center.y()}};
}
double finiteNumber(const QJsonObject& o, const char* key) {
    const auto value = o.value(QLatin1String(key));
    if (!value.isDouble() || !std::isfinite(value.toDouble())) fail("Invalid numeric field");
    return value.toDouble();
}
int integer(const QJsonObject& o, const char* key, int low, int high) {
    const double n = finiteNumber(o, key);
    if (n < low || n > high || std::floor(n) != n) fail("Invalid integer field");
    return int(n);
}
Pin parsePin(const QJsonValue& value) {
    if (value.isNull()) return {};
    if (!value.isObject()) fail("Invalid pin");
    const auto o = value.toObject();
    return {integer(o, "page", 0, 100000), QPointF(finiteNumber(o, "x"), finiteNumber(o, "y"))};
}
ViewState parseView(const QJsonObject& o) {
    ViewState v{finiteNumber(o, "zoom"), integer(o, "page", 0, 100000), QPointF(finiteNumber(o, "centerX"), finiteNumber(o, "centerY"))};
    if (v.zoom < 0.1 || v.zoom > 8 || v.center.x() < 0 || v.center.x() > 1 || v.center.y() < 0 || v.center.y() > 1) fail("Invalid view state");
    return v;
}
QString xml(QString s) {
    QString clean;
    for (const auto c : s) if (c.unicode() >= 32 || c == '\n' || c == '\r' || c == '\t') clean += c;
    return clean.toHtmlEscaped();
}
using O = QPDFObjectHandle;
O array(std::initializer_list<double> values) {
    auto a = O::newArray();
    for (double v : values) a.appendItem(O::newReal(v, 6));
    return a;
}
}
QJsonObject toJson(const Project& p) {
    QJsonArray pairs;
    for (const auto& r : p.pairs) pairs.append(QJsonObject{
        {"id", r.id}, {"number", r.number}, {"title", r.title}, {"note", r.note},
        {"status", int(r.status)}, {"color", r.color().name()}, {"creator", r.creator},
        {"created", r.created}, {"modified", r.modified}, {"a", pinJson(r.a)}, {"b", pinJson(r.b)}});
    return {{"format", "TorReader Cross-Check"}, {"version", 1}, {"coordinates", "PDF native points; page index 0-based"},
        {"nameA", p.nameA.isEmpty() ? QFileInfo(p.pathA).fileName() : p.nameA},
        {"nameB", p.nameB.isEmpty() ? QFileInfo(p.pathB).fileName() : p.nameB},
        {"viewA", viewJson(p.viewA)}, {"viewB", viewJson(p.viewB)}, {"pairs", pairs}};
}
bool save(const Project& p, const QString& path, QString* error) {
    try {
        if (sameFile(path, p.pathA) || sameFile(path, p.pathB)) fail("The project cannot replace a source PDF");
        const auto a = readFile(p.pathA), b = readFile(p.pathB);
        auto json = toJson(p); json["sha256A"] = sha(a); json["sha256B"] = sha(b);
        writeFile(path, zip({{"A.pdf", a}, {"B.pdf", b}, {"pins.json", QJsonDocument(json).toJson()}}));
        return true;
    } catch (const std::exception& e) { if (error) *error = QString::fromUtf8(e.what()); return false; }
}
bool load(const QString& path, Project* project, QString* error) {
    try {
        const auto files = unzip(readFile(path));
        QJsonParseError parse;
        const auto doc = QJsonDocument::fromJson(files.value("pins.json"), &parse);
        const auto o = doc.object();
        if (parse.error != QJsonParseError::NoError || o["format"] != "TorReader Cross-Check" || o["version"] != 1 || !o["pairs"].isArray()) fail("Invalid project format or version");
        if (sha(files.value("A.pdf")) != o["sha256A"].toString() || sha(files.value("B.pdf")) != o["sha256B"].toString()) fail("Embedded PDF hash mismatch");
        Project p;
        p.nameA = o["nameA"].toString(); p.nameB = o["nameB"].toString();
        p.viewA = parseView(o["viewA"].toObject()); p.viewB = parseView(o["viewB"].toObject());
        QSet<int> numbers; QSet<QString> ids;
        const auto records = o["pairs"].toArray();
        if (records.size() > 100000) fail("Too many pin pairs");
        for (const auto value : records) {
            const auto r = value.toObject(); Pair pair;
            pair.id = r["id"].toString(); pair.number = integer(r, "number", 1, 999999);
            if (pair.id.isEmpty() || ids.contains(pair.id) || numbers.contains(pair.number)) fail("Duplicate pair number or ID");
            ids.insert(pair.id); numbers.insert(pair.number);
            pair.status = Status(integer(r, "status", 0, 2));
            pair.title = r["title"].toString(); pair.note = r["note"].toString();
            pair.creator = r["creator"].toString(); pair.created = r["created"].toString(); pair.modified = r["modified"].toString();
            pair.a = parsePin(r["a"]); pair.b = parsePin(r["b"]);
            if (!pair.a.present() && !pair.b.present()) fail("A pair must contain at least one pin");
            p.pairs.append(pair);
        }
        p.extracted = std::make_shared<QTemporaryDir>(QDir::tempPath() + "/TorReader-XC-XXXXXX");
        if (!p.extracted->isValid()) fail("Cannot create project working directory");
        p.pathA = p.extracted->filePath("A.pdf"); p.pathB = p.extracted->filePath("B.pdf");
        writeFile(p.pathA, files.value("A.pdf")); writeFile(p.pathB, files.value("B.pdf"));
        *project = std::move(p); return true;
    } catch (const std::exception& e) { if (error) *error = QString::fromUtf8(e.what()); return false; }
}
bool exportTable(const Project& p, const QString& path, bool xlsx, QString* error) {
    try {
        if (sameFile(path, p.pathA) || sameFile(path, p.pathB)) fail("Choose a new output file; original PDFs are read-only");
        QVector<QStringList> rows{{"#", "Content", "Page A", "Page B", "Status", "Notes", "Creator", "Created (UTC)", "Pair ID"}};
        for (const auto& pair : p.pairs) rows.append({QString::number(pair.number).rightJustified(2, '0'), pair.title,
            pair.a.present() ? QString::number(pair.a.page + 1) : QString(), pair.b.present() ? QString::number(pair.b.page + 1) : QString(),
            pair.a.present() && pair.b.present() ? statusName(pair.status) : statusName(pair.status) + " / Unpaired",
            pair.note, pair.creator, pair.created, pair.id});
        if (!xlsx) {
            QString csv = QChar(0xfeff);
            for (const auto& row : rows) {
                QStringList fields;
                for (QString field : row) { field.replace('"', "\"\""); fields.append('"' + field + '"'); }
                csv += fields.join(',') + "\r\n";
            }
            writeFile(path, csv.toUtf8()); return true;
        }
        QString sheet = "<?xml version=\"1.0\" encoding=\"UTF-8\"?><worksheet xmlns=\"http://schemas.openxmlformats.org/spreadsheetml/2006/main\"><sheetViews><sheetView workbookViewId=\"0\"><pane ySplit=\"1\" topLeftCell=\"A2\" state=\"frozen\"/></sheetView></sheetViews><cols><col min=\"1\" max=\"1\" width=\"8\" customWidth=\"1\"/><col min=\"2\" max=\"2\" width=\"35\" customWidth=\"1\"/><col min=\"3\" max=\"5\" width=\"18\" customWidth=\"1\"/><col min=\"6\" max=\"9\" width=\"40\" customWidth=\"1\"/></cols><sheetData>";
        for (int r = 0; r < rows.size(); ++r) {
            sheet += QString("<row r=\"%1\">").arg(r + 1);
            for (int c = 0; c < rows[r].size(); ++c) sheet += QString("<c r=\"%1%2\" t=\"inlineStr\"><is><t xml:space=\"preserve\">%3</t></is></c>")
                .arg(QChar('A' + c)).arg(r + 1).arg(xml(rows[r][c]));
            sheet += "</row>";
        }
        sheet += QString("</sheetData><autoFilter ref=\"A1:I%1\"/></worksheet>").arg(rows.size());
        Files files;
        files["[Content_Types].xml"] = QByteArrayLiteral("<Types xmlns=\"http://schemas.openxmlformats.org/package/2006/content-types\"><Default Extension=\"rels\" ContentType=\"application/vnd.openxmlformats-package.relationships+xml\"/><Default Extension=\"xml\" ContentType=\"application/xml\"/><Override PartName=\"/xl/workbook.xml\" ContentType=\"application/vnd.openxmlformats-officedocument.spreadsheetml.sheet.main+xml\"/><Override PartName=\"/xl/worksheets/sheet1.xml\" ContentType=\"application/vnd.openxmlformats-officedocument.spreadsheetml.worksheet+xml\"/></Types>");
        files["_rels/.rels"] = QByteArrayLiteral("<Relationships xmlns=\"http://schemas.openxmlformats.org/package/2006/relationships\"><Relationship Id=\"rId1\" Type=\"http://schemas.openxmlformats.org/officeDocument/2006/relationships/officeDocument\" Target=\"xl/workbook.xml\"/></Relationships>");
        files["xl/workbook.xml"] = QByteArrayLiteral("<workbook xmlns=\"http://schemas.openxmlformats.org/spreadsheetml/2006/main\" xmlns:r=\"http://schemas.openxmlformats.org/officeDocument/2006/relationships\"><sheets><sheet name=\"Cross-Check\" sheetId=\"1\" r:id=\"rId1\"/></sheets></workbook>");
        files["xl/_rels/workbook.xml.rels"] = QByteArrayLiteral("<Relationships xmlns=\"http://schemas.openxmlformats.org/package/2006/relationships\"><Relationship Id=\"rId1\" Type=\"http://schemas.openxmlformats.org/officeDocument/2006/relationships/worksheet\" Target=\"worksheets/sheet1.xml\"/></Relationships>");
        files["xl/worksheets/sheet1.xml"] = sheet.toUtf8();
        writeFile(path, zip(files)); return true;
    } catch (const std::exception& e) { if (error) *error = QString::fromUtf8(e.what()); return false; }
}
bool exportPdf(const Project& p, bool sideB, const QString& output, QString* error) {
    try {
        const QString source = sideB ? p.pathB : p.pathA;
        if (sameFile(output, p.pathA) || sameFile(output, p.pathB)) fail("Choose a new output file; original PDFs are read-only");
        QPDF pdf; const auto bytes = readFile(source);
        pdf.processMemoryFile("Cross-Check", bytes.constData(), size_t(bytes.size()));
        auto pages = QPDFPageDocumentHelper(pdf).getAllPages();
        auto font = pdf.makeIndirectObject(O::parse("<< /Type /Font /Subtype /Type1 /BaseFont /Helvetica-Bold >>"));
        for (const auto& pair : p.pairs) {
            const auto& pin = sideB ? pair.b : pair.a;
            if (!pin.present()) continue;
            if (pin.page >= int(pages.size())) fail("Pin page is outside the PDF");
            auto page = pages[size_t(pin.page)].getObjectHandle();
            auto annots = page.getKey("/Annots");
            if (!annots.isArray()) { annots = O::newArray(); page.replaceKey("/Annots", annots); }
            const auto color = pair.color();
            const auto rgb = array({color.redF(), color.greenF(), color.blueF()});
            const QString number = QString::number(pair.number).rightJustified(2, '0');
            const double width = std::max(26.0, 9.0 * number.size() + 8);
            const QString ink = QString("%1 %2 %3").arg(color.redF(), 0, 'f', 4).arg(color.greenF(), 0, 'f', 4).arg(color.blueF(), 0, 'f', 4);
            auto pinAnnot = O::newDictionary();
            pinAnnot.replaceKey("/Type", O::newName("/Annot")); pinAnnot.replaceKey("/Subtype", O::newName("/FreeText"));
            pinAnnot.replaceKey("/Rect", array({pin.point.x() - width / 2, pin.point.y() - 12, pin.point.x() + width / 2, pin.point.y() + 12}));
            pinAnnot.replaceKey("/F", O::newInteger(4)); pinAnnot.replaceKey("/C", rgb);
            const QString contents = number + " | " + pair.title + "\n" + statusName(pair.status) +
                (pair.a.present() && pair.b.present() ? QString() : " / Unpaired") + "\n" + pair.note;
            pinAnnot.replaceKey("/Contents", O::newUnicodeString(contents.toStdString()));
            pinAnnot.replaceKey("/T", O::newUnicodeString(pair.creator.toStdString()));
            pinAnnot.replaceKey("/NM", O::newString(("TRXC-" + pair.id + "-pin").toStdString()));
            pinAnnot.replaceKey("/DA", O::newString("/Helv 12 Tf 1 1 1 rg"));
            auto appearance = pdf.newStream((QString("q %1 rg 0 0 %2 24 re f BT /Helv 12 Tf 1 1 1 rg 4 7 Td (%3) Tj ET Q").arg(ink).arg(width).arg(number)).toStdString());
            auto dict = appearance.getDict(); dict.replaceKey("/Type", O::newName("/XObject")); dict.replaceKey("/Subtype", O::newName("/Form"));
            dict.replaceKey("/BBox", array({0, 0, width, 24}));
            auto fonts = O::newDictionary(); fonts.replaceKey("/Helv", font);
            auto resources = O::newDictionary(); resources.replaceKey("/Font", fonts); dict.replaceKey("/Resources", resources);
            auto ap = O::newDictionary(); ap.replaceKey("/N", appearance); pinAnnot.replaceKey("/AP", ap);
            annots.appendItem(pdf.makeIndirectObject(pinAnnot));
            // A real standard Highlight annotation, separate from the numbered FreeText pin.
            auto highlight = O::newDictionary(); highlight.replaceKey("/Type", O::newName("/Annot")); highlight.replaceKey("/Subtype", O::newName("/Highlight"));
            highlight.replaceKey("/Rect", array({pin.point.x() - 30, pin.point.y() - 26, pin.point.x() + 30, pin.point.y() + 26}));
            highlight.replaceKey("/QuadPoints", array({pin.point.x() - 30, pin.point.y() + 26, pin.point.x() + 30, pin.point.y() + 26,
                pin.point.x() - 30, pin.point.y() - 26, pin.point.x() + 30, pin.point.y() - 26}));
            highlight.replaceKey("/C", rgb); highlight.replaceKey("/CA", O::newReal(0.18, 2));
            highlight.replaceKey("/F", O::newInteger(4)); highlight.replaceKey("/Contents", O::newUnicodeString(contents.toStdString()));
            highlight.replaceKey("/NM", O::newString(("TRXC-" + pair.id + "-status").toStdString()));
            annots.appendItem(pdf.makeIndirectObject(highlight));
        }
        // QTemporaryFile keeps a Windows handle incompatible with QPDF reopening it.
        // Write in memory, then atomically commit through the Unicode-aware Qt path.
        QPDFWriter writer(pdf); writer.setOutputMemory(); writer.setObjectStreamMode(qpdf_o_preserve); writer.write();
        const auto buffer = writer.getBufferSharedPointer();
        writeFile(output, QByteArray(reinterpret_cast<const char*>(buffer->getBuffer()), qsizetype(buffer->getSize()))); return true;
    } catch (const std::exception& e) { if (error) *error = QString::fromUtf8(e.what()); return false; }
}
}
