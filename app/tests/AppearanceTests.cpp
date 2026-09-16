#include "ui/Editor.h"
#include "ui/ComboBox.h"
#include <QtTest>
#include <QStyleFactory>
#include <QStyleOptionButton>
#include <QPainter>
#include <QJsonArray>
#include <QTabBar>
#include <QToolButton>
#include <QScrollBar>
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
        const auto boxes=editor.findChildren<QCheckBox*>();QCOMPARE(boxes.size(),4);
        const auto directory=qEnvironmentVariable("LOCALCUT_APPEARANCE_DIR",QDir::current().filePath(".deps/prototype/appearance"));QVERIFY(QDir().mkpath(directory));
        const QStringList states{"off","off-hover","pressed","on","on-hover","disabled-on","disabled-off","focus"};
        QImage sheet(1600,int(boxes.size())*100+60,QImage::Format_RGB32);sheet.fill(QColor("#1b212b"));
        QPainter painter(&sheet);QFont reportFont("Microsoft YaHei UI");reportFont.setPixelSize(12);painter.setFont(reportFont);painter.setPen(Qt::white);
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
    void dropdownsAndTools(){
        Editor editor;editor.show();editor.activateWindow();QVERIFY(QTest::qWaitForWindowActive(&editor));
        const auto directory=qEnvironmentVariable("LOCALCUT_APPEARANCE_DIR",QDir::current().filePath(".deps/prototype/appearance"));QVERIFY(QDir().mkpath(directory));
        const auto combos=editor.findChildren<QComboBox*>();QCOMPARE(combos.size(),8);
        QImage sheet(1500,int(combos.size())*90+130,QImage::Format_RGB32);sheet.fill(QColor("#1b212b"));QPainter painter(&sheet);QFont font("Microsoft YaHei UI");font.setPixelSize(12);painter.setFont(font);painter.setPen(Qt::white);
        const QStringList states{"closed","hover","focus","open","disabled"};for(int s=0;s<states.size();++s)painter.drawText(230+s*245,25,states[s]);QJsonArray samples;int row=0;
        for(auto* box:combos){
            if(box->count()<2)box->addItems({"音频流 1","音频流 2"});QVERIFY(box->count()>1);
            painter.drawText(8,65+row*90,box->objectName().isEmpty()?box->currentText():box->objectName());
            auto* styled=static_cast<ComboBox*>(box);const QRect glyph(styled->arrowRect().center()-QPoint(6,5),QSize(12,10));
            for(int state=0;state<states.size();++state){
                box->setEnabled(state!=4);box->clearFocus();QTest::mouseMove(editor.centralWidget(),{2,2});
                if(state==1)QTest::mouseMove(box,styled->arrowRect().center());
                if(state==2)box->setFocus(Qt::TabFocusReason);
                if(state==3){QTest::mouseClick(box,Qt::LeftButton,Qt::NoModifier,{10,box->height()/2});QTRY_VERIFY(box->view()->isVisible());}
                QTest::qWait(30);const auto pixels=box->grab(glyph).toImage();int visible=0;
                for(int y=0;y<pixels.height();++y)for(int x=0;x<pixels.width();++x)if(contrast(pixels.pixelColor(x,y),QColor(state==4?"#293341":"#34445b"))>=3)++visible;
                const double ratio=double(visible)/(pixels.width()*pixels.height());QVERIFY2(ratio>.10,"下拉箭头实际高对比像素不足。");
                painter.drawPixmap(QRect(230+state*245,40+row*90,220,34),box->grab());
                painter.drawText(230+state*245,94+row*90,QString("arrow %1%").arg(ratio*100,0,'f',1));
                samples.append(QJsonObject{{"control",box->objectName()},{"state",states[state]},{"arrowContrastRatio",ratio}});
                if(state==3){QTest::keyClick(box->view(),Qt::Key_Escape);QTRY_VERIFY2(!box->view()->isVisible(),qPrintable("Popup did not close: "+box->objectName()));}
            }
            box->setEnabled(true);box->setCurrentIndex(0);box->setFocus();QTest::keyClick(box,Qt::Key_Down);QCOMPARE(box->currentIndex(),1);box->setCurrentIndex(0);++row;
        }
        auto* select=editor.findChild<QToolButton*>("selectTool");auto* razor=editor.findChild<QToolButton*>("razorTool");const auto off=razor->grab().toImage();QTest::mouseClick(razor,Qt::LeftButton);QVERIFY(razor->isChecked());QVERIFY(!select->isChecked());QVERIFY(!razor->icon().isNull());QVERIFY(!razor->toolTip().isEmpty());
        const auto on=razor->grab().toImage();QVERIFY(off!=on);painter.drawImage(QRect(12,60+row*90,100,32),off);painter.drawImage(QRect(130,60+row*90,100,32),on);QTest::keyClick(&editor,Qt::Key_Escape);QVERIFY(select->isChecked());
        auto* tabs=editor.findChild<QTabWidget*>("assetTabs");auto* bar=tabs->findChild<QTabBar*>();const auto tabOff=bar->grab(bar->tabRect(1)).toImage();QTest::mouseClick(bar,Qt::LeftButton,Qt::NoModifier,bar->tabRect(1).center());QCOMPARE(tabs->currentIndex(),1);const auto tabOn=bar->grab(bar->tabRect(1)).toImage();QVERIFY(tabOff!=tabOn);painter.drawImage(QRect(260,60+row*90,95,32),tabOff);painter.drawImage(QRect(370,60+row*90,95,32),tabOn);
        auto* scroll=editor.findChild<Timeline*>()->horizontalScrollBar();scroll->setRange(0,1000);scroll->setPageStep(100);scroll->setValue(0);const auto scrollBefore=scroll->grab().toImage();
        QTest::mousePress(scroll,Qt::LeftButton,Qt::NoModifier,{20,scroll->height()/2});QTest::mouseMove(scroll,{150,scroll->height()/2});QTest::mouseRelease(scroll,Qt::LeftButton,Qt::NoModifier,{150,scroll->height()/2});QVERIFY(scroll->value()>0);QVERIFY(scrollBefore!=scroll->grab().toImage());painter.drawImage(QRect(510,60+row*90,400,20),scrollBefore);painter.drawPixmap(QRect(950,60+row*90,400,20),scroll->grab());
        painter.end();QVERIFY(sheet.save(directory+"/controls.png"));QVERIFY(editor.grab().save(directory+"/controls-window.png"));
        QFile report(directory+"/controls.json");QVERIFY(report.open(QIODevice::WriteOnly));report.write(QJsonDocument(QJsonObject{{"style",QApplication::style()->objectName()},{"dpr",editor.devicePixelRatioF()},{"arrows",samples}}).toJson());
    }
};
int main(int argc,char** argv){QApplication app(argc,argv);try{Runtime runtime;AppearanceTests tests;return QTest::qExec(&tests,argc,argv);}catch(const std::exception& e){std::fprintf(stderr,"%s\n",e.what());return 1;}}
#include "AppearanceTests.moc"
