#pragma once
#include <QColor>
#include <QJsonObject>
#include <QPointF>
#include <QString>
#include <QVector>
#include <memory>
class QTemporaryDir;

namespace crosscheck {
enum class Status { Match, Mismatch, Review };
QString statusName(Status status);
QColor statusColor(Status status);
struct Pin {
    int page = -1; // zero-based; x/y are native, unrotated PDF points
    QPointF point;
    bool present() const { return page >= 0; }
};
struct Pair {
    QString id, title, note, creator, created, modified;
    int number = 1;
    Status status = Status::Review;
    Pin a, b;
    QColor color() const { return statusColor(status); }
};
struct ViewState {
    double zoom = 1.0;
    int page = 0;
    QPointF center; // normalized display point, including /Rotate and crop
};
struct Project {
    QString pathA, pathB, nameA, nameB;
    QVector<Pair> pairs;
    ViewState viewA, viewB;
    std::shared_ptr<QTemporaryDir> extracted; // keeps embedded PDFs alive
};
QJsonObject toJson(const Project& project);
bool save(const Project& project, const QString& path, QString* error);
bool load(const QString& path, Project* project, QString* error);
bool exportTable(const Project& project, const QString& path, bool xlsx, QString* error);
bool exportPdf(const Project& project, bool sideB, const QString& output, QString* error);
}
