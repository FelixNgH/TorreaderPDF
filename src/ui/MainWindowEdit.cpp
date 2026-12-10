#include "MainWindow.h"
#include "BrandTheme.h"
#include "ContinuousView.h"
#include "ConvertDialogs.h"
#include "edit/EditGate.h"
#include "edit/EditLicenseUi.h"
#include "edit/EditModuleHost.h"
#include "core/EditPhaseAudit.h"
#include <QFileInfo>
#include <QDateTime>
#include <QDebug>
#include <QFile>
#include <QAction>
#include <QToolBar>
#include <QLayout>
#include <QMenu>
#include <QToolButton>
#include "CommandRegistry.h"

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
    const auto preparePage=[this](DocTab* tab,int page){
        tr::editphase::Scope phase("prepare-page",tab?tab->serial:0,0,page);
        if(!tab || !tab->renderer || page<0 || tab->renderer->isContentEditingPage(page))return;
        tab->renderer->setContentEditingPage(page);
        tab->forceRasterPages.insert(page);tab->vecLayers.remove(page);
        tab->vecGen->fetch_add(1);tab->torvecDirty.insert(page);
        if(tab->view && tab->view->currentPage()==page){
            tab->view->setVectorLayer({});tab->view->invalidateSharp();tab->view->invalidateTiles();
        }
        if(m_continuousView && m_continuousView->document()==tab->doc.get())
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
    bindings.activate=[this,preparePage] {
        tr::editphase::Scope phase("activate");
        if(m_handAct) m_handAct->trigger();
        if(auto* tab=currentTab(); tab && tab->view) {tab->view->clearTextSelection();tab->view->clearSelectedAnnot();}
        if(m_continuousView) {m_continuousView->clearSelectionRects();m_continuousView->clearSelectedAnnot();}
        if(auto* tab=currentTab())preparePage(tab,m_fastMode && m_continuousView && m_continuousView->isVisible()?m_continuousView->currentPage():tab->currentPage);
    };
    bindings.contentChanged=[this,preparePage](const SelectionViewState& source,const QHash<int,QByteArray>& pages,bool discard){
        DocTab* tab=nullptr;for(auto* candidate:m_openDocs)if(candidate && candidate->serial==source.documentId){tab=candidate;break;}
        if(!tab || !tab->renderer || !tab->doc || tab->doc->filePath()!=source.path)return;
        const auto changed=discard?tab->renderer->editedPages():pages.keys();
        for(int page:changed){
            preparePage(tab,page);
            tab->renderer->setPageContent(page,discard?QByteArray():pages.value(page));
            tab->vecLayers.remove(page);tab->forceRasterPages.insert(page);tab->torvecDirty.insert(page);
            tab->vecGen->fetch_add(1);
            if(tab->view && tab->view->currentPage()==page){
                tab->view->setVectorLayer({});tab->view->invalidateSharp();tab->view->invalidateTiles();
            }
            // Continuous keeps its page/sharp caches across Single mode. Drop
            // the old revision even while hidden; otherwise returning to it
            // can show the pixels from before an edit/Undo in Single mode.
            if(m_continuousView && m_continuousView->document()==tab->doc.get())
                m_continuousView->invalidatePage(page);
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
                                        &PdfDocument::pdfiumGlobalMutex()};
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
