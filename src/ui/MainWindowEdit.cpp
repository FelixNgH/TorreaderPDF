#include "MainWindow.h"
#include "BrandTheme.h"
#include "ContinuousView.h"
#include "ThumbnailPanel.h"
#include "MarkupHitRoute.h"
#include "ConvertDialogs.h"
#include "edit/EditGate.h"
#include "edit/EditLicenseUi.h"
#include "edit/EditModuleHost.h"
#include "core/EditPhaseAudit.h"
#include "core/PageCache.h"
#include "ui/SharpDirtyRegion.h"
#include <QFileInfo>
#include <QLibrary>
#include <QDateTime>
#include <QTimer>
#include "core/ExtFeatures.h"
#include "edit/EditRoutes.h"
#include <QDebug>
#include <QFile>
#include <QDir>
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
        if(property("contentEditActive").toBool()){
            // E6 (DE 15/12 07h40, muc 1): trang dang sua duoc pin de LRU khong duoi trang holder giua phien sua
            // (kMaxPinned=3: chuyen trang xa se bo pin trang sua). Pin lai chi chuyen trang len MRU.
            if(state.page>=0 && tab->doc->pageCount()>state.page)PageCache::pin(tab->doc->raw(),state.page);
            // E6 (DE 15/12 16h15): trang lân cận cũng ghim, để luồng thumbnail không nạp lại
            // (FPDF_LoadPage 191 ms giữ s_pdfiumMutex) ngay trong lần sửa thuộc tính.
            if(state.page-1>=0)PageCache::pin(tab->doc->raw(),state.page-1);
            if(state.page+1<tab->doc->pageCount())PageCache::pin(tab->doc->raw(),state.page+1);
            preparePage(tab,state.page);
        }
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
    // DE 15/12 18h10 (muc 2-3): sau khi dan dirty patch, KHONG yeu cau render ca trang ngay va KHONG
    // dat bytes/vector tren luong UI moi lan sua. Gom vao mot lan hen 600 ms (debounce, khoi dong lai moi lan sua).
    struct DeferredPage{bool bytes=false;QByteArray data;};
    auto deferredPages=std::make_shared<QMap<QPair<quint64,int>,DeferredPage>>();
    auto deferredTimer=new QTimer(this);
    deferredTimer->setSingleShot(true);
    deferredTimer->setInterval(600);
    connect(deferredTimer,&QTimer::timeout,this,[this,deferredPages]{
        const auto items=*deferredPages;
        deferredPages->clear();
        for(auto it=items.cbegin();it!=items.cend();++it){
            const quint64 serial=it.key().first;const int page=it.key().second;
            DocTab* tab=nullptr;for(auto* candidate:m_openDocs)if(candidate && candidate->serial==serial){tab=candidate;break;}
            if(!tab || !tab->renderer || !tab->doc)continue;
            if(it->bytes){
                tab->renderer->setPageContent(page,it->data);
                tab->renderer->acknowledgeContentBytes(page,tab->renderer->contentRevision(page));
                tab->vecLayers.remove(page);tab->forceRasterPages.insert(page);tab->torvecDirty.insert(page);
                tab->vecGen->fetch_add(1);
                if(tab->view && tab->view->currentPage()==page)tab->view->setVectorLayer({});
            }
            if(tab==currentTab() && m_fastMode && m_continuousView && m_continuousView->isVisible()){
                m_continuousView->datLaiLenhVeTrang(page);m_continuousView->viewport()->update();
            }else if(tab==currentTab() && tab->view && tab->view->currentPage()==page)
                tab->renderer->requestPage(page,tab->view->zoom()*tab->view->devicePixelRatioF());
        }
    });
    // T12 (DE 19/12 muc 5): muc undo MOI HON la chu thich => Ctrl+Z khong bi Edit nuot (doUndo hoan tac chu thich).
    bindings.undoGoesToMarkup=[this](const SelectionViewState& source)->bool{
        for(auto* tab:m_openDocs)if(tab && tab->serial==source.documentId){
            auto* undo=findChild<QAction*>("contentEditUndo");
            const unsigned long long markupSeq=tr::edit::markupTopUndoSeq<MarkupUndoEntry>(tab->undoStack);
            const unsigned long long contentSeq=tab->contentSeqs.undoTop();
            return markupSeq>0 && tr::edit::decideUndoTimeline(true,undo && undo->isEnabled(),contentSeq,markupSeq)==tr::edit::UndoRoute::Markup;
        }
        return false;
    };
    // T12 (DE 18/12): lich su noi dung theo dong thoi gian chung (seq cap tu markupUndoNextSeq).
    bindings.historyStep=[this](const SelectionViewState& source,int step){
        for(auto* tab:m_openDocs)if(tab && tab->serial==source.documentId){
            switch(step){
            case 0: tab->contentSeqs.recordNew(markupUndoNextSeq());break;
            case 1: tab->contentSeqs.recordUndo();break;
            case 2: tab->contentSeqs.recordRedo();break;
            default: tab->contentSeqs.clear();break;
            }
            break;
        }
    };
    bindings.contentChanged=[this,preparePage,deferredPages,deferredTimer](const SelectionViewState& source,const QHash<int,QByteArray>& pages,bool discard,const QVector<QRectF>& removedBoundsPt,const EditDirtyPatch& dirty){
        tr::editphase::Scope contentPhase("window-content-changed",source.documentId,source.revision,source.page,0);
        DocTab* tab=nullptr;for(auto* candidate:m_openDocs)if(candidate && candidate->serial==source.documentId){tab=candidate;break;}
        if(!tab || !tab->renderer || !tab->doc || tab->doc->filePath()!=source.path)return;
        auto changed=discard?tab->renderer->editedPages():pages.keys();
        // E6 step 2r: a live edit (Properties) ships only its dirty patch; that page still needs handling.
        if(!discard && dirty.page>=0 && !dirty.image.isNull() && !changed.contains(dirty.page))changed.append(dirty.page);
        // T11 (GOP 18/12 muc 1): trang noi dung da doi ⇒ thumbnail cu khong con dung; bo va xep lai ve.
        if(tab==currentTab() && m_thumbPanel)
            for(int page:changed)m_thumbPanel->invalidatePage(page);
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
            // DE 15/12 18h10 (muc 3): khi dan dirty patch, bytes + vector cua trang dời vao lan hen (deferredTimer).
            const bool deferBytes=dirtyApplied && !liveOnly;
            if(!deferBytes){
                auto pendingIt=deferredPages->find({source.documentId,page});
                if(pendingIt!=deferredPages->end())pendingIt->bytes=false;   // bytes moi nhat da ap ngay ben duoi
            }
            if(liveOnly){
                tab->renderer->markPageContentLive(page);
            }else if(!deferBytes){
                tab->renderer->setPageContent(page,discard?QByteArray():pages.value(page));
                // DE renderer-bytes contract step 2: bytes applied synchronously here, so acknowledge the
                // revision just set. An async byte job will acknowledge the revision it was built for.
                tab->renderer->acknowledgeContentBytes(page,tab->renderer->contentRevision(page));
            }
            if(!deferBytes){
                tab->vecLayers.remove(page);tab->forceRasterPages.insert(page);tab->torvecDirty.insert(page);
                tab->vecGen->fetch_add(1);
            }
            if(tab->view && tab->view->currentPage()==page){
                if(!deferBytes)tab->view->setVectorLayer({});
                // BETA-90: nhanh patch KHONG goi invalidateTiles(): tile khong duoc ve, nhung
                // scheduleTiles() se yeu cau render ca khung nhin va setRegion thay ca anh net.
                if(patch.isNull()){tab->view->invalidateSharp();tab->view->invalidateTiles();}
                else if(dirtyApplied){
                    tr::editphase::Scope applyPhase("view-apply-sharp-patch",source.documentId,source.revision,source.page,0);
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
            bool contPatched=false;
            if(m_continuousView && m_continuousView->document()==tab->doc.get()) {
                // BETA-128 (DE muc 1): uu tien dan vung ban da ve san tu trang song (khong byte, khong parse lai).
                if(!discard && dirty.page==page && !dirty.image.isNull() && m_continuousView->isVisible())
                    contPatched=m_continuousView->applyDirtyPatch(page,dirty.zoom,dirty.px,dirty.image);
                if(!contPatched && !discard && changed.size()==1 && !removedBoundsPt.isEmpty() && m_fastMode && m_continuousView->isVisible() && tab==currentTab())
                    contPatched=m_continuousView->patchPageBounds(page,removedBoundsPt);
                if(!contPatched)m_continuousView->invalidatePage(page);
            }
            // DE 15/12 18h10 (muc 2): da dan patch ⇒ khong render ca trang ngay; hen 1 lan render net lai (debounce).
            if(dirtyApplied || contPatched){
                auto& entry=(*deferredPages)[{source.documentId,page}];
                if(deferBytes){entry.bytes=true;entry.data=pages.value(page);}
                deferredTimer->start();
                continue;
            }
            if(tab==currentTab() && m_fastMode && m_continuousView && m_continuousView->isVisible()) {
                m_continuousView->datLaiLenhVeTrang(page);m_continuousView->viewport()->update();
            }else if(tab==currentTab() && tab->view && tab->view->currentPage()==page)
                tab->renderer->requestPage(page,tab->view->zoom()*tab->view->devicePixelRatioF());
        }
    };
    bindings.saved=[this](const SelectionViewState& source,const QString& path){
        for(auto* tab:m_openDocs)if(tab && tab->serial==source.documentId){
            // T1 (DE 18/12): luong Edit ghi snapshot noi dung, KHONG ghi chu thich (MainWindow::saveFile).
            // Con chu thich/ghi chu chua luu thi KHONG xoa dirty, de nguoi dung khong tin la da luu du.
            // Gop that (chu thich + noi dung cung luc) con mo: xem docs/khung/YEU_CAU_T1.md.
            tab->originalPath=path;
            tab->contentWrittenStale=true;   // T1: t->doc con ban cu; chu thich KHONG duoc ghi tu doc nay
            if(!tab->dirty){updateTabDirty(tab);}
            else{
                tab->annotPendingAfterSave=true;   // T1b (lối 2): cho nap lai tep roi moi ghi chu thich
                // T1 (CEO 20h00 gop): chu thich dirty van con sau khi noi dung da ghi xong. Ghi lai tu doc cu
                // se de noi dung Edit (contentWrittenStale) ⇒ KHONG tu chay saveFile; bao nguoi dung.
                updateTabDirty(tab);
                // T1b bước 2 (DE 19/12): flush chú thích của tài liệu cũ (còn trong bộ nhớ) ra tệp tạm,
                // rồi thay /Annots của tệp nội dung vừa ghi bằng bản đó (QPDF), nạp lại tab.
                // Lỗi bất kỳ ⇒ tệp nội dung giữ nguyên, chú thích còn trong bộ nhớ, báo người dùng như cũ.
                bool grafted=false;
                if(tab->annotMgr && tab->doc && tab->doc->isOpen()){
                    const QString flushTmp=QDir::temp().filePath(QFileInfo(path).completeBaseName()+QStringLiteral("_t1b_annots.tortmp"));
                    for(int pg:tab->pagesNeedGenerate)tab->annotMgr->generateContentForPage(pg);
                    tab->pagesNeedGenerate.clear();
                    tab->annotMgr->setDocument(tab->doc->raw(),flushTmp);
                    const bool wrote=tab->annotMgr->saveDocumentWrite() && QFileInfo(flushTmp).size()>0;
                    tab->annotMgr->setDocument(tab->doc->raw(),tab->doc->filePath());
                    QString graftErr;
                    if(wrote && AnnotationManager::replaceAllAnnots(path,flushTmp,&graftErr))grafted=true;
                    else qWarning().noquote()<<"[T1b] ghi lai chu thich that bai:"<<graftErr<<tab->annotMgr->userError();
                    QFile::remove(flushTmp);
                }
                if(grafted){
                    tab->annotPendingAfterSave=false;
                    loadTabFileNow(tab,path,false,-1,nullptr,false,nullptr);   // nap lai tep: contentWrittenStale ve false
                    tab->dirty=false;
                    updateTabDirty(tab);
                    showToast(QStringLiteral("Đã lưu nội dung và chú thích."), 2500);
                }else{
                    // T1: KHÔNG gợi ý mở lại tệp — nạp lại tab làm mất chú thích chưa lưu (YEU_CAU_T1.md).
                    showToast(QStringLiteral("Nội dung đã lưu. Chú thích chưa lưu (tránh ghi đè nội dung). Đừng đóng hoặc mở lại tệp lúc này: chú thích chưa lưu sẽ mất."), 5000);
                }
            }
            break;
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
