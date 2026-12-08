#include "ToolRunDialog.h"
#include "ToolCatalog.h"
#include "BrandTheme.h"

#include <QCheckBox>
#include <QComboBox>
#include <QDoubleSpinBox>
#include <QFileDialog>
#include <QFileInfo>
#include <QFormLayout>
#include <QFutureWatcher>
#include <QHBoxLayout>
#include <QLabel>
#include <QLineEdit>
#include <QPushButton>
#include <QSpinBox>
#include <QTimer>
#include <QVBoxLayout>
#include <QtConcurrent>

namespace {

QStringList positionList() {
    return {QStringLiteral("Top left"),      QStringLiteral("Top center"),    QStringLiteral("Top right"),
            QStringLiteral("Middle left"),   QStringLiteral("Middle center"), QStringLiteral("Middle right"),
            QStringLiteral("Bottom left"),   QStringLiteral("Bottom center"), QStringLiteral("Bottom right")};
}

QString positionKey(int idx) {
    static const char* keys[] = {"top-left", "top-center", "top-right",
                                 "middle-left", "middle-center", "middle-right",
                                 "bottom-left", "bottom-center", "bottom-right"};
    if (idx < 0 || idx > 8) idx = 7;
    return QString::fromLatin1(keys[idx]);
}

int positionIndex(const QString& key) {
    static const char* keys[] = {"top-left", "top-center", "top-right",
                                 "middle-left", "middle-center", "middle-right",
                                 "bottom-left", "bottom-center", "bottom-right"};
    for (int i = 0; i < 9; ++i)
        if (key == QLatin1String(keys[i])) return i;
    return 7;
}

}  // namespace

ToolRunDialog::ToolRunDialog(const QString& opId, const QString& srcPath, QWidget* parent)
    : QDialog(parent), m_opId(opId), m_src(srcPath) {
    setWindowFlag(Qt::WindowContextHelpButtonHint, false);
    setModal(true);
    m_pages = pdftk::pageCount(srcPath);

    const toolcat::Entry* e = toolcat::find(opId);
    QString title = e ? e->label : opId;
    title.replace(QStringLiteral("&&"), QStringLiteral("&"));
    setWindowTitle(title);
    setMinimumWidth(460);

    auto* root = new QVBoxLayout(this);
    root->setContentsMargins(18, 16, 18, 14);
    root->setSpacing(10);

    auto* head = new QLabel(title, this);
    head->setTextFormat(Qt::PlainText);
    head->setStyleSheet(QStringLiteral("font-size:15px; font-weight:600;"));
    root->addWidget(head);

    auto* sub = new QLabel(QStringLiteral("%1 · %2 pages")
                               .arg(QFileInfo(srcPath).fileName())
                               .arg(m_pages), this);
    sub->setStyleSheet(QStringLiteral("color:%1; font-size:12px;")
                           .arg(BrandTheme::qssColor(BrandTheme::tokens().fgDim)));
    root->addWidget(sub);

    auto* form = new QWidget(this);
    m_form = new QVBoxLayout(form);
    m_form->setContentsMargins(0, 4, 0, 2);
    m_form->setSpacing(8);
    root->addWidget(form);
    buildForm(opId);

    auto* note = new QLabel(QStringLiteral("The original file is never modified — a new copy is created next to it."), this);
    note->setWordWrap(true);
    note->setStyleSheet(QStringLiteral("color:%1; font-size:11px;")
                            .arg(BrandTheme::qssColor(BrandTheme::tokens().fgDim)));
    root->addWidget(note);

    m_status = new QLabel(QString(), this);
    m_status->setWordWrap(true);
    m_status->setStyleSheet(QStringLiteral("font-size:12px;"));
    root->addWidget(m_status);

    auto* row = new QHBoxLayout;
    row->addStretch(1);
    m_closeBtn = new QPushButton(QStringLiteral("Cancel"), this);
    m_runBtn   = new QPushButton(QStringLiteral("Run"), this);
    m_openBtn  = new QPushButton(QStringLiteral("Open result"), this);
    m_runBtn->setDefault(true);
    m_openBtn->setVisible(false);
    row->addWidget(m_openBtn);
    row->addWidget(m_closeBtn);
    row->addWidget(m_runBtn);
    root->addLayout(row);

    connect(m_closeBtn, &QPushButton::clicked, this, [this] {
        if (m_running) return;
        reject();
    });
    connect(m_runBtn, &QPushButton::clicked, this, &ToolRunDialog::run);
    connect(m_openBtn, &QPushButton::clicked, this, [this] {
        m_openRequested = true;
        accept();
    });
}

