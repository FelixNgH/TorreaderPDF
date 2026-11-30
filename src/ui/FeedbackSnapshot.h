// TR-A1 — edit a window snapshot before attaching it to feedback.
// Pen (freehand mark) + Cover (opaque redaction of sensitive regions).
// A cover is a SOLID black rectangle baked into the pixels — not a translucent
// overlay — so the hidden content is genuinely gone from the uploaded WebP.
#pragma once

#include <QDialog>
#include <QImage>
#include <QPoint>
#include <QRect>
#include <QVector>

class QButtonGroup;
class QLabel;

namespace FeedbackUi {

class Canvas : public QWidget {
    Q_OBJECT
public:
    enum Tool { Pen, Cover };
    explicit Canvas(const QImage& image, QWidget* parent = nullptr);

    void setTool(Tool t) { m_tool = t; }
    void undo();
    void reset();
    QImage result() const { return m_image; }

signals:
    void changed(bool canUndo);

protected:
    void paintEvent(QPaintEvent* e) override;
    void mousePressEvent(QMouseEvent* e) override;
    void mouseMoveEvent(QMouseEvent* e) override;
    void mouseReleaseEvent(QMouseEvent* e) override;
    void resizeEvent(QResizeEvent* e) override;

private:
    QRect  displayRect() const;
    QPoint toImage(const QPoint& widgetPos) const;
    void   pushUndo();

    QImage       m_original;
    QImage       m_image;
    QVector<QImage> m_history;
    Tool         m_tool = Pen;
    bool         m_drawing = false;
    QPoint       m_last;
    QPoint       m_start;
    QRect        m_rubber;
};

class SnapshotEditor : public QDialog {
    Q_OBJECT
public:
    explicit SnapshotEditor(const QImage& image, QWidget* parent = nullptr);
    QImage result() const;

private:
    Canvas* m_canvas = nullptr;
};

} // namespace FeedbackUi
