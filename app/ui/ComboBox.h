#pragma once
#include <QComboBox>
#include <QPainter>
#include <QStyleOptionComboBox>
namespace cut {
class ComboBox final:public QComboBox {
public:explicit ComboBox(QWidget* parent=nullptr):QComboBox(parent){
    setSizeAdjustPolicy(QComboBox::AdjustToMinimumContentsLengthWithIcon);setMinimumContentsLength(10);setMinimumHeight(30);
    setSizePolicy(QSizePolicy::Expanding,QSizePolicy::Fixed);
}
    QRect arrowRect()const{return {width()-29,1,28,height()-2};}
protected:void paintEvent(QPaintEvent*)override{
    QPainter p(this);p.setRenderHint(QPainter::Antialiasing);const auto arrow=arrowRect();
    const QColor edge(!isEnabled()?"#718095":hasFocus()?"#70d5f2":underMouse()?"#92b2ce":"#61758e");
    p.setPen(QPen(edge,hasFocus()?2:1));p.setBrush(QColor("#161b24"));p.drawRoundedRect(QRectF(rect()).adjusted(1,1,-1,-1),3,3);
    p.fillRect(arrow.adjusted(0,1,-1,-1),QColor(isEnabled()?"#34445b":"#293341"));p.setPen(edge);p.drawLine(arrow.topLeft(),arrow.bottomLeft());
    const auto center=QPointF(arrow.center());p.setPen(QPen(QColor(isEnabled()?"#e2f3ff":"#a7b5c6"),2,Qt::SolidLine,Qt::RoundCap,Qt::RoundJoin));
    p.drawPolyline(QPolygonF{{center.x()-4,center.y()-2},{center.x(),center.y()+2},{center.x()+4,center.y()-2}});
    p.setPen(QColor(isEnabled()?"#dce5ef":"#a7b5c6"));p.setFont(font());
    const QRect text(9,1,std::max(0,arrow.left()-17),height()-2);p.drawText(text,Qt::AlignVCenter,fontMetrics().elidedText(currentText(),Qt::ElideRight,text.width()));
}
};
}
