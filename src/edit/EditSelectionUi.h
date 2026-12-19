#pragma once
#include "EditSelection.h"
#include "EditVectorUi.h"
#include <QObject>
#include <QIcon>
#include <QJsonArray>
#include <QPointer>
#include <QWidget>
class QMainWindow;
class QToolBar;
class QMenu;
namespace tr::edit {
struct RedactUiSession {
    QString previewPath,savePath;
    std::function<bool(const QVector<pdfredact::Box>&,bool,const QString&,
        pdfredact::Report*,QString*)> applyAndSave;
};
// BETA-128 step 1: Delete's dirty rectangle rendered by the edit worker (empty when absent).
struct EditDirtyPatch {
    int page=-1;
    QRect px;
    double zoom=0;
    QImage image;
};
struct SelectionViewState {
    QPointer<QWidget> viewport;
    QString path;
    // User-visible Save target when the viewer itself reads a working file.
    QString savePath;
    quint64 documentId=0, revision=0;
    int page=-1;
    QTransform displayToWidget;
    bool toolCompatible=true;
    // The tab owner may differ from a shared continuous-view viewport.
    QPointer<QObject> documentLifetime;
    // Authenticated viewer credentials and the content-modification permission.
    // Passwords live only in memory; annotation permission does not grant Edit.
    QByteArray password;
    bool editingAllowed=true;
};
struct SelectionUiBindings {
    // Keep the preferred page while visible; -1 chooses the current page.
    std::function<SelectionViewState(int preferredPage)> current;
    std::function<int(const QPoint&)> pageAt;
    // Optional host hit test for comments/markup (viewport coordinates). When it
    // hits and no PDF content is nearer, Edit passes the press, drag, release and
    // Delete to the host instead of consuming them.
    std::function<bool(const QPoint&)> markupAt;
    // Runs on a worker and may outlive the UI. Own its resources; do not capture
    // a host/document pointer. The index returned must be detached from PDFium.
    std::function<std::shared_ptr<SelectionIndex>(const QString&,int,std::atomic_bool&,std::atomic_int&)> load;
    std::function<void()> activate;
    std::function<VectorEditResult(const SelectionViewState&,const VectorEditRequest&,
        std::atomic_bool&,std::atomic_int&)> edit;
    std::function<void(std::function<bool(quint64)>)> registerCloseGuard;
    // Return true when the live edit session handles the host's Save / Save As.
    std::function<void(std::function<bool(quint64,bool)>)> registerSaveHandler;
    std::function<void(quint64)> activateDocument;
    std::function<std::shared_ptr<SelectionIndex>(const SelectionViewState&,
        std::atomic_bool&,std::atomic_int&)> loadDocument;
    // Schedules resource release; must never wait for PDFium on the UI thread.
    std::function<void(quint64)> releaseDocument;
    // Delivered on the UI thread, including edits completed after a tab switch.
    // Empty updates with discard=true restore the document's original pages.
    // removedBoundsPt: bbox (pt) cua doi tuong vua xoa, rong neu khong phai Delete.
    std::function<void(const SelectionViewState&,const QHash<int,QByteArray>&,bool discard,const QVector<QRectF>& removedBoundsPt,const EditDirtyPatch& dirty)> contentChanged;
    std::function<void(const SelectionViewState&,const QString&)> saved;
    // T12 (DE 18/12): buoc lich su noi dung hoan tat. step: 0 = thao tac moi, 1 = undo, 2 = redo, 3 = discard.
    std::function<void(const SelectionViewState&,int step)> historyStep;
    // T12 (DE 19/12 muc 5): true => Ctrl+Z (Edit BAT) phai roi xuong hoan tac CHU THICH (MainWindow::doUndo), khong nuot.
    std::function<bool(const SelectionViewState&)> undoGoesToMarkup;
    QByteArray textFallbackFont;
    // The Qt-only host supplies the same theme-aware icons as its main toolbar.
    std::function<QIcon(const QString&)> toolbarIcon;
    // Optional host entry points, separate from the content-editing row.
    QPointer<QToolBar> mainToolbar;
    QPointer<QMenu> editMenu;
    // Worker-owned owner-password verification; never capture the host/viewer.
    std::function<bool(const SelectionViewState&,const QByteArray&,QString*)> authorizeOwner;
    std::function<void(std::function<bool(quint64)>)> registerRedactHandler;
    std::function<void(const RedactUiSession&)> redactDialog;
};
// Instantiated only behind EditGate. No worker, timer or widget exists when off.
class SelectionUi final : public QObject {
public:
    static SelectionUi* install(QMainWindow&,SelectionUiBindings,bool gateEnabled);
    ~SelectionUi() override;
    bool ready() const;
    bool isBusy() const;
    int selectionCount() const;
    void setActive(bool);
    bool dragReady() const;
    bool isDirty() const;
    bool saveCopyTo(const QString&,SaveMode mode=SaveMode::NewFile);
    bool handlesDocument(quint64 documentId) const;
    bool saveCurrent();
    bool saveAs();
    bool saveAsTo(const QString&,SaveMode mode=SaveMode::NewFile);
    bool discardChanges();
    // E6 step 2k: page bytes for the lazy renderer builder; done(bytes) exactly once (empty = refused/failed).
    void requestPageBytes(int page,std::function<void(QByteArray)> done);
    // T4: bytes of a page of document documentId, also after Edit Mode was left (edited document source is kept).
    bool requestPageBytesFor(quint64 documentId,int page,std::function<void(QByteArray)> done);
    bool runAutomationWorkflow(const QJsonArray& steps,int timeoutMs,QJsonArray* results,
                               QString* error=nullptr);
protected:
    bool eventFilter(QObject*,QEvent*) override;
private:
    SelectionUi(QMainWindow&,SelectionUiBindings);
    struct Impl;
    std::unique_ptr<Impl> d;
};
} // namespace tr::edit
