#include "EditSelectionUi.h"
#include "EditPageEffectsUi.h"
#include "core/EditPhaseAudit.h"
#include <QApplication>
#include <QMainWindow>
#include <QToolBar>
#include <QAction>
#include <QComboBox>
#include <QLabel>
#include <QLineEdit>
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
    SelectionViewState state;
    std::shared_ptr<Job> job;
    std::shared_ptr<PickJob> pickJob;
    std::shared_ptr<EditJob> editJob;
    std::optional<std::pair<VectorEditRequest,SelectionViewState>> pendingEdit;
    std::shared_ptr<SelectionIndex> index;
    SelectionSet selection;
    QVector<QRectF> selectedBoxes;
    QRectF selectedBounds;
    QPointF press,current;
    QTransform gestureTransform;
    bool pressed=false,failed=false,shift=false,gesturePending=false;
    quint64 generation=0,pickGeneration=0;
    enum class Drag {None,Move,Scale,Rotate};Drag drag=Drag::None;
    QPointF dragAnchor;QTransform dragDelta;
    QImage dragBackground,dragForeground;
    QRectF dragDisplayBounds;
    QHash<quint64,SelectionViewState> dirtyDocuments;
    QHash<quint64,QString> savedPaths;
    QSet<quint64> editedDocuments;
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
        entry->setToolTip(document && !source.editingAllowed
            ?QStringLiteral("This PDF's owner does not allow editing"):entryToolTip);
        if(bindings.mainToolbar)
            if(auto* button=bindings.mainToolbar->widgetForAction(entry))button->setToolTip(entry->toolTip());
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
        if(cursorViewport)cursorViewport->setProperty("contentEditActive",active());
    }
    bool busy() const{return job || pickJob || editJob;}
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
    void publish(){
        auto phase=audit("publish-state");
        host.setProperty("contentEditStatus",active() && index && !busy()?"ready":busy()?"busy":"inactive");
        host.setProperty("contentEditSelectionCount",selection.ids().size());host.setProperty("contentEditObjectCount",index?index->size():0);
        host.setProperty("contentEditDirty",dirtyDocuments.contains(state.documentId));host.setProperty("contentEditDragReady",dragReady());
        host.setProperty("contentEditActive",active());
        host.setProperty("contentEditSelectionPdfBounds",selectedBounds);
        const auto transform=index?index->pdfToDisplay()*state.displayToWidget:QTransform();
        host.setProperty("contentEditSelectionWidgetBounds",transform.mapRect(selectedBounds));
        host.setProperty("contentEditDragPixelSize",dragForeground.size());
        host.setProperty("contentEditDragWidgetBounds",state.displayToWidget.mapRect(dragDisplayBounds));
        const bool ready=active() && state.editingAllowed && index && !busy();
        const bool selected=!selection.ids().isEmpty();
        const auto history=historyCounts.value(state.documentId);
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
                const auto* mime=QApplication::clipboard()->mimeData();
                enabled=enabled && mime && mime->hasFormat("application/x-torreader-vector-pdf");
            }
            action->setEnabled(enabled);
        }
        for(auto* action:selectionActions)
            action->setEnabled(ready && (action->objectName()=="contentEditSelectMatching"?index->size()>0:selected));
        types->setEnabled(!busy());layers->setEnabled(!busy());filterAction->setEnabled(!busy());
    }
    void cancelPick() {
        ++pickGeneration;for(auto work=pickJob;work;work=work->preceding)work->cancel=true;
    }
    void updateBusy() {
        const bool working=busy();progress->setVisible(working);cancelAction->setEnabled(working);publish();
    }
    void showSelection(bool allowDragPreparation=true) {
        status->setText(QStringLiteral("%1 selected%2").arg(selection.ids().size()).arg(dirtyDocuments.contains(state.documentId)?" · unsaved":""));paint();publish();
        if(allowDragPreparation)prepareDrag();
    }
    void changed(bool allowDragPreparation=true) {
        dragBackground={};dragForeground={};
        selectedBoxes.clear(); selectedBounds={};
        if(index) for(auto id:selection.ids()) if(const auto* o=index->object(id)) {
            if(selectedBoxes.isEmpty()) selectedBounds=o->bounds;
            else selectedBounds=selectedBounds.united(o->bounds);
            selectedBoxes.append(o->bounds);
        }
        showSelection(allowDragPreparation);
    }
    void paint() {
        if(!overlay || !state.viewport) return;
        overlay->setGeometry(state.viewport->rect());
        overlay->outlines.clear();overlay->group={};
        if(index) {
            const auto transform=index->pdfToDisplay()*state.displayToWidget;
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
        overlay->background=dragBackground;overlay->foreground=dragForeground;
        overlay->imageRect=state.displayToWidget.mapRect(dragDisplayBounds);overlay->moving=drag!=Drag::None;
        overlay->dragging=pressed && drag==Drag::None && QLineF(press,current).length()>=3;
        overlay->crossing=current.x()<press.x();
        overlay->marquee=QRectF(press,current).normalized();overlay->raise();overlay->update();publish();
    }
    void replaceIndex(std::shared_ptr<SelectionIndex> next={}) {
        auto previous=std::move(index);index=std::move(next);
        // Reclaiming hundreds of thousands of detached CAD shapes can exceed
        // the UI budget, even though loading/editing already runs on workers.
        if(previous)(void)QtConcurrent::run([previous=std::move(previous)]() mutable {previous.reset();});
    }
    void reset() {
        ++generation; if(job) job->cancel=true;cancelPick();if(editJob)editJob->cancel=true;
        pendingEdit.reset();
        replaceIndex();selection.clear();selectedBoxes.clear();selectedBounds={};pressed=false;failed=false;gesturePending=false;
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
            dirtyDocuments.remove(id);editedDocuments.remove(id);signatureAcknowledged.remove(id);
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
        if(repaint && !busy())prepareDrag();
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
        if(!index || !active() || editJob) return;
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
    bool queueEdit(VectorEditRequest request,std::optional<SelectionViewState> target={}) {
        const auto source=target.value_or(state);
        const bool save=request.kind==VectorEditRequest::Kind::Save;
        const bool discard=request.kind==VectorEditRequest::Kind::Discard;
        if(!bindings.edit || source.path.isEmpty() || source.page<0 || closedDocuments.contains(source.documentId))return false;
        if(!source.editingAllowed && !discard)return false;
        if(editJob){
            // Selecting content starts an optional drag preview. A command the
            // user issues immediately afterwards must survive that background job.
            if(editJob->kind!=VectorEditRequest::Kind::PrepareDrag || pendingEdit
                || request.kind==VectorEditRequest::Kind::PrepareDrag)return false;
            editJob->cancel=true;
            pendingEdit=std::make_pair(std::move(request),source);
            return true;
        }
        if(!save && !discard && (!index || job || pickJob))return false;
        if(!active() && !save && !discard)return false;
        if(request.fallbackFont.isEmpty())request.fallbackFont=bindings.textFallbackFont;
        if((request.kind==VectorEditRequest::Kind::ReplaceText || request.kind==VectorEditRequest::Kind::AddText)
            && request.fallbackFont.isEmpty()){
            status->setText("Vietnamese text font is unavailable");return false;
        }
        if(signatureAcknowledged.contains(source.documentId))request.acknowledgeSignature=true;
        if(request.ids.isEmpty())request.ids=selection.ids().values();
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
        if(mutation){dirtyDocuments.insert(source.documentId,source);editedDocuments.insert(source.documentId);}
        editJob=std::make_shared<EditJob>();editJob->documentId=source.documentId;editJob->kind=request.kind;const auto work=editJob;const auto edit=bindings.edit;const auto serial=generation;
        host.setProperty("contentEditError",QString());status->setText(request.kind==VectorEditRequest::Kind::PrepareDrag?"Preparing drag preview…":save?"Saving PDF…":request.kind==VectorEditRequest::Kind::ReadText?"Reading text line…":"Editing content…");
        updateBusy();
        auto* watcher=new QFutureWatcher<VectorEditResult>(owner);
        QObject::connect(watcher,&QFutureWatcher<VectorEditResult>::finished,owner,[this,watcher,work,request,source,serial,mutation,wasDirty] {
            auto result=watcher->result();work->error=result.error;work->redactReport=result.redactReport;watcher->deleteLater();
            if(result.requiresSignatureWarning){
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
            if(editJob==work)editJob.reset();
            if(request.kind==VectorEditRequest::Kind::PrepareDrag && pendingEdit){
                auto pending=std::move(*pendingEdit);pendingEdit.reset();
                if(generation==serial && samePage(source,state) && queueEdit(std::move(pending.first),pending.second))return;
                updateBusy();refresh();return;
            }
            if(closedDocuments.contains(source.documentId)){updateBusy();refresh();return;}
            if(result.error.isEmpty() && !result.requiresSignatureWarning){
                if(result.dirty)dirtyDocuments.insert(source.documentId,source);else dirtyDocuments.remove(source.documentId);
                historyCounts.insert(source.documentId,{result.undoCount,result.redoCount});
                if(request.kind==VectorEditRequest::Kind::Save && (request.saveAs || request.saveCurrent)){
                    savedPaths.insert(source.documentId,request.output);
                    if(bindings.saved)bindings.saved(source,request.output);
                }
            } else if(mutation && !wasDirty)dirtyDocuments.remove(source.documentId);
            if(result.changed){
                editedDocuments.insert(source.documentId);
                if(bindings.contentChanged && !result.renderPages.isEmpty())bindings.contentChanged(source,result.renderPages,false);
            }
            if(request.kind==VectorEditRequest::Kind::Discard && result.error.isEmpty()){
                editedDocuments.remove(source.documentId);
                historyCounts.remove(source.documentId);
                if(bindings.contentChanged)bindings.contentChanged(source,{},true);
                if(samePage(source,state))reset();
                refresh();publish();return;
            }
            updateBusy();
            const bool current=generation==serial && samePage(source,state);
            if(current && request.kind==VectorEditRequest::Kind::ReadText && !work->cancel){
                if(!result.error.isEmpty()){
                    status->setText(result.error);host.setProperty("contentEditError",result.error);publish();
                }else if(result.hasTextObject && !request.ids.isEmpty())showReplaceTextDialog(request.ids,result);
                refresh();return;
            }
            if(current && !work->cancel){
                if(!result.error.isEmpty()){status->setText(result.error);host.setProperty("contentEditError",result.error);publish();return;}
                if(!result.clipboard.isEmpty()){
                    auto* mime=new QMimeData;mime->setData("application/x-torreader-vector-pdf",result.clipboard);mime->setData("application/pdf",result.clipboard);QApplication::clipboard()->setMimeData(mime);
                }
                if(result.index){replaceIndex(result.index);selection=std::move(result.selected);selectedBoxes=std::move(result.selectionBoxes);selectedBounds=result.selectionBounds;dragBackground={};dragForeground={};}
                if(!result.dragBackground.isNull() && source.displayToWidget==state.displayToWidget){dragBackground=result.dragBackground;dragForeground=result.dragForeground;dragDisplayBounds=result.dragDisplayBounds;showSelection();}
                else if(result.changed)showSelection();
                else showSelection();
                if(request.kind==VectorEditRequest::Kind::Save)status->setText("Saved: "+QFileInfo(request.output).fileName());
            }
            refresh();publish();
        });
        work->future=QtConcurrent::run([work,edit,source,request]{
            try{auto result=edit(source,request,work->cancel,work->progress);result.index=backgroundOwnedIndex(std::move(result.index));return result;}
            catch(const std::exception& e){VectorEditResult r;r.error=QString::fromUtf8(e.what());return r;}
            catch(...){VectorEditResult r;r.error="Content edit failed";return r;}
        });watcher->setFuture(work->future);return true;
    }
    void prepareDrag(){
        if(!active() || !bindings.edit || busy() || selection.ids().isEmpty() || !dragBackground.isNull())return;
        VectorEditRequest request;request.kind=VectorEditRequest::Kind::PrepareDrag;
        const double scale=std::sqrt(std::abs(state.displayToWidget.determinant()));
        if(scale<=0 || !index || !state.viewport)return;
        request.pixelsPerPoint=scale*state.viewport->devicePixelRatioF();
        request.dragDisplayBounds=index->pdfToDisplay().mapRect(selectedBounds).adjusted(-3/scale,-3/scale,3/scale,3/scale);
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
            if(drag==Drag::None && box.contains(point))drag=Drag::Move;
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
            if(selection.ids().size()<10000 && !pickJob) {selection.click(*index,b,tolerance,add,f);changed();}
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
            if(!guard || !guard->handlesDocument(id))return false;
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
    d->timer.setInterval(40);QObject::connect(&d->timer,&QTimer::timeout,this,[this]{d->refresh();});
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
            if(d->bindings.activate)d->bindings.activate();qApp->installEventFilter(this);d->timer.start();d->refresh();
        } else {
            if(d->firstUseHint)d->firstUseHint->hide();
            qApp->removeEventFilter(this);d->reset();d->state={};d->status->setText("Select PDF content");d->updateBusy();
            if(d->restoreStatusBarHidden && d->statusBar)d->statusBar->hide();d->restoreStatusBarHidden=false;
            d->refresh();
        }
    });
    QObject::connect(QApplication::clipboard(),&QClipboard::dataChanged,this,[this]{d->publish();});
    d->bar->installEventFilter(this);d->refreshIcons();d->layoutToolbar();
    d->timer.start();d->refresh();d->publish();
}
SelectionUi::~SelectionUi() {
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
bool SelectionUi::ready() const{return d->active() && bool(d->index) && !d->busy();}
bool SelectionUi::isBusy() const{return d->busy();}
bool SelectionUi::dragReady() const{return d->dragReady();}
bool SelectionUi::isDirty() const{return d->dirtyDocuments.contains(d->state.documentId);}
bool SelectionUi::saveCopyTo(const QString& path,SaveMode mode){VectorEditRequest request;request.kind=VectorEditRequest::Kind::Save;request.output=path;request.saveMode=mode;return d->queueEdit(request);}
bool SelectionUi::handlesDocument(quint64 id) const{return d->editedDocuments.contains(id) || (d->active() && d->currentView().documentId==id);}
bool SelectionUi::saveCurrent(){return d->saveCurrent();}
bool SelectionUi::saveAs(){return d->chooseSave();}
bool SelectionUi::saveAsTo(const QString& path,SaveMode mode){VectorEditRequest request;request.kind=VectorEditRequest::Kind::Save;request.output=path;request.saveMode=mode;request.saveAs=true;return d->queueEdit(request,d->currentView(d->state.page));}
bool SelectionUi::discardChanges(){VectorEditRequest request;request.kind=VectorEditRequest::Kind::Discard;return d->queueEdit(request);}
int SelectionUi::selectionCount() const{return int(d->selection.ids().size());}
bool SelectionUi::runAutomationWorkflow(const QJsonArray& steps,int timeoutMs,QJsonArray* results,QString* error) {
    auto fail=[&](const QString& message){if(error)*error=message;return false;};
    if(QThread::currentThread()!=thread())return fail("Edit workflow must run on the GUI thread");
    if(timeoutMs<1)return fail("Edit workflow timeout must be positive");
    if(steps.isEmpty())return fail("Edit workflow requires at least one step");
    QElapsedTimer elapsed;elapsed.start();
    auto pump=[&]{QCoreApplication::processEvents(QEventLoop::AllEvents,10);QThread::msleep(2);};
    auto waitFor=[&](const std::function<bool()>& predicate,const QString& operation){
        while(elapsed.elapsed()<timeoutMs && !predicate())pump();
        return predicate() || fail("Timed out waiting for "+operation);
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
            if(d->selection.ids().size()!=1)return fail(QStringLiteral("deleteSelected requires exactly one selected object"));
            const int before=d->index?d->index->size():0;
            VectorEditRequest request;request.kind=VectorEditRequest::Kind::Delete;
            request.ids=d->selection.ids().values();
            if(!d->queueEdit(request))return fail(QStringLiteral("Could not queue object deletion"));
            if(!waitFor([&]{return !d->busy();},QStringLiteral("object deletion")))return false;
            const QString operationError=d->host.property("contentEditError").toString();
            if(!operationError.isEmpty())return fail(operationError);
            if(!record(step,d->index && d->index->size()==before-1,
                       QStringLiteral("objectCountBefore=%1").arg(before)))
                return fail(QStringLiteral("Deleting one object did not reduce the page object count by one"));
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
            if(!waitFor([&]{return !d->busy();},op))return false;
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
            if(!saveCopyTo(path,SaveMode::NewFile))return fail(QStringLiteral("Could not queue Save As"));
            if(!waitFor([&]{return !d->busy();},QStringLiteral("Save As copy")))return false;
            const QString operationError=d->host.property("contentEditError").toString();
            if(!operationError.isEmpty())return fail(operationError);
            if(!QFileInfo::exists(path))return fail(QStringLiteral("Save As completed without creating the requested copy"));
            if(!record(step,true,path))return fail(QStringLiteral("Could not record saved copy"));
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
    if(!d->active() || watched!=d->state.viewport) return false;
    const auto type=event->type();
    if(type!=QEvent::MouseButtonPress && type!=QEvent::MouseButtonDblClick
        && type!=QEvent::MouseButtonRelease && type!=QEvent::MouseMove
        && type!=QEvent::KeyPress && type!=QEvent::ShortcutOverride && type!=QEvent::ContextMenu) return false;
    // Revalidate the document synchronously: a queued old-tab click must not use
    // the last timer tick's index or transform.
    d->refresh();
    if(!d->active() || watched!=d->state.viewport) return false;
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
        d->publish();d->contextMenu->popup(menu->globalPos());return true;
    }
    if(type==QEvent::KeyPress || type==QEvent::ShortcutOverride) {
        auto* key=static_cast<QKeyEvent*>(event);
        const bool selectAll=key->matches(QKeySequence::SelectAll);
        const bool escape=key->key()==Qt::Key_Escape;
        const bool redo=key->matches(QKeySequence::Redo) || (key->key()==Qt::Key_Z && key->modifiers()==(Qt::ControlModifier|Qt::ShiftModifier));
        const bool cut=key->matches(QKeySequence::Cut),copy=key->matches(QKeySequence::Copy),paste=key->matches(QKeySequence::Paste),undo=!redo && key->matches(QKeySequence::Undo),save=key->matches(QKeySequence::Save),saveAs=key->matches(QKeySequence::SaveAs);
        const bool remove=key->key()==Qt::Key_Delete || key->key()==Qt::Key_Backspace;
        const bool nudge=!d->selection.ids().isEmpty() && (key->key()==Qt::Key_Left || key->key()==Qt::Key_Right || key->key()==Qt::Key_Up || key->key()==Qt::Key_Down);
        if(!selectAll && !escape && (!d->bindings.edit || (!cut && !copy && !paste && !undo && !redo && !save && !saveAs && !remove && !nudge))) return false;
        event->accept();
        if(type==QEvent::KeyPress) {
            if(escape) setActive(false);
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
        if(d->editJob)return true;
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
                const auto id=d->index->hitTest(inverse.map(mouse->position()),tolerance,d->filter());
                const auto* object=d->index->object(id);
                if(object && object->type==ObjectType::Text){
                    d->selection.replace({id});d->changed(false);d->requestTextEdit({id});return true;
                }
            }
        }
        d->gesturePending=false;d->pressed=d->state.viewport && d->state.page>=0 && !d->failed;
        d->gestureTransform=d->state.displayToWidget;
        d->press=d->current=mouse->position();d->shift=mouse->modifiers().testFlag(Qt::ShiftModifier);d->beginDrag(d->press);d->paint();return true;
    }
    if(event->type()==QEvent::MouseMove && d->pressed) {d->current=static_cast<QMouseEvent*>(event)->position();d->updateDrag();d->paint();return true;}
    if(event->type()==QEvent::MouseButtonRelease && static_cast<QMouseEvent*>(event)->button()==Qt::LeftButton) {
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
