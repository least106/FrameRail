#include "Probe.h"
#include "StillImage.h"
#include <QPromise>
#include <QThreadPool>
#include "engine/Graph.h"
#include <QDir>
#include <QFileInfo>
#include <QJsonArray>
#include <QJsonDocument>
#include <QStandardPaths>
#include <cmath>

namespace cut {
QString mediaTool(const QString& name)
{
    const auto root=qEnvironmentVariable("LOCALCUT_FFMPEG_BIN");
    require(!root.isEmpty(),"缺少 LOCALCUT_FFMPEG_BIN，请通过启动脚本启动。");
    const auto file=QDir(root).filePath(name+".exe");
    require(QFileInfo::exists(file),"媒体工具不存在："+file); return file;
}
Asset parseProbe(const QByteArray& data, const QString& path)
{
    QJsonParseError error; auto json=QJsonDocument::fromJson(data,&error);
    require(error.error==QJsonParseError::NoError && json.isObject(),"ffprobe 未返回有效 JSON。");
    Asset a; a.path=QFileInfo(path).absoluteFilePath();
    const auto format=json.object()["format"].toObject();
    bool durationOk=false; const double duration=format["duration"].toString().toDouble(&durationOk);
    require(durationOk && std::isfinite(duration) && duration>0 && duration<=86400,"素材时长未知或超出 24 小时原型限制。");
    a.duration={qint64(std::llround(duration*timebase))};
    for(const auto& value:json.object()["streams"].toArray()) {
        auto s=value.toObject(); const auto type=s["codec_type"].toString();
        if(type!="video" && type!="audio")continue;
        Stream stream; stream.index=s["index"].toInt(-1); stream.video=type=="video";
        stream.codec=s["codec_name"].toString(); auto tags=s["tags"].toObject();
        stream.language=tags["language"].toString(); stream.name=tags["title"].toString(tags["name"].toString());
        stream.layout=s["channel_layout"].toString(); stream.channels=s["channels"].toInt(); stream.sampleRate=s["sample_rate"].toString().toInt();
        stream.width=s["width"].toInt(); stream.height=s["height"].toInt(); stream.pixelFormat=s["pix_fmt"].toString();
        stream.colorSpace=s["color_space"].toString(); stream.transfer=s["color_transfer"].toString(); stream.primaries=s["color_primaries"].toString();
        stream.rate=s["r_frame_rate"].toString(); stream.averageRate=s["avg_frame_rate"].toString(); stream.sourceTimebase=s["time_base"].toString();
        if(stream.video) {
            stream.colorRange = s["color_range"].toString();
            const bool full = *stream.colorRange == "pc";
            require(stream.colorRange->isEmpty() || *stream.colorRange == "tv" || full, "未支持的视频色彩范围。");
            require((stream.pixelFormat == "yuv420p" || (full && stream.pixelFormat == "yuvj420p"))
                    && stream.hasSupportedColorTags(), "仅支持 8-bit 4:2:0 SDR 视频及已验证的矩阵、原色、传递特性组合。");
            if (stream.needsColorConversion()) {
                require(!stream.colorRange->isEmpty(), "转换源色彩需要明确的有限或全范围标记。");
                require(stream.width % 2 == 0 && stream.height % 2 == 0, "视频色彩转换要求素材宽高均为偶数。");
            }
            require(s["field_order"].toString()=="progressive" || s["field_order"].toString().isEmpty(),"原型尚未支持交错素材。");
            require(s["sample_aspect_ratio"].toString("1:1")=="1:1", "原型尚未验证非方形像素。");
            require(tags["rotate"].toString().toDouble()==0,"原型尚未支持旋转元数据。");
            for(const auto& side:s["side_data_list"].toArray()) require(side.toObject()["rotation"].toDouble()==0,"原型尚未支持旋转元数据。");
            require(stream.width>0 && stream.width<=7680 && stream.height>0 && stream.height<=4320,"素材尺寸不支持。");
        } else require(stream.channels==2 && stream.sampleRate>0,"原型仅支持双声道输入；多声道或单声道未静默转换。");
        a.streams.push_back(stream);
    }
    require(!a.streams.empty(),"素材不包含支持的音视频流。"); return a;
}
Probe::Probe(QString path,QObject* parent):QObject(parent),path_(std::move(path))
{
    deadline_.setSingleShot(true); deadline_.setInterval(15000);
    connect(&deadline_,&QTimer::timeout,this,[this]{cancelReason_="素材探测超过 15 秒，已取消。";cancel();});
    connect(&process_,&QProcess::errorOccurred,this,[this](QProcess::ProcessError error){
        if(error==QProcess::FailedToStart){deadline_.stop();emit failed(cancelled_?cancelReason_:"无法启动 ffprobe："+process_.errorString());}
    });
    connect(&process_,&QProcess::finished,this,[this](int code,QProcess::ExitStatus status){
        deadline_.stop(); if(cancelled_){emit failed(cancelReason_);return;}
        try {
            require(code==0 && status==QProcess::NormalExit,"ffprobe 失败："+QString::fromUtf8(process_.readAllStandardError()));
            auto asset=parseProbe(process_.readAllStandardOutput(),path_);
            if(startedNs_)readyNs_=previewClockNs();
            emit ready(asset);
        } catch(const std::exception& e){emit failed(QString::fromUtf8(e.what()));}
    });
}
Probe::~Probe()
{
    if(imageJob_)imageJob_->cancelled.store(true);
    deadline_.stop();process_.disconnect(this);
    if(process_.state()!=QProcess::NotRunning){process_.kill();process_.waitForFinished(1000);}
}
void Probe::start(Purpose purpose)
{
    if(previewTimingEnabled())startedNs_=previewClockNs();
    if(isStillImagePath(path_)) {
        require(!imageJob_,"图片探测不能重复启动。");
        imageJob_=std::make_shared<ImageJob>();
        // Cancellation requests a stop. The owner remains busy until the worker
        // finishes, including time spent waiting for a thread in the pool.
        connect(&imageFinished_,&QFutureWatcher<void>::finished,this,[this]{
            deadline_.stop();
            imageJob_->running=false;
            if(cancelled_){emit failed(cancelReason_);return;}
            if(startedNs_)readyNs_=previewClockNs();
            if(imageJob_->error.isEmpty())emit ready(imageJob_->asset);
            else emit failed(imageJob_->error);
        });
        QPromise<void> completion;
        completion.start();
        imageFinished_.setFuture(completion.future());
        deadline_.start();
        QThreadPool::globalInstance()->start([job=imageJob_,path=path_,purpose,done=std::move(completion)]() mutable {
            try {
                if(!job->cancelled.load())
                    job->asset=probeStillImage(path,&job->cancelled,purpose==Purpose::Relocate);
            }catch(const std::exception& e){job->error=QString::fromUtf8(e.what());}
            done.finish();
        });
        return;
    }
    const auto suffix=QFileInfo(path_).suffix().toLower();
    if(QStringList{"gif","webp","apng","bmp","tif","tiff","heic","heif","avif","svg"}.contains(suffix)){emit failed("目前仅支持静态 PNG、JPEG 图片；此格式尚未支持。");return;}

    try { process_.setProgram(mediaTool("ffprobe")); process_.setArguments({"-v","error","-show_streams","-show_format","-of","json",path_}); process_.start(); deadline_.start(); }
    catch(const std::exception& e){emit failed(QString::fromUtf8(e.what()));}
}
void Probe::cancel(){if(cancelled_)return;cancelled_=true;deadline_.stop();if(imageJob_)imageJob_->cancelled.store(true);else process_.kill();}
}
