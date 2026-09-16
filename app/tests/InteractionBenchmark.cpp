#include "ui/Editor.h"
#include <QtTest>
#include <QPushButton>
#include <QToolButton>
#include <QJsonArray>
#include <QAction>

using namespace cut;
namespace {
void await(const std::function<bool()>& ready) {
    QElapsedTimer timeout;timeout.start();
    while(!ready()&&timeout.elapsed()<15000){QCoreApplication::processEvents();QThread::msleep(2);}
    require(ready(),"UI 测量等待画面超时。");
}
}
int main(int argc,char** argv) {
    QApplication app(argc,argv);
    try {
        Runtime runtime;const auto args=app.arguments();require(args.size()==3,"需要工程路径与报告路径。");
        Editor editor;editor.show();editor.activateWindow();
        auto* surface=editor.findChild<VideoSurface*>();require(surface,"没有监视器。");
        int shown=-1,empty=0;quint64 paints=0;
        QObject::connect(surface,&VideoSurface::presented,&editor,[&](int at,bool image){if(image){if(!surface->updating()){shown=at;++paints;}}else ++empty;});
        QElapsedTimer clock;clock.start();editor.openProject(args[1]);await([&]{return shown==0;});const auto first=clock.elapsed();
        auto* play=editor.findChild<QPushButton*>("playPause");require(play,"没有播放按钮。");
        QJsonArray resumes,seeks;
        for(int i=0;i<6;++i){
            const auto from=shown;clock.restart();QTest::mouseClick(play,Qt::LeftButton);await([&]{return shown>from;});resumes.append(clock.elapsed());
            QTest::mouseClick(play,Qt::LeftButton);QTest::qWait(300);
        }
        auto* timeline=editor.findChild<Timeline*>();
        for(int at:{30,90,180,60,120,0}){const auto previous=paints;clock.restart();emit timeline->seek(at);await([&]{return shown==at&&paints>previous;});seeks.append(clock.elapsed());}
        const auto beforeBuilds=editor.graphBuildCount();const auto beforeEmpty=empty;
        for(auto* box:editor.findChildren<QCheckBox*>())if(box->text()=="锁定编辑"){box->click();QTest::qWait(1500);box->click();QTest::qWait(1500);}
        for(auto* action:editor.findChildren<QAction*>())if(action->text()=="I 入点"){action->trigger();QTest::qWait(1500);}
        editor.findChild<QToolButton*>("clearRange")->click();QTest::qWait(1500);
        // A focus-out commit with the same gain must not alter media state.
        const auto gains=editor.findChildren<QDoubleSpinBox*>();
        if(!gains.isEmpty()){QMetaObject::invokeMethod(gains.back(),"editingFinished",Qt::DirectConnection);QTest::qWait(1500);}
        QJsonObject report{{"firstPaintMs",first},{"resumeToAdvancingPaintMs",resumes},{"seekToPaintMs",seeks},
            {"nonMediaGraphBuilds",qint64(editor.graphBuildCount()-beforeBuilds)},{"nonMediaEmptyPaints",empty-beforeEmpty},
            {"allGraphBuilds",qint64(editor.graphBuildCount())},{"preview","960x540"},{"windowWidth",editor.width()},{"windowHeight",editor.height()},
            {"endpoint","Qt VideoSurface paint completion, not physical monitor scanout or sound loopback"},
            {"cache","OS cache uncontrolled and warmed by earlier work; one new editor process"}};
        QJsonArray afterSeek,effects;
        for(int at:{30,90,180,60,120,0}){emit timeline->seek(at);await([&]{return shown==at&&!surface->updating();});clock.restart();play->click();await([&]{return shown>at;});afterSeek.append(clock.elapsed());play->click();QTest::qWait(300);}
        auto click=[&](const QString& text){for(auto* b:editor.findChildren<QPushButton*>())if(b->text()==text){b->click();return;}for(auto* a:editor.findChildren<QAction*>())if(a->text()==text){a->trigger();return;}require(false,"测量缺少操作："+text);};
        emit timeline->seek(30);await([&]{return shown==30&&!surface->updating();});click("I 入点");emit timeline->seek(60);await([&]{return shown==60&&!surface->updating();});click("O 出点");
        auto* crop=editor.findChild<QDoubleSpinBox*>("cropAmount");require(crop,"没有裁剪输入。");
        for(int i=0;i<6;++i){crop->setValue(.02+.01*i);const auto previous=paints;clock.restart();click("应用范围裁剪 / 更新");await([&]{return paints>previous&&!surface->updating();});effects.append(clock.elapsed());}
        report["resumeAfterSeekToAdvancingPaintMs"]=afterSeek;report["effectCommitToPaintMs"]=effects;
        require(editor.grab().save(QFileInfo(args[2]).absolutePath()+"/feedback-window.png"),"截图失败。");
        QFile file(args[2]);require(file.open(QIODevice::WriteOnly),"无法写入 UI 测量。");file.write(QJsonDocument(report).toJson());
        std::printf("PASS: UI interaction benchmark\n");return 0;
    }catch(const std::exception& error){std::fprintf(stderr,"%s\n",error.what());return 1;}
}
