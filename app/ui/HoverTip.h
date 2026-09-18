#pragma once
#include <QApplication>
#include <QAbstractItemView>
#include <QHelpEvent>
#include <QLabel>
#include <QPointer>
#include <QScreen>
#include <QToolTip>
#include <algorithm>
namespace cut {
inline QRect tooltipRect(QSize size,QPoint cursor,QRect screen){
    size.setWidth(std::min(size.width(),screen.width()));size.setHeight(std::min(size.height(),screen.height()));
    int x=std::clamp(cursor.x()-size.width()/2,screen.left(),screen.right()-size.width()+1),y=cursor.y()-size.height()-14;
    if(y<screen.top()){
        y=screen.top();
        if(cursor.x()+14+size.width()<=screen.right()+1)x=cursor.x()+14;
        else if(cursor.x()-14-size.width()>=screen.left())x=cursor.x()-14-size.width();
        else y=std::min(cursor.y()+20,screen.bottom()-size.height()+1);
    }
    return {QPoint(x,std::clamp(y,screen.top(),screen.bottom()-size.height()+1)),size};
}
class HoverTip final:public QObject {
public:
    explicit HoverTip(QWidget* owner):QObject(owner),owner_(owner){
        label_=new QLabel(owner,Qt::Tool|Qt::FramelessWindowHint|Qt::WindowDoesNotAcceptFocus|Qt::WindowTransparentForInput);
        label_->setObjectName("hoverTip");label_->setAttribute(Qt::WA_ShowWithoutActivating);label_->setAttribute(Qt::WA_TransparentForMouseEvents);label_->setTextFormat(Qt::PlainText);label_->setWordWrap(true);label_->setMargin(8);
        label_->setStyleSheet("QLabel{background:#303d4e;color:#eef4fb;border:1px solid #71869f;border-radius:4px;font-size:9pt;}");qApp->installEventFilter(this);
    }
protected:
    bool eventFilter(QObject* watched,QEvent* event)override{
        auto* widget=qobject_cast<QWidget*>(watched);if(!widget||!(widget==owner_||owner_->isAncestorOf(widget)))return false;
        if(event->type()==QEvent::ToolTip){const auto* help=static_cast<QHelpEvent*>(event);QString text=widget->toolTip();
            if(auto* view=qobject_cast<QAbstractItemView*>(widget->parentWidget());view&&widget==view->viewport())text=view->indexAt(help->pos()).data(Qt::ToolTipRole).toString();
            if(text.isEmpty()){label_->hide();return false;}
            source_=widget;QToolTip::hideText();if(text!=label_->text()||!label_->isVisible()){
                const auto* screen=QGuiApplication::screenAt(help->globalPos());if(!screen)screen=widget->screen();const auto available=screen->availableGeometry();
                label_->setText(text);int width=80;for(const auto& line:text.split('\n'))width=std::max(width,label_->fontMetrics().horizontalAdvance(line)+18);
                label_->setFixedWidth(std::min({width,420,available.width()}));label_->setMaximumHeight(available.height());label_->adjustSize();
                const QSize size(label_->width(),std::min(label_->sizeHint().height(),available.height()));label_->setGeometry(tooltipRect(size,help->globalPos(),available));label_->show();
            }return true;
        }
        if(event->type()==QEvent::MouseButtonPress||event->type()==QEvent::Wheel||(event->type()==QEvent::WindowDeactivate&&widget==owner_)||(event->type()==QEvent::Leave&&widget==owner_)||(event->type()==QEvent::MouseMove&&widget!=source_))label_->hide();
        if(event->type()==QEvent::ToolTipChange&&widget==source_&&widget->toolTip()!=label_->text())label_->hide();
        return false;
    }
private:QWidget* owner_;QLabel* label_;QPointer<QWidget> source_;
};
}
