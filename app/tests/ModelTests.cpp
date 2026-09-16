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
        auto invalid=p.json(dir.path());invalid["version"]=3;QVERIFY_EXCEPTION_THROWN(Project::fromJson(invalid,dir.path()),std::runtime_error);
        auto cc=invalid["clips"].toArray();auto c=cc[0].toObject();c["duration"]=0.5;cc[0]=c;invalid["version"]=1;invalid["clips"]=cc;
        QVERIFY_EXCEPTION_THROWN(Project::fromJson(invalid,dir.path()),std::runtime_error);
        p.clips[0].duration={0};QVERIFY_EXCEPTION_THROWN(p.save(path),std::runtime_error);
        QCOMPARE(Project::load(path).json(dir.path()),q.json(dir.path()));
        }catch(const std::exception& e){QFAIL(e.what());}}
    void markersAndMigration(){
        History h;h.reset(fixture());const auto clip=h.project.clips.back().id;
        std::vector<MarkerId> ids;for(int f:{0,30,31,60,90,120}){Marker m;m.position={f};ids.push_back(m.id);h.apply([&](auto& p){p.markers.push_back(m);});}
        auto select=[&](std::vector<MarkerId> points,int edge=0){h.apply([&](auto& p){p.markerRange(points,edge,Track::Video,clip);});};
        select({ids[4],ids[1]});QCOMPARE(h.project.range->start.value,30);QCOMPARE(h.project.range->end.value,90);
        h.apply([&](auto& p){p.effect(Track::Video,clip,EffectKind::Crop,.1,.1);});const auto effects=h.project.clip(clip).effects;
        select({ids[1],ids[2]});QCOMPARE(h.project.range->end.value-h.project.range->start.value,1);
        select({ids[3]},-1);QCOMPARE(h.project.range->start.value,0);QCOMPARE(h.project.range->end.value,60);
        select({ids[3]},1);QCOMPARE(h.project.range->end.value,120);
        h.apply([&](auto& p){p.split(clip,{60});p.markerRange({ids[1],ids[4]},0,Track::Video,{});});
        QCOMPARE(h.project.range->end.value,90);QCOMPARE(h.project.markers.size(),size_t(6));
        h.apply([](auto& p){p.range.reset();});QCOMPARE(h.project.markers.size(),size_t(6));
        h.apply([&](auto& p){p.moveMarker(ids[1],{40});p.removeMarker(ids[4]);});QCOMPARE(h.project.clip(clip).effects,effects);
        QVERIFY(h.undo());QCOMPARE(h.project.marker(ids[1]).position.value,30);QVERIFY(h.redo());
        h.apply([&](auto& p){for(auto& c:p.clips)if(c.start.value==60)c.duration={20};});
        QCOMPARE(h.project.length().value,80);QCOMPARE(h.project.marker(ids[5]).position.value,120);
        QVERIFY_EXCEPTION_THROWN(select({ids[1],ids[5]}),std::runtime_error);
        h.project.tracks[0].locked=true;QVERIFY_EXCEPTION_THROWN(select({ids[1],ids[2]}),std::runtime_error);h.project.tracks[0].locked=false;
        QVERIFY_EXCEPTION_THROWN(h.apply([&](auto& p){p.markerRange({ids[1]},1,Track::External,{});}),std::runtime_error);
        const auto json=h.project.json(QDir::currentPath());QCOMPARE(Project::fromJson(json,QDir::currentPath()),h.project);
        auto old=json;old["version"]=1;old.remove("markers");auto migrated=Project::fromJson(old,QDir::currentPath());QVERIFY(migrated.markers.empty());QCOMPARE(migrated.clips,h.project.clips);QCOMPARE(migrated.range,h.project.range);
        auto invalid=json;auto mm=invalid["markers"].toArray();mm.append(mm.at(0));invalid["markers"]=mm;QVERIFY_EXCEPTION_THROWN(Project::fromJson(invalid,QDir::currentPath()),std::runtime_error);
    }
    void noOpAndRenderChanges(){History h;h.reset(fixture());const auto p=h.project;QVERIFY(!h.apply([](auto&){}));QVERIFY(!h.undo());
        QVERIFY(h.apply([](auto& p){p.range=Range{{30},{60}};p.markers.push_back({QUuid::createUuid(),{30},{}});p.tracks[1].locked=true;}));QVERIFY(p.sameRender(h.project));
        h.apply([](auto& p){p.tracks[1].gain=.4;});QVERIFY(!p.sameRender(h.project));QVERIFY(p.sameRender(h.project,true));
        h.apply([](auto& p){p.clips.back().duration={100};p.clips.front().duration={100};});QVERIFY(!p.sameRender(h.project,true));
    }
    void audioOnlyPlacement(){History h;h.reset(fixture());auto a=h.project.assets.front();Stream stream=a.streams.back();stream.index=2;stream.sampleRate=441.0e2;a.streams.push_back(stream);h.project.assets[0]=a;
        const auto original=h.project.clips;
        h.apply([&](auto& p){p.insert(a.id,{30},Track::External,2);});QCOMPARE(h.project.clips.size(),size_t(3));const auto& c=h.project.clips.back();QCOMPARE(c.track,Track::External);QCOMPARE(c.start.value,30);QCOMPARE(c.stream,2);QVERIFY(c.link.isNull());
        QVERIFY_EXCEPTION_THROWN(h.apply([&](auto& p){p.insert(a.id,{31},Track::External,2);}),std::runtime_error);
        QVERIFY(h.undo());QCOMPARE(h.project.clips,original);
        h.project.tracks[2].locked=true;QVERIFY_EXCEPTION_THROWN(h.apply([&](auto& p){p.insert(a.id,{30},Track::External,2);}),std::runtime_error);h.project.tracks[2].locked=false;
        QVERIFY_EXCEPTION_THROWN(h.apply([&](auto& p){p.insert(a.id,{30},Track::External,-1);}),std::runtime_error);
        QVERIFY_EXCEPTION_THROWN(h.apply([&](auto& p){p.insert(a.id,{30},Track(3),2);}),std::runtime_error);
    }
};
QTEST_GUILESS_MAIN(ModelTests)
#include "ModelTests.moc"