ToolRunDialog::~ToolRunDialog() = default;

// ── helper ──────────────────────────────────────────────────────────────────

void ToolRunDialog::addNote(QVBoxLayout* box, const QString& text) {
    auto* l = new QLabel(text, this);
    l->setWordWrap(true);
    l->setStyleSheet(QStringLiteral("color:%1; font-size:11px;")
                         .arg(BrandTheme::qssColor(BrandTheme::tokens().fgDim)));
    box->addWidget(l);
}

QWidget* ToolRunDialog::addInt(QVBoxLayout* box, const QString& key, const QString& label,
                               int def, int lo, int hi, const QString& suffix) {
    auto* w = new QWidget(this);
    auto* h = new QHBoxLayout(w);
    h->setContentsMargins(0, 0, 0, 0);
    auto* l = new QLabel(label, w);
    l->setMinimumWidth(170);
    auto* sp = new QSpinBox(w);
    sp->setRange(lo, hi);
    sp->setValue(def);
    if (!suffix.isEmpty()) sp->setSuffix(suffix);
    h->addWidget(l);
    h->addWidget(sp);
    h->addStretch(1);
    box->addWidget(w);
    m_w.insert(key, sp);
    return w;
}

QWidget* ToolRunDialog::addDouble(QVBoxLayout* box, const QString& key, const QString& label,
                                  double def, double lo, double hi, const QString& suffix) {
    auto* w = new QWidget(this);
    auto* h = new QHBoxLayout(w);
    h->setContentsMargins(0, 0, 0, 0);
    auto* l = new QLabel(label, w);
    l->setMinimumWidth(170);
    auto* sp = new QDoubleSpinBox(w);
    sp->setRange(lo, hi);
    sp->setDecimals(2);
    sp->setSingleStep(0.05);
    sp->setValue(def);
    if (!suffix.isEmpty()) sp->setSuffix(suffix);
    h->addWidget(l);
    h->addWidget(sp);
    h->addStretch(1);
    box->addWidget(w);
    m_w.insert(key, sp);
    return w;
}

QWidget* ToolRunDialog::addText(QVBoxLayout* box, const QString& key, const QString& label,
                                const QString& def, const QString& placeholder) {
    auto* w = new QWidget(this);
    auto* h = new QHBoxLayout(w);
    h->setContentsMargins(0, 0, 0, 0);
    auto* l = new QLabel(label, w);
    l->setMinimumWidth(170);
    auto* ed = new QLineEdit(w);
    ed->setText(def);
    if (!placeholder.isEmpty()) ed->setPlaceholderText(placeholder);
    h->addWidget(l);
    h->addWidget(ed, 1);
    box->addWidget(w);
    m_w.insert(key, ed);
    return w;
}

QWidget* ToolRunDialog::addPassword(QVBoxLayout* box, const QString& key, const QString& label,
                                    const QString& def) {
    QWidget* w = addText(box, key, label, def);
    if (auto* ed = qobject_cast<QLineEdit*>(m_w.value(key))) ed->setEchoMode(QLineEdit::Password);
    return w;
}

QWidget* ToolRunDialog::addCheck(QVBoxLayout* box, const QString& key, const QString& label, bool def) {
    auto* cb = new QCheckBox(label, this);
    cb->setChecked(def);
    box->addWidget(cb);
    m_w.insert(key, cb);
    return cb;
}

QWidget* ToolRunDialog::addCombo(QVBoxLayout* box, const QString& key, const QString& label,
                                 const QStringList& items, int defIndex) {
    auto* w = new QWidget(this);
    auto* h = new QHBoxLayout(w);
    h->setContentsMargins(0, 0, 0, 0);
    auto* l = new QLabel(label, w);
    l->setMinimumWidth(170);
    auto* cb = new QComboBox(w);
    cb->addItems(items);
    if (defIndex >= 0 && defIndex < items.size()) cb->setCurrentIndex(defIndex);
    h->addWidget(l);
    h->addWidget(cb, 1);
    box->addWidget(w);
    m_w.insert(key, cb);
    return w;
}

