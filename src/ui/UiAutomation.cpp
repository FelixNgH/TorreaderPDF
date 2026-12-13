// SPDX-License-Identifier: LicenseRef-BBCreations-Proprietary
// Copyright (c) 2026 B&B Creations. All rights reserved.
#include "UiAutomation.h"
#include "../core/PdfiumLock.h"
#include "MainWindow.h"
#include "ConvertDialogs.h"
#include "RedactGeometry.h"
#include "ContinuousView.h"
#include "RedactViewportReadiness.h"
#include "CommandRegistry.h"
#include "core/AppVersion.h"    // TR-BETA1 — TR_DISPLAY_VERSION cho tiêu đề ui-dump
#include "BrandTheme.h"
#include "AboutDialog.h"
#include "core/ExtFeatures.h"
#include "core/PdfCompare.h"
#include "core/PdfRedact.h"

#include <QtCore/QCoreApplication>
#include <QtCore/QMap>
#include <QtCore/QSet>
#include <QtCore/QJsonArray>
#include <QtCore/QJsonDocument>
#include <QtCore/QJsonObject>
#include <QtCore/QJsonParseError>
#include <QtCore/QFile>
#include <QtCore/QTimer>
#include <QtCore/QElapsedTimer>
#include <QtCore/QEventLoop>
#include <QtCore/QVector>
#include <QtCore/QDateTime>
#include <QtCore/QSettings>
#include <QtCore/QTemporaryDir>
#include <QtCore/QCryptographicHash>
#include <QtCore/QDir>
#include <QtCore/QScopeGuard>
#include <QtCore/QThreadPool>
#include <QtCore/QLibrary>
#include <QtCore/QProcess>
#include <QtCore/QStandardPaths>
#include <QtCore/QRandomGenerator>
#include <QtCore/QMutexLocker>
#include <QtConcurrent/QtConcurrentRun>
#include <exception>
#include <memory>
#include <QtWidgets/QApplication>
#include <QtWidgets/QMenuBar>
#include <QtWidgets/QMenu>
#include <QtWidgets/QToolBar>
#include <QtWidgets/QStatusBar>
#include <QtWidgets/QTabBar>
#include <QtWidgets/QTabWidget>
#include <QtWidgets/QDockWidget>
#include <QtWidgets/QStackedWidget>
#include <QtWidgets/QAbstractButton>
#include <QtWidgets/QAbstractScrollArea>
#include <QtWidgets/QScrollArea>
#include <QtWidgets/QLineEdit>
#include <QtWidgets/QLabel>
#include <QtWidgets/QComboBox>
#include <QtWidgets/QAbstractSlider>
#include <QtWidgets/QAbstractSpinBox>
#include <QtWidgets/QScrollBar>
#include <QtWidgets/QToolButton>
#include <QtWidgets/QDialog>
#include <QtWidgets/QDialogButtonBox>
#include <QtWidgets/QFileDialog>
#include <QtWidgets/QMessageBox>
#include <QtWidgets/QListWidget>
#include <QtWidgets/QProgressBar>
#include <QtWidgets/QPlainTextEdit>
#include <QtWidgets/QPushButton>
#include <QtWidgets/QSplitter>
#include <QtWidgets/QSpinBox>
#include <QtGui/QAction>
#include <QtGui/QImage>
#include <QtGui/QMouseEvent>
#include <QtGui/QPainter>
#include <QtGui/QPainterPath>
#include <QtGui/QPixmap>
#include <QtGui/QFontDatabase>
#include <QtGui/QFontInfo>
#ifdef TORREADER_NO_PDFIUM
#include "PdfView.h"
#endif
#ifndef TORREADER_NO_PDFIUM
#include "PdfGpuView.h"
#include "edit/EditE18Evidence.h"
#include "GlViewportCapture.h"
#include <QtOpenGLWidgets/QOpenGLWidget>
#include <QOpenGLContext>
#include <QOpenGLFunctions>
#include <qpdf/QPDF.hh>
#include <qpdf/QPDFPageDocumentHelper.hh>
#include <qpdf/QPDFWriter.hh>
#include <fpdf_edit.h>
#include <fpdf_text.h>
#endif

#ifdef Q_OS_WIN
#ifndef NOMINMAX
#define NOMINMAX
#endif
#ifndef WIN32_LEAN_AND_MEAN
#define WIN32_LEAN_AND_MEAN
#endif
#include <windows.h>
#endif

#include <cstdio>
#include <cstdlib>
#include <algorithm>
#include <cmath>

