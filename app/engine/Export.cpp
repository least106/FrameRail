#ifndef NOMINMAX
#define NOMINMAX
#endif
#include <windows.h>
#include "Export.h"
#include "Graph.h"
#include "Validation.h"
#include "media/Probe.h"
#include "media/MediaFileWatcher.h"
#include "media/WindowsPath.h"
#include <QCoreApplication>
#include <QDir>
#include <QFileInfo>
#include <QJsonDocument>
#include <QJsonArray>
#include <QDebug>
#include <QPointer>
#include <cstdio>
#include <cmath>
#include <limits>

namespace cut {
namespace {
// A commit briefly excludes data writers and renames. During the render every source
// remains replaceable, and the directory notification can interrupt the worker.
using FileHandle = std::unique_ptr<void,decltype([](HANDLE file){ CloseHandle(file); })>;
FileHandle openInput(const QString& path, DWORD share)
{
    const auto native = windowsAbsolutePath(path);
    HANDLE h = CreateFileW(reinterpret_cast<LPCWSTR>(native.utf16()),GENERIC_READ,share,nullptr,
                           OPEN_EXISTING,FILE_ATTRIBUTE_NORMAL,nullptr);
    return FileHandle(h == INVALID_HANDLE_VALUE ? nullptr : h);
}

struct FileVersion {
    DWORD volume, indexHigh, indexLow, sizeHigh, sizeLow;
    qint64 changed, written;
    bool operator==(const FileVersion&) const = default;
};
std::optional<FileVersion> fileVersion(HANDLE file)
{
    BY_HANDLE_FILE_INFORMATION info{};
    FILE_BASIC_INFO basic{};
    if (!file || !GetFileInformationByHandle(file,&info)
        || !GetFileInformationByHandleEx(file,FileBasicInfo,&basic,sizeof(basic))) return std::nullopt;
    return FileVersion{info.dwVolumeSerialNumber,info.nFileIndexHigh,info.nFileIndexLow,
                       info.nFileSizeHigh,info.nFileSizeLow,basic.ChangeTime.QuadPart,basic.LastWriteTime.QuadPart};
}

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
// ffprobe emits decimal timestamps as strings and integer metadata as JSON numbers.
double timestamp(const QJsonValue& value) {
    bool ok=value.isDouble();
    const auto result=ok?value.toDouble():value.toString().toDouble(&ok);
    require(ok&&std::isfinite(result),"MP4 时间戳字段缺失或无效。");return result;
}
qint64 timingTicks(const QJsonValue& value) {
    constexpr qint64 invalid=std::numeric_limits<qint64>::min();
    const auto ticks=value.toInteger(invalid);
    require(ticks!=invalid,"MP4 整数时间戳缺失或无效。");return ticks;
}
double timeBase(const QString& value) {
    const auto parts=value.split('/');require(parts.size()==2,"MP4 时间基无效。");
    const double numerator=timestamp(parts[0]),denominator=timestamp(parts[1]);
    require(numerator>0&&denominator>0,"MP4 时间基无效。");return numerator/denominator;
}
QJsonArray packetWindow(const QString& output,const QString& interval,int limit) {
    const auto bytes=runValidationProcess(mediaTool("ffprobe"),{"-v","error","-read_intervals",interval,
        "-show_packets","-show_entries",
        "packet=codec_type,stream_index,pts,dts,duration,pts_time,dts_time,duration_time:packet_side_data=side_data_type,skip_samples,discard_padding,skip_reason,discard_reason",
        "-of","json",output},15000);
    require(bytes.size()<=2*1024*1024,"MP4 时间戳检查超过有界输出预算。");
    QJsonParseError error;const auto document=QJsonDocument::fromJson(bytes,&error);
    require(error.error==QJsonParseError::NoError&&document.isObject()&&document.object()["packets"].isArray(),"MP4 时间戳检查结果无效。");
    const auto packets=document.object()["packets"].toArray();
    require(!packets.isEmpty()&&packets.size()<=limit,"MP4 时间戳检查未取得有界数据包。");return packets;
}
}
struct ExportInputs {
    MediaFileWatcher watcher;
    std::map<QString,FileVersion> versions;