QWidget* ToolRunDialog::addFileRow(QVBoxLayout* box, const QString& key, const QString& label) {
    auto* w = new QWidget(this);
    auto* h = new QHBoxLayout(w);
    h->setContentsMargins(0, 0, 0, 0);
    auto* l = new QLabel(label, w);
    l->setMinimumWidth(170);
    auto* ed = new QLineEdit(w);
    ed->setPlaceholderText(QStringLiteral("PNG, JPG, BMP…"));
    auto* btn = new QPushButton(QStringLiteral("Choose…"), w);
    h->addWidget(l);
    h->addWidget(ed, 1);
    h->addWidget(btn);
    box->addWidget(w);
    m_w.insert(key, ed);
    connect(btn, &QPushButton::clicked, this, [this, ed] {
        const QString f = QFileDialog::getOpenFileName(this, QStringLiteral("Choose an image"),
                                                       QString(), QStringLiteral("Images (*.png *.jpg *.jpeg *.bmp *.gif *.tif *.tiff)"));
        if (!f.isEmpty()) ed->setText(f);
    });
    return w;
}

// ── form theo từng tool ─────────────────────────────────────────────────────

void ToolRunDialog::buildForm(const QString& opId) {
    QVBoxLayout* lay = m_form;
    if (!lay) return;
    QVBoxLayout* tmp = lay;

    if (opId == QLatin1String(pdftk::op::SplitPages)) {
        addInt(tmp, "every", QStringLiteral("Pages per file"), 5, 1, 1000);
    } else if (opId == QLatin1String(pdftk::op::SplitRanges)) {
        addText(tmp, "ranges", QStringLiteral("Page ranges"), QStringLiteral("1-3, 4-6, 10"),
                QStringLiteral("one file per comma-separated range"));
        addNote(tmp, QStringLiteral("Pages are 1-based. Each range becomes its own PDF."));
    } else if (opId == QLatin1String(pdftk::op::Rotate)) {
        addInt(tmp, "angle", QStringLiteral("Angle"), 90, -360, 360, QStringLiteral("°"));
        addNote(tmp, QStringLiteral("90/180/270° keeps the text layer; any other angle rebuilds the page."));
    } else if (opId == QLatin1String(pdftk::op::RemoveBlank)) {
        addDouble(tmp, "threshold", QStringLiteral("Blank below"), 0.08, 0.01, 5.0, QStringLiteral(" % ink"));
        addNote(tmp, QStringLiteral("A page is blank when less than this share of it carries ink."));
    } else if (opId == QLatin1String(pdftk::op::Compress)) {
        addCombo(tmp, "level", QStringLiteral("Compression"),
                 {QStringLiteral("Fast (level 1)"), QStringLiteral("Balanced (level 5)"),
                  QStringLiteral("Smallest file (level 9)")}, 2);
    } else if (opId == QLatin1String(pdftk::op::Encrypt)) {
        addPassword(tmp, "userPassword", QStringLiteral("Open password"), QStringLiteral("123456"));
        addPassword(tmp, "ownerPassword", QStringLiteral("Owner password"), QStringLiteral("123456"));
        addCheck(tmp, "allowPrint", QStringLiteral("Allow printing"), true);
        addCheck(tmp, "allowCopy", QStringLiteral("Allow copying text"), false);
        addCheck(tmp, "allowModify", QStringLiteral("Allow editing the content"), false);
        addCheck(tmp, "allowAnnot", QStringLiteral("Allow comments and form filling"), true);
        addNote(tmp, QStringLiteral("AES-256. Keep the password — it cannot be recovered."));
    } else if (opId == QLatin1String(pdftk::op::Decrypt)) {
        addPassword(tmp, "password", QStringLiteral("Current password"));
    } else if (opId == QLatin1String(pdftk::op::PageNumbers)) {
        addCombo(tmp, "position", QStringLiteral("Position"), positionList(), 7);
        addCombo(tmp, "format", QStringLiteral("Format"),
                 {QStringLiteral("1"), QStringLiteral("Page 1 of N"), QStringLiteral("1 / N"),
                  QStringLiteral("- 1 -")}, 1);
        addInt(tmp, "start", QStringLiteral("First number"), 1, 0, 100000);
        addInt(tmp, "size", QStringLiteral("Font size"), 10, 6, 48, QStringLiteral(" pt"));
        addInt(tmp, "margin", QStringLiteral("Margin"), 28, 4, 200, QStringLiteral(" pt"));
    } else if (opId == QLatin1String(pdftk::op::HeaderFooter)) {
        addText(tmp, "headerLeft", QStringLiteral("Header left"), QStringLiteral("{file}"));
        addText(tmp, "headerCenter", QStringLiteral("Header center"));
        addText(tmp, "headerRight", QStringLiteral("Header right"));
        addText(tmp, "footerLeft", QStringLiteral("Footer left"));
        addText(tmp, "footerCenter", QStringLiteral("Footer center"), QStringLiteral("Page {page} / {pages}"));
        addText(tmp, "footerRight", QStringLiteral("Footer right"));
        addInt(tmp, "size", QStringLiteral("Font size"), 9, 6, 36, QStringLiteral(" pt"));
        addInt(tmp, "margin", QStringLiteral("Margin"), 24, 4, 200, QStringLiteral(" pt"));
        addNote(tmp, QStringLiteral("Placeholders: {page} {pages} {file} {date}"));
    } else if (opId == QLatin1String(pdftk::op::Watermark)) {
        addText(tmp, "text", QStringLiteral("Text"), QStringLiteral("CONFIDENTIAL"));
        addInt(tmp, "size", QStringLiteral("Font size"), 56, 6, 200, QStringLiteral(" pt"));
        addInt(tmp, "angle", QStringLiteral("Angle"), 45, -90, 90, QStringLiteral("°"));
        addInt(tmp, "opacity", QStringLiteral("Opacity"), 16, 2, 100, QStringLiteral(" %"));
        addNote(tmp, QStringLiteral("Drawn across the middle of every page in red, blended like a stamp."));
    } else if (opId == QLatin1String(pdftk::op::WatermarkImg)) {
        addFileRow(tmp, "image", QStringLiteral("Image"));
        addInt(tmp, "scale", QStringLiteral("Width"), 35, 5, 100, QStringLiteral(" % of page"));
        addInt(tmp, "opacity", QStringLiteral("Opacity"), 25, 2, 100, QStringLiteral(" %"));
    } else if (opId == QLatin1String(pdftk::op::Bates)) {
        addText(tmp, "prefix", QStringLiteral("Prefix"), QStringLiteral("DOC"));
        addInt(tmp, "start", QStringLiteral("First number"), 1, 0, 9999999);
        addInt(tmp, "digits", QStringLiteral("Digits"), 6, 1, 12);
        addCombo(tmp, "position", QStringLiteral("Position"), positionList(), positionIndex(QStringLiteral("bottom-right")));
        addInt(tmp, "size", QStringLiteral("Font size"), 9, 6, 36, QStringLiteral(" pt"));
    } else if (opId == QLatin1String(pdftk::op::Crop)) {
        addInt(tmp, "left", QStringLiteral("Left margin"), 20, 0, 400, QStringLiteral(" pt"));
        addInt(tmp, "top", QStringLiteral("Top margin"), 20, 0, 400, QStringLiteral(" pt"));
        addInt(tmp, "right", QStringLiteral("Right margin"), 20, 0, 400, QStringLiteral(" pt"));
        addInt(tmp, "bottom", QStringLiteral("Bottom margin"), 20, 0, 400, QStringLiteral(" pt"));
        addNote(tmp, QStringLiteral("72 pt = 1 inch. Only the visible box changes; content is kept."));
    } else if (opId == QLatin1String(pdftk::op::NUp)) {
        addCombo(tmp, "n", QStringLiteral("Pages per sheet"),
                 {QStringLiteral("2"), QStringLiteral("4"), QStringLiteral("6"), QStringLiteral("9")}, 1);
        addCombo(tmp, "paper", QStringLiteral("Paper"),
                 {QStringLiteral("A4"), QStringLiteral("Letter"), QStringLiteral("A3"), QStringLiteral("A5")}, 0);
        addCheck(tmp, "landscape", QStringLiteral("Landscape sheet"), true);
        addInt(tmp, "gap", QStringLiteral("Gap"), 8, 0, 72, QStringLiteral(" pt"));
        addInt(tmp, "margin", QStringLiteral("Margin"), 14, 0, 144, QStringLiteral(" pt"));
    } else if (opId == QLatin1String(pdftk::op::Booklet)) {
        addCombo(tmp, "paper", QStringLiteral("Paper"),
                 {QStringLiteral("A4"), QStringLiteral("Letter"), QStringLiteral("A3")}, 0);
        addInt(tmp, "gap", QStringLiteral("Gutter"), 10, 0, 72, QStringLiteral(" pt"));
        addInt(tmp, "margin", QStringLiteral("Margin"), 12, 0, 144, QStringLiteral(" pt"));
        addNote(tmp, QStringLiteral("Print double-sided and flip on the short edge, then fold."));
    }
}

