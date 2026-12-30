#include "OcrEngine.h"
#include "PdfCoords.h"
#include "PdfiumLock.h"
#include <fpdf_edit.h>
#include <QCoreApplication>
#include <QDir>
#include <QElapsedTimer>
#include <QFile>
#include <QFileInfo>
#include <QImage>
#include <QMutex>
#include <QTransform>
#include <QDebug>
#include <cmath>
#include <cstdio>
#include <cstring>
#include <memory>
#include <vector>

extern QMutex s_pdfiumMutex;

#ifdef FELIXPDF_ENABLE_OCR
#include <tesseract/baseapi.h>

namespace {

#ifdef Q_OS_WIN
// CHI DUNG TREN WINDOWS. Tesseract 4.x (Ubuntu 22.04) va 5.x (vcpkg/Windows)
// khai FileReader KHAC CHU KY:
//   4.1.1: bool(*)(const STRING&, GenericVector<char>*)
//   5.x  : bool(*)(const char*,   std::vector<char>*)
// Tren Linux khong can ham nay: fopen cua glibc von nhan duong dan UTF-8.
// Tesseract doc file traineddata qua con tro ham nay khi duoc cap cho Init.
// Mac dinh Tesseract mo file bang fopen voi chuoi hep the ANSI code page
// (Windows) nen truot khi duong dan chua ky tu ngoai ASCII — rat pho bien
// voi khach hang Viet (C:/Users/Nguyen Van A/...). QFile xu ly Unicode dung
// nen moi file Tesseract can (vie/eng.traineddata, config...) deu doc qua day.
bool ocrFileReader(const char* filename, std::vector<char>* data) {
    if (!filename || !data) return false;
    QFile f(QString::fromUtf8(filename));
    if (!f.open(QIODevice::ReadOnly)) return false;
    const QByteArray bytes = f.readAll();
    if (bytes.isEmpty()) return false;
    data->assign(bytes.constData(), bytes.constData() + bytes.size());
    return true;
}
#endif  // Q_OS_WIN

// Hai bien moi truong duoi day CHI de DO LAI 3 cau hinh tren cung mot ban dung
// (bang so trong REPORT_OCR_QUALITY_R2_2026-08-16.md) va de chan doan tren may
// khach ma khong phai dung lai. Khong dat thi dung mac dinh da chot.
//   TORREADER_OCR_PSM=<0..13>  che do phan trang (3=PSM_AUTO, 11=PSM_SPARSE_TEXT)
//   TORREADER_OCR_UDPI=0       KHONG bao user_defined_dpi (nhu ban truoc khi va)
int ocrPsmSetting() {
    static const int v = []() -> int {
        const QByteArray e = qgetenv("TORREADER_OCR_PSM");
        bool ok = false;
        const int n = e.toInt(&ok);
        // Khoang hop le cua tesseract::PageSegMode: 0..13.
        if (ok && n >= 0 && n <= 13) return n;
        return OcrEngine::kDefaultPsm;
    }();
    return v;
}

bool ocrReportDpi() {
    static const bool v = (qgetenv("TORREADER_OCR_UDPI") != QByteArray("0"));
    return v;
}

} // namespace
#endif

QString OcrEngine::tessdataDir() {
    const QStringList dirs = {
        QString::fromLocal8Bit(qgetenv("TESSDATA_PREFIX")),
        QCoreApplication::applicationDirPath() + QLatin1String("/tessdata"),
        QCoreApplication::applicationDirPath() + QLatin1String("/../resources/tessdata"),
    };
    for (const QString& d : dirs) {
        if (d.isEmpty()) continue;
        // App mac dinh dung langs "vie+eng" nen can DU hai file ngon ngu.
        QFileInfo fe(d + QLatin1String("/eng.traineddata"));
        QFileInfo fv(d + QLatin1String("/vie.traineddata"));
        if (fe.isFile() && fv.isFile()) return QDir::cleanPath(d);
    }
    return QString();
}

