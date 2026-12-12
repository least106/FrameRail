#include "ui/Timeline.h"
#include "media/Probe.h"
#include <QtTest>
#include <QMimeData>
#include <QScrollBar>
#include <QToolButton>
using namespace cut;
class TimelineTests:public QObject {
    Q_OBJECT
private slots:
    void sameCountTrackKindsRefresh(){
        Project p;p.tracks.resize(5);p.trackOrder={Track(0),Track(1),Track(2),Track(3),Track(4)};Timeline timeline;timeline.resize(900,500);timeline.setProject(&p);timeline.show();QVERIFY(QTest::qWaitForWindowExposed(&timeline));
        QVERIFY(timeline.findChild<QToolButton*>("trackGainButton4"));QVERIFY(!timeline.findChild<QToolButton*>("track4M")->isHidden());
        // The History Project address stays stable across loads and undo/redo.
        p.tracks[4].video=true;p.tracks[4].pairedAudio=3;p.tracks[4].locked=true;timeline.setProject(&p);
        QVERIFY(!timeline.findChild<QToolButton*>("trackGainButton4"));QVERIFY(timeline.findChild<QToolButton*>("track4M")->isHidden());QVERIFY(timeline.findChild<QToolButton*>("track4S")->isHidden());
        auto* lock=timeline.findChild<QToolButton*>("track4锁");QVERIFY(!lock->isHidden());QVERIFY(lock->isChecked());QSignalSpy changes(&timeline,&Timeline::trackChanged);lock->click();QCOMPARE(changes.size(),1);QCOMPARE(changes[0][0].toInt(),4);QCOMPARE(changes[0][3].toBool(),false);
        p.tracks[4]={true,true,false,.5,false,-1};timeline.setProject(&p);
        QPointer<QToolButton> gain=timeline.findChild<QToolButton*>("trackGainButton4");QVERIFY(gain);QVERIFY(gain->text().startsWith("A4"));auto* mute=timeline.findChild<QToolButton*>("track4M");auto* solo=timeline.findChild<QToolButton*>("track4S");QVERIFY(!mute->isHidden());QVERIFY(!solo->isHidden());QVERIFY(mute->isChecked());QVERIFY(solo->isChecked());
        p.tracks[4].gain=1;p.tracks[4].muted=false;timeline.refreshTrackControls();QVERIFY(gain);QCOMPARE(gain.data(),timeline.findChild<QToolButton*>("trackGainButton4"));QVERIFY(gain->text().contains("0.0 dB"));QVERIFY(!mute->isChecked());
        mute->click();QCOMPARE(changes.size(),2);QCOMPARE(changes[1][0].toInt(),4);QVERIFY(changes[1][1].toBool());QVERIFY(changes[1][2].toBool());QCOMPARE(changes[1][4].toDouble(),1.);
    }
    void deletedTrackControlsKeepIds(){
        Project p;p.tracks.resize(5);p.trackOrder={Track(0),Track(1),Track(2),Track(3),Track(4)};
        Timeline t;t.resize(900,500);t.setProject(&p);t.setCurrentTrack(3);t.show();QVERIFY(QTest::qWaitForWindowExposed(&t));
        p.removeEmptyTrack(Track(3));t.setProject(&p);QCOMPARE(t.currentTrack(),-1);QVERIFY(t.rangeStripRect().isEmpty());
        QVERIFY(!t.findChild<QToolButton*>("trackGainButton3"));auto* gain=t.findChild<QToolButton*>("trackGainButton4");QVERIFY(gain);
        QCOMPARE(gain->y(),int(t.trackRect(4).top())+2);QCOMPARE(t.trackRect(4).top(),t.trackRect(2).bottom());
        QSignalSpy changes(&t,&Timeline::trackChanged);t.findChild<QToolButton*>("track4M")->click();QCOMPARE(changes.size(),1);QCOMPARE(changes[0][0].toInt(),4);
    }
    void audioDropPlanAndCancellation_data(){QTest::addColumn<bool>("crowded");QTest::newRow("two-tracks")<<false;QTest::newRow("scroll-to-new-track")<<true;}
    void audioDropPlanAndCancellation(){
        QFETCH(bool,crowded);Project p;
        if(crowded){p.tracks.resize(7);for(int i=2;i<7;++i)p.trackOrder.push_back(Track(i));}
        Asset a;a.path="sound.wav";a.duration={timebase*4};Stream stream;stream.index=0;a.streams={stream};p.assets={a};
        Timeline t;t.resize(900,380);t.setProject(&p);t.show();QVERIFY(QTest::qWaitForWindowExposed(&t));
        if(!crowded){QVERIFY(t.trackRect(2).isEmpty());QVERIFY(!t.findChild<QToolButton*>("track2M"));}
        t.verticalScrollBar()->setValue(t.verticalScrollBar()->maximum());
        const auto original=p;QMimeData mime;mime.setData("application/x-localcut-asset",a.id.toString().toUtf8());
        const QPoint point(t.framePoint(42,0).x(),int(t.trackRect(int(p.trackOrder.back())).bottom()+20));
        QVERIFY(t.viewport()->visibleRegion().contains(point));
        QDragEnterEvent enter(point,Qt::CopyAction,&mime,Qt::LeftButton,Qt::NoModifier);QCoreApplication::sendEvent(t.viewport(),&enter);
        QDragMoveEvent move(point,Qt::CopyAction,&mime,Qt::LeftButton,Qt::NoModifier);QCoreApplication::sendEvent(t.viewport(),&move);
        QVERIFY(move.isAccepted());QVERIFY(t.placementPreview());QCOMPARE(p,original);
        QCOMPARE(t.placementPreview()->clips.front().track,crowded?Track(7):Track::External);QCOMPARE(t.placementPreview()->clips.front().start.value,42);
        QDragLeaveEvent leave;QCoreApplication::sendEvent(t.viewport(),&leave);QVERIFY(!t.placementPreview());QCOMPARE(p,original);
        t.setAudioSelection({{a.id,-1}});
        QCoreApplication::sendEvent(t.viewport(),&enter);QDragMoveEvent invalid(point,Qt::CopyAction,&mime,Qt::LeftButton,Qt::NoModifier);QCoreApplication::sendEvent(t.viewport(),&invalid);
        QVERIFY(!invalid.isAccepted());QVERIFY(!t.placementPreview());QCOMPARE(p,original);
        t.setAudioSelection({{a.id,0}});QSignalSpy dropped(&t,&Timeline::assetDropped);
        QCoreApplication::sendEvent(t.viewport(),&enter);QCoreApplication::sendEvent(t.viewport(),&move);
        QDropEvent drop(point,Qt::CopyAction,&mime,Qt::LeftButton,Qt::NoModifier);QCoreApplication::sendEvent(t.viewport(),&drop);
        QVERIFY(drop.isAccepted());QCOMPARE(dropped.size(),1);QCOMPARE(dropped[0][1].toInt(),42);QCOMPARE(dropped[0][2].toInt(),-1);QCOMPARE(p,original);
    }
    void placementGhostRetainsRequestedTime(){
        Project p;Asset a;a.path="sample.mkv";a.duration={timebase*12};Stream v;v.index=0;v.video=true;Stream sound;sound.index=1;a.streams={v,sound};p.assets={a};p.insert(a.id,{0},Track::Video,1);p.insert(a.id,{360},Track::Video,1);
        Timeline timeline;timeline.resize(900,380);timeline.setProject(&p);timeline.zoom(.5);timeline.show();QVERIFY(QTest::qWaitForWindowExposed(&timeline));
        const auto begin=timeline.framePoint(380,0),end=timeline.framePoint(110,0);QSignalSpy moved(&timeline,&Timeline::moved);
        QTest::mousePress(timeline.viewport(),Qt::LeftButton,Qt::NoModifier,begin);QTest::mouseMove(timeline.viewport(),end);const auto ghost=timeline.placementPreview();QVERIFY(ghost);QCOMPARE(ghost->tracks.size(),size_t(4));for(const auto& c:ghost->clips)QCOMPARE(c.start.value,90);QCOMPARE(p.tracks.size(),size_t(3));
        QTest::mouseRelease(timeline.viewport(),Qt::LeftButton,Qt::NoModifier,end);QCOMPARE(moved.size(),1);QCOMPARE(moved[0][1].toInt(),90);QVERIFY(!timeline.placementPreview());
        QMimeData mime;mime.setData("application/x-localcut-asset",a.id.toString().toUtf8());QDragEnterEvent enter(timeline.framePoint(90,0),Qt::CopyAction,&mime,Qt::LeftButton,Qt::NoModifier);QCoreApplication::sendEvent(timeline.viewport(),&enter);
        QDragMoveEvent move(timeline.framePoint(90,0),Qt::CopyAction,&mime,Qt::LeftButton,Qt::NoModifier);QCoreApplication::sendEvent(timeline.viewport(),&move);QVERIFY(move.isAccepted());QVERIFY(timeline.placementPreview());QCOMPARE(timeline.placementPreview()->tracks.size(),size_t(4));QCOMPARE(p.tracks.size(),size_t(3));QDragLeaveEvent leave;QCoreApplication::sendEvent(timeline.viewport(),&leave);QVERIFY(!timeline.placementPreview());
    }

