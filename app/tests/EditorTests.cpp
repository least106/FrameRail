#include "ui/Editor.h"
#include <QtTest>
#include <QAction>
#include <QPushButton>

using namespace cut;

class EditorTests final : public QObject {
    Q_OBJECT
private slots:
    void markerWorkflowWithMouse(){
        Editor editor;editor.openProject(QDir::current().filePath(".deps/prototype/test-project.json"));editor.show();editor.activateWindow();QVERIFY(QTest::qWaitForWindowActive(&editor));
        auto* timeline=editor.findChild<Timeline*>();auto* position=editor.findChild<QLabel*>("monitorPosition");
        auto* add=editor.findChild<QPushButton*>("addMarker");auto* range=editor.findChild<QPushButton*>("rangeFromMarkers");auto* clear=editor.findChild<QPushButton*>("clearRange");
        QVERIFY(add&&range&&clear);QVERIFY(add->isVisible());QVERIFY(!range->isEnabled());
        const auto original=editor.project().clips;
        QTest::mouseClick(clear,Qt::LeftButton);
        for(int frame:{30,60,90}){
            QTest::mouseClick(timeline->viewport(),Qt::LeftButton,Qt::NoModifier,{100+frame*3,10});
            QTRY_VERIFY_WITH_TIMEOUT(position->text().contains(QString("第 %1 / ").arg(frame)),15000);
            QTest::mouseClick(add,Qt::LeftButton);
        }
        QCOMPARE(editor.project().markers.size(),size_t(3));QCOMPARE(editor.project().clips,original);QVERIFY(!editor.project().range);
        QTest::mouseClick(editor.findChild<QPushButton*>("selectMarkerPair"),Qt::LeftButton);
        QTest::mouseClick(timeline->viewport(),Qt::LeftButton,Qt::NoModifier,{370,25});QVERIFY(!range->isEnabled());
        QTest::mouseClick(timeline->viewport(),Qt::LeftButton,Qt::NoModifier,{190,25});QVERIFY(range->isEnabled());
        QTest::mouseClick(range,Qt::LeftButton);QVERIFY(editor.project().range);
        QCOMPARE(editor.project().range->start.value,30);QCOMPARE(editor.project().range->end.value,90);
        QTest::mouseClick(clear,Qt::LeftButton);QVERIFY(!editor.project().range);QCOMPARE(editor.project().markers.size(),size_t(3));
        // A third point replaces the oldest selection; clicking it again deselects.
        QTest::mouseClick(timeline->viewport(),Qt::LeftButton,Qt::NoModifier,{280,25});QTest::mouseClick(range,Qt::LeftButton);
        QCOMPARE(editor.project().range->start.value,30);QCOMPARE(editor.project().range->end.value,60);
        QTest::mouseClick(timeline->viewport(),Qt::LeftButton,Qt::NoModifier,{280,25});QVERIFY(!range->isEnabled());
        for(auto* action:editor.findChildren<QAction*>())if(action->text()=="删除所选标记")action->trigger();
        QCOMPARE(timeline->selectedMarkers().size(),size_t(0));QVERIFY(!range->isEnabled());
        QTest::keyClick(&editor,Qt::Key_Z,Qt::ControlModifier);QCOMPARE(editor.project().markers.size(),size_t(3));QCOMPARE(editor.project().clips,original);
        editor.findChild<QListWidget*>("videoAssets")->setCurrentRow(0);editor.findChild<QPushButton*>("sourceMonitor")->click();QVERIFY(!add->isEnabled());
        editor.findChild<QPushButton*>("programMonitor")->click();QVERIFY(add->isEnabled());
        QDir().mkpath(".deps/prototype/round2-after");QVERIFY(editor.grab().save(".deps/prototype/round2-after/marker-workflow.png"));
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
        QCOMPARE(editor.project().json(QDir::currentPath()), before);
        // Destruction tears down the preview directly without a save-dialog interaction.
    }
    void controlsKeepPicture_data(){QTest::addColumn<QString>("file");QTest::newRow("synthetic")<<"test-project.json";QTest::newRow("real")<<"real-project.json";}
    void controlsKeepPicture(){QFETCH(QString,file);const auto path=QDir::current().filePath(".deps/prototype/"+file);if(!QFileInfo::exists(path))QSKIP("没有真实样本。");
        Editor editor;editor.openProject(path);editor.show();QVERIFY(QTest::qWaitForWindowExposed(&editor));
        auto* surface=editor.findChild<VideoSurface*>();QSignalSpy painted(surface,&VideoSurface::presented);QTRY_VERIFY_WITH_TIMEOUT(!painted.empty()&&painted.last()[1].toBool(),15000);
        auto* timeline=editor.findChild<Timeline*>();auto* play=editor.findChild<QPushButton*>("playPause");
        // Select a real audio clip, so the no-change focus-out commits below
        // exercise both enabled gain controls instead of an absent selection.
        QTest::mouseClick(timeline->viewport(),Qt::LeftButton,Qt::NoModifier,{400,120});
        for(bool playing:{false,true}){emit timeline->seek(30);QTest::qWait(1000);if(playing){play->click();QTest::qWait(1000);}const auto builds=editor.graphBuildCount();painted.clear();
            for(auto* box:editor.findChildren<QCheckBox*>())if(box->text()=="锁定编辑"){box->click();box->click();}
            for(auto* action:editor.findChildren<QAction*>())if(action->text()=="I 入点")action->trigger();
            editor.findChild<QPushButton*>("clearRange")->click();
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
        for(auto* a:editor.findChildren<QAction*>())if(a->text()=="两个所选标记 → 范围")a->trigger();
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
