#include "PageOrderPdf.h"
#include "../ui/PageOrderUtil.h"

#include <fpdfview.h>
#include <fpdf_edit.h>
#include <fpdf_save.h>

#include <QFile>
#include <QSaveFile>
#include <QFileInfo>
#include <QVector>

namespace {

int readBlock(void* param, unsigned long position, unsigned char* buf, unsigned long size) {
    auto* f = static_cast<QFile*>(param);
    if (!f->seek(static_cast<qint64>(position))) return 0;
    return f->read(reinterpret_cast<char*>(buf), static_cast<qint64>(size))
                   == static_cast<qint64>(size) ? 1 : 0;
}

struct Loaded {
    QFile file;
    FPDF_FILEACCESS fa = {};
    FPDF_DOCUMENT doc = nullptr;

    explicit Loaded(const QString& path) : file(path) {}
    ~Loaded() { if (doc) FPDF_CloseDocument(doc); }

    bool open(QString* error) {
        if (!file.open(QIODevice::ReadOnly)) {
            if (error) *error = QStringLiteral("Cannot open input PDF: %1").arg(file.fileName());
            return false;
        }
        fa.m_FileLen = static_cast<unsigned long>(file.size());
        fa.m_GetBlock = readBlock;
        fa.m_Param = &file;
        doc = FPDF_LoadCustomDocument(&fa, nullptr);
        if (!doc) {
            if (error) *error = QStringLiteral("Cannot load input PDF (PDFium error %1): %2")
                                    .arg(FPDF_GetLastError()).arg(file.fileName());
            return false;
        }
        return true;
    }
};

struct SaveWriter {
    FPDF_FILEWRITE fw = {};
    QSaveFile* file = nullptr;
    static int write(FPDF_FILEWRITE* self, const void* data, unsigned long size) {
        auto* w = reinterpret_cast<SaveWriter*>(self);
        return w->file->write(reinterpret_cast<const char*>(data),
                              static_cast<qint64>(size)) == static_cast<qint64>(size) ? 1 : 0;
    }
};

bool saveAsCopy(FPDF_DOCUMENT doc, const QString& path, QString* error) {
    QSaveFile sf(path);
    if (!sf.open(QIODevice::WriteOnly)) {
        if (error) *error = QStringLiteral("Cannot write output PDF: %1").arg(path);
        return false;
    }
    SaveWriter w;
    w.fw.version = 1;
    w.fw.WriteBlock = SaveWriter::write;
    w.file = &sf;
    if (!FPDF_SaveAsCopy(doc, &w.fw, FPDF_NO_INCREMENTAL)) {
        if (error) *error = QStringLiteral("FPDF_SaveAsCopy failed");
        sf.cancelWriting();
        return false;
    }
    if (!sf.commit()) {
        if (error) *error = QStringLiteral("Cannot commit output PDF: %1").arg(path);
        return false;
    }
    return true;
}

void setError(QString* error, const QString& msg) { if (error) *error = msg; }

} // namespace

bool trApplyPageOrder(const QString& inputPath, const QList<int>& newOrder,
                      const QString& outputPath, QString* error) {
    setError(error, QString());
    if (inputPath.isEmpty() || outputPath.isEmpty()) {
        setError(error, QStringLiteral("Empty input/output path"));
        return false;
    }

    Loaded ld(inputPath);
    if (!ld.open(error)) return false;

    const int total = FPDF_GetPageCount(ld.doc);
    if (total <= 0) {
        setError(error, QStringLiteral("Input PDF has no pages"));
        return false;
    }
    if (!PageOrderUtil::isPermutation(newOrder, total)) {
        setError(error, QStringLiteral("Invalid page order: expected a full permutation of %1 pages, got %2 entries")
                            .arg(total).arg(newOrder.size()));
        return false;
    }

    if (!PageOrderUtil::isIdentity(newOrder, total)) {
        QVector<int> indices;
        indices.reserve(newOrder.size());
        for (int v : newOrder) indices.append(v);
        if (!FPDF_MovePages(ld.doc, indices.constData(),
                            static_cast<unsigned long>(indices.size()), 0)) {
            setError(error, QStringLiteral("FPDF_MovePages failed (document left untouched on disk)"));
            return false;
        }
        if (FPDF_GetPageCount(ld.doc) != total) {
            setError(error, QStringLiteral("Page count changed during reorder"));
            return false;
        }
    }

    return saveAsCopy(ld.doc, outputPath, error);
}
