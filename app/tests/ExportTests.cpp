#define WIN32_LEAN_AND_MEAN
#define NOMINMAX
#include <windows.h>
#include "engine/Export.h"
#include "engine/Graph.h"
#include "engine/Validation.h"
#include "media/Probe.h"
#include <QtTest>
#include <cmath>
extern "C" {
#include <libavcodec/avcodec.h>
#include <libavutil/log.h>
#include <libavutil/opt.h>
}

using namespace cut;

namespace {
QString validatorMarker(const QTemporaryDir& dir) {
    const auto entries = QDir(dir.path()).entryList({".localcut-*"}, QDir::Dirs | QDir::Hidden | QDir::NoDotAndDotDot);
    const auto mediaDirs=QStringList(entries).filter(QRegularExpression("^\\.localcut-[A-Za-z0-9]{6}$"));
    if (mediaDirs.size()!=1) return {};
    const auto marker = QDir(dir.filePath(mediaDirs[0])).filePath("validator.pid");
    return QFileInfo::exists(marker) ? marker : QString();
}
int validationWorker(const QStringList& args, bool timeOut) {
    char token[8]{};
    require(std::fgets(token,sizeof(token),stdin) && QByteArray(token).trimmed()=="go", "测试工作进程未收到启动许可。");
    exportStage("encode");
    if(qgetenv("LOCALCUT_TEST_WORKER")=="fail-encode"){exportWorkerEnd("failed");return 1;}
    QFile staged(args[3]); require(staged.open(QIODevice::WriteOnly), "无法写入测试输出。");
    staged.write("encoded-but-not-validated"); staged.close();
    if(qgetenv("LOCALCUT_TEST_WORKER")=="fail-mux") {
        std::fprintf(stderr,"模拟 MP4 封装收尾写入失败。\n");exportWorkerEnd("failed");return 1;
    }
    if(qgetenv("LOCALCUT_TEST_WORKER")!="hold-mux")exportStage("frame_count");
    const auto marker = QFileInfo(args[3]).absoluteDir().filePath("validator.pid");
    try {
        runValidationProcess(QCoreApplication::applicationFilePath(), {"--validation-helper","10000",marker}, timeOut ? 300 : 30000);
    } catch (const ValidationTimeout& error) {
        exportWorkerEnd("timeout");std::fprintf(stderr,"%s\n",error.what()); return validationTimeoutExitCode;
    }
    return 0;
}
}

