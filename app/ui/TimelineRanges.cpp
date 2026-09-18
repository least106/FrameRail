#include "Timeline.h"
#include <QPainter>
#include <QPainterPath>
#include <QScrollBar>
#include <algorithm>
#include <cmath>
namespace cut {
namespace {constexpr int header=100,ruler=32,lane=68,step=14;}
QRectF Timeline::trackRect(int track)const {
    static const Project empty;const auto& order=project_?project_->trackOrder:empty.trackOrder;
    double y=ruler-verticalScrollBar()->value();
    for(auto id:order){if(int(id)==track)return {0,y,double(viewport()->width()),lane};y+=lane;if(int(id)==currentTrack_)y+=std::clamp(rangeLayout_.depth*step+24,42,108);}
    return {};
}
QRectF Timeline::rangeStripRect()const {
    if(currentTrack_<0)return {};const auto track=trackRect(currentTrack_);return {0,track.bottom(),double(viewport()->width()),double(std::clamp(rangeLayout_.depth*step+24,42,108))};
}
int Timeline::trackAt(const QPointF& point)const {
    if(!project_||point.y()<ruler)return -1;for(int t=0;t<int(project_->tracks.size());++t)if(trackRect(t).contains(point))return t;return -1;
}
void Timeline::setCurrentTrack(int track){if(currentTrack_==track)return;currentTrack_=track;rangeScroll_=0;hoverLine_=-1;rebuildRangeLayout();scrollRange();layoutTrackControls();viewport()->update();}
void Timeline::beginRangeCreation(){if(currentTrack_<0)return;setTool(Tool::Select);creatingRange_=true;viewport()->setCursor(Qt::CrossCursor);viewport()->update();}
void Timeline::rebuildRangeLayout(){
    lines_.clear();hoverLine_=-1;
    if(project_&&currentTrack_>=0){
        // Display depends on the selected track; the explicit write targets stay intact.
        if(int(rangeTarget_.track)==currentTrack_)for(int i=0;i<int(regions_.size());++i)lines_.push_back({regions_[i].span,-1,i});
        for(int i=0;i<int(project_->savedRanges.size());++i){const auto& r=project_->savedRanges[i];const auto targets=r.target.targets();if(std::find(targets.begin(),targets.end(),Track(currentTrack_))==targets.end())continue;
            auto same=std::find_if(lines_.begin(),lines_.end(),[&](const auto& line){return line.span==r.span&&(line.saved<0?rangeTarget_.sameTargets(r.target):project_->savedRanges[line.saved].target.sameTargets(r.target));});
            if(same==lines_.end())lines_.push_back({r.span,i,-1});else if(same->saved<0)same->saved=i;
        }
    }
    std::vector<Range> spans;for(const auto& line:lines_)spans.push_back(line.span);rangeLayout_=layoutRanges(spans);rangeScroll_=std::clamp(rangeScroll_,0,std::max(0,rangeLayout_.depth-6));
}
double Timeline::lineY(int row)const{return rangeStripRect().top()+12+(row-rangeScroll_)*step;}
int Timeline::lineAt(const QPointF& point)const {
    if(point.x()<header||!rangeStripRect().contains(point))return -1;
    double best=6.01;int found=-1;
    for(int i=0;i<int(lines_.size());++i)for(const auto& piece:rangeLayout_.lines[i]){
        if(piece.row<rangeScroll_||piece.row>=rangeScroll_+6)continue;
        const double left=xAt(piece.span.start.value),right=xAt(piece.span.end.value);
        if(point.x()<left-4||point.x()>right+4)continue;
        double distance=std::hypot(std::max({left-point.x(),0.,point.x()-right}),point.y()-lineY(piece.row));
        // A true saved-range endpoint wins over a neighbour's interior connector.
        if(lines_[i].saved>=0&&distance<=6&&(std::abs(point.x()-xAt(lines_[i].span.start.value))<3||std::abs(point.x()-xAt(lines_[i].span.end.value))<3))distance-=2;
        if(distance<best||(distance==best&&point.x()>=left&&point.x()<right)){best=distance;found=i;}
    }return found;
}
int Timeline::rangeLineAt(const QPointF& point)const{const int hit=lineAt(point);return hit>=0?lines_[hit].saved:-1;}
QRectF Timeline::rangeLineRect(int saved)const {
    for(int i=0;i<int(lines_.size());++i)if(lines_[i].saved==saved)for(const auto& part:rangeLayout_.lines[i])if(part.row>=rangeScroll_&&part.row<rangeScroll_+6)return {xAt(part.span.start.value),lineY(part.row)-6,std::max(1.,(part.span.end.value-part.span.start.value)*scale_),12};return {};
}
void Timeline::drawRanges(QPainter& p){
    if(currentTrack_<0)return;p.save();const auto strip=rangeStripRect();p.setClipRect(QRectF(strip.left(),strip.top(),strip.width(),std::min(strip.height(),90.)).intersected(QRectF(header,ruler,viewport()->width()-header,viewport()->height()-ruler)));p.fillRect(strip,QColor("#1c2733"));
    for(int i=0;i<int(lines_.size());++i){const auto& line=lines_[i];const bool chosen=i==hoverLine_||(line.saved>=0?project_->savedRanges[line.saved].id==rangeLine_:project_->range&&*project_->range==line.span);QPainterPath path;bool first=true;
        for(const auto& part:rangeLayout_.lines[i]){const auto left=QPointF(xAt(part.span.start.value),lineY(part.row)),right=QPointF(xAt(part.span.end.value),lineY(part.row));if(first){path.moveTo(left);first=false;}else path.lineTo(left);path.lineTo(right);}
        const auto color=chosen?QColor("#f1cf74"):line.saved>=0?QColor::fromHsv((line.saved*67+180)%360,110,220):QColor("#8eb4c8");p.setPen(QPen(color,chosen?2.5:1.5));p.setBrush(Qt::NoBrush);p.drawPath(path);
        if(!rangeLayout_.lines[i].empty()){const auto& parts=rangeLayout_.lines[i];for(const auto point:{QPointF(xAt(line.span.start.value),lineY(parts.front().row)),QPointF(xAt(line.span.end.value),lineY(parts.back().row))}){p.drawLine(point+QPointF(0,-4),point+QPointF(0,4));if(chosen){p.setBrush(color);p.drawEllipse(point,2.5,2.5);}}}
    }
    if(drag_==Drag::ExactRange||drag_==Drag::RangeLeft||drag_==Drag::RangeRight){const int a=drag_==Drag::ExactRange?anchor_:rangeGhost_.start.value,b=drag_==Drag::ExactRange?anchor_+delta_:rangeGhost_.end.value;p.setPen(QPen(QColor("#70d5f2"),2,Qt::DashLine));p.drawLine(QPointF(xAt(a),strip.bottom()-8),QPointF(xAt(b),strip.bottom()-8));}
    if(rangeLayout_.depth>6){p.setClipping(false);p.setPen(QColor("#acd3e2"));p.drawText(strip.adjusted(header+4,0,-6,-2),Qt::AlignRight|Qt::AlignBottom,"滚轮查看重叠范围");}p.restore();
}
}
