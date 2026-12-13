// ══════════════════════════════════════════════════════════════════════════════
// TR-T2 — Forms: liệt kê / điền / lưu bằng môi trường form-fill của PDFium
// ══════════════════════════════════════════════════════════════════════════════
#ifdef _WIN32
#  define NOMINMAX
#  define WIN32_LEAN_AND_MEAN
#endif
#include "PdfForm.h"
#include "PdfiumLock.h"
#include "PdfDocument.h"
#include "PdfiumLock.h"

#include <QFile>
#include <QFileInfo>
#include <QImage>
#include <QSaveFile>

#include <fpdfview.h>
#include <fpdf_annot.h>
#include <fpdf_formfill.h>
#include <fpdf_save.h>

#include <qpdf/QPDF.hh>
#include <qpdf/QPDFObjectHandle.hh>
#include <qpdf/QPDFWriter.hh>

#include <algorithm>
#include <cmath>
#include <cstring>
#include <exception>

namespace pdfform {

namespace {

// ── môi trường form-fill tối thiểu ──────────────────────────────────────────
void ffiNoopInvalidate(FPDF_FORMFILLINFO*, FPDF_PAGE, double, double, double, double) {}
void ffiNoopSetCursor(FPDF_FORMFILLINFO*, int) {}
int  ffiSetTimer(FPDF_FORMFILLINFO*, int, TimerCallback) { return 0; }
void ffiKillTimer(FPDF_FORMFILLINFO*, int) {}
FPDF_SYSTEMTIME ffiLocalTime(FPDF_FORMFILLINFO*) {
    FPDF_SYSTEMTIME t{};
    return t;
}
FPDF_PAGE ffiGetPage(FPDF_FORMFILLINFO*, FPDF_DOCUMENT, int) { return nullptr; }
FPDF_PAGE ffiGetCurrentPage(FPDF_FORMFILLINFO*, FPDF_DOCUMENT) { return nullptr; }
int ffiGetRotation(FPDF_FORMFILLINFO*, FPDF_PAGE) { return 0; }

// Giữ struct sống suốt phiên (PDFium giữ con trỏ).
FPDF_FORMFILLINFO makeFormInfo() {
    FPDF_FORMFILLINFO fi{};
    fi.version = 1;
    fi.Release = nullptr;
    fi.FFI_Invalidate = &ffiNoopInvalidate;
    fi.FFI_OutputSelectedRect = nullptr;
    fi.FFI_SetCursor = &ffiNoopSetCursor;
    fi.FFI_SetTimer = &ffiSetTimer;
    fi.FFI_KillTimer = &ffiKillTimer;
    fi.FFI_GetLocalTime = &ffiLocalTime;
    fi.FFI_OnChange = nullptr;
    fi.FFI_GetPage = &ffiGetPage;
    fi.FFI_GetCurrentPage = &ffiGetCurrentPage;
    fi.FFI_GetRotation = &ffiGetRotation;
    return fi;
}

QString fromWide(const QVector<FPDF_WCHAR>& buf, unsigned long bytes) {
    if (bytes < 2) return QString();
    const int chars = int(bytes / 2);
    return QString::fromUtf16(reinterpret_cast<const char16_t*>(buf.constData()),
                              chars > 0 ? chars - 1 : 0);   // bỏ NUL cuối
}

QString annotString(FPDF_ANNOTATION annot, const char* key) {
    const unsigned long n = FPDFAnnot_GetStringValue(annot, key, nullptr, 0);
    if (n < 2) return QString();
    QVector<FPDF_WCHAR> buf(int(n / 2) + 2, 0);
    const unsigned long got = FPDFAnnot_GetStringValue(
        annot, key, buf.data(), static_cast<unsigned long>(buf.size() * 2));
    return fromWide(buf, got);
}

struct MemWriter : public FPDF_FILEWRITE {
    QByteArray data;
};
int writeBlock(FPDF_FILEWRITE* self, const void* data, unsigned long size) {
    auto* w = static_cast<MemWriter*>(self);
    w->data.append(static_cast<const char*>(data), int(size));
    return 1;
}

// ── cây trường của AcroForm (đọc/ghi bằng qpdf) ─────────────────────────────
// /FT và /Ff được KẾ THỪA từ trường cha, nên phải đi ngược lên /Parent.
QPDFObjectHandle inheritedKey(QPDFObjectHandle f, const char* key) {
    for (int guard = 0; f.isDictionary() && guard < 16; ++guard) {
        if (f.hasKey(key)) return f.getKey(key);
        if (!f.hasKey("/Parent")) break;
        f = f.getKey("/Parent");
    }
    return QPDFObjectHandle::newNull();
}

QString fieldName(QPDFObjectHandle f) {
    if (!f.isDictionary() || !f.hasKey("/T")) return QString();
    QPDFObjectHandle t = f.getKey("/T");
    if (!t.isString()) return QString();
    try {
        return QString::fromStdString(t.getUTF8Value());
    } catch (...) {
        return QString();
    }
}

// Các widget (ô hiển thị) của một trường. Trường gộp (field == widget) trả về chính nó.
QVector<QPDFObjectHandle> widgetsOf(QPDFObjectHandle f) {
    QVector<QPDFObjectHandle> out;
    if (!f.isDictionary()) return out;
    if (f.hasKey("/Kids")) {
        QPDFObjectHandle kids = f.getKey("/Kids");
        if (kids.isArray()) {
            for (int i = 0; i < kids.getArrayNItems(); ++i) {
                QPDFObjectHandle k = kids.getArrayItem(i);
                if (!k.isDictionary()) continue;
                if (k.hasKey("/Subtype") && k.getKey("/Subtype").isName() &&
                    k.getKey("/Subtype").getName() == "/Widget")
                    out.append(k);
            }
        }
    }
    if (out.isEmpty() && f.hasKey("/Subtype") && f.getKey("/Subtype").isName() &&
        f.getKey("/Subtype").getName() == "/Widget")
        out.append(f);
    return out;
}

// Tên trạng thái "bật" của widget = khoá trong /AP /N khác /Off.
QString onStateName(QPDFObjectHandle widget) {
    if (!widget.isDictionary() || !widget.hasKey("/AP")) return QString();
    QPDFObjectHandle ap = widget.getKey("/AP");
    if (!ap.isDictionary() || !ap.hasKey("/N")) return QString();
    QPDFObjectHandle n = ap.getKey("/N");
    if (!n.isDictionary()) return QString();
    for (const std::string& k : n.getKeys())
        if (k != "/Off") return QString::fromStdString(k);
    return QString();
}

void collectFields(QPDFObjectHandle node, QVector<QPDFObjectHandle>* out) {
    if (!node.isDictionary()) return;
    if (!fieldName(node).isEmpty()) out->append(node);
    if (node.hasKey("/Kids")) {
        QPDFObjectHandle kids = node.getKey("/Kids");
        if (kids.isArray())
            for (int i = 0; i < kids.getArrayNItems(); ++i)
                collectFields(kids.getArrayItem(i), out);
    }
}

bool truthy(const QString& v) {
    const QString s = v.trimmed().toLower();
    return s == QLatin1String("1") || s == QLatin1String("true") || s == QLatin1String("yes") ||
           s == QLatin1String("on") || s == QLatin1String("checked") || s == QLatin1String("x");
}

bool openQpdf(QPDF& pdf, const QString& src, QString* err) {
    try {
        pdf.processFile(src.toUtf8().constData());
        return true;
    } catch (const std::exception& e) {
        if (err) *err = QString::fromStdString(e.what());
        return false;
    }
}

bool saveQpdf(QPDF& pdf, const QString& out, QString* err) {
    try {
        QPDFWriter w(pdf, out.toUtf8().constData());
        // KHÔNG dùng qpdf_o_preserve / qpdf_s_preserve ở đây: chế độ "giữ
        // nguyên" bỏ rơi các stream MỚI thêm (font + appearance) — đã thử và
        // /AP vẫn trỏ về stream cũ trong tệp xuất ra.
        w.setObjectStreamMode(qpdf_o_generate);
        w.write();
        return true;
    } catch (const std::exception& e) {
        QFile::remove(out);
        if (err) *err = QString::fromStdString(e.what());
        return false;
    }
}

// ══════════════════════════════════════════════════════════════════════════
// Kết xuất trang CÓ VẼ TRƯỜNG BIỂU MẪU.
// FPDF_RenderPageBitmap chỉ vẽ nội dung trang + chú thích thường; widget của
// form chỉ được vẽ qua FPDF_FFLDraw trong môi trường form-fill. Không có hàm
// này thì ảnh chụp form luôn trắng đúng như bản gốc.
// ══════════════════════════════════════════════════════════════════════════
}  // namespace
QImage renderPageWithFields(const QString& path, int pageIndex, int dpi, QString* err) {
    PdfDocument doc;
    if (!doc.open(path, QByteArray())) {
        if (err) *err = QStringLiteral("cannot open %1").arg(QFileInfo(path).fileName());
        return QImage();
    }
    if (pageIndex < 0 || pageIndex >= doc.pageCount()) return QImage();

    QMutexLocker lk(&s_pdfiumMutex);
    TR_HOLDER_TAG();
    FPDF_FORMFILLINFO fi = makeFormInfo();
    FPDF_FORMHANDLE fh = FPDFDOC_InitFormFillEnvironment(doc.raw(), &fi);
    FPDF_PAGE page = FPDF_LoadPage(doc.raw(), pageIndex);
    if (!page) {
        if (fh) FPDFDOC_ExitFormFillEnvironment(fh);
        return QImage();
    }
    if (fh) FORM_OnAfterLoadPage(page, fh);

    const double wpt = FPDF_GetPageWidth(page), hpt = FPDF_GetPageHeight(page);
    const double sc = dpi / 72.0;
    const int bw = std::max(1, int(std::lround(wpt * sc)));
    const int bh = std::max(1, int(std::lround(hpt * sc)));
    QImage img(bw, bh, QImage::Format_ARGB32);
    img.fill(Qt::white);
    FPDF_BITMAP bmp = FPDFBitmap_CreateEx(bw, bh, FPDFBitmap_BGRA, img.bits(), img.bytesPerLine());
    if (bmp) {
        FPDFBitmap_FillRect(bmp, 0, 0, bw, bh, 0xFFFFFFFF);
        // FPDF_FFLDraw chỉ vẽ LỚP FORM, không vẽ nội dung trang ⇒ phải vẽ
        // nội dung trang trước rồi mới phủ lớp form lên trên.
        FPDF_RenderPageBitmap(bmp, page, 0, 0, bw, bh, 0, 0);
        if (fh) FPDF_FFLDraw(fh, bmp, page, 0, 0, bw, bh, 0, FPDF_ANNOT);
        FPDFBitmap_Destroy(bmp);
    }
    if (fh) FORM_OnBeforeClosePage(page, fh);
    FPDF_ClosePage(page);
    if (fh) FPDFDOC_ExitFormFillEnvironment(fh);
    return img;
}


QString typeName(int type) {
    switch (type) {
    case FPDF_FORMFIELD_PUSHBUTTON: return QStringLiteral("button");
    case FPDF_FORMFIELD_CHECKBOX:   return QStringLiteral("checkbox");
    case FPDF_FORMFIELD_RADIOBUTTON:return QStringLiteral("radio");
    case FPDF_FORMFIELD_COMBOBOX:   return QStringLiteral("combo");
    case FPDF_FORMFIELD_LISTBOX:    return QStringLiteral("list");
    case FPDF_FORMFIELD_TEXTFIELD:  return QStringLiteral("text");
    case FPDF_FORMFIELD_SIGNATURE:  return QStringLiteral("signature");
    default:                        return QStringLiteral("unknown");
    }
}

QVector<Field> listFields(const QString& path, QString* err) {
    QVector<Field> out;
    PdfDocument doc;
    if (!doc.open(path, QByteArray())) {
        if (err) *err = QStringLiteral("cannot open %1").arg(QFileInfo(path).fileName());
        return out;
    }
    if (FPDF_GetFormType(doc.raw()) == FORMTYPE_NONE) {
        if (err) err->clear();
        return out;   // không có form — không phải lỗi
    }

    QMutexLocker lk(&s_pdfiumMutex);
    TR_HOLDER_TAG();
    FPDF_FORMFILLINFO fi = makeFormInfo();
    FPDF_FORMHANDLE fh = FPDFDOC_InitFormFillEnvironment(doc.raw(), &fi);
    if (!fh) {
        if (err) *err = QStringLiteral("cannot start the form engine");
        return out;
    }
    for (int p = 0; p < doc.pageCount(); ++p) {
        FPDF_PAGE page = FPDF_LoadPage(doc.raw(), p);
        if (!page) continue;
        FORM_OnAfterLoadPage(page, fh);
        const int n = FPDFPage_GetAnnotCount(page);
        for (int i = 0; i < n; ++i) {
            FPDF_ANNOTATION an = FPDFPage_GetAnnot(page, i);
            if (!an) continue;
            if (FPDFAnnot_GetSubtype(an) == FPDF_ANNOT_WIDGET) {
                Field f;
                f.page = p;
                QVector<FPDF_WCHAR> nb(1024, 0);
                const unsigned long nl = FPDFAnnot_GetFormFieldName(
                    fh, an, nb.data(), static_cast<unsigned long>(nb.size() * 2));
                f.name = fromWide(nb, nl);
                QVector<FPDF_WCHAR> vb(4096, 0);
                const unsigned long vl = FPDFAnnot_GetFormFieldValue(
                    fh, an, vb.data(), static_cast<unsigned long>(vb.size() * 2));
                f.value = fromWide(vb, vl);
                f.type = FPDFAnnot_GetFormFieldType(fh, an);
                f.tooltip = annotString(an, "TU");
                FS_RECTF r{};
                if (FPDFAnnot_GetRect(an, &r))
                    f.rectPt = QRectF(QPointF(r.left, r.bottom),
                                      QPointF(r.right, r.top)).normalized();
                const int flags = FPDFAnnot_GetFormFieldFlags(fh, an);
                f.readOnly = (flags & FPDF_FORMFLAG_READONLY) != 0;
                f.multiline = (flags & FPDF_FORMFLAG_TEXT_MULTILINE) != 0;
                if (f.type == FPDF_FORMFIELD_COMBOBOX || f.type == FPDF_FORMFIELD_LISTBOX) {
                    const int no = FPDFAnnot_GetOptionCount(fh, an);
                    for (int k = 0; k < no; ++k) {
                        QVector<FPDF_WCHAR> ob(512, 0);
                        const unsigned long ol = FPDFAnnot_GetOptionLabel(
                            fh, an, k, ob.data(), static_cast<unsigned long>(ob.size() * 2));
                        f.options.append(fromWide(ob, ol));
                    }
                }
                out.append(f);
            }
            FPDFPage_CloseAnnot(an);
        }
        FORM_OnBeforeClosePage(page, fh);
        FPDF_ClosePage(page);
    }
    FPDFDOC_ExitFormFillEnvironment(fh);
    return out;
}

bool fill(const QString& src, const QMap<QString, QString>& values, const QString& out,
          FillResult* res, QString* err) {
    QPDF pdf;
    if (!openQpdf(pdf, src, err)) return false;
    FillResult local;
    try {
        QPDFObjectHandle root = pdf.getRoot();
        if (!root.hasKey("/AcroForm")) {
            if (err) *err = QStringLiteral("this PDF has no form");
            return false;
        }
        QPDFObjectHandle acro = root.getKey("/AcroForm");
        QVector<QPDFObjectHandle> fields;
        QPDFObjectHandle fa = acro.getKey("/Fields");
        if (fa.isArray())
            for (int i = 0; i < fa.getArrayNItems(); ++i)
                collectFields(fa.getArrayItem(i), &fields);
        if (fields.isEmpty()) {
            if (err) *err = QStringLiteral("this PDF has no form");
            return false;
        }

        for (QPDFObjectHandle f : fields) {
            const QString name = fieldName(f);
            if (name.isEmpty() || !values.contains(name)) continue;
            const QString v = values.value(name);

            QPDFObjectHandle ft = inheritedKey(f, "/FT");
            const std::string type = ft.isName() ? ft.getName() : std::string();
            QPDFObjectHandle ffh = inheritedKey(f, "/Ff");
            const int ff = ffh.isInteger() ? int(ffh.getIntValue()) : 0;

            if (type == "/Btn") {
                const bool pushButton = (ff & (1 << 16)) != 0;
                const bool radio = (ff & (1 << 15)) != 0;
                if (pushButton) {
                    ++local.skipped;
                    local.notes.append(QStringLiteral("\"%1\": push button, cannot fill").arg(name));
                    continue;
                }
                const QVector<QPDFObjectHandle> ws = widgetsOf(f);
                if (radio) {
                    // Chọn đúng nút có tên trạng thái trùng giá trị mong muốn.
                    QString picked;
                    for (QPDFObjectHandle w : ws) {
                        const QString st = onStateName(w);
                        if (!st.isEmpty() && (st == v || st.mid(1) == v)) picked = st;
                    }
                    if (picked.isEmpty()) {
                        ++local.skipped;
                        local.notes.append(QStringLiteral("\"%1\": no option \"%2\"").arg(name, v));
                        continue;
                    }
                    f.replaceKey("/V", QPDFObjectHandle::newName(picked.toStdString()));
                    for (QPDFObjectHandle w : ws) {
                        const QString st = onStateName(w);
                        w.replaceKey("/AS", QPDFObjectHandle::newName(
                                                (st == picked ? picked : QStringLiteral("/Off"))
                                                    .toStdString()));
                    }
                } else {
                    // Ô đánh dấu: /V của trường và /AS của widget phải cùng tên trạng thái.
                    QString on = QStringLiteral("/Yes");
                    for (QPDFObjectHandle w : ws) {
                        const QString st = onStateName(w);
                        if (!st.isEmpty()) { on = st; break; }
                    }
                    const QString state = truthy(v) ? on : QStringLiteral("/Off");
                    f.replaceKey("/V", QPDFObjectHandle::newName(state.toStdString()));
                    for (QPDFObjectHandle w : ws)
                        w.replaceKey("/AS", QPDFObjectHandle::newName(state.toStdString()));
                }
                ++local.filled;
                continue;
            }

            if (type == "/Tx" || type == "/Ch") {
                // /V phải đặt trên CHÍNH từ điển trường. Với form tách rời
                // (widget có /Parent riêng) đặt /V lên widget là mất hút —
                // đây chính là lỗi của bản dùng FPDFAnnot_SetStringValue.
                f.replaceKey("/V", QPDFObjectHandle::newUnicodeString(v.toStdString()));
                if (type == "/Ch" && f.hasKey("/I")) f.removeKey("/I");
                ++local.filled;
                continue;
            }

            ++local.skipped;
            local.notes.append(QStringLiteral("\"%1\": unsupported field type").arg(name));
        }

        if (local.filled == 0) {
            if (err) *err = QStringLiteral("no field matched the values given");
            if (res) *res = local;
            return false;
        }
        // Giá trị đã nằm ở /V; bật NeedAppearances để trình đọc tự dựng lại
        // hình thức hiển thị từ /V (Acrobat / Chrome / Foxit đều theo cờ này).
        acro.replaceKey("/NeedAppearances", QPDFObjectHandle::newBool(true));
        if (!saveQpdf(pdf, out, err)) return false;
    } catch (const std::exception& e) {
        if (err) *err = QString::fromStdString(e.what());
        return false;
    }
    if (res) *res = local;
    return true;
}

QString fieldValue(const QString& path, const QString& name, QString* err) {
    const QVector<Field> all = listFields(path, err);
    for (const Field& f : all)
        if (f.name == name) return f.value;
    return QString();
}

}  // namespace pdfform
