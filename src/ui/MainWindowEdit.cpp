#include "MainWindow.h"
#include "BrandTheme.h"
#include "ContinuousView.h"
#include "MarkupHitRoute.h"
#include "ConvertDialogs.h"
#include "edit/EditGate.h"
#include "edit/EditLicenseUi.h"
#include "edit/EditModuleHost.h"
#include "core/EditPhaseAudit.h"
#include "ui/SharpDirtyRegion.h"
#include <QFileInfo>
#include <QLibrary>
#include <QDateTime>
#include <QDebug>
#include <QFile>
#include <QAction>
#include <QToolBar>
#include <QLayout>
#include <QMenu>
#include <QToolButton>
#include "CommandRegistry.h"

// E6 step 2n: a stale page (markPageContentLive) asks the Edit UI for its bytes. The Edit UI answers only for the
// document it has active; otherwise done(empty) at once, so the renderer never waits forever.
void MainWindow::installPageBytesBuilder(quint64 serial, PdfRenderer* renderer) {
    if(!renderer)return;
    // E6 step 5: after lazy bytes are applied, the Continuous view must request its sharp image again. Without this
    // the zoomed page keeps the thumbnail: nothing invalidates the view when the deferred bytes arrive.
    connect(renderer,&PdfRenderer::pageContentApplied,this,[this,serial](int page){
        DocTab* tab=nullptr;for(auto* candidate:m_openDocs)if(candidate && candidate->serial==serial){tab=candidate;break;}
        if(!tab || tab!=currentTab() || !m_fastMode || !m_continuousView || !m_continuousView->isVisible())return;
        if(m_continuousView->document()!=tab->doc.get())return;
        m_continuousView->invalidatePage(page);
        m_continuousView->datLaiLenhVeTrang(page);
    });
    renderer->setPageContentBuilderAsync([this,serial](int page,std::function<void(QByteArray)> done){
        using RequestPageBytes=bool(*)(QObject*,quint64,int,std::function<void(QByteArray)>);
        QLibrary module(QDir(QCoreApplication::applicationDirPath()).filePath(QStringLiteral("tr_edit_module")));
        module.setLoadHints(QLibrary::ResolveAllSymbolsHint|QLibrary::PreventUnloadHint);
        const auto request=reinterpret_cast<RequestPageBytes>(module.resolve("tr_edit_request_page_bytes"));
        auto* controller=findChild<QObject*>(QStringLiteral("contentEditController"),Qt::FindDirectChildrenOnly);
        if(!request || !controller){done(QByteArray());return;}
        request(controller,serial,page,std::move(done));
    });
}

