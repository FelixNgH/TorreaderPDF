#pragma once
#include <QLocalServer>
#include <QLockFile>
#include <QStringList>
#include <functional>

class SingleInstance {
public:
    enum Result { Primary, Forwarded, Failed };
    explicit SingleInstance(const QString& name);
    Result start(const QStringList& files);
    void onOpen(std::function<void(const QStringList&)> handler);
    static QString userName();

private:
    QString m_name;
    QLockFile m_lock;
    QLocalServer m_server;
    QStringList m_pending;
    std::function<void(const QStringList&)> m_open;
};