namespace UiAutomation {
namespace {

struct EditEvidenceFailure {};

QString argValue(const QStringList& args, const QString& name)
{
    for (int i = 0; i < args.size(); ++i) {
        const QString& s = args.at(i);
        if (s == name) {
            if (i + 1 < args.size()) return args.at(i + 1);
            return QString();
        }
        if (s.startsWith(name + QLatin1Char('=')))
            return s.mid(name.size() + 1);
    }
    return QString();
}

bool hasArg(const QStringList& args,const QString& name)
{
    for(const auto& value:args)
        if(value==name || value.startsWith(name+QLatin1Char('=')))return true;
    return false;
}

void spin(int ms)
{
    if (ms <= 0) {
        QCoreApplication::processEvents(QEventLoop::AllEvents, 10);
        return;
    }
    QEventLoop loop;
    QTimer::singleShot(ms, &loop, &QEventLoop::quit);
    loop.exec();
}

void emitJson(const QJsonObject& obj, const QString& outPath)
{
    const QByteArray ba = QJsonDocument(obj).toJson(QJsonDocument::Indented);
    if (!outPath.isEmpty()) {
        QFile f(outPath);
        if (f.open(QIODevice::WriteOnly | QIODevice::Truncate)) {
            f.write(ba);
            f.close();
        }
    } else {
        if (!ba.isEmpty())
            std::fwrite(ba.constData(), 1, static_cast<size_t>(ba.size()), stdout);
        std::fputc('\n', stdout);
    }
    std::fflush(stdout);
    std::fflush(stderr);
}

#ifndef TORREADER_NO_PDFIUM
struct RedactHistorySnapshot {
    QStringList text;
    QVector<QImage> pages;
};

bool readRedactHistorySnapshot(const QString& path, RedactHistorySnapshot* snapshot)
{
    QMutexLocker lock(&PdfDocument::pdfiumGlobalMutex());
    TR_HOLDER_TAG();
    auto document = FPDF_LoadDocument(path.toUtf8().constData(), nullptr);
    if (!document) return false;
    const auto closeDocument = qScopeGuard([&] { FPDF_CloseDocument(document); });
    for (int i = 0; i < FPDF_GetPageCount(document); ++i) {
        auto page = FPDF_LoadPage(document, i);
        if (!page) return false;
        const auto closePage = qScopeGuard([&] { FPDF_ClosePage(page); });
        auto text = FPDFText_LoadPage(page);
        if (!text) return false;
        const auto closeText = qScopeGuard([&] { FPDFText_ClosePage(text); });
        QVector<char16_t> characters(FPDFText_CountChars(text) + 1);
        const int length = FPDFText_GetText(text, 0, characters.size() - 1,
            reinterpret_cast<unsigned short*>(characters.data()));
        snapshot->text.append(QString::fromUtf16(characters.constData(), std::max(0, length - 1)));
        QImage image(qRound(FPDF_GetPageWidth(page)), qRound(FPDF_GetPageHeight(page)), QImage::Format_RGB32);
        if (image.isNull()) return false;
        image.fill(Qt::white);
        auto bitmap = FPDFBitmap_CreateEx(image.width(), image.height(), FPDFBitmap_BGRx,
            image.bits(), image.bytesPerLine());
        if (!bitmap) return false;
        FPDF_RenderPageBitmap(bitmap, page, 0, 0, image.width(), image.height(), 0, FPDF_ANNOT);
        FPDFBitmap_Destroy(bitmap);
        snapshot->pages.append(image);
    }
    return !snapshot->pages.isEmpty();
}

qint64 changedRedactHistoryPixels(const RedactHistorySnapshot& before, const RedactHistorySnapshot& after)
{
    if (before.pages.size() != after.pages.size()) return -1;
    qint64 changed = 0;
    for (qsizetype i = 0; i < before.pages.size(); ++i) {
        const auto& a = before.pages.at(i);
        const auto& b = after.pages.at(i);
        if (a.size() != b.size()) return -1;
        for (int y = 0; y < a.height(); ++y) {
            const auto* first = reinterpret_cast<const QRgb*>(a.constScanLine(y));
            const auto* second = reinterpret_cast<const QRgb*>(b.constScanLine(y));
            for (int x = 0; x < a.width(); ++x) changed += first[x] != second[x];
        }
    }
    return changed;
}

QJsonObject verifyRedactedImagePixels(const QString& source, const QString& output,
                                     int pageNumber, const QRectF& selection)
{
    QJsonObject result{{"verified", false}};
    const auto fail = [&](const QString& error) {
        result["error"] = error;
        return result;
    };
    QMutexLocker lock(&PdfDocument::pdfiumGlobalMutex());
    TR_HOLDER_TAG();
    const auto beforeDoc = FPDF_LoadDocument(source.toUtf8().constData(), nullptr);
    if (!beforeDoc) return fail(QStringLiteral("Cannot open source for image-pixel verification"));
    const auto closeBefore = qScopeGuard([&] { FPDF_CloseDocument(beforeDoc); });
    const auto afterDoc = FPDF_LoadDocument(output.toUtf8().constData(), nullptr);
    if (!afterDoc) return fail(QStringLiteral("Cannot open output for image-pixel verification"));
    const auto closeAfter = qScopeGuard([&] { FPDF_CloseDocument(afterDoc); });
    const auto beforePage = FPDF_LoadPage(beforeDoc, pageNumber);
    if (!beforePage) return fail(QStringLiteral("Cannot load the source image page"));
    const auto closeBeforePage = qScopeGuard([&] { FPDF_ClosePage(beforePage); });
    const auto afterPage = FPDF_LoadPage(afterDoc, pageNumber);
    if (!afterPage) return fail(QStringLiteral("Cannot load the output image page"));
    const auto closeAfterPage = qScopeGuard([&] { FPDF_ClosePage(afterPage); });
    struct Image { QImage pixels; QTransform toPage; };
    QVector<Image> before, after;
    const auto collect = [&](auto&& self, FPDF_PAGEOBJECT object, const QTransform& parent,
                             QVector<Image>& images, int depth) -> bool {
        if (depth > 32) return false;
        const int type = FPDFPageObj_GetType(object);
        if (type != FPDF_PAGEOBJ_IMAGE && type != FPDF_PAGEOBJ_FORM) return true;
        FS_MATRIX matrix{};
        if (!FPDFPageObj_GetMatrix(object, &matrix)) return false;
        const QTransform global = QTransform(matrix.a, matrix.b, matrix.c, matrix.d, matrix.e, matrix.f) * parent;
        if (type == FPDF_PAGEOBJ_FORM) {
            for (int i = 0; i < FPDFFormObj_CountObjects(object); ++i)
                if (!self(self, FPDFFormObj_GetObject(object, i), global, images, depth + 1)) return false;
            return true;
        }
        const auto bitmap = FPDFImageObj_GetBitmap(object);
        if (!bitmap) return false;
        const auto destroyBitmap = qScopeGuard([&] { FPDFBitmap_Destroy(bitmap); });
        const int width = FPDFBitmap_GetWidth(bitmap), height = FPDFBitmap_GetHeight(bitmap);
        const int format = FPDFBitmap_GetFormat(bitmap), stride = FPDFBitmap_GetStride(bitmap);
        if (width <= 0 || height <= 0 || qint64(width) * height > 32LL * 1024 * 1024) return false;
        const int channels = format == FPDFBitmap_Gray ? 1 : format == FPDFBitmap_BGR ? 3
            : format == FPDFBitmap_BGRx || format == FPDFBitmap_BGRA ? 4 : 0;
        const auto* data = static_cast<const uchar*>(FPDFBitmap_GetBuffer(bitmap));
        if (!channels || !data) return false;
        QImage pixels(width, height, QImage::Format_RGB32);
        if (pixels.isNull()) return false;
        for (int y = 0; y < height; ++y) {
            auto* row = reinterpret_cast<QRgb*>(pixels.scanLine(y));
            for (int x = 0; x < width; ++x) {
                const auto* pixel = data + qint64(y) * stride + x * channels;
                row[x] = qRgb(pixel[channels == 1 ? 0 : 2], pixel[channels == 1 ? 0 : 1], pixel[0]);
            }
        }
        images.append({pixels, global});
        return true;
    };
    const auto collectPage = [&](FPDF_PAGE page, QVector<Image>& images) {
        for (int i = 0; i < FPDFPage_CountObjects(page); ++i)
            if (!collect(collect, FPDFPage_GetObject(page, i), {}, images, 0)) return false;
        return true;
    };
    if (!collectPage(beforePage, before) || !collectPage(afterPage, after))
        return fail(QStringLiteral("Cannot decode all source/output image objects"));
    result["sourceImageCount"] = before.size();
    result["outputImageCount"] = after.size();
    if (before.isEmpty() || before.size() != after.size())
        return fail(QStringLiteral("Saved image object count differs from the source"));
    qint64 selectedPixels = 0, sourceInkPixels = 0, scrubbedPixels = 0, outside = 0, remaining = 0;
    for (qsizetype i = 0; i < before.size(); ++i) {
        const auto& original = before.at(i);
        const auto& saved = after.at(i);
        if (original.pixels.size() != saved.pixels.size() || original.toPage != saved.toPage)
            return fail(QStringLiteral("Saved image dimensions or placement differ from the source"));
        const int width = original.pixels.width(), height = original.pixels.height();
        for (int y = 0; y < height; ++y) {
            const auto* first = reinterpret_cast<const QRgb*>(original.pixels.constScanLine(y));
            const auto* second = reinterpret_cast<const QRgb*>(saved.pixels.constScanLine(y));
            for (int x = 0; x < width; ++x) {
                const QRectF cell(double(x) / width, 1.0 - double(y + 1) / height,
                                  1.0 / width, 1.0 / height);
                QPainterPath footprint;
                footprint.addRect(cell);
                const bool selected = original.toPage.map(footprint).intersects(selection);
                if (!selected) { outside += first[x] != second[x]; continue; }
                ++selectedPixels;
                sourceInkPixels += qRed(first[x]) < 240 && qGreen(first[x]) < 240 && qBlue(first[x]) < 240;
                scrubbedPixels += first[x] != second[x];
                remaining += second[x] != qRgb(0, 0, 0);
            }
        }
    }
    result["selectedPixels"] = double(selectedPixels);
    result["sourceInkPixels"] = double(sourceInkPixels);
    result["scrubbedPixels"] = double(scrubbedPixels);
    result["changedPixelsOutsideSelection"] = double(outside);
    result["remainingNonBlackPixels"] = double(remaining);
    result["verified"] = selectedPixels > 0 && sourceInkPixels > 0 && scrubbedPixels > 0
        && remaining == 0 && outside == 0;
    if (!result["verified"].toBool())
        result["error"] = QStringLiteral("Saved image pixels must be scrubbed beneath the overlay and preserved elsewhere");
    return result;
}
#endif

QJsonObject verifyWithPdftotext(const QString& source, const QString& output,
                              const QString& removedText, const QString& controlText,
                              int page, const QRectF& selection, bool imageOnly = false)
{
    QString executable = qEnvironmentVariable("TR_PDFTOTEXT").trimmed();
    if (executable.isEmpty())
        executable = QStandardPaths::findExecutable(QStringLiteral("pdftotext"));
#ifdef Q_OS_WIN
    if (executable.isEmpty()) {
        const QString gitTool = QStringLiteral("C:/Program Files/Git/mingw64/bin/pdftotext.exe");
        if (QFileInfo::exists(gitTool)) executable = gitTool;
    }
#endif
    QJsonObject result{{QStringLiteral("executable"), executable},
                       {QStringLiteral("verified"), false}};
    if (executable.isEmpty()) {
        result[QStringLiteral("error")] = QStringLiteral("pdftotext was not found; set TR_PDFTOTEXT");
        return result;
    }
    const auto extract = [&](const QString& path, const QString& label, QString& text,
                             bool contentOrder = false) {
        QProcess process;
        process.start(executable, {QStringLiteral("-enc"), QStringLiteral("UTF-8"),
                                  contentOrder ? QStringLiteral("-raw") : QStringLiteral("-layout"),
                                  path, QStringLiteral("-")});
        if (!process.waitForStarted(5000)) {
            result[QStringLiteral("error")] = process.errorString();
            return false;
        }
        if (!process.waitForFinished(30000)) {
            process.kill();
            process.waitForFinished(5000);
            result[QStringLiteral("error")] = QStringLiteral("pdftotext timed out on %1").arg(label);
            return false;
        }
        result[label + QStringLiteral("ExitCode")] = process.exitCode();
        if (process.exitStatus() != QProcess::NormalExit || process.exitCode() != 0) {
            result[QStringLiteral("error")] = QStringLiteral("pdftotext failed on %1: %2")
                .arg(label, QString::fromUtf8(process.readAllStandardError()));
            return false;
        }
        text = QString::fromUtf8(process.readAllStandardOutput()).simplified();
        result[label + QStringLiteral("TextChars")] = text.size();
        return true;
    };
#ifndef TORREADER_NO_PDFIUM
    // Xpdf's pdftotext (bundled with Git for Windows) cannot open Unicode
    // filenames and has no crop switches. Copy the selected source/output page
    // to ASCII filenames, preserving its content, then change page boxes in
    // separate vector-preserving copies to verify the selected area.
    QTemporaryDir crops;
    if (!crops.isValid()) {
        result[QStringLiteral("error")] = QStringLiteral("Could not create temporary text-verification crops");
        return result;
    }
    const auto writePage = [&](const QString& path, const QString& target, bool cropArea) {
        QPDF input;
        const QByteArray inputPath = path.toUtf8();
        input.processFile(inputPath.constData());
        auto pages = QPDFPageDocumentHelper(input).getAllPages();
        if (page < 0 || page >= int(pages.size())) return false;
        QPDF cropped;
        cropped.emptyPDF();
        QPDFPageDocumentHelper helper(cropped);
        helper.addPage(pages.at(page), false);
        if (cropArea) {
            auto selectedPage = helper.getAllPages().front().getObjectHandle();
            const auto box = QPDFObjectHandle::newFromRectangle(QPDFObjectHandle::Rectangle(
                selection.left(), selection.top(), selection.right(), selection.bottom()));
            selectedPage.replaceKey("/MediaBox", box);
            selectedPage.replaceKey("/CropBox", box);
        }
        const QByteArray targetPath = target.toUtf8();
        QPDFWriter writer(cropped, targetPath.constData());
        writer.write();
        return true;
    };
    const QString sourcePage = crops.filePath(QStringLiteral("source-page.pdf"));
    const QString outputPage = crops.filePath(QStringLiteral("output-page.pdf"));
    const QString sourceCrop = crops.filePath(QStringLiteral("before.pdf"));
    const QString outputCrop = crops.filePath(QStringLiteral("after.pdf"));
    try {
        if (!writePage(source, sourcePage, false) || !writePage(output, outputPage, false)
            || !writePage(source, sourceCrop, true) || !writePage(output, outputCrop, true)) {
            result[QStringLiteral("error")] = QStringLiteral("The selected page is missing from the verification crop");
            return result;
        }
    } catch (const std::exception& error) {
        result[QStringLiteral("error")] = QStringLiteral("Could not crop the verification page: %1")
            .arg(QString::fromUtf8(error.what()));
        return result;
    }
    QString sourceText, outputText;
    // Blueprint labels can overlap text from other columns in layout order.
    // Read whole-page text in content order; keep the isolated crops in layout
    // order so the selected source must still contain the exact query.
    if (!extract(sourcePage, QStringLiteral("source"), sourceText, true)
        || !extract(outputPage, QStringLiteral("output"), outputText, true)) return result;
    const QString query = removedText.simplified();
    const bool sourceContains = !query.isEmpty() && sourceText.contains(query);
    const bool outputContains = !query.isEmpty() && outputText.contains(query);
    const bool controlPreserved = controlText.isEmpty()
        || (sourceText.contains(controlText.simplified()) && outputText.contains(controlText.simplified()));
    result[QStringLiteral("sourceTextScope")] = QStringLiteral("selected-page");
    result[QStringLiteral("sourceTextPage")] = page;
    result[QStringLiteral("outputTextScope")] = QStringLiteral("selected-page");
    result[QStringLiteral("outputTextPage")] = page;
    result[QStringLiteral("pageTextOrder")] = QStringLiteral("content-stream");
    result[QStringLiteral("controlQuery")] = controlText;
    result[QStringLiteral("sourceContainsRemovedText")] = sourceContains;
    result[QStringLiteral("outputContainsRemovedText")] = outputContains;
    result[QStringLiteral("outputContainsControlText")] = controlPreserved;
    QString regionSourceText, regionText;
    if (!extract(sourceCrop, QStringLiteral("regionSource"), regionSourceText)
        || !extract(outputCrop, QStringLiteral("region"), regionText)) return result;
    const bool regionSourceContains = !query.isEmpty() && regionSourceText.contains(query);
    result[QStringLiteral("regionSourceContainsRemovedText")] = regionSourceContains;
    // The same text may legitimately remain outside the selected area.
    // Its source crop must contain the query and its output crop must be empty.
    result[QStringLiteral("verificationKind")] = imageOnly
        ? QStringLiteral("image-region-no-text") : QStringLiteral("removed-text");
    result[QStringLiteral("verified")] = controlPreserved && regionText.isEmpty()
        && (imageOnly ? query.isEmpty() && regionSourceText.isEmpty()
                      : sourceContains && regionSourceContains);
#else
    Q_UNUSED(page);
    Q_UNUSED(selection);
#endif
    if (!result.value(QStringLiteral("verified")).toBool())
        result[QStringLiteral("error")] = QStringLiteral("pdftotext must show an empty redacted region and preserve the control text");
    return result;
}

QJsonObject verifyWithQpdf(const QString& path)
{
    QString executable = qEnvironmentVariable("TR_QPDF").trimmed();
    if (executable.isEmpty())
        executable = QStandardPaths::findExecutable(QStringLiteral("qpdf"));

    QJsonObject result{{QStringLiteral("executable"), executable},
                       {QStringLiteral("available"), !executable.isEmpty()},
                       {QStringLiteral("verified"), false}};
    if (executable.isEmpty()) {
        result[QStringLiteral("error")] = QStringLiteral("qpdf was not found; set TR_QPDF");
        return result;
    }

    QProcess process;
    process.start(executable, {QStringLiteral("--check"), path});
    if (!process.waitForStarted(10000)) {
        result[QStringLiteral("error")] = process.errorString();
        return result;
    }
    if (!process.waitForFinished(180000)) {
        process.kill();
        process.waitForFinished(5000);
        result[QStringLiteral("error")] = QStringLiteral("qpdf --check timed out");
        return result;
    }

    const QString standardOutput = QString::fromLocal8Bit(process.readAllStandardOutput()).trimmed();
    const QString standardError = QString::fromLocal8Bit(process.readAllStandardError()).trimmed();
    result[QStringLiteral("exitCode")] = process.exitCode();
    result[QStringLiteral("normalExit")] = process.exitStatus() == QProcess::NormalExit;
    result[QStringLiteral("standardOutput")] = standardOutput;
    result[QStringLiteral("standardError")] = standardError;
    result[QStringLiteral("verified")] = process.exitStatus() == QProcess::NormalExit
        && process.exitCode() == 0;
    if (!result.value(QStringLiteral("verified")).toBool())
        result[QStringLiteral("error")] = standardError.isEmpty()
            ? QStringLiteral("qpdf --check returned a nonzero exit status") : standardError;
    return result;
}

QJsonObject verifyWithPdfJs(const QString& path, int pageNumber, const QString& query,
                           const QString& control, bool queryExpected)
{
    const QString modulePath = qEnvironmentVariable("TR_PDFJS_MJS").trimmed();
    QString node = qEnvironmentVariable("TR_NODE").trimmed();
    if (node.isEmpty())
        node = QStandardPaths::findExecutable(QStringLiteral("node"));

    QJsonObject result{{QStringLiteral("available"), !modulePath.isEmpty()},
                       {QStringLiteral("module"), modulePath},
                       {QStringLiteral("node"), node},
                       {QStringLiteral("verified"), false},
                       {QStringLiteral("targetPage"), pageNumber + 1}};
    if (modulePath.isEmpty()) {
        result[QStringLiteral("error")] = QStringLiteral("pdf.js was not configured; set TR_PDFJS_MJS");
        return result;
    }
    if (node.isEmpty()) {
        result[QStringLiteral("error")] = QStringLiteral("Node.js was not found; set TR_NODE");
        return result;
    }

    static const QString checker = QString::fromUtf8(R"JS(
import { readFile } from "node:fs/promises";
import { pathToFileURL } from "node:url";
const [file, query, control, rawPage] = process.argv.slice(1);
const targetPage = Number(rawPage);
const result = { pageCount: 0, targetPage, targetPageContainsQuery: false,
  targetPageContainsControl: false, error: "" };
let loadingTask;
try {
  const pdfjs = await import(pathToFileURL(process.env.PDFJS_MJS).href);
  const data = new Uint8Array(await readFile(file));
  loadingTask = pdfjs.getDocument({ data, verbosity: 0, isEvalSupported: false });
  const doc = await loadingTask.promise;
  result.pageCount = doc.numPages;
  for (let i = 1; i <= doc.numPages; i++) {
    const page = await doc.getPage(i);
    if (i === targetPage) {
      const content = await page.getTextContent();
      const text = content.items.map(item => typeof item.str === "string" ? item.str : "")
        .join(" ").replace(/\s+/g, " ").trim();
      result.targetPageContainsQuery = Boolean(query) && text.includes(query);
      result.targetPageContainsControl = text.includes(control);
    }
  }
} catch (error) {
  result.error = String(error && error.message ? error.message : error).slice(0, 300);
} finally {
  try {
    await loadingTask?.destroy();
  } catch (error) {
    result.error ||= String(error && error.message ? error.message : error).slice(0, 300);
  }
}
console.log(JSON.stringify(result));
if (result.error || !Number.isInteger(result.pageCount) || result.pageCount < 1 ||
    !Number.isInteger(targetPage) || targetPage < 1 || targetPage > result.pageCount)
  process.exitCode = 1;
)JS");

    QProcess process;
    QProcessEnvironment environment = QProcessEnvironment::systemEnvironment();
    environment.insert(QStringLiteral("PDFJS_MJS"), modulePath);
    process.setProcessEnvironment(environment);
    process.start(node, {QStringLiteral("--input-type=module"), QStringLiteral("-e"), checker,
        path, query, control, QString::number(pageNumber + 1)});
    if (!process.waitForStarted(10000)) {
        result[QStringLiteral("error")] = process.errorString();
        return result;
    }
    if (!process.waitForFinished(180000)) {
        process.kill();
        process.waitForFinished(5000);
        result[QStringLiteral("error")] = QStringLiteral("pdf.js verification timed out");
        return result;
    }

    const QString standardOutput = QString::fromLocal8Bit(process.readAllStandardOutput()).trimmed();
    const QString standardError = QString::fromLocal8Bit(process.readAllStandardError()).trimmed();
    result[QStringLiteral("exitCode")] = process.exitCode();
    result[QStringLiteral("normalExit")] = process.exitStatus() == QProcess::NormalExit;
    result[QStringLiteral("standardOutput")] = standardOutput;
    result[QStringLiteral("standardError")] = standardError;
    QJsonParseError parseError;
    const QJsonDocument document = QJsonDocument::fromJson(standardOutput.toUtf8(), &parseError);
    if (parseError.error == QJsonParseError::NoError && document.isObject()) {
        const QJsonObject parsed = document.object();
        result[QStringLiteral("pageCount")] = parsed.value(QStringLiteral("pageCount"));
        result[QStringLiteral("targetPageContainsQuery")] = parsed.value(QStringLiteral("targetPageContainsQuery"));
        result[QStringLiteral("targetPageContainsControl")] = parsed.value(QStringLiteral("targetPageContainsControl"));
        result[QStringLiteral("readerError")] = parsed.value(QStringLiteral("error"));
    }
    const bool contentMatches = result.value(QStringLiteral("targetPageContainsQuery")).toBool()
            == queryExpected
        && result.value(QStringLiteral("targetPageContainsControl")).toBool();
    result[QStringLiteral("contentMatches")] = contentMatches;
    result[QStringLiteral("verified")] = process.exitStatus() == QProcess::NormalExit
        && process.exitCode() == 0
        && parseError.error == QJsonParseError::NoError && document.isObject()
        && result.value(QStringLiteral("pageCount")).toInt() > 0
        && contentMatches
        && result.value(QStringLiteral("readerError")).toString().isEmpty();
    if (!result.value(QStringLiteral("verified")).toBool()) {
        const QString readerError = result.value(QStringLiteral("readerError")).toString();
        result[QStringLiteral("error")] = !readerError.isEmpty() ? readerError
            : !standardError.isEmpty() ? standardError
            : parseError.error != QJsonParseError::NoError ? parseError.errorString()
            : QStringLiteral("pdf.js failed to verify page count or text content");
    }
    return result;
}

QJsonObject verifyWithPdfJsRender(const QString& source, const QString& output, int pageNumber,
                                  const QString& query, const QString& control,
                                  const QRectF& selection, bool queryExpected, bool imageOnly = false)
{
    const QString canvasModule = qEnvironmentVariable("TR_PDFJS_CANVAS_MJS").trimmed();
    QString node = qEnvironmentVariable("TR_NODE").trimmed();
    if (node.isEmpty()) node = QStandardPaths::findExecutable(QStringLiteral("node"));
    QJsonObject result{{QStringLiteral("available"), !canvasModule.isEmpty()},
                       {QStringLiteral("canvasModule"), canvasModule},
                       {QStringLiteral("node"), node},
                       {QStringLiteral("verified"), false}};
    if (canvasModule.isEmpty()) {
        result[QStringLiteral("error")] = QStringLiteral("PDF.js canvas renderer was not configured");
        return result;
    }
    const QString pdfJsModule = qEnvironmentVariable("TR_PDFJS_MJS").trimmed();
    if (pdfJsModule.isEmpty() || node.isEmpty()) {
        result[QStringLiteral("error")] = QStringLiteral("PDF.js module and Node.js are required for render comparison");
        return result;
    }

    static const QString checker = QString::fromUtf8(R"JS(
import { readFile, writeFile } from "node:fs/promises";
import { dirname, resolve } from "node:path";
import { pathToFileURL } from "node:url";
const [sourcePath, outputPath, query, control, rawPage, rawSelection, rawQueryExpected, rawImageOnly] = process.argv.slice(1);
const pageNumber = Number(rawPage);
const selection = JSON.parse(rawSelection);
const queryExpected = rawQueryExpected === "true";
const imageOnly = rawImageOnly === "true";
const result = { sourcePageCount: 0, outputPageCount: 0, pageWidth: 0, pageHeight: 0,
  sourceOptionalContentGroupCount: 0, outputOptionalContentGroupCount: 0,
  optionalContentStatesMatch: false,
  sourceQueryVisible: false, queryMatches: false, controlTextVisible: false,
  sourceInkPixelsInSelection: 0,
  comparedPages: 0, changedPixelsOnOtherPages: 0,
  controlRegionChangedPixels: -1, changedPixels: 0, changedPixelsInsideSelection: 0,
  changedPixelsOutsideSelection: -1, blackFractionInSelection: 0, blackRegionVerified: false,
  error: "" };
let sourceDocument, outputDocument;
const loadingTasks = [];
async function loadDocument(pdfjs, path, standardFontDataUrl) {
  const data = new Uint8Array(await readFile(path));
  const task = pdfjs.getDocument({ data, verbosity: 0, isEvalSupported: false,
    standardFontDataUrl });
  loadingTasks.push(task);
  return await task.promise;
}
async function renderPage(document, canvasModule, number) {
  const page = await document.getPage(number);
  const viewport = page.getViewport({ scale: 1 });
  const canvas = canvasModule.createCanvas(Math.ceil(viewport.width), Math.ceil(viewport.height));
  const context = canvas.getContext("2d");
  await page.render({ canvasContext: context, viewport, background: "rgb(255,255,255)" }).promise;
  const image = context.getImageData(0, 0, canvas.width, canvas.height).data;
  const textContent = await page.getTextContent();
  const text = textContent.items.map(item => typeof item.str === "string" ? item.str : "").join(" ");
  const pageCount = document.numPages;
  page.cleanup();
  return { image, width: canvas.width, height: canvas.height, viewport,
    items: textContent.items, text, pageCount };
}
async function optionalContentStates(document) {
  const config = await document.getOptionalContentConfig();
  // Object references may be renumbered by Save; compare the named layers'
  // rendering intent and current visibility instead of PDF object numbers.
  const groups = typeof config[Symbol.iterator] === "function"
    ? Array.from(config, ([, group]) => group) : Object.values(config.getGroups() || {});
  return groups.map(group =>
    JSON.stringify([group.name, group.intent, group.visible])).sort();
}
function clippedRect(x1, y1, x2, y2, width, height, margin = 0) {
  return { left: Math.max(0, Math.floor(Math.min(x1, x2)) - margin),
    top: Math.max(0, Math.floor(Math.min(y1, y2)) - margin),
    right: Math.min(width, Math.ceil(Math.max(x1, x2)) + margin),
    bottom: Math.min(height, Math.ceil(Math.max(y1, y2)) + margin) };
}
function viewportRect(viewport, x1, y1, x2, y2) {
  return [...viewport.convertToViewportPoint(x1, y1), ...viewport.convertToViewportPoint(x2, y2)];
}
function textRects(items, viewport, width, height, text) {
  return items.filter(item => typeof item.str === "string" && item.str.includes(text)).map(item => {
    const r = viewportRect(viewport, item.transform[4], item.transform[5],
      item.transform[4] + item.width, item.transform[5] + item.height);
    return clippedRect(r[0], r[1], r[2], r[3], width, height, 1);
  });
}
function countDark(image, width, rect) {
  let count = 0;
  for (let y = rect.top; y < rect.bottom; y++) for (let x = rect.left; x < rect.right; x++) {
    const offset = (y * width + x) * 4;
    if (image[offset] < 240 && image[offset + 1] < 240 && image[offset + 2] < 240) count++;
  }
  return count;
}
try {
  const pdfjs = await import(pathToFileURL(process.env.PDFJS_MJS).href);
  const canvasModule = await import(pathToFileURL(process.env.PDFJS_CANVAS_MJS).href);
  globalThis.DOMMatrix = canvasModule.DOMMatrix;
  globalThis.ImageData = canvasModule.ImageData;
  globalThis.Path2D = canvasModule.Path2D;
  const standardFontDataUrl = (process.env.PDFJS_STANDARD_FONTS ||
    resolve(dirname(process.env.PDFJS_MJS), "../../standard_fonts"))
    .replaceAll("\\", "/").replace(/\/?$/, "/");
  [sourceDocument, outputDocument] = await Promise.all([
    loadDocument(pdfjs, sourcePath, standardFontDataUrl),
    loadDocument(pdfjs, outputPath, standardFontDataUrl)
  ]);
  const [sourceLayers, outputLayers] = await Promise.all([
    optionalContentStates(sourceDocument), optionalContentStates(outputDocument)
  ]);
  result.sourceOptionalContentGroupCount = sourceLayers.length;
  result.outputOptionalContentGroupCount = outputLayers.length;
  result.optionalContentStatesMatch = JSON.stringify(sourceLayers) === JSON.stringify(outputLayers);
  const [before, after] = await Promise.all([
    renderPage(sourceDocument, canvasModule, pageNumber),
    renderPage(outputDocument, canvasModule, pageNumber)
  ]);
  result.comparedPages = 1;
  result.sourcePageCount = before.pageCount;
  result.outputPageCount = after.pageCount;
  result.pageWidth = before.width;
  result.pageHeight = before.height;
  if (before.width !== after.width || before.height !== after.height) throw new Error("Rendered page dimensions differ");
  const selectionCorners = viewportRect(before.viewport, selection[0], selection[1],
    selection[0] + selection[2], selection[1] + selection[3]);
  const selected = clippedRect(selectionCorners[0], selectionCorners[1], selectionCorners[2],
    selectionCorners[3], before.width, before.height);
  const selectedInterior = { left: Math.min(selected.right, selected.left + 2),
    top: Math.min(selected.bottom, selected.top + 2), right: Math.max(selected.left, selected.right - 2),
    bottom: Math.max(selected.top, selected.bottom - 2) };
  const expectedChange = selected;
  result.sourceInkPixelsInSelection = countDark(before.image, before.width, selectedInterior);
  const sourceQueryRects = query ? textRects(before.items, before.viewport, before.width, before.height, query) : [];
  result.sourceQueryVisible = sourceQueryRects.some(rect => countDark(before.image, before.width, {
    left: Math.max(rect.left, selected.left), top: Math.max(rect.top, selected.top),
    right: Math.min(rect.right, selected.right), bottom: Math.min(rect.bottom, selected.bottom)
  }) > 0);
  result.queryMatches = (Boolean(query) && after.text.includes(query)) === queryExpected;
  const sourceControlRects = control ? textRects(before.items, before.viewport, before.width, before.height, control) : [];
  const outputControlRects = control ? textRects(after.items, after.viewport, after.width, after.height, control) : [];
  let controlRegionChangedPixels = 0;
  for (const rect of sourceControlRects) {
    for (let y = rect.top; y < rect.bottom; y++) for (let x = rect.left; x < rect.right; x++) {
      const offset = (y * before.width + x) * 4;
      if (Math.max(Math.abs(before.image[offset] - after.image[offset]),
          Math.abs(before.image[offset + 1] - after.image[offset + 1]),
          Math.abs(before.image[offset + 2] - after.image[offset + 2])) > 8) controlRegionChangedPixels++;
    }
  }
  result.controlRegionChangedPixels = control ? controlRegionChangedPixels : 0;
  result.controlTextVisible = !control || (before.text.includes(control) && after.text.includes(control)
    && sourceControlRects.some(rect => countDark(before.image, before.width, rect) > 0)
    && outputControlRects.some(rect => countDark(after.image, after.width, rect) > 0)
    && controlRegionChangedPixels === 0);
  let changedPixels = 0, changedPixelsInsideSelection = 0, changedPixelsOutsideSelection = 0;
  let outsideLeft = before.width, outsideTop = before.height, outsideRight = 0, outsideBottom = 0;
  let black = 0, selectedPixels = 0;
  for (let y = 0; y < before.height; y++) for (let x = 0; x < before.width; x++) {
    const offset = (y * before.width + x) * 4;
    const changed = Math.max(Math.abs(before.image[offset] - after.image[offset]),
      Math.abs(before.image[offset + 1] - after.image[offset + 1]),
      Math.abs(before.image[offset + 2] - after.image[offset + 2])) > 8;
    const inside = x >= selected.left && x < selected.right && y >= selected.top && y < selected.bottom;
    if (x >= selectedInterior.left && x < selectedInterior.right
        && y >= selectedInterior.top && y < selectedInterior.bottom) {
      selectedPixels++;
      if (after.image[offset] < 25 && after.image[offset + 1] < 25 && after.image[offset + 2] < 25) black++;
    }
    if (changed) {
      changedPixels++;
      if (inside) changedPixelsInsideSelection++;
      if (x < expectedChange.left || x >= expectedChange.right
        || y < expectedChange.top || y >= expectedChange.bottom) {
        changedPixelsOutsideSelection++;
        outsideLeft = Math.min(outsideLeft, x); outsideTop = Math.min(outsideTop, y);
        outsideRight = Math.max(outsideRight, x + 1); outsideBottom = Math.max(outsideBottom, y + 1);
      }
    }
  }
  result.changedPixels = changedPixels;
  result.changedPixelsInsideSelection = changedPixelsInsideSelection;
  result.changedPixelsOutsideSelection = changedPixelsOutsideSelection;
  result.outsideDifferenceBoundsPx = changedPixelsOutsideSelection
    ? [outsideLeft, outsideTop, outsideRight - outsideLeft, outsideBottom - outsideTop] : [];
  if (changedPixelsOutsideSelection) {
    try {
      // Keep lossless crops from this same comparison after the temporary PDF
      // is removed. The margin only frames diagnostics; comparison stays exact.
      const crop = clippedRect(outsideLeft, outsideTop, outsideRight, outsideBottom,
        before.width, before.height, 4);
      for (const [name, image] of [["before", before.image], ["after", after.image]]) {
        const canvas = canvasModule.createCanvas(crop.right - crop.left, crop.bottom - crop.top);
        canvas.getContext("2d").putImageData(new canvasModule.ImageData(image, before.width, before.height),
          -crop.left, -crop.top);
        const path = resolve(dirname(outputPath), `redact-pdfjs-outside-${name}.png`);
        await writeFile(path, canvas.toBuffer("image/png"));
        result[`outsideDifference${name === "before" ? "Before" : "After"}Capture`] = path;
      }
      result.outsideDifferenceCropPx = [crop.left, crop.top, crop.right - crop.left, crop.bottom - crop.top];
    } catch (error) {
      result.outsideDifferenceDiagnosticError = String(error && error.message ? error.message : error).slice(0, 500);
    }
  }
  result.blackFractionInSelection = selectedPixels ? black / selectedPixels : 0;
  result.blackRegionVerified = selectedPixels > 0 && result.blackFractionInSelection >= 0.95;
  if (before.pageCount === after.pageCount) {
    for (let number = 1; number <= before.pageCount; ++number) {
      if (number === pageNumber) continue;
      const [original, saved] = await Promise.all([
        renderPage(sourceDocument, canvasModule, number),
        renderPage(outputDocument, canvasModule, number)
      ]);
      if (original.width !== saved.width || original.height !== saved.height)
        throw new Error(`Page ${number} dimensions changed`);
      for (let offset = 0; offset < original.image.length; offset += 4) {
        if (original.image[offset] !== saved.image[offset] || original.image[offset + 1] !== saved.image[offset + 1]
            || original.image[offset + 2] !== saved.image[offset + 2]) result.changedPixelsOnOtherPages++;
      }
      result.comparedPages++;
    }
  }
  const visibleSource = imageOnly ? result.sourceInkPixelsInSelection > 0 && changedPixelsInsideSelection > 0
    : result.sourceQueryVisible;
  result.verified = before.pageCount === after.pageCount && visibleSource
    && result.queryMatches && result.blackRegionVerified && changedPixelsOutsideSelection === 0
    && result.controlTextVisible && result.changedPixelsOnOtherPages === 0
    && result.comparedPages === before.pageCount && result.optionalContentStatesMatch;
  if (!result.verified) result.error = "PDF.js render comparison found missing source ink, a non-black selection, or changes outside the selected region/on other pages or layers";
} catch (error) {
  result.error = String(error && error.message ? error.message : error).slice(0, 500);
  process.exitCode = 1;
} finally {
  for (const task of loadingTasks) {
    try {
      await task.destroy();
    } catch (error) {
      result.error ||= String(error && error.message ? error.message : error).slice(0, 500);
      process.exitCode = 1;
    }
  }
}
console.log(JSON.stringify(result));
)JS");

    QProcess process;
    QProcessEnvironment environment = QProcessEnvironment::systemEnvironment();
    environment.insert(QStringLiteral("PDFJS_MJS"), pdfJsModule);
    environment.insert(QStringLiteral("PDFJS_CANVAS_MJS"), canvasModule);
    environment.insert(QStringLiteral("PDFJS_STANDARD_FONTS"),
        qEnvironmentVariable("TR_PDFJS_STANDARD_FONTS").trimmed());
    process.setProcessEnvironment(environment);
    const QByteArray selectionJson = QJsonDocument(QJsonArray{selection.x(), selection.y(),
        selection.width(), selection.height()}).toJson(QJsonDocument::Compact);
    process.start(node, {QStringLiteral("--input-type=module"), QStringLiteral("-e"), checker,
        source, output, query, control, QString::number(pageNumber + 1),
        QString::fromUtf8(selectionJson), queryExpected ? QStringLiteral("true") : QStringLiteral("false"),
        imageOnly ? QStringLiteral("true") : QStringLiteral("false")});
    if (!process.waitForStarted(10000)) {
        result[QStringLiteral("error")] = process.errorString();
        return result;
    }
    if (!process.waitForFinished(180000)) {
        process.kill();
        process.waitForFinished(5000);
        result[QStringLiteral("error")] = QStringLiteral("PDF.js render comparison timed out");
        return result;
    }
    const QString standardOutput = QString::fromLocal8Bit(process.readAllStandardOutput()).trimmed();
    const QString standardError = QString::fromLocal8Bit(process.readAllStandardError()).trimmed();
    result[QStringLiteral("exitCode")] = process.exitCode();
    result[QStringLiteral("normalExit")] = process.exitStatus() == QProcess::NormalExit;
    result[QStringLiteral("standardOutput")] = standardOutput;
    result[QStringLiteral("standardError")] = standardError;
    QJsonParseError parseError;
    const QJsonDocument document = QJsonDocument::fromJson(standardOutput.toUtf8(), &parseError);
    if (parseError.error == QJsonParseError::NoError && document.isObject()) {
        const QJsonObject parsed = document.object();
        for (const QString& key : {QStringLiteral("sourcePageCount"), QStringLiteral("outputPageCount"),
                 QStringLiteral("sourceOptionalContentGroupCount"), QStringLiteral("outputOptionalContentGroupCount"),
                 QStringLiteral("optionalContentStatesMatch"),
                 QStringLiteral("pageWidth"), QStringLiteral("pageHeight"),
                 QStringLiteral("sourceQueryVisible"), QStringLiteral("queryMatches"),
                 QStringLiteral("sourceInkPixelsInSelection"),
                 QStringLiteral("comparedPages"), QStringLiteral("changedPixelsOnOtherPages"),
                 QStringLiteral("controlTextVisible"), QStringLiteral("controlRegionChangedPixels"),
                 QStringLiteral("changedPixels"), QStringLiteral("changedPixelsInsideSelection"),
                 QStringLiteral("changedPixelsOutsideSelection"), QStringLiteral("blackFractionInSelection"),
                 QStringLiteral("outsideDifferenceBoundsPx"), QStringLiteral("outsideDifferenceCropPx"),
                 QStringLiteral("outsideDifferenceBeforeCapture"), QStringLiteral("outsideDifferenceAfterCapture"),
                 QStringLiteral("outsideDifferenceDiagnosticError"),
                 QStringLiteral("blackRegionVerified"), QStringLiteral("error")})
            if (parsed.contains(key)) result[key] = parsed.value(key);
    }
    result[QStringLiteral("verified")] = process.exitStatus() == QProcess::NormalExit
        && process.exitCode() == 0 && parseError.error == QJsonParseError::NoError
        && document.isObject() && document.object().value(QStringLiteral("verified")).toBool();
    if (!result.value(QStringLiteral("verified")).toBool() && result.value(QStringLiteral("error")).toString().isEmpty())
        result[QStringLiteral("error")] = !standardError.isEmpty() ? standardError
            : parseError.error != QJsonParseError::NoError ? parseError.errorString()
            : QStringLiteral("PDF.js render comparison failed");
    return result;
}

QString classNameOf(QWidget* w)
{
    if (!w) return QString();
    const char* c = w->metaObject()->className();
    return c ? QString::fromLatin1(c) : QString();
}

QString widgetPath(QWidget* w, QWidget* root)
{
    QStringList parts;
    for (QWidget* cur = w; cur; cur = cur->parentWidget()) {
        QString seg = classNameOf(cur);
        const QString name = cur->objectName();
        if (!name.isEmpty()) seg += QLatin1Char('[') + name + QLatin1Char(']');
        parts.prepend(seg);
        if (cur == root) break;
    }
    return parts.join(QLatin1Char('/'));
}

QString textOf(QWidget* w)
{
    if (!w) return QString();
    if (QAbstractButton* btn = qobject_cast<QAbstractButton*>(w))
        return btn->text();
    if (QLabel* lbl = qobject_cast<QLabel*>(w))
        return lbl->text();
    if (QLineEdit* edit = qobject_cast<QLineEdit*>(w))
        return edit->text();
    if (QTabBar* tabs = qobject_cast<QTabBar*>(w)) {
        QStringList names;
        for (int i = 0; i < tabs->count(); ++i)
            names.append(tabs->tabText(i));
        return names.join(QStringLiteral(" | "));
    }
    return QString();
}

QString shortcutOf(QWidget* w)
{
    if (QToolButton* tb = qobject_cast<QToolButton*>(w)) {
        if (QAction* a = tb->defaultAction())
            return a->shortcut().toString();
    }
    return QString();
}

QString cmdOf(QWidget* w)
{
    if (!w) return QString();
    QString id = w->property("cmdId").toString();
    if (!id.isEmpty()) return id;
    if (QToolButton* tb = qobject_cast<QToolButton*>(w)) {
        if (QAction* a = tb->defaultAction()) {
            id = a->property("cmdId").toString();
            if (!id.isEmpty()) return id;
        }
    }
    const QString name = w->objectName();
    if (name.startsWith(QStringLiteral("cmd.")))
        return name.mid(4);
    return QString();
}

QString areaOf(QWidget* w)
{
    for (QWidget* cur = w; cur; cur = cur->parentWidget()) {
        if (qobject_cast<QMenuBar*>(cur)) return QStringLiteral("menubar");
        if (qobject_cast<QToolBar*>(cur)) return QStringLiteral("toolbar");
        if (qobject_cast<QStatusBar*>(cur)) return QStringLiteral("statusbar");
        if (qobject_cast<QTabBar*>(cur)) return QStringLiteral("tabbar");
        const QString cls = classNameOf(cur);
        if (cls.contains(QStringLiteral("ThumbnailPanel"))
            || cls.contains(QStringLiteral("SearchPanel"))
            || cls.contains(QStringLiteral("OcrPanel"))
            || cls.contains(QStringLiteral("SignaturePanel"))
            || qobject_cast<QDockWidget*>(cur))
            return QStringLiteral("sidebar");
        if (cls.contains(QStringLiteral("ContinuousView"))
            || cls.contains(QStringLiteral("PdfGpuView"))
            || cls.contains(QStringLiteral("PdfView")))
            return QStringLiteral("central");
    }
    return QStringLiteral("other");
}

bool isInteractive(QWidget* w)
{
    return qobject_cast<QAbstractButton*>(w)
        || qobject_cast<QLineEdit*>(w)
        || qobject_cast<QComboBox*>(w)
        || qobject_cast<QAbstractSlider*>(w)
        || qobject_cast<QAbstractSpinBox*>(w)
        || qobject_cast<QTabBar*>(w);
}

bool insideDialogOrBox(QWidget* w)
{
    for (QWidget* cur = w; cur; cur = cur->parentWidget()) {
        if (qobject_cast<QDialog*>(cur)) return true;
    }
    return false;
}

bool isExcludedUnbound(QWidget* w)
{
    if (qobject_cast<QScrollBar*>(w)) return true;

    if (qobject_cast<QLineEdit*>(w)) {
        for (QWidget* cur = w->parentWidget(); cur; cur = cur->parentWidget()) {
            if (qobject_cast<QComboBox*>(cur) || qobject_cast<QAbstractSpinBox*>(cur))
                return true;
        }
    }

    if (qobject_cast<QToolButton*>(w)) {
        for (QWidget* cur = w->parentWidget(); cur; cur = cur->parentWidget()) {
            if (qobject_cast<QTabBar*>(cur)) return true;
        }
    }

    return insideDialogOrBox(w);
}

QJsonArray menuItems(QMenu* menu);

QJsonObject menuItemObject(QAction* a)
{
    QJsonObject o;
    if (!a) return o;
    QString text = a->text();
    text.replace(QStringLiteral("&&"), QStringLiteral("\x01"));
    text.remove(QLatin1Char('&'));
    text.replace(QLatin1Char('\x01'), QLatin1Char('&'));
    o[QStringLiteral("text")] = text;
    o[QStringLiteral("cmd")] = a->property("cmdId").toString();
    o[QStringLiteral("shortcut")] = a->shortcut().toString();
    o[QStringLiteral("enabled")] = a->isEnabled();
    if (a->menu())
        o[QStringLiteral("items")] = menuItems(a->menu());
    return o;
}

QJsonArray menuItems(QMenu* menu)
{
    QJsonArray arr;
    if (!menu) return arr;
    const QList<QAction*> acts = menu->actions();
    for (QAction* a : acts) {
        if (!a) continue;
        arr.append(menuItemObject(a));
    }
    return arr;
}

// U3 (Sol37 v2): ban do ky vieng cho harness quet UIA. Mỗi lệnh TrCmd có id + nơi
// gắn + phím tắt = "hành vi kỳ vọng"; kèm trạng thái sống (tooltip/checkable/
// checked/enabled/focus) để harness join theo `ten` và chấm cổng U3.
static QJsonArray expectedMap(MainWindow* w)
{
    QJsonArray arr;
    Q_UNUSED(w);
    const QList<TrCmd::Info> infos = TrCmd::all();
    for (const TrCmd::Info& inf : infos) {
        QString expected = inf.id;
        if (!inf.where.isEmpty()) expected += QStringLiteral(" @") + inf.where;
        if (!inf.shortcut.isEmpty()) expected += QStringLiteral(" (") + inf.shortcut + QLatin1Char(')');
        const QList<QPointer<QObject>> tg = TrCmd::targetsOf(inf.id);
        if (tg.isEmpty()) {
            QJsonObject o;
            o[QStringLiteral("id")] = inf.id;
            o[QStringLiteral("ten")] = inf.title;
            o[QStringLiteral("expected")] = expected;
            o[QStringLiteral("kind")] = inf.kind;
            o[QStringLiteral("where")] = inf.where;
            o[QStringLiteral("shortcut")] = inf.shortcut;
            o[QStringLiteral("live")] = false;
            arr.append(o);
            continue;
        }
        for (const QPointer<QObject>& t : tg) {
            if (!t) continue;
            QJsonObject o;
            o[QStringLiteral("id")] = inf.id;
            o[QStringLiteral("expected")] = expected;
            o[QStringLiteral("kind")] = inf.kind;
            o[QStringLiteral("where")] = inf.where;
            o[QStringLiteral("shortcut")] = inf.shortcut;
            o[QStringLiteral("live")] = true;
            if (auto* a = qobject_cast<QAction*>(t)) {
                QString ten = a->text();
                ten.remove(QLatin1Char('&'));
                if (ten.isEmpty()) ten = inf.title;
                o[QStringLiteral("ten")] = ten;
                o[QStringLiteral("tooltip")] = a->toolTip();
                o[QStringLiteral("checkable")] = a->isCheckable();
                o[QStringLiteral("checked")] = a->isChecked();
                o[QStringLiteral("enabled")] = a->isEnabled();
            } else if (auto* b = qobject_cast<QAbstractButton*>(t)) {
                QString ten = b->text();
                ten.remove(QLatin1Char('&'));
                if (ten.isEmpty()) ten = inf.title;
                o[QStringLiteral("ten")] = ten;
                o[QStringLiteral("tooltip")] = b->toolTip();
                o[QStringLiteral("checkable")] = b->isCheckable();
                o[QStringLiteral("checked")] = b->isChecked();
                o[QStringLiteral("enabled")] = b->isEnabled();
                o[QStringLiteral("focusPolicy")] = static_cast<int>(b->focusPolicy());
                o[QStringLiteral("hasFocus")] = b->hasFocus();
            } else if (auto* wd = qobject_cast<QWidget*>(t)) {
                o[QStringLiteral("ten")] = inf.title;
                o[QStringLiteral("tooltip")] = wd->toolTip();
                o[QStringLiteral("enabled")] = wd->isEnabled();
                o[QStringLiteral("focusPolicy")] = static_cast<int>(wd->focusPolicy());
                o[QStringLiteral("hasFocus")] = wd->hasFocus();
            } else {
                o[QStringLiteral("ten")] = inf.title;
            }
            arr.append(o);
        }
    }
    return arr;
}

QJsonObject navigationPaneState(MainWindow* w)
{
    const auto* splitter = w ? qobject_cast<QSplitter*>(w->centralWidget()) : nullptr;
    QWidget* panel = nullptr;
    if (w) {
        for (QWidget* candidate : w->findChildren<QWidget*>()) {
            if (classNameOf(candidate) == QStringLiteral("ThumbnailPanel")) {
                panel = candidate;
                break;
            }
        }
    }
    QSettings settings;
    settings.sync();
    return QJsonObject{
        {QStringLiteral("visible"), panel && panel->isVisible()},
        {QStringLiteral("width"), splitter ? splitter->sizes().value(0, -1) : -1},
        {QStringLiteral("settingsFile"), settings.fileName()},
        {QStringLiteral("savedWidth"), settings.value(QStringLiteral("ui/leftPanelWidth"), -1).toInt()}};
}

QJsonObject dumpAll(MainWindow* w)
{
    QJsonObject root;
    root[QStringLiteral("schema")] = 1;
    root[QStringLiteral("app")] = QStringLiteral("TorReader PDF");
    root[QStringLiteral("version")] = QCoreApplication::applicationVersion();

    QJsonObject win;
    if (w) {
        win[QStringLiteral("w")] = w->width();
        win[QStringLiteral("h")] = w->height();
        win[QStringLiteral("dpr")] = w->devicePixelRatioF();
        win[QStringLiteral("title")] = w->windowTitle();
        win[QStringLiteral("menubar_visible")] =
            (w->menuBar() && w->menuBar()->isVisible());
    } else {
        win[QStringLiteral("w")] = 0;
        win[QStringLiteral("h")] = 0;
        win[QStringLiteral("dpr")] = 1.0;
        win[QStringLiteral("title")] = QString();
        win[QStringLiteral("menubar_visible")] = false;
    }
    root[QStringLiteral("window")] = win;
    if (w) root[QStringLiteral("navigationPane")] = navigationPaneState(w);

    {
        QJsonObject br;
        br[QStringLiteral("mode")] = BrandTheme::modeName(BrandTheme::mode());
        br[QStringLiteral("disp_family")] = BrandTheme::dispFamily();
        br[QStringLiteral("body_family")] = BrandTheme::bodyFamily();
        br[QStringLiteral("mono_family")] = BrandTheme::monoFamily();
        br[QStringLiteral("app_font")] = QApplication::font().family();
        br[QStringLiteral("app_font_actual")] = QFontInfo(QApplication::font()).family();
        br[QStringLiteral("fonts_loaded")] = BrandTheme::loadFonts();
        QJsonArray fr;
        for (const QString& s : BrandTheme::fontReport()) fr.append(s);
        br[QStringLiteral("font_files")] = fr;
        root[QStringLiteral("brand")] = br;
    }

    QJsonArray controls;
    QJsonArray unbound;
    if (w) {
        const QList<QWidget*> widgets = w->findChildren<QWidget*>();
        for (QWidget* c : widgets) {
            if (!c) continue;

            const QString path = widgetPath(c, w);
            const QString cls = classNameOf(c);
            const QString cmd = cmdOf(c);
            const QString text = textOf(c);
            const QString tooltip = c->toolTip();

            QJsonObject o;
            o[QStringLiteral("path")] = path;
            o[QStringLiteral("objectName")] = c->objectName();
            o[QStringLiteral("class")] = cls;
            o[QStringLiteral("text")] = text;
            o[QStringLiteral("tooltip")] = tooltip;
            o[QStringLiteral("shortcut")] = shortcutOf(c);
            o[QStringLiteral("cmd")] = cmd;
            QString brandIcon = c->property("brandIcon").toString();
            if (brandIcon.isEmpty())
                if (auto* tb = qobject_cast<QToolButton*>(c))
                    if (tb->defaultAction()) brandIcon = tb->defaultAction()->property("brandIcon").toString();
            o[QStringLiteral("icon")] = brandIcon;
            o[QStringLiteral("enabled")] = c->isEnabled();
            o[QStringLiteral("visible")] = c->isVisible();
            o[QStringLiteral("focusPolicy")] = static_cast<int>(c->focusPolicy());
            o[QStringLiteral("hasFocus")] = c->hasFocus();

            QAbstractButton* btn = qobject_cast<QAbstractButton*>(c);
            if (btn && btn->isCheckable())
                o[QStringLiteral("checked")] = btn->isChecked();
            else
                o[QStringLiteral("checked")] = QJsonValue(QJsonValue::Null);

            const QPoint p = c->mapTo(w, QPoint(0, 0));
            QJsonArray geom;
            geom.append(p.x());
            geom.append(p.y());
            geom.append(c->width());
            geom.append(c->height());
            o[QStringLiteral("geom")] = geom;

            o[QStringLiteral("area")] = areaOf(c);
            const bool interactive = isInteractive(c);
            o[QStringLiteral("interactive")] = interactive;

            controls.append(o);

            if (interactive && cmd.isEmpty() && !isExcludedUnbound(c)) {
                QJsonObject u;
                u[QStringLiteral("path")] = path;
                u[QStringLiteral("text")] = text;
                u[QStringLiteral("class")] = cls;
                u[QStringLiteral("visible")] = c->isVisible();
                unbound.append(u);
            }
        }
    }
    root[QStringLiteral("controls")] = controls;

    QJsonArray actions;
    if (w) {
        const QList<QAction*> acts = w->findChildren<QAction*>();
        for (QAction* a : acts) {
            if (!a) continue;
            QString text = a->text();
            text.remove(QLatin1Char('&'));
            QJsonObject o;
            o[QStringLiteral("objectName")] = a->objectName();
            o[QStringLiteral("text")] = text;
            o[QStringLiteral("shortcut")] = a->shortcut().toString();
            o[QStringLiteral("cmd")] = a->property("cmdId").toString();
            o[QStringLiteral("enabled")] = a->isEnabled();
            o[QStringLiteral("checkable")] = a->isCheckable();
            o[QStringLiteral("checked")] = a->isChecked();
            o[QStringLiteral("visible")] = a->isVisible();
            actions.append(o);
        }
    }
    root[QStringLiteral("actions")] = actions;

    QJsonArray commands;
    const QList<TrCmd::Info> infos = TrCmd::all();
    for (const TrCmd::Info& inf : infos) {
        QJsonObject o;
        o[QStringLiteral("id")] = inf.id;
        o[QStringLiteral("title")] = inf.title;
        o[QStringLiteral("kind")] = inf.kind;
        o[QStringLiteral("where")] = inf.where;
        o[QStringLiteral("shortcut")] = inf.shortcut;
        o[QStringLiteral("targets")] = TrCmd::targetsOf(inf.id).size();
        commands.append(o);
    }
    root[QStringLiteral("commands")] = commands;

    root[QStringLiteral("unbound")] = unbound;

    QJsonArray menus;
    if (w && w->menuBar()) {
        const QList<QAction*> topActs = w->menuBar()->actions();
        for (QAction* a : topActs) {
            if (!a) continue;
            QMenu* menu = a->menu();
            if (!menu) continue;
            QString title = menu->title();
            title.remove(QLatin1Char('&'));
            if (title.isEmpty()) {
                title = a->text();
                title.remove(QLatin1Char('&'));
            }
            QJsonObject m;
            m[QStringLiteral("title")] = title;
            m[QStringLiteral("items")] = menuItems(menu);
            menus.append(m);
        }
    }
    root[QStringLiteral("menus")] = menus;

    return root;
}

QMap<QString, QString> snapshotState(MainWindow* w)
{
    QMap<QString, QString> state;
    if (!w) return state;

    const QList<QWidget*> widgets = w->findChildren<QWidget*>();
    for (QWidget* c : widgets) {
        if (!c) continue;
        bool checked = false;
        if (QAbstractButton* btn = qobject_cast<QAbstractButton*>(c))
            checked = btn->isCheckable() && btn->isChecked();
        state[widgetPath(c, w)] =
            QStringLiteral("enabled=") + (c->isEnabled() ? QStringLiteral("1") : QStringLiteral("0"))
            + QStringLiteral("|checked=") + (checked ? QStringLiteral("1") : QStringLiteral("0"))
            + QStringLiteral("|text=") + textOf(c)
            + QStringLiteral("|visible=") + (c->isVisible() ? QStringLiteral("1") : QStringLiteral("0"));
    }

    const QList<QAction*> acts = w->findChildren<QAction*>();
    for (QAction* a : acts) {
        if (!a) continue;
        QString key = a->objectName();
        if (key.isEmpty()) key = a->text();
        state[QStringLiteral("action:") + key] =
            QStringLiteral("enabled=") + (a->isEnabled() ? QStringLiteral("1") : QStringLiteral("0"))
            + QStringLiteral("|checked=") + (a->isChecked() ? QStringLiteral("1") : QStringLiteral("0"))
            + QStringLiteral("|text=") + a->text()
            + QStringLiteral("|visible=") + (a->isVisible() ? QStringLiteral("1") : QStringLiteral("0"));
    }

    state[QStringLiteral("window.title")] = w->windowTitle();

    int tabCount = 0;
    const QList<QTabBar*> bars = w->findChildren<QTabBar*>();
    for (QTabBar* bar : bars) {
        if (bar) tabCount += bar->count();
    }
    state[QStringLiteral("tabbar.count")] = QString::number(tabCount);

    int visibleTop = 0;
    const QList<QWidget*> tops = QApplication::topLevelWidgets();
    for (QWidget* t : tops) {
        if (t && t->isVisible()) ++visibleTop;
    }
    state[QStringLiteral("toplevel.visible")] = QString::number(visibleTop);

    return state;
}

QJsonArray diffState(const QMap<QString, QString>& before,
                     const QMap<QString, QString>& after)
{
    QJsonArray out;
    QStringList keys = before.keys();
    const QStringList afterKeys = after.keys();
    for (const QString& k : afterKeys) {
        if (!before.contains(k)) keys.append(k);
    }
    keys.sort();

    int n = 0;
    for (const QString& k : keys) {
        if (n >= 20) break;
        const QString b = before.value(k, QStringLiteral("(none)"));
        const QString a = after.value(k, QStringLiteral("(none)"));
        if (b == a) continue;
        out.append(QStringLiteral("%1: %2 -> %3").arg(k, b, a));
        ++n;
    }
    return out;
}

struct ModalGuard {
    QTimer timer;
    bool firedFlag = false;
    QString clsName;
    QString titleName;
    QString shotPath;
    QString shotSavedPath;

