#include "Timeline.h"
#include <QPainter>
#include <QMouseEvent>
#include <QScrollBar>
#include <QMimeData>
#include <algorithm>
#include <cmath>
namespace cut {
namespace {constexpr int header=100,ruler=32,lane=68;}
Timeline::Timeline(QWidget* parent):QAbstractScrollArea(parent)
{
    setMinimumHeight(270);setAcceptDrops(true);setMouseTracking(true);setFocusPolicy(Qt::StrongFocus);
    setVerticalScrollBarPolicy(Qt::ScrollBarAlwaysOff);setHorizontalScrollBarPolicy(Qt::ScrollBarAlwaysOn);
    connect(horizontalScrollBar(),&QScrollBar::valueChanged,viewport(),qOverload<>(&QWidget::update));
    connect(horizontalScrollBar(),&QScrollBar::valueChanged,this,[this]{if(!autoScroll_&&follow_){follow_=false;emit followChanged(false);}});
    edgeTimer_.setInterval(30);
    connect(&edgeTimer_,&QTimer::timeout,this,[this]{
        if(drag_!=Drag::Seek)return;
        const int delta=mouseX_<header+24?-24:mouseX_>viewport()->width()-24?24:0;
        if(delta){scrollBy(delta);dragSeek();}
    });
}
void Timeline::setProject(const Project* p){project_=p;const auto before=markers_;std::erase_if(markers_,[&](const auto& id){return !p||std::none_of(p->markers.begin(),p->markers.end(),[&](const auto& m){return m.id==id;});});scrollRange();viewport()->update();if(before!=markers_)emit markersSelected();}
void Timeline::setPosition(int frame,bool playing){position_=frame;if(drag_!=Drag::Seek){targetPosition_=frame;pending_=false;}else pending_=frame!=targetPosition_;
    if(playing&&follow_&&drag_==Drag::None){const double x=xAt(frame);if(x>viewport()->width()-48||x<header+24)scrollBy(int(x-(header+48)));}viewport()->update();}
void Timeline::setTarget(int frame){targetPosition_=frame;pending_=true;viewport()->update();}
void Timeline::scrollBy(int pixels){autoScroll_=true;horizontalScrollBar()->setValue(horizontalScrollBar()->value()+pixels);autoScroll_=false;}
void Timeline::resumeFollow(){follow_=true;scrollBy(int(xAt(targetPosition_)-(header+48)));emit followChanged(true);}
void Timeline::setSelected(ClipId id){selected_=id;viewport()->update();}
void Timeline::zoom(double factor){scale_=std::clamp(scale_*factor,.05,24.0);scrollRange();viewport()->update();}
void Timeline::scrollRange(){int length=project_?project_->length().value:0;if(project_)for(const auto& m:project_->markers)length=std::max(length,m.position.value);autoScroll_=true;horizontalScrollBar()->setRange(0,std::max(0,int(std::max(240,length+60)*scale_)-viewport()->width()+header));horizontalScrollBar()->setPageStep(viewport()->width()-header);autoScroll_=false;}
void Timeline::resizeEvent(QResizeEvent* event){QAbstractScrollArea::resizeEvent(event);scrollRange();}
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
    if(project_&&project_->range){auto r=*project_->range;p.fillRect(QRectF(xAt(r.start.value),24,(r.end.value-r.start.value)*scale_,ruler+3*lane-24),QColor(68,170,210,28));p.fillRect(QRectF(xAt(r.start.value),24,(r.end.value-r.start.value)*scale_,7),QColor("#59c7eb"));}
    if(project_)for(const auto& c:project_->clips){auto rect=clipRect(c);if(rect.right()<header||rect.left()>viewport()->width())continue;
        p.setPen(QPen(c.id==selected_?QColor("#f1cf74"):QColor("#466180"),c.id==selected_?2:1));p.setBrush(QColor(c.track==Track::Video?"#345d85":"#35695b"));p.drawRoundedRect(rect,4,4);
        p.save();p.setClipRect(rect.adjusted(6,2,-6,-2));p.setPen(Qt::white);p.drawText(rect.adjusted(8,4,-6,-2),Qt::AlignTop|Qt::AlignLeft,project_->asset(c.asset).path.section('/',-1).section('\\',-1));
        p.setPen(QColor("#c0d2de"));p.drawText(rect.adjusted(8,0,-6,-5),Qt::AlignBottom|Qt::AlignLeft,QString("%1f  %2%3").arg(c.duration.value).arg(c.link.isNull()?"":"↔ ").arg(c.effects.empty()?"":"◆ FX"));p.restore();
    }
    if(dragging_){auto ghost=*dragging_;if(drag_==Drag::Move)ghost.start.value+=delta_;if(drag_==Drag::Left){ghost.start.value+=delta_;ghost.duration.value-=delta_;}if(drag_==Drag::Right)ghost.duration.value+=delta_;p.setBrush(QColor(255,255,255,35));p.setPen(QPen(QColor("#f1cf74"),2,Qt::DashLine));p.drawRect(clipRect(ghost));}
    if(project_)for(const auto& m:project_->markers){const auto x=xAt(drag_==Drag::Marker&&m.id==draggingMarker_?anchor_+delta_:m.position.value);
        const bool chosen=std::find(markers_.begin(),markers_.end(),m.id)!=markers_.end();
        p.setPen(QPen(chosen?Qt::white:QColor("#253244"),chosen?2:1));p.setBrush(m.position>project_->length()?QColor("#ef926d"):QColor("#d6b96c"));
        p.drawPolygon(QPolygonF{{x,20},{x+6,25},{x,30},{x-6,25}});
        if(chosen){p.setPen(Qt::white);p.drawText(QPointF(x+8,29),QString("%1%2").arg(m.position.value).arg(m.position>project_->length()?" 超界":""));}
    }
    const double head=xAt(targetPosition_);p.setPen(QPen(QColor("#ff7972"),2,pending_?Qt::DashLine:Qt::SolidLine));p.drawLine(QPointF(head,0),QPointF(head,ruler+3*lane));
    p.setBrush(QColor("#ff7972"));p.drawPolygon(QPolygonF{{head-6,0},{head+6,0},{head+6,8},{head,14},{head-6,8}});
    if(pending_){p.setPen(QPen(QColor("#f1cf74"),1));p.drawLine(QPointF(xAt(position_),33),QPointF(xAt(position_),ruler+3*lane));}
    p.restore();
    for(int t=0;t<3;++t){p.fillRect(0,ruler+t*lane,header,lane,QColor("#252e3b"));p.setPen(QColor("#d6e0ed"));const auto label=t==0?"V1  视频":t==1?"A1  原声":"A2  外部";p.drawText(QRect(10,ruler+t*lane,header-12,lane-16),Qt::AlignVCenter,label);
        if(project_){const auto& s=project_->tracks[t];p.setPen(QColor("#f1cf74"));p.drawText(10,ruler+t*lane+55,QString("%1 %2 %3").arg(s.locked?"锁":"").arg(s.muted?"M":"").arg(s.solo?"S":""));}}
}
void Timeline::mousePressEvent(QMouseEvent* e)
{
    if(e->button()!=Qt::LeftButton||!project_)return;setFocus();mouseX_=e->position().x();anchor_=frameAt(mouseX_);delta_=0;
    if(e->position().x()<header)return;
    // Marker strip is separate from the playhead handle. The line has priority
    // over clip bodies and trim handles, so dragging it cannot move a clip.
    const Marker* nearest=nullptr;double markerDistance=7.01;
    if(e->position().y()>=19&&e->position().y()<32)for(const auto& m:project_->markers){const double distance=std::abs(xAt(m.position.value)-mouseX_);if(distance<markerDistance){nearest=&m;markerDistance=distance;}}
    if(nearest){const auto& m=*nearest;
        const auto it=std::find(markers_.begin(),markers_.end(),m.id);
        if(pairSelection_||(e->modifiers()&Qt::ControlModifier)){if(it!=markers_.end())markers_.erase(it);else {if(markers_.size()==2)markers_.erase(markers_.begin());markers_.push_back(m.id);}}
        else markers_={m.id};
        draggingMarker_=m.id;anchor_=m.position.value;drag_=Drag::Marker;emit markersSelected();
        setTarget(std::min(m.position.value,std::max(0,project_->length().value-1)));emit seek(targetPosition_);viewport()->update();return;
    }
    if(e->position().y()<ruler||std::abs(xAt(targetPosition_)-mouseX_)<=7){drag_=Drag::Seek;dragSeek();edgeTimer_.start();return;}
    for(const auto& c:project_->clips)if(clipRect(c).contains(e->position())){
        selected_=c.id;emit selectedClip(c.id,int(c.track));dragging_=c;
        const auto rect=clipRect(c);drag_=e->position().x()-rect.left()<8?Drag::Left:rect.right()-e->position().x()<8?Drag::Right:Drag::Move;viewport()->update();return;
    }
    drag_=Drag::Seek;dragSeek();edgeTimer_.start();
}
void Timeline::dragSeek(){setTarget(std::clamp(frameAt(std::clamp(mouseX_,double(header),double(viewport()->width()))),0,std::max(0,project_->length().value-1)));emit seek(targetPosition_);}
void Timeline::mouseMoveEvent(QMouseEvent* e)
{
    mouseX_=e->position().x();
    if(drag_==Drag::Seek){dragSeek();return;}
    if(drag_==Drag::Marker){delta_=frameAt(mouseX_)-anchor_;viewport()->update();return;}
    if(!dragging_)return;
    const int raw=frameAt(e->position().x())-anchor_;
    const int edge=drag_==Drag::Right?dragging_->end().value:dragging_->start.value;
    delta_=snap(edge+raw)-edge;viewport()->update();
}
void Timeline::mouseReleaseEvent(QMouseEvent* e)
{
    edgeTimer_.stop();mouseX_=e->position().x();
    if(drag_==Drag::Seek)dragSeek();
    if(drag_==Drag::Marker&&delta_!=0)emit markerMoved(draggingMarker_,anchor_+delta_);
    if(dragging_&&delta_!=0){auto c=*dragging_;if(drag_==Drag::Move)emit moved(c.id,c.start.value+delta_);else emit trimmed(c.id,c.start.value+(drag_==Drag::Left?delta_:0),c.end().value+(drag_==Drag::Right?delta_:0));}
    dragging_.reset();drag_=Drag::None;viewport()->update();
}
void Timeline::wheelEvent(QWheelEvent* e){if(e->modifiers()&Qt::ControlModifier)zoom(e->angleDelta().y()>0?1.25:.8);else{const auto delta=e->pixelDelta().isNull()?e->angleDelta()/2:e->pixelDelta();horizontalScrollBar()->setValue(horizontalScrollBar()->value()-(delta.x()?delta.x():delta.y()));}e->accept();}
void Timeline::dragEnterEvent(QDragEnterEvent* e){if(e->mimeData()->hasFormat("application/x-localcut-asset"))e->acceptProposedAction();}
void Timeline::dragMoveEvent(QDragMoveEvent* e){if(e->mimeData()->hasFormat("application/x-localcut-asset"))e->acceptProposedAction();}
void Timeline::dropEvent(QDropEvent* e){if(e->mimeData()->hasFormat("application/x-localcut-asset")){const int track=std::clamp((int(e->position().y())-ruler)/lane,0,2);emit assetDropped(QUuid(QString::fromUtf8(e->mimeData()->data("application/x-localcut-asset"))),snap(frameAt(e->position().x())),track);e->acceptProposedAction();}}
}
