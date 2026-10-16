#include "engine/Export.h"
#include "engine/ExportContainer.h"
#include "engine/Graph.h"
#include "engine/Validation.h"
#include "media/Probe.h"
#include <QApplication>
#include <QDir>
#include <QFileInfo>
#include <QJsonDocument>
#include <QJsonArray>
#include <optional>
#include <QSaveFile>
#include <cstdio>
using namespace cut;
namespace {
void saveJson(const QString& path,const QJsonObject& value) {
    QSaveFile file(path);const auto bytes=QJsonDocument(value).toJson();
    require(file.open(QIODevice::WriteOnly)&&file.write(bytes)==bytes.size()&&file.commit(),"写入基线记录失败："+path);
}
Project withGap(Project project) {
    const auto video=std::find_if(project.clips.begin(),project.clips.end(),[&](const auto& clip){return project.isVideo(clip.track);});
    require(video!=project.clips.end(),"需要视频片段。");project.split(video->id,{240});
    const auto right=std::find_if(project.clips.begin(),project.clips.end(),[&](const auto& clip){return project.isVideo(clip.track)&&clip.start.value==240;});
    require(right!=project.clips.end(),"分割失败。");project.move(right->id,{270});return project;
}
}
int main(int argc,char** argv)
{
    QApplication app(argc,argv);
    try {
        Runtime runtime;const auto args=app.arguments();
        if(args.value(1)=="--render")return renderProject(args);
        if(args.size()==4&&args[1]=="prepare") {
            const auto directory=QFileInfo(args[3]).absoluteFilePath();require(QDir().mkpath(directory),"基线目录不可写。");
            require(!QFileInfo::exists(directory+"/manifest.json"),"基线目录已使用，请创建新目录。");
            const auto probe=runValidationProcess(mediaTool("ffprobe"),{"-v","error","-show_streams","-show_format","-of","json",args[2]},15000);
            Project direct;const auto asset=parseProbe(probe,args[2]);direct.assets.push_back(asset);
            const auto clip=direct.insert(asset.id,{0},Track::Video,asset.audioIndex());
            require(direct.length().value>=900,"需要至少 30 秒素材。");
            auto shortDirect=direct;shortDirect.trim(clip,{0},{900});
            direct.save(directory+"/full-direct.json");withGap(direct).save(directory+"/full-gap.json");
            shortDirect.save(directory+"/short-direct.json");withGap(shortDirect).save(directory+"/short-gap.json");
            saveJson(directory+"/manifest.json",{{"sourceProbe",QJsonDocument::fromJson(probe).object()},
                {"reconstruction","Original project unavailable. User confirmed source and approximately 8-9 second gap; reconstructed linked split at frame 240, move right pair to 270 (one second gap). This is not the exact historical edit."},
                {"shortSourceFrames",900},{"gapStart",240},{"gapFrames",30},
                {"codec","libx264"},{"cacheCondition","Uncontrolled OS cache; sequential short direct, short gap, full direct, full gap. No cache flush or affinity changes."}});
            return 0;
        }
        if(args.size()==5&&args[1]=="prepare-mp4") {
            const auto directory=QFileInfo(args[4]).absoluteFilePath();
            require(!QFileInfo::exists(directory+"/manifest.json"),"MP4 验收目录已使用。");
            require(QDir().mkpath(directory),"MP4 验收目录不可写。");
            const auto probe=runValidationProcess(mediaTool("ffprobe"),{"-v","error","-show_streams","-show_format","-of","json",args[2]},15000);
            const auto musicProbe=runValidationProcess(mediaTool("ffprobe"),{"-v","error","-show_streams","-show_format","-of","json",args[3]},15000);
            Project direct;const auto source=parseProbe(probe,args[2]);require(source.audioIndex()>=0,"MP4 验收源素材缺少原声。");direct.assets.push_back(source);
            const auto video=direct.insert(source.id,{0},Track::Video,source.audioIndex());
            require(direct.length().value>=9900,"MP4 短片需要源素材 300–330 秒。");
            withGap(direct).save(directory+"/full-gap.json");
            auto shortProject=direct;shortProject.trim(video,{9000},{9900});shortProject.move(video,{0});shortProject=withGap(shortProject);
            const auto music=parseProbe(musicProbe,args[3]);require(music.audioIndex()>=0,"外部混音素材缺少音频。");shortProject.assets.push_back(music);
            const auto audio=shortProject.insert(music.id,{75},std::nullopt,music.audioIndex());
            require(shortProject.clip(audio).duration.value>=450,"外部混音素材需要至少 15 秒。");
            shortProject.trim(audio,{75},{525});shortProject.clip(audio).gain=.25;
            shortProject.range=Range{{120},{360}};shortProject.effect(Track::Video,std::nullopt,EffectKind::Zoom,1.,1.15);
            shortProject.range=Range{{180},{450}};shortProject.effect(shortProject.clip(audio).track,audio,EffectKind::Volume,.4,.9);
            shortProject.range.reset();shortProject.validate();require(shortProject.length().value==930,"短工程应为 31 秒。");
            shortProject.save(directory+"/mixed-short.json");
            saveJson(directory+"/manifest.json",{{"experiment","h264-mp4"},{"sourceProbe",QJsonDocument::fromJson(probe).object()},
                {"externalAudioProbe",QJsonDocument::fromJson(musicProbe).object()},{"motionSourceStartFrame",9000},{"shortSourceFrames",900},
                {"shortProjectFrames",930},{"fullSourceFrames",direct.length().value},{"fullProjectFrames",direct.length().value+30},
                {"gapStart",240},{"gapFrames",30},{"nonzeroRange",QJsonArray{90,840}},
                {"videoEffectRange",QJsonArray{120,360}},{"videoZoom",QJsonArray{1.,1.15}},
                {"externalAudioRange",QJsonArray{75,525}},{"externalGain",.25},{"externalVolumeRange",QJsonArray{180,450}},
                {"reconstruction","Short source 300-330 seconds with linked split at 8 seconds and one second black gap; range zoom and external music mix. Full is the existing source0..end linked one-second-gap reconstruction, without new effects/music."},
                {"cacheCondition","One run per fixed container/codec/quality/range. No cache flush, scheduling change, warmup or speed claim."}});
            return 0;
        }
        if(args.size()==6&&(args[1]=="prepare-threads"||args[1]=="prepare-encoders"||args[1]=="prepare-quality")) {
            bool startOk=false,lengthOk=false;
            const int motionStart=args[4].toInt(&startOk),length=args[5].toInt(&lengthOk);
            require(startOk&&motionStart>=0&&lengthOk&&length>=900&&length<=1800,"运动片段需要有效源起点及 900–1800 帧长度。");
            const auto directory=QFileInfo(args[3]).absoluteFilePath();
            require(!QFileInfo::exists(directory+"/manifest.json"),"实验目录已使用，请创建新目录。");
            require(QDir().mkpath(directory),"实验目录不可写。");
            const auto probe=runValidationProcess(mediaTool("ffprobe"),{"-v","error","-show_streams","-show_format","-of","json",args[2]},15000);
            Project direct;const auto asset=parseProbe(probe,args[2]);direct.assets.push_back(asset);
            const auto clip=direct.insert(asset.id,{0},Track::Video,asset.audioIndex());
            require(qint64(motionStart)+length<=direct.length().value,"运动片段超出源素材。");
            auto motion=direct;motion.trim(clip,{motionStart},{motionStart+length});motion.move(clip,{0});
            auto gap=direct;gap.trim(clip,{0},{length});gap=withGap(gap);
            motion.validate();gap.validate();
            motion.save(directory+"/motion-short.json");gap.save(directory+"/gap-short.json");
            direct.save(directory+"/full-direct.json");withGap(direct).save(directory+"/full-gap.json");
            saveJson(directory+"/manifest.json",{{"experiment",args[1]=="prepare-quality"?"h264-quality":args[1]=="prepare-encoders"?"h264-encoders":"h264-video-threads"},
                {"sourceProbe",QJsonDocument::fromJson(probe).object()},
                {"motionSourceStartFrame",motionStart},{"shortSourceFrames",length},{"fullSourceFrames",direct.length().value},
                {"gapStart",240},{"gapFrames",30},{"codec","libx264"},
                {"motionSelection","A configured source window; motion and detail must be checked from images before measurement."},
                {"reconstruction","Original project unavailable. Linked split at frame 240, right pair moved to 270; approximates the user's 8-9 second gap."},
                {"cacheCondition",args[1]=="prepare-quality"?"OS cache uncontrolled; one output per scene/codec/quality, no warmup or repeated speed inference, no affinity changes.":"OS cache uncontrolled and not flushed. Each measured scenario/configuration has one complete unmeasured export warmup before rotating measured runs; no affinity changes."}});
            return 0;
        }
        require(args.size()>=6&&args.size()%2==0&&args[1]=="run",
            "Usage: export-benchmark prepare <source> <new-directory> | prepare-mp4 <source> <external-audio> <new-directory> | prepare-threads/prepare-encoders/prepare-quality <source> <new-directory> <motion-source-start-frame> <short-frames> | run <project> <new-output> <result-json> <deadline-seconds> [--codec libx264|h264_nvenc] [--quality current|balanced|smaller] [--container mkv|mp4] [--start frame --end frame] [--encoder-threads 2|4|8] [--nvenc-preset p5|p6 --nvenc-cq 18|20]");
        QString codec="libx264";std::optional<int> encoderThreads;std::optional<NvencSettings> nvencSettings;std::optional<H264Quality> quality;ExportContainer container=ExportContainer::Mkv;std::optional<int> rangeStart,rangeEnd;
        NvencSettings requestedNvenc;bool nvencPresetSet=false,nvencCqSet=false;QStringList options;
        for(int i=6;i<args.size();i+=2) {
            const auto key=args[i],value=args[i+1];
            require(!options.contains(key),"重复的导出实验选项："+key);options.append(key);
            if(key=="--codec") {
                require(value=="libx264"||value=="h264_nvenc","对照编码器只接受 libx264 或 h264_nvenc。");codec=value;
            } else if(key=="--container") {
                container=exportContainerFromName(value);
            } else if(key=="--start"||key=="--end") {
                bool valid=false;const int frame=value.toInt(&valid);require(valid&&frame>=0,"范围帧号无效。");
                (key=="--start"?rangeStart:rangeEnd)=frame;
            } else if(key=="--quality") {
                quality=h264QualityFromName(value);
            } else if(key=="--encoder-threads") {
                bool valid=false;const int threads=value.toInt(&valid);
                require(valid&&(threads==2||threads==4||threads==8),"实验编码线程只接受 2、4、8。");encoderThreads=threads;
            } else if(key=="--nvenc-preset") {
                require(value=="p5"||value=="p6","NVENC 实验预设只接受 p5 或 p6。");requestedNvenc.preset=value;nvencPresetSet=true;
            } else if(key=="--nvenc-cq") {
                bool valid=false;const int cq=value.toInt(&valid);
                require(valid&&(cq==18||cq==20),"NVENC 实验 CQ 只接受 18 或 20。");requestedNvenc.cq=cq;nvencCqSet=true;
            } else require(false,"未知的导出实验选项："+key);
        }
        require(nvencPresetSet==nvencCqSet,"请同时指定 NVENC 预设与 CQ。");
        if(nvencPresetSet) {
            require(codec=="h264_nvenc"&&(requestedNvenc.preset=="p5"||requestedNvenc.cq==18),"NVENC 候选只接受 p5/CQ18、p5/CQ20、p6/CQ18。");
            nvencSettings=requestedNvenc;
        }
        require(!quality||(!encoderThreads&&!nvencSettings),"正式质量档位不能与实验参数组合。\n");
        require(!encoderThreads||codec=="libx264","NVENC 不接受软件编码线程参数。");
        bool ok=false;const int seconds=args[5].toInt(&ok);require(ok&&seconds>0&&seconds<=7200,"无效的基线时限。");
        const auto project=Project::load(args[2]);
        require(rangeStart.has_value()==rangeEnd.has_value(),"请同时指定范围起点和终点。");
        const Range range=rangeStart?Range{{*rangeStart},{*rangeEnd}}:Range{{0},project.length()};
        require(range.valid()&&range.end<=project.length(),"导出验收范围无效。");Export task;QTimer deadline,grace;bool timedOut=false;
        deadline.setSingleShot(true);grace.setSingleShot(true);
        QObject::connect(&deadline,&QTimer::timeout,&task,[&]{timedOut=true;task.cancel();grace.start(10000);});
        QObject::connect(&grace,&QTimer::timeout,&app,[&]{app.exit(124);});
        QObject::connect(&task,&Export::progress,&app,[](int value){if(value%10==0){std::fprintf(stdout,"progress=%d\n",value);std::fflush(stdout);}});
        QObject::connect(&task,&Export::stageChanged,&app,[](const QString& text){std::fprintf(stdout,"stage=%s\n",text.toUtf8().constData());std::fflush(stdout);});
        QObject::connect(&task,&Export::done,&app,[&](const QString& target,const QString& error){
            deadline.stop();grace.stop();
            try { saveJson(args[4],{{"diagnostic",task.diagnosticPath()},{"target",target},{"error",error},
                    {"harnessTimeout",timedOut},{"projectFile",QFileInfo(args[2]).absoluteFilePath()},
                    {"diagnosticWarning",task.diagnosticWarning()},{"requestedContainer",exportContainerName(container)},
                    {"requestedRange",QJsonArray{range.start.value,range.end.value}},
                    {"requestedEncoderThreads",encoderThreads?QJsonValue(*encoderThreads):QJsonValue(QJsonValue::Null)},
                    {"requestedQuality",quality?QJsonValue(h264QualityName(*quality)):QJsonValue(QJsonValue::Null)},
                    {"codec",codec},{"requestedNvenc",nvencSettings?QJsonValue(QJsonObject{{"preset",nvencSettings->preset},{"cq",nvencSettings->cq}}):QJsonValue(QJsonValue::Null)}}); }
            catch(const std::exception& e){std::fprintf(stderr,"%s\n",e.what());app.exit(1);return;}
            app.exit(timedOut?124:error.isEmpty()&&task.diagnosticWarning().isEmpty()?0:1);
        });
        task.start(project,args[3],range,codec,encoderThreads,nvencSettings,quality,container);deadline.start(seconds*1000);
        std::fprintf(stdout,"diagnostic=%s\n",task.diagnosticPath().toUtf8().constData());std::fflush(stdout);
        return app.exec();
    } catch(const std::exception& error) {std::fprintf(stderr,"%s\n",error.what());return 1;}
}
