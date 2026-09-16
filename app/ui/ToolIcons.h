#pragma once
#include <QIcon>
#include <QPainter>
#include <QPainterPath>
namespace cut {
enum class ToolIcon { Select, Razor, Marker, Link, Unlink, Clear, Camera };
inline QIcon toolIcon(ToolIcon kind){
    QIcon icon;
    for(qreal dpr:{1.0,1.5,2.0,3.0}){
        QPixmap pixmap(QSize(int(24*dpr),int(24*dpr)));pixmap.setDevicePixelRatio(dpr);pixmap.fill(Qt::transparent);
        QPainter p(&pixmap);p.setRenderHint(QPainter::Antialiasing);p.setPen(QPen(QColor("#dcecf7"),1.8,Qt::SolidLine,Qt::RoundCap,Qt::RoundJoin));
        if(kind==ToolIcon::Select){p.setBrush(QColor("#dcecf7"));p.drawPolygon(QPolygonF{{5,3},{19,13},{12,14},{9,21}});}
        else if(kind==ToolIcon::Razor){p.drawPolygon(QPolygonF{{5,5},{17,5},{21,9},{9,21},{3,15}});p.drawLine(7,15,15,7);p.drawLine(11,19,19,11);}
        else if(kind==ToolIcon::Marker){p.drawPolygon(QPolygonF{{12,3},{20,11},{12,19},{4,11}});p.drawLine(12,19,12,23);}
        else if(kind==ToolIcon::Clear){p.drawLine(6,6,18,18);p.drawLine(6,18,18,6);}
        else if(kind==ToolIcon::Camera){p.drawRoundedRect(QRectF(2,7,20,14),2,2);p.drawEllipse(QPointF(12,14),4,4);p.drawPolyline(QPolygonF{{6,7},{8,3},{16,3},{18,7}});}
        else {p.save();p.translate(12,12);p.rotate(-35);p.drawRoundedRect(QRectF(-10,-4,12,8),4,4);p.drawRoundedRect(QRectF(-2,-4,12,8),4,4);p.restore();if(kind==ToolIcon::Unlink){p.setPen(QPen(QColor("#ffad8c"),2));p.drawLine(5,4,19,20);}}
        p.end();icon.addPixmap(pixmap);
    }
    return icon;
}
}