bool OcrEngine::available(QString* whyNot) {
#ifdef FELIXPDF_ENABLE_OCR
    if (tessdataDir().isEmpty()) {
        if (whyNot) *whyNot = QStringLiteral(
            "Language data (eng.traineddata / vie.traineddata) not found. "
            "Set TESSDATA_PREFIX or place the files in tessdata/ next to the app.");
        return false;
    }
    return true;
#else
    if (whyNot) *whyNot = QStringLiteral(
        "OCR engine was not built in (Tesseract was not found at build time). "
        "Install Tesseract and rebuild to enable.");
    return false;
#endif
}

// ══════════════════════════════════════════════════════════════════════════════
// TR-AG7 muc 3/5 — OCR ĐÚNG MỘT VÙNG (point, hệ PDF gốc dưới-trái)
// ══════════════════════════════════════════════════════════════════════════════
// Vì sao cần: chữ trong khung tên bản vẽ Revit có glyph KHÔNG nằm trong lớp chữ
// (glyph cuối của "DD_TW0_AR_GL_002" được vẽ thành NÉT, không có Tj) ⇒ đọc lớp
// chữ chỉ được "DD_TW0_AR_GL_00". Đề TR-AG7 cho phép: không giải được bằng bảng
// mã thì OCR đúng vùng đó và đánh dấu nguồn. Hàm này render CHỈ vùng cần đọc
// (dịch gốc bitmap bằng start_x/start_y âm) nên rẻ hơn recognizePage rất nhiều.
QVector<OcrWord> OcrEngine::recognizeRegion(FPDF_DOCUMENT doc, int pageIndex,
                                            const QRectF& boxPt, const QString& langs,
                                            int dpi, std::function<bool()> isCancelled) {
    QVector<OcrWord> out;
#ifdef FELIXPDF_ENABLE_OCR
    if (!doc || boxPt.isNull() || boxPt.width() < 1 || boxPt.height() < 1) return out;
    const int effDpi = qBound(150, dpi, 400);
    const double k = 72.0 / double(effDpi);
    int wPx = 0, hPx = 0, stride = 0;
    std::vector<unsigned char> buf;
    // Vùng cần đọc, quy ra pixel trong ảnh trang render ở effDpi.
    int cx0 = 0, cy0 = 0;
    double pageHPt = 0, pageWPt = 0;
    int pageRotQ = 0;
    {
        TimedPdfiumLock lock(__FILE__, __LINE__);
        FPDF_PAGE page = FPDF_LoadPage(doc, pageIndex);
        if (!page) return out;
        const double wPt = FPDF_GetPageWidth(page);    // khổ ĐÃ XOAY = khổ hiển thị
        const double hPt = FPDF_GetPageHeight(page);
        pageHPt = hPt;
        pageWPt = wPt;
        const int rotQ = ((FPDFPage_GetRotation(page) % 4) + 4) % 4;
        pageRotQ = rotQ;
        const int fullW = qMax(1, int(std::lround(wPt * effDpi / 72.0)));
        const int fullH = qMax(1, int(std::lround(hPt * effDpi / 72.0)));
        // 🔴 Render CẢ TRANG rồi CẮT trong bộ nhớ. Đã thử render đúng vùng bằng
        // FPDF_RenderPageBitmapWithMatrix / start_x,start_y âm: cả hai cho ảnh lệch
        // (đo được: ảnh ra chỉ có đường kẻ, không có chữ). Render cả trang ở 200 dpi
        // rẻ (một trang A1 ~31 MB, ~0,2 s) và KHÔNG phải đoán hệ toạ độ.
        // 🔴 TR-AG7 muc 4 — rotate PHẢI là 0: FPDF_RenderPageBitmap đã tự áp /Rotate
        // của trang (ảnh ra ở khổ HIỂN THỊ). Đo được: truyền thêm rotQ*90 thì ảnh bị
        // quay THÊM đúng ngần ấy (khung tên nhảy sang mép trái, chữ ngược 180°).
        std::vector<unsigned char> full(size_t(fullW) * size_t(fullH), 255);
        FPDF_BITMAP bmp = FPDFBitmap_CreateEx(fullW, fullH, FPDFBitmap_Gray,
                                              full.data(), fullW);
        if (bmp) {
            FPDFBitmap_FillRect(bmp, 0, 0, fullW, fullH, 0xFFFFFFFF);
            FPDF_RenderPageBitmap(bmp, page, 0, 0, fullW, fullH, 0,
                                  FPDF_ANNOT | FPDF_RENDER_LIMITEDIMAGECACHE);
            FPDFBitmap_Destroy(bmp);
        }
        {
            const QByteArray df = qgetenv("TORREADER_OCR_DUMPFULL");
            if (!df.isEmpty()) {
                QImage im(full.data(), fullW, fullH, fullW, QImage::Format_Grayscale8);
                im.copy().scaled(700, 700, Qt::KeepAspectRatio).save(QString::fromLocal8Bit(df));
                qInfo().noquote() << "[ocr-full] dump" << QString::fromLocal8Bit(df)
                                  << "bmp=" << fullW << "x" << fullH << "rotQ=" << rotQ;
            }
        }
        FPDF_ClosePage(page);
        // Hộp PDF (gốc dưới-trái, hệ CHƯA xoay) → pixel của ảnh HIỂN THỊ (gốc trên-trái).
        // 🔴 Trước TR-AG7 chỉ có công thức cho trang thẳng; trang /Rotate 90 lấy y_pdf
        // làm trục dọc ⇒ cắt vào chỗ trống (đo được: ảnh ra trắng, words=0).
        const double bx0 = boxPt.left(), by0 = boxPt.top();
        const double bx1 = bx0 + boxPt.width(), by1 = by0 + boxPt.height();
        double dx0 = bx0, dx1 = bx1, dy0 = hPt - by1, dy1 = hPt - by0;             // 0°
        if (rotQ == 1)      { dx0 = by0;       dx1 = by1;       dy0 = bx0;       dy1 = bx1; }
        else if (rotQ == 2) { dx0 = wPt - bx1; dx1 = wPt - bx0; dy0 = by0;       dy1 = by1; }
        else if (rotQ == 3) { dx0 = hPt - by1; dx1 = hPt - by0; dy0 = wPt - bx1; dy1 = wPt - bx0; }
        // Nới 5 pt mỗi phía: chữ trong ô thường chạm sát mép (chữ 'D' đầu và '2'
        // cuối của số bản vẽ nằm đúng biên) — cắt sát quá thì Tesseract bỏ chữ.
        const double pad = qgetenv("TORREADER_OCR_PAD").isEmpty()
                               ? 5.0 : qgetenv("TORREADER_OCR_PAD").toDouble();
        const int px0 = int(std::floor((dx0 - pad) / k));
        const int px1 = int(std::ceil((dx1 + pad) / k));
        const int py0 = int(std::floor((dy0 - pad) / k));
        const int py1 = int(std::ceil((dy1 + pad) / k));
        cx0 = qBound(0, px0, fullW - 1);
        cy0 = qBound(0, py0, fullH - 1);
        const int cx1 = qBound(cx0 + 1, px1, fullW);
        const int cy1 = qBound(cy0 + 1, py1, fullH);
        wPx = cx1 - cx0;
        hPx = cy1 - cy0;
        stride = wPx;
        buf.assign(size_t(stride) * size_t(hPx), 255);
        for (int y = 0; y < hPx; ++y)
            std::memcpy(buf.data() + size_t(y) * size_t(stride),
                        full.data() + size_t(cy0 + y) * size_t(fullW) + size_t(cx0),
                        size_t(wPx));
    }
    if (buf.empty()) return out;
    // 🔴 TR-AG7 muc 4 — XOÁ ĐƯỜNG KẺ Ô trước khi OCR. Vùng cắt một dòng khung tên
    // luôn dính vách ô; Tesseract coi vách là nét chữ nên chỉ trả về TỪ ĐẦU TIÊN
    // (đo được: ảnh "TKCS | CT | AB-G-01-02" chỉ ra "TKCS" ⇒ không bao giờ đọc được
    // số bản vẽ). Cột/hàng nào phần lớn điểm ảnh là đen thì coi là đường kẻ và xoá.
    {
        constexpr int kDark = 128;
        std::vector<int> colDark(size_t(wPx), 0), rowDark(size_t(hPx), 0);
        for (int y = 0; y < hPx; ++y) {
            const unsigned char* p = buf.data() + size_t(y) * size_t(stride);
            for (int x = 0; x < wPx; ++x)
                if (p[x] < kDark) { ++colDark[size_t(x)]; ++rowDark[size_t(y)]; }
        }
        const int colThr = qMax(8, hPx * 3 / 4);
        const int rowThr = qMax(8, wPx * 3 / 4);
        int killed = 0;
        for (int x = 0; x < wPx; ++x)
            if (colDark[size_t(x)] >= colThr) {
                ++killed;
                for (int y = 0; y < hPx; ++y) buf[size_t(y) * size_t(stride) + size_t(x)] = 255;
            }
        for (int y = 0; y < hPx; ++y)
            if (rowDark[size_t(y)] >= rowThr) {
                ++killed;
                std::memset(buf.data() + size_t(y) * size_t(stride), 255, size_t(wPx));
            }
        if (killed) qInfo().noquote() << "[ocr-region] da xoa" << killed << "duong ke o";
    }
    {
        const QByteArray dump = qgetenv("TORREADER_OCR_DUMP");
        if (!dump.isEmpty()) {
            QImage img(reinterpret_cast<const uchar*>(buf.data()), wPx, hPx, stride,
                       QImage::Format_Grayscale8);
            img.copy().save(QString::fromLocal8Bit(dump));
            qInfo().noquote() << "[ocr-region] dump" << QString::fromLocal8Bit(dump);
        }
    }

    tesseract::TessBaseAPI api;
    const int initRc = api.Init(tessdataDir().toUtf8().constData(), 0,
                                langs.toUtf8().constData(),
                                tesseract::OEM_LSTM_ONLY,
                                nullptr, 0, nullptr, nullptr, false,
#ifdef Q_OS_WIN
                                &ocrFileReader
#else
                                nullptr
#endif
                                );
    if (initRc != 0) return out;
    // Vùng nhỏ, thường MỘT dòng: PSM 7 (SINGLE_LINE). 🔴 TR-AG7 muc 4 — nhưng vùng
    // cắt thường dính vài đường kẻ ô, PSM 7 khi đó chỉ trả về từ ĐẦU TIÊN (đo được:
    // ảnh "TKCS | CT | AB-G-01-02" chỉ ra "TKCS"). Vì vậy chạy CẢ PSM 7 và PSM 11
    // rồi giữ kết quả NHIỀU CHỮ hơn — ảnh nhỏ nên chạy hai lượt vẫn rẻ.
    api.SetVariable("user_defined_dpi", QByteArray::number(effDpi).constData());
    api.SetVariable("preserve_interword_spaces", "1");
    std::vector<OcrWord> words;
    int bestChars = -1;
    const tesseract::PageSegMode kModes[2] = { tesseract::PSM_SINGLE_LINE,
                                               tesseract::PSM_SPARSE_TEXT };
    for (const tesseract::PageSegMode mode : kModes) {
        api.SetPageSegMode(mode);
        api.SetImage(buf.data(), wPx, hPx, 1, stride);
        if (api.Recognize(nullptr) != 0) continue;
        tesseract::ResultIterator* it = api.GetIterator();
        if (!it) continue;
        std::vector<OcrWord> cur;
        int chars = 0;
        for (; !it->Empty(tesseract::RIL_WORD); it->Next(tesseract::RIL_WORD)) {
            const float conf = it->Confidence(tesseract::RIL_WORD);
            if (conf < kMinConf) continue;
            int l = 0, t = 0, r = 0, b = 0;
            if (!it->BoundingBox(tesseract::RIL_WORD, &l, &t, &r, &b)) continue;
            std::unique_ptr<char[]> txt(it->GetUTF8Text(tesseract::RIL_WORD));
            if (!txt) continue;
            const QString text = QString::fromUtf8(txt.get()).trimmed();
            if (text.isEmpty()) continue;
            OcrWord w0;
            w0.text = text;
            w0.boxPt = QRectF(l, t, r - l, b - t);   // tạm: pixel, đổi bên dưới
            w0.conf = conf;
            cur.push_back(w0);
            chars += text.size();
        }
        delete it;
        if (chars > bestChars) { bestChars = chars; words = cur; }
    }
    for (const OcrWord& w0 : words) {
        if (isCancelled && isCancelled()) break;
        const int l = int(w0.boxPt.left()), t = int(w0.boxPt.y());
        const int r = int(w0.boxPt.right()), b = int(w0.boxPt.bottom());
        const QString text = w0.text;
        const float conf = w0.conf;
        // pixel (gốc trên-trái của ẢNH HIỂN THỊ) → point PDF (gốc dưới-trái của
        // TRANG, hệ CHƯA xoay) — nghịch đảo phép đổi trục đã dùng khi cắt ảnh.
        const double ddx0 = (cx0 + l) * k, ddx1 = (cx0 + r) * k;
        const double ddy0 = (cy0 + t) * k, ddy1 = (cy0 + b) * k;
        double x0 = ddx0, x1 = ddx1, y0 = pageHPt - ddy1, y1 = pageHPt - ddy0;   // 0°
        if (pageRotQ == 1)      { x0 = ddy0; x1 = ddy1; y0 = ddx0; y1 = ddx1; }
        else if (pageRotQ == 2) { x0 = pageWPt - ddx1; x1 = pageWPt - ddx0; y0 = ddy0; y1 = ddy1; }
        else if (pageRotQ == 3) { x0 = pageWPt - ddy1; x1 = pageWPt - ddy0;
                                  y0 = pageHPt - ddx1; y1 = pageHPt - ddx0; }
        OcrWord w;
        w.text  = text;
        w.boxPt = QRectF(x0, y0, qMax(0.5, x1 - x0), qMax(0.5, y1 - y0));
        w.conf  = conf;
        out.append(w);
    }
    qInfo().noquote() << QString::asprintf("[ocr-region] page=%d rot=%d box=%.1f,%.1f %.1fx%.1f dpi=%d px=%dx%d words=%d",
                                           pageIndex, pageRotQ, boxPt.left(), boxPt.y(),
                                           boxPt.width(), boxPt.height(), effDpi, wPx, hPx, int(out.size()));
#else
    Q_UNUSED(doc); Q_UNUSED(pageIndex); Q_UNUSED(boxPt); Q_UNUSED(langs);
    Q_UNUSED(dpi); Q_UNUSED(isCancelled);
#endif
    return out;
}

