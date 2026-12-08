// SPDX-License-Identifier: LicenseRef-BBCreations-Proprietary
// Copyright (c) 2026 B&B Creations. All rights reserved.
#include "UiAutomation.h"
#include "MainWindow.h"
#include "ContinuousView.h"
#include "CommandRegistry.h"
#include "core/AppVersion.h"    // TR-BETA1 — TR_DISPLAY_VERSION cho tiêu đề ui-dump
#include "BrandTheme.h"
#include "AboutDialog.h"
#include "core/ExtFeatures.h"

#include <QtCore/QCoreApplication>
#include <QtCore/QMap>
#include <QtCore/QSet>
#include <QtCore/QJsonArray>
#include <QtCore/QJsonDocument>
#include <QtCore/QJsonObject>
#include <QtCore/QJsonParseError>
#include <QtCore/QFile>
#include <QtCore/QTimer>
#include <QtCore/QElapsedTimer>
#include <QtCore/QEventLoop>
#include <QtCore/QVector>
#include <QtCore/QDateTime>
#include <QtCore/QSettings>
#include <QtCore/QTemporaryDir>
#include <QtCore/QCryptographicHash>
#include <QtCore/QDir>
#include <QtCore/QScopeGuard>
#include <QtCore/QThreadPool>
#include <QtCore/QLibrary>
#include <memory>
#include <QtWidgets/QApplication>
#include <QtWidgets/QMenuBar>
#include <QtWidgets/QMenu>
#include <QtWidgets/QToolBar>
#include <QtWidgets/QStatusBar>
#include <QtWidgets/QTabBar>
#include <QtWidgets/QTabWidget>
#include <QtWidgets/QDockWidget>
#include <QtWidgets/QStackedWidget>
#include <QtWidgets/QAbstractButton>
#include <QtWidgets/QAbstractScrollArea>
#include <QtWidgets/QLineEdit>
#include <QtWidgets/QLabel>
#include <QtWidgets/QComboBox>
#include <QtWidgets/QAbstractSlider>
#include <QtWidgets/QAbstractSpinBox>
#include <QtWidgets/QScrollBar>
#include <QtWidgets/QToolButton>
#include <QtWidgets/QDialog>
#include <QtWidgets/QMessageBox>
#include <QtWidgets/QProgressBar>
#include <QtWidgets/QPlainTextEdit>
#include <QtWidgets/QSplitter>
#include <QtGui/QAction>
#include <QtGui/QImage>
#include <QtGui/QPainter>
#include <QtGui/QPixmap>
#include <QtGui/QFontDatabase>
#include <QtGui/QFontInfo>
#ifdef TORREADER_NO_PDFIUM
#include "PdfView.h"
#endif
#ifndef TORREADER_NO_PDFIUM
#include "PdfGpuView.h"
#include "edit/EditE18Evidence.h"
#include "GlViewportCapture.h"
#include <QtOpenGLWidgets/QOpenGLWidget>
#include <QOpenGLContext>
#include <QOpenGLFunctions>
#endif

#ifdef Q_OS_WIN
#ifndef NOMINMAX
#define NOMINMAX
#endif
#ifndef WIN32_LEAN_AND_MEAN
#define WIN32_LEAN_AND_MEAN
#endif
#include <windows.h>
#endif

#include <cstdio>
#include <cstdlib>
#include <algorithm>

