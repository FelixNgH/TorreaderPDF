// TR-A1 — the Feedback dialog for TorReader PDF.
// Page 0: "Sign in to send feedback" (Clerk via system browser + loopback).
// Page 1: one-screen form (W1 /api/community/feedback contract).
// Page 2: "Thanks! We read every message."
//
// English UI only. Nothing is sent except the fields the user can see here.
#pragma once

#include <QDialog>
#include <QImage>
#include <QJsonArray>
#include <QJsonObject>
#include <QList>
#include <QPointer>
#include <QString>
#include <QStringList>

class QButtonGroup;
class QCheckBox;
class QComboBox;
class QHBoxLayout;
class QLabel;
class QLineEdit;
class QPlainTextEdit;
class QPushButton;
class QStackedWidget;
class QTimer;
class QVBoxLayout;
class QWidget;

namespace Feedback {
class AuthServer;
class Recorder;
class Service;
struct SubmitResult;
}

namespace FeedbackUi {

class FeedbackDialog : public QDialog {
    Q_OBJECT
public:
    explicit FeedbackDialog(QWidget* mainWindow, QWidget* parent = nullptr);
    ~FeedbackDialog() override;

    // Hidden acceptance-probe helpers: drive the real widgets without opening a
    // browser or showing anything on the owner's screen.
    void probeSetToken(const QString& token);
    void probeAddSnapshot(const QImage& image);
    void probeSetClip(const QString& path, qint64 bytes, double seconds,
                      const QString& framesDir);
    void probeSetDescription(const QString& text);
    void probeSend();                       // click the real Send button path
    bool probeFinished() const { return m_probeFinished; }
    QString probeLastResult() const { return m_probeLastResult; }

private slots:
    void onSignInClicked();
    void onToken(const QString& token);
    void onAuthFailed(const QString& message);
    void onTakeSnapshot();
    void onRecordClicked();
    void onRecorderProgress(double seconds, qint64 bytes);
    void onRecorderFinished(const QString& path, qint64 bytes, double seconds,
                            int frameCount, const QString& framesDir);
    void onRecorderFailed(const QString& message);
    void onPlayPreview();
    void onPlayTick();
    void onRemoveClip();
    void onSend();
    void onSubmitted(const Feedback::SubmitResult& result);

private:
    void buildSignInPage();
    void buildFormPage();
    void buildSuccessPage();
    void showForm();
    void loadQuestions();
    void addQuestions(const QJsonArray& questions);
    void refreshShots();
    void refreshVideo();
    void setBusy(bool busy);
    QJsonObject survey() const;
    void submit(bool withAttachments);
    void showStatus(const QString& text, bool bad);
    QWidget* mainWindowWidget() const;

    QPointer<QWidget> m_main;
    QStackedWidget*   m_stack      = nullptr;
    Feedback::AuthServer* m_auth  = nullptr;
    Feedback::Service*    m_service = nullptr;
    Feedback::Recorder*   m_recorder = nullptr;

    // sign-in page
    QPushButton* m_signInBtn = nullptr;
    QLabel*      m_signInStatus = nullptr;

    // form page
    QButtonGroup*  m_typeGroup = nullptr;
    QPlainTextEdit* m_desc = nullptr;
    QLabel*        m_counter = nullptr;
    QLineEdit*     m_version = nullptr;
    QCheckBox*     m_public = nullptr;
    QWidget*       m_shotStrip = nullptr;
    QHBoxLayout*   m_shotLayout = nullptr;
    QLabel*        m_shotInfo = nullptr;
    QPushButton*   m_snapBtn = nullptr;
    QPushButton*   m_recordBtn = nullptr;
    QLabel*        m_videoInfo = nullptr;
    QLabel*        m_preview = nullptr;
    QPushButton*   m_playBtn = nullptr;
    QPushButton*   m_removeClipBtn = nullptr;
    QVBoxLayout*   m_surveyLayout = nullptr;
    QPushButton*   m_sendBtn = nullptr;
    QLabel*        m_status = nullptr;
    QLabel*        m_successText = nullptr;

    // state
    QString      m_token;
    QList<QImage> m_images;
    QJsonObject  m_survey;
    QString      m_clipPath;
    QString      m_framesDir;
    QStringList  m_playFrames;
    qint64       m_clipBytes = 0;
    double       m_clipSeconds = 0.0;
    int          m_playIndex = 0;
    QTimer*      m_playTimer = nullptr;
    bool         m_retryPending = false;
    bool         m_retried = false;
    bool         m_busy = false;
    bool         m_probeFinished = false;
    QString      m_probeLastResult;
};

} // namespace FeedbackUi
