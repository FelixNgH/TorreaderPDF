#pragma once
#include <QWidget>
#include <QString>
#include <QPixmap>

class QVBoxLayout;
class QFrame;

// Man chao (chua mo tep): logo + tieu de + nut Open + danh sach tep gan day.
// Ve bang widget thuong, theo token BrandTheme (Sang/Toi/HC). DB-01.
class WelcomePage : public QWidget {
    Q_OBJECT
public:
    explicit WelcomePage(QWidget* parent = nullptr);
    // Doc lai BrandTheme::tokens() va dung lai giao dien (goi khi doi theme).
    void applyTheme();

    // Tep gan day (QSettings recent/files), moi nhat truoc, toi da kMaxRecent.
    static QStringList recentFiles();
    static void addRecent(const QString& path);
    static void removeRecent(const QString& path);
    static constexpr int kMaxRecent = 5;

    // B1: nap lai toan bo trang (dung khi tab Home duoc kich hoat lai — Recent moi).
    void rebuild();
    // Vong 16 (verifier: "thuoc/luoi ro sang trang Home"): khi CO tai lieu dang mo,
    // tab Home KHONG ve thuoc ke co so de khong lan voi tab tep.
    void setFileOpen(bool on) { if (m_fileOpen != on) { m_fileOpen = on; m_grid = QPixmap(); update(); } }

signals:
    void openRequested();
    void openPathRequested(const QString& path);

protected:
    void showEvent(QShowEvent* e) override;
    void paintEvent(QPaintEvent* e) override;
    void resizeEvent(QResizeEvent* e) override;
    void dragEnterEvent(QDragEnterEvent* e) override;
    void dragLeaveEvent(QDragLeaveEvent* e) override;
    void dropEvent(QDropEvent* e) override;

private:
    bool m_fileOpen = false;   // vong 16: an thuoc ke khi co tai lieu dang mo
    QVBoxLayout* m_root = nullptr;
    QPixmap m_grid;
    QFrame* m_zone = nullptr;
    QString m_zoneNormal, m_zoneOver;
};
