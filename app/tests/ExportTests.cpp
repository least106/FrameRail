#define WIN32_LEAN_AND_MEAN
#define NOMINMAX
#include <windows.h>
#include "engine/Export.h"
#include "engine/Graph.h"
#include "engine/Validation.h"
#include <QtTest>

using namespace cut;

namespace {
QString validatorMarker(const QTemporaryDir& dir) {
    const auto entries = QDir(dir.path()).entryList({".localcut-*"}, QDir::Dirs | QDir::Hidden | QDir::NoDotAndDotDot);
    if (entries.size()!=1) return {};
    const auto marker = QDir(dir.filePath(entries[0])).filePath("validator.pid");
    return QFileInfo::exists(marker) ? marker : QString();
}
int validationWorker(const QStringList& args, bool timeOut) {
    char token[8]{};
    require(std::fgets(token,sizeof(token),stdin) && QByteArray(token).trimmed()=="go", "测试工作进程未收到启动许可。");
    QFile staged(args[3]); require(staged.open(QIODevice::WriteOnly), "无法写入测试输出。");
    staged.write("encoded-but-not-validated"); staged.close();
    const auto marker = QFileInfo(args[3]).absoluteDir().filePath("validator.pid");
    try {
        runValidationProcess(QCoreApplication::applicationFilePath(), {"--validation-helper","10000",marker}, timeOut ? 300 : 30000);
    } catch (const ValidationTimeout& error) {
        std::fprintf(stderr,"%s\n",error.what()); return validationTimeoutExitCode;
    }
    return 0;
}
}

class ExportTests final : public QObject {
    Q_OBJECT
    Project project() { return Project::load(QDir::current().filePath(".deps/prototype/test-project.json")); }
    QString scratch() { return QDir::current().filePath(".deps/prototype/export-test-XXXXXX"); }
    void clean(const QTemporaryDir& dir, int files = 0) {
        QCOMPARE(QDir(dir.path()).entryList(QDir::AllEntries | QDir::Hidden | QDir::NoDotAndDotDot).size(), files);
    }
private slots:
    void destroyWhileRunning_data() {
        QTest::addColumn<bool>("waitForEncoding");
        QTest::newRow("starting") << false;
        QTest::newRow("encoding") << true;
    }
    void destroyWhileRunning() {
        QFETCH(bool, waitForEncoding);
        QTemporaryDir dir(scratch()); QVERIFY(dir.isValid());
        auto task = std::make_unique<Export>();
        QSignalSpy done(task.get(), &Export::done), progress(task.get(), &Export::progress);
        task->start(project(), dir.filePath("cancel.mkv"), {{0},{240}}, "libx264");
        if(waitForEncoding) QTRY_VERIFY_WITH_TIMEOUT(!progress.isEmpty(),15000);
        QVERIFY(task->running());
        task.reset();
        QCOMPARE(done.size(),0); clean(dir);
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
        if(destroy){task.reset();QCOMPARE(done.size(),0);}
        else{task->cancel();QTRY_COMPARE_WITH_TIMEOUT(done.size(),1,10000);QVERIFY(done[0][1].toString().contains("取消"));}
        QCOMPARE(WaitForSingleObject(validator.get(),0),DWORD(WAIT_OBJECT_0)); clean(dir);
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
        const auto entries=QDir(dir.path()).entryList({".localcut-*"},QDir::Dirs|QDir::Hidden|QDir::NoDotAndDotDot);
        QCOMPARE(entries.size(),1);
        const auto retained=QDir(dir.filePath(entries[0])).filePath("render.mkv");
        QFile file(retained);QVERIFY(file.open(QIODevice::ReadOnly));QCOMPARE(file.readAll(),QByteArray("encoded-but-not-validated"));
        QVERIFY(done[0][1].toString().contains(retained));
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
        QTRY_VERIFY_WITH_TIMEOUT(!progress.isEmpty(), 15000);
        task.cancel();
        QTRY_COMPARE_WITH_TIMEOUT(done.size(), 1, 15000);
        QVERIFY(!task.running()); QVERIFY(done[0][1].toString().contains("取消")); clean(dir);
        auto snapshot = project();
        const auto target = dir.filePath("success.mkv");
        task.start(snapshot, target, {{119},{122}}, "libx264");
        snapshot.clips.clear(); // Editing after start cannot alter the saved worker snapshot.
        QTRY_COMPARE_WITH_TIMEOUT(done.size(), 2, 30000);
        QVERIFY2(done[1][1].toString().isEmpty(), qPrintable(done[1][1].toString()));
        QCOMPARE(done[1][0].toString(), target); QVERIFY(QFileInfo(target).size() > 0);
        QVERIFY(!task.running()); clean(dir, 1);
        QVERIFY_EXCEPTION_THROWN(task.start(project(), target, {{0},{1}}, "libx264"), std::runtime_error);
        clean(dir, 1);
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
