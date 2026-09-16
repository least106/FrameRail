#include "ui/Editor.h"
#include <QtTest>
#include <QStyleFactory>
#include <QStyleOptionButton>
#include <QPainter>
#include <QJsonArray>
#include <cmath>

using namespace cut;
namespace {
double luminance(const QColor& c){
    auto linear=[](double v){return v<=.04045?v/12.92:std::pow((v+.055)/1.055,2.4);};
    return .2126*linear(c.redF())+.7152*linear(c.greenF())+.0722*linear(c.blueF());
}
double contrast(const QColor& a,const QColor& b){const double x=luminance(a),y=luminance(b);return (std::max(x,y)+.05)/(std::min(x,y)+.05);}
}
class AppearanceTests final:public QObject {
    Q_OBJECT
private slots:
    void checkboxPixels(){
        Editor editor;editor.show();editor.activateWindow();QVERIFY(QTest::qWaitForWindowActive(&editor));
        for(auto* combo:editor.findChildren<QComboBox*>())if(combo->itemText(0)=="V1 视频")combo->setCurrentIndex(1);
        const auto boxes=editor.findChildren<QCheckBox*>();QCOMPARE(boxes.size(),5);
        const auto directory=qEnvironmentVariable("LOCALCUT_APPEARANCE_DIR",QDir::current().filePath(".deps/prototype/appearance"));QVERIFY(QDir().mkpath(directory));
        const QStringList states{"off","off-hover","pressed","on","on-hover","disabled-on","disabled-off","focus"};
        QImage sheet(1600,int(boxes.size())*100+60,QImage::Format_RGB32);sheet.fill(QColor("#1b212b"));
        QPainter painter(&sheet);painter.setFont(QFont("Microsoft YaHei UI",9));painter.setPen(Qt::white);
        painter.drawText(12,22,QString("Style: %1  DPR: %2  Qt: %3").arg(QApplication::style()->objectName()).arg(editor.devicePixelRatioF()).arg(qVersion()));
        for(int s=0;s<states.size();++s)painter.drawText(180+s*175,50,states[s]);
        QJsonArray records;int row=0;bool allVisible=true,allDistinct=true;
        for(auto* box:boxes){
            painter.setPen(Qt::white);painter.drawText(QRect(8,70+row*100,165,90),Qt::TextWordWrap,box->text());
            QStyleOptionButton option;option.initFrom(box);option.text=box->text();
            const auto indicator=box->style()->subElementRect(QStyle::SE_CheckBoxIndicator,&option,box);
            QVERIFY(indicator.isValid());QImage off,on;
            for(int state=0;state<states.size();++state){
                box->setEnabled(true);
                if(state==0)box->setChecked(false);
                if(state==1||state==4)QTest::mouseMove(box,indicator.center());
                else QTest::mouseMove(editor.centralWidget(),{2,2});
                if(state==2)QTest::mousePress(box,Qt::LeftButton,Qt::NoModifier,indicator.center());
                if(state==3){QTest::mouseRelease(box,Qt::LeftButton,Qt::NoModifier,indicator.center());QVERIFY(box->isChecked());QTest::mouseMove(editor.centralWidget(),{2,2});}
                if(state==5||state==6){box->setChecked(state==5);box->setEnabled(false);}
                if(state==7){box->setFocus(Qt::TabFocusReason);QVERIFY(box->hasFocus());}
                QTest::qWait(200);QVERIFY(box->isVisible());
                const auto widget=box->grab();const auto icon=box->grab(indicator).toImage();
                const QColor background=widget.toImage().pixelColor(widget.width()-2,widget.height()/2);
                int visible=0;for(int y=0;y<icon.height();++y)for(int x=0;x<icon.width();++x)if(contrast(icon.pixelColor(x,y),background)>=3)++visible;
                const double ratio=double(visible)/(icon.width()*icon.height());allVisible&=ratio>.08;
                if(state==0)off=icon;if(state==3)on=icon;
                painter.drawImage(QRect(180+state*175,65+row*100,48,48),icon);
                painter.setPen(Qt::white);painter.drawText(180+state*175,132+row*100,QString("visible: %1%").arg(ratio*100,0,'f',1));
                records.append(QJsonObject{{"control",box->text()},{"state",states[state]},{"contrastPixelRatio",ratio},{"checked",box->isChecked()},{"visible",box->isVisible()}});
            }
            allDistinct&=off!=on;box->setEnabled(true);box->setChecked(false);++row;
        }
        painter.end();QVERIFY(sheet.save(directory+"/checkbox-states.png"));QVERIFY(editor.grab().save(directory+"/editor.png"));
        QFile file(directory+"/report.json");QVERIFY(file.open(QIODevice::WriteOnly));file.write(QJsonDocument(QJsonObject{{"style",QApplication::style()->objectName()},{"availableStyles",QJsonArray::fromStringList(QStyleFactory::keys())},{"dpr",editor.devicePixelRatioF()},{"states",records}}).toJson());
        if(!qEnvironmentVariableIsSet("LOCALCUT_APPEARANCE_BASELINE")){QVERIFY2(allVisible,"复选框的高对比可见像素不足；请检查状态截图。");QVERIFY2(allDistinct,"勾选与未勾选的实际图像相同。");}
    }
};
int main(int argc,char** argv){QApplication app(argc,argv);try{Runtime runtime;AppearanceTests tests;return QTest::qExec(&tests,argc,argv);}catch(const std::exception& e){std::fprintf(stderr,"%s\n",e.what());return 1;}}
#include "AppearanceTests.moc"
