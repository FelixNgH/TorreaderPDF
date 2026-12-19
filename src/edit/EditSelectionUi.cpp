#include "EditSelectionUi.h"
#include "EditPageEffectsUi.h"
#include "EditRoutes.h"
#include "core/EditPhaseAudit.h"
#include "core/PdfiumLock.h"
#include <QApplication>
#include <QMainWindow>
#include <QToolBar>
#include <QAction>
#include <QComboBox>
#include <QLabel>
#include <QLineEdit>
#include <QTextEdit>
#include <QPlainTextEdit>
#include <QAbstractSpinBox>
#include <QInputDialog>
#include <QDoubleSpinBox>
#include <QCheckBox>
#include <QClipboard>
#include <QMimeData>
#include <QFileDialog>
#include <QFileInfo>
#include <QDir>
#include <QTemporaryDir>
#include <QCryptographicHash>
#include <QJsonObject>
#include <QThreadPool>
#include <QtConcurrent>
#include <QMessageBox>
#include <QDialog>
#include <QDialogButtonBox>
#include <QCloseEvent>
#include <QProgressBar>
#include <QProgressDialog>
#include <QScopedValueRollback>
#include <QScopeGuard>
#include <QToolButton>
#include <QStatusBar>
#include <QFrame>
#include <QMenu>
#include <QFormLayout>
#include <QHBoxLayout>
#include <QLayout>
#include <QSettings>
#include <QVBoxLayout>
#include <QWidgetAction>
#include <QMouseEvent>
#include <QResizeEvent>
#include <QKeyEvent>
#include <QContextMenuEvent>
#include <QPainter>
#include <QTimer>
#include <QElapsedTimer>
#include <QEventLoop>
#include <QThread>
#include <QColor>
#include <QFutureWatcher>
#include <QtConcurrent/QtConcurrentRun>
#include <algorithm>
#include <cmath>

