#include "ui/Editor.h"
#include <QtTest>
#include <QAction>
#include <QToolButton>
#include <QMenu>
#include <QJsonArray>
#include <QJsonDocument>
#include <cstring>
#include <QProcess>
#include <QScrollArea>
#include <QProgressBar>
#include <cmath>
using namespace cut;
namespace {
bool pixelsEqual(const QImage& a,const QImage& b){if(a.size()!=b.size())return false;const auto x=a.convertToFormat(QImage::Format_RGB888),y=b.convertToFormat(QImage::Format_RGB888);for(int i=0;i<x.height();++i)if(std::memcmp(x.constScanLine(i),y.constScanLine(i),size_t(x.width()*3)))return false;return true;}
QAction* action(Editor& e,const QString& text){for(auto* a:e.findChildren<QAction*>())if(a->text()==text)return a;return nullptr;}
QPoint rangePoint(Timeline* t,int frame,bool blank=false){return {100+frame*3,int(blank?t->rangeStripRect().bottom()-7:t->rangeStripRect().top()+12)};}
void armRange(Timeline* t){
    QTest::mouseClick(t->viewport(),Qt::RightButton,Qt::NoModifier,rangePoint(t,42,true));
    auto* menu=qobject_cast<QMenu*>(QApplication::activePopupWidget());QVERIFY(menu);QAction* create=nullptr;for(auto* a:menu->actions())if(a->text()=="新建范围")create=a;QVERIFY(create);menu->hide();create->trigger();QVERIFY(t->creatingRange());
}
void activate(QComboBox* box,int row){box->setCurrentIndex(row);emit box->activated(row);}
}
class RangeEditorTests final:public QObject {
    Q_OBJECT
private slots:
    void blankAreaDragRetainsClipTarget_data(){
        QTest::addColumn<int>("begin");QTest::addColumn<int>("end");
        QTest::newRow("forward")<<42<<74;QTest::newRow("reverse")<<74<<42;QTest::newRow("one-frame")<<42<<43;QTest::newRow("stationary-one-frame")<<42<<42;
    }
    void blankAreaDragRetainsClipTarget(){
        QFETCH(int,begin);QFETCH(int,end);
        auto p=Project::load(".deps/prototype/test-project.json");p.markers.clear();p.savedRanges.clear();p.range.reset();for(auto& c:p.clips)c.effects.clear();
        QTemporaryDir dir;const auto file=dir.filePath("project.json");p.save(file);
        Editor editor;editor.openProject(file);editor.show();editor.activateWindow();QVERIFY(QTest::qWaitForWindowActive(&editor));
        auto* timeline=editor.findChild<Timeline*>();editor.findChild<QScrollArea*>("workspaceScroll")->ensureWidgetVisible(timeline,0,0);QCoreApplication::processEvents();auto* view=timeline->viewport();const auto selected=timeline->selected();const auto original=editor.project().clips;const auto builds=editor.graphBuildCount();
        QVERIFY(!selected.isNull());QCOMPARE(editor.findChild<QComboBox*>("rangeScope")->currentIndex(),0);QSignalSpy created(timeline,&Timeline::rangeCreated);
        armRange(timeline);const QPoint first=rangePoint(timeline,begin,true),last=rangePoint(timeline,end,true);const Range expected{{std::min(begin,end)},{begin==end?end+1:std::max(begin,end)}};QVERIFY(view->visibleRegion().contains(first));QVERIFY(view->visibleRegion().contains(last));
        QTest::mousePress(view,Qt::LeftButton,Qt::NoModifier,first);
        QCOMPARE(timeline->selected(),selected);QVERIFY(!timeline->regions().empty());QVERIFY(!editor.windowTitle().startsWith("*"));
        QTest::mouseMove(view,last);QCOMPARE(timeline->selected(),selected);QVERIFY(editor.project().savedRanges.empty());QCOMPARE(created.size(),0);
        QTest::mouseRelease(view,Qt::LeftButton,Qt::NoModifier,last);
        QCOMPARE(created.size(),1);QCOMPARE(editor.project().savedRanges.size(),size_t(1));QVERIFY(editor.project().range);QCOMPARE(*editor.project().range,expected);
        const auto saved=editor.project().savedRanges.front();QCOMPARE(saved.span,expected);QCOMPARE(saved.target.scope,RangeScope::Clip);QCOMPARE(saved.target.clip,selected);
        QCOMPARE(timeline->selected(),selected);QCOMPARE(editor.project().clips,original);QCOMPARE(editor.graphBuildCount(),builds);
        // Only creating the range enters history; pressing and moving do not.
        QTest::keyClick(timeline,Qt::Key_Z,Qt::ControlModifier);QVERIFY(editor.project().savedRanges.empty());QCOMPARE(editor.project().clips,original);
        QTest::keyClick(timeline,Qt::Key_Y,Qt::ControlModifier);QCOMPARE(editor.project().savedRanges.size(),size_t(1));QCOMPARE(editor.project().savedRange(saved.id).span,expected);
        // Undo/redo deliberately clears the active range; reselect the restored line.
        QVERIFY(!editor.project().range);QTest::mouseClick(view,Qt::LeftButton,Qt::NoModifier,timeline->rangeLineRect(0).center().toPoint());QVERIFY(editor.project().range);QCOMPARE(*editor.project().range,expected);
        editor.findChild<QDoubleSpinBox*>("zoomFirst")->setValue(1.5);
        for(auto* b:editor.findChildren<QPushButton*>())if(b->text()=="应用范围缩放 / 更新")b->click();
        const auto& clip=editor.project().clip(selected);QCOMPARE(clip.effects.size(),size_t(1));const auto& effect=clip.effects.front();QCOMPARE(effect.kind,EffectKind::Zoom);
        QCOMPARE(effect.start,frameTime(expected.start));QCOMPARE(effect.end,frameTime(expected.end));QCOMPARE(effect.first,1.5);
        for(const auto& c:original)if(c.id!=selected)QCOMPARE(editor.project().clip(c.id),c);
        const auto edited=editor.project().clips;QTest::keyClick(timeline,Qt::Key_Z,Qt::ControlModifier);QCOMPARE(editor.project().clips,original);
        QTest::keyClick(timeline,Qt::Key_Y,Qt::ControlModifier);QCOMPARE(editor.project().clips,edited);
        // A blank click cancels selection on release, while a drag keeps its target.
        QTest::mousePress(view,Qt::LeftButton,Qt::NoModifier,rangePoint(timeline,42,true));QCOMPARE(timeline->selected(),selected);
        QTest::mouseRelease(view,Qt::LeftButton,Qt::NoModifier,rangePoint(timeline,42,true));QTRY_VERIFY(timeline->selected().isNull());QVERIFY(timeline->regions().empty());QVERIFY(!editor.project().range);
        QCOMPARE(editor.project().savedRanges.size(),size_t(1));QCOMPARE(editor.project().clips,edited);QCOMPARE(created.size(),1);
        // Escape during a gesture must not create a range when the mouse is released.
        QTest::mouseClick(view,Qt::LeftButton,Qt::NoModifier,{250,60});QCOMPARE(timeline->selected(),selected);
        armRange(timeline);QTest::mousePress(view,Qt::LeftButton,Qt::NoModifier,first);QTest::mouseMove(view,last);QTest::keyClick(timeline,Qt::Key_Escape);QTest::mouseRelease(view,Qt::LeftButton,Qt::NoModifier,last);
        QCOMPARE(created.size(),1);QVERIFY(timeline->selected().isNull());QVERIFY(!editor.project().range);QCOMPARE(editor.project().savedRanges.size(),size_t(1));QCOMPARE(editor.project().clips,edited);
    }
    void clearedClipCannotReceiveEffects_data(){QTest::addColumn<bool>("escape");QTest::newRow("escape")<<true;QTest::newRow("blank-area")<<false;}
    void clearedClipCannotReceiveEffects(){
        QFETCH(bool,escape);
        Editor editor;editor.openProject(".deps/prototype/test-project.json");editor.show();editor.activateWindow();QVERIFY(QTest::qWaitForWindowActive(&editor));
        auto* timeline=editor.findChild<Timeline*>();QVERIFY(!timeline->selected().isNull());QVERIFY(!timeline->regions().empty());
        QTRY_VERIFY_WITH_TIMEOUT(!editor.findChild<VideoSurface*>()->updating(),15000);
        const auto original=editor.project().clips;const auto builds=editor.graphBuildCount();
        if(escape)QTest::keyClick(timeline,Qt::Key_Escape);else QTest::mouseClick(timeline->viewport(),Qt::LeftButton,Qt::NoModifier,rangePoint(timeline,220,true));
        QTRY_VERIFY(timeline->selected().isNull());QVERIFY(timeline->regions().empty());QVERIFY(!editor.project().range);
        QVERIFY(timeline->rangeStripRect().isEmpty());
        // Editor must reject even a stale range event, independently of hit testing.
        emit timeline->rangePicked(30,60);QVERIFY(!editor.project().range);
        for(auto* b:editor.findChildren<QPushButton*>())if(b->text()=="应用范围缩放 / 更新")b->click();
        QCOMPARE(editor.project().clips,original);QCOMPARE(editor.graphBuildCount(),builds);QVERIFY(!editor.windowTitle().startsWith("*"));
        // Explicit track targets remain available after clearing object selection.
        editor.findChild<QComboBox*>("rangeScope")->setCurrentIndex(1);QTest::keyClick(timeline,Qt::Key_Escape);QVERIFY(!timeline->regions().empty());
        QTest::mouseClick(timeline->viewport(),Qt::LeftButton,Qt::NoModifier,{20,45});QTest::mouseClick(timeline->viewport(),Qt::LeftButton,Qt::NoModifier,rangePoint(timeline,45));QVERIFY(editor.project().range);
    }
    void markerSplitUsesExplicitTracks_data(){
        QTest::addColumn<bool>("contextMenu");QTest::addColumn<int>("scope");
        QTest::newRow("razor-track")<<false<<1;QTest::newRow("menu-track")<<true<<1;
        QTest::newRow("razor-sequence")<<false<<2;QTest::newRow("menu-sequence")<<true<<2;
    }
    void markerSplitUsesExplicitTracks(){
        QFETCH(bool,contextMenu);QFETCH(int,scope);
        auto p=Project::load(".deps/prototype/test-project.json");p.markers={{QUuid::createUuid(),{90},"分割"}};p.range.reset();
        QTemporaryDir dir;const auto file=dir.filePath("project.json");p.save(file);Editor editor;editor.openProject(file);editor.show();editor.activateWindow();QVERIFY(QTest::qWaitForWindowActive(&editor));
        auto* timeline=editor.findChild<Timeline*>();const auto selected=timeline->selected();QCOMPARE(editor.project().clip(selected).track,Track::Video);
        editor.findChild<QComboBox*>("rangeScope")->setCurrentIndex(scope);
        const auto targets=editor.findChild<QToolButton*>("effectTargets")->menu()->actions();targets[2]->trigger();targets[0]->trigger();
        QCOMPARE(editor.findChild<QComboBox*>("targetTrack")->currentIndex(),0);QCOMPARE(timeline->selected(),selected);
        auto split=[&]{
            if(contextMenu){
                QTest::mouseClick(timeline->viewport(),Qt::RightButton,Qt::NoModifier,{370,25});auto* menu=qobject_cast<QMenu*>(QApplication::activePopupWidget());QVERIFY(menu);
                QAction* splitAction=nullptr;for(auto* a:menu->actions())if(a->text()=="在此处分割")splitAction=a;QVERIFY(splitAction);menu->hide();splitAction->trigger();
                editor.activateWindow();timeline->setFocus();QVERIFY(QTest::qWaitForWindowActive(&editor));
            }else{editor.findChild<QToolButton*>("razorTool")->click();QTest::mouseMove(timeline->viewport(),{370,25});QTest::mouseClick(timeline->viewport(),Qt::LeftButton,Qt::NoModifier,{370,25});}
        };
        const auto original=editor.project().clips;split();QCOMPARE(editor.project().clips.size(),original.size()+1);
        for(const auto& c:original)if(c.track!=Track::External)QCOMPARE(editor.project().clip(c.id),c);
        QVERIFY(std::any_of(editor.project().clips.begin(),editor.project().clips.end(),[](const auto& c){return c.track==Track::External&&c.start.value==90;}));
        const auto externalSplit=editor.project().clips;QTest::keyClick(timeline,Qt::Key_Z,Qt::ControlModifier);QCOMPARE(editor.project().clips,original);
        QTest::keyClick(timeline,Qt::Key_Y,Qt::ControlModifier);QCOMPARE(editor.project().clips,externalSplit);
        // An existing cut must not fall back to the displayed V1 clip.
        split();QCOMPARE(editor.project().clips,externalSplit);QTest::keyClick(timeline,Qt::Key_Z,Qt::ControlModifier);QCOMPARE(editor.project().clips,original);
        // Multi-track selection expands links, but never splits a linked pair twice.
        targets[0]->trigger();targets[1]->trigger();split();QCOMPARE(editor.project().clips.size(),original.size()+3);
        const auto allSplit=editor.project().clips;QTest::keyClick(timeline,Qt::Key_Z,Qt::ControlModifier);QCOMPARE(editor.project().clips,original);
        QTest::keyClick(timeline,Qt::Key_Y,Qt::ControlModifier);QCOMPARE(editor.project().clips,allSplit);QTest::keyClick(timeline,Qt::Key_Z,Qt::ControlModifier);
        targets[1]->trigger(); // V1 + A2; A1 must still be protected through its link.
        for(int locked:{1,2}){editor.findChild<QToolButton*>(QString("track%1锁").arg(locked))->click();const auto before=editor.project();split();QCOMPARE(editor.project(),before);editor.findChild<QToolButton*>(QString("track%1锁").arg(locked))->click();}
    }
    void directRangesAndExport_data(){
        QTest::addColumn<QString>("codec");QTest::addColumn<int>("qualityIndex");QTest::addColumn<int>("qualityValue");QTest::addColumn<bool>("whole");QTest::addColumn<QString>("container");
        for(const auto& container:{QString("mkv"),QString("mp4")})for(const auto& codec:{QString("libx264"),QString("h264_nvenc")})for(int index=0;index<3;++index){
            const auto name=container+"-"+codec+"-"+QString::number(index);
            QTest::newRow(qPrintable(name))<<codec<<index<<((codec=="libx264"?18:20)+2*index)<<(index!=1)<<container;
        }
    }
    void directRangesAndExport(){
        QFETCH(QString,codec);QFETCH(int,qualityIndex);QFETCH(int,qualityValue);QFETCH(bool,whole);QFETCH(QString,container);
        auto p=Project::load(".deps/prototype/test-project.json");p.markers.clear();for(int f:{30,60,90,120,150})p.markers.push_back({QUuid::createUuid(),{f},{}});p.range.reset();p.savedRanges.clear();
        QTemporaryDir dir(QDir::current().filePath(".deps/prototype/direct-ui-XXXXXX"));QVERIFY(dir.isValid());const auto file=dir.filePath("project.json");p.save(file);
        Editor editor;editor.openProject(file);editor.show();editor.activateWindow();QVERIFY(QTest::qWaitForWindowActive(&editor));auto* timeline=editor.findChild<Timeline*>();auto* surface=editor.findChild<VideoSurface*>();QTRY_VERIFY_WITH_TIMEOUT(!surface->updating(),15000);
        editor.findChild<QComboBox*>("rangeScope")->setCurrentIndex(1);const auto builds=editor.graphBuildCount();
        QVERIFY(!editor.findChild<QComboBox*>("savedRanges"));QVERIFY(!editor.findChild<QToolButton*>("saveRange"));QVERIFY(!editor.findChild<QToolButton*>("clearRange"));QVERIFY(!action(editor,"I 入点"));QVERIFY(!action(editor,"O 出点"));
        auto pick=[&](int start,int end){armRange(timeline);const auto a=rangePoint(timeline,start,true),b=rangePoint(timeline,end,true);QTest::mousePress(timeline->viewport(),Qt::LeftButton,Qt::NoModifier,a);QTest::mouseMove(timeline->viewport(),b);QTest::mouseRelease(timeline->viewport(),Qt::LeftButton,Qt::NoModifier,b);};
        // A single natural interval is only selection, no dirty flag or undo step.
        QTest::mouseClick(timeline->viewport(),Qt::LeftButton,Qt::NoModifier,rangePoint(timeline,45));QCOMPARE(*editor.project().range,(Range{{30},{60}}));QVERIFY(!editor.windowTitle().startsWith("*"));
        pick(30,90);pick(60,120);QCOMPARE(editor.project().savedRanges.size(),size_t(2));const auto r1=editor.project().savedRanges[0].id,r2=editor.project().savedRanges[1].id;
        const auto first=timeline->rangeLineRect(0).center().toPoint(),second=timeline->rangeLineRect(1).center().toPoint();QVERIFY(first.y()!=second.y());
        QTest::mouseClick(timeline->viewport(),Qt::LeftButton,Qt::NoModifier,first);QCOMPARE(*editor.project().range,(Range{{30},{90}}));
        editor.findChild<QDoubleSpinBox*>("rangeStart")->setFocus();QCOMPARE(*editor.project().range,(Range{{30},{90}}));
        QTest::mouseClick(timeline->viewport(),Qt::LeftButton,Qt::NoModifier,second);QCOMPARE(*editor.project().range,(Range{{60},{120}}));QCOMPARE(editor.graphBuildCount(),builds);
        // Selection changes do not occupy history: undo removes the second line.
        QTest::keyClick(timeline,Qt::Key_Z,Qt::ControlModifier);QCOMPARE(editor.project().savedRanges.size(),size_t(1));QTest::keyClick(timeline,Qt::Key_Y,Qt::ControlModifier);QCOMPARE(editor.project().savedRanges.size(),size_t(2));
        QTest::mouseClick(timeline->viewport(),Qt::RightButton,Qt::NoModifier,first);auto* menu=qobject_cast<QMenu*>(QApplication::activePopupWidget());QVERIFY(menu);QCOMPARE(*editor.project().range,(Range{{30},{90}}));
        QAction* exportAction=nullptr;for(auto* a:menu->actions())if(a->text()=="导出此段")exportAction=a;QVERIFY(exportAction);menu->hide();exportAction->trigger();
        auto* dialog=editor.findChild<QDialog*>("exportDialog");QVERIFY(dialog->isVisible());QVERIFY(editor.findChild<QLabel*>("exportSummary")->text().contains("[30, 90)"));QCOMPARE(*editor.project().range,(Range{{30},{90}}));
        auto* formatBox=editor.findChild<QComboBox*>("exportFormat");QVERIFY(formatBox);activate(formatBox,formatBox->findData(container));
        auto* codecBox=editor.findChild<QComboBox*>("exportCodec");QVERIFY(codecBox);
        QCOMPARE(codecBox->count(),3);QCOMPARE(codecBox->currentData().toString(),QString("libx264"));
        QVERIFY(codecBox->findData("av1_nvenc")>=0);const int codecIndex=codecBox->findData(codec);QVERIFY(codecIndex>=0);
        if(codec!="libx264")activate(codecBox,codecIndex);
        auto* qualityBox=editor.findChild<QComboBox*>("exportQuality");QVERIFY(qualityBox&&qualityBox->isVisible());
        QCOMPARE(qualityBox->currentIndex(),0);QCOMPARE(qualityBox->count(),3);activate(qualityBox,qualityIndex);
        const QString level=QStringList{"current","balanced","smaller"}[qualityIndex];
        editor.findChild<QCheckBox*>("exportRange")->setChecked(!whole);
        const int firstFrame=whole?0:30,lastFrame=whole?editor.project().length().value:90;
        const int frameCount=lastFrame-firstFrame;const auto projectBeforeExport=editor.project();const auto buildsBeforeExport=editor.graphBuildCount();
        const auto output=dir.filePath("range."+container);editor.findChild<QLineEdit*>("exportPath")->setText(dir.filePath("range"));auto* exporter=editor.findChild<Export*>();QVERIFY(exporter);QSignalSpy done(exporter,&Export::done),stages(exporter,&Export::stageChanged);
        bool invalidCompletion=false;
        connect(exporter,&Export::stageChanged,&editor,[&](const QString& text){
            if(text=="正在编码"||text=="正在校验") {
                if(editor.findChild<QProgressBar*>("exportProgress")->value()==100||editor.findChild<QLabel*>("exportNotice")->text()!=text)invalidCompletion=true;
            }
        });
        editor.findChild<QPushButton*>("startExport")->click();QVERIFY(exporter->running());QCOMPARE(editor.findChild<QLineEdit*>("exportPath")->text(),output);
        // A running task owns its configuration even while the next export choices change.
        activate(formatBox,formatBox->findData(container=="mkv"?"mp4":"mkv"));
        editor.findChild<QCheckBox*>("exportRange")->setChecked(whole);
        activate(codecBox,codecBox->findData(codec=="libx264"?"h264_nvenc":"libx264"));
        activate(qualityBox,qualityIndex==0?2:0);
        QCOMPARE(editor.project(),projectBeforeExport);QCOMPARE(editor.graphBuildCount(),buildsBeforeExport);
        QTRY_COMPARE_WITH_TIMEOUT(done.size(),1,90000);QVERIFY2(done[0][1].toString().isEmpty(),qPrintable(done[0][1].toString()));QVERIFY(QFileInfo::exists(output));
        QVERIFY(!invalidCompletion);QCOMPARE(editor.findChild<QProgressBar*>("exportProgress")->value(),100);
        QVERIFY(editor.findChild<QLabel*>("exportNotice")->text().startsWith("导出完成"));
        QStringList stageTexts;for(const auto& stage:stages)stageTexts<<stage[0].toString();
        QVERIFY(stageTexts.contains("正在编码"));QVERIFY(stageTexts.contains("正在校验"));QVERIFY(QFileInfo::exists(exporter->diagnosticPath()));
        // Exercise the ordinary export button without a benchmark override.
        QFile diagnostic(exporter->diagnosticPath());QVERIFY(diagnostic.open(QIODevice::ReadOnly));
        const auto trace=QJsonDocument::fromJson(diagnostic.readAll()).object();
        QCOMPARE(trace["status"].toString(),QString("success"));
        const auto settings=trace["settings"].toObject(),worker=trace["workerConfiguration"].toObject();
        QCOMPARE(settings["vcodec"].toString(),codec);QCOMPARE(worker["vcodec"].toString(),codec);
        QVERIFY(settings["requestedH264Threads"].isNull());
        for(const auto& configured:{settings,worker}) {
            QCOMPARE(configured["container"].toString(),container);QCOMPARE(configured["muxer"].toString(),container=="mkv"?QString("matroska"):QString("mp4"));
            if(container=="mp4")QCOMPARE(configured["muxFlags"].toString(),QString("+faststart"));else QVERIFY(configured["muxFlags"].isNull());
            QCOMPARE(configured["consumerThreads"].toInt(),2);QCOMPARE(configured["decoderThreads"].toInt(),2);QCOMPARE(configured["real_time"].toInt(),-2);
            QCOMPARE(configured["videoEncoderThreads"].toInt(),codec=="libx264"?8:2);
            QCOMPARE(configured["videoThreadProperty"].toString(),codec=="libx264"?QString("vthreads"):QString("threads"));
            QCOMPARE(configured["qualityMode"].toString(),codec=="libx264"?QString("crf"):QString("cq"));
            QCOMPARE(configured["quality"].toInt(),qualityValue);
            QCOMPARE(configured["qualityLevel"].toString(),level);QCOMPARE(configured["requestedQuality"].toString(),level);
            QCOMPARE(configured["configurationSource"].toString(),QString("product-quality"));
            QCOMPARE(configured["preset"].toString(),codec=="libx264"?QString("fast"):QString("p5"));
        }
        const auto evidence=trace["encoderEvidence"].toObject();QVERIFY(evidence["available"].toBool());
        if(codec=="libx264") {QCOMPARE(evidence["threads"].toInt(),8);QCOMPARE(evidence["crf"].toDouble(),double(qualityValue));QCOMPARE(evidence,exportH264Evidence(output));}
        else {
            QVERIFY(settings["requestedNvencSettings"].isNull());QCOMPARE(evidence["codec"].toString(),codec);
            QVERIFY(evidence["codecOpenAtClose"].toBool());QVERIFY(evidence["acceptedSendCallsAtClose"].toInteger()>=frameCount);
            const auto actual=evidence["encoderOptionsAtClose"].toObject();
            QCOMPARE(actual["cq"].toDouble(),double(qualityValue));QCOMPARE(actual["presetName"].toString(),QString("p5"));
            QCOMPARE(actual["rcName"].toString(),QString("vbr"));QCOMPARE(actual["tuneName"].toString(),QString("hq"));
            QCOMPARE(actual["multipassName"].toString(),QString("disabled"));
            QVERIFY(!exportH264Evidence(output)["available"].toBool());
        }
        QProcess probe;probe.start("ffprobe",{"-v","error","-select_streams","v:0","-count_frames","-show_entries","stream=nb_read_frames","-of","csv=p=0",output});QVERIFY(probe.waitForFinished(15000));QCOMPARE(probe.readAllStandardOutput().trimmed(),QByteArray::number(frameCount));
        QProcess compare;compare.start(QCoreApplication::applicationDirPath()+"/verify-export.exe",{file,output,QString::number(firstFrame),QString::number(lastFrame),dir.filePath("comparison.json"),"--strict-audio"});const bool compared=compare.waitForFinished(30000)&&compare.exitCode()==0;if(!compared)dir.setAutoRemove(false);QVERIFY2(compared,qPrintable(QString::fromUtf8(compare.readAllStandardError())+" Evidence: "+dir.path()));
        dialog->reject();editor.activateWindow();timeline->setFocus();QTest::qWait(100);QVERIFY(QTest::qWaitForWindowActive(&editor));
        const auto clips=editor.project().clips;
        QTest::keyClick(timeline,Qt::Key_Escape);QVERIFY(!editor.project().range);QCOMPARE(editor.project().savedRanges.size(),size_t(2));QCOMPARE(editor.project().clips,clips);
        QTest::mouseClick(timeline->viewport(),Qt::LeftButton,Qt::NoModifier,{20,45});
        // Endpoint movement changes this line, not its overlapping neighbour.
        const auto end=timeline->rangeLineRect(0);QTest::mousePress(timeline->viewport(),Qt::LeftButton,Qt::NoModifier,{100+90*3,int(end.center().y())});QTest::mouseMove(timeline->viewport(),{100+95*3,int(end.center().y())});QTest::mouseRelease(timeline->viewport(),Qt::LeftButton,Qt::NoModifier,{100+95*3,int(end.center().y())});
        QCOMPARE(editor.project().savedRange(r1).span,(Range{{30},{95}}));QCOMPARE(editor.project().savedRange(r2).span,(Range{{60},{120}}));QTest::keyClick(timeline,Qt::Key_Z,Qt::ControlModifier);QCOMPARE(editor.project().savedRange(r1).span,(Range{{30},{90}}));
        QTest::mouseClick(timeline->viewport(),Qt::RightButton,Qt::NoModifier,second);menu=static_cast<QMenu*>(QApplication::activePopupWidget());QVERIFY(menu);QAction* remove=nullptr;for(auto* a:menu->actions())if(a->text()=="删除范围线")remove=a;QVERIFY(remove);menu->hide();remove->trigger();QCOMPARE(editor.project().savedRanges.size(),size_t(1));QCOMPARE(editor.project().clips,clips);
        QTest::keyClick(timeline,Qt::Key_Z,Qt::ControlModifier);QCOMPARE(editor.project().savedRanges.size(),size_t(2));
        editor.project().save(file);editor.openProject(file);QCOMPARE(editor.project().savedRange(r1).span,(Range{{30},{90}}));QCOMPARE(editor.project().savedRange(r2).span,(Range{{60},{120}}));
        QTest::mouseClick(timeline->viewport(),Qt::LeftButton,Qt::NoModifier,timeline->rangeLineRect(0).center().toPoint());QVERIFY(editor.project().range);editor.findChild<QListWidget*>("videoAssets")->setCurrentRow(0);QVERIFY(!editor.project().range);QCOMPARE(editor.project().savedRanges.size(),size_t(2));
        QDir().mkpath(".deps/prototype/direct");QVERIFY(editor.grab().save(".deps/prototype/direct/editor.png"));
    }
    void razorMarkersAndRejections(){
        auto p=Project::load(".deps/prototype/test-project.json");p.markers={{QUuid::createUuid(),{30},"准确帧"},{QUuid::createUuid(),{120},"切点"}};p.range.reset();
        QTemporaryDir dir;const auto file=dir.filePath("project.json");p.save(file);Editor editor;editor.openProject(file);editor.show();editor.activateWindow();QVERIFY(QTest::qWaitForWindowActive(&editor));auto* timeline=editor.findChild<Timeline*>();
        auto* razor=editor.findChild<QToolButton*>("razorTool");razor->click();const auto original=editor.project().clips;
        QTest::mouseMove(timeline->viewport(),{192,25});QTest::mouseClick(timeline->viewport(),Qt::LeftButton,Qt::NoModifier,{192,25});QCOMPARE(editor.project().clips.size(),original.size()+2);int at30=0;for(const auto& c:editor.project().clips)if(c.start.value==30)++at30;QCOMPARE(at30,2);
        QTest::keyClick(timeline,Qt::Key_Z,Qt::ControlModifier);QCOMPARE(editor.project().clips,original);
        editor.findChild<QToolButton*>("track1锁")->click();QTest::mouseClick(timeline->viewport(),Qt::LeftButton,Qt::NoModifier,{190,25});QCOMPARE(editor.project().clips,original);editor.findChild<QToolButton*>("track1锁")->click();
        QTest::mouseClick(timeline->viewport(),Qt::LeftButton,Qt::NoModifier,{460,25});QCOMPARE(editor.project().clips,original);
        editor.findChild<QToolButton*>("selectTool")->click();QTest::mouseClick(timeline->viewport(),Qt::LeftButton,Qt::NoModifier,{190,25});QTest::mouseClick(timeline->viewport(),Qt::LeftButton,Qt::ControlModifier,{460,25});QCOMPARE(timeline->selectedMarkers().size(),size_t(2));QTest::mouseClick(timeline->viewport(),Qt::LeftButton,Qt::ControlModifier,{190,25});QCOMPARE(timeline->selectedMarkers().size(),size_t(1));QTest::keyClick(timeline,Qt::Key_Escape);QVERIFY(timeline->selectedMarkers().empty());
        // Overlap preserves time and creates linked tracks in one history step.
        emit timeline->assetDropped(p.assets.front().id,90,0);QCOMPARE(editor.project().clips.size(),original.size()+2);QCOMPARE(editor.project().tracks.size(),size_t(5));for(const auto& c:original)QCOMPARE(editor.project().clip(c.id),c);
        QTest::keyClick(timeline,Qt::Key_Z,Qt::ControlModifier);QCOMPARE(editor.project().clips,original);QCOMPARE(editor.project().tracks.size(),size_t(3));
        const auto second=std::find_if(original.begin(),original.end(),[](const auto& c){return c.track==Track::Video&&c.start.value==120;});QVERIFY(second!=original.end());emit timeline->moved(second->id,90,int(second->track));QCOMPARE(editor.project().clip(second->id).start.value,90);QCOMPARE(editor.project().tracks.size(),size_t(5));

    }
    void markerMenuPreciseRangeAndAudio(){
        auto p=Project::load(".deps/prototype/test-project.json");p.markers={{QUuid::createUuid(),{30},"一"},{QUuid::createUuid(),{90},"三"}};p.savedRanges.clear();p.range.reset();p.tracks[1].gain=.7;for(auto& c:p.clips)if(c.track==Track::Original)c.gain=.73;QTemporaryDir dir;const auto file=dir.filePath("project.json");p.save(file);
        Editor editor;editor.openProject(file);editor.show();editor.activateWindow();QVERIFY(QTest::qWaitForWindowActive(&editor));auto* timeline=editor.findChild<Timeline*>();
        QTest::mouseClick(timeline->viewport(),Qt::RightButton,Qt::NoModifier,{190,25});auto* menu=static_cast<QMenu*>(QApplication::activePopupWidget());QVERIFY(menu);QMenu* pairs=nullptr;for(auto* a:menu->actions())if(a->text()=="与另一标记组成范围")pairs=a->menu();QVERIFY(pairs&&pairs->actions().size()==1);menu->hide();pairs->actions()[0]->trigger();QCOMPARE(editor.project().savedRanges.size(),size_t(1));QCOMPARE(editor.project().savedRanges[0].span,(Range{{30},{90}}));
        const auto original=editor.project().clips;QTest::mouseClick(timeline->viewport(),Qt::LeftButton,Qt::NoModifier,rangePoint(timeline,200,true));QVERIFY(!editor.project().range);QVERIFY(timeline->selectedMarkers().empty());QCOMPARE(editor.project().clips,original);
        QTest::mouseClick(timeline->viewport(),Qt::LeftButton,Qt::NoModifier,{250,60}); // Reselect a clip after the blank click.
        QCOMPARE(editor.findChild<QComboBox*>("rangeScope")->currentIndex(),0);const auto rangeClip=timeline->selected();QVERIFY(!rangeClip.isNull());
        armRange(timeline);QTest::mousePress(timeline->viewport(),Qt::LeftButton,Qt::NoModifier,rangePoint(timeline,42,true));QTest::mouseMove(timeline->viewport(),rangePoint(timeline,74,true));QTest::mouseRelease(timeline->viewport(),Qt::LeftButton,Qt::NoModifier,rangePoint(timeline,74,true));QCOMPARE(editor.project().savedRanges.size(),size_t(2));QCOMPARE(editor.project().savedRanges[1].span,(Range{{42},{74}}));QCOMPARE(editor.project().savedRanges[1].target.scope,RangeScope::Clip);QCOMPARE(editor.project().savedRanges[1].target.clip,rangeClip);
        // Selecting an audio clip replaces the old range target and reveals dB controls.
        QTest::mouseClick(timeline->viewport(),Qt::LeftButton,Qt::NoModifier,timeline->framePoint(50,1));QCOMPARE(editor.findChild<QComboBox*>("effectChoice")->currentIndex(),2);QVERIFY(editor.project().range);QCOMPARE(*editor.project().range,(Range{{30},{90}}));const auto audio=timeline->selected();QCOMPARE(editor.project().clip(audio).track,Track::Original);
        auto* gain=editor.findChild<QDoubleSpinBox*>("clipGain");const auto beforeFocus=editor.project();QMetaObject::invokeMethod(gain,"editingFinished");QMetaObject::invokeMethod(editor.findChild<QDoubleSpinBox*>("trackGain"),"editingFinished");QCOMPARE(editor.project(),beforeFocus);gain->setValue(-6);QMetaObject::invokeMethod(gain,"editingFinished");QVERIFY(std::abs(editor.project().clip(audio).gain-std::pow(10.,-.3))<1e-9);
        emit timeline->rangePicked(30,60);editor.findChild<QDoubleSpinBox*>("volumeFirst")->setValue(-60);editor.findChild<QDoubleSpinBox*>("volumeLast")->setValue(0);for(auto* b:editor.findChildren<QToolButton*>())if(b->text()=="淡入 / 淡出")b->setChecked(true);
        for(auto* b:editor.findChildren<QPushButton*>())if(b->text()=="应用范围音量 / 淡入淡出")b->click();const auto& effect=editor.project().clip(audio).effects.back();QCOMPARE(effect.kind,EffectKind::Volume);QCOMPARE(effect.first,0.);QCOMPARE(effect.last,1.);QCOMPARE(effect.start,frameTime({30}));QCOMPARE(effect.end,frameTime({60}));
    }
    void capturesLockSnapshots_data(){QTest::addColumn<QString>("project");QTest::newRow("synthetic")<<"test-project.json";QTest::newRow("real")<<"real-project.json";}
    void capturesLockSnapshots(){
        QFETCH(QString,project);Editor editor;editor.openProject(".deps/prototype/"+project);editor.show();editor.activateWindow();QVERIFY(QTest::qWaitForWindowActive(&editor));
        auto* timeline=editor.findChild<Timeline*>();auto* surface=editor.findChild<VideoSurface*>();auto* button=editor.findChild<QPushButton*>("captureFrame");auto* quality=editor.findChild<QComboBox*>("previewQuality");QVERIFY(button&&!button->icon().isNull());QTRY_VERIFY_WITH_TIMEOUT(!surface->updating(),15000);
        QTemporaryDir dir(QDir::current().filePath(".deps/prototype/capture-ui-XXXXXX"));QVERIFY(dir.isValid());QSignalSpy captured(&editor,&Editor::frameCaptured);QJsonArray metrics;
        emit timeline->seek(90); // Capture before pending seek/effect pixels arrive.
        const auto frozen=editor.project();QElapsedTimer clickTime;clickTime.start();editor.captureCurrentFrame(dir.filePath("half.png"));QVERIFY(editor.capturing());
        emit timeline->rangePicked(30,120);editor.findChild<QDoubleSpinBox*>("cropAmount")->setValue(20);for(auto* b:editor.findChildren<QPushButton*>())if(b->text()=="应用范围裁剪 / 更新")b->click();
        QTRY_COMPARE_WITH_TIMEOUT(captured.size(),1,15000);const auto seekObservedMs=clickTime.elapsed();QVERIFY2(captured[0][1].toString().isEmpty(),qPrintable(captured[0][1].toString()));QCOMPARE(captured[0][3].toInt(),90);
        const auto image=QImage(captured[0][0].toString());QVERIFY(pixelsEqual(image,captureImage({frozen,{},{90},"reference"})));metrics.append(QJsonObject{{"case","pending-seek-then-edit"},{"workerMilliseconds",captured[0][4].toDouble()},{"clickToSignalObservedMs",double(seekObservedMs)}});
        QTRY_VERIFY(!editor.capturing());quality->setCurrentIndex(1);const auto edited=editor.project();captured.clear();editor.captureCurrentFrame(dir.filePath("full.png"));
        QTRY_COMPARE_WITH_TIMEOUT(captured.size(),1,15000);QVERIFY(captured[0][1].toString().isEmpty());QVERIFY(pixelsEqual(QImage(captured[0][0].toString()),captureImage({edited,{},{90},"reference"})));QCOMPARE(QImage(captured[0][0].toString()).size(),image.size());
        const auto fullImage=QImage(captured[0][0].toString());QTRY_VERIFY(!editor.capturing());quality->setCurrentIndex(0);captured.clear();editor.captureCurrentFrame(dir.filePath("same-half.png"));
        QTRY_COMPARE_WITH_TIMEOUT(captured.size(),1,15000);QVERIFY(captured[0][1].toString().isEmpty());QVERIFY(pixelsEqual(QImage(captured[0][0].toString()),fullImage));
        QTRY_VERIFY(!editor.capturing());QTRY_VERIFY_WITH_TIMEOUT(!surface->updating(),15000);editor.findChild<QPushButton*>("playPause")->click();QTRY_VERIFY(surface->presentedPosition()>90);const int presented=surface->presentedPosition();captured.clear();editor.captureCurrentFrame(dir.filePath("playing.png"));
        QTRY_COMPARE_WITH_TIMEOUT(captured.size(),1,15000);QVERIFY(captured[0][1].toString().isEmpty());QCOMPARE(captured[0][3].toInt(),presented);QVERIFY(pixelsEqual(QImage(captured[0][0].toString()),captureImage({edited,{},{presented},"reference"})));
        QTRY_VERIFY(!editor.capturing());editor.findChild<QListWidget*>("videoAssets")->setCurrentRow(0);editor.findChild<QPushButton*>("sourceMonitor")->click();QTRY_VERIFY_WITH_TIMEOUT(!surface->updating(),15000);captured.clear();const auto asset=editor.project().assets.front();clickTime.restart();editor.captureCurrentFrame(dir.filePath("source.png"));editor.findChild<QListWidget*>("videoAssets")->setCurrentRow(1);editor.findChild<QPushButton*>("programMonitor")->click();
        QTRY_COMPARE_WITH_TIMEOUT(captured.size(),1,15000);const auto sourceObservedMs=clickTime.elapsed();QVERIFY(captured[0][1].toString().isEmpty());QVERIFY(captured[0][2].toString().startsWith("源"));QVERIFY(pixelsEqual(QImage(captured[0][0].toString()),captureImage({edited,asset,{0},"reference"})));metrics.append(QJsonObject{{"case","source-then-switch"},{"workerMilliseconds",captured[0][4].toDouble()},{"clickToSignalObservedMs",double(sourceObservedMs)}});
        QDir().mkpath(".deps/prototype/ranges");QFile report(".deps/prototype/ranges/capture-ui-"+project);QVERIFY(report.open(QIODevice::WriteOnly));report.write(QJsonDocument(metrics).toJson());
    }
    void captureDisabledAndClose(){
        Editor editor;editor.show();auto* capture=editor.findChild<QPushButton*>("captureFrame");QVERIFY(!capture->isEnabled());
        editor.importFiles({QDir::current().filePath(".deps/prototype/s3.wav")});QTRY_VERIFY_WITH_TIMEOUT(!editor.importing(),15000);QTRY_VERIFY(!capture->isEnabled());QTRY_VERIFY(capture->toolTip().contains("音频"));
        editor.openProject(".deps/prototype/real-project.json");QTRY_VERIFY_WITH_TIMEOUT(!editor.findChild<VideoSurface*>()->updating(),15000);
        QTemporaryDir dir(QDir::current().filePath(".deps/prototype/close-capture-XXXXXX"));QVERIFY(dir.isValid());const auto path=dir.filePath("closing.png");editor.captureCurrentFrame(path);editor.close();QTRY_VERIFY_WITH_TIMEOUT(!editor.isVisible()&&!editor.capturing(),15000);QVERIFY(!QFileInfo::exists(path));
        QCOMPARE(QDir(dir.path()).entryList(QDir::Files|QDir::Hidden|QDir::NoDotAndDotDot).size(),0);
    }
};
int main(int argc,char** argv){QApplication app(argc,argv);try{Runtime runtime;if(app.arguments().size()>1&&app.arguments()[1]=="--render")return renderProject(app.arguments());RangeEditorTests tests;return QTest::qExec(&tests,argc,argv);}catch(const std::exception& e){std::fprintf(stderr,"%s\n",e.what());return 1;}}
#include "RangeEditorTests.moc"
