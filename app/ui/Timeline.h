#pragma once
#include "model/Project.h"
#include <QAbstractScrollArea>
#include <QTimer>
namespace cut {
class Timeline final:public QAbstractScrollArea {
    Q_OBJECT
public:
    enum class Tool { Select, Razor, Marker };
    explicit Timeline(QWidget* parent=nullptr);
    void setProject(const Project* project);
    void setPosition(int frame,bool playing=false);
    void setTarget(int frame);
    void resumeFollow();
    bool following()const{return follow_;}
    bool pending()const{return pending_;}
    const std::vector<MarkerId>& selectedMarkers()const{return markers_;}
    void setTool(Tool tool);
    Tool tool()const{return tool_;}
    void setRangeTarget(RangeTarget target);
    const std::vector<Region>& regions()const{return regions_;}
    void setSelected(ClipId id);
    ClipId selected() const{return selected_;}
    void zoom(double factor);
signals:
    void seek(int frame);
    void selectedClip(QUuid id,int track);
    void moved(QUuid id,int start);
    void trimmed(QUuid id,int start,int end);
    void assetDropped(QUuid asset,int position,int track);
    void markerMoved(QUuid id,int position);
    void markersSelected();
    void followChanged(bool enabled);
    void markerAdded(int position);
    void splitRequested(QUuid clip,int position);
    void rangePicked(int start,int end);
    void interactionRejected(QString reason);
protected:
    void paintEvent(QPaintEvent*)override;
    void resizeEvent(QResizeEvent*)override;
    void mousePressEvent(QMouseEvent*)override;
    void mouseMoveEvent(QMouseEvent*)override;
    void mouseReleaseEvent(QMouseEvent*)override;
    void wheelEvent(QWheelEvent*)override;
    void dragEnterEvent(QDragEnterEvent*)override;
    void dragMoveEvent(QDragMoveEvent*)override;
    void dropEvent(QDropEvent*)override;
    void leaveEvent(QEvent*)override;
private:
    int frameAt(double x) const;
    double xAt(int frame) const;
    QRectF clipRect(const Clip& clip) const;
    int snap(int frame) const;
    void scrollRange();
    void dragSeek();
    void scrollBy(int pixels);
    int regionAt(int frame)const;
    void pickRegions(int last);
    void updateCursorAt(const QPointF& point);
    const Project* project_=nullptr; // Borrowed from Editor's stable History member.
    ClipId selected_;
    std::optional<Clip> dragging_;
    enum class Drag { None,Seek,Move,Left,Right,Marker,Range } drag_=Drag::None;
    std::vector<MarkerId> markers_;
    MarkerId draggingMarker_;
    QTimer edgeTimer_;
    double mouseX_=0;
    bool follow_=true,autoScroll_=false,pending_=false;
    Tool tool_=Tool::Select;
    RangeTarget rangeTarget_;
    std::vector<Region> regions_;
    std::vector<Marker> sortedMarkers_;
    int rangeAnchor_=-1,rangeEnd_=-1,razorPosition_=-1;
    ClipId razorClip_;
    int targetPosition_=0;
    int position_=0,anchor_=0,delta_=0;
    double scale_=3;
};
}