QVector<OcrWord> OcrEngine::recognizePage(FPDF_DOCUMENT doc, int pageIndex,
                                          const QString& langs, int dpi,
                                          std::function<bool()> isCancelled,
                                          float minConf) {
    QVector<OcrWord> out;
#ifdef FELIXPDF_ENABLE_OCR
    if (!doc || dpi <= 0) return out;

    QElapsedTimer timer; timer.start();

    // ── Render trang thanh bitmap thang xam (giu PDFium mutex, nhanh) ──────
    double wPt = 0, hPt = 0;
    int rot = 0;
    QPointF box(0.0, 0.0);
    int wPx = 0, hPx = 0, stride = 0;
    int effDpi = dpi; // tinh that o trong khoi mutex duoi day; giu ngoai de con dung khi quy doi px->pt
    std::vector<unsigned char> buf;
    {
        TimedPdfiumLock lock(__FILE__, __LINE__);
        FPDF_PAGE page = FPDF_LoadPage(doc, pageIndex);
        if (!page) return out;
        wPt = FPDF_GetPageWidth(page);
        hPt = FPDF_GetPageHeight(page);
        rot = FPDFPage_GetRotation(page);
        box = pdfBoxOrigin(page);

        // dpi theo KICH THUOC TRANG: trang cang lon thi dpi cang cao, sao cho
        // canh dai cua anh raster dat khoang 4000-6000 px (tran 600 de khong no
        // bo nho). dpi nguoi goi truyen vao chi la can nho tuyet doi (300).
        const double maxEdgePt = qMax(wPt, hPt);
        effDpi = (maxEdgePt > 0.0)
            ? qBound(300, static_cast<int>(std::lround(5000.0 * 72.0 / maxEdgePt)), 600)
            : dpi;

        wPx = qMax(1, static_cast<int>(std::lround(wPt * effDpi / 72.0)));
        hPx = qMax(1, static_cast<int>(std::lround(hPt * effDpi / 72.0)));
        stride = wPx;
        buf.assign(static_cast<size_t>(stride) * hPx, 255);
        FPDF_BITMAP bmp = FPDFBitmap_CreateEx(wPx, hPx, FPDFBitmap_Gray,
                                              buf.data(), stride);
        if (bmp) {
            FPDFBitmap_FillRect(bmp, 0, 0, wPx, hPx, 0xFFFFFFFF);
            FPDF_RenderPageBitmap(bmp, page, 0, 0, wPx, hPx, 0,
                                  FPDF_ANNOT | FPDF_RENDER_LIMITEDIMAGECACHE);
            FPDFBitmap_Destroy(bmp);
        }
        FPDF_ClosePage(page);
        // Mutex PDFium duoc nha ra ngay truoc khi chay Tesseract (co the la giay).
    }

    if (buf.empty()) return out;

    // ── Tesseract: chay NGOAI khoa PDFium ──────────────────────────────────
    // Init kieu "in-memory" (data_size != 0) chi nap duoc MOT traineddata —
    // thu nghiem thuc te voi "vie+eng": ngon ngu thu hai bi "Failed loading
    // language 'eng'" (Tesseract Clear() giua moi ngon ngu roi doc lai file).
    // Nen dung FileReader de Tesseract doc MOI file qua QFile (Unicode-safe),
    // dua duong dan UTF-8; Windows khong con mo file bang fopen ANSI nua.
    tesseract::TessBaseAPI api;
    const int initRc = api.Init(tessdataDir().toUtf8().constData(), 0,
                                langs.toUtf8().constData(),
                                tesseract::OEM_LSTM_ONLY,
                                nullptr, 0, nullptr, nullptr, false,
#ifdef Q_OS_WIN
                                &ocrFileReader);
#else
                                nullptr);
