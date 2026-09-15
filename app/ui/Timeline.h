#pragma once
#include "model/Project.h"
#include <QAbstractScrollArea>
namespace cut {
class Timeline final:public QAbstractScrollArea {
    Q_OBJECT
public:
    explicit Timeline(QWidget* parent=nullptr);
    void setProject(const Project* project);
    void setPosition(int frame);
    void setSelected(ClipId id);
    ClipId selected() const{return selected_;}
    void zoom(double factor);
signals:
    void seek(int frame);
    void selectedClip(QUuid id,int track);
    void moved(QUuid id,int start);
    void trimmed(QUuid id,int start,int end);
    void assetDropped(QUuid asset,int position,int track);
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
private:
    int frameAt(double x) const;
    double xAt(int frame) const;
    QRectF clipRect(const Clip& clip) const;
    int snap(int frame) const;
    void scrollRange();
    const Project* project_=nullptr; // Borrowed from Editor's stable History member.
    ClipId selected_;
    std::optional<Clip> dragging_;
    enum class Drag { None,Seek,Move,Left,Right } drag_=Drag::None;
    int position_=0,anchor_=0,delta_=0;
    double scale_=3;
};
}
