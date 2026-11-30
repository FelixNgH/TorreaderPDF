#include "SingleInstance.h"
#include <QCryptographicHash>
#include <QDir>
#include <QElapsedTimer>
#include <QFileInfo>
#include <QJsonArray>
#include <QJsonDocument>
#include <QLocalSocket>
#include <QStandardPaths>
#include <QThread>
#include <QTimer>

namespace {
QString instanceEndpoint(const QString& name) {
#ifdef Q_OS_UNIX
    // Unix sockets have a short path limit; TEMP can be long or differ between launches.
    return QDir(QStringLiteral("/tmp")).absoluteFilePath(name);
#else
    return name;
#endif
}

QString instanceLockPath(const QString& name) {
    const QString folder = QStandardPaths::writableLocation(QStandardPaths::GenericCacheLocation)
        + QStringLiteral("/TorReader/instances");
    QDir().mkpath(folder);
    return folder + '/' + QString::fromLatin1(
        QCryptographicHash::hash(name.toUtf8(), QCryptographicHash::Sha256).toHex()) + ".lock";
}
}

QString SingleInstance::userName() {
    const auto path = QStandardPaths::writableLocation(QStandardPaths::AppConfigLocation).toUtf8();
    return QStringLiteral("torreader-pdf-") + QString::fromLatin1(
        QCryptographicHash::hash(path, QCryptographicHash::Sha256).toHex().left(32));
}

SingleInstance::SingleInstance(const QString& name)
    : m_name(instanceEndpoint(name)), m_lock(instanceLockPath(name)) {
    m_lock.setStaleLockTime(0);
    m_server.setSocketOptions(QLocalServer::UserAccessOption);
    QObject::connect(&m_server, &QLocalServer::newConnection, &m_server, [this] {
        while (auto* socket = m_server.nextPendingConnection()) {
            socket->setReadBufferSize(1024 * 1024 + 1);
            QObject::connect(socket, &QLocalSocket::disconnected, socket, &QObject::deleteLater);
            QTimer::singleShot(5000, socket, [socket] { socket->abort(); socket->deleteLater(); });
            const auto receive = [this, socket] {
                if (socket->bytesAvailable() > 1024 * 1024) { socket->abort(); return; }
                if (!socket->canReadLine()) return;
                const auto document = QJsonDocument::fromJson(socket->readLine());
                if (!document.isArray() || document.array().size() > 128) { socket->abort(); return; }
                QStringList paths;
                for (const auto& value : document.array()) {
                    if (!value.isString() || !QFileInfo(value.toString()).isAbsolute()) {
                        socket->abort(); return;
                    }
                    paths.append(value.toString());
                }
                socket->write("OK\n");
                socket->flush();
                socket->disconnectFromServer();
                // A password/error dialog may keep openFile inside a nested event loop.
                QTimer::singleShot(0, &m_server, [this, paths] {
                    if (m_open) m_open(paths);
                    else m_pending.append(paths);
                });
            };
            QObject::connect(socket, &QLocalSocket::readyRead, socket, receive);
            if (socket->bytesAvailable()) receive();
        }
    });
}

SingleInstance::Result SingleInstance::start(const QStringList& files) {
    if (m_lock.tryLock()) {
        // Only the lock owner may remove a stale socket left by a crashed process.
        QLocalServer::removeServer(m_name);
        return m_server.listen(m_name) ? Primary : Failed;
    }
    QJsonArray paths;
    for (const auto& file : files) paths.append(QFileInfo(file).absoluteFilePath());
    const auto message = QJsonDocument(paths).toJson(QJsonDocument::Compact) + '\n';
    if (paths.size() > 128 || message.size() > 1024 * 1024) return Failed;
    QElapsedTimer deadline; deadline.start();
    while (deadline.elapsed() < 5000) {
        QLocalSocket socket;
        socket.connectToServer(m_name);
        if (!socket.waitForConnected(100)) { QThread::msleep(20); continue; }
        socket.write(message);
        if (!socket.waitForBytesWritten(1000)) return Failed;
        if (!socket.canReadLine() && !socket.waitForReadyRead(5000)) return Failed;
        return socket.readLine() == "OK\n" ? Forwarded : Failed;
    }
    return Failed;
}

void SingleInstance::onOpen(std::function<void(const QStringList&)> handler) {
    m_open = std::move(handler);
    if (!m_pending.isEmpty()) {
        const auto pending = m_pending;
        m_pending.clear();
        m_open(pending);
    }
}