namespace UiAutomation {
namespace {

struct EditEvidenceFailure {};

QString argValue(const QStringList& args, const QString& name)
{
    for (int i = 0; i < args.size(); ++i) {
        const QString& s = args.at(i);
        if (s == name) {
            if (i + 1 < args.size()) return args.at(i + 1);
            return QString();
        }
        if (s.startsWith(name + QLatin1Char('=')))
            return s.mid(name.size() + 1);
    }
    return QString();
}

bool hasArg(const QStringList& args,const QString& name)
{
    for(const auto& value:args)
        if(value==name || value.startsWith(name+QLatin1Char('=')))return true;
    return false;
}

void spin(int ms)
{
    if (ms <= 0) {
        QCoreApplication::processEvents(QEventLoop::AllEvents, 10);
        return;
    }
    QEventLoop loop;
    QTimer::singleShot(ms, &loop, &QEventLoop::quit);
    loop.exec();
}

void emitJson(const QJsonObject& obj, const QString& outPath)
{
    const QByteArray ba = QJsonDocument(obj).toJson(QJsonDocument::Indented);
    if (!outPath.isEmpty()) {
        QFile f(outPath);
        if (f.open(QIODevice::WriteOnly | QIODevice::Truncate)) {
            f.write(ba);
            f.close();
        }
    } else {
        if (!ba.isEmpty())
            std::fwrite(ba.constData(), 1, static_cast<size_t>(ba.size()), stdout);
        std::fputc('\n', stdout);
    }
    std::fflush(stdout);
    std::fflush(stderr);
}

QString classNameOf(QWidget* w)
{
    if (!w) return QString();
    const char* c = w->metaObject()->className();
    return c ? QString::fromLatin1(c) : QString();
}

QString widgetPath(QWidget* w, QWidget* root)
{
    QStringList parts;
    for (QWidget* cur = w; cur; cur = cur->parentWidget()) {
        QString seg = classNameOf(cur);
        const QString name = cur->objectName();
        if (!name.isEmpty()) seg += QLatin1Char('[') + name + QLatin1Char(']');
        parts.prepend(seg);
        if (cur == root) break;
    }
    return parts.join(QLatin1Char('/'));
}

QString textOf(QWidget* w)
{
    if (!w) return QString();
    if (QAbstractButton* btn = qobject_cast<QAbstractButton*>(w))
        return btn->text();
    if (QLabel* lbl = qobject_cast<QLabel*>(w))
        return lbl->text();
    if (QLineEdit* edit = qobject_cast<QLineEdit*>(w))
        return edit->text();
    if (QTabBar* tabs = qobject_cast<QTabBar*>(w)) {
        QStringList names;
        for (int i = 0; i < tabs->count(); ++i)
            names.append(tabs->tabText(i));
        return names.join(QStringLiteral(" | "));
    }
    return QString();
}

QString shortcutOf(QWidget* w)
{
    if (QToolButton* tb = qobject_cast<QToolButton*>(w)) {
        if (QAction* a = tb->defaultAction())
            return a->shortcut().toString();
    }
    return QString();
}

QString cmdOf(QWidget* w)
{
    if (!w) return QString();
    QString id = w->property("cmdId").toString();
    if (!id.isEmpty()) return id;
    if (QToolButton* tb = qobject_cast<QToolButton*>(w)) {
        if (QAction* a = tb->defaultAction()) {
            id = a->property("cmdId").toString();
            if (!id.isEmpty()) return id;
        }
    }
    const QString name = w->objectName();
    if (name.startsWith(QStringLiteral("cmd.")))
        return name.mid(4);
    return QString();
}

QString areaOf(QWidget* w)
{
    for (QWidget* cur = w; cur; cur = cur->parentWidget()) {
        if (qobject_cast<QMenuBar*>(cur)) return QStringLiteral("menubar");
        if (qobject_cast<QToolBar*>(cur)) return QStringLiteral("toolbar");
        if (qobject_cast<QStatusBar*>(cur)) return QStringLiteral("statusbar");
        if (qobject_cast<QTabBar*>(cur)) return QStringLiteral("tabbar");
        const QString cls = classNameOf(cur);
        if (cls.contains(QStringLiteral("ThumbnailPanel"))
            || cls.contains(QStringLiteral("SearchPanel"))
            || cls.contains(QStringLiteral("OcrPanel"))
            || cls.contains(QStringLiteral("SignaturePanel"))
            || qobject_cast<QDockWidget*>(cur))
            return QStringLiteral("sidebar");
        if (cls.contains(QStringLiteral("ContinuousView"))
            || cls.contains(QStringLiteral("PdfGpuView"))
            || cls.contains(QStringLiteral("PdfView")))
            return QStringLiteral("central");
    }
    return QStringLiteral("other");
}

bool isInteractive(QWidget* w)
{
    return qobject_cast<QAbstractButton*>(w)
        || qobject_cast<QLineEdit*>(w)
        || qobject_cast<QComboBox*>(w)
        || qobject_cast<QAbstractSlider*>(w)
        || qobject_cast<QAbstractSpinBox*>(w)
        || qobject_cast<QTabBar*>(w);
}

bool insideDialogOrBox(QWidget* w)
{
    for (QWidget* cur = w; cur; cur = cur->parentWidget()) {
        if (qobject_cast<QDialog*>(cur)) return true;
    }
    return false;
}

bool isExcludedUnbound(QWidget* w)
{
    if (qobject_cast<QScrollBar*>(w)) return true;

    if (qobject_cast<QLineEdit*>(w)) {
        for (QWidget* cur = w->parentWidget(); cur; cur = cur->parentWidget()) {
            if (qobject_cast<QComboBox*>(cur) || qobject_cast<QAbstractSpinBox*>(cur))
                return true;
        }
    }

    if (qobject_cast<QToolButton*>(w)) {
        for (QWidget* cur = w->parentWidget(); cur; cur = cur->parentWidget()) {
            if (qobject_cast<QTabBar*>(cur)) return true;
        }
    }

    return insideDialogOrBox(w);
}

QJsonArray menuItems(QMenu* menu);

QJsonObject menuItemObject(QAction* a)
{
    QJsonObject o;
    if (!a) return o;
    QString text = a->text();
    text.replace(QStringLiteral("&&"), QStringLiteral("\x01"));
    text.remove(QLatin1Char('&'));
    text.replace(QLatin1Char('\x01'), QLatin1Char('&'));
    o[QStringLiteral("text")] = text;
    o[QStringLiteral("cmd")] = a->property("cmdId").toString();
    o[QStringLiteral("shortcut")] = a->shortcut().toString();
    o[QStringLiteral("enabled")] = a->isEnabled();
    if (a->menu())
        o[QStringLiteral("items")] = menuItems(a->menu());
    return o;
}

QJsonArray menuItems(QMenu* menu)
{
    QJsonArray arr;
    if (!menu) return arr;
    const QList<QAction*> acts = menu->actions();
    for (QAction* a : acts) {
        if (!a) continue;
        arr.append(menuItemObject(a));
    }
    return arr;
}

// U3 (Sol37 v2): ban do ky vieng cho harness quet UIA. Mỗi lệnh TrCmd có id + nơi
// gắn + phím tắt = "hành vi kỳ vọng"; kèm trạng thái sống (tooltip/checkable/
// checked/enabled/focus) để harness join theo `ten` và chấm cổng U3.
static QJsonArray expectedMap(MainWindow* w)
{
    QJsonArray arr;
    Q_UNUSED(w);
    const QList<TrCmd::Info> infos = TrCmd::all();
    for (const TrCmd::Info& inf : infos) {
        QString expected = inf.id;
        if (!inf.where.isEmpty()) expected += QStringLiteral(" @") + inf.where;
        if (!inf.shortcut.isEmpty()) expected += QStringLiteral(" (") + inf.shortcut + QLatin1Char(')');
        const QList<QPointer<QObject>> tg = TrCmd::targetsOf(inf.id);
        if (tg.isEmpty()) {
            QJsonObject o;
            o[QStringLiteral("id")] = inf.id;
            o[QStringLiteral("ten")] = inf.title;
            o[QStringLiteral("expected")] = expected;
            o[QStringLiteral("kind")] = inf.kind;
            o[QStringLiteral("where")] = inf.where;
            o[QStringLiteral("shortcut")] = inf.shortcut;
            o[QStringLiteral("live")] = false;
            arr.append(o);
            continue;
        }
        for (const QPointer<QObject>& t : tg) {
            if (!t) continue;
            QJsonObject o;
            o[QStringLiteral("id")] = inf.id;
            o[QStringLiteral("expected")] = expected;
            o[QStringLiteral("kind")] = inf.kind;
            o[QStringLiteral("where")] = inf.where;
            o[QStringLiteral("shortcut")] = inf.shortcut;
            o[QStringLiteral("live")] = true;
            if (auto* a = qobject_cast<QAction*>(t)) {
                QString ten = a->text();
                ten.remove(QLatin1Char('&'));
                if (ten.isEmpty()) ten = inf.title;
                o[QStringLiteral("ten")] = ten;
                o[QStringLiteral("tooltip")] = a->toolTip();
                o[QStringLiteral("checkable")] = a->isCheckable();
                o[QStringLiteral("checked")] = a->isChecked();
                o[QStringLiteral("enabled")] = a->isEnabled();
            } else if (auto* b = qobject_cast<QAbstractButton*>(t)) {
                QString ten = b->text();
                ten.remove(QLatin1Char('&'));
                if (ten.isEmpty()) ten = inf.title;
                o[QStringLiteral("ten")] = ten;
                o[QStringLiteral("tooltip")] = b->toolTip();
                o[QStringLiteral("checkable")] = b->isCheckable();
                o[QStringLiteral("checked")] = b->isChecked();
                o[QStringLiteral("enabled")] = b->isEnabled();
                o[QStringLiteral("focusPolicy")] = static_cast<int>(b->focusPolicy());
                o[QStringLiteral("hasFocus")] = b->hasFocus();
            } else if (auto* wd = qobject_cast<QWidget*>(t)) {
                o[QStringLiteral("ten")] = inf.title;
                o[QStringLiteral("tooltip")] = wd->toolTip();
                o[QStringLiteral("enabled")] = wd->isEnabled();
                o[QStringLiteral("focusPolicy")] = static_cast<int>(wd->focusPolicy());
                o[QStringLiteral("hasFocus")] = wd->hasFocus();
            } else {
                o[QStringLiteral("ten")] = inf.title;
            }
            arr.append(o);
        }
    }
    return arr;
}

QJsonObject navigationPaneState(MainWindow* w)
{
    const auto* splitter = w ? qobject_cast<QSplitter*>(w->centralWidget()) : nullptr;
    QWidget* panel = nullptr;
    if (w) {
        for (QWidget* candidate : w->findChildren<QWidget*>()) {
            if (classNameOf(candidate) == QStringLiteral("ThumbnailPanel")) {
                panel = candidate;
                break;
            }
        }
    }
    QSettings settings;
    settings.sync();
    return QJsonObject{
        {QStringLiteral("visible"), panel && panel->isVisible()},
        {QStringLiteral("width"), splitter ? splitter->sizes().value(0, -1) : -1},
        {QStringLiteral("settingsFile"), settings.fileName()},
        {QStringLiteral("savedWidth"), settings.value(QStringLiteral("ui/leftPanelWidth"), -1).toInt()}};
}

QJsonObject dumpAll(MainWindow* w)
{
    QJsonObject root;
    root[QStringLiteral("schema")] = 1;
    root[QStringLiteral("app")] = QStringLiteral("TorReader PDF");
    root[QStringLiteral("version")] = QCoreApplication::applicationVersion();

    QJsonObject win;
    if (w) {
        win[QStringLiteral("w")] = w->width();
        win[QStringLiteral("h")] = w->height();
        win[QStringLiteral("dpr")] = w->devicePixelRatioF();
        win[QStringLiteral("title")] = w->windowTitle();
        win[QStringLiteral("menubar_visible")] =
            (w->menuBar() && w->menuBar()->isVisible());
    } else {
        win[QStringLiteral("w")] = 0;
        win[QStringLiteral("h")] = 0;
        win[QStringLiteral("dpr")] = 1.0;
        win[QStringLiteral("title")] = QString();
        win[QStringLiteral("menubar_visible")] = false;
    }
    root[QStringLiteral("window")] = win;
    if (w) root[QStringLiteral("navigationPane")] = navigationPaneState(w);

    {
        QJsonObject br;
        br[QStringLiteral("mode")] = BrandTheme::modeName(BrandTheme::mode());
        br[QStringLiteral("disp_family")] = BrandTheme::dispFamily();
        br[QStringLiteral("body_family")] = BrandTheme::bodyFamily();
        br[QStringLiteral("mono_family")] = BrandTheme::monoFamily();
        br[QStringLiteral("app_font")] = QApplication::font().family();
        br[QStringLiteral("app_font_actual")] = QFontInfo(QApplication::font()).family();
        br[QStringLiteral("fonts_loaded")] = BrandTheme::loadFonts();
        QJsonArray fr;
        for (const QString& s : BrandTheme::fontReport()) fr.append(s);
        br[QStringLiteral("font_files")] = fr;
        root[QStringLiteral("brand")] = br;
    }

    QJsonArray controls;
    QJsonArray unbound;
    if (w) {
        const QList<QWidget*> widgets = w->findChildren<QWidget*>();
        for (QWidget* c : widgets) {
            if (!c) continue;

            const QString path = widgetPath(c, w);
            const QString cls = classNameOf(c);
            const QString cmd = cmdOf(c);
            const QString text = textOf(c);
            const QString tooltip = c->toolTip();

            QJsonObject o;
            o[QStringLiteral("path")] = path;
            o[QStringLiteral("objectName")] = c->objectName();
            o[QStringLiteral("class")] = cls;
            o[QStringLiteral("text")] = text;
            o[QStringLiteral("tooltip")] = tooltip;
            o[QStringLiteral("shortcut")] = shortcutOf(c);
            o[QStringLiteral("cmd")] = cmd;
            QString brandIcon = c->property("brandIcon").toString();
            if (brandIcon.isEmpty())
                if (auto* tb = qobject_cast<QToolButton*>(c))
                    if (tb->defaultAction()) brandIcon = tb->defaultAction()->property("brandIcon").toString();
            o[QStringLiteral("icon")] = brandIcon;
            o[QStringLiteral("enabled")] = c->isEnabled();
            o[QStringLiteral("visible")] = c->isVisible();
            o[QStringLiteral("focusPolicy")] = static_cast<int>(c->focusPolicy());
            o[QStringLiteral("hasFocus")] = c->hasFocus();

            QAbstractButton* btn = qobject_cast<QAbstractButton*>(c);
            if (btn && btn->isCheckable())
                o[QStringLiteral("checked")] = btn->isChecked();
            else
                o[QStringLiteral("checked")] = QJsonValue(QJsonValue::Null);

            const QPoint p = c->mapTo(w, QPoint(0, 0));
            QJsonArray geom;
            geom.append(p.x());
            geom.append(p.y());
            geom.append(c->width());
            geom.append(c->height());
            o[QStringLiteral("geom")] = geom;

            o[QStringLiteral("area")] = areaOf(c);
            const bool interactive = isInteractive(c);
            o[QStringLiteral("interactive")] = interactive;

            controls.append(o);

            if (interactive && cmd.isEmpty() && !isExcludedUnbound(c)) {
                QJsonObject u;
                u[QStringLiteral("path")] = path;
                u[QStringLiteral("text")] = text;
                u[QStringLiteral("class")] = cls;
                u[QStringLiteral("visible")] = c->isVisible();
                unbound.append(u);
            }
        }
    }
    root[QStringLiteral("controls")] = controls;

    QJsonArray actions;
    if (w) {
        const QList<QAction*> acts = w->findChildren<QAction*>();
        for (QAction* a : acts) {
            if (!a) continue;
            QString text = a->text();
            text.remove(QLatin1Char('&'));
            QJsonObject o;
            o[QStringLiteral("objectName")] = a->objectName();
            o[QStringLiteral("text")] = text;
            o[QStringLiteral("shortcut")] = a->shortcut().toString();
            o[QStringLiteral("cmd")] = a->property("cmdId").toString();
            o[QStringLiteral("enabled")] = a->isEnabled();
            o[QStringLiteral("checkable")] = a->isCheckable();
            o[QStringLiteral("checked")] = a->isChecked();
            o[QStringLiteral("visible")] = a->isVisible();
            actions.append(o);
        }
    }
    root[QStringLiteral("actions")] = actions;

    QJsonArray commands;
    const QList<TrCmd::Info> infos = TrCmd::all();
    for (const TrCmd::Info& inf : infos) {
        QJsonObject o;
        o[QStringLiteral("id")] = inf.id;
        o[QStringLiteral("title")] = inf.title;
        o[QStringLiteral("kind")] = inf.kind;
        o[QStringLiteral("where")] = inf.where;
        o[QStringLiteral("shortcut")] = inf.shortcut;
        o[QStringLiteral("targets")] = TrCmd::targetsOf(inf.id).size();
        commands.append(o);
    }
    root[QStringLiteral("commands")] = commands;

    root[QStringLiteral("unbound")] = unbound;

    QJsonArray menus;
    if (w && w->menuBar()) {
        const QList<QAction*> topActs = w->menuBar()->actions();
        for (QAction* a : topActs) {
            if (!a) continue;
            QMenu* menu = a->menu();
            if (!menu) continue;
            QString title = menu->title();
            title.remove(QLatin1Char('&'));
            if (title.isEmpty()) {
                title = a->text();
                title.remove(QLatin1Char('&'));
            }
            QJsonObject m;
            m[QStringLiteral("title")] = title;
            m[QStringLiteral("items")] = menuItems(menu);
            menus.append(m);
        }
    }
    root[QStringLiteral("menus")] = menus;

    return root;
}

QMap<QString, QString> snapshotState(MainWindow* w)
{
    QMap<QString, QString> state;
    if (!w) return state;

    const QList<QWidget*> widgets = w->findChildren<QWidget*>();
    for (QWidget* c : widgets) {
        if (!c) continue;
        bool checked = false;
        if (QAbstractButton* btn = qobject_cast<QAbstractButton*>(c))
            checked = btn->isCheckable() && btn->isChecked();
        state[widgetPath(c, w)] =
            QStringLiteral("enabled=") + (c->isEnabled() ? QStringLiteral("1") : QStringLiteral("0"))
            + QStringLiteral("|checked=") + (checked ? QStringLiteral("1") : QStringLiteral("0"))
            + QStringLiteral("|text=") + textOf(c)
            + QStringLiteral("|visible=") + (c->isVisible() ? QStringLiteral("1") : QStringLiteral("0"));
    }

    const QList<QAction*> acts = w->findChildren<QAction*>();
    for (QAction* a : acts) {
        if (!a) continue;
        QString key = a->objectName();
        if (key.isEmpty()) key = a->text();
        state[QStringLiteral("action:") + key] =
            QStringLiteral("enabled=") + (a->isEnabled() ? QStringLiteral("1") : QStringLiteral("0"))
            + QStringLiteral("|checked=") + (a->isChecked() ? QStringLiteral("1") : QStringLiteral("0"))
            + QStringLiteral("|text=") + a->text()
            + QStringLiteral("|visible=") + (a->isVisible() ? QStringLiteral("1") : QStringLiteral("0"));
    }

    state[QStringLiteral("window.title")] = w->windowTitle();

    int tabCount = 0;
    const QList<QTabBar*> bars = w->findChildren<QTabBar*>();
    for (QTabBar* bar : bars) {
        if (bar) tabCount += bar->count();
    }
    state[QStringLiteral("tabbar.count")] = QString::number(tabCount);

    int visibleTop = 0;
    const QList<QWidget*> tops = QApplication::topLevelWidgets();
    for (QWidget* t : tops) {
        if (t && t->isVisible()) ++visibleTop;
    }
    state[QStringLiteral("toplevel.visible")] = QString::number(visibleTop);

    return state;
}

QJsonArray diffState(const QMap<QString, QString>& before,
                     const QMap<QString, QString>& after)
{
    QJsonArray out;
    QStringList keys = before.keys();
    const QStringList afterKeys = after.keys();
    for (const QString& k : afterKeys) {
        if (!before.contains(k)) keys.append(k);
    }
    keys.sort();

    int n = 0;
    for (const QString& k : keys) {
        if (n >= 20) break;
        const QString b = before.value(k, QStringLiteral("(none)"));
        const QString a = after.value(k, QStringLiteral("(none)"));
        if (b == a) continue;
        out.append(QStringLiteral("%1: %2 -> %3").arg(k, b, a));
        ++n;
    }
    return out;
}

struct ModalGuard {
    QTimer timer;
    bool firedFlag = false;
    QString clsName;
    QString titleName;
    QString shotPath;
    QString shotSavedPath;

