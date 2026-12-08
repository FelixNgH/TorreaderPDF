// SPDX-License-Identifier: LicenseRef-BBCreations-Proprietary
// Copyright (c) 2026 B&B Creations. All rights reserved.
#pragma once
#include <QtCore/QJsonObject>
#include <QtCore/QList>
#include <QtCore/QMap>
#include <QtCore/QPointer>
#include <QtCore/QString>
#include <QtGui/QAction>
#include <QtWidgets/QAbstractButton>
#include <QtWidgets/QWidget>

namespace TrCmd {

struct Info {
    QString id;        // vd "file.open"
    QString title;     // chữ hiển thị tiếng Anh, vd "Open"
    QString kind;      // "action" | "button" | "widget" | "declared"
    QString where;     // vị trí hiện tại, vd "toolbar", "sidebar.markup", "contextmenu.thumbnail", "shortcut", "panel.search"
    QString shortcut;  // vd "Ctrl+O" (có thể rỗng)
    QPointer<QObject> target;   // QAction* hoặc QAbstractButton* hoặc QWidget* (rỗng với "declared")
};

inline QMap<QString, Info>& store() { static QMap<QString, Info> s; return s; }
inline QMap<QString, QList<QPointer<QObject>>>& targets() { static QMap<QString, QList<QPointer<QObject>>> t; return t; }

inline void bindAction(QAction* a, const QString& id, const QString& where = QString()) {
    if (id.isEmpty() || !a) return;
    QString title = a->text();
    title.remove(QLatin1Char('&'));
    title = title.trimmed();
    if (title.isEmpty()) title = id;
    QString shortcut = a->shortcut().toString();

    if (!store().contains(id)) {
        Info inf;
        inf.id = id;
        inf.title = title;
        inf.kind = QStringLiteral("action");
        if (!where.isEmpty()) inf.where = where;
        inf.shortcut = shortcut;
        inf.target = a;
        store()[id] = inf;
    } else {
        Info& inf = store()[id];
        if (inf.kind == QStringLiteral("declared")) {
            inf.kind = QStringLiteral("action");
            inf.title = title;
            inf.shortcut = shortcut;
            inf.target = a;
            if (!where.isEmpty()) inf.where = where;
        }
    }

    if (a->objectName().isEmpty()) a->setObjectName(QStringLiteral("cmd.") + id);
    a->setProperty("cmdId", id);
    targets()[id].append(a);
}

inline void bindWidget(QWidget* w, const QString& id, const QString& title = QString(), const QString& where = QString()) {
    if (id.isEmpty() || !w) return;
    QString t = title;
    if (t.isEmpty()) {
        if (QAbstractButton* btn = qobject_cast<QAbstractButton*>(w)) {
            t = btn->text();
        }
        if (t.isEmpty()) t = w->toolTip();
        if (t.isEmpty()) t = id;
    }
    bool isButton = (qobject_cast<QAbstractButton*>(w) != nullptr);

    if (!store().contains(id)) {
        Info inf;
        inf.id = id;
        inf.title = t;
        inf.kind = isButton ? QStringLiteral("button") : QStringLiteral("widget");
        if (!where.isEmpty()) inf.where = where;
        inf.target = w;
        store()[id] = inf;
    } else {
        Info& inf = store()[id];
        if (inf.kind == QStringLiteral("declared")) {
            inf.kind = isButton ? QStringLiteral("button") : QStringLiteral("widget");
            inf.title = t;
            inf.target = w;
            if (!where.isEmpty()) inf.where = where;
        }
    }

    if (w->objectName().isEmpty()) w->setObjectName(QStringLiteral("cmd.") + id);
    w->setProperty("cmdId", id);
    targets()[id].append(w);
}

inline void declare(const QString& id, const QString& title, const QString& where, const QString& shortcut = QString()) {
    if (id.isEmpty()) return;
    if (!store().contains(id)) {
        Info inf;
        inf.id = id;
        inf.title = title;
        inf.kind = QStringLiteral("declared");
        inf.where = where;
        inf.shortcut = shortcut;
        inf.target = nullptr;
        store()[id] = inf;
    } else {
        Info& inf = store()[id];
        if (!where.isEmpty() && !inf.where.contains(where)) {
            if (!inf.where.isEmpty()) inf.where += QStringLiteral(", ") + where;
            else inf.where = where;
        }
    }
}

inline bool has(const QString& id) { return store().contains(id); }

inline QList<Info> all() { return store().values(); }

inline QList<QPointer<QObject>> targetsOf(const QString& id) {
    QList<QPointer<QObject>> out;
    const QList<QPointer<QObject>>& lst = targets().value(id);
    for (const QPointer<QObject>& p : lst) {
        if (!p.isNull()) out.append(p);
    }
    return out;
}

inline QJsonObject run(const QString& id) {
    QJsonObject obj;
    if (!store().contains(id)) {
        obj[QStringLiteral("ok")] = false;
        obj[QStringLiteral("id")] = id;
        obj[QStringLiteral("loi")] = QStringLiteral("khong co lenh");
        return obj;
    }

    QList<QPointer<QObject>> lst = targetsOf(id);
    if (lst.isEmpty()) {
        obj[QStringLiteral("ok")] = false;
        obj[QStringLiteral("id")] = id;
        obj[QStringLiteral("loi")] = QStringLiteral("lenh chua noi vao control");
        return obj;
    }

    for (const QPointer<QObject>& p : lst) {
        if (p.isNull()) continue;
        QAction* a = qobject_cast<QAction*>(p);
        if (a) {
            if (!a->isEnabled()) continue;
            a->trigger();
            obj[QStringLiteral("ok")] = true;
            obj[QStringLiteral("id")] = id;
            obj[QStringLiteral("kind")] = QStringLiteral("action");
            return obj;
        }
        QAbstractButton* b = qobject_cast<QAbstractButton*>(p);
        if (b) {
            if (!b->isEnabled()) continue;
            b->click();
            obj[QStringLiteral("ok")] = true;
            obj[QStringLiteral("id")] = id;
            obj[QStringLiteral("kind")] = QStringLiteral("button");
            return obj;
        }
    }

    obj[QStringLiteral("ok")] = false;
    obj[QStringLiteral("id")] = id;
    obj[QStringLiteral("loi")] = QStringLiteral("lenh dang bi vo hieu");
    return obj;
}

} // namespace TrCmd
