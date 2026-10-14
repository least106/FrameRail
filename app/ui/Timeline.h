#pragma once
#include "model/Project.h"
#include "RangeLayout.h"
#include <QAbstractScrollArea>
#include <QTimer>
class QPainter;
class QToolButton;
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
    void clearSelection();
    void clearTimeSelection();
    void setRangeLine(QUuid id){rangeLine_=id;viewport()->update();}
    void refreshTrackControls();
    QRectF rangeLineRect(int index)const;
    QRectF trackRect(int track)const;
    QRectF rangeStripRect()const;
    QPoint framePoint(int frame,int track)const {return {int(xAt(frame)),int(trackRect(track).center().y())};}
    void setCurrentTrack(int track);
    int currentTrack()const{return currentTrack_;}
    void beginRangeCreation();
    bool creatingRange()const{return creatingRange_;}
    void setAudioSelection(const QHash<AssetId,int>& choices){audioChoices_=choices;}
    std::optional<Placement> placementPreview()const{return placement_;}
signals:
    void seek(int frame);
    void selectedClip(QUuid id,int track);
    void moved(QUuid id,int start,int track);
    void trimmed(QUuid id,int start,int end);
    void assetDropped(QUuid asset,int position,int track);
    void markerMoved(QUuid id,int position);
    void markersSelected();
    void followChanged(bool enabled);
    void markerAdded(int position,int track);
    void trackReordered(int track,int beforeRow);
    void trackMenu(int track,QPoint global);
    void splitRequested(QUuid clip,int position);
    void markerSplitRequested(QUuid marker);
    void rangePicked(int start,int end);
    void interactionRejected(QString reason);
    void selectionCleared();
    void rangeCreated(int start,int end);
    void rangeLinePicked(QUuid id);
    void rangeLineChanged(QUuid id,int start,int end);
    void rangeMenu(QUuid id,int start,int end,QPoint global);
    void markerMenu(QUuid id,QPoint global);
    void clipMenu(QUuid id,int frame,QPoint global);
    void trackChanged(int track,bool muted,bool solo,bool locked,double gain);
    void trackSelected(int track);
protected:
    void paintEvent(QPaintEvent*)override;
    void resizeEvent(QResizeEvent*)override;
    void mousePressEvent(QMouseEvent*)override;
    void mouseMoveEvent(QMouseEvent*)override;
    void mouseDoubleClickEvent(QMouseEvent*)override;
    void mouseReleaseEvent(QMouseEvent*)override;
    void wheelEvent(QWheelEvent*)override;
    void dragEnterEvent(QDragEnterEvent*)override;
    void dragMoveEvent(QDragMoveEvent*)override;
    void dropEvent(QDropEvent*)override;
    void leaveEvent(QEvent*)override;
    void dragLeaveEvent(QDragLeaveEvent*)override;
    void contextMenuEvent(QContextMenuEvent*)override;
private:
    int frameAt(double x) const;
    double xAt(int frame) const;
    QRectF clipRect(const Clip& clip) const;
    int snap(int frame,int track=-1) const;
    int snapMarker(int frame,Track track)const;
    int reorderRowAt(double y)const;
    void drawMarkers(QPainter& painter);
    void scrollRange();
    void dragSeek();
    void scrollBy(int pixels);
    int regionAt(int frame)const;
    void pickRegions(int last);
    void updateCursorAt(const QPointF& point);
    void contextAt(const QPointF& point,const QPoint& global);
    const Marker* markerAt(const QPointF& point)const;
    int rangeLineAt(const QPointF& point)const;
    void layoutTrackControls();
    void rebuildRangeLayout();
    int trackAt(const QPointF& point)const;
    int assetDropTrack(const QPointF& point)const; // -1: new audio; -2: invalid area.
    int lineAt(const QPointF& point)const;
    double lineY(int row)const;
    void updatePlacement();
    void drawRanges(QPainter& painter);
    struct DisplayRange {Range span; int saved=-1,region=-1;};
    std::vector<DisplayRange> lines_;
    RangeLayout rangeLayout_;
    int currentTrack_=-1,rangeScroll_=0,hoverLine_=-1;
    bool creatingRange_=false;
    std::optional<Placement> placement_;
    QString placementIssue_;
    QPointF clipDragStart_;
    int moveTrack_=-1;
    bool moveGesture_=false;
    QHash<AssetId,int> audioChoices_;
    const Project* project_=nullptr; // Borrowed from Editor's stable History member.
    ClipId selected_;
    std::optional<Clip> dragging_;
    enum class Drag { None,Seek,Move,Left,Right,Marker,Range,ExactRange,RangeLeft,RangeRight,TrackOrder } drag_=Drag::None;
    std::vector<MarkerId> markers_;
    MarkerId draggingMarker_;
    QTimer edgeTimer_,blankClickTimer_;
    double mouseX_=0,mouseY_=0;
    QPointF trackDragStart_;
    int draggingTrack_=-1,reorderRow_=-1;
    bool follow_=true,autoScroll_=false,pending_=false;
    Tool tool_=Tool::Select;
    RangeTarget rangeTarget_;
    std::vector<Region> regions_;
    std::vector<Marker> sortedMarkers_;
    int rangeAnchor_=-1,rangeEnd_=-1,razorPosition_=-1;
    std::vector<ClipId> razorClips_;
    QUuid rangeLine_,draggingRange_;
    Range rangeGhost_;
    std::vector<QWidget*> trackControls_;
    std::vector<QToolButton*> gainControls_;
    std::vector<Track> liveTrackIds_;
    std::vector<bool> trackVideoTypes_; // Ordered types determine labels and available controls.
    int targetPosition_=0;
    int position_=0,anchor_=0,delta_=0;
    double scale_=3;
};
}