void MainWindow::setupContentEditing() {
    using namespace tr::edit;
    installProLicenseAction(*this,[this]{setupContentEditing();});
    if(findChild<QObject*>("contentEditController"))return;
    if(!EditGate::enabled()) return;
    SelectionUiBindings bindings;
    bindings.mainToolbar=findChild<QToolBar*>(QStringLiteral("mainActionToolbar"));
    if(bindings.mainToolbar) {
        // The shared toolbar QSS padding also becomes a vertical layout margin.
        // Reserve the same 38 px button target inside the actual 42 px row.
        bindings.mainToolbar->setStyleSheet(QStringLiteral("QToolBar#mainActionToolbar { padding:0px; }"));
        if(auto* layout=bindings.mainToolbar->layout())layout->setContentsMargins(1,1,1,1);
    }
    bindings.editMenu=findChild<QMenu*>(QStringLiteral("mainEditMenu"));
    // dropContinuous=false: duong va Continuous se tu quyet (patch bbox hoac invalidate sau khi ghi noi dung).
    const auto preparePage=[this](DocTab* tab,int page,bool dropContinuous=true,bool keepSharp=false){
        tr::editphase::Scope phase("prepare-page",tab?tab->serial:0,0,page);
        if(!tab || !tab->renderer || page<0 || tab->renderer->isContentEditingPage(page))return;
        tab->renderer->setContentEditingPage(page);
        tab->forceRasterPages.insert(page);tab->vecLayers.remove(page);
        tab->vecGen->fetch_add(1);tab->torvecDirty.insert(page);
        if(tab->view && tab->view->currentPage()==page){
            tab->view->setVectorLayer({});if(!keepSharp)tab->view->invalidateSharp();tab->view->invalidateTiles();
        }
        // BETA-109: lan sua dau tien cua trang KHONG duoc xoa anh net Continuous truoc khi vá (xem contentChanged).
        if(dropContinuous && m_continuousView && m_continuousView->document()==tab->doc.get())
            m_continuousView->invalidatePage(page);
        if(tab==currentTab() && m_fastMode && m_continuousView && m_continuousView->isVisible()){
            m_continuousView->datLaiLenhVeTrang(page);
        }else if(tab->view && tab->view->currentPage()==page)
            tab->renderer->requestPage(page,tab->view->zoom()*tab->view->devicePixelRatioF());
    };
    bindings.toolbarIcon=[](const QString& name){return BrandTheme::icon(name);};
    QFile textFont(QStringLiteral(":/brand/fonts/BeVietnamPro-400.ttf"));
    if(textFont.open(QIODevice::ReadOnly))bindings.textFallbackFont=textFont.readAll();
    bindings.current=[this,preparePage](int preferredPage) {
        SelectionViewState state;
        auto* tab=currentTab();
        if(!tab || !tab->doc || !tab->doc->isOpen() || tab->pageReorderBusy) return state;
        state.documentId=tab->serial;
        state.documentLifetime=tab->view;
        state.path=tab->doc->filePath();
        state.savePath=tab->originalPath;
        state.password=QByteArray(tab->doc->password());
        state.editingAllowed=tab->doc->contentEditingAllowed();
        state.revision=quint64(reinterpret_cast<quintptr>(tab->doc->raw()));
        if(m_fastMode && m_continuousView && m_continuousView->isVisible()) {
            state.viewport=m_continuousView->viewport();state.page=m_continuousView->currentPage();
            if(m_continuousView->contentEditPageVisible(preferredPage)) state.page=preferredPage;
            state.displayToWidget=m_continuousView->contentEditTransform(state.page);
            state.toolCompatible=m_continuousView->tool()==PdfGpuView::ViewTool::Pan;
        } else if(tab->view && tab->view->isVisible()) {
            state.viewport=tab->view;state.page=tab->view->currentPage();
            const auto origin=tab->view->pdfToWidget({0,0});const double zoom=tab->view->zoom();
            state.displayToWidget=QTransform(zoom,0,0,zoom,origin.x(),origin.y());
            state.toolCompatible=tab->view->tool()==PdfGpuView::ViewTool::Pan;
        }
        if(property("contentEditActive").toBool())preparePage(tab,state.page);
        return state;
    };
    bindings.pageAt=[this](const QPoint& point) {
        if(m_fastMode && m_continuousView && m_continuousView->isVisible()) {
            int page=-1;QPointF display;
            return m_continuousView->contentEditPosition(point,&page,&display)?page:-1;
        }
        auto* tab=currentTab();
        return tab && tab->view?tab->view->currentPage():-1;
    };
    // Comments/markup stay selectable under Edit: a press on a markup hit with no
    // nearer PDF content is handed back to the viewer. Continuous fast mode (the
    // default) uses the same page-space hit test as the paged view (O5, 14/12).
    bindings.markupAt=[this](const QPoint& point) {
        // Toa do contentEditPosition chi dung khi Continuous dang hien: xet co hien, khong xet
        // m_fastMode (neu khong, Continuous hien o che do khac se roi nhanh sang toa do paged).
        if(MarkupHitRoute::usesContinuousPageSpace(m_continuousView && m_continuousView->isVisible())) {
            int page=-1;QPointF display;
            if(!m_continuousView->contentEditPosition(point,&page,&display)) return false;
            return markupHitAt(currentTab(),page,display);
        }
        auto* tab=currentTab();
        if(!tab || !tab->view || tab->view->currentPage()<0) return false;
        return markupHitAt(tab,tab->view->currentPage(),tab->view->widgetToPdf(QPointF(point)));
    };
    bindings.activate=[this,preparePage] {
        tr::editphase::Scope phase("activate");
        if(m_handAct) m_handAct->trigger();
        if(auto* tab=currentTab(); tab && tab->view) {tab->view->clearTextSelection();tab->view->clearSelectedAnnot();}
        if(m_continuousView) {m_continuousView->clearSelectionRects();m_continuousView->clearSelectedAnnot();}
        if(auto* tab=currentTab())preparePage(tab,m_fastMode && m_continuousView && m_continuousView->isVisible()?m_continuousView->currentPage():tab->currentPage);
    };
    bindings.contentChanged=[this,preparePage](const SelectionViewState& source,const QHash<int,QByteArray>& pages,bool discard,const QVector<QRectF>& removedBoundsPt,const EditDirtyPatch& dirty){
        tr::editphase::Scope contentPhase("window-content-changed",source.documentId,source.revision,source.page,0);
        DocTab* tab=nullptr;for(auto* candidate:m_openDocs)if(candidate && candidate->serial==source.documentId){tab=candidate;break;}
        if(!tab || !tab->renderer || !tab->doc || tab->doc->filePath()!=source.path)return;
        auto changed=discard?tab->renderer->editedPages():pages.keys();
        // E6 step 2r: a live edit (Properties) ships only its dirty patch; that page still needs handling.
        if(!discard && dirty.page>=0 && !dirty.image.isNull() && !changed.contains(dirty.page))changed.append(dirty.page);
        for(int page:changed){
            // E6 step 2r: no bytes for this page ⇒ the sharp patch is the display; bytes are built lazily.
            const bool liveOnly=!discard && !pages.contains(page);
            // BETA-89: Delete tren trang dang xem co anh net phu vung bbox ⇒ chi ve lai vung bbox
            // va dan vao anh net (giu anh net). Con lai van theo duong cu.
            QRect patch;
            if(!discard && !removedBoundsPt.isEmpty() && tab->view && tab->view->currentPage()==page){
                const QSizeF pt=tab->view->pageSizePt();const double z=tab->view->zoom();
                const QSize pagePx(qRound(pt.width()*z),qRound(pt.height()*z));
                for(const auto& b:removedBoundsPt){
                    const QRect r=tr::ui::pdfBoundsToPixels(b,pt.height(),z,pagePx);
                    if(!r.isEmpty())patch=patch.isNull()?r:patch.united(r);
                }
                if(!patch.isNull() && !tab->view->sharpCovers(page,patch))patch=QRect();
            }
            // BETA-128 step 1 (UI): Delete's dirty rectangle was rendered by the edit worker from the live
            // page at this view's zoom. Paste it into the sharp image; the renderer is not asked to re-render it.
            const bool dirtyApplied=!discard && dirty.page==page && !dirty.image.isNull() && tab->view
                && tab->view->currentPage()==page && qAbs(dirty.zoom-tab->view->zoom())<1e-6
                && tab->view->sharpCovers(page,dirty.px);
            if(dirtyApplied)patch=dirty.px;
            // BETA-109: Continuous se vá bbox (hoac tu invalidate neu khong vá duoc) ⇒ khong de preparePage xoa anh net truoc.
            const bool continuousPatch=!discard && !removedBoundsPt.isEmpty() && changed.size()==1 && m_fastMode
                && m_continuousView && m_continuousView->isVisible() && tab==currentTab()
                && m_continuousView->document()==tab->doc.get();
            preparePage(tab,page,!continuousPatch,dirtyApplied);
            if(liveOnly){
                tab->renderer->markPageContentLive(page);
            }else{
                tab->renderer->setPageContent(page,discard?QByteArray():pages.value(page));
                // DE renderer-bytes contract step 2: bytes applied synchronously here, so acknowledge the
                // revision just set. An async byte job will acknowledge the revision it was built for.
                tab->renderer->acknowledgeContentBytes(page,tab->renderer->contentRevision(page));
            }
            tab->vecLayers.remove(page);tab->forceRasterPages.insert(page);tab->torvecDirty.insert(page);
            tab->vecGen->fetch_add(1);
            if(tab->view && tab->view->currentPage()==page){
                tab->view->setVectorLayer({});
                // BETA-90: nhanh patch KHONG goi invalidateTiles(): tile khong duoc ve, nhung
                // scheduleTiles() se yeu cau render ca khung nhin va setRegion thay ca anh net.
                if(patch.isNull()){tab->view->invalidateSharp();tab->view->invalidateTiles();}
                else if(dirtyApplied){
                    tab->view->applySharpPatch(page,tab->view->zoom(),patch,dirty.image);
                }
                else{
                    tab->view->expectSharpPatch(patch);
                    tab->renderer->requestRegion(page,tab->view->zoom(),patch);
                }
            }
            // Continuous keeps its page/sharp caches across Single mode. Drop
            // the old revision even while hidden; otherwise returning to it
            // can show the pixels from before an edit/Undo in Single mode.
            // BETA-95: Delete o Continuous (mac dinh) dang xem: giu anh net + anh trang, chi ve lai
            // bbox vua xoa roi dan vao anh net. Khong vuot duoc (khong co anh net) thi moi ha xuong.
            if(m_continuousView && m_continuousView->document()==tab->doc.get()) {
                bool contPatched=false;
                // BETA-128 (DE muc 1): uu tien dan vung ban da ve san tu trang song (khong byte, khong parse lai).
                if(!discard && dirty.page==page && !dirty.image.isNull() && m_continuousView->isVisible())
                    contPatched=m_continuousView->applyDirtyPatch(page,dirty.zoom,dirty.px,dirty.image);
                if(!contPatched && !discard && changed.size()==1 && !removedBoundsPt.isEmpty() && m_fastMode && m_continuousView->isVisible() && tab==currentTab())
                    contPatched=m_continuousView->patchPageBounds(page,removedBoundsPt);
                if(!contPatched)m_continuousView->invalidatePage(page);
            }
            if(tab==currentTab() && m_fastMode && m_continuousView && m_continuousView->isVisible()){
                m_continuousView->datLaiLenhVeTrang(page);m_continuousView->viewport()->update();
            }else if(tab==currentTab() && tab->view && tab->view->currentPage()==page)
                tab->renderer->requestPage(page,tab->view->zoom()*tab->view->devicePixelRatioF());
        }
    };
    bindings.saved=[this](const SelectionViewState& source,const QString& path){
        for(auto* tab:m_openDocs)if(tab && tab->serial==source.documentId){
            tab->originalPath=path;tab->dirty=false;updateTabDirty(tab);break;
        }
    };
    bindings.registerCloseGuard=[this](std::function<bool(quint64)> guard){m_contentEditCloseGuard=std::move(guard);};
    bindings.registerSaveHandler=[this](std::function<bool(quint64,bool)> handler){m_contentEditSaveHandler=std::move(handler);};
    bindings.registerRedactHandler=[this](std::function<bool(quint64)> handler){m_contentEditRedactHandler=std::move(handler);};
    bindings.redactDialog=[this](const RedactUiSession& session){
        RedactDialog dialog(session.previewPath,this,session.savePath,session.applyAndSave);
        dialog.exec();
    };
    bindings.activateDocument=[this](quint64 id){for(auto* tab:m_openDocs)if(tab && tab->serial==id){m_docTabs->setCurrentWidget(tab->view);break;}};
    QString error;
    const SelectionLibraryHooks library{&PdfDocument::libAddRef,&PdfDocument::libRelease,
                                        &PdfDocument::pdfiumGlobalMutex(),
                                        &PdfDocument::editUrgentBegin,&PdfDocument::editUrgentEnd};
    if(!installSelectionModule(*this,std::move(bindings),true,library,&error))
        qWarning().noquote()<<"[edit]"<<error;
    if(auto* entry=findChild<QAction*>("contentEditEntry")) {
        TrCmd::bindAction(entry,"edit.pdfcontent","toolbar, menu");
        if(auto* toolbar=findChild<QToolBar*>(QStringLiteral("mainActionToolbar")))
            if(auto* button=qobject_cast<QToolButton*>(toolbar->widgetForAction(entry)))
                button->setObjectName(QStringLiteral("contentEditEntryButton"));
    }
    for(const auto* name:{"contentEditEntry","contentEditUndo","contentEditRedo"})
        if(auto* action=findChild<QAction*>(name))connect(action,&QAction::changed,this,[this]{updateUndoActions();});
}