    ModalGuard()
    {
        shotPath = QString::fromLocal8Bit(qgetenv("TR_UI_DIALOG_SHOT"));
        timer.setInterval(30);
        QObject::connect(&timer, &QTimer::timeout, &timer, [this]() { tick(); });
        timer.start();
    }

    ~ModalGuard() { timer.stop(); }

    void tick()
    {
        QWidget* m = QApplication::activeModalWidget();
        if (!m) m = QApplication::activePopupWidget();
        if (!m) return;

        if (!firedFlag) {
            firedFlag = true;
            clsName = classNameOf(m);
            titleName = m->windowTitle();
            if (!shotPath.isEmpty()) {
                QApplication::processEvents();
                const QPixmap pm = m->grab();
                if (!pm.isNull() && pm.width() > 0 && pm.height() > 0) {
                    pm.save(shotPath, "PNG");
                    shotSavedPath = shotPath;
                }
            }
        }

        if (QDialog* d = qobject_cast<QDialog*>(m))
            d->reject();
        else
            m->close();
    }

    bool fired() const { return firedFlag; }
    QString cls() const { return clsName; }
    QString title() const { return titleName; }
    QString shot() const { return shotSavedPath; }
};

QObject* findTarget(MainWindow* w, const QString& name)
{
    if (!w || name.isEmpty()) return nullptr;

    const QList<QWidget*> widgets = w->findChildren<QWidget*>();
    for (QWidget* c : widgets) {
        if (c && c->property("cmdId").toString() == name) return c;
    }
    const QString cmdName = QStringLiteral("cmd.") + name;
    for (QWidget* c : widgets) {
        if (!c) continue;
        if (c->objectName() == name || c->objectName() == cmdName) return c;
    }

    const QList<QAction*> acts = w->findChildren<QAction*>();
    for (QAction* a : acts) {
        if (a && a->property("cmdId").toString() == name) return a;
    }
    for (QAction* a : acts) {
        if (!a) continue;
        if (a->objectName() == name || a->objectName() == cmdName) return a;
    }

    const QList<QPointer<QObject>> bound = TrCmd::targetsOf(name);
    for (const QPointer<QObject>& p : bound) {
        if (!p.isNull()) return p.data();
    }

    return nullptr;
}

bool nearlyBlack(const QImage& img)
{
    if (img.isNull()) return true;
    const QImage src = img.convertToFormat(QImage::Format_RGB32);
    const int wpx = src.width();
    const int hpx = src.height();
    if (wpx <= 0 || hpx <= 0) return true;

    const int step =
        (static_cast<qint64>(wpx) * static_cast<qint64>(hpx) > 2000000) ? 2 : 1;
    qint64 total = 0;
    qint64 black = 0;
    for (int y = 0; y < hpx; y += step) {
        const QRgb* line = reinterpret_cast<const QRgb*>(src.constScanLine(y));
        for (int x = 0; x < wpx; x += step) {
            ++total;
            if ((line[x] & 0x00FFFFFFu) == 0u) ++black;
        }
    }
    if (total <= 0) return true;
    return (static_cast<double>(black) / static_cast<double>(total)) > 0.995;
}

bool nearlyWhite(const QImage& img)
{
    if (img.isNull()) return false;
    const QImage src = img.convertToFormat(QImage::Format_RGB32);
    const int wpx = src.width();
    const int hpx = src.height();
    if (wpx <= 0 || hpx <= 0) return false;

    const int y0 = qMin(40, hpx);
    if (y0 >= hpx) return false;

    const int step =
        (static_cast<qint64>(wpx) * static_cast<qint64>(hpx - y0) > 4000000) ? 2 : 1;
    qint64 total = 0;
    qint64 white = 0;
    for (int y = y0; y < hpx; y += step) {
        const QRgb* line = reinterpret_cast<const QRgb*>(src.constScanLine(y));
        for (int x = 0; x < wpx; x += step) {
            ++total;
            const QRgb px = line[x];
            if (((px >> 16) & 0xFF) >= 250 && ((px >> 8) & 0xFF) >= 250
                && (px & 0xFF) >= 250) {
                ++white;
            }
        }
    }
    if (total <= 0) return false;
    return (static_cast<double>(white) / static_cast<double>(total)) > 0.97;
}

#ifdef Q_OS_WIN
QImage captureWithPrintWindow(MainWindow* w)
{
    if (!w) return QImage();

    const HWND hwnd = reinterpret_cast<HWND>(w->winId());
    if (!hwnd) return QImage();

    RECT rc;
    if (!GetWindowRect(hwnd, &rc)) return QImage();

    const int cx = static_cast<int>(rc.right - rc.left);
    const int cy = static_cast<int>(rc.bottom - rc.top);
    if (cx <= 0 || cy <= 0) return QImage();

    HDC memDC = CreateCompatibleDC(nullptr);
    if (!memDC) return QImage();

    BITMAPINFO bmi;
    ZeroMemory(&bmi, sizeof(bmi));
    bmi.bmiHeader.biSize = sizeof(BITMAPINFOHEADER);
    bmi.bmiHeader.biWidth = cx;
    bmi.bmiHeader.biHeight = -cy;
    bmi.bmiHeader.biPlanes = 1;
    bmi.bmiHeader.biBitCount = 32;
    bmi.bmiHeader.biCompression = BI_RGB;

    void* bits = nullptr;
    HBITMAP dib = CreateDIBSection(memDC, &bmi, DIB_RGB_COLORS, &bits, nullptr, 0);
    if (!dib || !bits) {
        if (dib) DeleteObject(dib);
        DeleteDC(memDC);
        return QImage();
    }

    HGDIOBJ oldObj = SelectObject(memDC, dib);
    const BOOL printed = PrintWindow(hwnd, memDC, 2 /* PW_RENDERFULLCONTENT */);

    QImage out;
    if (printed) {
        const QImage raw(static_cast<const uchar*>(bits), cx, cy, cx * 4,
                         QImage::Format_ARGB32);
        out = raw.copy()
                  .convertToFormat(QImage::Format_RGB32)
                  .convertToFormat(QImage::Format_ARGB32);
    }

    if (oldObj) SelectObject(memDC, oldObj);
    DeleteObject(dib);
    DeleteDC(memDC);
    return out;
}
#endif

QImage normalizeShot(const QImage& src)
{
    if (src.isNull()) return QImage();
    QImage out = src.convertToFormat(QImage::Format_RGB32)
                     .convertToFormat(QImage::Format_ARGB32);
    if (!out.isNull()) out.setDevicePixelRatio(1.0);
    return out;
}

static int g_glRead = 0;

#ifndef TORREADER_NO_PDFIUM
static QImage readGlFbo(QOpenGLWidget* gl)
{
    if (!gl || !gl->isValid()) return QImage();
    QImage out;
    if (auto* continuous = qobject_cast<ContinuousView*>(gl->parentWidget());
        continuous && continuous->viewport() == gl) {
        // This scroll-area viewport is painted by ContinuousView::paintEvent.
        // grabFramebuffer() invokes the bare QOpenGLWidget's empty paintGL()
        // and clears the drawing. Paint through the scroll-area event filter
        // immediately before reading; repaint() may only flush dirty children.
        out = readViewportFramebuffer(*continuous);
    } else {
        // PdfGpuView paints through paintGL(), so let Qt render its latest frame.
        out = gl->grabFramebuffer().convertToFormat(QImage::Format_RGB32);
    }
    out.setDevicePixelRatio(1.0);
    return out;
}
#endif

QImage grabWindow(MainWindow* w)
{
    if (!w) return QImage();

#ifndef TORREADER_NO_PDFIUM
    QVector<QPair<QOpenGLWidget*, QImage>> glImgs;
    const QList<QOpenGLWidget*> glWidgets = w->findChildren<QOpenGLWidget*>();
    for (QOpenGLWidget* gl : glWidgets) {
        if (!gl || !gl->isVisible() || gl->width() <= 0 || gl->height() <= 0)
            continue;
        QImage fb = readGlFbo(gl);
        if (fb.isNull() || fb.width() <= 0 || fb.height() <= 0)
            continue;
        // A valid PDF framebuffer may contain only a short line of text on
        // white paper. Dropping it at >97% white loses the glyphs when the
        // window grab below repaints the bare Continuous GL viewport empty.
        // Preserve the actual pixels, including legitimately blank pages.
        ++g_glRead;
        glImgs.append(qMakePair(gl, fb));
    }
#endif

    QImage img = w->grab().toImage().convertToFormat(QImage::Format_ARGB32_Premultiplied);
    if (!img.isNull()) {
        const double sx = w->width() > 0
            ? static_cast<double>(img.width()) / static_cast<double>(w->width()) : 1.0;
        const double sy = w->height() > 0
            ? static_cast<double>(img.height()) / static_cast<double>(w->height()) : 1.0;

        QPainter painter(&img);
        painter.setCompositionMode(QPainter::CompositionMode_Source);
#ifndef TORREADER_NO_PDFIUM
        for (const QPair<QOpenGLWidget*, QImage>& pr : glImgs) {
            QOpenGLWidget* gl = pr.first;
            QImage fb = pr.second;
            if (!gl || fb.isNull() || fb.width() <= 0 || fb.height() <= 0)
                continue;
            fb = fb.convertToFormat(QImage::Format_ARGB32_Premultiplied);

            const QPoint p = gl->mapTo(w, QPoint(0, 0));
            const QRect target(qRound(p.x() * sx), qRound(p.y() * sy),
                               qRound(gl->width() * sx), qRound(gl->height() * sy));
            if (target.isEmpty())
                continue;
            const QRect srcRect(0, 0, fb.width(), fb.height());
            painter.drawImage(target, fb, srcRect);
        }
#endif
        painter.end();
    }
    return normalizeShot(img);
}

int distinctColors(const QImage& img);

QImage captureWindow(MainWindow* w, const QString& requested, QString& method)
{
    method = QStringLiteral("grab");
    if (!w) return QImage();

    if (requested == QStringLiteral("grab"))
        return grabWindow(w);

#ifdef Q_OS_WIN
    const QImage shot = captureWithPrintWindow(w);
    if (!shot.isNull()) {
        if (requested == QStringLiteral("pw")) {
            method = QStringLiteral("printwindow");
            return normalizeShot(shot);
        }
        if (!nearlyBlack(shot) && !nearlyWhite(shot) && distinctColors(shot) >= 200) {
            method = QStringLiteral("printwindow");
            return normalizeShot(shot);
        }
    }
#endif

    return grabWindow(w);
}

int distinctColors(const QImage& img)
{
    if (img.isNull()) return 0;
    const QImage src = img.convertToFormat(QImage::Format_RGB32);
    const int wpx = src.width();
    const int hpx = src.height();
    if (wpx <= 0 || hpx <= 0) return 0;

    const int stepX = wpx > 1200 ? 3 : 1;
    const int stepY = hpx > 1200 ? 3 : 1;

    QSet<QRgb> seen;
    for (int y = 0; y < hpx; y += stepY) {
        const QRgb* line = reinterpret_cast<const QRgb*>(src.constScanLine(y));
        for (int x = 0; x < wpx; x += stepX) {
            seen.insert(line[x] | 0xFF000000u);
            if (seen.size() >= 5000) return seen.size();
        }
    }
    return seen.size();
}

double nonBlackPct(const QImage& img)
{
    if (img.isNull()) return 0.0;
    const QImage src = img.convertToFormat(QImage::Format_RGB32);
    const int wpx = src.width();
    const int hpx = src.height();
    if (wpx <= 0 || hpx <= 0) return 0.0;

    const int step =
        (static_cast<qint64>(wpx) * static_cast<qint64>(hpx) > 4000000) ? 2 : 1;
    qint64 total = 0;
    qint64 nonBlack = 0;
    for (int y = 0; y < hpx; y += step) {
        const QRgb* line = reinterpret_cast<const QRgb*>(src.constScanLine(y));
        for (int x = 0; x < wpx; x += step) {
            ++total;
            if ((line[x] & 0x00FFFFFFu) != 0u) ++nonBlack;
        }
    }
    if (total <= 0) return 0.0;
    return 100.0 * static_cast<double>(nonBlack) / static_cast<double>(total);
}

double nonWhitePct(const QImage& img, const QRect& r)
{
    if (img.isNull()) return 0.0;
    const QImage src = img.convertToFormat(QImage::Format_RGB32);
    if (src.isNull()) return 0.0;

    const QRect bounds = r.intersected(QRect(0, 0, src.width(), src.height()));
    if (bounds.isEmpty()) return 0.0;

    const qint64 area = static_cast<qint64>(bounds.width())
        * static_cast<qint64>(bounds.height());
    const int step = area > 1000000 ? 2 : 1;
    qint64 total = 0;
    qint64 nonWhite = 0;
    for (int y = bounds.top(); y <= bounds.bottom(); y += step) {
        const QRgb* line = reinterpret_cast<const QRgb*>(src.constScanLine(y));
        for (int x = bounds.left(); x <= bounds.right(); x += step) {
            ++total;
            const QRgb px = line[x];
            if (((px >> 16) & 0xFF) < 235 || ((px >> 8) & 0xFF) < 235
                || (px & 0xFF) < 235) {
                ++nonWhite;
            }
        }
    }
    if (total <= 0) return 0.0;
    return 100.0 * static_cast<double>(nonWhite) / static_cast<double>(total);
}

QWidget* firstVisibleToolbar(MainWindow* w)
{
    if (!w) return nullptr;
    const QList<QToolBar*> bars = w->findChildren<QToolBar*>();
    for (QToolBar* bar : bars) {
        if (bar && bar->isVisible()) return bar;
    }
    return nullptr;
}

QWidget* widestVisibleTabBar(MainWindow* w)
{
    if (!w) return nullptr;
    QWidget* best = nullptr;
    const QList<QTabBar*> bars = w->findChildren<QTabBar*>();
    for (QTabBar* bar : bars) {
        if (!bar || !bar->isVisible()) continue;
        if (!best || bar->width() > best->width()) best = bar;
    }
    return best;
}

QWidget* firstVisibleWithClass(MainWindow* w, const QStringList& needles)
{
    if (!w) return nullptr;
    const QList<QWidget*> widgets = w->findChildren<QWidget*>();
    for (QWidget* c : widgets) {
        if (!c || !c->isVisible()) continue;
        const QString cls = classNameOf(c);
        for (const QString& needle : needles) {
            if (cls.contains(needle)) return c;
        }
    }
    return nullptr;
}

QWidget* largestVisibleWithClass(MainWindow* w, const QStringList& needles)
{
    if (!w) return nullptr;
    QWidget* best = nullptr;
    qint64 bestArea = -1;
    const QList<QWidget*> widgets = w->findChildren<QWidget*>();
    for (QWidget* c : widgets) {
        if (!c || !c->isVisible()) continue;
        const QString cls = classNameOf(c);
        bool match = false;
        for (const QString& needle : needles) {
            if (cls.contains(needle)) {
                match = true;
                break;
            }
        }
        if (!match) continue;
        const qint64 area =
            static_cast<qint64>(c->width()) * static_cast<qint64>(c->height());
        if (!best || area > bestArea) {
            best = c;
            bestArea = area;
        }
    }
    return best;
}

QWidget* centralView(MainWindow* w)
{
    if (!w) return nullptr;
    const QStringList needles = QStringList() << QStringLiteral("ContinuousView")
                                              << QStringLiteral("PdfGpuView")
                                              << QStringLiteral("PdfView");
    QWidget* best = largestVisibleWithClass(w, needles);
    if (best && best->height() > 0)
        return best;

    QWidget* container = nullptr;
    qint64 bestArea = -1;
    const QList<QWidget*> widgets = w->findChildren<QWidget*>();
    for (QWidget* c : widgets) {
        if (!c || !c->isVisible()) continue;
        if (!qobject_cast<QStackedWidget*>(c) && !qobject_cast<QTabWidget*>(c)) continue;
        const qint64 area =
            static_cast<qint64>(c->width()) * static_cast<qint64>(c->height());
        if (area <= 0) continue;

        bool holds = false;
        const QList<QWidget*> kids = c->findChildren<QWidget*>();
        for (QWidget* k : kids) {
            if (!k) continue;
            const QString cls = classNameOf(k);
            for (const QString& needle : needles) {
                if (cls.contains(needle)) {
                    holds = true;
                    break;
                }
            }
            if (holds) break;
        }
        if (!holds) continue;

        if (!container || area > bestArea) {
            container = c;
            bestArea = area;
        }
    }
    return container;
}

QWidget* visibleStatusBar(MainWindow* w)
{
    if (!w) return nullptr;
    QStatusBar* sb = w->statusBar();
    return (sb && sb->isVisible()) ? static_cast<QWidget*>(sb) : nullptr;
}

QJsonObject rectJson(QWidget* c, QWidget* root, double scale)
{
    QJsonObject r;
    if (!c || !root) return r;

    const QPoint p = c->mapTo(root, QPoint(0, 0));
    const double lw = root->width() > 0 ? static_cast<double>(root->width()) : 1.0;
    const double lh = root->height() > 0 ? static_cast<double>(root->height()) : 1.0;

    r[QStringLiteral("x")] = qRound(p.x() * scale);
    r[QStringLiteral("y")] = qRound(p.y() * scale);
    r[QStringLiteral("w")] = qRound(c->width() * scale);
    r[QStringLiteral("h")] = qRound(c->height() * scale);

    QJsonArray frac;
    frac.append(p.x() / lw);
    frac.append(p.y() / lh);
    frac.append(c->width() / lw);
    frac.append(c->height() / lh);
    r[QStringLiteral("frac")] = frac;
    return r;
}

QJsonValue regionValue(QWidget* c, QWidget* root, double scale)
{
    if (!c || !root) return QJsonValue(QJsonValue::Null);
    return rectJson(c, root, scale);
}

QRect centralRectOnImage(MainWindow* w, QWidget* c, const QImage& img)
{
    if (!w || !c || img.isNull()) return QRect();
    const QRect rc(c->mapTo(w, QPoint(0, 0)), c->size());
    if (rc.isEmpty()) return QRect();

    const double sx = w->width() > 0
        ? static_cast<double>(img.width()) / static_cast<double>(w->width()) : 1.0;
    const double sy = w->height() > 0
        ? static_cast<double>(img.height()) / static_cast<double>(w->height()) : 1.0;
    return QRect(qRound(rc.x() * sx), qRound(rc.y() * sy),
                 qRound(rc.width() * sx), qRound(rc.height() * sy));
}

void forceRepaint(MainWindow* w)
{
    if (!w) return;

    const QList<QAbstractScrollArea*> areas = w->findChildren<QAbstractScrollArea*>();
    for (QAbstractScrollArea* sa : areas) {
        if (!sa || !sa->isVisible()) continue;
        if (QWidget* vp = sa->viewport())
            vp->update();
    }
    QCoreApplication::processEvents(QEventLoop::AllEvents, 50);

    w->repaint();
    QCoreApplication::processEvents(QEventLoop::AllEvents, 50);

    QCoreApplication::sendPostedEvents(nullptr, QEvent::UpdateRequest);
    QCoreApplication::processEvents(QEventLoop::AllEvents, 50);
}

static bool centralLooksPainted(const QImage& img, const QRect& rect)
{
    if (img.isNull()) return false;
    const QRect r = rect.isEmpty() ? img.rect() : rect;
    return nonWhitePct(img, r) >= 2.0 || distinctColors(img.copy(r)) >= 40;
}

bool centralHasPageContent(MainWindow* w, QWidget* view)
{
    if (!w || !view || w->probePageCount() < 1) return false;
    if (auto* continuous = qobject_cast<ContinuousView*>(view)) {
        const int page = continuous->currentPage();
        return continuous->document() && page >= 0 && page < w->probePageCount()
            && continuous->probeHasPageContent(page);
    }
#ifndef TORREADER_NO_PDFIUM
    if (auto* single = qobject_cast<PdfGpuView*>(view))
        return single->hasDocument() && single->probeHasPageContent();
#else
    if (auto* single = qobject_cast<PdfView*>(view))
        return single->hasImage();
#endif
    return false;
}

bool waitCentralPainted(MainWindow* w, int maxMs = 20000)
{
    if (!w) return false;

    QElapsedTimer timer;
    timer.start();
    for (;;) {
        spin(250);
        forceRepaint(w);
        // Async opening can replace the loading container with the PDF view.
        // A gray desk or loading badge already satisfies the pixel heuristic.
        QWidget* c = centralView(w);
        const QImage img = grabWindow(w);
        if (centralHasPageContent(w, c) && !img.isNull()) {
            const QRect rc = centralRectOnImage(w, c, img);
            if (!rc.isEmpty() && centralLooksPainted(img, rc))
                return true;
        }
        if (timer.elapsed() >= maxMs)
            return false;
    }
}

QJsonObject doShot(MainWindow* w, const QString& pngPath, const QString& requested,
                   int& code)
{
    code = 3;
    QJsonObject o;

    if (!w) {
        o[QStringLiteral("ok")] = false;
        o[QStringLiteral("loi")] = QStringLiteral("khong co cua so");
        return o;
    }
    if (pngPath.isEmpty()) {
        o[QStringLiteral("ok")] = false;
        o[QStringLiteral("loi")] = QStringLiteral("thieu duong dan png");
        return o;
    }

    const QStringList cliArgs = QCoreApplication::arguments();
    const bool hasOpen = !argValue(cliArgs, QStringLiteral("--open")).isEmpty();

    int paintTimeoutMs = 20000;
    const QString paintTimeoutArg =
        argValue(cliArgs, QStringLiteral("--paint-timeout"));
    if (!paintTimeoutArg.isEmpty()) {
        bool ok = false;
        const int v = paintTimeoutArg.toInt(&ok);
        if (ok && v >= 0) paintTimeoutMs = v;
    }

    bool pageReady = true;
    if (hasOpen && (requested == QStringLiteral("grab")
                    || requested == QStringLiteral("auto"))) {
        pageReady = waitCentralPainted(w, paintTimeoutMs);
    }

    forceRepaint(w);

    QString method;
    const QImage img = captureWindow(w, requested, method);
    if (img.isNull()) {
        o[QStringLiteral("ok")] = false;
        o[QStringLiteral("png")] = pngPath;
        o[QStringLiteral("loi")] = QStringLiteral("chup that bai");
        return o;
    }

    QWidget* cv = centralView(w);
    const QRect centralRect = cv ? centralRectOnImage(w, cv, img) : QRect();
    const double centralPct = nonWhitePct(
        img, centralRect.isEmpty() ? img.rect() : centralRect);
    const int centralDistinct = distinctColors(
        img.copy(centralRect.isEmpty() ? img.rect() : centralRect));
    const bool centralPageReady = !hasOpen || (pageReady && centralHasPageContent(w, cv));
    const bool centralPainted = centralPageReady && (cv ? centralLooksPainted(img, centralRect) : true);
    o[QStringLiteral("central_page_ready")] = centralPageReady;

    const double dpr = w->devicePixelRatioF();
    const double scale = dpr > 0.0 ? dpr : 1.0;

    QJsonObject win;
    win[QStringLiteral("w")] = w->width();
    win[QStringLiteral("h")] = w->height();
    win[QStringLiteral("dpr")] = dpr;

    QJsonObject regions;
    regions[QStringLiteral("toolbar")] = regionValue(firstVisibleToolbar(w), w, scale);
    regions[QStringLiteral("tabbar")] = regionValue(widestVisibleTabBar(w), w, scale);
    regions[QStringLiteral("sidebar")] = regionValue(
        firstVisibleWithClass(w, QStringList() << QStringLiteral("ThumbnailPanel")),
        w, scale);
    regions[QStringLiteral("central")] = regionValue(cv, w, scale);
    regions[QStringLiteral("statusbar")] = regionValue(visibleStatusBar(w), w, scale);

    const double nonBlack = qRound(nonBlackPct(img) * 10.0) / 10.0;
    const double nonWhiteAll = qRound(nonWhitePct(img, img.rect()) * 10.0) / 10.0;
    const double centralRounded = qRound(centralPct * 10.0) / 10.0;

    if (hasOpen && !centralPainted) {
        const QString failPath = pngPath + QStringLiteral(".fail.png");
        img.save(failPath);
        QFile::remove(pngPath);
        o[QStringLiteral("ok")] = false;
        o[QStringLiteral("png")] = pngPath;
        o[QStringLiteral("loi")] = centralPageReady
            ? QStringLiteral("vung trang PDF trong (nonwhite < 2%)")
            : QStringLiteral("PDF page content is not ready");
        o[QStringLiteral("w")] = img.width();
        o[QStringLiteral("h")] = img.height();
        o[QStringLiteral("method")] = method;
        o[QStringLiteral("image_origin")] = method == QStringLiteral("grab")
            ? QStringLiteral("client") : QStringLiteral("window");
        o[QStringLiteral("shot_method_requested")] = requested;
        o[QStringLiteral("gl_fbo_read")] = g_glRead;
        o[QStringLiteral("distinct_colors")] = distinctColors(img);
        o[QStringLiteral("nonblack_pct")] = nonBlack;
        o[QStringLiteral("nonwhite_pct_all")] = nonWhiteAll;
        o[QStringLiteral("central_nonwhite_pct")] = centralRounded;
        o[QStringLiteral("central_painted")] = false;
        o[QStringLiteral("central_distinct_colors")] = centralDistinct;
        o[QStringLiteral("central_rect_px")] = QJsonArray() << centralRect.x() << centralRect.y() << centralRect.width() << centralRect.height();
        o[QStringLiteral("fail_png")] = failPath;
        o[QStringLiteral("window_opacity")] = w->windowOpacity();
        o[QStringLiteral("scale")] = scale;
        o[QStringLiteral("window")] = win;
        o[QStringLiteral("regions")] = regions;
        code = 4;
        return o;
    }

    if (!img.save(pngPath)) {
        o[QStringLiteral("ok")] = false;
        o[QStringLiteral("png")] = pngPath;
        o[QStringLiteral("loi")] = QStringLiteral("khong ghi duoc png");
        return o;
    }

    o[QStringLiteral("ok")] = true;
    o[QStringLiteral("png")] = pngPath;
    o[QStringLiteral("w")] = img.width();
    o[QStringLiteral("h")] = img.height();
    o[QStringLiteral("method")] = method;
    o[QStringLiteral("image_origin")] = method == QStringLiteral("grab")
        ? QStringLiteral("client") : QStringLiteral("window");
    o[QStringLiteral("shot_method_requested")] = requested;
    o[QStringLiteral("gl_fbo_read")] = g_glRead;
    o[QStringLiteral("distinct_colors")] = distinctColors(img);
    o[QStringLiteral("nonblack_pct")] = nonBlack;
    o[QStringLiteral("nonwhite_pct_all")] = nonWhiteAll;
    o[QStringLiteral("central_nonwhite_pct")] = centralRounded;
    o[QStringLiteral("central_painted")] = centralPainted;
    o[QStringLiteral("central_distinct_colors")] = centralDistinct;
    o[QStringLiteral("central_rect_px")] = QJsonArray() << centralRect.x() << centralRect.y() << centralRect.width() << centralRect.height();
    o[QStringLiteral("window_opacity")] = w->windowOpacity();
    o[QStringLiteral("scale")] = scale;
    o[QStringLiteral("window")] = win;
    o[QStringLiteral("regions")] = regions;

    code = 0;
    return o;
}

}  // namespace

bool requested(const QStringList& args)
{
    return args.contains(QStringLiteral("--ui-dump"))
        || args.contains(QStringLiteral("--ui-click"))
        || args.contains(QStringLiteral("--ui-navpane-cycles"))
        || args.contains(QStringLiteral("--run"))
        || std::any_of(args.cbegin(),args.cend(),[](const QString& value){return value.startsWith(QStringLiteral("--run="));})
        || args.contains(QStringLiteral("--ui-shot"))
        || args.contains(QStringLiteral("--uia-map"))        // U3 (Sol37 v2): ban do ky vieng cho quet UIA
        || args.contains(QStringLiteral("--merge-shot"))    // Z2 probe-only (hoi quy nut Merge)
        || args.contains(QStringLiteral("--edit-e18"))
        || args.contains(QStringLiteral("--edit-drawing-demo"))
        || args.contains(QStringLiteral("--edit-fix-evidence"))
        || args.contains(QStringLiteral("--edit-ui-evidence"))
        || args.contains(QStringLiteral("--edit-beta-evidence"));
}

int run(QApplication& app)
{
    Q_UNUSED(app);
    try {
        const QStringList args = QCoreApplication::arguments();
        if (!requested(args))
            return 0;

        const bool drawingDemo=args.contains(QStringLiteral("--edit-drawing-demo"));
        const bool editFix=args.contains(QStringLiteral("--edit-fix-evidence"));
        const bool editFixContinuous=editFix && argValue(args,QStringLiteral("--edit-fix-view"))==QStringLiteral("continuous");
        const bool editE18=args.contains(QStringLiteral("--edit-e18")) || drawingDemo || editFix;
        const bool editUi=args.contains(QStringLiteral("--edit-ui-evidence"));
        const bool editBeta=args.contains(QStringLiteral("--edit-beta-evidence"));
        const bool editWorkflow=argValue(args,QStringLiteral("--run"))==QStringLiteral("edit.workflow");
        if(editBeta)QCoreApplication::setAttribute(Qt::AA_DontUseNativeDialogs);
        const bool isolatedEdit=editE18 || editUi || editWorkflow;
        std::unique_ptr<QTemporaryDir> evidenceSettings;
        if(isolatedEdit){
            // Keep the recording's view/recent-file preferences out of the
            // owner's running app and normal settings profile.
            evidenceSettings=std::make_unique<QTemporaryDir>();
            if(!evidenceSettings->isValid())return 3;
            QCoreApplication::setOrganizationName(QStringLiteral("TorReader-E18-Evidence"));
            QCoreApplication::setApplicationName(QStringLiteral("TorReader-E18-Evidence"));
            QSettings::setDefaultFormat(QSettings::IniFormat);
            QSettings::setPath(QSettings::IniFormat,QSettings::UserScope,evidenceSettings->path());
        }
        const QString settingsDir = argValue(args, QStringLiteral("--ui-settings-dir"));
        if (!settingsDir.isEmpty()) {
            QDir().mkpath(settingsDir);
            QSettings::setPath(QSettings::IniFormat, QSettings::UserScope, settingsDir);
        }
        int width = editE18?1920:1280;
        int height = editE18?1080:800;
        const QString sizeArg = argValue(args, QStringLiteral("--size"));
        if (!sizeArg.isEmpty()) {
            QString s = sizeArg;
            s.replace(QLatin1Char('X'), QLatin1Char('x'));
            const QStringList parts = s.split(QLatin1Char('x'));
            if (parts.size() >= 2) {
                bool okW = false, okH = false;
                const int pw = parts.at(0).toInt(&okW);
                const int ph = parts.at(1).toInt(&okH);
                if (okW && okH && pw > 0 && ph > 0) {
                    width = pw;
                    height = ph;
                }
            }
        }

        int waitMs = 1200;
        const QString waitArg = argValue(args, QStringLiteral("--wait"));
        if (!waitArg.isEmpty()) {
            bool ok = false;
            const int v = waitArg.toInt(&ok);
            if (ok && v >= 0) waitMs = v;
        }

        const QString openPath = argValue(args, QStringLiteral("--open"));
        const QString outPath = argValue(args, QStringLiteral("--out"));
        int editTimeoutMs=90000;
        if(hasArg(args,QStringLiteral("--edit-timeout-ms"))){
            bool ok=false;const int value=argValue(args,QStringLiteral("--edit-timeout-ms")).toInt(&ok);
            if(!ok || value<1 || value>3600000){
                emitJson(QJsonObject{{QStringLiteral("ok"),false},
                    {QStringLiteral("error"),QStringLiteral("--edit-timeout-ms must be between 1 and 3600000")}},outPath);
                return 3;
            }
            editTimeoutMs=value;
        }

        QString shotMethod = argValue(args, QStringLiteral("--shot-method"))
                                 .trimmed()
                                 .toLower();
        if (shotMethod != QStringLiteral("pw") && shotMethod != QStringLiteral("auto")
            && shotMethod != QStringLiteral("grab")) {
            shotMethod = QStringLiteral("grab");
        }

        MainWindow* w = new MainWindow;
        w->setWindowTitle(QStringLiteral("TorReader PDF " TR_DISPLAY_VERSION));
        w->setAttribute(Qt::WA_ShowWithoutActivating);
        if (isolatedEdit || qgetenv("TR_UI_OFFSCREEN_POS") == "1") {
            if(isolatedEdit || editBeta){
                w->setWindowFlag(Qt::WindowTransparentForInput,true);
                w->setWindowFlag(Qt::WindowDoesNotAcceptFocus,true);
            }
            w->resize(width, height);
            w->move(-20000, -20000);
        } else {
            w->setWindowFlag(Qt::WindowTransparentForInput, true);
            w->setWindowFlag(Qt::WindowDoesNotAcceptFocus, true);
            w->setAttribute(Qt::WA_ShowWithoutActivating);
            w->setWindowOpacity(0.0);
            w->resize(width, height);
            w->move(0, 0);
        }
        w->show();
        const auto closeEditEvidence=qScopeGuard([&]{
            if(!isolatedEdit && !editBeta)return;
            // _Exit skips the Edit session's QTemporaryDir destructor. Tear
            // down the controller and drain its deferred PDFium cleanup first.
            delete w;
            QThreadPool::globalInstance()->waitForDone();
        });

        if(editWorkflow){
            QJsonObject result{{QStringLiteral("ok"),false},{QStringLiteral("timeoutMs"),editTimeoutMs}};
            const auto fail=[&](const QString& message){
                result[QStringLiteral("error")]=message;emitJson(result,outPath);return 3;
            };
            if(openPath.isEmpty() || !QFileInfo::exists(openPath))return fail(QStringLiteral("Edit workflow requires an existing --open PDF"));
            QString argsJson;
            for(int i=0;i<args.size();++i){
                if(args.at(i)==QStringLiteral("--run") && i+2<args.size()){
                    const QString candidate=args.at(i+2);
                    if(!candidate.startsWith(QStringLiteral("--")))argsJson=candidate;
                    break;
                }
                if(args.at(i).startsWith(QStringLiteral("--run=")) && i+1<args.size()){
                    const QString candidate=args.at(i+1);
                    if(!candidate.startsWith(QStringLiteral("--")))argsJson=candidate;
                    break;
                }
            }
            QJsonParseError parseError;
            const auto workflow=QJsonDocument::fromJson(argsJson.toUtf8(),&parseError);
            if(parseError.error!=QJsonParseError::NoError || !workflow.isObject())
                return fail(QStringLiteral("--run edit.workflow requires a JSON object"));
            const auto steps=workflow.object().value(QStringLiteral("steps")).toArray();
            if(steps.isEmpty())return fail(QStringLiteral("Edit workflow JSON must contain a non-empty steps array"));
#if !defined(TORREADER_NO_PDFIUM)
            using namespace tr::edit;
            auto* controller=w->findChild<QObject*>(QStringLiteral("contentEditController"));
            if(!controller)return fail(QStringLiteral("Edit workflow requires the enabled Edit module"));
            w->openFile(openPath);
            QElapsedTimer openTimer;openTimer.start();
            while(w->probePageCount()<1 && openTimer.elapsed()<editTimeoutMs)spin(20);
            if(w->probePageCount()<1)return fail(QStringLiteral("Timed out opening the source PDF"));
            QLibrary module(QDir(QCoreApplication::applicationDirPath()).filePath(QStringLiteral("tr_edit_module")));
            module.setLoadHints(QLibrary::ResolveAllSymbolsHint|QLibrary::PreventUnloadHint);
            using RunWorkflow=bool (*)(QObject*,const QJsonArray*,int,QJsonArray*,QString*);
            const auto runWorkflow=reinterpret_cast<RunWorkflow>(module.resolve("tr_edit_run_workflow"));
            if(!runWorkflow)return fail(module.errorString());
            QJsonArray completed;QString error;
            const int remaining=qMax(1,editTimeoutMs-int(openTimer.elapsed()));
            const bool ok=runWorkflow(controller,&steps,remaining,&completed,&error);
            result[QStringLiteral("ok")]=ok;
            result[QStringLiteral("steps")]=completed;
            result[QStringLiteral("error")]=error;
            emitJson(result,outPath);
            return ok?0:3;
#else
            return fail(QStringLiteral("Edit workflow requires a PDFium build"));
#endif
        }

        if(editBeta) {
            QJsonObject result{{"ok",false},{"version",QCoreApplication::applicationVersion()},
                {"applicationName",QCoreApplication::applicationName()},{"organizationName",QCoreApplication::organizationName()},
                {"settingsFile",QSettings().fileName()},{"extensionSettingsFile",extfeat::settings().fileName()},
                {"physicalInputUsed",false}};
            QString error;
#if defined(TR_EDIT_BETA) && TR_EDIT_BETA && !defined(TORREADER_NO_PDFIUM)
            using namespace tr::edit;
            const QDir directory(argValue(args,QStringLiteral("--edit-beta-evidence")));
            QLibrary module(QDir(QCoreApplication::applicationDirPath()).filePath(QStringLiteral("tr_edit_module")));
            using Measure=bool (*)(QMainWindow*,QObject*,const L3E18Options*,const L3E18Bindings*,QString*);
            const auto measure=reinterpret_cast<Measure>(module.resolve("tr_edit_beta_evidence"));
            auto* controller=w->findChild<QObject*>(QStringLiteral("contentEditController"));
            L3E18Options options;options.directory=directory.absolutePath();options.source=openPath;
            options.timeoutMs=editTimeoutMs;
            L3E18Bindings bindings;bindings.open=[w](const QString& path){w->openFile(path);spin(1800);};
            bindings.capture=[w]{return grabWindow(w);};
            bindings.idle=[w]{auto* tab=w->currentTabForProbe();
                if(!tab || !tab->view || !tab->renderer || !tab->renderer->waitIdle(0))return false;
                if(!w->probeIsFastMode())return tab->view->hasImage() && !tab->view->renderPending();
                auto* view=w->continuousViewForProbe();
                return view && view->hasPageImage(tab->currentPage)
                    && !view->renderPending()
                    && !tab->renderer->isContinuousPageActive(tab->currentPage);
            };
            bindings.library={&PdfDocument::libAddRef,&PdfDocument::libRelease,&PdfDocument::pdfiumGlobalMutex()};
            if(!measure)error=module.errorString();
            else if(!controller)error=QStringLiteral("The Edit beta controller is unavailable");
            const bool edited=measure && controller && measure(w,controller,&options,&bindings,&error);
            AboutDialog about(BrandTheme::mode()==BrandTheme::Mode::Dark,w);
            about.setAttribute(Qt::WA_ShowWithoutActivating);about.setWindowFlag(Qt::WindowDoesNotAcceptFocus,true);
            about.move(-18000,-18000);about.show();spin(200);
            QString aboutText;
            for(auto* label:about.findChildren<QLabel*>())if(label->text().contains(TR_DISPLAY_VERSION))aboutText=label->text();
            const bool aboutOk=!aboutText.isEmpty() && about.grab().save(directory.filePath("about.png"));
            result["aboutText"]=aboutText;result["aboutVerified"]=aboutOk;
            bool eulaOk=true;QJsonArray eulas;
            if(auto* tabs=about.findChild<QTabWidget*>(QStringLiteral("aboutTabs")))tabs->setCurrentIndex(2);else eulaOk=false;
            for(bool vietnamese:{false,true}) {
                const QString fileName=vietnamese?QStringLiteral("EULA.vi.txt"):QStringLiteral("EULA.txt");
                QFile packaged(QDir(QCoreApplication::applicationDirPath()).filePath(fileName));
                const QByteArray expected=packaged.open(QIODevice::ReadOnly)?packaged.readAll():QByteArray();
                auto* button=about.findChild<QAbstractButton*>(vietnamese?"editEulaVietnamese":"editEulaEnglish");
                if(button)button->click();spin(100);
                auto* dialog=about.findChild<QDialog*>(QStringLiteral("editEulaDialog"));
                auto* text=dialog?dialog->findChild<QPlainTextEdit*>(QStringLiteral("editEulaText")):nullptr;
                const bool verified=button && button->isVisible() && !expected.isEmpty() && dialog && dialog->isVisible()
                    && text && text->isReadOnly() && text->toPlainText()==QString::fromUtf8(expected)
                    && text->toPlainText().contains(QStringLiteral("nothing in this EULA restricts your rights under those licenses"))
                    && dialog->grab().save(directory.filePath(vietnamese?"eula-vi.png":"eula-en.png"));
                eulaOk=eulaOk && verified;
                eulas.append(QJsonObject{{"file",fileName},{"verified",verified},
                    {"sha256",QString::fromLatin1(QCryptographicHash::hash(expected,QCryptographicHash::Sha256).toHex())}});
                if(dialog){dialog->close();QCoreApplication::sendPostedEvents(nullptr,QEvent::DeferredDelete);}
            }
            if(eulaOk)eulaOk=about.grab().save(directory.filePath("about-licenses.png"));
            result["eulaVerified"]=eulaOk;result["eulas"]=eulas;about.hide();
            if(!eulaOk && error.isEmpty())error=QStringLiteral("About Licenses must open both packaged EULA languages unchanged");
            result["ok"]=edited && aboutOk && eulaOk && QCoreApplication::applicationVersion()==QStringLiteral("2.6.0-edit-beta")
                && QCoreApplication::applicationName()==QStringLiteral("TorReader PDF Edit Beta");
#else
            error=QStringLiteral("This verification requires the offline Edit beta build");
#endif
            result["error"]=error;emitJson(result,outPath);return result["ok"].toBool()?0:3;
        }

        if(editE18){
            QString error;
            bool ok=false;
#ifndef TORREADER_NO_PDFIUM
            using namespace tr::edit;
            auto* controller=w->findChild<QObject*>(QStringLiteral("contentEditController"));
            if(!controller)error=QStringLiteral("E18 requires the explicitly enabled EditGate and installed module");
            else {
                QLibrary module(QDir(QCoreApplication::applicationDirPath()).filePath(QStringLiteral("tr_edit_module")));
                module.setLoadHints(QLibrary::ResolveAllSymbolsHint|QLibrary::PreventUnloadHint);
                using Record=bool (*)(QMainWindow*,QObject*,const L3E18Options*,const L3E18Bindings*,QString*);
                const auto record=reinterpret_cast<Record>(module.resolve(editFix?"tr_edit_fix_evidence":drawingDemo?"tr_edit_record_drawing_demo":"tr_edit_record_l3_e18"));
                if(!record)error=module.errorString();
                else {
                    L3E18Options options;
                    options.source=openPath;
                    options.timeoutMs=editTimeoutMs;
                    options.directory=argValue(args,editFix?QStringLiteral("--edit-fix-evidence"):drawingDemo?QStringLiteral("--edit-drawing-demo"):QStringLiteral("--edit-e18"));
                    options.checks=argValue(args,QStringLiteral("--edit-fix-checks"));
                    options.continuous=editFixContinuous;
                    if(drawingDemo){options.page=0;options.dwellMs=1500;}
                    bool pageOk=false;
                    const int page=argValue(args,QStringLiteral("--edit-e18-page")).toInt(&pageOk);
                    if(pageOk)options.page=page-1;
                    L3E18Bindings bindings;
                    bindings.open=[w](const QString& path){w->openFile(path);spin(1800);};
                    bindings.activateDocument=[w](quint64 documentId){
                        for(int ordinal=0;ordinal<w->probeOpenDocCount();++ordinal){
                            w->probeActivateTab(ordinal);
                            auto* tab=w->currentTabForProbe();
                            if(tab && tab->serial==documentId)return true;
                        }
                        return false;
                    };
                    bindings.focusView=[w,timeoutMs=options.timeoutMs](bool continuous,int page,const QPointF& point,double zoomPercent){
                        QElapsedTimer render;render.start();
                        w->probeSetView(continuous,zoomPercent,page+1,point.x(),point.y());
                        bool complete=false;
                        while(auto* tab=w->currentTabForProbe()){
                            if(!tab->view || render.elapsed()>timeoutMs)break;
                            if(continuous && w->continuousViewForProbe()
                                ? w->continuousViewForProbe()->hasPageImage(page)
                                : tab->view->hasImage() || !tab->view->renderVectorThumbnail(0.1).isNull()){
                                complete=true;break;
                            }
                            spin(100);
                        }
                        qInfo().noquote()<<"[edit-focus] page="<<page+1<<"continuous="<<continuous
                            <<"timeoutMs="<<timeoutMs<<"elapsedMs="<<render.elapsed()<<"complete="<<complete;
                        if(!complete)return false;
                        w->probeSetView(continuous,zoomPercent,page+1,point.x(),point.y());
                        spin(700);
                        return w->probeCurrentPage()==page;
                    };
                    bindings.focus=[focus=bindings.focusView,editFixContinuous](int page,const QPointF& point,double zoomPercent){
                        return focus(editFixContinuous,page,point,zoomPercent);
                    };
                    bindings.current=[w]{
                        SelectionViewState state;
                        auto* tab=w->currentTabForProbe();
                        if(!tab || !tab->doc || !tab->doc->isOpen() || !tab->view)return state;
                        state.documentId=tab->serial;
                        state.documentLifetime=tab->view;
                        state.path=tab->doc->filePath();
                        state.revision=quint64(QFileInfo(state.path).lastModified().toMSecsSinceEpoch());
                        if(w->probeIsFastMode() && w->continuousViewForProbe()){
                            auto* view=w->continuousViewForProbe();
                            state.viewport=view->viewport();state.page=view->currentPage();
                            if(view->contentEditPageVisible(tab->currentPage))state.page=tab->currentPage;
                            state.displayToWidget=view->contentEditTransform(state.page);
                            state.toolCompatible=true;
                        }else{
                            state.viewport=tab->view;
                            state.page=tab->view->currentPage();
                            const auto origin=tab->view->pdfToWidget({0,0});
                            const double zoom=tab->view->zoom();
                            state.displayToWidget=QTransform(zoom,0,0,zoom,origin.x(),origin.y());
                            state.toolCompatible=tab->view->tool()==PdfGpuView::ViewTool::Pan;
                        }
                        return state;
                    };
                    bindings.capture=[w]{return grabWindow(w);};
                    bindings.idle=[w]{auto* tab=w->currentTabForProbe();
                        if(!tab || !tab->view || !tab->renderer || !tab->renderer->waitIdle(0))return false;
                        if(!w->probeIsFastMode())return !tab->view->renderPending();
                        auto* view=w->continuousViewForProbe();
                        return view && view->hasPageImage(tab->currentPage)
                            && !view->renderPending()
                            && !tab->renderer->isContinuousPageActive(tab->currentPage);
                    };
                    QFile referenceFont(QStringLiteral(":/brand/fonts/BeVietnamPro-400.ttf"));
                    if(referenceFont.open(QIODevice::ReadOnly))bindings.referenceFont=referenceFont.readAll();
                    bindings.library={&PdfDocument::libAddRef,&PdfDocument::libRelease,&PdfDocument::pdfiumGlobalMutex()};
                    ok=record(w,controller,&options,&bindings,&error);
                }
            }
#else
            error=QStringLiteral("E18 requires a PDFium build");
#endif
            emitJson(QJsonObject{{QStringLiteral("ok"),ok},{QStringLiteral("error"),error},
                                 {QStringLiteral("physicalInputUsed"),false}},outPath);
            std::fflush(stdout);
            std::fflush(stderr);
            return ok?0:3;
        }

        if(editUi) {
            QJsonObject result{{"ok",false},{"physicalInputUsed",false},{"reviewStatus","Awaiting CEO visual review"}};
            const auto fail=[&](const QString& error){result["error"]=error;emitJson(result,outPath);throw EditEvidenceFailure{};};
            const QDir directory(argValue(args,QStringLiteral("--edit-ui-evidence")));
            if(!directory.exists() || openPath.isEmpty())fail("An existing evidence directory and --open PDF are required");
            const auto hashFile=[](const QString& path){
                QFile file(path);if(!file.open(QIODevice::ReadOnly))return QByteArray();
                QCryptographicHash hash(QCryptographicHash::Sha256);
                return hash.addData(&file)?hash.result().toHex():QByteArray();
            };
            auto* bar=w->findChild<QToolBar*>("contentEditToolbar");
            auto* toggle=w->findChild<QAction*>("contentEditEntry");
            if(!bar || !toggle)fail("Toolbar evidence requires the explicitly enabled EditGate and installed module");
            const auto sourceHash=hashFile(openPath);
            if(sourceHash.isEmpty())fail("Cannot hash the source PDF");
            w->openFile(openPath);spin(3000);toggle->setChecked(true);
            QElapsedTimer ready;ready.start();
            while(w->property("contentEditStatus").toString()!="ready" && ready.elapsed()<60000)spin(100);
            if(w->property("contentEditStatus").toString()!="ready")fail("The app's Edit toolbar did not become ready");
            QString documentTab;
            for(auto* tabs:w->findChildren<QTabBar*>())for(int i=0;i<tabs->count();++i)
                if(tabs->tabText(i).contains(QFileInfo(openPath).fileName()))documentTab=tabs->tabText(i);
            if(documentTab.isEmpty())fail("The PDF tab does not preserve the Unicode source filename");
            result["documentTabText"]=documentTab;
            BrandTheme::applyToApp(BrandTheme::Mode::Light);spin(300);
            QJsonArray captures;
            const auto rectJson=[](const QRect& r){return QJsonArray{r.x(),r.y(),r.width(),r.height()};};
            for(int targetWidth:{1296,1920}) {
                w->resize(targetWidth,800);spin(500);
                if(w->width()!=targetWidth || bar->height()!=42)fail("Unexpected toolbar/window dimensions");
                QJsonArray controls;QVector<QRect> occupied;
                for(auto* action:bar->actions()) {
                    auto* widget=bar->widgetForAction(action);
                    if(!action->isVisible() || !widget || !widget->isVisible())continue;
                    const auto bounds=QRect(widget->mapTo(bar,QPoint()),widget->size());
                    if(!bar->rect().contains(bounds))fail("Clipped Edit toolbar control: "+action->text());
                    for(const auto& previous:occupied)if(previous.intersects(bounds))fail("Overlapping Edit toolbar controls");
                    occupied.append(bounds);
                    QJsonObject control{{"name",action->objectName()},{"text",action->text()},
                        {"separator",action->isSeparator()},{"enabled",action->isEnabled()},{"rect",rectJson(bounds)}};
                    if(auto* button=qobject_cast<QToolButton*>(widget)) {
                        if(button->icon().isNull() || button->toolButtonStyle()!=Qt::ToolButtonIconOnly
                            || button->toolTip().isEmpty() || button->accessibleName().isEmpty())
                            fail("Missing icon, tooltip or accessible name: "+action->text());
                        control["brandIcon"]=action->property("brandIcon").toString();
                        control["tooltip"]=button->toolTip();control["accessibleName"]=button->accessibleName();
                    }
                    controls.append(control);
                }
                auto* overflow=w->findChild<QAction*>("contentEditOverflow");
                if(!overflow || overflow->isVisible()!=(targetWidth==1296))fail("Unexpected Edit overflow state");
                for(const auto* name:{"contentEditFilterProperties","contentEditChangeProperties","contentEditTransform","contentEditSaveCopy"}) {
                    auto* action=w->findChild<QAction*>(name);
                    if(!action || bar->actions().contains(action)!=(targetWidth==1920)
                        || (targetWidth==1296 && !overflow->menu()->actions().contains(action)))fail("A trailing group is missing from its toolbar/menu location");
                }
                if(auto* progress=w->findChild<QProgressBar*>("contentEditProgress");progress && progress->isVisible())
                    fail("The idle Edit progress bar is visible");
                const auto image=grabWindow(w);
                const double sx=double(image.width())/w->width(),sy=double(image.height())/w->height();
                const auto origin=bar->mapTo(w,QPoint());
                const auto toolbarImage=image.copy(QRect(qRound(origin.x()*sx),qRound(origin.y()*sy),
                    qRound(bar->width()*sx),qRound(bar->height()*sy)));
                const auto toolbarName=QString("edit-toolbar-%1.png").arg(targetWidth);
                const auto windowName=QString("edit-window-%1.png").arg(targetWidth);
                if(QFile::exists(directory.filePath(toolbarName)) || QFile::exists(directory.filePath(windowName)))fail("Refusing to overwrite existing toolbar evidence");
                if(image.isNull() || toolbarImage.isNull() || !image.save(directory.filePath(windowName))
                    || !toolbarImage.save(directory.filePath(toolbarName)))fail("Cannot save toolbar evidence PNGs");
                captures.append(QJsonObject{{"windowWidth",targetWidth},{"windowSize",QJsonArray{image.width(),image.height()}},
                    {"toolbarRect",rectJson(bar->geometry())},{"toolbarImage",toolbarName},{"windowImage",windowName},
                    {"toolbarSha256",QString::fromLatin1(hashFile(directory.filePath(toolbarName)))},
                    {"windowSha256",QString::fromLatin1(hashFile(directory.filePath(windowName)))},
                    {"overflowVisible",overflow->isVisible()},{"controls",controls}});
            }
            const auto finalHash=hashFile(openPath);
            if(finalHash!=sourceHash)fail("The source PDF hash changed during toolbar evidence capture");
            result["ok"]=true;result["captures"]=captures;
            result["source"]=openPath;result["sourceSha256Before"]=QString::fromLatin1(sourceHash);
            result["sourceSha256After"]=QString::fromLatin1(finalHash);
            result["theme"]=BrandTheme::modeName(BrandTheme::mode());
            result["inputMethod"]="Qt QAction only; offscreen window, no OS input or clipboard commands";
            emitJson(result,outPath);return 0;
        }

        if (!openPath.isEmpty()) {
            w->openFile(openPath);
            spin(3000);
        }

        spin(waitMs);

        if (args.contains(QStringLiteral("--ui-dump"))) {
            if (args.contains(QStringLiteral("--ui-shot"))) {
                const QString pngPath = argValue(args, QStringLiteral("--ui-shot"));
                int shotCode = 3;
                const QJsonObject shot = doShot(w, pngPath, shotMethod, shotCode);
                emitJson(shot, outPath.isEmpty()
                                    ? QString()
                                    : outPath + QStringLiteral(".shot.json"));
            }
            emitJson(dumpAll(w), outPath);
            std::fflush(stdout);
            std::fflush(stderr);
            std::_Exit(0);
        }

        if (args.contains(QStringLiteral("--ui-navpane-cycles"))) {
            bool countOk = false;
            const int requestedCycles = argValue(args, QStringLiteral("--ui-navpane-cycles")).toInt(&countOk);
            QObject* target = findTarget(w, QStringLiteral("view.navpane"));
            auto* action = qobject_cast<QAction*>(target);
            if (!countOk || requestedCycles < 1 || requestedCycles > 1000 || !action || !action->isCheckable()) {
                emitJson(QJsonObject{{QStringLiteral("ok"), false},
                    {QStringLiteral("error"), QStringLiteral("Invalid cycle count or Navigation Pane action is unavailable")}}, outPath);
                std::fflush(stdout);
                std::fflush(stderr);
                std::_Exit(3);
            }

            QJsonArray cycles;
            QJsonArray failures;
            int cyclesPassed = 0;
            for (int i = 1; i <= requestedCycles; ++i) {
                if (action->isChecked()) action->trigger();
                if (action->isChecked()) {
                    failures.append(QStringLiteral("cycle %1 could not close the pane before reopening").arg(i));
                    cycles.append(QJsonObject{{QStringLiteral("cycle"), i}, {QStringLiteral("passed"), false}});
                    continue;
                }
                action->trigger();
                spin(10);
                const QJsonObject opened = navigationPaneState(w);
                const bool openedOk = action->isChecked()
                    && opened.value(QStringLiteral("visible")).toBool()
                    && opened.value(QStringLiteral("width")).toInt() >= 180
                    && opened.value(QStringLiteral("savedWidth")).toInt() == 260;
                action->trigger();
                spin(10);
                const QJsonObject closed = navigationPaneState(w);
                const bool closedOk = !action->isChecked()
                    && !closed.value(QStringLiteral("visible")).toBool();
                const bool passed = openedOk && closedOk;
                if (passed) {
                    ++cyclesPassed;
                } else {
                    failures.append(QStringLiteral("cycle %1: opened=%2, width=%3, saved=%4, closedVisible=%5")
                        .arg(i).arg(openedOk).arg(opened.value(QStringLiteral("width")).toInt())
                        .arg(opened.value(QStringLiteral("savedWidth")).toInt())
                        .arg(closed.value(QStringLiteral("visible")).toBool()));
                }
                cycles.append(QJsonObject{
                    {QStringLiteral("cycle"), i},
                    {QStringLiteral("openedVisible"), opened.value(QStringLiteral("visible"))},
                    {QStringLiteral("openedWidth"), opened.value(QStringLiteral("width"))},
                    {QStringLiteral("savedWidth"), opened.value(QStringLiteral("savedWidth"))},
                    {QStringLiteral("closedVisible"), closed.value(QStringLiteral("visible"))},
                    {QStringLiteral("passed"), passed}});
            }
            const bool ok = cyclesPassed == requestedCycles && failures.isEmpty();
            emitJson(QJsonObject{
                {QStringLiteral("ok"), ok},
                {QStringLiteral("cyclesRequested"), requestedCycles},
                {QStringLiteral("cyclesPassed"), cyclesPassed},
                {QStringLiteral("cycles"), cycles},
                {QStringLiteral("navigationPaneAfterFinalClose"), navigationPaneState(w)},
                {QStringLiteral("failures"), failures},
                {QStringLiteral("loi19Accepted"), ok},
                {QStringLiteral("h4Accepted"), false}}, outPath);
            std::fflush(stdout);
            std::fflush(stderr);
            std::_Exit(ok ? 0 : 3);
        }

        // U3 (Sol37 v2): xuat ban do ky vieng (TrCmd) nhanh, khong can tai lieu,
        // de harness quet UIA tren Windows join theo ten va cham cac truong
        // expected/tooltip/checked/focus. Cu phap: TorReader --uia-map out.json
        if (args.contains(QStringLiteral("--uia-map"))) {
            QJsonObject root;
            root[QStringLiteral("schema")] = 1;
            root[QStringLiteral("app")] = QStringLiteral("TorReader PDF");
            root[QStringLiteral("version")] = QCoreApplication::applicationVersion();
            root[QStringLiteral("expected")] = expectedMap(w);
            emitJson(root, argValue(args, QStringLiteral("--uia-map")));
            std::fflush(stdout);
            std::fflush(stderr);
            std::_Exit(0);
        }

        if (args.contains(QStringLiteral("--merge-shot"))) {
            const QString pngPath = argValue(args, QStringLiteral("--merge-shot"));
            w->probeMergeShot(pngPath, !args.contains(QStringLiteral("--merge-empty")));
            QJsonObject o;
            o[QStringLiteral("ok")] = true;
            o[QStringLiteral("png")] = pngPath;
            emitJson(o, outPath.isEmpty() ? QString() : outPath + QStringLiteral(".merge.json"));
            std::_Exit(0);
        }

        if (args.contains(QStringLiteral("--ui-click"))) {
            const QString name = argValue(args, QStringLiteral("--ui-click"));
            QObject* target = findTarget(w, name);
            if (!target) {
                QJsonObject o;
                o[QStringLiteral("ok")] = false;
                o[QStringLiteral("loi")] = QStringLiteral("khong tim thay control");
                emitJson(o, outPath);
                std::fflush(stdout);
                std::fflush(stderr);
                std::_Exit(3);
            }

            bool disabled = false;
            if (QWidget* qw = qobject_cast<QWidget*>(target))
                disabled = !qw->isEnabled();
            else if (QAction* qa = qobject_cast<QAction*>(target))
                disabled = !qa->isEnabled();
            if (disabled) {
                QJsonObject o;
                o[QStringLiteral("ok")] = false;
                o[QStringLiteral("loi")] = QStringLiteral("control dang bi vo hieu");
                emitJson(o, outPath);
                std::fflush(stdout);
                std::fflush(stderr);
                std::_Exit(4);
            }

            const bool isAction = (qobject_cast<QAction*>(target) != nullptr);
            const bool isButton = (qobject_cast<QAbstractButton*>(target) != nullptr);
            if (!isAction && !isButton) {
                QJsonObject o;
                o[QStringLiteral("ok")] = false;
                o[QStringLiteral("loi")] = QStringLiteral("khong bam duoc");
                emitJson(o, outPath);
                std::fflush(stdout);
                std::fflush(stderr);
                std::_Exit(3);
            }

            const QMap<QString, QString> before = snapshotState(w);
            bool fired = false;
            QString dialogCls, dialogTitle, dialogShot;
            {
                ModalGuard guard;
                if (isAction) {
                    QAction* a = qobject_cast<QAction*>(target);
                    a->trigger();
                } else {
                    QAbstractButton* b = qobject_cast<QAbstractButton*>(target);
                    b->click();
                }
                spin(600);
                fired = guard.fired();
                dialogCls = guard.cls();
                dialogTitle = guard.title();
                dialogShot = guard.shot();
            }
            const QJsonArray changed = diffState(before, snapshotState(w));

            QJsonObject o;
            o[QStringLiteral("ok")] = true;
            o[QStringLiteral("target")] = name;
            o[QStringLiteral("kind")] = isAction ? QStringLiteral("action")
                                                 : QStringLiteral("button");
            o[QStringLiteral("cmd")] = target->property("cmdId").toString();
            o[QStringLiteral("reaction")] = fired ? QStringLiteral("dialog")
                : (!changed.isEmpty() ? QStringLiteral("state") : QStringLiteral("none"));
            if (fired) {
                QJsonObject d;
                d[QStringLiteral("class")] = dialogCls;
                d[QStringLiteral("title")] = dialogTitle;
                if (!dialogShot.isEmpty())
                    d[QStringLiteral("shot")] = dialogShot;
                o[QStringLiteral("dialog")] = d;
            } else {
                o[QStringLiteral("dialog")] = QJsonValue(QJsonValue::Null);
            }
            o[QStringLiteral("changed")] = changed;
            if (name == QStringLiteral("view.navpane")) {
                o[QStringLiteral("navigationPane")] = navigationPaneState(w);
            }
            emitJson(o, outPath);
            std::fflush(stdout);
            std::fflush(stderr);
            std::_Exit(0);
        }

        if (args.contains(QStringLiteral("--run"))) {
            const QString id = argValue(args, QStringLiteral("--run"));

            QString argsJson;
            for (int i = 0; i < args.size(); ++i) {
                const QString& s = args.at(i);
                if (s == QStringLiteral("--run")) {
                    if (i + 2 < args.size()) {
                        const QString cand = args.at(i + 2);
                        if (!cand.startsWith(QStringLiteral("--"))) argsJson = cand;
                    }
                    break;
                }
                if (s.startsWith(QStringLiteral("--run="))) {
                    if (i + 1 < args.size()) {
                        const QString cand = args.at(i + 1);
                        if (!cand.startsWith(QStringLiteral("--"))) argsJson = cand;
                    }
                    break;
                }
            }

            QJsonValue parsedArgs;
            bool hasArgs = false;
            if (!argsJson.isEmpty()) {
                QJsonParseError err;
                const QJsonDocument doc =
                    QJsonDocument::fromJson(argsJson.toUtf8(), &err);
                if (err.error == QJsonParseError::NoError && !doc.isNull()) {
                    if (doc.isObject()) {
                        parsedArgs = doc.object();
                        hasArgs = true;
                    } else if (doc.isArray()) {
                        parsedArgs = doc.array();
                        hasArgs = true;
                    }
                }
            }

            const QMap<QString, QString> before = snapshotState(w);
            bool fired = false;
            QString dialogCls, dialogTitle, dialogShot;
            QJsonObject r;
            {
                ModalGuard guard;
                r = TrCmd::run(id);
                spin(600);
                fired = guard.fired();
                dialogCls = guard.cls();
                dialogTitle = guard.title();
                dialogShot = guard.shot();
            }
            const QJsonArray changed = diffState(before, snapshotState(w));

            r[QStringLiteral("reaction")] = fired ? QStringLiteral("dialog")
                : (!changed.isEmpty() ? QStringLiteral("state") : QStringLiteral("none"));
            if (fired) {
                QJsonObject d;
                d[QStringLiteral("class")] = dialogCls;
                d[QStringLiteral("title")] = dialogTitle;
                if (!dialogShot.isEmpty())
                    d[QStringLiteral("shot")] = dialogShot;
                r[QStringLiteral("dialog")] = d;
            } else {
                r[QStringLiteral("dialog")] = QJsonValue(QJsonValue::Null);
            }
            r[QStringLiteral("changed")] = changed;
            if (hasArgs) r[QStringLiteral("args")] = parsedArgs;

            emitJson(r, outPath);
            std::fflush(stdout);
            std::fflush(stderr);
            const bool ok = r.value(QStringLiteral("ok")).toBool(false);
            std::_Exit(ok ? 0 : 3);
        }

        if (args.contains(QStringLiteral("--ui-shot"))) {
            const QString pngPath = argValue(args, QStringLiteral("--ui-shot"));
            int shotCode = 3;
            const QJsonObject o = doShot(w, pngPath, shotMethod, shotCode);
            emitJson(o, outPath);
            std::fflush(stdout);
            std::fflush(stderr);
            std::_Exit(shotCode);
        }

        return 0;
    } catch (const EditEvidenceFailure&) {
        return 3;
    } catch (...) {
        QJsonObject o;
        o[QStringLiteral("ok")] = false;
        o[QStringLiteral("loi")] = QStringLiteral("ngoai le");
        const QByteArray ba = QJsonDocument(o).toJson(QJsonDocument::Compact);
        std::fwrite(ba.constData(), 1, static_cast<size_t>(ba.size()), stdout);
        std::fputc('\n', stdout);
        std::fflush(stdout);
        std::fflush(stderr);
        std::_Exit(3);
    }
}

}  // namespace UiAutomation
