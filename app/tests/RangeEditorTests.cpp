#include "ui/Editor.h"
#include <QtTest>
#include <QAction>
#include <QToolButton>
#include <QMenu>
#include <QJsonArray>
#include <QJsonDocument>
#include <cstring>
using namespace cut;
namespace {
bool pixelsEqual(const QImage& a,const QImage& b){if(a.size()!=b.size())return false;const auto x=a.convertToFormat(QImage::Format_RGB888),y=b.convertToFormat(QImage::Format_RGB888);for(int i=0;i<x.height();++i)if(std::memcmp(x.constScanLine(i),y.constScanLine(i),size_t(x.width()*3)))return false;return true;}
QAction* action(Editor& e,const QString& text){for(auto* a:e.findChildren<QAction*>())if(a->text()==text)return a;return nullptr;}
void activate(QComboBox* box,int row){box->setCurrentIndex(row);emit box->activated(row);}
}
class RangeEditorTests final:public QObject {
    Q_OBJECT
private slots:
    void savedRangesAndGapEntrypoints(){
        auto p=Project::load(".deps/prototype/test-project.json");p.markers.clear();for(int f:{30,60,90,120,150})p.markers.push_back({QUuid::createUuid(),{f},{}});
        for(auto& c:p.clips)if(c.start.value==120)c.start={150};p.range.reset();
        QTemporaryDir dir(QDir::current().filePath(".deps/prototype/ranges-ui-XXXXXX"));QVERIFY(dir.isValid());const auto file=dir.filePath("project.json");p.save(file);
        Editor editor;editor.openProject(file);editor.show();editor.activateWindow();QVERIFY(QTest::qWaitForWindowActive(&editor));auto* timeline=editor.findChild<Timeline*>();auto* surface=editor.findChild<VideoSurface*>();QTRY_VERIFY_WITH_TIMEOUT(!surface->updating(),15000);
        auto* scope=editor.findChild<QComboBox*>("rangeScope");auto* saved=editor.findChild<QComboBox*>("savedRanges");scope->setCurrentIndex(1);const auto builds=editor.graphBuildCount();
        auto pick=[&](int start,int end){QTest::mousePress(timeline->viewport(),Qt::LeftButton,Qt::NoModifier,{100+start*3+8,250});QTest::mouseMove(timeline->viewport(),{100+end*3-8,250});QTest::mouseRelease(timeline->viewport(),Qt::LeftButton,Qt::NoModifier,{100+end*3-8,250});};
        pick(30,90);QCOMPARE(*editor.project().range,(Range{{30},{90}}));editor.findChild<QToolButton*>("saveRange")->click();const auto r1=editor.project().savedRanges.front().id;
        pick(60,120);editor.findChild<QToolButton*>("saveRange")->click();QCOMPARE(editor.project().savedRanges.size(),size_t(2));const auto r2=editor.project().savedRanges.back().id;QVERIFY(r1!=r2);
        QElapsedTimer time;time.start();activate(saved,1);timeline->viewport()->repaint();const auto highlightMs=time.nsecsElapsed()/1.0e6;QCOMPARE(*editor.project().range,(Range{{30},{90}}));activate(saved,2);QCOMPARE(*editor.project().range,(Range{{60},{120}}));QCOMPARE(editor.graphBuildCount(),builds);
        pick(120,150);QCOMPARE(*editor.project().range,(Range{{120},{150}}));
        QTest::mouseClick(timeline->viewport(),Qt::LeftButton,Qt::NoModifier,{460,25});QTest::mouseClick(timeline->viewport(),Qt::LeftButton,Qt::ControlModifier,{550,25});action(editor,"两个所选标记 → 范围")->trigger();QCOMPARE(*editor.project().range,(Range{{120},{150}}));
        emit timeline->seek(120);QTRY_VERIFY_WITH_TIMEOUT(!surface->updating(),15000);action(editor,"I 入点")->trigger();emit timeline->seek(149);QTRY_VERIFY_WITH_TIMEOUT(!surface->updating(),15000);action(editor,"O 出点")->trigger();QCOMPARE(*editor.project().range,(Range{{120},{150}}));
        const auto before=editor.project().clips;for(auto* b:editor.findChildren<QPushButton*>())if(b->text()=="应用范围缩放 / 更新")b->click();QCOMPARE(editor.project().clips,before);QCOMPARE(editor.graphBuildCount(),builds);
        pick(90,180);QVERIFY(editor.project().range);QCOMPARE(editor.project().range->start.value,90);QCOMPARE(editor.project().range->end.value,270); // Last natural interval ends at the target boundary.
        activate(saved,1);action(editor,"删除保存范围")->trigger();QCOMPARE(editor.project().savedRanges.size(),size_t(1));QTest::keyClick(&editor,Qt::Key_Z,Qt::ControlModifier);QCOMPARE(editor.project().savedRanges.size(),size_t(2));QTest::keyClick(&editor,Qt::Key_Y,Qt::ControlModifier);QCOMPARE(editor.project().savedRanges.size(),size_t(1));
        editor.project().save(file);editor.openProject(file);QCOMPARE(editor.project().savedRanges.front().id,r2);activate(saved,1);QCOMPARE(*editor.project().range,(Range{{60},{120}}));
        // Display-track changes must not replace explicit multi-track targets.
        scope->setCurrentIndex(2);auto* menu=editor.findChild<QToolButton*>("effectTargets")->menu();menu->actions()[1]->trigger();menu->actions()[2]->trigger();menu->actions()[0]->trigger();
        editor.findChild<QComboBox*>("targetTrack")->setCurrentIndex(2);QCheckBox* lock=nullptr;for(auto* box:editor.findChildren<QCheckBox*>())if(box->text()=="锁定编辑")lock=box;QVERIFY(lock);lock->click();emit timeline->rangePicked(30,90);
        const auto locked=editor.project().clips;QPushButton* volume=nullptr;for(auto* b:editor.findChildren<QPushButton*>())if(b->text()=="应用范围音量 / 淡入淡出")volume=b;QVERIFY(volume);volume->click();QCOMPARE(editor.project().clips,locked);
        lock->click();volume->click();int changedAudio=0;for(size_t i=0;i<locked.size();++i){const auto& c=editor.project().clips[i];if(c.track==Track::Video)QCOMPARE(c,locked[i]);else if(c.effects!=locked[i].effects)++changedAudio;}QCOMPARE(changedAudio,2);
        QTest::keyClick(&editor,Qt::Key_Z,Qt::ControlModifier);QCOMPARE(editor.project().clips,locked);
        activate(saved,1);QTRY_VERIFY_WITH_TIMEOUT(!surface->updating(),15000);QDir().mkpath(".deps/prototype/ranges");QVERIFY(editor.grab().save(".deps/prototype/ranges/range-editor.png"));QFile report(".deps/prototype/ranges/range-ui.json");QVERIFY(report.open(QIODevice::WriteOnly));report.write(QJsonDocument(QJsonObject{{"activationToQtPaintMs",highlightMs},{"noNewGraph",true},{"overlappingSavedRanges",true},{"gapEntrypointsAgree",true}}).toJson());
    }
    void capturesLockSnapshots_data(){QTest::addColumn<QString>("project");QTest::newRow("synthetic")<<"test-project.json";QTest::newRow("real")<<"real-project.json";}
    void capturesLockSnapshots(){
        QFETCH(QString,project);Editor editor;editor.openProject(".deps/prototype/"+project);editor.show();editor.activateWindow();QVERIFY(QTest::qWaitForWindowActive(&editor));
        auto* timeline=editor.findChild<Timeline*>();auto* surface=editor.findChild<VideoSurface*>();auto* button=editor.findChild<QPushButton*>("captureFrame");auto* quality=editor.findChild<QComboBox*>("previewQuality");QVERIFY(button&&!button->icon().isNull());QTRY_VERIFY_WITH_TIMEOUT(!surface->updating(),15000);
        QTemporaryDir dir(QDir::current().filePath(".deps/prototype/capture-ui-XXXXXX"));QVERIFY(dir.isValid());QSignalSpy captured(&editor,&Editor::frameCaptured);QJsonArray metrics;
        emit timeline->seek(90); // Capture before pending seek/effect pixels arrive.
        const auto frozen=editor.project();QElapsedTimer clickTime;clickTime.start();editor.captureCurrentFrame(dir.filePath("half.png"));QVERIFY(editor.capturing());
        emit timeline->rangePicked(30,120);editor.findChild<QDoubleSpinBox*>("cropAmount")->setValue(.2);for(auto* b:editor.findChildren<QPushButton*>())if(b->text()=="应用范围裁剪 / 更新")b->click();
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
int main(int argc,char** argv){QApplication app(argc,argv);try{Runtime runtime;RangeEditorTests tests;return QTest::qExec(&tests,argc,argv);}catch(const std::exception& e){std::fprintf(stderr,"%s\n",e.what());return 1;}}
#include "RangeEditorTests.moc"
