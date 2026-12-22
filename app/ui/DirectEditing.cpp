#include "Editor.h"
#include "NumberBox.h"
#include <QMenu>
#include <QInputDialog>
#include <QSignalBlocker>
#include <QDockWidget>
#include <algorithm>
namespace cut {
void Editor::clearRangeSelection(){
    history_.project.range.reset();activeSavedRange_={};timeline_->setRangeLine({});
    // Re-read clip selection as well as clearing time selection; never retain an old clip target.
    changeRangeTarget();syncTrack();timeline_->viewport()->update();
}
void Editor::pickRange(Range span,bool persist){
    try{require(history_.project.rangeIssue(span,rangeTarget_).isEmpty(),history_.project.rangeIssue(span,rangeTarget_));
        if(rangeTarget_.scope!=RangeScope::Clip)timeline_->setSelected({});
        if(persist){const auto found=std::find_if(history_.project.savedRanges.begin(),history_.project.savedRanges.end(),[&](const auto& r){return r.span==span&&r.target.sameTargets(rangeTarget_);});
            if(found!=history_.project.savedRanges.end()){activateSavedRange(found->id);return;}
            SavedRangeId id;command([&](auto& p){p.selectRange(span,rangeTarget_);id=p.saveRange(rangeTarget_,QString("范围 %1").arg(p.savedRanges.size()+1));});if(!id.isNull())activateSavedRange(id);
        }else{history_.project.selectRange(span,rangeTarget_);activeSavedRange_={};timeline_->setRangeLine({});syncSelectionControls();timeline_->viewport()->update();}
    }catch(const std::exception& e){report(QString::fromUtf8(e.what()));}
}
void Editor::connectDirectEditing(){
    connect(timeline_,&Timeline::selectionCleared,this,&Editor::clearRangeSelection);
    connect(timeline_,&Timeline::markerSplitRequested,this,&Editor::splitAtMarker);
    connect(timeline_,&Timeline::rangeCreated,this,[this](int start,int end){pickRange({{start},{end}},true);});
    connect(timeline_,&Timeline::rangeLinePicked,this,&Editor::activateSavedRange);
    connect(timeline_,&Timeline::rangeLineChanged,this,[this](QUuid id,int start,int end){command([&](auto& p){const auto target=p.savedRange(id).target;p.selectRange({{start},{end}},target);p.updateRange(id,target);});activateSavedRange(id);});
    connect(timeline_,&Timeline::rangeMenu,this,&Editor::showRangeMenu);connect(timeline_,&Timeline::markerMenu,this,&Editor::showMarkerMenu);connect(timeline_,&Timeline::clipMenu,this,&Editor::showClipMenu);
    connect(timeline_,&Timeline::trackMenu,this,&Editor::showTrackMenu);
    connect(timeline_,&Timeline::trackReordered,this,[this](int t,int before){command([&](auto& p){p.reorderTrack(Track(t),before);});});
    connect(timeline_,&Timeline::trackChanged,this,[this](int t,bool mute,bool solo,bool locked,double gain){command([&](auto& p){auto& state=p.tracks[t];state.muted=mute;state.solo=solo;state.locked=locked;state.gain=gain;});});
    connect(timeline_,&Timeline::trackSelected,this,[this](int t){const bool clip=scope_->currentIndex()==0;timeline_->setSelected({});history_.project.range.reset();activeSavedRange_={};timeline_->setRangeLine({});
        {QSignalBlocker a(target_),b(scope_);target_->setCurrentIndex(target_->findData(t));scope_->setCurrentIndex(1);}if(clip)effectTracks_={Track(t)};timeline_->setCurrentTrack(t);changeRangeTarget();syncTrack();});
}
void Editor::showExport(std::optional<Range> span){
    if(closing_)return;
    if(export_.running()){exportDialog_->show();exportDialog_->raise();return;}
    try{
        require(history_.project.length().value>0,"时间线为空。");
        exportDialog_->setWindowTitle("导出节目");
        exportStart_->setEnabled(true);
        exportRange_=span?span:history_.project.range;
        if(exportRange_)require(exportRange_->valid()&&exportRange_->end<=history_.project.length(),"导出范围超出当前节目。");
        rangeExport_->setEnabled(exportRange_.has_value());rangeExport_->setChecked(span.has_value());
        exportSummary_->setText(span?QString("节目范围 [%1, %2) 帧 · 全部活动轨道").arg(span->start.value).arg(span->end.value):"全序列 · 全部活动轨道");exportNotice_->clear();progress_->setValue(0);exportDialog_->show();exportDialog_->raise();
    }catch(const std::exception& e){report(QString::fromUtf8(e.what()));}
}
namespace {
QMenu* context(QWidget* parent){auto* menu=new QMenu(parent);menu->setObjectName("timelineContext");QObject::connect(menu,&QMenu::aboutToHide,menu,&QObject::deleteLater);return menu;}
}
void Editor::showRangeMenu(QUuid id,int start,int end,QPoint at){
    const Range span{{start},{end}};const auto target=rangeTarget_;auto* menu=context(this);
    const bool valid=history_.project.rangeIssue(span,target).isEmpty()&&(id.isNull()||history_.project.savedRangeIssue(history_.project.savedRange(id)).isEmpty());
    auto restore=[this,id,span,target]{if(!id.isNull())activateSavedRange(id);else {rangeTarget_=target;pickRange(span);}};
    connect(menu->addAction("新建范围"),&QAction::triggered,this,[this]{timeline_->beginRangeCreation();});menu->addSeparator();
    auto* out=menu->addAction("导出此段");out->setEnabled(valid);connect(out,&QAction::triggered,this,[this,span]{showExport(span);});
    auto* split=menu->addAction("在两端分割");split->setEnabled(valid);connect(split,&QAction::triggered,this,[this,restore]{restore();monitorMode(false);command([&](auto& p){p.splitRange(rangeTarget_);});});
    auto* effects=menu->addMenu("效果");effects->setEnabled(valid);
    const auto tracks=target.targets();const bool video=std::any_of(tracks.begin(),tracks.end(),[&](auto t){return history_.project.isVideo(t);}),audio=std::any_of(tracks.begin(),tracks.end(),[&](auto t){return !history_.project.isVideo(t);});
    for(int i=0;i<3;++i){auto* action=effects->addAction(i==0?"缩放…":i==1?"四边裁剪…":"音量 / 淡入淡出…");action->setEnabled(i==2?audio:video);connect(action,&QAction::triggered,this,[this,restore,i]{restore();effectChoice_->setCurrentIndex(i);auto* dock=findChild<QDockWidget*>("propertiesDock");dock->show();dock->raise();});}
    if(!id.isNull()){
        menu->addSeparator();connect(menu->addAction("重命名范围线…"),&QAction::triggered,this,[this,id]{try{const auto r=history_.project.savedRange(id);bool ok=false;const auto name=QInputDialog::getText(this,"范围名称","名称",QLineEdit::Normal,r.name,&ok);if(ok)command([&](auto& p){p.renameRange(id,name);});}catch(const std::exception& e){report(QString::fromUtf8(e.what()));}});
        connect(menu->addAction("删除范围线"),&QAction::triggered,this,[this,id]{command([&](auto& p){p.removeRange(id);});clearRangeSelection();});
    }
    menu->popup(at);
}
void Editor::splitAtMarker(QUuid id){try{const int frame=history_.project.marker(id).position.value;monitorMode(false);command([&](auto& p){for(auto t:rangeTarget_.targets())require(p.markerApplies(p.marker(id),t),"标记不属于目标轨道。");p.splitAt(rangeTarget_,{frame});});}catch(const std::exception& e){report(QString::fromUtf8(e.what()));}}
void Editor::showMarkerMenu(QUuid id,QPoint at){
    auto* menu=context(this);connect(menu->addAction("在此处分割"),&QAction::triggered,this,[this,id]{splitAtMarker(id);});
    auto pick=[this,id](int edge){try{pickRange(history_.project.markerSpan({id},edge,rangeTarget_),true);}catch(const std::exception& e){report(QString::fromUtf8(e.what()));}};
    connect(menu->addAction("从目标开头选到此处"),&QAction::triggered,this,[pick]{pick(-1);});connect(menu->addAction("从此处选到目标结尾"),&QAction::triggered,this,[pick]{pick(1);});
    auto* other=menu->addMenu("与另一标记组成范围");for(const auto& m:history_.project.markers)if(m.id!=id&&history_.project.markerApplies(m,rangeTarget_.track)){const auto second=m.id;auto* a=other->addAction(QString("%1 · 第 %2 帧").arg(m.name.isEmpty()?"标记":m.name).arg(m.position.value));connect(a,&QAction::triggered,this,[this,id,second]{try{pickRange(history_.project.markerSpan({id,second},0,rangeTarget_),true);}catch(const std::exception& e){report(QString::fromUtf8(e.what()));}});}other->setEnabled(!other->actions().isEmpty());
    menu->addSeparator();connect(menu->addAction("重命名标记…"),&QAction::triggered,this,[this,id]{try{const auto m=history_.project.marker(id);bool ok=false;const auto name=QInputDialog::getText(this,"标记名称","名称",QLineEdit::Normal,m.name,&ok);if(ok)command([&](auto& p){const_cast<Marker&>(p.marker(id)).name=name;});}catch(const std::exception& e){report(QString::fromUtf8(e.what()));}});
    connect(menu->addAction("删除标记"),&QAction::triggered,this,[this,id]{command([&](auto& p){p.removeMarker(id);});});menu->popup(at);
}
void Editor::showTrackMenu(int track,QPoint at){
    auto* menu=context(this);menu->setToolTipsVisible(true);
    auto* remove=menu->addAction("删除空轨道");remove->setObjectName("deleteEmptyTrack");
    const auto issue=history_.project.emptyTrackIssue(Track(track));remove->setEnabled(issue.isEmpty());remove->setToolTip(issue);
    if(!issue.isEmpty()){auto* reason=menu->addAction(issue);reason->setEnabled(false);}
    connect(remove,&QAction::triggered,this,[this,track]{command([&](auto& p){p.removeEmptyTrack(Track(track));});});
    menu->popup(at);
}
void Editor::showClipMenu(QUuid id,int frame,QPoint at){
    auto* menu=context(this);connect(menu->addAction("在此处分割"),&QAction::triggered,this,[this,id,frame]{monitorMode(false);command([&](auto& p){p.split(id,{frame});});});
    auto* link=menu->addAction(history_.project.clip(id).link.isNull()?"链接音视频":"解除链接");link->setEnabled(!history_.project.asset(history_.project.clip(id).asset).isImage());
    connect(link,&QAction::triggered,this,[this,id]{command([&](auto& p){p.toggleLink(id);});});
    connect(menu->addAction("删除片段（保留空隙）"),&QAction::triggered,this,[this,id]{command([&](auto& p){p.remove(id);});});menu->popup(at);
}
}