    void clearClipTargetAndDerivedRegions(){
        Project p;Asset a;a.path="sample.mp4";a.duration={360000};Stream v;v.video=true;v.index=0;a.streams={v};p.assets={a};p.insert(a.id,{0},Track::Video,-1);
        Timeline timeline;timeline.setProject(&p);timeline.setSelected(p.clips.front().id);timeline.setRangeTarget({RangeScope::Clip,Track::Video,p.clips.front().id,{}});
        const auto regions=timeline.regions();QVERIFY(!regions.empty());timeline.clearTimeSelection();QCOMPARE(timeline.selected(),p.clips.front().id);QCOMPARE(timeline.regions(),regions);
        timeline.clearSelection();QVERIFY(timeline.selected().isNull());QVERIFY(timeline.regions().empty());timeline.setProject(&p);QVERIFY(timeline.regions().empty());
        timeline.setRangeTarget({RangeScope::Track,Track::Video,{},{}});timeline.clearSelection();QCOMPARE(timeline.regions(),regions);
    }
    void intervalsGapsAndManyMarkers(){
        Project p;Asset asset;asset.path="sample.mkv";asset.duration={timebase*20000};Stream video;video.video=true;video.index=0;asset.streams={video};p.assets={asset};p.insert(asset.id,{0},Track::Video,-1);
        p.clips.front().duration={120};p.insert(asset.id,{150},Track::Video,-1);p.clips.back().duration={120};
        Timeline timeline;timeline.resize(900,310);timeline.setProject(&p);timeline.setRangeTarget({RangeScope::Track,Track::Video,{}});timeline.setCurrentTrack(0);timeline.show();QVERIFY(QTest::qWaitForWindowExposed(&timeline));
        QSignalSpy picked(&timeline,&Timeline::rangePicked),rejected(&timeline,&Timeline::interactionRejected);auto* view=timeline.viewport();
        QTest::mouseClick(view,Qt::LeftButton,Qt::NoModifier,{200,112});QCOMPARE(picked.size(),1);QCOMPARE(picked[0][0].toInt(),0);QCOMPARE(picked[0][1].toInt(),120);
        QTest::mousePress(view,Qt::LeftButton,Qt::NoModifier,{200,112});QTest::mouseMove(view,{650,112});QTest::mouseRelease(view,Qt::LeftButton,Qt::NoModifier,{650,112});QCOMPARE(picked.size(),2);QCOMPARE(rejected.size(),0);QCOMPARE(picked.last()[0].toInt(),0);QCOMPARE(picked.last()[1].toInt(),270);
        p.clips.back().start={120};timeline.setProject(&p);QTest::mousePress(view,Qt::LeftButton,Qt::NoModifier,{200,112});QTest::mouseMove(view,{650,112});QTest::mouseRelease(view,Qt::LeftButton,Qt::NoModifier,{650,112});QCOMPARE(picked.last()[1].toInt(),240);
        const auto previous=picked.size();QTest::mousePress(view,Qt::LeftButton,Qt::NoModifier,{650,112});p.clips.resize(1);timeline.setProject(&p);QTest::mouseRelease(view,Qt::LeftButton,Qt::NoModifier,{200,112});QCOMPARE(picked.size(),previous);
        QTest::mousePress(view,Qt::LeftButton,Qt::NoModifier,{200,112});timeline.setRangeTarget({RangeScope::Clip,Track::Video,p.clips.front().id});QTest::mouseRelease(view,Qt::LeftButton,Qt::NoModifier,{200,112});QCOMPARE(picked.size(),previous);
        p.clips.resize(1);p.clips.front().duration={600000};for(int i=1;i<=10000;++i)p.markers.push_back({QUuid::createUuid(),{i*30},{}});p.validate();
        QElapsedTimer timer;timer.start();for(int i=0;i<30;++i)timeline.setProject(&p);const double deriveMs=timer.nsecsElapsed()/1.0e6/30;
        QCOMPARE(timeline.regions().size(),size_t(10001));timer.restart();for(int i=0;i<30;++i){timeline.setPosition(i);const auto screenshot=timeline.grab();QVERIFY(!screenshot.isNull());}const double paintMs=timer.nsecsElapsed()/1.0e6/30;
        QFile report(".deps/prototype/round3-interval-cost.json");QVERIFY(report.open(QIODevice::WriteOnly));report.write(QJsonDocument(QJsonObject{{"markers",10000},{"regions",10001},{"iterations",30},{"deriveAndSortMsMean",deriveMs},{"qtGrabMsMean",paintMs},{"width",timeline.width()},{"height",timeline.height()},{"dpr",timeline.devicePixelRatioF()},{"qt",qVersion()}}).toJson());
    }
    void layeredRangesRemainReachable(){
        Project p;Asset a;a.path="sample.mp4";a.duration={360000};Stream v;v.video=true;v.index=0;a.streams={v};p.assets={a};p.insert(a.id,{0},Track::Video,-1);RangeTarget target{RangeScope::Track,Track::Video,{}};
        for(int i=0;i<20;++i){p.selectRange({{i},{90+i}},target);p.saveRange(target,QString::number(i));}p.range.reset();
        Timeline timeline;timeline.resize(800,380);timeline.setProject(&p);timeline.setRangeTarget(target);timeline.setCurrentTrack(0);timeline.show();QVERIFY(QTest::qWaitForWindowExposed(&timeline));QSignalSpy picked(&timeline,&Timeline::rangeLinePicked),menus(&timeline,&Timeline::rangeMenu);
        for(int i=0;i<20;++i){for(int step=0;step<20;++step){if(!timeline.rangeLineRect(i).isEmpty())break;QWheelEvent wheel(QPointF(220,timeline.rangeStripRect().center().y()),timeline.mapToGlobal(QPoint{220,int(timeline.rangeStripRect().center().y())}),{},QPoint(0,-120),Qt::NoButton,Qt::NoModifier,Qt::NoScrollPhase,false);QCoreApplication::sendEvent(timeline.viewport(),&wheel);}const auto point=timeline.rangeLineRect(i).center().toPoint();QVERIFY(point.y()<timeline.viewport()->height());QTest::mouseClick(timeline.viewport(),Qt::LeftButton,Qt::NoModifier,point);QCOMPARE(picked.last()[0].toUuid(),p.savedRanges[i].id);QTest::mouseClick(timeline.viewport(),Qt::RightButton,Qt::NoModifier,point);QCOMPARE(menus.last()[0].toUuid(),p.savedRanges[i].id);}
    }
    void dragAndTrim(){Project p;Asset a;a.path="sample.mp4";a.duration={360000};Stream video;video.index=0;video.video=true;a.streams.push_back(video);p.assets.push_back(a);p.insert(a.id,{0},Track::Video,-1);
        Timeline timeline;timeline.resize(900,280);timeline.setProject(&p);timeline.show();QVERIFY(QTest::qWaitForWindowExposed(&timeline));
        QSignalSpy move(&timeline,&Timeline::moved),trim(&timeline,&Timeline::trimmed),seek(&timeline,&Timeline::seek);
        auto* view=timeline.viewport();QTest::mousePress(view,Qt::LeftButton,Qt::NoModifier,{280,60});QTest::mouseMove(view,{310,60});QTest::mouseRelease(view,Qt::LeftButton,Qt::NoModifier,{310,60});
        QCOMPARE(move.size(),1);QCOMPARE(move[0][1].toInt(),10);
        timeline.setPosition(30); // Keep the playhead away from the trim handle.
        QTest::mousePress(view,Qt::LeftButton,Qt::NoModifier,{101,60});QTest::mouseMove(view,{131,60});QTest::mouseRelease(view,Qt::LeftButton,Qt::NoModifier,{131,60});
        QCOMPARE(trim.size(),1);QCOMPARE(trim[0][1].toInt(),10);QCOMPARE(trim[0][2].toInt(),120);
        QTest::mousePress(view,Qt::LeftButton,Qt::NoModifier,{458,60});QTest::mouseMove(view,{428,60});QTest::mouseRelease(view,Qt::LeftButton,Qt::NoModifier,{428,60});
        QCOMPARE(trim.size(),2);QCOMPARE(trim[1][2].toInt(),110);
        QTest::mouseClick(view,Qt::LeftButton,Qt::NoModifier,{190,15});QCOMPARE(seek.last()[0].toInt(),30);
    }
    void dropTargetsTrack(){Project p;Asset a;a.path="sound.wav";a.duration={timebase*4};Stream stream;stream.index=0;a.streams={stream};p.assets={a};
        Timeline timeline;timeline.resize(900,280);timeline.setProject(&p);timeline.show();QVERIFY(QTest::qWaitForWindowExposed(&timeline));
        QSignalSpy drop(&timeline,&Timeline::assetDropped);const auto id=a.id;QMimeData mime;mime.setData("application/x-localcut-asset",id.toString().toUtf8());
        QDragEnterEvent enter({280,130},Qt::CopyAction,&mime,Qt::LeftButton,Qt::NoModifier);QCoreApplication::sendEvent(timeline.viewport(),&enter);QVERIFY(enter.isAccepted());
        QDropEvent event(QPointF(280,130),Qt::CopyAction,&mime,Qt::LeftButton,Qt::NoModifier);QCoreApplication::sendEvent(timeline.viewport(),&event);QCOMPARE(drop.size(),1);QCOMPARE(drop[0][0].toUuid(),id);QCOMPARE(drop[0][1].toInt(),60);QCOMPARE(drop[0][2].toInt(),1);
    }
    void headPriorityAndFollow(){Project p;Asset a;a.path="sample.mp4";a.duration={3600000};Stream v;v.index=0;v.video=true;a.streams={v};p.assets={a};p.insert(a.id,{0},Track::Video,-1);
        Timeline timeline;timeline.resize(900,280);timeline.setProject(&p);timeline.setPosition(60);timeline.show();QVERIFY(QTest::qWaitForWindowExposed(&timeline));
        QSignalSpy move(&timeline,&Timeline::moved),trim(&timeline,&Timeline::trimmed),seek(&timeline,&Timeline::seek);auto* view=timeline.viewport();
        QTest::mousePress(view,Qt::LeftButton,Qt::NoModifier,{283,60});QTest::mouseMove(view,{370,190});QVERIFY(timeline.pending());QCOMPARE(seek.last()[0].toInt(),90);
        QTest::mouseMove(view,{view->width()-2,190});QTest::qWait(180);QVERIFY(timeline.horizontalScrollBar()->value()>0);
        QTest::mouseRelease(view,Qt::LeftButton,Qt::NoModifier,{view->width()-2,190});const int scroll=timeline.horizontalScrollBar()->value();QTest::qWait(120);QCOMPARE(timeline.horizontalScrollBar()->value(),scroll);QCOMPARE(move.size(),0);QCOMPARE(trim.size(),0);
        timeline.setPosition(seek.last()[0].toInt());QVERIFY(!timeline.pending());
        timeline.horizontalScrollBar()->setValue(0);QVERIFY(!timeline.following());timeline.setPosition(800,true);QCOMPARE(timeline.horizontalScrollBar()->value(),0);
        timeline.resumeFollow();QVERIFY(timeline.following());QVERIFY(timeline.horizontalScrollBar()->value()>1000);
        timeline.setPosition(0,true);QCOMPARE(timeline.horizontalScrollBar()->value(),0);
    }
    void markerSelectionAndMovement(){Project p;p.markers={{QUuid::createUuid(),{30},"A"},{QUuid::createUuid(),{60},"B"}};Timeline timeline;timeline.resize(900,280);timeline.setProject(&p);timeline.show();QVERIFY(QTest::qWaitForWindowExposed(&timeline));QSignalSpy moved(&timeline,&Timeline::markerMoved);
        QTest::mouseClick(timeline.viewport(),Qt::LeftButton,Qt::NoModifier,{190,25});QTest::mouseClick(timeline.viewport(),Qt::LeftButton,Qt::ControlModifier,{280,25});QCOMPARE(timeline.selectedMarkers().size(),size_t(2));
        QTest::mousePress(timeline.viewport(),Qt::LeftButton,Qt::NoModifier,{190,25});QTest::mouseMove(timeline.viewport(),{220,25});QTest::mouseRelease(timeline.viewport(),Qt::LeftButton,Qt::NoModifier,{220,25});QCOMPARE(moved.size(),1);QCOMPARE(moved[0][1].toInt(),40);
        p.markers[1].position={31};timeline.setProject(&p);QTest::mouseClick(timeline.viewport(),Qt::LeftButton,Qt::NoModifier,{193,25});QCOMPARE(timeline.selectedMarkers().front(),p.markers[1].id);
    }
    void cancelledProbe(){Probe probe(QDir::current().filePath(".deps/prototype/s1.mkv"));QSignalSpy ready(&probe,&Probe::ready),failed(&probe,&Probe::failed);probe.start();probe.cancel();QTRY_COMPARE_WITH_TIMEOUT(failed.size(),1,5000);QVERIFY(!probe.running());QCOMPARE(ready.size(),0);}
    void failedProbe(){Probe probe(QDir::current().filePath(".deps/prototype/does-not-exist.mkv"));QSignalSpy failed(&probe,&Probe::failed);probe.start();QTRY_COMPARE_WITH_TIMEOUT(failed.size(),1,5000);QVERIFY(!probe.running());}
    void unsupportedMetadata(){
        QJsonObject video{{"index",0},{"codec_type","video"},{"pix_fmt","yuv420p"},{"width",1920},{"height",1080}};
        auto json=[&]{return QJsonDocument(QJsonObject{{"format",QJsonObject{{"duration","1.0"}}},{"streams",QJsonArray{video}}}).toJson();};
        QCOMPARE(parseProbe(json(),"sample.mkv").streams.size(),size_t(1));
        const auto untagged = video;
        video["color_range"] = "tv";
        for (const auto& matrix : {QStringLiteral("smpte170m"),QStringLiteral("bt470bg")}) {
            video["color_space"] = matrix;
            video["color_primaries"] = matrix;
            video["color_transfer"] = matrix == "smpte170m" ? "smpte170m" : "bt709";
            const auto imported = parseProbe(json(),"sample.mkv");
            QCOMPARE(imported.streams.front().colorSpace,matrix);
            QCOMPARE(imported.streams.front().primaries,matrix);
            QCOMPARE(imported.streams.front().transfer,video["color_transfer"].toString());

            const auto supported = video;
            video.remove("color_range");
            QVERIFY_EXCEPTION_THROWN(parseProbe(json(),"sample.mkv"),std::runtime_error);
            video = supported;
            video["width"] = 1919;
            QVERIFY_EXCEPTION_THROWN(parseProbe(json(),"sample.mkv"),std::runtime_error);
            video = supported;
            video["color_range"] = "pc";
            video["pix_fmt"] = "yuvj420p";
            const auto full = parseProbe(json(),"sample.mkv").streams.front();
            QVERIFY(full.colorRange == QStringLiteral("pc") && full.needsColorConversion());
            video["color_range"] = "tv";
            QVERIFY_EXCEPTION_THROWN(parseProbe(json(),"sample.mkv"),std::runtime_error);
            video = supported;
            video.remove("color_primaries");
            QVERIFY_EXCEPTION_THROWN(parseProbe(json(),"sample.mkv"),std::runtime_error);
            video = supported;
            video["color_transfer"] = "smpte2084";
            QVERIFY_EXCEPTION_THROWN(parseProbe(json(),"sample.mkv"),std::runtime_error);
            video = supported;
            video["field_order"] = "tt";
            QVERIFY_EXCEPTION_THROWN(parseProbe(json(),"sample.mkv"),std::runtime_error);
            video = supported;
        }
        video = untagged;
        video["color_space"]="bt709"; video["color_transfer"]="bt709";
        video["color_range"]="tv"; video["color_primaries"]="smpte170m";
        const auto gamut = parseProbe(json(),"sample.mkv").streams.front();
        QVERIFY(gamut.needsColorConversion() && gamut.colorRange == QStringLiteral("tv"));
        video["color_primaries"]="bt2020";
        QVERIFY_EXCEPTION_THROWN(parseProbe(json(),"sample.mkv"),std::runtime_error);
        video = untagged;
        video["color_range"]="pc";
        QVERIFY_EXCEPTION_THROWN(parseProbe(json(),"sample.mkv"),std::runtime_error);
        video = untagged;
        video["color_transfer"]="smpte2084";QVERIFY_EXCEPTION_THROWN(parseProbe(json(),"sample.mkv"),std::runtime_error);
        video.remove("color_transfer");video["pix_fmt"]="yuv420p10le";QVERIFY_EXCEPTION_THROWN(parseProbe(json(),"sample.mkv"),std::runtime_error);
        video["pix_fmt"]="yuv420p";video["side_data_list"]=QJsonArray{QJsonObject{{"rotation",90}}};QVERIFY_EXCEPTION_THROWN(parseProbe(json(),"sample.mkv"),std::runtime_error);
        QVERIFY_EXCEPTION_THROWN(parseProbe("broken JSON","sample.mkv"),std::runtime_error);
    }
};
QTEST_MAIN(TimelineTests)
#include "TimelineTests.moc"
