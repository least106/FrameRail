#include "ui/Editor.h"
#include <QtTest>
#include <QAction>
#include <QColorSpace>
#include <QDateTime>
#include <QFileDialog>
#include <QJsonDocument>
#include <QImageWriter>
#include <QLineEdit>
#include <QMimeData>
#include <QScrollArea>
#include <QScrollBar>
#include <QPainter>

using namespace cut;
namespace {
QAction* namedAction(Editor& editor,const QString& name){for(auto* action:editor.findChildren<QAction*>())if(action->text()==name)return action;return nullptr;}
void setDuration(Editor& editor,int frames){auto* input=editor.findChild<QDoubleSpinBox*>("imageDuration");input->setValue(frames);QMetaObject::invokeMethod(input,"editingFinished",Qt::DirectConnection);}
void selectClip(Editor& editor,const ClipId& id){auto* timeline=editor.findChild<Timeline*>();timeline->setSelected(id);emit timeline->selectedClip(id,int(editor.project().clip(id).track));}
void exposeTimeline(Editor& editor){auto* timeline=editor.findChild<Timeline*>();editor.findChild<QScrollArea*>("workspaceScroll")->ensureWidgetVisible(timeline,0,0);QCoreApplication::processEvents();}
}
class StillEditorTests final:public QObject {
    Q_OBJECT
    QString directory_,landscape_,portrait_,replacement_,emptyProject_;
private slots:
    void initTestCase(){
        const auto base=qEnvironmentVariable("LOCALCUT_STILL_DIR",QDir::current().filePath(".deps/still-image"));
        directory_=QDir(base).filePath("ui");QVERIFY(QDir().mkpath(directory_));
        landscape_=QDir(directory_).filePath("图片 横向.png");portrait_=QDir(directory_).filePath("图片 纵向.jpg");replacement_=QDir(directory_).filePath("重定位.png");
        QImage image(640,360,QImage::Format_RGBA8888);image.setColorSpace(QColorSpace::SRgb);image.fill(QColor(180,40,20));
        {QPainter painter(&image);painter.fillRect(32,32,160,100,QColor(20,180,50));painter.fillRect(420,230,180,100,QColor(40,60,210));}
        QVERIFY(image.save(landscape_));image=QImage(240,480,QImage::Format_RGB32);image.setColorSpace(QColorSpace::SRgb);image.fill(QColor(20,60,190));QVERIFY(image.save(portrait_));
        image=QImage(320,180,QImage::Format_RGBA8888);image.setColorSpace(QColorSpace::SRgb);image.fill(QColor(30,160,80));QVERIFY(image.save(replacement_));
        emptyProject_=QDir(directory_).filePath("empty.json");Project{}.save(emptyProject_);
    }
    void sourceCategoryAndCapture(){
        Editor editor;editor.show();editor.activateWindow();QVERIFY(QTest::qWaitForWindowActive(&editor));
        editor.importFiles({landscape_,portrait_});QTRY_VERIFY_WITH_TIMEOUT(!editor.importing(),20000);
        QCOMPARE(editor.project().assets.size(),size_t(2));QVERIFY(editor.project().clips.empty());QCOMPARE(editor.project().trackOrder.size(),size_t(2));
        auto* images=editor.findChild<QListWidget*>("imageAssets");QCOMPARE(images->count(),2);QCOMPARE(editor.findChild<QListWidget*>("videoAssets")->count(),0);QCOMPARE(editor.findChild<QListWidget*>("audioAssets")->count(),0);
        QCOMPARE(editor.findChild<QTabWidget*>("assetTabs")->currentIndex(),2);images->setCurrentRow(0);
        auto* surface=editor.findChild<VideoSurface*>();auto* label=editor.findChild<QLabel*>("monitorPosition");
        QTRY_VERIFY_WITH_TIMEOUT(!surface->updating()&&label->text()=="静态图片 · 640×360",15000);
        const auto details=editor.findChild<QLabel*>("assetDetails")->text();QVERIFY(details.contains("640×360"));QVERIFY(!details.contains("fps"));QVERIFY(!details.contains("秒"));
        QVERIFY(editor.findChild<QComboBox*>("sourceAudio")->isHidden());QVERIFY(!editor.findChild<QPushButton*>("insertAudio")->isEnabled());
        QVERIFY(!editor.findChild<QPushButton*>("playPause")->isEnabled());QVERIFY(!editor.findChild<QPushButton*>("previousFrame")->isEnabled());QVERIFY(!editor.findChild<QPushButton*>("nextFrame")->isEnabled());
        const auto builds=editor.graphBuildCount();QTest::keyClick(&editor,Qt::Key_Space);QTest::keyClick(&editor,Qt::Key_Right);QTest::qWait(100);QCOMPARE(label->text(),QString("静态图片 · 640×360"));QCOMPARE(editor.graphBuildCount(),builds);
        QSignalSpy captured(&editor,&Editor::frameCaptured);editor.captureCurrentFrame(QDir(directory_).filePath("source-capture.png"));QTRY_COMPARE_WITH_TIMEOUT(captured.size(),1,15000);
        QVERIFY2(captured[0][1].toString().isEmpty(),qPrintable(captured[0][1].toString()));QCOMPARE(captured[0][3].toInt(),0);QCOMPARE(QImage(captured[0][0].toString()).size(),QSize(640,360));
        QVERIFY(editor.grab().save(QDir(directory_).filePath("source-editor.png")));
        images->setCurrentRow(1);QTRY_VERIFY_WITH_TIMEOUT(!surface->updating()&&label->text()=="静态图片 · 240×480",15000);
    }
    void exactDurationHistoryAndIndependentInstances(){
        Editor editor;editor.resize(1680,980);editor.show();editor.activateWindow();QVERIFY(QTest::qWaitForWindowActive(&editor));
        editor.importFiles({landscape_});QTRY_VERIFY_WITH_TIMEOUT(!editor.importing(),15000);editor.findChild<QPushButton*>("insertVideo")->click();
        QCOMPARE(editor.project().clips.size(),size_t(1));const auto id=editor.project().clips.front().id;auto* input=editor.findChild<QDoubleSpinBox*>("imageDuration");
        QVERIFY(input->isVisible());QCOMPARE(input->minimum(),1.);QCOMPARE(editor.project().clip(id).duration.value,150);QCOMPARE(editor.project().clip(id).stream,-1);QVERIFY(editor.project().clip(id).link.isNull());QCOMPARE(editor.project().trackOrder.size(),size_t(2));
        QVERIFY(!editor.findChild<QAction*>("toggleLink")->isEnabled());
        setDuration(editor,60);QCOMPARE(editor.project().clip(id).duration.value,60);
        setDuration(editor,240);QCOMPARE(editor.project().clip(id).duration.value,240);
        setDuration(editor,1);QCOMPARE(editor.project().clip(id).duration.value,1);
        auto* undo=namedAction(editor,"撤销");auto* redo=namedAction(editor,"重做");QVERIFY(undo&&redo);undo->trigger();QCOMPARE(editor.project().clip(id).duration.value,240);redo->trigger();QCOMPARE(editor.project().clip(id).duration.value,1);
        setDuration(editor,60);editor.findChild<QComboBox*>("insertPlacement")->setCurrentIndex(1);editor.findChild<QPushButton*>("insertVideo")->click();
        QCOMPARE(editor.project().clips.size(),size_t(2));const auto second=editor.project().clips.back();QCOMPARE(second.start.value,60);QCOMPARE(second.duration.value,150);QCOMPARE(second.asset,editor.project().clip(id).asset);
        selectClip(editor,id);const auto before=editor.project();setDuration(editor,240);QCOMPARE(editor.project(),before);QCOMPARE(input->value(),60.); // Reject overlap; do not ripple the next picture.
        const auto path=QDir(directory_).filePath("two-durations.json");editor.project().save(path);editor.openProject(path);QCOMPARE(editor.project().clip(id).duration.value,60);QCOMPARE(editor.project().clip(second.id),second);
        selectClip(editor,second.id);setDuration(editor,240);QCOMPARE(editor.project().clip(id).duration.value,60);QCOMPARE(editor.project().clip(second.id).duration.value,240);
        exposeTimeline(editor);QVERIFY(editor.grab().save(QDir(directory_).filePath("duration-editor.png")));
        editor.findChild<Timeline*>()->clearSelection();QVERIFY(input->isHidden());
    }
    void trimEdgesBeyondImageSource(){
        Editor editor;editor.resize(1680,980);editor.show();editor.activateWindow();QVERIFY(QTest::qWaitForWindowActive(&editor));
        editor.importFiles({landscape_});QTRY_VERIFY_WITH_TIMEOUT(!editor.importing(),15000);editor.findChild<QPushButton*>("insertVideo")->click();
        const auto id=editor.project().clips.front().id;auto* timeline=editor.findChild<Timeline*>();emit timeline->moved(id,30,0);exposeTimeline(editor);
        auto from=timeline->framePoint(30,0)+QPoint(1,0),to=timeline->framePoint(0,0)+QPoint(1,0);
        QVERIFY(timeline->viewport()->visibleRegion().contains(from));QTest::mousePress(timeline->viewport(),Qt::LeftButton,Qt::NoModifier,from);QTest::mouseMove(timeline->viewport(),to);QTest::mouseRelease(timeline->viewport(),Qt::LeftButton,Qt::NoModifier,to);
        QCOMPARE(editor.project().clip(id).start.value,0);QCOMPARE(editor.project().clip(id).duration.value,180);QCOMPARE(editor.project().clip(id).sourceIn.ticks,qint64(0));
        from=timeline->framePoint(180,0)-QPoint(1,0);to=timeline->framePoint(240,0)-QPoint(1,0);
        QVERIFY(timeline->viewport()->visibleRegion().contains(to));QTest::mousePress(timeline->viewport(),Qt::LeftButton,Qt::NoModifier,from);QTest::mouseMove(timeline->viewport(),to);QTest::mouseRelease(timeline->viewport(),Qt::LeftButton,Qt::NoModifier,to);
        QCOMPARE(editor.project().clip(id).duration.value,240);namedAction(editor,"撤销")->trigger();QCOMPARE(editor.project().clip(id).duration.value,180);namedAction(editor,"撤销")->trigger();QCOMPARE(editor.project().clip(id).start.value,30);QCOMPARE(editor.project().clip(id).duration.value,150);
    }
    void dragVideoAcceptsAudioRejects(){
        Editor editor;editor.show();editor.activateWindow();QVERIFY(QTest::qWaitForWindowActive(&editor));editor.importFiles({landscape_});QTRY_VERIFY_WITH_TIMEOUT(!editor.importing(),15000);
        auto* timeline=editor.findChild<Timeline*>();exposeTimeline(editor);const auto before=editor.project();const auto id=before.assets.front().id;
        QMimeData mime;mime.setData("application/x-localcut-asset",id.toString().toUtf8());
        for(int track:{1,-1,0}){
            const auto point=track<0?QPoint(timeline->framePoint(42,0).x(),int(timeline->trackRect(1).bottom()+20)):timeline->framePoint(42,track);
            QDragEnterEvent enter(point,Qt::CopyAction,&mime,Qt::LeftButton,Qt::NoModifier);QCoreApplication::sendEvent(timeline->viewport(),&enter);
            QDragMoveEvent move(point,Qt::CopyAction,&mime,Qt::LeftButton,Qt::NoModifier);QCoreApplication::sendEvent(timeline->viewport(),&move);
            QCOMPARE(move.isAccepted(),track==0);QCOMPARE(timeline->placementPreview().has_value(),track==0);QCOMPARE(editor.project(),before);
            QDropEvent drop(point,Qt::CopyAction,&mime,Qt::LeftButton,Qt::NoModifier);QCoreApplication::sendEvent(timeline->viewport(),&drop);QCOMPARE(drop.isAccepted(),track==0);
            if(track!=0)QCOMPARE(editor.project(),before);
        }
        QCOMPARE(editor.project().clips.size(),size_t(1));QCOMPARE(editor.project().clips.front().start.value,42);QCOMPARE(editor.project().clips.front().duration.value,150);QVERIFY(editor.project().clips.front().link.isNull());QCOMPARE(editor.project().trackOrder,before.trackOrder);
    }
    void sourceSwitchCancelAndRelocate(){
        Editor editor;editor.show();editor.activateWindow();QVERIFY(QTest::qWaitForWindowActive(&editor));editor.importFiles({landscape_,portrait_});QTRY_VERIFY_WITH_TIMEOUT(!editor.importing(),15000);
        auto* images=editor.findChild<QListWidget*>("imageAssets");auto* surface=editor.findChild<VideoSurface*>();auto* label=editor.findChild<QLabel*>("monitorPosition");
        for(int index=0;index<24;++index)images->setCurrentRow(index%2);images->setCurrentRow(0);
        QTRY_VERIFY_WITH_TIMEOUT(!surface->updating()&&label->text()=="静态图片 · 640×360",15000);QTest::qWait(150);QCOMPARE(label->text(),QString("静态图片 · 640×360"));
        const auto id=editor.project().assets.front().id;editor.relocateAsset(id,replacement_);QTRY_COMPARE_WITH_TIMEOUT(editor.project().asset(id).path,QFileInfo(replacement_).absoluteFilePath(),15000);
        QTRY_VERIFY_WITH_TIMEOUT(!surface->updating()&&label->text()=="静态图片 · 320×180",15000);
        editor.relocateAsset(id,landscape_);editor.relocateAsset(id,replacement_);QTRY_VERIFY_WITH_TIMEOUT(editor.findChildren<Probe*>().empty(),15000);QCOMPARE(editor.project().asset(id).path,QFileInfo(replacement_).absoluteFilePath());
        const auto before=editor.project();editor.importFiles({landscape_,portrait_,replacement_});auto* cancel=namedAction(editor,"取消素材导入");QVERIFY(cancel);cancel->trigger();QTRY_VERIFY_WITH_TIMEOUT(editor.findChildren<Probe*>().empty(),15000);QCOMPARE(editor.project(),before);
        editor.relocateAsset(id,landscape_);editor.openProject(emptyProject_);QTRY_VERIFY_WITH_TIMEOUT(editor.findChildren<Probe*>().empty(),15000);QVERIFY(editor.project().assets.empty());QVERIFY(editor.project().clips.empty());QVERIFY(label->text().contains("节目预览已停止"));
        editor.importFiles({landscape_,portrait_});editor.close();QTRY_VERIFY_WITH_TIMEOUT(!editor.isVisible(),15000);QVERIFY(editor.project().assets.empty());
    }
    void samePathRelocationRefreshesPixels_data(){
        QTest::addColumn<bool>("program");QTest::newRow("unreferenced-source")<<false;QTest::newRow("referenced-program")<<true;
    }
    void samePathRelocationRefreshesPixels(){
        QFETCH(bool,program);QTemporaryDir temporary(QDir(directory_).filePath("same-path-XXXXXX"));QVERIFY(temporary.isValid());
        const auto path=temporary.filePath("same.png"),backup=temporary.filePath("restored.png");
        const auto modified=QDateTime::currentDateTimeUtc().addSecs(-30);
        const auto writeImage=[&](Qt::GlobalColor color) {
            QImage image(320,180,QImage::Format_RGBA8888);
            image.setColorSpace(QColorSpace::SRgb);
            image.fill(color);
            QFile file(path);
            if (!file.open(QIODevice::WriteOnly)) return false;
            QImageWriter png(&file,"png");
            png.setCompression(0);
            return png.write(image) && file.flush() && file.setFileTime(modified,QFileDevice::FileModificationTime);
        };
        QVERIFY(writeImage(Qt::blue));
        const QFileInfo original(path);
        const auto originalSize=original.size();
        const auto originalTime=original.lastModified();
        Editor editor;editor.show();editor.activateWindow();QVERIFY(QTest::qWaitForWindowActive(&editor));editor.importFiles({path});QTRY_VERIFY_WITH_TIMEOUT(!editor.importing(),15000);
        const auto id=editor.project().assets.front().id;if(program)editor.findChild<QPushButton*>("insertVideo")->click();const auto project=editor.project();
        auto* surface=editor.findChild<VideoSurface*>();auto* capture=editor.findChild<QPushButton*>("captureFrame");
        const auto center=[surface]{const auto pixels=surface->grab().toImage();return pixels.pixelColor(pixels.width()/2,pixels.height()/2);};
        QTRY_VERIFY_WITH_TIMEOUT(!surface->updating()&&capture->isEnabled()&&center().blue()>200&&center().red()<30,15000);
        QVERIFY(QFile::rename(path,backup));auto* quality=editor.findChild<QComboBox*>("previewQuality");quality->setCurrentIndex(1);
        QTRY_VERIFY_WITH_TIMEOUT(!capture->isEnabled()&&editor.findChild<QLabel*>("monitorPosition")->text().contains("预览已停止"),15000);
        QVERIFY(QFile::rename(backup,path));const auto restoreBuilds=editor.graphBuildCount();editor.relocateAsset(id,path);
        QTRY_VERIFY_WITH_TIMEOUT(editor.graphBuildCount()>restoreBuilds&&!surface->updating()&&capture->isEnabled()&&center().blue()>200&&center().red()<30,15000);
        QCOMPARE(editor.project(),project);
        QVERIFY(writeImage(Qt::red));
        QCOMPARE(QFileInfo(path).size(),originalSize);
        QCOMPARE(QFileInfo(path).lastModified(),originalTime);
        const auto replaceBuilds=editor.graphBuildCount();editor.relocateAsset(id,path);
        QTRY_VERIFY_WITH_TIMEOUT(editor.graphBuildCount()>replaceBuilds&&!surface->updating()&&center().red()>200&&center().blue()<30,15000);
        QCOMPARE(editor.project(),project);QVERIFY(editor.grab().save(QDir(directory_).filePath(program?"same-path-program.png":"same-path-source.png")));
        namedAction(editor,"撤销")->trigger();
        if(program){QVERIFY(editor.project().clips.empty());QCOMPARE(editor.project().assets.size(),size_t(1));}
        else QVERIFY(editor.project().assets.empty()); // Reloads did not add model history entries.
    }
    void removeSourceAndFailuresPreserveState(){
        Editor editor;editor.show();editor.activateWindow();QVERIFY(QTest::qWaitForWindowActive(&editor));editor.importFiles({landscape_});QTRY_VERIFY_WITH_TIMEOUT(!editor.importing(),15000);
        auto* surface=editor.findChild<VideoSurface*>();QTRY_VERIFY_WITH_TIMEOUT(!surface->updating(),15000);namedAction(editor,"撤销")->trigger();
        QVERIFY(editor.project().assets.empty());QVERIFY(editor.findChild<QLabel*>("monitorPosition")->text().contains("节目预览已停止"));QVERIFY(!editor.findChild<QPushButton*>("captureFrame")->isEnabled());
        const auto broken=QDir(directory_).filePath("broken.png");QFile file(broken);QVERIFY(file.open(QIODevice::WriteOnly));file.write("not a PNG");file.close();const auto before=editor.project();editor.importFiles({broken});QTRY_VERIFY_WITH_TIMEOUT(!editor.importing(),15000);QCOMPARE(editor.project(),before);
        QVERIFY(!editor.findChild<QLabel*>("operationNotice")->text().isEmpty());QTest::qWait(2000);QVERIFY(editor.findChild<QLabel*>("operationNotice")->text().isEmpty());
    }
    void legacySaveAsPreservesOriginal(){
        QTemporaryDir temporary(QDir(directory_).filePath("legacy-XXXXXX"));QVERIFY(temporary.isValid());auto json=Project{}.json(temporary.path());json["version"]=5;const auto original=temporary.filePath("legacy-v5.json");const auto replacement=temporary.filePath("legacy-saved-v6.json");
        const auto data=QJsonDocument(json).toJson();QFile file(original);QVERIFY(file.open(QIODevice::WriteOnly));QCOMPARE(file.write(data),qint64(data.size()));file.close();
        Editor editor;editor.openProject(original);editor.show();editor.activateWindow();QVERIFY(QTest::qWaitForWindowActive(&editor));
        bool observed=false;QString title,selectedPath;QTimer chooser;chooser.setInterval(30);
        connect(&chooser,&QTimer::timeout,&editor,[&]{if(auto* dialog=qobject_cast<QFileDialog*>(QApplication::activeModalWidget())){
            observed=true;title=dialog->windowTitle();chooser.stop();
            auto* name=dialog->findChild<QLineEdit*>("fileNameEdit");if(!name){dialog->reject();return;}
            // Qt intentionally ignores selectFile() text replacement when its
            // visible filename editor has focus. Exercise the user's actual
            // edit, and verify the dialog's resolved path before accepting.
            name->setFocus();QTest::keyClick(name,Qt::Key_A,Qt::ControlModifier);QTest::keyClicks(name,QFileInfo(replacement).fileName());
            selectedPath=dialog->selectedFiles().value(0);
            if(QFileInfo(selectedPath).absoluteFilePath()!=QFileInfo(replacement).absoluteFilePath()){dialog->reject();return;}
            QMetaObject::invokeMethod(dialog,"accept",Qt::QueuedConnection);
        }});
        QTimer timeout;timeout.setSingleShot(true);connect(&timeout,&QTimer::timeout,&editor,[]{if(auto* modal=qobject_cast<QDialog*>(QApplication::activeModalWidget()))modal->reject();});
        chooser.start();timeout.start(5000);namedAction(editor,"保存工程")->trigger();chooser.stop();timeout.stop();QVERIFY(observed);QVERIFY(title.contains("保留原 v5"));QCOMPARE(QFileInfo(selectedPath).absoluteFilePath(),QFileInfo(replacement).absoluteFilePath());QVERIFY(QFileInfo::exists(replacement));
        QVERIFY(file.open(QIODevice::ReadOnly));QCOMPARE(file.readAll(),data);file.close();QFile converted(replacement);QVERIFY(converted.open(QIODevice::ReadOnly));QCOMPARE(QJsonDocument::fromJson(converted.readAll()).object()["version"].toInt(),6);
        QCOMPARE(editor.project(),Project::load(replacement));
    }
};
int main(int argc,char** argv){
    QApplication::setAttribute(Qt::AA_DontUseNativeDialogs,true);QApplication app(argc,argv);
    try{Runtime runtime;StillEditorTests tests;return QTest::qExec(&tests,argc,argv);}catch(const std::exception& error){std::fprintf(stderr,"%s\n",error.what());return 1;}
}
#include "StillEditorTests.moc"
