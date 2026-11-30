// TR-A1 — Feedback in TorReader PDF 2.5.0.
// Reuses the W1 community API (D:/zc_lanes/TR-W1/API.md) and W1's Clerk
// browser sign-in code (src/static/community.js loadClerk/getToken).
// RULES: no network at all until the user clicks Feedback; no logs, no
// telemetry, no machine data. Only the fields the user sees are uploaded.
#pragma once

#include <QByteArray>
#include <QImage>
#include <QJsonArray>
#include <QJsonObject>
#include <QList>
#include <QMap>
#include <QNetworkReply>
#include <QObject>
#include <QPointer>
#include <QString>
#include <QUrl>
#include <functional>

class QNetworkAccessManager;
class QTcpServer;
class QTcpSocket;

namespace Feedback {

// ---- configuration (publishable key only; never a secret key) ----------------
QString apiBase();                 // env TORREADER_FEEDBACK_API, else feedback.conf, else staging
QString publishableKey();          // feedback.conf / env / compiled default
QString frontendApi();             // decoded from the publishable key (W1 pattern)
QString userAgent();               // browser-like; Cloudflare rejects bare UAs
QString appVersion();              // FELIXPDF_VERSION, user can clear it
QString signInPageHtml();          // Clerk widget page served by AuthServer

constexpr int    kMaxImages       = 3;
constexpr qint64 kMaxImageBytes   = 2LL * 1024 * 1024;
constexpr qint64 kMaxVideoBytes   = 25LL * 1024 * 1024;
constexpr int    kMaxVideoSeconds = 60;
constexpr int    kMaxDescription  = 5000;

// QImage -> WebP (libwebp), <= 2 MB. Safe to call on a worker thread.
QByteArray encodeWebP(const QImage& image, int maxBytes = int(kMaxImageBytes));

QByteArray buildMultipart(const QByteArray& boundary,
                          const QMap<QString, QString>& fields,
                          const QList<QByteArray>& images,
                          const QByteArray& video,
                          const QString& videoFileName,
                          const QString& videoMime);

// ---- browser sign-in (system browser -> loopback -> back to the app) ---------
// Same pattern as the Translate button: ask consent first, open the system
// browser, receive the short-lived session JWT on 127.0.0.1, come back to app.
class AuthServer : public QObject {
    Q_OBJECT
public:
    explicit AuthServer(QObject* parent = nullptr);
    ~AuthServer() override;

    bool start(quint16 fixedPort = 0);
    QUrl  signInUrl() const;
    void  stop();
    // Hidden acceptance probes only: serve a local test page through the real
    // loopback server so the app's own token-receiving path is exercised.
    void  setPageOverride(const QString& html) { m_pageOverride = html; }

signals:
    void tokenReceived(const QString& token);
    void failed(const QString& message);

private slots:
    void onNewConnection();
    void onReadyRead();
    void onTimeout();

private:
    void answer(QTcpSocket* socket, int code, const QByteArray& body, const QByteArray& type);
    void finishWithToken(const QString& token, QTcpSocket* socket);

    QTcpServer* m_server = nullptr;
    quint16     m_port   = 0;
    bool        m_done   = false;
    QString     m_token;
    QString     m_pageOverride;
};

struct SubmitResult {
    bool     ok         = false;
    int      httpStatus = 0;
    QString  errorCode;
    QString  message;
    QJsonObject data;
};

// ---- HTTP client (all calls asynchronous, nothing blocks the GUI) ------------
class Service : public QObject {
    Q_OBJECT
public:
    explicit Service(QObject* parent = nullptr);
    ~Service() override;

    static int  requestCount();          // proof: 0 until Feedback is clicked
    static void resetRequestCount();

    void getQuestions(const QString& token, std::function<void(const QJsonArray&)> cb);
    void postAnswer(const QString& token, int questionId, const QString& answer);

    // Images are WebP-compressed and the multipart body is assembled on a
    // worker thread; the POST itself is asynchronous.
    void submit(const QString& token,
                const QString& type, const QString& description,
                const QString& version, bool isPublic,
                const QJsonObject& survey,
                const QList<QImage>& images,
                const QString& videoPath,
                std::function<void(const SubmitResult&)> cb);

    void abortAll();

signals:
    void tokenExpired();                 // 401 expired: sign in once more, retry once
    void attachmentsPaused(const QString& message);

private:
    void doPost(const QString& path, const QByteArray& body, const QString& contentType,
                const QString& token, std::function<void(const SubmitResult&)> cb,
                bool isSubmit);
    QNetworkReply* trackedPost(const QString& path, const QByteArray& body,
                               const QString& contentType, const QString& token);

    QNetworkAccessManager* m_nam = nullptr;
    QList<QPointer<QNetworkReply>> m_replies;
};

} // namespace Feedback
