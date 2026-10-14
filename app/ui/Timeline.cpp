#include "Timeline.h"
#include <QPainter>
#include <QApplication>
#include <QMouseEvent>
#include <QScrollBar>
#include <QMimeData>
#include <algorithm>
#include "NumberBox.h"
#include <QContextMenuEvent>
#include <QHBoxLayout>
#include <QSignalBlocker>
#include <QToolTip>
#include <QMenu>
#include <QWidgetAction>
#include <cmath>
#include <stdexcept>
namespace cut {
namespace {constexpr int header=100,ruler=32,lane=68,rowHeight=14;}
Timeline::Timeline(QWidget* parent):QAbstractScrollArea(parent)
{
    setMinimumHeight(370);setAcceptDrops(true);setMouseTracking(true);viewport()->setMouseTracking(true);setFocusPolicy(Qt::StrongFocus);
    setVerticalScrollBarPolicy(Qt::ScrollBarAsNeeded);setHorizontalScrollBarPolicy(Qt::ScrollBarAlwaysOn);
    connect(horizontalScrollBar(),&QScrollBar::valueChanged,viewport(),qOverload<>(&QWidget::update));
    connect(horizontalScrollBar(),&QScrollBar::valueChanged,this,[this]{if(!autoScroll_&&follow_){follow_=false;emit followChanged(false);}});
    connect(verticalScrollBar(),&QScrollBar::valueChanged,this,[this]{layoutTrackControls();viewport()->update();});
    blankClickTimer_.setSingleShot(true);connect(&blankClickTimer_,&QTimer::timeout,this,&Timeline::clearSelection);
    edgeTimer_.setInterval(30);
    connect(&edgeTimer_,&QTimer::timeout,this,[this]{
        if(drag_==Drag::TrackOrder){const int step=mouseY_<ruler+20?-12:mouseY_>viewport()->height()-20?12:0;if(step){verticalScrollBar()->setValue(verticalScrollBar()->value()+step);reorderRow_=reorderRowAt(mouseY_);viewport()->update();}return;}
        if(drag_==Drag::Move&&moveGesture_){
            const int step=mouseY_<ruler+20?-12:mouseY_>viewport()->height()-20?12:0;
            if(step){verticalScrollBar()->setValue(verticalScrollBar()->value()+step);updatePlacement();viewport()->update();}return;
        }
        if(drag_!=Drag::Seek)return;
        const int delta=mouseX_<header+24?-24:mouseX_>viewport()->width()-24?24:0;
        if(delta){scrollBy(delta);dragSeek();}
    });
}
void Timeline::setProject(const Project* p){blankClickTimer_.stop();project_=p;const auto before=markers_;std::erase_if(markers_,[&](const auto& id){return !p||std::none_of(p->markers.begin(),p->markers.end(),[&](const auto& m){return m.id==id;});});
    auto regions=p?p->regions(rangeTarget_):std::vector<Region>{};
    if(regions!=regions_&&drag_==Drag::Range){drag_=Drag::None;rangeAnchor_=rangeEnd_=-1;}
    regions_=std::move(regions);sortedMarkers_=p?p->markers:std::vector<Marker>{};
    std::stable_sort(sortedMarkers_.begin(),sortedMarkers_.end(),[](const auto& a,const auto& b){return a.position<b.position;});
    if(p&&std::none_of(p->clips.begin(),p->clips.end(),[&](const auto& c){return c.id==selected_;}))selected_={};
    if(!p||!p->hasTrack(Track(currentTrack_)))currentTrack_=-1;rebuildRangeLayout();scrollRange();refreshTrackControls();viewport()->update();if(before!=markers_)emit markersSelected();}
void Timeline::setTool(Tool tool){blankClickTimer_.stop();creatingRange_=false;placement_.reset();tool_=tool;edgeTimer_.stop();dragging_.reset();drag_=Drag::None;razorPosition_=-1;razorClips_.clear();viewport()->setCursor(tool==Tool::Select?Qt::ArrowCursor:Qt::CrossCursor);viewport()->update();}
void Timeline::setRangeTarget(RangeTarget target){razorClips_.clear();rangeTarget_=target;regions_=project_?project_->regions(target):std::vector<Region>{};if(drag_==Drag::Range)drag_=Drag::None;rangeAnchor_=rangeEnd_=-1;rebuildRangeLayout();scrollRange();layoutTrackControls();viewport()->update();}
int Timeline::regionAt(int frame)const{const auto it=std::upper_bound(regions_.begin(),regions_.end(),frame,[](int f,const auto& r){return f<r.span.end.value;});return it!=regions_.end()&&frame>=it->span.start.value?int(it-regions_.begin()):-1;}
void Timeline::pickRegions(int last){
    if(!project_||rangeAnchor_<0||last<0||rangeAnchor_>=int(regions_.size())||last>=int(regions_.size()))return;
    const int first=std::min(rangeAnchor_,last),end=std::max(rangeAnchor_,last);
    const auto issue=project_->rangeIssue({regions_[first].span.start,regions_[end].span.end},rangeTarget_);
    if(!issue.isEmpty()){emit interactionRejected(issue);return;}
    emit rangePicked(regions_[first].span.start.value,regions_[end].span.end.value);

}
void Timeline::setPosition(int frame,bool playing){position_=frame;if(drag_!=Drag::Seek){targetPosition_=frame;pending_=false;}else pending_=frame!=targetPosition_;
    if(playing&&follow_&&drag_==Drag::None){const double x=xAt(frame);if(x>viewport()->width()-48||x<header+24)scrollBy(int(x-(header+48)));}viewport()->update();}
void Timeline::setTarget(int frame){targetPosition_=frame;pending_=true;viewport()->update();}
void Timeline::scrollBy(int pixels){autoScroll_=true;horizontalScrollBar()->setValue(horizontalScrollBar()->value()+pixels);autoScroll_=false;}
void Timeline::resumeFollow(){follow_=true;scrollBy(int(xAt(targetPosition_)-(header+48)));emit followChanged(true);}
void Timeline::setSelected(ClipId id){selected_=id;if(project_&&!id.isNull())setCurrentTrack(int(project_->clip(id).track));viewport()->update();}
void Timeline::zoom(double factor){scale_=std::clamp(scale_*factor,.05,24.0);scrollRange();viewport()->update();}
// Leave room below the last track for a new-audio drop, even in a tall timeline.
void Timeline::scrollRange(){int length=project_?project_->length().value:0;if(project_)for(const auto& m:project_->markers)length=std::max(length,m.position.value);autoScroll_=true;horizontalScrollBar()->setRange(0,std::max(0,int(std::max(240,length+60)*scale_)-viewport()->width()+header));horizontalScrollBar()->setPageStep(viewport()->width()-header);autoScroll_=false;verticalScrollBar()->setRange(0,std::max(0,ruler+(project_?int(project_->trackOrder.size()):2)*lane+int(rangeStripRect().height())+42-viewport()->height()));verticalScrollBar()->setPageStep(viewport()->height()-ruler);}

void Timeline::resizeEvent(QResizeEvent* event){QAbstractScrollArea::resizeEvent(event);scrollRange();layoutTrackControls();}
int Timeline::frameAt(double x)const{return std::max(0,int(std::round((x-header+horizontalScrollBar()->value())/scale_)));}
double Timeline::xAt(int frame)const{return header+frame*scale_-horizontalScrollBar()->value();}
QRectF Timeline::clipRect(const Clip& clip)const{return {xAt(clip.start.value),trackRect(int(clip.track)).top()+7,clip.duration.value*scale_,double(lane-14)};}
int Timeline::snap(int frame,int track)const
{
    if(!project_)return frame;
    int result=frame;double distance=8/scale_;
    auto consider=[&](int target){if(std::abs(target-frame)<distance){result=target;distance=std::abs(target-frame);}};
    consider(0);consider(position_);
    for(const auto& m:project_->markers)if(track<0||project_->markerApplies(m,Track(track)))consider(m.position.value);
    for(const auto& c:project_->clips)if(c.id!=selected_ && (!dragging_||dragging_->link.isNull()||c.link!=dragging_->link)){consider(c.start.value);consider(c.end().value);}
    return result;
}
void Timeline::paintEvent(QPaintEvent*)
{
    QPainter p(viewport());p.fillRect(viewport()->rect(),QColor("#161b24"));p.setFont(QFont("Microsoft YaHei UI",9));
    for(int t=0;t<(project_?int(project_->tracks.size()):3);++t){if(project_&&!project_->hasTrack(Track(t)))continue;p.fillRect(header,trackRect(t).top(),viewport()->width()-header,lane,QColor((t%2)?"#202631":"#1b212b"));p.setPen(QColor("#303b49"));p.drawLine(QPointF(header,trackRect(t).bottom()),QPointF(viewport()->width(),trackRect(t).bottom()));}
    p.save();p.setClipRect(header,0,viewport()->width()-header,viewport()->height());
    const int spacing=std::max(1,int(std::ceil(80/(scale_*30))))*30;
    for(int f=frameAt(header)/spacing*spacing;xAt(f)<viewport()->width();f+=spacing){p.setPen(QColor("#8493a7"));p.drawText(QPointF(xAt(f)+3,20),QString("%1:%2").arg(f/1800,2,10,QChar('0')).arg(f/30%60,2,10,QChar('0')));p.setPen(QColor("#303b49"));p.drawLine(QPointF(xAt(f),26),QPointF(xAt(f),viewport()->height()));}
    p.setClipRect(header,ruler,viewport()->width()-header,viewport()->height()-ruler);
    if(project_&&project_->range){auto r=*project_->range;p.fillRect(QRectF(xAt(r.start.value),trackRect(int(rangeTarget_.track)).top(),(r.end.value-r.start.value)*scale_,lane),QColor(68,170,210,48));}
    if(project_)for(const auto& c:project_->clips){auto rect=clipRect(c);if(rect.right()<header||rect.left()>viewport()->width())continue;
        p.setPen(QPen(c.id==selected_?QColor("#f1cf74"):QColor("#466180"),c.id==selected_?2:1));p.setBrush(QColor(project_->isVideo(c.track)?"#345d85":"#35695b"));p.drawRoundedRect(rect,4,4);
        if(c.track==rangeTarget_.track&&(rangeTarget_.scope!=RangeScope::Clip||c.id==rangeTarget_.clip)){
            if(project_->range){const auto& r=*project_->range;const auto active=QRectF(xAt(r.start.value),rect.top()+2,(r.end.value-r.start.value)*scale_,rect.height()-4).intersected(rect.adjusted(2,2,-2,-2));p.fillRect(active,QColor(100,214,240,70));}
            p.setPen(QPen(QColor("#8cc5d8"),1,Qt::DashLine));
            for(auto it=std::lower_bound(regions_.begin(),regions_.end(),std::max(c.start.value,frameAt(header)),[](const auto& r,int f){return r.span.start.value<f;});it!=regions_.end()&&it->span.start<c.end()&&xAt(it->span.start.value)<viewport()->width();++it)
                if(it->span.start>c.start)p.drawLine(QPointF(xAt(it->span.start.value),rect.top()+2),QPointF(xAt(it->span.start.value),rect.bottom()-2));
        }
        p.save();p.setClipRect(rect.adjusted(6,2,-6,-2));p.setPen(Qt::white);p.drawText(rect.adjusted(8,4,-6,-2),Qt::AlignTop|Qt::AlignLeft,project_->asset(c.asset).path.section('/',-1).section('\\',-1));
        p.setPen(QColor("#c0d2de"));p.drawText(rect.adjusted(8,0,-6,-5),Qt::AlignBottom|Qt::AlignLeft,QString("%1f  %2%3").arg(c.duration.value).arg(c.link.isNull()?"":"↔ ").arg(c.effects.empty()?"":"◆ FX"));p.restore();
    }
    if(placement_){p.setBrush(QColor(255,255,255,35));p.setPen(QPen(QColor("#f1cf74"),2,Qt::DashLine));
        int newRow=0;for(auto track:placement_->order)for(const auto& c:placement_->clips)if(c.track==track){auto area=clipRect(c);if(!project_->hasTrack(c.track)){const bool video=placement_->tracks[int(c.track)].video;int number=0;for(int t=0;t<=int(c.track);++t)if(placement_->tracks[t].video==video)++number;
            area.setHeight(30);area.moveTop(std::max(double(ruler+20),double(viewport()->height()-88+newRow*42)));++newRow;p.drawText(area.topLeft()+QPointF(4,-4),QString("新增 %1%2 · 第 %3 帧").arg(video?"V":"A").arg(number).arg(c.start.value));}p.drawRect(area);}
    }else if(dragging_&&drag_!=Drag::Move){auto ghost=*dragging_;if(drag_==Drag::Left){ghost.start.value+=delta_;ghost.duration.value-=delta_;}if(drag_==Drag::Right)ghost.duration.value+=delta_;p.setBrush(QColor(255,255,255,35));p.setPen(QPen(QColor("#f1cf74"),2,Qt::DashLine));p.drawRect(clipRect(ghost));}
    if(drag_==Drag::Move&&!placementIssue_.isEmpty()){
        p.setPen(QColor("#ffad8c"));p.drawText(QRectF(header+8,ruler+4,viewport()->width()-header-16,40),Qt::AlignLeft|Qt::AlignTop,placementIssue_);
    }
    p.setClipRect(header,0,viewport()->width()-header,viewport()->height());
    drawMarkers(p);
    drawRanges(p);
    if(project_&&razorPosition_>=0&&!razorClips_.empty()&&tool_==Tool::Razor){
        for(const auto& affected:project_->clips)if(std::find(razorClips_.begin(),razorClips_.end(),affected.id)!=razorClips_.end()){const auto area=clipRect(affected);p.setPen(QPen(QColor("#ffad8c"),2,Qt::DashLine));p.drawLine(QPointF(xAt(razorPosition_),area.top()),QPointF(xAt(razorPosition_),area.bottom()));p.drawText(QPointF(xAt(razorPosition_)+5,area.top()+18),QString::number(razorPosition_));}
    }
    const double head=xAt(targetPosition_);p.setPen(QPen(QColor("#ff7972"),2,pending_?Qt::DashLine:Qt::SolidLine));p.drawLine(QPointF(head,0),QPointF(head,viewport()->height()));
    p.setBrush(QColor("#ff7972"));p.drawPolygon(QPolygonF{{head-6,0},{head+6,0},{head+6,8},{head,14},{head-6,8}});
    if(pending_){p.setPen(QPen(QColor("#f1cf74"),1));p.drawLine(QPointF(xAt(position_),33),QPointF(xAt(position_),viewport()->height()));}
    if(drag_==Drag::TrackOrder&&reorderRow_>=0){const double y=reorderRow_==int(project_->trackOrder.size())?trackRect(int(project_->trackOrder.back())).bottom():trackRect(int(project_->trackOrder[reorderRow_])).top();p.setPen(QPen(QColor("#70d5f2"),3));p.drawLine(QPointF(header,y),QPointF(viewport()->width(),y));}
    p.restore();
    if(currentTrack_>=0){auto area=rangeStripRect();p.fillRect(QRectF(0,area.top(),header,area.height()),QColor("#252e3b"));p.setPen(QColor("#acd3e2"));p.drawText(QRectF(8,area.top(),header-12,area.height()),Qt::AlignVCenter,creatingRange_?"拖选新范围":"区间 / 范围");}
    if(project_)for(int t=0;t<int(project_->tracks.size());++t){if(!project_->hasTrack(Track(t)))continue;auto area=trackRect(t);p.fillRect(QRectF(0,area.top(),header,lane),QColor(t==currentTrack_?"#34445b":"#252e3b"));p.setPen(QColor("#7f91a5"));for(int d=0;d<3;++d){p.drawPoint(QPointF(6,area.top()+24+d*5));p.drawPoint(QPointF(10,area.top()+24+d*5));}if(project_->tracks[t].video){p.setPen(QColor("#d6e0ed"));p.drawText(QRectF(19,area.top()+2,header-21,22),Qt::AlignVCenter,project_->trackName(Track(t))+" 视频");}}

}
void Timeline::mousePressEvent(QMouseEvent* e)
{
    if(!project_)return;if(e->button()==Qt::RightButton){contextAt(e->position(),e->globalPosition().toPoint());return;}if(e->button()!=Qt::LeftButton)return;blankClickTimer_.stop();setFocus();mouseX_=e->position().x();anchor_=frameAt(mouseX_);delta_=0;
    if(e->position().x()<header){const int t=trackAt(e->position());if(t>=0){drag_=Drag::TrackOrder;draggingTrack_=t;trackDragStart_=e->position();reorderRow_=-1;}return;}
    if(e->position().y()<=14&&std::abs(xAt(targetPosition_)-mouseX_)<=8){drag_=Drag::Seek;dragSeek();edgeTimer_.start();return;}
    if(tool_==Tool::Select&&rangeStripRect().contains(e->position())){
        markers_.clear();emit markersSelected();
        if(creatingRange_){anchor_=snapMarker(anchor_,rangeTarget_.track);drag_=Drag::ExactRange;return;}
        const int hit=lineAt(e->position());
        if(hit>=0){const auto line=lines_[hit];
            if(line.saved>=0){const auto r=project_->savedRanges[line.saved];rangeLine_=r.id;emit rangeLinePicked(r.id);draggingRange_=r.id;rangeGhost_=r.span;
                const auto left=std::abs(xAt(r.span.start.value)-mouseX_),right=std::abs(xAt(r.span.end.value)-mouseX_);if(right<left&&right<=6)drag_=Drag::RangeRight;else if(left<=6)drag_=Drag::RangeLeft;
            }else{rangeLine_={};rangeAnchor_=rangeEnd_=line.region;drag_=Drag::Range;}
        }else{clearTimeSelection();anchor_=snapMarker(anchor_,rangeTarget_.track);drag_=Drag::ExactRange;}viewport()->update();return;
    }
    // Marker strip is separate from the playhead handle. The line has priority
    // over clip bodies and trim handles, so dragging it cannot move a clip.
    const Marker* nearest=markerAt(e->position());
    if(nearest&&nearest->track){const int t=trackAt(e->position());if(t>=0&&t!=int(rangeTarget_.track))emit trackSelected(t);}
    if(nearest&&tool_==Tool::Razor){emit markerSplitRequested(nearest->id);return;}
    if(nearest){const auto& m=*nearest;rangeLine_={};
        const auto it=std::find(markers_.begin(),markers_.end(),m.id);
        if(e->modifiers()&Qt::ControlModifier){if(it!=markers_.end())markers_.erase(it);else {if(markers_.size()==2)markers_.erase(markers_.begin());markers_.push_back(m.id);}}
        else markers_={m.id};
        const int markerTrack=trackAt(e->position());if(markerTrack>=0)setCurrentTrack(markerTrack);draggingMarker_=m.id;anchor_=m.position.value;drag_=std::find(markers_.begin(),markers_.end(),m.id)!=markers_.end()?Drag::Marker:Drag::None;emit markersSelected();
        setTarget(std::min(m.position.value,std::max(0,project_->length().value-1)));emit seek(targetPosition_);viewport()->update();return;
    }
    if(tool_==Tool::Marker){const int t=trackAt(e->position());
        if(t>=0){emit trackSelected(t);emit markerAdded(anchor_,t);}
        else if(e->position().y()<ruler){if(e->modifiers()&Qt::ShiftModifier)emit markerAdded(anchor_,-1);else if(currentTrack_>=0)emit markerAdded(anchor_,currentTrack_);else emit interactionRejected("请选择标记所属轨道。");}return;}
    if(tool_==Tool::Razor){
        for(const auto& c:project_->clips)if(clipRect(c).contains(e->position())){
            anchor_=snapMarker(anchor_,c.track);
            if(anchor_<=c.start.value||anchor_>=c.end().value){emit interactionRejected("分割点须在片段内部。");return;}
            selected_=c.id;emit selectedClip(c.id,int(c.track));emit splitRequested(c.id,anchor_);return;
        }return;
    }
    if(e->position().y()<ruler||std::abs(xAt(targetPosition_)-mouseX_)<=7){if(e->position().y()<ruler){markers_.clear();rangeLine_={};emit selectionCleared();emit markersSelected();}drag_=Drag::Seek;dragSeek();edgeTimer_.start();return;}
    for(const auto& c:project_->clips)if(clipRect(c).contains(e->position())){
        clearSelection();selected_=c.id;setCurrentTrack(int(c.track));emit selectedClip(c.id,int(c.track));dragging_=c;clipDragStart_=e->position();mouseY_=e->position().y();moveTrack_=int(c.track);moveGesture_=false;placementIssue_.clear();
        const auto rect=clipRect(c);drag_=e->position().x()-rect.left()<8?Drag::Left:rect.right()-e->position().x()<8?Drag::Right:Drag::Move;viewport()->update();return;
    }
    const int t=trackAt(e->position());if(t>=0){emit trackSelected(t);const int region=regionAt(anchor_);rangeAnchor_=region;pickRegions(region);}else clearSelection();
}
void Timeline::mouseDoubleClickEvent(QMouseEvent* e){
    if(e->button()==Qt::LeftButton&&tool_==Tool::Select&&rangeStripRect().contains(e->position())){drag_=Drag::None;dragging_.reset();beginRangeCreation();e->accept();return;}
    QAbstractScrollArea::mouseDoubleClickEvent(e);
}
void Timeline::dragSeek(){setTarget(std::clamp(frameAt(std::clamp(mouseX_,double(header),double(viewport()->width()))),0,std::max(0,project_->length().value-1)));emit seek(targetPosition_);}
void Timeline::mouseMoveEvent(QMouseEvent* e)
{
    mouseX_=e->position().x();mouseY_=e->position().y();
    if(drag_==Drag::TrackOrder){if((e->position()-trackDragStart_).manhattanLength()>=QApplication::startDragDistance()){reorderRow_=reorderRowAt(mouseY_);edgeTimer_.start();viewport()->update();}return;}
    if(drag_==Drag::ExactRange){delta_=snapMarker(frameAt(mouseX_),rangeTarget_.track)-anchor_;viewport()->update();return;}
    if(drag_==Drag::RangeLeft||drag_==Drag::RangeRight){if(drag_==Drag::RangeLeft)rangeGhost_.start={snapMarker(frameAt(mouseX_),rangeTarget_.track)};else rangeGhost_.end={snapMarker(frameAt(mouseX_),rangeTarget_.track)};viewport()->update();return;}
    if(drag_==Drag::Range){rangeEnd_=regionAt(frameAt(mouseX_));viewport()->update();return;}
    if(drag_==Drag::Seek){dragSeek();return;}
    if(drag_==Drag::Marker){delta_=frameAt(mouseX_)-anchor_;viewport()->update();return;}
    if(!dragging_){updateCursorAt(e->position());return;}
    if(drag_==Drag::Move){
        moveGesture_|=std::abs(e->position().y()-clipDragStart_.y())>=QApplication::startDragDistance()||frameAt(mouseX_)!=anchor_;
        if(moveGesture_){updatePlacement();edgeTimer_.start();}viewport()->update();return;
    }
    const int raw=frameAt(e->position().x())-anchor_;
    const int edge=drag_==Drag::Right?dragging_->end().value:dragging_->start.value;
    delta_=snap(edge+raw,int(dragging_->track))-edge;viewport()->update();
}
void Timeline::mouseReleaseEvent(QMouseEvent* e)
{
    edgeTimer_.stop();mouseX_=e->position().x();mouseY_=e->position().y();
    if(e->button()!=Qt::LeftButton)return;
    if(drag_==Drag::ExactRange){
        const int end=snapMarker(frameAt(mouseX_),rangeTarget_.track);
        if(creatingRange_){creatingRange_=false;emit rangeCreated(std::min(anchor_,end),end==anchor_?end+1:std::max(anchor_,end));}
        else if(end!=anchor_)emit rangePicked(std::min(anchor_,end),std::max(anchor_,end));
        else blankClickTimer_.start(QApplication::doubleClickInterval());
    }
    // Selecting on press inserts the range strip and shifts rows under a drag.
    // Commit selection only for a click; reordering keeps the editing target intact.
    if(drag_==Drag::TrackOrder){
        if(reorderRow_>=0)emit trackReordered(draggingTrack_,reorderRowAt(e->position().y()));
        else emit trackSelected(draggingTrack_);
    }
    if(drag_==Drag::Move&&dragging_){
        moveGesture_|=std::abs(e->position().y()-clipDragStart_.y())>=QApplication::startDragDistance()||frameAt(mouseX_)!=anchor_;
        if(moveGesture_){updatePlacement();if(placement_)emit moved(dragging_->id,dragging_->start.value+delta_,moveTrack_);else emit interactionRejected(placementIssue_);}
        else{rangeAnchor_=regionAt(frameAt(mouseX_));pickRegions(rangeAnchor_);}
    }
    if((drag_==Drag::RangeLeft||drag_==Drag::RangeRight)&&project_->savedRange(draggingRange_).span!=rangeGhost_)emit rangeLineChanged(draggingRange_,rangeGhost_.start.value,rangeGhost_.end.value);
    if(drag_==Drag::Seek)dragSeek();
    if(drag_==Drag::Marker&&delta_!=0)emit markerMoved(draggingMarker_,anchor_+delta_);
    if(drag_==Drag::Range)pickRegions(regionAt(frameAt(mouseX_)));
    if(dragging_&&delta_!=0&&(drag_==Drag::Left||drag_==Drag::Right)){auto c=*dragging_;emit trimmed(c.id,c.start.value+(drag_==Drag::Left?delta_:0),c.end().value+(drag_==Drag::Right?delta_:0));}
    placement_.reset();placementIssue_.clear();dragging_.reset();drag_=Drag::None;reorderRow_=-1;viewport()->setCursor(tool_==Tool::Select?Qt::ArrowCursor:Qt::CrossCursor);viewport()->update();
}
void Timeline::updateCursorAt(const QPointF& point){
    razorPosition_=-1;razorClips_.clear();
    if(point.y()<=14&&std::abs(xAt(targetPosition_)-point.x())<=8){viewport()->setCursor(Qt::SizeHorCursor);viewport()->update();return;}
    if(point.x()<16&&trackAt(point)>=0){viewport()->setToolTip("拖动调整轨道顺序；链接视音轨一起移动");viewport()->setCursor(Qt::SizeAllCursor);viewport()->update();return;}
    hoverLine_=lineAt(point);
    if(creatingRange_){viewport()->setCursor(Qt::CrossCursor);viewport()->update();return;}
    if(project_&&hoverLine_>=0){const auto line=lines_[hoverLine_];QString name="区间",target=project_->trackName(Track(currentTrack_));
        if(line.saved>=0){const auto& saved=project_->savedRanges[line.saved];name=saved.name.isEmpty()?"范围":saved.name;QStringList names;for(auto t:saved.target.targets())names<<project_->trackName(t);target=names.join(" / ")+(saved.target.scope==RangeScope::Clip?" · 片段":"");}
        viewport()->setToolTip(QString("%1 · %2\n[%3, %4) 帧 · %5 秒").arg(name,target).arg(line.span.start.value).arg(line.span.end.value).arg((line.span.end.value-line.span.start.value)/30.,0,'f',3));
        viewport()->setCursor(line.saved>=0&&(std::abs(xAt(line.span.start.value)-point.x())<=6||std::abs(xAt(line.span.end.value)-point.x())<=6)?Qt::SizeHorCursor:Qt::ArrowCursor);viewport()->update();return;}
    if(const auto* m=markerAt(point))viewport()->setToolTip(QString("%1 · 第 %2 帧").arg(m->name.isEmpty()?"标记":m->name).arg(m->position.value));else viewport()->setToolTip({});
    if(tool_==Tool::Razor&&project_){
        const auto preview=[&](const RangeTarget& target,int frame){
            razorPosition_=frame;razorClips_=project_->splitTargets(target,{frame});const auto targets=target.targets();
            const bool locked=std::any_of(targets.begin(),targets.end(),[&](auto t){return project_->tracks[int(t)].locked;})
                ||std::any_of(razorClips_.begin(),razorClips_.end(),[&](auto id){return project_->tracks[int(project_->clip(id).track)].locked;});
            viewport()->setCursor(razorClips_.empty()||locked?Qt::ForbiddenCursor:Qt::CrossCursor);viewport()->update();
        };
        if(const auto* m=markerAt(point)){for(auto t:rangeTarget_.targets())if(!project_->markerApplies(*m,t)){viewport()->setCursor(Qt::ForbiddenCursor);viewport()->update();return;}preview(rangeTarget_,m->position.value);return;}
        for(const auto& c:project_->clips)if(clipRect(c).contains(point)){preview({RangeScope::Clip,c.track,c.id,{}},snapMarker(frameAt(point.x()),c.track));return;}
    }
    if(tool_==Tool::Select&&project_){for(const auto& c:project_->clips)if(clipRect(c).contains(point)){
        const auto area=clipRect(c);viewport()->setCursor(project_->tracks[int(c.track)].locked?Qt::ForbiddenCursor:point.x()-area.left()<8||area.right()-point.x()<8?Qt::SizeHorCursor:Qt::ArrowCursor);viewport()->update();return;
    }}
    viewport()->setCursor(tool_==Tool::Select?Qt::ArrowCursor:Qt::CrossCursor);viewport()->update();
}
void Timeline::leaveEvent(QEvent* event){hoverLine_=-1;razorPosition_=-1;razorClips_.clear();viewport()->update();QAbstractScrollArea::leaveEvent(event);}
void Timeline::wheelEvent(QWheelEvent* e){
    if(e->modifiers()&Qt::ControlModifier)zoom(e->angleDelta().y()>0?1.25:.8);
    else if(rangeStripRect().contains(e->position())&&rangeLayout_.depth>6){rangeScroll_=std::clamp(rangeScroll_+(e->angleDelta().y()>0?-1:1),0,rangeLayout_.depth-6);viewport()->update();}
    else if(verticalScrollBar()->maximum()>0&&!(e->modifiers()&Qt::ShiftModifier))verticalScrollBar()->setValue(verticalScrollBar()->value()-e->angleDelta().y()/2);
    else {const auto d=e->pixelDelta().isNull()?e->angleDelta()/2:e->pixelDelta();horizontalScrollBar()->setValue(horizontalScrollBar()->value()-(d.x()?d.x():d.y()));}e->accept();
}
void Timeline::dragEnterEvent(QDragEnterEvent* e){if(e->mimeData()->hasFormat("application/x-localcut-asset"))e->acceptProposedAction();}
int Timeline::assetDropTrack(const QPointF& point)const {
    if(!project_||point.x()<header||point.y()<ruler||!viewport()->rect().contains(point.toPoint()))return -2;
    const int track=trackAt(point);if(track>=0)return track;
    double bottom=ruler;
    for(auto id:project_->trackOrder)bottom=std::max(bottom,trackRect(int(id)).bottom());
    if(currentTrack_>=0)bottom=std::max(bottom,rangeStripRect().bottom());
    return point.y()>=bottom?-1:-2;
}
void Timeline::dragMoveEvent(QDragMoveEvent* e){
    if(!project_||!e->mimeData()->hasFormat("application/x-localcut-asset"))return;
    placement_.reset();const int t=assetDropTrack(e->position());
    e->ignore();
    if(t>=-1)try{
        const auto id=QUuid(QString::fromUtf8(e->mimeData()->data("application/x-localcut-asset")));
        placement_=project_->planInsert(id,{snap(frameAt(e->position().x()),t)},t<0?std::nullopt:std::optional<Track>{Track(t)},audioChoices_.value(id,project_->asset(id).audioIndex()));
        e->acceptProposedAction();
    }catch(const std::exception&){}
    viewport()->update();
}
void Timeline::dragLeaveEvent(QDragLeaveEvent* e){placement_.reset();viewport()->update();e->accept();}
void Timeline::dropEvent(QDropEvent* e){
    placement_.reset();e->ignore();const int t=assetDropTrack(e->position());
    if(project_&&t>=-1&&e->mimeData()->hasFormat("application/x-localcut-asset"))try{
        const auto id=QUuid(QString::fromUtf8(e->mimeData()->data("application/x-localcut-asset")));
        const int at=snap(frameAt(e->position().x()),t);
        project_->planInsert(id,{at},t<0?std::nullopt:std::optional<Track>{Track(t)},audioChoices_.value(id,project_->asset(id).audioIndex()));
        emit assetDropped(id,at,t);e->acceptProposedAction();
    }catch(const std::exception& error){emit interactionRejected(QString::fromUtf8(error.what()));}
    viewport()->update();
}
void Timeline::updatePlacement(){
    placement_.reset();placementIssue_.clear();if(!project_||!dragging_)return;
    try{
        if(mouseX_<header||mouseX_>=viewport()->width()||mouseY_<ruler||mouseY_>=viewport()->height())throw std::runtime_error("请放到时间线轨道内。");
        moveTrack_=std::abs(mouseY_-clipDragStart_.y())<QApplication::startDragDistance()?int(dragging_->track):trackAt({mouseX_,mouseY_});
        if(moveTrack_<0)throw std::runtime_error("请放到轨道内，而不是范围区。");
        const int raw=frameAt(mouseX_)-anchor_;
        delta_=raw==0?0:snap(dragging_->start.value+raw,moveTrack_)-dragging_->start.value;
        placement_=project_->planMove(dragging_->id,{dragging_->start.value+delta_},Track(moveTrack_));
        viewport()->setCursor(Qt::ClosedHandCursor);
    }catch(const std::exception& e){placementIssue_=QString::fromUtf8(e.what());viewport()->setCursor(Qt::ForbiddenCursor);}
}

void Timeline::clearTimeSelection(){markers_.clear();rangeLine_={};emit selectionCleared();emit markersSelected();viewport()->update();}
void Timeline::clearSelection(){
    blankClickTimer_.stop();edgeTimer_.stop();
    creatingRange_=false;placement_.reset();placementIssue_.clear();moveGesture_=false;drag_=Drag::None;dragging_.reset();setCurrentTrack(-1);selected_={};
    viewport()->setCursor(tool_==Tool::Select?Qt::ArrowCursor:Qt::CrossCursor);
    // Clip-derived intervals must disappear with selection; explicit track targets remain.
    if(rangeTarget_.scope==RangeScope::Clip){auto target=rangeTarget_;target.clip={};setRangeTarget(target);}
    clearTimeSelection();
}
void Timeline::layoutTrackControls(){for(int t=0;t<int(trackControls_.size());++t){if(!trackControls_[t])continue;const auto area=trackRect(t);trackControls_[t]->setGeometry(17,int(area.top())+32,78,28);trackControls_[t]->setVisible(area.top()>=ruler&&area.top()<viewport()->height());if(gainControls_[t]){gainControls_[t]->setGeometry(17,int(area.top())+2,80,26);gainControls_[t]->setVisible(area.top()>=ruler&&area.top()<viewport()->height());}}}
void Timeline::refreshTrackControls(){
    if(!project_)return;
    std::vector<bool> videoTypes;for(const auto& track:project_->tracks)videoTypes.push_back(track.video);
    auto live=project_->trackOrder;std::sort(live.begin(),live.end());
    if(trackVideoTypes_!=videoTypes||liveTrackIds_!=live){
        liveTrackIds_=std::move(live);trackVideoTypes_=std::move(videoTypes);
        for(auto* c:trackControls_)delete c;for(auto* g:gainControls_)delete g;trackControls_.clear();gainControls_.clear();
        for(int t=0;t<int(project_->tracks.size());++t){
            if(!project_->hasTrack(Track(t))){trackControls_.push_back(nullptr);gainControls_.push_back(nullptr);continue;}
            auto* controls=new QWidget(viewport());trackControls_.push_back(controls);auto* row=new QHBoxLayout(controls);row->setContentsMargins(0,0,0,0);row->setSpacing(2);
            for(const auto& name:QStringList{"M","S","锁"}){auto* b=new QToolButton(controls);b->setText(name);b->setCheckable(true);b->setFixedSize(24,24);b->setObjectName(QString("track%1%2").arg(t).arg(name));row->addWidget(b);b->setToolTip(name=="锁"?"锁定编辑":name=="M"?"静音":"独奏");b->setVisible(!project_->tracks[t].video||name=="锁");
                connect(b,&QToolButton::clicked,this,[this,t]{const auto buttons=trackControls_[t]->findChildren<QToolButton*>(QString(),Qt::FindDirectChildrenOnly);emit trackChanged(t,buttons[0]->isChecked(),buttons[1]->isChecked(),buttons[2]->isChecked(),project_->tracks[t].gain);});}
            QToolButton* gain=nullptr;
            if(!project_->tracks[t].video){gain=new QToolButton(viewport());gain->setObjectName(QString("trackGainButton%1").arg(t));gain->setToolTip("轨道音量（0 dB 不增不减）");
                connect(gain,&QToolButton::clicked,this,[this,t,gain]{auto* menu=new QMenu(this);connect(menu,&QMenu::aboutToHide,menu,&QObject::deleteLater);auto* action=new QWidgetAction(menu);auto* value=new NumberBox;value->setObjectName("trackGainPopup");value->setRange(-60,18.061);value->setDecimals(3);value->setSuffix(" dB");value->setSingleStep(1);value->setValue(decibels(project_->tracks[t].gain));value->setMinimumWidth(160);action->setDefaultWidget(value);menu->addAction(action);connect(value,&QDoubleSpinBox::editingFinished,this,[this,t,value]{if(!project_->hasTrack(Track(t)))return;const auto state=project_->tracks[t];if(gainChanged(value,state.gain))emit trackChanged(t,state.muted,state.solo,state.locked,amplitude(value->value()));});menu->popup(gain->mapToGlobal(QPoint(0,gain->height())));});}
            gainControls_.push_back(gain);
        }
    }
    for(int t=0;t<int(trackControls_.size());++t){if(!trackControls_[t])continue;const auto buttons=trackControls_[t]->findChildren<QToolButton*>(QString(),Qt::FindDirectChildrenOnly);const auto& state=project_->tracks[t];buttons[0]->setChecked(state.muted);buttons[1]->setChecked(state.solo);buttons[2]->setChecked(state.locked);if(gainControls_[t])gainControls_[t]->setText(project_->trackName(Track(t))+QString(" · %1 dB").arg(decibels(state.gain),0,'f',1));}layoutTrackControls();
}
void Timeline::contextMenuEvent(QContextMenuEvent* e){if(e->reason()==QContextMenuEvent::Keyboard)contextAt(viewport()->mapFromGlobal(QCursor::pos()),QCursor::pos());e->accept();}
void Timeline::contextAt(const QPointF& point,const QPoint& global){
    if(!project_)return;
    if(point.x()<header){const int t=trackAt(point);if(t>=0)emit trackMenu(t,global);return;}
    if(const auto* m=markerAt(point)){const int t=trackAt(point);if(m->track&&t>=0&&t!=int(rangeTarget_.track))emit trackSelected(t);if(std::find(markers_.begin(),markers_.end(),m->id)==markers_.end())markers_={m->id};emit markersSelected();emit markerMenu(m->id,global);viewport()->update();return;}
    const int row=rangeLineAt(point);if(row>=0){markers_.clear();emit markersSelected();const auto r=project_->savedRanges[row];rangeLine_=r.id;emit rangeLinePicked(r.id);emit rangeMenu(r.id,r.span.start.value,r.span.end.value,global);return;}
    if(rangeStripRect().contains(point)){const int hit=lineAt(point);if(hit>=0){const auto line=lines_[hit];emit rangePicked(line.span.start.value,line.span.end.value);emit rangeMenu({},line.span.start.value,line.span.end.value,global);}else emit rangeMenu({},0,0,global);return;}
    for(const auto& c:project_->clips)if(clipRect(c).contains(point)){const auto copy=c;clearSelection();selected_=copy.id;setCurrentTrack(int(copy.track));emit selectedClip(copy.id,int(copy.track));emit clipMenu(copy.id,frameAt(point.x()),global);viewport()->update();return;}
    clearSelection();
}
}
