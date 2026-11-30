#include "FeedbackDialog.h"
#include "FeedbackSnapshot.h"

#include "core/FeedbackService.h"
#include "core/FeedbackVideo.h"

#include <QApplication>
#include <QButtonGroup>
#include <QCheckBox>
#include <QComboBox>
#include <QDesktopServices>
#include <QDir>
#include <QFileInfo>
#include <QFrame>
#include <QHBoxLayout>
#include <QJsonArray>
#include <QJsonDocument>
#include <QJsonObject>
#include <QLabel>
#include <QLineEdit>
#include <QMessageBox>
#include <QPixmap>
#include <QPlainTextEdit>
#include <QPushButton>
#include <QScrollArea>
#include <QSignalBlocker>
#include <QStackedWidget>
#include <QTimer>
#include <QUrl>
#include <QVBoxLayout>

namespace FeedbackUi {

namespace {
const char* kTypes[] = {"bug", "idea", "question"};
QString humanBytes(qint64 b)
{
    if (b < 1024) return QStringLiteral("%1 B").arg(b);
    if (b < 1024 * 1024) return QString::number(double(b) / 1024.0, 'f', 1) + QStringLiteral(" KB");
    return QString::number(double(b) / (1024.0 * 1024.0), 'f', 1) + QStringLiteral(" MB");
}
}

FeedbackDialog::FeedbackDialog(QWidget* mainWindow, QWidget* parent)
    : QDialog(parent), m_main(mainWindow)
{
    setWindowTitle(QStringLiteral("Feedback — TorReader PDF"));
    // Non-modal: the main window stays live (and can be recorded) while the
    // form is open. No nested exec() loop → the UI never waits on the network.
    setWindowModality(Qt::NonModal);
    resize(460, 330);

    m_service = new Feedback::Service(this);
    m_recorder = new Feedback::Recorder(this);
    connect(m_recorder, &Feedback::Recorder::progress, this, &FeedbackDialog::onRecorderProgress);
    connect(m_recorder, &Feedback::Recorder::finished, this, &FeedbackDialog::onRecorderFinished);
    connect(m_recorder, &Feedback::Recorder::failed, this, &FeedbackDialog::onRecorderFailed);

    m_playTimer = new QTimer(this);
    m_playTimer->setInterval(125);
    connect(m_playTimer, &QTimer::timeout, this, &FeedbackDialog::onPlayTick);

    m_stack = new QStackedWidget(this);
    auto* outer = new QVBoxLayout(this);
    outer->setContentsMargins(0, 0, 0, 0);
    outer->addWidget(m_stack);

    buildSignInPage();
    buildFormPage();
    buildSuccessPage();
    m_stack->setCurrentIndex(0);
}

FeedbackDialog::~FeedbackDialog()
{
    if (m_auth) { m_auth->stop(); m_auth->deleteLater(); }
    m_playTimer->stop();
}

QWidget* FeedbackDialog::mainWindowWidget() const { return m_main.data(); }

// ---------------------------------------------------------------------------
void FeedbackDialog::buildSignInPage()
{
    auto* page = new QWidget(m_stack);
    auto* lay = new QVBoxLayout(page);
    lay->setContentsMargins(30, 26, 30, 22);
    lay->setSpacing(10);

    auto* bubble = new QLabel(QStringLiteral("\xF0\x9F\x92\xAC"), page);
    bubble->setAlignment(Qt::AlignCenter);
    bubble->setStyleSheet(QStringLiteral("font-size:30px;"));
    lay->addWidget(bubble);

    auto* title = new QLabel(QStringLiteral("Sign in to send feedback"), page);
    title->setAlignment(Qt::AlignCenter);
    title->setStyleSheet(QStringLiteral("font-size:18px;font-weight:600;"));
    lay->addWidget(title);

    auto* body = new QLabel(
        QStringLiteral("A verified account keeps feedback useful and spam-free. "
                       "Sign in with email, Google, GitHub or X. Your browser opens, "
                       "then brings you back to the app."), page);
    body->setWordWrap(true);
    body->setAlignment(Qt::AlignCenter);
    body->setStyleSheet(QStringLiteral("color:#5c687c;font-size:12px;"));
    lay->addWidget(body);

    m_signInBtn = new QPushButton(QStringLiteral("Sign in with Clerk"), page);
    m_signInBtn->setDefault(true);
    m_signInBtn->setStyleSheet(QStringLiteral(
        "QPushButton{background:#2457d6;color:#fff;border:0;border-radius:8px;padding:10px 18px;font-weight:600;}"
        "QPushButton:hover{background:#1c49b8;} QPushButton:disabled{background:#9aa8c4;}"));
    lay->addWidget(m_signInBtn, 0, Qt::AlignCenter);

    m_signInStatus = new QLabel(QStringLiteral("No logs, no telemetry — only what you choose to send."), page);
    m_signInStatus->setWordWrap(true);
    m_signInStatus->setAlignment(Qt::AlignCenter);
    m_signInStatus->setStyleSheet(QStringLiteral("color:#5c687c;font-size:11px;"));
    lay->addWidget(m_signInStatus);

    auto* cancel = new QPushButton(QStringLiteral("Cancel"), page);
    connect(cancel, &QPushButton::clicked, this, &QDialog::reject);
    lay->addWidget(cancel, 0, Qt::AlignCenter);
    lay->addStretch();

    connect(m_signInBtn, &QPushButton::clicked, this, &FeedbackDialog::onSignInClicked);
    m_stack->addWidget(page);
}

void FeedbackDialog::buildFormPage()
{
    auto* form = new QWidget(m_stack);
    auto* formLay = new QVBoxLayout(form);
    formLay->setContentsMargins(18, 14, 18, 14);
    formLay->setSpacing(9);

    auto* heading = new QLabel(QStringLiteral("Send feedback — TorReader PDF"), form);
    heading->setStyleSheet(QStringLiteral("font-size:16px;font-weight:600;"));
    formLay->addWidget(heading);

    // Type
    auto* typeRow = new QHBoxLayout();
    typeRow->addWidget(new QLabel(QStringLiteral("Type"), form));
    m_typeGroup = new QButtonGroup(this);
    m_typeGroup->setExclusive(true);
    const char* labels[] = {"Bug", "Idea", "Question"};
    for (int i = 0; i < 3; ++i) {
        auto* b = new QPushButton(QString::fromLatin1(labels[i]), form);
        b->setCheckable(true);
        b->setObjectName(i == 0 ? QStringLiteral("typeBug") : QString());
        m_typeGroup->addButton(b, i);
        typeRow->addWidget(b);
    }
    if (auto* first = m_typeGroup->button(0)) first->setChecked(true);
    typeRow->addStretch();
    formLay->addLayout(typeRow);

    // Description
    auto* descHead = new QHBoxLayout();
    descHead->addWidget(new QLabel(QStringLiteral("Description"), form));
    descHead->addStretch();
    m_counter = new QLabel(QStringLiteral("0 / 5000"), form);
    m_counter->setStyleSheet(QStringLiteral("color:#5c687c;font-size:11px;"));
    descHead->addWidget(m_counter);
    formLay->addLayout(descHead);
    m_desc = new QPlainTextEdit(form);
    m_desc->setPlaceholderText(QStringLiteral("Tell us what happened, what you expected, or what would help…"));
    m_desc->setFixedHeight(92);
    formLay->addWidget(m_desc);
    connect(m_desc, &QPlainTextEdit::textChanged, this, [this] {
        QString s = m_desc->toPlainText();
        if (s.size() > Feedback::kMaxDescription) {
            s = s.left(Feedback::kMaxDescription);
            QSignalBlocker blk(m_desc);
            m_desc->setPlainText(s);
        }
        m_counter->setText(QStringLiteral("%1 / 5000").arg(m_desc->toPlainText().size()));
    });

    // Version + public
    auto* metaRow = new QHBoxLayout();
    metaRow->addWidget(new QLabel(QStringLiteral("App version"), form));
    m_version = new QLineEdit(Feedback::appVersion(), form);
    m_version->setMaxLength(40);
    m_version->setFixedWidth(110);
    m_version->setToolTip(QStringLiteral("Only the version number. You can clear this field."));
    metaRow->addWidget(m_version);
    metaRow->addSpacing(20);
    m_public = new QCheckBox(QStringLiteral("Post publicly to forum"), form);
    m_public->setChecked(false);       // spec: default OFF
    metaRow->addWidget(m_public);
    metaRow->addStretch();
    formLay->addLayout(metaRow);

    // Snapshots
    auto* shotTitle = new QHBoxLayout();
    shotTitle->addWidget(new QLabel(QStringLiteral("Snapshots"), form));
    m_snapBtn = new QPushButton(QStringLiteral("Take snapshot of app window"), form);
    m_snapBtn->setObjectName(QStringLiteral("takeSnapshot"));
    connect(m_snapBtn, &QPushButton::clicked, this, &FeedbackDialog::onTakeSnapshot);
    shotTitle->addWidget(m_snapBtn);
    shotTitle->addStretch();
    formLay->addLayout(shotTitle);
    m_shotStrip = new QWidget(form);
    m_shotLayout = new QHBoxLayout(m_shotStrip);
    m_shotLayout->setContentsMargins(0, 0, 0, 0);
    m_shotLayout->setSpacing(8);
    m_shotLayout->addStretch();
    formLay->addWidget(m_shotStrip);
    m_shotInfo = new QLabel(form);
    m_shotInfo->setStyleSheet(QStringLiteral("color:#5c687c;font-size:11px;"));
    formLay->addWidget(m_shotInfo);

    // Video
    auto* videoTitle = new QHBoxLayout();
    videoTitle->addWidget(new QLabel(QStringLiteral("Video of app window"), form));
    m_recordBtn = new QPushButton(QStringLiteral("Record window (max 60 s)"), form);
    m_recordBtn->setObjectName(QStringLiteral("recordVideo"));
    connect(m_recordBtn, &QPushButton::clicked, this, &FeedbackDialog::onRecordClicked);
    videoTitle->addWidget(m_recordBtn);
    m_playBtn = new QPushButton(QStringLiteral("Play preview"), form);
    m_playBtn->setObjectName(QStringLiteral("playPreview"));
    connect(m_playBtn, &QPushButton::clicked, this, &FeedbackDialog::onPlayPreview);
    videoTitle->addWidget(m_playBtn);
    m_removeClipBtn = new QPushButton(QStringLiteral("Remove clip"), form);
    connect(m_removeClipBtn, &QPushButton::clicked, this, &FeedbackDialog::onRemoveClip);
    videoTitle->addWidget(m_removeClipBtn);
    videoTitle->addStretch();
    formLay->addLayout(videoTitle);

    auto* videoRow = new QHBoxLayout();
    m_preview = new QLabel(form);
    m_preview->setObjectName(QStringLiteral("videoPreview"));
    m_preview->setFixedSize(214, 120);
    m_preview->setAlignment(Qt::AlignCenter);
    m_preview->setStyleSheet(QStringLiteral("background:#101622;border:1px solid #38445c;color:#8b97ad;font-size:11px;"));
    m_preview->setText(QStringLiteral("No clip"));
    videoRow->addWidget(m_preview);
    m_videoInfo = new QLabel(form);
    m_videoInfo->setWordWrap(true);
    m_videoInfo->setStyleSheet(QStringLiteral("color:#5c687c;font-size:11px;"));
    videoRow->addWidget(m_videoInfo, 1);
    formLay->addLayout(videoRow);

    // Survey (W1 /me/questions, max 2, always skippable)
    auto* surveyBox = new QWidget(form);
    m_surveyLayout = new QVBoxLayout(surveyBox);
    m_surveyLayout->setContentsMargins(0, 0, 0, 0);
    m_surveyLayout->setSpacing(6);
    formLay->addWidget(surveyBox);

    auto* foot = new QHBoxLayout();
    m_status = new QLabel(form);
    m_status->setWordWrap(true);
    m_status->setStyleSheet(QStringLiteral("color:#5c687c;font-size:11px;"));
    foot->addWidget(m_status, 1);
    m_sendBtn = new QPushButton(QStringLiteral("Send feedback"), form);
    m_sendBtn->setObjectName(QStringLiteral("sendFeedback"));
    m_sendBtn->setStyleSheet(QStringLiteral(
        "QPushButton{background:#2457d6;color:#fff;border:0;border-radius:8px;padding:9px 20px;font-weight:600;}"
        "QPushButton:hover{background:#1c49b8;} QPushButton:disabled{background:#9aa8c4;}"));
    connect(m_sendBtn, &QPushButton::clicked, this, &FeedbackDialog::onSend);
    foot->addWidget(m_sendBtn);
    formLay->addLayout(foot);

    auto* privacy = new QLabel(
        QStringLiteral("Only the fields above are uploaded. No logs, no telemetry, no information about your computer."), form);
    privacy->setWordWrap(true);
    privacy->setStyleSheet(QStringLiteral("color:#7b879b;font-size:10px;"));
    formLay->addWidget(privacy);
    formLay->addStretch();

    auto* scroll = new QScrollArea(m_stack);
    scroll->setWidgetResizable(true);
    scroll->setFrameShape(QFrame::NoFrame);
    scroll->setWidget(form);
    m_stack->addWidget(scroll);

    refreshShots();
    refreshVideo();
}

void FeedbackDialog::buildSuccessPage()
{
    auto* page = new QWidget(m_stack);
    auto* lay = new QVBoxLayout(page);
    lay->setAlignment(Qt::AlignCenter);
    lay->setSpacing(14);
    auto* tick = new QLabel(QStringLiteral("\xE2\x9C\x85"), page);
    tick->setAlignment(Qt::AlignCenter);
    tick->setStyleSheet(QStringLiteral("font-size:38px;"));
    lay->addWidget(tick);
    m_successText = new QLabel(QStringLiteral("Thanks! We read every message."), page);
    m_successText->setAlignment(Qt::AlignCenter);
    m_successText->setStyleSheet(QStringLiteral("font-size:19px;font-weight:600;"));
    lay->addWidget(m_successText);
    auto* note = new QLabel(QStringLiteral("Your feedback was sent to the TorReader team."), page);
    note->setAlignment(Qt::AlignCenter);
    note->setStyleSheet(QStringLiteral("color:#5c687c;font-size:12px;"));
    lay->addWidget(note);
    auto* close = new QPushButton(QStringLiteral("Close"), page);
    connect(close, &QPushButton::clicked, this, &QDialog::accept);
    lay->addWidget(close, 0, Qt::AlignCenter);
    m_stack->addWidget(page);
}

// ---------------------------------------------------------------------------
void FeedbackDialog::showForm()
{
    m_stack->setCurrentIndex(1);
    setWindowTitle(QStringLiteral("Send feedback — TorReader PDF"));
    resize(880, 780);
    setMinimumSize(720, 560);
}

void FeedbackDialog::onSignInClicked()
{
    if (Feedback::publishableKey().isEmpty()) {
        m_signInStatus->setText(QStringLiteral("Sign-in is not configured (feedback.conf is missing)."));
        return;
    }
    // Same "ask first" consent pattern as the Translate button.
    const int rc = QMessageBox::question(
        this, QStringLiteral("Sign in to send feedback"),
        QStringLiteral("TorReader will open your browser for a secure Clerk sign-in "
                       "(email, Google, GitHub or X).\n\n"
                       "The browser hands the app a short-lived session token, then "
                       "come back to the app to write your feedback.\n\nContinue?"),
        QMessageBox::Yes | QMessageBox::No, QMessageBox::Yes);
    if (rc != QMessageBox::Yes) return;

    if (!m_auth) {
        m_auth = new Feedback::AuthServer(this);
        connect(m_auth, &Feedback::AuthServer::tokenReceived, this, &FeedbackDialog::onToken);
        connect(m_auth, &Feedback::AuthServer::failed, this, &FeedbackDialog::onAuthFailed);
    }
    if (!m_auth->start(8791) && !m_auth->start(0)) {
        m_signInStatus->setText(QStringLiteral("Could not open the local sign-in listener. Please try again."));
        return;
    }
    m_signInBtn->setEnabled(false);
    m_signInStatus->setText(QStringLiteral("Waiting for sign-in in your browser…"));
    QDesktopServices::openUrl(m_auth->signInUrl());   // system browser, then back to the app
}

void FeedbackDialog::onToken(const QString& token)
{
    m_token = token;
    if (m_auth) { m_auth->stop(); m_auth->deleteLater(); m_auth = nullptr; }
    m_signInBtn->setEnabled(true);
    m_signInStatus->setText(QStringLiteral("Signed in."));
    if (m_retryPending) {
        m_retryPending = false;
        showForm();
        QTimer::singleShot(0, this, [this] { submit(true); });
    } else {
        showForm();
    }
    loadQuestions();
}

void FeedbackDialog::onAuthFailed(const QString& message)
{
    if (m_auth) { m_auth->stop(); m_auth->deleteLater(); m_auth = nullptr; }
    m_signInBtn->setEnabled(true);
    m_signInStatus->setText(message);
}

void FeedbackDialog::loadQuestions()
{
    if (!m_service || m_token.isEmpty()) return;
    m_service->getQuestions(m_token, [this](const QJsonArray& qs) { addQuestions(qs); });
}

void FeedbackDialog::addQuestions(const QJsonArray& questions)
{
    if (!m_surveyLayout) return;
    QLayoutItem* item;
    while ((item = m_surveyLayout->takeAt(0)) != nullptr) {
        if (item->widget()) item->widget()->deleteLater();
        delete item;
    }
    int shown = 0;
    for (const QJsonValue& v : questions) {
        if (shown >= 2) break;
        const QJsonObject q = v.toObject();
        const int qid = q.value(QStringLiteral("id")).toInt();
        if (qid <= 0) continue;
        const QString prompt = q.value(QStringLiteral("prompt_en")).toString();
        const QString kind = q.value(QStringLiteral("kind")).toString();
        const QJsonArray opts = q.value(QStringLiteral("options")).toArray();
        if (prompt.isEmpty()) continue;
        ++shown;

        auto* box = new QWidget(m_stack);
        box->setObjectName(QStringLiteral("surveyQuestion"));
        box->setStyleSheet(QStringLiteral("QWidget#surveyQuestion{background:#f4f7fc;border:1px solid #dfe6f2;border-radius:8px;}"));
        auto* bl = new QVBoxLayout(box);
        bl->setContentsMargins(10, 7, 10, 7);
        bl->setSpacing(5);
        auto* head = new QHBoxLayout();
        auto* pl = new QLabel(prompt, box);
        pl->setWordWrap(true);
        pl->setStyleSheet(QStringLiteral("font-weight:600;font-size:12px;"));
        head->addWidget(pl, 1);
        auto* skip = new QPushButton(QStringLiteral("Skip"), box);
        skip->setFlat(true);
        head->addWidget(skip);
        bl->addLayout(head);

        auto* chips = new QHBoxLayout();
        chips->setSpacing(5);
        if (kind == QLatin1String("text")) {
            auto* edit = new QLineEdit(box);
            edit->setPlaceholderText(QStringLiteral("Your answer (optional)"));
            connect(edit, &QLineEdit::editingFinished, this, [this, qid, edit] {
                if (!edit->text().trimmed().isEmpty())
                    m_survey.insert(QString::number(qid), edit->text().trimmed());
            });
            chips->addWidget(edit);
        } else {
            auto* grp = new QButtonGroup(box);
            grp->setExclusive(true);
            if (kind == QLatin1String("yesno_price")) {
                auto* no = new QPushButton(QStringLiteral("No"), box);
                no->setCheckable(true);
                grp->addButton(no);
                chips->addWidget(no);
                connect(no, &QPushButton::clicked, this, [this, qid] {
                    m_survey.insert(QString::number(qid), QStringLiteral("No"));
                });
            }
            for (const QJsonValue& ov : opts) {
                const QString text = ov.toString();
                if (text.isEmpty()) continue;
                auto* b = new QPushButton(text, box);
                b->setCheckable(true);
                grp->addButton(b);
                chips->addWidget(b);
                connect(b, &QPushButton::clicked, this, [this, qid, text] {
                    m_survey.insert(QString::number(qid), text);
                    if (m_service && !m_token.isEmpty()) m_service->postAnswer(m_token, qid, text);
                });
            }
        }
        chips->addStretch();
        bl->addLayout(chips);
        connect(skip, &QPushButton::clicked, box, &QObject::deleteLater);
        m_surveyLayout->addWidget(box);
    }
}

QJsonObject FeedbackDialog::survey() const { return m_survey; }

// ---------------------------------------------------------------------------
void FeedbackDialog::onTakeSnapshot()
{
    QWidget* w = mainWindowWidget();
    if (!w) return;
    if (m_images.size() >= Feedback::kMaxImages) {
        showStatus(QStringLiteral("At most 3 snapshots."), true);
        return;
    }
    const QImage shot = w->grab().toImage();
    if (shot.isNull()) { showStatus(QStringLiteral("Could not capture the window."), true); return; }
    SnapshotEditor ed(shot, this);
    if (ed.exec() == QDialog::Accepted) {
        m_images.append(ed.result());
        refreshShots();
        showStatus(QString(), false);
    }
}

void FeedbackDialog::refreshShots()
{
    if (!m_shotLayout) return;
    QLayoutItem* item;
    while ((item = m_shotLayout->takeAt(0)) != nullptr) {
        if (item->widget()) item->widget()->deleteLater();
        delete item;
    }
    for (int i = 0; i < m_images.size(); ++i) {
        auto* cell = new QWidget(m_shotStrip);
        auto* cl = new QVBoxLayout(cell);
        cl->setContentsMargins(0, 0, 0, 0);
        cl->setSpacing(3);
        auto* thumb = new QLabel(cell);
        thumb->setPixmap(QPixmap::fromImage(m_images.at(i).scaled(150, 88, Qt::KeepAspectRatio,
                                                                 Qt::SmoothTransformation)));
        thumb->setFixedSize(150, 88);
        thumb->setStyleSheet(QStringLiteral("border:1px solid #cfd8e8;background:#fff;"));
        cl->addWidget(thumb);
        auto* row = new QHBoxLayout();
        auto* edit = new QPushButton(QStringLiteral("Edit"), cell);
        auto* del = new QPushButton(QStringLiteral("×"), cell);
        del->setFixedWidth(28);
        row->addWidget(edit);
        row->addWidget(del);
        cl->addLayout(row);
        connect(edit, &QPushButton::clicked, this, [this, i] {
            SnapshotEditor ed(m_images.at(i), this);
            if (ed.exec() == QDialog::Accepted) { m_images[i] = ed.result(); refreshShots(); }
        });
        connect(del, &QPushButton::clicked, this, [this, i] {
            if (i >= 0 && i < m_images.size()) { m_images.removeAt(i); refreshShots(); }
        });
        m_shotLayout->addWidget(cell);
    }
    m_shotLayout->addStretch();
    m_shotInfo->setText(QStringLiteral("%1 / 3 snapshots · pen + cover available · compressed to WebP "
                                       "(≤ 2 MB each) before sending").arg(m_images.size()));
    if (m_snapBtn) m_snapBtn->setEnabled(m_images.size() < Feedback::kMaxImages);
}

void FeedbackDialog::onRecordClicked()
{
    if (m_recorder->isRecording()) {
        m_recorder->stop();
        m_recordBtn->setEnabled(false);
        m_videoInfo->setText(QStringLiteral("Preparing the clip in the background…"));
        return;
    }
    QWidget* w = mainWindowWidget();
    if (!w) return;
    m_playTimer->stop();
    m_clipPath.clear();
    m_framesDir.clear();
    m_playFrames.clear();
    m_clipBytes = 0;
    m_clipSeconds = 0.0;
    if (!m_recorder->start(w)) {
        showStatus(QStringLiteral("Could not start recording."), true);
        return;
    }
    m_recordBtn->setText(QStringLiteral("Stop recording"));
    m_videoInfo->setText(QStringLiteral("Recording the app window — 0.0 s / 60 s · 720p"));
    showStatus(QString(), false);
}

void FeedbackDialog::onRecorderProgress(double seconds, qint64 bytes)
{
    m_videoInfo->setText(QStringLiteral("Recording the app window — %1 s / 60 s · %2")
                             .arg(seconds, 0, 'f', 1).arg(humanBytes(bytes)));
}

void FeedbackDialog::onRecorderFinished(const QString& path, qint64 bytes, double seconds,
                                        int frameCount, const QString& framesDir)
{
    m_clipPath = path;
    m_clipBytes = bytes;
    m_clipSeconds = seconds;
    m_framesDir = framesDir;
    m_playFrames.clear();
    if (!framesDir.isEmpty()) {
        const QStringList names = QDir(framesDir).entryList({QStringLiteral("f*.jpg")},
                                                           QDir::Files, QDir::Name);
        for (const QString& n : names) m_playFrames << (framesDir + QLatin1Char('/') + n);
    }
    refreshVideo();
    showStatus(QString(), false);
    Q_UNUSED(frameCount);
}

void FeedbackDialog::onRecorderFailed(const QString& message)
{
    m_clipPath.clear();
    m_clipBytes = 0;
    m_clipSeconds = 0.0;
    refreshVideo();
    showStatus(message, true);
}

void FeedbackDialog::refreshVideo()
{
    if (!m_videoInfo) return;
    m_recordBtn->setEnabled(true);
    if (m_clipPath.isEmpty()) {
        m_recordBtn->setText(QStringLiteral("Record window (max 60 s)"));
        m_videoInfo->setText(QStringLiteral("No clip. Record the app window at 720p; up to 60 s and 25 MB. "
                                            "You can watch it again before sending."));
        m_preview->setText(QStringLiteral("No clip"));
        m_preview->setPixmap(QPixmap());
        m_playBtn->setEnabled(false);
        m_removeClipBtn->setEnabled(false);
        return;
    }
    m_recordBtn->setText(QStringLiteral("Record again"));
    m_videoInfo->setText(QStringLiteral("Clip ready: %1 s · %2 · 1280×720 · %3 frames. "
                                        "Use Play preview to watch it before sending.")
                             .arg(m_clipSeconds, 0, 'f', 1).arg(humanBytes(m_clipBytes))
                             .arg(m_playFrames.size()));
    m_playBtn->setEnabled(!m_playFrames.isEmpty());
    m_removeClipBtn->setEnabled(true);
    if (!m_playFrames.isEmpty()) {
        QImage first(m_playFrames.first());
        m_preview->setPixmap(QPixmap::fromImage(first.scaled(m_preview->size(), Qt::KeepAspectRatio,
                                                            Qt::SmoothTransformation)));
    }
}

void FeedbackDialog::onPlayPreview()
{
    if (m_playFrames.isEmpty()) return;
    if (m_playTimer->isActive()) {
        m_playTimer->stop();
        m_playBtn->setText(QStringLiteral("Play preview"));
        return;
    }
    m_playIndex = 0;
    m_playBtn->setText(QStringLiteral("Pause preview"));
    m_playTimer->start();
    onPlayTick();
}

void FeedbackDialog::onPlayTick()
{
    if (m_playIndex >= m_playFrames.size()) {
        m_playTimer->stop();
        m_playBtn->setText(QStringLiteral("Play preview"));
        return;
    }
    QImage im(m_playFrames.at(m_playIndex++));
    if (!im.isNull())
        m_preview->setPixmap(QPixmap::fromImage(im.scaled(m_preview->size(), Qt::KeepAspectRatio,
                                                         Qt::SmoothTransformation)));
}

void FeedbackDialog::onRemoveClip()
{
    m_playTimer->stop();
    m_clipPath.clear();
    m_framesDir.clear();
    m_playFrames.clear();
    m_clipBytes = 0;
    m_clipSeconds = 0.0;
    refreshVideo();
}

// ---------------------------------------------------------------------------
void FeedbackDialog::showStatus(const QString& text, bool bad)
{
    if (!m_status) return;
    m_status->setText(text);
    m_status->setStyleSheet(bad ? QStringLiteral("color:#b4232a;font-size:11px;font-weight:600;")
                                : QStringLiteral("color:#5c687c;font-size:11px;"));
}

void FeedbackDialog::setBusy(bool busy)
{
    m_busy = busy;
    if (m_sendBtn) { m_sendBtn->setEnabled(!busy); m_sendBtn->setText(busy ? QStringLiteral("Sending…") : QStringLiteral("Send feedback")); }
    if (m_snapBtn) m_snapBtn->setEnabled(!busy && m_images.size() < Feedback::kMaxImages);
    if (m_recordBtn) m_recordBtn->setEnabled(!busy);
}

void FeedbackDialog::onSend() { submit(true); }

void FeedbackDialog::submit(bool withAttachments)
{
    if (m_busy) return;
    const QString desc = m_desc->toPlainText().trimmed();
    if (desc.size() < 10) {
        showStatus(QStringLiteral("Please describe it in a sentence or two (at least 10 characters)."), true);
        return;
    }
    if (desc.size() > Feedback::kMaxDescription) {
        showStatus(QStringLiteral("Please keep the description under 5,000 characters."), true);
        return;
    }
    // W1 API.md §2 / §7.4: block oversized video BEFORE any request is made.
    if (withAttachments && !m_clipPath.isEmpty()
        && (m_clipBytes > Feedback::kMaxVideoBytes || m_clipSeconds > Feedback::kMaxVideoSeconds)) {
        showStatus(QStringLiteral("Video must be 60 s or shorter and 25 MB or less — nothing was sent."), true);
        return;
    }
    if (m_token.isEmpty()) {
        m_stack->setCurrentIndex(0);
        m_signInStatus->setText(QStringLiteral("Please sign in before sending feedback."));
        return;
    }

    int typeIdx = m_typeGroup ? m_typeGroup->checkedId() : 0;
    if (typeIdx < 0 || typeIdx > 2) typeIdx = 0;
    setBusy(true);
    showStatus(QStringLiteral("Sending… images and video are compressed in the background."), false);

    m_service->submit(m_token, QString::fromLatin1(kTypes[typeIdx]), desc,
                      m_version->text(), m_public->isChecked(), survey(),
                      withAttachments ? m_images : QList<QImage>(),
                      withAttachments ? m_clipPath : QString(),
                      [this](const Feedback::SubmitResult& r) { onSubmitted(r); });
}

void FeedbackDialog::onSubmitted(const Feedback::SubmitResult& result)
{
    // Hidden acceptance probe: record the exact server outcome for the report.
    m_probeFinished = true;
    m_probeLastResult = QStringLiteral("ok=%1 http=%2 code=%3 id=%4 msg=%5")
                            .arg(result.ok ? 1 : 0)
                            .arg(result.httpStatus)
                            .arg(result.errorCode)
                            .arg(result.data.value(QStringLiteral("id")).toInt())
                            .arg(result.message);
    setBusy(false);
    if (result.ok) {
        m_stack->setCurrentIndex(2);
        setWindowTitle(QStringLiteral("Feedback sent — TorReader PDF"));
        return;
    }
    // 401 expired: sign in once more, retry exactly once (W1 API.md §1 / §7.6).
    if (result.httpStatus == 401 && result.errorCode == QLatin1String("expired") && !m_retried) {
        m_retried = true;
        m_retryPending = true;
        m_stack->setCurrentIndex(0);
        m_signInStatus->setText(QStringLiteral("Your session expired. Sign in once more to send your feedback."));
        return;
    }
    // 507 / ops limit: text still goes through; offer to resend without files.
    if (result.errorCode == QLatin1String("storage_full")
        || result.errorCode == QLatin1String("ops_limit_reached")) {
        const int rc = QMessageBox::question(
            this, QStringLiteral("Attachments are paused"),
            result.message + QStringLiteral("\n\nSend the text without the image/video now?"),
            QMessageBox::Yes | QMessageBox::No, QMessageBox::Yes);
        if (rc == QMessageBox::Yes) { submit(false); return; }
    }
    showStatus(result.message, true);
}

// ---------------------------------------------------------------------------
void FeedbackDialog::probeSetToken(const QString& token)
{
    m_token = token;
    showForm();
    loadQuestions();
}

void FeedbackDialog::probeAddSnapshot(const QImage& image)
{
    if (m_images.size() < Feedback::kMaxImages && !image.isNull()) {
        m_images.append(image);
        refreshShots();
    }
}

void FeedbackDialog::probeSetClip(const QString& path, qint64 bytes, double seconds,
                                 const QString& framesDir)
{
    m_clipPath = path;
    m_clipBytes = bytes;
    m_clipSeconds = seconds;
    m_framesDir = framesDir;
    m_playFrames.clear();
    if (!framesDir.isEmpty()) {
        const QStringList names = QDir(framesDir).entryList({QStringLiteral("f*.jpg")},
                                                           QDir::Files, QDir::Name);
        for (const QString& n : names) m_playFrames << (framesDir + QLatin1Char('/') + n);
    }
    refreshVideo();
}

void FeedbackDialog::probeSetDescription(const QString& text)
{
    if (m_desc) m_desc->setPlainText(text);
}

void FeedbackDialog::probeSend()
{
    m_probeFinished = false;
    m_probeLastResult.clear();
    onSend();
}

} // namespace FeedbackUi
