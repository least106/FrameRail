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
#include <cstdio>

namespace cut {
namespace {
struct ProgressContext{int start=0,length=1,last=-1;};
void rendered(mlt_properties,void* object,mlt_event_data event) noexcept
{
    auto& progress=*static_cast<ProgressContext*>(object);
    auto frame=mlt_event_data_to_frame(event);
    const int percent=std::clamp(mlt_frame_get_position(frame)*100/progress.length,0,99);
    if(percent!=progress.last){progress.last=percent;std::printf("progress=%d\n",percent);std::fflush(stdout);}
}
}
int renderProject(const QStringList& args)
{
    require(args.size()==8,"导出子进程参数无效。");
    if(args[7]=="--managed-worker") {
        char token[8]{};
        require(std::fgets(token,sizeof(token),stdin)&&QByteArray(token).trimmed()=="go","导出启动已取消。");
    }
    const auto project=Project::load(args[2]);
    bool okStart=false,okEnd=false;
    const int start=args[4].toInt(&okStart),end=args[5].toInt(&okEnd);
    const QString codec=args[6];
    require(okStart&&okEnd&&start>=0&&end>start&&end<=project.length().value,"导出范围无效。");
    require(codec=="libx264"||codec=="av1_nvenc", "导出编码器不受支持。");
    const auto output=args[3];require(!QFileInfo::exists(output),"导出临时目标已存在。");
    auto graph=projectGraph(project);
    auto cut=std::unique_ptr<Mlt::Producer>(graph->root->cut(start,end-1));
    require(cut&&cut->is_valid(),"构建范围导出图失败。");
    cut->set_speed(1);cut->set("eof","pause");
    Mlt::Consumer consumer(graph->profile,"avformat",output.toUtf8().constData());
    require(consumer.is_valid(),"MLT avformat 导出插件不可用。");
    consumer.set("vcodec",codec.toUtf8().constData());consumer.set("acodec","aac");
    consumer.set("ab","192k");consumer.set("pix_fmt","yuv420p");consumer.set("f","matroska");
    consumer.set("ar",48000);consumer.set("ac",2);consumer.set("channels",2);consumer.set("frequency",48000);
    consumer.set("color_primaries",1);consumer.set("color_trc",1);consumer.set("colorspace",709);
    consumer.set("color_range","tv");
    consumer.set("real_time",-2);consumer.set("threads",2);consumer.set("terminate_on_pause",1);
    if(codec=="libx264"){consumer.set("crf",18);consumer.set("preset","fast");}
    else {consumer.set("cq",20);consumer.set("preset","p4");}
    ProgressContext progress{start,end-start,-1};
    std::unique_ptr<Mlt::Event> listener(consumer.listen("consumer-frame-show",&progress,&rendered));
    require(listener&&listener->is_valid(),"导出进度回调不可用。");
    require(consumer.connect(*cut)==0,"连接导出图失败。");
    require(consumer.run()==0,"MLT 导出 consumer 失败。");
    // Validate in this disposable process, never on the editor UI thread.
    const int timeoutMs=validationTimeoutMs({end-start});
    try {
        const auto probe=runValidationProcess(mediaTool("ffprobe"),{"-v","error","-count_frames","-show_streams","-of","json",output},timeoutMs);
        auto streams=QJsonDocument::fromJson(probe).object()["streams"].toArray();
        bool video=false,audio=false;
        for(const auto& item:streams){auto stream=item.toObject();
            if(stream["codec_type"]=="video") video=stream["nb_read_frames"].toString().toInt()==end-start
                && stream["width"].toInt()==1920&&stream["height"].toInt()==1080
                && stream["pix_fmt"].toString()=="yuv420p"&&stream["color_space"].toString()=="bt709"
                && stream["color_transfer"].toString()=="bt709"&&stream["color_primaries"].toString()=="bt709";
            if(stream["codec_type"]=="audio") audio=stream["channels"].toInt()==2&&stream["sample_rate"].toString()=="48000";
        }
        require(video&&audio,"导出文件的帧数、尺寸或音频规格不正确。");
        runValidationProcess(mediaTool("ffmpeg"),{"-v","error","-xerror","-i",output,"-f","null","NUL"},timeoutMs);
    }catch(const ValidationTimeout& error){
        std::fprintf(stderr,"%s\n",error.what());return validationTimeoutExitCode;
    }
    std::printf("progress=100\n");std::fflush(stdout);return 0;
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
    connect(&process_,&QProcess::readyReadStandardOutput,this,[this]{
        output_+=process_.readAllStandardOutput();
        while(output_.contains('\n')){auto at=output_.indexOf('\n');auto line=output_.left(at).trimmed();output_.remove(0,at+1);
            if(line.startsWith("progress="))emit progress(line.mid(9).toInt());}
    });
    connect(&process_,&QProcess::readyReadStandardError,this,[this]{errors_+=process_.readAllStandardError();if(errors_.size()>65536)errors_=errors_.right(65536);});
    connect(&process_,&QProcess::errorOccurred,this,[this](QProcess::ProcessError error){
        if(error==QProcess::FailedToStart){finalError_="导出程序无法启动："+process_.errorString();finish();}
    });
    connect(&process_,&QProcess::finished,this,[this](int code,QProcess::ExitStatus status){
        QString error;
        if(cancelled_)error="导出已取消。";
        else if(code==validationTimeoutExitCode&&status==QProcess::NormalExit){
            temporary_->setAutoRemove(false);
            error="导出检查超时，未验证文件已保留，尚未提交正式输出："+staged_+"\n"+QString::fromUtf8(errors_);
        }
        else if(code!=0||status!=QProcess::NormalExit)error="导出失败："+QString::fromUtf8(errors_);
        else if(!QFile::rename(staged_,target_))error="输出检查通过，但提交正式文件失败（目标可能已存在）；临时文件保留在："+staged_;
        if(!error.isEmpty()&&!cancelled_&&code==0&&status==QProcess::NormalExit)temporary_->setAutoRemove(false);
        finalError_=error;finish();
    });
}
Export::~Export()
{
    // QProcess waits and emits signals from its destructor. Disconnect while
    // every member is still alive, then stop the entire owned process tree.
    cleanup_.stop();
    QObject::disconnect(&process_,nullptr,this,nullptr);
    QObject::disconnect(&cleanup_,nullptr,this,nullptr);
    if(job_){
        try{job_->terminate();}
        catch(const std::exception& error){
            qWarning("导出析构无法终止进程树：%s",error.what());
            if(temporary_)temporary_->setAutoRemove(false);
        }
    }
    if(process_.state()!=QProcess::NotRunning){
        process_.kill();
        if(process_.state()!=QProcess::NotRunning&&!process_.waitForFinished(-1)){
            qWarning().noquote()<<"导出析构等待进程失败："<<process_.errorString();
            if(temporary_)temporary_->setAutoRemove(false);
        }
    }
    if(job_){
        try{job_->waitForFinished();}
        catch(const std::exception& error){
            qWarning("导出析构无法确认进程树退出：%s",error.what());
            if(temporary_)temporary_->setAutoRemove(false);
        }
    }
    job_.reset();temporary_.reset();
}
void Export::finish()
{
    // A worker can exit before its validators finish terminating. Keep the
    // temporary directory alive until the whole owned process tree has exited.
    try {
        if(job_&&job_->active()){job_->terminate();cleanup_.start();return;}
    }catch(const std::exception& e){
        finalError_+="\n"+QString::fromUtf8(e.what());
        if(temporary_)temporary_->setAutoRemove(false);
    }
    cleanup_.stop();job_.reset();temporary_.reset();busy_=false;
    emit done(finalError_.isEmpty()?target_:QString(),finalError_);
}
void Export::start(const Project& project,const QString& target,Range range,const QString& codec)
{
    require(!running(),"已有导出任务正在执行。");project.validate();
    require(range.valid()&&range.end<=project.length(),"导出范围无效。");
    target_=QFileInfo(target).absoluteFilePath();
    require(!QFileInfo::exists(target_),"目标已存在，请选择新的文件名。");
    for(const auto& a:project.assets)require(QFileInfo(a.path).absoluteFilePath().compare(target_,Qt::CaseInsensitive)!=0,"不能覆盖源素材。");
    temporary_=std::make_unique<QTemporaryDir>(QFileInfo(target_).absolutePath()+"/.localcut-XXXXXX");
    require(temporary_->isValid(),"无法创建导出临时目录。");
    const auto snapshot=temporary_->filePath("snapshot.json");staged_=temporary_->filePath("render.mkv");
    project.save(snapshot);cancelled_=false;errors_.clear();output_.clear();finalError_.clear();
    job_=std::make_unique<ProcessJob>();
    process_.setProgram(QCoreApplication::applicationFilePath());
    process_.setArguments({"--render",snapshot,staged_,QString::number(range.start.value),QString::number(range.end.value),codec,"--managed-worker"});
    busy_=true;process_.start();
}
void Export::cancel()
{
    if(!busy_)return;
    cancelled_=true;
    try{if(job_)job_->terminate();}catch(const std::exception& e){errors_+=e.what();}
    if(process_.state()!=QProcess::NotRunning)process_.kill();
}
}
