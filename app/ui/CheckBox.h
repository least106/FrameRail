#pragma once
#include <QCheckBox>
#include <QPainter>
#include <QPainterPath>
#include <QStyleOptionButton>

namespace cut {
// Keep QCheckBox input and accessibility semantics; own only the dark-theme
// indicator so native Windows accent/animation cannot erase its checked state.
class CheckBox final : public QCheckBox {
public:
    using QCheckBox::QCheckBox;
protected:
    void paintEvent(QPaintEvent*) override {
        QStyleOptionButton option;initStyleOption(&option);
        QPainter painter(this);painter.setRenderHint(QPainter::Antialiasing);
        const QRectF indicator=style()->subElementRect(QStyle::SE_CheckBoxIndicator,&option,this);
        const QRectF box=indicator.adjusted(1,1,-1,-1);
        const bool checked=option.state&(QStyle::State_On|QStyle::State_NoChange);
        const bool enabled=option.state&QStyle::State_Enabled;
        const QColor accent(enabled?isDown()?"#45a7c7":"#70d5f2":"#8d9dab");
        const QColor border(enabled?underMouse()?"#b9eafa":"#a3b4c8":"#8391a3");
        painter.setPen(QPen(border,1.5));
        painter.setBrush(checked?accent:QColor(isDown()?"#36485c":"#161b24"));
        painter.drawRoundedRect(box,2,2);
        if(checked){
            painter.setPen(QPen(QColor("#142330"),2,Qt::SolidLine,Qt::RoundCap,Qt::RoundJoin));
            if(option.state&QStyle::State_NoChange)painter.drawLine(QPointF(box.left()+3,box.center().y()),QPointF(box.right()-3,box.center().y()));
            else {QPainterPath mark;mark.moveTo(box.left()+box.width()*.20,box.top()+box.height()*.52);mark.lineTo(box.left()+box.width()*.43,box.top()+box.height()*.75);mark.lineTo(box.left()+box.width()*.82,box.top()+box.height()*.26);painter.drawPath(mark);}
        }
        auto label=option;label.rect=style()->subElementRect(QStyle::SE_CheckBoxContents,&option,this);
        style()->drawControl(QStyle::CE_CheckBoxLabel,&label,&painter,this);
        if(option.state&QStyle::State_HasFocus){
            painter.setBrush(Qt::NoBrush);painter.setPen(QPen(QColor("#70d5f2"),1,Qt::DotLine));
            painter.drawRect(QRectF(style()->subElementRect(QStyle::SE_CheckBoxFocusRect,&option,this)).adjusted(0,0,-1,-1));
        }
    }
};
}
