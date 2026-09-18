#include "ui/Editor.h"
#include <QtTest>
#include <QAction>
#include <QPushButton>
#include <QToolButton>
#include <QScrollBar>
#include <QClipboard>
#include <QMenu>

using namespace cut;

class EditorTests final : public QObject {
    Q_OBJECT
private slots:
    void assetNamesFitAndRelocate(){
        QTemporaryDir dir(QDir::current().filePath(".deps/prototype/names-XXXXXX"));QVERIFY(dir.isValid());
        const auto a=dir.filePath("旅行/原片/相机/clip.mkv"),b=dir.filePath("工作/原片/相机/clip.mkv");
        QVERIFY(QDir().mkpath(QFileInfo(a).absolutePath()));QVERIFY(QDir().mkpath(QFileInfo(b).absolutePath()));
        QVERIFY(QFile::copy(".deps/prototype/s1.mkv",a));QVERIFY(QFile::copy(".deps/prototype/s2.mkv",b));
        auto p=Project::load(QDir::current().filePath(".deps/prototype/test-project.json"));p.assets[0].path=a;p.assets[1].path=b;
        auto duplicate=p.assets[0];duplicate.id=QUuid::createUuid();p.assets.push_back(duplicate);
        auto longName=p.assets[0];longName.id=QUuid::createUuid();longName.path=dir.filePath(QString(100,'W')+".mkv");QVERIFY(QFile::copy(a,longName.path));p.assets.push_back(longName);
        const auto file=dir.filePath("project.json");p.save(file);Editor editor;editor.openProject(file);editor.show();QVERIFY(QTest::qWaitForWindowExposed(&editor));
        auto* bin=editor.findChild<QListWidget*>("videoAssets");QCOMPARE(bin->count(),4);QVERIFY(bin->width()<400);QVERIFY(!bin->horizontalScrollBar()->isVisible());
        auto itemFor=[&](const AssetId& id){for(int i=0;i<bin->count();++i)if(QUuid(bin->item(i)->data(Qt::UserRole).toString())==id)return bin->item(i);return static_cast<QListWidgetItem*>(nullptr);};
        QVERIFY(itemFor(p.assets[0].id)->data(ContextRole).toString().contains("同一路径"));QVERIFY(itemFor(p.assets[1].id)->data(ContextRole).toString().contains("工作"));
        QCOMPARE(itemFor(longName.id)->text(),QString(100,'W')+".mkv");QCOMPARE(itemFor(longName.id)->toolTip(),longName.path);
        QTimer::singleShot(50,[]{auto* menu=qobject_cast<QMenu*>(QApplication::activePopupWidget());if(menu)QTest::mouseClick(menu,Qt::LeftButton,Qt::NoModifier,menu->actionGeometry(menu->actions().front()).center());});
        emit bin->customContextMenuRequested(bin->visualItemRect(itemFor(p.assets[0].id)).center());QCOMPARE(QApplication::clipboard()->text(),a);
        const auto clips=editor.project().clips;editor.relocateAsset(p.assets[1].id,a);QTRY_COMPARE_WITH_TIMEOUT(editor.project().asset(p.assets[1].id).path,a,15000);
        QCOMPARE(editor.project().clips,clips);QVERIFY(itemFor(p.assets[1].id)->data(ContextRole).toString().contains("同一路径"));
        editor.project().save(file);editor.openProject(file);QCOMPARE(editor.project().clips,clips);QVERIFY(itemFor(p.assets[1].id)->data(ContextRole).toString().contains("同一路径"));
        QDir().mkpath(".deps/prototype/round3");QVERIFY(bin->grab().save(".deps/prototype/round3/asset-labels.png"));
    }
    void naturalRangeAndTools(){
        Editor editor;editor.openProject(QDir::current().filePath(".deps/prototype/test-project.json"));editor.show();editor.activateWindow();QVERIFY(QTest::qWaitForWindowActive(&editor));
        auto* timeline=editor.findChild<Timeline*>();auto* surface=editor.findChild<VideoSurface*>();auto* position=editor.findChild<QLabel*>("monitorPosition");
        QTRY_VERIFY_WITH_TIMEOUT(!surface->updating()&&position->text().contains("第 0 / "),15000);
        auto* marker=editor.findChild<QToolButton*>("markerTool");auto* select=editor.findChild<QToolButton*>("selectTool");auto* razor=editor.findChild<QToolButton*>("razorTool");
        QVERIFY(marker&&select&&razor);const auto original=editor.project().clips;const auto selected=timeline->selected();const auto builds=editor.graphBuildCount();
        QTest::mouseClick(marker,Qt::LeftButton);QCOMPARE(timeline->tool(),Timeline::Tool::Marker);QVERIFY(marker->isChecked());
        for(int f:{30,60,90})QTest::mouseClick(timeline->viewport(),Qt::LeftButton,Qt::NoModifier,{100+f*3,17});
        QCOMPARE(editor.project().markers.size(),size_t(3));QCOMPARE(timeline->regions().size(),size_t(4));QCOMPARE(editor.project().clips,original);QVERIFY(!editor.project().range);
        QTest::mouseClick(select,Qt::LeftButton);QSignalSpy frames(surface,&VideoSurface::presented);
        QTest::mouseClick(timeline->viewport(),Qt::LeftButton,Qt::NoModifier,{235,int(timeline->rangeStripRect().top()+12)});
        QVERIFY(editor.project().range);QCOMPARE(*editor.project().range,(Range{{30},{60}}));QCOMPARE(editor.graphBuildCount(),builds);
        QTest::mousePress(timeline->viewport(),Qt::LeftButton,Qt::NoModifier,{235,int(timeline->rangeStripRect().top()+12)});QTest::mouseMove(timeline->viewport(),{325,int(timeline->rangeStripRect().top()+12)});QTest::mouseRelease(timeline->viewport(),Qt::LeftButton,Qt::NoModifier,{325,int(timeline->rangeStripRect().top()+12)});
        QCOMPARE(*editor.project().range,(Range{{30},{90}}));QTest::qWait(100);QCOMPARE(editor.graphBuildCount(),builds);for(const auto& frame:frames)QVERIFY(frame[1].toBool());
        for(auto* button:editor.findChildren<QPushButton*>())if(button->text()=="应用范围裁剪 / 更新")button->click();
        QTRY_VERIFY_WITH_TIMEOUT(editor.graphBuildCount()>builds&&!surface->updating(),15000);const auto effects=editor.project().clip(selected).effects;
        QTest::mousePress(timeline->viewport(),Qt::LeftButton,Qt::NoModifier,{190,25});QTest::mouseMove(timeline->viewport(),{205,25});QTest::mouseRelease(timeline->viewport(),Qt::LeftButton,Qt::NoModifier,{205,25});
        QVERIFY(!editor.project().range);QCOMPARE(editor.project().clip(selected).effects,effects);
        QTest::keyClick(&editor,Qt::Key_Z,Qt::ControlModifier);QCOMPARE(editor.project().markers.front().position.value,30);QVERIFY(!editor.project().range);QCOMPARE(editor.project().clip(selected).effects,effects);timeline->setCurrentTrack(0);
        QTest::mouseClick(timeline->viewport(),Qt::LeftButton,Qt::NoModifier,{235,int(timeline->rangeStripRect().top()+12)});editor.findChild<QComboBox*>("rangeScope")->setCurrentIndex(1);QVERIFY(!editor.project().range);
        QCOMPARE(timeline->regions().back().span.end.value,240);editor.findChild<QComboBox*>("rangeScope")->setCurrentIndex(0);
        const auto linked=editor.project().clip(selected).link;QVERIFY(!linked.isNull());
        QTest::mouseClick(editor.findChild<QToolButton*>("linkButton"),Qt::LeftButton);QVERIFY(editor.project().clip(selected).link.isNull());
        QTest::keyClick(&editor,Qt::Key_Z,Qt::ControlModifier);QCOMPARE(editor.project().clip(selected).link,linked);
        QTest::mouseClick(razor,Qt::LeftButton);QTest::mouseMove(timeline->viewport(),{235,60});QCOMPARE(timeline->viewport()->cursor().shape(),Qt::CrossCursor);
        QTest::mouseClick(timeline->viewport(),Qt::LeftButton,Qt::NoModifier,{235,60});QCOMPARE(editor.project().clips.size(),original.size()+2);QVERIFY(!editor.project().range);
        QTest::keyClick(&editor,Qt::Key_Z,Qt::ControlModifier);QCOMPARE(editor.project().clips.size(),original.size());QCOMPARE(editor.project().clip(selected).effects,effects);
        QTest::keyClick(&editor,Qt::Key_Escape);QCOMPARE(timeline->tool(),Timeline::Tool::Select);QVERIFY(select->isChecked());
        QVERIFY(timeline->selected().isNull());QVERIFY(timeline->regions().empty());
        QTest::mouseClick(timeline->viewport(),Qt::LeftButton,Qt::NoModifier,{235,60});
        QTRY_VERIFY_WITH_TIMEOUT(!surface->updating(),15000);QTest::mouseClick(timeline->viewport(),Qt::LeftButton,Qt::NoModifier,{235,int(timeline->rangeStripRect().top()+12)});
        QDir().mkpath(".deps/prototype/round3");editor.project().save(".deps/prototype/round3/natural-project.json");QVERIFY(editor.grab().save(".deps/prototype/round3/editor.png"));
        const auto beforeEffect=editor.project().clips;
        for(auto* button:editor.findChildren<QPushButton*>())if(button->text()=="应用范围缩放 / 更新")button->click();
        const auto afterEffect=editor.project().clips;QVERIFY(beforeEffect!=afterEffect);editor.findChild<QComboBox*>("rangeScope")->setCurrentIndex(1);
        QTest::keyClick(&editor,Qt::Key_Z,Qt::ControlModifier);QCOMPARE(editor.project().clips,beforeEffect);QVERIFY(!editor.project().range);
        QTest::keyClick(&editor,Qt::Key_Y,Qt::ControlModifier);QCOMPARE(editor.project().clips,afterEffect);QVERIFY(!editor.project().range);
        editor.openProject(".deps/prototype/round3/natural-project.json");editor.findChild<QComboBox*>("rangeScope")->setCurrentIndex(2);editor.findChild<QComboBox*>("targetTrack")->setCurrentIndex(1);
        QTest::keyClick(&editor,Qt::Key_N,Qt::ControlModifier);QVERIFY(editor.project().clips.empty());QVERIFY(timeline->regions().empty());
        QCOMPARE(editor.findChild<QComboBox*>("rangeScope")->currentIndex(),0);QCOMPARE(editor.findChild<QComboBox*>("targetTrack")->currentIndex(),0);
    }
    void lockedTargetAndHeadPriority(){
        Editor editor;editor.openProject(QDir::current().filePath(".deps/prototype/test-project.json"));editor.show();editor.activateWindow();QVERIFY(QTest::qWaitForWindowActive(&editor));
        auto* timeline=editor.findChild<Timeline*>();auto* surface=editor.findChild<VideoSurface*>();QTRY_VERIFY_WITH_TIMEOUT(!surface->updating(),15000);
        auto* lock=editor.findChild<QToolButton*>("track0锁");QVERIFY(lock);
        lock->click();const auto original=editor.project();editor.findChild<QToolButton*>("razorTool")->click();
        QTest::mouseClick(timeline->viewport(),Qt::LeftButton,Qt::NoModifier,{235,60});QCOMPARE(editor.project().clips,original.clips);
        bool reason=false;for(auto* label:editor.findChildren<QLabel*>())reason|=label->text().contains("已锁定");QVERIFY(reason);
        editor.findChild<QToolButton*>("selectTool")->click();QTest::mouseClick(timeline->viewport(),Qt::LeftButton,Qt::NoModifier,{235,int(timeline->rangeStripRect().top()+12)});QVERIFY(editor.project().range);lock->click();
        for(const auto& tool:{"razorTool","markerTool"}){emit timeline->seek(0);QTRY_VERIFY_WITH_TIMEOUT(!surface->updating(),15000);editor.findChild<QToolButton*>(tool)->click();const auto count=editor.project().markers.size();
            QTest::mousePress(timeline->viewport(),Qt::LeftButton,Qt::NoModifier,{100,5});QTest::mouseMove(timeline->viewport(),{190,5});QTest::mouseRelease(timeline->viewport(),Qt::LeftButton,Qt::NoModifier,{190,5});
            QTRY_VERIFY_WITH_TIMEOUT(editor.findChild<QLabel*>("monitorPosition")->text().contains("第 30 / "),15000);QCOMPARE(editor.project().markers.size(),count);QCOMPARE(editor.project().clips,original.clips);
        }
    }
    void assetCategoriesAndAudioPlacement(){
        auto p=Project::load(QDir::current().filePath(".deps/prototype/test-project.json"));p.clips.clear();p.range.reset();
        QTemporaryDir directory(QDir::current().filePath(".deps/prototype/categories-XXXXXX"));QVERIFY(directory.isValid());const auto path=directory.filePath("project.json");p.save(path);
        Editor editor;editor.openProject(path);editor.show();editor.activateWindow();QVERIFY(QTest::qWaitForWindowActive(&editor));
        auto* tabs=editor.findChild<QTabWidget*>("assetTabs");auto* video=editor.findChild<QListWidget*>("videoAssets");auto* audio=editor.findChild<QListWidget*>("audioAssets");
        QCOMPARE(tabs->count(),2);QCOMPARE(video->count(),2);QCOMPARE(audio->count(),1);
        QCOMPARE(video->count()+audio->count(),int(p.assets.size()));QVERIFY(video->dragEnabled()&&audio->dragEnabled());
        const auto original=editor.project();tabs->setCurrentIndex(1);tabs->setCurrentIndex(0);QCOMPARE(editor.project(),original);
        QTest::mouseClick(video->viewport(),Qt::LeftButton,Qt::NoModifier,video->visualItemRect(video->item(0)).center());
        const auto videoId=QUuid(video->currentItem()->data(Qt::UserRole).toString());
        editor.findChild<QPushButton*>("insertAudio")->click();QCOMPARE(editor.project().clips.size(),size_t(1));QCOMPARE(editor.project().clips.front().track,Track::External);QCOMPARE(editor.project().clips.front().asset,videoId);
        QTest::keyClick(&editor,Qt::Key_Z,Qt::ControlModifier);QCOMPARE(editor.project(),original);
        tabs->setCurrentIndex(1);QTest::mouseClick(audio->viewport(),Qt::LeftButton,Qt::NoModifier,audio->visualItemRect(audio->item(0)).center());
        const auto audioId=QUuid(audio->currentItem()->data(Qt::UserRole).toString());editor.findChild<QPushButton*>("insertAudio")->click();
        QCOMPARE(editor.project().clips.size(),size_t(1));QCOMPARE(editor.project().clips.front().track,Track::External);QCOMPARE(editor.project().clips.front().asset,audioId);
        QTest::keyClick(&editor,Qt::Key_Z,Qt::ControlModifier);QCOMPARE(editor.project(),original);
        editor.importFiles({QDir::current().filePath(".deps/prototype/s3.wav")});QTRY_VERIFY_WITH_TIMEOUT(!editor.importing(),15000);
        QCOMPARE(tabs->currentIndex(),1);QCOMPARE(audio->count(),2);QCOMPARE(video->count(),2);QVERIFY(audio->currentItem());
        QTest::keyClick(&editor,Qt::Key_Z,Qt::ControlModifier);QCOMPARE(audio->count(),1);QCOMPARE(video->count(),2);QCOMPARE(editor.project(),original);
    }
    void audioSourceWithoutStream_data(){QTest::addColumn<bool>("playing");QTest::newRow("paused")<<false;QTest::newRow("playing")<<true;}
    void audioSourceWithoutStream(){
        QFETCH(bool,playing);Editor editor;editor.show();editor.activateWindow();QVERIFY(QTest::qWaitForWindowActive(&editor));
        editor.importFiles({QDir::current().filePath(".deps/prototype/s3.wav")});
        QTRY_VERIFY_WITH_TIMEOUT(!editor.importing(),15000);QCOMPARE(editor.project().assets.size(),size_t(1));
        auto* surface=editor.findChild<VideoSurface*>();auto* position=editor.findChild<QLabel*>("monitorPosition");auto* play=editor.findChild<QPushButton*>("playPause");
        QTRY_VERIFY_WITH_TIMEOUT(position->text().contains("第 0 / ")&&!surface->updating(),15000);
        for(int i=0;i<30;++i)QTest::keyClick(&editor,Qt::Key_Right);
        QTRY_VERIFY_WITH_TIMEOUT(position->text().contains("第 30 / "),15000);
        if(playing){play->click();QTRY_VERIFY_WITH_TIMEOUT(!position->text().contains("第 30 / "),15000);}
        const auto original=editor.project();const auto builds=editor.graphBuildCount();QSignalSpy frames(surface,&VideoSurface::presented);
        QComboBox* audio=nullptr;for(auto* combo:editor.findChildren<QComboBox*>())if(combo->findText("不使用原声")>=0)audio=combo;
        QVERIFY(audio);try{audio->setCurrentIndex(audio->findData(-1));}catch(const std::exception& error){QFAIL(error.what());}
        QCOMPARE(editor.project(),original);
        QTRY_VERIFY_WITH_TIMEOUT(!frames.empty()&&!frames.last()[1].toBool(),5000);
        const auto stoppedPosition=position->text();frames.clear();
        play->click();QTest::keyClick(&editor,Qt::Key_Right);QTest::qWait(200);
        QCOMPARE(position->text(),stoppedPosition);QCOMPARE(editor.graphBuildCount(),builds);
        for(const auto& f:frames)QVERIFY(!f[1].toBool());
        audio->setCurrentIndex(audio->findData(original.assets.front().audioIndex()));
        QTRY_VERIFY_WITH_TIMEOUT(editor.graphBuildCount()>builds&&!surface->updating()&&position->text().contains(" / 120 帧"),15000);
        frames.clear();play->click();QTRY_VERIFY_WITH_TIMEOUT(!frames.empty()&&frames.last()[1].toBool(),15000);
        QCOMPARE(editor.project(),original);
    }
    void undoUnreferencedSourceImport(){
        Editor editor;editor.show();editor.activateWindow();QVERIFY(QTest::qWaitForWindowActive(&editor));
        editor.importFiles({QDir::current().filePath(".deps/prototype/s1.mkv")});QTRY_VERIFY_WITH_TIMEOUT(!editor.importing(),15000);
        auto* surface=editor.findChild<VideoSurface*>();auto* position=editor.findChild<QLabel*>("monitorPosition");auto* play=editor.findChild<QPushButton*>("playPause");
        QTRY_VERIFY_WITH_TIMEOUT(position->text().contains("第 0 / ")&&!surface->updating(),15000);play->click();
        QTRY_VERIFY_WITH_TIMEOUT(!position->text().contains("第 0 / "),15000);
        QSignalSpy frames(surface,&VideoSurface::presented);QTest::keyClick(&editor,Qt::Key_Z,Qt::ControlModifier);
        QVERIFY(editor.project().assets.empty());QVERIFY(editor.project().clips.empty());QCOMPARE(editor.findChild<QListWidget*>("videoAssets")->count(),0);
        QTRY_VERIFY_WITH_TIMEOUT(!frames.empty()&&!frames.last()[1].toBool(),3000);
        const auto builds=editor.graphBuildCount();const auto label=position->text();frames.clear();play->click();QTest::keyClick(&editor,Qt::Key_Right);QTest::qWait(200);
        QCOMPARE(position->text(),label);QCOMPARE(editor.graphBuildCount(),builds);for(const auto& f:frames)QVERIFY(!f[1].toBool());
        QTest::keyClick(&editor,Qt::Key_Y,Qt::ControlModifier);QCOMPARE(editor.project().assets.size(),size_t(1));
        editor.findChild<QListWidget*>("videoAssets")->setCurrentRow(0);editor.findChild<QPushButton*>("sourceMonitor")->click();
        QTRY_VERIFY_WITH_TIMEOUT(!surface->updating()&&position->text().contains(" / 120 帧"),15000);
    }
    void invalidSourceStreamIsContained(){
        Editor editor;editor.show();editor.importFiles({QDir::current().filePath(".deps/prototype/s3.wav")});
        QTRY_VERIFY_WITH_TIMEOUT(!editor.importing(),15000);auto* surface=editor.findChild<VideoSurface*>();auto* position=editor.findChild<QLabel*>("monitorPosition");
        QTRY_VERIFY_WITH_TIMEOUT(position->text().contains("第 0 / ")&&!surface->updating(),15000);
        auto* audio=editor.findChild<QComboBox*>("sourceAudio");QVERIFY(audio);const auto project=editor.project();
        audio->addItem("invalid test stream",999);QSignalSpy frames(surface,&VideoSurface::presented);
        try{audio->setCurrentIndex(audio->findData(999));}catch(const std::exception& error){QFAIL(error.what());}
        bool explanation=false;for(auto* label:editor.findChildren<QLabel*>())explanation|=label->text().contains("预览准备失败")&&label->text().contains("媒体流不存在");QVERIFY(explanation);
        QTRY_VERIFY_WITH_TIMEOUT(!frames.empty()&&!frames.last()[1].toBool(),5000);QCOMPARE(editor.project(),project);
        audio->setCurrentIndex(audio->findData(project.assets.front().audioIndex()));
        QTRY_VERIFY_WITH_TIMEOUT(position->text().contains("第 0 / ")&&!surface->updating(),15000);
    }
    void removedSourceReturnsToProgram(){
        Editor editor;editor.openProject(QDir::current().filePath(".deps/prototype/test-project.json"));editor.show();editor.activateWindow();QVERIFY(QTest::qWaitForWindowActive(&editor));
        auto* surface=editor.findChild<VideoSurface*>();auto* position=editor.findChild<QLabel*>("monitorPosition");auto* play=editor.findChild<QPushButton*>("playPause");
        emit editor.findChild<Timeline*>()->seek(30);QTRY_VERIFY_WITH_TIMEOUT(position->text().contains("第 30 / ")&&!surface->updating(),15000);
        const auto program=editor.project();editor.importFiles({QDir::current().filePath(".deps/prototype/s2.mkv")});
        const auto color=[&]{return surface->grab().toImage().pixelColor(surface->width()*3/4,surface->height()/4);};
        QTRY_VERIFY_WITH_TIMEOUT(!editor.importing()&&!surface->updating()&&color().blue()>200,15000);
        QTest::keyClick(&editor,Qt::Key_Z,Qt::ControlModifier);QCOMPARE(editor.project(),program);
        QTRY_VERIFY_WITH_TIMEOUT(!surface->updating()&&position->text().contains("第 30 / ")&&color().red()>200,15000);
        play->click();QTRY_VERIFY_WITH_TIMEOUT(!position->text().contains("第 30 / "),15000);QVERIFY(color().red()>200);
    }
    void relocateUnreferencedSource_data(){audioSourceWithoutStream_data();}
    void relocateUnreferencedSource(){
        QFETCH(bool,playing);
        auto p=Project::load(QDir::current().filePath(".deps/prototype/test-project.json"));p.clips.clear();p.range.reset();
        QTemporaryDir directory(QDir::current().filePath(".deps/prototype/source-replace-XXXXXX"));QVERIFY(directory.isValid());const auto file=directory.filePath("source.json");p.save(file);
        Editor editor;editor.show();editor.activateWindow();QVERIFY(QTest::qWaitForWindowActive(&editor));editor.openProject(file);
        auto* bin=editor.findChild<QListWidget*>("videoAssets");bin->setCurrentRow(0);editor.findChild<QPushButton*>("sourceMonitor")->click();
        auto* surface=editor.findChild<VideoSurface*>();auto* position=editor.findChild<QLabel*>("monitorPosition");auto* play=editor.findChild<QPushButton*>("playPause");
        const auto color=[&]{return surface->grab().toImage().pixelColor(surface->width()*3/4,surface->height()/4);};
        QTRY_VERIFY_WITH_TIMEOUT(!surface->updating()&&color().red()>200,15000);
        const auto initialBuilds=editor.graphBuildCount();const auto silentPath=QDir::current().filePath(".deps/prototype/silent-video.mkv");
        editor.relocateAsset(p.assets[1].id,silentPath);QTRY_COMPARE_WITH_TIMEOUT(editor.project().asset(p.assets[1].id).path,silentPath,15000);
        QTest::qWait(100);QCOMPARE(editor.graphBuildCount(),initialBuilds);QVERIFY(color().red()>200); // Unrelated source must not invalidate this preview.
        for(int i=0;i<30;++i)QTest::keyClick(&editor,Qt::Key_Right);QTRY_VERIFY_WITH_TIMEOUT(position->text().contains("第 30 / "),15000);
        if(playing){play->click();QTRY_VERIFY_WITH_TIMEOUT(!position->text().contains("第 30 / "),15000);}
        const auto newPath=QDir::current().filePath(".deps/prototype/s2.mkv");editor.relocateAsset(p.assets[0].id,newPath);
        QTRY_COMPARE_WITH_TIMEOUT(editor.project().asset(p.assets[0].id).path,newPath,15000);
        QTRY_VERIFY_WITH_TIMEOUT(editor.graphBuildCount()>initialBuilds&&!surface->updating()&&color().blue()>200,15000);
        if(playing)play->click();else QVERIFY(position->text().contains("第 30 / "));
        QTest::keyClick(&editor,Qt::Key_Z,Qt::ControlModifier);QTRY_VERIFY_WITH_TIMEOUT(!surface->updating()&&color().red()>200,15000);
        QTest::keyClick(&editor,Qt::Key_Y,Qt::ControlModifier);QTRY_VERIFY_WITH_TIMEOUT(!surface->updating()&&color().blue()>200,15000);
        // Relocation can remove the previously selected audio stream. Keep the
        // UI and source graph in agreement instead of referencing a stale index.
        editor.relocateAsset(p.assets[0].id,silentPath);QTRY_COMPARE_WITH_TIMEOUT(editor.project().asset(p.assets[0].id).path,silentPath,15000);
        auto* audio=editor.findChild<QComboBox*>("sourceAudio");QCOMPARE(audio->count(),1);QCOMPARE(audio->currentData().toInt(),-1);
        QTRY_VERIFY_WITH_TIMEOUT(!surface->updating()&&position->text().contains(" / "),15000);QVERIFY(editor.project().clips.empty());
    }
    void sourceMonitorCannotSplitTimeline() {
        Editor editor;
        editor.openProject(QDir::current().filePath(".deps/prototype/test-project.json"));
        editor.show(); editor.activateWindow();
        QVERIFY(QTest::qWaitForWindowActive(&editor));
        auto* timeline = editor.findChild<Timeline*>();
        auto* bin = editor.findChild<QListWidget*>("videoAssets");
        auto* source = editor.findChild<QPushButton*>("sourceMonitor");
        auto* program = editor.findChild<QPushButton*>("programMonitor");
        auto* position = editor.findChild<QLabel*>("monitorPosition");
        QVERIFY(timeline && bin && source && program && position);
        auto atFrame = [position](int frame) { return position->text().contains(QString("第 %1 / ").arg(frame)); };

        // Select V1, place the program playhead at 90, then seek source to 30.
        QTest::mouseClick(timeline->viewport(), Qt::LeftButton, Qt::NoModifier, {280,60});
        QTest::mouseClick(timeline->viewport(), Qt::LeftButton, Qt::NoModifier, {370,15});
        QTRY_VERIFY_WITH_TIMEOUT(atFrame(90), 15000);
        bin->setCurrentRow(0);
        QTest::mouseClick(source, Qt::LeftButton);
        QTRY_VERIFY_WITH_TIMEOUT(atFrame(0), 15000);
        for (int i=0; i<30; ++i) QTest::keyClick(&editor, Qt::Key_Right);
        QTRY_VERIFY_WITH_TIMEOUT(atFrame(30), 15000);
        const auto before = editor.project().json(QDir::currentPath());
        QTest::keyClick(&editor, Qt::Key_K, Qt::ControlModifier);
        QCOMPARE(editor.project().json(QDir::currentPath()), before);
        QCOMPARE(editor.project().clips.size(), size_t(5));
        bool explanation = false;
        for (auto* label : editor.findChildren<QLabel*>()) explanation |= label->text().contains("再分割时间线片段");
        QVERIFY(explanation); // Proves the shortcut handler ran instead of being lost to focus.

        // Program mode still splits at its explicitly positioned frame.
        QTest::mouseClick(program, Qt::LeftButton);
        QTRY_VERIFY_WITH_TIMEOUT(atFrame(90), 15000); // Restores its own head, without another seek.
        QTest::mouseClick(timeline->viewport(), Qt::LeftButton, Qt::NoModifier, {370,15});
        QTRY_VERIFY_WITH_TIMEOUT(atFrame(90), 15000);
        QTest::keyClick(&editor, Qt::Key_K, Qt::ControlModifier);
        QCOMPARE(editor.project().clips.size(), size_t(7));
        int rightHalves = 0;
        for (const auto& clip : editor.project().clips)
            if (clip.start.value == 90 && clip.sourceIn == frameTime({90})) ++rightHalves;
        QCOMPARE(rightHalves, 2); // Linked video and original audio.
        QTest::keyClick(&editor, Qt::Key_Z, Qt::ControlModifier);
        auto expected=before;expected.remove("range"); // Undo restores content; changed boundaries invalidate the active selection.
        QCOMPARE(editor.project().json(QDir::currentPath()), expected);QVERIFY(!editor.project().range);
        // Destruction tears down the preview directly without a save-dialog interaction.
    }
    void controlsKeepPicture_data(){QTest::addColumn<QString>("file");QTest::newRow("synthetic")<<"test-project.json";QTest::newRow("real")<<"real-project.json";}
    void controlsKeepPicture(){QFETCH(QString,file);const auto path=QDir::current().filePath(".deps/prototype/"+file);if(!QFileInfo::exists(path))QSKIP("没有真实样本。");
        Editor editor;editor.openProject(path);editor.show();QVERIFY(QTest::qWaitForWindowExposed(&editor));
        auto* surface=editor.findChild<VideoSurface*>();QSignalSpy painted(surface,&VideoSurface::presented);QTRY_VERIFY_WITH_TIMEOUT(!painted.empty()&&painted.last()[1].toBool(),15000);
        auto* timeline=editor.findChild<Timeline*>();auto* play=editor.findChild<QPushButton*>("playPause");
        // Select a real audio clip, so the no-change focus-out commits below
        // exercise both enabled gain controls instead of an absent selection.
        QTest::mouseClick(timeline->viewport(),Qt::LeftButton,Qt::NoModifier,timeline->framePoint(100,1));
        for(bool playing:{false,true}){emit timeline->seek(30);QTest::qWait(1000);if(playing){play->click();QTest::qWait(1000);}const auto builds=editor.graphBuildCount();painted.clear();
            editor.findChild<QToolButton*>("track0锁")->click();editor.findChild<QToolButton*>("track0锁")->click();
            emit timeline->rangePicked(30,60);
            timeline->clearSelection();
            auto* tabs=editor.findChild<QTabWidget*>("assetTabs");tabs->setCurrentIndex(1);tabs->setCurrentIndex(0);
            for(auto* spin:editor.findChildren<QDoubleSpinBox*>())if(spin->isEnabled())QMetaObject::invokeMethod(spin,"editingFinished",Qt::DirectConnection);
            for(auto* combo:editor.findChildren<QComboBox*>())if(combo->findText("AV1 · NVENC")>=0){combo->setCurrentIndex(1);combo->setCurrentIndex(0);}
            QTest::qWait(800);QCOMPARE(editor.graphBuildCount(),builds);for(const auto& row:painted)QVERIFY(row[1].toBool());
            if(playing)play->click();
        }
    }
    void markersAndAudioAtProgramHead_data(){controlsKeepPicture_data();}
    void markersAndAudioAtProgramHead(){
        QFETCH(QString,file);const auto sourcePath=QDir::current().filePath(".deps/prototype/"+file);if(!QFileInfo::exists(sourcePath))QSKIP("没有真实样本。");
        auto p=Project::load(sourcePath);std::erase_if(p.clips,[](const auto& c){return c.track==Track::External;});p.range.reset();
        QTemporaryDir dir(QDir::current().filePath(".deps/prototype/editor-XXXXXX"));QVERIFY(dir.isValid());const auto path=dir.filePath("project.json");p.save(path);
        Editor editor;editor.openProject(path);editor.show();editor.activateWindow();QVERIFY(QTest::qWaitForWindowActive(&editor));
        auto* timeline=editor.findChild<Timeline*>();auto* position=editor.findChild<QLabel*>("monitorPosition");auto at=[&](int n){return position->text().contains(QString("第 %1 / ").arg(n));};
        for(int f:{10,30,60,90,120}){emit timeline->seek(f);QTRY_VERIFY_WITH_TIMEOUT(at(f),15000);QTest::keyClick(&editor,Qt::Key_M);}
        QCOMPARE(editor.project().markers.size(),size_t(5));
        QTest::mouseClick(timeline->viewport(),Qt::LeftButton,Qt::NoModifier,{370,25});QTest::mouseClick(timeline->viewport(),Qt::LeftButton,Qt::ControlModifier,{190,25});
        emit timeline->rangePicked(30,90);
        QVERIFY(editor.project().range.has_value());QCOMPARE(editor.project().range->start.value,30);QCOMPARE(editor.project().range->end.value,90);
        emit timeline->seek(30);QTRY_VERIFY_WITH_TIMEOUT(at(30),15000);editor.findChild<QListWidget*>("videoAssets")->setCurrentRow(0);editor.findChild<QPushButton*>("sourceMonitor")->click();QTRY_VERIFY_WITH_TIMEOUT(at(0),15000);
        for(int i=0;i<90;++i)QTest::keyClick(&editor,Qt::Key_Right);QTRY_VERIFY_WITH_TIMEOUT(at(90),15000);QTest::keyClick(&editor,Qt::Key_M);QCOMPARE(editor.project().markers.size(),size_t(5));
        const auto clips=editor.project().clips;editor.findChild<QPushButton*>("insertAudio")->click();QCOMPARE(editor.project().clips.size(),clips.size()+1);const auto c=editor.project().clips.back();QCOMPARE(c.track,Track::External);QCOMPARE(c.start.value,30);QCOMPARE(c.stream,p.assets.front().audioIndex());
        for(size_t i=0;i<clips.size();++i)QCOMPARE(editor.project().clips[i],clips[i]);
        QTest::keyClick(&editor,Qt::Key_Z,Qt::ControlModifier);QCOMPARE(editor.project().clips,clips);
        editor.findChild<QComboBox*>("insertPlacement")->setCurrentIndex(1);editor.findChild<QPushButton*>("insertAudio")->click();QCOMPARE(editor.project().clips.back().start,p.length());
        QTest::keyClick(&editor,Qt::Key_Z,Qt::ControlModifier);QCOMPARE(editor.project().clips,clips);
    }
};

int main(int argc, char** argv) {
    QApplication app(argc, argv);
    try { Runtime runtime; EditorTests tests; return QTest::qExec(&tests, argc, argv); }
    catch (const std::exception& error) { std::fprintf(stderr,"%s\n",error.what()); return 1; }
}
#include "EditorTests.moc"
