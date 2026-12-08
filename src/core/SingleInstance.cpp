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
#include <cstdio>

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
    QElapsedTimer elapsed; elapsed.start();
    int connectAttempts = 0;
    qint64 messageBytes = 0;
    qint64 ackBytes = 0;
    auto lastSocketError = QLocalSocket::UnknownSocketError;
    const auto fail = [&](const char* stage, const QLocalSocket* socket = nullptr) {
        // stderr is available before the GUI/logger exists, including Explorer forwarding.
        // Record transport state only; document paths and ACK payloads are not needed.
        fprintf(stderr, "[instance] failed stage=%s elapsed_ms=%lld lock_error=%d "
                "server_error=%d socket_error=%d socket_state=%d connect_attempts=%d "
                "message_bytes=%lld bytes_pending=%lld ack_bytes=%lld lock_path_directory=%d\n",
                stage, static_cast<long long>(elapsed.elapsed()), int(m_lock.error()),
                int(m_server.serverError()), int(socket ? socket->error() : lastSocketError),
                int(socket ? socket->state() : QLocalSocket::UnconnectedState), connectAttempts,
                static_cast<long long>(messageBytes),
                static_cast<long long>(socket ? socket->bytesToWrite() : 0),
                static_cast<long long>(socket ? qMax(ackBytes, socket->bytesAvailable()) : ackBytes),
                int(QFileInfo(m_lock.fileName()).isDir()));
        fflush(stderr);
        return Failed;
    };
    const auto listenAsPrimary = [&] {
        // Only the lock owner may remove a stale socket left by a crashed process.
        QLocalServer::removeServer(m_name);
        return m_server.listen(m_name) ? Primary : fail("listen");
    };
    if (m_lock.tryLock()) return listenAsPrimary();
    QJsonArray paths;
    for (const auto& file : files) paths.append(QFileInfo(file).absoluteFilePath());
    const auto message = QJsonDocument(paths).toJson(QJsonDocument::Compact) + '\n';
    messageBytes = message.size();
    if (paths.size() > 128 || message.size() > 1024 * 1024) return fail("message-limit");
    QElapsedTimer deadline; deadline.start();
    while (deadline.elapsed() < 5000) {
        QLocalSocket socket;
        ++connectAttempts;
        socket.connectToServer(m_name);
        if (!socket.waitForConnected(100)) {
            lastSocketError = socket.error();
            // The previous primary may finish closing during this launch. No
            // request has been sent, so taking its released lock cannot replay
            // an already accepted open. Never remove an endpoint without it.
            if (deadline.elapsed() < 5000 && m_lock.tryLock()) return listenAsPrimary();
            QThread::msleep(20);
            continue;
        }
        if (socket.write(message) != message.size()) return fail("write", &socket);
        QElapsedTimer writeDeadline; writeDeadline.start();
        while (socket.bytesToWrite() > 0) {
            const auto remaining = 1000 - writeDeadline.elapsed();
            if (remaining <= 0) return fail("write-timeout", &socket);
            // A fast server can acknowledge and disconnect inside this wait.
            // Check the remaining buffer rather than the wait's return value.
            socket.waitForBytesWritten(int(remaining));
        }
        QElapsedTimer ackDeadline; ackDeadline.start();
        while (!socket.canReadLine()) {
            const auto remaining = 5000 - ackDeadline.elapsed();
            if (remaining <= 0) return fail("ack-timeout", &socket);
            if (socket.state() == QLocalSocket::UnconnectedState) return fail("ack-disconnected", &socket);
            // readyRead may contain only part of a line; peer disconnect can
            // also make the wait return false with a complete ACK buffered.
            socket.waitForReadyRead(int(remaining));
        }
        const auto ack = socket.readLine();
        ackBytes = ack.size();
        return ack == "OK\n" ? Forwarded : fail("ack-invalid", &socket);
    }
    const bool lockObstructed = m_lock.error() != QLockFile::LockFailedError
        || QFileInfo(m_lock.fileName()).isDir();
    return fail(lockObstructed ? "lock" : "connect-timeout");
}

void SingleInstance::onOpen(std::function<void(const QStringList&)> handler) {
    m_open = std::move(handler);
    if (!m_pending.isEmpty()) {
        const auto pending = m_pending;
        m_pending.clear();
        m_open(pending);
    }
}