QVariantMap ToolRunDialog::collect() const {
    QVariantMap p;
    for (auto it = m_w.constBegin(); it != m_w.constEnd(); ++it) {
        QWidget* w = it.value();
        if (!w) continue;
        if (auto* sp = qobject_cast<QSpinBox*>(w))            p.insert(it.key(), sp->value());
        else if (auto* dp = qobject_cast<QDoubleSpinBox*>(w)) p.insert(it.key(), dp->value());
        else if (auto* ed = qobject_cast<QLineEdit*>(w))      p.insert(it.key(), ed->text());
        else if (auto* cb = qobject_cast<QCheckBox*>(w))      p.insert(it.key(), cb->isChecked());
        else if (auto* co = qobject_cast<QComboBox*>(w)) {
            const QString k = it.key();
            if (k == QLatin1String("position"))     p.insert(k, positionKey(co->currentIndex()));
            else if (k == QLatin1String("paper"))   p.insert(k, co->currentText());
            else if (k == QLatin1String("n"))       p.insert(k, co->currentText().toInt());
            else if (k == QLatin1String("level"))   p.insert(k, co->currentIndex() == 0 ? 1 : (co->currentIndex() == 1 ? 5 : 9));
            else                                    p.insert(k, co->currentText());
        }
    }
    return p;
}