    ModalGuard()
    {
        shotPath = QString::fromLocal8Bit(qgetenv("TR_UI_DIALOG_SHOT"));
        timer.setInterval(30);
        QObject::connect(&timer, &QTimer::timeout, &timer, [this]() { tick(); });
        timer.start();
    }

    ~ModalGuard() { timer.stop(); }

    void tick()
    {
        QWidget* m = QApplication::activeModalWidget();
        if (!m) m = QApplication::activePopupWidget();
        if (!m) return;

        if (!firedFlag) {
            firedFlag = true;
            clsName = classNameOf(m);
            titleName = m->windowTitle();
            if (!shotPath.isEmpty()) {
                QApplication::processEvents();
                const QPixmap pm = m->grab();
                if (!pm.isNull() && pm.width() > 0 && pm.height() > 0) {
                    pm.save(shotPath, "PNG");
                    shotSavedPath = shotPath;
                }
            }
        }

        if (QDialog* d = qobject_cast<QDialog*>(m))
            d->reject();
        else
            m->close();
    }

    bool fired() const { return firedFlag; }
    QString cls() const { return clsName; }
    QString title() const { return titleName; }
    QString shot() const { return shotSavedPath; }
};

QObject* findTarget(MainWindow* w, const QString& name)
{
    if (!w || name.isEmpty()) return nullptr;

    const QList<QWidget*> widgets = w->findChildren<QWidget*>();
    for (QWidget* c : widgets) {
        if (c && c->property("cmdId").toString() == name) return c;
    }
    const QString cmdName = QStringLiteral("cmd.") + name;
    for (QWidget* c : widgets) {
        if (!c) continue;
        if (c->objectName() == name || c->objectName() == cmdName) return c;
    }

    const QList<QAction*> acts = w->findChildren<QAction*>();
    for (QAction* a : acts) {
        if (a && a->property("cmdId").toString() == name) return a;
    }
    for (QAction* a : acts) {
        if (!a) continue;
        if (a->objectName() == name || a->objectName() == cmdName) return a;
    }

    const QList<QPointer<QObject>> bound = TrCmd::targetsOf(name);
    for (const QPointer<QObject>& p : bound) {
        if (!p.isNull()) return p.data();
    }

    return nullptr;
}

bool nearlyBlack(const QImage& img)
{
    if (img.isNull()) return true;
    const QImage src = img.convertToFormat(QImage::Format_RGB32);
    const int wpx = src.width();
    const int hpx = src.height();
    if (wpx <= 0 || hpx <= 0) return true;

    const int step =
        (static_cast<qint64>(wpx) * static_cast<qint64>(hpx) > 2000000) ? 2 : 1;
    qint64 total = 0;
    qint64 black = 0;
    for (int y = 0; y < hpx; y += step) {
        const QRgb* line = reinterpret_cast<const QRgb*>(src.constScanLine(y));
        for (int x = 0; x < wpx; x += step) {
            ++total;
            if ((line[x] & 0x00FFFFFFu) == 0u) ++black;
        }
    }
    if (total <= 0) return true;
    return (static_cast<double>(black) / static_cast<double>(total)) > 0.995;
}

bool nearlyWhite(const QImage& img)
{
    if (img.isNull()) return false;
    const QImage src = img.convertToFormat(QImage::Format_RGB32);
    const int wpx = src.width();
    const int hpx = src.height();
    if (wpx <= 0 || hpx <= 0) return false;

    const int y0 = qMin(40, hpx);
    if (y0 >= hpx) return false;

    const int step =
        (static_cast<qint64>(wpx) * static_cast<qint64>(hpx - y0) > 4000000) ? 2 : 1;
    qint64 total = 0;
    qint64 white = 0;
    for (int y = y0; y < hpx; y += step) {
        const QRgb* line = reinterpret_cast<const QRgb*>(src.constScanLine(y));
        for (int x = 0; x < wpx; x += step) {
            ++total;
            const QRgb px = line[x];
            if (((px >> 16) & 0xFF) >= 250 && ((px >> 8) & 0xFF) >= 250
                && (px & 0xFF) >= 250) {
                ++white;
            }
        }
    }
    if (total <= 0) return false;
    return (static_cast<double>(white) / static_cast<double>(total)) > 0.97;
}

#ifdef Q_OS_WIN
QImage captureWithPrintWindow(MainWindow* w)
{
    if (!w) return QImage();

    const HWND hwnd = reinterpret_cast<HWND>(w->winId());
    if (!hwnd) return QImage();

    RECT rc;
    if (!GetWindowRect(hwnd, &rc)) return QImage();

    const int cx = static_cast<int>(rc.right - rc.left);
    const int cy = static_cast<int>(rc.bottom - rc.top);
    if (cx <= 0 || cy <= 0) return QImage();

    HDC memDC = CreateCompatibleDC(nullptr);
    if (!memDC) return QImage();

    BITMAPINFO bmi;
    ZeroMemory(&bmi, sizeof(bmi));
    bmi.bmiHeader.biSize = sizeof(BITMAPINFOHEADER);
    bmi.bmiHeader.biWidth = cx;
    bmi.bmiHeader.biHeight = -cy;
    bmi.bmiHeader.biPlanes = 1;
    bmi.bmiHeader.biBitCount = 32;
    bmi.bmiHeader.biCompression = BI_RGB;

    void* bits = nullptr;
    HBITMAP dib = CreateDIBSection(memDC, &bmi, DIB_RGB_COLORS, &bits, nullptr, 0);
    if (!dib || !bits) {
        if (dib) DeleteObject(dib);
        DeleteDC(memDC);
        return QImage();
    }

    HGDIOBJ oldObj = SelectObject(memDC, dib);
    const BOOL printed = PrintWindow(hwnd, memDC, 2 /* PW_RENDERFULLCONTENT */);

    QImage out;
    if (printed) {
        const QImage raw(static_cast<const uchar*>(bits), cx, cy, cx * 4,
                         QImage::Format_ARGB32);
        out = raw.copy()
                  .convertToFormat(QImage::Format_RGB32)
                  .convertToFormat(QImage::Format_ARGB32);
    }

    if (oldObj) SelectObject(memDC, oldObj);
    DeleteObject(dib);
    DeleteDC(memDC);
    return out;
}
#endif

QImage normalizeShot(const QImage& src)
{
    if (src.isNull()) return QImage();
    QImage out = src.convertToFormat(QImage::Format_RGB32)
                     .convertToFormat(QImage::Format_ARGB32);
    if (!out.isNull()) out.setDevicePixelRatio(1.0);
    return out;
}

static int g_glRead = 0;

#ifndef TORREADER_NO_PDFIUM
static QImage readGlFbo(QOpenGLWidget* gl)
{
    if (!gl || !gl->isValid()) return QImage();
    QImage out;
    if (auto* continuous = qobject_cast<ContinuousView*>(gl->parentWidget());
        continuous && continuous->viewport() == gl) {
        // This scroll-area viewport is painted by ContinuousView::paintEvent.
        // grabFramebuffer() invokes the bare QOpenGLWidget's empty paintGL()
        // and clears the drawing. Paint through the scroll-area event filter
        // immediately before reading; repaint() may only flush dirty children.
        out = readViewportFramebuffer(*continuous);
    } else {
        // PdfGpuView paints through paintGL(), so let Qt render its latest frame.
        out = gl->grabFramebuffer().convertToFormat(QImage::Format_RGB32);
    }
    out.setDevicePixelRatio(1.0);
    return out;
}
#endif

QImage grabWindow(MainWindow* w)
{
    if (!w) return QImage();

#ifndef TORREADER_NO_PDFIUM
    QVector<QPair<QOpenGLWidget*, QImage>> glImgs;
    const QList<QOpenGLWidget*> glWidgets = w->findChildren<QOpenGLWidget*>();
    for (QOpenGLWidget* gl : glWidgets) {
        if (!gl || !gl->isVisible() || gl->width() <= 0 || gl->height() <= 0)
            continue;
        QImage fb = readGlFbo(gl);
        if (fb.isNull() || fb.width() <= 0 || fb.height() <= 0)
            continue;
        // A valid PDF framebuffer may contain only a short line of text on
        // white paper. Dropping it at >97% white loses the glyphs when the
        // window grab below repaints the bare Continuous GL viewport empty.
        // Preserve the actual pixels, including legitimately blank pages.
        ++g_glRead;
        glImgs.append(qMakePair(gl, fb));
    }
#endif

    QImage img = w->grab().toImage().convertToFormat(QImage::Format_ARGB32_Premultiplied);
    if (!img.isNull()) {
        const double sx = w->width() > 0
            ? static_cast<double>(img.width()) / static_cast<double>(w->width()) : 1.0;
        const double sy = w->height() > 0
            ? static_cast<double>(img.height()) / static_cast<double>(w->height()) : 1.0;

        QPainter painter(&img);
        painter.setCompositionMode(QPainter::CompositionMode_Source);
#ifndef TORREADER_NO_PDFIUM
        for (const QPair<QOpenGLWidget*, QImage>& pr : glImgs) {
            QOpenGLWidget* gl = pr.first;
            QImage fb = pr.second;
            if (!gl || fb.isNull() || fb.width() <= 0 || fb.height() <= 0)
                continue;
            fb = fb.convertToFormat(QImage::Format_ARGB32_Premultiplied);

            const QPoint p = gl->mapTo(w, QPoint(0, 0));
            const QRect target(qRound(p.x() * sx), qRound(p.y() * sy),
                               qRound(gl->width() * sx), qRound(gl->height() * sy));
            if (target.isEmpty())
                continue;
            const QRect srcRect(0, 0, fb.width(), fb.height());
            painter.drawImage(target, fb, srcRect);
        }
#endif
        painter.end();
    }
    return normalizeShot(img);
}

int distinctColors(const QImage& img);

QImage captureWindow(MainWindow* w, const QString& requested, QString& method)
{
    method = QStringLiteral("grab");
    if (!w) return QImage();

    if (requested == QStringLiteral("grab"))
        return grabWindow(w);

#ifdef Q_OS_WIN
    const QImage shot = captureWithPrintWindow(w);
    if (!shot.isNull()) {
        if (requested == QStringLiteral("pw")) {
            method = QStringLiteral("printwindow");
            return normalizeShot(shot);
        }
        if (!nearlyBlack(shot) && !nearlyWhite(shot) && distinctColors(shot) >= 200) {
            method = QStringLiteral("printwindow");
            return normalizeShot(shot);
        }
    }
#endif

    return grabWindow(w);
}

int distinctColors(const QImage& img)
{
    if (img.isNull()) return 0;
    const QImage src = img.convertToFormat(QImage::Format_RGB32);
    const int wpx = src.width();
    const int hpx = src.height();
    if (wpx <= 0 || hpx <= 0) return 0;

    const int stepX = wpx > 1200 ? 3 : 1;
    const int stepY = hpx > 1200 ? 3 : 1;

    QSet<QRgb> seen;
    for (int y = 0; y < hpx; y += stepY) {
        const QRgb* line = reinterpret_cast<const QRgb*>(src.constScanLine(y));
        for (int x = 0; x < wpx; x += stepX) {
            seen.insert(line[x] | 0xFF000000u);
            if (seen.size() >= 5000) return seen.size();
        }
    }
    return seen.size();
}

double nonBlackPct(const QImage& img)
{
    if (img.isNull()) return 0.0;
    const QImage src = img.convertToFormat(QImage::Format_RGB32);
    const int wpx = src.width();
    const int hpx = src.height();
    if (wpx <= 0 || hpx <= 0) return 0.0;

    const int step =
        (static_cast<qint64>(wpx) * static_cast<qint64>(hpx) > 4000000) ? 2 : 1;
    qint64 total = 0;
    qint64 nonBlack = 0;
    for (int y = 0; y < hpx; y += step) {
        const QRgb* line = reinterpret_cast<const QRgb*>(src.constScanLine(y));
        for (int x = 0; x < wpx; x += step) {
            ++total;
            if ((line[x] & 0x00FFFFFFu) != 0u) ++nonBlack;
        }
    }
    if (total <= 0) return 0.0;
    return 100.0 * static_cast<double>(nonBlack) / static_cast<double>(total);
}

double nonWhitePct(const QImage& img, const QRect& r)
{
    if (img.isNull()) return 0.0;
    const QImage src = img.convertToFormat(QImage::Format_RGB32);
    if (src.isNull()) return 0.0;

    const QRect bounds = r.intersected(QRect(0, 0, src.width(), src.height()));
    if (bounds.isEmpty()) return 0.0;

    const qint64 area = static_cast<qint64>(bounds.width())
        * static_cast<qint64>(bounds.height());
    const int step = area > 1000000 ? 2 : 1;
    qint64 total = 0;
    qint64 nonWhite = 0;
    for (int y = bounds.top(); y <= bounds.bottom(); y += step) {
        const QRgb* line = reinterpret_cast<const QRgb*>(src.constScanLine(y));
        for (int x = bounds.left(); x <= bounds.right(); x += step) {
            ++total;
            const QRgb px = line[x];
            if (((px >> 16) & 0xFF) < 235 || ((px >> 8) & 0xFF) < 235
                || (px & 0xFF) < 235) {
                ++nonWhite;
            }
        }
    }
    if (total <= 0) return 0.0;
    return 100.0 * static_cast<double>(nonWhite) / static_cast<double>(total);
}

QWidget* firstVisibleToolbar(MainWindow* w)
{
    if (!w) return nullptr;
    const QList<QToolBar*> bars = w->findChildren<QToolBar*>();
    for (QToolBar* bar : bars) {
        if (bar && bar->isVisible()) return bar;
    }
    return nullptr;
}

QWidget* widestVisibleTabBar(MainWindow* w)
{
    if (!w) return nullptr;
    QWidget* best = nullptr;
    const QList<QTabBar*> bars = w->findChildren<QTabBar*>();
    for (QTabBar* bar : bars) {
        if (!bar || !bar->isVisible()) continue;
        if (!best || bar->width() > best->width()) best = bar;
    }
    return best;
}

QWidget* firstVisibleWithClass(MainWindow* w, const QStringList& needles)
{
    if (!w) return nullptr;
    const QList<QWidget*> widgets = w->findChildren<QWidget*>();
    for (QWidget* c : widgets) {
        if (!c || !c->isVisible()) continue;
        const QString cls = classNameOf(c);
        for (const QString& needle : needles) {
            if (cls.contains(needle)) return c;
        }
    }
    return nullptr;
}

QWidget* largestVisibleWithClass(MainWindow* w, const QStringList& needles)
{
    if (!w) return nullptr;
    QWidget* best = nullptr;
    qint64 bestArea = -1;
    const QList<QWidget*> widgets = w->findChildren<QWidget*>();
    for (QWidget* c : widgets) {
        if (!c || !c->isVisible()) continue;
        const QString cls = classNameOf(c);
        bool match = false;
        for (const QString& needle : needles) {
            if (cls.contains(needle)) {
                match = true;
                break;
            }
        }
        if (!match) continue;
        const qint64 area =
            static_cast<qint64>(c->width()) * static_cast<qint64>(c->height());
        if (!best || area > bestArea) {
            best = c;
            bestArea = area;
        }
    }
    return best;
}

QWidget* centralView(MainWindow* w)
{
    if (!w) return nullptr;
    const QStringList needles = QStringList() << QStringLiteral("ContinuousView")
                                              << QStringLiteral("PdfGpuView")
                                              << QStringLiteral("PdfView");
    QWidget* best = largestVisibleWithClass(w, needles);
    if (best && best->height() > 0)
        return best;

    QWidget* container = nullptr;
    qint64 bestArea = -1;
    const QList<QWidget*> widgets = w->findChildren<QWidget*>();
    for (QWidget* c : widgets) {
        if (!c || !c->isVisible()) continue;
        if (!qobject_cast<QStackedWidget*>(c) && !qobject_cast<QTabWidget*>(c)) continue;
        const qint64 area =
            static_cast<qint64>(c->width()) * static_cast<qint64>(c->height());
        if (area <= 0) continue;

        bool holds = false;
        const QList<QWidget*> kids = c->findChildren<QWidget*>();
        for (QWidget* k : kids) {
            if (!k) continue;
            const QString cls = classNameOf(k);
            for (const QString& needle : needles) {
                if (cls.contains(needle)) {
                    holds = true;
                    break;
                }
            }
            if (holds) break;
        }
        if (!holds) continue;

        if (!container || area > bestArea) {
            container = c;
            bestArea = area;
        }
    }
    return container;
}

QWidget* visibleStatusBar(MainWindow* w)
{
    if (!w) return nullptr;
    QStatusBar* sb = w->statusBar();
    return (sb && sb->isVisible()) ? static_cast<QWidget*>(sb) : nullptr;
}

QJsonObject rectJson(QWidget* c, QWidget* root, double scale)
{
    QJsonObject r;
    if (!c || !root) return r;

    const QPoint p = c->mapTo(root, QPoint(0, 0));
    const double lw = root->width() > 0 ? static_cast<double>(root->width()) : 1.0;
    const double lh = root->height() > 0 ? static_cast<double>(root->height()) : 1.0;

    r[QStringLiteral("x")] = qRound(p.x() * scale);
    r[QStringLiteral("y")] = qRound(p.y() * scale);
    r[QStringLiteral("w")] = qRound(c->width() * scale);
    r[QStringLiteral("h")] = qRound(c->height() * scale);

    QJsonArray frac;
    frac.append(p.x() / lw);
    frac.append(p.y() / lh);
    frac.append(c->width() / lw);
    frac.append(c->height() / lh);
    r[QStringLiteral("frac")] = frac;
    return r;
}

QJsonValue regionValue(QWidget* c, QWidget* root, double scale)
{
    if (!c || !root) return QJsonValue(QJsonValue::Null);
    return rectJson(c, root, scale);
}

QRect centralRectOnImage(MainWindow* w, QWidget* c, const QImage& img)
{
    if (!w || !c || img.isNull()) return QRect();
    const QRect rc(c->mapTo(w, QPoint(0, 0)), c->size());
    if (rc.isEmpty()) return QRect();

    const double sx = w->width() > 0
        ? static_cast<double>(img.width()) / static_cast<double>(w->width()) : 1.0;
    const double sy = w->height() > 0
        ? static_cast<double>(img.height()) / static_cast<double>(w->height()) : 1.0;
    return QRect(qRound(rc.x() * sx), qRound(rc.y() * sy),
                 qRound(rc.width() * sx), qRound(rc.height() * sy));
}

void forceRepaint(MainWindow* w)
{
    if (!w) return;

    const QList<QAbstractScrollArea*> areas = w->findChildren<QAbstractScrollArea*>();
    for (QAbstractScrollArea* sa : areas) {
        if (!sa || !sa->isVisible()) continue;
        if (QWidget* vp = sa->viewport())
            vp->update();
    }
    QCoreApplication::processEvents(QEventLoop::AllEvents, 50);

    w->repaint();
    QCoreApplication::processEvents(QEventLoop::AllEvents, 50);

    QCoreApplication::sendPostedEvents(nullptr, QEvent::UpdateRequest);
    QCoreApplication::processEvents(QEventLoop::AllEvents, 50);
}

static bool centralLooksPainted(const QImage& img, const QRect& rect)
{
    if (img.isNull()) return false;
    const QRect r = rect.isEmpty() ? img.rect() : rect;
    return nonWhitePct(img, r) >= 2.0 || distinctColors(img.copy(r)) >= 40;
}

bool centralHasPageContent(MainWindow* w, QWidget* view)
{
    if (!w || !view || w->probePageCount() < 1) return false;
    if (auto* continuous = qobject_cast<ContinuousView*>(view)) {
        const int page = continuous->currentPage();
        return continuous->document() && page >= 0 && page < w->probePageCount()
            && continuous->probeHasPageContent(page);
    }
#ifndef TORREADER_NO_PDFIUM
    if (auto* single = qobject_cast<PdfGpuView*>(view))
        return single->hasDocument() && single->probeHasPageContent();
#else
    if (auto* single = qobject_cast<PdfView*>(view))
        return single->hasImage();
#endif
    return false;
}

bool waitCentralPainted(MainWindow* w, int maxMs = 20000)
{
    if (!w) return false;

    QElapsedTimer timer;
    timer.start();
    for (;;) {
        spin(250);
        forceRepaint(w);
        // Async opening can replace the loading container with the PDF view.
        // A gray desk or loading badge already satisfies the pixel heuristic.
        QWidget* c = centralView(w);
        const QImage img = grabWindow(w);
        if (centralHasPageContent(w, c) && !img.isNull()) {
            const QRect rc = centralRectOnImage(w, c, img);
            if (!rc.isEmpty() && centralLooksPainted(img, rc))
                return true;
        }
        if (timer.elapsed() >= maxMs)
            return false;
    }
}

QJsonObject doShot(MainWindow* w, const QString& pngPath, const QString& requested,
                   int& code)
{
    code = 3;
    QJsonObject o;

    if (!w) {
        o[QStringLiteral("ok")] = false;
        o[QStringLiteral("loi")] = QStringLiteral("khong co cua so");
        return o;
    }
    if (pngPath.isEmpty()) {
        o[QStringLiteral("ok")] = false;
        o[QStringLiteral("loi")] = QStringLiteral("thieu duong dan png");
        return o;
    }

    const QStringList cliArgs = QCoreApplication::arguments();
    const bool hasOpen = !argValue(cliArgs, QStringLiteral("--open")).isEmpty();

    int paintTimeoutMs = 20000;
    const QString paintTimeoutArg =
        argValue(cliArgs, QStringLiteral("--paint-timeout"));
    if (!paintTimeoutArg.isEmpty()) {
        bool ok = false;
        const int v = paintTimeoutArg.toInt(&ok);
        if (ok && v >= 0) paintTimeoutMs = v;
    }

    bool pageReady = true;
    if (hasOpen && (requested == QStringLiteral("grab")
                    || requested == QStringLiteral("auto"))) {
        pageReady = waitCentralPainted(w, paintTimeoutMs);
    }

    forceRepaint(w);

    QString method;
    const QImage img = captureWindow(w, requested, method);
    if (img.isNull()) {
        o[QStringLiteral("ok")] = false;
        o[QStringLiteral("png")] = pngPath;
        o[QStringLiteral("loi")] = QStringLiteral("chup that bai");
        return o;
    }

    QWidget* cv = centralView(w);
    const QRect centralRect = cv ? centralRectOnImage(w, cv, img) : QRect();
    const double centralPct = nonWhitePct(
        img, centralRect.isEmpty() ? img.rect() : centralRect);
    const int centralDistinct = distinctColors(
        img.copy(centralRect.isEmpty() ? img.rect() : centralRect));
    const bool centralPageReady = !hasOpen || (pageReady && centralHasPageContent(w, cv));
    const bool centralPainted = centralPageReady && (cv ? centralLooksPainted(img, centralRect) : true);
    o[QStringLiteral("central_page_ready")] = centralPageReady;

    const double dpr = w->devicePixelRatioF();
    const double scale = dpr > 0.0 ? dpr : 1.0;

    QJsonObject win;
    win[QStringLiteral("w")] = w->width();
    win[QStringLiteral("h")] = w->height();
    win[QStringLiteral("dpr")] = dpr;

    QJsonObject regions;
    regions[QStringLiteral("toolbar")] = regionValue(firstVisibleToolbar(w), w, scale);
    regions[QStringLiteral("tabbar")] = regionValue(widestVisibleTabBar(w), w, scale);
    regions[QStringLiteral("sidebar")] = regionValue(
        firstVisibleWithClass(w, QStringList() << QStringLiteral("ThumbnailPanel")),
        w, scale);
    regions[QStringLiteral("central")] = regionValue(cv, w, scale);
    regions[QStringLiteral("statusbar")] = regionValue(visibleStatusBar(w), w, scale);

    const double nonBlack = qRound(nonBlackPct(img) * 10.0) / 10.0;
    const double nonWhiteAll = qRound(nonWhitePct(img, img.rect()) * 10.0) / 10.0;
    const double centralRounded = qRound(centralPct * 10.0) / 10.0;

    if (hasOpen && !centralPainted) {
        const QString failPath = pngPath + QStringLiteral(".fail.png");
        img.save(failPath);
        QFile::remove(pngPath);
        o[QStringLiteral("ok")] = false;
        o[QStringLiteral("png")] = pngPath;
        o[QStringLiteral("loi")] = centralPageReady
            ? QStringLiteral("vung trang PDF trong (nonwhite < 2%)")
            : QStringLiteral("PDF page content is not ready");
        o[QStringLiteral("w")] = img.width();
        o[QStringLiteral("h")] = img.height();
        o[QStringLiteral("method")] = method;
        o[QStringLiteral("image_origin")] = method == QStringLiteral("grab")
            ? QStringLiteral("client") : QStringLiteral("window");
        o[QStringLiteral("shot_method_requested")] = requested;
        o[QStringLiteral("gl_fbo_read")] = g_glRead;
        o[QStringLiteral("distinct_colors")] = distinctColors(img);
        o[QStringLiteral("nonblack_pct")] = nonBlack;
        o[QStringLiteral("nonwhite_pct_all")] = nonWhiteAll;
        o[QStringLiteral("central_nonwhite_pct")] = centralRounded;
        o[QStringLiteral("central_painted")] = false;
        o[QStringLiteral("central_distinct_colors")] = centralDistinct;
        o[QStringLiteral("central_rect_px")] = QJsonArray() << centralRect.x() << centralRect.y() << centralRect.width() << centralRect.height();
        o[QStringLiteral("fail_png")] = failPath;
        o[QStringLiteral("window_opacity")] = w->windowOpacity();
        o[QStringLiteral("scale")] = scale;
        o[QStringLiteral("window")] = win;
        o[QStringLiteral("regions")] = regions;
        code = 4;
        return o;
    }

    if (!img.save(pngPath)) {
        o[QStringLiteral("ok")] = false;
        o[QStringLiteral("png")] = pngPath;
        o[QStringLiteral("loi")] = QStringLiteral("khong ghi duoc png");
        return o;
    }

    o[QStringLiteral("ok")] = true;
    o[QStringLiteral("png")] = pngPath;
    o[QStringLiteral("w")] = img.width();
    o[QStringLiteral("h")] = img.height();
    o[QStringLiteral("method")] = method;
    o[QStringLiteral("image_origin")] = method == QStringLiteral("grab")
        ? QStringLiteral("client") : QStringLiteral("window");
    o[QStringLiteral("shot_method_requested")] = requested;
    o[QStringLiteral("gl_fbo_read")] = g_glRead;
    o[QStringLiteral("distinct_colors")] = distinctColors(img);
    o[QStringLiteral("nonblack_pct")] = nonBlack;
    o[QStringLiteral("nonwhite_pct_all")] = nonWhiteAll;
    o[QStringLiteral("central_nonwhite_pct")] = centralRounded;
    o[QStringLiteral("central_painted")] = centralPainted;
    o[QStringLiteral("central_distinct_colors")] = centralDistinct;
    o[QStringLiteral("central_rect_px")] = QJsonArray() << centralRect.x() << centralRect.y() << centralRect.width() << centralRect.height();
    o[QStringLiteral("window_opacity")] = w->windowOpacity();
    o[QStringLiteral("scale")] = scale;
    o[QStringLiteral("window")] = win;
    o[QStringLiteral("regions")] = regions;

    code = 0;
    return o;
}

}  // namespace

bool requested(const QStringList& args)
{
    return args.contains(QStringLiteral("--ui-dump"))
        || args.contains(QStringLiteral("--ui-click"))
        || args.contains(QStringLiteral("--ui-navpane-cycles"))
        || args.contains(QStringLiteral("--run"))
        || std::any_of(args.cbegin(),args.cend(),[](const QString& value){return value.startsWith(QStringLiteral("--run="));})
        || args.contains(QStringLiteral("--ui-shot"))
        || args.contains(QStringLiteral("--uia-map"))        // U3 (Sol37 v2): ban do ky vieng cho quet UIA
        || args.contains(QStringLiteral("--merge-shot"))    // Z2 probe-only (hoi quy nut Merge)
        || args.contains(QStringLiteral("--edit-e18"))
        || args.contains(QStringLiteral("--edit-drawing-demo"))
        || args.contains(QStringLiteral("--edit-fix-evidence"))
        || args.contains(QStringLiteral("--edit-ui-evidence"))
        || args.contains(QStringLiteral("--edit-beta-evidence"))
        || args.contains(QStringLiteral("--redact-ui-evidence"));
}

int run(QApplication& app)
{
    Q_UNUSED(app);
    try {
        const QStringList args = QCoreApplication::arguments();
        if (!requested(args))
            return 0;

        const bool drawingDemo=args.contains(QStringLiteral("--edit-drawing-demo"));
        const bool editFix=args.contains(QStringLiteral("--edit-fix-evidence"));
        const bool editFixContinuous=editFix && argValue(args,QStringLiteral("--edit-fix-view"))==QStringLiteral("continuous");
        const bool editE18=args.contains(QStringLiteral("--edit-e18")) || drawingDemo || editFix;
        const bool editUi=args.contains(QStringLiteral("--edit-ui-evidence"));
        const bool editBeta=args.contains(QStringLiteral("--edit-beta-evidence"));
        const bool redactUi=args.contains(QStringLiteral("--redact-ui-evidence"));
        const bool editWorkflow=argValue(args,QStringLiteral("--run"))==QStringLiteral("edit.workflow");
        if(editBeta || redactUi)QCoreApplication::setAttribute(Qt::AA_DontUseNativeDialogs);
        const bool isolatedEdit=editE18 || editUi || editWorkflow || redactUi;
        std::unique_ptr<QTemporaryDir> evidenceSettings;
        if(isolatedEdit){
            // Keep the recording's view/recent-file preferences out of the
            // owner's running app and normal settings profile.
            evidenceSettings=std::make_unique<QTemporaryDir>();
            if(!evidenceSettings->isValid())return 3;
            QCoreApplication::setOrganizationName(QStringLiteral("TorReader-E18-Evidence"));
            QCoreApplication::setApplicationName(QStringLiteral("TorReader-E18-Evidence"));
            QSettings::setDefaultFormat(QSettings::IniFormat);
            QSettings::setPath(QSettings::IniFormat,QSettings::UserScope,evidenceSettings->path());
        }
        const QString settingsDir = argValue(args, QStringLiteral("--ui-settings-dir"));
        if (!settingsDir.isEmpty()) {
            if (!QDir().mkpath(settingsDir)) return 3;
            QSettings::setDefaultFormat(QSettings::IniFormat);
            QSettings::setPath(QSettings::IniFormat, QSettings::UserScope, settingsDir);
        }
        int width = editE18?1920:1280;
        int height = editE18?1080:800;
        const QString sizeArg = argValue(args, QStringLiteral("--size"));
        if (!sizeArg.isEmpty()) {
            QString s = sizeArg;
            s.replace(QLatin1Char('X'), QLatin1Char('x'));
            const QStringList parts = s.split(QLatin1Char('x'));
            if (parts.size() >= 2) {
                bool okW = false, okH = false;
                const int pw = parts.at(0).toInt(&okW);
                const int ph = parts.at(1).toInt(&okH);
                if (okW && okH && pw > 0 && ph > 0) {
                    width = pw;
                    height = ph;
                }
            }
        }

        int waitMs = 1200;
        const QString waitArg = argValue(args, QStringLiteral("--wait"));
        if (!waitArg.isEmpty()) {
            bool ok = false;
            const int v = waitArg.toInt(&ok);
            if (ok && v >= 0) waitMs = v;
        }

        const QString openPath = argValue(args, QStringLiteral("--open"));
        const QString outPath = argValue(args, QStringLiteral("--out"));
        int editTimeoutMs=90000;
        if(hasArg(args,QStringLiteral("--edit-timeout-ms"))){
            bool ok=false;const int value=argValue(args,QStringLiteral("--edit-timeout-ms")).toInt(&ok);
            if(!ok || value<1 || value>3600000){
                emitJson(QJsonObject{{QStringLiteral("ok"),false},
                    {QStringLiteral("error"),QStringLiteral("--edit-timeout-ms must be between 1 and 3600000")}},outPath);
                return 3;
            }
            editTimeoutMs=value;
        }

        QString shotMethod = argValue(args, QStringLiteral("--shot-method"))
                                 .trimmed()
                                 .toLower();
        if (shotMethod != QStringLiteral("pw") && shotMethod != QStringLiteral("auto")
            && shotMethod != QStringLiteral("grab")) {
            shotMethod = QStringLiteral("grab");
        }

        MainWindow* w = new MainWindow;
        w->setWindowTitle(QStringLiteral("TorReader PDF " TR_DISPLAY_VERSION));
        w->setAttribute(Qt::WA_ShowWithoutActivating);
        if (isolatedEdit || qgetenv("TR_UI_OFFSCREEN_POS") == "1") {
            if(isolatedEdit || editBeta){
                w->setWindowFlag(Qt::WindowTransparentForInput,true);
                w->setWindowFlag(Qt::WindowDoesNotAcceptFocus,true);
            }
            w->resize(width, height);
            w->move(-20000, -20000);
        } else {
            w->setWindowFlag(Qt::WindowTransparentForInput, true);
            w->setWindowFlag(Qt::WindowDoesNotAcceptFocus, true);
            w->setAttribute(Qt::WA_ShowWithoutActivating);
            w->setWindowOpacity(0.0);
            w->resize(width, height);
            w->move(0, 0);
        }
        w->show();
        const auto closeEditEvidence=qScopeGuard([&]{
            if(!isolatedEdit && !editBeta)return;
            // _Exit skips the Edit session's QTemporaryDir destructor. Tear
            // down the controller and drain its deferred PDFium cleanup first.
            delete w;
            QThreadPool::globalInstance()->waitForDone();
        });

        if(editWorkflow){
            QJsonObject result{{QStringLiteral("ok"),false},{QStringLiteral("timeoutMs"),editTimeoutMs}};
            const auto fail=[&](const QString& message){
                result[QStringLiteral("error")]=message;emitJson(result,outPath);return 3;
            };
            if(openPath.isEmpty() || !QFileInfo::exists(openPath))return fail(QStringLiteral("Edit workflow requires an existing --open PDF"));
            QString argsJson;
            for(int i=0;i<args.size();++i){
                if(args.at(i)==QStringLiteral("--run") && i+2<args.size()){
                    const QString candidate=args.at(i+2);
                    if(!candidate.startsWith(QStringLiteral("--")))argsJson=candidate;
                    break;
                }
                if(args.at(i).startsWith(QStringLiteral("--run=")) && i+1<args.size()){
                    const QString candidate=args.at(i+1);
                    if(!candidate.startsWith(QStringLiteral("--")))argsJson=candidate;
                    break;
                }
            }
            QJsonParseError parseError;
            const auto workflow=QJsonDocument::fromJson(argsJson.toUtf8(),&parseError);
            if(parseError.error!=QJsonParseError::NoError || !workflow.isObject())
                return fail(QStringLiteral("--run edit.workflow requires a JSON object"));
            const auto steps=workflow.object().value(QStringLiteral("steps")).toArray();
            if(steps.isEmpty())return fail(QStringLiteral("Edit workflow JSON must contain a non-empty steps array"));
#if !defined(TORREADER_NO_PDFIUM)
            using namespace tr::edit;
            auto* controller=w->findChild<QObject*>(QStringLiteral("contentEditController"));
            if(!controller)return fail(QStringLiteral("Edit workflow requires the enabled Edit module"));
            w->openFile(openPath);
            QElapsedTimer openTimer;openTimer.start();
            while(w->probePageCount()<1 && openTimer.elapsed()<editTimeoutMs)spin(20);
            if(w->probePageCount()<1)return fail(QStringLiteral("Timed out opening the source PDF"));
            QLibrary module(QDir(QCoreApplication::applicationDirPath()).filePath(QStringLiteral("tr_edit_module")));
            module.setLoadHints(QLibrary::ResolveAllSymbolsHint|QLibrary::PreventUnloadHint);
            using RunWorkflow=bool (*)(QObject*,const QJsonArray*,int,QJsonArray*,QString*);
            const auto runWorkflow=reinterpret_cast<RunWorkflow>(module.resolve("tr_edit_run_workflow"));
            if(!runWorkflow)return fail(module.errorString());
            QJsonArray completed;QString error;
            const int remaining=qMax(1,editTimeoutMs-int(openTimer.elapsed()));
            const bool ok=runWorkflow(controller,&steps,remaining,&completed,&error);
            result[QStringLiteral("ok")]=ok;
            result[QStringLiteral("steps")]=completed;
            result[QStringLiteral("error")]=error;
            emitJson(result,outPath);
            return ok?0:3;
#else
            return fail(QStringLiteral("Edit workflow requires a PDFium build"));
#endif
        }

        if(editBeta) {
            QJsonObject result{{"ok",false},{"version",QCoreApplication::applicationVersion()},
                {"applicationName",QCoreApplication::applicationName()},{"organizationName",QCoreApplication::organizationName()},
                {"settingsFile",QSettings().fileName()},{"extensionSettingsFile",extfeat::settings().fileName()},
                {"physicalInputUsed",false}};
            QString error;
#if defined(TR_EDIT_BETA) && TR_EDIT_BETA && !defined(TORREADER_NO_PDFIUM)
            using namespace tr::edit;
            const QDir directory(argValue(args,QStringLiteral("--edit-beta-evidence")));
            QLibrary module(QDir(QCoreApplication::applicationDirPath()).filePath(QStringLiteral("tr_edit_module")));
            using Measure=bool (*)(QMainWindow*,QObject*,const L3E18Options*,const L3E18Bindings*,QString*);
            const auto measure=reinterpret_cast<Measure>(module.resolve("tr_edit_beta_evidence"));
            auto* controller=w->findChild<QObject*>(QStringLiteral("contentEditController"));
            L3E18Options options;options.directory=directory.absolutePath();options.source=openPath;
            options.timeoutMs=editTimeoutMs;
            L3E18Bindings bindings;bindings.open=[w](const QString& path){w->openFile(path);spin(1800);};
            bindings.capture=[w]{return grabWindow(w);};
            bindings.idle=[w]{auto* tab=w->currentTabForProbe();
                if(!tab || !tab->view || !tab->renderer || !tab->renderer->waitIdle(0))return false;
                if(!w->probeIsFastMode())return tab->view->hasImage() && !tab->view->renderPending();
                auto* view=w->continuousViewForProbe();
                return view && view->hasPageImage(tab->currentPage)
                    && !view->renderPending()
                    && !tab->renderer->isContinuousPageActive(tab->currentPage);
            };
            bindings.library={&PdfDocument::libAddRef,&PdfDocument::libRelease,&PdfDocument::pdfiumGlobalMutex()};
            if(!measure)error=module.errorString();
            else if(!controller)error=QStringLiteral("The Edit beta controller is unavailable");
            const bool edited=measure && controller && measure(w,controller,&options,&bindings,&error);
            AboutDialog about(BrandTheme::mode()==BrandTheme::Mode::Dark,w);
            about.setAttribute(Qt::WA_ShowWithoutActivating);about.setWindowFlag(Qt::WindowDoesNotAcceptFocus,true);
            about.move(-18000,-18000);about.show();spin(200);
            QString aboutText;
            for(auto* label:about.findChildren<QLabel*>())if(label->text().contains(TR_DISPLAY_VERSION))aboutText=label->text();
            const bool aboutOk=!aboutText.isEmpty() && about.grab().save(directory.filePath("about.png"));
            result["aboutText"]=aboutText;result["aboutVerified"]=aboutOk;
            bool eulaOk=true;QJsonArray eulas;
            if(auto* tabs=about.findChild<QTabWidget*>(QStringLiteral("aboutTabs")))tabs->setCurrentIndex(2);else eulaOk=false;
            for(bool vietnamese:{false,true}) {
                const QString fileName=vietnamese?QStringLiteral("EULA.vi.txt"):QStringLiteral("EULA.txt");
                QFile packaged(QDir(QCoreApplication::applicationDirPath()).filePath(fileName));
                const QByteArray expected=packaged.open(QIODevice::ReadOnly)?packaged.readAll():QByteArray();
                auto* button=about.findChild<QAbstractButton*>(vietnamese?"editEulaVietnamese":"editEulaEnglish");
                if(button)button->click();spin(100);
                auto* dialog=about.findChild<QDialog*>(QStringLiteral("editEulaDialog"));
                auto* text=dialog?dialog->findChild<QPlainTextEdit*>(QStringLiteral("editEulaText")):nullptr;
                const bool verified=button && button->isVisible() && !expected.isEmpty() && dialog && dialog->isVisible()
                    && text && text->isReadOnly() && text->toPlainText()==QString::fromUtf8(expected)
                    && text->toPlainText().contains(QStringLiteral("nothing in this EULA restricts your rights under those licenses"))
                    && dialog->grab().save(directory.filePath(vietnamese?"eula-vi.png":"eula-en.png"));
                eulaOk=eulaOk && verified;
                eulas.append(QJsonObject{{"file",fileName},{"verified",verified},
                    {"sha256",QString::fromLatin1(QCryptographicHash::hash(expected,QCryptographicHash::Sha256).toHex())}});
                if(dialog){dialog->close();QCoreApplication::sendPostedEvents(nullptr,QEvent::DeferredDelete);}
            }
            if(eulaOk)eulaOk=about.grab().save(directory.filePath("about-licenses.png"));
            result["eulaVerified"]=eulaOk;result["eulas"]=eulas;about.hide();
            if(!eulaOk && error.isEmpty())error=QStringLiteral("About Licenses must open both packaged EULA languages unchanged");
            result["ok"]=edited && aboutOk && eulaOk && QCoreApplication::applicationVersion()==QStringLiteral("2.6.0-edit-beta")
                && QCoreApplication::applicationName()==QStringLiteral("TorReader Edit PDF Pro");
#else
            error=QStringLiteral("This verification requires the offline Edit beta build");
#endif
            result["error"]=error;emitJson(result,outPath);return result["ok"].toBool()?0:3;
        }

        if (redactUi) {
            QJsonObject result{{QStringLiteral("ok"), false},
                               {QStringLiteral("physicalInputUsed"), false},
                               {QStringLiteral("automationTimeoutMs"), editTimeoutMs},
                               {QStringLiteral("inputMethod"),
                                QStringLiteral("Qt widget mouse events; offscreen window")}};
            const QDir directory(argValue(args, QStringLiteral("--redact-ui-evidence")));
            const QString source = openPath;
            const QString output = directory.filePath(QStringLiteral("redact-ui-output.pdf"));
            const bool checkSourceSave = args.contains(QStringLiteral("--redact-ui-check-source-save"));
            const bool checkSession = args.contains(QStringLiteral("--redact-ui-check-session"));
            const bool checkSignature = args.contains(QStringLiteral("--redact-ui-check-signature"));
            const bool checkDelayedClose = args.contains(QStringLiteral("--redact-ui-check-delayed-close"));
            const QString randomSeedArgument = argValue(args, QStringLiteral("--redact-ui-random-seed"));
            const QString beforePng = directory.filePath(QStringLiteral("redact-ui-before.png"));
            const QString selectedPng = directory.filePath(QStringLiteral("redact-ui-selected-canvas.png"));
            const QString afterPng = directory.filePath(QStringLiteral("redact-ui-after.png"));
            const bool outputExistedBefore = QFileInfo::exists(output);
            const auto hashFile = [](const QString& path) {
                QFile file(path);
                if (!file.open(QIODevice::ReadOnly)) return QByteArray();
                QCryptographicHash hash(QCryptographicHash::Sha256);
                if (!hash.addData(&file)) return QByteArray();
                return hash.result().toHex();
            };
            const auto removeOutput = [&] {
                if (outputExistedBefore) return false;
                if (!QFileInfo::exists(output)) return true;
                QElapsedTimer closeTimer;
                closeTimer.start();
                // MainWindow starts asynchronous document teardown. Its
                // completion must release the output's Windows memory mapping
                // before verification can remove the temporary PDF.
                for (auto* tabs : w->findChildren<QTabWidget*>()) {
                    if (!tabs->tabsClosable()) continue;
                    if (auto* tab = w->currentTabForProbe()) {
                        const int index = tabs->indexOf(tab->view);
                        if (index >= 0 && QFileInfo(tab->originalPath).absoluteFilePath()
                                == QFileInfo(output).absoluteFilePath()) {
                            if (checkDelayedClose) {
                                // Hold an ordinary tab background job beyond the
                                // old three-second file-removal retry window.
                                tab->addBgWait(QtConcurrent::run([] { QThread::msleep(4000); }));
                                result[QStringLiteral("outputCloseDelayMs")] = 4000;
                            }
                            QMetaObject::invokeMethod(w, "onTabClose", Qt::DirectConnection,
                                                      Q_ARG(int, index));
                            break;
                        }
                    }
                }
                while (closeTimer.elapsed() < 10000) {
                    spin(25);
                    if (w->probeCloseJobs() != 0) continue;
                    if (!QFileInfo::exists(output) || QFile::remove(output)) break;
                }
                result[QStringLiteral("outputCloseWaitMs")] = double(closeTimer.elapsed());
                result[QStringLiteral("outputCloseJobsPending")] = w->probeCloseJobs();
                if (QFileInfo::exists(output) || w->probeCloseJobs() != 0) {
                    result[QStringLiteral("outputRemovalOpenDocuments")] = w->probeOpenDocCount();
                    result[QStringLiteral("outputRemovalCloseJobsPending")] = w->probeCloseJobs();
                }
                return w->probeCloseJobs() == 0 && !QFileInfo::exists(output);
            };
            const auto fail = [&](const QString& message) {
                result[QStringLiteral("error")] = message;
                if (result.contains(QStringLiteral("sourceSha256Before"))) {
                    result[QStringLiteral("sourceSha256After")] = QString::fromLatin1(hashFile(source));
                    result[QStringLiteral("sourceUnchanged")] = result.value(QStringLiteral("sourceSha256After"))
                        == result.value(QStringLiteral("sourceSha256Before"));
                }
                result[QStringLiteral("outputRemovedAfterFailure")] = outputExistedBefore
                    ? QFileInfo::exists(output)
                    : removeOutput();
                emitJson(result, outPath);
                return 3;
            };

            if (!directory.exists() || source.isEmpty() || !QFileInfo::exists(source))
                return fail(QStringLiteral("Redact UI evidence requires an existing --open PDF and evidence directory"));
            if (QFileInfo::exists(output) || QFileInfo::exists(beforePng)
                || QFileInfo::exists(selectedPng) || QFileInfo::exists(afterPng))
                return fail(QStringLiteral("Refusing to overwrite existing Redact UI evidence"));

            QString redactError;
            const QString query = argValue(args, QStringLiteral("--redact-ui-query"));
            const bool imageOnly = hasArg(args, QStringLiteral("--redact-ui-rect"));
            const QString selectionQuery = imageOnly ? QString() : query.isEmpty()
                ? QStringLiteral("Generated vector-grid 0") : query;
            result[QStringLiteral("selectionQuery")] = selectionQuery;
            result[QStringLiteral("selectionKind")] = imageOnly
                ? QStringLiteral("image-region") : QStringLiteral("text-query");
            pdfredact::Hit hit;
            if (imageOnly) {
                bool pageValid = false;
                const int page = argValue(args, QStringLiteral("--redact-ui-page")).toInt(&pageValid);
                const auto rectangle = QJsonDocument::fromJson(
                    argValue(args, QStringLiteral("--redact-ui-rect")).toUtf8()).array();
                if (!pageValid || page < 1 || rectangle.size() != 4 || !query.isEmpty() || checkSession)
                    return fail(QStringLiteral("Image-region verification requires --redact-ui-page and --redact-ui-rect [x,y,width,height], without text/session queries"));
                for (const auto& value : rectangle)
                    if (!value.isDouble() || !std::isfinite(value.toDouble()))
                        return fail(QStringLiteral("The image-region rectangle must contain four finite numbers"));
                hit.page = page - 1;
                hit.rectPt = QRectF(rectangle.at(0).toDouble(), rectangle.at(1).toDouble(),
                                    rectangle.at(2).toDouble(), rectangle.at(3).toDouble());
                if (hit.rectPt.isEmpty()) return fail(QStringLiteral("The image-region rectangle must have positive dimensions"));
            } else {
                const QVector<pdfredact::Hit> hits =
                    pdfredact::findText(source, selectionQuery, false, &redactError, 1);
                if (hits.isEmpty())
                    return fail(QStringLiteral("Could not locate selectable text in the requested PDF: %1")
                                    .arg(redactError));
                hit = hits.first();
            }
            const QImage rendered = pdfcmp::renderPage(source, hit.page, 110);
            if (rendered.isNull()) return fail(QStringLiteral("Could not render the selected PDF page"));
            const auto geometry = redactui::pageGeometry(source, hit.page);
            if (!geometry.isValid()) return fail(QStringLiteral("Could not read the selected page geometry"));

            // RedactDialog renders at 110 DPI, then scales pages wider than 900 px.
            // Derive the canvas rectangle using the effective page transform.
            QImage unmarkedCanvas = rendered.width() > 900
                ? rendered.scaledToWidth(900, Qt::SmoothTransformation) : rendered;
            const QRectF selection = imageOnly ? hit.rectPt
                : hit.rectPt.adjusted(-2.0, -2.0, 2.0, 2.0).normalized();
            const QRect drag = redactui::pageRectToCanvas(selection, unmarkedCanvas.size(), geometry)
                .toAlignedRect().intersected(unmarkedCanvas.rect());
            if (drag.width() < 5 || drag.height() < 5)
                return fail(QStringLiteral("Fixture text mapped to an unusable canvas rectangle"));
            // The dialog stores the integer mouse rectangle converted back to
            // page points. Compare against those exact bounds after rounding.
            const QRectF appliedSelection = redactui::canvasRectToPage(drag, unmarkedCanvas.size(), geometry);

            const int sourceChars = pdfredact::textCharsIn(source, hit.page, selection, &redactError);
            if (imageOnly ? sourceChars != 0 : sourceChars <= 0)
                return fail(QStringLiteral("The source region does not match the requested image/text verification: %1")
                                .arg(redactError));
            result[QStringLiteral("source")] = source;
            result[QStringLiteral("sourceSha256Before")] = QString::fromLatin1(hashFile(source));
            result[QStringLiteral("sourceCharsInSelection")] = sourceChars;
            result[QStringLiteral("page")] = hit.page;
            result[QStringLiteral("selectionPt")] = QJsonArray{selection.left(), selection.top(),
                                                                  selection.width(), selection.height()};
            result[QStringLiteral("appliedSelectionPt")] = QJsonArray{appliedSelection.x(), appliedSelection.y(),
                appliedSelection.width(), appliedSelection.height()};
            result[QStringLiteral("canvasRectPx")] =
                QJsonArray{drag.x(), drag.y(), drag.width(), drag.height()};

            w->probeSetFastMode(true);
            w->openFile(source);
            QElapsedTimer openTimer;
            openTimer.start();
            while (w->probePageCount() < 1 && openTimer.elapsed() < 30000) spin(25);
            if (w->probePageCount() < 1) return fail(QStringLiteral("Could not open the source in MainWindow"));
            w->probeSetPage(hit.page);
            QTimer signaturePrompt;
            QElapsedTimer signatureHeld;
            QSet<QMessageBox*> signatureWarnings;
            int signatureVisibleMax = 0;
            bool checkingReopenedSignature = false;
            if (checkSignature) {
                QObject::connect(&signaturePrompt, &QTimer::timeout, &signaturePrompt, [&] {
                    int visible = 0;
                    QMessageBox* pending = nullptr;
                    for (auto* widget : QApplication::topLevelWidgets())
                        if (auto* box = qobject_cast<QMessageBox*>(widget); box && box->isVisible()
                            && box->windowTitle() == QStringLiteral("Signed PDF")) {
                            signatureWarnings.insert(box);
                            ++visible;
                            pending = box;
                        }
                    signatureVisibleMax = qMax(signatureVisibleMax, visible);
                    if (!visible) return;
                    if (!signatureHeld.isValid()) signatureHeld.start();
                    if (signatureHeld.elapsed() < 600) return;
                    result[checkingReopenedSignature ? QStringLiteral("reopenedSignatureWarningHeldMs")
                                                      : QStringLiteral("signatureWarningHeldMs")] = signatureHeld.elapsed();
                    if (auto* ok = pending->button(QMessageBox::Ok)) ok->click();
                });
                signaturePrompt.start(10);
            }
            auto* editButton = w->findChild<QAbstractButton*>(QStringLiteral("contentEditEntryButton"));
            while (editButton && !editButton->isEnabled() && openTimer.elapsed() < 30000) spin(25);
            if (!editButton || !editButton->isEnabled() || !editButton->isVisible())
                return fail(QStringLiteral("The Edit PDF Pro button is unavailable"));
            if (!w->property("contentEditActive").toBool()) editButton->click();
            while (!w->property("contentEditActive").toBool() && openTimer.elapsed() < 30000) spin(25);
            result[QStringLiteral("editModeEnabled")] = w->property("contentEditActive").toBool();
            if (!result.value(QStringLiteral("editModeEnabled")).toBool())
                return fail(QStringLiteral("The Edit PDF Pro button did not enable editing"));
            const auto runEditSteps = [&](const QJsonArray& steps, QJsonArray* completed, QString* error) {
                QLibrary module(QDir(QCoreApplication::applicationDirPath()).filePath(QStringLiteral("tr_edit_module")));
                module.setLoadHints(QLibrary::ResolveAllSymbolsHint | QLibrary::PreventUnloadHint);
                using RunWorkflow = bool (*)(QObject*, const QJsonArray*, int, QJsonArray*, QString*);
                const auto run = reinterpret_cast<RunWorkflow>(module.resolve("tr_edit_run_workflow"));
                auto* controller = w->findChild<QObject*>(QStringLiteral("contentEditController"));
                if (!run || !controller) {
                    *error = QStringLiteral("Edit PDF Pro session workflow is unavailable");
                    return false;
                }
                return run(controller, &steps, editTimeoutMs, completed, error);
            };
            const QString updatedControl = argValue(args, QStringLiteral("--redact-ui-control-query"))
                + QStringLiteral(" UPDATED");
            if (checkSession) {
                const auto controls = pdfredact::findText(source,
                    argValue(args, QStringLiteral("--redact-ui-control-query")), false, &redactError, 1);
                if (controls.isEmpty() || controls.first().page != hit.page)
                    return fail(QStringLiteral("Session regression requires control text on the selected page"));
                const QPointF point = controls.first().rectPt.center();
                QJsonArray completed;
                const QJsonArray steps{
                    QJsonObject{{"op", "selectTextAt"}, {"pointPdf", QJsonArray{point.x(), point.y()}}},
                    QJsonObject{{"op", "replaceSelectedText"}, {"text", updatedControl}}};
                if (!runEditSteps(steps, &completed, &redactError)) return fail(redactError);
                result[QStringLiteral("sessionDirtyBeforeRedact")] = w->property("contentEditDirty").toBool();
                result[QStringLiteral("sessionSourceUnchangedBeforeSave")] = hashFile(source)
                    == result.value(QStringLiteral("sourceSha256Before")).toString().toLatin1();
            }
            auto* redactAction = w->findChild<QAction*>(QStringLiteral("cmd.tool.redact.area"));
            if (!redactAction || !redactAction->isEnabled())
                return fail(QStringLiteral("The Redact menu action is unavailable"));

            QTimer automate;
            int stage = 0;
            int resetStep = 0;
            bool sourceSaveAttempted = false;
            bool sourceSaveRejected = false;
            QString automationError;
            QElapsedTimer automationTimer;
            automationTimer.start();
            QObject::connect(&automate, &QTimer::timeout, &automate, [&] {
                if (automationTimer.elapsed() > editTimeoutMs) {
                    if (automationError.isEmpty())
                        automationError = QStringLiteral("Redact UI automation timed out at stage %1").arg(stage);
                    if (auto* timedModal = QApplication::activeModalWidget()) timedModal->close();
                    if (auto* timedDialog = w->findChild<QDialog*>(QStringLiteral("redactDialog")))
                        timedDialog->reject();
                    return;
                }
                QWidget* modal = QApplication::activeModalWidget();
                if (!modal) {
                    for (QWidget* top : QApplication::topLevelWidgets()) {
                        if (top && top->isVisible() && top->windowModality() != Qt::NonModal) {
                            modal = top;
                            break;
                        }
                    }
                }
                if (auto* message = qobject_cast<QMessageBox*>(modal)) {
                    if (checkSignature && message->windowTitle() == QStringLiteral("Signed PDF")) return;
                    if (message->windowTitle() == QStringLiteral("Apply redaction")) {
                        result[QStringLiteral("applyConfirmed")] = true;
                        if (auto* yes = message->button(QMessageBox::Yes)) yes->click();
                        else message->accept();
                    } else if (checkSourceSave && sourceSaveAttempted && !sourceSaveRejected
                               && qobject_cast<QFileDialog*>(message->parentWidget())
                               && message->button(QMessageBox::Yes)) {
                        // Only the temporary test fixture opts into trying its
                        // own source path, including the Save As confirmation.
                        message->button(QMessageBox::Yes)->click();
                    } else if (checkSourceSave && sourceSaveAttempted && !sourceSaveRejected
                               && message->text().contains(QStringLiteral("Refusing to overwrite the original PDF"))) {
                        sourceSaveRejected = true;
                        result[QStringLiteral("sourceSaveError")] = message->text();
                        result[QStringLiteral("sourceOverwriteRejected")] =
                            hashFile(source) == result.value(QStringLiteral("sourceSha256Before")).toString().toLatin1()
                            && !QFileInfo::exists(output);
                        stage = 5;
                        message->accept();
                    } else {
                        if (!message->text().startsWith(QStringLiteral("Redaction applied."))) {
                            automationError = message->text();
                            result[QStringLiteral("redactFailureMessage")] = automationError;
                            const QString capture = directory.filePath(QStringLiteral("redact-ui-failure.png"));
                            if (message->grab().save(capture))
                                result[QStringLiteral("failureCapture")] = capture;
                            // An unsuccessful Apply keeps the dialog open for
                            // the user. End this test attempt after the warning
                            // unwinds, preserving its actual error instead of
                            // waiting for a later generic automation timeout.
                            if (auto* failedDialog = w->findChild<QDialog*>(QStringLiteral("redactDialog")))
                                QTimer::singleShot(0, failedDialog, &QDialog::reject);
                        }
                        message->accept();
                    }
                    return;
                }
                if (auto* fileDialog = qobject_cast<QFileDialog*>(modal)) {
                    if (stage < 4) {
                        stage = 4;
                        const bool tryingSource = checkSourceSave && !sourceSaveAttempted;
                        const QString savePath = tryingSource ? source : output;
                        if (tryingSource) sourceSaveAttempted = true;
                        fileDialog->setAcceptMode(QFileDialog::AcceptSave);
                        fileDialog->setDirectory(directory.absolutePath());
                        fileDialog->selectFile(savePath);
                        if (auto* filename = fileDialog->findChild<QLineEdit*>(QStringLiteral("fileNameEdit"))) {
                            filename->setFocus();
                            filename->setText(QDir::toNativeSeparators(savePath));
                        }
                        QObject::connect(fileDialog, &QDialog::accepted, &automate, [&, fileDialog, tryingSource] {
                            result[tryingSource ? QStringLiteral("sourceSaveAttempted")
                                                : QStringLiteral("saveAsAccepted")] = true;
                            result[tryingSource ? QStringLiteral("sourceSavePath")
                                                : QStringLiteral("saveAsPath")] = fileDialog->selectedFiles().value(0);
                        });
                        if (auto* buttons = fileDialog->findChild<QDialogButtonBox*>()) {
                            if (auto* save = buttons->button(QDialogButtonBox::Save)) {
                                QTimer::singleShot(0, [save] { save->click(); });
                            } else {
                                QMetaObject::invokeMethod(fileDialog, "accept", Qt::QueuedConnection);
                            }
                        } else {
                            QMetaObject::invokeMethod(fileDialog, "accept", Qt::QueuedConnection);
                        }
                    }
                    return;
                }

                auto* dialog = w->findChild<QDialog*>(QStringLiteral("redactDialog"));
                if (!dialog) return;
                auto* pageSpin = dialog->findChild<QSpinBox*>(QStringLiteral("redactPageSpin"));
                if (stage == 0 && pageSpin && pageSpin->value() != hit.page + 1) {
                    pageSpin->setValue(hit.page + 1);
                    return;
                }
                auto* canvas = dialog->findChild<QLabel*>(QStringLiteral("redactCanvas"));
                auto* areas = dialog->findChild<QListWidget*>(QStringLiteral("redactMarkedAreas"));
                auto* applyButton = dialog->findChild<QAbstractButton*>(QStringLiteral("redactApply"));
                if (!canvas || !areas || !applyButton) {
                    automationError = QStringLiteral("Redact dialog controls were not found");
                    return;
                }
                if (stage == 5) {
                    result[QStringLiteral("sourceSaveSelectionPreserved")] = areas->count() == 1
                        && canvas->grab().toImage().convertToFormat(QImage::Format_RGB32)
                            == QImage(selectedPng).convertToFormat(QImage::Format_RGB32);
                    stage = 2;
                    QTimer::singleShot(0, applyButton, [applyButton] { applyButton->click(); });
                    return;
                }
                if (stage == 0) {
                    const QPixmap canvasPixmap = canvas->pixmap();
                    if (canvasPixmap.isNull()) return;
                    if (checkSession && resetStep == 0) unmarkedCanvas = canvasPixmap.toImage();
                    if (auto* scroll = dialog->findChild<QScrollArea*>())
                        scroll->ensureVisible(drag.center().x(), drag.center().y(),
                                              drag.width() / 2 + 5, drag.height() / 2 + 5);
                    const QPoint start = drag.topLeft();
                    const QPoint end = drag.bottomRight();
                    const QPoint globalStart = canvas->mapToGlobal(start);
                    const QPoint globalEnd = canvas->mapToGlobal(end);
                    QMouseEvent press(QEvent::MouseButtonPress, QPointF(start), QPointF(globalStart),
                                      Qt::LeftButton, Qt::LeftButton, Qt::NoModifier);
                    QMouseEvent move(QEvent::MouseMove, QPointF(end), QPointF(globalEnd),
                                     Qt::NoButton, Qt::LeftButton, Qt::NoModifier);
                    QMouseEvent release(QEvent::MouseButtonRelease, QPointF(end), QPointF(globalEnd),
                                        Qt::LeftButton, Qt::NoButton, Qt::NoModifier);
                    QCoreApplication::sendEvent(canvas, &press);
                    QCoreApplication::sendEvent(canvas, &move);
                    QCoreApplication::sendEvent(canvas, &release);
                    stage = 1;
                    return;
                }
                if (stage == 1 && areas->count() == 1) {
                    const QImage selectedCanvas = canvas->grab().toImage();
                    const QPoint sample = drag.center();
                    bool selectionVisible = false;
                    int selectionPixelDelta = 0;
                    if (!selectedCanvas.isNull() && selectedCanvas.size() == unmarkedCanvas.size()
                        && QRect(QPoint(0, 0), selectedCanvas.size()).contains(sample)) {
                        const QColor selectedPixel = selectedCanvas.pixelColor(sample);
                        const QColor unmarkedPixel = unmarkedCanvas.pixelColor(sample);
                        selectionPixelDelta = qAbs(selectedPixel.red() - unmarkedPixel.red())
                            + qAbs(selectedPixel.green() - unmarkedPixel.green())
                            + qAbs(selectedPixel.blue() - unmarkedPixel.blue());
                        selectionVisible = selectionPixelDelta >= 18;
                    }
                    if (resetStep < 2) {
                        const QString buttonText = resetStep == 0
                            ? QStringLiteral("Undo last") : QStringLiteral("Clear all");
                        QAbstractButton* resetButton = nullptr;
                        for (auto* button : dialog->findChildren<QAbstractButton*>()) {
                            if (button->text() == buttonText) {
                                resetButton = button;
                                break;
                            }
                        }
                        if (!resetButton) {
                            automationError = QStringLiteral("The Redact %1 button is unavailable").arg(buttonText);
                            dialog->reject();
                            return;
                        }
                        resetButton->click();
                        const QImage restored = canvas->grab().toImage().convertToFormat(QImage::Format_RGB32);
                        result[resetStep == 0 ? QStringLiteral("undoLastRestoredCanvas")
                                              : QStringLiteral("clearAllRestoredCanvas")] =
                            selectionVisible && areas->count() == 0
                            && restored == unmarkedCanvas.convertToFormat(QImage::Format_RGB32);
                        ++resetStep;
                        stage = 0;
                        return;
                    }
                    const bool selectedSaved = selectionVisible && selectedCanvas.save(selectedPng);
                    result[QStringLiteral("selectionVisibleInCapture")] = selectionVisible;
                    result[QStringLiteral("selectionCenterPixelDelta")] = selectionPixelDelta;
                    result[QStringLiteral("selectedCapture")] = selectedSaved ? selectedPng : QString();
                    if (!selectedSaved)
                        automationError = QStringLiteral("The selected redaction area was not visible in its canvas capture");
                    if (!dialog->grab().save(beforePng) && automationError.isEmpty())
                        automationError = QStringLiteral("Could not save the pre-apply dialog capture");
                    stage = 2;
                    QTimer::singleShot(0, applyButton, [applyButton] { applyButton->click(); });
                }
            });
            automate.setInterval(25);
            automate.start();
            result[QStringLiteral("redactToolInvoked")] = true;
            redactAction->trigger();
            automate.stop();
            if (checkSignature) {
                result[QStringLiteral("signatureWarningCount")] = signatureWarnings.size();
                result[QStringLiteral("signatureWarningsVisibleMax")] = signatureVisibleMax;
                if (signatureWarnings.size() != 1 || signatureVisibleMax != 1)
                    return fail(QStringLiteral("Signed PDF entry must show exactly one warning before Redact"));
                // The saved PDF retains its signature fields. Opening it in a
                // new Edit session can warn again; keep driving that modal too.
                checkingReopenedSignature = true;
                signatureWarnings.clear();
                signatureVisibleMax = 0;
                signatureHeld.invalidate();
            }
            if (auto* tab = w->currentTabForProbe())
                result[QStringLiteral("reopenedPath")] = tab->originalPath;
            if (!automationError.isEmpty()) return fail(automationError);
            if (stage < 4 || !result.value(QStringLiteral("saveAsAccepted")).toBool() || !QFileInfo::exists(output))
                return fail(QStringLiteral("Redact dialog did not complete confirmation and Save As (stage %1, output %2)")
                                .arg(stage).arg(output));

            if (checkSession) {
                result[QStringLiteral("sessionUnsavedTextPreserved")] =
                    !pdfredact::findText(output, updatedControl, true, &redactError, 1).isEmpty();
                const QByteArray savedHash = hashFile(output);
                QJsonArray completed;
                QString sessionError;
                const auto saveStep = QJsonObject{{"op", "save"}, {"inspectPath", output}};
                bool historyOk = runEditSteps(QJsonArray{QJsonObject{{"op", "undo"}}, saveStep},
                                             &completed, &sessionError);
                result[QStringLiteral("sessionUndoAfterSave")] = historyOk
                    && pdfredact::textCharsIn(output, hit.page, selection, &redactError) > 0
                    && !pdfredact::findText(output, updatedControl, true, &redactError, 1).isEmpty();
                if (historyOk) historyOk = runEditSteps(
                    QJsonArray{QJsonObject{{"op", "undo"}}, saveStep}, &completed, &sessionError);
                result[QStringLiteral("sessionUndoAllRestoresOriginalSha")] = historyOk
                    && hashFile(output) == result.value(QStringLiteral("sourceSha256Before")).toString().toLatin1();
                if (historyOk) historyOk = runEditSteps(QJsonArray{QJsonObject{{"op", "redo"}},
                    QJsonObject{{"op", "redo"}}, saveStep}, &completed, &sessionError);
                result[QStringLiteral("sessionRedoRestoresSavedSha")] = historyOk && hashFile(output) == savedHash;
                result[QStringLiteral("sessionError")] = sessionError;
            }

            if (!randomSeedArgument.isEmpty()) {
                bool validSeed = false;
                const quint32 seed = randomSeedArgument.toUInt(&validSeed);
                if (!checkSession || !validSeed
                    || !result.value(QStringLiteral("sessionRedoRestoresSavedSha")).toBool())
                    return fail(QStringLiteral("Random Redact history requires a valid seed and a working live session"));
                QRandomGenerator random(seed);
                QElapsedTimer elapsed;
                elapsed.start();
                QJsonObject stress{{"seed", double(seed)}, {"ok", false}};
                QJsonArray trace;
                const auto randomFailure = [&](const QString& detail) {
                    stress["error"] = detail;
                    stress["trace"] = trace;
                    stress["elapsedMs"] = double(elapsed.elapsed());
                    result["randomized"] = stress;
                    // A failed random operation may leave this generated test
                    // document dirty. Do not strand failure reporting in its
                    // close prompt while removing the temporary output.
                    QTimer discardPrompt;
                    QObject::connect(&discardPrompt, &QTimer::timeout, &discardPrompt, [] {
                        auto* prompt = qobject_cast<QMessageBox*>(QApplication::activeModalWidget());
                        if (prompt && prompt->windowTitle() == QStringLiteral("Unsaved PDF content"))
                            if (auto* discard = prompt->button(QMessageBox::Discard)) discard->click();
                    });
                    discardPrompt.start(20);
                    return fail(detail);
                };
                const QString originalControl = argValue(args, QStringLiteral("--redact-ui-control-query"));
                const auto controls = pdfredact::findText(source, originalControl, true, &redactError, 1);
                if (controls.isEmpty()) return randomFailure(QStringLiteral("Random history control text was not found"));
                const QPointF point = controls.first().rectPt.center();
                struct Revision { QString control; QByteArray savedHash; };
                QVector<Revision> revisions{{originalControl, hashFile(source)}, {updatedControl, {}},
                    {updatedControl, hashFile(output)}};
                int cursor = 2, edits = 0, undos = 0, redos = 0, saves = 0, qpdfChecks = 0, pdfjsChecks = 0;
                QJsonArray completed;
                RedactHistorySnapshot originalSnapshot;
                if (!readRedactHistorySnapshot(source, &originalSnapshot))
                    return randomFailure(QStringLiteral("Could not snapshot all original pages"));
                const auto saveAndCheck = [&] {
                    if (!runEditSteps(QJsonArray{QJsonObject{{"op", "save"}, {"inspectPath", output}}},
                                      &completed, &redactError)) return false;
                    ++saves;
                    const QByteArray hash = hashFile(output);
                    auto& revision = revisions[cursor];
                    if (hash.isEmpty() || (!revision.savedHash.isEmpty() && revision.savedHash != hash)) {
                        redactError = QStringLiteral("Saving a previously saved history revision changed its SHA");
                        return false;
                    }
                    revision.savedHash = hash;
                    const bool redacted = cursor >= 2;
                    const int characters = pdfredact::textCharsIn(output, hit.page, selection, &redactError);
                    if ((redacted ? characters != 0 : characters != sourceChars)
                        || pdfredact::findText(output, revision.control, true, &redactError, 1).isEmpty()) {
                        redactError = QStringLiteral("Saved random history text differs from the expected revision");
                        return false;
                    }
                    const auto qpdfCheck = verifyWithQpdf(output);
                    if (qpdfCheck.value("available").toBool()) {
                        if (!qpdfCheck.value("verified").toBool()) {
                            redactError = QStringLiteral("qpdf rejected a random history save");
                            return false;
                        }
                        ++qpdfChecks;
                    }
                    const auto pdfjsCheck = verifyWithPdfJs(output, hit.page, selectionQuery,
                        revision.control, !redacted);
                    if (pdfjsCheck.value("available").toBool()) {
                        if (!pdfjsCheck.value("verified").toBool()) {
                            redactError = QStringLiteral("PDF.js rejected a random history save");
                            return false;
                        }
                        ++pdfjsChecks;
                    }
                    return true;
                };
                for (int step = 0; step < 240; ++step) {
                    const int choice = random.bounded(10);
                    QString operation;
                    if (choice < 5 || (choice < 7 && cursor == 2)
                        || (choice == 7 && cursor + 1 == revisions.size())) {
                        operation = QStringLiteral("replaceSelectedText");
                        const QString text = updatedControl + QStringLiteral(" %1").arg(step, 3, 10, QLatin1Char('0'));
                        const QJsonArray steps{
                            QJsonObject{{"op", "selectTextAt"}, {"pointPdf", QJsonArray{point.x(), point.y()}}},
                            QJsonObject{{"op", operation}, {"text", text}}};
                        if (!runEditSteps(steps, &completed, &redactError)) return randomFailure(redactError);
                        revisions.resize(cursor + 1);
                        revisions.append({text, {}});
                        ++cursor;
                        ++edits;
                    } else if (choice < 8) {
                        operation = choice < 7 ? QStringLiteral("undo") : QStringLiteral("redo");
                        if (!runEditSteps(QJsonArray{QJsonObject{{"op", operation}}}, &completed, &redactError))
                            return randomFailure(redactError);
                        if (choice < 7) { --cursor; ++undos; }
                        else { ++cursor; ++redos; }
                    } else {
                        operation = QStringLiteral("save/reopen/check");
                        if (!saveAndCheck()) return randomFailure(redactError);
                    }
                    trace.append(QJsonObject{{"step", step}, {"op", operation}, {"historyCursor", cursor}});
                    if (hashFile(source) != revisions.first().savedHash)
                        return randomFailure(QStringLiteral("Random Save As history changed the source"));
                    if (elapsed.elapsed() > editTimeoutMs)
                        return randomFailure(QStringLiteral("Random Redact history exceeded its deadline"));
                }
                // Preserve the whole remaining branch, then undo through Redact
                // and the initial unsaved edit, including all Save boundaries.
                while (cursor + 1 < revisions.size()) {
                    if (!runEditSteps(QJsonArray{QJsonObject{{"op", "redo"}}}, &completed, &redactError))
                        return randomFailure(redactError);
                    ++cursor;
                }
                if (!saveAndCheck()) return randomFailure(redactError);
                const int historyDepth = cursor;
                const QByteArray savedHash = hashFile(output);
                RedactHistorySnapshot savedSnapshot;
                if (!readRedactHistorySnapshot(output, &savedSnapshot))
                    return randomFailure(QStringLiteral("Could not snapshot the saved random revision"));
                QJsonArray undoAll, redoAll;
                for (int i = 0; i < historyDepth; ++i) {
                    undoAll.append(QJsonObject{{"op", "undo"}});
                    redoAll.append(QJsonObject{{"op", "redo"}});
                }
                if (!runEditSteps(undoAll, &completed, &redactError)) return randomFailure(redactError);
                cursor = 0;
                if (!saveAndCheck()) return randomFailure(redactError);
                RedactHistorySnapshot undoneSnapshot;
                if (!readRedactHistorySnapshot(output, &undoneSnapshot))
                    return randomFailure(QStringLiteral("Could not reopen Undo-all output"));
                stress["undoAllRestoresOriginalSha"] = hashFile(output) == revisions.first().savedHash;
                stress["undoAllTextMatches"] = undoneSnapshot.text == originalSnapshot.text;
                stress["undoAllChangedPixels"] = double(changedRedactHistoryPixels(originalSnapshot, undoneSnapshot));
                if (!runEditSteps(redoAll, &completed, &redactError)) return randomFailure(redactError);
                cursor = historyDepth;
                if (!saveAndCheck()) return randomFailure(redactError);
                RedactHistorySnapshot redoneSnapshot;
                if (!readRedactHistorySnapshot(output, &redoneSnapshot))
                    return randomFailure(QStringLiteral("Could not reopen Redo-all output"));
                stress["redoAllRestoresSavedSha"] = hashFile(output) == savedHash;
                stress["redoAllTextMatches"] = redoneSnapshot.text == savedSnapshot.text;
                stress["redoAllChangedPixels"] = double(changedRedactHistoryPixels(savedSnapshot, redoneSnapshot));
                stress["steps"] = trace.size();
                stress["edits"] = edits;
                stress["undos"] = undos;
                stress["redos"] = redos;
                stress["saves"] = saves;
                stress["qpdfChecks"] = qpdfChecks;
                stress["pdfjsChecks"] = pdfjsChecks;
                stress["historyDepth"] = historyDepth;
                stress["pagesCompared"] = originalSnapshot.pages.size();
                stress["elapsedMs"] = double(elapsed.elapsed());
                stress["trace"] = trace;
                stress["ok"] = stress.value("undoAllRestoresOriginalSha").toBool()
                    && stress.value("undoAllTextMatches").toBool() && stress.value("undoAllChangedPixels").toInt(-1) == 0
                    && stress.value("redoAllRestoresSavedSha").toBool()
                    && stress.value("redoAllTextMatches").toBool() && stress.value("redoAllChangedPixels").toInt(-1) == 0;
                result["randomized"] = stress;
                if (!stress.value("ok").toBool()) return randomFailure(QStringLiteral("Random history did not restore exact SHA/text/pixels"));
            }

            // Save As keeps the live tab/history. Close that clean session and
            // reopen the saved bytes before checking the independent viewer.
            if (auto* tab = w->currentTabForProbe(); tab
                && QFileInfo(tab->originalPath).absoluteFilePath() == QFileInfo(output).absoluteFilePath()
                && QFileInfo(tab->doc->filePath()).absoluteFilePath() != QFileInfo(output).absoluteFilePath()) {
                bool closed = false;
                for (auto* tabs : w->findChildren<QTabWidget*>()) {
                    const int index = tabs->indexOf(tab->view);
                    if (tabs->tabsClosable() && index >= 0) {
                        closed = QMetaObject::invokeMethod(w, "onTabClose", Qt::DirectConnection, Q_ARG(int, index));
                        break;
                    }
                }
                if (!closed) return fail(QStringLiteral("Could not close the saved Edit PDF Pro session for reopen verification"));
                w->openFile(output);
            }
            QElapsedTimer reopenTimer;
            reopenTimer.start();
            bool reopened = false;
            while (reopenTimer.elapsed() < 60000) {
                auto* tab = w->currentTabForProbe();
                if (tab && QFileInfo(tab->originalPath).absoluteFilePath()
                        == QFileInfo(output).absoluteFilePath() && w->probePageCount() > 0) {
                    reopened = true;
                    break;
                }
                spin(50);
            }
            if (!reopened) return fail(QStringLiteral("MainWindow did not reopen the redacted copy"));

            const int outputChars = pdfredact::textCharsIn(output, hit.page, selection, &redactError);
            const QJsonObject pdftotext = verifyWithPdftotext(source, output, selectionQuery,
                argValue(args, QStringLiteral("--redact-ui-control-query")), hit.page, selection, imageOnly);
            const QString controlQuery = argValue(args, QStringLiteral("--redact-ui-control-query"));
            QJsonObject pdfjs = verifyWithPdfJs(output, hit.page, selectionQuery, controlQuery,
                pdftotext.value(QStringLiteral("outputContainsRemovedText")).toBool());
            const QJsonObject pdfjsRender = verifyWithPdfJsRender(source, output, hit.page,
                selectionQuery, controlQuery, appliedSelection,
                pdftotext.value(QStringLiteral("outputContainsRemovedText")).toBool(), imageOnly);
            pdfjs[QStringLiteral("render")] = pdfjsRender;
            QJsonObject imagePixels;
#ifndef TORREADER_NO_PDFIUM
            if (imageOnly) imagePixels = verifyRedactedImagePixels(source, output, hit.page, appliedSelection);
#endif
            if (imageOnly) result[QStringLiteral("imagePixels")] = imagePixels;
            const QImage after = pdfcmp::renderPage(output, hit.page, 110);
            const bool afterSaved = !after.isNull() && after.save(afterPng);
            const auto blackFraction = [](const QImage& image, const QRect& area) {
                if (area.isEmpty() || !image.rect().contains(area)) return 0.0;
                int black = 0;
                for (int y = area.top(); y <= area.bottom(); ++y)
                    for (int x = area.left(); x <= area.right(); ++x) {
                        const QColor pixel = image.pixelColor(x, y);
                        if (pixel.red() < 25 && pixel.green() < 25 && pixel.blue() < 25) ++black;
                    }
                return double(black) / (double(area.width()) * area.height());
            };
            const QRect interior = redactui::pageRectToCanvas(selection, rendered.size(), geometry)
                .toAlignedRect().adjusted(3, 3, -3, -3);
            const double blackAfter = blackFraction(after, interior);
            result[QStringLiteral("blackRegionFraction")] = blackAfter;
            result[QStringLiteral("blackRegionVerified")] = blackAfter >= 0.95
                && blackFraction(rendered, interior) < 0.5;
#ifndef TORREADER_NO_PDFIUM
            if (auto* view = w->continuousViewForProbe()) {
                w->probeSetPage(hit.page);
                const QRectF display = redactui::pageRectToCanvas(selection, geometry.displaySizePt, geometry);
                view->centerContentEditPoint(hit.page, display.center());
                QElapsedTimer paintTimer;
                paintTimer.start();
                qint64 lastReadinessSampleMs = -1000;
                QJsonArray viewportReadinessSamples;
                while (paintTimer.elapsed() < 15000) {
                    // Opening the copy can finish its layout/scroll restoration
                    // after the initial centering request.
                    view->centerContentEditPoint(hit.page, display.center());
                    spin(50);
                    auto* tab = w->currentTabForProbe();
                    const bool hasRenderer = tab && tab->renderer;
                    const bool pageRenderActive = hasRenderer
                        && tab->renderer->isContinuousPageActive(hit.page);
                    const bool hasAcceptedImage = view->hasPageImage(hit.page);
                    const bool viewRenderPending = view->renderPending();
                    if (paintTimer.elapsed() - lastReadinessSampleMs >= 1000) {
                        QJsonObject sample = view->probeStartupState(hit.page);
                        sample[QStringLiteral("elapsedMs")] = paintTimer.elapsed();
                        sample[QStringLiteral("pageRenderActive")] = pageRenderActive;
                        sample[QStringLiteral("viewRenderPending")] = viewRenderPending;
                        viewportReadinessSamples.append(sample);
                        lastReadinessSampleMs = paintTimer.elapsed();
                    }
                    // A reopened continuous view may start a neighbor render as soon
                    // as the primary page is accepted.  The viewport assertion is
                    // page-local: waiting for every renderer pool here makes a ready
                    // page fail merely because an adjacent page is still rendering.
                    if (!hasRenderer || !redactui::viewportReadyForPage(
                            pageRenderActive, hasAcceptedImage, viewRenderPending)) continue;
                    const auto viewportImage = view->viewport()->grab().toImage();
                    const double dpr = viewportImage.devicePixelRatio();
                    QTransform pixels;
                    pixels.scale(dpr, dpr);
                    const QRect viewportRegion = (view->contentEditTransform(hit.page) * pixels)
                        .mapRect(display).toAlignedRect().adjusted(2, 2, -2, -2);
                    result[QStringLiteral("reopenedViewportRegionPx")] = QJsonArray{
                        viewportRegion.x(), viewportRegion.y(), viewportRegion.width(), viewportRegion.height()};
                    result[QStringLiteral("reopenedViewportSizePx")] = QJsonArray{
                        viewportImage.width(), viewportImage.height()};
                    const double blackInView = blackFraction(viewportImage, viewportRegion);
                    result[QStringLiteral("reopenedViewportBlackFraction")] = blackInView;
                    if (blackInView >= 0.95) {
                        result[QStringLiteral("reopenedViewportVerified")] = true;
                        break;
                    }
                }
                if (!result.value(QStringLiteral("reopenedViewportVerified")).toBool()) {
                    result[QStringLiteral("reopenedViewportFailureState")] = view->probeStartupState(hit.page);
                    result[QStringLiteral("reopenedViewportReadinessSamples")] = viewportReadinessSamples;
                }
            }
#endif
            const QByteArray sourceAfter = hashFile(source);
            const QByteArray outputHash = hashFile(output);
            result[QStringLiteral("output")] = output;
            result[QStringLiteral("outputSha256")] = QString::fromLatin1(outputHash);
            result[QStringLiteral("outputBytes")] = QFileInfo(output).size();
            result[QStringLiteral("outputCharsInSelection")] = outputChars;
            result[QStringLiteral("pdftotext")] = pdftotext;
            const QJsonObject qpdf = verifyWithQpdf(output);
            result[QStringLiteral("qpdf")] = qpdf;
            result[QStringLiteral("pdfjs")] = pdfjs;
            result[QStringLiteral("sourceSha256After")] = QString::fromLatin1(sourceAfter);
            result[QStringLiteral("sourceUnchanged")] = sourceAfter == result.value(QStringLiteral("sourceSha256Before")).toString().toLatin1();
            result[QStringLiteral("reopenedByMainWindow")] = reopened;
            result[QStringLiteral("beforeCapture")] = QFileInfo::exists(beforePng) ? beforePng : QString();
            result[QStringLiteral("selectedCapture")] = QFileInfo::exists(selectedPng) ? selectedPng : QString();
            result[QStringLiteral("afterCapture")] = afterSaved ? afterPng : QString();
            result[QStringLiteral("outputRemovedAfterVerification")] = removeOutput();
            signaturePrompt.stop();
            if (checkSignature) {
                result[QStringLiteral("reopenedSignatureWarningCount")] = signatureWarnings.size();
                result[QStringLiteral("reopenedSignatureWarningsVisibleMax")] = signatureVisibleMax;
                if (signatureWarnings.size() > 1 || signatureVisibleMax > 1)
                    return fail(QStringLiteral("Reopening the redacted PDF must not repeat its signature warning"));
            }
            result[QStringLiteral("ok")] = reopened && outputChars == 0
                && pdftotext.value(QStringLiteral("verified")).toBool()
                && result.value(QStringLiteral("editModeEnabled")).toBool()
                && result.value(QStringLiteral("redactToolInvoked")).toBool()
                && result.value(QStringLiteral("applyConfirmed")).toBool()
                && result.value(QStringLiteral("saveAsAccepted")).toBool()
                && result.value(QStringLiteral("blackRegionVerified")).toBool()
                && result.value(QStringLiteral("reopenedViewportVerified")).toBool()
                && result.value(QStringLiteral("selectionVisibleInCapture")).toBool()
                && result.value(QStringLiteral("undoLastRestoredCanvas")).toBool()
                && result.value(QStringLiteral("clearAllRestoredCanvas")).toBool()
                && (!checkSourceSave || (result.value(QStringLiteral("sourceSaveAttempted")).toBool()
                    && result.value(QStringLiteral("sourceOverwriteRejected")).toBool()
                    && result.value(QStringLiteral("sourceSaveSelectionPreserved")).toBool()))
                && (!checkSession || (result.value(QStringLiteral("sessionDirtyBeforeRedact")).toBool()
                    && result.value(QStringLiteral("sessionSourceUnchangedBeforeSave")).toBool()
                    && result.value(QStringLiteral("sessionUnsavedTextPreserved")).toBool()
                    && result.value(QStringLiteral("sessionUndoAfterSave")).toBool()
                    && result.value(QStringLiteral("sessionUndoAllRestoresOriginalSha")).toBool()
                    && result.value(QStringLiteral("sessionRedoRestoresSavedSha")).toBool()))
                && (!qpdf.value(QStringLiteral("available")).toBool()
                    || qpdf.value(QStringLiteral("verified")).toBool())
                && (!pdfjs.value(QStringLiteral("available")).toBool()
                    || pdfjs.value(QStringLiteral("verified")).toBool())
                && (!pdfjsRender.value(QStringLiteral("available")).toBool()
                    || pdfjsRender.value(QStringLiteral("verified")).toBool())
                && (!imageOnly || (pdfjsRender.value(QStringLiteral("verified")).toBool()
                    && imagePixels.value(QStringLiteral("verified")).toBool()))
                && result.value(QStringLiteral("sourceUnchanged")).toBool()
                && afterSaved && result.value(QStringLiteral("outputRemovedAfterVerification")).toBool();
            if (!result.value(QStringLiteral("ok")).toBool()) {
                QString error = pdftotext.value(QStringLiteral("error")).toString();
                if (error.isEmpty() && qpdf.value(QStringLiteral("available")).toBool()
                    && !qpdf.value(QStringLiteral("verified")).toBool())
                    error = qpdf.value(QStringLiteral("error")).toString();
                if (error.isEmpty() && pdfjs.value(QStringLiteral("available")).toBool()
                    && !pdfjs.value(QStringLiteral("verified")).toBool())
                    error = pdfjs.value(QStringLiteral("error")).toString();
                if (error.isEmpty() && pdfjsRender.value(QStringLiteral("available")).toBool()
                    && !pdfjsRender.value(QStringLiteral("verified")).toBool())
                    error = pdfjsRender.value(QStringLiteral("error")).toString();
                if (error.isEmpty() && imageOnly && !imagePixels.value(QStringLiteral("verified")).toBool())
                    error = imagePixels.value(QStringLiteral("error")).toString();
                result[QStringLiteral("error")] = error.isEmpty()
                    ? (redactError.isEmpty() ? QStringLiteral("Redact verification failed") : redactError)
                    : error;
            }
            emitJson(result, outPath);
            return result.value(QStringLiteral("ok")).toBool() ? 0 : 3;
        }

        if(editE18){
            QString error;
            bool ok=false;
#ifndef TORREADER_NO_PDFIUM
            using namespace tr::edit;
            auto* controller=w->findChild<QObject*>(QStringLiteral("contentEditController"));
            if(!controller)error=QStringLiteral("E18 requires the explicitly enabled EditGate and installed module");
            else {
                QLibrary module(QDir(QCoreApplication::applicationDirPath()).filePath(QStringLiteral("tr_edit_module")));
                module.setLoadHints(QLibrary::ResolveAllSymbolsHint|QLibrary::PreventUnloadHint);
                using Record=bool (*)(QMainWindow*,QObject*,const L3E18Options*,const L3E18Bindings*,QString*);
                const auto record=reinterpret_cast<Record>(module.resolve(editFix?"tr_edit_fix_evidence":drawingDemo?"tr_edit_record_drawing_demo":"tr_edit_record_l3_e18"));
                if(!record)error=module.errorString();
                else {
                    L3E18Options options;
                    options.source=openPath;
                    options.timeoutMs=editTimeoutMs;
                    options.directory=argValue(args,editFix?QStringLiteral("--edit-fix-evidence"):drawingDemo?QStringLiteral("--edit-drawing-demo"):QStringLiteral("--edit-e18"));
                    options.checks=argValue(args,QStringLiteral("--edit-fix-checks"));
                    options.continuous=editFixContinuous;
                    if(drawingDemo){options.page=0;options.dwellMs=1500;}
                    bool pageOk=false;
                    const int page=argValue(args,QStringLiteral("--edit-e18-page")).toInt(&pageOk);
                    if(pageOk)options.page=page-1;
                    L3E18Bindings bindings;
                    bindings.open=[w](const QString& path){w->openFile(path);spin(1800);};
                    bindings.activateDocument=[w](quint64 documentId){
                        for(int ordinal=0;ordinal<w->probeOpenDocCount();++ordinal){
                            w->probeActivateTab(ordinal);
                            auto* tab=w->currentTabForProbe();
                            if(tab && tab->serial==documentId)return true;
                        }
                        return false;
                    };
                    bindings.focusView=[w,timeoutMs=options.timeoutMs](bool continuous,int page,const QPointF& point,double zoomPercent){
                        QElapsedTimer render;render.start();
                        w->probeSetView(continuous,zoomPercent,page+1,point.x(),point.y());
                        bool complete=false;
                        while(auto* tab=w->currentTabForProbe()){
                            if(!tab->view || render.elapsed()>timeoutMs)break;
                            if(continuous && w->continuousViewForProbe()
                                ? w->continuousViewForProbe()->hasPageImage(page)
                                : tab->view->hasImage() || !tab->view->renderVectorThumbnail(0.1).isNull()){
                                complete=true;break;
                            }
                            spin(100);
                        }
                        qInfo().noquote()<<"[edit-focus] page="<<page+1<<"continuous="<<continuous
                            <<"timeoutMs="<<timeoutMs<<"elapsedMs="<<render.elapsed()<<"complete="<<complete;
                        if(!complete)return false;
                        w->probeSetView(continuous,zoomPercent,page+1,point.x(),point.y());
                        spin(700);
                        return w->probeCurrentPage()==page;
                    };
                    bindings.focus=[focus=bindings.focusView,editFixContinuous](int page,const QPointF& point,double zoomPercent){
                        return focus(editFixContinuous,page,point,zoomPercent);
                    };
                    bindings.current=[w]{
                        SelectionViewState state;
                        auto* tab=w->currentTabForProbe();
                        if(!tab || !tab->doc || !tab->doc->isOpen() || !tab->view)return state;
                        state.documentId=tab->serial;
                        state.documentLifetime=tab->view;
                        state.path=tab->doc->filePath();
                        state.revision=quint64(QFileInfo(state.path).lastModified().toMSecsSinceEpoch());
                        if(w->probeIsFastMode() && w->continuousViewForProbe()){
                            auto* view=w->continuousViewForProbe();
                            state.viewport=view->viewport();state.page=view->currentPage();
                            if(view->contentEditPageVisible(tab->currentPage))state.page=tab->currentPage;
                            state.displayToWidget=view->contentEditTransform(state.page);
                            state.toolCompatible=true;
                        }else{
                            state.viewport=tab->view;
                            state.page=tab->view->currentPage();
                            const auto origin=tab->view->pdfToWidget({0,0});
                            const double zoom=tab->view->zoom();
                            state.displayToWidget=QTransform(zoom,0,0,zoom,origin.x(),origin.y());
                            state.toolCompatible=tab->view->tool()==PdfGpuView::ViewTool::Pan;
                        }
                        return state;
                    };
                    bindings.capture=[w]{return grabWindow(w);};
                    bindings.idle=[w]{auto* tab=w->currentTabForProbe();
                        if(!tab || !tab->view || !tab->renderer || !tab->renderer->waitIdle(0))return false;
                        if(!w->probeIsFastMode())return !tab->view->renderPending();
                        auto* view=w->continuousViewForProbe();
                        return view && view->hasPageImage(tab->currentPage)
                            && !view->renderPending()
                            && !tab->renderer->isContinuousPageActive(tab->currentPage);
                    };
                    QFile referenceFont(QStringLiteral(":/brand/fonts/BeVietnamPro-400.ttf"));
                    if(referenceFont.open(QIODevice::ReadOnly))bindings.referenceFont=referenceFont.readAll();
                    bindings.library={&PdfDocument::libAddRef,&PdfDocument::libRelease,&PdfDocument::pdfiumGlobalMutex()};
                    ok=record(w,controller,&options,&bindings,&error);
                }
            }
#else
            error=QStringLiteral("E18 requires a PDFium build");
#endif
            emitJson(QJsonObject{{QStringLiteral("ok"),ok},{QStringLiteral("error"),error},
                                 {QStringLiteral("physicalInputUsed"),false}},outPath);
            std::fflush(stdout);
            std::fflush(stderr);
            return ok?0:3;
        }

        if(editUi) {
            QJsonObject result{{"ok",false},{"physicalInputUsed",false},{"reviewStatus","Awaiting CEO visual review"}};
            const auto fail=[&](const QString& error){result["error"]=error;emitJson(result,outPath);throw EditEvidenceFailure{};};
            const QDir directory(argValue(args,QStringLiteral("--edit-ui-evidence")));
            if(!directory.exists() || openPath.isEmpty())fail("An existing evidence directory and --open PDF are required");
            const auto hashFile=[](const QString& path){
                QFile file(path);if(!file.open(QIODevice::ReadOnly))return QByteArray();
                QCryptographicHash hash(QCryptographicHash::Sha256);
                return hash.addData(&file)?hash.result().toHex():QByteArray();
            };
            auto* bar=w->findChild<QToolBar*>("contentEditToolbar");
            auto* toggle=w->findChild<QAction*>("contentEditEntry");
            if(!bar || !toggle)fail("Toolbar evidence requires the explicitly enabled EditGate and installed module");
            const auto sourceHash=hashFile(openPath);
            if(sourceHash.isEmpty())fail("Cannot hash the source PDF");
            w->openFile(openPath);spin(3000);toggle->setChecked(true);
            QElapsedTimer ready;ready.start();
            while(w->property("contentEditStatus").toString()!="ready" && ready.elapsed()<60000)spin(100);
            if(w->property("contentEditStatus").toString()!="ready")fail("The app's Edit toolbar did not become ready");
            QString documentTab;
            for(auto* tabs:w->findChildren<QTabBar*>())for(int i=0;i<tabs->count();++i)
                if(tabs->tabText(i).contains(QFileInfo(openPath).fileName()))documentTab=tabs->tabText(i);
            if(documentTab.isEmpty())fail("The PDF tab does not preserve the Unicode source filename");
            result["documentTabText"]=documentTab;
            BrandTheme::applyToApp(BrandTheme::Mode::Light);spin(300);
            QJsonArray captures;
            const auto rectJson=[](const QRect& r){return QJsonArray{r.x(),r.y(),r.width(),r.height()};};
            for(int targetWidth:{1296,1920}) {
                w->resize(targetWidth,800);spin(500);
                if(w->width()!=targetWidth || bar->height()!=42)fail("Unexpected toolbar/window dimensions");
                QJsonArray controls;QVector<QRect> occupied;
                for(auto* action:bar->actions()) {
                    auto* widget=bar->widgetForAction(action);
                    if(!action->isVisible() || !widget || !widget->isVisible())continue;
                    const auto bounds=QRect(widget->mapTo(bar,QPoint()),widget->size());
                    if(!bar->rect().contains(bounds))fail("Clipped Edit toolbar control: "+action->text());
                    for(const auto& previous:occupied)if(previous.intersects(bounds))fail("Overlapping Edit toolbar controls");
                    occupied.append(bounds);
                    QJsonObject control{{"name",action->objectName()},{"text",action->text()},
                        {"separator",action->isSeparator()},{"enabled",action->isEnabled()},{"rect",rectJson(bounds)}};
                    if(auto* button=qobject_cast<QToolButton*>(widget)) {
                        if(button->icon().isNull() || button->toolButtonStyle()!=Qt::ToolButtonIconOnly
                            || button->toolTip().isEmpty() || button->accessibleName().isEmpty())
                            fail("Missing icon, tooltip or accessible name: "+action->text());
                        control["brandIcon"]=action->property("brandIcon").toString();
                        control["tooltip"]=button->toolTip();control["accessibleName"]=button->accessibleName();
                    }
                    controls.append(control);
                }
                auto* overflow=w->findChild<QAction*>("contentEditOverflow");
                if(!overflow || overflow->isVisible()!=(targetWidth==1296))fail("Unexpected Edit overflow state");
                for(const auto* name:{"contentEditFilterProperties","contentEditChangeProperties","contentEditTransform","contentEditSaveCopy"}) {
                    auto* action=w->findChild<QAction*>(name);
                    if(!action || bar->actions().contains(action)!=(targetWidth==1920)
                        || (targetWidth==1296 && !overflow->menu()->actions().contains(action)))fail("A trailing group is missing from its toolbar/menu location");
                }
                if(auto* progress=w->findChild<QProgressBar*>("contentEditProgress");progress && progress->isVisible())
                    fail("The idle Edit progress bar is visible");
                const auto image=grabWindow(w);
                const double sx=double(image.width())/w->width(),sy=double(image.height())/w->height();
                const auto origin=bar->mapTo(w,QPoint());
                const auto toolbarImage=image.copy(QRect(qRound(origin.x()*sx),qRound(origin.y()*sy),
                    qRound(bar->width()*sx),qRound(bar->height()*sy)));
                const auto toolbarName=QString("edit-toolbar-%1.png").arg(targetWidth);
                const auto windowName=QString("edit-window-%1.png").arg(targetWidth);
                if(QFile::exists(directory.filePath(toolbarName)) || QFile::exists(directory.filePath(windowName)))fail("Refusing to overwrite existing toolbar evidence");
                if(image.isNull() || toolbarImage.isNull() || !image.save(directory.filePath(windowName))
                    || !toolbarImage.save(directory.filePath(toolbarName)))fail("Cannot save toolbar evidence PNGs");
                captures.append(QJsonObject{{"windowWidth",targetWidth},{"windowSize",QJsonArray{image.width(),image.height()}},
                    {"toolbarRect",rectJson(bar->geometry())},{"toolbarImage",toolbarName},{"windowImage",windowName},
                    {"toolbarSha256",QString::fromLatin1(hashFile(directory.filePath(toolbarName)))},
                    {"windowSha256",QString::fromLatin1(hashFile(directory.filePath(windowName)))},
                    {"overflowVisible",overflow->isVisible()},{"controls",controls}});
            }
            const auto finalHash=hashFile(openPath);
            if(finalHash!=sourceHash)fail("The source PDF hash changed during toolbar evidence capture");
            result["ok"]=true;result["captures"]=captures;
            result["source"]=openPath;result["sourceSha256Before"]=QString::fromLatin1(sourceHash);
            result["sourceSha256After"]=QString::fromLatin1(finalHash);
            result["theme"]=BrandTheme::modeName(BrandTheme::mode());
            result["inputMethod"]="Qt QAction only; offscreen window, no OS input or clipboard commands";
            emitJson(result,outPath);return 0;
        }

        if (!openPath.isEmpty()) {
            w->openFile(openPath);
            spin(3000);
        }

        spin(waitMs);

        if (args.contains(QStringLiteral("--ui-dump"))) {
            if (args.contains(QStringLiteral("--ui-shot"))) {
                const QString pngPath = argValue(args, QStringLiteral("--ui-shot"));
                int shotCode = 3;
                const QJsonObject shot = doShot(w, pngPath, shotMethod, shotCode);
                emitJson(shot, outPath.isEmpty()
                                    ? QString()
                                    : outPath + QStringLiteral(".shot.json"));
            }
            emitJson(dumpAll(w), outPath);
            std::fflush(stdout);
            std::fflush(stderr);
            std::_Exit(0);
        }

        if (args.contains(QStringLiteral("--ui-navpane-cycles"))) {
            bool countOk = false;
            const int requestedCycles = argValue(args, QStringLiteral("--ui-navpane-cycles")).toInt(&countOk);
            QObject* target = findTarget(w, QStringLiteral("view.navpane"));
            auto* action = qobject_cast<QAction*>(target);
            if (!countOk || requestedCycles < 1 || requestedCycles > 1000 || !action || !action->isCheckable()) {
                emitJson(QJsonObject{{QStringLiteral("ok"), false},
                    {QStringLiteral("error"), QStringLiteral("Invalid cycle count or Navigation Pane action is unavailable")}}, outPath);
                std::fflush(stdout);
                std::fflush(stderr);
                std::_Exit(3);
            }

            QJsonArray cycles;
            QJsonArray failures;
            int cyclesPassed = 0;
            for (int i = 1; i <= requestedCycles; ++i) {
                if (action->isChecked()) action->trigger();
                if (action->isChecked()) {
                    failures.append(QStringLiteral("cycle %1 could not close the pane before reopening").arg(i));
                    cycles.append(QJsonObject{{QStringLiteral("cycle"), i}, {QStringLiteral("passed"), false}});
                    continue;
                }
                action->trigger();
                spin(10);
                const QJsonObject opened = navigationPaneState(w);
                const bool openedOk = action->isChecked()
                    && opened.value(QStringLiteral("visible")).toBool()
                    && opened.value(QStringLiteral("width")).toInt() >= 180
                    && opened.value(QStringLiteral("savedWidth")).toInt() == 260;
                action->trigger();
                spin(10);
                const QJsonObject closed = navigationPaneState(w);
                const bool closedOk = !action->isChecked()
                    && !closed.value(QStringLiteral("visible")).toBool();
                const bool passed = openedOk && closedOk;
                if (passed) {
                    ++cyclesPassed;
                } else {
                    failures.append(QStringLiteral("cycle %1: opened=%2, width=%3, saved=%4, closedVisible=%5")
                        .arg(i).arg(openedOk).arg(opened.value(QStringLiteral("width")).toInt())
                        .arg(opened.value(QStringLiteral("savedWidth")).toInt())
                        .arg(closed.value(QStringLiteral("visible")).toBool()));
                }
                cycles.append(QJsonObject{
                    {QStringLiteral("cycle"), i},
                    {QStringLiteral("openedVisible"), opened.value(QStringLiteral("visible"))},
                    {QStringLiteral("openedWidth"), opened.value(QStringLiteral("width"))},
                    {QStringLiteral("savedWidth"), opened.value(QStringLiteral("savedWidth"))},
                    {QStringLiteral("closedVisible"), closed.value(QStringLiteral("visible"))},
                    {QStringLiteral("passed"), passed}});
            }
            const bool ok = cyclesPassed == requestedCycles && failures.isEmpty();
            emitJson(QJsonObject{
                {QStringLiteral("ok"), ok},
                {QStringLiteral("cyclesRequested"), requestedCycles},
                {QStringLiteral("cyclesPassed"), cyclesPassed},
                {QStringLiteral("cycles"), cycles},
                {QStringLiteral("navigationPaneAfterFinalClose"), navigationPaneState(w)},
                {QStringLiteral("failures"), failures},
                {QStringLiteral("loi19Accepted"), ok},
                {QStringLiteral("h4Accepted"), false}}, outPath);
            std::fflush(stdout);
            std::fflush(stderr);
            std::_Exit(ok ? 0 : 3);
        }

        // U3 (Sol37 v2): xuat ban do ky vieng (TrCmd) nhanh, khong can tai lieu,
        // de harness quet UIA tren Windows join theo ten va cham cac truong
        // expected/tooltip/checked/focus. Cu phap: TorReader --uia-map out.json
        if (args.contains(QStringLiteral("--uia-map"))) {
            QJsonObject root;
            root[QStringLiteral("schema")] = 1;
            root[QStringLiteral("app")] = QStringLiteral("TorReader PDF");
            root[QStringLiteral("version")] = QCoreApplication::applicationVersion();
            root[QStringLiteral("expected")] = expectedMap(w);
            emitJson(root, argValue(args, QStringLiteral("--uia-map")));
            std::fflush(stdout);
            std::fflush(stderr);
            std::_Exit(0);
        }

        if (args.contains(QStringLiteral("--merge-shot"))) {
            const QString pngPath = argValue(args, QStringLiteral("--merge-shot"));
            w->probeMergeShot(pngPath, !args.contains(QStringLiteral("--merge-empty")));
            QJsonObject o;
            o[QStringLiteral("ok")] = true;
            o[QStringLiteral("png")] = pngPath;
            emitJson(o, outPath.isEmpty() ? QString() : outPath + QStringLiteral(".merge.json"));
            std::_Exit(0);
        }

        if (args.contains(QStringLiteral("--ui-click"))) {
            const QString name = argValue(args, QStringLiteral("--ui-click"));
            QObject* target = findTarget(w, name);
            if (!target) {
                QJsonObject o;
                o[QStringLiteral("ok")] = false;
                o[QStringLiteral("loi")] = QStringLiteral("khong tim thay control");
                emitJson(o, outPath);
                std::fflush(stdout);
                std::fflush(stderr);
                std::_Exit(3);
            }

            bool disabled = false;
            if (QWidget* qw = qobject_cast<QWidget*>(target))
                disabled = !qw->isEnabled();
            else if (QAction* qa = qobject_cast<QAction*>(target))
                disabled = !qa->isEnabled();
            if (disabled) {
                QJsonObject o;
                o[QStringLiteral("ok")] = false;
                o[QStringLiteral("loi")] = QStringLiteral("control dang bi vo hieu");
                emitJson(o, outPath);
                std::fflush(stdout);
                std::fflush(stderr);
                std::_Exit(4);
            }

            const bool isAction = (qobject_cast<QAction*>(target) != nullptr);
            const bool isButton = (qobject_cast<QAbstractButton*>(target) != nullptr);
            if (!isAction && !isButton) {
                QJsonObject o;
                o[QStringLiteral("ok")] = false;
                o[QStringLiteral("loi")] = QStringLiteral("khong bam duoc");
                emitJson(o, outPath);
                std::fflush(stdout);
                std::fflush(stderr);
                std::_Exit(3);
            }

            const QMap<QString, QString> before = snapshotState(w);
            bool fired = false;
            QString dialogCls, dialogTitle, dialogShot;
            {
                ModalGuard guard;
                if (isAction) {
                    QAction* a = qobject_cast<QAction*>(target);
                    a->trigger();
                } else {
                    QAbstractButton* b = qobject_cast<QAbstractButton*>(target);
                    b->click();
                }
                spin(600);
                fired = guard.fired();
                dialogCls = guard.cls();
                dialogTitle = guard.title();
                dialogShot = guard.shot();
            }
            const QJsonArray changed = diffState(before, snapshotState(w));

            QJsonObject o;
            o[QStringLiteral("ok")] = true;
            o[QStringLiteral("target")] = name;
            o[QStringLiteral("kind")] = isAction ? QStringLiteral("action")
                                                 : QStringLiteral("button");
            o[QStringLiteral("cmd")] = target->property("cmdId").toString();
            o[QStringLiteral("reaction")] = fired ? QStringLiteral("dialog")
                : (!changed.isEmpty() ? QStringLiteral("state") : QStringLiteral("none"));
            if (fired) {
                QJsonObject d;
                d[QStringLiteral("class")] = dialogCls;
                d[QStringLiteral("title")] = dialogTitle;
                if (!dialogShot.isEmpty())
                    d[QStringLiteral("shot")] = dialogShot;
                o[QStringLiteral("dialog")] = d;
            } else {
                o[QStringLiteral("dialog")] = QJsonValue(QJsonValue::Null);
            }
            o[QStringLiteral("changed")] = changed;
            if (name == QStringLiteral("view.navpane")) {
                o[QStringLiteral("navigationPane")] = navigationPaneState(w);
            }
            emitJson(o, outPath);
            std::fflush(stdout);
            std::fflush(stderr);
            std::_Exit(0);
        }

        if (args.contains(QStringLiteral("--run"))) {
            const QString id = argValue(args, QStringLiteral("--run"));

            QString argsJson;
            for (int i = 0; i < args.size(); ++i) {
                const QString& s = args.at(i);
                if (s == QStringLiteral("--run")) {
                    if (i + 2 < args.size()) {
                        const QString cand = args.at(i + 2);
                        if (!cand.startsWith(QStringLiteral("--"))) argsJson = cand;
                    }
                    break;
                }
                if (s.startsWith(QStringLiteral("--run="))) {
                    if (i + 1 < args.size()) {
                        const QString cand = args.at(i + 1);
                        if (!cand.startsWith(QStringLiteral("--"))) argsJson = cand;
                    }
                    break;
                }
            }

            QJsonValue parsedArgs;
            bool hasArgs = false;
            if (!argsJson.isEmpty()) {
                QJsonParseError err;
                const QJsonDocument doc =
                    QJsonDocument::fromJson(argsJson.toUtf8(), &err);
                if (err.error == QJsonParseError::NoError && !doc.isNull()) {
                    if (doc.isObject()) {
                        parsedArgs = doc.object();
                        hasArgs = true;
                    } else if (doc.isArray()) {
                        parsedArgs = doc.array();
                        hasArgs = true;
                    }
                }
            }

            const QMap<QString, QString> before = snapshotState(w);
            bool fired = false;
            QString dialogCls, dialogTitle, dialogShot;
            QJsonObject r;
            {
                ModalGuard guard;
                r = TrCmd::run(id);
                spin(600);
                fired = guard.fired();
                dialogCls = guard.cls();
                dialogTitle = guard.title();
                dialogShot = guard.shot();
            }
            const QJsonArray changed = diffState(before, snapshotState(w));

            r[QStringLiteral("reaction")] = fired ? QStringLiteral("dialog")
                : (!changed.isEmpty() ? QStringLiteral("state") : QStringLiteral("none"));
            if (fired) {
                QJsonObject d;
                d[QStringLiteral("class")] = dialogCls;
                d[QStringLiteral("title")] = dialogTitle;
                if (!dialogShot.isEmpty())
                    d[QStringLiteral("shot")] = dialogShot;
                r[QStringLiteral("dialog")] = d;
            } else {
                r[QStringLiteral("dialog")] = QJsonValue(QJsonValue::Null);
            }
            r[QStringLiteral("changed")] = changed;
            if (hasArgs) r[QStringLiteral("args")] = parsedArgs;

            emitJson(r, outPath);
            std::fflush(stdout);
            std::fflush(stderr);
            const bool ok = r.value(QStringLiteral("ok")).toBool(false);
            std::_Exit(ok ? 0 : 3);
        }

        if (args.contains(QStringLiteral("--ui-shot"))) {
            const QString pngPath = argValue(args, QStringLiteral("--ui-shot"));
            int shotCode = 3;
            const QJsonObject o = doShot(w, pngPath, shotMethod, shotCode);
            emitJson(o, outPath);
            std::fflush(stdout);
            std::fflush(stderr);
            std::_Exit(shotCode);
        }

        return 0;
    } catch (const EditEvidenceFailure&) {
        return 3;
    } catch (...) {
        QJsonObject o;
        o[QStringLiteral("ok")] = false;
        o[QStringLiteral("loi")] = QStringLiteral("ngoai le");
        const QByteArray ba = QJsonDocument(o).toJson(QJsonDocument::Compact);
        std::fwrite(ba.constData(), 1, static_cast<size_t>(ba.size()), stdout);
        std::fputc('\n', stdout);
        std::fflush(stdout);
        std::fflush(stderr);
        std::_Exit(3);
    }
}

}  // namespace UiAutomation
