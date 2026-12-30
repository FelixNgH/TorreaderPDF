#pragma once
#include <QDialog>
#include <QAbstractScrollArea>
#include <QCache>
#include <QSet>
#include <QTimer>
#include <QTransform>
#include <atomic>
#include "core/CrossCheckProject.h"
class QTreeWidget;
class QTreeWidgetItem;
class QPushButton;
class QComboBox;
class QLabel;
class QUndoStack;
class QSpinBox;
class QDoubleSpinBox;
struct CrossCheckEngine;
struct CrossCheckPage { QSizeF size; QTransform pdfToNorm; };

class CrossCheckPane : public QAbstractScrollArea {
    Q_OBJECT
public:
    explicit CrossCheckPane(bool sideB, QWidget* parent = nullptr);
    void setPages(const QVector<CrossCheckPage>& pages);
    void setPairs(const QVector<crosscheck::Pair>& pairs, const QString& selected);
    void acceptImage(int page, const QImage& image, const QString& error);
    void jump(const crosscheck::Pin& pin);
    void setZoom(double zoom);
    void fitWidth();
    void restore(const crosscheck::ViewState& state);
    crosscheck::ViewState viewState() const;
    QPointF pinViewport(const crosscheck::Pin& pin) const;
    QPointF pdfAt(int page, const QPointF& normalized) const;
    int pageCount() const { return m_pages.size(); }
    bool hasImage(int page) const { return m_images.contains(page); }
    bool linkMode = false;
signals:
    void renderRequested(int page);
    void pinPlaced(int page, QPointF point);
    void pairClicked(QString id);
    void viewChanged();
protected:
    void paintEvent(QPaintEvent*) override;
    void resizeEvent(QResizeEvent*) override;
    void mousePressEvent(QMouseEvent*) override;
    void mouseMoveEvent(QMouseEvent*) override;
    void mouseReleaseEvent(QMouseEvent*) override;
    void wheelEvent(QWheelEvent*) override;
private:
    QRectF pageRect(int page) const;
    void relayout();
    void requestVisible();
    QVector<CrossCheckPage> m_pages;
    QVector<crosscheck::Pair> m_pairs;
    QString m_selected;
    QCache<int, QImage> m_images;
    QSet<int> m_failed;
    QVector<double> m_tops;
    double m_zoom = 1, m_width = 0, m_height = 0;
    bool m_sideB = false, m_rendering = false, m_dragging = false;
    QPoint m_last;
    QTimer m_requestTimer;
};

class CrossCheckDialog : public QDialog {
    Q_OBJECT
public:
    explicit CrossCheckDialog(const QStringList& openPdfs = {}, QWidget* parent = nullptr);
    ~CrossCheckDialog() override;
    void openPdfs(const QString& a, const QString& b);
    void openProject(const QString& path);
    static int probe(const QStringList& args);
    static int entryProbe(const QStringList& args);
protected:
    void closeEvent(QCloseEvent*) override;
    void reject() override;
private:
    void startOpen(const QString& a, const QString& b, const QString& project);
    void render(bool sideB, int page);
    void place(bool sideB, int page, const QPointF& point);
    void rebuild();
    void commit(const QVector<crosscheck::Pair>& pairs, const QString& label);
    void select(const QString& id, bool navigate = true);
    void navigate(int delta);
    int selectedIndex() const;
    void editItem(QTreeWidgetItem* item, int column);
    void saveProject(const QString& path);
    void exportFiles(const QString& path, int kind);
    bool confirmDiscard();
    void setBusy(bool busy, const QString& text);
    void reportError(const QString& error);
    void updateTitle();
    crosscheck::Project m_project;
    CrossCheckPane *m_a = nullptr, *m_b = nullptr;
    QTreeWidget* m_table = nullptr;
    QComboBox *m_filter = nullptr, *m_status = nullptr;
    QPushButton* m_link = nullptr;
    QLabel* m_message = nullptr;
    QUndoStack* m_undo = nullptr;
    QString m_selected, m_pending, m_projectPath, m_error;
    int m_replaceSide = -1;
    bool m_busy = false, m_rebuilding = false, m_viewDirty = false, m_probe = false;
    std::shared_ptr<CrossCheckEngine> m_engine;
};
