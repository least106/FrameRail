#include "model/Project.h"
#include "model/AssetLabels.h"
#include <QtTest>
#include <QTemporaryDir>
#include <QFile>
#include <QJsonArray>
#include <QJsonDocument>
#include <cmath>
#include <limits>
using namespace cut;
class ModelTests: public QObject {
    Q_OBJECT
    Project fixture(){
        Project p;p.trackOrder.push_back(Track::External); // Existing three-track v5 fixture.
        Asset a; a.path=QDir::current().absoluteFilePath("test.mp4"); a.duration={360000};
        Stream v;v.index=0;v.video=true; Stream s;s.index=1;s.channels=2;s.sampleRate=48000;
        a.streams={v,s};p.assets.push_back(a);p.insert(a.id,{0},Track::Video,1);p.validate();return p;
    }
    Project imageFixture(){
        Project p;Asset image;image.path=QDir::current().absoluteFilePath("image.png");image.kind=AssetKind::Image;
        image.image=ImageInfo{640,480,"png","sRGB",true,true,1};p.assets.push_back(image);p.validate();return p;
    }
private slots:
    void imageDuration_data(){
        QTest::addColumn<int>("frames");for(int frames:{1,60,150,240})QTest::newRow(qPrintable(QString::number(frames)))<<frames;
    }
    void imageDuration(){
        QFETCH(int,frames);History h;h.reset(imageFixture());const auto asset=h.project.assets.front().id;
        const auto id=h.project.insert(asset,{30},Track::Video,-1);QCOMPARE(h.project.clip(id).duration.value,150);
        const auto before=h.project;h.apply([&](auto& p){p.trim(id,{30},{30+frames});});
        QCOMPARE(h.project.clip(id).duration.value,frames);QCOMPARE(h.project.clip(id).sourceIn.ticks,qint64(0));
        QCOMPARE(h.project.assets.front().duration.ticks,qint64(0));QVERIFY(h.project.assets.front().streams.empty());
        QVERIFY(h.project.clip(id).link.isNull());QCOMPARE(h.project.clip(id).stream,-1);
        if(frames!=150){QVERIFY(h.undo());QCOMPARE(h.project,before);QVERIFY(h.redo());}
        const auto copy=h.project.insert(asset,{300},Track::Video,-1);QCOMPARE(h.project.clip(copy).duration.value,150);
        QCOMPARE(h.project.clip(id).duration.value,frames);QCOMPARE(h.project.trackOrder.size(),size_t(2));
        auto current=h.project;current.range.reset();QCOMPARE(Project::fromJson(current.json(QDir::currentPath()),QDir::currentPath()),current);
    }
    void imagePlacementIsVideoOnly(){
        auto p=imageFixture();const auto asset=p.assets.front().id;const auto original=p;
        for(const auto target:{std::optional<Track>{},std::optional<Track>{Track::Original}}){
            QVERIFY_EXCEPTION_THROWN(p.insert(asset,{0},target,-1),std::runtime_error);QCOMPARE(p,original);
        }
        QVERIFY_EXCEPTION_THROWN(p.insert(asset,{0},Track::Video,0),std::runtime_error);QCOMPARE(p,original);
        const auto first=p.insert(asset,{30},Track::Video,-1);const auto before=p.clip(first);
        const auto plan=p.planInsert(asset,{60},Track::Video,-1);QCOMPARE(plan.clips.size(),size_t(1));
        QCOMPARE(plan.tracks.size(),size_t(4));QCOMPARE(plan.order.size(),size_t(3));
        const auto overlapping=p.insert(asset,{60},Track::Video,-1);const auto extra=p.clip(overlapping).track;
        QVERIFY(p.isVideo(extra));QCOMPARE(p.tracks[int(extra)].pairedAudio,-1);QVERIFY(p.clip(overlapping).link.isNull());
        QCOMPARE(p.clip(first),before);QCOMPARE(p.clips.size(),size_t(2));
        p.move(overlapping,{180},Track::Video);QCOMPARE(p.clip(overlapping).track,Track::Video);
        QCOMPARE(p.clip(first),before);QCOMPARE(p.trackGroup(extra),(std::vector<Track>{extra}));
        const auto unchanged=p;QVERIFY_EXCEPTION_THROWN(p.toggleLink(first),std::runtime_error);QCOMPARE(p,unchanged);
    }
    void imageSplitAndTrimPreserveEffectProgress(){
        History h;h.reset(imageFixture());const auto id=h.project.insert(h.project.assets.front().id,{30},Track::Video,-1);
        h.project.range=Range{{30},{180}};h.project.effect(Track::Video,id,EffectKind::Zoom,1,3);const auto initial=h.project;
        auto value=[](const Project& p,const ClipId& clip,int frame){const auto& c=p.clip(clip);return c.effects.front().value({c.sourceIn.ticks+qint64(frame-c.start.value)*3000});};
        h.apply([&](auto& p){p.trim(id,{0},{180});});
        QCOMPARE(h.project.clip(id).sourceIn.ticks,qint64(0));QCOMPARE(h.project.clip(id).effects.front().start.ticks,qint64(90000));
        for(int f:{30,60,120,179})QCOMPARE(value(h.project,id,f),value(initial,id,f));
        h.apply([&](auto& p){p.split(id,{75});});const auto right=h.project.clips.back().id;
        QCOMPARE(h.project.clip(right).sourceIn.ticks,qint64(75*3000));QVERIFY(h.project.clip(right).link.isNull());
        for(int f:{75,90,120,179})QCOMPARE(value(h.project,right,f),value(initial,id,f));
        h.apply([&](auto& p){p.trim(right,{90},{240});});QCOMPARE(h.project.clip(right).sourceIn.ticks,qint64(90*3000));
        for(int f:{90,120,179})QCOMPARE(value(h.project,right,f),value(initial,id,f));
        const auto prior=h.project;h.apply([&](auto& p){p.range=Range{{105},{135}};p.effect(Track::Video,right,EffectKind::Zoom,2,2);});
        auto sample=[](const Project& p,const ClipId& id,int frame){const auto& c=p.clip(id);const SourceTime t{c.sourceIn.ticks+qint64(frame-c.start.value)*3000};
            for(const auto& e:c.effects)if(e.kind==EffectKind::Zoom&&e.start<=t&&t<e.end)return e.value(t);return 1.0;};
        for(int f:{90,104,135,150,179})QVERIFY(std::abs(sample(h.project,right,f)-sample(prior,right,f))<1e-12);
        QCOMPARE(sample(h.project,right,110),2.0);const auto after=h.project;QVERIFY(h.undo());QCOMPARE(h.project,prior);QVERIFY(h.redo());QCOMPARE(h.project,after);
    }
    void imageEditBoundsAndFailureAreTransactional(){
        auto p=imageFixture();const auto id=p.insert(p.assets.front().id,{0},Track::Video,-1);const auto before=p;
        for(const auto end:{Frame{0},Frame{-1},Frame{2592001},Frame{std::numeric_limits<int>::max()}}){
            QVERIFY_EXCEPTION_THROWN(p.trim(id,{0},end),std::runtime_error);QCOMPARE(p,before);
        }
        p.trim(id,{0},{2592000});p.validate();QCOMPARE(p.clip(id).duration.value,2592000);
        p.clip(id).sourceIn.ticks=3000;QVERIFY_EXCEPTION_THROWN(p.validate(),std::runtime_error);
        p=before;p.clip(id).sourceIn.ticks=1;QVERIFY_EXCEPTION_THROWN(p.validate(),std::runtime_error);
        p=before;p.tracks[0].locked=true;const auto locked=p;QVERIFY_EXCEPTION_THROWN(p.trim(id,{0},{60}),std::runtime_error);QCOMPARE(p,locked);
        p=before;p.insert(p.assets.front().id,{150},Track::Video,-1);const auto adjacent=p;
        QVERIFY_EXCEPTION_THROWN(p.trim(id,{0},{240}),std::runtime_error);QCOMPARE(p,adjacent);
    }
    void imageMetadataAndClipValidation(){
        const auto original=imageFixture();
        auto rejects=[&](const std::function<void(Project&)>& change){auto p=original;change(p);QVERIFY_EXCEPTION_THROWN(p.validate(),std::runtime_error);};
        rejects([](auto& p){p.assets[0].duration={1};});rejects([](auto& p){p.assets[0].streams.push_back({});});
        rejects([](auto& p){p.assets[0].image.reset();});rejects([](auto& p){p.assets[0].image->width=0;});
        rejects([](auto& p){p.assets[0].image->width=16384;p.assets[0].image->height=16384;});
        rejects([](auto& p){p.assets[0].image->format="gif";});rejects([](auto& p){p.assets[0].image->colorSpace="Display P3";});
        rejects([](auto& p){p.assets[0].image->orientation=9;});rejects([](auto& p){p.assets[0].image->format="jpeg";});
        rejects([](auto& p){p.assets[0].kind=AssetKind::Media;});
        auto p=original;const auto id=p.insert(p.assets.front().id,{0},Track::Video,-1);const auto placed=p;
        p.clip(id).stream=0;QVERIFY_EXCEPTION_THROWN(p.validate(),std::runtime_error);p=placed;
        p.clip(id).track=Track::Original;QVERIFY_EXCEPTION_THROWN(p.validate(),std::runtime_error);p=placed;
        p.clip(id).link=QUuid::createUuid();QVERIFY_EXCEPTION_THROWN(p.validate(),std::runtime_error);
        auto json=placed.json(QDir::currentPath());auto assets=json["assets"].toArray();auto asset=assets[0].toObject();asset.remove("image");assets[0]=asset;json["assets"]=assets;
        QVERIFY_EXCEPTION_THROWN(Project::fromJson(json,QDir::currentPath()),std::runtime_error);
        json=placed.json(QDir::currentPath());json["version"]=5;QVERIFY_EXCEPTION_THROWN(Project::fromJson(json,QDir::currentPath()),std::runtime_error);
    }
    void imageSaveReopenAndRelocation(){
        QTemporaryDir dir(QDir::current().filePath(".deps/prototype/image-model-XXXXXX"));QVERIFY(dir.isValid());
        auto p=imageFixture();const auto asset=p.assets.front().id;const auto first=p.insert(asset,{0},Track::Video,-1);
        p.trim(first,{0},{60});const auto second=p.insert(asset,{60},Track::Video,-1);p.trim(second,{60},{300});
        p.range=Range{{60},{120}};p.effect(Track::Video,second,EffectKind::Crop,.1,.1);p.range.reset();
        const auto file=dir.filePath("图片工程.json");p.save(file);auto reopened=Project::load(file);QCOMPARE(reopened,p);
        QCOMPARE(reopened.assets.front().kind,AssetKind::Image);QCOMPARE(reopened.clip(first).duration.value,60);QCOMPARE(reopened.clip(second).duration.value,240);
        const auto before=reopened;reopened.assets.front().path=dir.filePath("missing-relocated.png");reopened.save(file);QCOMPARE(Project::load(file),reopened);
        QVERIFY(!before.sameRender(reopened));QCOMPARE(reopened.clips,before.clips);
        auto duplicate=reopened.assets.front();duplicate.id=QUuid::createUuid();duplicate.path=dir.filePath("other/missing-relocated.png");reopened.assets.push_back(duplicate);
        const auto labels=assetLabels(reopened.assets);QCOMPARE(labels[asset].name,labels[duplicate.id].name);QVERIFY(labels[asset].context!=labels[duplicate.id].context);
    }
    void videoColorRangeRoundTrip(){
        const auto directory=QDir::currentPath();
        auto p=fixture();
        auto& video=p.assets.front().streams.front();
        const auto legacy=p.json(directory);
        QVERIFY(!Project::fromJson(legacy,directory).assets.front().streams.front().colorRange.has_value());
        for(const auto& range:{QString(),QStringLiteral("tv"),QStringLiteral("pc")}){
            video.colorRange=range;
            QCOMPARE(Project::fromJson(p.json(directory),directory),p);
        }
        video.colorRange=QStringLiteral("invalid");
        QVERIFY_EXCEPTION_THROWN(Project::fromJson(p.json(directory),directory),std::runtime_error);
    }
    void protectSaveDestination_data(){
        QTest::addColumn<QString>("name");
        QTest::addColumn<QByteArray>("content");
        QTest::newRow("source") << "video.mp4" << QByteArray("source bytes");
        QTest::newRow("unplaced") << "image.png" << QByteArray("original image");
        QTest::newRow("missing") << "offline.wav" << QByteArray();
        QTest::newRow("unrelated") << "notes.json" << QByteArray(R"({"version":6,"notes":"keep me"})");
        QTest::newRow("future") << "newer.json" << QByteArray(R"({"version":7})");
        QTest::newRow("broken") << "broken.json" << QByteArray("{");
    }
    void protectSaveDestination(){
        QFETCH(QString,name); QFETCH(QByteArray,content);
        QTemporaryDir dir; QVERIFY(dir.isValid());
        auto p=fixture();
        p.assets[0].path=dir.filePath("video.mp4");
        auto image=imageFixture().assets.front();
        image.path=dir.filePath("image.png");
        p.assets.push_back(image);
        auto offline=p.assets[0]; offline.id=QUuid::createUuid(); offline.path=dir.filePath("offline.wav");
        p.assets.push_back(offline);
        QFile file(dir.filePath(name));
        if(!content.isEmpty()){
            QVERIFY(file.open(QIODevice::WriteOnly));
            QCOMPARE(file.write(content),content.size()); file.close();
        }
        const auto target=dir.filePath("./"+name);
        QVERIFY_EXCEPTION_THROWN(p.save(target),std::runtime_error);
        if(content.isEmpty()){
            QVERIFY(!file.exists());
#ifdef Q_OS_WIN
            QVERIFY_EXCEPTION_THROWN(p.save(dir.filePath("OFFLINE.WAV")),std::runtime_error);
#endif
        }else{
            QVERIFY(file.open(QIODevice::ReadOnly)); QCOMPARE(file.readAll(),content);
        }
    }
    void saveAndOpenUseSameSizeLimit(){
        QTemporaryDir dir; QVERIFY(dir.isValid());
        const auto path=dir.filePath("工程.json");
        auto p=fixture();
        const auto room=16*1024*1024-QJsonDocument(p.json(dir.path())).toJson().size();
        QVERIFY(room>0);
        auto& name=p.assets.front().streams.front().name;
        name=QString(room,QLatin1Char('x'));
        p.save(path);
        QCOMPARE(QFileInfo(path).size(),16*1024*1024);
        QCOMPARE(Project::load(path),p);
        name+=QLatin1Char('y');
        QVERIFY_EXCEPTION_THROWN(p.save(path),std::runtime_error);
        name.chop(1); QCOMPARE(Project::load(path),p);
        name.clear(); p.save(path); QCOMPARE(Project::load(path),p);
    }
    void streamValidationMatchesProjectReader(){
        const auto good=fixture();
        auto reject=[&](auto change){
            History history; history.reset(good);
            QVERIFY_EXCEPTION_THROWN(history.apply([&](Project& p){change(p.assets.front().streams);}),std::runtime_error);
            QCOMPARE(history.project,good); QVERIFY(!history.undo());
        };
        reject([](auto& streams){streams[1].sampleRate=384001;});
        reject([](auto& streams){streams[0].width=16385;});
        reject([](auto& streams){streams[0].height=-1;});
        reject([](auto& streams){streams[1].channels=65;});
        reject([](auto& streams){streams[0].colorRange="invalid";});
        reject([](auto& streams){auto s=streams.front();s.index=10001;streams.push_back(s);});
    }
    void malformedAssetPathRejectedBeforeResolution(){
        const auto dir=QDir::currentPath();
        auto json=fixture().json(dir);
        auto assets=json["assets"].toArray();
        auto asset=assets.first().toObject();
        for(const auto& path:{QString(),QString("file")+QChar::Null+"suffix"}){
            asset["path"]=path; assets[0]=asset; json["assets"]=assets;
            QVERIFY_EXCEPTION_THROWN(Project::fromJson(json,dir),std::runtime_error);
        }
    }
    void linkedGroupsNeedExactlyOnePair(){
        auto p=fixture();
        p.insert(p.assets.front().id,{120},Track::Video,1);
        QCOMPARE(p.clips.size(),size_t(4));
        p.validate();
        const auto valid=p;
        p.clips.pop_back(); QVERIFY_EXCEPTION_THROWN(p.validate(),std::runtime_error);
        p=valid;
        for(auto& c:p.clips)c.link=p.clips.front().link;
        QVERIFY_EXCEPTION_THROWN(p.validate(),std::runtime_error);
        p=valid; p.clips[0].duration={119}; QVERIFY_EXCEPTION_THROWN(p.validate(),std::runtime_error);
    }
    void existingV5IsReadWithoutOverwriting(){
        QTemporaryDir dir(QDir::current().filePath(".deps/prototype/v5-model-XXXXXX"));QVERIFY(dir.isValid());
        const auto original=fixture();auto json=original.json(dir.path());json["version"]=5;auto assets=json["assets"].toArray();
        for(qsizetype i=0;i<assets.size();++i){auto asset=assets[i].toObject();asset.remove("kind");assets[i]=asset;}json["assets"]=assets;
        const auto path=dir.filePath("原工程-v5.json");const auto bytes=QJsonDocument(json).toJson();QFile file(path);QVERIFY(file.open(QIODevice::WriteOnly));QCOMPARE(file.write(bytes),qint64(bytes.size()));file.close();
        int version=0; auto loaded=Project::load(path,&version); QCOMPARE(version,5); QCOMPARE(loaded,original);QCOMPARE(loaded.json(dir.path())["version"].toInt(),6);
        QVERIFY_EXCEPTION_THROWN(loaded.save(path),std::runtime_error);QVERIFY(file.open(QIODevice::ReadOnly));QCOMPARE(file.readAll(),bytes);file.close();
        const auto converted=dir.filePath("新工程-v6.json");loaded.save(converted);QCOMPARE(Project::load(converted,&version),original);QCOMPARE(version,6);
        QVERIFY(file.open(QIODevice::ReadOnly));QCOMPARE(file.readAll(),bytes);
    }
    void audioTracksCreatedOnPlacement(){
        Project p;p.assets=fixture().assets;p.validate();
        QCOMPARE(p.trackOrder,(std::vector<Track>{Track::Video,Track::Original}));
        QVERIFY(!p.hasTrack(Track::External));QCOMPARE(p.tracks.size(),size_t(3));
        QCOMPARE(Project::fromJson(p.json(QDir::currentPath()),QDir::currentPath()),p);
        const auto before=p;const auto asset=p.assets.front().id;
        const auto plan=p.planInsert(asset,{30},std::nullopt,1);
        QCOMPARE(p,before);QCOMPARE(plan.order.size(),size_t(3));QCOMPARE(plan.clips.front().track,Track::External);
        History h;h.reset(p);ClipId id;
        QVERIFY(h.apply([&](auto& q){id=q.insert(asset,{30},std::nullopt,1);}));
        QCOMPARE(h.project.clip(id).track,Track::External);QCOMPARE(h.project.clip(id).start.value,30);
        QVERIFY(h.project.clip(id).link.isNull());const auto placed=h.project;
        QVERIFY(h.undo());QCOMPARE(h.project,before);QVERIFY(!h.undo());
        QVERIFY(h.redo());QCOMPARE(h.project,placed);
        h.apply([&](auto& q){q.insert(asset,{150},Track::External,1);});
        QCOMPARE(h.project.trackOrder.size(),size_t(3));
        h.apply([&](auto& q){q.insert(asset,{150},Track::External,1);});
        QCOMPARE(h.project.trackOrder.size(),size_t(4));QCOMPARE(h.project.clips.back().track,Track(3));
        h.apply([&](auto& q){q.insert(asset,{300},std::nullopt,1);});
        QCOMPARE(h.project.trackOrder.size(),size_t(5));QCOMPARE(h.project.clips.back().track,Track(4));
        const auto legacy=fixture();auto saved=placed;
        saved.tracks[2].gain=.5;saved.tracks[2].muted=true;saved.addMarker({45},Track::External);
        saved.selectRange({{30},{60}},{RangeScope::Track,Track::External,{},{}});
        saved.saveRange({RangeScope::Track,Track::External,{},{}});saved.range.reset();
        QCOMPARE(Project::fromJson(saved.json(QDir::currentPath()),QDir::currentPath()),saved);
        QCOMPARE(Project::fromJson(legacy.json(QDir::currentPath()),QDir::currentPath()),legacy);
    }
    void failedAudioPlacementLeavesNoTrack(){
        Project p;p.assets=fixture().assets;const auto asset=p.assets.front().id;
        for(int stream:{-1,0,99}){
            const auto before=p;
            QVERIFY_EXCEPTION_THROWN(p.planInsert(asset,{0},std::nullopt,stream),std::runtime_error);
            QVERIFY_EXCEPTION_THROWN(p.insert(asset,{0},std::nullopt,stream),std::runtime_error);QCOMPARE(p,before);
        }
        History h;h.reset(p);
        QVERIFY_EXCEPTION_THROWN(h.apply([&](auto& q){q.insert(asset,{-1},std::nullopt,1);}),std::runtime_error);
        QCOMPARE(h.project,p);QVERIFY(!h.undo());
        h.project.tracks[1].locked=true;const auto locked=h.project;
        QVERIFY_EXCEPTION_THROWN(h.apply([&](auto& q){q.insert(asset,{0},Track::Original,1);}),std::runtime_error);
        QCOMPARE(h.project,locked);QVERIFY(!h.undo());
        auto full=p;full.tracks.resize(128);for(int i=2;i<128;++i)full.trackOrder.push_back(Track(i));full.validate();
        const auto unchanged=full;QVERIFY_EXCEPTION_THROWN(full.insert(asset,{0},std::nullopt,1),std::runtime_error);QCOMPARE(full,unchanged);
    }
    void linkedPlacementWithoutDefaultExternal_data(){
        QTest::addColumn<bool>("reverse");QTest::newRow("added-to-base")<<false;QTest::newRow("base-to-added")<<true;
    }
    void linkedPlacementWithoutDefaultExternal(){
        QFETCH(bool,reverse);Project p;p.assets=fixture().assets;const auto asset=p.assets.front().id;
        const auto original=p.insert(asset,{0},Track::Video,1);
        QCOMPARE(p.trackOrder,(std::vector<Track>{Track::Video,Track::Original}));
        QCOMPARE(p.clips[0].link,p.clip(original).link);QVERIFY(!p.clip(original).link.isNull());
        const auto added=p.insert(asset,{30},Track::Video,1);
        QCOMPARE(p.trackOrder,(std::vector<Track>{Track(3),Track(2),Track(0),Track(1)}));
        QCOMPARE(p.tracks.size(),size_t(4));
        p.remove(reverse?added:original);const auto moving=reverse?original:added;
        const auto destination=reverse?Track(3):Track::Video;History h;h.reset(p);
        h.apply([&](auto& q){q.move(moving,{0},destination);});
        QCOMPARE(h.project.trackOrder.size(),size_t(2));QCOMPARE(h.project.clip(moving).track,destination);
        const auto moved=h.project;QVERIFY(h.undo());QCOMPARE(h.project,p);QVERIFY(h.redo());QCOMPARE(h.project,moved);
        QCOMPARE(Project::fromJson(moved.json(QDir::currentPath()),QDir::currentPath()),moved);
    }
    void scopedMarkersFollowOnlyActualLinks(){
        auto p=fixture();p.insert(p.assets.front().id,{0},Track::External,1);const auto video=p.clips[1].id;
        const auto shared=p.addMarker({30},Track::Video),external=p.addMarker({60},Track::External),original=p.addMarker({90},Track::Original);
        QVERIFY(p.markerApplies(p.marker(shared),Track::Original));QVERIFY(!p.markerApplies(p.marker(shared),Track::External));QVERIFY(!p.markerApplies(p.marker(external),Track::Video));
        const RangeTarget v{RangeScope::Track,Track::Video,{},{}},a{RangeScope::Track,Track::External,{},{}};
        QCOMPARE(p.regions(v),(std::vector<Region>{{{{0},{30}},true},{{{30},{90}},true},{{{90},{120}},true}}));
        QCOMPARE(p.regions(a),(std::vector<Region>{{{{0},{60}},true},{{{60},{120}},true}}));
        QVERIFY_EXCEPTION_THROWN(p.markerSpan({shared,external},0,v),std::runtime_error);
        auto locked=p;locked.tracks[1].locked=true;const auto saved=locked;
        QVERIFY_EXCEPTION_THROWN(locked.addMarker({40},Track::Video),std::runtime_error);QCOMPARE(locked,saved);
        QVERIFY_EXCEPTION_THROWN(locked.moveMarker(shared,{40}),std::runtime_error);QCOMPARE(locked,saved);
        QVERIFY_EXCEPTION_THROWN(locked.removeMarker(shared),std::runtime_error);QCOMPARE(locked,saved);
        History h;h.reset(p);h.apply([&](auto& q){q.toggleLink(video);});QVERIFY(!h.project.markerApplies(h.project.marker(shared),Track::Original));QVERIFY(!h.project.markerApplies(h.project.marker(original),Track::Video));
        QCOMPARE(h.project.regions(v),(std::vector<Region>{{{{0},{30}},true},{{{30},{120}},true}}));QVERIFY(h.undo());QCOMPARE(h.project,p);QVERIFY(h.redo());
        auto roundtrip=h.project;QCOMPARE(Project::fromJson(roundtrip.json(QDir::currentPath()),QDir::currentPath()),roundtrip);
        auto invalid=roundtrip.json(QDir::currentPath());auto markers=invalid["markers"].toArray();auto m=markers[0].toObject();m["track"]=99;markers[0]=m;invalid["markers"]=markers;QVERIFY_EXCEPTION_THROWN(Project::fromJson(invalid,QDir::currentPath()),std::runtime_error);
    }
    void trackOrderKeepsPairsAndStableTargets(){
        auto p=fixture();p.insert(p.assets.front().id,{30},Track::Video,1);
        QCOMPARE(p.trackOrder,(std::vector<Track>{Track(4),Track(3),Track(0),Track(1),Track(2)}));
        p.insert(p.assets.front().id,{45},Track::Video,1);QCOMPARE(p.trackOrder,(std::vector<Track>{Track(6),Track(5),Track(4),Track(3),Track(0),Track(1),Track(2)}));
        p.addMarker({20},Track::Video);p.selectRange({{30},{60}},{RangeScope::Track,Track(4),{},{}});p.saveRange({RangeScope::Track,Track(4),{},{}},"上层范围");p.range.reset();
        History h;h.reset(p);h.apply([](auto& q){q.reorderTrack(Track::Video,0);});
        QCOMPARE(h.project.trackOrder,(std::vector<Track>{Track(0),Track(1),Track(6),Track(5),Track(4),Track(3),Track(2)}));QCOMPARE(h.project.clips,p.clips);QCOMPARE(h.project.markers,p.markers);QCOMPARE(h.project.savedRanges,p.savedRanges);QVERIFY(!h.project.sameRender(p,true));
        const auto reordered=h.project;QVERIFY(h.undo());QCOMPARE(h.project,p);QVERIFY(h.redo());QCOMPARE(h.project,reordered);
        // Dropping before the audio half cannot split a destination pair.
        QCOMPARE(h.project.trackDropRow(Track::External,1),0);
        h.apply([](auto& q){q.reorderTrack(Track::External,1);});QCOMPARE(h.project.trackOrder[0],Track::External);QCOMPARE(h.project.trackOrder[1],Track::Video);QCOMPARE(h.project.trackOrder[2],Track::Original);QVERIFY(h.project.sameRender(reordered));
        QCOMPARE(Project::fromJson(h.project.json(QDir::currentPath()),QDir::currentPath()),h.project);
        auto locked=p;locked.tracks[1].locked=true;QVERIFY_EXCEPTION_THROWN(locked.reorderTrack(Track::Video,0),std::runtime_error);QCOMPARE(locked.trackOrder,p.trackOrder);
        auto bad=p.json(QDir::currentPath());bad["trackOrder"]=QJsonArray{0,1,2,3,4,5,5};QVERIFY_EXCEPTION_THROWN(Project::fromJson(bad,QDir::currentPath()),std::runtime_error);
    }
    void relinkRestoresTrackAdjacency_data(){
        QTest::addColumn<bool>("selectAudio");QTest::addColumn<bool>("audioAbove");
        QTest::newRow("video-audio-below")<<false<<false;QTest::newRow("audio-audio-below")<<true<<false;
        QTest::newRow("video-audio-above")<<false<<true;QTest::newRow("audio-audio-above")<<true<<true;
    }
    void relinkRestoresTrackAdjacency(){
        QFETCH(bool,selectAudio);QFETCH(bool,audioAbove);
        auto p=fixture();const auto video=p.clips.back().id,audio=p.clips.front().id;
        p.insert(p.assets.front().id,{30},Track::Video,1); // An unrelated linked pair must stay together.
        p.addMarker({20},Track::Video);const RangeTarget target{RangeScope::Clip,Track::Video,video,{}};
        p.selectRange({{20},{60}},target);p.saveRange(target);p.tracks[1].gain=.5;
        const auto selected=selectAudio?audio:video;History h;h.reset(p);
        h.apply([&](auto& q){q.toggleLink(selected);});QVERIFY(h.project.clip(audio).link.isNull());QCOMPARE(h.project.trackOrder,p.trackOrder);
        h.apply([&](auto& q){q.reorderTrack(Track::Original,audioAbove?0:int(q.trackOrder.size()));});
        const auto separated=h.project;QVERIFY(separated.trackOrder!=p.trackOrder);
        h.apply([&](auto& q){q.toggleLink(selected);});
        QCOMPARE(h.project.trackOrder,p.trackOrder);QCOMPARE(h.project.tracks,p.tracks);
        QVERIFY(!h.project.clip(video).link.isNull());QCOMPARE(h.project.clip(audio).link,h.project.clip(video).link);
        QCOMPARE(h.project.savedRanges,p.savedRanges);QCOMPARE(h.project.markers,p.markers);QCOMPARE(h.project.range,p.range);
        for(const auto& c:separated.clips){auto expected=c;if(c.id==video||c.id==audio)expected.link=h.project.clip(video).link;QCOMPARE(h.project.clip(c.id),expected);}
        QVERIFY(h.project.sameRender(separated));
        const auto joined=h.project;QCOMPARE(Project::fromJson(joined.json(QDir::currentPath()),QDir::currentPath()).trackOrder,joined.trackOrder);
        QVERIFY(h.undo());QCOMPARE(h.project,separated);QVERIFY(h.redo());QCOMPARE(h.project,joined);
        QVERIFY(h.undo());QVERIFY(h.undo());QCOMPARE(h.project.trackOrder,p.trackOrder);QVERIFY(h.project.clip(audio).link.isNull());
    }
    void relinkLockedTracksIsAtomic(){
        auto p=fixture();const auto id=p.clips.back().id;p.toggleLink(id);p.reorderTrack(Track::Original,3);
        for(int locked:{0,1}){auto q=p;q.tracks[locked].locked=true;const auto before=q;
            QVERIFY_EXCEPTION_THROWN(q.toggleLink(id),std::runtime_error);QCOMPARE(q,before);
            History h;h.reset(q);QVERIFY_EXCEPTION_THROWN(h.apply([&](auto& next){next.toggleLink(id);}),std::runtime_error);QCOMPARE(h.project,before);QVERIFY(!h.undo());
        }
    }
    void relinkPreservesExistingGroupsAndTheirLocks(){
        auto p=fixture();const auto asset=p.assets.front().id;const auto original=p.clips;
        p.insert(asset,{30},Track::Video,-1);const auto secondVideo=p.clips.back().track;
        p.insert(asset,{150},Track::Video,1);p.toggleLink(p.clips.back().id);
        const auto audio=std::find_if(p.clips.begin(),p.clips.end(),[](const auto& c){return c.track==Track::Original&&c.start.value==150;})->id;
        p.insert(asset,{150},secondVideo,-1);const auto id=p.clips.back().id;
        p.reorderTrack(Track::External,1);QCOMPARE(p.trackOrder,(std::vector<Track>{secondVideo,Track::External,Track::Video,Track::Original}));
        auto locked=p;locked.tracks[0].locked=true;const auto before=locked;
        QVERIFY_EXCEPTION_THROWN(locked.toggleLink(id),std::runtime_error);QCOMPARE(locked,before);
        History h;h.reset(locked);QVERIFY_EXCEPTION_THROWN(h.apply([&](auto& q){q.toggleLink(id);}),std::runtime_error);QCOMPARE(h.project,before);QVERIFY(!h.undo());
        h.reset(p);h.apply([&](auto& q){q.toggleLink(id);});
        QCOMPARE(h.project.trackOrder,(std::vector<Track>{secondVideo,Track::Video,Track::Original,Track::External}));
        QCOMPARE(h.project.trackGroup(secondVideo),(std::vector<Track>{secondVideo,Track::Video,Track::Original}));
        QCOMPARE(h.project.clip(id).link,h.project.clip(audio).link);for(const auto& c:original)QCOMPARE(h.project.clip(c.id),c);
        QVERIFY(h.undo());QCOMPARE(h.project,p);
    }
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
        auto p=h.project;p.range.reset();const auto json=p.json(QDir::currentPath());QCOMPARE(json["version"].toInt(),6);QCOMPARE(Project::fromJson(json,QDir::currentPath()),p);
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
    void batchPlacementKeepsAssetReferences(){
        auto p=fixture();p.clips.clear();auto b=p.assets.front();b.id=QUuid::createUuid();p.assets.push_back(b);auto sound=b;sound.id=QUuid::createUuid();sound.streams.erase(sound.streams.begin());p.assets.push_back(sound);const auto* assets=p.assets.data();
        for(const auto& a:p.assets){p.insert(a.id,{a.videoIndex()>=0?p.length().value:60},a.videoIndex()>=0?Track::Video:Track::External,a.audioIndex());QCOMPARE(p.assets.data(),assets);}
        QCOMPARE(p.clips.size(),size_t(5));QCOMPARE(p.length().value,240);p.validate();
    }
    void crossTrackReturn_data(){QTest::addColumn<bool>("fromAudio");QTest::newRow("video")<<false;QTest::newRow("linked-audio")<<true;}
    void crossTrackReturn(){
        QFETCH(bool,fromAudio);auto p=fixture();const auto asset=p.assets.front().id;
        p.insert(asset,{30},Track::Video,1);const auto video=p.clips.back().id,audio=p.clips[p.clips.size()-2].id;
        const auto id=fromAudio?audio:video;const auto original=p;History h;h.reset(p);
        // The destination is intentionally different from the source track.
        const auto target=fromAudio?Track::Original:Track::Video;
        const auto plan=p.planMove(id,{150},target);QCOMPARE(p,original);QCOMPARE(plan.order.size(),size_t(3));
        h.apply([&](auto& q){q.move(id,{150},target);});
        QCOMPARE(h.project.clip(video).track,Track::Video);QCOMPARE(h.project.clip(audio).track,Track::Original);
        for(const auto& expected:plan.clips)QCOMPARE(h.project.clip(expected.id),expected);
        for(auto key:{video,audio}){auto expected=p.clip(key);expected.start={150};expected.track=key==video?Track::Video:Track::Original;QCOMPARE(h.project.clip(key),expected);}
        const auto moved=h.project;QVERIFY(h.undo());QCOMPARE(h.project,p);QVERIFY(h.redo());QCOMPARE(h.project,moved);
        QCOMPARE(Project::fromJson(moved.json(QDir::currentPath()),QDir::currentPath()),moved);
    }
    void automaticPairCleanupReverse(){
        auto p=fixture();const auto video=p.clips.back().id;
        p.insert(p.assets.front().id,{30},Track::Video,1);
        QCOMPARE(p.firstTrack(true),Track::Video);
        const auto before=p;History h;h.reset(p);
        const auto plan=p.planMove(video,{180},Track(4));
        h.apply([&](auto& q){q.move(video,{180},Track(4));});
        QVERIFY(!h.project.hasTrack(Track::Video));QVERIFY(!h.project.hasTrack(Track::Original));
        QCOMPARE(h.project.trackOrder,plan.order);QCOMPARE(h.project.firstTrack(true),Track(4));
        const auto after=h.project;QVERIFY(h.undo());QCOMPARE(h.project,before);QVERIFY(h.redo());QCOMPARE(h.project,after);
        auto reopened=Project::fromJson(after.json(QDir::currentPath()),QDir::currentPath());QCOMPARE(reopened,after);
        reopened.insert(reopened.assets.front().id,{360},reopened.firstTrack(true),1);reopened.validate();
        auto empty=after;empty.clips.clear();empty.removeEmptyTrack(Track::External);empty.validate();
        QVERIFY_EXCEPTION_THROWN(empty.removeEmptyTrack(Track(4)),std::runtime_error);
    }
    void automaticPairCleanupProtection(){
        for(int protection=0;protection<7;++protection){
            auto p=fixture();p.insert(p.assets.front().id,{30},Track::Video,1);const auto id=p.clips.back().id;
            if(protection==0)p.addMarker({10},Track(3));
            if(protection==1)p.addMarker({10},Track(4));
            if(protection==2)p.tracks[3].gain=.5;
            if(protection==3)p.tracks[4].muted=true;
            if(protection==4){p.selectRange({{30},{60}},{RangeScope::Track,Track(3),{},{}});p.saveRange({RangeScope::Track,Track(3),{},{}});}
            if(protection==5){auto extra=p.clip(id);extra.id=QUuid::createUuid();extra.link={};extra.start={180};p.clips.push_back(extra);}
            if(protection==6){p.tracks.push_back({false,false,false,1,true,3});p.trackOrder.push_back(Track(5));}
            p.move(id,{150},Track::Video);QVERIFY(p.hasTrack(Track(3)));QVERIFY(p.hasTrack(Track(4)));p.validate();
        }
    }
    void automaticPairCleanupClipRangeAndReuse(){
        auto p=fixture();p.insert(p.assets.front().id,{30},Track::Video,1);const auto id=p.clips.back().id;
        const RangeTarget target{RangeScope::Clip,Track(4),id,{}};p.selectRange({{30},{60}},target);const auto range=p.saveRange(target);
        p.tracks.emplace_back();p.trackOrder.push_back(Track(5)); // An unrelated empty track must survive.
        p=Project::fromJson(p.json(QDir::currentPath()),QDir::currentPath());
        p.move(id,{150},Track::Video);QVERIFY(!p.hasTrack(Track(3)));QVERIFY(!p.hasTrack(Track(4)));QVERIFY(p.hasTrack(Track(5)));
        QCOMPARE(p.savedRange(range).target.track,Track::Video);p.validate();
        p.insert(p.assets.front().id,{30},Track::Video,1);QCOMPARE(p.tracks.size(),size_t(6));QVERIFY(p.hasTrack(Track(3)));QVERIFY(p.hasTrack(Track(4)));p.validate();
    }
    void crossTrackFailuresAreAtomic(){
        auto p=fixture();p.insert(p.assets.front().id,{30},Track::Video,1);const auto id=p.clips.back().id,audio=p.clips[p.clips.size()-2].id;
        for(int locked:{0,1,3,4}){auto q=p;q.tracks[locked].locked=true;const auto before=q;
            QVERIFY_EXCEPTION_THROWN(q.move(id,{150},Track::Video),std::runtime_error);QCOMPARE(q,before);
        }
        const auto before=p;QVERIFY_EXCEPTION_THROWN(p.move(id,{150},Track::External),std::runtime_error);QCOMPARE(p,before);
        QVERIFY_EXCEPTION_THROWN(p.move(audio,{150},Track::External),std::runtime_error);QCOMPARE(p,before);
        QVERIFY_EXCEPTION_THROWN(p.move(id,{150},Track(99)),std::runtime_error);QCOMPARE(p,before);
        QVERIFY_EXCEPTION_THROWN(p.move(id,{-1},Track::Video),std::runtime_error);QCOMPARE(p,before);
        p.tracks[4].pairedAudio=1;const auto ambiguous=p;
        QVERIFY_EXCEPTION_THROWN(p.move(audio,{150},Track::Original),std::runtime_error);QCOMPARE(p,ambiguous);
    }
    void deleteEmptyTracksKeepsStableIds(){
        auto p=fixture();p.insert(p.assets.front().id,{30},Track::Video,1);const auto id=p.clips.back().id;
        p.tracks[3].muted=true;p.move(id,{150},Track::Video);p.tracks[3].muted=false;p.addMarker({10},Track::Original);
        const auto before=p;History h;h.reset(p);
        QVERIFY(!p.emptyTrackIssue(Track(3)).isEmpty()); // Still paired from the empty V2.
        h.apply([](auto& q){q.removeEmptyTrack(Track(4));});
        QVERIFY(!h.project.hasTrack(Track(4)));QCOMPARE(h.project.clips,p.clips);QCOMPARE(h.project.markers,p.markers);
        h.apply([](auto& q){q.removeEmptyTrack(Track(3));});QCOMPARE(h.project.trackOrder,(std::vector<Track>{Track::Video,Track::Original,Track::External}));
        QCOMPARE(Project::fromJson(h.project.json(QDir::currentPath()),QDir::currentPath()),h.project);
        QVERIFY(h.undo());QVERIFY(h.undo());QCOMPARE(h.project,before);QVERIFY(h.redo());QVERIFY(h.redo());
        auto clean=h.project;clean.insert(clean.assets.front().id,{30},Track::Video,1);QCOMPARE(clean.trackOrder.size(),size_t(5));QCOMPARE(clean.tracks.size(),size_t(5));
        auto bad=h.project;bad.clips.back().track=Track(4);QVERIFY_EXCEPTION_THROWN(bad.validate(),std::runtime_error);
        QVERIFY_EXCEPTION_THROWN(h.project.move(id,{150},Track(4)),std::runtime_error);
    }
    void deleteEmptyTrackProtections(){
        auto p=fixture();p.insert(p.assets.front().id,{30},Track::Video,1);const auto video=p.clips.back().id;
        const auto occupied=p;QVERIFY_EXCEPTION_THROWN(p.removeEmptyTrack(Track(4)),std::runtime_error);QCOMPARE(p,occupied);
        p.tracks[3].muted=true;p.move(video,{150},Track::Video);p.tracks[3].muted=false;
        for(int t:{0,1,3}){const auto before=p;QVERIFY_EXCEPTION_THROWN(p.removeEmptyTrack(Track(t)),std::runtime_error);QCOMPARE(p,before);}
        for(int setting=0;setting<4;++setting){auto q=p;if(setting==0)q.tracks[4].locked=true;else if(setting==1)q.tracks[4].muted=true;else if(setting==2)q.tracks[4].solo=true;else q.tracks[4].gain=.5;
            const auto before=q;QVERIFY_EXCEPTION_THROWN(q.removeEmptyTrack(Track(4)),std::runtime_error);QCOMPARE(q,before);
        }
        auto marked=p;marked.addMarker({20},Track(4));const auto before=marked;QVERIFY_EXCEPTION_THROWN(marked.removeEmptyTrack(Track(4)),std::runtime_error);QCOMPARE(marked,before);
        auto ranged=p;ranged.selectRange({{0},{30}},{RangeScope::Sequence,Track(4),{},{}});ranged.saveRange({RangeScope::Sequence,Track(4),{}, {Track(4),Track::Video}});const auto saved=ranged;
        QVERIFY_EXCEPTION_THROWN(ranged.removeEmptyTrack(Track(4)),std::runtime_error);QCOMPARE(ranged,saved);
    }
    void crossTrackCompanionConflictAndRanges(){
        auto p=fixture();const auto asset=p.assets.front().id;p.insert(asset,{30},Track::Video,-1);const auto bare=p.clips.back().track;
        p.insert(asset,{60},Track::Video,1);const auto id=p.clips.back().id;const auto original=p;
        // A missing companion is created only once, even if the video target conflicts.
        const auto conflict=p.planMove(id,{60},bare);QCOMPARE(conflict.tracks.size(),p.tracks.size()+2);QCOMPARE(p,original);
        auto q=p;q.move(id,{60},bare);QCOMPARE(q.tracks.size(),conflict.tracks.size());QCOMPARE(q.tracks[int(bare)].pairedAudio,-1);
        for(size_t i=p.tracks.size();i<q.tracks.size();++i)QVERIFY(std::any_of(q.clips.begin(),q.clips.end(),[&](const auto& c){return int(c.track)==int(i);}));
        const auto plan=p.planMove(id,{180},bare);QCOMPARE(plan.tracks.size(),p.tracks.size()+1);
        const RangeTarget clipTarget{RangeScope::Clip,p.clip(id).track,id,{}};p.selectRange({{60},{90}},clipTarget);const auto saved=p.saveRange(clipTarget);
        p.addMarker({75},p.clip(id).track);const auto markers=p.markers;const auto trackRange=p.saveRange({RangeScope::Track,p.clip(id).track,{},{}});
        p.move(id,{180},bare);QCOMPARE(p.savedRange(saved).target.track,bare);QCOMPARE(p.savedRange(trackRange).target.track,original.clip(id).track);QCOMPARE(p.markers,markers);
        const auto sound=std::find_if(p.clips.begin(),p.clips.end(),[&](const auto& c){return c.id!=id&&c.link==p.clip(id).link;});QVERIFY(sound!=p.clips.end());QCOMPARE(int(sound->track),p.tracks[int(bare)].pairedAudio);
        p.validate();QCOMPARE(Project::fromJson(p.json(QDir::currentPath()),QDir::currentPath()).savedRanges,p.savedRanges);
    }
    void unlinkedAndAudioOnlyCrossTrack(){
        auto p=fixture();p.insert(p.assets.front().id,{30},Track::Video,1);const auto video=p.clips.back().id,audio=p.clips[p.clips.size()-2].id;
        p.toggleLink(video);const auto unchanged=p.clip(video);p.move(audio,{30},Track::External);QCOMPARE(p.clip(video),unchanged);QCOMPARE(p.clip(audio).track,Track::External);
        auto pure=p.assets.front();pure.id=QUuid::createUuid();pure.streams.erase(pure.streams.begin());p.assets.push_back(pure);p.insert(pure.id,{180},Track::Original,1);
        const auto id=p.clips.back().id;p.move(id,{180},Track::External);QCOMPARE(p.clip(id).track,Track::External);QCOMPARE(p.clip(id).start.value,180);
    }
    void automaticTracks(){
        auto p=fixture();p.assets.front().duration={timebase*12};for(auto& c:p.clips)c.duration={360};History h;h.reset(p);const auto a=p.assets.front().id;
        const auto plan=p.planInsert(a,{90},Track::Video,1);QCOMPARE(plan.tracks.size(),size_t(5));QCOMPARE(p.tracks.size(),size_t(3));
        h.apply([&](auto& q){q.insert(a,{90},Track::Video,1);});QCOMPARE(h.project.tracks.size(),size_t(5));QCOMPARE(h.project.clips.size(),size_t(4));
        for(const auto& c:p.clips)QCOMPARE(h.project.clip(c.id),c);
        for(size_t i=2;i<4;++i){const auto& c=h.project.clips[i];QCOMPARE(c.start.value,90);QCOMPARE(c.end().value,450);QVERIFY(int(c.track)>=3);QVERIFY(!c.link.isNull());}
        const auto inserted=h.project;QVERIFY(h.undo());QCOMPARE(h.project,p);QVERIFY(h.redo());QCOMPARE(h.project,inserted);
        QCOMPARE(Project::fromJson(inserted.json(QDir::currentPath()),QDir::currentPath()),inserted);
        p.insert(a,{360},Track::Video,1);QCOMPARE(p.tracks.size(),size_t(3));const auto moving=p.clips.back().id;h.reset(p);
        h.apply([&](auto& q){q.move(moving,{90});});QCOMPARE(h.project.tracks.size(),size_t(5));QCOMPARE(h.project.clip(moving).start.value,90);QVERIFY(h.undo());QCOMPARE(h.project,p);
        for(int t:{0,1}){auto locked=p;locked.tracks[t].locked=true;const auto before=locked;QVERIFY_EXCEPTION_THROWN(locked.insert(a,{90},Track::Video,1),std::runtime_error);QVERIFY_EXCEPTION_THROWN(locked.move(moving,{90}),std::runtime_error);QCOMPARE(locked,before);}
        auto invalid=inserted.json(QDir::currentPath());auto tracks=invalid["tracks"].toArray();auto state=tracks[0].toObject();state["pairedAudio"]=99;tracks[0]=state;invalid["tracks"]=tracks;QVERIFY_EXCEPTION_THROWN(Project::fromJson(invalid,QDir::currentPath()),std::runtime_error);
    }
    void serialization(){try { auto p=fixture();QTemporaryDir dir(QDir::current().filePath(".deps/prototype/model-XXXXXX"));QVERIFY(dir.isValid());const auto path=dir.filePath("工程.json");
        p.range=Range{{0},{1}};p.save(path);auto q=Project::load(path);QCOMPARE(q.json(dir.path()),p.json(dir.path()));
        for(int version : {1,2,3,4,7}){auto unsupported=p.json(dir.path());unsupported["version"]=version;QVERIFY_EXCEPTION_THROWN(Project::fromJson(unsupported,dir.path()),std::runtime_error);}
        auto invalid=p.json(dir.path());invalid["version"]=7;QVERIFY_EXCEPTION_THROWN(Project::fromJson(invalid,dir.path()),std::runtime_error);
        auto cc=invalid["clips"].toArray();auto c=cc[0].toObject();c["duration"]=0.5;cc[0]=c;invalid["version"]=6;invalid["clips"]=cc;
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
        h.apply([&](auto& p){p.insert(a.id,{31},Track::External,2);});QCOMPARE(h.project.tracks.size(),size_t(4));QVERIFY(!h.project.tracks.back().video);QCOMPARE(h.project.clips.back().start.value,31);QVERIFY(h.undo());
        QVERIFY(h.undo());QCOMPARE(h.project.clips,original);
        h.project.tracks[2].locked=true;QVERIFY_EXCEPTION_THROWN(h.apply([&](auto& p){p.insert(a.id,{30},Track::External,2);}),std::runtime_error);h.project.tracks[2].locked=false;
        QVERIFY_EXCEPTION_THROWN(h.apply([&](auto& p){p.insert(a.id,{30},Track::External,-1);}),std::runtime_error);
        QVERIFY_EXCEPTION_THROWN(h.apply([&](auto& p){p.insert(a.id,{30},Track(3),2);}),std::runtime_error);
    }
};
QTEST_GUILESS_MAIN(ModelTests)
#include "ModelTests.moc"
