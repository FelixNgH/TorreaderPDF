#pragma once
#include <QWidget>
#include <QList>
#include <QRectF>
#include <QString>

class QLineEdit;
class QLabel;
class QPushButton;
class QCheckBox;
class QTimer;

// Floating find bar, shown at top-right of the viewport via Ctrl+F.
// Shares the same TextSearch instance as the sidebar SearchPanel.
class FindBar : public QWidget {
    Q_OBJECT
public:
    explicit FindBar(QWidget* parent = nullptr);

    void reset();
    void setFoundCount(int total);
    void setCurrentMatch(int index);

signals:
    void searchRequested(const QString& query, Qt::CaseSensitivity cs, bool matchDiacritics);
    void navigateNext();
    void navigatePrev();
    void clearSearchHighlights();
    void findBarOpened();
    void findBarClosed();
    // Vong 16 (Z4): bo dem hien/an lam doi be rong noi dung cua thanh — MainWindow
    // dung tin hieu nay de tinh lai vi tri + be rong (placeFindBar).
    void layoutChanged();

protected:
    void paintEvent(QPaintEvent* e) override;   // DB-GD v7: the noi dac (khong de trang xuyen qua o HC)

public slots:
    void showAndFocus();
    void onFound();
    void onSearchComplete(int total);
    void closeBar();
    // Vong 16 (GOP_Y vong 15 muc 8): icon chevron-up/down + x phai theo token mau
    // — goi lai khi doi che do Sang/Toi/HC (icon Lucide duoc to theo mode hien tai).
    void refreshIcons();

private slots:
    void onTextChanged(const QString& text);
    void onReturnPressed();
    void onNextClicked();
    void onPrevClicked();

private:
    void updateLabel();
    void triggerSearch();

    QLineEdit*   m_input             = nullptr;
    QLabel*      m_matchLabel        = nullptr;
    QPushButton* m_prevBtn           = nullptr;
    QPushButton* m_nextBtn           = nullptr;
    QCheckBox*   m_matchCase         = nullptr;
    QCheckBox*   m_matchDiacritics   = nullptr;
    QPushButton* m_closeBtn          = nullptr;

    QTimer*      m_debounce   = nullptr;
    int          m_matchCount = 0;
    int          m_matchCurrent = 0;
    // Vong 16: DANG tim (debounce/spawn da goi, chua co ket qua cuoi) — trong
    // khoang nay khong vien do (chua biet 0 ket qua hay la chay cham).
    bool         m_searchActive = false;
};
