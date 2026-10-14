#define WIN32_LEAN_AND_MEAN
#define NOMINMAX
#include <windows.h>
#include "engine/Export.h"
#include "engine/Graph.h"
#include "engine/Validation.h"
#include <QtTest>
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
    exportStage("frame_count");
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
            QCOMPARE(configuration["consumerThreads"].toInt(),2);
            QCOMPARE(configuration["decoderThreads"].toInt(),2);
            QCOMPARE(configuration["real_time"].toInt(),-2);
            QCOMPARE(configuration["videoEncoderThreads"].toInt(),expected);
            QCOMPARE(configuration["videoThreadProperty"].toString(),QString("vthreads"));
        }
        QCOMPARE(settings["quality"].toInt(),18);QCOMPARE(settings["audioBitrate"].toInt(),192000);
        QCOMPARE(settings["preset"].toString(),QString("fast"));
        const auto evidence=result["encoderEvidence"].toObject();
        QVERIFY2(evidence["available"].toBool(),qPrintable(evidence["reason"].toString()));
        QCOMPARE(evidence["threads"].toInt(),expected);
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
        task.start(project(),dir.filePath("cancel-nvenc.mkv"),{{0},{240}},"h264_nvenc");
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
        QVERIFY2(error.contains("线程")||error.contains("参数无效")||error.contains("NVENC"),qPrintable(error));
        QVERIFY(!QFileInfo::exists(output));clean(dir);
    }
    void encoderEvidenceRequiresCompleteEncodedParameters() {
        QTemporaryDir dir(scratch());const auto path=dir.filePath("header.bin");
        QVERIFY(!exportH264Evidence(path)["available"].toBool());
        auto write=[&](const QByteArray& bytes){QFile file(path);return file.open(QIODevice::WriteOnly|QIODevice::Truncate)&&file.write(bytes)==bytes.size();};
        const auto uuid=QByteArray::fromHex("dc45e9bde6d948b7962cd820d923eeef");
        const QByteArray parameters="x264 - core 165 - options: lookahead_threads=1 threads=8 sliced_threads=0";
        QVERIFY(write(uuid+parameters));QVERIFY(!exportH264Evidence(path)["available"].toBool());
        QVERIFY(write(parameters+'\0'));QVERIFY(!exportH264Evidence(path)["available"].toBool());
        QVERIFY(write(uuid+QByteArray("x264 - core 165 - options: lookahead_threads=8 sliced_threads=0")+'\0'));
        const auto missing=exportH264Evidence(path);QVERIFY(!missing["available"].toBool());QVERIFY(!missing.contains("threads"));
        QVERIFY(write(uuid+parameters+'\0'));const auto complete=exportH264Evidence(path);
        QVERIFY(complete["available"].toBool());QCOMPARE(complete["threads"].toInt(),8);
        QCOMPARE(complete["lookahead_threads"].toInt(),1);QCOMPARE(complete["sliced_threads"].toInt(),0);
        QVERIFY(write(QByteArray(1024*1024,'x')+uuid+parameters+'\0'));
        const auto bounded=exportH264Evidence(path);QVERIFY(!bounded["available"].toBool());
        QCOMPARE(bounded["bytesRead"].toInt(),1024*1024);
    }
    void destroyWhileRunning_data() {
        QTest::addColumn<bool>("waitForEncoding");QTest::addColumn<int>("threads");QTest::addColumn<QString>("codec");
        QTest::newRow("starting") << false << 0 << QString("libx264");
        QTest::newRow("encoding") << true << 0 << QString("libx264");
        QTest::newRow("experimental-encoding") << true << 8 << QString("libx264");
        QTest::newRow("nvenc-encoding") << true << 0 << QString("h264_nvenc");
    }
    void destroyWhileRunning() {
        QFETCH(bool, waitForEncoding);QFETCH(int,threads);QFETCH(QString,codec);
        QTemporaryDir dir(scratch()); QVERIFY(dir.isValid());
        auto task = std::make_unique<Export>();
        QSignalSpy done(task.get(), &Export::done), progress(task.get(), &Export::progress), stages(task.get(), &Export::stageChanged);
        task->start(project(), dir.filePath("cancel.mkv"), {{0},{240}}, codec,threads?std::optional<int>(threads):std::nullopt);
        if(waitForEncoding) QTRY_VERIFY_WITH_TIMEOUT(progress.size()>1,15000);
        const auto diagnostic=task->diagnosticPath();
        QVERIFY(task->running());
        progress.clear();stages.clear();task.reset();
        QCOMPARE(progress.size(),0);QCOMPARE(stages.size(),0);
        QCOMPARE(done.size(),0); clean(dir);traceValid(report(diagnostic),"cancelled");
    }
    void interruptValidation_data() {
        QTest::addColumn<bool>("destroy");
        QTest::newRow("destruction") << true;
        QTest::newRow("cancel") << false;
    }
    void interruptValidation() {
        QFETCH(bool, destroy);
        const auto oldMode=qgetenv("LOCALCUT_TEST_WORKER");
        auto restore=qScopeGuard([oldMode]{if(oldMode.isNull())qunsetenv("LOCALCUT_TEST_WORKER");else qputenv("LOCALCUT_TEST_WORKER",oldMode);});
        qputenv("LOCALCUT_TEST_WORKER","hold-validation");
        QTemporaryDir dir(scratch()); QVERIFY(dir.isValid());
        auto task=std::make_unique<Export>(); QSignalSpy done(task.get(),&Export::done);
        task->start(project(),dir.filePath("cancel.mkv"),{{0},{240}},"libx264");
        QTRY_VERIFY_WITH_TIMEOUT(!validatorMarker(dir).isEmpty(),10000);
        QFile marker(validatorMarker(dir)); QVERIFY(marker.open(QIODevice::ReadOnly));
        const auto pid=marker.readAll().toULong(); marker.close();
        std::unique_ptr<void,decltype(&CloseHandle)> validator(OpenProcess(SYNCHRONIZE,FALSE,pid),&CloseHandle);
        QVERIFY(validator); QCOMPARE(WaitForSingleObject(validator.get(),0),DWORD(WAIT_TIMEOUT));
        const auto diagnostic=task->diagnosticPath();
        if(destroy){task.reset();QCOMPARE(done.size(),0);}
        else{task->cancel();QTRY_COMPARE_WITH_TIMEOUT(done.size(),1,10000);QVERIFY(done[0][1].toString().contains("取消"));}
        QCOMPARE(WaitForSingleObject(validator.get(),0),DWORD(WAIT_OBJECT_0)); clean(dir);traceValid(report(diagnostic),"cancelled");
        QCOMPARE(report(diagnostic)["terminatedPhase"].toString(),QString("frame_count"));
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
    void validationTimeoutKeepsStagedOutput() {
        const auto oldMode=qgetenv("LOCALCUT_TEST_WORKER");
        auto restore=qScopeGuard([oldMode]{if(oldMode.isNull())qunsetenv("LOCALCUT_TEST_WORKER");else qputenv("LOCALCUT_TEST_WORKER",oldMode);});
        qputenv("LOCALCUT_TEST_WORKER","timeout-validation");
        QTemporaryDir dir(scratch()); QVERIFY(dir.isValid());
        Export task;QSignalSpy done(&task,&Export::done);
        const auto target=dir.filePath("unverified.mkv");
        task.start(project(),target,{{0},{240}},"libx264");
        QTRY_COMPARE_WITH_TIMEOUT(done.size(),1,15000);
        QVERIFY(!task.running());QVERIFY(!QFileInfo::exists(target));QVERIFY(done[0][0].toString().isEmpty());
        auto entries=QDir(dir.path()).entryList({".localcut-*"},QDir::Dirs|QDir::Hidden|QDir::NoDotAndDotDot);entries.removeAll(".localcut-exports");
        QCOMPARE(entries.size(),1);
        const auto retained=QDir(dir.filePath(entries[0])).filePath("render.mkv");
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
    void cancelDuringEncodingAndRetry() {
        QTemporaryDir dir(scratch()); QVERIFY(dir.isValid());
        Export task; QSignalSpy done(&task, &Export::done), progress(&task, &Export::progress);
        task.start(project(), dir.filePath("cancel.mkv"), {{0},{240}}, "libx264");
        QTRY_VERIFY_WITH_TIMEOUT(progress.size()>1, 15000);
        task.cancel();
        QTRY_COMPARE_WITH_TIMEOUT(done.size(), 1, 15000);
        QVERIFY(!task.running()); QVERIFY(done[0][1].toString().contains("取消")); clean(dir);
        const auto first=report(task.diagnosticPath());traceValid(first,"cancelled");
        auto snapshot = project();
        const auto target = dir.filePath("success.mkv");
        task.start(snapshot, target, {{119},{122}}, "libx264");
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
        QVERIFY_EXCEPTION_THROWN(task.start(project(), target, {{0},{1}}, "libx264"), std::runtime_error);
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
        task.start(project(),dir.filePath("failed.mkv"),{{0},{3}},codec);
        QTRY_COMPARE_WITH_TIMEOUT(done.size(),1,10000);QVERIFY(!done[0][1].toString().isEmpty());
        clean(dir);const auto result=report(task.diagnosticPath());traceValid(result,"failed");
        QCOMPARE(result["terminatedPhase"].toString(),QString("encode"));
        QCOMPARE(result["settings"].toObject()["vcodec"].toString(),codec);
        QVERIFY(!result["encoderEvidence"].toObject()["available"].toBool());
    }
    void commitFailurePreservesValidatedMedia() {
        QTemporaryDir dir(scratch());Export task;QSignalSpy done(&task,&Export::done),progress(&task,&Export::progress);
        const auto target=dir.filePath("occupied.mkv");task.start(project(),target,{{0},{3}},"libx264");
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
    void invalidDestination() {
        QTemporaryDir dir(scratch()); QVERIFY(dir.isValid());
        Export task;
        QVERIFY_EXCEPTION_THROWN(task.start(project(), dir.filePath("absent/render.mkv"), {{0},{1}}, "libx264"), std::runtime_error);
        QVERIFY(!task.running()); clean(dir);
    }
    void rangeWithBlackGapAndExternalAudio() {
        QTemporaryDir dir(scratch());QVERIFY(dir.isValid());
        auto p=project();for(auto& c:p.clips)if(c.start.value==120)c.start={150};
        Export task;QSignalSpy done(&task,&Export::done);const auto output=dir.filePath("gap.mkv");
        task.start(p,output,{{90},{180}},"libx264");
        QTRY_COMPARE_WITH_TIMEOUT(done.size(),1,30000);QVERIFY2(done[0][1].toString().isEmpty(),qPrintable(done[0][1].toString()));
        QVERIFY(QFileInfo(output).size()>0);QVERIFY(!task.running());clean(dir,1);
        // Compare complete-program audio (including A2 through the V1 gap)
        // and all boundary frames, after the worker's full-decode validation.
        const auto projectFile=dir.filePath("project.json");p.save(projectFile);
        QProcess compare;compare.start(QCoreApplication::applicationDirPath()+"/verify-export.exe",{projectFile,output,"90","180",dir.filePath("comparison.json")});
        QVERIFY(compare.waitForFinished(30000));QVERIFY2(compare.exitCode()==0,compare.readAllStandardError().constData());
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
