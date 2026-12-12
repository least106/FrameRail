#include "engine/Graph.h"
#include "engine/Export.h"
#include "media/StillImage.h"
#include <QApplication>
#include <QCryptographicHash>
#include <QDir>
#include <QFile>
#include <QFileInfo>
#include <QElapsedTimer>
#include <QEventLoop>
#include <QTimer>
#include <QImage>
#include <QJsonArray>
#include <QJsonDocument>
#include <QSaveFile>
#include <algorithm>
#include <array>
#include <cmath>
#include <cstdio>
#include <cstring>
#include <set>

using namespace cut;
namespace {
QByteArray readFile(const QString& path)
{
    QFile file(path);require(file.open(QIODevice::ReadOnly),"Cannot read: "+path);return file.readAll();
}
QJsonObject readJson(const QString& path)
{
    QJsonParseError error;const auto document=QJsonDocument::fromJson(readFile(path),&error);
    require(error.error==QJsonParseError::NoError&&document.isObject(),"Invalid JSON: "+path);return document.object();
}
void writeJson(const QString& path,const QJsonObject& report)
{
    QSaveFile file(path);require(file.open(QIODevice::WriteOnly),"Cannot write report: "+path);
    const auto bytes=QJsonDocument(report).toJson();require(file.write(bytes)==bytes.size()&&file.commit(),"Cannot commit report: "+path);
}
QString sha256(const QByteArray& bytes){return QString::fromLatin1(QCryptographicHash::hash(bytes,QCryptographicHash::Sha256).toHex());}
QJsonArray pointJson(const std::vector<int>& points){QJsonArray out;for(int at:points)out.append(at);return out;}
std::vector<int> positions(const Project& project,bool source,int sourceBegin,int sourceLength)
{
    const int length=source?sourceLength:project.length().value;
    require(length>0,"Empty capture range.");const int begin=source?sourceBegin:0;
    const int window=source?std::min(900,length-begin):length;require(window>0,"Empty source window.");
    // Deliberately alternate forward/backward jumps. These 24 requests are kept
    // even when a very short fixture maps two requests onto the same frame.
    constexpr std::array<int,24> fractions{0,997,113,719,37,503,271,881,149,631,419,17,953,347,577,83,797,233,467,911,61,683,389,1000};
    std::vector<int> out;for(int fraction:fractions)out.push_back(begin+int(qint64(window-1)*fraction/1000));
    std::set<int> boundaries{0,length-1};
    if(!source)for(const auto& clip:project.clips){
        for(int at:{clip.start.value-1,clip.start.value,clip.end().value-1,clip.end().value})if(at>=0&&at<length)boundaries.insert(at);
        for(const auto& effect:clip.effects)for(auto time:{effect.start,effect.end}){
            const int edge=clip.start.value+floorFrame(time).value-floorFrame(clip.sourceIn).value;
            for(int at:{edge-1,edge})if(at>=0&&at<length)boundaries.insert(at);
        }
    }
    // Extremes interleaved instead of a sequential sweep, including exact cuts.
    while(!boundaries.empty()){
        const auto first=boundaries.begin();out.push_back(*first);boundaries.erase(first);
        if(!boundaries.empty()){const auto last=std::prev(boundaries.end());out.push_back(*last);boundaries.erase(last);}
    }
    require(out.size()<=160,"Too many edit boundaries for a bounded decode experiment.");return out;
}
std::unique_ptr<Graph> nativeSourceGraph(const Asset& asset)
{
    require(!asset.isImage()&&asset.videoIndex()>=0,"Source capture needs a video asset.");
    const auto& stream=asset.stream(asset.videoIndex());auto graph=std::make_unique<Graph>();
    graph->profile.set_width(stream.width);graph->profile.set_height(stream.height);graph->profile.set_display_aspect(stream.width,stream.height);
    graph->root=std::make_unique<Mlt::Producer>(graph->profile,"loader",asset.path.toUtf8().constData());require(graph->root->is_valid(),"Cannot open source video.");
    graph->root->set("video_index",stream.index);graph->root->set("audio_index",-1);
    graph->root->Mlt::Properties::clear("vstream");graph->root->Mlt::Properties::clear("astream");
    graph->root->set("set.test_audio",1);graph->root->set("threads",2);graph->root->set("eof","pause");return graph;
}
QImage picture(Graph& graph,int at)
{
    require(graph.root->set_speed(0)==0&&graph.root->seek(at)==0,"Capture seek failed.");
    auto frame=std::unique_ptr<Mlt::Frame>(graph.root->get_frame());require(frame&&frame->is_valid(),"No frame returned.");
    require(frame->get_position()==at,"Returned frame position is not requested position.");
    auto format=mlt_image_rgb;int width=graph.profile.width(),height=graph.profile.height();
    const auto* pixels=frame->get_image(format,width,height);
    require(pixels&&format==mlt_image_rgb&&width==graph.profile.width()&&height==graph.profile.height(),"Unexpected image format or dimensions.");
    auto result=QImage(pixels,width,height,width*3,QImage::Format_RGB888).copy();require(!result.isNull(),"Cannot copy image.");
    result.setColorSpace(bt709ImageColorSpace());return result;
}
double imageRmse(const QImage& expected,const QImage& actual,int& maximum)
{
    require(!expected.isNull()&&!actual.isNull()&&expected.size()==actual.size(),"Reference and actual image dimensions differ.");
    require(expected.colorSpace()==actual.colorSpace(),"Reference and actual image color profiles differ.");
    const auto a=expected.convertToFormat(QImage::Format_RGB888),b=actual.convertToFormat(QImage::Format_RGB888);
    double squared=0;maximum=0;
    for(int y=0;y<a.height();++y)for(int x=0;x<a.width()*3;++x){const int diff=int(a.constScanLine(y)[x])-int(b.constScanLine(y)[x]);squared+=double(diff)*diff;maximum=std::max(maximum,std::abs(diff));}
    return std::sqrt(squared/(double(a.width())*a.height()*3));
}
QJsonObject capturePcm(const Project& project,const QDir& directory)
{
    const int length=project.length().value;require(length>0&&length<=1800,"PCM correctness is limited to complete short projects of 60 seconds.");
    auto graph=projectGraph(project);QFile file(directory.filePath("audio.f32le"));require(file.open(QIODevice::WriteOnly|QIODevice::NewOnly),"Cannot create PCM evidence.");
    QCryptographicHash hash(QCryptographicHash::Sha256);
    for(int at=0;at<length;++at){
        require(graph->root->seek(at)==0,"PCM seek failed.");auto frame=std::unique_ptr<Mlt::Frame>(graph->root->get_frame());require(frame&&frame->is_valid(),"No PCM frame.");
        auto format=mlt_audio_f32le;int rate=48000,channels=2,samples=1600;
        const auto* data=static_cast<float*>(frame->get_audio(format,rate,channels,samples));
        require(data&&format==mlt_audio_f32le&&rate==48000&&channels==2&&samples==1600,"Unexpected PCM layout.");
        for(int i=0;i<samples*channels;++i)require(std::isfinite(data[i]),"Non-finite PCM sample.");
        const QByteArray bytes(reinterpret_cast<const char*>(data),samples*channels*int(sizeof(float)));
        require(file.write(bytes)==bytes.size(),"Cannot write PCM evidence.");hash.addData(bytes);
    }
    require(file.flush(),"Cannot flush PCM evidence.");
    return {{"captured",true},{"file","audio.f32le"},{"frames",length},{"samplesPerChannel",length*1600},{"sampleRate",48000},{"channels",2},
        {"format","interleaved IEEE float32 little endian"},{"sha256",QString::fromLatin1(hash.result().toHex())},{"comparisonShiftSamples",0}};
}
QJsonObject capture(const QString& projectPath,const QString& output,const QString& mode,bool source)
{
    require(mode=="software"||mode=="cuda","Expected software or cuda requested mode.");
    const auto accel=qEnvironmentVariable("MLT_AVFORMAT_HWACCEL"),device=qEnvironmentVariable("MLT_AVFORMAT_HWACCEL_DEVICE");
    require(mode=="software"?accel.isEmpty():accel=="cuda","Requested mode does not match process decode environment.");
    require(!QFileInfo::exists(output),"Output directory already exists; use a new capture directory.");require(QDir().mkpath(output),"Cannot create capture directory.");
    const QDir directory(QFileInfo(output).absoluteFilePath());const auto resultPath=directory.filePath("result.json");
    QJsonObject report{{"schema",1},{"completed",false},{"passed",false},{"requestedMode",mode},{"hardwareVerified",false},
        {"hardwareVerification","External LOCALCUT_DECODE decoder/device/hardware-frame evidence is required. Pixel equality does not prove hardware decoding."},
        {"hardwareEnvironment",accel},{"deviceEnvironment",device},{"diagnosticEnvironment",qEnvironmentVariable("LOCALCUT_DECODE_DIAGNOSTIC")},
        {"kind",source?"source":"program"},{"projectFile",QFileInfo(projectPath).absoluteFilePath()},
        {"projectSha256",sha256(readFile(projectPath))},{"imageToleranceRgbRmse",1.0},{"outputDirectory",directory.absolutePath()}};
    writeJson(resultPath,report);
    try {
        const auto project=Project::load(projectPath);const Asset* asset=nullptr;int sourceBegin=0,sourceLength=0;
        if(source){
            for(const auto& clip:project.clips)if(project.isVideo(clip.track)&&!project.asset(clip.asset).isImage()){asset=&project.asset(clip.asset);sourceBegin=floorFrame(clip.sourceIn).value;break;}
            require(asset,"Project contains no video source.");sourceLength=floorFrame(asset->duration).value;
            report["sourcePath"]=asset->path;report["sourceWindowBegin"]=sourceBegin;report["sourceLength"]=sourceLength;
        }
        const auto points=positions(project,source,sourceBegin,sourceLength);report["seekOrder"]=pointJson(points);report["seekCount"]=int(points.size());writeJson(resultPath,report);
        const auto factory=[&]{return source?nativeSourceGraph(*asset):projectGraph(project);};auto graph=factory();
        report["width"]=graph->profile.width();report["height"]=graph->profile.height();report["fpsNumerator"]=30;report["fpsDenominator"]=1;
        QJsonArray images;QImage firstImage;
        for(size_t index=0;index<points.size();++index){
            const int at=points[index];const auto image=picture(*graph,at);const auto name=QString("seek-%1-frame-%2.png").arg(index,3,10,QChar('0')).arg(at);
            require(image.save(directory.filePath(name)),"Cannot save image evidence.");
            images.append(QJsonObject{{"request",int(index)},{"frame",at},{"file",name},{"sha256",sha256(readFile(directory.filePath(name)))}});
            if(index==0)firstImage=image;report["images"]=images;writeJson(resultPath,report);
        }
        graph.reset();QJsonArray lifecycle;
        // No consumer is running here. This verifies graph/decoder teardown and
        // reopen only; playback cancel/close is measured by the preview CLI.
        for(int rebuild=0;rebuild<2;++rebuild){
            auto reopened=factory();const auto actual=picture(*reopened,points.front());int maximum=0;const auto rmse=imageRmse(firstImage,actual,maximum);reopened.reset();
            const bool passed=rmse<=1.0;lifecycle.append(QJsonObject{{"rebuild",rebuild},{"frame",points.front()},{"rgbRmse",rmse},{"maximumRgbDifference",maximum},{"passed",passed}});
            report["graphReopen"]=lifecycle;writeJson(resultPath,report);require(passed,"Reopened graph changed its output.");
        }
        report["audio"]=source?QJsonObject{{"captured",false},{"reason","Native-size source image capture disables audio; complete program PCM is captured separately."}}:capturePcm(project,directory);
        report["completed"]=true;report["passed"]=true;writeJson(resultPath,report);return report;
    }catch(const std::exception& error){report["error"]=QString::fromUtf8(error.what());writeJson(resultPath,report);throw;}
}
QJsonObject comparePcm(const QDir& expectedDir,const QDir& actualDir,const QJsonObject& expected,const QJsonObject& actual)
{
    require(expected["captured"].toBool()==actual["captured"].toBool(),"PCM capture coverage differs.");
    if(!expected["captured"].toBool())return {{"compared",false},{"passed",true}};
    require(expected["samplesPerChannel"]==actual["samplesPerChannel"]&&expected["frames"]==actual["frames"],"PCM lengths differ.");
    const auto a=readFile(expectedDir.filePath(expected["file"].toString())),b=readFile(actualDir.filePath(actual["file"].toString()));
    require(sha256(a)==expected["sha256"].toString()&&sha256(b)==actual["sha256"].toString(),"PCM artifact hash differs from capture report.");
    require(a.size()==b.size()&&a.size()>0&&a.size()%8==0,"PCM byte counts differ or are invalid.");
    std::array<double,2> squared{},power{},maximum{};const int samples=int(a.size()/8);
    for(int i=0;i<samples;++i)for(int channel=0;channel<2;++channel){
        float x=0,y=0;std::memcpy(&x,a.constData()+qsizetype(i)*8+channel*4,4);std::memcpy(&y,b.constData()+qsizetype(i)*8+channel*4,4);
        require(std::isfinite(x)&&std::isfinite(y),"Non-finite PCM comparison sample.");const double delta=double(x)-y;
        squared[size_t(channel)]+=delta*delta;power[size_t(channel)]+=double(x)*x;maximum[size_t(channel)]=std::max(maximum[size_t(channel)],std::abs(delta));
    }
    QJsonArray channels;bool passed=true;
    for(size_t channel=0;channel<2;++channel){const bool ok=maximum[channel]<=1e-6;passed&=ok;channels.append(QJsonObject{{"channel",int(channel)},
        {"zeroOffsetAbsoluteRmse",std::sqrt(squared[channel]/samples)},{"zeroOffsetNormalizedRmse",power[channel]>1e-12?std::sqrt(squared[channel]/power[channel]):0.},
        {"maximumAbsoluteDifference",maximum[channel]},{"referencePower",power[channel]},{"passed",ok}});}
    return {{"compared",true},{"passed",passed},{"samplesPerChannel",samples},{"comparisonShiftSamples",0},{"byteIdentical",a==b},{"channels",channels},
        {"tolerance","Decoder-mode-only lossless PCM: every sample at its original position has absolute error <=1e-6; no shift or gain correction."}};
}
QJsonObject compare(const QString& software,const QString& actual,const QString& output)
{
    require(!QFileInfo::exists(output),"Comparison report already exists.");const QDir a(software),b(actual);
    const auto expected=readJson(a.filePath("result.json")),current=readJson(b.filePath("result.json"));
    QJsonObject report{{"schema",1},{"completed",false},{"passed",false},{"referenceDirectory",a.absolutePath()},{"actualDirectory",b.absolutePath()},
        {"referenceMode",expected["requestedMode"]},{"actualMode",current["requestedMode"]},{"imageToleranceRgbRmse",1.0}};
    writeJson(output,report);
    try {
        require(expected["completed"].toBool()&&expected["passed"].toBool()&&current["completed"].toBool()&&current["passed"].toBool(),"Capture did not complete successfully.");
        require(expected["requestedMode"].toString()=="software","Reference must have been captured in software mode.");
        for(const auto* field:{"projectSha256","kind","seekOrder","width","height","fpsNumerator","fpsDenominator","sourcePath","sourceWindowBegin","sourceLength"})
            require(expected[field]==current[field],QString("Capture conditions differ: %1").arg(field));
        const auto expectedImages=expected["images"].toArray(),actualImages=current["images"].toArray();require(expectedImages.size()==actualImages.size()&&expectedImages.size()>=24,"Capture image count differs or is below 24 requests.");
        QJsonArray images;double worst=0;bool passed=true;
        for(qsizetype i=0;i<expectedImages.size();++i){const auto x=expectedImages[i].toObject(),y=actualImages[i].toObject();
            require(x["request"]==y["request"]&&x["frame"]==y["frame"],"Capture image coordinates differ.");
            const auto referencePath=a.filePath(x["file"].toString()),actualPath=b.filePath(y["file"].toString());
            require(sha256(readFile(referencePath))==x["sha256"].toString()&&sha256(readFile(actualPath))==y["sha256"].toString(),"Image artifact hash differs from capture report.");
            int maximum=0;const double rmse=imageRmse(QImage(referencePath),QImage(actualPath),maximum);const bool ok=rmse<=1.0;passed&=ok;worst=std::max(worst,rmse);
            images.append(QJsonObject{{"request",int(i)},{"frame",x["frame"]},{"rgbRmse",rmse},{"maximumRgbDifference",maximum},{"passed",ok},{"reference",referencePath},{"actual",actualPath}});
        }
        report["images"]=images;report["worstRgbRmse"]=worst;report["picturePassed"]=passed;writeJson(output,report);
        const auto audio=comparePcm(a,b,expected["audio"].toObject(),current["audio"].toObject());report["audio"]=audio;passed&=audio["passed"].toBool();
        report["completed"]=true;report["passed"]=passed;writeJson(output,report);return report;
    }catch(const std::exception& error){report["error"]=QString::fromUtf8(error.what());writeJson(output,report);throw;}
}
QJsonObject comparePreview(const QString& software,const QString& actual,const QString& output,bool sourceOptimization=false)
{
    require(!QFileInfo::exists(output),"Preview comparison report already exists.");
    const auto expected=readJson(software),current=readJson(actual);
    const QDir expectedDirectory(QFileInfo(software).absolutePath()),actualDirectory(QFileInfo(actual).absolutePath());
    QJsonObject report{{"schema",1},{"completed",false},{"passed",false},{"comparison","actual-painted-preview-rgb"},
        {"referenceReport",QFileInfo(software).absoluteFilePath()},{"actualReport",QFileInfo(actual).absoluteFilePath()},
        {"referenceReportSha256",sha256(readFile(software))},{"actualReportSha256",sha256(readFile(actual))},
        {"imageToleranceRgbRmse",sourceOptimization?0.0:1.0},{"preview","960x540"},
        {"coverage","Source first open, program first open, 24 fixed seeks and 3 drag endpoints. Advancing playback/resume frames are not paired across processes."}};
    writeJson(output,report);
    try {
        require(expected["status"].toString()=="success"&&current["status"].toString()=="success","Preview benchmark did not complete successfully.");
        require(expected["preview"].toString()=="960x540"&&current["preview"].toString()=="960x540","Preview dimensions differ from the fixed benchmark.");
        require(expected["requestedHwaccel"].isString()&&expected["requestedHwaccel"].toString().isEmpty(),"Preview reference must request software decoding.");
        require(current["requestedHwaccel"].isString()&&current["requestedHwaccel"].toString()==(sourceOptimization?QString():QString("cuda")),
            "Preview candidate decoder does not match the comparison protocol.");
        for(const auto* field:{"source","project","fixedSeekTargets"})require(!expected[field].isUndefined()&&expected[field]==current[field],QString("Preview conditions differ: %1").arg(field));
        const auto planned=expected["fixedSeekTargets"].toArray();require(planned.size()==24,"Preview seek plan must contain exactly 24 requests.");
        QJsonArray images;double worst=0;bool passed=true;
        const auto coordinate=[](const QJsonObject& entry,const char* field){
            const auto value=entry[field];const auto integer=value.toInteger(-1);
            require(value.isDouble()&&integer>=0&&value.toDouble()==double(integer),QString("Invalid preview coordinate: %1").arg(field));return integer;
        };
        const auto pair=[&](const QString& group,int index,const QJsonObject& x,const QJsonObject& y){
            const auto target=coordinate(x,"target");require(target==coordinate(y,"target"),"Preview request targets differ.");
            for(const auto& entry:{x,y}){
                require(coordinate(entry,"position")==target,"Saved preview position does not match its requested target.");
                // Versions and serials are process-local. Validate each request
                // independently; never require numbers to match across runs.
                require(coordinate(entry,"version")>0&&coordinate(entry,"version")==coordinate(entry,"requestVersion")&&coordinate(entry,"serial")>0,"Saved preview frame does not belong to the requested version.");
                require(entry["advancing"].isBool()&&!entry["advancing"].toBool(),"Advancing playback frames cannot be paired as exact preview targets.");
                require(entry["imageWidth"].toInt()==960&&entry["imageHeight"].toInt()==540,"Saved preview metadata is not 960x540.");
            }
            const auto expectedName=x["imagePath"].toString(),actualName=y["imagePath"].toString();require(!expectedName.isEmpty()&&!actualName.isEmpty(),"Preview PNG path is missing.");
            const auto referencePath=QDir::isAbsolutePath(expectedName)?expectedName:expectedDirectory.filePath(expectedName);
            const auto actualPath=QDir::isAbsolutePath(actualName)?actualName:actualDirectory.filePath(actualName);
            require(sha256(readFile(referencePath))==x["imageSha256"].toString()&&sha256(readFile(actualPath))==y["imageSha256"].toString(),"Preview PNG changed since the measured presentation.");
            const QImage a(referencePath),b(actualPath);require(a.size()==QSize(960,540)&&b.size()==QSize(960,540),"Preview PNG dimensions differ from the benchmark.");
            int maximum=0;const double rmse=imageRmse(a,b,maximum);const bool ok=rmse<=(sourceOptimization?0.0:1.0);passed&=ok;worst=std::max(worst,rmse);
            images.append(QJsonObject{{"group",group},{"index",index},{"target",target},{"rgbRmse",rmse},{"maximumRgbDifference",maximum},
                {"passed",ok},{"reference",referencePath},{"actual",actualPath},{"referenceSerial",x["serial"]},{"actualSerial",y["serial"]}});
            report["images"]=images;report["worstRgbRmse"]=worst;report["pairedImages"]=images.size();writeJson(output,report);
        };
        for(const auto* group:{"sourceFirstOpen","projectFirstOpen"}){
            require(expected[group].isObject()&&current[group].isObject(),QString("Missing preview first-open sample: %1").arg(group));
            pair(QString::fromLatin1(group),0,expected[group].toObject(),current[group].toObject());
        }
        if(sourceOptimization){
            const auto x=expected["knownSourceOpens"].toArray(),y=current["knownSourceOpens"].toArray();
            require(x.size()==3&&y.size()==3,"Known-source reopen count differs.");
            for(int i=0;i<3;++i)pair("knownSourceOpens",i,x[i].toObject(),y[i].toObject());
        }
        for(const auto* group:{"seeks","drags"}){
            const auto x=expected[group].toArray(),y=current[group].toArray();const bool seeks=QString::fromLatin1(group)=="seeks";const int count=seeks?24:3;
            require(x.size()==count&&y.size()==count,QString("Preview sample count differs: %1").arg(group));
            for(int i=0;i<count;++i){
                const auto a=x[i].toObject(),b=y[i].toObject();
                if(seeks)require(coordinate(a,"target")==planned[i].toInteger(-1),"Preview seek differs from the fixed plan.");
                else require(a["path"].isArray()&&!a["path"].toArray().isEmpty()&&a["path"]==b["path"],"Preview drag paths differ.");
                pair(QString::fromLatin1(group),i,a,b);
            }
        }
        report["completed"]=true;report["picturePassed"]=passed;report["passed"]=passed;writeJson(output,report);return report;
    }catch(const std::exception& error){report["error"]=QString::fromUtf8(error.what());writeJson(output,report);throw;}
}
QJsonObject lifecycleExport(const QString& projectPath,const QString& output,const QString& action)
{
    require(action=="cancel"||action=="destroy","Export lifecycle action must be cancel or destroy.");
    require(!QFileInfo::exists(output),"Export lifecycle directory already exists.");require(QDir().mkpath(output),"Cannot create lifecycle directory.");
    const QDir directory(QFileInfo(output).absoluteFilePath());const auto resultPath=directory.filePath("result.json");
    const auto target=directory.filePath("interrupted.mp4"),sentinelPath=directory.filePath("safety-sentinel.bin");
    const QByteArray sentinelBytes("Unrelated evidence must survive export cleanup.\n");
    {QFile sentinel(sentinelPath);require(sentinel.open(QIODevice::WriteOnly|QIODevice::NewOnly)&&sentinel.write(sentinelBytes)==sentinelBytes.size()&&sentinel.flush(),"Cannot create cleanup sentinel.");}
    QJsonObject report{{"schema",1},{"completed",false},{"passed",false},{"action",action},{"target",target},{"deadlineMs",15000},
        {"projectFile",QFileInfo(projectPath).absoluteFilePath()},{"projectSha256",sha256(readFile(projectPath))},
        {"requestedHwaccel",qEnvironmentVariable("MLT_AVFORMAT_HWACCEL")},{"requestedDevice",qEnvironmentVariable("MLT_AVFORMAT_HWACCEL_DEVICE")},
        {"hardwareVerified",false},{"hardwareVerification","External firstHardwareFrame evidence must precede interruption; killed workers need not emit their final decoder summary."}};
    writeJson(resultPath,report);
    try {
        const auto project=Project::load(projectPath);require(project.length().value>=900,"Lifecycle export needs at least the 30-second benchmark project.");
        QElapsedTimer clock;clock.start();QEventLoop loop;QTimer deadline;deadline.setSingleShot(true);
        bool queued=false,interrupted=false,timedOut=false;int progressAtInterruption=-1,doneCalls=0;QString error,targetFromDone,diagnostic;
        auto task=std::make_unique<Export>();
        QObject::connect(task.get(),&Export::progress,&loop,[&](int percent){
            if(percent<1||queued)return;queued=true;progressAtInterruption=percent;
            // Never destroy an Export inside the QProcess readyRead/progress
            // callback stack; defer interruption to the event loop.
            QTimer::singleShot(0,&loop,[&]{
                try {
                    if(!task||!task->running()){error="Export finished before interruption could run.";loop.quit();return;}
                    interrupted=true;report["interruptionMs"]=double(clock.nsecsElapsed())/1e6;
                    if(action=="destroy"){task.reset();loop.quit();}else task->cancel();
                }catch(const std::exception& failure){error=QString::fromUtf8(failure.what());loop.quit();}
            });
        });
        QObject::connect(task.get(),&Export::done,&loop,[&](const QString& finishedTarget,const QString& failure){
            ++doneCalls;targetFromDone=finishedTarget;report["doneError"]=failure;loop.quit();
        });
        QObject::connect(&deadline,&QTimer::timeout,&loop,[&]{timedOut=true;error="Export lifecycle deadline exceeded 15 seconds.";loop.quit();});
        task->start(project,target,{{0},project.length()},"h264_nvenc",std::nullopt,std::nullopt,H264Quality::Current,ExportContainer::Mp4);
        diagnostic=task->diagnosticPath();report["diagnostic"]=diagnostic;writeJson(resultPath,report);
        deadline.start(15000);loop.exec();deadline.stop();
        // Also clean up after deadline/failure. An outer isolated-process timeout
        // bounds a pathological destructor wait; this harness never abandons
        // ownership of a running export just to claim a successful timeout.
        task.reset();report["elapsedMs"]=double(clock.nsecsElapsed())/1e6;report["timedOut"]=timedOut||clock.elapsed()>15000;
        report["interrupted"]=interrupted;report["progressAtInterruption"]=progressAtInterruption;report["doneCalls"]=doneCalls;report["doneTarget"]=targetFromDone;
        report["targetAbsent"]=!QFileInfo::exists(target);report["sentinelUnchanged"]=readFile(sentinelPath)==sentinelBytes;
        auto temporary=directory.entryList({".localcut-*"},QDir::Dirs|QDir::Hidden|QDir::NoDotAndDotDot);temporary.removeAll(".localcut-exports"); // Retained diagnostic reports are not temporary media.
        report["remainingTemporaryDirectories"]=QJsonArray::fromStringList(temporary);
        const auto trace=readJson(diagnostic);report["exportStatus"]=trace["status"];report["exportTrace"]=trace;
        bool encoded=false;for(const auto& value:trace["phases"].toArray())if(value.toObject()["name"].toString()=="encode")encoded=true;
        report["encodePhaseObserved"]=encoded;writeJson(resultPath,report);
        require(error.isEmpty(),error);require(!report["timedOut"].toBool(),"Export lifecycle exceeded its 15-second deadline.");
        require(interrupted&&progressAtInterruption>=1&&encoded&&trace["terminatedPhase"].toString()=="encode","Interruption did not happen during an active encoding phase.");
        require(action=="destroy"?doneCalls==0:doneCalls==1,"Unexpected completion callback count during interruption.");
        require(targetFromDone.isEmpty()&&report["targetAbsent"].toBool(),"Interrupted export committed a target.");
        require(trace["status"].toString()=="cancelled"&&!trace["retainedStagedFile"].toBool(),"Export cancellation did not finish cleanly.");
        require(temporary.isEmpty()&&report["sentinelUnchanged"].toBool(),"Export cleanup left temporary media or changed unrelated evidence.");
        const auto settings=trace["settings"].toObject();
        require(settings["vcodec"].toString()=="h264_nvenc"&&settings["preset"].toString()=="p5"&&settings["quality"].toInt()==20&&settings["container"].toString()=="mp4"&&settings["audioBitrate"].toInt()==320000,"Export lifecycle settings differ from the fixed comparison.");
        report["completed"]=true;report["passed"]=true;writeJson(resultPath,report);return report;
    }catch(const std::exception& failure){report["error"]=QString::fromUtf8(failure.what());writeJson(resultPath,report);throw;}
}
}
int main(int argc,char** argv)
{
    QApplication app(argc,argv);
    try {
        const auto args=app.arguments();require(args.size()>=2,"Usage: decode-correctness capture <project> <new-dir> <software|cuda> [--source] | compare <software-dir> <actual-dir> <new-report.json> | compare-preview <software-report.json> <cuda-report.json> <new-report.json> | lifecycle-export <project> <new-dir> <cancel|destroy>");
        if(args[1]=="--render"){Runtime runtime;return renderProject(args);}
        QJsonObject report;
        if(args[1]=="capture"){
            require(args.size()==5||(args.size()==6&&args[5]=="--source"),"Invalid capture arguments.");Runtime runtime;report=capture(args[2],args[3],args[4],args.size()==6);
        }else if(args[1]=="compare"){
            require(args.size()==5,"Invalid compare arguments.");report=compare(args[2],args[3],args[4]);
        }else if(args[1]=="compare-preview"||args[1]=="compare-source-preview"){
            require(args.size()==5,"Invalid compare-preview arguments.");report=comparePreview(args[2],args[3],args[4],args[1]=="compare-source-preview");
        }else if(args[1]=="lifecycle-export"){
            require(args.size()==5,"Invalid lifecycle-export arguments.");Runtime runtime;report=lifecycleExport(args[2],args[3],args[4]);
        }else require(false,"Unknown command.");
        const bool passed=report["passed"].toBool();std::printf("%s: decode correctness %s\n",passed?"PASS":"FAIL",qPrintable(args[1]));return passed?0:1;
    }catch(const std::exception& error){std::fprintf(stderr,"FAIL: %s\n",error.what());return 1;}
}
