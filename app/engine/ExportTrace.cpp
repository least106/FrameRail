#define WIN32_LEAN_AND_MEAN
#define NOMINMAX
#include <windows.h>
#include "ExportTrace.h"
#include "Graph.h"
#include "Validation.h"
#include <QCoreApplication>
#include <QDateTime>
#include <QDir>
#include <QElapsedTimer>
#include <QFileInfo>
#include <QFile>
#include <QJsonDocument>
#include <QMutex>
#include <QSaveFile>
#include <QSettings>
#include <QSysInfo>
#include <cstdio>
#include <cstring>
#include <cstdarg>
extern "C" {
#include <libavcodec/avcodec.h>
#include <libavutil/log.h>
#include <libavutil/opt.h>
}

namespace cut {
namespace {
QMutex protocolMutex;
void event(QJsonObject value) {
    value["clockMs"] = exportClockMs();
    const auto bytes = QJsonDocument(value).toJson(QJsonDocument::Compact);
    QMutexLocker lock(&protocolMutex);
    std::fprintf(stdout, "event=%s\n", bytes.constData()); std::fflush(stdout);
}
}
qint64 exportClockMs() { QElapsedTimer timer; timer.start(); return timer.msecsSinceReference(); }
void exportStage(const QString& name) { event({{"type","phase"},{"name",name}}); }
void exportDetail(const QString& key, const QJsonValue& value) { event({{"type","detail"},{"key",key},{"value",value}}); }
void exportWorkerEnd(const QString& result) { event({{"type","end"},{"result",result}}); }
void exportProgress(int percent) {
    QMutexLocker lock(&protocolMutex);
    std::fprintf(stdout,"progress=%d\n",percent); std::fflush(stdout);
}
QJsonObject exportProcessContext() {
    DWORD_PTR processMask=0,systemMask=0;
    const bool affinityOk=GetProcessAffinityMask(GetCurrentProcess(),&processMask,&systemMask)!=0;
    DWORD session=0; ProcessIdToSessionId(GetCurrentProcessId(),&session);
    ULONG count=0;GetProcessDefaultCpuSets(GetCurrentProcess(),nullptr,0,&count);
    std::vector<ULONG> ids(count);QJsonArray processSets;
    const bool setsOk=GetProcessDefaultCpuSets(GetCurrentProcess(),ids.data(),count,&count)!=0;
    if(setsOk)for(auto id:ids)processSets.append(qint64(id));
    count=0;GetThreadSelectedCpuSets(GetCurrentThread(),nullptr,0,&count);ids.resize(count);QJsonArray threadSets;
    const bool threadSetsOk=GetThreadSelectedCpuSets(GetCurrentThread(),ids.data(),count,&count)!=0;
    if(threadSetsOk)for(auto id:ids)threadSets.append(qint64(id));
    ULONG bytes=0;GetSystemCpuSetInformation(nullptr,0,&bytes,GetCurrentProcess(),0);
    std::vector<char> storage(bytes);QJsonArray topology;
    if(bytes&&GetSystemCpuSetInformation(reinterpret_cast<PSYSTEM_CPU_SET_INFORMATION>(storage.data()),bytes,&bytes,GetCurrentProcess(),0)){
        for(size_t offset=0;offset+sizeof(SYSTEM_CPU_SET_INFORMATION)<=bytes;){
            const auto* info=reinterpret_cast<const SYSTEM_CPU_SET_INFORMATION*>(storage.data()+offset);
            if(info->Size<sizeof(SYSTEM_CPU_SET_INFORMATION)||offset+info->Size>bytes)break;
            if(info->Type==CpuSetInformation)topology.append(QJsonObject{{"id",qint64(info->CpuSet.Id)},
                {"group",int(info->CpuSet.Group)},{"logicalProcessor",int(info->CpuSet.LogicalProcessorIndex)},
                {"core",int(info->CpuSet.CoreIndex)},{"lastLevelCache",int(info->CpuSet.LastLevelCacheIndex)}});
            offset+=info->Size;
        }
    }
    QSettings cpu("HKEY_LOCAL_MACHINE\\HARDWARE\\DESCRIPTION\\System\\CentralProcessor\\0",QSettings::NativeFormat);
    return {{"pid",qint64(GetCurrentProcessId())},{"session",int(session)},
        {"user",qEnvironmentVariable("USERNAME")},{"affinityAvailable",affinityOk},
        {"processAffinityHex",QString::number(quint64(processMask),16)},
        {"systemAffinityHex",QString::number(quint64(systemMask),16)},
        {"processCpuSetsAvailable",setsOk},{"processCpuSets",processSets},
        {"sampledThreadCpuSetsAvailable",threadSetsOk},{"sampledThreadCpuSets",threadSets},
        {"cpuSetTopology",topology},{"cpu",cpu.value("ProcessorNameString").toString().trimmed()},
        {"os",QSysInfo::prettyProductName()},{"qt",qVersion()}};
}
QJsonObject exportH264Evidence(const QString& output) { return boundedH264Evidence(output); }
int exportVideoThreads(const QString& codec,std::optional<int> experimentalH264Threads) {
    require(codec=="libx264"||codec=="h264_nvenc"||codec=="av1_nvenc","导出编码器不受支持。");
    if(experimentalH264Threads) {
        require(codec=="libx264","编码线程实验仅支持 H.264 软件编码。");
        require(*experimentalH264Threads==2||*experimentalH264Threads==4||*experimentalH264Threads==8,
            "编码线程实验仅允许 2、4 或 8 线程。");
    }
    return experimentalH264Threads.value_or(codec=="libx264"?8:2);
}
NvencSettings exportNvencSettings(const QString& codec,std::optional<NvencSettings> requested) {
    require(!requested||codec=="h264_nvenc","NVENC 候选配置仅支持 H.264 NVIDIA 编码。");
    const auto settings=requested.value_or(NvencSettings{});
    require((settings.preset=="p5"&&(settings.cq==18||settings.cq==20))||
            (settings.preset=="p6"&&settings.cq==18),
            "H.264 NVENC 仅支持 p5/CQ18、p5/CQ20 或 p6/CQ18。");
    return settings;
}
QString h264QualityName(H264Quality quality) {
    switch(quality) {
    case H264Quality::Current:return "current";
    case H264Quality::Balanced:return "balanced";
    case H264Quality::Smaller:return "smaller";
    }
    require(false,"H.264 质量档位无效。");return {};
}
H264Quality h264QualityFromName(const QString& name) {
    if(name=="current")return H264Quality::Current;
    if(name=="balanced")return H264Quality::Balanced;
    if(name=="smaller")return H264Quality::Smaller;
    require(false,"H.264 质量档位无效："+name);return H264Quality::Current;
}
ResolvedExportSettings resolveExportSettings(const QString& codec,std::optional<int> threads,
    std::optional<NvencSettings> experiment,std::optional<H264Quality> quality,ExportContainer container) {
    ResolvedExportSettings result;
    result.codec=codec;result.videoEncoderThreads=exportVideoThreads(codec,threads);
    result.container=container;result.muxer=exportMuxerName(container); // Also rejects invalid enum values.
    require(container!=ExportContainer::Mp4||codec=="libx264"||codec=="h264_nvenc","MP4 暂仅支持 H.264。");
    result.muxFlags=container==ExportContainer::Mp4?QString("+faststart"):QString();
    const auto nvenc=exportNvencSettings(codec,experiment);
    if(quality) {
        h264QualityName(*quality); // Reject out-of-range enum values at the public boundary.
        require(codec=="libx264"||codec=="h264_nvenc","H.264 质量档位不能用于当前编码器。");
        require(!threads&&!experiment,"H.264 质量档位不能与线程或 NVENC 实验参数同时使用。");
    }
    result.experimentalH264Threads=threads;result.h264NvencSettings=experiment;result.requestedQuality=quality;
    result.configurationSource=threads?"thread-experiment":experiment?"nvenc-experiment":
        quality?"product-quality":codec=="av1_nvenc"?"codec-default":"product-default";
    if(codec!="av1_nvenc"&&!threads&&!experiment)result.qualityLevel=quality.value_or(H264Quality::Current);
    const auto level=result.qualityLevel.value_or(H264Quality::Current);
    const int offset=level==H264Quality::Current?0:level==H264Quality::Balanced?2:4;
    result.qualityMode=codec=="libx264"?"crf":"cq";
    result.quality=codec=="libx264"?18+offset:codec=="h264_nvenc"?(experiment?nvenc.cq:20+offset):20;
    result.preset=codec=="libx264"?QString("fast"):codec=="h264_nvenc"?nvenc.preset:QString("p4");
    return result;
}
QJsonObject ResolvedExportSettings::json() const {
    return {{"configurationVersion",2},{"vcodec",codec},{"acodec",audioCodec},{"audioBitrate",audioBitrate},
        {"width",1920},{"height",1080},{"fps","30/1"},{"pix_fmt","yuv420p"},
        {"color","SDR BT.709 limited"},{"sampleRate",sampleRate},{"channels",channels},
        {"container",exportContainerName(container)},{"muxer",muxer},
        {"muxFlags",muxFlags.isEmpty()?QJsonValue(QJsonValue::Null):QJsonValue(muxFlags)},{"decoderThreads",2},{"consumerThreads",2},{"real_time",-2},
        {"requestedH264Threads",experimentalH264Threads?QJsonValue(*experimentalH264Threads):QJsonValue(QJsonValue::Null)},
        {"requestedNvencSettings",h264NvencSettings?QJsonValue(QJsonObject{{"cq",h264NvencSettings->cq},{"preset",h264NvencSettings->preset}}):QJsonValue(QJsonValue::Null)},
        {"requestedQuality",requestedQuality?QJsonValue(h264QualityName(*requestedQuality)):QJsonValue(QJsonValue::Null)},
        {"qualityLevel",qualityLevel?QJsonValue(h264QualityName(*qualityLevel)):QJsonValue(QJsonValue::Null)},
        {"configurationSource",configurationSource},
        {"videoEncoderThreads",videoEncoderThreads},{"videoThreadProperty",codec=="libx264"?"vthreads":"threads"},
        {"qualityMode",qualityMode},{"quality",quality},{"preset",preset},
        {"nvencRateControl",codec=="h264_nvenc"?QJsonValue("vbr"):QJsonValue(QJsonValue::Null)},
        {"nvencTune",codec=="h264_nvenc"?QJsonValue("hq"):QJsonValue(QJsonValue::Null)},
        {"nvencMultipass",codec=="h264_nvenc"?QJsonValue("disabled"):QJsonValue(QJsonValue::Null)}};
}
ResolvedExportSettings exportSettingsFromJson(const QJsonObject& value) {
    std::optional<int> threads;std::optional<NvencSettings> nvenc;std::optional<H264Quality> quality;
    const auto integer=[](const QJsonValue& item) {
        require(item.isDouble()&&item.toDouble()==item.toInt(),"导出配置整数参数无效。");return item.toInt();
    };
    require(value["vcodec"].isString(),"导出配置编码器参数无效。");
    if(!value["requestedH264Threads"].isNull())threads=integer(value["requestedH264Threads"]);
    if(!value["requestedNvencSettings"].isNull()) {
        require(value["requestedNvencSettings"].isObject(),"NVENC 实验配置参数无效。");
        const auto item=value["requestedNvencSettings"].toObject();
        require(item.size()==2&&item["preset"].isString(),"NVENC 实验配置参数无效。");
        nvenc=NvencSettings{integer(item["cq"]),item["preset"].toString()};
    }
    if(!value["requestedQuality"].isNull()) {
        require(value["requestedQuality"].isString(),"H.264 质量参数无效。");
        quality=h264QualityFromName(value["requestedQuality"].toString());
    }
    require(value["container"].isString(),"导出配置容器参数无效。");
    const auto resolved=resolveExportSettings(value["vcodec"].toString(),threads,nvenc,quality,exportContainerFromName(value["container"].toString()));
    require(resolved.json()==value,"导出配置参数与受支持的档位或实验不符。");
    return resolved;
}
struct NvencEvidence::State {
    static QMutex mutex;
    static State* active;
    int previousLevel=AV_LOG_WARNING;
    QJsonObject context;
    QJsonArray logs;
    bool captureFailed=false;
    static void log(void* object,int level,const char* format,va_list args) noexcept {
        int previous=AV_LOG_WARNING;
        try {
            QMutexLocker lock(&mutex);
            if(active) {
                previous=active->previousLevel;
                if(object&&*static_cast<const AVClass* const*>(object)==avcodec_get_class()) {
                    auto* codec=static_cast<AVCodecContext*>(object);
                    if(codec->codec&&std::strcmp(codec->codec->name,"h264_nvenc")==0) {
                        char text[2048]{};va_list copy;va_copy(copy,args);
                        std::vsnprintf(text,sizeof(text),format,copy);va_end(copy);
                        if(active->logs.size()<64)active->logs.append(QString::fromUtf8(text).trimmed());
                        if(std::strcmp(format,"Nvenc unloaded\n")==0) {
                            QJsonObject options;
                            for(const char* key:{"preset","rc","tune","multipass","rc-lookahead","spatial-aq","temporal-aq","gpu"}) {
                                int64_t value=0;
                                if(codec->priv_data&&av_opt_get_int(codec->priv_data,key,0,&value)>=0)options[key]=qint64(value);
                            }
                            double cq=0;
                            if(codec->priv_data&&av_opt_get_double(codec->priv_data,"cq",0,&cq)>=0)options["cq"]=cq;
                            for(const char* name:{"p4","p5","p6","vbr","hq","disabled"}) {
                                const char* option=name[0]=='p'?"preset":std::strcmp(name,"vbr")==0?"rc":std::strcmp(name,"hq")==0?"tune":"multipass";
                                // CONST aliases require their unit; av_opt_get_int excludes them.
                                const auto* constant=codec->priv_data?av_opt_find(codec->priv_data,name,option,0,0):nullptr;
                                if(constant&&constant->type==AV_OPT_TYPE_CONST&&options.contains(option)&&options[option].toInteger()==constant->default_val.i64)
                                    options[QString::fromLatin1(option)+"Name"]=QString::fromLatin1(name);
                            }
                            active->context={{"codec",QString::fromUtf8(codec->codec->name)},
                                {"codecOpenAtClose",avcodec_is_open(codec)>0},
                                {"acceptedSendCallsAtClose",qint64(codec->frame_num)},
                                {"width",codec->width},{"height",codec->height},
                                {"encoderOptionsAtClose",options}};
                        }
                    }
                }
            }
        } catch(...) {
            QMutexLocker lock(&mutex);if(active)active->captureFailed=true;
        }
        // Keep the old warning/error visibility; verbose capture is bounded and NVENC-specific.
        if(level<=previous)av_log_default_callback(object,level,format,args);
    }
};
QMutex NvencEvidence::State::mutex;
NvencEvidence::State* NvencEvidence::State::active=nullptr;
NvencEvidence::NvencEvidence():state_(std::make_unique<State>()) {
    QMutexLocker lock(&State::mutex);require(!State::active,"已有 NVENC 诊断正在执行。");
    state_->previousLevel=av_log_get_level();State::active=state_.get();
    av_log_set_callback(&State::log);av_log_set_level(AV_LOG_VERBOSE);
}
NvencEvidence::~NvencEvidence() {
    av_log_set_callback(&av_log_default_callback);av_log_set_level(state_->previousLevel);
    QMutexLocker lock(&State::mutex);State::active=nullptr;
}
QJsonObject NvencEvidence::result() const {
    QMutexLocker lock(&State::mutex);auto result=state_->context;
    result["available"]=!state_->captureFailed&&result["codec"]=="h264_nvenc"&&
        result["codecOpenAtClose"].toBool()&&result["acceptedSendCallsAtClose"].toInteger()>0;
    result["source"]="FFmpeg h264_nvenc AVCodecContext at encode_close";
    result["captureFailed"]=state_->captureFailed;result["logs"]=state_->logs;
    result["definition"]="Context and AVOptions copied while the real encoder closes. Accepted send calls may include drain and are not output packet/frame counts. Successful full output validation is required. Driver-expanded preset internals are not read back.";
    return result;
}
ExportTrace::ExportTrace(const Project& project,const QString& target,const QString& staged,Range range,const QString& codec,
                         std::optional<int> experimentalH264Threads,std::optional<NvencSettings> h264NvencSettings,
                         std::optional<H264Quality> quality,ExportContainer container)
    :ExportTrace(project,target,staged,range,resolveExportSettings(codec,experimentalH264Threads,h264NvencSettings,quality,container)) {}
ExportTrace::ExportTrace(const Project& project,const QString& target,const QString& staged,Range range,
                         const ResolvedExportSettings& configuration)
    :start_(exportClockMs())
{
    auto settings=configuration.json();
    settings["validationTimeoutPerProcessMs"]=validationTimeoutMs({range.end.value-range.start.value});
    const auto directory=QFileInfo(target).absolutePath()+"/.localcut-exports";
    require(QDir().mkpath(directory),"无法创建导出诊断目录："+directory);
    const auto id=QUuid::createUuid().toString(QUuid::WithoutBraces);
    path_=directory+"/"+id+".json";
    QJsonArray sources;
    for(const auto& asset:project.assets) {
        const QFileInfo file(asset.path);
        sources.append(QJsonObject{{"assetId",asset.id.toString(QUuid::WithoutBraces)},
            {"path",file.absoluteFilePath()},{"bytes",file.size()},
            {"modifiedUtc",file.lastModified().toUTC().toString(Qt::ISODateWithMs)}});
    }
    report_={{"schemaVersion",1},{"taskId",id},{"status","running"},
        {"startedUtc",QDateTime::currentDateTimeUtc().toString(Qt::ISODateWithMs)},
        {"target",target},{"staged",staged},{"sources",sources},
        {"project",project.json(directory)},{"projectDirectory",directory},
        {"range",QJsonArray{range.start.value,range.end.value}},
        {"settings",settings},
        {"timingDefinition","Non-overlapping monotonic milliseconds. prepare includes snapshot, process startup and graph build; encode includes overlapping decode/effects/encode and mux finalization; frame_count includes bounded container/encoded-video evidence reads, ffprobe, presentation/packet timing and metadata checks; decode_check is full ffmpeg decode; worker_exit includes worker teardown; commit is final rename; cleanup waits for owned children and removes temporary files. Final report serialization is excluded from total. Unmeasured phases are absent, not zero."},
        {"muxMeasuredSeparately",false},{"parentContext",exportProcessContext()}};
    require(save(),"无法写入导出诊断："+path_+"\n"+warning_);
}
void ExportTrace::close(qint64 at,const QString& result) {
    const auto end=std::max(boundary_,at-start_);
    phases_.append(QJsonObject{{"name",phase_},{"startMs",boundary_},{"endMs",end},
        {"elapsedMs",end-boundary_},{"result",result}});
    boundary_=end;
}
void ExportTrace::phase(const QString& name,qint64 at,const QString& previousResult) {
    if(name==phase_)return;
    close(at<0?exportClockMs():at,previousResult);phase_=name;save();
}
void ExportTrace::detail(const QString& key,const QJsonValue& value) { report_[key]=value;save(); }
void ExportTrace::end(const QString& status,const QString& error,bool retained) {
    if(phase_.isEmpty())return; // Destruction from a terminal progress receiver may close again.
    close(exportClockMs(),"complete");
    report_["status"]=status;report_["error"]=error;
    report_["finishedUtc"]=QDateTime::currentDateTimeUtc().toString(Qt::ISODateWithMs);
    report_["totalMs"]=boundary_;report_["phaseSumMs"]=boundary_;
    report_["retainedStagedFile"]=retained&&QFileInfo::exists(report_["staged"].toString());
    report_["outputBytes"]=status=="success"?QFileInfo(report_["target"].toString()).size():qint64(0);
    phase_.clear();save();
}
bool ExportTrace::save() {
    report_["phases"]=phases_;report_["activePhase"]=phase_;
    QSaveFile file(path_);const auto bytes=QJsonDocument(report_).toJson();
    if(file.open(QIODevice::WriteOnly)&&file.write(bytes)==bytes.size()&&file.commit())return true;
    warning_=file.errorString();qWarning("导出诊断写入失败：%s",qPrintable(path_+": "+warning_));return false;
}
}
