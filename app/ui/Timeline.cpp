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
}
void Timeline::setProject(const Project* p){project_=p;scrollRange();viewport()->update();}
void Timeline::setPosition(int frame){position_=frame;viewport()->update();}
void Timeline::setSelected(ClipId id){selected_=id;viewport()->update();}
void Timeline::zoom(double factor){scale_=std::clamp(scale_*factor,.05,24.0);scrollRange();viewport()->update();}
void Timeline::scrollRange(){horizontalScrollBar()->setRange(0,std::max(0,int((project_?std::max(240,project_->length().value+60):240)*scale_)-viewport()->width()+header));horizontalScrollBar()->setPageStep(viewport()->width()-header);}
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
    p.setPen(QPen(QColor("#ff7972"),2));p.drawLine(QPointF(xAt(position_),0),QPointF(xAt(position_),ruler+3*lane));p.restore();
    for(int t=0;t<3;++t){p.fillRect(0,ruler+t*lane,header,lane,QColor("#252e3b"));p.setPen(QColor("#d6e0ed"));const auto label=t==0?"V1  视频":t==1?"A1  原声":"A2  外部";p.drawText(QRect(10,ruler+t*lane,header-12,lane-16),Qt::AlignVCenter,label);
        if(project_){const auto& s=project_->tracks[t];p.setPen(QColor("#f1cf74"));p.drawText(10,ruler+t*lane+55,QString("%1 %2 %3").arg(s.locked?"锁":"").arg(s.muted?"M":"").arg(s.solo?"S":""));}}
}
void Timeline::mousePressEvent(QMouseEvent* e)
{
    if(e->button()!=Qt::LeftButton||!project_)return;setFocus();anchor_=frameAt(e->position().x());delta_=0;
    if(e->position().x()<header)return;
    for(const auto& c:project_->clips)if(clipRect(c).contains(e->position())){
        selected_=c.id;emit selectedClip(c.id,int(c.track));dragging_=c;
        const auto rect=clipRect(c);drag_=e->position().x()-rect.left()<8?Drag::Left:rect.right()-e->position().x()<8?Drag::Right:Drag::Move;viewport()->update();return;
    }
    drag_=Drag::Seek;emit seek(std::clamp(anchor_,0,std::max(0,project_->length().value-1)));
}
void Timeline::mouseMoveEvent(QMouseEvent* e)
{
    if(drag_==Drag::Seek){emit seek(std::clamp(frameAt(e->position().x()),0,std::max(0,project_->length().value-1)));return;}
    if(!dragging_)return;
    const int raw=frameAt(e->position().x())-anchor_;
    const int edge=drag_==Drag::Right?dragging_->end().value:dragging_->start.value;
    delta_=snap(edge+raw)-edge;viewport()->update();
}
void Timeline::mouseReleaseEvent(QMouseEvent*)
{
    if(dragging_&&delta_!=0){auto c=*dragging_;if(drag_==Drag::Move)emit moved(c.id,c.start.value+delta_);else emit trimmed(c.id,c.start.value+(drag_==Drag::Left?delta_:0),c.end().value+(drag_==Drag::Right?delta_:0));}
    dragging_.reset();drag_=Drag::None;viewport()->update();
}
void Timeline::wheelEvent(QWheelEvent* e){if(e->modifiers()&Qt::ControlModifier){zoom(e->angleDelta().y()>0?1.25:.8);e->accept();}else QAbstractScrollArea::wheelEvent(e);}
void Timeline::dragEnterEvent(QDragEnterEvent* e){if(e->mimeData()->hasFormat("application/x-localcut-asset"))e->acceptProposedAction();}
void Timeline::dragMoveEvent(QDragMoveEvent* e){if(e->mimeData()->hasFormat("application/x-localcut-asset"))e->acceptProposedAction();}
void Timeline::dropEvent(QDropEvent* e){if(e->mimeData()->hasFormat("application/x-localcut-asset")){const int track=std::clamp((int(e->position().y())-ruler)/lane,0,2);emit assetDropped(QUuid(QString::fromUtf8(e->mimeData()->data("application/x-localcut-asset"))),snap(frameAt(e->position().x())),track);e->acceptProposedAction();}}
}
