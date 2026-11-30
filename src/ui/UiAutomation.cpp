// SPDX-License-Identifier: GPL-3.0-or-later
#include "UiAutomation.h"
#include "MainWindow.h"
#include "CommandRegistry.h"
#include "core/AppVersion.h"    // TR-BETA1 — TR_DISPLAY_VERSION cho tiêu đề ui-dump
#include "BrandTheme.h"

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
#include <QtGui/QAction>
#include <QtGui/QImage>
#include <QtGui/QPainter>
#include <QtGui/QPixmap>
#include <QtGui/QFontDatabase>
#include <QtGui/QFontInfo>
#ifndef TORREADER_NO_PDFIUM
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

namespace UiAutomation {
namespace {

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
    gl->makeCurrent();
    QOpenGLContext* ctx = gl->context();
    if (!ctx) { return QImage(); }
    QOpenGLFunctions* f = ctx->functions();
    const qreal dpr = gl->devicePixelRatioF();
    const int pw = qRound(gl->width() * dpr), ph = qRound(gl->height() * dpr);
    if (pw <= 0 || ph <= 0) { gl->doneCurrent(); return QImage(); }
    f->glBindFramebuffer(GL_FRAMEBUFFER, gl->defaultFramebufferObject());
    QImage img(pw, ph, QImage::Format_RGBA8888);
    f->glPixelStorei(GL_PACK_ALIGNMENT, 1);
    f->glReadPixels(0, 0, pw, ph, GL_RGBA, GL_UNSIGNED_BYTE, img.bits());
    gl->doneCurrent();
    QImage out = img.mirrored(false, true).convertToFormat(QImage::Format_RGB32);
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
        if (nearlyWhite(fb) || nearlyBlack(fb))
            continue;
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
            if (nearlyWhite(fb) || nearlyBlack(fb))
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

bool waitCentralPainted(MainWindow* w, int maxMs = 20000)
{
    if (!w) return false;
    QWidget* c = centralView(w);
    if (!c) return true;

    QElapsedTimer timer;
    timer.start();
    for (;;) {
        spin(250);
        forceRepaint(w);
        const QImage img = grabWindow(w);
        if (!img.isNull()) {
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

    if (hasOpen && (requested == QStringLiteral("grab")
                    || requested == QStringLiteral("auto"))) {
        waitCentralPainted(w, paintTimeoutMs);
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
    const bool centralPainted = cv ? centralLooksPainted(img, centralRect) : true;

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
        o[QStringLiteral("loi")] = QStringLiteral("vung trang PDF trong (nonwhite < 2%)");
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
        || args.contains(QStringLiteral("--run"))
        || args.contains(QStringLiteral("--ui-shot"))
        || args.contains(QStringLiteral("--uia-map"))        // U3 (Sol37 v2): ban do ky vieng cho quet UIA
        || args.contains(QStringLiteral("--merge-shot"));   // Z2 probe-only (hoi quy nut Merge)
}

int run(QApplication& app)
{
    Q_UNUSED(app);
    try {
        const QStringList args = QCoreApplication::arguments();
        if (!requested(args))
            return 0;

        int width = 1280;
        int height = 800;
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
        if (qgetenv("TR_UI_OFFSCREEN_POS") == "1") {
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
