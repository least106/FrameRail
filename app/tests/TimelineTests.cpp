#include "ui/Timeline.h"
#include "media/Probe.h"
#include <QtTest>
#include <QMimeData>
#include <QScrollBar>
using namespace cut;
class TimelineTests:public QObject {
    Q_OBJECT
private slots:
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
        Timeline timeline;timeline.resize(900,310);timeline.setProject(&p);timeline.setRangeTarget({RangeScope::Track,Track::Video,{}});timeline.show();QVERIFY(QTest::qWaitForWindowExposed(&timeline));
        QSignalSpy picked(&timeline,&Timeline::rangePicked),rejected(&timeline,&Timeline::interactionRejected);auto* view=timeline.viewport();
        QTest::mouseClick(view,Qt::LeftButton,Qt::NoModifier,{200,250});QCOMPARE(picked.size(),1);QCOMPARE(picked[0][0].toInt(),0);QCOMPARE(picked[0][1].toInt(),120);
        QTest::mousePress(view,Qt::LeftButton,Qt::NoModifier,{200,250});QTest::mouseMove(view,{650,250});QTest::mouseRelease(view,Qt::LeftButton,Qt::NoModifier,{650,250});QCOMPARE(picked.size(),2);QCOMPARE(rejected.size(),0);QCOMPARE(picked.last()[0].toInt(),0);QCOMPARE(picked.last()[1].toInt(),270);
        p.clips.back().start={120};timeline.setProject(&p);QTest::mousePress(view,Qt::LeftButton,Qt::NoModifier,{200,250});QTest::mouseMove(view,{650,250});QTest::mouseRelease(view,Qt::LeftButton,Qt::NoModifier,{650,250});QCOMPARE(picked.last()[1].toInt(),240);
        const auto previous=picked.size();QTest::mousePress(view,Qt::LeftButton,Qt::NoModifier,{650,250});p.clips.resize(1);timeline.setProject(&p);QTest::mouseRelease(view,Qt::LeftButton,Qt::NoModifier,{200,250});QCOMPARE(picked.size(),previous);
        QTest::mousePress(view,Qt::LeftButton,Qt::NoModifier,{200,250});timeline.setRangeTarget({RangeScope::Clip,Track::Video,p.clips.front().id});QTest::mouseRelease(view,Qt::LeftButton,Qt::NoModifier,{200,250});QCOMPARE(picked.size(),previous);
        p.clips.resize(1);p.clips.front().duration={600000};for(int i=1;i<=10000;++i)p.markers.push_back({QUuid::createUuid(),{i*30},{}});p.validate();
        QElapsedTimer timer;timer.start();for(int i=0;i<30;++i)timeline.setProject(&p);const double deriveMs=timer.nsecsElapsed()/1.0e6/30;
        QCOMPARE(timeline.regions().size(),size_t(10001));timer.restart();for(int i=0;i<30;++i){timeline.setPosition(i);const auto screenshot=timeline.grab();QVERIFY(!screenshot.isNull());}const double paintMs=timer.nsecsElapsed()/1.0e6/30;
        QFile report(".deps/prototype/round3-interval-cost.json");QVERIFY(report.open(QIODevice::WriteOnly));report.write(QJsonDocument(QJsonObject{{"markers",10000},{"regions",10001},{"iterations",30},{"deriveAndSortMsMean",deriveMs},{"qtGrabMsMean",paintMs},{"width",timeline.width()},{"height",timeline.height()},{"dpr",timeline.devicePixelRatioF()},{"qt",qVersion()}}).toJson());
    }
    void layeredRangesRemainReachable(){
        Project p;Asset a;a.path="sample.mp4";a.duration={360000};Stream v;v.video=true;v.index=0;a.streams={v};p.assets={a};p.insert(a.id,{0},Track::Video,-1);RangeTarget target{RangeScope::Track,Track::Video,{}};
        for(int i=0;i<20;++i){p.selectRange({{i},{90+i}},target);p.saveRange(target,QString::number(i));}p.range.reset();
        Timeline timeline;timeline.resize(800,380);timeline.setProject(&p);timeline.setRangeTarget(target);timeline.show();QVERIFY(QTest::qWaitForWindowExposed(&timeline));QSignalSpy picked(&timeline,&Timeline::rangeLinePicked),menus(&timeline,&Timeline::rangeMenu);
        for(int i=0;i<20;++i){timeline.verticalScrollBar()->setValue(i);const auto point=timeline.rangeLineRect(i).center().toPoint();QVERIFY(point.y()<timeline.viewport()->height());QTest::mouseClick(timeline.viewport(),Qt::LeftButton,Qt::NoModifier,point);QCOMPARE(picked.last()[0].toUuid(),p.savedRanges[i].id);QTest::mouseClick(timeline.viewport(),Qt::RightButton,Qt::NoModifier,point);QCOMPARE(menus.last()[0].toUuid(),p.savedRanges[i].id);}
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
    void dropTargetsTrack(){Project p;Timeline timeline;timeline.resize(900,280);timeline.setProject(&p);timeline.show();QVERIFY(QTest::qWaitForWindowExposed(&timeline));
        QSignalSpy drop(&timeline,&Timeline::assetDropped);const auto id=QUuid::createUuid();QMimeData mime;mime.setData("application/x-localcut-asset",id.toString().toUtf8());
        QDragEnterEvent enter({280,190},Qt::CopyAction,&mime,Qt::LeftButton,Qt::NoModifier);QCoreApplication::sendEvent(timeline.viewport(),&enter);QVERIFY(enter.isAccepted());
        QDropEvent event(QPointF(280,190),Qt::CopyAction,&mime,Qt::LeftButton,Qt::NoModifier);QCoreApplication::sendEvent(timeline.viewport(),&event);QCOMPARE(drop.size(),1);QCOMPARE(drop[0][0].toUuid(),id);QCOMPARE(drop[0][1].toInt(),60);QCOMPARE(drop[0][2].toInt(),2);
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
        video["color_transfer"]="smpte2084";QVERIFY_EXCEPTION_THROWN(parseProbe(json(),"sample.mkv"),std::runtime_error);
        video.remove("color_transfer");video["pix_fmt"]="yuv420p10le";QVERIFY_EXCEPTION_THROWN(parseProbe(json(),"sample.mkv"),std::runtime_error);
        video["pix_fmt"]="yuv420p";video["side_data_list"]=QJsonArray{QJsonObject{{"rotation",90}}};QVERIFY_EXCEPTION_THROWN(parseProbe(json(),"sample.mkv"),std::runtime_error);
        QVERIFY_EXCEPTION_THROWN(parseProbe("broken JSON","sample.mkv"),std::runtime_error);
    }
};
QTEST_MAIN(TimelineTests)
#include "TimelineTests.moc"
