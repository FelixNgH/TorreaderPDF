#pragma once
// ══════════════════════════════════════════════════════════════════════════════
// TR-T1 — SIDEBAR TOOLS (panel trái, mở bằng icon "wrench" trên dãy icon trái).
//   Cùng danh sách với menu Tools: nhóm (gập/mở) + tool, ô tìm ở đầu.
//   Chỉ hiện tool đã có ⇒ không có nút chết.
// ══════════════════════════════════════════════════════════════════════════════

#include <QHash>
#include <QList>
#include <QString>
#include <QWidget>

class QLineEdit;
class QVBoxLayout;
class QScrollArea;
class QToolButton;

class ToolsSidebar : public QWidget {
    Q_OBJECT
public:
    explicit ToolsSidebar(QWidget* parent = nullptr);

    void applyFilter(const QString& text);
    void expandAll(bool on);
    void restyle();          // vẽ lại màu chữ/nền theo theme hiện tại

signals:
    void toolActivated(const QString& entryId);

private:
    struct GroupUi {
        QToolButton* header = nullptr;
        QWidget*     body   = nullptr;
        QList<QWidget*> rows;
    };

    QLineEdit*   m_search = nullptr;
    QScrollArea* m_scroll = nullptr;
    QWidget*     m_host   = nullptr;
    QVBoxLayout* m_list   = nullptr;
    QList<GroupUi> m_groups;
};
