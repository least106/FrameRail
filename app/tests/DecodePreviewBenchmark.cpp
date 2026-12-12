#ifndef NOMINMAX
#define NOMINMAX
#endif
#include "ui/Editor.h"
#include <windows.h>
#include "engine/ExportTrace.h"
#include <QtTest>
#include <QDateTime>
#include <QCryptographicHash>
#include <QDir>
#include <QFile>
#include <QFileInfo>
#include <QJsonArray>
#include <QJsonDocument>
#include <QSaveFile>
#include <QScrollBar>
#include <algorithm>
#include <array>
#include <cmath>
#include <cstdio>
#include <deque>
#include <optional>
#include <vector>

using namespace cut;
namespace {
struct Paint {
    int position = -1;
    quint64 version = 0, serial = 0;
    qint64 ns = 0;
    QJsonObject pipeline;
};
QJsonObject asJson(const Paint& p)
{
    return {{"position",p.position},{"version",qint64(p.version)},
            {"serial",qint64(p.serial)},{"presentedNs",p.ns}};
}
QJsonObject statistics(std::vector<double> values)
{
    require(!values.empty(),"测量没有有效样本。");
    std::sort(values.begin(),values.end());
    const auto count=values.size();
    const double median=count%2?values[count/2]:(values[count/2-1]+values[count/2])/2;
    const auto rank=std::max<size_t>(1,size_t(std::ceil(.95*double(count))));
    return {{"count",int(count)},{"medianMs",median},{"p95Ms",values[rank-1]},
            {"minMs",values.front()},{"maxMs",values.back()},
            {"p95Method","nearest-rank ceil(0.95*N); median averages middle pair"}};
}
void await(const std::function<bool()>& ready,const QString& description,int timeoutMs=15000)
{
    QElapsedTimer timer;timer.start();
    while(!ready()&&timer.elapsed()<timeoutMs){QCoreApplication::processEvents();QThread::msleep(1);}
    require(ready(),description+"：等待呈现超时。");
}
void writeReport(const QString& path,const QJsonObject& report)
{
    QSaveFile file(path);
    require(file.open(QIODevice::WriteOnly),"无法写入预览测量报告："+file.errorString());
    const auto bytes=QJsonDocument(report).toJson();
    require(file.write(bytes)==bytes.size()&&file.commit(),"提交预览测量报告失败。");
}
}
int main(int argc,char** argv)
{
    QApplication app(argc,argv);
    const auto args=app.arguments();
    const bool startupOnly=args.size()==5&&args[4]=="--startup-only";
    if(args.size()!=4&&!startupOnly){std::fprintf(stderr,"Usage: decode-preview-benchmark <source> <project> <new-report.json>\n");return 2;}
    const auto output=args[3];
    if(QFileInfo::exists(output)){std::fprintf(stderr,"Refusing to overwrite an existing preview report.\n");return 2;}
    QElapsedTimer clock;clock.start();
    const auto steadyOrigin=previewClockNs()-clock.nsecsElapsed();
    std::vector<Paint> paints;
    std::deque<std::pair<quint64,QImage>> recentImages;
    QJsonArray requests,imageSamples;
    const auto imageDirectory=QFileInfo(output).dir().filePath(QFileInfo(output).completeBaseName()+"-frames");
    int imageNumber=0;
    bool overflow=false;
    QJsonObject report{{"schema",1},{"status","running"},{"startedUtc",QDateTime::currentDateTimeUtc().toString(Qt::ISODateWithMs)},
        {"source",QFileInfo(args[1]).absoluteFilePath()},{"project",QFileInfo(args[2]).absoluteFilePath()},
        {"requestedHwaccel",qEnvironmentVariable("MLT_AVFORMAT_HWACCEL")},
        {"requestedDevice",qEnvironmentVariable("MLT_AVFORMAT_HWACCEL_DEVICE")},
        {"steadyOriginNs",steadyOrigin},{"startupOnly",startupOnly},{"timingEnabled",previewTimingEnabled()},
        {"decodeDiagnostic",qEnvironmentVariable("LOCALCUT_DECODE_DIAGNOSTIC")},
        {"cudaPrimaryContext",qEnvironmentVariable("LOCALCUT_CUDA_PRIMARY_CONTEXT")},
        {"sourceSingleProducer",qEnvironmentVariable("LOCALCUT_SOURCE_SINGLE_PRODUCER")},
        {"sourceSingleProducerEnabled",singleSourcePreviewEnabled()},
        {"preview","960x540"},{"endpoint","Qt VideoSurface paint completion; excludes RDP transmission, compositor scanout and physical audio"},
        {"cache","OS cache not cleared; new process; source first open precedes project first open, subsequent samples are warm"},
        {"stallThresholdMs",100},{"timeoutMs",15000},
        {"frameEvidence",QJsonObject{{"retainedFrames",16},{"pixels","Actual 960x540 RGB paint input; shared QImage retained by frame serial"},{"timing","PNG save and hashing occur after the recorded paint endpoint"}}}};
    auto save=[&]{
        QJsonArray events;for(const auto& paint:paints)events.append(asJson(paint));
        report["paintEvents"]=events;report["timelineRequests"]=requests;report["imageSamples"]=imageSamples;
        report["elapsedMs"]=double(clock.nsecsElapsed())/1e6;writeReport(output,report);
    };
    auto stage=[&](const QString& name){report["stage"]=name;save();};
    int result=1;
    try {
        require(!QFileInfo::exists(imageDirectory),"预览图片证据目录已存在，拒绝覆盖。");
        require(QDir().mkpath(imageDirectory),"无法创建预览图片证据目录。");
        report["processStartContext"]=exportProcessContext();
        Runtime runtime;
        Editor editor;
        auto* surface=editor.findChild<VideoSurface*>();require(surface,"没有监视器。");
        auto* timeline=editor.findChild<Timeline*>();require(timeline,"没有时间线。");
        auto* play=editor.findChild<QPushButton*>("playPause");require(play,"没有播放按钮。");
        QObject::connect(surface,&VideoSurface::framePresented,&editor,[&](int position,quint64 version,quint64 serial){
            if(serial==0||(!paints.empty()&&serial==paints.back().serial))return;
            if(paints.size()>=4096){overflow=true;return;}
            paints.push_back({position,version,serial,clock.nsecsElapsed()});
            // Capture stage data at this exact paint. A later sample() call can
            // observe a newer frame while playback is advancing.
            if(previewTimingEnabled()){
                auto& timing=paints.back().pipeline;timing=editor.previewTiming();
                timing["frameVersion"]=qint64(version);timing["frameSerial"]=qint64(serial);timing["framePosition"]=position;
            }
            if(recentImages.size()==16)recentImages.pop_front();
            recentImages.emplace_back(serial,surface->frameImage());
        });
        QObject::connect(timeline,&Timeline::seek,&editor,[&](int position){
            if(requests.size()>=1024){overflow=true;return;}
            requests.append(QJsonObject{{"position",position},{"version",qint64(editor.previewRequestVersion())},
                {"requestedNs",clock.nsecsElapsed()}});
        });
        auto waitPaint=[&](quint64 version,int target,qint64 afterNs,bool advancing=false){
            std::optional<Paint> found;
            await([&]{
                for(const auto& paint:paints)if(paint.ns>=afterNs&&paint.version==version&&
                    (advancing?paint.position>target:paint.position==target)){found=paint;break;}
                return found.has_value();
            },QString("请求 %1，第 %2 帧").arg(version).arg(target));
            require(!overflow,"预览诊断超出有界记录容量。");
            return *found;
        };
        auto sample=[&](qint64 start,quint64 version,int target,bool advancing=false){
            const auto paint=waitPaint(version,target,start,advancing);auto entry=asJson(paint);
            entry["requestedNs"]=start;entry["target"]=target;entry["requestVersion"]=qint64(version);
            entry["milliseconds"]=double(paint.ns-start)/1e6;
            const auto found=std::find_if(recentImages.begin(),recentImages.end(),[&](const auto& image){return image.first==paint.serial;});
            require(found!=recentImages.end(),"对应呈现序号的图片已超出有界保留窗口。");
            require(found->second.size()==QSize(960,540),"实际呈现图片不是固定半尺寸。");
            const auto imagePath=QDir(imageDirectory).filePath(QString("sample-%1-frame-%2.png").arg(++imageNumber,4,10,QChar('0')).arg(paint.position,6,10,QChar('0')));
            require(!QFileInfo::exists(imagePath)&&found->second.save(imagePath,"PNG"),"保存实际呈现图片失败。");
            QFile imageFile(imagePath);require(imageFile.open(QIODevice::ReadOnly)&&imageFile.size()<=16*1024*1024,"无法读取呈现图片证据。");
            entry["imagePath"]=QFileInfo(output).dir().relativeFilePath(imagePath);
            entry["imageSha256"]=QString::fromLatin1(QCryptographicHash::hash(imageFile.readAll(),QCryptographicHash::Sha256).toHex());
            entry["imageWidth"]=found->second.width();entry["imageHeight"]=found->second.height();entry["advancing"]=advancing;
            entry["stage"]=report["stage"];
            entry["pipeline"]=paint.pipeline;
            if(report["stage"]=="source-first-open")entry["probe"]=editor.importTiming();
            if(report["stage"].toString().contains("open"))entry["processContextAfterPaint"]=exportProcessContext();
            imageSamples.append(entry);return entry;
        };
        auto seek=[&](int at){
            const auto start=clock.nsecsElapsed();const auto before=editor.previewRequestVersion();
            emit timeline->seek(at);const auto version=editor.previewRequestVersion();
            require(version>before,"定位没有建立新的预览请求。");return sample(start,version,at);
        };
        stage("show-window");editor.show();editor.activateWindow();
        require(QTest::qWaitForWindowExposed(&editor,10000),"测试窗口未实际暴露。");
        report["windowWidth"]=editor.width();report["windowHeight"]=editor.height();

        stage("source-first-open");
        const auto sourceStart=clock.nsecsElapsed();const auto sourceBefore=editor.previewRequestVersion();
        editor.importFiles({args[1]},false);
        await([&]{return !editor.importing();},"素材探测",30000);
        require(editor.project().assets.size()==1,"源素材导入失败。");
        require(!editor.project().assets.front().isImage(),"预览性能对照需要视频源。");
        const auto sourceVersion=editor.previewRequestVersion();require(sourceVersion>sourceBefore,"素材没有请求源画面。");
        report["sourceFirstOpen"]=sample(sourceStart,sourceVersion,0);
        require(surface->frameSize()==QSize(960,540),"源监视器没有使用固定半尺寸预览。");save();

        stage("project-first-open");
        const auto projectStart=clock.nsecsElapsed();editor.openProject(args[2]);
        require(!editor.project().clips.empty() && (startupOnly || editor.project().length().value>=900),
                "首帧测试需要有效工程，固定定位方案要求至少 900 帧。");
        report["projectFirstOpen"]=sample(projectStart,editor.previewRequestVersion(),0);
        require(surface->frameSize()==QSize(960,540),"节目监视器没有使用固定半尺寸预览。");save();

        auto knownOpens=[&]{
            stage("known-source-opens");QJsonArray entries;
            auto* sourceButton=editor.findChild<QPushButton*>("sourceMonitor");
            auto* programButton=editor.findChild<QPushButton*>("programMonitor");
            require(sourceButton&&programButton,"缺少源/节目切换按钮。");
            auto* bin=editor.findChild<QListWidget*>("videoAssets");require(bin&&bin->count()>0,"没有可重复打开的视频素材。");
            bin->setCurrentRow(0);
            report["knownSourcePath"]=editor.project().asset(QUuid(bin->currentItem()->data(Qt::UserRole).toString())).path;
            for(int i=0;i<3;++i){
                const auto start=clock.nsecsElapsed();QTest::mouseClick(sourceButton,Qt::LeftButton,Qt::NoModifier,{},0);
                auto entry=sample(start,editor.previewRequestVersion(),0);entry["probePerformed"]=false;entries.append(entry);
                const auto back=clock.nsecsElapsed();QTest::mouseClick(programButton,Qt::LeftButton,Qt::NoModifier,{},0);
                waitPaint(editor.previewRequestVersion(),0,back);
            }
            report["knownSourceOpens"]=entries;save();
        };
        if(startupOnly){
            knownOpens();
            wchar_t readerPath[32768];
            const auto reader=GetModuleHandleW(L"mltavformat.dll");
            require(reader&&GetModuleFileNameW(reader,readerPath,32768),"无法核对首帧测试加载的 MLT 模块。");
            report["readerModule"]=QFileInfo(QString::fromWCharArray(readerPath)).canonicalFilePath();
            editor.close();await([&]{return !editor.isVisible();},"关闭首帧测试窗口");
            report["processEndContext"]=exportProcessContext();report["status"]="success";report["stage"]="complete";save();return 0;
        }
        constexpr std::array<int,24> targets={1,137,29,251,61,419,89,563,151,719,211,887,17,827,97,673,181,521,239,367,307,193,47,1};
        QJsonArray planned;for(int at:targets)planned.append(at);report["fixedSeekTargets"]=planned;
        QJsonArray seeks;std::vector<double> seekMs;
        stage("fixed-seeks");
        for(int at:targets){const auto entry=seek(at);seeks.append(entry);seekMs.push_back(entry["milliseconds"].toDouble());report["seeks"]=seeks;save();}
        report["seekStatistics"]=statistics(seekMs);save();

        constexpr std::array<std::array<int,8>,3> paths={{{13,25,41,62,88,119,157,199},{199,173,141,109,78,51,29,11},{21,73,39,121,59,171,89,207}}};
        stage("mouse-drags");
        // At the default 3 px/frame these fixed routes fit the normal window.
        // Actual emitted targets are retained; never hide pixel-rounding drift.
        timeline->horizontalScrollBar()->setValue(0);
        QJsonArray drags;std::vector<double> dragMs;
        for(const auto& path:paths){
            QJsonArray route;for(int at:path)route.append(at);
            const auto point=[&](int at){const int x=timeline->framePoint(at,0).x();require(x>=124&&x<=timeline->viewport()->width()-25,"固定拖动路径在当前窗口中不可见。");return QPoint(x,8);};
            const auto start=clock.nsecsElapsed();const auto requestBegin=requests.size();
            QTest::mousePress(timeline->viewport(),Qt::LeftButton,Qt::NoModifier,point(path.front()),0);
            for(size_t i=1;i<path.size();++i){QTest::qWait(16);QTest::mouseMove(timeline->viewport(),point(path[i]),0);}
            const auto release=clock.nsecsElapsed();
            QTest::mouseRelease(timeline->viewport(),Qt::LeftButton,Qt::NoModifier,point(path.back()),0);
            const auto version=editor.previewRequestVersion();
            require(requests.size()>requestBegin,"拖动未产生实际时间线定位请求。");
            const auto actual=requests.last().toObject()["position"].toInt(-1);
            auto entry=sample(release,version,actual);
            require(actual==path.back(),"拖动实际帧与固定路线终点不同。");
            entry["path"]=route;entry["pathStartNs"]=start;entry["releaseNs"]=release;
            entry["pathToPaintMs"]=double(entry["presentedNs"].toInteger()-start)/1e6;
            entry["requestBegin"]=requestBegin;entry["requestEnd"]=requests.size();entry["stepWaitMs"]=16;
            drags.append(entry);dragMs.push_back(entry["milliseconds"].toDouble());report["drags"]=drags;save();
        }
        report["dragReleaseStatistics"]=statistics(dragMs);save();

        stage("playback-resumes");QJsonArray resumes;std::vector<double> resumeMs;
        for(int at:{17,137,59,251,89,419}){
            seek(at);const auto start=clock.nsecsElapsed();QTest::mouseClick(play,Qt::LeftButton,Qt::NoModifier,{},0);
            auto entry=sample(start,editor.previewRequestVersion(),at,true);
            resumes.append(entry);resumeMs.push_back(entry["milliseconds"].toDouble());
            QTest::mouseClick(play,Qt::LeftButton,Qt::NoModifier,{},0);
            report["resumes"]=resumes;save();
        }
        report["resumeStatistics"]=statistics(resumeMs);save();

        stage("continuous-playback");seek(0);
        const auto playStart=clock.nsecsElapsed();const auto paintBegin=paints.size();
        QTest::mouseClick(play,Qt::LeftButton,Qt::NoModifier,{},0);const auto playVersion=editor.previewRequestVersion();
        while(clock.nsecsElapsed()-playStart<10000000000LL){QCoreApplication::processEvents();QThread::msleep(1);}
        const auto playEnd=clock.nsecsElapsed();QTest::mouseClick(play,Qt::LeftButton,Qt::NoModifier,{},0);
        std::vector<Paint> playback;
        for(size_t i=paintBegin;i<paints.size();++i)if(paints[i].version==playVersion&&paints[i].ns<=playEnd)playback.push_back(paints[i]);
        require(playback.size()>=2,"连续播放未呈现足够帧。");require(!overflow,"预览诊断超出有界记录容量。");
        std::vector<double> intervals;int gaps=0,repeats=0,backwards=0,stalls=0;
        for(size_t i=1;i<playback.size();++i){
            const auto gap=playback[i].position-playback[i-1].position;
            gaps+=std::max(0,gap-1);repeats+=gap==0;backwards+=gap<0;
            const double interval=double(playback[i].ns-playback[i-1].ns)/1e6;
            intervals.push_back(interval);stalls+=interval>100;
        }
        const double lastAge=double(playEnd-playback.back().ns)/1e6;
        QJsonObject continuous{{"version",qint64(playVersion)},{"startNs",playStart},{"endNs",playEnd},
            {"durationMs",double(playEnd-playStart)/1e6},{"firstPaint",asJson(playback.front())},{"lastPaint",asJson(playback.back())},
            {"resumeToFirstPaintMs",double(playback.front().ns-playStart)/1e6},{"presentedFrames",int(playback.size())},
            {"positionGaps",gaps},{"repeatedPositions",repeats},{"backwardsPositions",backwards},
            {"frameIntervalStatistics",statistics(intervals)},{"stallsOver100Ms",stalls},
            {"lastFrameAgeMs",lastAge},{"terminalStallOver100Ms",lastAge>100},
            {"observedFps",double(playback.size()-1)*1e9/double(playback.back().ns-playback.front().ns)}};
        report["continuousPlayback"]=continuous;save();require(backwards==0,"连续播放出现逆向帧。");

        seek(0);knownOpens();

        // Lifecycle checks follow all timed samples and do not change the plan.
        stage("cancel-rebuild-close");
        const auto cancelBegin=clock.nsecsElapsed();
        for(int i=0;i<80;++i)emit timeline->seek(targets[size_t(i)%targets.size()]);
        const auto cancelFinalStart=clock.nsecsElapsed();emit timeline->seek(347);
        auto cancel=sample(cancelFinalStart,editor.previewRequestVersion(),347);cancel["burstStartNs"]=cancelBegin;cancel["supersededRequests"]=80;
        QJsonObject lifecycle{{"rapidSeekCancellation",cancel}};
        const auto rebuildPlayStart=clock.nsecsElapsed();QTest::mouseClick(play,Qt::LeftButton,Qt::NoModifier,{},0);
        waitPaint(editor.previewRequestVersion(),347,rebuildPlayStart,true);
        const auto rebuildStart=clock.nsecsElapsed();const auto buildsBefore=editor.graphBuildCount();editor.openProject(args[2]);
        lifecycle["rebuildWhilePlaying"]=sample(rebuildStart,editor.previewRequestVersion(),0);
        require(editor.graphBuildCount()>buildsBefore,"播放中打开工程没有重建播放图。");
        const auto windowPath=QDir(imageDirectory).filePath("window.png");
        require(editor.grab().save(windowPath),"预览证据截图失败。");report["windowImagePath"]=QFileInfo(output).dir().relativeFilePath(windowPath);
        const auto closePlayStart=clock.nsecsElapsed();QTest::mouseClick(play,Qt::LeftButton,Qt::NoModifier,{},0);
        waitPaint(editor.previewRequestVersion(),0,closePlayStart,true);
        const auto closeStart=clock.nsecsElapsed();editor.close();await([&]{return !editor.isVisible();},"播放中关闭编辑器");
        lifecycle["closeWhilePlayingMs"]=double(clock.nsecsElapsed()-closeStart)/1e6;report["lifecycle"]=lifecycle;
        report["processEndContext"]=exportProcessContext();
        report["graphBuilds"]=qint64(editor.graphBuildCount());report["status"]="success";report["stage"]="complete";save();result=0;
    }catch(const std::exception& error){report["status"]="failed";report["error"]=QString::fromUtf8(error.what());std::fprintf(stderr,"FAIL: %s\n",error.what());}
    try{save();}catch(const std::exception& error){std::fprintf(stderr,"Report write failed: %s\n",error.what());return 1;}
    if(result==0)std::printf("PASS: decode preview benchmark saved\n");return result;
}