class ExportTests final : public QObject {
    Q_OBJECT
    Project project() { return Project::load(QDir::current().filePath(".deps/prototype/test-project.json")); }
    QString scratch() { return QDir::current().filePath(".deps/prototype/export-test-XXXXXX"); }
    void clean(const QTemporaryDir& dir, int files = 0) {
        auto entries=QDir(dir.path()).entryList(QDir::AllEntries | QDir::Hidden | QDir::NoDotAndDotDot);
        entries.removeAll(".localcut-exports");QCOMPARE(entries.size(), files);
    }
    QJsonObject report(const QString& path) {
        QFile file(path);if(!file.open(QIODevice::ReadOnly))return {};
        return QJsonDocument::fromJson(file.readAll()).object();
    }
    void assertAudioConfiguration(const QJsonObject& value) {
        QCOMPARE(value["acodec"].toString(),QString("aac"));
        QCOMPARE(value["audioBitrate"].toInt(),320000);
        QCOMPARE(value["sampleRate"].toInt(),48000);QCOMPARE(value["channels"].toInt(),2);
    }
    void traceValid(const QJsonObject& result,const QString& status) {
        QCOMPARE(result["status"].toString(),status);QVERIFY(!result["taskId"].toString().isEmpty());
        QVERIFY(result["activePhase"].toString().isEmpty());QVERIFY(!result["project"].toObject().isEmpty());
        qint64 sum=0;for(const auto& value:result["phases"].toArray()){
            const auto phase=value.toObject();QCOMPARE(phase["startMs"].toInteger(),sum);
            const auto elapsed=phase["elapsedMs"].toInteger();QVERIFY(elapsed>=0);sum+=elapsed;
            QCOMPARE(phase["endMs"].toInteger(),sum);
        }
        QCOMPARE(sum,result["totalMs"].toInteger());QCOMPARE(sum,result["phaseSumMs"].toInteger());
        QVERIFY(result["totalMs"].toInteger()>=0);
    }
private slots:
    void encoderThreads_data() {
        QTest::addColumn<int>("requested");
        QTest::newRow("software-default-8") << 0;
        QTest::newRow("explicit-2") << 2;
        QTest::newRow("explicit-4") << 4;
        QTest::newRow("explicit-8") << 8;
    }
    void encoderThreads() {
        QFETCH(int,requested);
        QTemporaryDir dir(scratch());QVERIFY(dir.isValid());Export task;QSignalSpy done(&task,&Export::done);
        const auto optional=requested?std::optional<int>(requested):std::nullopt;
        task.start(project(),dir.filePath("threads.mkv"),{{0},{3}},"libx264",optional);
        QTRY_COMPARE_WITH_TIMEOUT(done.size(),1,30000);
        QVERIFY2(done[0][1].toString().isEmpty(),qPrintable(done[0][1].toString()));
        const auto result=report(task.diagnosticPath());traceValid(result,"success");
        const auto settings=result["settings"].toObject(),actual=result["workerConfiguration"].toObject();
        const int expected=requested?requested:8;
        if(requested)QCOMPARE(settings["requestedH264Threads"].toInt(),requested);
        else QVERIFY(settings["requestedH264Threads"].isNull());
        for(const auto& configuration:{settings,actual}) {
            assertAudioConfiguration(configuration);
            QCOMPARE(configuration["consumerThreads"].toInt(),2);
            QCOMPARE(configuration["decoderThreads"].toInt(),2);
            QCOMPARE(configuration["real_time"].toInt(),-2);
            QCOMPARE(configuration["videoEncoderThreads"].toInt(),expected);
            QCOMPARE(configuration["videoThreadProperty"].toString(),QString("vthreads"));
        }
        QCOMPARE(settings["quality"].toInt(),18);
        QCOMPARE(settings["preset"].toString(),QString("fast"));
        const auto evidence=result["encoderEvidence"].toObject();
        QVERIFY2(evidence["available"].toBool(),qPrintable(evidence["reason"].toString()));
        QCOMPARE(evidence["threads"].toInt(),expected);QCOMPARE(evidence["crf"].toDouble(),18.0);
        QCOMPARE(evidence["sliced_threads"].toInt(),0);
        QVERIFY(evidence["lookahead_threads"].toInt()>0);
        QVERIFY(evidence["parameters"].toString().contains("crf=18.0"));
        QCOMPARE(evidence,exportH264Evidence(dir.filePath("threads.mkv")));
        QVERIFY(!result["outputProbe"].toObject().isEmpty());clean(dir,1);
    }
    void nvencEncoding_data() {
        QTest::addColumn<int>("cq");QTest::addColumn<QString>("preset");QTest::addColumn<bool>("explicitOptions");
        QTest::newRow("nvenc-default-cq20") << 20 << QString("p5") << false;
        QTest::newRow("nvenc-p5-cq18") << 18 << QString("p5") << true;
        QTest::newRow("nvenc-p5-cq20") << 20 << QString("p5") << true;
        QTest::newRow("nvenc-p6-cq18") << 18 << QString("p6") << true;
    }
    void nvencEncoding() {
        QFETCH(int,cq);QFETCH(QString,preset);QFETCH(bool,explicitOptions);
        QTemporaryDir dir(scratch());Export task;QSignalSpy done(&task,&Export::done);
        task.start(project(),dir.filePath("nvenc.mkv"),{{0},{3}},"h264_nvenc",std::nullopt,
            explicitOptions?std::optional<NvencSettings>(NvencSettings{cq,preset}):std::nullopt);
        QTRY_COMPARE_WITH_TIMEOUT(done.size(),1,30000);
        QVERIFY2(done[0][1].toString().isEmpty(),qPrintable(done[0][1].toString()));
        const auto result=report(task.diagnosticPath());traceValid(result,"success");
        const auto settings=result["settings"].toObject(),worker=result["workerConfiguration"].toObject();
        QCOMPARE(settings["requestedNvencSettings"].isObject(),explicitOptions);
        QVERIFY(settings["requestedH264Threads"].isNull());
        for(const auto& configuration:{settings,worker}) {
            assertAudioConfiguration(configuration);
            QCOMPARE(configuration["vcodec"].toString(),QString("h264_nvenc"));
            QCOMPARE(configuration["consumerThreads"].toInt(),2);QCOMPARE(configuration["decoderThreads"].toInt(),2);
            QCOMPARE(configuration["real_time"].toInt(),-2);QCOMPARE(configuration["videoThreadProperty"].toString(),QString("threads"));
            QCOMPARE(configuration["quality"].toInt(),cq);QCOMPARE(configuration["preset"].toString(),preset);
            QCOMPARE(configuration["nvencRateControl"].toString(),QString("vbr"));
        }
        const auto evidence=result["encoderEvidence"].toObject();QVERIFY(evidence["available"].toBool());
        QCOMPARE(evidence["codec"].toString(),QString("h264_nvenc"));QVERIFY(evidence["codecOpenAtClose"].toBool());
        QVERIFY(evidence["acceptedSendCallsAtClose"].toInteger()>=3);
        const auto actual=evidence["encoderOptionsAtClose"].toObject();
        QCOMPARE(actual["presetName"].toString(),preset);QCOMPARE(actual["cq"].toDouble(),double(cq));
        QCOMPARE(actual["rcName"].toString(),QString("vbr"));QCOMPARE(actual["tuneName"].toString(),QString("hq"));
        QCOMPARE(actual["multipassName"].toString(),QString("disabled"));
        QVERIFY(actual["preset"].isDouble());QVERIFY(actual["rc"].isDouble());
        QVERIFY(!result["outputProbe"].toObject().isEmpty());clean(dir,1);
    }
    void qualityLevels_data() {
        QTest::addColumn<QString>("codec");QTest::addColumn<int>("level");QTest::addColumn<int>("expected");
        QTest::addColumn<int>("containerValue");
        for(const auto container:{ExportContainer::Mkv,ExportContainer::Mp4})
            for(const auto& codec:{QString("libx264"),QString("h264_nvenc")})
                for(const auto level:{H264Quality::Current,H264Quality::Balanced,H264Quality::Smaller}) {
                    const auto name=exportContainerName(container)+"-"+codec+"-"+h264QualityName(level);
                    QTest::newRow(qPrintable(name)) << codec << int(level) << (codec=="libx264"?18:20)+2*int(level) << int(container);
                }
    }
    void qualityLevels() {
        QFETCH(QString,codec);QFETCH(int,level);QFETCH(int,expected);QFETCH(int,containerValue);
        auto container=static_cast<ExportContainer>(containerValue);const auto extension=exportContainerExtension(container);
        QTemporaryDir dir(scratch());Export task;QSignalSpy done(&task,&Export::done);
        std::optional<H264Quality> choice=static_cast<H264Quality>(level);
        const auto chosen=h264QualityName(*choice);
        task.start(project(),dir.filePath("quality"+extension),{{119},{122}},codec,std::nullopt,std::nullopt,choice,container);
        const auto initial=report(task.diagnosticPath())["settings"].toObject();
        // Later caller choices and rejected concurrent starts cannot replace the task snapshot.
        choice=H264Quality::Smaller;
        QVERIFY_EXCEPTION_THROWN(task.start(project(),dir.filePath("other.mkv"),{{0},{3}},codec,std::nullopt,std::nullopt,choice),std::runtime_error);
        choice.reset();container=container==ExportContainer::Mkv?ExportContainer::Mp4:ExportContainer::Mkv;
        QTRY_COMPARE_WITH_TIMEOUT(done.size(),1,30000);
        QVERIFY2(done[0][1].toString().isEmpty(),qPrintable(done[0][1].toString()));
        const auto result=report(task.diagnosticPath());traceValid(result,"success");
        auto settings=result["settings"].toObject();QCOMPARE(settings,initial);
        assertAudioConfiguration(settings);assertAudioConfiguration(result["workerConfiguration"].toObject());
        QCOMPARE(settings["requestedQuality"].toString(),chosen);QCOMPARE(settings["qualityLevel"].toString(),chosen);
        QCOMPARE(settings["configurationSource"].toString(),QString("product-quality"));
        QVERIFY(settings["requestedH264Threads"].isNull());QVERIFY(settings["requestedNvencSettings"].isNull());
        QCOMPARE(settings["quality"].toInt(),expected);
        QCOMPARE(settings["preset"].toString(),codec=="libx264"?QString("fast"):QString("p5"));
        QCOMPARE(settings["videoEncoderThreads"].toInt(),codec=="libx264"?8:2);
        QCOMPARE(settings["consumerThreads"].toInt(),2);QCOMPARE(settings["decoderThreads"].toInt(),2);QCOMPARE(settings["real_time"].toInt(),-2);
        const auto expectedContainer=static_cast<ExportContainer>(containerValue);
        QCOMPARE(settings["container"].toString(),exportContainerName(expectedContainer));
        QCOMPARE(settings["muxer"].toString(),exportMuxerName(expectedContainer));
        QCOMPARE(QFileInfo(result["staged"].toString()).suffix(),extension.mid(1));
        QCOMPARE(result["range"].toArray(),QJsonArray({119,122}));
        const auto containerEvidence=result["containerEvidence"].toObject();QVERIFY(containerEvidence["available"].toBool());
        QCOMPARE(containerEvidence["container"].toString(),exportContainerName(expectedContainer));
        if(expectedContainer==ExportContainer::Mp4) {
            QCOMPARE(settings["muxFlags"].toString(),QString("+faststart"));
            QVERIFY(containerEvidence["faststart"].toBool());QVERIFY(!containerEvidence["fragmented"].toBool());
            QVERIFY(containerEvidence["moovOffset"].toInteger()<containerEvidence["mdatOffset"].toInteger());
            const auto timing=result["outputTimingEvidence"].toObject();QVERIFY2(timing["available"].toBool(),qPrintable(timing["reason"].toString()));
            QVERIFY(std::abs(timing["videoStartSeconds"].toDouble())<0.001);
            QVERIFY(std::abs(timing["videoDurationSeconds"].toDouble()-0.1)<0.001);
            QVERIFY(!timing["audioFirstPacket"].toObject().isEmpty());QVERIFY(!timing["audioLastPacket"].toObject().isEmpty());
        }else{QVERIFY(settings["muxFlags"].isNull());QVERIFY(!result.contains("outputTimingEvidence"));}
        settings.remove("validationTimeoutPerProcessMs");QCOMPARE(result["workerConfiguration"].toObject(),settings);
        const auto evidence=result["encoderEvidence"].toObject();QVERIFY(evidence["available"].toBool());
        if(codec=="libx264") {
            QCOMPARE(evidence["crf"].toDouble(),double(expected));QCOMPARE(evidence["threads"].toInt(),8);
        } else {
            QCOMPARE(evidence["codec"].toString(),codec);QVERIFY(evidence["codecOpenAtClose"].toBool());
            const auto actual=evidence["encoderOptionsAtClose"].toObject();
            QCOMPARE(actual["cq"].toDouble(),double(expected));QCOMPARE(actual["presetName"].toString(),QString("p5"));
        }
        clean(dir,1);
    }
    void av1DefaultResolvedExport() {
        QTemporaryDir dir(scratch());Export task;QSignalSpy done(&task,&Export::done);
        task.start(project(),dir.filePath("av1.mkv"),{{0},{3}},"av1_nvenc");
        QTRY_COMPARE_WITH_TIMEOUT(done.size(),1,30000);
        QVERIFY2(done[0][1].toString().isEmpty(),qPrintable(done[0][1].toString()));
        const auto result=report(task.diagnosticPath());traceValid(result,"success");
        auto settings=result["settings"].toObject();
        assertAudioConfiguration(settings);assertAudioConfiguration(result["workerConfiguration"].toObject());
        QCOMPARE(settings["vcodec"].toString(),QString("av1_nvenc"));
        QCOMPARE(settings["qualityMode"].toString(),QString("cq"));QCOMPARE(settings["quality"].toInt(),20);
        QCOMPARE(settings["preset"].toString(),QString("p4"));QCOMPARE(settings["videoEncoderThreads"].toInt(),2);
        QCOMPARE(settings["configurationSource"].toString(),QString("codec-default"));
        QVERIFY(settings["qualityLevel"].isNull());QVERIFY(settings["requestedQuality"].isNull());
        QVERIFY(settings["requestedH264Threads"].isNull());QVERIFY(settings["requestedNvencSettings"].isNull());
        settings.remove("validationTimeoutPerProcessMs");QCOMPARE(result["workerConfiguration"].toObject(),settings);
        QVERIFY(!result.contains("encoderEvidence"));
        bool video=false;
        for(const auto& value:result["outputProbe"].toObject()["streams"].toArray()) {
            const auto stream=value.toObject();if(stream["codec_type"]!="video")continue;
            video=true;QCOMPARE(stream["codec_name"].toString(),QString("av1"));
            QCOMPARE(stream["nb_read_frames"].toString().toInt(),3);
        }
        QVERIFY(video);clean(dir,1);
    }
    void invalidQualityConfigurations() {
        QTemporaryDir dir(scratch());Export task;const auto file=dir.filePath("invalid.mkv");
        for(const int value:{-1,3,99}) {
            QVERIFY_EXCEPTION_THROWN(task.start(project(),file,{{0},{3}},"libx264",std::nullopt,std::nullopt,static_cast<H264Quality>(value)),std::runtime_error);
            QVERIFY_EXCEPTION_THROWN(task.start(project(),file,{{0},{3}},"h264_nvenc",std::nullopt,std::nullopt,static_cast<H264Quality>(value)),std::runtime_error);
        }
        for(const auto quality:{H264Quality::Current,H264Quality::Balanced,H264Quality::Smaller}) {
            QVERIFY_EXCEPTION_THROWN(task.start(project(),file,{{0},{3}},"av1_nvenc",std::nullopt,std::nullopt,quality),std::runtime_error);
            QVERIFY_EXCEPTION_THROWN(task.start(project(),file,{{0},{3}},"libx264",8,std::nullopt,quality),std::runtime_error);
            QVERIFY_EXCEPTION_THROWN(task.start(project(),file,{{0},{3}},"h264_nvenc",std::nullopt,NvencSettings{},quality),std::runtime_error);
            QCOMPARE(h264QualityFromName(h264QualityName(quality)),quality);
        }
        for(const auto name:{QString(),QString("20"),QString("Balanced"),QString("unknown")})
            QVERIFY_EXCEPTION_THROWN(h264QualityFromName(name),std::runtime_error);
        // Product CQ22/24 never expands the old experiment's allowed candidate set.
        for(const int value:{22,24})
            QVERIFY_EXCEPTION_THROWN(task.start(project(),file,{{0},{3}},"h264_nvenc",std::nullopt,NvencSettings{value,"p5"}),std::runtime_error);
        QVERIFY(!task.running());QVERIFY(task.diagnosticPath().isEmpty());clean(dir);
    }
    void resolvedAudioConfiguration_data() {
        QTest::addColumn<QString>("codec");QTest::addColumn<int>("qualityValue");QTest::addColumn<int>("containerValue");
        for(const auto& codec:{QString("libx264"),QString("h264_nvenc"),QString("av1_nvenc")})
            for(const auto container:{ExportContainer::Mkv,ExportContainer::Mp4})
                for(const int qualityValue:{-1,0,1,2}) {
                    if(codec=="av1_nvenc"&&(container!=ExportContainer::Mkv||qualityValue!=-1))continue;
                    const auto label=qualityValue<0?QString("default"):h264QualityName(static_cast<H264Quality>(qualityValue));
                    const auto name=codec+"-"+exportContainerName(container)+"-"+label;
                    QTest::newRow(qPrintable(name)) << codec << qualityValue << int(container);
                }
    }
    void resolvedAudioConfiguration() {
        QFETCH(QString,codec);QFETCH(int,qualityValue);QFETCH(int,containerValue);
        std::optional<H264Quality> quality;
        if(qualityValue>=0)quality=static_cast<H264Quality>(qualityValue);
        const auto settings=resolveExportSettings(codec,std::nullopt,std::nullopt,quality,static_cast<ExportContainer>(containerValue));
        QCOMPARE(settings.audioCodec,QString("aac"));QCOMPARE(settings.audioBitrate,320000);
        QCOMPARE(settings.sampleRate,48000);QCOMPARE(settings.channels,2);
        const auto snapshot=settings.json();assertAudioConfiguration(snapshot);
        QCOMPARE(exportSettingsFromJson(snapshot).json(),snapshot);
    }
    void resolvedConfigurationValidation() {
        const auto normal=resolveExportSettings("libx264").json();
        QCOMPARE(normal["qualityLevel"].toString(),QString("current"));QVERIFY(normal["requestedQuality"].isNull());
        QCOMPARE(normal["configurationSource"].toString(),QString("product-default"));
        QCOMPARE(normal["container"].toString(),QString("mkv"));QCOMPARE(normal["muxer"].toString(),QString("matroska"));QVERIFY(normal["muxFlags"].isNull());
        const auto mp4=resolveExportSettings("libx264",std::nullopt,std::nullopt,H264Quality::Balanced,ExportContainer::Mp4).json();
        QCOMPARE(mp4["container"].toString(),QString("mp4"));QCOMPARE(mp4["muxer"].toString(),QString("mp4"));QCOMPARE(mp4["muxFlags"].toString(),QString("+faststart"));
        QCOMPARE(exportSettingsFromJson(mp4).json(),mp4);
        for(const auto& key:{QString("container"),QString("muxer"),QString("muxFlags")}) {
            auto invalid=mp4;invalid.remove(key);QVERIFY_EXCEPTION_THROWN(exportSettingsFromJson(invalid),std::runtime_error);
        }
        auto invalid=mp4;invalid["muxFlags"]="+frag_keyframe";QVERIFY_EXCEPTION_THROWN(exportSettingsFromJson(invalid),std::runtime_error);
        invalid=mp4;invalid["muxer"]="matroska";QVERIFY_EXCEPTION_THROWN(exportSettingsFromJson(invalid),std::runtime_error);
        invalid=normal;invalid["container"]="mp4";QVERIFY_EXCEPTION_THROWN(exportSettingsFromJson(invalid),std::runtime_error);
        const auto av1=resolveExportSettings("av1_nvenc").json();
        QCOMPARE(av1["quality"].toInt(),20);QCOMPARE(av1["preset"].toString(),QString("p4"));
        QVERIFY(av1["qualityLevel"].isNull());QVERIFY(av1["requestedQuality"].isNull());
        const auto threads=resolveExportSettings("libx264",4).json();
        QCOMPARE(threads["configurationSource"].toString(),QString("thread-experiment"));QVERIFY(threads["qualityLevel"].isNull());
        const auto nvenc=resolveExportSettings("h264_nvenc",std::nullopt,NvencSettings{18,"p6"}).json();
        QCOMPARE(nvenc["configurationSource"].toString(),QString("nvenc-experiment"));QVERIFY(nvenc["qualityLevel"].isNull());
        for(const auto& value:{normal,av1,threads,nvenc})QCOMPARE(exportSettingsFromJson(value).json(),value);
        auto changed=normal;changed["quality"]=22;
        QVERIFY_EXCEPTION_THROWN(exportSettingsFromJson(changed),std::runtime_error);
        changed=normal;changed["preset"]="p5";
        QVERIFY_EXCEPTION_THROWN(exportSettingsFromJson(changed),std::runtime_error);
        changed=normal;changed["requestedQuality"]="smaller";
        QVERIFY_EXCEPTION_THROWN(exportSettingsFromJson(changed),std::runtime_error);
        changed=normal;changed["requestedH264Threads"]=2.5;
        QVERIFY_EXCEPTION_THROWN(exportSettingsFromJson(changed),std::runtime_error);
        changed=normal;changed.remove("requestedQuality");
        QVERIFY_EXCEPTION_THROWN(exportSettingsFromJson(changed),std::runtime_error);
        changed=normal;changed["extra"]=true;
        QVERIFY_EXCEPTION_THROWN(exportSettingsFromJson(changed),std::runtime_error);
        changed=av1;changed["requestedQuality"]="current";
        QVERIFY_EXCEPTION_THROWN(exportSettingsFromJson(changed),std::runtime_error);
    }
    void invalidNvencConfiguration() {
        QTemporaryDir dir(scratch());Export task;
        for(const auto& options:{NvencSettings{16,"p5"},NvencSettings{18,"p4"},NvencSettings{20,"p6"},NvencSettings{18,"unknown"}})
            QVERIFY_EXCEPTION_THROWN(task.start(project(),dir.filePath("invalid.mkv"),{{0},{3}},"h264_nvenc",std::nullopt,options),std::runtime_error);
        for(const auto& codec:{QString("libx264"),QString("av1_nvenc")})
            QVERIFY_EXCEPTION_THROWN(task.start(project(),dir.filePath("invalid.mkv"),{{0},{3}},codec,std::nullopt,NvencSettings{}),std::runtime_error);
        for(const int threads:{2,4,8})
            QVERIFY_EXCEPTION_THROWN(task.start(project(),dir.filePath("invalid.mkv"),{{0},{3}},"h264_nvenc",threads),std::runtime_error);
        QVERIFY(!task.running());QVERIFY(task.diagnosticPath().isEmpty());clean(dir);
    }
    void nvencLibraryMessageIsNotEncodingEvidence() {
        const auto* encoder=avcodec_find_encoder_by_name("h264_nvenc");QVERIFY(encoder);
        auto* context=avcodec_alloc_context3(encoder);QVERIFY(context);
        const auto release=qScopeGuard([&]{avcodec_free_context(&context);});
        QCOMPARE(av_opt_set(context->priv_data,"preset","p5",0),0);
        QCOMPARE(av_opt_set(context->priv_data,"rc","vbr",0),0);
        QCOMPARE(av_opt_set(context->priv_data,"tune","hq",0),0);
        QCOMPARE(av_opt_set(context->priv_data,"multipass","disabled",0),0);
        QCOMPARE(av_opt_set_double(context->priv_data,"cq",20,0),0);
        const int oldLevel=av_log_get_level();
        {
            NvencEvidence evidence;
            av_log(context,AV_LOG_VERBOSE,"Nvenc initialized successfully\n");
            QVERIFY(!evidence.result()["available"].toBool());
            av_log(context,AV_LOG_VERBOSE,"Nvenc unloaded\n");
            const auto result=evidence.result();QVERIFY(!result["available"].toBool());
            QCOMPARE(result["codec"].toString(),QString("h264_nvenc"));
            QCOMPARE(result["acceptedSendCallsAtClose"].toInteger(),qint64(0));QVERIFY(!result["codecOpenAtClose"].toBool());
            const auto options=result["encoderOptionsAtClose"].toObject();
            QCOMPARE(options["presetName"].toString(),QString("p5"));QCOMPARE(options["rcName"].toString(),QString("vbr"));
            QCOMPARE(options["tuneName"].toString(),QString("hq"));QCOMPARE(options["multipassName"].toString(),QString("disabled"));
            QCOMPARE(options["cq"].toDouble(),20.0);
        }
        QCOMPARE(av_log_get_level(),oldLevel);
    }
    void cancelNvencDuringEncoding() {
        QTemporaryDir dir(scratch());Export task;QSignalSpy done(&task,&Export::done),progress(&task,&Export::progress);
        task.start(project(),dir.filePath("cancel-nvenc.mkv"),{{0},{240}},"h264_nvenc",std::nullopt,std::nullopt,H264Quality::Balanced);
        QTRY_VERIFY_WITH_TIMEOUT(progress.size()>1,15000);QVERIFY(task.running());task.cancel();
        QTRY_COMPARE_WITH_TIMEOUT(done.size(),1,15000);
        QVERIFY(!task.running());QVERIFY(done[0][1].toString().contains("取消"));
        traceValid(report(task.diagnosticPath()),"cancelled");clean(dir);
    }
    void invalidEncoderThreads() {
        QTemporaryDir dir(scratch());Export task;
        for(const int value:{-1,0,1,3,16}) {
            QVERIFY_EXCEPTION_THROWN(task.start(project(),dir.filePath("bad.mkv"),{{0},{3}},"libx264",value),std::runtime_error);
            QVERIFY(!task.running());clean(dir);
        }
        for(const int value:{2,4,8})
            QVERIFY_EXCEPTION_THROWN(task.start(project(),dir.filePath("av1.mkv"),{{0},{3}},"av1_nvenc",value),std::runtime_error);
        QVERIFY_EXCEPTION_THROWN(task.start(project(),dir.filePath("other.mkv"),{{0},{3}},"other"),std::runtime_error);
        clean(dir);QVERIFY(task.diagnosticPath().isEmpty());
        // AV1 without an experiment still resolves to its existing shared setting.
        QCOMPARE(exportVideoThreads("av1_nvenc"),2);
        ExportTrace trace(project(),dir.filePath("av1.mkv"),dir.filePath("staged.mkv"),{{0},{3}},"av1_nvenc");
        const auto settings=report(trace.path())["settings"].toObject();
        QVERIFY(settings["requestedH264Threads"].isNull());
        QCOMPARE(settings["videoThreadProperty"].toString(),QString("threads"));
        QCOMPARE(settings["consumerThreads"].toInt(),2);QCOMPARE(settings["quality"].toInt(),20);
        QCOMPARE(settings["preset"].toString(),QString("p4"));trace.end("cancelled","configuration only",false);
    }
    void invalidWorkerThreadArguments_data() {
        QTest::addColumn<QString>("codec");QTest::addColumn<QStringList>("tail");
        QTest::newRow("invalid-integer") << QString("libx264") << QStringList{"--encoder-threads","not-an-integer"};
        QTest::newRow("unsupported-count") << QString("libx264") << QStringList{"--encoder-threads","3"};
        QTest::newRow("unsupported-codec") << QString("av1_nvenc") << QStringList{"--encoder-threads","2"};
        QTest::newRow("unknown-switch") << QString("libx264") << QStringList{"--unknown","4"};
        QTest::newRow("missing-value") << QString("libx264") << QStringList{"--encoder-threads"};
        QTest::newRow("nvenc-thread-override") << QString("h264_nvenc") << QStringList{"--encoder-threads","8"};
        QTest::newRow("nvenc-partial-config") << QString("h264_nvenc") << QStringList{"--nvenc-cq","18"};
        QTest::newRow("nvenc-invalid-candidate") << QString("h264_nvenc") << QStringList{"--nvenc-cq","20","--nvenc-preset","p6"};
        QTest::newRow("nvenc-config-on-software") << QString("libx264") << QStringList{"--nvenc-cq","18","--nvenc-preset","p5"};
        QTest::newRow("nvenc-duplicate-option") << QString("h264_nvenc") << QStringList{"--nvenc-cq","18","--nvenc-cq","20"};
        QTest::newRow("quality-on-av1") << QString("av1_nvenc") << QStringList{"--quality","current"};
        QTest::newRow("quality-unknown") << QString("libx264") << QStringList{"--quality","invalid"};
        QTest::newRow("quality-duplicate") << QString("libx264") << QStringList{"--quality","current","--quality","smaller"};
        QTest::newRow("quality-and-threads") << QString("libx264") << QStringList{"--quality","current","--encoder-threads","8"};
        QTest::newRow("quality-and-nvenc-experiment") << QString("h264_nvenc") << QStringList{"--quality","balanced","--nvenc-cq","20","--nvenc-preset","p5"};
        QTest::newRow("resolved-invalid-json") << QString("libx264") << QStringList{"--resolved-config","{"};
        const auto config=QString::fromUtf8(QJsonDocument(resolveExportSettings("libx264").json()).toJson(QJsonDocument::Compact));
        QTest::newRow("resolved-cross-codec") << QString("h264_nvenc") << QStringList{"--resolved-config",config};
        QTest::newRow("resolved-plus-quality") << QString("libx264") << QStringList{"--resolved-config",config,"--quality","current"};
        QTest::newRow("resolved-plus-container") << QString("libx264") << QStringList{"--resolved-config",config,"--container","mkv"};
        QTest::newRow("mp4-on-av1") << QString("av1_nvenc") << QStringList{"--container","mp4"};
        QTest::newRow("container-unknown") << QString("libx264") << QStringList{"--container","mov"};
        QTest::newRow("container-duplicate") << QString("libx264") << QStringList{"--container","mp4","--container","mp4"};
        QTest::newRow("container-suffix-conflict") << QString("libx264") << QStringList{"--container","mp4"};
        auto mp4Config=resolveExportSettings("libx264",std::nullopt,std::nullopt,std::nullopt,ExportContainer::Mp4).json();mp4Config["muxFlags"]=QJsonValue(QJsonValue::Null);
        QTest::newRow("resolved-missing-faststart") << QString("libx264") << QStringList{"--resolved-config",QString::fromUtf8(QJsonDocument(mp4Config).toJson(QJsonDocument::Compact))};
        auto changed=resolveExportSettings("libx264").json();changed["quality"]=22;
        QTest::newRow("resolved-tampered-quality") << QString("libx264") << QStringList{"--resolved-config",QString::fromUtf8(QJsonDocument(changed).toJson(QJsonDocument::Compact))};
        const auto normal=resolveExportSettings("libx264").json();
        const QJsonObject alteredAudio{{"acodec","pcm_s16le"},{"audioBitrate",192000},{"sampleRate",44100},{"channels",1}};
        for(auto it=alteredAudio.begin();it!=alteredAudio.end();++it) {
            auto invalid=normal;invalid[it.key()]=it.value();
            QTest::newRow(qPrintable("resolved-tampered-"+it.key())) << QString("libx264") <<
                QStringList{"--resolved-config",QString::fromUtf8(QJsonDocument(invalid).toJson(QJsonDocument::Compact))};
            invalid=normal;invalid.remove(it.key());
            QTest::newRow(qPrintable("resolved-missing-"+it.key())) << QString("libx264") <<
                QStringList{"--resolved-config",QString::fromUtf8(QJsonDocument(invalid).toJson(QJsonDocument::Compact))};
            if(it.value().isDouble()) {
                invalid=normal;invalid[it.key()]=normal[it.key()].toDouble()+0.5;
                QTest::newRow(qPrintable("resolved-fractional-"+it.key())) << QString("libx264") <<
                    QStringList{"--resolved-config",QString::fromUtf8(QJsonDocument(invalid).toJson(QJsonDocument::Compact))};
            }
        }
    }
    void invalidWorkerThreadArguments() {
        QFETCH(QString,codec);QFETCH(QStringList,tail);QTemporaryDir dir(scratch());
        const auto output=dir.filePath("invalid.mkv");
        QStringList args{"--render",dir.filePath("missing-project.json"),output,"0","3",codec,"--worker"};
        args.append(tail);QProcess child;child.start(QCoreApplication::applicationFilePath(),args);
        QVERIFY(child.waitForStarted(5000));
        const bool finished=child.waitForFinished(10000);
        if(!finished){child.kill();child.waitForFinished(5000);}
        QVERIFY(finished);QCOMPARE(child.exitStatus(),QProcess::NormalExit);QCOMPARE(child.exitCode(),1);
        const auto error=QString::fromUtf8(child.readAllStandardError());
        QVERIFY2(error.contains("线程")||error.contains("参数无效")||error.contains("NVENC")||error.contains("质量")||error.contains("配置")||error.contains("容器")||error.contains("后缀")||error.contains("MP4"),qPrintable(error));
        QVERIFY(!QFileInfo::exists(output));clean(dir);
    }
    void encoderEvidenceRequiresCompleteEncodedParameters() {
        QTemporaryDir dir(scratch());const auto path=dir.filePath("header.bin");
        QVERIFY(!exportH264Evidence(path)["available"].toBool());
        auto write=[&](const QByteArray& bytes){QFile file(path);return file.open(QIODevice::WriteOnly|QIODevice::Truncate)&&file.write(bytes)==bytes.size();};
        const auto uuid=QByteArray::fromHex("dc45e9bde6d948b7962cd820d923eeef");
        const QByteArray parameters="x264 - core 165 - options: lookahead_threads=1 threads=8 sliced_threads=0 crf=22.0";
        QVERIFY(write(uuid+parameters));QVERIFY(!exportH264Evidence(path)["available"].toBool());
        QVERIFY(write(parameters+'\0'));QVERIFY(!exportH264Evidence(path)["available"].toBool());
        QVERIFY(write(uuid+QByteArray("x264 - core 165 - options: lookahead_threads=8 sliced_threads=0")+'\0'));
        const auto missing=exportH264Evidence(path);QVERIFY(!missing["available"].toBool());QVERIFY(!missing.contains("threads"));
        QVERIFY(write(uuid+parameters+'\0'));const auto complete=exportH264Evidence(path);
        QVERIFY(complete["available"].toBool());QCOMPARE(complete["threads"].toInt(),8);
        QCOMPARE(complete["lookahead_threads"].toInt(),1);QCOMPARE(complete["sliced_threads"].toInt(),0);QCOMPARE(complete["crf"].toDouble(),22.0);
        for(const auto suffix:{QByteArray(),QByteArray(" crf=nan"),QByteArray(" crf=52.0")}) {
            QVERIFY(write(uuid+QByteArray("x264 - core 165 - options: threads=8 lookahead_threads=1 sliced_threads=0")+suffix+'\0'));
            const auto invalid=exportH264Evidence(path);QVERIFY(!invalid["available"].toBool());QVERIFY(!invalid.contains("crf"));
        }
        QVERIFY(write(QByteArray(1024*1024,'x')+uuid+parameters+'\0'));
        const auto bounded=exportH264Evidence(path);QVERIFY(!bounded["available"].toBool());
        QCOMPARE(bounded["bytesRead"].toInt(),1024*1024);
    }
    void destroyWhileRunning_data() {
        QTest::addColumn<bool>("waitForEncoding");QTest::addColumn<int>("threads");QTest::addColumn<QString>("codec");QTest::addColumn<int>("quality");QTest::addColumn<bool>("mp4");
        QTest::newRow("starting") << false << 0 << QString("libx264") << -1 << false;
        QTest::newRow("encoding") << true << 0 << QString("libx264") << -1 << false;
        QTest::newRow("experimental-encoding") << true << 8 << QString("libx264") << -1 << false;
        QTest::newRow("nvenc-encoding") << true << 0 << QString("h264_nvenc") << -1 << false;
        QTest::newRow("software-smaller") << true << 0 << QString("libx264") << int(H264Quality::Smaller) << false;
        QTest::newRow("nvenc-smaller") << true << 0 << QString("h264_nvenc") << int(H264Quality::Smaller) << false;
        QTest::newRow("mp4-software-encoding") << true << 0 << QString("libx264") << int(H264Quality::Current) << true;
        QTest::newRow("mp4-nvenc-encoding") << true << 0 << QString("h264_nvenc") << int(H264Quality::Balanced) << true;
    }
    void destroyWhileRunning() {
        QFETCH(bool, waitForEncoding);QFETCH(int,threads);QFETCH(QString,codec);QFETCH(int,quality);QFETCH(bool,mp4);
        const auto container=mp4?ExportContainer::Mp4:ExportContainer::Mkv;
        QTemporaryDir dir(scratch()); QVERIFY(dir.isValid());
        auto task = std::make_unique<Export>();
        QSignalSpy done(task.get(), &Export::done), progress(task.get(), &Export::progress), stages(task.get(), &Export::stageChanged);
        task->start(project(), dir.filePath("cancel"+exportContainerExtension(container)), {{0},{240}}, codec,threads?std::optional<int>(threads):std::nullopt,
            std::nullopt,quality<0?std::nullopt:std::optional<H264Quality>(static_cast<H264Quality>(quality)),container);
        if(waitForEncoding) QTRY_VERIFY_WITH_TIMEOUT(progress.size()>1,15000);
        const auto diagnostic=task->diagnosticPath();
        QVERIFY(task->running());
        progress.clear();stages.clear();task.reset();
        QCOMPARE(progress.size(),0);QCOMPARE(stages.size(),0);
        QCOMPARE(done.size(),0); clean(dir);traceValid(report(diagnostic),"cancelled");
    }
    void interruptValidation_data() {
        QTest::addColumn<bool>("destroy");QTest::addColumn<QString>("mode");QTest::addColumn<bool>("mp4");
        QTest::newRow("destruction") << true << QString("hold-validation") << false;
        QTest::newRow("cancel") << false << QString("hold-validation") << false;
        QTest::newRow("mp4-validation-cancel") << false << QString("hold-validation") << true;
        QTest::newRow("mp4-mux-destruction") << true << QString("hold-mux") << true;
        QTest::newRow("mp4-mux-cancel") << false << QString("hold-mux") << true;
    }
    void interruptValidation() {
        QFETCH(bool, destroy);QFETCH(QString,mode);QFETCH(bool,mp4);
        const auto oldMode=qgetenv("LOCALCUT_TEST_WORKER");
        auto restore=qScopeGuard([oldMode]{if(oldMode.isNull())qunsetenv("LOCALCUT_TEST_WORKER");else qputenv("LOCALCUT_TEST_WORKER",oldMode);});
        qputenv("LOCALCUT_TEST_WORKER",mode.toUtf8());
        QTemporaryDir dir(scratch()); QVERIFY(dir.isValid());
        auto task=std::make_unique<Export>(); QSignalSpy done(task.get(),&Export::done);
        const auto container=mp4?ExportContainer::Mp4:ExportContainer::Mkv;
        task->start(project(),dir.filePath("cancel"+exportContainerExtension(container)),{{0},{240}},"libx264",std::nullopt,std::nullopt,std::nullopt,container);
        QTRY_VERIFY_WITH_TIMEOUT(!validatorMarker(dir).isEmpty(),10000);
        QFile marker(validatorMarker(dir)); QVERIFY(marker.open(QIODevice::ReadOnly));
        const auto pid=marker.readAll().toULong(); marker.close();
        std::unique_ptr<void,decltype(&CloseHandle)> validator(OpenProcess(SYNCHRONIZE,FALSE,pid),&CloseHandle);
        QVERIFY(validator); QCOMPARE(WaitForSingleObject(validator.get(),0),DWORD(WAIT_TIMEOUT));
        const auto diagnostic=task->diagnosticPath();
        if(destroy){task.reset();QCOMPARE(done.size(),0);}
        else{task->cancel();QTRY_COMPARE_WITH_TIMEOUT(done.size(),1,10000);QVERIFY(done[0][1].toString().contains("取消"));}
        QCOMPARE(WaitForSingleObject(validator.get(),0),DWORD(WAIT_OBJECT_0)); clean(dir);traceValid(report(diagnostic),"cancelled");
        QCOMPARE(report(diagnostic)["terminatedPhase"].toString(),mode=="hold-mux"?QString("encode"):QString("frame_count"));
    }
    void sourceChangeAtExportBoundary_data() {
        QTest::addColumn<QString>("phase");
        QTest::addColumn<bool>("referenced");
        QTest::newRow("validator-child-and-occupied-target") << QString("frame_count") << true;
        QTest::newRow("commit-notification-before-rename") << QString("commit") << true;
        QTest::newRow("outside-the-exported-range") << QString("commit") << false;
    }
    void sourceChangeAtExportBoundary() {
        QFETCH(QString,phase);
        QFETCH(bool,referenced);
        const bool validating = phase == "frame_count";
        const auto oldMode = qgetenv("LOCALCUT_TEST_WORKER");
        auto restore = qScopeGuard([oldMode]{
            if (oldMode.isNull()) qunsetenv("LOCALCUT_TEST_WORKER");
            else qputenv("LOCALCUT_TEST_WORKER",oldMode);
        });
        if (validating) qputenv("LOCALCUT_TEST_WORKER","hold-validation");

        QTemporaryDir inputs(scratch()), outputs(scratch());
        QVERIFY(inputs.isValid() && outputs.isValid());
        auto snapshot = project();
        const auto clip = std::find_if(snapshot.clips.begin(),snapshot.clips.end(),[&](const Clip& item) {
            return item.track == Track::Video && (referenced ? item.start.value == 0 : item.start.value >= 3);
        });
        QVERIFY(clip != snapshot.clips.end());
        auto asset = std::find_if(snapshot.assets.begin(),snapshot.assets.end(),[&](const Asset& item){return item.id == clip->asset;});
        QVERIFY(asset != snapshot.assets.end());
        const QString original = asset->path;
        const QString watched = inputs.filePath("source.mkv");
        const QString replacement = inputs.filePath("new.mkv");
        // Even byte-identical media at the same path has a different file identity after replacement.
        QVERIFY(QFile::copy(original,watched));
        QVERIFY(QFile::copy(original,replacement));
        asset->path = watched;
        if (!referenced) {
            // The other clip shares a watched directory, while its own time span is outside this export.
            const auto firstVideo = std::find_if(snapshot.clips.begin(),snapshot.clips.end(),[](const Clip& item){
                return item.track == Track::Video && item.start.value == 0;
            });
            QVERIFY(firstVideo != snapshot.clips.end());
            auto active = std::find_if(snapshot.assets.begin(),snapshot.assets.end(),[&](const Asset& item){return item.id == firstVideo->asset;});
            QVERIFY(active != snapshot.assets.end() && active != asset);
            const QString activePath = inputs.filePath("active.mkv");
            QVERIFY(QFile::copy(active->path,activePath));
            active->path = activePath;
        }
        const auto replaceSource = [&] {
            return MoveFileExW(reinterpret_cast<LPCWSTR>(replacement.utf16()),
                               reinterpret_cast<LPCWSTR>(watched.utf16()),MOVEFILE_REPLACE_EXISTING) != FALSE;
        };

        Export task;
        QSignalSpy done(&task,&Export::done), progress(&task,&Export::progress);
        const QString target = outputs.filePath("movie.mkv");
        bool replaced = false;
        if (!validating) {
            // Change the path synchronously after successful validation, before the parent publishes.
            connect(&task,&Export::stageChanged,this,[&](const QString& stage){
                if (stage == QStringLiteral("正在提交")) replaced = replaceSource();
            });
        }
        task.start(snapshot,target,{{0},{3}},"libx264");
        std::unique_ptr<void,decltype(&CloseHandle)> validator(nullptr,&CloseHandle);
        if (validating) {
            QTRY_VERIFY_WITH_TIMEOUT(!validatorMarker(outputs).isEmpty(),10000);
            QFile marker(validatorMarker(outputs));
            QVERIFY(marker.open(QIODevice::ReadOnly));
            validator.reset(OpenProcess(SYNCHRONIZE,FALSE,marker.readAll().toULong()));
            marker.close();
            QVERIFY(validator);
            QCOMPARE(WaitForSingleObject(validator.get(),0),DWORD(WAIT_TIMEOUT));
            // A different valid movie appears at the reserved destination during the run.
            QVERIFY(QFile::copy(original,target));
            replaced = replaceSource();
        }
        QTRY_COMPARE_WITH_TIMEOUT(done.size(),1,10000);
        QVERIFY2(replaced,"The source replacement must succeed before testing the export outcome.");
        const auto result = report(task.diagnosticPath());
        if (!referenced) {
            traceValid(result,"success");
            QCOMPARE(done[0][0].toString(),target);
            QVERIFY(done[0][1].toString().isEmpty());
            clean(outputs,1);
            return;
        }
        traceValid(result,"source_changed");
        QCOMPARE(result["terminatedPhase"].toString(),phase);
        QVERIFY(!result["retainedStagedFile"].toBool());
        QVERIFY(!task.running());
        QVERIFY(done[0][0].toString().isEmpty());
        QVERIFY2(done[0][1].toString().contains(QStringLiteral("重新定位")),qPrintable(done[0][1].toString()));
        QCOMPARE(result["error"].toString(),done[0][1].toString());
        for (const auto& value : progress) QVERIFY(value[0].toInt() < 100);
        if (validating) {
            QCOMPARE(WaitForSingleObject(validator.get(),0),DWORD(WAIT_OBJECT_0));
            QFile retained(target), reference(original);
            QVERIFY(retained.open(QIODevice::ReadOnly) && reference.open(QIODevice::ReadOnly));
            QVERIFY(retained.readAll() == reference.readAll());
        } else {
            QVERIFY(!QFileInfo::exists(target));
        }
        clean(outputs,validating ? 1 : 0);
    }
    void validationBudgetAndTimeout() {
        QVERIFY_EXCEPTION_THROWN(validationTimeoutMs({0}),std::runtime_error);
        const int longBudget=validationTimeoutMs({16*60*30});
        QVERIFY(longBudget>=4*16*60*1000);
        QVERIFY(longBudget>validationTimeoutMs({240}));
        QVERIFY(validationTimeoutMs({24*60*60*30})>longBudget);
        QCOMPARE(runValidationProcess(QCoreApplication::applicationFilePath(),{"--validation-helper","150"},2000).trimmed(),QByteArray("complete"));
        QVERIFY_EXCEPTION_THROWN(runValidationProcess(QCoreApplication::applicationFilePath(),{"--validation-helper","10000"},100),ValidationTimeout);
        QVERIFY_EXCEPTION_THROWN(runValidationProcess(QCoreApplication::applicationFilePath(),{"--validation-failure"},2000),std::runtime_error);
    }
    void validationTimeoutKeepsStagedOutput_data() {
        QTest::addColumn<bool>("mp4");QTest::newRow("mkv") << false;QTest::newRow("mp4") << true;
    }
    void validationTimeoutKeepsStagedOutput() {
        QFETCH(bool,mp4);const auto container=mp4?ExportContainer::Mp4:ExportContainer::Mkv;
        const auto extension=exportContainerExtension(container);
        const auto oldMode=qgetenv("LOCALCUT_TEST_WORKER");
        auto restore=qScopeGuard([oldMode]{if(oldMode.isNull())qunsetenv("LOCALCUT_TEST_WORKER");else qputenv("LOCALCUT_TEST_WORKER",oldMode);});
        qputenv("LOCALCUT_TEST_WORKER","timeout-validation");
        QTemporaryDir dir(scratch()); QVERIFY(dir.isValid());
        Export task;QSignalSpy done(&task,&Export::done);
        const auto target=dir.filePath("unverified"+extension);
        task.start(project(),target,{{0},{240}},"libx264",std::nullopt,std::nullopt,H264Quality::Smaller,container);
        QTRY_COMPARE_WITH_TIMEOUT(done.size(),1,15000);
        QVERIFY(!task.running());QVERIFY(!QFileInfo::exists(target));QVERIFY(done[0][0].toString().isEmpty());
        auto entries=QDir(dir.path()).entryList({".localcut-*"},QDir::Dirs|QDir::Hidden|QDir::NoDotAndDotDot);entries.removeAll(".localcut-exports");
        QCOMPARE(entries.size(),1);
        const auto retained=QDir(dir.filePath(entries[0])).filePath("render"+extension);
        QFile file(retained);QVERIFY(file.open(QIODevice::ReadOnly));QCOMPARE(file.readAll(),QByteArray("encoded-but-not-validated"));
        QVERIFY(done[0][1].toString().contains(retained));
        const auto result=report(task.diagnosticPath());traceValid(result,"timeout");
        QCOMPARE(result["terminatedPhase"].toString(),QString("frame_count"));QVERIFY(result["retainedStagedFile"].toBool());
    }
    void cancelWhileStarting() {
        QTemporaryDir dir(scratch()); QVERIFY(dir.isValid());
        Export task; QSignalSpy done(&task, &Export::done);
        task.start(project(), dir.filePath("cancel.mkv"), {{0},{240}}, "libx264");
        task.cancel();
        QTRY_COMPARE_WITH_TIMEOUT(done.size(), 1, 15000);
        QVERIFY(!task.running()); QVERIFY(done[0][0].toString().isEmpty());
        QVERIFY(done[0][1].toString().contains("取消")); clean(dir);
    }
    void cancelDuringEncodingAndRetry_data() {
        QTest::addColumn<bool>("mp4");QTest::newRow("mkv") << false;QTest::newRow("mp4") << true;
    }
    void cancelDuringEncodingAndRetry() {
        QFETCH(bool,mp4);const auto container=mp4?ExportContainer::Mp4:ExportContainer::Mkv;
        const auto extension=exportContainerExtension(container);
        QTemporaryDir dir(scratch()); QVERIFY(dir.isValid());
        Export task; QSignalSpy done(&task, &Export::done), progress(&task, &Export::progress);
        task.start(project(), dir.filePath("cancel"+extension), {{0},{240}}, "libx264",std::nullopt,std::nullopt,std::nullopt,container);
        QTRY_VERIFY_WITH_TIMEOUT(progress.size()>1, 15000);
        task.cancel();
        QTRY_COMPARE_WITH_TIMEOUT(done.size(), 1, 15000);
        QVERIFY(!task.running()); QVERIFY(done[0][1].toString().contains("取消")); clean(dir);
        const auto first=report(task.diagnosticPath());traceValid(first,"cancelled");
        auto snapshot = project();
        const auto target = dir.filePath("success"+extension);
        task.start(snapshot, target, {{119},{122}}, "libx264",std::nullopt,std::nullopt,std::nullopt,container);
        snapshot.clips.clear(); // Editing after start cannot alter the saved worker snapshot.
        QTRY_COMPARE_WITH_TIMEOUT(done.size(), 2, 30000);
        QVERIFY2(done[1][1].toString().isEmpty(), qPrintable(done[1][1].toString()));
        QCOMPARE(done[1][0].toString(), target); QVERIFY(QFileInfo(target).size() > 0);
        QVERIFY(!task.running()); clean(dir, 1);
        const auto result=report(task.diagnosticPath());traceValid(result,"success");
        QVERIFY(result["taskId"]!=first["taskId"]);QCOMPARE(result["outputBytes"].toInteger(),QFileInfo(target).size());
        QStringList names;for(const auto& value:result["phases"].toArray())names<<value.toObject()["name"].toString();
        QCOMPARE(names,QStringList({"prepare","encode","frame_count","decode_check","worker_exit","commit","cleanup"}));
        QCOMPARE(result["settings"].toObject()["quality"].toInt(),18);
        QCOMPARE(result["project"].toObject()["clips"].toArray().size(),int(project().clips.size()));
        QVERIFY(result["workerFirstFrameContext"].toObject()["affinityAvailable"].toBool());
        QVERIFY(!result["outputProbe"].toObject().isEmpty());
        QVERIFY_EXCEPTION_THROWN(task.start(project(), target, {{0},{1}}, "libx264",std::nullopt,std::nullopt,std::nullopt,container), std::runtime_error);
        clean(dir, 1);
    }
    void completionCannotBeReplacedByProgressReceiver() {
        QTemporaryDir dir(scratch());Export task;QSignalSpy done(&task,&Export::done);
        const auto target=dir.filePath("first.mkv");bool rejected=false,committed=false;
        connect(&task,&Export::progress,&task,[&](int value){
            if(value!=100)return;
            committed=QFileInfo::exists(target)&&report(task.diagnosticPath())["status"]=="success";
            try {task.start(project(),dir.filePath("second.mkv"),{{0},{3}},"libx264");}
            catch(const std::runtime_error&){rejected=true;}
        });
        task.start(project(),target,{{0},{3}},"libx264");
        QTRY_COMPARE_WITH_TIMEOUT(done.size(),1,30000);
        QVERIFY(committed);QVERIFY(rejected);QCOMPARE(done[0][0].toString(),target);
        QVERIFY(!task.running());QVERIFY(!QFileInfo::exists(dir.filePath("second.mkv")));
    }
    void destructionFromTerminalProgressIsSafe() {
        QTemporaryDir dir(scratch());auto task=std::make_unique<Export>();
        QSignalSpy done(task.get(),&Export::done);const auto target=dir.filePath("completed.mkv");
        connect(task.get(),&Export::progress,this,[&](int value){if(value==100)task.reset();});
        task->start(project(),target,{{0},{3}},"libx264");const auto diagnostic=task->diagnosticPath();
        QTRY_VERIFY_WITH_TIMEOUT(!task,30000);QCOMPARE(done.size(),0);QVERIFY(QFileInfo::exists(target));
        const auto result=report(diagnostic);traceValid(result,"success");
        for(const auto& phase:result["phases"].toArray())QVERIFY(!phase.toObject()["name"].toString().isEmpty());
    }
    void destructionFromCommitNoticeIsSafe() {
        QTemporaryDir dir(scratch());
        auto task = std::make_unique<Export>();
        const auto target = dir.filePath("unpublished.mkv");
        QSignalSpy done(task.get(),&Export::done);
        connect(task.get(),&Export::stageChanged,this,[&](const QString& stage){
            if (stage == QStringLiteral("正在提交")) task.reset();
        });
        task->start(project(),target,{{0},{3}},"libx264");
        const auto diagnostic = task->diagnosticPath();
        QTRY_VERIFY_WITH_TIMEOUT(!task,30000);
        QCOMPARE(done.size(),0);
        clean(dir);
        const auto result = report(diagnostic);
        traceValid(result,"cancelled");
        QCOMPARE(result["terminatedPhase"].toString(),QStringLiteral("commit"));
    }
    void failedWorkerKeepsDiagnostic_data() {
        QTest::addColumn<QString>("codec");
        QTest::newRow("software") << QString("libx264");
        QTest::newRow("nvenc-no-fallback") << QString("h264_nvenc");
    }
    void failedWorkerKeepsDiagnostic() {
        QFETCH(QString,codec);
        const auto oldMode=qgetenv("LOCALCUT_TEST_WORKER");
        auto restore=qScopeGuard([oldMode]{if(oldMode.isNull())qunsetenv("LOCALCUT_TEST_WORKER");else qputenv("LOCALCUT_TEST_WORKER",oldMode);});
        qputenv("LOCALCUT_TEST_WORKER","fail-encode");
        QTemporaryDir dir(scratch());Export task;QSignalSpy done(&task,&Export::done);
        task.start(project(),dir.filePath("failed.mkv"),{{0},{3}},codec,std::nullopt,std::nullopt,H264Quality::Smaller);
        QTRY_COMPARE_WITH_TIMEOUT(done.size(),1,10000);QVERIFY(!done[0][1].toString().isEmpty());
        clean(dir);const auto result=report(task.diagnosticPath());traceValid(result,"failed");
        QCOMPARE(result["terminatedPhase"].toString(),QString("encode"));
        QCOMPARE(result["settings"].toObject()["vcodec"].toString(),codec);
        QCOMPARE(result["settings"].toObject()["qualityLevel"].toString(),QString("smaller"));
        QVERIFY(!result["encoderEvidence"].toObject()["available"].toBool());
    }
    void commitFailurePreservesValidatedMedia_data() {
        QTest::addColumn<bool>("mp4");QTest::newRow("mkv") << false;QTest::newRow("mp4") << true;
    }
    void commitFailurePreservesValidatedMedia() {
        QFETCH(bool,mp4);const auto container=mp4?ExportContainer::Mp4:ExportContainer::Mkv;
        QTemporaryDir dir(scratch());Export task;QSignalSpy done(&task,&Export::done),progress(&task,&Export::progress);
        const auto target=dir.filePath("occupied"+exportContainerExtension(container));
        task.start(project(),target,{{0},{3}},"libx264",std::nullopt,std::nullopt,std::nullopt,container);
        QFile existing(target);QVERIFY(existing.open(QIODevice::WriteOnly));existing.write("do not overwrite");existing.close();
        QTRY_COMPARE_WITH_TIMEOUT(done.size(),1,30000);QVERIFY(!done[0][1].toString().isEmpty());
        const auto result=report(task.diagnosticPath());traceValid(result,"failed");
        QCOMPARE(result["terminatedPhase"].toString(),QString("commit"));QVERIFY(result["retainedStagedFile"].toBool());
        QVERIFY(existing.open(QIODevice::ReadOnly));QCOMPARE(existing.readAll(),QByteArray("do not overwrite"));
        for(const auto& value:progress)QVERIFY(value[0].toInt()<100);
    }
    void diagnosticCreationFailureCleansUp() {
        QTemporaryDir dir(scratch());QFile blocker(dir.filePath(".localcut-exports"));
        QVERIFY(blocker.open(QIODevice::WriteOnly));blocker.close();Export task;
        QVERIFY_EXCEPTION_THROWN(task.start(project(),dir.filePath("output.mkv"),{{0},{3}},"libx264"),std::runtime_error);
        QVERIFY(!task.running());clean(dir);QVERIFY(task.diagnosticPath().isEmpty());
    }
    void mp4TailSizes_data() {
        QTest::addColumn<int>("frames");
        QTest::newRow("one-video-frame") << 1;
        QTest::newRow("whole-aac-units") << 16;
    }
    void mp4TailSizes() {
        QFETCH(int,frames);
        QTemporaryDir dir(scratch());QVERIFY(dir.isValid());
        const auto path=dir.filePath("end.mp4");
        Export task;QSignalSpy done(&task,&Export::done);
        task.start(project(),path,{{10},{10+frames}},"libx264",std::nullopt,std::nullopt,
                   H264Quality::Current,ExportContainer::Mp4);
        QTRY_COMPARE_WITH_TIMEOUT(done.size(),1,30000);
        QVERIFY2(done[0][1].toString().isEmpty(),qPrintable(done[0][1].toString()));
        const auto probe=report(task.diagnosticPath())["outputProbe"].toObject();
        const auto streams=probe["streams"].toArray();
        const auto audio=std::find_if(streams.begin(),streams.end(),[](const QJsonValue& stream){
            return stream.toObject()["codec_type"]=="audio";
        });
        QVERIFY(audio!=streams.end());
        QCOMPARE(audio->toObject()["time_base"].toString(),QString("1/48000"));
        QCOMPARE(audio->toObject()["duration_ts"].toInteger(),qint64(frames)*1600);
        const double movieEnd=probe["format"].toObject()["duration"].toString().toDouble();
        QVERIFY(std::abs(movieEnd-double(frames)/30.0)<=0.000001);
        const auto pcm=runValidationProcess(mediaTool("ffmpeg"),
            {"-v","error","-xerror","-i",path,"-map","0:a:0","-f","s16le","pipe:1"},15000);
        QCOMPARE(pcm.size(),qsizetype(frames)*1600*2*qsizetype(sizeof(qint16)));
    }
    void mp4PresentationBoundaries_data() {
        QTest::addColumn<QString>("change");QTest::addColumn<int>("frames");QTest::addColumn<bool>("accepted");
        QTest::newRow("negative-dts-and-aac-priming") << QString() << 30 << true;
        QTest::newRow("coded-packet-with-discard") << QString("tail-padding") << 30 << true;
        QTest::newRow("one-frame") << QString("short-duration-and-discard") << 1 << true;
        QTest::newRow("whole-aac-blocks") << QString() << 16 << true;
        QTest::newRow("51-frames-320-discard") << QString("short-duration-and-discard") << 51 << true;
        QTest::newRow("50-frames-896-discard") << QString("short-duration-and-discard") << 50 << true;
        QTest::newRow("51-frames-320-padded") << QString("untrimmed-output") << 51 << false;
        QTest::newRow("50-frames-896-padded") << QString("untrimmed-output") << 50 << false;
        for(const auto name:{"audio-start","missing-priming","video-start","video-tail","backwards-dts",
                             "missing-duration","excessive-padding","missing-stream-index","coarse-timebase",
                             "audio-extra-sample","movie-extra-sample","untrimmed-packet","missing-tail-sample",
                             "inconsistent-discard"})
            QTest::newRow(name) << QString(name) << 30 << false;
    }
    void mp4PresentationBoundaries() {
        QFETCH(QString,change);QFETCH(int,frames);QFETCH(bool,accepted);
        const int count=frames*1600, tailStart=(count-1)/1024*1024, validTail=count-tailStart;
        auto seconds=[](double value){return QString::number(value,'f',6);};
        const QString duration=seconds(frames/30.0);
        QJsonObject video{{"index",0},{"codec_type","video"},{"time_base","1/15360"},{"start_time","0"},{"duration",duration}};
        QJsonObject audio{{"index",1},{"codec_type","audio"},{"time_base","1/48000"},{"start_pts",0},
                          {"duration_ts",count},{"start_time","0"},{"duration",duration}};
        QJsonObject format{{"start_time","0"},{"duration",duration}};
        auto packet=[](int stream,double pts,double dts,double duration) {
            const int rate=stream?48000:15360;
            return QJsonObject{{"stream_index",stream},{"codec_type",stream?"audio":"video"},
                {"pts",qRound64(pts*rate)},{"duration",qRound64(duration*rate)},
                {"pts_time",QString::number(pts,'f',6)},{"dts_time",QString::number(dts,'f',6)},
                {"duration_time",QString::number(duration,'f',6)}};
        };
        auto priming=packet(1,-1024.0/48000,-1024.0/48000,1024.0/48000);
        priming["side_data_list"]=QJsonArray{QJsonObject{{"side_data_type","Skip Samples"},{"skip_samples",1024},{"discard_padding",0}}};
        QJsonArray head{packet(0,0,-2.0/30,1.0/30),priming,packet(0,2.0/30,-1.0/30,1.0/30),
            packet(0,1.0/30,0,1.0/30),packet(1,0,0,1024.0/48000)};
        int packetLength=validTail;
        int discard=0;
        if(change=="untrimmed-output"||change=="untrimmed-packet"||change=="tail-padding")packetLength=1024;
        if(change=="missing-tail-sample")--packetLength;
        if(change=="tail-padding"||change=="short-duration-and-discard")discard=1024-validTail;
        if(change=="excessive-padding")discard=2048;
        if(change=="inconsistent-discard")discard=1;
        auto lastAudio=packet(1,tailStart/48000.0,tailStart/48000.0,packetLength/48000.0);
        if(discard)lastAudio["side_data_list"]=QJsonArray{QJsonObject{{"side_data_type","Skip Samples"},
            {"skip_samples",0},{"discard_padding",discard}}};
        QJsonArray tail{packet(0,(frames-1)/30.0,(frames-3)/30.0,1.0/30),lastAudio};
        if(change=="untrimmed-output"||change=="audio-extra-sample"){
            const int padded=change=="untrimmed-output"?tailStart+1024:count+1;
            audio["duration_ts"]=padded;audio["duration"]=seconds(padded/48000.0);
            if(change=="untrimmed-output")format["duration"]=audio["duration"];
        }
        if(change=="movie-extra-sample")format["duration"]=seconds((count+1)/48000.0);
        if(change=="audio-start"){audio["start_time"]="0.01";audio["start_pts"]=480;}
        if(change=="missing-priming"){priming.remove("side_data_list");head[1]=priming;}
        if(change=="video-start")head[0]=packet(0,1.0/30,-2.0/30,1.0/30);
        if(change=="video-tail")tail[0]=packet(0,28.0/30,27.0/30,1.0/30);
        if(change=="backwards-dts")head[3]=packet(0,1.0/30,-3.0/30,1.0/30);
        if(change=="missing-duration"){lastAudio.remove("duration_time");tail[1]=lastAudio;}
        if(change=="missing-stream-index")audio.remove("index");
        if(change=="coarse-timebase")video["time_base"]="1/2";
        const QJsonObject probe{{"streams",QJsonArray{video,audio}},{"format",format}};
        const auto evidence=exportMp4TimingEvidence(probe,head,tail,{frames});
        QCOMPARE(evidence["available"].toBool(),accepted);
        if(accepted) {
            QVERIFY(evidence["negativeDecodeTimestampsAllowed"].toBool());QVERIFY(!evidence["audioCompared"].toBool());
            QCOMPARE(evidence["audioFirstSkipSamples"].toInt(),1024);
            QVERIFY(std::abs(evidence["audioPresentationStartSeconds"].toDouble())<0.000001);
            QVERIFY(evidence["videoFirstPresentationPacket"].toObject()["dts_time"].toString().toDouble()<0);
            QCOMPARE(evidence["audioLastDiscardPaddingSamples"].toInt(),discard);
            QCOMPARE(evidence["audioLastValidSamples"].toInt(),validTail);
            QCOMPARE(evidence["audioStreamDurationSamples"].toInt(),count);
        }else QVERIFY(!evidence["reason"].toString().isEmpty());
    }
    void invalidContainerAndSuffix() {
        QTemporaryDir dir(scratch());Export task;
        for(const auto container:{ExportContainer::Mkv,ExportContainer::Mp4}) {
            const auto wrong=container==ExportContainer::Mkv?"wrong.mp4":"wrong.mkv";
            for(const auto& name:{QString(wrong),QString("wrong.mov"),QString("missing-extension"),QString()})
                QVERIFY_EXCEPTION_THROWN(task.start(project(),name.isEmpty()?name:dir.filePath(name),{{0},{3}},"libx264",std::nullopt,std::nullopt,std::nullopt,container),std::runtime_error);
        }
        QVERIFY_EXCEPTION_THROWN(task.start(project(),dir.filePath("av1.mp4"),{{0},{3}},"av1_nvenc",std::nullopt,std::nullopt,std::nullopt,ExportContainer::Mp4),std::runtime_error);
        QVERIFY_EXCEPTION_THROWN(resolveExportSettings("libx264",std::nullopt,std::nullopt,std::nullopt,static_cast<ExportContainer>(9)),std::runtime_error);
        QVERIFY(!task.running());QVERIFY(task.diagnosticPath().isEmpty());clean(dir);
    }
    void muxFailureNeverCommits() {
        const auto oldMode=qgetenv("LOCALCUT_TEST_WORKER");
        auto restore=qScopeGuard([oldMode]{if(oldMode.isNull())qunsetenv("LOCALCUT_TEST_WORKER");else qputenv("LOCALCUT_TEST_WORKER",oldMode);});
        qputenv("LOCALCUT_TEST_WORKER","fail-mux");
        QTemporaryDir dir(scratch());Export task;QSignalSpy done(&task,&Export::done),progress(&task,&Export::progress);
        const auto target=dir.filePath("failed.mp4");
        task.start(project(),target,{{0},{3}},"libx264",std::nullopt,std::nullopt,H264Quality::Current,ExportContainer::Mp4);
        QTRY_COMPARE_WITH_TIMEOUT(done.size(),1,10000);QVERIFY(done[0][1].toString().contains("封装"));
        QVERIFY(!QFileInfo::exists(target));clean(dir);const auto result=report(task.diagnosticPath());traceValid(result,"failed");
        QCOMPARE(result["terminatedPhase"].toString(),QString("encode"));QVERIFY(!result["retainedStagedFile"].toBool());
        QCOMPARE(result["settings"].toObject()["container"].toString(),QString("mp4"));
        for(const auto& value:progress)QVERIFY(value[0].toInt()<100);
    }
    void invalidDestination() {
        QTemporaryDir dir(scratch()); QVERIFY(dir.isValid());
        Export task;
        QVERIFY_EXCEPTION_THROWN(task.start(project(), dir.filePath("absent/render.mkv"), {{0},{1}}, "libx264"), std::runtime_error);
        QVERIFY(!task.running()); clean(dir);
    }
    void shortenedVideo_data() {
        QTest::addColumn<QString>("kind");
        QTest::addColumn<int>("begin");
        QTest::addColumn<int>("end");
        QTest::addColumn<bool>("available");
        QTest::newRow("two-clips")       << QString("video") << 0 << 60 << false;
        QTest::newRow("exact-end")       << QString("video") << 0 << 10 << true;
        QTest::newRow("one-frame-over")  << QString("video") << 0 << 11 << false;
        QTest::newRow("last-frame")      << QString("video") << 9 << 10 << true;
        QTest::newRow("starts-at-eof")   << QString("video") << 10 << 11 << false;
        QTest::newRow("intact-second")   << QString("video") << 30 << 60 << true;
        QTest::newRow("trim-exact")      << QString("trim") << 8 << 12 << true;
        QTest::newRow("trim-one-over")   << QString("trim") << 8 << 13 << false;
        QTest::newRow("long-audio")      << QString("linked") << 0 << 60 << false;
        QTest::newRow("long-audio-one-over") << QString("linked") << 0 << 11 << false;
        QTest::newRow("24fps-prefix")    << QString("24fps") << 0 << 10 << true;
        QTest::newRow("24fps-one-over")  << QString("24fps") << 0 << 11 << false;
        QTest::newRow("linked-prefix")   << QString("linked") << 2 << 10 << true;
        QTest::newRow("only-use-audio")  << QString("audio") << 0 << 30 << true;
    }
    void shortenedVideo() {
        QFETCH(QString,kind);QFETCH(int,begin);QFETCH(int,end);QFETCH(bool,available);
        QTemporaryDir inputs(scratch()),outputs(scratch());
        QVERIFY(inputs.isValid()&&outputs.isValid());
        const auto first=inputs.filePath("首段 红.mkv"),second=inputs.filePath("blue.mkv");
        const auto replacement=inputs.filePath("short.mkv");
        const bool withAudio=kind=="linked"||kind=="audio";
        const int fps=kind=="24fps"?24:30;
        const auto makeVideo=[fps](const QString& path,const QString& color,bool shortVideo,bool audio){
            QStringList args{"-v","error","-f","lavfi","-i",
                QString("color=c=%1:s=320x180:r=%2:d=%3").arg(color).arg(fps).arg(shortVideo?"0.333":"1")};
            if(audio)args<<"-f"<<"lavfi"<<"-i"<<"sine=frequency=440:sample_rate=48000:duration=1"
                         <<"-ac"<<"2"<<"-c:a"<<"pcm_s16le";
            args<<"-c:v"<<"libx264"<<"-pix_fmt"<<"yuv420p"<<"-g"<<"15"<<path;
            runValidationProcess(mediaTool("ffmpeg"),args,15000);
        };
        makeVideo(first,"red",false,withAudio);
        makeVideo(second,"blue",false,false);
        makeVideo(replacement,"red",true,withAudio);
        const auto inspect=[&](const QString& path,int frames){
            const auto data=runValidationProcess(mediaTool("ffprobe"),
                {"-v","error","-show_streams","-show_format","-count_frames","-of","json",path},15000);
            const auto streams=QJsonDocument::fromJson(data).object()["streams"].toArray();
            require(!streams.isEmpty()&&streams.first().toObject()["nb_read_frames"].toString().toInt()==frames,
                    "视频测试样本的实际帧数错误。");
            return parseProbe(data,path);
        };
        Project p;
        p.assets={inspect(first,fps),inspect(second,fps)};
        const auto& a=p.assets.front();
        if(kind=="audio"){
            p.insert(a.id,{0},Track::Original,a.audioIndex());
        }else{
            const bool trim=kind=="trim";
            const auto id=p.insert(a.id,{trim?2:0},Track::Video,a.audioIndex());
            if(trim)p.trim(id,{7},{32}); // [7,32) reads [5,30).
            p.insert(p.assets.back().id,p.length(),Track::Video,-1);
        }
        const auto saved=inputs.filePath("cut.json");
        p.save(saved);
        const auto backup=inputs.filePath("original.mkv");
        const bool retry=kind=="video"&&begin==0&&end==60;
        if(retry)QVERIFY(QFile::copy(first,backup));
        const auto shorter=inspect(replacement,fps/3);
        if(withAudio)QCOMPARE(floorFrame(shorter.duration).value,30);
        QVERIFY(MoveFileExW(reinterpret_cast<LPCWSTR>(replacement.utf16()),
                            reinterpret_cast<LPCWSTR>(first.utf16()),MOVEFILE_REPLACE_EXISTING));
        const auto reopened=Project::load(saved);
        QCOMPARE(reopened,p);
        const auto output=outputs.filePath("range.mkv");
        Export task;QSignalSpy done(&task,&Export::done);
        task.start(reopened,output,{{begin},{end}},"libx264");
        QTRY_COMPARE_WITH_TIMEOUT(done.size(),1,30000);
        const auto error=done.first()[1].toString();
        const auto result=report(task.diagnosticPath());
        const auto decodeColors=[&](){
            // Inspect the decoded pictures independently of the MLT reference graph.
            const auto rgb=runValidationProcess(mediaTool("ffmpeg"),{"-v","error","-i",output,
                "-an","-vf","scale=1:1","-pix_fmt","rgb24","-f","rawvideo","pipe:1"},15000);
            require(rgb.size()==(end-begin)*3,"导出画面帧数错误。");
            QString colors;
            for(int i=0;i<rgb.size();i+=3){
                const int r=quint8(rgb[i]),g=quint8(rgb[i+1]),b=quint8(rgb[i+2]);
                colors+=r>180&&b<70?'R':b>180&&r<70?'B':r<30&&g<30&&b<30?'K':'?';
            }
            return colors;
        };
        if(error.isEmpty()){
            const auto colors=decodeColors();
            qInfo().noquote()<<"Decoded frames:"<<colors;
            QVERIFY2(available,"Insufficient source accepted");
            QCOMPARE(colors,QString(end-begin,kind=="audio"?'K':begin==30?'B':'R'));
            traceValid(result,"success");
        }else{
            QVERIFY2(!available,qPrintable(error));
            QVERIFY2(error.contains("时长不足")&&error.contains(QFileInfo(first).fileName()),qPrintable(error));
            QVERIFY(done.first()[0].toString().isEmpty());
            traceValid(result,"failed");
            QCOMPARE(result["terminatedPhase"].toString(),QString("prepare"));
            QVERIFY(!result.contains("workerConfiguration"));
            QVERIFY(!result["retainedStagedFile"].toBool());
        }
        QCOMPARE(QFileInfo::exists(output),available);
        clean(outputs,available?1:0);
        if(retry){
            QVERIFY(MoveFileExW(reinterpret_cast<LPCWSTR>(backup.utf16()),
                                reinterpret_cast<LPCWSTR>(first.utf16()),MOVEFILE_REPLACE_EXISTING));
            task.start(reopened,output,{{begin},{end}},"libx264");
            QTRY_COMPARE_WITH_TIMEOUT(done.size(),2,30000);
            QVERIFY2(done.last()[1].toString().isEmpty(),qPrintable(done.last()[1].toString()));
            QCOMPARE(decodeColors(),QString(30,'R')+QString(30,'B'));
            traceValid(report(task.diagnosticPath()),"success");
            clean(outputs,1);
        }
        QCOMPARE(Project::load(saved),p);
    }
    void shortenedExternalAudio_data() {
        QTest::addColumn<int>("begin");QTest::addColumn<int>("end");QTest::addColumn<bool>("available");
        QTest::newRow("before-audio") << 0 << 12 << true;
        QTest::newRow("ends-at-last-sample") << 12 << 18 << true;
        QTest::newRow("one-frame-missing") << 12 << 19 << false;
    }
    void shortenedExternalAudio() {
        QFETCH(int,begin);QFETCH(int,end);QFETCH(bool,available);
        const auto fixture=project();
        const auto wav=std::find_if(fixture.assets.begin(),fixture.assets.end(),[](const Asset& a){return !a.isImage()&&!a.hasVideo();});
        QVERIFY(wav!=fixture.assets.end());
        const int actualFrames=floorFrame(wav->duration).value;
        QVERIFY(actualFrames>=6);
        Project saved;
        saved.assets.push_back(*wav);
        saved.assets.back().duration=frameTime({actualFrames+30});
        const auto id=saved.insert(wav->id,{12},std::nullopt,wav->audioIndex());
        auto& clip=saved.clip(id);
        clip.sourceIn=frameTime({actualFrames-6});
        clip.duration={18};
        saved.validate();
        // A shorter replacement is still valid if every retained edit fits.
        auto relinked=saved;
        relinked.assets.front()=*wav;
        QVERIFY_EXCEPTION_THROWN(relinked.validate(),std::runtime_error);
        relinked.clip(id).duration={6};
        relinked.validate();

        QTemporaryDir dir(scratch());QVERIFY(dir.isValid());
        const auto target=dir.filePath("range.mkv");
        Export task;QSignalSpy done(&task,&Export::done);
        task.start(saved,target,{{begin},{end}},"libx264");
        QTRY_COMPARE_WITH_TIMEOUT(done.size(),1,30000);
        const auto error=done.front()[1].toString();
        if(available)QVERIFY2(error.isEmpty(),qPrintable(error));
        else QVERIFY2(error.contains("时长不足")&&error.contains(QFileInfo(wav->path).fileName()),qPrintable(error));
        QCOMPARE(QFileInfo::exists(target),available);
        clean(dir,available?1:0);
    }
    void rangeWithBlackGapAndExternalAudio_data() {
        QTest::addColumn<bool>("mp4");QTest::addColumn<QString>("codec");
        QTest::newRow("mkv") << false << QString("libx264");
        QTest::newRow("mp4-software") << true << QString("libx264");
        QTest::newRow("mp4-nvenc") << true << QString("h264_nvenc");
        QTest::newRow("mkv-av1") << false << QString("av1_nvenc");
    }
    void rangeWithBlackGapAndExternalAudio() {
        QFETCH(bool,mp4);QFETCH(QString,codec);const auto container=mp4?ExportContainer::Mp4:ExportContainer::Mkv;
        QTemporaryDir dir(scratch());QVERIFY(dir.isValid());
        auto p=project();for(auto& c:p.clips)if(c.start.value==120)c.start={150};
        Export task;QSignalSpy done(&task,&Export::done);const auto output=dir.filePath("gap"+exportContainerExtension(container));
        std::optional<H264Quality> quality;if(codec!="av1_nvenc")quality=H264Quality::Current;
        task.start(p,output,{{90},{180}},codec,std::nullopt,std::nullopt,quality,container);
        QTRY_COMPARE_WITH_TIMEOUT(done.size(),1,30000);QVERIFY2(done[0][1].toString().isEmpty(),qPrintable(done[0][1].toString()));
        QVERIFY(QFileInfo(output).size()>0);QVERIFY(!task.running());clean(dir,1);
        const auto result=report(task.diagnosticPath());
        assertAudioConfiguration(result["settings"].toObject());assertAudioConfiguration(result["workerConfiguration"].toObject());
        // Compare complete-program audio (including A2 through the V1 gap)
        // and all boundary frames, after the worker's full-decode validation.
        const auto projectFile=dir.filePath("project.json");p.save(projectFile);
        // 90 frames leave 640 samples in the last AAC frame. Both channels must
        // survive that partial frame in both containers; a left-only check missed it.
        QStringList compareArguments{projectFile,output,"90","180",dir.filePath("comparison.json"),"--strict-audio"};
        QProcess compare;compare.start(QCoreApplication::applicationDirPath()+"/verify-export.exe",compareArguments);
        const bool finished=compare.waitForFinished(30000);
        if(!finished){compare.kill();compare.waitForFinished(5000);}
        const bool passed=finished&&compare.exitStatus()==QProcess::NormalExit&&compare.exitCode()==0;
        QString details;
        if(!passed) {
            dir.setAutoRemove(false);
            const auto comparison=report(dir.filePath("comparison.json"));
            QJsonObject summary;
            for(const auto& key:{"audioMode","audioComparisonPassed","audioLagIdentifiable","zeroOffsetWorstNormalizedRmse","audioSlices"})
                if(comparison.contains(key))summary[key]=comparison[key];
            details=QString("Comparison evidence retained at: %1\nExport diagnostic: %2\nfinished=%3, exitCode=%4\n%5\n%6")
                .arg(dir.path(),task.diagnosticPath()).arg(finished).arg(compare.exitCode())
                .arg(QString::fromUtf8(compare.readAllStandardError()),QString::fromUtf8(QJsonDocument(summary).toJson(QJsonDocument::Compact)));
            qWarning().noquote()<<details;
        }
        QVERIFY2(passed,qPrintable(details));
    }
};

int main(int argc, char** argv)
{
    QApplication app(argc, argv);
    try {
        const auto args=app.arguments();
        if(args.value(1)=="--validation-helper"){
            if(args.size()>3){QFile marker(args[3]);require(marker.open(QIODevice::WriteOnly),"无法记录验证器 PID。");marker.write(QByteArray::number(app.applicationPid()));marker.flush();}
            QThread::msleep(args.value(2).toULong());std::printf("complete\n");return 0;
        }
        if(args.value(1)=="--validation-failure")return 1;
        if(args.value(1)=="--render"&&!qEnvironmentVariableIsEmpty("LOCALCUT_TEST_WORKER"))
            return validationWorker(args,qgetenv("LOCALCUT_TEST_WORKER")=="timeout-validation");
        Runtime runtime;
        if (app.arguments().value(1) == "--render") return renderProject(app.arguments());
        ExportTests tests;
        return QTest::qExec(&tests, argc, argv);
    } catch (const std::exception& error) {
        std::fprintf(stderr, "%s\n", error.what()); return 1;
    }
}
#include "ExportTests.moc"
