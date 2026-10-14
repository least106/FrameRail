#include "engine/Export.h"
#include "engine/Graph.h"
#include "engine/Validation.h"
#include "media/Probe.h"
#include <QApplication>
#include <QDir>
#include <QFileInfo>
#include <QJsonDocument>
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
        if(args.size()==6&&(args[1]=="prepare-threads"||args[1]=="prepare-encoders")) {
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
            saveJson(directory+"/manifest.json",{{"experiment",args[1]=="prepare-encoders"?"h264-encoders":"h264-video-threads"},
                {"sourceProbe",QJsonDocument::fromJson(probe).object()},
                {"motionSourceStartFrame",motionStart},{"shortSourceFrames",length},{"fullSourceFrames",direct.length().value},
                {"gapStart",240},{"gapFrames",30},{"codec","libx264"},
                {"motionSelection","A configured source window; motion and detail must be checked from images before measurement."},
                {"reconstruction","Original project unavailable. Linked split at frame 240, right pair moved to 270; approximates the user's 8-9 second gap."},
                {"cacheCondition","OS cache uncontrolled and not flushed. Each measured scenario/configuration has one complete unmeasured export warmup before rotating measured runs; no affinity changes."}});
            return 0;
        }
        require(args.size()>=6&&args.size()%2==0&&args[1]=="run",
            "Usage: export-benchmark prepare <source> <new-directory> | prepare-threads/prepare-encoders <source> <new-directory> <motion-source-start-frame> <short-frames> | run <project> <new-output> <result-json> <deadline-seconds> [--codec libx264|h264_nvenc] [--encoder-threads 2|4|8] [--nvenc-preset p5|p6 --nvenc-cq 18|20]");
        QString codec="libx264";std::optional<int> encoderThreads;std::optional<NvencSettings> nvencSettings;
        NvencSettings requestedNvenc;bool nvencPresetSet=false,nvencCqSet=false;QStringList options;
        for(int i=6;i<args.size();i+=2) {
            const auto key=args[i],value=args[i+1];
            require(!options.contains(key),"重复的导出实验选项："+key);options.append(key);
            if(key=="--codec") {
                require(value=="libx264"||value=="h264_nvenc","对照编码器只接受 libx264 或 h264_nvenc。");codec=value;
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
        require(!encoderThreads||codec=="libx264","NVENC 不接受软件编码线程参数。");
        bool ok=false;const int seconds=args[5].toInt(&ok);require(ok&&seconds>0&&seconds<=7200,"无效的基线时限。");
        const auto project=Project::load(args[2]);Export task;QTimer deadline,grace;bool timedOut=false;
        deadline.setSingleShot(true);grace.setSingleShot(true);
        QObject::connect(&deadline,&QTimer::timeout,&task,[&]{timedOut=true;task.cancel();grace.start(10000);});
        QObject::connect(&grace,&QTimer::timeout,&app,[&]{app.exit(124);});
        QObject::connect(&task,&Export::progress,&app,[](int value){if(value%10==0){std::fprintf(stdout,"progress=%d\n",value);std::fflush(stdout);}});
        QObject::connect(&task,&Export::stageChanged,&app,[](const QString& text){std::fprintf(stdout,"stage=%s\n",text.toUtf8().constData());std::fflush(stdout);});
        QObject::connect(&task,&Export::done,&app,[&](const QString& target,const QString& error){
            deadline.stop();grace.stop();
            try { saveJson(args[4],{{"diagnostic",task.diagnosticPath()},{"target",target},{"error",error},
                    {"harnessTimeout",timedOut},{"projectFile",QFileInfo(args[2]).absoluteFilePath()},
                    {"diagnosticWarning",task.diagnosticWarning()},
                    {"requestedEncoderThreads",encoderThreads?QJsonValue(*encoderThreads):QJsonValue(QJsonValue::Null)},
                    {"codec",codec},{"requestedNvenc",nvencSettings?QJsonValue(QJsonObject{{"preset",nvencSettings->preset},{"cq",nvencSettings->cq}}):QJsonValue(QJsonValue::Null)}}); }
            catch(const std::exception& e){std::fprintf(stderr,"%s\n",e.what());app.exit(1);return;}
            app.exit(timedOut?124:error.isEmpty()&&task.diagnosticWarning().isEmpty()?0:1);
        });
        task.start(project,args[3],{{0},project.length()},codec,encoderThreads,nvencSettings);deadline.start(seconds*1000);
        std::fprintf(stdout,"diagnostic=%s\n",task.diagnosticPath().toUtf8().constData());std::fflush(stdout);
        return app.exec();
    } catch(const std::exception& error) {std::fprintf(stderr,"%s\n",error.what());return 1;}
}
