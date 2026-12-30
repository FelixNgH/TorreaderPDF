#pragma once
#include <QObject>
#include <QString>
#include <QHash>

class QNetworkAccessManager;
class QTimer;

struct CacheEntry {
    QString translation;
    qint64 timestamp;
};

class Translator : public QObject {
    Q_OBJECT
public:
    explicit Translator(QObject* parent = nullptr);
    void translate(const QString& text);

signals:
    void finished(const QString& original, const QString& translation);
    void failed(const QString& error);

private:
    void addToCache(const QString& key, const QString& translation);
    void loadCacheFromDisk();
    void saveCacheToDisk();

    QNetworkAccessManager* m_nam;
    QHash<QString, CacheEntry> m_cache;
    QTimer* m_cacheSaveTimer;
    QString m_diskCachePath;
    bool m_cacheLoaded = false;
};
