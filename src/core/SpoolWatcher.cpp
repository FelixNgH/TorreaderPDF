#include "SpoolWatcher.h"
#include "VirtualPrinter.h"

#include <QDateTime>
#include <QDir>
#include <QFile>
#include <QFileInfo>
#include <QFileSystemWatcher>
#include <QRegularExpression>
#include <QDebug>

#include <exception>
#include <qpdf/QPDF.hh>
#include <qpdf/QPDFObjectHandle.hh>

namespace {

// Tên tệp an toàn: bỏ ký tự cấm của Windows, gộp khoảng trắng, cắt 80 ký tự.
QString safeStem(const QString& raw) {
    QString s = raw;
    s.replace(QRegularExpression(QStringLiteral("[\\\\/:*?\"<>|\\r\\n\\t]")), QStringLiteral(" "));
    s.replace(QRegularExpression(QStringLiteral("\\s+")), QStringLiteral(" "));
    s = s.trimmed();
    while (s.endsWith(QLatin1Char('.'))) s.chop(1);
    if (s.size() > 80) s = s.left(80).trimmed();
    if (s.isEmpty()) s = QStringLiteral("Print");
    return s;
}

}  // namespace

SpoolWatcher::SpoolWatcher(QObject* parent) : QObject(parent) {}

SpoolWatcher::~SpoolWatcher() { stop(); }

void SpoolWatcher::start() {
    if (m_on) return;
    QDir().mkpath(vprint::spoolDir());
    if (!m_fsw) {
        m_fsw = new QFileSystemWatcher(this);
        connect(m_fsw, &QFileSystemWatcher::directoryChanged, this, [this] { poll(); });
    }
    if (!m_fsw->directories().contains(vprint::spoolDir()))
        m_fsw->addPath(vprint::spoolDir());
    if (!m_timer) {
        m_timer = new QTimer(this);
        m_timer->setInterval(600);
        connect(m_timer, &QTimer::timeout, this, &SpoolWatcher::poll);
    }
    m_timer->start();
    m_on = true;
    qInfo().noquote() << "[printer] watching spool" << vprint::spoolDir();
}

void SpoolWatcher::stop() {
    if (m_timer) m_timer->stop();
    if (m_fsw && !m_fsw->directories().isEmpty())
        m_fsw->removePaths(m_fsw->directories());
    m_on = false;
}

QString SpoolWatcher::titleOf(const QString& pdfPath) {
    try {
        QPDF pdf;
        pdf.setSuppressWarnings(true);
        const QByteArray p = pdfPath.toUtf8();
        pdf.processFile(p.constData());
        QPDFObjectHandle info = pdf.getTrailer().getKey("/Info");
        if (info.isDictionary()) {
            QPDFObjectHandle t = info.getKey("/Title");
            if (t.isString()) {
                const QString s = QString::fromStdString(t.getUTF8Value()).trimmed();
                if (!s.isEmpty()) return s;
            }
        }
    } catch (const std::exception&) {
    }
    return QString();
}

void SpoolWatcher::poll() {
    if (!m_on) return;
    const QString in = vprint::inboxPath();
    const QFileInfo fi(in);
    if (!fi.exists() || fi.size() <= 0) {
        m_lastSize = -1;
        m_lastMtime = 0;
        m_stableTicks = 0;
        m_tries = 0;
        return;
    }
    const qint64 sz = fi.size();
    const qint64 mt = fi.lastModified().toMSecsSinceEpoch();
    if (sz != m_lastSize || mt != m_lastMtime) {
        m_lastSize = sz;
        m_lastMtime = mt;
        m_stableTicks = 0;
        return;
    }
    if (++m_stableTicks < 2) return;   // ~1,2 s không đổi ⇒ coi như đã ghi xong
    takeIfReady();
}

void SpoolWatcher::takeIfReady() {
    const QString in = vprint::inboxPath();
    // Một lượt: vừa xác nhận mở được + có trang, vừa lấy /Title.
    QString title;
    bool ok = false;
    try {
        QPDF pdf;
        pdf.setSuppressWarnings(true);
        const QByteArray p = in.toUtf8();
        pdf.processFile(p.constData());
        ok = pdf.getRoot().hasKey("/Pages");
        if (ok) {
            QPDFObjectHandle info = pdf.getTrailer().getKey("/Info");
            if (info.isDictionary()) {
                QPDFObjectHandle t = info.getKey("/Title");
                if (t.isString()) title = QString::fromStdString(t.getUTF8Value()).trimmed();
            }
        }
    } catch (const std::exception&) {
        ok = false;
    }
    if (!ok) {
        if (++m_tries > 20) {   // ~12 s: bỏ, để lần in sau
            qWarning().noquote() << "[printer] gave up on" << in;
            m_lastSize = -1; m_stableTicks = 0; m_tries = 0;
        }
        return;
    }
    const QString stem  = safeStem(title.isEmpty() ? QStringLiteral("Print") : title);
    const QString stamp = QDateTime::currentDateTime().toString(QStringLiteral("yyyyMMdd-HHmmss"));
    QString target = QDir(vprint::spoolDir()).filePath(QStringLiteral("%1 (%2).pdf").arg(stem, stamp));
    int n = 2;
    while (QFile::exists(target))
        target = QDir(vprint::spoolDir()).filePath(QStringLiteral("%1 (%2 %3).pdf").arg(stem, stamp).arg(n++));

    bool moved = QFile::rename(in, target);
    if (!moved) {
        // Spooler có thể còn giữ tay cầm: thử sao chép rồi xoá.
        if (QFile::copy(in, target)) {
            QFile::remove(in);
            moved = true;
        }
    }
    if (!moved) {
        if (++m_tries > 20) { m_lastSize = -1; m_stableTicks = 0; m_tries = 0; }
        return;
    }
    m_lastSize = -1;
    m_lastMtime = 0;
    m_stableTicks = 0;
    m_tries = 0;
    qInfo().noquote() << "[printer] new print job ->" << target;
    emit pdfReady(target);
}
