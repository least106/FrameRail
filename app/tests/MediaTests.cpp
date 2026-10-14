#include "engine/Graph.h"
#include "engine/Preview.h"
#include "media/Probe.h"
#include <QApplication>
#include <QDir>
#include <QFile>
#include <QJsonArray>
#include <QJsonDocument>
#include <QProcess>
#include <QElapsedTimer>
#include <QThread>
#include <algorithm>
#include <cmath>
#include <cstdio>

using namespace cut;
namespace {
Asset probe(const QString& path)
{
    QProcess p;p.start(mediaTool("ffprobe"),{"-v","error","-show_streams","-show_format","-of","json",path});
    require(p.waitForFinished(15000)&&p.exitCode()==0,"测试 ffprobe 失败："+QString::fromUtf8(p.readAllStandardError()));
    return parseProbe(p.readAllStandardOutput(),path);
}
QImage frame(Graph& graph,int position)
{
    require(graph.root->seek(position)==0,"测试 seek 失败。");
    auto f=std::unique_ptr<Mlt::Frame>(graph.root->get_frame());require(f&&f->is_valid(),"未读取到视频帧。");
    auto format=mlt_image_rgb;int w=graph.profile.width(),h=graph.profile.height();
    const auto* data=f->get_image(format,w,h);require(data&&format==mlt_image_rgb,"测试图像格式无效。");
    return QImage(data,w,h,w*3,QImage::Format_RGB888).copy();
}
std::vector<float> audio(Graph& graph,int position)
{
    graph.root->seek(position);auto f=std::unique_ptr<Mlt::Frame>(graph.root->get_frame());require(f&&f->is_valid(),"未读取到音频帧。");
    auto format=mlt_audio_f32le;int rate=48000,channels=2,samples=1600;
    const auto* data=static_cast<float*>(f->get_audio(format,rate,channels,samples));
    require(data&&format==mlt_audio_f32le&&channels==2&&rate==48000&&samples==1600,"音频样本布局/数量错误。");
    return {data,data+samples*channels};
}
double rms(const std::vector<float>& data){double v=0;for(auto x:data)v+=x*x;return std::sqrt(v/data.size());}
void pass(const char* text){std::printf("PASS: %s\n",text);std::fflush(stdout);}
Project sequence(const QDir& dir,const QStringList& names)
{
    Project p;int at=0;
    for(const auto& name:names){auto a=probe(dir.filePath(name));p.assets.push_back(a);if(a.videoIndex()>=0){p.insert(a.id,{at},Track::Video,a.audioIndex());at=p.length().value;}else p.insert(a.id,{60},std::nullopt,a.audioIndex());}
    p.validate();return p;
}
PreviewFrame awaitFrame(Preview& preview,int position,int timeout=15000)
{
    QElapsedTimer clock;clock.start();
    while(clock.elapsed()<timeout){auto f=preview.latest();require(f.error.isEmpty(),f.error);if(!f.image.isNull()&&f.position==position)return f;QCoreApplication::processEvents();QThread::msleep(5);}
    require(false,"预览等待指定帧超时。");return {};
}
}
int main(int argc,char** argv)
{
    QApplication app(argc,argv);
    try {
        Runtime runtime;require(argc>=2,"缺少媒体测试目录。");const QDir dir(QString::fromLocal8Bit(argv[1]));
        auto p=sequence(dir,{"s1.mkv","s2.mkv","s3.wav"});require(p.length().value==240,"双片段时长不正确。");
        auto base=projectGraph(p);auto left=frame(*base,119),right=frame(*base,120);
        require(left.pixelColor(30,30).red()>200&&right.pixelColor(30,30).blue()>200,"跨切点来源不正确。");
        auto sourceA=sourceGraph(p.assets[0].path),sourceB=sourceGraph(p.assets[1].path);
        require(left==frame(*sourceA,119)&&right==frame(*sourceB,0),"切点没有对应源素材最后/第一帧。");
        require(left!=frame(*base,118)&&right!=frame(*base,121),"合成样本缺少用于检查重复帧的动态内容。");
        pass("timeline cut 119/120 and 240-frame duration");
        {
            auto multi=probe(dir.filePath("多音流 44k.mkv"));
            require(multi.streams.size()==3&&multi.streams[2].sampleRate==44100&&multi.streams[2].language=="zho","多音流元数据错误。");
            Project selected;selected.assets.push_back(multi);selected.insert(multi.id,{0},Track::Video,2);
            auto selectedGraph=projectGraph(selected);auto signal=audio(*selectedGraph,15);
            int crossings=0;for(size_t i=2;i<signal.size();i+=2)if(signal[i-2]<=0&&signal[i]>0)++crossings;
            require(crossings>=32&&crossings<=34,"选择第二音频流/44.1k 重采样错误，应为 990 Hz。");
            Project audioOnly;audioOnly.assets.push_back(multi);audioOnly.insert(multi.id,{30},std::nullopt,2);auto audioOnlyGraph=projectGraph(audioOnly);
            require(audioOnly.clips.size()==1&&rms(audio(*audioOnlyGraph,29))<1e-8,"仅音频插入改变了目标起点外的内容。");
            auto isolated=audio(*audioOnlyGraph,45);int isolatedCrossings=0;for(size_t i=2;i<isolated.size();i+=2)if(isolated[i-2]<=0&&isolated[i]>0)++isolatedCrossings;
            require(isolatedCrossings>=32&&isolatedCrossings<=34,"仅音频放置没有使用第二音频流。");
            auto noAudio=sequence(dir,{"silent-video.mkv"});auto noAudioGraph=projectGraph(noAudio);
            require(noAudio.clips.size()==1&&rms(audio(*noAudioGraph,0))<1e-8,"无音轨素材没有产生静音。");
            pass("Unicode paths, selected second audio stream, 44.1k resampling and video-only input");
        }
        {
            Project layers;layers.assets={p.assets[0],p.assets[1]};layers.insert(layers.assets[0].id,{0},Track::Video,1);layers.insert(layers.assets[1].id,{30},Track::Video,1);
            const auto upper=layers.clips.back().id;layers.trim(upper,{30},{90});layers.validate();auto graph=projectGraph(layers);
            for(int at:{0,29,30,59,89,90,119}){auto actual=frame(*graph,at);auto expected=at>=30&&at<90?frame(*sourceB,at-30):frame(*sourceA,at);require(actual==expected,QString("自动增轨画面层次或空隙回落错误：%1").arg(at));}
            auto lower=layers,top=layers;for(size_t t=0;t<layers.tracks.size();++t)if(!layers.tracks[t].video){lower.tracks[t].muted=t!=1;top.tracks[t].muted=t==1;}
            auto all=projectGraph(layers),bottom=projectGraph(lower),upperAudio=projectGraph(top);const auto sum=audio(*all,60),a=audio(*bottom,60),b=audio(*upperAudio,60);
            double error=0;for(size_t i=0;i<sum.size();++i)error=std::max(error,std::abs(double(sum[i]-a[i]-b[i])));require(error<.0001&&rms(a)>.01&&rms(b)>.01,"新增音轨未正确混音。");
            layers.insert(layers.assets[0].id,{45},Track::Video,1);layers.trim(layers.clips.back().id,{45},{60});auto three=projectGraph(layers);
            for(int at:{29,30,44,45,59,60,89,90}){auto expected=at>=45&&at<60?frame(*sourceA,at-45):at>=30&&at<90?frame(*sourceB,at-30):frame(*sourceA,at);require(frame(*three,at)==expected,QString("三层画面覆盖顺序错误：%1").arg(at));}
            auto reordered=layers;reordered.reorderTrack(Track::Video,0);auto reorderedGraph=projectGraph(reordered);
            for(int at:{0,29,30,45,59,60,89,90,119})require(frame(*reorderedGraph,at)==frame(*sourceA,at),"轨道重排未改变视频叠放顺序。");
            const auto beforeAudio=audio(*three,50),afterAudio=audio(*reorderedGraph,50);double reorderError=0;for(size_t i=0;i<beforeAudio.size();++i)reorderError=std::max(reorderError,std::abs(double(beforeAudio[i]-afterAudio[i])));require(reorderError<.0001,"轨道重排改变了音频混音。");
            reordered.save(dir.filePath("reordered-project.json"));pass("track reorder: top video changes, mixed audio unchanged, persisted export fixture");
            layers.selectRange({{30},{40}},{RangeScope::Track,layers.clip(upper).track,{},{}});layers.effect({RangeScope::Track,layers.clip(upper).track,{},{}},EffectKind::Crop,.1,.1);auto effect=projectGraph(layers);require(frame(*effect,30).pixelColor(30,30).blue()<8&&frame(*effect,40)==frame(*sourceB,10),"新增视频轨效果类型或边界错误。");layers.range.reset();
            layers.save(dir.filePath("layered-project.json"));pass("automatic tracks: upper video, lower recovery, linked audio sum and persisted export fixture");
        }
        {
            auto withoutExternal=sequence(dir,{"s1.mkv","s2.mkv"});
            require(withoutExternal.trackOrder.size()==2&&!withoutExternal.hasTrack(Track::External),"视频放置不应预建外加音轨。");
            auto legacy=withoutExternal;legacy.trackOrder.push_back(Track::External);
            auto sparse=projectGraph(withoutExternal),withEmpty=projectGraph(legacy);
            for(int at:{0,60,119,120,180,239}){
                require(frame(*sparse,at)==frame(*withEmpty,at),"移除默认空音轨改变了画面。");
                const auto a=audio(*sparse,at),b=audio(*withEmpty,at);double error=0;
                for(size_t i=0;i<a.size();++i)error=std::max(error,std::abs(double(a[i]-b[i])));
                require(error<.0001&&rms(a)>.001,"无 A2 工程的原音频缺失或变化。");
            }
            withoutExternal.save(dir.filePath("without-a2-project.json"));
            pass("two-track project matches existing empty-A2 picture and PCM; no automatic track creation");
        }
        for(bool reverse:{false,true}){
            Project returned;returned.assets={p.assets[0]};returned.insert(returned.assets[0].id,{0},Track::Video,1);
            const auto original=returned.clips.back().id;returned.insert(returned.assets[0].id,{0},Track::Video,1);
            const auto added=returned.clips.back().id,moving=reverse?original:added;const auto addedVideo=returned.clip(added).track;const auto addedAudio=Track(returned.tracks[int(addedVideo)].pairedAudio);returned.remove(reverse?added:original);
            returned.range=Range{{30},{60}};returned.effect(returned.clip(moving).track,moving,EffectKind::Crop,.1,.1);returned.range.reset();
            for(auto& c:returned.clips)if(!returned.isVideo(c.track))c.gain=.5;
            auto before=projectGraph(returned);returned.move(moving,{0},reverse?addedVideo:Track::Video);require(!returned.hasTrack(reverse?Track::Video:addedVideo)&&!returned.hasTrack(reverse?Track::Original:addedAudio),"拖回未自动清理空轨。");
            auto after=projectGraph(returned);
            for(int at:{0,29,30,59,60,119}){
                require(frame(*before,at)==frame(*after,at),QString("跨轨拖回改变源帧或效果边界：%1").arg(at));
                const auto a=audio(*before,at),b=audio(*after,at);double error=0;for(size_t i=0;i<a.size();++i)error=std::max(error,std::abs(double(a[i]-b[i])));
                require(error<.0001&&rms(b)>.001,QString("跨轨拖回音频不同步或缺失：%1").arg(at));
            }
            returned.save(dir.filePath(reverse?"cross-track-reverse.json":"cross-track-returned.json"));pass("cross-track return and empty-track removal: identical frames/effects and PCM within 1e-4");
        }
        p.range=Range{{90},{150}};p.effect(Track::Video,std::nullopt,EffectKind::Crop,.1,.1);
        auto cropped=projectGraph(p);
        for(int at:{89,150,239})require(frame(*base,at)==frame(*cropped,at),"范围外视频受到影响。");
        for(int at:{90,119,120,149}){auto image=frame(*cropped,at);auto border=image.pixelColor(30,30);require(border.red()<8&&border.green()<8&&border.blue()<8,"范围裁剪未按边界生效。");}
        pass("crop boundaries [90,150), both sides of cut, outside pixels identical");
        auto half=projectGraph(p,true);auto halfFrame=frame(*half,120);require(halfFrame.size()==QSize(960,540)&&halfFrame.pixelColor(15,15).blue()<8,"半尺寸预览的范围裁剪不一致。");
        pass("half preview geometry");
        auto single=sequence(dir,{"s1.mkv","s2.mkv","s3.wav"});single.range=Range{{0},{1}};single.effect(Track::Video,std::nullopt,EffectKind::Crop,.1,.1);
        auto singleGraph=projectGraph(single);require(frame(*singleGraph,0).pixelColor(30,30).red()<8,"首帧范围效果未生效。");
        for(int at:{1,30,119,120})require(frame(*singleGraph,at)==frame(*base,at),"首帧单帧效果越界。");
        single.range=Range{{120},{121}};single.effect(Track::Video,std::nullopt,EffectKind::Crop,.1,.1);auto secondSingle=projectGraph(single);
        require(frame(*secondSingle,120).pixelColor(30,30).blue()<8&&frame(*secondSingle,121)==frame(*base,121),"第二素材首帧效果越界。");
        pass("single-frame effects at source frame zero do not leak");
        auto zoom=p;for(auto& c:zoom.clips)c.effects.clear();zoom.effect(Track::Video,std::nullopt,EffectKind::Zoom,1,1.5);
        auto zoomed=projectGraph(zoom);require(frame(*base,89)==frame(*zoomed,89)&&frame(*base,150)==frame(*zoomed,150),"缩放越界。");require(frame(*base,149)!=frame(*zoomed,149),"缩放没有改变范围内画面。");
        pass("zoom keyframes and range protection");
        auto original=p;original.tracks[2].muted=true;auto a1=projectGraph(original);
        auto external=p;external.tracks[1].muted=true;auto a2=projectGraph(external);
        const auto total=audio(*base,100),one=audio(*a1,100),two=audio(*a2,100);
        require(rms(one)>.01&&rms(two)>.01,"混音缺少活动轨道。");
        double error=0;for(size_t i=0;i<total.size();++i)error=std::max(error,std::abs(double(total[i]-one[i]-two[i])));
        require(error<.0001,"混音并非线性相加。");pass("A1+A2 PCM mixing within 1e-4 amplitude");
        auto fade=p;fade.effect(Track::External,std::nullopt,EffectKind::Volume,0,1);auto faded=projectGraph(fade);
        for(int at:{89,150}){auto expect=audio(*base,at);auto actual=audio(*faded,at);double diff=0;for(size_t i=0;i<actual.size();++i)diff=std::max(diff,std::abs(double(actual[i]-expect[i])));require(diff<.0001,"范围外音量被改变。");}
        auto fadeOnly=fade;fadeOnly.tracks[1].muted=true;auto fadeOnlyGraph=projectGraph(fadeOnly);auto fadeSignal=audio(*fadeOnlyGraph,90);
        auto freshOriginal=projectGraph(original);auto freshFade=projectGraph(fade);
        auto startFade=audio(*freshFade,90),startOriginal=audio(*freshOriginal,90);double fadeError=0;for(size_t i=0;i<startFade.size();++i)fadeError=std::max(fadeError,std::abs(double(startFade[i]-startOriginal[i])));std::printf("fade max error %.9f RMS %.9f original %.9f external %.9f\n",fadeError,rms(startFade),rms(startOriginal),rms(fadeSignal));require(fadeError<.0001&&rms(fadeSignal)<1e-8,"淡入起点并非静音。");
        pass("volume range protection and exact silence at fade start");
        {
            auto clean=sequence(dir,{"s1.mkv","s2.mkv","s3.wav"});auto old=clean;old.range=Range{{30},{90}};old.effect(Track::Video,{},EffectKind::Zoom,1,1.6);
            auto replaced=old;replaced.range=Range{{60},{120}};replaced.effect(Track::Video,{},EffectKind::Zoom,1.8,1.2);
            auto onlyNew=clean;onlyNew.range=Range{{60},{120}};onlyNew.effect(Track::Video,{},EffectKind::Zoom,1.8,1.2);
            auto beforeGraph=projectGraph(old),newGraph=projectGraph(onlyNew),changedGraph=projectGraph(replaced),cleanGraph=projectGraph(clean);
            for(int at:{29,30,59,60,89,90,119,120}){
                const auto expected=frame(at<30||at>=120?*cleanGraph:at<60?*beforeGraph:*newGraph,at),actual=frame(*changedGraph,at);
                if(expected!=actual){double sum=0;int maximum=0,changed=0;for(int y=0;y<actual.height();++y)for(int x=0;x<actual.width()*3;++x){const int d=std::abs(int(expected.constScanLine(y)[x])-actual.constScanLine(y)[x]);sum+=d*d;maximum=std::max(maximum,d);changed+=d!=0;}std::printf("overlap frame %d: max=%d changed=%d RMSE=%.8f\n",at,maximum,changed,std::sqrt(sum/(actual.width()*actual.height()*3.0)));}
                require(expected==actual,"局部替换缩放改变了范围外像素或交集使用错误效果。");
            }
            old.range=Range{{0},{10}};old.effect(Track::Video,{},EffectKind::Zoom,1.2,1.4);auto first=projectGraph(old);
            auto singleRemainder=old;singleRemainder.range=Range{{1},{10}};singleRemainder.effect(Track::Video,{},EffectKind::Zoom,1.8,1.8);auto splitFx=projectGraph(singleRemainder);
            require(frame(*first,0)==frame(*splitFx,0),"效果拆分后源首帧残留范围变化。");require(frame(*first,10)==frame(*splitFx,10),"效果拆分后单帧范围越界。");
            auto soundOld=clean;soundOld.range=Range{{30},{90}};soundOld.effect(Track::Original,{},EffectKind::Volume,.2,.9);soundOld.effect(Track::External,{},EffectKind::Volume,.2,.9);
            auto soundReplaced=soundOld;soundReplaced.range=Range{{60},{120}};const RangeTarget both{RangeScope::Sequence,Track::Original,{}, {Track::Original,Track::External}};soundReplaced.effect(both,EffectKind::Volume,.7,.3);
            auto soundNew=clean;soundNew.range=Range{{60},{120}};soundNew.effect(both,EffectKind::Volume,.7,.3);
            for(int at:{29,30,59,60,89,90,119,120}){auto expectedGraph=projectGraph(at<30||at>=120?clean:at<60?soundOld:soundNew),actualGraph=projectGraph(soundReplaced);const auto a=audio(*expectedGraph,at),b=audio(*actualGraph,at);double diff=0;for(size_t i=0;i<a.size();++i)diff=std::max(diff,std::abs(double(a[i]-b[i])));require(diff<.0001,"局部替换音量曲线改变了范围外声音。");}
            auto gap=clean;for(auto& c:gap.clips)if(c.start.value==120)c.start={150};gap.tracks[2].muted=true;auto gapBase=projectGraph(gap);
            gap.range=Range{{30},{240}};gap.effect(Track::Original,{},EffectKind::Volume,.2,1);gap.effect(Track::Video,{},EffectKind::Zoom,1,1.4);auto gapGraph=projectGraph(gap);
            const double expectedGain=.2+.8*120/209.0;require(std::abs(rms(audio(*gapGraph,150))/rms(audio(*gapBase,150))-expectedGain)<.001,"跨空隙曲线错误压缩了空白时间。");
            require(frame(*gapGraph,135).pixelColor(100,100)==QColor(Qt::black)&&rms(audio(*gapGraph,135))<1e-8,"节目空隙不是正常黑场/静音。");
            gap.tracks[2].muted=false;gap.range=Range{{90},{180}};gap.saveRange({RangeScope::Track,Track::Video,{}},"跨空隙节目范围");
            // Match consumer order: read-ahead PCM, video render, then AAC's
            // float PCM request. A black generator must retain conversion too.
            auto continuous=projectGraph(gap);
            for(int at=90;at<180;++at){continuous->root->seek(at);auto f=std::unique_ptr<Mlt::Frame>(continuous->root->get_frame());
                auto format=mlt_audio_s16;int rate=48000,channels=2,samples=1600;require(f->get_audio(format,rate,channels,samples)&&format==mlt_audio_s16,"预读 PCM 格式错误。");
                auto pixels=mlt_image_yuv422;int w=1920,h=1080;require(f->get_image(pixels,w,h)!=nullptr,"连续空隙视频渲染失败。");
                format=mlt_audio_f32le;const auto* data=static_cast<float*>(f->get_audio(format,rate,channels,samples));
                require(data&&format==mlt_audio_f32le&&samples==1600&&channels==2,QString("视频渲染后丢失 PCM 格式转换，第 %1 帧。").arg(at));
                require(std::all_of(data,data+samples*channels,[](float v){return std::isfinite(v)&&std::abs(v)<1;}),"连续空隙 PCM 含无效样本。");
            }
            QDir().mkpath(dir.filePath("ranges"));gap.save(dir.filePath("ranges/gap-project.json"));replaced.save(dir.filePath("ranges/overlap-project.json"));soundReplaced.save(dir.filePath("ranges/audio-overlap-project.json"));
            pass("overlap replacement: exact RGB outside/intersection, PCM curves, single-frame remainder, gap time retained");
        }

        auto solo=p;solo.tracks[2].solo=true;auto soloGraph=projectGraph(solo);require(std::abs(rms(audio(*soloGraph,100))-rms(two))<.0001,"独奏选择错误。");
        solo.tracks[2].muted=true;auto silent=projectGraph(solo);require(rms(audio(*silent,100))<1e-8,"静音未优先于独奏。");pass("solo and mute precedence");
        p.save(dir.filePath("test-project.json"));auto restored=Project::load(dir.filePath("test-project.json"));auto loaded=projectGraph(restored);require(frame(*cropped,120)==frame(*loaded,120),"工程恢复后画面变化。");
        pass("project save/load render identity");
        auto end=std::find_if(p.clips.begin(),p.clips.end(),[](const auto& c){return c.track==Track::Video;});const auto id=end->id;
        auto edited=p;edited.split(id,{60});edited.validate();auto splitGraph=projectGraph(edited);require(frame(*cropped,90)==frame(*splitGraph,90),"分割后效果归属变化。");
        edited.remove(id);edited.validate();auto deleted=projectGraph(edited);require(frame(*deleted,30).pixelColor(30,30).red()<8,"普通删除未保留黑帧空隙。");pass("split source anchors and deletion gap");
        {
            // Compare PCM delivered by the actual SDL consumer after warm
            // resume, backward/forward seek and live mix changes.
            auto checkPlayback=[&](const Project& project){
                Preview preview(true);auto factory=[project]{return projectGraph(project,true);};preview.setGraph(factory,0,false);awaitFrame(preview,0);
                auto reference=projectGraph(project,true);std::vector<std::vector<float>> expected;
                for(int f=0;f<project.length().value;++f)expected.push_back(audio(*reference,f));
                for(int at:{0,3,90,30,120,60}){
                    preview.transport(at,true);const auto f=awaitFrame(preview,at);require(f.audio.size()==expected[at].size(),"播放回调缺少 PCM。");
                    double error=0;for(size_t i=0;i<f.audio.size();++i)error=std::max(error,std::abs(double(f.audio[i]-expected[at][i])));
                    std::printf("resume PCM frame %d max %.9f\n",at,error);require(error<.001,"恢复/定位后的声音与线性播放不一致。");
                    preview.transport(at,false);awaitFrame(preview,at);
                }
                auto muted=project;muted.tracks[1].muted=muted.tracks[2].muted=true;
                preview.updateAudio(muted,[muted]{return projectGraph(muted,true);},90,true);auto silence=awaitFrame(preview,90);require(rms(silence.audio)<1e-8,"动态静音后还在播放旧声音。");
                preview.updateAudio(project,factory,90,true);auto restored=awaitFrame(preview,90);require(rms(restored.audio)>.001,"取消静音后没有恢复声音。");
                auto controls=project;controls.tracks[2].solo=true;controls.tracks[2].gain=.4;
                for(auto& c:controls.clips)if(c.track==Track::External)c.gain=.5;
                preview.updateAudio(controls,[controls]{return projectGraph(controls,true);},90,true);auto adjusted=awaitFrame(preview,90);
                auto fresh=projectGraph(controls,true);auto target=audio(*fresh,90);double controlError=0;
                for(size_t i=0;i<target.size();++i)controlError=std::max(controlError,std::abs(double(target[i]-adjusted.audio[i])));
                require(controlError<.001,"动态独奏/轨道与片段增益不同于新图。");
                require(preview.graphBuildCount()==1,"播放或音频参数更新重建了媒体图。");
            };
            checkPlayback(p);
            if(QFileInfo::exists(dir.filePath("real-a.mkv")))checkPlayback(sequence(dir,{"real-a.mkv","real-b.mkv","real-audio.wav"}));
            pass("SDL delivered PCM after resume, seek and dynamic mute; one retained graph");
        }
        QJsonArray latency;
        {Preview preview;preview.setGraph([p]{return projectGraph(p,true);},0,false);auto first=awaitFrame(preview,0);latency.append(first.requestMs);
            for(int at:{119,120,89,150,30,200}){preview.transport(at,false);latency.append(awaitFrame(preview,at).requestMs);}
            for(int i=0;i<100;++i)preview.transport(i,false);preview.transport(180,false);awaitFrame(preview,180);
            preview.setGraph([edited]{return projectGraph(edited,true);},30,true);awaitFrame(preview,30);preview.shutdown();
        }pass("seek latest request, active graph replacement and shutdown");
        QJsonObject report{{"syntheticPassed",true},{"seekMilliseconds",latency},{"pcmMixMaxError",error},{"profile","1920x1080 30/1 BT709 SDR 8-bit 48000 stereo"}};
        if(QFileInfo::exists(dir.filePath("real-a.mkv"))){auto real=sequence(dir,{"real-a.mkv","real-b.mkv","real-audio.wav"});real.range=Range{{30},{90}};real.effect(Track::Video,std::nullopt,EffectKind::Zoom,1,1.2);real.effect(Track::External,std::nullopt,EffectKind::Volume,.2,.8);real.save(dir.filePath("real-project.json"));
            auto graph=projectGraph(real,true);const int cut=real.clips[0].duration.value;auto f=frame(*graph,cut);require(!f.isNull(),"真实样本无法跨切点渲染。");
            report["realCutFrame"]=cut;report["realLengthFrames"]=real.length().value;report["realSampleRms"]=rms(audio(*graph,cut));pass("real copied sample timeline + effects + audio");
        }
        QFile result(dir.filePath("media-results.json"));require(result.open(QIODevice::WriteOnly),"无法写入媒体测试记录。");result.write(QJsonDocument(report).toJson());return 0;
    }catch(const std::exception& e){std::fprintf(stderr,"FAIL: %s\n",e.what());return 1;}
}
