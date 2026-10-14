#include "Export.h"
#include "Graph.h"
#include "Validation.h"
#include "media/Probe.h"
#include <QCoreApplication>
#include <QDir>
#include <QFileInfo>
#include <QJsonDocument>
#include <QJsonArray>
#include <QDebug>
#include <QPointer>
#include <cstdio>

namespace cut {
namespace {
struct ProgressContext{int start=0,length=1,last=-1;};
void rendered(mlt_properties,void* object,mlt_event_data event) noexcept
{
    auto& progress=*static_cast<ProgressContext*>(object);
    auto frame=mlt_event_data_to_frame(event);
    const int percent=std::clamp(mlt_frame_get_position(frame)*100/progress.length,0,99);
    if(percent!=progress.last){
        if(progress.last<0)exportDetail("workerFirstFrameContext",exportProcessContext());
        progress.last=percent;exportProgress(percent);
    }
}
}
static int renderImpl(const QStringList& args)
{
    require(args.size()>=8&&(args.size()-8)%2==0,"导出子进程参数无效。");
    std::optional<int> experimentalH264Threads,nvencCq;
    std::optional<QString> nvencPreset;
    for(int index=8;index<args.size();index+=2) {
        const auto name=args[index],value=args[index+1];
        if(name=="--encoder-threads") {
            bool ok=false;const int threads=value.toInt(&ok);
            require(ok&&!experimentalH264Threads,"导出线程实验参数无效或重复。");experimentalH264Threads=threads;
        } else if(name=="--nvenc-cq") {
            bool ok=false;const int cq=value.toInt(&ok);
            require(ok&&!nvencCq,"NVENC CQ 参数无效或重复。");nvencCq=cq;
        } else if(name=="--nvenc-preset") {
            require(!nvencPreset,"NVENC preset 参数重复。");nvencPreset=value;
        } else require(false,"导出子进程参数无效："+name);
    }
    require(nvencCq.has_value()==nvencPreset.has_value(),"NVENC CQ 和 preset 必须同时指定。");
    const auto h264NvencSettings=nvencCq?std::optional<NvencSettings>(NvencSettings{*nvencCq,*nvencPreset}):std::nullopt;
    const QString codec=args[6];
    const int videoThreads=exportVideoThreads(codec,experimentalH264Threads);
    const auto nvenc=exportNvencSettings(codec,h264NvencSettings);
    if(args[7]=="--managed-worker") {
        char token[8]{};
        require(std::fgets(token,sizeof(token),stdin)&&QByteArray(token).trimmed()=="go","导出启动已取消。");
    }
    exportDetail("workerStartContext",exportProcessContext());
    const auto project=Project::load(args[2]);
    bool okStart=false,okEnd=false;
    const int start=args[4].toInt(&okStart),end=args[5].toInt(&okEnd);
    require(okStart&&okEnd&&start>=0&&end>start&&end<=project.length().value,"导出范围无效。");
    const auto output=args[3];require(!QFileInfo::exists(output),"导出临时目标已存在。");
    auto graph=projectGraph(project);
    auto cut=std::unique_ptr<Mlt::Producer>(graph->root->cut(start,end-1));
    require(cut&&cut->is_valid(),"构建范围导出图失败。");
    cut->set_speed(1);cut->set("eof","pause");
    std::unique_ptr<NvencEvidence> nvencEvidence; // Declared before the consumer: survives its teardown.
    Mlt::Consumer consumer(graph->profile,"avformat",output.toUtf8().constData());
    require(consumer.is_valid(),"MLT avformat 导出插件不可用。");
    consumer.set("vcodec",codec.toUtf8().constData());consumer.set("acodec","aac");
    consumer.set("ab","192k");consumer.set("pix_fmt","yuv420p");consumer.set("f","matroska");
    consumer.set("ar",48000);consumer.set("ac",2);consumer.set("channels",2);consumer.set("frequency",48000);
    consumer.set("color_primaries",1);consumer.set("color_trc",1);consumer.set("colorspace",709);
    consumer.set("color_range","tv");
    consumer.set("real_time",-2);consumer.set("threads",2);consumer.set("terminate_on_pause",1);
    // MLT applies unprefixed threads to audio as well. Only vthreads overrides
    // the video AVCodecContext, keeping AAC, decoding and MLT scheduling fixed.
    if(codec=="libx264")consumer.set("vthreads",videoThreads);
    if(codec=="libx264"){consumer.set("crf",18);consumer.set("preset","fast");}
    else if(codec=="h264_nvenc") {
        consumer.set("cq",nvenc.cq);consumer.set("preset",nvenc.preset.toUtf8().constData());
        consumer.set("rc","vbr");consumer.set("tune","hq");consumer.set("multipass","disabled");consumer.set("vb",0);
        // Install after graph/consumer creation: MLT initializes FFmpeg logging on its first service.
        nvencEvidence=std::make_unique<NvencEvidence>();
    } else {consumer.set("cq",20);consumer.set("preset","p4");}
    exportDetail("workerConfiguration",QJsonObject{{"vcodec",codec},
        {"consumerThreads",consumer.get_int("threads")},
        {"videoEncoderThreads",consumer.get_int(codec=="libx264"?"vthreads":"threads")},
        {"videoThreadProperty",codec=="libx264"?"vthreads":"threads"},
        {"real_time",consumer.get_int("real_time")},{"decoderThreads",2},
        {"qualityMode",codec=="libx264"?"crf":"cq"},
        {"quality",consumer.get_int(codec=="libx264"?"crf":"cq")},
        {"preset",QString::fromUtf8(consumer.get("preset"))},
        {"nvencRateControl",codec=="h264_nvenc"?QJsonValue(QString::fromUtf8(consumer.get("rc"))):QJsonValue(QJsonValue::Null)},
        {"nvencTune",codec=="h264_nvenc"?QJsonValue(QString::fromUtf8(consumer.get("tune"))):QJsonValue(QJsonValue::Null)},
        {"nvencMultipass",codec=="h264_nvenc"?QJsonValue(QString::fromUtf8(consumer.get("multipass"))):QJsonValue(QJsonValue::Null)}});
    ProgressContext progress{start,end-start,-1};
    std::unique_ptr<Mlt::Event> listener(consumer.listen("consumer-frame-show",&progress,&rendered));
    require(listener&&listener->is_valid(),"导出进度回调不可用。");
    require(consumer.connect(*cut)==0,"连接导出图失败。");
    exportStage("encode");
    const int consumerResult=consumer.run();
    if(nvencEvidence) {
        const auto evidence=nvencEvidence->result();exportDetail("encoderEvidence",evidence);
        const auto actual=evidence["encoderOptionsAtClose"].toObject();
        require(evidence["available"].toBool()&&evidence["acceptedSendCallsAtClose"].toInteger()>=end-start,
            "H.264 NVENC 未完成真实硬件编码，请检查 NVIDIA 驱动及硬件编码支持；没有切换编码器。");
        require(actual["cq"].toDouble(-1)==nvenc.cq&&actual["presetName"]==nvenc.preset&&
                actual["rcName"]=="vbr"&&actual["tuneName"]=="hq"&&actual["multipassName"]=="disabled",
            "H.264 NVENC 编码器实际配置与请求不符。");
    }
    require(consumerResult==0,"MLT 导出 consumer 失败。");
    exportStage("frame_count");
    exportDetail("workerEncodedContext",exportProcessContext());
    if(codec=="libx264") {
        const auto evidence=exportH264Evidence(output);exportDetail("encoderEvidence",evidence);
        require(evidence["available"].toBool()&&evidence["threads"].toInt()==videoThreads,
            "H.264 软件编码未获得匹配的实际线程参数证据。");
    }
    // Validate in this disposable process, never on the editor UI thread.
    const int timeoutMs=validationTimeoutMs({end-start});
    try {
        const auto probe=runValidationProcess(mediaTool("ffprobe"),{"-v","error","-count_frames","-show_streams","-show_format","-of","json",output},timeoutMs);
        exportDetail("outputProbe",QJsonDocument::fromJson(probe).object());
        auto streams=QJsonDocument::fromJson(probe).object()["streams"].toArray();
        bool video=false,audio=false;
        for(const auto& item:streams){auto stream=item.toObject();
            if(stream["codec_type"]=="video") video=stream["codec_name"]==(codec=="av1_nvenc"?"av1":"h264")
                &&stream["nb_read_frames"].toString().toInt()==end-start
                && stream["width"].toInt()==1920&&stream["height"].toInt()==1080
                && stream["pix_fmt"].toString()=="yuv420p"&&stream["color_space"].toString()=="bt709"
                && stream["color_transfer"].toString()=="bt709"&&stream["color_primaries"].toString()=="bt709";
            if(stream["codec_type"]=="audio") audio=stream["channels"].toInt()==2&&stream["sample_rate"].toString()=="48000";
        }
        require(video&&audio,"导出文件的帧数、尺寸或音频规格不正确。");
        exportStage("decode_check");
        runValidationProcess(mediaTool("ffmpeg"),{"-v","error","-xerror","-i",output,"-f","null","NUL"},timeoutMs);
    }catch(const ValidationTimeout& error){
        exportWorkerEnd("timeout");std::fprintf(stderr,"%s\n",error.what());return validationTimeoutExitCode;
    }
    exportWorkerEnd("complete");return 0;
}
int renderProject(const QStringList& args)
{
    try { return renderImpl(args); }
    catch(const std::exception& error) {
        exportWorkerEnd("failed");std::fprintf(stderr,"%s\n",error.what());return 1;
    }
}
Export::Export(QObject* parent):QObject(parent)
{
    cleanup_.setInterval(20);
    connect(&cleanup_,&QTimer::timeout,this,&Export::finish);
    connect(&process_,&QProcess::started,this,[this]{
        if(cancelled_){process_.kill();return;}
        try{job_->attach(process_.processId());process_.write("go\n");process_.closeWriteChannel();}
        catch(const std::exception& e){errors_+=e.what();process_.kill();}
    });
    connect(&process_,&QProcess::readyReadStandardOutput,this,[this]{readOutput();});
    connect(&process_,&QProcess::readyReadStandardError,this,[this]{errors_+=process_.readAllStandardError();if(errors_.size()>65536)errors_=errors_.right(65536);});
    connect(&process_,&QProcess::errorOccurred,this,[this](QProcess::ProcessError error){
        if(error==QProcess::FailedToStart){
            finalError_="导出程序无法启动："+process_.errorString();finalStatus_=cancelled_?"cancelled":"failed";
            beginCleanup(finalStatus_);finish();
        }
    });
    connect(&process_,&QProcess::finished,this,[this](int code,QProcess::ExitStatus status){
        readOutput();errors_+=process_.readAllStandardError();
        finalStatus_=cancelled_?"cancelled":"failed";
        if(cancelled_)finalError_="导出已取消。";
        else if(code==validationTimeoutExitCode&&status==QProcess::NormalExit){
            retained_=true;finalStatus_="timeout";
            finalError_="导出检查超时，未验证文件已保留，尚未提交正式输出："+staged_+"\n"+QString::fromUtf8(errors_);
        }
        else if(code!=0||status!=QProcess::NormalExit)finalError_="导出失败："+QString::fromUtf8(errors_);
        else {
            trace_->phase("commit");emit stageChanged("正在提交");
            if(QFile::rename(staged_,target_))finalStatus_="success";
            else {retained_=true;finalError_="输出检查通过，但提交正式文件失败（目标可能已存在）；临时文件保留在："+staged_;}
        }
        trace_->detail("workerExit",QJsonObject{{"code",code},{"crashed",status==QProcess::CrashExit}});
        beginCleanup(finalStatus_=="success"?"complete":finalStatus_);finish();
    });
}
void Export::readOutput(bool notify)
{
    output_+=process_.readAllStandardOutput();
    while(output_.contains('\n')){
        const auto at=output_.indexOf('\n');const auto line=output_.left(at).trimmed();output_.remove(0,at+1);
        if(!trace_||cancelled_)continue;
        if(line.startsWith("progress=")){if(notify)emit progress(std::clamp(line.mid(9).toInt(),0,99));continue;}
        if(!line.startsWith("event="))continue;
        const auto event=QJsonDocument::fromJson(line.mid(6)).object();const auto type=event["type"].toString();
        if(type=="phase"){
            const auto name=event["name"].toString();
            if(name!="encode"&&name!="frame_count"&&name!="decode_check")continue;
            trace_->phase(name,event["clockMs"].toInteger());
            if(notify)emit stageChanged(name=="encode"?"正在编码":"正在校验");
        }else if(type=="detail") {
            const auto key=event["key"].toString();
            if(key=="workerStartContext"||key=="workerFirstFrameContext"||key=="workerEncodedContext"||key=="workerConfiguration"||key=="encoderEvidence"||key=="outputProbe")trace_->detail(key,event["value"]);
        }else if(type=="end"){
            const auto result=event["result"].toString();
            if(result!="complete")trace_->detail("terminatedPhase",trace_->currentPhase());
            trace_->phase("worker_exit",event["clockMs"].toInteger(),result);
        }
    }
}
void Export::beginCleanup(const QString& result)
{
    if(trace_&&trace_->currentPhase()!="cleanup"){
        if(result!="complete"&&trace_->currentPhase()!="worker_exit")trace_->detail("terminatedPhase",trace_->currentPhase());
        trace_->phase("cleanup",-1,trace_->currentPhase()=="worker_exit"?"complete":result);
    }
    if(temporary_&&retained_)temporary_->setAutoRemove(false);
}
Export::~Export()
{
    // Disconnect while members still exist, then stop the entire owned process tree.
    cleanup_.stop();
    QObject::disconnect(&process_,nullptr,this,nullptr);
    QObject::disconnect(&cleanup_,nullptr,this,nullptr);
    if(busy_&&finalStatus_.isEmpty()){
        readOutput(false);cancelled_=true;finalStatus_="cancelled";finalError_="导出对象已销毁。";beginCleanup("cancelled");
    }
    if(job_){
        try{job_->terminate();}
        catch(const std::exception& error){
            qWarning("导出析构无法终止进程树：%s",error.what());retained_=true;
        }
    }
    if(process_.state()!=QProcess::NotRunning){
        process_.kill();
        if(process_.state()!=QProcess::NotRunning&&!process_.waitForFinished(-1)){
            qWarning().noquote()<<"导出析构等待进程失败："<<process_.errorString();retained_=true;
        }
    }
    if(job_){
        try{job_->waitForFinished();}
        catch(const std::exception& error){qWarning("导出析构无法确认进程树退出：%s",error.what());retained_=true;}
    }
    if(temporary_&&retained_)temporary_->setAutoRemove(false);
    job_.reset();temporary_.reset();
    if(busy_&&trace_)trace_->end(finalStatus_,finalError_,retained_);
}
void Export::finish()
{
    // Do not remove temporary media while owned validators are still alive.
    try {
        if(job_&&job_->active()){job_->terminate();cleanup_.start();return;}
    }catch(const std::exception& e){
        finalError_+="\n"+QString::fromUtf8(e.what());finalStatus_="failed";retained_=true;
        if(temporary_)temporary_->setAutoRemove(false);
    }
    cleanup_.stop();job_.reset();temporary_.reset();
    trace_->end(finalStatus_,finalError_,retained_);
    // A progress receiver must not replace this task before its done signal.
    QPointer<Export> guard(this);
    if(finalStatus_=="success")emit progress(100);
    if(!guard)return;
    busy_=false;
    emit done(finalStatus_=="success"?target_:QString(),finalError_);
}
void Export::start(const Project& project,const QString& target,Range range,const QString& codec,
                   std::optional<int> experimentalH264Threads,std::optional<NvencSettings> h264NvencSettings)
{
    require(!running(),"已有导出任务正在执行。");project.validate();
    require(range.valid()&&range.end<=project.length(),"导出范围无效。");
    exportVideoThreads(codec,experimentalH264Threads);
    exportNvencSettings(codec,h264NvencSettings);
    target_=QFileInfo(target).absoluteFilePath();
    require(!QFileInfo::exists(target_),"目标已存在，请选择新的文件名。");
    for(const auto& a:project.assets)require(QFileInfo(a.path).absoluteFilePath().compare(target_,Qt::CaseInsensitive)!=0,"不能覆盖源素材。");
    temporary_=std::make_unique<QTemporaryDir>(QFileInfo(target_).absolutePath()+"/.localcut-XXXXXX");
    require(temporary_->isValid(),"无法创建导出临时目录。");
    const auto snapshot=temporary_->filePath("snapshot.json");staged_=temporary_->filePath("render.mkv");
    cancelled_=false;retained_=false;errors_.clear();output_.clear();finalError_.clear();finalStatus_.clear();
    trace_.reset();
    try {
        trace_=std::make_unique<ExportTrace>(project,target_,staged_,range,codec,experimentalH264Threads,h264NvencSettings);
        project.save(snapshot);job_=std::make_unique<ProcessJob>();
        process_.setProgram(QCoreApplication::applicationFilePath());
        QStringList arguments{"--render",snapshot,staged_,QString::number(range.start.value),QString::number(range.end.value),codec,"--managed-worker"};
        if(experimentalH264Threads)arguments<<"--encoder-threads"<<QString::number(*experimentalH264Threads);
        if(h264NvencSettings)arguments<<"--nvenc-cq"<<QString::number(h264NvencSettings->cq)<<"--nvenc-preset"<<h264NvencSettings->preset;
        process_.setArguments(arguments);
        busy_=true;emit progress(0);emit stageChanged("正在准备");process_.start();
    }catch(const std::exception& error){
        beginCleanup("failed");job_.reset();temporary_.reset();
        busy_=false;if(trace_)trace_->end("failed",QString::fromUtf8(error.what()),false);throw;
    }
}
void Export::cancel()
{
    if(!busy_||cancelled_||finalStatus_=="success")return;
    readOutput();cancelled_=true;beginCleanup("cancelled");emit stageChanged("正在取消");
    try{if(job_)job_->terminate();}catch(const std::exception& e){errors_+=e.what();}
    if(process_.state()!=QProcess::NotRunning)process_.kill();
}
}