namespace tr::edit {
namespace {

// T3 (DE 18/12): ghi thuoc tinh cua cua so chu chi khi gia tri thuc su doi.
void setPropIfChanged(QObject& o,const char* name,const QVariant& value){
    if(o.property(name)!=value)o.setProperty(name,value);
}
class FirstUseHint final : public QFrame {
public:
    explicit FirstUseHint(QWidget* parent):QFrame(parent) {}
    // Theme polish restores QLabel's height-for-width flag. Do not propagate it
    // to QStatusBar, whose preferred width excludes the horizontally ignored
    // text and would measure both paragraphs at the dismiss button's width.
    // sizeHint below reports the height at the width the status row allocated.
    bool hasHeightForWidth() const override {return false;}
    QSize sizeHint() const override {
        auto hint=QFrame::sizeHint();
        // QStatusBar asks for sizeHint rather than heightForWidth. Measure the
        // wrapped guidance at its allocated width instead of its narrow default.
        if(layout() && width()>0) {
            const int height=layout()->totalHeightForWidth(width());
            if(height>=0)hint.setHeight(height);
        }
        return hint;
    }
protected:
    void resizeEvent(QResizeEvent* event) override {
        QFrame::resizeEvent(event);
        if(event->size().width()!=event->oldSize().width())updateGeometry();
    }
};
class SelectionOverlay final : public QWidget {
public:
    explicit SelectionOverlay(QWidget* parent):QWidget(parent) {
        setAttribute(Qt::WA_TransparentForMouseEvents);setAttribute(Qt::WA_NoSystemBackground);
        setObjectName("contentEditOverlay");
    }
    QVector<QRectF> outlines;
    QVector<QPair<QPainterPath,QPainterPath>> hoverPaths;
    QTransform hoverTransform;
    QRectF group,marquee;
    bool dragging=false,crossing=false;
    QImage background,foreground;
    QRectF imageRect;
    QTransform movement;
    bool moving=false;
    void paintEvent(QPaintEvent*) override {
        QPainter p(this);p.setRenderHint(QPainter::Antialiasing);
        if(moving && !background.isNull()){
            p.drawImage(imageRect,background);p.save();p.setTransform(movement);p.drawImage(imageRect,foreground);p.restore();
        }
        p.setPen(QPen(QColor(0,115,210),1,Qt::DashLine));
        for(const auto& r:outlines) p.drawRect(r);
        p.save();p.setPen(QPen(QColor(0,135,235,210),2));p.setBrush(Qt::NoBrush);
        for(const auto& paths:hoverPaths){
            p.save();
            if(!paths.second.isEmpty())p.setClipPath(hoverTransform.map(paths.second),Qt::IntersectClip);
            p.drawPath(hoverTransform.map(paths.first));
            p.restore();
        }
        p.restore();
        if(!group.isEmpty()) {
            p.setPen(QPen(QColor(0,115,210),1.5));p.drawRect(group);
            p.setBrush(Qt::white);
            const QPointF handles[]={group.topLeft(),group.topRight(),group.bottomLeft(),group.bottomRight(),
                {group.center().x(),group.top()},{group.center().x(),group.bottom()},
                {group.left(),group.center().y()},{group.right(),group.center().y()}};
            for(auto pt:handles) p.drawRect(QRectF(pt-QPointF(3,3),QSizeF(6,6)));
            const QPointF rotate(group.center().x(),group.top()-20);p.drawLine(QPointF(group.center().x(),group.top()),rotate);p.drawEllipse(rotate,4,4);
        }
        auto* host=window();host->setProperty("contentEditPaintedFrames",host->property("contentEditPaintedFrames").toULongLong()+1);
        if(dragging) {
            const QColor color=crossing?QColor(0,145,85):QColor(0,115,210);
            p.setPen(QPen(color,1,crossing?Qt::DashLine:Qt::SolidLine));
            p.setBrush(QColor(color.red(),color.green(),color.blue(),30));p.drawRect(marquee);
        }
    }
};
bool sameDocument(const SelectionViewState& a,const SelectionViewState& b) {
    return a.documentId==b.documentId && a.revision==b.revision && a.path==b.path;
}
bool samePage(const SelectionViewState& a,const SelectionViewState& b) {
    return sameDocument(a,b) && a.page==b.page;
}
std::shared_ptr<SelectionIndex> backgroundOwnedIndex(std::shared_ptr<SelectionIndex> index) {
    if(!index)return {};
    auto* geometry=index.get();
    // A completed QFuture retains its own result until the last watcher/job
    // releases it. That can outlive replaceIndex's background release and make
    // deferred watcher destruction reclaim a large CAD index on the GUI thread.
    return {geometry,[owned=std::move(index)](SelectionIndex*) mutable {
        (void)QtConcurrent::run([owned=std::move(owned)]() mutable {owned.reset();});
    }};
}
}
struct SelectionUi::Impl {
    struct Job {
        std::atomic_bool cancel{false}; std::atomic_int progress{0};
        SelectionViewState source;
        QFuture<std::shared_ptr<SelectionIndex>> future;
    };
    struct PickResult {
        SelectionSet selection;
        QVector<QRectF> boxes;
        QRectF bounds;
    };
    struct PickJob {
        std::atomic_bool cancel{false};
        std::atomic_int progress{0};
        QFuture<std::shared_ptr<PickResult>> future;
        std::shared_ptr<PickJob> preceding;
    };
    struct EditJob {
        std::atomic_bool cancel{false};std::atomic_int progress{0};QFuture<VectorEditResult> future;
        quint64 documentId=0;
        VectorEditRequest::Kind kind=VectorEditRequest::Kind::PrepareDrag;
        QString error;
        pdfredact::Report redactReport;
    };
    SelectionUi* owner;
    QMainWindow& host;
    SelectionUiBindings bindings;
    QToolBar* bar=nullptr;
    QAction *toggle=nullptr,*cancelAction=nullptr,*entry=nullptr,*authenticateOwner=nullptr;
    QString entryToolTip;
    bool ownerAuthenticationPending=false;
    QHash<quint64,SelectionViewState> ownerAuthorizations;
    QComboBox *types=nullptr,*layers=nullptr;
    QLineEdit* color=nullptr;
    QCheckBox* widthOn=nullptr;
    QDoubleSpinBox* width=nullptr;
    QComboBox* dash=nullptr;
    QLineEdit *editStroke=nullptr,*editFill=nullptr;
    QCheckBox* editWidthOn=nullptr;
    QDoubleSpinBox *editWidth=nullptr,*dx=nullptr,*dy=nullptr,*angle=nullptr,*scaleX=nullptr,*scaleY=nullptr;
    QComboBox* editDash=nullptr;
    QVector<QAction*> editActions;
    QVector<QAction*> toolbarActions,selectionActions,tailActions;
    QHash<quint64,QPair<size_t,size_t>> historyCounts;
    QAction *overflowAction=nullptr,*filterAction=nullptr;
    QMenu *overflowMenu=nullptr,*contextMenu=nullptr;
    QPointer<QToolButton> cancelButton;
    QPointer<QStatusBar> statusBar;
    bool restoreStatusBarHidden=false;
    bool compactToolbar=false;
    QPointer<QLabel> status;
    QLabel* modeLabel=nullptr;
    QPointer<QFrame> firstUseHint;
    QPointer<QProgressBar> progress;
    QTimer timer;
    QPointer<SelectionOverlay> overlay;
    QPointer<QWidget> cursorViewport;
    QPointer<QWidget> hoverViewport;
    bool previousHoverMouseTracking=false;
    // T17 (GOP 18/12): kha nang dan vector cache; reset khi clipboard doi (dataChanged), khong hoi OLE moi lan publish.
    std::optional<bool> vectorPasteCache;
    SelectionViewState state;
    std::shared_ptr<Job> job;
    std::shared_ptr<PickJob> pickJob;
    std::shared_ptr<EditJob> editJob;
    std::optional<std::pair<VectorEditRequest,SelectionViewState>> pendingEdit;
    quint64 bytesEpoch=0;   // E6 (DE 16/12 muc 4b): tang khi mot lenh sua ket thuc; capture cu bi bo
    QHash<int,std::function<void(QByteArray)>> pageBytesWaiters; // E6 2j: one waiter per page, consumed on completion
    // BETA-128 step 8: the sharp-patch render (bindings.contentChanged) of a finished edit waits until
    // the drag preview that follows it has finished, so both do not contend for the PDFium mutex.
    std::function<void()> deferredContent;
    void flushDeferredContent() {
        if(!deferredContent) return;
        if(editJob && editJob->kind==VectorEditRequest::Kind::PrepareDrag) return;
        auto run=std::move(deferredContent);deferredContent=nullptr;
        // E6 diag: time spent publishing the page to the window (contentChanged) is measured separately.
        tr::editphase::Scope publishPhase("props-content-publish",0,0,-1,0);
        run();
    }
    std::shared_ptr<SelectionIndex> index;
    SelectionSet selection;
    QVector<ObjectId> hoverIds;
    // T17 (GOP 18/12): nhan dang lan ve hover truoc (chi so, bien doi, overlay). Trung thi bo qua dung lai hoverPaths + update.
    std::weak_ptr<SelectionIndex> hoverBuiltIndex;QTransform hoverBuiltTransform;QPointer<SelectionOverlay> hoverBuiltOverlay;
    QVector<QRectF> selectedBoxes;
    std::optional<QPointF> lastClickPdf;
    QRectF selectedBounds;
    QPointF press,current;
    QTransform gestureTransform;
    bool pressed=false,failed=false,shift=false,gesturePending=false;
    // True while a press on host markup is passed through; drag/release follow it.
    bool passThrough=false;
    quint64 generation=0,pickGeneration=0;
    enum class Drag {None,Move,Scale,Rotate};Drag drag=Drag::None;
    QPointF dragAnchor;QTransform dragDelta;
    QImage dragBackground,dragForeground;
    QRectF dragDisplayBounds;
    bool bandPrewarmed=false;
    // E6: a drag preview asked for while a job was running is prepared once the UI is idle again.
    bool dragPreparePending=false;
    // E6 harness: a Properties edit whose post-paint publish has not run yet (props-deferred); the wait counts it as work.
    bool propsDeferredPending=false;
    // E6 (DE b): after a property change no drag preview is built; it is built when a drag actually starts.
    bool lazyDragPreview=false;
    QHash<quint64,SelectionViewState> dirtyDocuments;
    QHash<quint64,QString> savedPaths;
    QSet<quint64> editedDocuments;
    QHash<quint64,SelectionViewState> editedSources;   // T4: nguon cuoi cua tai lieu da sua (dung khi thoat Edit Mode)
    QSet<quint64> signatureAcknowledged;
    QHash<quint64,QMetaObject::Connection> documentLifetimes;
    QSet<quint64> closedDocuments;
    bool closeInProgress=false;
    bool redactInProgress=false;
    Impl(SelectionUi* o,QMainWindow& h,SelectionUiBindings b):owner(o),host(h),bindings(std::move(b)) {}
    tr::editphase::Scope audit(const char* name) const {
        return tr::editphase::Scope(name,state.documentId,state.revision,state.page,generation);
    }
    SelectionViewState currentView(int preferredPage=-1) const {
        auto value=bindings.current?bindings.current(preferredPage):SelectionViewState{};
        const auto authenticated=ownerAuthorizations.constFind(value.documentId);
        if(authenticated!=ownerAuthorizations.cend() && sameDocument(value,*authenticated)) {
            value.password=authenticated->password;value.editingAllowed=true;
        }
        return value;
    }
    bool canEdit(const SelectionViewState& source) const {
        return source.viewport && !source.path.isEmpty() && source.page>=0
            && source.editingAllowed && !closedDocuments.contains(source.documentId);
    }
    void refreshAccess(const SelectionViewState& source) {
        const bool document=source.viewport && !source.path.isEmpty() && source.page>=0
            && !closedDocuments.contains(source.documentId);
        entry->setEnabled(document && source.editingAllowed);
        // T3 (DE 18/12): timer 500 ms goi lai ham nay; chi ghi tooltip khi that su doi.
        const QString tip=document && !source.editingAllowed
            ?QStringLiteral("This PDF's owner does not allow editing"):entryToolTip;
        if(entry->toolTip()!=tip)entry->setToolTip(tip);
        if(bindings.mainToolbar)
            if(auto* button=bindings.mainToolbar->widgetForAction(entry))
                if(button->toolTip()!=tip)button->setToolTip(tip);
        if(authenticateOwner){
            authenticateOwner->setVisible(document && !source.editingAllowed);
            authenticateOwner->setEnabled(document && !source.editingAllowed && !ownerAuthenticationPending);
        }
    }
    void requestOwnerAuthentication() {
        auto source=currentView();
        if(ownerAuthenticationPending || !bindings.authorizeOwner || source.editingAllowed
            || !source.viewport || source.path.isEmpty() || source.page<0)return;
        watchDocument(source);
        QInputDialog dialog(&host);dialog.setObjectName("contentEditOwnerPasswordDialog");
        dialog.setWindowTitle("PDF owner authentication");dialog.setLabelText("Owner password:");
        dialog.setTextEchoMode(QLineEdit::Password);
        if(host.property("trUiAutomationNoFocus").toBool()){
            dialog.setAttribute(Qt::WA_ShowWithoutActivating);dialog.setWindowFlag(Qt::WindowDoesNotAcceptFocus);
        }
        if(dialog.exec()!=QDialog::Accepted)return;
        const auto password=dialog.textValue().toUtf8();dialog.setTextValue({});
        const auto authorize=bindings.authorizeOwner;
        ownerAuthenticationPending=true;host.setProperty("contentEditOwnerAuthenticationError",QString());
        refreshAccess(currentView());status->setText("Checking owner password…");
        using Result=QPair<bool,QString>;
        auto* watcher=new QFutureWatcher<Result>(owner);
        QObject::connect(watcher,&QFutureWatcher<Result>::finished,owner,[this,watcher,source,password]{
            const auto result=watcher->result();watcher->deleteLater();ownerAuthenticationPending=false;
            const auto now=currentView();
            if(!closedDocuments.contains(source.documentId) && sameDocument(source,now)){
                if(result.first){
                    auto authenticated=source;authenticated.password=password;authenticated.editingAllowed=true;
                    ownerAuthorizations.insert(source.documentId,std::move(authenticated));
                    status->setText("Owner authenticated. Edit PDF Pro is available.");
                }else{
                    host.setProperty("contentEditOwnerAuthenticationError",result.second);
                    status->setText(result.second);
                    if(statusBar){statusBar->show();statusBar->showMessage(result.second,8000);}
                }
            }
            refreshAccess(currentView());refresh();
        });
        watcher->setFuture(QtConcurrent::run([authorize,source,password]{
            Result result;
            try {result.first=authorize(source,password,&result.second);}
            catch(...){result.second="Cannot verify the PDF owner password.";}
            return result;
        }));
    }
    ObjectId contentHitAt(const QPointF& widgetPoint) const {
        if(!index)return 0;
        const auto transform=index->pdfToDisplay()*state.displayToWidget;
        bool invertible=false;const auto inverse=transform.inverted(&invertible);
        if(!invertible)return 0;
        const auto scale=std::sqrt(std::abs(transform.determinant()));
        return index->hitTest(inverse.map(widgetPoint),4.0/std::max(.00001,scale),filter());
    }
    SelectionFilter filter() const {
        SelectionFilter f;
        if(types->currentIndex()>0) f.types={static_cast<ObjectType>(types->currentData().toInt())};
        f.layer=layers->currentData().toString();
        const QColor c(color->text().trimmed());
        if(c.isValid()) f.strokeColor=c.rgba();
        if(widthOn->isChecked()) f.strokeWidth=float(width->value());
        if(dash->currentIndex()>0) f.dashArray=dash->currentData().value<QVector<float>>();
        return f;
    }
    bool active() const {return toggle->isChecked();}
    void syncCursorViewport(QWidget* viewport) {
        if(cursorViewport!=viewport) {
            if(cursorViewport)cursorViewport->setProperty("contentEditActive",false);
            cursorViewport=viewport;
        }
        // T3 (DE 18/12): chi ghi khi gia tri doi (cung setPropIfChanged cua publish).
        if(cursorViewport)setPropIfChanged(*cursorViewport,"contentEditActive",active());
    }
    // BETA-111: ban xem truoc keo (PrepareDrag) la tuy chon. Khi da bi huy (chon/bam moi),
    // no khong con chan thao tac nua.
    bool previewRunning() const{return editJob && editJob->kind==VectorEditRequest::Kind::PrepareDrag && !editJob->cancel;}
    // E6 step 4: a lazy page-byte build is background work for the renderer; it does not make the UI busy or blocking.
    bool busy() const{return job || pickJob || (editJob && editJob->kind!=VectorEditRequest::Kind::BuildPageBytes && !(editJob->kind==VectorEditRequest::Kind::PrepareDrag && editJob->cancel));}
    // BETA-130: same 'blocking' rule as SelectionUi::ready(). A running PrepareDrag is only an
    // optional drag preview and must not disable the edit commands.
    bool blocking() const{return job || pickJob || (editJob && editJob->kind!=VectorEditRequest::Kind::PrepareDrag && editJob->kind!=VectorEditRequest::Kind::BuildPageBytes);}
    bool dragReady() const{return !busy() && !dragBackground.isNull() && !dragForeground.isNull() && !selection.ids().isEmpty();}
    void styleAction(QAction* action) {
        const auto name=action->property("brandIcon").toString();
        if(!name.isEmpty())action->setIcon(bindings.toolbarIcon?bindings.toolbarIcon(name):QIcon(":/brand/icons/"+name+".svg"));
        if(auto* button=qobject_cast<QToolButton*>(bar->widgetForAction(action))) {
            button->setToolButtonStyle(Qt::ToolButtonIconOnly);
            button->setIconSize(QSize(20,20));button->setAutoRaise(true);
            // Theme borders change on checked/disabled states; reserve a fixed
            // hit target so those state changes cannot move neighboring groups.
            button->setFixedSize(action->property("editPopupMode").toInt()==int(QToolButton::MenuButtonPopup)?52:48,38);
            button->setAccessibleName(action->text());
            button->setToolTip(action->toolTip());
            if(action->menu())button->setPopupMode(QToolButton::ToolButtonPopupMode(action->property("editPopupMode").toInt()));
        }
    }
    void refreshIcons() {
        for(auto* action:toolbarActions)styleAction(action);
        if(entry) {
            entry->setIcon(bindings.toolbarIcon?bindings.toolbarIcon("square-pen"):QIcon(":/brand/icons/square-pen.svg"));
            if(bindings.mainToolbar)
                if(auto* button=qobject_cast<QToolButton*>(bindings.mainToolbar->widgetForAction(entry))) {
                    button->setObjectName("contentEditEntryButton");
                    button->setText("Edit PDF Pro");button->setToolButtonStyle(Qt::ToolButtonTextBesideIcon);
                    button->setAccessibleName("Edit PDF Pro");button->setToolTip(entry->toolTip());
                }
        }
        if(auto* extension=bar->findChild<QToolButton*>("qt_toolbar_ext_button")) {
            extension->setAccessibleName("More edit tools");extension->setToolTip("More edit tools");
        }
        if(cancelButton) {
            cancelAction->setIcon(bindings.toolbarIcon?bindings.toolbarIcon("x"):QIcon(":/brand/icons/x.svg"));
            cancelButton->setIconSize(QSize(20,20));
        }
    }
    void layoutToolbar() {
        if(auto* layout=bar->layout();layout && layout->contentsMargins()!=QMargins(1,1,1,1))
            layout->setContentsMargins(1,1,1,1);
        // Keep complete trailing groups together, instead of clipping their
        // embedded controls or wrapping the toolbar at the owner's narrow size.
        const bool compact=bar->width()<1440;
        if(compact==compactToolbar || !overflowAction)return;
        compactToolbar=compact;
        if(compact)for(auto* action:tailActions)bar->removeAction(action);
        else for(auto* action:tailActions)bar->insertAction(overflowAction,action);
        overflowAction->setVisible(compact);
        refreshIcons();
    }
    // E6 diagnostic: the caller label goes into the phase log (mark publish-from:<site>) to attribute each publish.
    void publish(const char* site="unlabelled"){
        if(tr::editphase::enabled())tr::editphase::mark(site);
        auto phase=audit("publish-state");
        // T3 (DE 18/12): publish chay moi 40 ms khi Edit BAT; chi ghi thuoc tinh khi gia tri doi (tranh su kien lap).
        setPropIfChanged(host,"contentEditStatus",active() && index && !busy()?"ready":busy()?"busy":"inactive");
        setPropIfChanged(host,"contentEditSelectionCount",selection.ids().size());setPropIfChanged(host,"contentEditObjectCount",index?index->size():0);
        setPropIfChanged(host,"contentEditDirty",dirtyDocuments.contains(state.documentId));setPropIfChanged(host,"contentEditDragReady",dragReady());
        setPropIfChanged(host,"contentEditActive",active());
        setPropIfChanged(host,"contentEditSelectionPdfBounds",selectedBounds);
        setPropIfChanged(host,"contentEditSelectionId",QVariant::fromValue(selection.primary()));
        setPropIfChanged(host,"contentEditSelectionFormId",QVariant::fromValue(index?index->formId(selection.primary()):ObjectId{}));
        const auto transform=index?index->pdfToDisplay()*state.displayToWidget:QTransform();
        setPropIfChanged(host,"contentEditSelectionWidgetBounds",transform.mapRect(selectedBounds));
        setPropIfChanged(host,"contentEditDragPixelSize",dragForeground.size());
        setPropIfChanged(host,"contentEditDragWidgetBounds",state.displayToWidget.mapRect(dragDisplayBounds));
        const bool ready=active() && state.editingAllowed && index && !blocking();
        const bool selected=!selection.ids().isEmpty();
        const auto history=historyCounts.value(state.documentId);
        // E6 (DE 16/12 muc 1, diagnostic): cost of the toolbar enable pass inside publish-state.
        tr::editphase::Scope actionsPhase("publish-actions",0,0,-1,0);
        for(auto* action:editActions) {
            bool enabled=ready;
            if(action->property("editRequiresSelection").toBool())enabled=enabled && selected;
            if(action->property("editRequiresText").toBool()) {
                enabled=enabled && selected;
                if(enabled)for(auto id:selection.ids()){
                    const auto* object=index->object(id);
                    if(!object || object->type!=ObjectType::Text){enabled=false;break;}
                }
            }
            if(action->objectName()=="contentEditUndo")enabled=enabled && history.first>0;
            if(action->objectName()=="contentEditRedo")enabled=enabled && history.second>0;
            if(action->objectName()=="contentEditPaste") {
                if(!vectorPasteCache) {
                    const auto* mime=QApplication::clipboard()->mimeData();
                    vectorPasteCache=mime && mime->hasFormat("application/x-torreader-vector-pdf");
                }
                enabled=enabled && *vectorPasteCache;
            }
            // E6 (DE 16/12 muc 1): write the enable state only when it changes (publish runs 3-4 times per job).
            if(action->isEnabled()!=enabled)action->setEnabled(enabled);
        }
        for(auto* action:selectionActions){
            const bool on=ready && (action->objectName()=="contentEditSelectMatching"?index->size()>0:selected);
            if(action->isEnabled()!=on)action->setEnabled(on);
        }
        types->setEnabled(!busy());layers->setEnabled(!busy());filterAction->setEnabled(!busy());
    }
    void cancelPick() {
        ++pickGeneration;for(auto work=pickJob;work;work=work->preceding)work->cancel=true;
    }
    // E6 (DE 16/12 lan 14): publishNow=false leaves the publish to the caller (Properties: props-deferred publishes after the paint).
    void updateBusy(bool publishNow=true) {
        const bool working=busy();progress->setVisible(working);cancelAction->setEnabled(working);if(publishNow)publish("updateBusy");
        if(!working && dragPreparePending){dragPreparePending=false;if(!editJob && !pendingEdit)prepareDrag();}
    }
    // E6 (DE 16/12 muc 1): publishNow=false lets a Properties edit defer the panel/toolbar publish to the
    // post-paint turn (props-deferred already publishes there), keeping the publish out of the first-frame path.
    void showSelection(bool allowDragPreparation=true, bool publishNow=true) {
        status->setText(QStringLiteral("%1 selected%2").arg(selection.ids().size()).arg(dirtyDocuments.contains(state.documentId)?" · unsaved":""));paint(publishNow);
        if(publishNow)publish("showSelection");
        if(allowDragPreparation)prepareDrag();
    }
    void changed(bool allowDragPreparation=true) {
        lazyDragPreview=false;
        lastClickPdf.reset();
        dragBackground={};dragForeground={};
        selectedBoxes.clear(); selectedBounds={};
        if(index) for(auto id:selection.ids()) if(const auto* o=index->object(id)) {
            if(selectedBoxes.isEmpty()) selectedBounds=o->bounds;
            else selectedBounds=selectedBounds.united(o->bounds);
            selectedBoxes.append(o->bounds);
        }
        showSelection(allowDragPreparation);
    }
    // E6 (DE 16/12 muc 1): publishNow=false skips the publish paint() ends with; a Properties edit publishes after its paint.
    void paint(bool publishNow=true) {
        if(!overlay || !state.viewport) return;
        overlay->setGeometry(state.viewport->rect());
        overlay->outlines.clear();overlay->group={};
        overlay->hoverPaths.clear();
        hoverBuiltIndex.reset();   // T17: paint xoa hoverPaths ⇒ lan hover ke tiep phai dung lai path
        if(index) {
            const auto transform=index->pdfToDisplay()*state.displayToWidget;
            overlay->hoverTransform=transform;
            if(active())for(auto id:hoverIds)if(const auto* shape=index->shape(id)){
                if(shape->object.type!=ObjectType::Path && shape->object.type!=ObjectType::Text)continue;
                auto path=shape->path;
                if(path.isEmpty() && shape->object.type==ObjectType::Text)path.addRect(shape->object.bounds);
                if(!path.isEmpty())overlay->hoverPaths.append({std::move(path),shape->clipPath});
            }
            // Bound paint work even when Select similar returns hundreds of thousands.
            int inspected=0;
            for(const auto& r:selectedBoxes) {
                if(inspected++>=256) break;
                const auto mapped=(drag==Drag::None?transform:dragDelta*transform).mapRect(r);
                if(mapped.intersects(overlay->rect())) overlay->outlines.append(mapped);
                if(overlay->outlines.size()>=256) break;
            }
            if(active() && !selectedBoxes.isEmpty()) overlay->group=(drag==Drag::None?transform:dragDelta*transform).mapRect(selectedBounds);
            if(!active())overlay->outlines.clear();
            overlay->movement=transform.inverted()*dragDelta*transform;
        }
        setPropIfChanged(host,"contentEditHoverCount",overlay->hoverPaths.size());
        overlay->background=dragBackground;overlay->foreground=dragForeground;
        overlay->imageRect=state.displayToWidget.mapRect(dragDisplayBounds);overlay->moving=drag!=Drag::None;
        overlay->dragging=pressed && drag==Drag::None && QLineF(press,current).length()>=3;
        overlay->crossing=current.x()<press.x();
        overlay->marquee=pressed?QRectF(press,current).normalized():QRectF();overlay->raise();overlay->update();if(publishNow)publish("marquee");
    }
    void replaceIndex(std::shared_ptr<SelectionIndex> next={}) {
        tr::editphase::SlowStep slowStep("ui-replace-index");
        auto previous=std::move(index);index=std::move(next);
        // Reclaiming hundreds of thousands of detached CAD shapes can exceed
        // the UI budget, even though loading/editing already runs on workers.
        if(previous)(void)QtConcurrent::run([previous=std::move(previous)]() mutable {previous.reset();});
    }
    void trackHoverViewport(QWidget* next){
        if(hoverViewport==next)return;
        if(hoverViewport)hoverViewport->setMouseTracking(previousHoverMouseTracking);
        hoverViewport=next;previousHoverMouseTracking=next?next->hasMouseTracking():false;
        if(next)next->setMouseTracking(true);
        hoverIds.clear();
        setPropIfChanged(host,"contentEditHoverCount",0);
    }
    void updateHover(QPointF widgetPoint){
        if(!overlay || !index || busy() || !active()){
            hoverIds.clear();setPropIfChanged(host,"contentEditHoverCount",0);
            if(overlay){overlay->hoverPaths.clear();overlay->update();}
            return;
        }
        const auto transform=index->pdfToDisplay()*state.displayToWidget;
        bool invertible=false;const auto inverse=transform.inverted(&invertible);
        if(!invertible){hoverIds.clear();setPropIfChanged(host,"contentEditHoverCount",0);overlay->hoverPaths.clear();overlay->update();return;}
        const auto scale=std::sqrt(std::abs(transform.determinant()));
        const auto id=index->hitTest(inverse.map(widgetPoint),4./std::max(.00001,scale),filter());
        const auto nextIds=id?index->group(id):QVector<ObjectId>{};
        const bool sameTarget=hoverBuiltIndex.lock()==index && hoverBuiltTransform==transform && hoverBuiltOverlay==overlay
            && nextIds==hoverIds && !overlay->hoverPaths.isEmpty()==!nextIds.isEmpty();
        hoverIds=nextIds;
        if(sameTarget)return;   // T17: cung doi tuong, cung bien doi ⇒ khong dung lai path va khong ve lai toan viewport
        hoverBuiltIndex=index;hoverBuiltTransform=transform;hoverBuiltOverlay=overlay;
        overlay->hoverPaths.clear();overlay->hoverTransform=transform;
        for(auto member:hoverIds)if(const auto* shape=index->shape(member)){
            if(shape->object.type!=ObjectType::Path && shape->object.type!=ObjectType::Text)continue;
            auto path=shape->path;
            if(path.isEmpty() && shape->object.type==ObjectType::Text)path.addRect(shape->object.bounds);
            if(!path.isEmpty())overlay->hoverPaths.append({std::move(path),shape->clipPath});
        }
        setPropIfChanged(host,"contentEditHoverCount",overlay->hoverPaths.size());
        overlay->update();
    }
    void reset() {
        ++generation; if(job) job->cancel=true;cancelPick();if(editJob)editJob->cancel=true;
        pendingEdit.reset();
        replaceIndex();selection.clear();hoverIds.clear();selectedBoxes.clear();selectedBounds={};pressed=false;failed=false;gesturePending=false;
        setPropIfChanged(host,"contentEditHoverCount",0);
        drag=Drag::None;dragDelta={};dragBackground={};dragForeground={};dragDisplayBounds={};
        if(overlay) {delete overlay;overlay=nullptr;}
    }
    void watchDocument(const SelectionViewState& source){
        if(documentLifetimes.contains(source.documentId) || closedDocuments.contains(source.documentId))return;
        QObject* lifetime=source.documentLifetime?source.documentLifetime.data():source.viewport.data();
        if(!lifetime)return;
        const auto id=source.documentId;
        documentLifetimes.insert(id,QObject::connect(lifetime,&QObject::destroyed,owner,[this,id]{
            QObject::disconnect(documentLifetimes.take(id));closedDocuments.insert(id);
            dirtyDocuments.remove(id);editedDocuments.remove(id);editedSources.remove(id);signatureAcknowledged.remove(id);
            savedPaths.remove(id);
            ownerAuthorizations.remove(id);
            historyCounts.remove(id);
            if(job && job->source.documentId==id)job->cancel=true;
            if(editJob && editJob->documentId==id)editJob->cancel=true;
            if(state.documentId==id){reset();state={};}
            if(bindings.releaseDocument)bindings.releaseDocument(id);
            updateBusy();
        }));
    }
    void refresh(int preferredPage=-1) {
        tr::editphase::SlowStep slowStep("ui-refresh");
        auto phase=audit("refresh");
        auto currentPhase=audit("refresh-current");
        auto next=currentView(preferredPage>=0?preferredPage:state.page);
        if(next.documentId!=state.documentId || next.path!=state.path)next=currentView(-1);
        currentPhase.finish();
        auto accessPhase=audit("refresh-access");
        refreshAccess(next);
        syncCursorViewport(next.viewport);
        accessPhase.finish();
        if(!next.editingAllowed && active()){owner->setActive(false);return;}
        trackHoverViewport(active()?next.viewport.data():nullptr);
        if(!active() && editedDocuments.isEmpty())return;
        bool repaint=next.viewport!=state.viewport || next.displayToWidget!=state.displayToWidget;
        if(!next.toolCompatible && active()) {owner->setActive(false);return;}
        if(!samePage(next,state)) {reset();state=next;status->setText("Preparing objects…");}
        if(next.displayToWidget!=state.displayToWidget){dragBackground={};dragForeground={};}
        if(state.viewport!=next.viewport) {if(overlay) delete overlay;overlay=nullptr;}
        state=next;
        const bool valid=canEdit(state) && (active() || editedDocuments.contains(state.documentId));
        if(valid && !overlay) {overlay=new SelectionOverlay(state.viewport);overlay->show();repaint=true;}
        if(!valid) {status->setText("Open a PDF to select content");if(overlay) overlay->hide();return;}
        watchDocument(state);
        if(overlay) overlay->show();
        if(job) progress->setValue(job->progress.load(std::memory_order_relaxed));
        else if(pickJob) progress->setValue(pickJob->progress.load(std::memory_order_relaxed));
        else if(editJob)progress->setValue(editJob->progress.load(std::memory_order_relaxed));
        if(!index && !job && !editJob && !failed && (bindings.loadDocument || bindings.load)) start();
        if(repaint || (overlay && overlay->size()!=state.viewport->size())) paint();
        if(repaint && !busy()) prepareDrag();
    }
    void start() {
        job=std::make_shared<Job>();job->source=state;
        const auto work=job; const auto load=bindings.load; const auto loadDocument=bindings.loadDocument; const auto serial=generation;
        progress->setValue(0);status->setText("Preparing objects…");updateBusy();
        auto* watcher=new QFutureWatcher<std::shared_ptr<SelectionIndex>>(owner);
        QObject::connect(watcher,&QFutureWatcher<std::shared_ptr<SelectionIndex>>::finished,owner,[this,watcher,work,serial] {
            tr::editphase::Scope phase("load-publish",work->source.documentId,work->source.revision,work->source.page,serial);
            auto result=watcher->result();watcher->deleteLater();
            // The signature warning runs a nested event loop. Retain the load
            // until its answer and index publication, so refresh cannot queue
            // another load and recursively open the same warning.
            const auto finishLoad=qScopeGuard([&]{
                if(job==work)job.reset();
                updateBusy();refresh();
            });
            const auto publishCurrent=[&]{
                const auto now=bindings.current?bindings.current(work->source.page):SelectionViewState{};
                return (active() || editedDocuments.contains(work->source.documentId))
                    && generation==serial && samePage(work->source,now) && !work->cancel
                    && !closedDocuments.contains(work->source.documentId);
            };
            const bool current=publishCurrent();
            tr::editphase::mark(current?"load-publish-current":"load-publish-stale",work->source.documentId,work->source.revision,work->source.page,serial);
            if(current) {
                if(result && result->sourceIsSigned() && !signatureAcknowledged.contains(work->source.documentId)){
                    const auto answer=QMessageBox::warning(&host,"Signed PDF","Editing this PDF will invalidate its digital signatures. Use Save As to keep the signed original.",QMessageBox::Ok|QMessageBox::Cancel,QMessageBox::Cancel);
                    // A tab/page switch, close or cancellation while the modal
                    // loop was running must not affect the newly current tab.
                    if(!publishCurrent())return;
                    if(answer!=QMessageBox::Ok){owner->setActive(false);return;}
                    signatureAcknowledged.insert(work->source.documentId);
                }
                replaceIndex(std::move(result));failed=!index;
                if(index) {
                    const QSignalBlocker blocked(layers);layers->clear();layers->addItem("Any layer",QString());
                    for(const auto& name:index->layers()) layers->addItem(name,name);
                    const QSignalBlocker dashBlocked(dash);
                    const bool dashFiltered=dash->currentIndex()>0;const auto oldDash=dash->currentData();
                    dash->clear();dash->addItem("Any dash pattern");dash->addItem("Solid",QVariant::fromValue(QVector<float>{}));
                    for(const auto& pattern:index->dashPatterns()) if(!pattern.isEmpty()) {
                        QStringList values;for(float value:pattern)values.append(QString::number(value,'g',6));
                        dash->addItem(values.join(", "),QVariant::fromValue(pattern));
                    }
                    if(dashFiltered) dash->setCurrentIndex(std::max(0,dash->findData(oldDash)));
                    if(gesturePending) applyGesture();
                    else changed();
                } else status->setText("Content selection unavailable for this PDF");
            }
        });
        tr::editphase::mark("load-queued",work->source.documentId,work->source.revision,work->source.page,serial);
        work->future=QtConcurrent::run([work,load,loadDocument,serial] {
            tr::editphase::Scope phase("load-worker",work->source.documentId,work->source.revision,work->source.page,serial);
            try {return backgroundOwnedIndex(loadDocument?loadDocument(work->source,work->cancel,work->progress):load(work->source.path,work->source.page,work->cancel,work->progress));}
            catch(...) {return std::shared_ptr<SelectionIndex>();}
        });
        watcher->setFuture(work->future);
    }
    void selectSimilar(SimilarFields fields) {
        if(!index || !selection.primary()) return;
        const auto seed=selection.primary();const auto f=filter();
        queueSelection([seed,fields,f](SelectionSet& selected,const SelectionIndex& idx){selected.replace(idx.similar(seed,fields,f));});
    }
    void selectMatching() {
        const auto f=filter();
        queueSelection([f](SelectionSet& selected,const SelectionIndex& idx){selected.replace(idx.matching(f));});
    }
    void queueSelection(std::function<void(SelectionSet&,const SelectionIndex&)> query,bool retainPending=false) {
        if(!index || !active()) return;
        // BETA-111/118: chon moi huy ban xem truoc (ke ca khi da huy ma chua xong) thay vi bo qua chon.
        if(editJob) {
            if(editJob->kind!=VectorEditRequest::Kind::PrepareDrag) return;
            editJob->cancel=true;
        }
        dragBackground={};dragForeground={};
        const auto preceding=retainPending && pickJob && !pickJob->cancel?pickJob:std::shared_ptr<PickJob>();
        if(preceding) ++pickGeneration;else cancelPick();
        pickJob=std::make_shared<PickJob>();const auto work=pickJob;
        work->preceding=preceding;
        const auto snapshot=index;const auto initial=selection;const auto source=state;
        const auto serial=generation,pickSerial=pickGeneration;
        progress->setValue(0);status->setText("Selecting objects…");updateBusy();
        auto* watcher=new QFutureWatcher<std::shared_ptr<PickResult>>(owner);
        QObject::connect(watcher,&QFutureWatcher<std::shared_ptr<PickResult>>::finished,owner,[this,watcher,work,source,serial,pickSerial] {
            auto result=watcher->result();watcher->deleteLater();
            if(pickJob!=work) return;
            pickJob.reset();updateBusy();
            const auto now=bindings.current?bindings.current(source.page):SelectionViewState{};
            if(active() && generation==serial && pickGeneration==pickSerial && samePage(source,now) && !work->cancel && result) {
                selection=std::move(result->selection);selectedBoxes=std::move(result->boxes);selectedBounds=result->bounds;
                showSelection();
            }
            refresh();
        });
        work->future=QtConcurrent::run([work,snapshot,initial,query=std::move(query)]() -> std::shared_ptr<PickResult> {
            if(work->cancel) return {};
            auto result=std::make_shared<PickResult>();result->selection=initial;
            if(work->preceding) {
                const auto previous=work->preceding->future.result();
                if(work->cancel) return {};
                if(previous)result->selection=previous->selection;
            }
            query(result->selection,*snapshot);
            if(work->cancel) return {};
            const auto& ids=result->selection.ids();result->boxes.reserve(ids.size());
            int n=0;
            for(auto id:ids) {
                if((n++%512)==0) {
                    if(work->cancel) return {};
                    work->progress=50+int(50LL*n/std::max<qsizetype>(1,ids.size()));
                }
                if(const auto* object=snapshot->object(id)) {
                    result->bounds=result->boxes.isEmpty()?object->bounds:result->bounds.united(object->bounds);
                    result->boxes.append(object->bounds);
                }
            }
            work->progress=100;return result;
        });
        watcher->setFuture(work->future);
    }
    // E6 step 2g: ask the edit worker for the bytes of one page. Refuses (returns false) while another edit job is
    // running so that a background build never cancels a user preview or edit; the caller retries later.
    // E6 step 2j: done(bytes) is called exactly once: with the page bytes on success, with an empty array when
    // the request is refused or fails. Callers (the lazy renderer builder) must never wait forever.
    bool requestPageBytes(int page,std::function<void(QByteArray)> done,const std::optional<SelectionViewState>& from={}){
        const auto finish=[&](QByteArray bytes){if(done)done(std::move(bytes));};
        if(tr::editphase::enabled())
            qInfo().noquote()<<QStringLiteral("[page-bytes-request] page=%1 editJob=%2 kind=%3 editing=%4 bindings=%5").arg(page).arg(bool(editJob)).arg(editJob?int(editJob->kind):-1).arg(state.editingAllowed).arg(bool(bindings.edit));
        const bool allowed=from?from->editingAllowed:state.editingAllowed;
        if(editJob || !allowed || page<0 || !bindings.edit){finish({});return false;}
        auto source=from.value_or(state);source.page=page;
        VectorEditRequest request;request.kind=VectorEditRequest::Kind::BuildPageBytes;
        if(pageBytesWaiters.contains(page)){finish({});return false;}
        pageBytesWaiters.insert(page,std::move(done));
        if(queueEdit(std::move(request),source))return true;
        if(auto waiter=pageBytesWaiters.take(page); waiter)waiter({});
        return false;
    }
    bool queueEdit(VectorEditRequest request,std::optional<SelectionViewState> target={}) {
        tr::editphase::SlowStep slowStep("ui-queue-edit");
        const auto source=target.value_or(state);
        const bool save=request.kind==VectorEditRequest::Kind::Save;
        const bool discard=request.kind==VectorEditRequest::Kind::Discard;
        if(!bindings.edit || source.path.isEmpty() || source.page<0 || closedDocuments.contains(source.documentId))return false;
        if(!source.editingAllowed && !discard)return false;
        if(editJob){
            // E6 step 4: a user command issued while a page-byte build runs waits for it (one slot, replayed on completion).
            if(editJob->kind==VectorEditRequest::Kind::BuildPageBytes && request.kind!=VectorEditRequest::Kind::PrepareDrag && !pendingEdit){
                pendingEdit=std::make_pair(std::move(request),source);
                return true;
            }
            // Selecting content starts an optional drag preview. A command the
            // user issues immediately afterwards must survive that background job.
            if(editJob->kind==VectorEditRequest::Kind::Delete && request.kind==VectorEditRequest::Kind::Undo && !pendingEdit){
                pendingEdit=std::make_pair(std::move(request),source);
                return true;
            }
            // BETA-120: preview moi (chon doi tuong khac) thay preview cu dang chay, khong bo mat;
            // preview cu bi huy, preview moi se duoc dung lai khi tac vu cu ket thuc.
            if(editJob->kind==VectorEditRequest::Kind::PrepareDrag && request.kind==VectorEditRequest::Kind::PrepareDrag){
                if(pendingEdit && pendingEdit->first.kind!=VectorEditRequest::Kind::PrepareDrag)return false;
                editJob->cancel=true;
                pendingEdit=std::make_pair(std::move(request),source);
                return true;
            }
            // BETA-121: lenh that (vd ReadText khi bam dup) thay xem truoc dang cho; chi giu 1 viec cho.
            if(editJob->kind!=VectorEditRequest::Kind::PrepareDrag || (pendingEdit && pendingEdit->first.kind!=VectorEditRequest::Kind::PrepareDrag))return false;
            editJob->cancel=true;
            pendingEdit=std::make_pair(std::move(request),source);
            return true;
        }
        const bool pageBuild=request.kind==VectorEditRequest::Kind::BuildPageBytes;   // T4: chay ca khi da thoat Edit Mode
        if(!save && !discard && ((!pageBuild && !index) || job || pickJob))return false;
        if(!active() && !save && !discard && !pageBuild)return false;
        if(request.fallbackFont.isEmpty())request.fallbackFont=bindings.textFallbackFont;
        if((request.kind==VectorEditRequest::Kind::ReplaceText || request.kind==VectorEditRequest::Kind::AddText)
            && request.fallbackFont.isEmpty()){
            status->setText("Vietnamese text font is unavailable");return false;
        }
        if(signatureAcknowledged.contains(source.documentId))request.acknowledgeSignature=true;
        if(request.ids.isEmpty())request.ids=selection.ids().values();
        // E6: PrepareDrag carries the same zoom/index as Properties so the selection-time job can build the same cache key.
        if(request.kind==VectorEditRequest::Kind::Delete || request.kind==VectorEditRequest::Kind::Undo
            || request.kind==VectorEditRequest::Kind::Redo || request.kind==VectorEditRequest::Kind::Transform || request.kind==VectorEditRequest::Kind::Properties
            || request.kind==VectorEditRequest::Kind::PrepareDrag){
            const double zoom=std::sqrt(std::abs(state.displayToWidget.determinant()));
            if(std::isfinite(zoom) && zoom>0 && zoom<=100)request.viewZoom=zoom;
        }
        if(request.kind==VectorEditRequest::Kind::Delete || request.kind==VectorEditRequest::Kind::Undo || request.kind==VectorEditRequest::Kind::Redo
            || request.kind==VectorEditRequest::Kind::Transform || request.kind==VectorEditRequest::Kind::Properties
            || request.kind==VectorEditRequest::Kind::PrepareDrag)request.baseIndex=index;   // E6: đổi thuộc tính dùng chỉ mục cũ, cập nhật theo lô
        const bool selectionRequired=request.kind==VectorEditRequest::Kind::Properties || request.kind==VectorEditRequest::Kind::Transform ||
            request.kind==VectorEditRequest::Kind::Delete || request.kind==VectorEditRequest::Kind::Copy || request.kind==VectorEditRequest::Kind::Cut || request.kind==VectorEditRequest::Kind::PrepareDrag ||
            request.kind==VectorEditRequest::Kind::ReplaceText;
        if(selectionRequired && request.ids.isEmpty())return false;
        const bool mutation=request.kind==VectorEditRequest::Kind::Properties || request.kind==VectorEditRequest::Kind::Transform ||
            request.kind==VectorEditRequest::Kind::Delete || request.kind==VectorEditRequest::Kind::Cut || request.kind==VectorEditRequest::Kind::Paste || request.kind==VectorEditRequest::Kind::Undo || request.kind==VectorEditRequest::Kind::Redo ||
            request.kind==VectorEditRequest::Kind::ReplaceText || request.kind==VectorEditRequest::Kind::AddText ||
            request.kind==VectorEditRequest::Kind::Watermark || request.kind==VectorEditRequest::Kind::RemoveWatermark ||
            request.kind==VectorEditRequest::Kind::Redact;
        const bool wasDirty=dirtyDocuments.contains(source.documentId);
        if(mutation){dirtyDocuments.insert(source.documentId,source);editedDocuments.insert(source.documentId);editedSources.insert(source.documentId,source);}
        editJob=std::make_shared<EditJob>();editJob->documentId=source.documentId;editJob->kind=request.kind;const auto work=editJob;const auto edit=bindings.edit;const auto serial=generation;
        g_editPendingFlag().store(true,std::memory_order_release);   // E6 (DE 16/12 muc 1): viec nen nhuong khoa tu luc vao hang
        if(save)tr::editphase::mark("save-queued",source.documentId,source.revision,source.page,serial);
        if(request.kind!=VectorEditRequest::Kind::PrepareDrag)setPropIfChanged(host,"contentEditError",QString());
        status->setText(request.kind==VectorEditRequest::Kind::PrepareDrag?"Preparing drag preview…":save?"Saving PDF…":request.kind==VectorEditRequest::Kind::ReadText?"Reading text line…":"Editing content…");
        updateBusy();
        auto* watcher=new QFutureWatcher<VectorEditResult>(owner);
        QObject::connect(watcher,&QFutureWatcher<VectorEditResult>::finished,owner,[this,watcher,work,request,source,serial,mutation,wasDirty] {
            tr::editphase::SlowStep slowStep("ui-finish-edit");
            // E6 (DE 16/12 muc 1): xoa co khi khong con job nao (moi duong thoat). Lenh replay trong lambda dat lai co truoc khi guard chay.
            auto editFlagOff=qScopeGuard([this]{if(!editJob)g_editPendingFlag().store(false,std::memory_order_release);});
            if(request.kind==VectorEditRequest::Kind::Properties)
                tr::editphase::mark("props-finished-ui",source.documentId,source.revision,source.page,serial);
            tr::editphase::Scope savePublish("save-publish",source.documentId,source.revision,source.page,serial,
                request.kind==VectorEditRequest::Kind::Save);
            auto result=watcher->result();work->error=result.error;work->redactReport=result.redactReport;watcher->deleteLater();
            auto flushOnExit=qScopeGuard([this]{flushDeferredContent();});
            if(result.requiresSignatureWarning){
                pendingEdit.reset();
                // Keep the edit busy through the modal event loop. A refresh
                // must not publish another signed document or start an edit
                // before this warning has been answered.
                const auto finishEdit=qScopeGuard([&]{
                    if(editJob==work)editJob.reset();
                    updateBusy();refresh();
                });
                if(mutation && !wasDirty)dirtyDocuments.remove(source.documentId);
                updateBusy();
                const auto retryCurrent=[&]{
                    const auto now=currentView(source.page);
                    return active() && generation==serial && !work->cancel
                        && samePage(source,state) && samePage(source,now) && canEdit(now);
                };
                if(!retryCurrent())return;
                const auto answer=QMessageBox::warning(&host,"Signed PDF","Editing this PDF will invalidate its digital signatures. Use Save As to keep the signed original.",QMessageBox::Ok|QMessageBox::Cancel,QMessageBox::Cancel);
                if(answer!=QMessageBox::Ok || !retryCurrent())return;
                if(editJob==work)editJob.reset();
                auto retry=request;retry.acknowledgeSignature=true;
                queueEdit(std::move(retry),source);
                return;
            }
            // E6 diagnostic: the edit is idle from here on (busy() turns false at this reset).
            if(request.kind==VectorEditRequest::Kind::Properties){
                tr::editphase::mark("props-job-reset",source.documentId,source.revision,source.page,serial);
            }
            // E6 (DE 16/12 muc 4b): moi lenh thay doi noi dung tang epoch; ban capture trang cu bi bo (waiter nhan rong, builder hoi lai).
            if(request.kind!=VectorEditRequest::Kind::BuildPageBytes && request.kind!=VectorEditRequest::Kind::PrepareDrag)++bytesEpoch;
            if(editJob==work)editJob.reset();
            // E6 diagnostic (after the reset): which busy() term is still set (job / pickJob / a new editJob).
            if(request.kind==VectorEditRequest::Kind::Properties && qEnvironmentVariableIsSet("TR_EDIT_PHASE_AUDIT"))
                qInfo().noquote()<<QStringLiteral("[props-busy-after-reset] job=%1 pickJob=%2 editJob=%3 kind=%4 pending=%5")
                    .arg(bool(job)).arg(bool(pickJob)).arg(bool(editJob)).arg(editJob?int(editJob->kind):-1).arg(bool(pendingEdit));
            // E6 step 2g: page bytes for the lazy builder. Delivered as renderPages to contentChanged; no change flag.
            if(request.kind==VectorEditRequest::Kind::BuildPageBytes){
                updateBusy();
                auto waiter=pageBytesWaiters.take(source.page);
                const bool usable=result.error.isEmpty() && !closedDocuments.contains(source.documentId);
                // E6 step 4b: the QPDF capture runs on a pool thread, not inside the edit job, so the next user command is not held.
                // The bytes are delivered only if no edit has finished since (bytesEpoch); otherwise the waiter gets an empty array.
                // E6 step 3 (kept): a waiter applies the bytes itself; without a waiter they are published through contentChanged.
                if(usable && result.pageCapture){
                    const quint64 epoch=bytesEpoch;
                    const int page=source.page;
                    auto* watcher=new QFutureWatcher<QByteArray>(owner);
                    const auto capture=result.pageCapture;
                    QObject::connect(watcher,&QFutureWatcher<QByteArray>::finished,owner,[this,watcher,waiter,epoch,page,source]{
                        QByteArray bytes=watcher->result();watcher->deleteLater();
                        if(epoch!=bytesEpoch || closedDocuments.contains(source.documentId))bytes.clear();
                        if(waiter){waiter(bytes);return;}
                        if(!bytes.isEmpty() && bindings.contentChanged){
                            QHash<int,QByteArray> pages;pages.insert(page,bytes);
                            bindings.contentChanged(source,pages,false,{},EditDirtyPatch{});
                        }
                    });
                    watcher->setFuture(QtConcurrent::run([capture]{QString e;return capture(&e);}));
                }else{
                    // Synchronous bytes (test/fake backend or a page without capture): same contract as before.
                    if(!waiter && usable && bindings.contentChanged && !result.renderPages.isEmpty())
                        bindings.contentChanged(source,result.renderPages,false,{},EditDirtyPatch{});
                    if(waiter)waiter(usable ? result.renderPages.value(source.page) : QByteArray());
                }
                // E6 step 4: replay the user command that waited for this build (see queueEdit).
                if(pendingEdit){auto pending=std::move(*pendingEdit);pendingEdit.reset();queueEdit(std::move(pending.first),pending.second);}
                refresh();return;
            }
            if(request.kind==VectorEditRequest::Kind::PrepareDrag && pendingEdit){
                auto pending=std::move(*pendingEdit);pendingEdit.reset();
                if(generation==serial && samePage(source,state) && queueEdit(std::move(pending.first),pending.second))return;
                // E6: the preview that replaced this one was not queued (job still busy/refused). Retry once idle.
                dragPreparePending=generation==serial && samePage(source,state) && !selection.ids().isEmpty();
                updateBusy();refresh();return;
            }
            const bool undoDelete=request.kind==VectorEditRequest::Kind::Delete && pendingEdit.has_value();
            if(undoDelete)pendingEdit.reset();
            if(closedDocuments.contains(source.documentId)){updateBusy();refresh();return;}
            if(request.kind==VectorEditRequest::Kind::PrepareDrag){
                // Preview allocation/rendering is optional. Its failure must
                // neither replace an edit's error nor change dirty/history state.
                if(generation==serial && samePage(source,state) && !work->cancel){
                    dragBackground={};dragForeground={};dragDisplayBounds={};bandPrewarmed=result.bandPrewarmed;
                    // E6 diagnostics: a failed preview was silent; keep its reason for the workflow report.
                    host.setProperty("contentEditPreviewError",result.error);
                    if(result.error.isEmpty() && !result.dragBackground.isNull() && !result.dragForeground.isNull()
                        && source.displayToWidget==state.displayToWidget){
                        dragBackground=result.dragBackground;dragForeground=result.dragForeground;
                        dragDisplayBounds=result.dragDisplayBounds;
                    }else if(result.error.isEmpty() && !result.dragBackground.isNull() && !selection.ids().isEmpty()){
                        // E6: the view moved while this preview rendered; redo it once no other job is waiting.
                        dragPreparePending=!editJob && !pendingEdit;
                    }
                    showSelection(false);
                    const auto operationError=host.property("contentEditError").toString();
                    if(!operationError.isEmpty())status->setText(operationError);
                }
                updateBusy();refresh();publish("buildPageBytes");return;
            }
            if(result.error.isEmpty() && !result.requiresSignatureWarning){
                // T12: undo/redo chuyen muc giua hai ngan; thao tac khac la thao tac moi.
                if(result.changed && bindings.historyStep){
                    const int step=request.kind==VectorEditRequest::Kind::Undo?1:request.kind==VectorEditRequest::Kind::Redo?2:0;
                    bindings.historyStep(source,step);
                }
                if(result.dirty)dirtyDocuments.insert(source.documentId,source);else dirtyDocuments.remove(source.documentId);
                historyCounts.insert(source.documentId,{result.undoCount,result.redoCount});
                if(request.kind==VectorEditRequest::Kind::Save && (request.saveAs || request.saveCurrent)){
                    savedPaths.insert(source.documentId,request.output);
                    if(bindings.saved)bindings.saved(source,request.output);
                }
            } else if(mutation && !wasDirty)dirtyDocuments.remove(source.documentId);
            if(result.changed){
                editedDocuments.insert(source.documentId);
                // E6 step 2q: a live dirty patch (no page bytes) is published too; the bytes-only consumer ignores it.
                if(bindings.contentChanged && (!result.renderPages.isEmpty() || !result.dirtyImage.isNull())) {
                    EditDirtyPatch dirty{result.dirtyPage,result.dirtyPx,result.dirtyZoom,result.dirtyImage};
                    deferredContent=[this,source,pages=result.renderPages,removed=result.removedBoundsPt,dirty]{
                        bindings.contentChanged(source,pages,false,removed,dirty);};
                }
            }
            if(request.kind==VectorEditRequest::Kind::Discard && result.error.isEmpty()){
                if(bindings.historyStep)bindings.historyStep(source,3);
                editedDocuments.remove(source.documentId);editedSources.remove(source.documentId);
                historyCounts.remove(source.documentId);
                if(bindings.contentChanged)bindings.contentChanged(source,{},true,{},EditDirtyPatch{});
                if(samePage(source,state))reset();
                refresh();publish("readText");return;
            }
            // E6 (DE 16/12 lan 14): a Properties edit publishes once after the paint (props-deferred), not here.
            updateBusy(request.kind!=VectorEditRequest::Kind::Properties);
            const bool current=generation==serial && samePage(source,state);
            if(current && request.kind==VectorEditRequest::Kind::ReadText && !work->cancel){
                if(!result.error.isEmpty()){
                    status->setText(result.error);host.setProperty("contentEditError",result.error);publish("error-readText");
                }else if(result.hasTextObject && !request.ids.isEmpty())showReplaceTextDialog(request.ids,result);
                refresh();return;
            }
            if(current && !work->cancel){
                if(!result.error.isEmpty()){status->setText(result.error);host.setProperty("contentEditError",result.error);publish("error-main");return;}
                if(!result.clipboard.isEmpty()){
                    auto* mime=new QMimeData;mime->setData("application/x-torreader-vector-pdf",result.clipboard);mime->setData("application/pdf",result.clipboard);QApplication::clipboard()->setMimeData(mime);
                }
                if(result.index){replaceIndex(result.index);selection=std::move(result.selected);selectedBoxes=std::move(result.selectionBoxes);selectedBounds=result.selectionBounds;dragBackground={};dragForeground={};}
                if(undoDelete && result.changed){command(VectorEditRequest::Kind::Undo);return;}
                if(!result.dragBackground.isNull() && source.displayToWidget==state.displayToWidget){dragBackground=result.dragBackground;dragForeground=result.dragForeground;dragDisplayBounds=result.dragDisplayBounds;showSelection();}
                else if(request.kind==VectorEditRequest::Kind::Properties){
                    // E6 (DE 16/12 muc 1, diagnostic): chi phi "rebuild selection overlay" (status + paint + publish) trong cua so jobend->idle.
                    auto overlayPhase=audit("props-show-selection");lazyDragPreview=true;showSelection(false,false);}
                else if(result.changed)showSelection();
                else showSelection();
                if(request.kind==VectorEditRequest::Kind::Save)status->setText("Saved: "+QFileInfo(request.output).fileName());
            }
            // E6 (DE 16/12 muc 1): panel/toolbar state of a Properties edit is not needed for the first frame.
            // It runs right after the paint (one event-loop turn later); the content is already on screen.
            if(request.kind==VectorEditRequest::Kind::Properties)
                {tr::editphase::mark("props-deferred-scheduled",source.documentId,source.revision,source.page,serial);
                propsDeferredPending=true;
                QTimer::singleShot(0,owner,[this]{tr::editphase::mark("props-deferred-run",0,0,-1,0);refresh();publish("props-deferred");propsDeferredPending=false;});}
            else{
                // E6 (DE 16/12 muc 1): publish was outside this else, so a Properties edit also published before the paint.
                refresh();publish("props-main");
            }
            if(request.kind==VectorEditRequest::Kind::Properties)
                tr::editphase::mark("props-handler-end",source.documentId,source.revision,source.page,serial);
        });
        if(request.kind==VectorEditRequest::Kind::Properties)
            tr::editphase::mark("props-queued",source.documentId,source.revision,source.page,serial);
        // E6 (DE 16/12 muc 2, chan doan): phan dien tich vung dan Properties nam trong khung hien thi (diagnostic only).
        if(request.kind==VectorEditRequest::Kind::Properties && tr::editphase::enabled() && source.viewport && index){
            const QRectF dirtyWidget=(index->pdfToDisplay()*source.displayToWidget).mapRect(selectedBounds);
            const QRectF visible=QRectF(source.viewport->rect());
            const QRectF inter=dirtyWidget.intersected(visible);
            const double total=dirtyWidget.width()*dirtyWidget.height();
            qInfo().noquote()<<QStringLiteral("[props-visible] dirty=%1x%2 visibleFraction=%3")
                .arg(dirtyWidget.width(),0,'f',0).arg(dirtyWidget.height(),0,'f',0)
                .arg(total>0?inter.width()*inter.height()/total:0.0,0,'f',3);
        }
        const auto runEdit=[work,edit,source,request,serial]{
            tr::editphase::Scope saveWorker("save-worker",source.documentId,source.revision,source.page,serial,
                request.kind==VectorEditRequest::Kind::Save);
            try{auto result=edit(source,request,work->cancel,work->progress);result.index=backgroundOwnedIndex(std::move(result.index));return result;}
            catch(const std::exception& e){VectorEditResult r;r.error=QString::fromUtf8(e.what());return r;}
            catch(...){VectorEditResult r;r.error="Content edit failed";return r;}
        };
        // E6 (15/12 step 9): the global pool is shared with background page renders, so a Properties edit queued
        // behind them waited ~200 ms before any work began (props-request -> first backend phase). Property edits
        // (serialised per document anyway) run on a small private pool.
        if(request.kind==VectorEditRequest::Kind::Properties){
            static QThreadPool propertiesPool;
            static const bool sized=(propertiesPool.setMaxThreadCount(2),true);
            Q_UNUSED(sized);
            work->future=QtConcurrent::run(&propertiesPool,runEdit);
        } else {
            work->future=QtConcurrent::run(runEdit);
        }
        watcher->setFuture(work->future);return true;
    }
    void prepareDrag(bool forced=false){
        if(lazyDragPreview && !forced)return;
        // E6 diagnostics: every early return records its reason so a silent skip is visible in the workflow report.
        const auto skip=[this](const char* why){host.setProperty("contentEditPreviewSkip",QString::fromLatin1(why));};
        if(busy()){dragPreparePending=!selection.ids().isEmpty();skip("busy");return;}
        if(!active()){skip("inactive");return;}
        if(!bindings.edit){skip("noEditBinding");return;}
        if(selection.ids().isEmpty()){skip("noSelection");return;}
        if(!dragBackground.isNull()){skip("hasBackground");return;}
        VectorEditRequest request;request.kind=VectorEditRequest::Kind::PrepareDrag;
        const double scale=std::sqrt(std::abs(state.displayToWidget.determinant()));
        // A preview is optional. An incomplete view transform must not turn a
        // successful edit into an error in the following background job.
        if(!std::isfinite(scale) || scale<=0 || scale>100){skip("scale");return;}
        if(!index || !state.viewport){skip("noIndexOrViewport");return;}
        request.pixelsPerPoint=scale*state.viewport->devicePixelRatioF();
        if(!std::isfinite(request.pixelsPerPoint) || request.pixelsPerPoint>100){skip("ppp");return;}
        request.dragDisplayBounds=index->pdfToDisplay().mapRect(selectedBounds).adjusted(-3/scale,-3/scale,3/scale,3/scale);
        if(request.dragDisplayBounds.isEmpty()){skip("emptyBounds");return;}
        skip("queued");
        // E6 diagnostic: marks that a drag-preview job was queued (a candidate for the busy tail after Properties).
        tr::editphase::mark("prepare-drag-queued",state.documentId,state.revision,state.page,generation);
        queueEdit(request);
    }
    void waitForIdle(const QString& label){
        if(!busy())return;
        QProgressDialog dialog(label,QString(),0,0,&host);
        dialog.setWindowModality(Qt::ApplicationModal);
        dialog.setWindowFlag(Qt::WindowCloseButtonHint,false);
        QTimer completion;
        QObject::connect(&completion,&QTimer::timeout,&dialog,[&]{if(!busy())dialog.accept();});
        completion.start(20);
        while(busy())dialog.exec();
    }
    bool editAndWait(const VectorEditRequest& request,const SelectionViewState& source,
        QString* error,pdfredact::Report* report=nullptr){
        waitForIdle(QStringLiteral("Finishing the current content edit…"));
        if(!queueEdit(request,source)){
            if(error)*error=QStringLiteral("The Edit PDF Pro session is not ready for this operation");
            return false;
        }
        const auto work=editJob;
        waitForIdle(request.kind==VectorEditRequest::Kind::Snapshot?QStringLiteral("Preparing Redact preview…"):
            request.kind==VectorEditRequest::Kind::Save?QStringLiteral("Saving PDF…"):QStringLiteral("Applying redaction…"));
        if(report)*report=work->redactReport;
        if(error)*error=work->error;
        return work->error.isEmpty() && !closedDocuments.contains(source.documentId);
    }
    bool redact(quint64 id){
        if(redactInProgress || !bindings.redactDialog || currentView().documentId!=id)return false;
        QScopedValueRollback<bool> redacting(redactInProgress,true);
        if(!canEdit(currentView()))return false;
        if(!active())toggle->setChecked(true);
        refresh();waitForIdle(QStringLiteral("Preparing Edit PDF Pro…"));
        if(!active() || !index || state.documentId!=id)return false;
        const auto source=state;
        QTemporaryDir preview;
        QString error;
        VectorEditRequest snapshot;snapshot.kind=VectorEditRequest::Kind::Snapshot;
        snapshot.output=preview.filePath(QStringLiteral("preview.pdf"));
        if(!preview.isValid() || !editAndWait(snapshot,source,&error)){
            host.setProperty("contentEditError",error);status->setText(error);return true;
        }
        bool applied=false,appliedBlack=true;
        QVector<pdfredact::Box> appliedBoxes;
        pdfredact::Report appliedReport;
        RedactUiSession session;session.previewPath=snapshot.output;session.savePath=savePath(source);
        session.applyAndSave=[&](const QVector<pdfredact::Box>& boxes,bool black,const QString& output,
            pdfredact::Report* report,QString* detail){
            if(applied){
                bool same=black==appliedBlack && boxes.size()==appliedBoxes.size();
                for(qsizetype i=0;same && i<boxes.size();++i)
                    same=boxes[i].page==appliedBoxes[i].page && boxes[i].rectPt==appliedBoxes[i].rectPt;
                if(!same){
                    *detail=QStringLiteral("Redaction is already applied. Close this dialog and use Save or Save As to save your changes.");
                    return false;
                }
            }else{
                const auto before=historyCounts.value(id).first;
                VectorEditRequest request;request.kind=VectorEditRequest::Kind::Redact;
                request.redactBoxes=boxes;request.redactDrawBlack=black;
                if(!editAndWait(request,source,detail,&appliedReport))return false;
                if(historyCounts.value(id).first!=before+1){
                    *detail=QStringLiteral("Redaction was cancelled");return false;
                }
                applied=true;appliedBoxes=boxes;appliedBlack=black;
            }
            if(report)*report=appliedReport;
            VectorEditRequest save;save.kind=VectorEditRequest::Kind::Save;
            save.output=output;save.saveAs=true;
            return editAndWait(save,source,detail);
        };
        bindings.redactDialog(session);
        return true;
    }
    QString savePath(const SelectionViewState& source) const {
        return savedPaths.value(source.documentId,source.savePath.isEmpty()?source.path:source.savePath);
    }
    bool saveCurrent(std::optional<SelectionViewState> target={}){
        const auto source=target.value_or(currentView(state.page));
        VectorEditRequest request;request.kind=VectorEditRequest::Kind::Save;
        request.output=savePath(source);request.saveCurrent=true;return queueEdit(request,source);
    }
    bool chooseSave(std::optional<SelectionViewState> target={},SaveMode mode=SaveMode::NewFile){
        const auto source=target.value_or(currentView(state.page));
        auto path=QFileDialog::getSaveFileName(&host,"Save As",savePath(source),"PDF files (*.pdf)");
        if(path.isEmpty())return false;
        if(!path.endsWith(".pdf",Qt::CaseInsensitive))path+=".pdf";
        VectorEditRequest request;request.kind=VectorEditRequest::Kind::Save;
        request.output=path;request.saveMode=mode;request.saveAs=true;return queueEdit(request,source);
    }
    bool requestClose(quint64 id){
        if(closeInProgress)return false;
        if(!dirtyDocuments.contains(id))return true;
        if(editJob){status->setText("Finishing a content edit; save or discard it before closing");return false;}
        QScopedValueRollback<bool> closing(closeInProgress,true);
        const auto source=dirtyDocuments.value(id);
        QMessageBox prompt(QMessageBox::Question,"Unsaved PDF content",QStringLiteral("Save changes to “%1” before closing?").arg(QFileInfo(savePath(source)).fileName()),QMessageBox::Save|QMessageBox::Discard|QMessageBox::Cancel,&host);
        prompt.setButtonText(QMessageBox::Discard,"Don't save");prompt.setDefaultButton(QMessageBox::Save);
        const auto choice=prompt.exec();
        if(choice==QMessageBox::Save){
            if(!saveCurrent(source))return false;
            const auto saving=editJob;
            // The host's close guard is synchronous. Keep workers and event
            // delivery running while a modal progress dialog prevents new edits.
            QProgressDialog progressDialog("Saving PDF…",QString(),0,100,&host);
            progressDialog.setObjectName("contentEditCloseSaveProgress");
            progressDialog.setWindowModality(Qt::ApplicationModal);
            progressDialog.setWindowFlag(Qt::WindowCloseButtonHint,false);
            QTimer completion;
            QObject::connect(&completion,&QTimer::timeout,&progressDialog,[&]{
                if(editJob!=saving)progressDialog.accept();
                else progressDialog.setValue(std::min(99,saving->progress.load()));
            });
            completion.start(20);progressDialog.exec();
            if(!saving->error.isEmpty()){
                host.setProperty("contentEditError",saving->error);
                if(statusBar){statusBar->show();statusBar->showMessage(saving->error,10000);}
                return false;
            }
            return editJob!=saving && !dirtyDocuments.contains(id);
        }
        if(choice!=QMessageBox::Discard)return false;
        VectorEditRequest request;request.kind=VectorEditRequest::Kind::Discard;return queueEdit(request,source);
    }
    void command(VectorEditRequest::Kind kind){
        VectorEditRequest request;request.kind=kind;
        if(kind==VectorEditRequest::Kind::Paste){
            const auto* mime=QApplication::clipboard()->mimeData();if(!mime || !mime->hasFormat("application/x-torreader-vector-pdf")){status->setText("Copy PDF content before pasting");return;}
            request.clipboard=mime->data("application/x-torreader-vector-pdf");request.transform.translate(12,-12);
        }
        queueEdit(request);
    }
    void requestTextEdit(const QVector<ObjectId>& ids){
        if(ids.isEmpty() || !index)return;
        for(auto id:ids){
            const auto* object=index->object(id);
            if(!object || object->type!=ObjectType::Text){status->setText("Select one text line to edit");return;}
        }
        VectorEditRequest request;request.kind=VectorEditRequest::Kind::ReadText;request.ids=ids;queueEdit(request);
    }
    void showReplaceTextDialog(const QVector<ObjectId>& ids,const VectorEditResult& info){
        QDialog dialog(&host);dialog.setObjectName("contentEditTextDialog");dialog.setWindowTitle("Edit text line");
        auto* layout=new QFormLayout(&dialog);
        auto* text=new QLineEdit(info.text,&dialog);text->setObjectName("contentEditTextValue");layout->addRow("Text",text);
        auto* size=new QDoubleSpinBox(&dialog);size->setObjectName("contentEditTextSize");size->setRange(0.1,1000);size->setDecimals(2);size->setValue(info.textSize);layout->addRow("Size (pt)",size);
        const auto displayedSize=size->value();
        auto* color=new QLineEdit(QColor::fromRgba(info.textColor).name(QColor::HexArgb),&dialog);color->setObjectName("contentEditTextColor");layout->addRow("Color",color);
        auto* buttons=new QDialogButtonBox(QDialogButtonBox::Ok|QDialogButtonBox::Cancel,&dialog);
        layout->addRow(buttons);QObject::connect(buttons,&QDialogButtonBox::accepted,&dialog,&QDialog::accept);
        QObject::connect(buttons,&QDialogButtonBox::rejected,&dialog,&QDialog::reject);
        if(dialog.exec()!=QDialog::Accepted){status->setText("Text unchanged");return;}
        const QColor parsed(color->text().trimmed());
        if(text->text().trimmed().isEmpty() || !parsed.isValid()){
            status->setText("Enter a text line and a valid color");return;
        }
        VectorEditRequest request;request.kind=VectorEditRequest::Kind::ReplaceText;request.ids=ids;
        request.text=text->text();
        // An untouched rounded display must not change the original CAD size.
        if(size->value()!=displayedSize)request.textSize=float(size->value());
        request.textColor=parsed.rgba();queueEdit(request);
    }
    void showAddTextDialog(){
        QDialog dialog(&host);dialog.setObjectName("contentEditAddTextDialog");dialog.setWindowTitle("Add text line");
        auto* layout=new QFormLayout(&dialog);
        auto* text=new QLineEdit(&dialog);text->setObjectName("contentEditAddTextValue");layout->addRow("Text",text);
        auto* size=new QDoubleSpinBox(&dialog);size->setObjectName("contentEditAddTextSize");size->setRange(0.1,1000);size->setDecimals(2);size->setValue(18);layout->addRow("Size (pt)",size);
        auto* x=new QDoubleSpinBox(&dialog);x->setObjectName("contentEditAddTextX");x->setRange(-1000000,1000000);x->setDecimals(2);x->setValue(72);layout->addRow("X (pt)",x);
        auto* y=new QDoubleSpinBox(&dialog);y->setObjectName("contentEditAddTextY");y->setRange(-1000000,1000000);y->setDecimals(2);y->setValue(72);layout->addRow("Y (pt)",y);
        auto* color=new QLineEdit("#ff000000",&dialog);color->setObjectName("contentEditAddTextColor");layout->addRow("Color",color);
        auto* buttons=new QDialogButtonBox(QDialogButtonBox::Ok|QDialogButtonBox::Cancel,&dialog);
        layout->addRow(buttons);QObject::connect(buttons,&QDialogButtonBox::accepted,&dialog,&QDialog::accept);
        QObject::connect(buttons,&QDialogButtonBox::rejected,&dialog,&QDialog::reject);
        if(dialog.exec()!=QDialog::Accepted)return;
        const QColor parsed(color->text().trimmed());
        if(text->text().trimmed().isEmpty() || !parsed.isValid()){
            status->setText("Enter a text line and a valid color");return;
        }
        VectorEditRequest request;request.kind=VectorEditRequest::Kind::AddText;request.text=text->text();
        request.textSize=float(size->value());request.textPosition={x->value(),y->value()};request.textColor=parsed.rgba();queueEdit(request);
    }
    void showWatermarkDialog(){
        if(!active() || busy() || !index)return;
        const auto source=state;QStringList ids;
        for(const auto& layer:index->layers())if(layer.startsWith("TorReaderWatermark:"))ids.append(layer.mid(19));
        const auto request=watermarkDialog(host,ids);
        if(request && active() && samePage(source,state))queueEdit(*request);
    }
    void applyProperties(){
        VectorEditRequest request;request.kind=VectorEditRequest::Kind::Properties;
        const auto stroke=editStroke->text().trimmed(),fill=editFill->text().trimmed();
        if(!stroke.isEmpty()){QColor c(stroke);if(!c.isValid()){status->setText("Enter a valid stroke color");return;}request.properties.strokeColor=c.rgba();}
        if(!fill.isEmpty()){QColor c(fill);if(!c.isValid()){status->setText("Enter a valid fill color");return;}request.properties.fillColor=c.rgba();}
        if(editWidthOn->isChecked())request.properties.strokeWidth=float(editWidth->value());
        if(editDash->currentIndex()>0){request.properties.dashArray=editDash->currentData().value<QVector<float>>();request.properties.dashPhase=0;}
        queueEdit(request);
    }
    void numericTransform(int kind){
        VectorEditRequest request;request.kind=VectorEditRequest::Kind::Transform;
        if(kind==0)request.transform.translate(dx->value(),dy->value());
        else {const auto c=selectedBounds.center();request.transform.translate(c.x(),c.y());
            if(kind==1)request.transform.rotate(angle->value());else request.transform.scale(scaleX->value(),scaleY->value());
            request.transform.translate(-c.x(),-c.y());}
        queueEdit(request);
    }
    bool beginDrag(const QPointF& point){
        if(!dragReady() && !busy() && !selection.ids().isEmpty()){prepareDrag(true);return false;}
        if(!dragReady() || !index || shift)return false;
        const auto transform=index->pdfToDisplay()*state.displayToWidget;
        const auto box=transform.mapRect(selectedBounds);const QPointF rotation(box.center().x(),box.top()-20);
        if(QLineF(point,rotation).length()<=8){drag=Drag::Rotate;dragAnchor=selectedBounds.center();}
        else {
            const QPointF handles[]={box.topLeft(),box.topRight(),box.bottomLeft(),box.bottomRight(),{box.center().x(),box.top()},{box.center().x(),box.bottom()},{box.left(),box.center().y()},{box.right(),box.center().y()}};
            // Thin groups have overlapping handle hit targets. Reserve their
            // interior for moving; the outer half of each handle still resizes.
            const bool thin=box.width()<20 || box.height()<20;
            for(auto handle:handles)if(QLineF(point,handle).length()<=7 && (!thin || !box.contains(point))){drag=Drag::Scale;const auto opposite=2*box.center()-handle;dragAnchor=transform.inverted().map(opposite);break;}
            if(drag==Drag::None && box.contains(point)){
                if(selection.ids().size()==1){
                    const auto scale=std::sqrt(std::abs(transform.determinant()));
                    const auto hits=index->hitsAt(transform.inverted().map(point),4./std::max(.00001,scale),filter());
                    if(!hits.contains(*selection.ids().cbegin()))return false;
                }
                drag=Drag::Move;
            }
        }
        dragDelta={};return drag!=Drag::None;
    }
    void updateDrag(){
        if(drag==Drag::None || !index)return;
        const auto inverse=(index->pdfToDisplay()*gestureTransform).inverted();const auto a=inverse.map(press),b=inverse.map(current);
        dragDelta={};
        if(drag==Drag::Move)dragDelta.translate(b.x()-a.x(),b.y()-a.y());
        else if(drag==Drag::Rotate){const double aa=std::atan2(a.y()-dragAnchor.y(),a.x()-dragAnchor.x()),bb=std::atan2(b.y()-dragAnchor.y(),b.x()-dragAnchor.x());dragDelta.translate(dragAnchor.x(),dragAnchor.y());dragDelta.rotate((bb-aa)*180/3.141592653589793);dragDelta.translate(-dragAnchor.x(),-dragAnchor.y());}
        else {auto ratio=[](double value,double original){if(std::abs(original)<1e-6)return 1.;double scale=value/original;if(std::abs(scale)<0.001)scale=scale<0?-0.001:0.001;return scale;};
            dragDelta.translate(dragAnchor.x(),dragAnchor.y());dragDelta.scale(ratio(b.x()-dragAnchor.x(),a.x()-dragAnchor.x()),ratio(b.y()-dragAnchor.y(),a.y()-dragAnchor.y()));dragDelta.translate(-dragAnchor.x(),-dragAnchor.y());}
    }
    void applyGesture() {
        gesturePending=false;pressed=false;
        if(!index) return;
        const auto transform=index->pdfToDisplay()*gestureTransform;
        bool invertible=false;const auto inverse=transform.inverted(&invertible);
        if(!invertible) return;
        const auto a=inverse.map(press),b=inverse.map(current);const auto f=filter();const bool add=shift;
        if(QLineF(press,current).length()<3) {
            const double scale=std::sqrt(std::abs(transform.determinant()));
            const auto tolerance=4.0/std::max(0.00001,scale);
            if(selection.ids().size()<10000 && !pickJob) {
                selection.click(*index,b,tolerance,add,f);changed();
                if(!add && selection.ids().size()==1)lastClickPdf=b;
            }
            else queueSelection([b,tolerance,add,f](SelectionSet& selected,const SelectionIndex& idx){selected.click(idx,b,tolerance,add,f);},add);
        } else {
            const auto box=QRectF(a,b).normalized();const auto mode=current.x()<press.x()?MarqueeMode::Crossing:MarqueeMode::Inside;
            queueSelection([box,mode,add,f](SelectionSet& selected,const SelectionIndex& idx){selected.marquee(idx,box,mode,add,f);},add);
        }
    }
};
SelectionUi* SelectionUi::install(QMainWindow& host,SelectionUiBindings bindings,bool enabled) {
    return enabled?new SelectionUi(host,std::move(bindings)):nullptr;
}
SelectionUi::SelectionUi(QMainWindow& host,SelectionUiBindings bindings)
    :QObject(&host),d(std::make_unique<Impl>(this,host,std::move(bindings))) {
    d->bar=new QToolBar("Edit content",&host);d->bar->setObjectName("contentEditToolbar");
    d->bar->setIconSize(QSize(20,20));d->bar->setToolButtonStyle(Qt::ToolButtonIconOnly);
    d->bar->setFixedHeight(42);d->bar->setMovable(false);d->bar->setFloatable(false);
    // QToolBar's stylesheet layout treats the shared asymmetric left padding
    // as a vertical margin too. Keep this row inside its actual 42 px bounds.
    // Fill the split menu subcontrol: a transparent native backing otherwise
    // becomes a black strip when Qt grabs and flattens the offscreen window.
    d->bar->setStyleSheet("QToolBar#contentEditToolbar { padding:0px; }"
        "QToolBar#contentEditToolbar QToolButton::menu-button { background:palette(button); border:none; width:12px; }");
    host.addToolBarBreak();host.addToolBar(d->bar);
    auto buttonAction=[this](const char* text,const char* name,const char* icon,QMenu* menu=nullptr,bool insert=true) {
        auto* action=new QAction(QString::fromUtf8(text),d->bar);action->setObjectName(name);
        action->setToolTip(action->text());action->setProperty("brandIcon",icon);
        action->setProperty("editPopupMode",int(QToolButton::InstantPopup));
        if(menu)action->setMenu(menu);
        d->toolbarActions.append(action);if(insert)d->bar->addAction(action);return action;
    };
    {
        d->entry=new QAction("Edit PDF Pro",d->bar);d->entry->setObjectName("contentEditEntry");
        d->toggle=d->entry;
        d->entry->setIconText("Edit PDF Pro");d->entry->setCheckable(true);
        d->entry->setProperty("brandIcon","square-pen");
        d->entry->setToolTip("Edit PDF Pro — Edit text and images directly in your PDF: fix typos, change font, size and colour, move, resize or delete text blocks, images and drawing objects, add new text. Ctrl+E");
        d->entryToolTip=d->entry->toolTip();
        d->entry->setShortcut(QKeySequence("Ctrl+E"));d->entry->setShortcutContext(Qt::WindowShortcut);
        host.addAction(d->entry);
        if(auto* toolbar=d->bindings.mainToolbar.data()) {
            const auto actions=toolbar->actions();
            QAction* anchor=nullptr;
            for(auto* action:actions)if(action->objectName()=="viewFastAction"){anchor=action;break;}
            const int position=actions.indexOf(anchor)+1;
            toolbar->insertAction(anchor && position<actions.size()?actions.at(position):nullptr,d->entry);
        }
        if(auto* menu=d->bindings.editMenu.data()) {
            const auto actions=menu->actions();
            menu->insertAction(actions.isEmpty()?nullptr:actions.first(),d->entry);
        }
        if(d->bindings.authorizeOwner){
            d->authenticateOwner=new QAction("Authenticate owner for editing…",d->bar);
            d->authenticateOwner->setObjectName("contentEditAuthenticateOwner");
            d->authenticateOwner->setToolTip("Enter this document's owner password to allow content editing");
            if(d->bindings.editMenu)d->bindings.editMenu->addAction(d->authenticateOwner);
            QObject::connect(d->authenticateOwner,&QAction::triggered,this,[this]{d->requestOwnerAuthentication();});
        }
    }
    d->modeLabel=new QLabel("Edit mode: OFF");d->modeLabel->setObjectName("contentEditModeLabel");
    d->modeLabel->setTextInteractionFlags(Qt::NoTextInteraction);d->modeLabel->setMargin(6);
    d->modeLabel->setAccessibleName("Edit mode");
    d->modeLabel->setFixedSize(d->modeLabel->fontMetrics().horizontalAdvance("Edit mode: OFF")+16,38);
    d->bar->addWidget(d->modeLabel);
    d->bar->addSeparator();
    d->types=new QComboBox;d->types->setObjectName("contentEditType");d->types->addItem("All types",0);
    const std::pair<const char*,ObjectType> names[]={{"Text",ObjectType::Text},{"Vector paths",ObjectType::Path},{"Images",ObjectType::Image},{"Form blocks",ObjectType::Form},{"Shading",ObjectType::Shading}};
    for(auto [name,type]:names) d->types->addItem(name,int(type));
    d->types->setFixedSize(132,30);d->types->setToolTip("Filter content by object type");d->types->setAccessibleName("Content type filter");
    d->bar->addWidget(d->types);
    d->layers=new QComboBox;d->layers->setObjectName("contentEditLayer");d->layers->addItem("Any layer",QString());
    d->layers->setFixedSize(156,30);d->layers->setToolTip("Filter content by PDF layer");d->layers->setAccessibleName("PDF layer filter");
    d->bar->addWidget(d->layers);d->bar->addSeparator();
    auto* menu=new QMenu(d->bar);auto* form=new QWidget;auto* layout=new QFormLayout(form);
    d->color=new QLineEdit;d->color->setPlaceholderText("Any / #RRGGBB");d->color->setObjectName("contentEditColor");layout->addRow("Stroke color",d->color);
    d->widthOn=new QCheckBox("Stroke width (pt)");d->width=new QDoubleSpinBox;d->width->setRange(0,10000);d->width->setDecimals(3);d->width->setSingleStep(0.25);layout->addRow(d->widthOn,d->width);
    d->dash=new QComboBox;d->dash->addItem("Any dash pattern");d->dash->addItem("Solid",QVariant::fromValue(QVector<float>{}));layout->addRow("Dash",d->dash);
    auto* formAction=new QWidgetAction(menu);formAction->setDefaultWidget(form);menu->addAction(formAction);
    d->filterAction=buttonAction("Properties","contentEditFilterProperties","settings",menu,false);
    auto* select=buttonAction("Select matching","contentEditSelectMatching","scan-search");d->selectionActions.append(select);
    QObject::connect(select,&QAction::triggered,this,[this]{d->selectMatching();});
    auto* similarMenu=new QMenu(d->bar);
    const std::pair<const char*,SimilarField> fields[]={{"Type",SimilarField::Type},{"Layer",SimilarField::Layer},{"Stroke color",SimilarField::StrokeColor},{"Stroke width",SimilarField::StrokeWidth},{"Dash pattern",SimilarField::Dash}};
    for(auto [name,field]:fields){auto* a=similarMenu->addAction(name);QObject::connect(a,&QAction::triggered,this,[this,field]{d->selectSimilar(field);});}
    auto* all=similarMenu->addAction("All properties");QObject::connect(all,&QAction::triggered,this,[this]{d->selectSimilar(SimilarField::Type|SimilarField::Layer|SimilarField::StrokeColor|SimilarField::StrokeWidth|SimilarField::Dash);});
    auto* similar=buttonAction("Select similar","contentEditSelectSimilar","layers",similarMenu);d->selectionActions.append(similar);
    auto* clear=buttonAction("Clear","contentEditClear","x");d->selectionActions.append(clear);
    QObject::connect(clear,&QAction::triggered,this,[this]{d->cancelPick();d->selection.clear();d->changed();});
    d->bar->addSeparator();
    QAction *changeProperties=nullptr,*transformAction=nullptr,*save=nullptr,*watermark=nullptr;
    if(d->bindings.edit){
        auto addCommand=[this,&buttonAction](const char* text,const char* name,const char* icon,VectorEditRequest::Kind kind,bool needsSelection=false,bool insert=true){
            auto* action=buttonAction(text,name,icon,nullptr,insert);d->editActions.append(action);
            action->setProperty("editRequiresSelection",needsSelection);
            QObject::connect(action,&QAction::triggered,this,[this,kind]{d->command(kind);});return action;
        };
        addCommand("Copy","contentEditCopy","copy",VectorEditRequest::Kind::Copy,true);
        addCommand("Paste","contentEditPaste","clipboard-paste",VectorEditRequest::Kind::Paste);
        addCommand("Delete","contentEditDelete","trash-2",VectorEditRequest::Kind::Delete,true);
        addCommand("Cut","contentEditCut","scissors",VectorEditRequest::Kind::Cut,true,false);
        d->bar->addSeparator();
        addCommand("Undo","contentEditUndo","undo-2",VectorEditRequest::Kind::Undo);
        addCommand("Redo","contentEditRedo","redo-2",VectorEditRequest::Kind::Redo);
        d->bar->addSeparator();
        auto* replaceText=buttonAction("Edit text line…","contentEditReplaceText","square-pen");d->editActions.append(replaceText);
        replaceText->setProperty("editRequiresText",true);
        QObject::connect(replaceText,&QAction::triggered,this,[this]{d->requestTextEdit(d->selection.ids().values());});
        auto* addText=buttonAction("Add text line…","contentEditAddText","type");d->editActions.append(addText);
        QObject::connect(addText,&QAction::triggered,this,[this]{d->showAddTextDialog();});
        d->bar->addSeparator();
        auto* changeMenu=new QMenu(d->bar);auto* changeForm=new QWidget;auto* changeLayout=new QFormLayout(changeForm);
        d->editStroke=new QLineEdit;d->editStroke->setObjectName("contentEditStroke");d->editStroke->setPlaceholderText("Unchanged / #RRGGBB / #AARRGGBB");changeLayout->addRow("Stroke",d->editStroke);
        d->editFill=new QLineEdit;d->editFill->setObjectName("contentEditFill");d->editFill->setPlaceholderText("Unchanged / #RRGGBB / #AARRGGBB");changeLayout->addRow("Fill",d->editFill);
        d->editWidthOn=new QCheckBox("Width (pt)");d->editWidthOn->setObjectName("contentEditSetStrokeWidth");d->editWidth=new QDoubleSpinBox;d->editWidth->setObjectName("contentEditStrokeWidth");d->editWidth->setRange(0,10000);d->editWidth->setDecimals(3);d->editWidth->setSingleStep(0.25);changeLayout->addRow(d->editWidthOn,d->editWidth);
        d->editDash=new QComboBox;d->editDash->setObjectName("contentEditStrokeDash");d->editDash->addItem("Unchanged");d->editDash->addItem("Solid",QVariant::fromValue(QVector<float>{}));d->editDash->addItem("Dashed (6, 3)",QVariant::fromValue(QVector<float>{6,3}));d->editDash->addItem("Dotted (1, 2)",QVariant::fromValue(QVector<float>{1,2}));changeLayout->addRow("Dash",d->editDash);
        auto* changeFormAction=new QWidgetAction(changeMenu);changeFormAction->setDefaultWidget(changeForm);changeMenu->addAction(changeFormAction);
        auto* apply=changeMenu->addAction("Apply to selection");apply->setObjectName("contentEditApplyProperties");d->editActions.append(apply);apply->setProperty("editRequiresSelection",true);
        QObject::connect(apply,&QAction::triggered,this,[this]{d->applyProperties();});
        changeProperties=buttonAction("Change properties","contentEditChangeProperties","palette",changeMenu,false);
        changeProperties->setProperty("editRequiresSelection",true);d->editActions.append(changeProperties);
        auto* transformMenu=new QMenu(d->bar);auto* transformForm=new QWidget;auto* transformLayout=new QFormLayout(transformForm);
        auto number=[transformLayout](const char* label,const char* name,double min,double max,double value){auto* spin=new QDoubleSpinBox;spin->setObjectName(name);spin->setRange(min,max);spin->setDecimals(3);spin->setValue(value);transformLayout->addRow(label,spin);return spin;};
        d->dx=number("Move X (pt)","contentEditMoveX",-100000,100000,0);d->dy=number("Move Y (pt)","contentEditMoveY",-100000,100000,0);
        d->angle=number("Rotation (degrees)","contentEditAngle",-36000,36000,0);d->scaleX=number("Scale X","contentEditScaleX",0.001,1000,1);d->scaleY=number("Scale Y","contentEditScaleY",0.001,1000,1);
        auto* transformFormAction=new QWidgetAction(transformMenu);transformFormAction->setDefaultWidget(transformForm);transformMenu->addAction(transformFormAction);
        const char* transformNames[]={"contentEditMove","contentEditRotate","contentEditScale"};const char* transformLabels[]={"Move selection","Rotate selection","Scale selection"};
        for(int i=0;i<3;++i){auto* action=transformMenu->addAction(transformLabels[i]);action->setObjectName(transformNames[i]);d->editActions.append(action);action->setProperty("editRequiresSelection",true);QObject::connect(action,&QAction::triggered,this,[this,i]{d->numericTransform(i);});}
        transformAction=buttonAction("Transform","contentEditTransform","maximize-2",transformMenu,false);
        transformAction->setProperty("editRequiresSelection",true);d->editActions.append(transformAction);
        watermark=buttonAction("Watermark…","contentEditWatermark","stamp",nullptr,false);d->editActions.append(watermark);
        QObject::connect(watermark,&QAction::triggered,this,[this]{d->showWatermarkDialog();});
        save=buttonAction("Save","contentEditSaveCopy","save-all",nullptr,false);save->setToolTip("Save PDF (Ctrl+S) · Undo remains available after saving");d->editActions.append(save);QObject::connect(save,&QAction::triggered,this,[this]{d->saveCurrent();});
        auto* incremental=new QAction("Save As (incremental)…",d->bar);incremental->setObjectName("contentEditSaveIncrementalCopy");d->editActions.append(incremental);
        QObject::connect(incremental,&QAction::triggered,this,[this]{d->chooseSave({},SaveMode::Incremental);});
        // In the overflow QMenu the parent action opens a submenu, so expose
        // the normal save there as well as on the wide toolbar's main button.
        auto* newFile=new QAction("Save As…",d->bar);newFile->setObjectName("contentEditSaveNewFileCopy");d->editActions.append(newFile);
        QObject::connect(newFile,&QAction::triggered,this,[this]{d->chooseSave();});
        auto* saveMenu=new QMenu(d->bar);saveMenu->addAction(newFile);saveMenu->addAction(incremental);save->setMenu(saveMenu);
        save->setProperty("editPopupMode",int(QToolButton::MenuButtonPopup));
        d->contextMenu=new QMenu(d->bar);d->contextMenu->setObjectName("contentEditContextMenu");
        for(const auto* name:{"contentEditCut","contentEditCopy","contentEditPaste","contentEditDelete"})
            d->contextMenu->addAction(d->bar->findChild<QAction*>(name));
        d->contextMenu->addSeparator();d->contextMenu->addAction(changeProperties);
        d->contextMenu->addAction(transformAction);
        d->contextMenu->addSeparator();
        d->contextMenu->addAction(d->bar->findChild<QAction*>("contentEditUndo"));
        d->contextMenu->addAction(d->bar->findChild<QAction*>("contentEditRedo"));
        QObject::connect(d->contextMenu,&QMenu::aboutToHide,this,[this]{QTimer::singleShot(0,this,[this]{d->prepareDrag();});});
        if(d->bindings.registerCloseGuard)d->bindings.registerCloseGuard([guard=QPointer<SelectionUi>(this)](quint64 id){return !guard || guard->d->requestClose(id);});
        if(d->bindings.registerSaveHandler)d->bindings.registerSaveHandler([guard=QPointer<SelectionUi>(this)](quint64 id,bool saveAs){
            // T1: nhanh noi dung chi khi decideSave dinh tuyen ve ContentEdit. Handler nay chi biet noi dung
            // (annotDirty=false); chu thich duoc MainWindow::saveFile xu ly sau khi handler tra false.
            if(!guard || tr::edit::decideSave(false,guard->handlesDocument(id))!=tr::edit::SaveRoute::ContentEdit)return false;
            if(guard->d->currentView().documentId!=id && guard->d->bindings.activateDocument)
                guard->d->bindings.activateDocument(id);
            const bool queued=saveAs?guard->saveAs():guard->saveCurrent();
            if(!queued && guard->d->busy())guard->d->status->setText("Finishing a content edit; try Save again");
            return true;
        });
        if(d->bindings.registerRedactHandler)d->bindings.registerRedactHandler([guard=QPointer<SelectionUi>(this)](quint64 id){
            return guard && guard->d->redact(id);
        });
    }
    d->tailActions.append(d->filterAction);d->bar->addAction(d->filterAction);
    if(changeProperties){d->tailActions.append(changeProperties);d->bar->addAction(changeProperties);}
    if(transformAction){d->tailActions.append(transformAction);d->bar->addAction(transformAction);}
    if(save){d->tailActions.append(d->bar->addSeparator());d->tailActions.append(save);d->bar->addAction(save);}
    d->overflowMenu=new QMenu(d->bar);d->overflowMenu->addActions(d->tailActions);
    if(watermark){
        // Page effects remain available without expanding the established row.
        d->overflowMenu->addAction(watermark);
        if(d->bindings.editMenu)d->bindings.editMenu->addAction(watermark);
    }
    d->overflowAction=buttonAction("More edit tools","contentEditOverflow","chevrons-right",d->overflowMenu);
    d->overflowAction->setVisible(false);
    d->status=new QLabel("Select PDF content");d->status->setObjectName("contentEditStatusLabel");
    d->status->setMaximumWidth(640);d->status->setSizePolicy(QSizePolicy::Preferred,QSizePolicy::Preferred);
    d->statusBar=host.statusBar();d->statusBar->addPermanentWidget(d->status);
    {
        auto* hint=new FirstUseHint(d->statusBar);hint->setObjectName("contentEditFirstUseHint");
        hint->setFrameShape(QFrame::StyledPanel);
        auto* layout=new QHBoxLayout(hint);layout->setContentsMargins(6,2,4,2);layout->setSpacing(6);
        auto* textLayout=new QVBoxLayout;textLayout->setContentsMargins(0,0,0,0);textLayout->setSpacing(1);
        auto* hintText=new QLabel(QStringLiteral("Click any text or object to edit it · drag to move · double-click text to change it · Ctrl+S saves · Ctrl+Z undoes, even after saving"),hint);
        hintText->setObjectName("contentEditFirstUseHintText");hintText->setWordWrap(true);
        hintText->setSizePolicy(QSizePolicy::Ignored,QSizePolicy::Preferred);
        auto* authorization=new QLabel(QStringLiteral("Edit only documents you own or are allowed to change. Edited copies are not the original document."),hint);
        authorization->setObjectName("contentEditAuthorizationNotice");authorization->setWordWrap(true);
        authorization->setSizePolicy(QSizePolicy::Ignored,QSizePolicy::Preferred);
        textLayout->addWidget(hintText);textLayout->addWidget(authorization);layout->addLayout(textLayout,1);
        auto* dismiss=new QToolButton(hint);dismiss->setObjectName("contentEditFirstUseHintDismiss");
        dismiss->setText(QStringLiteral("×"));dismiss->setAccessibleName(QStringLiteral("Dismiss Edit first-use guidance"));
        dismiss->setAutoRaise(true);layout->addWidget(dismiss,0,Qt::AlignTop);
        d->statusBar->addWidget(hint,1);d->firstUseHint=hint;hint->hide();
        QObject::connect(dismiss,&QToolButton::clicked,this,[this]{
            QSettings settings;settings.setValue(QStringLiteral("editPdf/firstUseHintDismissed"),true);settings.sync();
            if(d->firstUseHint)d->firstUseHint->hide();
        });
    }
    d->progress=new QProgressBar;d->progress->setObjectName("contentEditProgress");
    d->progress->setRange(0,100);d->progress->setFixedWidth(120);d->progress->setMaximumHeight(20);
    d->progress->setAccessibleName("Current content edit progress");
    d->statusBar->addPermanentWidget(d->progress);d->progress->hide();
    d->cancelAction=new QAction("Cancel current content edit",d->bar);d->cancelAction->setObjectName("contentEditCancel");
    d->cancelAction->setToolTip(d->cancelAction->text());d->cancelAction->setEnabled(false);
    d->cancelButton=new QToolButton;d->cancelButton->setObjectName("contentEditCancelButton");
    d->cancelButton->setDefaultAction(d->cancelAction);d->cancelButton->setToolButtonStyle(Qt::ToolButtonIconOnly);
    d->cancelButton->setAccessibleName(d->cancelAction->text());d->cancelButton->setAutoRaise(true);
    d->statusBar->addPermanentWidget(d->cancelButton);
    QObject::connect(d->cancelAction,&QAction::triggered,this,[this]{setActive(false);});
    auto refilter=[this]{const auto f=d->filter();d->queueSelection([f](SelectionSet& selected,const SelectionIndex& idx){
        const auto allowed=idx.matching(f);QVector<ObjectId> keep;for(auto id:allowed)if(selected.ids().contains(id))keep.append(id);selected.replace(keep);
    },true);};
    QObject::connect(d->types,&QComboBox::currentIndexChanged,this,refilter);QObject::connect(d->layers,&QComboBox::currentIndexChanged,this,refilter);
    QObject::connect(d->color,&QLineEdit::editingFinished,this,refilter);QObject::connect(d->widthOn,&QCheckBox::toggled,this,refilter);QObject::connect(d->width,&QDoubleSpinBox::valueChanged,this,refilter);QObject::connect(d->dash,&QComboBox::currentIndexChanged,this,refilter);
    // T3 (DE 18/12): 40 ms CHI khi Edit BAT. Khi TAT chi cap nhat trang thai nut (refreshAccess, khong PDFium) moi 500 ms.
    d->timer.setInterval(40);QObject::connect(&d->timer,&QTimer::timeout,this,[this]{
        if(d->active())d->refresh();
        else{d->refreshAccess(d->currentView(d->state.page));}
    });
    QObject::connect(d->toggle,&QAction::toggled,this,[this](bool on){
        auto phase=d->audit("toggle");
        tr::editphase::mark(on?"toggle-on":"toggle-off",d->state.documentId,d->state.revision,d->state.page,d->generation);
        if(on && !d->canEdit(d->currentView())){d->toggle->setChecked(false);return;}
        d->modeLabel->setText(on?"Edit mode: ON":"Edit mode: OFF");
        if(on){
            d->bar->show();
            d->restoreStatusBarHidden=d->statusBar && d->statusBar->isHidden();
            if(d->statusBar)d->statusBar->show();
            QSettings settings;
            if(d->firstUseHint && !settings.value(QStringLiteral("editPdf/firstUseHintDismissed"),false).toBool())
                d->firstUseHint->show();
            if(d->bindings.activate)d->bindings.activate();qApp->installEventFilter(this);d->timer.setInterval(40);d->timer.start();d->refresh();
        } else {
            if(d->firstUseHint)d->firstUseHint->hide();
            qApp->removeEventFilter(this);d->reset();d->state={};d->status->setText("Select PDF content");d->updateBusy();
            if(d->restoreStatusBarHidden && d->statusBar)d->statusBar->hide();d->restoreStatusBarHidden=false;
            d->timer.setInterval(500);   // T3: vẫn chạy để nút Edit cập nhật, nhưng chỉ refreshAccess (không 40 ms)
            d->refresh();
        }
    });
    QObject::connect(QApplication::clipboard(),&QClipboard::dataChanged,this,[this]{d->vectorPasteCache.reset();d->publish("clipboard");});
    d->bar->installEventFilter(this);d->refreshIcons();d->layoutToolbar();
    d->timer.setInterval(500);d->timer.start();d->refresh();d->publish("init");
}
SelectionUi::~SelectionUi() {
    d->trackHoverViewport(nullptr);
    d->syncCursorViewport(nullptr);
    auto phase=d->audit("selection-ui-destroy");
    qApp->removeEventFilter(this);d->timer.stop();
    for(const auto& connection:d->documentLifetimes)QObject::disconnect(connection);
    d->cancelPick();
    // The worker owns its loader, cancel state and PDFium session/reference.
    // Destroying its QObject watcher disconnects delivery; never wait here for
    // a non-interruptible file copy/PDFium call on the GUI thread.
    if(d->job) d->job->cancel=true;
    if(d->editJob)d->editJob->cancel=true;
    d->replaceIndex();
    if(d->bindings.registerCloseGuard)d->bindings.registerCloseGuard({});
    if(d->bindings.registerSaveHandler)d->bindings.registerSaveHandler({});
    if(d->bindings.registerRedactHandler)d->bindings.registerRedactHandler({});
    if(d->overlay) delete d->overlay;
    if(d->restoreStatusBarHidden && d->statusBar)d->statusBar->hide();
    delete d->status.data();delete d->progress.data();delete d->cancelButton.data();
    delete d->bar;
}
void SelectionUi::setActive(bool on){if(!on || d->canEdit(d->currentView()))d->toggle->setChecked(on);}
// BETA-112: ban xem truoc keo (PrepareDrag) khong chan san sang: no bi huy khi chon/sua/xoa.
bool SelectionUi::ready() const{
    return d->active() && bool(d->index) && !d->blocking();
}
bool SelectionUi::isBusy() const{return d->busy();}
bool SelectionUi::dragReady() const{return d->dragReady();}
bool SelectionUi::isDirty() const{return d->dirtyDocuments.contains(d->state.documentId);}
bool SelectionUi::saveCopyTo(const QString& path,SaveMode mode){VectorEditRequest request;request.kind=VectorEditRequest::Kind::Save;request.output=path;request.saveMode=mode;return d->queueEdit(request);}
// T1: chi nhan Save khi tai lieu thuc su co sua noi dung Edit. Edit Mode chi BAT (chua sua) khong duoc cuop
// Ctrl+S, neu khong luong ghi chu thich (MainWindow::saveFile) bi bo qua va mat highlight/ghi chu.
bool SelectionUi::requestPageBytesFor(quint64 documentId,int page,std::function<void(QByteArray)> done){
    if(d->active() && d->state.documentId==documentId)return d->requestPageBytes(page,std::move(done));
    const auto known=d->editedSources.constFind(documentId);
    if(known==d->editedSources.cend()){if(done)done(QByteArray());return false;}
    return d->requestPageBytes(page,std::move(done),known.value());
}
// T1 (DE 18/12): chi nhan Save khi con SUA NOI DUNG CHUA LUU. editedDocuments khong bao gio xoa khi luu,
// nen dung no se nuot Ctrl+S cua chu thich sau lan luu noi dung dau tien.
bool SelectionUi::handlesDocument(quint64 id) const{return d->dirtyDocuments.contains(id);}
bool SelectionUi::saveCurrent(){return d->saveCurrent();}
bool SelectionUi::saveAs(){return d->chooseSave();}
bool SelectionUi::saveAsTo(const QString& path,SaveMode mode){VectorEditRequest request;request.kind=VectorEditRequest::Kind::Save;request.output=path;request.saveMode=mode;request.saveAs=true;return d->queueEdit(request,d->currentView(d->state.page));}
void SelectionUi::requestPageBytes(int page,std::function<void(QByteArray)> done){d->requestPageBytes(page,std::move(done));}
bool SelectionUi::discardChanges(){VectorEditRequest request;request.kind=VectorEditRequest::Kind::Discard;return d->queueEdit(request);}
int SelectionUi::selectionCount() const{return int(d->selection.ids().size());}
bool SelectionUi::runAutomationWorkflow(const QJsonArray& steps,int timeoutMs,QJsonArray* results,QString* error) {
    auto fail=[&](const QString& message){if(error)*error=message;return false;};
    if(QThread::currentThread()!=thread())return fail("Edit workflow must run on the GUI thread");
    if(timeoutMs<1)return fail("Edit workflow timeout must be positive");
    if(steps.isEmpty())return fail("Edit workflow requires at least one step");
    QElapsedTimer elapsed;elapsed.start();
    auto pump=[&]{
        // E6 (DE 16/12 muc 1): diagnostic only. Splits each pump into event dispatch and sleep so the phase log shows where idle waits.
        {tr::editphase::Scope evPhase("pump-events",d->state.documentId,d->state.revision,d->state.page,d->generation);
         QCoreApplication::processEvents(QEventLoop::AllEvents,10);}
        tr::editphase::Scope sleepPhase("pump-sleep",d->state.documentId,d->state.revision,d->state.page,d->generation);
        // E6 (DE 16/12 muc 1): the clock stops at the first poll where the edit is idle, so a sleep before that poll
        // only inflates the product time (Windows Sleep rounds to ~12 ms). Yield instead of sleeping.
        QThread::yieldCurrentThread();
    };
    auto waitFor=[&](const std::function<bool()>& predicate,const QString& operation){
        while(elapsed.elapsed()<timeoutMs && !predicate())pump();
        if(predicate())return true;
        // E6 diagnostics: say why the readiness predicate stayed false (busy, missing previews, edit error).
        const QString detail=QStringLiteral(" [busy=%1 drag_bg=%2 drag_fg=%3 selected=%4 status=%5 edit_error=%6]")
            .arg(d->busy()).arg(!d->dragBackground.isNull()).arg(!d->dragForeground.isNull()).arg(d->selection.ids().size())
            .arg(d->status?d->status->text():QString()).arg(d->host.property("contentEditError").toString()+" preview="+d->host.property("contentEditPreviewError").toString()+" skip="+d->host.property("contentEditPreviewSkip").toString());
        return fail("Timed out waiting for "+operation+detail);
    };
    // An asynchronous open can publish the page count before the tab attaches
    // its viewport. setActive would refuse that state and never retry, leaving
    // the workflow waiting for an index whose loader was never started.
    if(!waitFor([&]{return d->canEdit(d->currentView());},QStringLiteral("editable PDF viewport")))return false;
    if(!d->active())setActive(true);
    d->refresh();
    if(!waitFor([&]{return ready();},QStringLiteral("Edit content index")))return false;

    QJsonArray completed;
    auto record=[&](const QJsonObject& step,bool ok,const QString& detail=QString()){
        QJsonObject item{{QStringLiteral("op"),step.value(QStringLiteral("op"))},
                         {QStringLiteral("ok"),ok},
                         {QStringLiteral("selectionCount"),selectionCount()},
                         {QStringLiteral("objectCount"),d->index?d->index->size():0},
                         {QStringLiteral("dirty"),isDirty()}};
        if(!detail.isEmpty())item[QStringLiteral("detail")]=detail;
        const QString inspectPath=step.value(QStringLiteral("inspectPath")).toString();
        if(!inspectPath.isEmpty()){
            QFile input(inspectPath);QCryptographicHash hash(QCryptographicHash::Sha256);
            if(input.open(QIODevice::ReadOnly) && hash.addData(&input))
                item[QStringLiteral("fileSha256")]=QString::fromLatin1(hash.result().toHex());
        }
        completed.append(item);
        if(results)*results=completed;
        return ok;
    };
    for(const auto& value:steps){
        const QJsonObject step=value.toObject();
        const QString op=step.value(QStringLiteral("op")).toString();
        if(op==QStringLiteral("selectTextAt") || op==QStringLiteral("selectObjectAt")){
            const auto point=step.value(QStringLiteral("pointPdf")).toArray();
            if(point.size()!=2 || !point.at(0).isDouble() || !point.at(1).isDouble()){
                record(step,false,QStringLiteral("pointPdf must contain two numbers"));
                return fail(QStringLiteral("Invalid selection point"));
            }
            SelectionFilter filter;
            if(op==QStringLiteral("selectTextAt"))filter.types={ObjectType::Text};
            else {
                const QString type=step.value(QStringLiteral("type")).toString();
                if(type==QStringLiteral("text"))filter.types={ObjectType::Text};
                else if(type==QStringLiteral("path"))filter.types={ObjectType::Path};
                else if(type==QStringLiteral("image"))filter.types={ObjectType::Image};
                else if(!type.isEmpty())return fail(QStringLiteral("Unsupported object type: ")+type);
            }
            const QPointF pdfPoint(point.at(0).toDouble(),point.at(1).toDouble());
            const ObjectId id=d->index->hitTest(pdfPoint,1.5,filter);
            d->selection.replace(id?QVector<ObjectId>{id}:QVector<ObjectId>{});
            d->changed(false);
            if(!id)return fail(QStringLiteral("No editable object at requested PDF point for ")+op);
            if(!record(step,true))return fail(QStringLiteral("Could not record selection"));
            continue;
        }
        if(op==QStringLiteral("clickAt")){
            const auto point=step.value(QStringLiteral("pointPdf")).toArray();
            if(point.size()!=2 || !point.at(0).isDouble() || !point.at(1).isDouble()){
                record(step,false,QStringLiteral("pointPdf must contain two numbers"));
                return fail(QStringLiteral("Invalid click point"));
            }
            auto* viewport=d->state.viewport.data();
            if(!viewport)return fail(QStringLiteral("Click requires an editable PDF viewport"));
            const auto transform=d->index->pdfToDisplay()*d->state.displayToWidget;
            const QPoint position=transform.map(QPointF(point.at(0).toDouble(),point.at(1).toDouble())).toPoint();
            const QPoint global=viewport->mapToGlobal(position);
            QMouseEvent press(QEvent::MouseButtonPress,QPointF(position),QPointF(global),
                Qt::LeftButton,Qt::LeftButton,Qt::NoModifier);
            QCoreApplication::sendEvent(viewport,&press);
            QMouseEvent release(QEvent::MouseButtonRelease,QPointF(position),QPointF(global),
                Qt::LeftButton,Qt::NoButton,Qt::NoModifier);
            QCoreApplication::sendEvent(viewport,&release);
            if(!waitFor([&]{return ready() && !d->selection.ids().isEmpty();},QStringLiteral("object selection")))return false;
            const int expected=step.value(QStringLiteral("expectedSelectionCount")).toInt();
            if(expected>0 && selectionCount()!=expected)
                return fail(QStringLiteral("Click selected %1 objects; expected %2").arg(selectionCount()).arg(expected));
            if(!record(step,true))return fail(QStringLiteral("Could not record click"));
            continue;
        }
        if(op==QStringLiteral("dragSelected")){
            if(d->selection.ids().size()!=1)return fail(QStringLiteral("dragSelected requires exactly one selected object"));
            const auto from=step.value(QStringLiteral("fromPdf")).toArray();
            const auto to=step.value(QStringLiteral("toPdf")).toArray();
            if(from.size()!=2 || to.size()!=2 || !from.at(0).isDouble() || !from.at(1).isDouble()
                || !to.at(0).isDouble() || !to.at(1).isDouble()){
                record(step,false,QStringLiteral("fromPdf and toPdf must each contain two numbers"));
                return fail(QStringLiteral("Invalid drag coordinates"));
            }
            auto* viewport=d->state.viewport.data();
            if(!viewport)return fail(QStringLiteral("Drag requires an editable PDF viewport"));
            const auto id=*d->selection.ids().cbegin();
            const auto* selected=d->index->object(id);
            if(!selected || selected->type!=ObjectType::Text)
                return fail(QStringLiteral("dragSelected requires one selected text object"));
            if(!d->dragReady())return fail(QStringLiteral("Selected text is not ready to drag"));
            const QRectF beforeBounds=selected->bounds;
            const auto transform=d->index->pdfToDisplay()*d->state.displayToWidget;
            const QPoint start=transform.map(QPointF(from.at(0).toDouble(),from.at(1).toDouble())).toPoint();
            const QPoint finish=transform.map(QPointF(to.at(0).toDouble(),to.at(1).toDouble())).toPoint();
            if(start==finish)return fail(QStringLiteral("Drag must move the selected text"));
            bool invertible=false;const auto inverse=transform.inverted(&invertible);
            if(!invertible)return fail(QStringLiteral("Cannot map drag coordinates to PDF space"));
            const QPointF pdfDelta=inverse.map(finish)-inverse.map(start);
            const auto sendMouse=[&](QEvent::Type type,const QPoint& position,Qt::MouseButtons buttons){
                QMouseEvent event(type,QPointF(position),QPointF(viewport->mapToGlobal(position)),
                    type==QEvent::MouseMove?Qt::NoButton:Qt::LeftButton,buttons,Qt::NoModifier);
                QCoreApplication::sendEvent(viewport,&event);
            };
            sendMouse(QEvent::MouseButtonPress,start,Qt::LeftButton);
            if(!d->pressed || d->drag==Impl::Drag::None)
                return fail(QStringLiteral("Text drag did not enter a move/resize gesture"));
            sendMouse(QEvent::MouseMove,finish,Qt::LeftButton);
            sendMouse(QEvent::MouseButtonRelease,finish,Qt::NoButton);
            if(!waitFor([&]{return !d->busy();},QStringLiteral("text drag")))return false;
            const QString operationError=d->host.property("contentEditError").toString();
            if(!operationError.isEmpty())return fail(operationError);
            SelectionFilter textFilter;textFilter.types={ObjectType::Text};
            const auto textIds=d->index?d->index->matching(textFilter):QVector<ObjectId>{};
            const auto* moved=textIds.size()==1?d->index->object(textIds.front()):nullptr;
            const QPointF expectedCenter=beforeBounds.center()+pdfDelta;
            if(!d->dirtyDocuments.contains(d->state.documentId) || !moved
                || QLineF(moved->bounds.center(),expectedCenter).length()>2.)
                return fail(QStringLiteral("Dragging text did not move the PDF object to the requested position"));
            if(!record(step,true,QStringLiteral("widgetDelta=%1,%2 pdfDelta=%3,%4")
                .arg(finish.x()-start.x()).arg(finish.y()-start.y()).arg(pdfDelta.x()).arg(pdfDelta.y())))
                return fail(QStringLiteral("Could not record text drag"));
            continue;
        }
        if(op==QStringLiteral("replaceSelectedText")){
            const QString text=step.value(QStringLiteral("text")).toString();
            if(text.isEmpty() || d->selection.ids().size()!=1)
                return fail(QStringLiteral("replaceSelectedText requires one selected text object and non-empty text"));
            for(const auto id:d->selection.ids()){
                const auto* object=d->index->object(id);
                if(!object || object->type!=ObjectType::Text)
                    return fail(QStringLiteral("replaceSelectedText selection is not text"));
            }
            VectorEditRequest request;request.kind=VectorEditRequest::Kind::ReplaceText;
            request.ids=d->selection.ids().values();request.text=text;
            if(!d->queueEdit(request))return fail(QStringLiteral("Could not queue text replacement"));
            if(!waitFor([&]{return !d->busy();},QStringLiteral("text replacement")))return false;
            const QString operationError=d->host.property("contentEditError").toString();
            if(!operationError.isEmpty())return fail(operationError);
            if(!record(step,d->dirtyDocuments.contains(d->state.documentId),
                       d->status?d->status->text():QString()))
                return fail(QStringLiteral("Text replacement did not modify the PDF"));
            continue;
        }
        if(op==QStringLiteral("deleteSelected")){
            if(d->selection.ids().isEmpty())return fail(QStringLiteral("deleteSelected requires at least one selected object"));
            const int selectedCount=d->selection.ids().size();
            const int before=d->index?d->index->size():0;
            VectorEditRequest request;request.kind=VectorEditRequest::Kind::Delete;
            request.ids=d->selection.ids().values();
            if(!d->queueEdit(request))return fail(QStringLiteral("Could not queue object deletion"));
            if(!waitFor([&]{return !d->busy();},QStringLiteral("object deletion")))return false;
            const QString operationError=d->host.property("contentEditError").toString();
            if(!operationError.isEmpty())return fail(operationError);
            if(!record(step,d->index && d->index->size()==before-selectedCount,
                        QStringLiteral("objectCountBefore=%1,deleted=%2").arg(before).arg(selectedCount)))
                return fail(QStringLiteral("Deleting the selection did not remove its objects from the page index"));
            continue;
        }
        // T4 (DE 19/12): duong Properties THAT tu workflow (truoc day khong co duong UI nao tao Properties).
        if(op==QStringLiteral("setStroke")){
            if(d->selection.ids().isEmpty())return fail(QStringLiteral("setStroke requires at least one selected object"));
            const double width=step.value(QStringLiteral("strokeWidth")).toDouble(-1.0);
            if(!(width>0 && width<=100))return fail(QStringLiteral("setStroke strokeWidth must be >0 and <=100"));
            VectorEditRequest request;request.kind=VectorEditRequest::Kind::Properties;
            request.properties.strokeWidth=float(width);
            request.ids=d->selection.ids().values();
            if(!d->queueEdit(request))return fail(QStringLiteral("Could not queue stroke change"));
            if(!waitFor([&]{return !d->busy();},QStringLiteral("stroke change")))return false;
            const QString operationError=d->host.property("contentEditError").toString();
            if(!operationError.isEmpty())return fail(operationError);
            if(!record(step,d->dirtyDocuments.contains(d->state.documentId),QStringLiteral("strokeWidth=%1").arg(width)))
                return fail(QStringLiteral("Could not record setStroke"));
            continue;
        }
        if(op==QStringLiteral("undo") || op==QStringLiteral("redo")){
            auto* action=d->host.findChild<QAction*>(op==QStringLiteral("undo")?"contentEditUndo":"contentEditRedo");
            if(!action || !action->isEnabled())return fail(QStringLiteral("Unavailable Edit history action: ")+op);
            action->trigger();
            if(!waitFor([&]{return !d->busy();},op))return false;
            const auto operationError=d->host.property("contentEditError").toString();
            if(!operationError.isEmpty())return fail(operationError);
            record(step,true);continue;
        }
        if(op==QStringLiteral("save") || op==QStringLiteral("saveAs")){
            const QString path=op==QStringLiteral("save")?d->savePath(d->currentView(d->state.page))
                :step.value(QStringLiteral("path")).toString().trimmed();
            if(path.isEmpty())return fail(QStringLiteral("Save requires a non-empty destination"));
            if(op==QStringLiteral("save")){
                // Exercise the host's global Save route, including when Edit is
                // later turned off. Unit-only hosts use the Edit toolbar action.
                auto* action=d->host.findChild<QAction*>("cmd.file.save");
                if(!action)action=d->host.findChild<QAction*>("contentEditSaveCopy");
                if(!action || !action->isEnabled())return fail(QStringLiteral("Save action is unavailable"));
                action->trigger();
            }else if(!saveAsTo(path))return fail(QStringLiteral("Could not queue Save As"));
            // A save issued while a page-byte build runs is parked in pendingEdit (busy() ignores it).
            // Wait for the parked command as well, otherwise the check below runs before the save starts.
            if(!waitFor([&]{return !d->busy() && !d->pendingEdit;},op))return false;
            const auto operationError=d->host.property("contentEditError").toString();
            if(!operationError.isEmpty())return fail(operationError);
            if(isDirty() || !QFileInfo::exists(path))return fail(QStringLiteral("Save did not persist the current PDF"));
            record(step,true,path);continue;
        }
        if(op==QStringLiteral("saveCopy")){
            const QString requestedPath=step.value(QStringLiteral("path")).toString().trimmed();
            if(requestedPath.isEmpty())return fail(QStringLiteral("Save copy requires a non-empty path"));
            const QFileInfo outputInfo(requestedPath);
            const QFileInfo sourceInfo(d->state.path);
            const QString path=QDir::cleanPath(outputInfo.exists()
                ? outputInfo.canonicalFilePath() : outputInfo.absoluteFilePath());
            const QString sourcePath=QDir::cleanPath(sourceInfo.canonicalFilePath().isEmpty()
                ? sourceInfo.absoluteFilePath() : sourceInfo.canonicalFilePath());
#ifdef Q_OS_WIN
            const bool overwritesSource=path.compare(sourcePath,Qt::CaseInsensitive)==0;
#else
            const bool overwritesSource=path==sourcePath;
#endif
            if(overwritesSource)
                return fail(QStringLiteral("Save copy requires a path different from the source PDF"));
            QFileInfo destination(path);
            if(!destination.dir().exists())return fail(QStringLiteral("Save-copy directory does not exist"));
            // E10 (DE 14/12): đo thời gian lưu thật (từ lúc xếp lệnh tới khi tệp có mặt trên đĩa).
            QElapsedTimer saveClock;saveClock.start();
            if(!saveCopyTo(path,SaveMode::NewFile))return fail(QStringLiteral("Could not queue Save As"));
            if(!waitFor([&]{return !d->busy();},QStringLiteral("Save As copy")))return false;
            const double saveMs=saveClock.nsecsElapsed()/1e6;
            const QString operationError=d->host.property("contentEditError").toString();
            if(!operationError.isEmpty())return fail(operationError);
            if(!QFileInfo::exists(path))return fail(QStringLiteral("Save As completed without creating the requested copy"));
            if(!record(step,true,QStringLiteral("%1 saveMs=%2").arg(path).arg(saveMs,0,'f',1)))return fail(QStringLiteral("Could not record saved copy"));
            continue;
        }
        // E5 (CEO 14/12 13h36): chọn N nét đầu tiên trong chỉ mục rồi kéo bằng sự kiện chuột
        // GỬI VÀO viewport của cửa sổ thật (không SendInput, không QCursor). Đếm khung vẽ thật
        // = số lần overlay chọn được vẽ (contentEditPaintedFrames) trong đúng khoảng kéo.
        // E3 (DE 14/12): chuyển sang trang khác (0-based) rồi chờ chỉ mục của trang đó sẵn sàng.
        // Dùng probeSetPage của cửa sổ thật (đường điều hướng trang người dùng).
        // E6: grab the real viewport after settling, count stroke-colour pixels (new colour vs black), optionally save PNG.
        if(op==QStringLiteral("grabView")){
            const int settleMs=step.value(QStringLiteral("settleMs")).toInt(1500);
            const QString png=step.value(QStringLiteral("path")).toString();
            if(settleMs<0 || settleMs>20000)return fail(QStringLiteral("grabView settleMs must be 0..20000"));
            QElapsedTimer settle;settle.start();
            while(settle.elapsed()<settleMs) pump();
            QImage image;
            QMetaObject::invokeMethod(&d->host,"probeGrabEditView",Qt::DirectConnection,Q_RETURN_ARG(QImage,image));
            if(image.isNull())return fail(QStringLiteral("grabView returned no image"));
            if(!png.isEmpty() && !image.save(png))return fail(QStringLiteral("grabView could not save PNG"));
            const QColor target(18,135,201);
            int fresh=0,black=0;
            for(int y=0;y<image.height();y+=2)for(int x=0;x<image.width();x+=2){
                const QColor c=image.pixelColor(x,y);
                if(qAbs(c.red()-target.red())<40 && qAbs(c.green()-target.green())<40 && qAbs(c.blue()-target.blue())<40)++fresh;
                else if(c.red()<80 && c.green()<80 && c.blue()<80)++black;
            }
            if(!record(step,true,QStringLiteral("image=%1x%2 newColour=%3 black=%4").arg(image.width()).arg(image.height()).arg(fresh).arg(black)))
                return fail(QStringLiteral("Could not record grabView"));
            continue;
        }
        // E6: change the display zoom through the window's zoom path, then wait until the page is idle again.
        // E6 (DE 16/12 muc 2, harness): cho ms de cua so ve xong anh net (m_sharpTimer) truoc lenh sua,
        // dung trang thai nguoi dung co khi sua. Chi dung trong workflow do; khong doi duong sua.
        if(op==QStringLiteral("settle")){
            const int ms=step.value(QStringLiteral("ms")).toInt(1000);
            QElapsedTimer settleClock;settleClock.start();
            while(settleClock.elapsed()<ms)pump();
            if(!record(step,true,QStringLiteral("ms=%1").arg(ms)))return fail(QStringLiteral("Could not record settle"));
            continue;
        }
        if(op==QStringLiteral("setZoom")){
            const double zoom=step.value(QStringLiteral("zoom")).toDouble(1.0);
            if(!(zoom>0.05 && zoom<=8.0))return fail(QStringLiteral("setZoom zoom must be 0.05..8"));
            QMetaObject::invokeMethod(&d->host,"probeSetEditZoom",Qt::DirectConnection,Q_ARG(double,zoom));
            if(!waitFor([&]{return !d->busy();},QStringLiteral("zoom change")))return false;
            if(!record(step,true,QStringLiteral("zoom=%1").arg(zoom)))return fail(QStringLiteral("Could not record setZoom"));
            continue;
        }
        if(op==QStringLiteral("gotoPage")){
            const int page=step.value(QStringLiteral("page")).toInt(-1);
            if(page<0) return fail(QStringLiteral("gotoPage requires page >= 0"));
            QMetaObject::invokeMethod(&d->host,"probeSetPage",Qt::DirectConnection,Q_ARG(int,page));
            if(!waitFor([&]{return d->state.page==page && d->index && !d->busy();},QStringLiteral("page %1 index").arg(page)))return false;
            if(!record(step,true,QStringLiteral("page=%1 shapes=%2").arg(page).arg(d->index->shapes().size())))return fail(QStringLiteral("Could not record gotoPage"));
            continue;
        }
        if(op==QStringLiteral("selectPaths")){
            const int count=step.value(QStringLiteral("count")).toInt();
            if(count<1)return fail(QStringLiteral("selectPaths requires a positive count"));
            SelectionFilter filter;filter.types={ObjectType::Path};
            auto ids=d->index->matching(filter);
            if(ids.size()<count)return fail(QStringLiteral("selectPaths found %1 paths; need %2").arg(ids.size()).arg(count));
            ids.resize(count);
            d->selection.replace(ids);
            QElapsedTimer prewarmClock;prewarmClock.start();
            d->bandPrewarmed=false;
            d->changed(true);
            // E6: the selection-time warm-up (PrepareDrag) holds the lock; wait for it so the next edit is not queued behind it.
            // E6 (15/12 item 1): also wait for the band prewarm flag, so the measured edit never includes the first band build.
            if(!waitFor([&]{return selectionCount()==count && d->dragReady() && d->bandPrewarmed && !d->previewRunning();},QStringLiteral("selected paths drag readiness")))return false;
            // E6 (DE 15/12 15h45): prewarm time = selection to ready (band layers built in the background). Reported apart from the edit.
            const double prewarmMs=prewarmClock.nsecsElapsed()/1e6;
            if(!record(step,true,QStringLiteral("count=%1 prewarm_ms=%2").arg(count).arg(prewarmMs,0,'f',1)))return fail(QStringLiteral("Could not record path selection"));
            continue;
        }
        if(op==QStringLiteral("dragSelectedFor")){
            const int durationMs=step.value(QStringLiteral("durationMs")).toInt(3000);
            const double minFps=step.value(QStringLiteral("minFps")).toDouble(0.0);
            if(durationMs<100 || durationMs>60000)return fail(QStringLiteral("dragSelectedFor durationMs must be 100..60000"));
            if(d->selection.ids().isEmpty())return fail(QStringLiteral("dragSelectedFor requires a selection"));
            d->prepareDrag(true);
            if(!waitFor([&]{return d->dragReady();},QStringLiteral("selection drag readiness")))return false;
            auto* viewport=d->state.viewport.data();
            if(!viewport)return fail(QStringLiteral("Drag requires an editable PDF viewport"));
            QRectF bounds;
            for(auto id:d->selection.ids()) if(const auto* o=d->index->object(id))
                bounds=bounds.isNull()?o->bounds:bounds.united(o->bounds);
            if(bounds.isNull())return fail(QStringLiteral("Selection has no bounds"));
            const auto transform=d->index->pdfToDisplay()*d->state.displayToWidget;
            const QPoint start=transform.map(bounds.center()).toPoint();
            const auto sendMouse=[&](QEvent::Type type,const QPoint& position,Qt::MouseButtons buttons){
                QMouseEvent event(type,QPointF(position),QPointF(viewport->mapToGlobal(position)),
                    type==QEvent::MouseMove?Qt::NoButton:Qt::LeftButton,buttons,Qt::NoModifier);
                QCoreApplication::sendEvent(viewport,&event);
            };
            const quint64 framesBefore=d->host.property("contentEditPaintedFrames").toULongLong();
            sendMouse(QEvent::MouseButtonPress,start,Qt::LeftButton);
            if(!d->pressed || d->drag==Impl::Drag::None)
                return fail(QStringLiteral("Drag did not enter a move gesture"));
            QElapsedTimer window;window.start();int moves=0;
            while(window.elapsed()<durationMs){
                sendMouse(QEvent::MouseMove,start+QPoint(1+moves%400,30+moves%7),Qt::LeftButton);
                QCoreApplication::processEvents(QEventLoop::AllEvents,8);
                ++moves;
            }
            const double seconds=window.nsecsElapsed()/1e9;
            const quint64 frames=d->host.property("contentEditPaintedFrames").toULongLong()-framesBefore;
            const double fps=seconds>0?frames/seconds:0.0;
            sendMouse(QEvent::MouseButtonRelease,start+QPoint(40,30),Qt::NoButton);
            if(!waitFor([&]{return ready() && !d->busy();},QStringLiteral("drag commit")))return false;
            const QString detail=QStringLiteral("platform=%1 selected=%2 moves=%3 frames=%4 seconds=%5 fps=%6")
                .arg(QGuiApplication::platformName()).arg(selectionCount()).arg(moves).arg(frames)
                .arg(seconds,0,'f',3).arg(fps,0,'f',1);
            if(!record(step,fps>=minFps,detail))return fail(QStringLiteral("Could not record drag measurement"));
            if(fps<minFps)return fail(QStringLiteral("Drag fps %1 below %2").arg(fps,0,'f',1).arg(minFps,0,'f',1));
            continue;
        }
        // E3/E4/E6 (DE 14/12): đo trên exe thật. Chỉ đọc chỉ mục + đổi thuộc tính đã có đường người dùng.
        auto percentile=[](QVector<double> v,double p){
            if(v.isEmpty())return 0.0;
            std::sort(v.begin(),v.end());
            return v.at(qBound(0,int(std::ceil(p*v.size()))-1,int(v.size())-1));
        };
        if(op==QStringLiteral("benchHit")){
            const int samples=step.value(QStringLiteral("count")).toInt(512);
            const double limitMs=step.value(QStringLiteral("maxMs")).toDouble(15.0);
            const auto& shapes=d->index->shapes();
            if(samples<1 || shapes.isEmpty())return fail(QStringLiteral("benchHit requires objects and a positive count"));
            QVector<double> times;int misses=0;
            for(int i=0;i<samples;++i){
                const auto& object=shapes.at(int((qint64(i)*shapes.size())/samples))->object;
                QElapsedTimer t;t.start();
                const ObjectId hit=d->index->hitTest(object.bounds.center(),1.5);
                times.append(t.nsecsElapsed()/1e6);
                if(!hit)++misses;
            }
            const double maxMs=*std::max_element(times.cbegin(),times.cend());
            const int maxAt=int(std::max_element(times.cbegin(),times.cend())-times.cbegin());
            const auto& slowShape=*shapes.at(int((qint64(maxAt)*shapes.size())/samples));
            // E3 (14/12): số đối tượng trúng tại mẫu chậm nhất (picks>1 ⇒ vòng xếp hạng nearPath chạy).
            QElapsedTimer tHits;tHits.start();
            const int slowHits=d->index->hitsAt(slowShape.object.bounds.center(),1.5).size();
            const double slowHitsMs=tHits.nsecsElapsed()/1e6;
            QString detail=QStringLiteral("samples=%1 first=%2 p95=%3 max=%4 maxAt=%5 misses=%6 limit=%7 slowId=%8 slowType=%9 slowElements=%10 slowFilled=%11 slowStroked=%12 slowHits=%13 slowHitsMs=%14")
                .arg(samples).arg(times.at(0),0,'f',3).arg(percentile(times,0.95),0,'f',3).arg(maxMs,0,'f',3).arg(maxAt).arg(misses).arg(limitMs,0,'f',1)
                .arg(qulonglong(slowShape.object.id)).arg(int(slowShape.object.type)).arg(slowShape.path.elementCount())
                .arg(slowShape.filled).arg(slowShape.stroked).arg(slowHits).arg(slowHitsMs,0,'f',3);
            record(step,maxMs<=limitMs,detail);
            if(maxMs>limitMs)return fail(QStringLiteral("Hit-test max %1 ms above %2 ms").arg(maxMs,0,'f',3).arg(limitMs,0,'f',1));
            continue;
        }
        if(op==QStringLiteral("benchMarquee")){
            const int target=step.value(QStringLiteral("count")).toInt(10000);
            const int repeats=step.value(QStringLiteral("repeats")).toInt(5);
            const double limitMs=step.value(QStringLiteral("maxMs")).toDouble(50.0);
            if(target<1 || repeats<1)return fail(QStringLiteral("benchMarquee requires positive count and repeats"));
            QRectF page;
            for(const auto& s:d->index->shapes()) page=page.isNull()?s->object.bounds:page.united(s->object.bounds);
            if(page.isNull())return fail(QStringLiteral("benchMarquee requires objects"));
            // Hình chữ nhật từ đáy trang lên tới tỷ lệ f chiều cao: tìm f sao cho ~target đối tượng nằm trong.
            auto rectFor=[&](double f){return QRectF(page.left()-1,page.top()-1,page.width()+2,page.height()*f+1);};
            double lo=0,hi=1;
            if(d->index->marquee(rectFor(1),MarqueeMode::Inside).size()<target)
                return fail(QStringLiteral("benchMarquee page has fewer than %1 objects").arg(target));
            for(int iter=0;iter<40;++iter){
                const double mid=(lo+hi)/2;
                if(d->index->marquee(rectFor(mid),MarqueeMode::Inside).size()<target)lo=mid;else hi=mid;
            }
            const QRectF region=rectFor(hi);
            QVector<double> times;int count=0;
            for(int r=0;r<repeats;++r){
                QElapsedTimer t;t.start();
                count=d->index->marquee(region,MarqueeMode::Inside).size();
                times.append(t.nsecsElapsed()/1e6);
            }
            const double maxMs=*std::max_element(times.cbegin(),times.cend());
            const QString detail=QStringLiteral("objects=%1 repeats=%2 median=%3 max=%4 limit=%5")
                .arg(count).arg(repeats).arg(percentile(times,0.5),0,'f',3).arg(maxMs,0,'f',3).arg(limitMs,0,'f',1);
            record(step,maxMs<=limitMs,detail);
            if(maxMs>limitMs)return fail(QStringLiteral("Marquee max %1 ms above %2 ms").arg(maxMs,0,'f',3).arg(limitMs,0,'f',1));
            continue;
        }
        if(op==QStringLiteral("setStrokeSelected")){
            const double limitMs=step.value(QStringLiteral("maxMs")).toDouble(50.0);
            if(d->selection.ids().isEmpty())return fail(QStringLiteral("setStrokeSelected requires a selection"));
            const auto ids=d->selection.ids();
            const QRgb color=QColor(18,135,201).rgba();
            VectorEditRequest request;request.kind=VectorEditRequest::Kind::Properties;
            request.ids=ids.values();request.properties.strokeColor=color;
            QElapsedTimer t;t.start();
            tr::editphase::mark("props-request",d->state.documentId,d->state.revision,d->state.page,d->generation);
            // E6 (DE 16/12): chu khoa PDFium ngay luc lenh vao hang (de biet ai chan req->jobstart).
            if(tr::editphase::enabled()){
                const char* holder=g_pdfiumHolderTag().load(std::memory_order_acquire);
                qInfo().noquote()<<QStringLiteral("[props-holder] at=request tag=%1").arg(holder?QString::fromUtf8(holder):QStringLiteral("none"));
            }
            if(!d->queueEdit(request))return fail(QStringLiteral("Could not queue property change"));
            // E6: stop the clock at the first poll where the edit is no longer busy. The poll loop sleeps between
            // checks, so reading the clock after waitFor() returns adds that sleep to the product time.
            double doneMs=-1;
            if(!waitFor([&]{const bool idle=!d->busy() && !d->propsDeferredPending;if(idle && doneMs<0){doneMs=t.nsecsElapsed()/1e6;
                tr::editphase::mark("props-idle-seen",d->state.documentId,d->state.revision,d->state.page,d->generation);}return idle;},QStringLiteral("property change")))return false;
            tr::editphase::mark("wf-props-done",d->state.documentId,d->state.revision,d->state.page,d->generation);
            const double ms=doneMs>=0?doneMs:t.nsecsElapsed()/1e6;
            const QString operationError=d->host.property("contentEditError").toString();
            if(!operationError.isEmpty())return fail(operationError);
            int applied=0;
            for(auto id:ids){const auto* o=d->index->object(id);if(o && o->hasStrokeColor && o->strokeColor==color)++applied;}
            const QString detail=QStringLiteral("objects=%1 applied=%2 ms=%3 limit=%4")
                .arg(ids.size()).arg(applied).arg(ms,0,'f',3).arg(limitMs,0,'f',1);
            const bool ok=ms<=limitMs && applied==ids.size();
            record(step,ok,detail);
            if(!ok)return fail(QStringLiteral("Property change: %1").arg(detail));
            continue;
        }
        return fail(QStringLiteral("Unsupported Edit workflow operation: ")+op);
    }
    if(results)*results=completed;
    return true;
}
bool SelectionUi::eventFilter(QObject* watched,QEvent* event) {
    if(watched==d->bar) {
        if(event->type()==QEvent::Resize)
            QTimer::singleShot(0,this,[this]{d->layoutToolbar();});
        else if(event->type()==QEvent::PaletteChange || event->type()==QEvent::ApplicationPaletteChange || event->type()==QEvent::StyleChange)
            QTimer::singleShot(0,this,[this]{d->refreshIcons();d->layoutToolbar();});
        return QObject::eventFilter(watched,event);
    }
    const auto type=event->type();
    // Keyboard events go to the focus widget (usually the scroll area that owns
    // the viewport, not the viewport). Accept keys from the viewport's own
    // ancestors in the same window so Delete/Ctrl+Z work after a click, but
    // never steal keys from text inputs.
    const auto targetsViewport=[&](QObject* object){
        if(object==d->state.viewport || (d->overlay && object==d->overlay))return true;
        if(type!=QEvent::KeyPress && type!=QEvent::ShortcutOverride)return false;
        auto* widget=qobject_cast<QWidget*>(object);auto* viewport=d->state.viewport.data();
        if(!widget || !viewport || widget->window()!=viewport->window())return false;
        if(qobject_cast<QLineEdit*>(widget) || qobject_cast<QTextEdit*>(widget)
            || qobject_cast<QPlainTextEdit*>(widget) || qobject_cast<QAbstractSpinBox*>(widget))return false;
        return widget->isAncestorOf(viewport);
    };
    if(!d->active() || !targetsViewport(watched)) return false;
    if(type!=QEvent::MouseButtonPress && type!=QEvent::MouseButtonDblClick
        && type!=QEvent::MouseButtonRelease && type!=QEvent::MouseMove
        && type!=QEvent::Leave && type!=QEvent::KeyPress && type!=QEvent::ShortcutOverride && type!=QEvent::ContextMenu) return false;
    // Revalidate the document synchronously: a queued old-tab click must not use
    // the last timer tick's index or transform.
    d->refresh();
    if(!d->active() || !targetsViewport(watched)) return false;
    if(type==QEvent::Leave){
        d->hoverIds.clear();setPropIfChanged(d->host,"contentEditHoverCount",0);
        if(d->overlay){d->overlay->hoverPaths.clear();d->overlay->update();}return false;
    }
    if(type==QEvent::ContextMenu && d->contextMenu){
        event->accept();
        if(d->busy() || !d->index)return true;
        auto* menu=static_cast<QContextMenuEvent*>(event);
        if(d->bindings.pageAt)d->refresh(d->bindings.pageAt(menu->pos()));
        if(d->busy() || !d->index)return true;
        if(menu->reason()!=QContextMenuEvent::Keyboard){
            const auto transform=d->index->pdfToDisplay()*d->state.displayToWidget;
            bool invertible=false;const auto inverse=transform.inverted(&invertible);
            if(invertible){
                const auto scale=std::sqrt(std::abs(transform.determinant()));
                const auto id=d->index->hitTest(inverse.map(menu->pos()),4.0/std::max(.00001,scale),d->filter());
                if(!d->selection.ids().contains(id)){d->selection.replace(id?QVector<ObjectId>{id}:QVector<ObjectId>{});d->changed(false);}
            }
        }
        d->publish("contextMenu");d->contextMenu->popup(menu->globalPos());return true;
    }
    if(type==QEvent::KeyPress || type==QEvent::ShortcutOverride) {
        auto* key=static_cast<QKeyEvent*>(event);
        // DE 13/12 12h15 muc 3: Tab = doi tuong ke tiep tai diem bam; Shift+Tab (Backtab) = truoc do.
        const bool cycleForward=key->key()==Qt::Key_Tab && key->modifiers()==Qt::NoModifier;
        const bool cycleBack=key->key()==Qt::Key_Backtab || (key->key()==Qt::Key_Tab && key->modifiers()==Qt::ShiftModifier);
        // BETA-116: xem truoc keo (PrepareDrag) khong chan Tab; huy no truoc khi doi vung chon.
        if((cycleForward || cycleBack) && d->lastClickPdf
            && d->index && d->selection.ids().size()==1 && (!d->busy() || d->previewRunning())){
            if(d->previewRunning()) d->editJob->cancel=true;
            const auto point=*d->lastClickPdf;
            const auto transform=d->index->pdfToDisplay()*d->state.displayToWidget;
            const auto scale=std::sqrt(std::abs(transform.determinant()));
            const auto hits=d->index->hitsAt(point,4./std::max(.00001,scale),d->filter());
            const auto pos=hits.indexOf(*d->selection.ids().cbegin());
            if(pos>=0 && hits.size()>1){
                event->accept();
                if(type==QEvent::KeyPress){
                    const int next=cycleBack?(pos-1+hits.size())%hits.size():(pos+1)%hits.size();
                    d->selection.replace({hits[next]});d->changed();d->lastClickPdf=point;
                }
                return true;
            }
        }
        const bool selectAll=key->matches(QKeySequence::SelectAll);
        const bool escape=key->key()==Qt::Key_Escape;
        const bool redo=key->matches(QKeySequence::Redo) || (key->key()==Qt::Key_Z && key->modifiers()==(Qt::ControlModifier|Qt::ShiftModifier));
        const bool cut=key->matches(QKeySequence::Cut),copy=key->matches(QKeySequence::Copy),paste=key->matches(QKeySequence::Paste),undo=!redo && key->matches(QKeySequence::Undo),save=key->matches(QKeySequence::Save),saveAs=key->matches(QKeySequence::SaveAs);
        const bool remove=(key->key()==Qt::Key_Delete || key->key()==Qt::Key_Backspace) && !d->selection.ids().isEmpty();
        const bool nudge=!d->selection.ids().isEmpty() && (key->key()==Qt::Key_Left || key->key()==Qt::Key_Right || key->key()==Qt::Key_Up || key->key()==Qt::Key_Down);
        // T12 (DE 19/12 muc 5): Ctrl+Z ma muc moi nhat la CHU THICH => khong nuot, de shortcut goi doUndo.
        if(undo && d->bindings.edit && d->bindings.undoGoesToMarkup && d->bindings.current
           && d->bindings.undoGoesToMarkup(d->bindings.current(-1)))return false;
        if(!selectAll && !escape && (!d->bindings.edit || (!cut && !copy && !paste && !undo && !redo && !save && !saveAs && !remove && !nudge))) return false;
        event->accept();
        if(type==QEvent::KeyPress) {
            if(escape) {
                // T12: Esc co 3 nac (nhu Acrobat/Bluebeam): (1) huy thao tac dang do (nhan/keo/marquee),
                // (2) bo chon, (3) moi thoat Edit Mode. Khong con thoat Edit ngay khi con chon.
                const bool gesture=d->pressed || d->gesturePending || (d->overlay && (d->overlay->dragging || !d->overlay->marquee.isNull()));
                if(gesture) {
                    d->pressed=false;d->gesturePending=false;d->cancelPick();
                    if(d->overlay){d->overlay->dragging=false;d->overlay->crossing=false;d->overlay->marquee=QRectF();d->overlay->update();}
                    d->changed();
                } else if(!d->selection.ids().isEmpty()) {
                    d->selection.clear();d->changed();
                } else setActive(false);
            }
            else if(selectAll && d->index) {d->gesturePending=false;d->selectMatching();}
            else if(saveAs)d->chooseSave();
            else if(save)d->saveCurrent();
            else if(cut)d->command(VectorEditRequest::Kind::Cut);
            else if(copy)d->command(VectorEditRequest::Kind::Copy);
            else if(paste)d->command(VectorEditRequest::Kind::Paste);
            else if(undo)d->command(VectorEditRequest::Kind::Undo);
            else if(redo)d->command(VectorEditRequest::Kind::Redo);
            else if(remove)d->command(VectorEditRequest::Kind::Delete);
            else if(nudge && d->index){
                const double step=key->modifiers().testFlag(Qt::ShiftModifier)?10.:key->modifiers().testFlag(Qt::ControlModifier)?0.1:1.;
                const QPointF displayDelta(key->key()==Qt::Key_Left?-step:key->key()==Qt::Key_Right?step:0,key->key()==Qt::Key_Up?-step:key->key()==Qt::Key_Down?step:0);
                const auto inverse=d->index->pdfToDisplay().inverted();const auto delta=inverse.map(displayDelta)-inverse.map(QPointF());
                VectorEditRequest request;request.kind=VectorEditRequest::Kind::Transform;request.transform.translate(delta.x(),delta.y());d->queueEdit(request);
            }
        }
        return true;
    }
    if(event->type()==QEvent::MouseButtonPress || event->type()==QEvent::MouseButtonDblClick) {
        auto* mouse=static_cast<QMouseEvent*>(event);
        if(mouse->button()!=Qt::LeftButton) return false;
        // BETA-111: bam trong luc dang ve xem truoc keo: huy xem truoc, de bam chon tiep tuc.
        // BETA-118: xem truoc da huy van con trong editJob cho toi khi tac vu nen xong; bam phai
        // di tiep, chi chan khi la thao tac sua that.
        if(d->editJob){
            if(d->editJob->kind!=VectorEditRequest::Kind::PrepareDrag) return true;
            d->editJob->cancel=true;
        }
        if(d->bindings.pageAt) {
            const int page=d->bindings.pageAt(mouse->position().toPoint());
            if(page<0) {d->pressed=false;d->gesturePending=false;d->cancelPick();d->selection.clear();d->changed();return true;}
            d->refresh(page);
        }
        if(type==QEvent::MouseButtonDblClick && d->index && !d->pickJob){
            const auto transform=d->index->pdfToDisplay()*d->state.displayToWidget;
            bool invertible=false;const auto inverse=transform.inverted(&invertible);
            if(invertible){
                const auto scale=std::sqrt(std::abs(transform.determinant()));
                const auto tolerance=4.0/std::max(0.00001,scale);
                // Text under the pointer wins over any Form/block drawn on top of it.
                const auto hits=d->index->hitsAt(inverse.map(mouse->position()),tolerance,d->filter());
                for(auto id:hits){
                    const auto* object=d->index->object(id);
                    if(object && object->type==ObjectType::Text){
                        d->selection.replace({id});d->changed(false);d->requestTextEdit({id});return true;
                    }
                }
            }
        }
        d->passThrough=false;
        if(d->bindings.markupAt && d->bindings.markupAt(mouse->position().toPoint()) && !d->contentHitAt(mouse->position())){
            d->passThrough=true;d->pressed=false;d->gesturePending=false;d->hoverIds.clear();
            if(!d->selection.ids().isEmpty()){d->selection.clear();d->changed();}
            return false;
        }
        d->hoverIds.clear();d->gesturePending=false;d->pressed=d->state.viewport && d->state.page>=0 && !d->failed;
        d->gestureTransform=d->state.displayToWidget;
        d->press=d->current=mouse->position();d->shift=mouse->modifiers().testFlag(Qt::ShiftModifier);d->beginDrag(d->press);d->paint();return true;
    }
    if(event->type()==QEvent::MouseMove){
        auto* mouse=static_cast<QMouseEvent*>(event);
        if(d->passThrough)return false;
        if(d->pressed){d->current=mouse->position();d->updateDrag();d->paint();return true;}
        d->updateHover(mouse->position());
        // T16 (GOP 18/12 muc 4): bao cho view biet dang re tren doi tuong de chon con tro di chuyen (ViewCursorPolicy).
        if(d->cursorViewport)setPropIfChanged(*d->cursorViewport,"contentEditHoverObject",!d->hoverIds.isEmpty());
        return false;
    }
    if(event->type()==QEvent::MouseButtonRelease && static_cast<QMouseEvent*>(event)->button()==Qt::LeftButton) {
        if(d->passThrough){d->passThrough=false;return false;}
        if(d->pressed) {
            d->current=static_cast<QMouseEvent*>(event)->position();
            if(d->drag!=Impl::Drag::None){d->updateDrag();const auto transform=d->dragDelta;d->drag=Impl::Drag::None;d->dragDelta={};d->pressed=false;if(!transform.isIdentity()){VectorEditRequest request;request.kind=VectorEditRequest::Kind::Transform;request.transform=transform;d->queueEdit(request);}}
            else if(d->index) d->applyGesture();
            else d->gesturePending=true;
        }
        d->pressed=false;d->paint();return true;
    }
    return false;
}
} // namespace tr::edit
