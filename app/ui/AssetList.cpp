#include "AssetList.h"
#include <QApplication>
#include <QClipboard>
#include <QDrag>
#include <QMenu>
#include <QMessageBox>
#include <QMimeData>
#include <QPainter>
#include <QStyledItemDelegate>
namespace cut {
namespace {
class AssetDelegate final:public QStyledItemDelegate {
public:using QStyledItemDelegate::QStyledItemDelegate;
    QSize sizeHint(const QStyleOptionViewItem& option,const QModelIndex&)const override{return {120,option.fontMetrics.height()*2+18};}
    void paint(QPainter* painter,const QStyleOptionViewItem& option,const QModelIndex& index)const override{
        painter->save();painter->setClipRect(option.rect);
        const bool selected=option.state&QStyle::State_Selected;
        painter->fillRect(option.rect,QColor(selected?"#345d85":option.state&QStyle::State_MouseOver?"#253244":"#161b24"));
        const auto area=option.rect.adjusted(9,6,-9,-6);const auto fm=option.fontMetrics;
        painter->setFont(option.font);painter->setPen(QColor("#e1e9f3"));
        painter->drawText(QRect(area.left(),area.top(),area.width(),fm.height()),Qt::AlignVCenter,fm.elidedText(index.data().toString(),Qt::ElideRight,area.width()));
        auto context=index.data(ContextRole).toString();
        if(fm.horizontalAdvance(context)>area.width()){
            const auto badge="#"+index.data(InstanceRole).toString()+" · ";
            context=badge+fm.elidedText(context,Qt::ElideMiddle,std::max(0,area.width()-fm.horizontalAdvance(badge)));
        }
        painter->setPen(QColor("#acd3e2"));painter->drawText(QRect(area.left(),area.top()+fm.height()+3,area.width(),fm.height()),Qt::AlignVCenter,context);
        if(option.state&QStyle::State_HasFocus){painter->setPen(QPen(QColor("#70d5f2"),1,Qt::DotLine));painter->setBrush(Qt::NoBrush);painter->drawRect(option.rect.adjusted(1,1,-2,-2));}
        painter->restore();
    }
};
}
AssetList::AssetList(QWidget* parent):QListWidget(parent){
    setItemDelegate(new AssetDelegate(this));setHorizontalScrollBarPolicy(Qt::ScrollBarAlwaysOff);setResizeMode(QListView::Adjust);
    setSizeAdjustPolicy(QAbstractScrollArea::AdjustIgnored);setMinimumWidth(180);setMouseTracking(true);setDragEnabled(true);setContextMenuPolicy(Qt::CustomContextMenu);
    connect(this,&QWidget::customContextMenuRequested,this,[this](const QPoint& at){
        auto* item=itemAt(at);if(!item)return;setCurrentItem(item);const auto path=item->data(PathRole).toString();
        QMenu menu(this);auto* copy=menu.addAction("复制完整路径");auto* view=menu.addAction("查看完整路径…");const auto chosen=menu.exec(viewport()->mapToGlobal(at));
        if(chosen==copy)QApplication::clipboard()->setText(path);
        if(chosen==view){QMessageBox box(QMessageBox::Information,"素材路径",path,QMessageBox::Ok,this);box.setTextInteractionFlags(Qt::TextSelectableByMouse|Qt::TextSelectableByKeyboard);box.exec();}
    });
}
void AssetList::startDrag(Qt::DropActions){
    if(!currentItem())return;auto* drag=new QDrag(this);auto* mime=new QMimeData;
    mime->setData("application/x-localcut-asset",currentItem()->data(Qt::UserRole).toString().toUtf8());drag->setMimeData(mime);drag->exec(Qt::CopyAction);drag->deleteLater();
}
}