#endif
    if (initRc != 0) return out;
    // Che do phan trang: PSM_AUTO (3) gia dinh trang VAN BAN co bo cuc, con ban
    // ve ky thuat la chu RAI RAC khap trang => PSM_SPARSE_TEXT (11). Da DO ca
    // hai tren trang scan that (bang so trong REPORT_OCR_QUALITY_R2_2026-08-16).
    const int psm = ocrPsmSetting();
    api.SetPageSegMode(static_cast<tesseract::PageSegMode>(psm));
    // Bao dpi THUC SU cua anh vua render cho Tesseract. Khong bao thi Tesseract
    // tu doan do phan giai, doan sai thi bo phan doan dong loai bo chu nho.
    const bool udpi = ocrReportDpi();
    if (udpi)
        api.SetVariable("user_defined_dpi", QByteArray::number(effDpi).constData());
    api.SetVariable("preserve_interword_spaces", "1");
    api.SetImage(buf.data(), wPx, hPx, 1, stride);
    if (api.Recognize(nullptr) != 0) return out;

    tesseract::ResultIterator* it = api.GetIterator();
    if (!it) return out;

    // Quy doi pixel -> point theo dpi THUC SU da render (effDpi), khong phai
    // dpi nguoi goi truyen vao (co the bi tran len 300-600 theo kich thuoc trang).
    const double k = 72.0 / double(effDpi);
    QRectF prevLineBox;
    int lineIndex = 0;
    int droppedLow = 0, droppedEmpty = 0;
    float confMin = 1000.0f, confMax = -1000.0f;
    for (; !it->Empty(tesseract::RIL_WORD); it->Next(tesseract::RIL_WORD)) {
        if (isCancelled && isCancelled()) break;
        const float conf = it->Confidence(tesseract::RIL_WORD);
        if (conf < minConf) { ++droppedLow; continue; }

        int left = 0, top = 0, right = 0, bottom = 0;
        if (!it->BoundingBox(tesseract::RIL_WORD, &left, &top, &right, &bottom))
            continue;

        std::unique_ptr<char[]> txt(it->GetUTF8Text(tesseract::RIL_WORD));
        if (!txt) continue;
        QString text = QString::fromUtf8(txt.get()).trimmed();
        if (text.isEmpty()) { ++droppedEmpty; continue; }

        // Hop bao cua DONG (RIL_TEXTLINE) chua tu nay — dung chung cho moi tu.
        QRectF lineBox;
        int ll = 0, lt = 0, lr = 0, lb = 0;
        if (it->BoundingBox(tesseract::RIL_TEXTLINE, &ll, &lt, &lr, &lb)) {
            const QPointF lp1 = dispToPdf(ll * k, lt * k, wPt, hPt, rot, box.x(), box.y());
            const QPointF lp2 = dispToPdf(lr * k, lb * k, wPt, hPt, rot, box.x(), box.y());
            lineBox = QRectF(lp1, lp2).normalized();
        }

        // Quy doi pixel -> point (he DISPLAY, goc tren-trai) roi sang PDF
        // user space (goc duoi-trai, da tinh /Rotate + CropBox origin).
        // Tu kiem: rot=0, box=(0,0) => x = px*72/dpi, y = hPt - py*72/dpi.
        const double xd1 = left * k,  yd1 = top * k;
        const double xd2 = right * k, yd2 = bottom * k;
        const QPointF p1 = dispToPdf(xd1, yd1, wPt, hPt, rot, box.x(), box.y());
        const QPointF p2 = dispToPdf(xd2, yd2, wPt, hPt, rot, box.x(), box.y());

        // Tu cung mot hop dong (doc lien tiep) gop vao cung lineIndex.
        if (lineBox != prevLineBox) {
            if (!prevLineBox.isNull()) ++lineIndex;
            prevLineBox = lineBox;
        }

        OcrWord w;
        w.text      = text;
        w.boxPt     = QRectF(p1, p2).normalized();
        w.conf      = conf;
        w.lineIndex = lineIndex;
        w.lineBoxPt = lineBox;
        out.append(w);
        confMin = qMin(confMin, conf);
        confMax = qMax(confMax, conf);
    }
    delete it;

    // So lieu cho nguoi dung: in ra stdout mot dong (dung khuon chuan de loc),
    // rua bo nho dem truoc khi ket thuc ham.
    // psm/udpi in kem de doc log la biet chay cau hinh nao (khong phai doan).
    qInfo().noquote() << QString::asprintf("[ocr] page=%d pagePt=%.1fx%.1f effDpi=%d px=%dx%d psm=%d udpi=%d words=%d dropped=%d minConf=%.0f confMin=%.0f confMax=%.0f ms=%lld",
           pageIndex, wPt, hPt, effDpi, wPx, hPx, psm, udpi ? 1 : 0, int(out.size()),
           droppedLow + droppedEmpty, minConf,
           out.isEmpty() ? 0.0f : confMin, out.isEmpty() ? 0.0f : confMax,
           static_cast<long long>(timer.elapsed()));
#else
    Q_UNUSED(doc); Q_UNUSED(pageIndex); Q_UNUSED(langs); Q_UNUSED(dpi);
    Q_UNUSED(isCancelled);
#endif
    return out;
}
