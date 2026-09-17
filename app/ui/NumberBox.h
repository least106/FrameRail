#pragma once
#include <QDoubleSpinBox>
#include <cmath>
#include <algorithm>
#include <QLineEdit>
#include <QToolButton>
#include <QResizeEvent>
namespace cut {
// Real child buttons share their painted and hit rectangles. Native spin-box
// arrows are disabled so stylesheet padding cannot leave an invisible hit area.
class NumberBox final : public QDoubleSpinBox {
public:
    explicit NumberBox(QWidget* parent=nullptr):QDoubleSpinBox(parent){
        setButtonSymbols(QAbstractSpinBox::NoButtons);setMinimumHeight(44);
        up_=new QToolButton(this);down_=new QToolButton(this);
        up_->setText("+");down_->setText("−");up_->setAccessibleName("增加");down_->setAccessibleName("减少");
        for(auto* b:{up_,down_}){b->setAutoRepeat(true);b->setAutoRepeatDelay(350);b->setAutoRepeatInterval(80);b->setFocusPolicy(Qt::NoFocus);b->setStyleSheet("QToolButton{padding:0;border:1px solid #61758e;border-radius:0;background:#34445b;}QToolButton:disabled{color:#697687;background:#252e3b;}");}
        connect(up_,&QToolButton::clicked,this,[this]{stepUp();emit editingFinished();});
        connect(down_,&QToolButton::clicked,this,[this]{stepDown();emit editingFinished();});
        connect(this,&QDoubleSpinBox::valueChanged,this,[this]{syncButtons();});syncButtons();
    }
    QRect stepRect(bool up)const{return (up?up_:down_)->geometry();}
protected:
    void paintEvent(QPaintEvent* e)override{syncButtons();QDoubleSpinBox::paintEvent(e);}
    void stepBy(int steps)override{QDoubleSpinBox::stepBy(steps);syncButtons();}
    void resizeEvent(QResizeEvent* e)override{QDoubleSpinBox::resizeEvent(e);const int w=30,h=height()/2;up_->setGeometry(width()-w,0,w,h);down_->setGeometry(width()-w,h,w,height()-h);lineEdit()->setGeometry(5,3,width()-w-10,height()-6);syncButtons();}
    void showEvent(QShowEvent* e)override{QDoubleSpinBox::showEvent(e);syncButtons();}
private:
    void syncButtons(){up_->setEnabled(value()<maximum());down_->setEnabled(value()>minimum());}
    QToolButton *up_,*down_;
};
inline double amplitude(double db){return db<=-60?0:std::pow(10.,db/20.);}
inline double decibels(double gain){return gain<=0?-60:20*std::log10(gain);}
// A focus-out commit of the displayed, rounded dB value is not a gain edit.
inline bool gainChanged(const QDoubleSpinBox* box,double gain){const double scale=std::pow(10.,box->decimals());return box->value()!=std::clamp(std::round(decibels(gain)*scale)/scale,box->minimum(),box->maximum());}
}
