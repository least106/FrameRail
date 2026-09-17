#include "model/Project.h"
#include "model/AssetLabels.h"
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
    void splitAtExplicitTargets(){
        auto original=fixture();original.insert(original.assets.front().id,{0},Track::External,1);
        // A2 first proves a later locked linked group cannot leave an earlier split behind.
        std::rotate(original.clips.begin(),original.clips.end()-1,original.clips.end());original.validate();
        const RangeTarget external{RangeScope::Track,Track::Video,{}, {Track::External}};
        auto p=original;const auto ids=p.splitTargets(external,{60});QCOMPARE(ids.size(),size_t(1));QCOMPARE(p.clip(ids.front()).track,Track::External);
        p.splitAt(external,{60});QCOMPARE(p.clips.size(),size_t(4));for(const auto& c:original.clips)if(c.track!=Track::External)QCOMPARE(p.clip(c.id),c);
        const auto cut=p;QVERIFY_EXCEPTION_THROWN(p.splitAt(external,{60}),std::runtime_error);QCOMPARE(p,cut);
        const RangeTarget all{RangeScope::Sequence,Track::Video,{}, {Track::Video,Track::Original,Track::External}};
        History h;h.reset(original);h.apply([&](auto& q){q.splitAt(all,{60});});QCOMPARE(h.project.clips.size(),size_t(6));
        for(const auto& c:h.project.clips)QCOMPARE(c.duration.value,60);
        const auto split=h.project;QVERIFY(h.undo());QCOMPARE(h.project,original);QVERIFY(h.redo());QCOMPARE(h.project,split);QVERIFY(h.undo());
        const RangeTarget linked{RangeScope::Track,Track::External,{}, {Track::Video,Track::External}};
        for(int locked:{1,2}){
            p=original;p.tracks[locked].locked=true;const auto before=p;
            QVERIFY_EXCEPTION_THROWN(p.splitAt(linked,{60}),std::runtime_error);QCOMPARE(p,before);
            h.reset(p);QVERIFY_EXCEPTION_THROWN(h.apply([&](auto& q){q.splitAt(linked,{60});}),std::runtime_error);QCOMPARE(h.project,before);QVERIFY(!h.undo());
        }
        p=original;for(int frame:{0,120,150}){QVERIFY(p.splitTargets(all,{frame}).empty());QVERIFY_EXCEPTION_THROWN(p.splitAt(all,{frame}),std::runtime_error);QCOMPARE(p,original);}
        const auto video=std::find_if(p.clips.begin(),p.clips.end(),[](const auto& c){return c.track==Track::Video;})->id;
        const RangeTarget clip{RangeScope::Clip,Track::Video,video,{}};QCOMPARE(p.splitTargets(clip,{60}).size(),size_t(2));p.splitAt(clip,{60});QCOMPARE(p.clips.size(),size_t(5));QCOMPARE(p.clip(original.clips.front().id),original.clips.front());
        const RangeTarget cleared{RangeScope::Clip,Track::Video,{},{}};QVERIFY(p.splitTargets(cleared,{90}).empty());
        QVERIFY_EXCEPTION_THROWN(p.splitAt(cleared,{90}),std::runtime_error);
    }
    void rangesAcrossGapsAndTargets(){
        auto p=fixture();p.insert(p.assets.front().id,{150},Track::Video,1);
        const RangeTarget video{RangeScope::Track,Track::Video,{}};
        for(int f:{120,150})p.markers.push_back({QUuid::createUuid(),{f},{}});
        p.tracks[0].locked=true;p.selectRange({{120},{150}},video);p.markerRange({p.markers[0].id,p.markers[1].id},0,Track::Video,{});QCOMPARE(*p.range,(Range{{120},{150}}));
        const auto before=p;QVERIFY_EXCEPTION_THROWN(p.effect(video,EffectKind::Zoom,1,2),std::runtime_error);QCOMPARE(p,before);
        p.tracks[0].locked=false;History h;h.reset(p);QVERIFY_EXCEPTION_THROWN(h.apply([&](auto& q){q.effect(video,EffectKind::Zoom,1,2);}),std::runtime_error);QVERIFY(!h.undo());
        const RangeTarget empty{RangeScope::Sequence,Track::External,{}};p.selectRange({{0},{270}},empty);QVERIFY_EXCEPTION_THROWN(p.effect(empty,EffectKind::Volume,0,1),std::runtime_error);
        RangeTarget mixed{RangeScope::Sequence,Track::Video,{}, {Track::Video,Track::Original}};p.selectRange({{90},{180}},mixed);auto unchanged=p;QVERIFY_EXCEPTION_THROWN(p.effect(mixed,EffectKind::Zoom,1,2),std::runtime_error);QCOMPARE(p,unchanged);
        RangeTarget audio{RangeScope::Sequence,Track::Original,{}, {Track::Original,Track::External}};p.tracks[2].locked=true;unchanged=p;QVERIFY_EXCEPTION_THROWN(p.effect(audio,EffectKind::Volume,0,1),std::runtime_error);QCOMPARE(p,unchanged);
        p.tracks[2].locked=false;p.selectRange({{30},{240}},audio);p.effect(audio,EffectKind::Volume,0,1);
        for(const auto& c:p.clips)if(c.track==Track::Original&&c.start.value==150){QCOMPARE(c.effects.front().first,120.0/209);QCOMPARE(c.effects.front().last,1.0);}
        p.selectRange({{90},{180}},video);p.tracks[1].locked=true;unchanged=p;QVERIFY_EXCEPTION_THROWN(p.splitRange(video),std::runtime_error);QCOMPARE(p,unchanged);
        p.tracks[1].locked=false;p.splitRange(video);QCOMPARE(p.clips.size(),size_t(8));for(const auto& c:p.clips)QVERIFY(c.duration.value>0);
        unchanged=p;QVERIFY_EXCEPTION_THROWN(p.splitRange(video),std::runtime_error);QCOMPARE(p,unchanged);
    }
    void savedRangesCurrentFormat(){
        History h;h.reset(fixture());const auto clip=h.project.clips.back().id;const RangeTarget target{RangeScope::Clip,Track::Video,clip};
        for(int f:{30,60,90,120})h.project.markers.push_back({QUuid::createUuid(),{f},{}});
        SavedRangeId r1,r2;h.apply([&](auto& p){p.selectRange(p.markerSpan({p.markers[0].id,p.markers[2].id},0,target),target);r1=p.saveRange(target,"R1");});
        h.apply([&](auto& p){p.selectRange(p.markerSpan({p.markers[1].id,p.markers[3].id},0,target),target);r2=p.saveRange(target,"R2");});
        QCOMPARE(h.project.savedRanges.size(),size_t(2));QVERIFY(r1!=r2);h.project.activateRange(r1);QCOMPARE(*h.project.range,(Range{{30},{90}}));h.project.activateRange(r2);QCOMPARE(*h.project.range,(Range{{60},{120}}));
        h.apply([&](auto& p){p.renameRange(r1,"重叠范围");p.removeRange(r2);});QCOMPARE(h.project.savedRanges.size(),size_t(1));QVERIFY(h.undo());QVERIFY(h.redo());QVERIFY(h.undo());
        auto p=h.project;p.range.reset();const auto json=p.json(QDir::currentPath());QCOMPARE(json["version"].toInt(),3);QCOMPARE(Project::fromJson(json,QDir::currentPath()),p);
        const auto original=h.project.savedRanges;h.apply([&](auto& q){q.moveMarker(q.markers[0].id,{10});q.removeMarker(q.markers[1].id);});QCOMPARE(h.project.savedRanges,original);
        h.apply([&](auto& q){q.move(clip,{150});});QVERIFY(!h.project.savedRangeIssue(h.project.savedRange(r1)).isEmpty());QCOMPARE(h.project.savedRanges,original);QVERIFY(h.undo());QVERIFY(h.project.savedRangeIssue(h.project.savedRange(r1)).isEmpty());
        h.apply([&](auto& q){q.remove(clip);});QVERIFY(!h.project.savedRangeIssue(h.project.savedRange(r1)).isEmpty());h.project.validate();QCOMPARE(Project::fromJson(h.project.json(QDir::currentPath()),QDir::currentPath()).savedRanges,original);
        QVERIFY(h.undo());h.apply([&](auto& q){q.selectRange({{0},{30}},target);q.updateRange(r1,target);});QCOMPARE(h.project.savedRange(r1).span,(Range{{0},{30}}));
    }
    void overlappingEffectsPreserveCurves(){
        History h;h.reset(fixture());const auto clip=h.project.clips.back().id;const RangeTarget target{RangeScope::Clip,Track::Video,clip};
        h.apply([&](auto& p){p.selectRange({{30},{90}},target);p.effect(target,EffectKind::Zoom,1,2);});const auto original=h.project.clips;
        h.apply([&](auto& p){p.selectRange({{60},{120}},target);p.effect(target,EffectKind::Zoom,3,2);});
        auto value=[&](int f){for(const auto& e:h.project.clip(clip).effects)if(e.kind==EffectKind::Zoom&&e.start<=frameTime({f})&&e.end>frameTime({f}))return e.value(frameTime({f}));return 1.0;};
        for(int f=0;f<120;++f){const double expected=f<30?1:f<60?1+(f-30)/59.0:3-(f-60)/59.0;QVERIFY(std::abs(value(f)-expected)<1e-12);}
        const auto replaced=h.project.clips;QVERIFY(h.undo());QCOMPARE(h.project.clips,original);QVERIFY(h.redo());QCOMPARE(h.project.clips,replaced);
        h.apply([&](auto& p){p.selectRange({{40},{50}},target);p.effect(target,EffectKind::Zoom,2.5,2.5);p.effect(target,EffectKind::Crop,.1,.1);});
        for(int f=30;f<60;++f)QVERIFY(std::abs(value(f)-(f>=40&&f<50?2.5:1+(f-30)/59.0))<1e-12);
        h.apply([&](auto& p){p.selectRange({{35},{110}},target);p.effect(target,EffectKind::Zoom,1.5,1.5);});
        for(int f=30;f<120;++f){const double expected=f<35?1+(f-30)/59.0:f<110?1.5:3-(f-60)/59.0;QVERIFY(std::abs(value(f)-expected)<1e-12);}
        h.project.validate();
    }
    void naturalIntervals(){
        auto p=fixture();const auto id=p.clips.back().id;const RangeTarget target{RangeScope::Clip,Track::Video,id};
        for(int f:{0,30,30,31,90,120,180})p.markers.push_back({QUuid::createUuid(),{f},{}});
        const std::vector<Region> expected{{{{0},{30}},true},{{{30},{31}},true},{{{31},{90}},true},{{{90},{120}},true}};
        QCOMPARE(p.regions(target),expected);QVERIFY(!p.range);QCOMPARE(p.clips.size(),size_t(2));
        p.range=expected[0].span;p.effect(Track::Video,id,EffectKind::Crop,.1,.1);p.range=expected[3].span;p.effect(Track::Video,id,EffectKind::Crop,.2,.2);
        const auto effects=p.clip(id).effects;QCOMPARE(effects.size(),size_t(2));p.moveMarker(p.markers[1].id,{60});p.removeMarker(p.markers[2].id);QCOMPARE(p.clip(id).effects,effects);
        p.insert(p.assets.front().id,{150},Track::Video,1);const auto track=p.regions({RangeScope::Track,Track::Video,{}});
        QVERIFY(std::any_of(track.begin(),track.end(),[](const auto& r){return r.span==Range{{120},{150}}&&!r.content;}));
        QCOMPARE(p.regions({RangeScope::Sequence,Track::External,{}}),(std::vector<Region>{{{{0},{31}},false},{{{31},{60}},false},{{{60},{90}},false},{{{90},{120}},false},{{{120},{180}},false},{{{180},{270}},false}}));
        p.tracks[0].locked=true;QCOMPARE(p.regions(target).front().span.start.value,0);QVERIFY_EXCEPTION_THROWN(p.effect(Track::Video,id,EffectKind::Zoom,1,2),std::runtime_error);
        auto restored=Project::fromJson(p.json(QDir::currentPath()),QDir::currentPath());QCOMPARE(restored.regions(target),p.regions(target));QCOMPARE(restored.clip(id).effects,effects);
        QVERIFY(p.regions({RangeScope::Clip,Track::Video,QUuid::createUuid()}).empty());
    }
    void distinctAssetLabels(){
        const QStringList paths{"D:/旅行/原片/相机/clip.mp4","D:/工作/原片/相机/CLIP.mp4","E:/工作/原片/相机/clip.mp4","//nasA/share/相机/clip.mp4","//nasB/share/相机/clip.mp4","D:/旅行/原片/相机/clip.mp4","D:/single.mov"};
        std::vector<Asset> assets;for(const auto& path:paths){Asset a;a.path=path;assets.push_back(a);}const auto labels=assetLabels(assets);
        QCOMPARE(labels[assets.back().id].name,QString("single.mov"));QVERIFY(labels[assets.back().id].context.isEmpty());
        QVERIFY(labels[assets[0].id].context.contains("同一路径"));QVERIFY(labels[assets[0].id].context!=labels[assets[5].id].context);
        QVERIFY(labels[assets[1].id].context.contains("D:"));QVERIFY(labels[assets[2].id].context.contains("E:"));
        QVERIFY(labels[assets[3].id].context.contains("nasA"));QVERIFY(labels[assets[4].id].context.contains("nasB"));
        for(size_t a=0;a<6;++a)for(size_t b=a+1;b<6;++b)QVERIFY(labels[assets[a].id].context.compare(labels[assets[b].id].context,Qt::CaseInsensitive)!=0);
        const auto duplicateId=assets[5].id;const auto duplicateTag=labels[duplicateId].instance;assets.erase(assets.begin());QCOMPARE(assetLabels(assets)[duplicateId].instance,duplicateTag);
        assets[0].path="d:\\旅行\\原片\\相机\\clip.mp4";QVERIFY(assetLabels(assets)[assets[0].id].context.contains("同一路径"));
        std::vector<Asset> pair{assets[0],assets[1]};pair[0].path="D:/旅行/原片/相机/clip.mp4";pair[1].path="D:/工作/原片/相机/clip.mp4";
        const auto collapsed=assetLabels(pair);QCOMPARE(collapsed[pair[0].id].context,QString("旅行/…/相机"));QCOMPARE(collapsed[pair[1].id].context,QString("工作/…/相机"));
    }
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
        for(int version : {1,2,4}){auto unsupported=p.json(dir.path());unsupported["version"]=version;QVERIFY_EXCEPTION_THROWN(Project::fromJson(unsupported,dir.path()),std::runtime_error);}
        auto invalid=p.json(dir.path());invalid["version"]=4;QVERIFY_EXCEPTION_THROWN(Project::fromJson(invalid,dir.path()),std::runtime_error);
        auto cc=invalid["clips"].toArray();auto c=cc[0].toObject();c["duration"]=0.5;cc[0]=c;invalid["version"]=3;invalid["clips"]=cc;
        QVERIFY_EXCEPTION_THROWN(Project::fromJson(invalid,dir.path()),std::runtime_error);
        p.clips[0].duration={0};QVERIFY_EXCEPTION_THROWN(p.save(path),std::runtime_error);
        QCOMPARE(Project::load(path).json(dir.path()),q.json(dir.path()));
        }catch(const std::exception& e){QFAIL(e.what());}}
    void markersCurrentFormat(){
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
        h.project.tracks[0].locked=true;select({ids[1],ids[2]});QCOMPARE(*h.project.range,(Range{{31},{40}}));h.project.tracks[0].locked=false;
        QVERIFY_EXCEPTION_THROWN(h.apply([&](auto& p){p.markerRange({ids[1]},1,Track::External,{});}),std::runtime_error);
        const auto json=h.project.json(QDir::currentPath());auto persisted=h.project;persisted.range.reset();QCOMPARE(Project::fromJson(json,QDir::currentPath()),persisted);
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
