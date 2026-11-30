#include "PdfViewRotate.h"
#include <QFile>
#include <QHash>
#include <QMutex>
#include <QMutexLocker>
#include <qpdf/QPDF.hh>
#include <qpdf/QPDFWriter.hh>
#include <qpdf/QPDFPageDocumentHelper.hh>
#include <qpdf/QPDFPageObjectHelper.hh>
#include <qpdf/QPDFObjectHandle.hh>
#include <exception>

namespace {
QMutex g_mx;
QHash<void*, PdfViewRotate::Restore> g_reg;

int effectiveRotate(QPDFObjectHandle page) {
    // /Rotate co the ke thua tu /Pages cha.
    for (int depth = 0; depth < 64 && page.isDictionary(); ++depth) {
        QPDFObjectHandle r = page.getKey("/Rotate");
        if (r.isInteger()) return int(((r.getIntValue() % 360) + 360) % 360) / 90;
        page = page.getKey("/Parent");
    }
    return 0;
}

void openPdf(QPDF& pdf, const QString& path, const QByteArray& pwd) {
    const QByteArray p = path.toUtf8();
    if (pwd.isEmpty()) pdf.processFile(p.constData());
    else pdf.processFile(p.constData(), pwd.constData());
}

void writePdf(QPDF& pdf, const QString& out) {
    const QByteArray o = out.toUtf8();
    QPDFWriter w(pdf, o.constData());
    w.setObjectStreamMode(qpdf_o_preserve);
    w.setStreamDataMode(qpdf_s_preserve);
    w.write();
}
}  // namespace

namespace PdfViewRotate {

bool makeRotatedCopy(const QString& src, const QString& dst, const QByteArray& pwd, int quarter,
                     QVector<int>* origRot, QString* err) {
    try {
        QPDF pdf;
        openPdf(pdf, src, pwd);
        auto pages = QPDFPageDocumentHelper(pdf).getAllPages();
        QVector<int> orig;
        for (auto& ph : pages) {
            QPDFObjectHandle pg = ph.getObjectHandle();
            const int o = effectiveRotate(pg);
            orig << o;
            pg.replaceKey("/Rotate", QPDFObjectHandle::newInteger(((o + quarter) & 3) * 90));
        }
        writePdf(pdf, dst);
        if (origRot) *origRot = orig;
        return true;
    } catch (const std::exception& e) {
        QFile::remove(dst);
        if (err) *err = QString::fromUtf8(e.what());
        return false;
    }
}

bool restoreRotation(const QString& path, const QByteArray& pwd, const QVector<int>& origRot, QString* err) {
    const QString tmp = path + QStringLiteral(".rotback.tmp");
    try {
        QPDF pdf;
        openPdf(pdf, path, pwd);
        auto pages = QPDFPageDocumentHelper(pdf).getAllPages();
        if (pages.size() != size_t(origRot.size())) {
            if (err) *err = QStringLiteral("page count changed while the view was rotated");
            return false;
        }
        for (size_t i = 0; i < pages.size(); ++i)
            pages[i].getObjectHandle().replaceKey("/Rotate", QPDFObjectHandle::newInteger((origRot[int(i)] & 3) * 90));
        writePdf(pdf, tmp);
    } catch (const std::exception& e) {
        QFile::remove(tmp);
        if (err) *err = QString::fromUtf8(e.what());
        return false;
    }
    QFile::remove(path);
    if (!QFile::rename(tmp, path)) {
        QFile::remove(tmp);
        if (err) *err = QStringLiteral("cannot replace ") + path;
        return false;
    }
    return true;
}

void setRestore(void* doc, const Restore& r) { QMutexLocker lk(&g_mx); g_reg.insert(doc, r); }
void clearRestore(void* doc) { QMutexLocker lk(&g_mx); g_reg.remove(doc); }
bool restoreFor(void* doc, Restore* out) {
    QMutexLocker lk(&g_mx);
    auto it = g_reg.constFind(doc);
    if (it == g_reg.constEnd()) return false;
    if (out) *out = it.value();
    return true;
}

}  // namespace PdfViewRotate
