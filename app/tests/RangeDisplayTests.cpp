#include "ui/Editor.h"
#include <QtTest>
#include <QMenu>
#include <QHelpEvent>
#include <QScreen>
#include <QScrollBar>
#include <QScrollArea>
using namespace cut;
namespace {
QPoint line(Timeline* t,int frame){return {100+frame*3,int(t->rangeStripRect().top()+12)};}
void trackClick(Timeline* t,int track){QTest::mouseClick(t->viewport(),Qt::LeftButton,Qt::NoModifier,{98,int(t->trackRect(track).top()+5)});}
}
class RangeDisplayTests final:public QObject {
    Q_OBJECT
private slots:
    void trackMarkersAndBodyIntervalSelection(){
        auto p=Project::load(".deps/prototype/test-project.json");p.markers.clear();p.savedRanges.clear();p.range.reset();QTemporaryDir dir;const auto file=dir.filePath("project.json");p.save(file);
        Editor e;e.openProject(file);e.show();e.activateWindow();QVERIFY(QTest::qWaitForWindowActive(&e));auto* t=e.findChild<Timeline*>();e.findChild<QScrollArea*>("workspaceScroll")->ensureWidgetVisible(t,0,0);QCoreApplication::processEvents();t->zoom(std::min(1.,double(t->viewport()->width()-120)/360));
        e.findChild<QToolButton*>("markerTool")->click();QVERIFY(t->viewport()->visibleRegion().contains(t->framePoint(30,0)));QTest::mouseClick(t->viewport(),Qt::LeftButton,Qt::NoModifier,t->framePoint(30,0));QVERIFY(t->viewport()->visibleRegion().contains(t->framePoint(90,2)));QTest::mouseClick(t->viewport(),Qt::LeftButton,Qt::NoModifier,t->framePoint(90,2));
        QCOMPARE(e.project().markers.size(),size_t(2));QCOMPARE(e.project().markers[0].track,std::optional<Track>{Track::Video});QCOMPARE(e.project().markers[1].track,std::optional<Track>{Track::External});
        const auto marker=e.project().markers[0].id;QVERIFY(e.project().markerApplies(e.project().marker(marker),Track::Original));QVERIFY(!e.project().markerApplies(e.project().marker(marker),Track::External));const auto json=e.project().json(QDir::currentPath());
        e.findChild<QToolButton*>("selectTool")->click();QTest::mouseClick(t->viewport(),Qt::LeftButton,Qt::NoModifier,t->framePoint(45,0));QVERIFY(e.project().range);QCOMPARE(*e.project().range,(Range{{30},{120}}));
        QTest::mouseClick(t->viewport(),Qt::LeftButton,Qt::NoModifier,t->framePoint(100,2));QVERIFY(e.project().range);QCOMPARE(e.project().range->start.value,90);QCOMPARE(e.project().range->end,e.project().clip(t->selected()).end());QCOMPARE(e.project().json(QDir::currentPath()),json);QVERIFY(e.project().savedRanges.empty());
        const auto markerPoint=QPoint(t->framePoint(30,0).x(),int(t->trackRect(0).top()+6));QTest::mouseClick(t->viewport(),Qt::LeftButton,Qt::NoModifier,markerPoint);QCOMPARE(t->selectedMarkers(),(std::vector<MarkerId>{marker}));
        const auto movePoint=QPoint(t->framePoint(40,0).x(),int(t->trackRect(0).top()+6));QTest::mousePress(t->viewport(),Qt::LeftButton,Qt::NoModifier,markerPoint);QTest::mouseMove(t->viewport(),movePoint);QTest::mouseRelease(t->viewport(),Qt::LeftButton,Qt::NoModifier,movePoint);QCOMPARE(e.project().marker(marker).position.value,40);
        QTest::keyClick(t,Qt::Key_Z,Qt::ControlModifier);QCOMPARE(e.project().marker(marker).position.value,30);QCOMPARE(e.project().markers[1].position.value,90);
    }
    void doubleClickDrawSnapsOnlyRelatedMarkers_data(){
        QTest::addColumn<int>("begin");QTest::addColumn<int>("end");QTest::addColumn<int>("left");QTest::addColumn<int>("right");
        QTest::newRow("forward")<<32<<88<<30<<90;QTest::newRow("reverse")<<88<<32<<30<<90;QTest::newRow("unrelated-audio")<<59<<74<<59<<74;
    }
    void doubleClickDrawSnapsOnlyRelatedMarkers(){
        QFETCH(int,begin);QFETCH(int,end);QFETCH(int,left);QFETCH(int,right);
        auto p=Project::load(".deps/prototype/test-project.json");p.markers.clear();p.savedRanges.clear();p.range.reset();p.addMarker({30},Track::Video);p.addMarker({90},Track::Original);p.addMarker({60},Track::External);QTemporaryDir dir;const auto file=dir.filePath("project.json");p.save(file);
        Editor e;e.openProject(file);e.show();e.activateWindow();QVERIFY(QTest::qWaitForWindowActive(&e));auto* t=e.findChild<Timeline*>();e.findChild<QScrollArea*>("workspaceScroll")->ensureWidgetVisible(t,0,0);QCoreApplication::processEvents();const auto selected=t->selected();
        const auto blank=[&](int f){return QPoint(t->framePoint(f,0).x(),int(t->rangeStripRect().bottom()-7));};
        // Include the first click/release of a real double click on blank space.
        QTest::mouseClick(t->viewport(),Qt::LeftButton,Qt::NoModifier,blank(45));QTest::mouseDClick(t->viewport(),Qt::LeftButton,Qt::NoModifier,blank(45));QTest::mouseRelease(t->viewport(),Qt::LeftButton,Qt::NoModifier,blank(45));QVERIFY(t->creatingRange());QCOMPARE(t->selected(),selected);
        QVERIFY(t->viewport()->visibleRegion().contains(blank(begin)));QVERIFY(t->viewport()->visibleRegion().contains(blank(end)));QTest::mousePress(t->viewport(),Qt::LeftButton,Qt::NoModifier,blank(begin));QTest::mouseMove(t->viewport(),blank(end));QVERIFY(e.project().savedRanges.empty());QTest::mouseRelease(t->viewport(),Qt::LeftButton,Qt::NoModifier,blank(end));
        QCOMPARE(e.project().savedRanges.size(),size_t(1));QCOMPARE(e.project().savedRanges.front().span,(Range{{left},{right}}));QCOMPARE(e.project().savedRanges.front().target.clip,selected);
        QTest::keyClick(t,Qt::Key_Z,Qt::ControlModifier);QVERIFY(e.project().savedRanges.empty());QTest::keyClick(t,Qt::Key_Y,Qt::ControlModifier);QCOMPARE(e.project().savedRanges.front().span,(Range{{left},{right}}));
        // Escape from the new entry point cancels without creating another object.
        QTest::mouseDClick(t->viewport(),Qt::LeftButton,Qt::NoModifier,blank(45));QVERIFY(t->creatingRange());QTest::keyClick(t,Qt::Key_Escape);QVERIFY(!t->creatingRange());QCOMPARE(e.project().savedRanges.size(),size_t(1));
    }
    void savedRangeEndpointsSnapToMarkers(){
        auto p=Project::load(".deps/prototype/test-project.json");p.markers.clear();p.savedRanges.clear();p.range.reset();p.addMarker({30},Track::Video);p.addMarker({90},Track::Original);
        const auto clip=std::find_if(p.clips.begin(),p.clips.end(),[](const auto& c){return c.track==Track::Video;})->id;const RangeTarget target{RangeScope::Clip,Track::Video,clip,{}};p.selectRange({{42},{74}},target);const auto id=p.saveRange(target);p.range.reset();
        QTemporaryDir dir;const auto file=dir.filePath("project.json");p.save(file);Editor e;e.openProject(file);e.show();e.activateWindow();QVERIFY(QTest::qWaitForWindowActive(&e));auto* t=e.findChild<Timeline*>();e.findChild<QScrollArea*>("workspaceScroll")->ensureWidgetVisible(t,0,0);QCoreApplication::processEvents();t->zoom(std::min(1.,double(t->viewport()->width()-120)/360));
        const auto drag=[&](bool right,int frame){const auto rect=t->rangeLineRect(0);const QPoint first(int(right?rect.right():rect.left()),int(rect.center().y())),last(t->framePoint(frame,0).x(),first.y());QVERIFY(t->viewport()->visibleRegion().contains(first));QVERIFY(t->viewport()->visibleRegion().contains(last));QTest::mousePress(t->viewport(),Qt::LeftButton,Qt::NoModifier,first);QTest::mouseMove(t->viewport(),last);QTest::mouseRelease(t->viewport(),Qt::LeftButton,Qt::NoModifier,last);};
        drag(true,88);QCOMPARE(e.project().savedRange(id).span,(Range{{42},{90}}));drag(false,32);QCOMPARE(e.project().savedRange(id).span,(Range{{30},{90}}));QCOMPARE(e.project().savedRanges.size(),size_t(1));QCOMPARE(e.project().clips,p.clips);
        QTest::keyClick(t,Qt::Key_Z,Qt::ControlModifier);QCOMPARE(e.project().savedRange(id).span,(Range{{42},{90}}));QTest::keyClick(t,Qt::Key_Z,Qt::ControlModifier);QCOMPARE(e.project().savedRange(id).span,(Range{{42},{74}}));
    }
    void razorSnapsOnTrack_data(){QTest::addColumn<int>("track");QTest::addColumn<int>("click");QTest::addColumn<int>("cut");QTest::newRow("linked-video")<<0<<32<<30;QTest::newRow("unrelated-marker")<<0<<88<<88;QTest::newRow("independent-audio")<<2<<92<<90;}
    void razorSnapsOnTrack(){
        QFETCH(int,track);QFETCH(int,click);QFETCH(int,cut);
        auto p=Project::load(".deps/prototype/test-project.json");p.markers.clear();p.savedRanges.clear();p.range.reset();p.addMarker({30},Track::Video);p.addMarker({90},Track::External);QTemporaryDir dir;const auto file=dir.filePath("project.json");p.save(file);
        Editor e;e.openProject(file);e.show();e.activateWindow();QVERIFY(QTest::qWaitForWindowActive(&e));auto* t=e.findChild<Timeline*>();e.findChild<QScrollArea*>("workspaceScroll")->ensureWidgetVisible(t,0,0);QCoreApplication::processEvents();t->zoom(std::min(1.,double(t->viewport()->width()-120)/360));QSignalSpy splits(t,&Timeline::splitRequested);
        e.findChild<QToolButton*>("razorTool")->click();const auto point=t->framePoint(click,track);QVERIFY(t->viewport()->visibleRegion().contains(point));QTest::mouseMove(e.windowHandle(),e.mapFromGlobal(t->viewport()->mapToGlobal(point)));QTest::mouseClick(t->viewport(),Qt::LeftButton,Qt::NoModifier,point);
        QCOMPARE(splits.size(),1);QCOMPARE(splits[0][1].toInt(),cut);QCOMPARE(e.project().clips.size(),p.clips.size()+(track==0?2:1));
        for(const auto& c:p.clips)if(int(c.track)!=(track==0?0:2)&&!(track==0&&c.track==Track::Original))QCOMPARE(e.project().clip(c.id),c);
        QTest::keyClick(t,Qt::Key_Z,Qt::ControlModifier);QCOMPARE(e.project().clips,p.clips);
    }
    void dragTrackPairKeepsReferences_data(){QTest::addColumn<bool>("locked");QTest::newRow("reorder")<<false;QTest::newRow("locked-pair")<<true;}
    void dragTrackPairKeepsReferences(){
        QFETCH(bool,locked);auto p=Project::load(".deps/prototype/test-project.json");p.markers.clear();p.savedRanges.clear();p.range.reset();p.insert(p.assets.front().id,{30},Track::Video,p.assets.front().audioIndex());p.tracks[1].locked=locked;
        QTemporaryDir dir;const auto file=dir.filePath("project.json");p.save(file);Editor e;e.openProject(file);e.show();e.activateWindow();QVERIFY(QTest::qWaitForWindowActive(&e));auto* t=e.findChild<Timeline*>();e.findChild<QScrollArea*>("workspaceScroll")->ensureWidgetVisible(t,0,0);QCoreApplication::processEvents();
        QCOMPARE(e.project().trackOrder,(std::vector<Track>{Track(4),Track(3),Track(0),Track(1),Track(2)}));QCOMPARE(t->trackRect(3).top(),t->trackRect(4).bottom());
        const QPoint start(8,int(t->trackRect(0).center().y())),end(8,int(t->trackRect(4).top()+3));QVERIFY(t->viewport()->visibleRegion().contains(start));
        QTest::mousePress(t->viewport(),Qt::LeftButton,Qt::NoModifier,start);QTest::mouseMove(t->viewport(),end);QCOMPARE(e.project().trackOrder,p.trackOrder);QTest::mouseRelease(t->viewport(),Qt::LeftButton,Qt::NoModifier,end);
        QCOMPARE(e.project().clips,p.clips);QCOMPARE(e.project().tracks,p.tracks);
        if(locked){QCOMPARE(e.project().trackOrder,p.trackOrder);QCOMPARE(e.findChild<QLabel*>("operationNotice")->text(),QString("轨道已锁定。"));return;}
        QCOMPARE(e.project().trackOrder,(std::vector<Track>{Track(0),Track(1),Track(4),Track(3),Track(2)}));
        const auto moved=e.project();e.project().save(dir.filePath("reordered.json"));QCOMPARE(Project::load(dir.filePath("reordered.json")).trackOrder,moved.trackOrder);
        QTest::keyClick(t,Qt::Key_Z,Qt::ControlModifier);QCOMPARE(e.project().trackOrder,p.trackOrder);QTest::keyClick(t,Qt::Key_Y,Qt::ControlModifier);QCOMPARE(e.project().trackOrder,moved.trackOrder);
        // Escape before release cancels a reorder gesture.
        QTest::mousePress(t->viewport(),Qt::LeftButton,Qt::NoModifier,{8,int(t->trackRect(4).center().y())});QTest::mouseMove(t->viewport(),{8,35});QTest::keyClick(t,Qt::Key_Escape);QTest::mouseRelease(t->viewport(),Qt::LeftButton,Qt::NoModifier,{8,35});QCOMPARE(e.project().trackOrder,moved.trackOrder);
    }
    void crossTrackMouseDrop_data(){
        QTest::addColumn<bool>("audio");QTest::addColumn<int>("target");QTest::addColumn<bool>("locked");QTest::addColumn<bool>("cancel");QTest::addColumn<bool>("reorder");
        QTest::newRow("video-return")<<false<<0<<false<<false<<false;
        QTest::newRow("reverse-video")<<false<<4<<false<<false<<false;
        QTest::newRow("reverse-audio")<<true<<3<<false<<false<<false;
        QTest::newRow("linked-audio-return")<<true<<1<<false<<false<<false;
        QTest::newRow("reordered")<<false<<0<<false<<false<<true;
        QTest::newRow("wrong-kind")<<false<<1<<false<<false<<false;
        QTest::newRow("no-video-pair")<<true<<2<<false<<false<<false;
        QTest::newRow("locked-companion")<<false<<0<<true<<false<<false;
        QTest::newRow("escape")<<false<<0<<false<<true<<false;
    }
    void crossTrackMouseDrop(){
        QFETCH(bool,audio);QFETCH(int,target);QFETCH(bool,locked);QFETCH(bool,cancel);QFETCH(bool,reorder);
        auto p=Project::load(".deps/prototype/test-project.json");p.markers.clear();p.savedRanges.clear();p.range.reset();
        std::erase_if(p.clips,[](const auto& c){return c.track==Track::External||c.start.value!=0;});
        const auto originalVideo=std::find_if(p.clips.begin(),p.clips.end(),[](const auto& c){return c.track==Track::Video;})->id;
        p.insert(p.assets.front().id,{30},Track::Video,p.assets.front().audioIndex());auto video=p.clips.back().id,sound=p.clips[p.clips.size()-2].id;
        if(target>=3){p.move(video,{180});video=originalVideo;sound=std::find_if(p.clips.begin(),p.clips.end(),[&](const auto& c){return c.id!=video&&c.link==p.clip(video).link;})->id;}else p.move(originalVideo,{180});if(reorder)p.reorderTrack(Track::Video,0);p.tracks[1].locked=locked;
        QTemporaryDir dir;const auto file=dir.filePath("project.json");p.save(file);
        Editor e;e.openProject(file);e.show();e.activateWindow();QVERIFY(QTest::qWaitForWindowActive(&e));auto* t=e.findChild<Timeline*>();
        e.findChild<QScrollArea*>("workspaceScroll")->ensureWidgetVisible(t,0,0);QCoreApplication::processEvents();t->zoom(std::min(1.,double(t->viewport()->width()-120)/240));
        const auto id=audio?sound:video;const auto start=t->framePoint(50,int(p.clip(id).track));QVERIFY(t->viewport()->visibleRegion().contains(start));
        QSignalSpy moved(t,&Timeline::moved),rejected(t,&Timeline::interactionRejected);
        QTest::mousePress(t->viewport(),Qt::LeftButton,Qt::NoModifier,start);
        t->verticalScrollBar()->setValue(std::max(0,t->verticalScrollBar()->value()+int(t->trackRect(target).bottom())-t->viewport()->height()+8));
        const auto end=QPoint(start.x(),int(t->trackRect(target).center().y()));QVERIFY(t->viewport()->visibleRegion().contains(end));
        QTest::mouseMove(t->viewport(),end);const auto plan=t->placementPreview();const bool valid=!locked&&(target==(audio?1:0)||target==(audio?3:4));
        QCOMPARE(plan.has_value(),valid);QCOMPARE(e.project().clips,p.clips);QCOMPARE(e.project().tracks,p.tracks);
        if(valid&&!cancel&&!audio&&!reorder){const auto dir=QDir::current().filePath(".deps/prototype/cross-track");QDir().mkpath(dir);QVERIFY(t->grab().save(dir+"/preview.png"));}
        if(cancel)QTest::keyClick(t,Qt::Key_Escape);
        QTest::mouseRelease(t->viewport(),Qt::LeftButton,Qt::NoModifier,end);
        if(cancel)QCOMPARE(t->viewport()->cursor().shape(),Qt::ArrowCursor);
        if(!valid||cancel){QCOMPARE(e.project().clips,p.clips);QCOMPARE(e.project().tracks,p.tracks);QCOMPARE(moved.size(),0);if(!cancel)QCOMPARE(rejected.size(),1);return;}
        QCOMPARE(moved.size(),1);QCOMPARE(moved[0][1].toInt(),target>=3?0:30);QCOMPARE(moved[0][2].toInt(),target);
        for(const auto& c:plan->clips)QCOMPARE(e.project().clip(c.id),c);
        QCOMPARE(e.project().clip(video).track,target>=3?Track(4):Track::Video);QCOMPARE(e.project().clip(sound).track,target>=3?Track(3):Track::Original);
        const auto landed=e.project();QTest::keyClick(t,Qt::Key_Z,Qt::ControlModifier);QCOMPARE(e.project().clips,p.clips);QCOMPARE(e.project().trackOrder,p.trackOrder);
        QTest::keyClick(t,Qt::Key_Y,Qt::ControlModifier);QCOMPARE(e.project().clips,landed.clips);
        QCOMPARE(e.project().trackOrder,plan->order);QCOMPARE(e.project().trackOrder.size(),size_t(3));
        QVERIFY(!e.project().hasTrack(target>=3?Track(0):Track(4)));QVERIFY(!e.project().hasTrack(target>=3?Track(1):Track(3)));
        if(!audio&&!reorder)QVERIFY(t->grab().save(QDir::current().filePath(".deps/prototype/cross-track/cleaned.png")));
        const auto cleaned=dir.filePath("cleaned.json");e.project().save(cleaned);e.openProject(cleaned);QCOMPARE(e.project().trackOrder.size(),size_t(3));QCOMPARE(e.project().clips,landed.clips);
        QVERIFY(e.project().hasTrack(Track(e.findChild<QComboBox*>("targetTrack")->currentData().toInt())));
        if(target>=3){QCOMPARE(e.findChild<QComboBox*>("targetTrack")->currentData().toInt(),4);auto* button=e.findChild<QPushButton*>("insertVideo");QVERIFY(button->text().contains("V2"));
            e.findChild<QListWidget*>("videoAssets")->setCurrentRow(0);e.findChild<QComboBox*>("insertPlacement")->setCurrentIndex(1);const auto count=e.project().clips.size();button->click();
            QCOMPARE(e.project().clips.size(),count+2);QCOMPARE(e.project().clips.back().track,Track(4));QVERIFY(!e.project().hasTrack(Track::Video));}
    }
    void rangesAfterAutomaticTrackCleanup_data(){
        QTest::addColumn<bool>("reverse");
        QTest::addColumn<bool>("audio");
        QTest::addColumn<int>("historyStep");QTest::addColumn<bool>("withExternal");
        for(bool withExternal:{true,false})for(bool reverse:{false,true})for(bool audio:{false,true})for(int step=0;step<3;++step){
            const auto name=QString("%1-%2-%3-%4").arg(withExternal?"existing-A2":"no-A2",reverse?"base-to-added":"added-to-base",audio?"audio":"video",QStringList{"drop","undo","redo"}[step]);
            QTest::newRow(qPrintable(name))<<reverse<<audio<<step<<withExternal;
        }
    }
    void rangesAfterAutomaticTrackCleanup(){
        QFETCH(bool,reverse);QFETCH(bool,audio);QFETCH(int,historyStep);QFETCH(bool,withExternal);
        auto p=Project::load(".deps/prototype/test-project.json");
        p.markers.clear();p.savedRanges.clear();p.range.reset();
        std::erase_if(p.clips,[](const auto& c){return c.track==Track::External||c.start.value!=0;});
        if(!withExternal)p.removeEmptyTrack(Track::External);
        const auto original=std::find_if(p.clips.begin(),p.clips.end(),[](const auto& c){return c.track==Track::Video;})->id;
        p.insert(p.assets.front().id,{30},Track::Video,p.assets.front().audioIndex());
        const auto added=p.clips.back().id;const int addedVideo=int(p.clip(added).track),addedAudio=p.tracks[addedVideo].pairedAudio;
        p.move(reverse?added:original,{180});
        const auto video=reverse?original:added;
        const auto sound=std::find_if(p.clips.begin(),p.clips.end(),[&](const auto& c){return c.id!=video&&c.link==p.clip(video).link;})->id;
        const auto id=audio?sound:video;
        const int source=int(p.clip(id).track),target=reverse?(audio?addedAudio:addedVideo):(audio?1:0);
        QTemporaryDir dir;const auto file=dir.filePath("project.json");p.save(file);
        Editor e;e.openProject(file);e.show();e.activateWindow();QVERIFY(QTest::qWaitForWindowActive(&e));
        auto* t=e.findChild<Timeline*>();
        e.findChild<QScrollArea*>("workspaceScroll")->ensureWidgetVisible(t,0,0);QCoreApplication::processEvents();
        t->zoom(std::min(1.,double(t->viewport()->width()-120)/240));
        const auto start=t->framePoint(50,source);
        QVERIFY(t->viewport()->visibleRegion().contains(start));
        QTest::mousePress(t->viewport(),Qt::LeftButton,Qt::NoModifier,start);
        t->verticalScrollBar()->setValue(std::max(0,t->verticalScrollBar()->value()+int(t->trackRect(target).bottom())-t->viewport()->height()+8));
        const QPoint end(start.x(),int(t->trackRect(target).center().y()));
        QVERIFY(t->viewport()->visibleRegion().contains(end));
        QTest::mouseMove(t->viewport(),end);
        QTest::mouseRelease(t->viewport(),Qt::LeftButton,Qt::NoModifier,end);
        QCOMPARE(e.project().trackOrder.size(),size_t(withExternal?3:2));
        QVERIFY(!e.project().hasTrack(Track(source)));
        QCOMPARE(int(e.project().clip(id).track),target);
        const auto landed=e.project();
        if(historyStep>=1){
            QTest::keyClick(t,Qt::Key_Z,Qt::ControlModifier);
            QCOMPARE(e.project().clips,p.clips);QCOMPARE(e.project().trackOrder,p.trackOrder);
        }
        if(historyStep==2){
            QTest::keyClick(t,Qt::Key_Y,Qt::ControlModifier);
            QCOMPARE(e.project().clips,landed.clips);QCOMPARE(e.project().trackOrder,landed.trackOrder);
        }
        // Do not reselect the clip: selection and its visible range strip must survive history.
        const auto selected=e.project().clip(id);
        QCOMPARE(t->selected(),id);
        QCOMPARE(t->currentTrack(),int(selected.track));
        QCOMPARE(e.findChild<QComboBox*>("targetTrack")->currentData().toInt(),int(selected.track));
        QVERIFY(!t->rangeStripRect().isEmpty());
        QCOMPARE(t->rangeStripRect().top(),t->trackRect(int(selected.track)).bottom());
        QVERIFY(!t->regions().empty());
        QCOMPARE(t->regions().front().span,(Range{selected.start,selected.end()}));
        t->verticalScrollBar()->setValue(std::max(0,t->verticalScrollBar()->value()+int(t->rangeStripRect().bottom())-t->viewport()->height()+8));
        const QPoint natural(t->framePoint(60,int(selected.track)).x(),int(t->rangeStripRect().top()+12));
        QVERIFY(t->viewport()->visibleRegion().contains(natural));
        QTest::mouseClick(t->viewport(),Qt::LeftButton,Qt::NoModifier,natural);
        QVERIFY(e.project().range);QCOMPARE(*e.project().range,(Range{selected.start,selected.end()}));
        QVERIFY(e.project().savedRanges.empty());
        const auto blank=[&](int frame){return QPoint(t->framePoint(frame,int(selected.track)).x(),int(t->rangeStripRect().bottom()-7));};
        QVERIFY(t->viewport()->visibleRegion().contains(blank(42)));
        QVERIFY(t->viewport()->visibleRegion().contains(blank(74)));
        QTest::mouseClick(t->viewport(),Qt::LeftButton,Qt::NoModifier,blank(60));
        QTest::mouseDClick(t->viewport(),Qt::LeftButton,Qt::NoModifier,blank(60));
        QTest::mouseRelease(t->viewport(),Qt::LeftButton,Qt::NoModifier,blank(60));
        QVERIFY(t->creatingRange());
        QTest::mousePress(t->viewport(),Qt::LeftButton,Qt::NoModifier,blank(42));
        QTest::mouseMove(t->viewport(),blank(74));
        QTest::mouseRelease(t->viewport(),Qt::LeftButton,Qt::NoModifier,blank(74));
        QCOMPARE(e.project().savedRanges.size(),size_t(1));
        const auto& range=e.project().savedRanges.front();
        QCOMPARE(range.span,(Range{{42},{74}}));QCOMPARE(range.target.scope,RangeScope::Clip);
        QCOMPARE(range.target.clip,id);QCOMPARE(range.target.track,selected.track);
        QCOMPARE(t->currentTrack(),int(selected.track));QVERIFY(!t->rangeLineRect(0).isEmpty());
        QCOMPARE(e.project().clips,historyStep==1?p.clips:landed.clips);
    }
    void refreshKeepsDismissedRangeHidden_data(){
        QTest::addColumn<bool>("selectAsset");
        QTest::newRow("escape")<<false;QTest::newRow("asset-selection")<<true;
    }
    void refreshKeepsDismissedRangeHidden(){
        QFETCH(bool,selectAsset);
        auto p=Project::load(".deps/prototype/test-project.json");QTemporaryDir dir;
        const auto file=dir.filePath("project.json");p.save(file);
        Editor e;e.openProject(file);e.show();e.activateWindow();QVERIFY(QTest::qWaitForWindowActive(&e));
        auto* t=e.findChild<Timeline*>();QVERIFY(!t->rangeStripRect().isEmpty());
        if(selectAsset)e.findChild<QListWidget*>("videoAssets")->setCurrentRow(0);
        else QTest::keyClick(t,Qt::Key_Escape);
        const auto selected=t->selected();
        QCOMPARE(t->currentTrack(),-1);QVERIFY(t->rangeStripRect().isEmpty());
        QTest::keyClick(&e,Qt::Key_S,Qt::ControlModifier);
        QCOMPARE(t->selected(),selected);QCOMPARE(t->currentTrack(),-1);QVERIFY(t->rangeStripRect().isEmpty());
    }
    void deletedMiddleTrackUsesStoredTargetId(){
        auto p=Project::load(".deps/prototype/test-project.json");p.clips.clear();p.markers.clear();p.savedRanges.clear();p.range.reset();p.tracks.resize(5);p.trackOrder={Track(0),Track(1),Track(2),Track(3),Track(4)};
        p.insert(p.assets.front().id,{0},Track(4),p.assets.front().audioIndex());p.addMarker({20},Track(4));p.selectRange({{0},{30}},{RangeScope::Track,Track(4),{},{}});p.saveRange({RangeScope::Track,Track(4),{},{}});p.range.reset();
        QTemporaryDir dir;const auto file=dir.filePath("project.json");p.save(file);Editor e;e.openProject(file);e.show();QVERIFY(QTest::qWaitForWindowExposed(&e));auto* t=e.findChild<Timeline*>();
        auto* target=e.findChild<QComboBox*>("targetTrack");target->setCurrentIndex(target->findData(4));e.findChild<QScrollArea*>("workspaceScroll")->ensureWidgetVisible(t,0,0);QCoreApplication::processEvents();
        QTest::mouseClick(t->viewport(),Qt::RightButton,Qt::NoModifier,{8,int(t->trackRect(3).top()+5)});auto* menu=e.findChild<QMenu*>("timelineContext");QVERIFY(menu);auto* action=menu->findChild<QAction*>("deleteEmptyTrack");QVERIFY(action&&action->isEnabled());action->trigger();menu->close();
        QCOMPARE(target->count(),4);QCOMPARE(target->currentIndex(),3);QCOMPARE(target->currentData().toInt(),4);QCOMPARE(e.project().markers,p.markers);QCOMPARE(e.project().savedRanges,p.savedRanges);
        auto* gain=e.findChild<QDoubleSpinBox*>("trackGain");gain->setValue(-6);emit gain->editingFinished();QVERIFY(e.project().tracks[4].gain<.51);QCOMPARE(e.project().tracks[2].gain,1.);
        QTest::keyClick(t,Qt::Key_Z,Qt::ControlModifier);QTest::keyClick(t,Qt::Key_Z,Qt::ControlModifier);QVERIFY(e.project().hasTrack(Track(3)));QCOMPARE(target->currentData().toInt(),4);
    }
    void deleteSelectedEmptyTrackClearsRange(){
        auto p=Project::load(".deps/prototype/test-project.json");p.markers.clear();p.savedRanges.clear();p.range.reset();p.tracks.emplace_back();p.trackOrder.push_back(Track(3));
        QTemporaryDir dir;const auto file=dir.filePath("project.json");p.save(file);Editor e;e.openProject(file);e.show();QVERIFY(QTest::qWaitForWindowExposed(&e));auto* t=e.findChild<Timeline*>();
        e.findChild<QComboBox*>("rangeScope")->setCurrentIndex(1);auto* target=e.findChild<QComboBox*>("targetTrack");target->setCurrentIndex(target->findData(3));emit t->rangePicked(0,30);QVERIFY(e.project().range);
        e.findChild<QScrollArea*>("workspaceScroll")->ensureWidgetVisible(t,0,0);QCoreApplication::processEvents();
        QTest::mouseClick(t->viewport(),Qt::RightButton,Qt::NoModifier,{8,int(t->trackRect(3).top()+5)});auto* menu=e.findChild<QMenu*>("timelineContext");QVERIFY(menu);auto* remove=menu->findChild<QAction*>("deleteEmptyTrack");QVERIFY(remove&&remove->isEnabled());remove->trigger();menu->close();QCoreApplication::sendPostedEvents(nullptr,QEvent::DeferredDelete);
        QVERIFY(!e.project().range);QCOMPARE(target->currentData().toInt(),0);QCOMPARE(t->currentTrack(),-1);
        QTest::mouseClick(t->viewport(),Qt::RightButton,Qt::NoModifier,{8,int(t->trackRect(0).top()+5)});menu=e.findChild<QMenu*>("timelineContext");QVERIFY(menu);remove=menu->findChild<QAction*>("deleteEmptyTrack");QVERIFY(remove&&!remove->isEnabled());QVERIFY(!remove->toolTip().isEmpty());menu->close();
    }
    void relinkAfterHeaderReorder_data(){
        QTest::addColumn<bool>("selectAudio");QTest::newRow("from-video")<<false;QTest::newRow("from-audio")<<true;
    }
    void relinkAfterHeaderReorder(){
        QFETCH(bool,selectAudio);
        auto p=Project::load(".deps/prototype/test-project.json");p.markers.clear();p.savedRanges.clear();p.range.reset();
        std::erase_if(p.clips,[](const auto& c){return c.track!=Track::External&&c.start.value>=120;});
        QTemporaryDir dir;const auto file=dir.filePath("project.json");p.save(file);
        Editor e;e.openProject(file);e.show();e.activateWindow();QVERIFY(QTest::qWaitForWindowActive(&e));auto* t=e.findChild<Timeline*>();
        e.findChild<QScrollArea*>("workspaceScroll")->ensureWidgetVisible(t,0,0);QCoreApplication::processEvents();
        const int selectedTrack=selectAudio?1:0;const auto point=t->framePoint(45,selectedTrack);QVERIFY(t->viewport()->visibleRegion().contains(point));
        QTest::mouseClick(t->viewport(),Qt::LeftButton,Qt::NoModifier,point);const auto selected=t->selected();QVERIFY(!selected.isNull());
        QTest::keyClick(t,Qt::Key_L,Qt::ControlModifier);QVERIFY(e.project().clip(selected).link.isNull());
        const QPoint start(8,int(t->trackRect(1).center().y())),end(8,int(t->trackRect(2).bottom()+4));
        QVERIFY(t->viewport()->visibleRegion().contains(start));QVERIFY(t->viewport()->visibleRegion().contains(end));
        QTest::mousePress(t->viewport(),Qt::LeftButton,Qt::NoModifier,start);QTest::mouseMove(t->viewport(),end);QTest::mouseRelease(t->viewport(),Qt::LeftButton,Qt::NoModifier,end);
        QCOMPARE(e.project().trackOrder,(std::vector<Track>{Track::Video,Track::External,Track::Original}));QCOMPARE(t->selected(),selected);
        const auto separated=e.project();QTest::keyClick(t,Qt::Key_L,Qt::ControlModifier);
        QCOMPARE(e.project().trackOrder,p.trackOrder);QVERIFY(!e.project().clip(selected).link.isNull());QCOMPARE(e.project().tracks,p.tracks);
        // Hide the optional range strip to check the actual track rows touch.
        QTest::keyClick(t,Qt::Key_Escape);QCOMPARE(t->trackRect(1).top(),t->trackRect(0).bottom());
        const auto joined=e.project();QTest::keyClick(t,Qt::Key_Z,Qt::ControlModifier);
        QCOMPARE(e.project().trackOrder,separated.trackOrder);QCOMPARE(e.project().clips,separated.clips);
        QTest::keyClick(t,Qt::Key_Y,Qt::ControlModifier);QCOMPARE(e.project().trackOrder,joined.trackOrder);QCOMPARE(e.project().clips,joined.clips);
        const auto saved=dir.filePath("relinked.json");e.project().save(saved);QCOMPARE(Project::load(saved).trackOrder,p.trackOrder);
    }
    void headerDragDoesNotOpenOrSwitchRangeStrip_data(){
        QTest::addColumn<bool>("activeRange");QTest::addColumn<int>("dragTrack");
        QTest::newRow("no-range-video")<<false<<0;QTest::newRow("no-range-audio")<<false<<1;
        QTest::newRow("keep-range-video")<<true<<0;QTest::newRow("keep-range-audio")<<true<<1;
    }
    void headerDragDoesNotOpenOrSwitchRangeStrip(){
        QFETCH(bool,activeRange);QFETCH(int,dragTrack);
        auto p=Project::load(".deps/prototype/test-project.json");p.markers.clear();p.savedRanges.clear();p.range.reset();
        p.insert(p.assets.front().id,{30},Track::Video,p.assets.front().audioIndex());
        QTemporaryDir dir;const auto file=dir.filePath("project.json");p.save(file);
        Editor e;e.openProject(file);e.show();e.activateWindow();QVERIFY(QTest::qWaitForWindowActive(&e));auto* t=e.findChild<Timeline*>();
        t->setFixedHeight(370);e.findChild<QScrollArea*>("workspaceScroll")->ensureWidgetVisible(t,0,0);QCoreApplication::processEvents();
        if(activeRange){QTest::mouseClick(t->viewport(),Qt::LeftButton,Qt::NoModifier,t->framePoint(45,4));QVERIFY(e.project().range);}
        else QTest::keyClick(t,Qt::Key_Escape);
        const auto selected=t->selected();const auto range=e.project().range;const auto current=t->currentTrack();
        const auto originalStrip=t->rangeStripRect();const auto scope=e.findChild<QComboBox*>("rangeScope")->currentIndex();
        const QPoint start(8,int(t->trackRect(dragTrack).center().y())),end(8,35);
        QVERIFY(t->viewport()->visibleRegion().contains(start));
        QTest::mousePress(t->viewport(),Qt::LeftButton,Qt::NoModifier,start);
        QCOMPARE(t->currentTrack(),current);QCOMPARE(t->rangeStripRect(),originalStrip);QCOMPARE(t->selected(),selected);QCOMPARE(e.project().range,range);
        QTest::mouseMove(t->viewport(),end);QCOMPARE(t->rangeStripRect(),originalStrip);
        QTest::mouseRelease(t->viewport(),Qt::LeftButton,Qt::NoModifier,end);
        QCOMPARE(e.project().trackOrder,(std::vector<Track>{Track(0),Track(1),Track(4),Track(3),Track(2)}));
        QCOMPARE(e.project().tracks,p.tracks);QCOMPARE(e.project().clips,p.clips);QCOMPARE(t->currentTrack(),current);
        QCOMPARE(t->selected(),selected);QCOMPARE(e.project().range,range);QCOMPARE(e.findChild<QComboBox*>("rangeScope")->currentIndex(),scope);
        QCOMPARE(t->rangeStripRect().height(),originalStrip.height());
        QTest::keyClick(t,Qt::Key_Z,Qt::ControlModifier);QCOMPARE(e.project().trackOrder,p.trackOrder);
        QTest::keyClick(t,Qt::Key_Y,Qt::ControlModifier);QCOMPARE(e.project().tracks,p.tracks);
        // A click still selects the track and opens its range strip.
        trackClick(t,dragTrack);QCOMPARE(t->currentTrack(),dragTrack);QVERIFY(!t->rangeStripRect().isEmpty());QVERIFY(t->selected().isNull());
    }
    void dragAudioTrackHeaderKeepsRowsAndControls(){
        auto p=Project::load(".deps/prototype/test-project.json");p.markers.clear();p.savedRanges.clear();p.range.reset();
        for(int i=0;i<4;++i)p.insert(p.assets.front().id,{30},Track::Video,p.assets.front().audioIndex());
        QTemporaryDir dir;const auto file=dir.filePath("project.json");p.save(file);
        Editor e;e.openProject(file);e.show();e.activateWindow();QVERIFY(QTest::qWaitForWindowActive(&e));auto* t=e.findChild<Timeline*>();
        t->setFixedHeight(370);e.findChild<QScrollArea*>("workspaceScroll")->ensureWidgetVisible(t,0,0);QCoreApplication::processEvents();
        auto check=[&]{
            QCOMPARE(e.project().tracks,p.tracks);QCOMPARE(e.project().clips,p.clips);
            for(int i=0;i<int(p.tracks.size());++i){
                auto* controls=t->findChild<QToolButton*>(QString("track%1锁").arg(i))->parentWidget();
                QCOMPARE(controls->geometry().top(),int(t->trackRect(i).top())+32);
                if(auto* gain=t->findChild<QToolButton*>(QString("trackGainButton%1").arg(i)))
                    QCOMPARE(gain->geometry().top(),int(t->trackRect(i).top())+2);
            }
        };
        const auto output=QDir::current().filePath(".deps/prototype/empty-track-diagnostic");QDir().mkpath(output);
        int step=0;
        for(int track:{1,3,0,4,1}){
            t->verticalScrollBar()->setValue(t->verticalScrollBar()->value()+int(t->trackRect(track).top())-50);QCoreApplication::processEvents();
            check();const QPoint start(8,int(t->trackRect(track).center().y()));QVERIFY(t->viewport()->visibleRegion().contains(start));
            QTest::mousePress(t->viewport(),Qt::LeftButton,Qt::NoModifier,start);check();
            const QPoint end(8,step%2?35:t->viewport()->height()-5);QTest::mouseMove(t->viewport(),end);QTest::qWait(350);check();
            QVERIFY(t->grab().save(output+QString("/drag-%1.png").arg(step)));
            QTest::mouseRelease(t->viewport(),Qt::LeftButton,Qt::NoModifier,end);QCoreApplication::processEvents();check();
            QVERIFY(t->grab().save(output+QString("/drop-%1.png").arg(step++)));
        }
    }
    void straightRangesAndTrackPairsSnapshot(){
        auto p=Project::load(".deps/prototype/test-project.json");p.markers.clear();p.savedRanges.clear();p.range.reset();
        p.insert(p.assets[1].id,{30},Track::Video,p.assets[1].audioIndex());p.trim(p.clips.back().id,{30},{90});
        p.addMarker({30},Track::Video);p.addMarker({90},Track::Video);p.addMarker({180},Track::External);
        const RangeTarget target{RangeScope::Track,Track::Video,{},{}};for(const auto span:{Range{{40},{120}},Range{{90},{170}},Range{{127},{224}}}){p.selectRange(span,target);p.saveRange(target);}p.range.reset();
        QTemporaryDir dir;const auto file=dir.filePath("project.json");p.save(file);Editor e;e.openProject(file);e.show();e.activateWindow();QVERIFY(QTest::qWaitForWindowActive(&e));QTRY_VERIFY_WITH_TIMEOUT(!e.findChild<VideoSurface*>()->updating(),15000);
        auto* t=e.findChild<Timeline*>();e.findChild<QComboBox*>("rangeScope")->setCurrentIndex(1);t->setFixedHeight(500);e.findChild<QScrollArea*>("workspaceScroll")->ensureWidgetVisible(t,0,0);QCoreApplication::processEvents();t->zoom(std::min(1.,double(t->viewport()->width()-120)/720));
        QTest::mouseClick(t->viewport(),Qt::LeftButton,Qt::NoModifier,t->rangeLineRect(2).center().toPoint());QVERIFY(e.project().range);QCOMPARE(*e.project().range,(Range{{127},{224}}));
        QCOMPARE(t->trackRect(3).top(),t->trackRect(4).bottom());QCOMPARE(t->trackRect(1).top(),t->rangeStripRect().bottom());
        const auto output=qEnvironmentVariable("LOCALCUT_APPEARANCE_DIR",QDir::current().filePath(".deps/prototype/straight-tracks"));QDir().mkpath(output);QVERIFY(t->grab().save(output+"/timeline.png"));QVERIFY(e.grab().save(output+"/editor.png"));
    }
    void sameCountProjectSwitch_data(){
        QTest::addColumn<int>("beforeVideo");QTest::addColumn<int>("afterVideo");
        QTest::newRow("audio-to-video") << -1 << 4;
        QTest::newRow("video-to-audio") << 4 << -1;
        QTest::newRow("same-kinds-different-order") << 4 << 3;
    }
    void sameCountProjectSwitch(){
        QFETCH(int,beforeVideo);QFETCH(int,afterVideo);
        auto base=Project::load(".deps/prototype/test-project.json");base.clips.clear();base.markers.clear();base.savedRanges.clear();base.range.reset();base.tracks.resize(5);base.trackOrder={Track(0),Track(1),Track(2),Track(3),Track(4)};
        auto makeProject=[&](int video){auto p=base;if(video>=0){p.tracks[video].video=true;p.tracks[video].pairedAudio=video==4?3:4;}return p;};
        auto before=makeProject(beforeVideo),after=makeProject(afterVideo);after.tracks[4].locked=true;after.tracks[2].muted=true;after.tracks[2].gain=.5;
        QTemporaryDir dir;QVERIFY(dir.isValid());const auto first=dir.filePath("first.json"),second=dir.filePath("second.json");before.save(first);after.save(second);
        Editor e;e.openProject(first);e.show();QVERIFY(QTest::qWaitForWindowExposed(&e));
        auto* target=e.findChild<QComboBox*>("targetTrack");auto* audio=e.findChild<QComboBox*>("audioTarget");auto* effects=e.findChild<QToolButton*>("effectTargets");
        audio->setCurrentIndex(audio->count()-1);const int previousAudio=audio->currentData().toInt();target->setCurrentIndex(4);
        e.openProject(second);
        const QStringList labels=afterVideo<0?QStringList{"V1","A1","A2","A3","A4"}:afterVideo==4?QStringList{"V1","A1","A2","A3","V2"}:QStringList{"V1","A1","A2","V2","A3"};
        QCOMPARE(target->count(),5);QCOMPARE(effects->menu()->actions().size(),5);QCOMPARE(audio->count(),afterVideo<0?5:4);
        for(int t=0;t<5;++t){
            QCOMPARE(target->itemText(t),labels[t]);QCOMPARE(effects->menu()->actions()[t]->text(),labels[t]);
            const bool video=t==0||t==afterVideo;const int row=audio->findData(t);QCOMPARE(row<0,video);if(row>=0)QCOMPARE(audio->itemText(row),labels[t]);
            auto* mute=e.findChild<QToolButton*>(QString("track%1M").arg(t));auto* solo=e.findChild<QToolButton*>(QString("track%1S").arg(t));auto* lock=e.findChild<QToolButton*>(QString("track%1锁").arg(t));
            QVERIFY(mute&&solo&&lock);QCOMPARE(mute->isHidden(),video);QCOMPARE(solo->isHidden(),video);QVERIFY(!lock->isHidden());QCOMPARE(lock->isChecked(),after.tracks[t].locked);
            QCOMPARE(e.findChild<QToolButton*>(QString("trackGainButton%1").arg(t))==nullptr,video);
        }
        // Track slots belong to a project. Reusing a compatible slot requires
        // a new explicit choice, which should survive subsequent edits here.
        QCOMPARE(audio->currentData().toInt(),-1);
        if(afterVideo!=previousAudio){
            const int option=audio->findData(previousAudio);
            QVERIFY(option>=0);
            audio->setCurrentIndex(option);
        }
        QCOMPARE(e.project(),after);QVERIFY(!e.windowTitle().startsWith("*"));
        target->setCurrentIndex(4);QCOMPARE(e.findChild<QDoubleSpinBox*>("trackGain")->isEnabled(),afterVideo!=4);
        QPointer<QToolButton> lock=e.findChild<QToolButton*>("track4锁");lock->click();QVERIFY(lock);QVERIFY(!e.project().tracks[4].locked);QCOMPARE(e.project().tracks[3],after.tracks[3]);
        auto* bin=e.findChild<QListWidget*>("videoAssets");bin->setCurrentRow(0);const int audioTrack=audio->currentData().toInt();
        QCOMPARE(audioTrack,afterVideo==previousAudio?-1:previousAudio);
        e.findChild<QPushButton*>("insertAudio")->click();QCOMPARE(e.project().clips.size(),size_t(1));const auto& clip=e.project().clips.front();if(audioTrack>=0)QCOMPARE(int(clip.track),audioTrack);else {QCOMPARE(e.project().trackOrder.size(),after.trackOrder.size()+1);QCOMPARE(audio->currentData().toInt(),int(clip.track));}QVERIFY(!e.project().asset(clip.asset).stream(clip.stream).video);
    }
    void ordinarySelectionHasNoHistory(){
        Editor e;e.openProject(".deps/prototype/test-project.json");e.show();e.activateWindow();QVERIFY(QTest::qWaitForWindowActive(&e));auto* t=e.findChild<Timeline*>();e.findChild<QScrollArea*>("workspaceScroll")->ensureWidgetVisible(t,0,0);QCoreApplication::processEvents();const auto original=e.project().json(QDir::currentPath());
        QVERIFY(!t->rangeStripRect().isEmpty());QTest::mouseClick(t->viewport(),Qt::LeftButton,Qt::NoModifier,line(t,45));QVERIFY(e.project().range);QVERIFY(e.project().savedRanges.empty());
        const int y=int(t->rangeStripRect().bottom()-7);QTest::mousePress(t->viewport(),Qt::LeftButton,Qt::NoModifier,{226,y});QTest::mouseMove(t->viewport(),{322,y});QTest::mouseRelease(t->viewport(),Qt::LeftButton,Qt::NoModifier,{322,y});
        QCOMPARE(*e.project().range,(Range{{42},{74}}));QVERIFY(e.project().savedRanges.empty());QVERIFY(!e.windowTitle().startsWith("*"));QTest::keyClick(t,Qt::Key_Z,Qt::ControlModifier);QCOMPARE(e.project().json(QDir::currentPath()),original);
        QTest::keyClick(t,Qt::Key_Escape);QVERIFY(t->rangeStripRect().isEmpty());trackClick(t,1);QCOMPARE(t->currentTrack(),1);QCOMPARE(t->rangeStripRect().top(),t->trackRect(1).bottom());
        const auto audioStrip=t->rangeStripRect();trackClick(t,0);QCOMPARE(t->rangeStripRect().top(),t->trackRect(0).bottom());QVERIFY(t->rangeStripRect()!=audioStrip);
        // Blank track area also selects its track without creating a range.
        QTest::mouseClick(t->viewport(),Qt::LeftButton,Qt::NoModifier,{250,int(t->trackRect(2).bottom()-3)});QCOMPARE(t->currentTrack(),2);QCOMPARE(e.project().json(QDir::currentPath()),original);
    }
    void sharedRangePreservesExplicitTargets(){
        auto p=Project::load(".deps/prototype/test-project.json");p.selectRange({{30},{120}},{RangeScope::Track,Track::Original,{}, {Track::Original,Track::External}});p.saveRange({RangeScope::Track,Track::Original,{}, {Track::Original,Track::External}},"共享音频范围");p.range.reset();QTemporaryDir dir;const auto file=dir.filePath("project.json");p.save(file);
        Editor e;e.openProject(file);e.show();e.activateWindow();QVERIFY(QTest::qWaitForWindowActive(&e));auto* t=e.findChild<Timeline*>();e.findChild<QScrollArea*>("workspaceScroll")->ensureWidgetVisible(t,0,0);QCoreApplication::processEvents();trackClick(t,1);QVERIFY(!t->rangeLineRect(0).isEmpty());QTest::mouseClick(t->viewport(),Qt::LeftButton,Qt::NoModifier,t->rangeLineRect(0).center().toPoint());
        auto* targets=e.findChild<QToolButton*>("effectTargets");QVERIFY(targets->menu()->actions()[1]->isChecked());QVERIFY(targets->menu()->actions()[2]->isChecked());QVERIFY(!targets->menu()->actions()[0]->isChecked());
        trackClick(t,2);QCOMPARE(t->currentTrack(),2);QVERIFY(!t->rangeLineRect(0).isEmpty());QTest::mouseClick(t->viewport(),Qt::LeftButton,Qt::NoModifier,t->rangeLineRect(0).center().toPoint());QCOMPARE(t->currentTrack(),2);QCOMPARE(e.findChild<QComboBox*>("targetTrack")->currentIndex(),2);
        QVERIFY(targets->menu()->actions()[1]->isChecked());QVERIFY(targets->menu()->actions()[2]->isChecked());QCOMPARE(e.project().savedRanges,p.savedRanges);QVERIFY(!e.windowTitle().startsWith("*"));
        e.findChild<QDoubleSpinBox*>("rangeStart")->setFocus();QVERIFY(!t->rangeStripRect().isEmpty());QTest::keyClick(t,Qt::Key_Escape);QVERIFY(t->rangeStripRect().isEmpty());QCOMPARE(e.project().savedRanges,p.savedRanges);
    }
    void lockedErrorExpiresFromLastFailure(){
        Editor e;e.openProject(".deps/prototype/test-project.json");e.show();e.activateWindow();QVERIFY(QTest::qWaitForWindowActive(&e));auto* t=e.findChild<Timeline*>();QTRY_VERIFY_WITH_TIMEOUT(!e.findChild<VideoSurface*>()->updating(),15000);e.findChild<QScrollArea*>("workspaceScroll")->ensureWidgetVisible(t,0,0);QCoreApplication::processEvents();
        e.findChild<QToolButton*>("track1锁")->click();const auto original=e.project();emit t->assetDropped(original.assets.front().id,90,0);QCOMPARE(e.project(),original);auto* notice=e.findChild<QLabel*>("operationNotice");QCOMPARE(notice->text(),QString("轨道已锁定。"));
        int count=0;for(auto* label:e.findChildren<QLabel*>())if(label->isVisible()&&label->text()==notice->text())++count;QCOMPARE(count,1);
        QTest::qWait(1000);emit t->assetDropped(original.assets.front().id,90,0);QTest::qWait(1000);QVERIFY(!notice->text().isEmpty());QTRY_VERIFY_WITH_TIMEOUT(notice->text().isEmpty(),1200);QCOMPARE(e.project(),original);
    }
    void hoverAbovePointerAndSnapshots(){
        auto p=Project::load(".deps/prototype/test-project.json");p.markers.clear();const RangeTarget target{RangeScope::Track,Track::Video,{},{}};
        for(const auto span:{Range{{30},{120}},Range{{90},{210}},Range{{220},{240}}}){p.selectRange(span,target);p.saveRange(target);}p.range.reset();QTemporaryDir dir;const auto file=dir.filePath("project.json");p.save(file);
        Editor e;e.openProject(file);e.show();e.activateWindow();QVERIFY(QTest::qWaitForWindowActive(&e));auto* t=e.findChild<Timeline*>();QTRY_VERIFY_WITH_TIMEOUT(!e.findChild<VideoSurface*>()->updating(),15000);e.findChild<QScrollArea*>("workspaceScroll")->ensureWidgetVisible(t,0,0);QCoreApplication::processEvents();trackClick(t,0);t->zoom(std::min(1.,double(t->viewport()->width()-120)/720));
        const auto point=t->rangeLineRect(0).center().toPoint();QVERIFY(t->viewport()->visibleRegion().contains(point));const auto global=t->viewport()->mapToGlobal(point);QTest::mouseMove(e.windowHandle(),e.mapFromGlobal(t->viewport()->mapToGlobal(QPoint{140,17})));QTest::mouseMove(e.windowHandle(),e.mapFromGlobal(global));QTRY_VERIFY_WITH_TIMEOUT(!t->viewport()->toolTip().isEmpty(),1500);QHelpEvent help(QEvent::ToolTip,point,global);QCoreApplication::sendEvent(t->viewport(),&help);
        auto* tip=e.findChild<QLabel*>("hoverTip");QVERIFY(tip&&tip->isVisible());QVERIFY(tip->geometry().bottom()<global.y());QVERIFY(e.screen()->availableGeometry().contains(tip->geometry()));QVERIFY(!tip->geometry().contains(global));QVERIFY(tip->testAttribute(Qt::WA_TransparentForMouseEvents));const auto rectangle=tip->geometry();QTest::qWait(200);QVERIFY(tip->isVisible());QTest::mouseMove(e.windowHandle(),e.mapFromGlobal(global+QPoint(1,0)));QVERIFY(tip->isVisible());QCOMPARE(tip->geometry(),rectangle);
        const auto output=qEnvironmentVariable("LOCALCUT_APPEARANCE_DIR",QDir::current().filePath(".deps/prototype/range-display"));QDir().mkpath(output);QVERIFY(e.grab().save(output+"/ranges.png"));QVERIFY(tip->grab().save(output+"/tooltip.png"));
        QJsonArray screens;for(auto* screen:QGuiApplication::screens()){const auto r=screen->availableGeometry();screens.append(QJsonObject{{"name",screen->name()},{"x",r.x()},{"y",r.y()},{"width",r.width()},{"height",r.height()},{"dpr",screen->devicePixelRatio()}});}QFile metrics(output+"/geometry.json");QVERIFY(metrics.open(QIODevice::WriteOnly));metrics.write(QJsonDocument(QJsonObject{{"dpr",e.devicePixelRatioF()},{"screens",screens},{"rangeHeight",t->rangeStripRect().height()},{"tooltipAbove",tip->geometry().bottom()<global.y()}}).toJson());
        const auto available=e.screen()->availableGeometry();for(const auto corner:{available.topLeft(),available.topRight(),available.bottomLeft(),available.bottomRight()}){tip->hide();QHelpEvent edge(QEvent::ToolTip,point,corner);QCoreApplication::sendEvent(t->viewport(),&edge);QVERIFY(tip->isVisible());QVERIFY(available.contains(tip->geometry()));QVERIFY(!tip->geometry().contains(corner));}
        QTest::mouseClick(t->viewport(),Qt::LeftButton,Qt::NoModifier,point);QVERIFY(!tip->isVisible());QVERIFY(e.project().range);
    }
};
int main(int argc,char** argv){QApplication app(argc,argv);try{Runtime runtime;RangeDisplayTests tests;return QTest::qExec(&tests,argc,argv);}catch(const std::exception& e){std::fprintf(stderr,"%s\n",e.what());return 1;}}
#include "RangeDisplayTests.moc"
