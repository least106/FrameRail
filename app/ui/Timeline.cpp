#include "Timeline.h"
#include <QPainter>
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
namespace cut {
namespace {constexpr int header=100,ruler=32,lane=68,regionY=ruler+3*lane+4,regionHeight=24;}
Timeline::Timeline(QWidget* parent):QAbstractScrollArea(parent)
{
    setMinimumHeight(370);setAcceptDrops(true);setMouseTracking(true);setFocusPolicy(Qt::StrongFocus);
    setVerticalScrollBarPolicy(Qt::ScrollBarAsNeeded);setHorizontalScrollBarPolicy(Qt::ScrollBarAlwaysOn);
    connect(horizontalScrollBar(),&QScrollBar::valueChanged,viewport(),qOverload<>(&QWidget::update));
    connect(horizontalScrollBar(),&QScrollBar::valueChanged,this,[this]{if(!autoScroll_&&follow_){follow_=false;emit followChanged(false);}});
    connect(verticalScrollBar(),&QScrollBar::valueChanged,viewport(),qOverload<>(&QWidget::update));
    feedbackTimer_.setSingleShot(true);connect(&feedbackTimer_,&QTimer::timeout,this,[this]{feedback_.clear();viewport()->update();});
    for(int t=0;t<3;++t){
        auto* controls=new QWidget(viewport());trackControls_[t]=controls;auto* row=new QHBoxLayout(controls);row->setContentsMargins(0,0,0,0);row->setSpacing(2);
        for(const auto& name:QStringList{"M","S","锁"}){auto* b=new QToolButton(controls);b->setText(name);b->setCheckable(true);b->setFixedSize(26,24);b->setObjectName(QString("track%1%2").arg(t).arg(name));row->addWidget(b);b->setToolTip(name=="锁"?"锁定编辑":name=="M"?"静音":"独奏");b->setVisible(t>0||name=="锁");
            connect(b,&QToolButton::clicked,this,[this,t]{if(!project_)return;auto state=project_->tracks[t];const auto buttons=trackControls_[t]->findChildren<QToolButton*>(QString(),Qt::FindDirectChildrenOnly);state.muted=buttons[0]->isChecked();state.solo=buttons[1]->isChecked();state.locked=buttons[2]->isChecked();emit trackChanged(t,state.muted,state.solo,state.locked,state.gain);});}
    }
    for(int t=1;t<3;++t){auto* gain=new QToolButton(viewport());gain->setObjectName(QString("trackGainButton%1").arg(t));gain->setGeometry(3,ruler+t*lane+2,94,26);gain->setToolTip("轨道音量（0 dB 不增不减）");
        connect(gain,&QToolButton::clicked,this,[this,t,gain]{if(!project_)return;auto* menu=new QMenu(this);menu->setAttribute(Qt::WA_DeleteOnClose);auto* action=new QWidgetAction(menu);auto* value=new NumberBox;value->setObjectName("trackGainPopup");value->setRange(-60,18.061);value->setDecimals(3);value->setSuffix(" dB");value->setSingleStep(1);value->setValue(decibels(project_->tracks[t].gain));value->setMinimumWidth(160);action->setDefaultWidget(value);menu->addAction(action);connect(value,&QDoubleSpinBox::editingFinished,this,[this,t,value]{const auto state=project_->tracks[t];if(gainChanged(value,state.gain))emit trackChanged(t,state.muted,state.solo,state.locked,amplitude(value->value()));});menu->popup(gain->mapToGlobal(QPoint(0,gain->height())));});}
    layoutTrackControls();
    edgeTimer_.setInterval(30);
    connect(&edgeTimer_,&QTimer::timeout,this,[this]{
        if(drag_!=Drag::Seek)return;
        const int delta=mouseX_<header+24?-24:mouseX_>viewport()->width()-24?24:0;
        if(delta){scrollBy(delta);dragSeek();}
    });
}
void Timeline::setProject(const Project* p){project_=p;const auto before=markers_;std::erase_if(markers_,[&](const auto& id){return !p||std::none_of(p->markers.begin(),p->markers.end(),[&](const auto& m){return m.id==id;});});
    auto regions=p?p->regions(rangeTarget_):std::vector<Region>{};
    if(regions!=regions_&&drag_==Drag::Range){drag_=Drag::None;rangeAnchor_=rangeEnd_=-1;}
    regions_=std::move(regions);sortedMarkers_=p?p->markers:std::vector<Marker>{};
    std::stable_sort(sortedMarkers_.begin(),sortedMarkers_.end(),[](const auto& a,const auto& b){return a.position<b.position;});
    if(p&&std::none_of(p->clips.begin(),p->clips.end(),[&](const auto& c){return c.id==selected_;}))selected_={};
    scrollRange();refreshTrackControls();viewport()->update();if(before!=markers_)emit markersSelected();}
void Timeline::setTool(Tool tool){tool_=tool;edgeTimer_.stop();dragging_.reset();drag_=Drag::None;razorPosition_=-1;razorClips_.clear();viewport()->setCursor(tool==Tool::Select?Qt::ArrowCursor:Qt::CrossCursor);viewport()->update();}
void Timeline::setRangeTarget(RangeTarget target){razorClips_.clear();rangeTarget_=target;regions_=project_?project_->regions(target):std::vector<Region>{};if(drag_==Drag::Range)drag_=Drag::None;rangeAnchor_=rangeEnd_=-1;viewport()->update();}
int Timeline::regionAt(int frame)const{const auto it=std::upper_bound(regions_.begin(),regions_.end(),frame,[](int f,const auto& r){return f<r.span.end.value;});return it!=regions_.end()&&frame>=it->span.start.value?int(it-regions_.begin()):-1;}
void Timeline::pickRegions(int last){
    if(!project_||rangeAnchor_<0||last<0||rangeAnchor_>=int(regions_.size())||last>=int(regions_.size()))return;
    const int first=std::min(rangeAnchor_,last),end=std::max(rangeAnchor_,last);
    const auto issue=project_->rangeIssue({regions_[first].span.start,regions_[end].span.end},rangeTarget_);
    if(!issue.isEmpty()){emit interactionRejected(issue);return;}
    emit rangePicked(regions_[first].span.start.value,regions_[end].span.end.value);
    if(first!=end)emit rangeCreated(regions_[first].span.start.value,regions_[end].span.end.value);
}
void Timeline::setPosition(int frame,bool playing){position_=frame;if(drag_!=Drag::Seek){targetPosition_=frame;pending_=false;}else pending_=frame!=targetPosition_;
    if(playing&&follow_&&drag_==Drag::None){const double x=xAt(frame);if(x>viewport()->width()-48||x<header+24)scrollBy(int(x-(header+48)));}viewport()->update();}
void Timeline::setTarget(int frame){targetPosition_=frame;pending_=true;viewport()->update();}
void Timeline::scrollBy(int pixels){autoScroll_=true;horizontalScrollBar()->setValue(horizontalScrollBar()->value()+pixels);autoScroll_=false;}
void Timeline::resumeFollow(){follow_=true;scrollBy(int(xAt(targetPosition_)-(header+48)));emit followChanged(true);}
void Timeline::setSelected(ClipId id){selected_=id;viewport()->update();}
void Timeline::zoom(double factor){scale_=std::clamp(scale_*factor,.05,24.0);scrollRange();viewport()->update();}
void Timeline::scrollRange(){int length=project_?project_->length().value:0;if(project_)for(const auto& m:project_->markers)length=std::max(length,m.position.value);autoScroll_=true;horizontalScrollBar()->setRange(0,std::max(0,int(std::max(240,length+60)*scale_)-viewport()->width()+header));horizontalScrollBar()->setPageStep(viewport()->width()-header);autoScroll_=false;verticalScrollBar()->setRange(0,std::max(0,(project_?int(project_->savedRanges.size()):0)+1-std::max(1,(viewport()->height()-regionY-regionHeight)/26)));verticalScrollBar()->setPageStep(std::max(1,(viewport()->height()-regionY-regionHeight)/26));}
void Timeline::resizeEvent(QResizeEvent* event){QAbstractScrollArea::resizeEvent(event);scrollRange();layoutTrackControls();}
int Timeline::frameAt(double x)const{return std::max(0,int(std::round((x-header+horizontalScrollBar()->value())/scale_)));}
double Timeline::xAt(int frame)const{return header+frame*scale_-horizontalScrollBar()->value();}
QRectF Timeline::clipRect(const Clip& clip)const{return {xAt(clip.start.value),double(ruler+int(clip.track)*lane+7),clip.duration.value*scale_,double(lane-14)};}
int Timeline::snap(int frame)const
{
    if(!project_)return frame;
    int result=frame;double distance=8/scale_;
    auto consider=[&](int target){if(std::abs(target-frame)<distance){result=target;distance=std::abs(target-frame);}};
    consider(0);consider(position_);
    for(const auto& m:project_->markers)consider(m.position.value);
    for(const auto& c:project_->clips)if(c.id!=selected_ && (!dragging_||dragging_->link.isNull()||c.link!=dragging_->link)){consider(c.start.value);consider(c.end().value);}
    return result;
}
void Timeline::paintEvent(QPaintEvent*)
{
    QPainter p(viewport());p.fillRect(viewport()->rect(),QColor("#161b24"));p.setFont(QFont("Microsoft YaHei UI",9));
    for(int t=0;t<3;++t){p.fillRect(header,ruler+t*lane,viewport()->width()-header,lane,QColor((t%2)?"#202631":"#1b212b"));p.setPen(QColor("#303b49"));p.drawLine(header,ruler+(t+1)*lane,viewport()->width(),ruler+(t+1)*lane);}
    p.save();p.setClipRect(header,0,viewport()->width()-header,viewport()->height());
    const int spacing=std::max(1,int(std::ceil(80/(scale_*30))))*30;
    for(int f=frameAt(header)/spacing*spacing;xAt(f)<viewport()->width();f+=spacing){p.setPen(QColor("#8493a7"));p.drawText(QPointF(xAt(f)+3,20),QString("%1:%2").arg(f/1800,2,10,QChar('0')).arg(f/30%60,2,10,QChar('0')));p.setPen(QColor("#303b49"));p.drawLine(QPointF(xAt(f),26),QPointF(xAt(f),ruler+3*lane));}
    if(project_&&project_->range){auto r=*project_->range;p.fillRect(QRectF(xAt(r.start.value),ruler+int(rangeTarget_.track)*lane,(r.end.value-r.start.value)*scale_,lane),QColor(68,170,210,48));}
    if(project_)for(const auto& c:project_->clips){auto rect=clipRect(c);if(rect.right()<header||rect.left()>viewport()->width())continue;
        p.setPen(QPen(c.id==selected_?QColor("#f1cf74"):QColor("#466180"),c.id==selected_?2:1));p.setBrush(QColor(c.track==Track::Video?"#345d85":"#35695b"));p.drawRoundedRect(rect,4,4);
        if(c.track==rangeTarget_.track&&(rangeTarget_.scope!=RangeScope::Clip||c.id==rangeTarget_.clip)){
            if(project_->range){const auto& r=*project_->range;const auto active=QRectF(xAt(r.start.value),rect.top()+2,(r.end.value-r.start.value)*scale_,rect.height()-4).intersected(rect.adjusted(2,2,-2,-2));p.fillRect(active,QColor(100,214,240,70));}
            p.setPen(QPen(QColor("#8cc5d8"),1,Qt::DashLine));
            for(auto it=std::lower_bound(regions_.begin(),regions_.end(),std::max(c.start.value,frameAt(header)),[](const auto& r,int f){return r.span.start.value<f;});it!=regions_.end()&&it->span.start<c.end()&&xAt(it->span.start.value)<viewport()->width();++it)
                if(it->span.start>c.start)p.drawLine(QPointF(xAt(it->span.start.value),rect.top()+2),QPointF(xAt(it->span.start.value),rect.bottom()-2));
        }
        p.save();p.setClipRect(rect.adjusted(6,2,-6,-2));p.setPen(Qt::white);p.drawText(rect.adjusted(8,4,-6,-2),Qt::AlignTop|Qt::AlignLeft,project_->asset(c.asset).path.section('/',-1).section('\\',-1));
        p.setPen(QColor("#c0d2de"));p.drawText(rect.adjusted(8,0,-6,-5),Qt::AlignBottom|Qt::AlignLeft,QString("%1f  %2%3").arg(c.duration.value).arg(c.link.isNull()?"":"↔ ").arg(c.effects.empty()?"":"◆ FX"));p.restore();
    }
    if(dragging_){auto ghost=*dragging_;if(drag_==Drag::Move)ghost.start.value+=delta_;if(drag_==Drag::Left){ghost.start.value+=delta_;ghost.duration.value-=delta_;}if(drag_==Drag::Right)ghost.duration.value+=delta_;p.setBrush(QColor(255,255,255,35));p.setPen(QPen(QColor("#f1cf74"),2,Qt::DashLine));p.drawRect(clipRect(ghost));}
    const int visibleStart=frameAt(header-8),visibleEnd=frameAt(viewport()->width()+8);
    if(project_)for(auto it=std::lower_bound(sortedMarkers_.begin(),sortedMarkers_.end(),visibleStart,[](const auto& m,int at){return m.position.value<at;});it!=sortedMarkers_.end()&&it->position.value<=visibleEnd;++it){const auto& m=*it;const auto x=xAt(drag_==Drag::Marker&&m.id==draggingMarker_?anchor_+delta_:m.position.value);
        const bool chosen=std::find(markers_.begin(),markers_.end(),m.id)!=markers_.end();
        p.setPen(QPen(chosen?Qt::white:QColor("#253244"),chosen?2:1));p.setBrush(m.position>project_->length()?QColor("#ef926d"):QColor("#d6b96c"));
        p.drawPolygon(QPolygonF{{x,20},{x+6,25},{x,30},{x-6,25}});
        if(chosen){p.setPen(Qt::white);p.drawText(QPointF(x+8,29),QString("%1%2").arg(m.position.value).arg(m.position>project_->length()?" 超界":""));}
    }
    // Only paint visible derived intervals; no graph or decoder per interval.
    for(auto it=std::lower_bound(regions_.begin(),regions_.end(),visibleStart,[](const auto& r,int at){return r.span.end.value<=at;});it!=regions_.end()&&it->span.start.value<=visibleEnd;++it){
        const auto& r=*it;const int i=int(it-regions_.begin());const bool active=project_&&project_->range&&r.span.start>=project_->range->start&&r.span.end<=project_->range->end;
        const bool dragging=drag_==Drag::Range&&i>=std::min(rangeAnchor_,rangeEnd_)&&i<=std::max(rangeAnchor_,rangeEnd_);
        QRectF area(xAt(r.span.start.value),regionY,(r.span.end.value-r.span.start.value)*scale_,regionHeight);
        p.setPen(QColor(active?"#70d5f2":"#70859d"));p.setBrush(QColor(active?(!r.content?"#465c74":"#286b86"):dragging?"#48627d":!r.content?"#202631":"#34445b"));p.drawRect(area);
        if(area.width()>40){p.setPen(QColor(r.content?"#e1e9f3":"#94a4b7"));p.drawText(area.adjusted(4,1,-4,-1),Qt::AlignCenter,p.fontMetrics().elidedText(r.content?QString("%1–%2").arg(r.span.start.value).arg(r.span.end.value):"空隙",Qt::ElideRight,int(area.width()-8)));}
    }
    if(project_){p.save();p.setClipRect(header,regionY+regionHeight+1,viewport()->width()-header,viewport()->height()-regionY-regionHeight-1);
        for(int i=0;i<int(project_->savedRanges.size());++i){const auto& r=project_->savedRanges[i];auto area=rangeLineRect(i);if(area.bottom()<regionY+regionHeight||area.top()>viewport()->height())continue;
            auto span=(r.id==draggingRange_&&(drag_==Drag::RangeLeft||drag_==Drag::RangeRight))?rangeGhost_:r.span;
            const auto color=project_->savedRangeIssue(r).isEmpty()?QColor::fromHsv((i*67+180)%360,115,235):QColor("#ed9576");
            const double y=area.center().y(),left=xAt(span.start.value),right=xAt(span.end.value);p.setPen(QPen(color,r.id==rangeLine_?3:1.5));p.drawLine(QPointF(left,y),QPointF(right,y));p.drawLine(QPointF(left,y-6),QPointF(left,y+6));p.drawLine(QPointF(right,y-6),QPointF(right,y+6));
            if(r.id==rangeLine_)p.fillRect(QRectF(left,y-10,right-left,20),QColor(100,214,240,35));
            p.drawText(QPointF(left+8,y-3),QString("%1  %2–%3").arg(r.name).arg(span.start.value).arg(span.end.value));
        }
        if(drag_==Drag::ExactRange){p.setPen(QPen(QColor("#70d5f2"),2));p.drawLine(QPointF(xAt(anchor_),viewport()->height()-12),QPointF(xAt(anchor_+delta_),viewport()->height()-12));}
        p.restore();
    }
    if(project_&&razorPosition_>=0&&!razorClips_.empty()&&tool_==Tool::Razor){
        for(const auto& affected:project_->clips)if(std::find(razorClips_.begin(),razorClips_.end(),affected.id)!=razorClips_.end()){const auto area=clipRect(affected);p.setPen(QPen(QColor("#ffad8c"),2,Qt::DashLine));p.drawLine(QPointF(xAt(razorPosition_),area.top()),QPointF(xAt(razorPosition_),area.bottom()));p.drawText(QPointF(xAt(razorPosition_)+5,area.top()+18),QString::number(razorPosition_));}
    }
    const double head=xAt(targetPosition_);p.setPen(QPen(QColor("#ff7972"),2,pending_?Qt::DashLine:Qt::SolidLine));p.drawLine(QPointF(head,0),QPointF(head,ruler+3*lane));
    p.setBrush(QColor("#ff7972"));p.drawPolygon(QPolygonF{{head-6,0},{head+6,0},{head+6,8},{head,14},{head-6,8}});
    if(pending_){p.setPen(QPen(QColor("#f1cf74"),1));p.drawLine(QPointF(xAt(position_),33),QPointF(xAt(position_),ruler+3*lane));}
    p.restore();
    p.fillRect(0,regionY,header,regionHeight,QColor("#252e3b"));p.setPen(QColor("#acd3e2"));p.drawText(QRect(8,regionY,header-12,regionHeight),Qt::AlignVCenter,"区间 / 范围");
    for(int t=0;t<3;++t){p.fillRect(0,ruler+t*lane,header,lane,QColor("#252e3b"));p.setPen(QColor("#d6e0ed"));const auto label=t==0?"V1  视频":t==1?"A1  原声":"A2  外部";p.drawText(QRect(10,ruler+t*lane+2,header-12,22),Qt::AlignVCenter,label);
    }
    if(!feedback_.isEmpty()){const QRect box(header+8,36,std::max(100,viewport()->width()-header-16),55);p.fillRect(box,QColor(90,42,32,245));p.setPen(QColor("#ffe1ca"));p.drawText(box.adjusted(8,4,-8,-4),Qt::AlignVCenter|Qt::TextWordWrap,feedback_);}

}
void Timeline::mousePressEvent(QMouseEvent* e)
{
    if(!project_)return;if(e->button()==Qt::RightButton){contextAt(e->position(),e->globalPosition().toPoint());return;}if(e->button()!=Qt::LeftButton)return;setFocus();mouseX_=e->position().x();anchor_=frameAt(mouseX_);delta_=0;
    if(e->position().x()<header){emit trackSelected(std::clamp((int(e->position().y())-ruler)/lane,0,2));return;}
    if(e->position().y()<=14&&std::abs(xAt(targetPosition_)-mouseX_)<=8){drag_=Drag::Seek;dragSeek();edgeTimer_.start();return;}
    if(tool_==Tool::Select&&e->position().y()>=regionY+regionHeight){
        const int row=rangeLineAt(e->position());markers_.clear();emit markersSelected();
        if(row>=0){const auto r=project_->savedRanges[row];rangeLine_=r.id;emit rangeLinePicked(r.id);draggingRange_=r.id;rangeGhost_=r.span;
            if(std::abs(xAt(r.span.start.value)-mouseX_)<=8)drag_=Drag::RangeLeft;else if(std::abs(xAt(r.span.end.value)-mouseX_)<=8)drag_=Drag::RangeRight;viewport()->update();return;}
        // Keep the clip target until release distinguishes a click from a range drag.
        clearTimeSelection();drag_=Drag::ExactRange;return;
    }
    if(tool_==Tool::Select&&e->position().y()>=regionY&&e->position().y()<regionY+regionHeight){
        markers_.clear();rangeLine_={};emit markersSelected();rangeAnchor_=rangeEnd_=regionAt(anchor_);if(rangeAnchor_<0){clearSelection();return;}
        drag_=Drag::Range;viewport()->update();return;
    }
    // Marker strip is separate from the playhead handle. The line has priority
    // over clip bodies and trim handles, so dragging it cannot move a clip.
    const Marker* nearest=markerAt(e->position());
    if(nearest&&tool_==Tool::Razor){emit markerSplitRequested(nearest->id);return;}
    if(nearest){const auto& m=*nearest;rangeLine_={};
        const auto it=std::find(markers_.begin(),markers_.end(),m.id);
        if(e->modifiers()&Qt::ControlModifier){if(it!=markers_.end())markers_.erase(it);else {if(markers_.size()==2)markers_.erase(markers_.begin());markers_.push_back(m.id);}}
        else markers_={m.id};
        draggingMarker_=m.id;anchor_=m.position.value;drag_=std::find(markers_.begin(),markers_.end(),m.id)!=markers_.end()?Drag::Marker:Drag::None;emit markersSelected();
        setTarget(std::min(m.position.value,std::max(0,project_->length().value-1)));emit seek(targetPosition_);viewport()->update();return;
    }
    if(tool_==Tool::Marker){if(e->position().y()<ruler)emit markerAdded(anchor_);return;}
    if(tool_==Tool::Razor){
        for(const auto& c:project_->clips)if(clipRect(c).contains(e->position())){
            if(anchor_<=c.start.value||anchor_>=c.end().value){emit interactionRejected("分割点须在片段内部。");return;}
            selected_=c.id;emit selectedClip(c.id,int(c.track));emit splitRequested(c.id,anchor_);return;
        }return;
    }
    if(e->position().y()<ruler||std::abs(xAt(targetPosition_)-mouseX_)<=7){if(e->position().y()<ruler){markers_.clear();rangeLine_={};emit selectionCleared();emit markersSelected();}drag_=Drag::Seek;dragSeek();edgeTimer_.start();return;}
    for(const auto& c:project_->clips)if(clipRect(c).contains(e->position())){
        clearSelection();selected_=c.id;emit selectedClip(c.id,int(c.track));dragging_=c;
        const auto rect=clipRect(c);drag_=e->position().x()-rect.left()<8?Drag::Left:rect.right()-e->position().x()<8?Drag::Right:Drag::Move;viewport()->update();return;
    }
    clearSelection();drag_=Drag::Seek;dragSeek();edgeTimer_.start();
}
void Timeline::dragSeek(){setTarget(std::clamp(frameAt(std::clamp(mouseX_,double(header),double(viewport()->width()))),0,std::max(0,project_->length().value-1)));emit seek(targetPosition_);}
void Timeline::mouseMoveEvent(QMouseEvent* e)
{
    mouseX_=e->position().x();
    if(drag_==Drag::ExactRange){delta_=frameAt(mouseX_)-anchor_;viewport()->update();return;}
    if(drag_==Drag::RangeLeft||drag_==Drag::RangeRight){if(drag_==Drag::RangeLeft)rangeGhost_.start={frameAt(mouseX_)};else rangeGhost_.end={frameAt(mouseX_)};viewport()->update();return;}
    if(drag_==Drag::Range){rangeEnd_=regionAt(frameAt(mouseX_));viewport()->update();return;}
    if(drag_==Drag::Seek){dragSeek();return;}
    if(drag_==Drag::Marker){delta_=frameAt(mouseX_)-anchor_;viewport()->update();return;}
    if(!dragging_){updateCursorAt(e->position());return;}
    const int raw=frameAt(e->position().x())-anchor_;
    const int edge=drag_==Drag::Right?dragging_->end().value:dragging_->start.value;
    delta_=snap(edge+raw)-edge;viewport()->update();
}
void Timeline::mouseReleaseEvent(QMouseEvent* e)
{
    edgeTimer_.stop();mouseX_=e->position().x();
    if(e->button()!=Qt::LeftButton)return;
    if(drag_==Drag::ExactRange){
        const int end=frameAt(mouseX_);
        if(end!=anchor_)emit rangeCreated(std::min(anchor_,end),std::max(anchor_,end));
        else clearSelection();
    }
    if(drag_==Drag::RangeLeft||drag_==Drag::RangeRight)emit rangeLineChanged(draggingRange_,rangeGhost_.start.value,rangeGhost_.end.value);
    if(drag_==Drag::Seek)dragSeek();
    if(drag_==Drag::Marker&&delta_!=0)emit markerMoved(draggingMarker_,anchor_+delta_);
    if(drag_==Drag::Range)pickRegions(regionAt(frameAt(mouseX_)));
    if(dragging_&&delta_!=0){auto c=*dragging_;if(drag_==Drag::Move)emit moved(c.id,c.start.value+delta_);else emit trimmed(c.id,c.start.value+(drag_==Drag::Left?delta_:0),c.end().value+(drag_==Drag::Right?delta_:0));}
    dragging_.reset();drag_=Drag::None;viewport()->update();
}
void Timeline::updateCursorAt(const QPointF& point){
    razorPosition_=-1;razorClips_.clear();
    if(point.y()<=14&&std::abs(xAt(targetPosition_)-point.x())<=8){viewport()->setCursor(Qt::SizeHorCursor);viewport()->update();return;}
    if(project_){const int row=rangeLineAt(point);if(row>=0){const auto& r=project_->savedRanges[row];viewport()->setToolTip(QString("%1 · [%2, %3) 帧 · %4–%5 秒\n拖动端点调整；右键操作").arg(r.name).arg(r.span.start.value).arg(r.span.end.value).arg(r.span.start.value/30.,0,'f',3).arg(r.span.end.value/30.,0,'f',3));viewport()->setCursor(Qt::SizeHorCursor);viewport()->update();return;}viewport()->setToolTip({});}
    if(tool_==Tool::Razor&&project_){
        const auto preview=[&](const RangeTarget& target,int frame){
            razorPosition_=frame;razorClips_=project_->splitTargets(target,{frame});const auto targets=target.targets();
            const bool locked=std::any_of(targets.begin(),targets.end(),[&](auto t){return project_->tracks[int(t)].locked;})
                ||std::any_of(razorClips_.begin(),razorClips_.end(),[&](auto id){return project_->tracks[int(project_->clip(id).track)].locked;});
            viewport()->setCursor(razorClips_.empty()||locked?Qt::ForbiddenCursor:Qt::CrossCursor);viewport()->update();
        };
        if(const auto* m=markerAt(point)){preview(rangeTarget_,m->position.value);return;}
        for(const auto& c:project_->clips)if(clipRect(c).contains(point)){preview({RangeScope::Clip,c.track,c.id,{}},frameAt(point.x()));return;}
    }
    if(tool_==Tool::Select&&project_){for(const auto& c:project_->clips)if(clipRect(c).contains(point)){
        const auto area=clipRect(c);viewport()->setCursor(project_->tracks[int(c.track)].locked?Qt::ForbiddenCursor:point.x()-area.left()<8||area.right()-point.x()<8?Qt::SizeHorCursor:Qt::ArrowCursor);viewport()->update();return;
    }}
    viewport()->setCursor(tool_==Tool::Select?Qt::ArrowCursor:Qt::CrossCursor);viewport()->update();
}
void Timeline::leaveEvent(QEvent* event){razorPosition_=-1;razorClips_.clear();viewport()->update();QAbstractScrollArea::leaveEvent(event);}
void Timeline::wheelEvent(QWheelEvent* e){if(e->position().y()>regionY+regionHeight&&!(e->modifiers()&Qt::ControlModifier)&&verticalScrollBar()->maximum()>0){verticalScrollBar()->setValue(verticalScrollBar()->value()-(e->angleDelta().y()>0?1:-1));e->accept();return;}if(e->modifiers()&Qt::ControlModifier)zoom(e->angleDelta().y()>0?1.25:.8);else{const auto delta=e->pixelDelta().isNull()?e->angleDelta()/2:e->pixelDelta();horizontalScrollBar()->setValue(horizontalScrollBar()->value()-(delta.x()?delta.x():delta.y()));}e->accept();}
void Timeline::dragEnterEvent(QDragEnterEvent* e){if(e->mimeData()->hasFormat("application/x-localcut-asset"))e->acceptProposedAction();}
void Timeline::dragMoveEvent(QDragMoveEvent* e){if(e->mimeData()->hasFormat("application/x-localcut-asset"))e->acceptProposedAction();}
void Timeline::dropEvent(QDropEvent* e){if(e->mimeData()->hasFormat("application/x-localcut-asset")){const int track=std::clamp((int(e->position().y())-ruler)/lane,0,2);emit assetDropped(QUuid(QString::fromUtf8(e->mimeData()->data("application/x-localcut-asset"))),snap(frameAt(e->position().x())),track);e->acceptProposedAction();}}

void Timeline::clearTimeSelection(){markers_.clear();rangeLine_={};emit selectionCleared();emit markersSelected();viewport()->update();}
void Timeline::clearSelection(){
    selected_={};
    // Clip-derived intervals must disappear with selection; explicit track targets remain.
    if(rangeTarget_.scope==RangeScope::Clip){auto target=rangeTarget_;target.clip={};setRangeTarget(target);}
    clearTimeSelection();
}
void Timeline::showFeedback(const QString& text){feedback_=text;feedbackTimer_.start(6500);viewport()->update();}
void Timeline::layoutTrackControls(){for(int t=0;t<3;++t)if(trackControls_[t])trackControls_[t]->setGeometry(5,ruler+t*lane+32,90,28);}
void Timeline::refreshTrackControls(){if(!project_)return;for(int t=0;t<3;++t){const auto buttons=trackControls_[t]->findChildren<QToolButton*>(QString(),Qt::FindDirectChildrenOnly);const auto& s=project_->tracks[t];buttons[0]->setChecked(s.muted);buttons[1]->setChecked(s.solo);buttons[2]->setChecked(s.locked);if(t>0)viewport()->findChild<QToolButton*>(QString("trackGainButton%1").arg(t))->setText(QString("A%1 · %2 dB").arg(t).arg(decibels(s.gain),0,'f',1));}}
const Marker* Timeline::markerAt(const QPointF& point)const{const Marker* found=nullptr;double best=7.01;if(project_&&point.y()>=19&&point.y()<32)for(const auto& m:project_->markers){const auto d=std::abs(xAt(m.position.value)-point.x());if(d<best){best=d;found=&m;}}return found;}
QRectF Timeline::rangeLineRect(int i)const{if(!project_||i<0||i>=int(project_->savedRanges.size()))return {};const auto& r=project_->savedRanges[i];return {xAt(r.span.start.value)-8,double(regionY+regionHeight+4+(i-verticalScrollBar()->value())*26),std::max(16.,(r.span.end.value-r.span.start.value)*scale_+16),24};}
int Timeline::rangeLineAt(const QPointF& p)const{if(!project_||p.y()<regionY+regionHeight+4)return -1;const int i=int((p.y()-regionY-regionHeight-4)/26)+verticalScrollBar()->value();return i>=0&&i<int(project_->savedRanges.size())&&rangeLineRect(i).contains(p)?i:-1;}
void Timeline::contextMenuEvent(QContextMenuEvent* e){if(e->reason()==QContextMenuEvent::Keyboard)contextAt(viewport()->mapFromGlobal(QCursor::pos()),QCursor::pos());e->accept();}
void Timeline::contextAt(const QPointF& point,const QPoint& global){
    if(!project_)return;
    if(const auto* m=markerAt(point)){if(std::find(markers_.begin(),markers_.end(),m->id)==markers_.end())markers_={m->id};emit markersSelected();emit markerMenu(m->id,global);viewport()->update();return;}
    const int row=rangeLineAt(point);if(row>=0){markers_.clear();emit markersSelected();const auto r=project_->savedRanges[row];rangeLine_=r.id;emit rangeLinePicked(r.id);emit rangeMenu(r.id,r.span.start.value,r.span.end.value,global);return;}
    if(point.y()>=regionY&&point.y()<regionY+regionHeight){const int i=regionAt(frameAt(point.x()));if(i>=0){markers_.clear();emit markersSelected();const auto r=regions_[i];rangeLine_={};emit rangePicked(r.span.start.value,r.span.end.value);emit rangeMenu({},r.span.start.value,r.span.end.value,global);}return;}
    for(const auto& c:project_->clips)if(clipRect(c).contains(point)){const auto copy=c;clearSelection();selected_=copy.id;emit selectedClip(copy.id,int(copy.track));emit clipMenu(copy.id,frameAt(point.x()),global);viewport()->update();return;}
    clearSelection();
}
}
