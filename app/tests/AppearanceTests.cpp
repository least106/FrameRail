#include "ui/Editor.h"
#include "media/StillImage.h"
#include "ui/ComboBox.h"
#include "ui/NumberBox.h"
#include <QSignalBlocker>
#include <QLineEdit>
#include <QtTest>
#include <QStyleFactory>
#include <QStyleOptionButton>
#include <QPainter>
#include <QJsonArray>
#include <QTabBar>
#include <QToolButton>
#include <QScrollBar>
#include <QScrollArea>
#include <QScreen>
#include <QWindow>
#include <cmath>
#ifdef Q_OS_WIN
#include <qt_windows.h>
#include <imm.h>
#endif

using namespace cut;
namespace {
double luminance(const QColor& c){
    auto linear=[](double v){return v<=.04045?v/12.92:std::pow((v+.055)/1.055,2.4);};
    return .2126*linear(c.redF())+.7152*linear(c.greenF())+.0722*linear(c.blueF());
}
double contrast(const QColor& a,const QColor& b){const double x=luminance(a),y=luminance(b);return (std::max(x,y)+.05)/(std::min(x,y)+.05);}
// Use the real available screen and wait for native exposure/layout, including
// after a resize. A visible QWidget can still be outside the desktop or clipped.
bool showOnScreen(QWidget& window,QSize requested={1440,900}){
    // Keep only the test window above desktop overlays. raise()/activation
    // cannot put a normal window above another application's topmost window.
    if(!window.windowFlags().testFlag(Qt::WindowStaysOnTopHint))window.setWindowFlag(Qt::WindowStaysOnTopHint);
    window.ensurePolished();
    const auto available=window.screen()->availableGeometry().adjusted(8,8,-8,-8);
    window.resize(requested.boundedTo(available.size()-QSize(16,48)));
    window.move(available.topLeft());window.show();window.raise();window.activateWindow();
    if(!QTest::qWaitForWindowExposed(&window)||!QTest::qWaitForWindowActive(&window))return false;
    const auto margins=window.windowHandle()->frameMargins();
    window.resize(requested.boundedTo(available.marginsRemoved(margins).size()));
    window.move(available.topLeft());
    return QTest::qWaitFor([&]{return available.contains(window.frameGeometry());},2000);
}
void reveal(QWidget* widget){
    for(auto* parent=widget->parentWidget();parent&&parent->window()==widget->window();parent=parent->parentWidget()){
        if(auto* area=qobject_cast<QScrollArea*>(parent))area->ensureWidgetVisible(widget,8,8);
        else if(auto* timeline=qobject_cast<Timeline*>(parent);timeline&&timeline->viewport()->isAncestorOf(widget)){
            const QRect rect(widget->mapTo(timeline->viewport(),QPoint(0,0)),widget->size());
            auto* bar=timeline->verticalScrollBar();
            if(rect.bottom()>=timeline->viewport()->height())bar->setValue(bar->value()+rect.bottom()-timeline->viewport()->height()+8);
            else if(rect.top()<0)bar->setValue(bar->value()+rect.top()-8);
        }
    }
}
bool fullyVisible(QWidget* widget){
    if(!widget)return false;
    // Native menus may cover the taskbar. They must fit the physical desktop;
    // normal test windows stay within the available work area.
    const auto desktop=widget->window()->windowType()==Qt::Popup?widget->screen()->geometry():widget->screen()->availableGeometry();
    return widget->isVisible()&&widget->visibleRegion().contains(widget->rect())
        &&desktop.contains(QRect(widget->mapToGlobal(QPoint(0,0)),widget->size()));
}
bool readyForMouse(QWidget* widget){
    return widget&&QTest::qWaitFor([&]{reveal(widget);return fullyVisible(widget)
        &&QApplication::widgetAt(widget->mapToGlobal(widget->rect().center()))==widget;},2000);
}
bool positionForDropdown(ComboBox* box,bool hover){
    // Native mouse moves and synthetic window events can arrive out of order
    // over RDP. Wait for the cursor hit and Qt hover state to agree.
    for(int offset:{0,3,-3}){
        const auto point=hover ? box->mapToGlobal(box->arrowRect().center()+QPoint(offset,0))
                              : box->window()->mapToGlobal(QPoint(8+offset,8));
        QCursor::setPos(point);
        if(QTest::qWaitFor([&]{
            const auto actual=QCursor::pos();
            return (actual-point).manhattanLength()<=2 && box->underMouse()==hover
                && (QApplication::widgetAt(actual)==box)==hover;
        },500))return true;
    }
    qWarning()<<"Dropdown cursor failed to settle"<<box->objectName()<<hover
              <<QCursor::pos()<<QApplication::widgetAt(QCursor::pos())<<box->underMouse();
    return false;
}
void mouseOnWindow(QWidget* widget,QTest::MouseAction action=QTest::MouseClick){
    // Dispatch through the window: Qt must hit-test the child under the cursor.
    auto* window=widget->window()->windowHandle();
    QTest::mouseEvent(action,window,Qt::LeftButton,Qt::NoModifier,window->mapFromGlobal(widget->mapToGlobal(widget->rect().center())));
}
QJsonObject rectJson(const QRect& r){return {{"x",r.x()},{"y",r.y()},{"width",r.width()},{"height",r.height()}};}
QJsonObject widgetJson(QWidget* widget){
    if(!widget)return {{"null",true}};
    return {{"class",widget->metaObject()->className()},{"name",widget->objectName()},
        {"globalRect",rectJson(QRect(widget->mapToGlobal(QPoint(0,0)),widget->size()))},
        {"visible",widget->isVisible()},{"enabled",widget->isEnabled()},
        {"visibleRegion",rectJson(widget->visibleRegion().boundingRect())}};
}
void recordNumericHit(Editor& editor,NumberBox* box,const QString& phase){
    const auto directory=qEnvironmentVariable("LOCALCUT_APPEARANCE_DIR",QDir::current().filePath(".deps/prototype/appearance"));
    QDir().mkpath(directory);QJsonArray screens,buttons;
    for(auto* screen:QGuiApplication::screens())screens.append(QJsonObject{{"name",screen->name()},
        {"geometry",rectJson(screen->geometry())},{"available",rectJson(screen->availableGeometry())},
        {"dpr",screen->devicePixelRatio()},{"logicalDpi",screen->logicalDotsPerInch()},{"physicalDpi",screen->physicalDotsPerInch()}});
    for(bool increase:{true,false}){
        auto* button=box->childAt(box->stepRect(increase).center());
        const auto point=button?button->mapToGlobal(button->rect().center()):QPoint();
        buttons.append(QJsonObject{{"increase",increase},{"paintRect",rectJson(box->stepRect(increase))},
            {"button",widgetJson(button)},{"hit",widgetJson(QApplication::widgetAt(point))},
            {"point",QJsonArray{point.x(),point.y()}}});
    }
    auto* area=editor.findChild<QScrollArea*>("propertiesScroll");
    const auto prefix=directory+"/numeric-"+box->objectName()+"-"+phase;
    editor.grab().save(prefix+"-window.png");
    if(auto* screen=box->screen())screen->grabWindow(0).save(prefix+"-screen.png");
    QFile file(prefix+".json");if(file.open(QIODevice::WriteOnly))file.write(QJsonDocument(QJsonObject{
        {"control",widgetJson(box)},{"value",box->value()},{"minimum",box->minimum()},{"maximum",box->maximum()},{"activeWindow",widgetJson(QApplication::activeWindow())},{"window",widgetJson(&editor)},{"frameGeometry",rectJson(editor.frameGeometry())},
        {"buttons",buttons},{"screens",screens},{"windowScreen",editor.screen()->name()},
        {"dpr",editor.devicePixelRatioF()},{"scaleFactor",qEnvironmentVariable("QT_SCALE_FACTOR")},
        {"style",QApplication::style()->objectName()},{"user",qEnvironmentVariable("USERNAME")},
        {"verticalScroll",area?area->verticalScrollBar()->value():-1},{"horizontalScroll",area?area->horizontalScrollBar()->value():-1},
        {"propertiesViewport",widgetJson(area?area->viewport():nullptr)}}).toJson());
}
struct NumericFailure {
    Editor& editor;
    QPointer<NumberBox> box;
    ~NumericFailure(){
        if(QTest::currentTestFailed()&&box)recordNumericHit(editor,box,"failure");
    }
};
}
class AppearanceTests final:public QObject {
    Q_OBJECT
private slots:
    void checkboxPixels(){
        Editor editor;QVERIFY(showOnScreen(editor));
        for(auto* combo:editor.findChildren<QComboBox*>())if(combo->itemText(0)=="V1 视频")combo->setCurrentIndex(1);
        editor.findChild<QDialog*>("exportDialog")->show();const auto boxes=editor.findChildren<QCheckBox*>();QCOMPARE(boxes.size(),1);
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
    void numericMouseKeyboardAndBounds_data(){
        QTest::addColumn<QSize>("windowSize");
        QTest::newRow("normal")<<QSize(1440,900);
        QTest::newRow("resized-scrolled")<<QSize(900,600);
    }
    void numericMouseKeyboardAndBounds(){
        QFETCH(QSize,windowSize);
        // Image duration is deliberately hidden for video clips.
        QTemporaryDir dir; QVERIFY(dir.isValid());
        QImage still(320,180,QImage::Format_RGB32); still.fill(Qt::blue);
        const auto path=dir.filePath("still.png");
        QVERIFY(still.save(path));
        auto project=Project::load(".deps/prototype/test-project.json");
        project.assets.push_back(probeStillImage(path));
        const auto start=project.length();
        const auto image=project.insert(project.assets.back().id,start,Track::Video,-1);
        const auto file=dir.filePath("with-image.json"); project.save(file);
        Editor editor; editor.openProject(file); QVERIFY(showOnScreen(editor)); QVERIFY(showOnScreen(editor,windowSize));
        auto* timeline=editor.findChild<Timeline*>();
        timeline->setSelected(image); emit timeline->selectedClip(image,int(Track::Video));
        emit timeline->rangePicked(start.value+30,start.value+90);
        NumericFailure diagnostics{editor};
        const auto boxes=editor.findChildren<QDoubleSpinBox*>();QVERIFY(boxes.size()>=9);const auto directory=qEnvironmentVariable("LOCALCUT_APPEARANCE_DIR",QDir::current().filePath(".deps/prototype/appearance"));QDir().mkpath(directory);
        std::vector<std::unique_ptr<QSignalBlocker>> blockers;std::vector<double> initial;
        for(auto* box:boxes){initial.push_back(box->value());blockers.push_back(std::make_unique<QSignalBlocker>(box));}
        for(auto* base:boxes){
            auto* box=static_cast<NumberBox*>(base);diagnostics.box=box;const auto name=box->objectName();const int page=name.startsWith("crop")?1:name.startsWith("volume")||name=="trackGain"||name=="clipGain"?2:0;
            editor.findChild<QComboBox*>("effectChoice")->setCurrentIndex(page);
            for(auto* tool:editor.findChildren<QToolButton*>())if(tool->text()=="随时间变化"||tool->text()=="淡入 / 淡出")tool->setChecked(true);
            box->setEnabled(true);box->setValue((box->minimum()+box->maximum())/2);
            // Check the actual child under the painted button at global screen coordinates.
            auto* up=box->childAt(box->stepRect(true).center());auto* down=box->childAt(box->stepRect(false).center());QVERIFY(up&&down);QVERIFY(box->isVisible());
            const bool ready=readyForMouse(up)&&readyForMouse(down);
            recordNumericHit(editor,box,QString::fromLatin1(QTest::currentDataTag()));QVERIFY2(ready,"Numeric buttons must be fully visible and globally hit-testable; see numeric diagnostics.");qInfo()<<name<<up->mapToGlobal(up->rect().center())<<editor.geometry();QCOMPARE(QApplication::widgetAt(up->mapToGlobal(up->rect().center())),up);QCOMPARE(QApplication::widgetAt(down->mapToGlobal(down->rect().center())),down);
            auto value=box->value();mouseOnWindow(up);QVERIFY(box->value()>value);value=box->value();mouseOnWindow(down);QVERIFY(box->value()<value);
            value=box->value();mouseOnWindow(up,QTest::MousePress);const bool repeated=QTest::qWaitFor([&]{return box->value()>value+box->singleStep();},1500);mouseOnWindow(up,QTest::MouseRelease);QVERIFY(repeated);QVERIFY(box->value()>value+box->singleStep());
            box->setValue(box->maximum());box->repaint();QVERIFY(!up->isEnabled());QVERIFY(down->isEnabled());mouseOnWindow(up);QCOMPARE(box->value(),box->maximum());mouseOnWindow(down);QVERIFY(up->isEnabled());
            box->setValue(box->minimum());box->repaint();QVERIFY(!down->isEnabled());QVERIFY(up->isEnabled());mouseOnWindow(down);QCOMPARE(box->value(),box->minimum());box->setFocus();QTest::keyClick(box,Qt::Key_Up);QVERIFY(box->value()>box->minimum());
            value=box->value();box->setEnabled(false);mouseOnWindow(up);mouseOnWindow(down);QTest::keyClick(box,Qt::Key_Up);QCOMPARE(box->value(),value);box->setEnabled(true);
            if(box->decimals()==3){box->setValue(1.234);QCOMPARE(box->value(),1.234);}
            QVERIFY(box->grab().save(directory+"/numeric-"+name+".png"));
        }
        for(qsizetype i=0;i<boxes.size();++i)boxes[i]->setValue(initial[size_t(i)]);blockers.clear();
    }
    void connectedNumericEdits(){
        Editor editor;editor.openProject(".deps/prototype/test-project.json");QVERIFY(showOnScreen(editor,QSize(900,600)));
        NumericFailure diagnostics{editor};
        auto* timeline=editor.findChild<Timeline*>();
        const auto audio=std::find_if(editor.project().clips.begin(),editor.project().clips.end(),[](const auto& c){return c.track==Track::Original;});
        QVERIFY(audio!=editor.project().clips.end());const auto clipId=audio->id;
        timeline->setSelected(clipId);emit timeline->selectedClip(clipId,int(Track::Original));emit timeline->rangePicked(30,90);
        auto get=[&](const char* name){return static_cast<NumberBox*>(editor.findChild<QDoubleSpinBox*>(name));};
        auto up=[](NumberBox* box){return box->childAt(box->stepRect(true).center());};
        auto down=[](NumberBox* box){return box->childAt(box->stepRect(false).center());};
        auto* track=get("trackGain");auto* clip=get("clipGain");auto* volume=get("volumeFirst");
        for(auto* box:{track,clip}){
            diagnostics.box=box;QVERIFY(box->isEnabled());QVERIFY(readyForMouse(up(box)));const auto value=box->value();mouseOnWindow(up(box));QCOMPARE(box->value(),value+box->singleStep());
            const double gain=box==track?editor.project().tracks[1].gain:editor.project().clip(clipId).gain;
            QVERIFY(std::abs(gain-amplitude(box->value()))<1e-9);
        }
        const auto before=editor.project().clip(clipId).effects;
        diagnostics.box=volume;QVERIFY(readyForMouse(down(volume)));const auto oldVolume=volume->value();mouseOnWindow(down(volume));QCOMPARE(volume->value(),oldVolume-volume->singleStep());
        QCOMPARE(editor.project().clip(clipId).effects,before);
        QPushButton* apply=nullptr;for(auto* button:editor.findChildren<QPushButton*>())if(button->text()=="应用范围音量 / 淡入淡出")apply=button;
        QVERIFY(apply);QVERIFY(readyForMouse(apply));mouseOnWindow(apply);
        const auto& effects=editor.project().clip(clipId).effects;QCOMPARE(effects.size(),before.size()+1);
        QCOMPARE(effects.back().kind,EffectKind::Volume);QVERIFY(std::abs(effects.back().first-amplitude(volume->value()))<1e-9);
        // A real mouse click opens the track menu; edits stay connected to the model.
        auto* gainButton=editor.findChild<QToolButton*>("trackGainButton1");QVERIFY(readyForMouse(gainButton));mouseOnWindow(gainButton);
        auto* popup=get("trackGainPopup");QVERIFY(popup);diagnostics.box=popup;QVERIFY(readyForMouse(up(popup)));QVERIFY(readyForMouse(down(popup)));recordNumericHit(editor,popup,"connected");
        auto value=popup->value();mouseOnWindow(up(popup));QCOMPARE(popup->value(),value+1);QVERIFY(std::abs(editor.project().tracks[1].gain-amplitude(popup->value()))<1e-9);
        mouseOnWindow(down(popup));QCOMPARE(popup->value(),value);
        mouseOnWindow(up(popup),QTest::MousePress);const bool repeated=QTest::qWaitFor([&]{return popup->value()>value+1;},1500);mouseOnWindow(up(popup),QTest::MouseRelease);QVERIFY(repeated);
        QVERIFY(std::abs(editor.project().tracks[1].gain-amplitude(popup->value()))<1e-9);
        popup->setValue(popup->maximum());popup->repaint();QVERIFY(!up(popup)->isEnabled());mouseOnWindow(up(popup));QCOMPARE(popup->value(),popup->maximum());
        popup->setValue(popup->minimum());popup->repaint();QVERIFY(!down(popup)->isEnabled());mouseOnWindow(down(popup));QCOMPARE(popup->value(),popup->minimum());
        popup->setFocus();QTest::keyClick(popup,Qt::Key_Up);QTest::keyClick(popup,Qt::Key_Return);QCOMPARE(popup->value(),popup->minimum()+1);
        QVERIFY(std::abs(editor.project().tracks[1].gain-amplitude(popup->value()))<1e-9);
        value=popup->value();popup->setEnabled(false);const auto gain=editor.project().tracks[1].gain;mouseOnWindow(up(popup));mouseOnWindow(down(popup));QTest::keyClick(popup,Qt::Key_Up);QCOMPARE(popup->value(),value);QCOMPARE(editor.project().tracks[1].gain,gain);popup->setEnabled(true);
        QTest::keyClick(popup,Qt::Key_Escape);QTRY_VERIFY(!QApplication::activePopupWidget());
    }
    void dropdownsAndTools(){
        Editor editor;QVERIFY(showOnScreen(editor));
        const auto directory=qEnvironmentVariable("LOCALCUT_APPEARANCE_DIR",QDir::current().filePath(".deps/prototype/appearance"));QVERIFY(QDir().mkpath(directory));
        const QStringList names{"previewQuality","sourceAudio","insertPlacement","audioTarget","rangeScope",
                                "targetTrack","effectChoice","monitorColorMode","exportFormat","exportCodec","exportQuality"};
        QStringList actualNames;
        for(const auto* box:editor.findChildren<QComboBox*>())actualNames.append(box->objectName());
        auto expectedNames=names;
        expectedNames.sort();
        actualNames.sort();
        QCOMPARE(actualNames,expectedNames);

        // Selecting a real audio asset supplies the stream and destination menus.
        const auto audioPath=QDir::current().filePath(".deps/prototype/s3.wav");
        QVERIFY2(QFileInfo::exists(audioPath),qPrintable(audioPath));
        editor.importFiles({audioPath});
        QTRY_VERIFY_WITH_TIMEOUT(!editor.importing(),15000);
        QCOMPARE(editor.project().assets.size(),size_t(1));
        auto* tabs=editor.findChild<QTabWidget*>("assetTabs");
        QVERIFY(tabs);
        auto* dialog=editor.findChild<QDialog*>("exportDialog");
        QVERIFY(dialog);
        QImage sheet(1500,int(names.size())*90+130,QImage::Format_RGB32);sheet.fill(QColor("#1b212b"));QPainter painter(&sheet);QFont font("Microsoft YaHei UI");font.setPixelSize(12);painter.setFont(font);painter.setPen(Qt::white);
        // Measure states on the owner window first. Its native popup takes
        // mouse capture and returns focus to the owner when it closes.
        const QStringList states{"closed","hover","focus","disabled","open"};for(int s=0;s<states.size();++s)painter.drawText(230+s*245,25,states[s]);QJsonArray samples;int row=0;
        for(const auto& name:names){
            auto* box=dynamic_cast<ComboBox*>(editor.findChild<QComboBox*>(name));
            QVERIFY2(box,qPrintable(name));
            if(box->window()==dialog && !dialog->isVisible())QVERIFY(showOnScreen(*dialog,QSize(540,380)));
            QVERIFY2(readyForMouse(box),qPrintable(name));
            QVERIFY2(box->isEnabled() && box->count()>1,qPrintable(name));
            painter.drawText(8,65+row*90,name);
            const auto arrow=box->arrowRect().center();
            auto* window=box->window()->windowHandle();
            const auto arrowOnWindow=window->mapFromGlobal(box->mapToGlobal(arrow));
            const QRect glyph(arrow-QPoint(6,5),QSize(12,10));
            for(int state=0;state<states.size();++state){
                const auto& label=states[state];
                const auto context=name+"/"+label;
                box->clearFocus();
                box->setEnabled(label!="disabled");
                QVERIFY2(positionForDropdown(box,false),qPrintable(context));
                if(label=="hover" || label=="open")
                    QVERIFY2(positionForDropdown(box,true),qPrintable(context));
                if(label=="focus")box->setFocus(Qt::TabFocusReason);
                if(label=="open"){
                    QTest::mouseClick(window,Qt::LeftButton,Qt::NoModifier,arrowOnWindow);
                }
                const auto stateReached=[&]{
                    if(box->isEnabled()!=(label!="disabled") || box->view()->isVisible()!=(label=="open"))return false;
                    if(label=="open")return QApplication::activePopupWidget()==box->view()->window();
                    return box->hasFocus()==(label=="focus") && box->underMouse()==(label=="hover")
                        && (QApplication::widgetAt(QCursor::pos())==box)==(label=="hover");
                };
                QTRY_VERIFY2(stateReached(),qPrintable(context));
                const auto pixels=box->grab(glyph).toImage();int visible=0;
                for(int y=0;y<pixels.height();++y)for(int x=0;x<pixels.width();++x)if(contrast(pixels.pixelColor(x,y),QColor(box->isEnabled()?"#34445b":"#293341"))>=3)++visible;
                const double ratio=double(visible)/(pixels.width()*pixels.height());QVERIFY2(ratio>.10,qPrintable(context+" 下拉箭头实际高对比像素不足"));
                const QPoint cell(230+state*245,40+row*90);
                if(label=="open"){
                    auto* view=box->view();
                    QVERIFY2(QTest::qWaitForWindowExposed(view->window()),qPrintable(context));
                    auto* viewport=view->viewport();
                    const auto crop=viewport->rect().intersected(QRect(0,0,220,60));
                    QVERIFY2(!crop.isEmpty() && view->indexAt(crop.center()).isValid(),qPrintable(context));
                    painter.drawPixmap(cell,viewport->grab(crop));
                }else{
                    // Keep text and glyphs at their real size even on wide export controls.
                    const int width=std::min(box->width(),220);
                    const int arrowWidth=box->width()-box->arrowRect().left();
                    painter.drawPixmap(cell,box->grab(QRect(0,0,width-arrowWidth,box->height())));
                    painter.drawPixmap(cell+QPoint(width-arrowWidth,0),
                        box->grab(QRect(box->arrowRect().left(),0,arrowWidth,box->height())));
                }
                painter.drawText(230+state*245,116+row*90,QString("arrow %1%").arg(ratio*100,0,'f',1));
                samples.append(QJsonObject{{"control",name},{"state",label},{"enabled",box->isEnabled()},
                    {"hovered",box->underMouse()},{"focused",box->hasFocus()},{"popupVisible",box->view()->isVisible()},
                    {"arrowContrastRatio",ratio}});
                if(label=="open"){QTest::keyClick(box->view(),Qt::Key_Escape);QTRY_VERIFY2(!box->view()->isVisible(),qPrintable("Popup did not close: "+box->objectName()));}
            }
            box->setEnabled(true);
            const auto original=box->currentIndex();
            box->setCurrentIndex(0);box->setFocus();QTest::keyClick(box,Qt::Key_Down);
            QCOMPARE(box->currentIndex(),1);box->setCurrentIndex(original);++row;
        }
        editor.findChild<QDialog*>("exportDialog")->hide();editor.activateWindow();QVERIFY(QTest::qWaitForWindowActive(&editor));
        auto* select=editor.findChild<QToolButton*>("selectTool");auto* razor=editor.findChild<QToolButton*>("razorTool");QVERIFY(readyForMouse(razor));const auto off=razor->grab().toImage();QTest::mouseClick(razor,Qt::LeftButton);QVERIFY(razor->isChecked());QVERIFY(!select->isChecked());QVERIFY(!razor->icon().isNull());QVERIFY(!razor->toolTip().isEmpty());
        const auto on=razor->grab().toImage();QVERIFY(off!=on);painter.drawImage(QRect(12,60+row*90,100,32),off);painter.drawImage(QRect(130,60+row*90,100,32),on);editor.findChild<Timeline*>()->setFocus();QTest::qWait(100);QTest::keyClick(editor.findChild<Timeline*>(),Qt::Key_Escape);QTRY_VERIFY(select->isChecked());
        tabs->setCurrentIndex(0);
        auto* bar=tabs->findChild<QTabBar*>();reveal(bar);QVERIFY(QTest::qWaitFor([&]{reveal(bar);return fullyVisible(bar);},2000));const auto tabOff=bar->grab(bar->tabRect(1)).toImage();QTest::mouseClick(bar,Qt::LeftButton,Qt::NoModifier,bar->tabRect(1).center());QCOMPARE(tabs->currentIndex(),1);const auto tabOn=bar->grab(bar->tabRect(1)).toImage();QVERIFY(tabOff!=tabOn);painter.drawImage(QRect(260,60+row*90,95,32),tabOff);painter.drawImage(QRect(370,60+row*90,95,32),tabOn);
        auto* scroll=editor.findChild<Timeline*>()->horizontalScrollBar();scroll->setRange(0,1000);scroll->setPageStep(100);scroll->setValue(0);reveal(scroll);QVERIFY(QTest::qWaitFor([&]{reveal(scroll);return fullyVisible(scroll);},2000));const auto scrollBefore=scroll->grab().toImage();
        QTest::mousePress(scroll,Qt::LeftButton,Qt::NoModifier,{20,scroll->height()/2});QTest::mouseMove(scroll,{150,scroll->height()/2});QTest::mouseRelease(scroll,Qt::LeftButton,Qt::NoModifier,{150,scroll->height()/2});QVERIFY(scroll->value()>0);QVERIFY(scrollBefore!=scroll->grab().toImage());painter.drawImage(QRect(510,60+row*90,400,20),scrollBefore);painter.drawPixmap(QRect(950,60+row*90,400,20),scroll->grab());
        painter.end();QVERIFY(sheet.save(directory+"/controls.png"));QVERIFY(editor.grab().save(directory+"/controls-window.png"));
        QFile report(directory+"/controls.json");QVERIFY(report.open(QIODevice::WriteOnly));
        const auto json=QJsonDocument(QJsonObject{{"jobId",qEnvironmentVariable("RDP_TEST_JOB_ID")},
            {"style",QApplication::style()->objectName()},{"dpr",editor.devicePixelRatioF()},{"arrows",samples}}).toJson();
        QCOMPARE(report.write(json),json.size());
    }
};
int main(int argc,char** argv){
#ifdef Q_OS_WIN
    // Appearance checks use mouse and navigation keys. Keep this process from
    // starting an input-method daemon that could outlive the test window.
    ImmDisableIME(DWORD(-1));
#endif
    QApplication app(argc,argv);
    try{Runtime runtime;AppearanceTests tests;return QTest::qExec(&tests,argc,argv);}
    catch(const std::exception& e){std::fprintf(stderr,"%s\n",e.what());return 1;}
}
#include "AppearanceTests.moc"
