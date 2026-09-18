#include "Timeline.h"
#include <QPainter>
#include <cmath>
namespace cut {
int Timeline::snapMarker(int frame,Track track)const {
    if(!project_)return frame;
    int result=frame;double distance=8./scale_;
    for(const auto& m:project_->markers)if(project_->markerApplies(m,track)){
        const double delta=std::abs(m.position.value-frame);if(delta<=distance){distance=delta;result=m.position.value;}
    }
    return result;
}
int Timeline::reorderRowAt(double y)const {
    for(int row=0;row<int(project_->trackOrder.size());++row)if(y<trackRect(int(project_->trackOrder[row])).center().y())return project_->trackDropRow(Track(draggingTrack_),row);
    return int(project_->trackOrder.size());
}
const Marker* Timeline::markerAt(const QPointF& point)const {
    if(!project_||point.x()<100)return nullptr;
    const Marker* found=nullptr;double best=7.01;const int track=trackAt(point);
    for(const auto& m:project_->markers){
        const bool ruler=point.y()>=19&&point.y()<32&&(!m.track||(currentTrack_>=0&&project_->markerApplies(m,Track(currentTrack_))));
        const bool lane=m.track&&track>=0&&point.y()<=trackRect(track).top()+12&&project_->markerApplies(m,Track(track));
        if(!ruler&&!lane)continue;const double distance=std::abs(xAt(m.position.value)-point.x());
        if(distance<best){best=distance;found=&m;}
    }
    return found;
}
void Timeline::drawMarkers(QPainter& p){
    const int first=frameAt(92),last=frameAt(viewport()->width()+8);
    if(!project_)return;
    for(auto it=std::lower_bound(sortedMarkers_.begin(),sortedMarkers_.end(),first,[](const auto& m,int f){return m.position.value<f;});it!=sortedMarkers_.end()&&it->position.value<=last;++it){
        const auto& m=*it;const double x=xAt(drag_==Drag::Marker&&m.id==draggingMarker_?anchor_+delta_:m.position.value);
        const bool chosen=std::find(markers_.begin(),markers_.end(),m.id)!=markers_.end();
        const auto color=m.position>project_->length()?QColor("#ef926d"):QColor("#d6b96c");
        const auto diamond=[&](double y){p.setPen(QPen(chosen?Qt::white:QColor("#253244"),chosen?2:1));p.setBrush(color);p.drawPolygon(QPolygonF{{x,y-5},{x+5,y},{x,y+5},{x-5,y}});};
        if(!m.track||(currentTrack_>=0&&project_->markerApplies(m,Track(currentTrack_))))diamond(25);
        if(m.track)for(auto t:project_->trackOrder)if(project_->markerApplies(m,t)){
            const auto area=trackRect(int(t));if(area.bottom()<32||area.top()>viewport()->height())continue;
            p.save();p.setClipRect(QRectF(100,32,viewport()->width()-100,viewport()->height()-32));p.setPen(QPen(color,chosen?2:1,Qt::DashLine));p.drawLine(QPointF(x,area.top()+11),QPointF(x,area.bottom()-2));diamond(area.top()+6);p.restore();
        }
    }
}
}
