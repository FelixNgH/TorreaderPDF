#include "PdfInspect.h"

#include <QDate>
#include <QDateTime>
#include <QDir>
#include <QFile>
#include <QFileInfo>
#include <QMap>
#include <QRegularExpression>
#include <QSet>
#include <QTime>

#include <algorithm>
#include <exception>
#include <set>

#include <qpdf/QPDF.hh>
#include <qpdf/QPDFEmbeddedFileDocumentHelper.hh>
#include <qpdf/QPDFEFStreamObjectHelper.hh>
#include <qpdf/QPDFFileSpecObjectHelper.hh>
#include <qpdf/QPDFObjectHandle.hh>
#include <qpdf/QPDFPageDocumentHelper.hh>
#include <qpdf/QPDFWriter.hh>
#include <qpdf/QUtil.hh>

namespace pdfin {
namespace {

QString u8(const std::string& s) { return QString::fromUtf8(s.c_str()); }

bool openPdf(QPDF& pdf, const QString& path, const QByteArray& pwd, QString* err) {
    try {
        const QByteArray p = path.toUtf8();
        if (pwd.isEmpty()) pdf.processFile(p.constData());
        else               pdf.processFile(p.constData(), pwd.constData());
        return true;
    } catch (const std::exception& e) {
        if (err) *err = u8(e.what());
        return false;
    }
}

bool writePdf(QPDF& pdf, const QString& out, QString* err) {
    try {
        QPDFWriter w(pdf, out.toUtf8().constData());
        w.setObjectStreamMode(qpdf_o_preserve);
        w.setStreamDataMode(qpdf_s_preserve);
        w.write();
        return true;
    } catch (const std::exception& e) {
        QFile::remove(out);
        if (err) *err = u8(e.what());
        return false;
    }
}

// Lấy chuỗi từ một khoá, ưu tiên UTF-16 (/Title thường là UTF-16BE).
QString strKey(QPDFObjectHandle dict, const char* key) {
    if (!dict.isDictionary()) return QString();
    QPDFObjectHandle v = dict.getKey(key);
    if (!v.isString()) return QString();
    try {
        return QString::fromStdString(v.getUTF8Value()).trimmed();
    } catch (...) {
        return QString::fromStdString(v.getStringValue()).trimmed();
    }
}

// "595 × 842 pt (A4)" — nhận diện khổ giấy quen thuộc, sai số ±6 pt.
QString sizeLabel(double w, double h) {
    if (w > h) std::swap(w, h);   // luôn so theo chiều dọc
    struct P { const char* name; double w, h; };
    static const P table[] = {
        {"A0", 2384, 3370}, {"A1", 1684, 2384}, {"A2", 1191, 1684}, {"A3", 842, 1191},
        {"A4", 595, 842},   {"A5", 420, 595},   {"A6", 298, 420},
        {"Letter", 612, 792}, {"Legal", 612, 1008}, {"Tabloid", 792, 1224},
    };
    for (const P& p : table)
        if (std::fabs(w - p.w) <= 6 && std::fabs(h - p.h) <= 6)
            return QStringLiteral("%1 × %2 pt (%3)")
                .arg(qRound(w)).arg(qRound(h)).arg(QLatin1String(p.name));
    return QStringLiteral("%1 × %2 pt").arg(qRound(w)).arg(qRound(h));
}

// Tên phông "ABCDEF+Arial" ⇒ bỏ tiền tố subset, cờ subset = true.
void splitSubset(const QString& base, QString* clean, bool* subset) {
    *subset = false;
    *clean = base;
    const QRegularExpression re(QStringLiteral("^[A-Z]{6}\\+(.+)$"));
    const auto m = re.match(base);
    if (m.hasMatch()) {
        *subset = true;
        *clean = m.captured(1);
    }
}

bool hasFontFile(QPDFObjectHandle font) {
    if (!font.isDictionary()) return false;
    QPDFObjectHandle desc = font.getKey("/FontDescriptor");
    // Type0: phông thật nằm trong /DescendantFonts[0].
    if (!desc.isDictionary() && font.getKey("/Subtype").isName() &&
        font.getKey("/Subtype").getName() == "/Type0") {
        QPDFObjectHandle df = font.getKey("/DescendantFonts");
        if (df.isArray() && df.getArrayNItems() > 0) {
            QPDFObjectHandle d0 = df.getArrayItem(0);
            if (d0.isDictionary()) desc = d0.getKey("/FontDescriptor");
        }
    }
    if (!desc.isDictionary()) return false;
    return desc.hasKey("/FontFile") || desc.hasKey("/FontFile2") || desc.hasKey("/FontFile3");
}

QString fontTypeOf(QPDFObjectHandle font) {
    if (!font.isDictionary()) return QString();
    QPDFObjectHandle st = font.getKey("/Subtype");
    if (st.isName()) return QString::fromStdString(st.getName()).mid(1);
    return QString();
}

QString encodingOf(QPDFObjectHandle font) {
    if (!font.isDictionary()) return QString();
    QPDFObjectHandle enc = font.getKey("/Encoding");
    if (enc.isName()) return QString::fromStdString(enc.getName()).mid(1);
    if (enc.isDictionary()) {
        QPDFObjectHandle be = enc.getKey("/BaseEncoding");
        if (be.isName()) return QString::fromStdString(be.getName()).mid(1);
    }
    if (font.getKey("/Subtype").isName() && font.getKey("/Subtype").getName() == "/Type0")
        return QStringLiteral("Identity-H");
    return QString();
}

}  // namespace

QString prettyPdfDate(const QString& raw) {
    QString s = raw.trimmed();
    if (s.isEmpty()) return QString();
    if (s.startsWith(QLatin1String("D:"))) s = s.mid(2);
    // Dạng: YYYYMMDDHHmmSSOHH'mm'
    const QRegularExpression re(QStringLiteral(
        "^(\\d{4})(\\d{2})?(\\d{2})?(\\d{2})?(\\d{2})?(\\d{2})?(?:([+\\-Z])(\\d{2})?'?(\\d{2})?'?)?"));
    const auto m = re.match(s);
    if (!m.hasMatch()) return raw;
    const QString y = m.captured(1), mo = m.captured(2), d = m.captured(3);
    const QString h = m.captured(4), mi = m.captured(5);
    if (y.isEmpty() || mo.isEmpty() || d.isEmpty()) return raw;
    QString out = QStringLiteral("%1-%2-%3").arg(y, mo, d);
    if (!h.isEmpty()) {
        out += QStringLiteral(" ") + h + QLatin1Char(':') + (mi.isEmpty() ? QStringLiteral("00") : mi);
    }
    const QString sign = m.captured(7);
    if (!sign.isEmpty() && sign != QLatin1String("Z")) {
        out += QStringLiteral(" ") + sign + m.captured(8) + QLatin1Char(':') + m.captured(9);
    } else if (sign == QLatin1String("Z")) {
        out += QStringLiteral(" UTC");
    }
    return out;
}

QString safeFileName(const QString& raw) {
    QString s = raw;
    s.replace(QRegularExpression(QStringLiteral("[\\\\/:*?\"<>|\\r\\n\\t]")), QStringLiteral("_"));
    s = s.trimmed();
    while (s.endsWith(QLatin1Char('.'))) s.chop(1);
    if (s.size() > 120) s = s.left(120).trimmed();
    if (s.isEmpty()) s = QStringLiteral("attachment");
    return s;
}

bool readMeta(const QString& path, const QByteArray& pwd, Meta* out, QString* err) {
    if (!out) return false;
    *out = Meta();
    out->path = path;
    out->bytes = QFileInfo(path).size();

    QPDF pdf;
    if (!openPdf(pdf, path, pwd, err)) return false;

    try {
        out->pdfVersion = QString::fromStdString(pdf.getPDFVersion());
    } catch (...) {
    }
    out->encrypted = pdf.isEncrypted();
    try {
        out->linearized = pdf.isLinearized();
    } catch (...) {
    }

    // ── /Info ──────────────────────────────────────────────────────────────
    QPDFObjectHandle info = pdf.getTrailer().getKey("/Info");
    if (info.isDictionary()) {
        out->title    = strKey(info, "/Title");
        out->author   = strKey(info, "/Author");
        out->subject  = strKey(info, "/Subject");
        out->keywords = strKey(info, "/Keywords");
        out->creator  = strKey(info, "/Creator");
        out->producer = strKey(info, "/Producer");
        out->createdRaw  = strKey(info, "/CreationDate");
        out->modifiedRaw = strKey(info, "/ModDate");
    } else {
        out->warnings << QStringLiteral("This file carries no document information (/Info).");
    }
    out->createdPretty  = prettyPdfDate(out->createdRaw);
    out->modifiedPretty = prettyPdfDate(out->modifiedRaw);

    // ── trang + khổ + phông ────────────────────────────────────────────────
    auto pages = QPDFPageDocumentHelper(pdf).getAllPages();
    out->pages = int(pages.size());

    QStringList sizes;
    QMap<QString, FontInfo> fontMap;   // key: tên|kiểu|nhúng
    for (auto& ph : pages) {
        QPDFObjectHandle page = ph.getObjectHandle();

        QPDFObjectHandle mb = page.getKey("/MediaBox");
        for (int d = 0; d < 8 && !mb.isArray(); ++d) {
            page = page.getKey("/Parent");
            if (!page.isDictionary()) break;
            mb = page.getKey("/MediaBox");
        }
        if (mb.isArray() && mb.getArrayNItems() == 4) {
            const double x0 = mb.getArrayItem(0).getNumericValue();
            const double y0 = mb.getArrayItem(1).getNumericValue();
            const double x1 = mb.getArrayItem(2).getNumericValue();
            const double y1 = mb.getArrayItem(3).getNumericValue();
            double w = std::fabs(x1 - x0), h = std::fabs(y1 - y0);
            QPDFObjectHandle rot = ph.getObjectHandle().getKey("/Rotate");
            if (rot.isInteger() && ((std::abs(rot.getIntValue()) / 90) % 2) == 1)
                std::swap(w, h);
            const QString lab = sizeLabel(w, h);
            if (!sizes.contains(lab)) sizes << lab;
        }

        QPDFObjectHandle res = ph.getObjectHandle().getKey("/Resources");
        if (!res.isDictionary()) continue;
        QPDFObjectHandle fonts = res.getKey("/Font");
        if (!fonts.isDictionary()) continue;
        for (const std::string& key : fonts.getKeys()) {
            QPDFObjectHandle f = fonts.getKey(key);
            if (!f.isDictionary()) continue;
            QString base = QString::fromStdString(
                f.getKey("/BaseFont").isName() ? f.getKey("/BaseFont").getName() : std::string());
            if (base.startsWith(QLatin1Char('/'))) base = base.mid(1);
            if (base.isEmpty()) base = QStringLiteral("(unnamed)");
            QString clean;
            bool subset = false;
            splitSubset(base, &clean, &subset);
            const QString type = fontTypeOf(f);
            const bool emb = hasFontFile(f);
            const QString enc = encodingOf(f);
            const QString k = clean + QLatin1Char('|') + type + QLatin1Char('|') +
                              QString::number(emb) + QLatin1Char('|') + enc;
            auto it = fontMap.find(k);
            if (it == fontMap.end()) {
                FontInfo fi;
                fi.name = clean;
                fi.type = type;
                fi.encoding = enc;
                fi.embedded = emb;
                fi.subset = subset;
                fi.pages = 1;
                fontMap.insert(k, fi);
            } else {
                it->pages += 1;
            }
        }
    }
    out->pageSizes = sizes;
    out->fonts = fontMap.values();
    std::sort(out->fonts.begin(), out->fonts.end(),
              [](const FontInfo& a, const FontInfo& b) { return a.name < b.name; });

    if (out->pageSizes.isEmpty())
        out->warnings << QStringLiteral("No /MediaBox found — the page size is unknown.");
    return true;
}

// ── tệp đính kèm ────────────────────────────────────────────────────────────

QList<Attachment> listAttachments(const QString& path, const QByteArray& pwd, QString* err) {
    QList<Attachment> out;
    QPDF pdf;
    if (!openPdf(pdf, path, pwd, err)) return out;
    try {
        QPDFEmbeddedFileDocumentHelper efh(pdf);
        if (!efh.hasEmbeddedFiles()) return out;
        auto files = efh.getEmbeddedFiles();
        for (auto& kv : files) {
            Attachment a;
            a.name = u8(kv.first);
            if (kv.second) {
                const std::string fn = kv.second->getFilename();
                if (!fn.empty()) a.name = u8(fn);
                a.description = u8(kv.second->getDescription());
                try {
                    QPDFObjectHandle st = kv.second->getEmbeddedFileStream();
                    if (st.isStream()) {
                        QPDFObjectHandle sub = st.getDict().getKey("/Subtype");
                        if (sub.isName()) a.mime = QString::fromStdString(sub.getName()).mid(1);
                        auto buf = st.getRawStreamData();
                        if (buf) a.bytes = qint64(buf->getSize());
                    }
                } catch (...) {
                }
            }
            out << a;
        }
    } catch (const std::exception& e) {
        if (err) *err = u8(e.what());
    }
    std::sort(out.begin(), out.end(),
              [](const Attachment& a, const Attachment& b) { return a.name < b.name; });
    return out;
}

bool extractAttachment(const QString& path, const QString& name, const QString& outPath,
                       QByteArray* data, const QByteArray& pwd, QString* err) {
    QPDF pdf;
    if (!openPdf(pdf, path, pwd, err)) return false;
    try {
        QPDFEmbeddedFileDocumentHelper efh(pdf);
        auto fs = efh.getEmbeddedFile(name.toStdString());
        if (!fs) {
            // Thử tìm theo /F hoặc /UF (tên hiển thị có thể khác khoá trong cây tên).
            for (auto& kv : efh.getEmbeddedFiles()) {
                if (!kv.second) continue;
                if (u8(kv.second->getFilename()) == name) { fs = kv.second; break; }
                if (u8(kv.first) == name) { fs = kv.second; break; }
            }
        }
        if (!fs) {
            if (err) *err = QStringLiteral("attachment not found: %1").arg(name);
            return false;
        }
        QPDFObjectHandle st = fs->getEmbeddedFileStream();
        if (!st.isStream()) {
            if (err) *err = QStringLiteral("attachment has no data stream");
            return false;
        }
        auto buf = st.getStreamData(qpdf_dl_all);
        if (!buf) {
            if (err) *err = QStringLiteral("attachment data could not be decoded");
            return false;
        }
        const QByteArray bytes(reinterpret_cast<const char*>(buf->getBuffer()),
                               int(buf->getSize()));
        if (data) *data = bytes;
        if (!outPath.isEmpty()) {
            QDir().mkpath(QFileInfo(outPath).absolutePath());
            QFile f(outPath);
            if (!f.open(QIODevice::WriteOnly)) {
                if (err) *err = QStringLiteral("cannot write %1").arg(outPath);
                return false;
            }
            f.write(bytes);
            f.close();
        }
        return true;
    } catch (const std::exception& e) {
        if (err) *err = u8(e.what());
        return false;
    }
}

bool extractAll(const QString& path, const QString& outDir, QStringList* written,
                const QByteArray& pwd, QString* err) {
    const QList<Attachment> list = listAttachments(path, pwd, err);
    if (list.isEmpty()) return true;
    QDir().mkpath(outDir);
    QSet<QString> used;
    for (const Attachment& a : list) {
        QString base = safeFileName(a.name);
        if (base.isEmpty()) base = QStringLiteral("attachment");
        QString target = QDir(outDir).filePath(base);
        int n = 2;
        while (used.contains(target.toLower()) || QFile::exists(target)) {
            const QFileInfo fi(base);
            target = QDir(outDir).filePath(
                QStringLiteral("%1 (%2).%3").arg(fi.completeBaseName()).arg(n++).arg(fi.suffix()));
        }
        used.insert(target.toLower());
        QString e;
        if (extractAttachment(path, a.name, target, nullptr, pwd, &e)) {
            if (written) *written << target;
        } else if (err && err->isEmpty()) {
            *err = e;
        }
    }
    return true;
}

bool addAttachment(const QString& src, const QString& file, const QString& name,
                   const QString& description, const QString& out,
                   const QByteArray& pwd, QString* err) {
    QFile f(file);
    if (!f.open(QIODevice::ReadOnly)) {
        if (err) *err = QStringLiteral("cannot read %1").arg(file);
        return false;
    }
    const QByteArray bytes = f.readAll();
    f.close();

    QPDF pdf;
    if (!openPdf(pdf, src, pwd, err)) return false;
    try {
        QString nm = name.trimmed();
        if (nm.isEmpty()) nm = QFileInfo(file).fileName();

        // Đoán MIME đơn giản theo phần mở rộng — đủ để trình xem hiển thị đúng.
        const QString suf = QFileInfo(file).suffix().toLower();
        QString mime = QStringLiteral("application/octet-stream");
        if (suf == QLatin1String("pdf")) mime = QStringLiteral("application/pdf");
        else if (suf == QLatin1String("txt") || suf == QLatin1String("csv") ||
                 suf == QLatin1String("log")) mime = QStringLiteral("text/plain");
        else if (suf == QLatin1String("xml")) mime = QStringLiteral("application/xml");
        else if (suf == QLatin1String("json")) mime = QStringLiteral("application/json");
        else if (suf == QLatin1String("png")) mime = QStringLiteral("image/png");
        else if (suf == QLatin1String("jpg") || suf == QLatin1String("jpeg"))
            mime = QStringLiteral("image/jpeg");
        else if (suf == QLatin1String("zip")) mime = QStringLiteral("application/zip");

        auto ef = QPDFEFStreamObjectHelper::createEFStream(
            pdf, std::string(bytes.constData(), size_t(bytes.size())));
        ef.setSubtype(mime.toStdString());

        auto spec = QPDFFileSpecObjectHelper::createFileSpec(pdf, nm.toStdString(), ef);
        if (!description.trimmed().isEmpty())
            spec.setDescription(description.trimmed().toStdString());

        QPDFEmbeddedFileDocumentHelper efh(pdf);
        efh.replaceEmbeddedFile(nm.toStdString(), spec);
#if QPDF_MAJOR_VERSION >= 12
        efh.validate(false);
#endif

        return writePdf(pdf, out, err);
    } catch (const std::exception& e) {
        if (err) *err = u8(e.what());
        return false;
    }
}

bool removeAttachment(const QString& src, const QString& name, const QString& out,
                      const QByteArray& pwd, QString* err) {
    QPDF pdf;
    if (!openPdf(pdf, src, pwd, err)) return false;
    try {
        QPDFEmbeddedFileDocumentHelper efh(pdf);
        // Khoá trong cây tên có thể khác tên hiển thị ⇒ tìm đúng khoá trước.
        std::string key = name.toStdString();
        bool found = false;
        for (auto& kv : efh.getEmbeddedFiles()) {
            if (kv.first == key || (kv.second && u8(kv.second->getFilename()) == name)) {
                key = kv.first;
                found = true;
                break;
            }
        }
        if (!found) {
            if (err) *err = QStringLiteral("attachment not found: %1").arg(name);
            return false;
        }
        if (!efh.removeEmbeddedFile(key)) {
            if (err) *err = QStringLiteral("could not remove %1").arg(name);
            return false;
        }
#if QPDF_MAJOR_VERSION >= 12
        efh.validate(false);
#endif
        return writePdf(pdf, out, err);
    } catch (const std::exception& e) {
        if (err) *err = u8(e.what());
        return false;
    }
}

bool writeMeta(const QString& src, const InfoEdit& e, const QString& out,
               const QByteArray& pwd, QString* err) {
    try {
        QPDF pdf;
        pdf.processFile(src.toUtf8().constData(), pwd.constData());
        QPDFObjectHandle info = pdf.getTrailer().getKey("/Info");
        if (!info.isDictionary()) {
            info = QPDFObjectHandle::newDictionary();
            pdf.getTrailer().replaceKey("/Info", pdf.makeIndirectObject(info));
        }
        // Gán chuỗi UTF-16 (qpdf tự mã hoá UTF-16BE khi cần).
        auto put = [&](const char* key, const QString& v) {
            if (v.isNull()) return;                 // nullptr = không đổi
            if (v.isEmpty()) {                      // rỗng = xoá
                if (info.hasKey(key)) info.removeKey(key);
                return;
            }
            info.replaceKey(key, QPDFObjectHandle::newUnicodeString(v.toStdString()));
        };
        put("/Title", e.title);
        put("/Author", e.author);
        put("/Subject", e.subject);
        put("/Keywords", e.keywords);
        put("/Creator", e.creator);
        put("/Producer", e.producer);
        auto putDate = [&](const char* key, const QString& v) {
            if (v.isNull()) return;
            if (v.isEmpty() || v == QLatin1String("-")) {
                if (info.hasKey(key)) info.removeKey(key);
                return;
            }
            info.replaceKey(key, QPDFObjectHandle::newString(v.toStdString()));
        };
        putDate("/CreationDate", e.createdRaw);
        putDate("/ModDate", e.modifiedRaw);
        // XMP cũ có thể mâu thuẫn với /Info — bỏ XMP để không hiện hai giá trị.
        QPDFObjectHandle root = pdf.getRoot();
        if (root.hasKey("/Metadata")) root.removeKey("/Metadata");
        return writePdf(pdf, out, err);
    } catch (const std::exception& ex) {
        if (err) *err = u8(ex.what());
        return false;
    }
}

}  // namespace pdfin