void ToolRunDialog::run() {
    if (m_running) return;
    m_running = true;
    m_runBtn->setEnabled(false);
    m_closeBtn->setEnabled(false);
    m_status->setText(QStringLiteral("Working…"));
    const QVariantMap p = collect();
    const QString src = m_src;
    const QString op = m_opId;

    auto* watcher = new QFutureWatcher<pdftk::Result>(this);
    m_watcher = watcher;
    connect(watcher, &QFutureWatcher<pdftk::Result>::finished, this, &ToolRunDialog::onDone);
    watcher->setFuture(QtConcurrent::run([src, op, p] {
        return pdftk::run(src, op, p, QString(), QByteArray());
    }));
}

void ToolRunDialog::onDone() {
    m_running = false;
    auto* watcher = static_cast<QFutureWatcher<pdftk::Result>*>(m_watcher);
    if (watcher) {
        m_result = watcher->result();
        watcher->deleteLater();
        m_watcher = nullptr;
    }
    m_runBtn->setEnabled(true);
    m_closeBtn->setEnabled(true);
    m_closeBtn->setText(QStringLiteral("Close"));

    if (m_result.ok && !m_result.outputs.isEmpty()) {
        m_firstOutput = m_result.outputs.first();
        m_status->setText(QStringLiteral("✓ %1\n%2").arg(m_result.message, QFileInfo(m_firstOutput).fileName()));
        m_status->setStyleSheet(QStringLiteral("font-size:12px; color:%1;")
                                    .arg(BrandTheme::qssColor(BrandTheme::tokens().accent)));
        m_openBtn->setVisible(true);
        m_runBtn->setText(QStringLiteral("Run again"));
        emit finished(true, m_firstOutput);
    } else {
        m_status->setText(QStringLiteral("✗ %1").arg(m_result.message));
        m_status->setStyleSheet(QStringLiteral("font-size:12px; color:#c0392b;"));
        emit finished(false, QString());
    }
}
