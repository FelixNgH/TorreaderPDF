#pragma once
#include <QWidget>
#include <QList>
#include <QString>
#include <functional>
class QAction; class QPushButton; class QToolButton; class QVBoxLayout; class QScrollArea;

class ToolsPanel : public QWidget {
    Q_OBJECT
public:
    struct Item {
        QString id;
        QString text;
        QAction* action = nullptr;
        std::function<void()> fn;
    };
    explicit ToolsPanel(QWidget* parent = nullptr);
    void addGroup(const QString& id, const QString& title, const QString& iconName, const QList<Item>& items);
    bool isExpanded() const { return m_expanded; }
    void setExpanded(bool on);
    void openGroup(const QString& id);
    void refreshIcons();
protected:
    // LOI_CHU_2510-3: keo tay cam splitter ra ngoai tu trang thai thu gon (rail
    // 40px) thi tu mo accordion — panel theo chieu rong chuot.
    void resizeEvent(QResizeEvent* e) override;
signals:
    void expandedChanged(bool on);
private:
    struct Group {
        QString id;
        QString title;
        QString iconName;
        QList<Item> items;
        QToolButton* railBtn = nullptr;
        QToolButton* headerBtn = nullptr;
        QWidget* content = nullptr;
        QVBoxLayout* contentLayout = nullptr;
        bool open = false;
    };
    QList<Group> m_groups;
    QWidget* m_rail = nullptr;
    QVBoxLayout* m_railLayout = nullptr;
    QWidget* m_headerRow = nullptr;
    QToolButton* m_collapseBtn = nullptr;
    QScrollArea* m_scroll = nullptr;
    QWidget* m_accordion = nullptr;
    QVBoxLayout* m_accordionLayout = nullptr;
    bool m_expanded = false;
    Group* findGroup(const QString& id);
    void setGroupOpen(Group* g, bool open);
    void buildItemButton(QPushButton* btn, const Item& it);
};
