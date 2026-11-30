#include "FeedbackService.h"
#include "FeedbackPk.h"     // publishable key only — generated from ai-team/.env

#include <webp/encode.h>

#include <QAbstractSocket>
#include <QCoreApplication>
#include <QDir>
#include <QFile>
#include <QFuture>
#include <QFutureWatcher>
#include <QHostAddress>
#include <QJsonDocument>
#include <QNetworkAccessManager>
#include <QNetworkProxy>
#include <QNetworkProxyFactory>
#include <QNetworkRequest>
#include <QSslSocket>
#include <QPointer>
#include <QStandardPaths>
#include <QTcpServer>
#include <QTcpSocket>
#include <QTimer>
#include <QUuid>
#include <QUrl>
#include <QtConcurrent>

#include <atomic>
#include <memory>

#ifndef FELIXPDF_VERSION
#define FELIXPDF_VERSION "2.5.0"
#endif
#ifndef TR_FEEDBACK_PK
#define TR_FEEDBACK_PK ""
#endif
#ifndef TR_FEEDBACK_API
#define TR_FEEDBACK_API "https://torreader.cloud/api/community"
#endif

namespace Feedback {
namespace {

std::atomic<int> g_requests{0};

// Local-only diagnostic. Never uploaded, never stored in the feedback payload.
bool netDebug() { return qEnvironmentVariableIsSet("TORREADER_FEEDBACK_DEBUG"); }

void logNetwork(const char* where, const QUrl& url, QNetworkReply* r)
{
    if (!netDebug() || !r) return;
    const QNetworkProxy p = QNetworkProxyFactory::proxyForQuery(QNetworkProxyQuery(url)).value(0);
    fprintf(stderr,
            "A1_NET_DBG %s host=%s err=%d str=\"%s\" http=%d proxy_type=%d proxy=%s:%d ssl=%d\n",
            where, url.host().toUtf8().constData(), int(r->error()),
            r->errorString().toUtf8().constData(),
            r->attribute(QNetworkRequest::HttpStatusCodeAttribute).toInt(),
            int(p.type()), p.hostName().toUtf8().constData(), int(p.port()),
            QSslSocket::supportsSsl() ? 1 : 0);
    fflush(stderr);
}

QString confValue(const QString& key, const QString& fallback)
{
    // 1) explicit runtime override (hidden acceptance probes only)
    const QByteArray env = qgetenv(key == QLatin1String("pk")
                                   ? "TORREADER_FEEDBACK_PK" : "TORREADER_FEEDBACK_API");
    if (!env.isEmpty()) return QString::fromUtf8(env);

    // 2) feedback.conf next to the exe (ships with the portable package)
    const QString conf = QCoreApplication::applicationDirPath() + QStringLiteral("/feedback.conf");
    QFile f(conf);
    if (f.open(QIODevice::ReadOnly | QIODevice::Text)) {
        while (!f.atEnd()) {
            const QString line = QString::fromUtf8(f.readLine()).trimmed();
            if (line.startsWith(QLatin1Char('#')) || !line.contains(QLatin1Char('='))) continue;
            const QString k = line.section(QLatin1Char('='), 0, 0).trimmed();
            const QString v = line.section(QLatin1Char('='), 1).trimmed();
            if (k == key && !v.isEmpty()) return v;
        }
    }
    return fallback;
}

QString decodeFrontendApi(const QString& pk)
{
    QString raw = pk;
    for (const QString& prefix : {QStringLiteral("pk_test_"), QStringLiteral("pk_live_")}) {
        if (raw.startsWith(prefix)) { raw = raw.mid(prefix.size()); break; }
    }
    raw.remove(QLatin1Char('$'));
    while (raw.size() % 4) raw.append(QLatin1Char('='));
    const QByteArray b = QByteArray::fromBase64(raw.toUtf8(), QByteArray::Base64UrlEncoding);
    QString host = QString::fromUtf8(b);
    host.remove(QLatin1Char('$'));
    return host.trimmed();
}

QByteArray jsonField(const QByteArray& boundary, const QString& name, const QString& value)
{
    QByteArray out;
    out += "--" + boundary + "\r\n";
    out += "Content-Disposition: form-data; name=\"" + name.toUtf8() + "\"\r\n\r\n";
    out += value.toUtf8() + "\r\n";
    return out;
}

QByteArray fileField(const QByteArray& boundary, const QString& name,
                     const QString& fileName, const QString& mime, const QByteArray& data)
{
    QByteArray out;
    out += "--" + boundary + "\r\n";
    out += "Content-Disposition: form-data; name=\"" + name.toUtf8()
           + "\"; filename=\"" + fileName.toUtf8() + "\"\r\n";
    out += "Content-Type: " + mime.toUtf8() + "\r\n\r\n";
    out += data + "\r\n";
    return out;
}

SubmitResult resultFromReply(QNetworkReply* reply, const QByteArray& body, bool ok)
{
    SubmitResult r;
    r.httpStatus = reply->attribute(QNetworkRequest::HttpStatusCodeAttribute).toInt();
    const QJsonDocument doc = QJsonDocument::fromJson(body);
    if (doc.isObject()) {
        r.data = doc.object();
        r.errorCode = r.data.value(QStringLiteral("error")).toString();
        r.message = r.data.value(QStringLiteral("message")).toString();
    }
    r.ok = ok && r.data.value(QStringLiteral("ok")).toBool();
    if (r.message.isEmpty())
        r.message = ok ? QStringLiteral("Thanks! We read every message.")
                       : QStringLiteral("Can't reach TorReader right now. Check your connection and try again — nothing was sent.");
    return r;
}

} // namespace

QString apiBase() { return confValue(QStringLiteral("api"), QLatin1String(TR_FEEDBACK_API)); }
QString publishableKey() { return confValue(QStringLiteral("pk"), QLatin1String(TR_FEEDBACK_PK)); }
QString frontendApi() { return decodeFrontendApi(publishableKey()); }
QString appVersion() { return QStringLiteral(FELIXPDF_VERSION); }
QString userAgent()
{
    return QStringLiteral("Mozilla/5.0 (Windows NT 10.0; Win64; x64) AppleWebKit/537.36 "
                          "(KHTML, like Gecko) Chrome/131.0 Safari/537.36 TorReaderPDF/") + appVersion();
}

int Service::requestCount() { return g_requests.load(); }
void Service::resetRequestCount() { g_requests.store(0); }

// ---------------------------------------------------------------------------
QByteArray encodeWebP(const QImage& src, int maxBytes)
{
    if (src.isNull()) return {};
    QImage im = src.convertToFormat(QImage::Format_RGBA8888);
    // W1's server re-compresses anyway; keep the long edge <= 2000 px first.
    if (qMax(im.width(), im.height()) > 2000)
        im = im.scaled(2000, 2000, Qt::KeepAspectRatio, Qt::SmoothTransformation)
                .convertToFormat(QImage::Format_RGBA8888);

    QByteArray out;
    for (float q = 0.86f; q >= 0.28f; q -= 0.12f) {
        uint8_t* enc = nullptr;
        const size_t n = WebPEncodeRGBA(im.constBits(), im.width(), im.height(),
                                        int(im.bytesPerLine()), q, &enc);
        if (n && enc) {
            out = QByteArray(reinterpret_cast<const char*>(enc), int(n));
            WebPFree(enc);
        }
        if (!out.isEmpty() && out.size() <= maxBytes) break;
    }
    if (out.size() > maxBytes) {
        QImage smaller = im.scaled(im.width() / 2, im.height() / 2, Qt::KeepAspectRatio,
                                   Qt::SmoothTransformation).convertToFormat(QImage::Format_RGBA8888);
        if (!smaller.isNull()) {
            uint8_t* enc = nullptr;
            const size_t n = WebPEncodeRGBA(smaller.constBits(), smaller.width(), smaller.height(),
                                            int(smaller.bytesPerLine()), 0.55f, &enc);
            if (n && enc) { out = QByteArray(reinterpret_cast<const char*>(enc), int(n)); WebPFree(enc); }
        }
    }
    return out;
}

QByteArray buildMultipart(const QByteArray& boundary, const QMap<QString, QString>& fields,
                          const QList<QByteArray>& images, const QByteArray& video,
                          const QString& videoFileName, const QString& videoMime)
{
    QByteArray body;
    for (auto it = fields.constBegin(); it != fields.constEnd(); ++it)
        body += jsonField(boundary, it.key(), it.value());
    for (int i = 0; i < images.size(); ++i)
        body += fileField(boundary, QStringLiteral("image%1").arg(i),
                          QStringLiteral("shot%1.webp").arg(i),
                          QStringLiteral("image/webp"), images.at(i));
    if (!video.isEmpty())
        body += fileField(boundary, QStringLiteral("video"), videoFileName, videoMime, video);
    body += "--" + boundary + "--\r\n";
    return body;
}

// ---------------------------------------------------------------------------
// W1 src/static/community.js loadClerk(): same bundle, same key attribute,
// same session.getToken() contract. No Microsoft, no bimid.
QString signInPageHtml()
{
    static const char* kPage = R"HTML(<!doctype html>
<html lang="en"><head><meta charset="utf-8"><meta name="viewport" content="width=device-width,initial-scale=1">
<title>Sign in to TorReader PDF</title>
<style>
 body{font-family:"Segoe UI",system-ui,sans-serif;background:#f5f7fb;color:#172033;margin:0;
      display:flex;align-items:center;justify-content:center;min-height:100vh}
 .card{background:#fff;border:1px solid #e2e7f0;border-radius:16px;padding:34px 40px;
       box-shadow:0 14px 44px rgba(16,32,64,.10);text-align:center;max-width:420px}
 h1{font-size:20px;margin:0 0 10px}
 p{color:#5c687c;font-size:13px;line-height:1.6}
 .bubble{width:46px;height:46px;margin:0 auto 12px;border-radius:14px;background:#2457d6;
         color:#fff;font-size:24px;line-height:46px}
 button{margin-top:14px;border:0;border-radius:9px;padding:11px 24px;font-size:14px;
        background:#2457d6;color:#fff;cursor:pointer}
 #clerk-root{margin-top:8px}
 #status{margin-top:14px;font-size:12px;color:#5c687c;min-height:20px}
 .ok{color:#12805c!important;font-weight:600}
</style></head><body>
<div class="card">
 <div class="bubble">&#128172;</div>
 <h1>Sign in to TorReader PDF</h1>
 <p>Sign in with email, Google, GitHub or X to send feedback.<br>
    Your browser will hand the app a short-lived session token; come back to the app afterwards.</p>
 <div id="clerk-root"></div>
 <button id="signin-btn" type="button">Sign in</button>
 <div id="status">Waiting for the secure sign-in window&hellip;</div>
</div>
<script>
var PK="__PK__", FAPI="__FAPI__", delivered=false;
function deliver(session){
  if(delivered||!session) return; delivered=true;
  session.getToken().then(function(tok){
    return fetch('/token',{method:'POST',headers:{'Content-Type':'application/json'},
                           body:JSON.stringify({token:tok})});
  }).then(function(){
    document.getElementById('status').className='ok';
    document.getElementById('status').textContent='Signed in. You can close this tab and return to TorReader PDF.';
  }).catch(function(e){
    delivered=false;
    document.getElementById('status').textContent='Could not finish sign-in: '+e.message;
  });
}
function loadClerk(){
  if(window.__communityClerk) return;
  document.getElementById('status').textContent='Loading secure sign-in…';
  var sc=document.createElement('script');
  sc.src='https://'+FAPI+'/npm/@clerk/clerk-js@5/dist/clerk.browser.js';
  sc.async=true; sc.crossOrigin='anonymous';
  sc.setAttribute('data-clerk-publishable-key',PK);
  sc.onload=function(){
    var clerk=window.Clerk;
    if(!clerk||!clerk.load){document.getElementById('status').textContent='Clerk failed to load';return;}
    (clerk.loaded?Promise.resolve():clerk.load()).then(function(){
      window.__communityClerk=clerk;
      document.getElementById('status').textContent='Choose a sign-in method below.';
      clerk.addListener(function(r){ deliver(r.session||clerk.session); });
      if(clerk.session) deliver(clerk.session);
      try{ if(clerk.openSignIn) clerk.openSignIn({}); else clerk.redirectToSignIn(); }catch(e){}
    }).catch(function(e){document.getElementById('status').textContent='Clerk load error: '+e.message;});
  };
  sc.onerror=function(){document.getElementById('status').textContent='Could not load Clerk. Check your connection.';};
  document.head.appendChild(sc);
}
document.getElementById('signin-btn').addEventListener('click',loadClerk);
</script></body></html>)HTML";
    QString html = QString::fromUtf8(kPage);
    html.replace(QStringLiteral("__PK__"), publishableKey());
    html.replace(QStringLiteral("__FAPI__"), frontendApi());
    return html;
}

// ---------------------------------------------------------------------------
AuthServer::AuthServer(QObject* parent) : QObject(parent), m_server(new QTcpServer(this))
{
    connect(m_server, &QTcpServer::newConnection, this, &AuthServer::onNewConnection);
}

AuthServer::~AuthServer() { stop(); }

bool AuthServer::start(quint16 fixedPort)
{
    if (!m_server->listen(QHostAddress::LocalHost, fixedPort)) return false;
    m_port = m_server->serverPort();
    m_done = false;
    auto* timer = new QTimer(this);
    timer->setSingleShot(true);
    connect(timer, &QTimer::timeout, this, &AuthServer::onTimeout);
    timer->start(5 * 60 * 1000);
    return true;
}

QUrl AuthServer::signInUrl() const
{
    return QUrl(QStringLiteral("http://127.0.0.1:%1/").arg(m_port));
}

void AuthServer::stop()
{
    if (m_server && m_server->isListening()) m_server->close();
}

void AuthServer::onNewConnection()
{
    while (m_server->hasPendingConnections()) {
        QTcpSocket* s = m_server->nextPendingConnection();
        connect(s, &QTcpSocket::readyRead, this, &AuthServer::onReadyRead);
        connect(s, &QTcpSocket::disconnected, s, &QObject::deleteLater);
        s->setProperty("a1buf", QByteArray{});
        QTimer::singleShot(20000, s, [s] {
            if (s->state() != QAbstractSocket::UnconnectedState) s->disconnectFromHost();
        });
    }
}

void AuthServer::answer(QTcpSocket* socket, int code, const QByteArray& body, const QByteArray& type)
{
    const QByteArray reason = code == 200 ? "OK" : (code == 204 ? "No Content" : "Bad Request");
    QByteArray head = "HTTP/1.1 " + QByteArray::number(code) + " " + reason + "\r\n";
    head += "Content-Type: " + type + "\r\n";
    head += "Content-Length: " + QByteArray::number(body.size()) + "\r\n";
    head += "Cache-Control: no-store\r\nConnection: close\r\n\r\n";
    socket->write(head + body);
    socket->flush();
    socket->disconnectFromHost();
}

void AuthServer::finishWithToken(const QString& token, QTcpSocket* socket)
{
    if (m_done) { answer(socket, 200, "{\"ok\":true}", "application/json"); return; }
    m_done = true;
    m_token = token;
    answer(socket, 200, "{\"ok\":true}", "application/json");
    QTimer::singleShot(120, this, [this] {
        emit tokenReceived(m_token);
        stop();
    });
}

void AuthServer::onReadyRead()
{
    auto* socket = qobject_cast<QTcpSocket*>(sender());
    if (!socket) return;
    QByteArray buf = socket->property("a1buf").toByteArray();
    buf += socket->readAll();
    socket->setProperty("a1buf", buf);

    const int headerEnd = buf.indexOf("\r\n\r\n");
    if (headerEnd < 0) return;
    const QByteArray head = buf.left(headerEnd);
    const QByteArray first = head.left(head.indexOf('\n')).trimmed();
    const int lenPos = head.toLower().indexOf("content-length:");
    int contentLen = 0;
    if (lenPos >= 0) {
        const QByteArray line = head.mid(lenPos).left(head.mid(lenPos).indexOf('\n')).trimmed();
        contentLen = line.mid(line.indexOf(':') + 1).trimmed().toInt();
    }
    const QByteArray body = buf.mid(headerEnd + 4);
    if (first.startsWith("POST") && body.size() < contentLen) return; // wait for the rest

    if (first.startsWith("GET ") && first.contains("/favicon")) {
        answer(socket, 204, {}, "image/x-icon");
        return;
    }
    if (first.startsWith("GET ") && first.contains("/health")) {
        answer(socket, 200, "{\"ok\":true}", "application/json");
        return;
    }
    if (first.startsWith("POST") && first.contains("/token")) {
        const QJsonDocument doc = QJsonDocument::fromJson(body);
        const QString tok = doc.object().value(QStringLiteral("token")).toString();
        if (tok.startsWith(QLatin1String("ey"))) { finishWithToken(tok, socket); return; }
        answer(socket, 400, "{\"ok\":false}", "application/json");
        return;
    }
    // sign-in page — served only on loopback, one shot
    const QString page = m_pageOverride.isEmpty() ? signInPageHtml() : m_pageOverride;
    answer(socket, 200, page.toUtf8(), "text/html; charset=utf-8");
}

void AuthServer::onTimeout()
{
    if (m_done) return;
    m_done = true;
    stop();
    emit failed(QStringLiteral("Sign-in timed out. Please try again."));
}

// ---------------------------------------------------------------------------
Service::Service(QObject* parent) : QObject(parent), m_nam(new QNetworkAccessManager(this)) {}
Service::~Service() { abortAll(); }

QNetworkReply* Service::trackedPost(const QString& path, const QByteArray& body,
                                    const QString& contentType, const QString& token)
{
    QNetworkRequest req(QUrl(apiBase() + path));
    // W1's staging edge closes HTTP/2 streams on large multipart uploads
    // ("HTTP/2 protocol error"). Force HTTP/1.1 and a fresh connection for
    // every community request: a pooled/idle keep-alive socket can be closed
    // by the edge between /me/questions and the /feedback upload, which Qt
    // reported as "Unable to write" (QNetworkReply::UnknownNetworkError).
    req.setAttribute(QNetworkRequest::Http2AllowedAttribute, false);
    req.setAttribute(QNetworkRequest::Http2DirectAttribute, false);
    req.setRawHeader("Connection", "close");
    req.setRawHeader("User-Agent", userAgent().toUtf8());
    req.setRawHeader("Accept", "application/json");
    req.setHeader(QNetworkRequest::ContentTypeHeader, contentType);
    if (!token.isEmpty()) req.setRawHeader("Authorization", "Bearer " + token.toUtf8());
    req.setTransferTimeout(25000);
    ++g_requests;
    QNetworkReply* reply = m_nam->post(req, body);
    m_replies.append(QPointer<QNetworkReply>(reply));
    return reply;
}

void Service::abortAll()
{
    for (const QPointer<QNetworkReply>& p : m_replies)
        if (p && p->isRunning()) p->abort();
    m_replies.clear();
}

void Service::getQuestions(const QString& token, std::function<void(const QJsonArray&)> cb)
{
    if (token.isEmpty()) { cb({}); return; }
    QNetworkRequest req(QUrl(apiBase() + QStringLiteral("/me/questions")));
    req.setAttribute(QNetworkRequest::Http2AllowedAttribute, false);
    req.setAttribute(QNetworkRequest::Http2DirectAttribute, false);
    req.setRawHeader("Connection", "close");
    req.setRawHeader("User-Agent", userAgent().toUtf8());
    req.setRawHeader("Accept", "application/json");
    req.setRawHeader("Authorization", "Bearer " + token.toUtf8());
    req.setTransferTimeout(15000);
    ++g_requests;
    QNetworkReply* r = m_nam->get(req);
    m_replies.append(QPointer<QNetworkReply>(r));
    connect(r, &QNetworkReply::finished, this, [r, cb] {
        logNetwork("getQuestions", r->url(), r);
        const QByteArray b = r->readAll();
        const QJsonDocument d = QJsonDocument::fromJson(b);
        cb(d.object().value(QStringLiteral("questions")).toArray());
        r->deleteLater();
    });
}

void Service::postAnswer(const QString& token, int questionId, const QString& answer)
{
    if (token.isEmpty() || questionId <= 0 || answer.isEmpty()) return;
    QJsonObject o;
    o.insert(QStringLiteral("question_id"), questionId);
    o.insert(QStringLiteral("answer"), answer);
    QNetworkReply* r = trackedPost(QStringLiteral("/answers"),
                                   QJsonDocument(o).toJson(QJsonDocument::Compact),
                                   QStringLiteral("application/json"), token);
    connect(r, &QNetworkReply::finished, r, &QObject::deleteLater);
}

void Service::submit(const QString& token, const QString& type, const QString& description,
                     const QString& version, bool isPublic, const QJsonObject& survey,
                     const QList<QImage>& images, const QString& videoPath,
                     std::function<void(const SubmitResult&)> cb)
{
    const QByteArray boundary = "----TRA1" + QUuid::createUuid().toString(QUuid::WithoutBraces).toUtf8();
    QMap<QString, QString> fields;
    fields.insert(QStringLiteral("type"), type);
    fields.insert(QStringLiteral("app"), QStringLiteral("pdf"));
    fields.insert(QStringLiteral("app_version"), version.left(40));
    fields.insert(QStringLiteral("description"), description);
    fields.insert(QStringLiteral("public"), isPublic ? QStringLiteral("1") : QStringLiteral("0"));
    if (!survey.isEmpty())
        fields.insert(QStringLiteral("survey"), QString::fromUtf8(QJsonDocument(survey).toJson(QJsonDocument::Compact)));

    // WebP compression + multipart assembly happen off the GUI thread.
    auto* watcher = new QFutureWatcher<QByteArray>(this);
    QFuture<QByteArray> fut = QtConcurrent::run([boundary, fields, images, videoPath]() -> QByteArray {
        QList<QByteArray> webp;
        for (const QImage& im : images) {
            QByteArray b = encodeWebP(im);
            if (!b.isEmpty() && b.size() <= kMaxImageBytes) webp.append(b);
        }
        QByteArray video;
        QString videoName = QStringLiteral("clip.mp4");
        QString videoMime = QStringLiteral("video/mp4");
        if (!videoPath.isEmpty() && QFile::exists(videoPath)) {
            QFile f(videoPath);
            if (f.open(QIODevice::ReadOnly) && f.size() <= kMaxVideoBytes) video = f.readAll();
            if (videoPath.endsWith(QLatin1String(".webm"), Qt::CaseInsensitive)) {
                videoName = QStringLiteral("clip.webm"); videoMime = QStringLiteral("video/webm");
            } else if (videoPath.endsWith(QLatin1String(".avi"), Qt::CaseInsensitive)) {
                videoName = QStringLiteral("clip.avi"); videoMime = QStringLiteral("video/x-msvideo");
            } else if (videoPath.endsWith(QLatin1String(".mov"), Qt::CaseInsensitive)) {
                videoName = QStringLiteral("clip.mov"); videoMime = QStringLiteral("video/quicktime");
            }
        }
        const QByteArray body = buildMultipart(boundary, fields, webp, video,
                                               videoName, videoMime);
        if (netDebug()) {
            int webpBytes = 0;
            for (const QByteArray& b : webp) webpBytes += b.size();
            fprintf(stderr, "A1_MULTIPART images=%d webp_bytes=%d video_bytes=%d body_bytes=%d\n",
                    webp.size(), webpBytes, video.size(), body.size());
            fflush(stderr);
        }
        return body;
    });
    connect(watcher, &QFutureWatcher<QByteArray>::finished, this,
            [this, watcher, boundary, token, cb]() {
        const QByteArray body = watcher->result();
        watcher->deleteLater();
        doPost(QStringLiteral("/feedback"), body,
               QStringLiteral("multipart/form-data; boundary=") + QString::fromUtf8(boundary),
               token, cb, true);
    });
    watcher->setFuture(fut);
}

void Service::doPost(const QString& path, const QByteArray& body, const QString& contentType,
                     const QString& token, std::function<void(const SubmitResult&)> cb, bool isSubmit)
{
    QNetworkReply* r = trackedPost(path, body, contentType, token);
    QPointer<QNetworkReply> rp(r);
    auto done = std::make_shared<bool>(false);
    auto* timeout = new QTimer(this);
    timeout->setSingleShot(true);

    auto finish = [this, rp, cb, done, isSubmit, timeout](const SubmitResult& res) {
        if (*done) return;
        *done = true;
        timeout->stop();
        timeout->deleteLater();
        if (isSubmit && res.httpStatus == 401 && res.errorCode == QLatin1String("expired"))
            emit tokenExpired();
        if (isSubmit && (res.errorCode == QLatin1String("storage_full") ||
                         res.errorCode == QLatin1String("ops_limit_reached")))
            emit attachmentsPaused(res.message);
        cb(res);
        if (rp) rp->deleteLater();
    };

    connect(r, &QNetworkReply::finished, this, [rp, finish] {
        if (!rp) return;
        logNetwork("post", rp->url(), rp.data());
        const QByteArray b = rp->readAll();
        const bool ok = rp->error() == QNetworkReply::NoError;
        finish(resultFromReply(rp.data(), b, ok));
    });
    connect(timeout, &QTimer::timeout, this, [rp, finish] {
        if (rp && rp->isRunning()) rp->abort();
        SubmitResult res;
        res.message = QStringLiteral("Can't reach TorReader right now. Check your connection and try again — nothing was sent.");
        finish(res);
    });
    timeout->start(25000);
}

} // namespace Feedback
