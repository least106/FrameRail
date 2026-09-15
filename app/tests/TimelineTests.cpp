#include "ui/Timeline.h"
#include "media/Probe.h"
#include <QtTest>
#include <QMimeData>
using namespace cut;
class TimelineTests:public QObject {
    Q_OBJECT
private slots:
    void dragAndTrim(){Project p;Asset a;a.path="sample.mp4";a.duration={360000};Stream video;video.index=0;video.video=true;a.streams.push_back(video);p.assets.push_back(a);p.insert(a.id,{0},Track::Video,-1);
        Timeline timeline;timeline.resize(900,280);timeline.setProject(&p);timeline.show();QVERIFY(QTest::qWaitForWindowExposed(&timeline));
        QSignalSpy move(&timeline,&Timeline::moved),trim(&timeline,&Timeline::trimmed),seek(&timeline,&Timeline::seek);
        auto* view=timeline.viewport();QTest::mousePress(view,Qt::LeftButton,Qt::NoModifier,{280,60});QTest::mouseMove(view,{310,60});QTest::mouseRelease(view,Qt::LeftButton,Qt::NoModifier,{310,60});
        QCOMPARE(move.size(),1);QCOMPARE(move[0][1].toInt(),10);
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