    ExportInputs(const Project& project, Range range)
    {
        QSet<AssetId> referenced;
        for (const auto& clip : project.clips)
            if (clip.start < range.end && range.start < clip.end()) referenced.insert(clip.asset);
        QSet<QString> paths;
        for (const auto& asset : project.assets)
            if (referenced.contains(asset.id)) paths.insert(QFileInfo(asset.path).absoluteFilePath());
        require(watcher.setPaths(paths),"无法监视导出素材所在的目录，请确认素材位置后重新导出。");
        for (const auto& path : paths) {
            auto file = openInput(path,FILE_SHARE_READ | FILE_SHARE_WRITE | FILE_SHARE_DELETE);
            const auto version = fileVersion(file.get());
            require(version.has_value(),"无法确认导出素材的文件版本，请重新定位："+path);
            versions.emplace(path,*version);
        }
    }

    std::optional<QString> lockForCommit(std::vector<FileHandle>& locks)
    {
        for (const auto& [path, original] : versions) {
            auto file = openInput(path,FILE_SHARE_READ);
            if (fileVersion(file.get()) != original) return path;
            locks.push_back(std::move(file));
        }
        // Include events queued while stageChanged slots or earlier commit checks were running.
        return watcher.pendingChange();
    }
};

QJsonObject exportMp4TimingEvidence(const QJsonObject& probe,const QJsonArray& headPackets,
                                  const QJsonArray& tailPackets,Frame expectedFrames)
{
    QJsonObject result{{"available",false},{"source","ffprobe stream metadata and bounded head/tail packets"},
        {"headPacketCount",headPackets.size()},{"tailPacketCount",tailPackets.size()},
        {"headPacketLimit",64},{"tailPacketLimit",2048},{"packetProbeTimeoutMs",15000},
        {"negativeDecodeTimestampsAllowed",true},{"audioCompared",false}};
    try {
        require(expectedFrames.value>0&&!headPackets.isEmpty()&&!tailPackets.isEmpty()&&
            headPackets.size()<=64&&tailPackets.size()<=2048,"MP4 时间边界检查输入无效。");
        QJsonObject video,audio;
        for(const auto& value:probe["streams"].toArray()) {
            const auto stream=value.toObject();
            if(stream["codec_type"]=="video")video=stream;
            if(stream["codec_type"]=="audio")audio=stream;
        }
        require(!video.isEmpty()&&!audio.isEmpty()&&video["index"].isDouble()&&audio["index"].isDouble()&&
            video["index"].toInt(-1)>=0&&audio["index"].toInt(-1)>=0&&video["index"]!=audio["index"],"MP4 缺少有效视音频时间信息。");
        const double expected=expectedFrames.value/30.0,videoTick=timeBase(video["time_base"].toString());
        require(videoTick<=1.0/30,"MP4 视频时间基精度不足。");
        // ffprobe prints decimal seconds to six places. AAC ticks in our MP4 are samples.
        constexpr double secondsPrecision=0.000001;
        constexpr qint64 rate=48000, aacFrame=1024;
        require(timeBase(audio["time_base"].toString())==1.0/rate,"MP4 AAC 时间基不能按采样核对。");
        const qint64 expectedSamples=qint64(expectedFrames.value)*(rate/30);
        result["expectedDurationSeconds"]=expected;result["videoToleranceSeconds"]=secondsPrecision;
        result["audioTailToleranceSeconds"]=0;result["audioStartToleranceSeconds"]=0;
        const auto audioSamples=timingTicks(audio["duration_ts"]);
        result["expectedAudioSamples"]=expectedSamples;result["audioStreamDurationSamples"]=audioSamples;
        const double videoStart=timestamp(video["start_time"]),videoDuration=timestamp(video["duration"]);
        const double audioStart=timestamp(audio["start_time"]),audioDuration=timestamp(audio["duration"]);
        const auto format=probe["format"].toObject();
        const double formatStart=timestamp(format["start_time"]),formatDuration=timestamp(format["duration"]);
        result["videoStartSeconds"]=videoStart;result["videoDurationSeconds"]=videoDuration;
        result["audioStartSeconds"]=audioStart;result["audioDurationSeconds"]=audioDuration;
        result["formatStartSeconds"]=formatStart;result["formatDurationSeconds"]=formatDuration;
        require(std::abs(videoStart)<=secondsPrecision&&std::abs(videoDuration-expected)<=secondsPrecision,
            "MP4 视频呈现起点或时长不符合导出范围。");
        require(timingTicks(audio["start_pts"])==0&&audioSamples==expectedSamples
                && std::abs(audioStart)<=secondsPrecision&&std::abs(audioDuration-expected)<=secondsPrecision,
                "MP4 AAC 音轨呈现范围与所选区间的有效采样数不符。");
        require(std::abs(formatStart)<=secondsPrecision&&std::abs(formatDuration-expected)<=secondsPrecision,
            "MP4 容器呈现时间不正确。");
        auto packetsFor=[&](const QJsonArray& packets,const QJsonObject& stream) {
            QJsonArray selected;double previousDts=-std::numeric_limits<double>::infinity();
            for(const auto& item:packets) {
                const auto packet=item.toObject();
                if(packet["stream_index"]!=stream["index"])continue;
                require(packet["codec_type"]==stream["codec_type"],"MP4 数据包流类型不正确。");
                const double pts=timestamp(packet["pts_time"]),dts=timestamp(packet["dts_time"]),duration=timestamp(packet["duration_time"]);
                require(duration>0&&dts>=previousDts,"MP4 数据包时长或解码顺序无效。");
                previousDts=dts;(void)pts;selected.append(packet);
            }
            require(!selected.isEmpty(),"MP4 头尾检查缺少数据包。");return selected;
        };
        const auto videoHead=packetsFor(headPackets,video),videoTail=packetsFor(tailPackets,video);
        const auto audioHead=packetsFor(headPackets,audio),audioTail=packetsFor(tailPackets,audio);
        auto extreme=[](const QJsonArray& packets,bool first) {
            auto selected=packets.first().toObject();
            for(const auto& value:packets) {
                const auto packet=value.toObject();
                if(first?timestamp(packet["pts_time"])<timestamp(selected["pts_time"]):
                         timestamp(packet["pts_time"])>timestamp(selected["pts_time"]))selected=packet;
            }
            return selected;
        };
        const auto firstVideo=extreme(videoHead,true),lastVideo=extreme(videoTail,false);
        const auto firstAudio=extreme(audioHead,true),lastAudio=extreme(audioTail,false);
        result["videoFirstPresentationPacket"]=firstVideo;result["videoLastPresentationPacket"]=lastVideo;
        result["audioFirstPacket"]=firstAudio;result["audioLastPacket"]=lastAudio;
        const double videoFirst=timestamp(firstVideo["pts_time"]);
        const double videoEnd=timestamp(lastVideo["pts_time"])+timestamp(lastVideo["duration_time"]);
        result["videoFirstPresentationSeconds"]=videoFirst;result["videoPacketEndSeconds"]=videoEnd;
        require(std::abs(videoFirst)<=secondsPrecision&&std::abs(videoEnd-expected)<=secondsPrecision,
            "MP4 首尾视频帧的呈现时间不正确或有界尾部检查未到结尾。");
        auto padding=[](const QJsonObject& packet,const QString& key) {
            qint64 total=0;
            for(const auto& value:packet["side_data_list"].toArray()) {
                const auto side=value.toObject();if(side["side_data_type"]!="Skip Samples")continue;
                const double count=timestamp(side[key]);
                require(count>=0&&count<=8192&&std::floor(count)==count,"MP4 AAC 延迟或填充字段无效。");total+=qint64(count);
            }
            return total;
        };
        const auto skip=padding(firstAudio,"skip_samples"),discard=padding(lastAudio,"discard_padding");
        require(timingTicks(firstAudio["pts"])==-skip,"MP4 AAC 首包的编码延迟未正确裁去。");
        const auto lastPts=timingTicks(lastAudio["pts"]),lastDuration=timingTicks(lastAudio["duration"]);
        require(lastPts>=0&&lastPts<expectedSamples,"MP4 AAC 末包未覆盖导出终点。");
        const auto validTail=expectedSamples-lastPts;
        // MOV can shorten the last packet AND mark the same samples as discard.
        // A full coded packet instead needs explicit discard to delimit its valid tail.
        const bool shortened=lastDuration==validTail;
        require(validTail<=aacFrame && (shortened || lastDuration==aacFrame)
                && (discard==aacFrame-validTail || (shortened && discard==0)),
                "MP4 AAC 末包的有效采样数或尾部填充与导出终点不符。");
        result["audioFirstSkipSamples"]=skip;result["audioLastDiscardPaddingSamples"]=discard;
        result["audioPresentationStartSeconds"]=0;result["audioPacketEndSeconds"]=double(lastPts+lastDuration)/rate;
        result["audioPacketEndMinusExpectedSamples"]=lastDuration-validTail;
        result["audioLastValidSamples"]=validTail;
        result["available"]=true;
        result["definition"]="PTS defines presentation; negative/reordered video DTS is legal. AAC priming and the effective last packet are checked in sample ticks. The audio track and movie must end at the requested duration; a shortened packet and matching discard padding describe the same tail. Full frame/decode checks and independent zero-offset PCM comparisons remain separate.";
    }catch(const std::exception& error){result["reason"]=QString::fromUtf8(error.what());}
    return result;
}
static int renderImpl(const QStringList& args)
{
    require(args.size()>=8&&(args.size()-8)%2==0,"导出子进程参数无效。");
    std::optional<int> experimentalH264Threads,nvencCq;
    std::optional<QString> nvencPreset;
    std::optional<H264Quality> quality;std::optional<QJsonObject> snapshot;
    std::optional<ExportContainer> container;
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
        } else if(name=="--quality") {
            require(!quality,"H.264 质量参数重复。");quality=h264QualityFromName(value);
        } else if(name=="--container") {
            require(!container,"导出容器参数重复。");container=exportContainerFromName(value);
        } else if(name=="--resolved-config") {
            require(!snapshot,"导出配置参数重复。");
            QJsonParseError error;const auto document=QJsonDocument::fromJson(value.toUtf8(),&error);
            require(error.error==QJsonParseError::NoError&&document.isObject(),"导出配置 JSON 参数无效。");snapshot=document.object();
        } else require(false,"导出子进程参数无效："+name);
    }
    require(nvencCq.has_value()==nvencPreset.has_value(),"NVENC CQ 和 preset 必须同时指定。");
    const auto h264NvencSettings=nvencCq?std::optional<NvencSettings>(NvencSettings{*nvencCq,*nvencPreset}):std::nullopt;
    const QString codec=args[6];
    require(args[7]=="--worker"||args[7]=="--managed-worker","导出子进程模式参数无效。");
    require(!snapshot||(!experimentalH264Threads&&!h264NvencSettings&&!quality&&!container),"导出配置不能与其他参数同时指定。");
    const auto settings=snapshot?exportSettingsFromJson(*snapshot):resolveExportSettings(codec,experimentalH264Threads,h264NvencSettings,quality,container.value_or(ExportContainer::Mkv));
    require(settings.codec==codec,"导出配置与编码器参数不符。");
    validateExportTargetSuffix(args[3],settings.container);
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
    const Range range{{start},{end}};
    validateExportVideoEnds(project,range);
    auto graph=projectGraph(project,false,range);
    auto cut=std::unique_ptr<Mlt::Producer>(graph->root->cut(start,end-1));
    require(cut&&cut->is_valid(),"构建范围导出图失败。");
    cut->set_speed(1);cut->set("eof","pause");
    std::unique_ptr<NvencEvidence> nvencEvidence; // Declared before the consumer: survives its teardown.
    Mlt::Consumer consumer(graph->profile,"avformat",output.toUtf8().constData());
    require(consumer.is_valid(),"MLT avformat 导出插件不可用。");
    consumer.set("vcodec",codec.toUtf8().constData());consumer.set("acodec",settings.audioCodec.toUtf8().constData());
    consumer.set("ab",settings.audioBitrate);consumer.set("pix_fmt","yuv420p");consumer.set("f",settings.muxer.toUtf8().constData());
    if(!settings.muxFlags.isEmpty())consumer.set("movflags",settings.muxFlags.toUtf8().constData());
    consumer.set("ar",settings.sampleRate);consumer.set("ac",settings.channels);
    consumer.set("channels",settings.channels);consumer.set("frequency",settings.sampleRate);
    consumer.set("color_primaries",1);consumer.set("color_trc",1);consumer.set("colorspace",709);
    consumer.set("color_range","tv");
    consumer.set("real_time",-2);consumer.set("threads",2);consumer.set("terminate_on_pause",1);
    // MLT applies unprefixed threads to audio as well. Only vthreads overrides
    // the video AVCodecContext, keeping AAC, decoding and MLT scheduling fixed.
    if(codec=="libx264")consumer.set("vthreads",settings.videoEncoderThreads);
    consumer.set(settings.qualityMode.toUtf8().constData(),settings.quality);
    consumer.set("preset",settings.preset.toUtf8().constData());
    if(codec=="h264_nvenc") {
        consumer.set("rc","vbr");consumer.set("tune","hq");consumer.set("multipass","disabled");consumer.set("vb",0);
        // Install after graph/consumer creation: MLT initializes FFmpeg logging on its first service.
        nvencEvidence=std::make_unique<NvencEvidence>();
    }
    auto workerConfiguration=settings.json();
    const QJsonObject actualConfiguration{{"vcodec",codec},
        {"acodec",QString::fromUtf8(consumer.get("acodec"))},{"audioBitrate",consumer.get_int("ab")},
        {"sampleRate",consumer.get_int("frequency")},{"channels",consumer.get_int("channels")},
        {"muxer",QString::fromUtf8(consumer.get("f"))},
        {"muxFlags",settings.container==ExportContainer::Mp4?QJsonValue(QString::fromUtf8(consumer.get("movflags"))):QJsonValue(QJsonValue::Null)},
        {"consumerThreads",consumer.get_int("threads")},
        {"videoEncoderThreads",consumer.get_int(codec=="libx264"?"vthreads":"threads")},
        {"videoThreadProperty",codec=="libx264"?"vthreads":"threads"},
        {"real_time",consumer.get_int("real_time")},{"decoderThreads",2},
        {"qualityMode",codec=="libx264"?"crf":"cq"},
        {"quality",consumer.get_int(codec=="libx264"?"crf":"cq")},
        {"preset",QString::fromUtf8(consumer.get("preset"))},
        {"nvencRateControl",codec=="h264_nvenc"?QJsonValue(QString::fromUtf8(consumer.get("rc"))):QJsonValue(QJsonValue::Null)},
        {"nvencTune",codec=="h264_nvenc"?QJsonValue(QString::fromUtf8(consumer.get("tune"))):QJsonValue(QJsonValue::Null)},
        {"nvencMultipass",codec=="h264_nvenc"?QJsonValue(QString::fromUtf8(consumer.get("multipass"))):QJsonValue(QJsonValue::Null)}};
    for(auto it=actualConfiguration.begin();it!=actualConfiguration.end();++it)workerConfiguration[it.key()]=it.value();
    exportDetail("workerConfiguration",workerConfiguration);
    require(workerConfiguration==settings.json()&&consumer.get_int("ar")==settings.sampleRate&&
        consumer.get_int("ac")==settings.channels,"导出 consumer 实际配置与任务快照不符。");
    ProgressContext progress{start,end-start,-1};
    std::unique_ptr<Mlt::Event> listener(consumer.listen("consumer-frame-show",&progress,&rendered));
    require(listener&&listener->is_valid(),"导出进度回调不可用。");
    require(consumer.connect(*cut)==0,"连接导出图失败。");
    exportStage("encode");
    const int consumerResult=consumer.run();
    if(qEnvironmentVariable("LOCALCUT_DECODE_DIAGNOSTIC")=="1") {
        require(consumer.stop()==0,"停止实验导出 consumer 失败。");
        graph->flushDecodeDiagnostic();
    }
    if(nvencEvidence) {
        const auto evidence=nvencEvidence->result();exportDetail("encoderEvidence",evidence);
        const auto actual=evidence["encoderOptionsAtClose"].toObject();
        require(evidence["available"].toBool()&&evidence["acceptedSendCallsAtClose"].toInteger()>=end-start,
            "H.264 NVENC 未完成真实硬件编码，请检查 NVIDIA 驱动及硬件编码支持；没有切换编码器。");
        require(actual["cq"].toDouble(-1)==settings.quality&&actual["presetName"]==settings.preset&&
                actual["rcName"]=="vbr"&&actual["tuneName"]=="hq"&&actual["multipassName"]=="disabled",
            "H.264 NVENC 编码器实际配置与请求不符。");
    }
    require(consumerResult==0,"MLT 导出 consumer 失败。");
    exportStage("frame_count");
    exportDetail("workerEncodedContext",exportProcessContext());
    // All validation budgets preserve encoded media on expiry, including bounded file reads.
    const int timeoutMs=validationTimeoutMs({end-start});
    try {
        if(codec=="libx264") {
            const auto evidence=exportH264Evidence(output);exportDetail("encoderEvidence",evidence);
            if(evidence["timeout"].toBool())throw ValidationTimeout("H.264 encoded-parameter evidence timed out.");
            require(evidence["available"].toBool()&&evidence["threads"].toInt()==settings.videoEncoderThreads&&
                    evidence["crf"].toDouble(-1)==settings.quality,
                "H.264 软件编码未获得匹配的实际 CRF 和线程参数证据。");
        }
        const auto containerEvidence=exportContainerEvidence(output,settings.container);exportDetail("containerEvidence",containerEvidence);
        if(containerEvidence["timeout"].toBool())throw ValidationTimeout("Container structure validation timed out.");
        require(containerEvidence["available"].toBool(),"实际导出容器或封装结构校验失败："+containerEvidence["reason"].toString());
        if(settings.container==ExportContainer::Mp4)
            require(containerEvidence["faststart"].toBool()&&!containerEvidence["fragmented"].toBool(),"MP4 索引未前置或不是普通文件封装。");
        const auto probe=runValidationProcess(mediaTool("ffprobe"),{"-v","error","-count_frames","-show_streams","-show_format","-of","json",output},timeoutMs);
        QJsonParseError parseError;const auto probeDocument=QJsonDocument::fromJson(probe,&parseError);
        require(parseError.error==QJsonParseError::NoError&&probeDocument.isObject(),"导出规格检查结果无效。");
        const auto probeObject=probeDocument.object();exportDetail("outputProbe",probeObject);
        const auto formats=probeObject["format"].toObject()["format_name"].toString().split(',');
        require(formats.contains(settings.muxer),"实际导出容器与选择不符。");
        const auto streams=probeObject["streams"].toArray();require(streams.size()==2,"导出流数量不正确。");
        bool video=false,audio=false;
        for(const auto& item:streams){auto stream=item.toObject();
            if(stream["codec_type"]=="video") video=stream["codec_name"]==(codec=="av1_nvenc"?"av1":"h264")
                &&stream["nb_read_frames"].toString().toInt()==end-start
                && stream["width"].toInt()==1920&&stream["height"].toInt()==1080
                && stream["pix_fmt"].toString()=="yuv420p"&&stream["color_space"].toString()=="bt709"
                && stream["color_transfer"].toString()=="bt709"&&stream["color_primaries"].toString()=="bt709"
                && stream["color_range"].toString()=="tv"&&stream["avg_frame_rate"].toString()=="30/1";
            if(stream["codec_type"]=="audio") audio=stream["codec_name"]=="aac"&&stream["channels"].toInt()==2&&stream["sample_rate"].toString()=="48000";
        }
        require(video&&audio,"导出文件的帧数、尺寸、色彩或音频规格不正确。");
        if(settings.container==ExportContainer::Mp4) {
            const auto head=packetWindow(output,"%+#64",64);
            const auto tail=packetWindow(output,QString::number(std::max(0.0,(end-start)/30.0-0.25),'f',6)+"%+#2048",2048);
            const auto timing=exportMp4TimingEvidence(probeObject,head,tail,{end-start});exportDetail("outputTimingEvidence",timing);
            require(timing["available"].toBool(),"MP4 呈现时间校验失败："+timing["reason"].toString());
        }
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
    connect(&process_,&QProcess::readyReadStandardError,this,[this]{readErrors();});
    connect(&process_,&QProcess::errorOccurred,this,[this](QProcess::ProcessError error){
        if(error==QProcess::FailedToStart){
            if(!cancelled_){finalError_="导出程序无法启动："+process_.errorString();finalStatus_="failed";}
            beginCleanup(finalStatus_);finish();
        }
    });
    connect(&process_,&QProcess::finished,this,[this](int code,QProcess::ExitStatus status){
        QPointer<Export> guard(this);
        readOutput();
        if(!guard)return;
        readErrors();
        if(!cancelled_){
            if(auto path=inputs_->watcher.pendingChange())stop(path);
            if(!guard)return;
        }
        if(!cancelled_){
            if(code==validationTimeoutExitCode&&status==QProcess::NormalExit){
                retained_=true;finalStatus_="timeout";
                finalError_="导出检查超时，未验证文件已保留，尚未提交正式输出："+staged_+"\n"+QString::fromUtf8(errors_);
            }else if(code!=0||status!=QProcess::NormalExit){
                finalStatus_="failed";finalError_="导出失败："+QString::fromUtf8(errors_);
            }else{
                commitValidated();
                if(!guard)return;
            }
        }
        trace_->detail("workerExit",QJsonObject{{"code",code},{"crashed",status==QProcess::CrashExit}});
        beginCleanup(finalStatus_=="success"?"complete":finalStatus_);finish();
    });
}
void Export::commitValidated()
{
    QPointer<Export> guard(this);
    trace_->phase("commit");
    emit stageChanged("正在提交");
    if(!guard||cancelled_)return;

    std::vector<FileHandle> locks;
    if(auto path=inputs_->lockForCommit(locks)){stop(path);return;}
    const auto staged=windowsAbsolutePath(staged_), target=windowsAbsolutePath(target_);
    // Staging is on the target volume. Neither overwrite nor a partial copy fallback is allowed.
    if(MoveFileExW(reinterpret_cast<LPCWSTR>(staged.utf16()),reinterpret_cast<LPCWSTR>(target.utf16()),0)){
        finalStatus_="success";
    }else{
        retained_=true;finalStatus_="failed";
        finalError_="输出检查通过，但提交正式文件失败（目标可能已存在）；临时文件保留在："+staged_;
    }
}
void Export::readErrors()
{
    if(!process_.isOpen())return;
    const auto bytes=process_.readAllStandardError();
    errors_+=bytes;if(errors_.size()>65536)errors_=errors_.right(65536);
    // Opt-in experiment: retain the worker's bounded decoder evidence even on success.
    // Normal exports keep their existing quiet stderr and bounded error tail.
    if(qEnvironmentVariable("LOCALCUT_DECODE_DIAGNOSTIC")=="1"&&!bytes.isEmpty()) {
        std::fwrite(bytes.constData(),1,size_t(bytes.size()),stderr);std::fflush(stderr);
    }
}
void Export::readOutput(bool notify)
{
    if(!process_.isOpen())return;
    const auto taskPath=diagnosticPath();
    QPointer<Export> guard(this);
    output_+=process_.readAllStandardOutput();
    while(output_.contains('\n')){
        const auto at=output_.indexOf('\n');const auto line=output_.left(at).trimmed();output_.remove(0,at+1);
        if(!trace_||cancelled_)continue;
        if(line.startsWith("progress=")){
            if(notify){
                emit progress(std::clamp(line.mid(9).toInt(),0,99));
                if(!guard||!busy_||diagnosticPath()!=taskPath)return;
            }
            continue;
        }
        if(!line.startsWith("event="))continue;
        const auto event=QJsonDocument::fromJson(line.mid(6)).object();const auto type=event["type"].toString();
        if(type=="phase"){
            const auto name=event["name"].toString();
            if(name!="encode"&&name!="frame_count"&&name!="decode_check")continue;
            trace_->phase(name,event["clockMs"].toInteger());
            if(notify){
                emit stageChanged(name=="encode"?"正在编码":"正在校验");
                if(!guard||!busy_||diagnosticPath()!=taskPath)return;
            }
        }else if(type=="detail") {
            const auto key=event["key"].toString();
            if(key=="workerStartContext"||key=="workerFirstFrameContext"||key=="workerEncodedContext"||key=="workerConfiguration"||key=="encoderEvidence"||key=="outputProbe"||key=="containerEvidence"||key=="outputTimingEvidence")trace_->detail(key,event["value"]);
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
    if(inputs_)QObject::disconnect(&inputs_->watcher,nullptr,this,nullptr);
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
    readErrors(); // Preserve opt-in decoder evidence already written before cancellation.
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
    cleanup_.stop();inputs_.reset();job_.reset();temporary_.reset();
    trace_->end(finalStatus_,finalError_,retained_);
    // A progress receiver must not replace this task before its done signal.
    QPointer<Export> guard(this);
    if(finalStatus_=="success")emit progress(100);
    if(!guard)return;
    busy_=false;
    emit done(finalStatus_=="success"?target_:QString(),finalError_);
}
void Export::start(const Project& project,const QString& target,Range range,const QString& codec,
                   std::optional<int> experimentalH264Threads,std::optional<NvencSettings> h264NvencSettings,
                   std::optional<H264Quality> quality,ExportContainer container)
{
    require(!running(),"已有导出任务正在执行。");project.validate();
    require(range.valid()&&range.end<=project.length(),"导出范围无效。");
    const auto settings=resolveExportSettings(codec,experimentalH264Threads,h264NvencSettings,quality,container);
    validateExportTargetSuffix(target,container);
    target_=QFileInfo(target).absoluteFilePath();
    require(!QFileInfo::exists(target_),"目标已存在，请选择新的文件名。");
    for(const auto& a:project.assets)require(QFileInfo(a.path).absoluteFilePath().compare(target_,Qt::CaseInsensitive)!=0,"不能覆盖源素材。");
    temporary_=std::make_unique<QTemporaryDir>(QFileInfo(target_).absolutePath()+"/.localcut-XXXXXX");
    require(temporary_->isValid(),"无法创建导出临时目录。");
    const auto snapshot=temporary_->filePath("snapshot.json");staged_=temporary_->filePath("render"+exportContainerExtension(container));
    cancelled_=false;retained_=false;errors_.clear();output_.clear();finalError_.clear();finalStatus_.clear();
    trace_.reset();
    try {
        trace_=std::make_unique<ExportTrace>(project,target_,staged_,range,settings);
        inputs_=std::make_unique<ExportInputs>(project,range);
        connect(&inputs_->watcher,&MediaFileWatcher::changed,this,[this](const QString& path){stop(path);});
        project.save(snapshot);job_=std::make_unique<ProcessJob>();
        process_.setProgram(QCoreApplication::applicationFilePath());
        QStringList arguments{"--render",snapshot,staged_,QString::number(range.start.value),QString::number(range.end.value),codec,"--managed-worker"};
        arguments<<"--resolved-config"<<QString::fromUtf8(QJsonDocument(settings.json()).toJson(QJsonDocument::Compact));
        process_.setArguments(arguments);
        busy_=true;
        QPointer<Export> guard(this);
        emit progress(0);
        if(!guard)return;
        if(!cancelled_)emit stageChanged("正在准备");
        if(!guard)return;
        if(cancelled_){finish();return;}
        process_.start();
    }catch(const std::exception& error){
        beginCleanup("failed");inputs_.reset();job_.reset();temporary_.reset();
        busy_=false;if(trace_)trace_->end("failed",QString::fromUtf8(error.what()),false);throw;
    }
}
void Export::cancel()
{
    stop(std::nullopt);
}
void Export::stop(const std::optional<QString>& changedPath)
{
    if(!busy_||cancelled_||!finalStatus_.isEmpty())return;
    readOutput(false);
    cancelled_=true;
    if(changedPath){
        finalStatus_="source_changed";
        finalError_=changedPath->isEmpty()
            ? QStringLiteral("无法确认导出素材仍为原文件，已停止导出。请检查并重新定位素材后重试。")
            : QStringLiteral("导出素材已变化或正在写入，已停止导出。请重新定位素材后重试：")+*changedPath;
        trace_->detail("sourceChangedPath",*changedPath);
    }else{
        finalStatus_="cancelled";finalError_="导出已取消。";
    }
    beginCleanup(finalStatus_);
    const auto taskPath=diagnosticPath();
    QPointer<Export> guard(this);
    try{if(job_)job_->terminate();}catch(const std::exception& e){errors_+=e.what();}
    if(process_.state()!=QProcess::NotRunning)process_.kill();
    // A slot can pump events, retry from done(), or destroy the exporter.
    if(guard&&busy_&&diagnosticPath()==taskPath)
        emit stageChanged(changedPath?finalError_:QStringLiteral("正在取消"));
}
}
