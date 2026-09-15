#include "model/Project.h"
#include <QtTest>
#include <QTemporaryDir>
#include <QFile>
#include <QJsonArray>
using namespace cut;
class ModelTests: public QObject {
    Q_OBJECT
    Project fixture(){
        Project p; Asset a; a.path=QDir::current().absoluteFilePath("test.mp4"); a.duration={360000};
        Stream v;v.index=0;v.video=true; Stream s;s.index=1;s.channels=2;s.sampleRate=48000;
        a.streams={v,s};p.assets.push_back(a);p.insert(a.id,{0},Track::Video,1);p.validate();return p;
    }
private slots:
    void boundaries(){QCOMPARE(frameTime({120}).ticks,360000);QCOMPARE(floorFrame({359999}).value,119);
        QCOMPARE(frameTime({30000},{30000,1001}).ticks,qint64(90090000));
        QVERIFY_EXCEPTION_THROWN(floorFrame({-1}),std::runtime_error);
        auto p=fixture();p.clips[0].duration={0};QVERIFY_EXCEPTION_THROWN(p.validate(),std::runtime_error);}
    void transactions(){History h;h.reset(fixture());auto id=h.project.clips.back().id;
        h.apply([&](auto& p){p.split(id,{60});});QCOMPARE(h.project.clips.size(),size_t(4));
        QVERIFY(h.undo());QCOMPARE(h.project.clips.size(),size_t(2));QVERIFY(h.redo());
        auto before=h.project.json(QDir::currentPath());
        QVERIFY_EXCEPTION_THROWN(h.apply([&](auto& p){p.move(id,{-1});}),std::runtime_error);
        QCOMPARE(h.project.json(QDir::currentPath()),before);}
    void lockedLink(){History h;h.reset(fixture());auto id=h.project.clips.back().id;h.project.tracks[1].locked=true;
        QVERIFY_EXCEPTION_THROWN(h.apply([&](auto& p){p.remove(id);}),std::runtime_error);QCOMPARE(h.project.clips.size(),size_t(2));}
    void rangeAndTrim(){History h;h.reset(fixture());const auto id=h.project.clips.back().id;
        h.apply([&](auto& p){p.range=Range{{30},{90}};p.effect(Track::Video,id,EffectKind::Zoom,1,2);});
        const auto effect=h.project.clip(id).effects[0];QCOMPARE(effect.start.ticks,qint64(90000));
        h.apply([&](auto& p){p.trim(id,{50},{120});});h.apply([&](auto& p){p.trim(id,{0},{120});});
        QCOMPARE(h.project.clip(id).effects[0].start.ticks,effect.start.ticks);
        h.apply([&](auto& p){p.split(id,{60});});
        for(const auto& c:h.project.clips)if(c.track==Track::Video)QCOMPARE(c.effects[0].value({180000}),effect.value({180000}));}
    void overlapRejected(){History h;h.reset(fixture());const auto a=h.project.assets[0].id;
        QVERIFY_EXCEPTION_THROWN(h.apply([&](auto& p){p.insert(a,{60},Track::Video,1);}),std::runtime_error);
        QCOMPARE(h.project.clips.size(),size_t(2));}
    void serialization(){try { auto p=fixture();QTemporaryDir dir(QDir::current().filePath(".deps/prototype/model-XXXXXX"));QVERIFY(dir.isValid());const auto path=dir.filePath("工程.json");
        p.range=Range{{0},{1}};p.save(path);auto q=Project::load(path);QCOMPARE(q.json(dir.path()),p.json(dir.path()));
        auto invalid=p.json(dir.path());invalid["version"]=2;QVERIFY_EXCEPTION_THROWN(Project::fromJson(invalid,dir.path()),std::runtime_error);
        auto cc=invalid["clips"].toArray();auto c=cc[0].toObject();c["duration"]=0.5;cc[0]=c;invalid["version"]=1;invalid["clips"]=cc;
        QVERIFY_EXCEPTION_THROWN(Project::fromJson(invalid,dir.path()),std::runtime_error);
        p.clips[0].duration={0};QVERIFY_EXCEPTION_THROWN(p.save(path),std::runtime_error);
        QCOMPARE(Project::load(path).json(dir.path()),q.json(dir.path()));
        }catch(const std::exception& e){QFAIL(e.what());}}
};
QTEST_GUILESS_MAIN(ModelTests)
#include "ModelTests.moc"
