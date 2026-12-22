#include "ui/Editor.h"
#include "media/StillImage.h"
#include <QtTest>
#include <QAction>
#include <QColorSpace>
#include <QPainter>
#include <QScopeGuard>
#include <QSemaphore>
#include <QThreadPool>
#include <QPushButton>
#include <QToolButton>
#include <QScrollBar>
#include <QClipboard>
#include <QMenu>
#include <QMimeData>
#include <QScrollArea>
#include <QFileDialog>
#include <QAbstractItemView>
#include <QLineEdit>
#include <QStandardItemModel>

using namespace cut;

class EditorTests final : public QObject {
    Q_OBJECT
private slots:
    void importAndSourceKeepOnlyBaseTracks(){
        Editor e;e.show();e.activateWindow();QVERIFY(QTest::qWaitForWindowActive(&e));
        const std::vector<Track> base{Track::Video,Track::Original};
        QCOMPARE(e.project().trackOrder,base);QCOMPARE(e.findChild<QComboBox*>("audioTarget")->currentData().toInt(),-1);
        e.importFiles({QDir::current().filePath(".deps/prototype/s3.wav")});QTRY_VERIFY_WITH_TIMEOUT(!e.importing(),15000);
        auto* surface=e.findChild<VideoSurface*>();QTRY_VERIFY_WITH_TIMEOUT(!surface->updating(),15000);
        QCOMPARE(e.project().trackOrder,base);QVERIFY(e.project().clips.empty());QVERIFY(e.graphBuildCount()>0);
        e.findChild<QPushButton*>("programMonitor")->click();e.findChild<QPushButton*>("sourceMonitor")->click();
        QTRY_VERIFY_WITH_TIMEOUT(!surface->updating(),15000);QCOMPARE(e.project().trackOrder,base);
        QTemporaryDir dir;const auto file=dir.filePath("audio-only-bin.json");e.project().save(file);e.openProject(file);
        QTest::keyClick(&e,Qt::Key_S,Qt::ControlModifier);QCOMPARE(Project::load(file).trackOrder,base);QVERIFY(e.project().clips.empty());
        e.importFiles({QDir::current().filePath(".deps/prototype/s1.mkv")});QTRY_VERIFY_WITH_TIMEOUT(!e.importing(),15000);
        QCOMPARE(e.project().trackOrder,base);QVERIFY(e.project().clips.empty());
    }
    void rejectedImportKeepsCurrentSource(){
        Project p;
        auto video=Project::load(".deps/prototype/test-project.json").assets.front();
        for(int i=0;i<999;++i){
            video.id=QUuid::createUuid();
            p.assets.push_back(video);
        }
        QTemporaryDir dir; QVERIFY(dir.isValid());
        const auto file=dir.filePath("almost-full.json"); p.save(file);
        Editor e; e.openProject(file); e.show();
        e.importFiles({QDir::current().filePath(".deps/prototype/s3.wav")});
        QTRY_VERIFY_WITH_TIMEOUT(!e.importing(),15000);
        QCOMPARE(e.project().assets.size(),size_t(1000));
        auto* surface=e.findChild<VideoSurface*>();
        QTRY_VERIFY_WITH_TIMEOUT(!surface->updating(),15000);
        const auto before=e.project();
        const auto version=e.previewRequestVersion();
        e.importFiles({QDir::current().filePath(".deps/prototype/s1.mkv")});
        QTRY_VERIFY_WITH_TIMEOUT(!e.importing(),15000);
        QCOMPARE(e.project(),before);
        QCOMPARE(e.findChild<QTabWidget*>("assetTabs")->currentIndex(),1);
        QCOMPARE(e.findChild<QListWidget*>("audioAssets")->currentRow(),0);
        QCOMPARE(e.previewRequestVersion(),version);
        QVERIFY(e.findChild<QLabel*>("operationNotice")->text().contains("超出"));
    }
    void laterSuccessKeepsBatchFailures(){
        Editor e; e.show();
        const auto audio=QDir::current().filePath(".deps/prototype/s3.wav");
        e.importFiles({"bad-first.gif","bad-second.svg",audio});
        QTRY_VERIFY_WITH_TIMEOUT(!e.importing(),15000);
        QCOMPARE(e.project().assets.size(),size_t(1));
        QCOMPARE(e.findChild<QListWidget*>("audioAssets")->currentRow(),0);
        auto* notice=e.findChild<QLabel*>("operationNotice");
        QVERIFY(notice->text().contains("2 项导入失败"));
        QVERIFY(notice->text().contains("bad-first.gif"));
        QVERIFY(notice->toolTip().contains("bad-second.svg"));
        e.importFiles({audio});
        QTRY_VERIFY_WITH_TIMEOUT(!e.importing(),15000);
        QCOMPARE(e.project().assets.size(),size_t(2));
        QVERIFY(notice->text().isEmpty());
        QVERIFY(notice->toolTip().isEmpty());
    }
    void cancelBatchOfRejectedFiles(){
        Editor e;
        QStringList files;
        for(int i=0;i<32;++i)files.append(QString::number(i)+".gif");
        e.importFiles(files);
        QVERIFY(e.importing());
        const auto actions=e.findChildren<QAction*>();
        const auto cancel=std::find_if(actions.begin(),actions.end(),[](auto* a){return a->text()=="取消素材导入";});
        QVERIFY(cancel!=actions.end()); (*cancel)->trigger();
        e.importFiles({QDir::current().filePath(".deps/prototype/s3.wav")});
        QTRY_VERIFY_WITH_TIMEOUT(!e.importing(),15000);
        QCOMPARE(e.project().assets.size(),size_t(1));
        QVERIFY(e.project().assets.front().path.endsWith("s3.wav"));
    }
    void changingFramesRefreshColorRaster(){
        // Isolate raster checks from playback timings. Reuse the same widget
        // and mode across frames, including a new request for the same position.
        using Mode=VideoSurface::DisplayMode;
        VideoSurface surface; surface.resize(320,180); surface.show();
        QVERIFY(QTest::qWaitForWindowExposed(&surface));
        quint64 serial=0;
        for(const auto mode:{Mode::MatchPng,Mode::Split,Mode::Original}){
            surface.setDisplayMode(mode);
            for(int frame=0;frame<4;++frame){
                QImage raw(320,180,QImage::Format_RGB32);
                const QColor swatch(24+frame*37,70+frame*31,143-frame*18);
                raw.fill(swatch);
                // Three changing bits on both sides distinguish adjacent frames.
                QPainter painter(&raw);
                for(int offset:{0,160})for(int bit=0;bit<3;++bit)
                    painter.fillRect(offset+20+bit*40,20,32,32,((frame+1)>>bit)&1?Qt::white:Qt::black);
                painter.end();
                auto tagged=raw;
                tagged.setColorSpace(bt709ImageColorSpace());
                const auto reference=tagged.convertedToColorSpace(QColorSpace::SRgb);
                QVERIFY(!reference.isNull()); QVERIFY(reference.pixel(80,100)!=raw.pixel(80,100));
                const quint64 version=frame<3?1:2;
                surface.frame(raw,qMin(frame,2),version,++serial);
                QTRY_VERIFY(!surface.awaitingPaint(version));
                const auto raster=surface.grab().toImage();
                QCOMPARE(surface.frameImage(),raw);
                for(int offset:{0,160}){
                    const auto& expected=mode==Mode::Original||(mode==Mode::Split&&offset==0)?raw:reference;
                    for(const QPoint pt:{QPoint(36,36),QPoint(76,36),QPoint(116,36),QPoint(80,100)}){
                        const auto point=pt+QPoint(offset,0);
                        QCOMPARE(raster.pixelColor(point*raster.devicePixelRatio()),expected.pixelColor(point));
                    }
                }
            }
        }
    }
    void audioPlacementCreatesTrack_data(){
        QTest::addColumn<bool>("drop");QTest::addColumn<bool>("video");
        QTest::newRow("audio-button")<<false<<false;QTest::newRow("video-audio-button")<<false<<true;
        QTest::newRow("audio-drop")<<true<<false;QTest::newRow("video-audio-drop")<<true<<true;
    }
    void audioPlacementCreatesTrack(){
        QFETCH(bool,drop);QFETCH(bool,video);
        Project p;p.assets=Project::load(".deps/prototype/test-project.json").assets;
        QTemporaryDir dir;const auto file=dir.filePath("project.json");p.save(file);
        Editor e;e.openProject(file);e.show();e.activateWindow();QVERIFY(QTest::qWaitForWindowActive(&e));
        auto* t=e.findChild<Timeline*>();auto* target=e.findChild<QComboBox*>("audioTarget");
        QCOMPARE(target->currentData().toInt(),-1);QCOMPARE(target->count(),2);QCOMPARE(target->findData(2),-1);
        e.findChild<QTabWidget*>("assetTabs")->setCurrentIndex(video?0:1);
        auto* bin=e.findChild<QListWidget*>(video?"videoAssets":"audioAssets");bin->setCurrentRow(0);
        const auto id=QUuid(bin->currentItem()->data(Qt::UserRole).toString());const auto before=e.project();
        if(drop){
            e.findChild<QScrollArea*>("workspaceScroll")->ensureWidgetVisible(t,0,0);QCoreApplication::processEvents();
            const QPoint point(t->framePoint(60,0).x(),int(t->trackRect(1).bottom()+20));QVERIFY(t->viewport()->visibleRegion().contains(point));
            QMimeData mime;mime.setData("application/x-localcut-asset",id.toString().toUtf8());
            QDragEnterEvent enter(point,Qt::CopyAction,&mime,Qt::LeftButton,Qt::NoModifier);QCoreApplication::sendEvent(t->viewport(),&enter);
            QDragMoveEvent move(point,Qt::CopyAction,&mime,Qt::LeftButton,Qt::NoModifier);QCoreApplication::sendEvent(t->viewport(),&move);
            QVERIFY(move.isAccepted());QVERIFY(t->placementPreview());QCOMPARE(e.project(),before);
            QDragLeaveEvent leave;QCoreApplication::sendEvent(t->viewport(),&leave);QCOMPARE(e.project(),before);
            QCoreApplication::sendEvent(t->viewport(),&enter);QCoreApplication::sendEvent(t->viewport(),&move);
            QDropEvent release(point,Qt::CopyAction,&mime,Qt::LeftButton,Qt::NoModifier);QCoreApplication::sendEvent(t->viewport(),&release);QVERIFY(release.isAccepted());
        }else e.findChild<QPushButton*>("insertAudio")->click();
        QCOMPARE(e.project().trackOrder,(std::vector<Track>{Track::Video,Track::Original,Track::External}));
        QCOMPARE(e.project().clips.size(),size_t(1));const auto clip=e.project().clips.front();
        QCOMPARE(clip.track,Track::External);QCOMPARE(clip.asset,id);QCOMPARE(clip.start.value,drop?60:0);QVERIFY(clip.link.isNull());
        QCOMPARE(target->currentData().toInt(),2);QCOMPARE(t->selected(),clip.id);QCOMPARE(t->currentTrack(),2);QVERIFY(!t->rangeStripRect().isEmpty());
        const auto placed=e.project();
        e.findChild<QComboBox*>("insertPlacement")->setCurrentIndex(1);e.findChild<QPushButton*>("insertAudio")->click();
        QCOMPARE(e.project().clips.size(),size_t(2));QCOMPARE(e.project().trackOrder.size(),size_t(3));QCOMPARE(e.project().clips.back().track,Track::External);
        QCOMPARE(e.project().clips.back().start,placed.length());QCOMPARE(target->currentData().toInt(),2);
        QTest::keyClick(t,Qt::Key_Z,Qt::ControlModifier);QCOMPARE(e.project(),placed);
        QTest::keyClick(t,Qt::Key_Z,Qt::ControlModifier);QCOMPARE(e.project(),before);QCOMPARE(target->currentData().toInt(),-1);QCOMPARE(target->findData(2),-1);
        QVERIFY(t->selected().isNull());QCOMPARE(t->currentTrack(),-1);
        QTest::keyClick(t,Qt::Key_Y,Qt::ControlModifier);QCOMPARE(e.project(),placed);QVERIFY(target->findData(2)>=0);
        // Choosing an existing track remains explicit, and does not allocate another track.
        target->setCurrentIndex(target->findData(1));e.findChild<QPushButton*>("insertAudio")->click();
        QCOMPARE(e.project().clips.back().track,Track::Original);QCOMPARE(e.project().trackOrder.size(),size_t(3));QCOMPARE(target->currentData().toInt(),1);
        QTest::keyClick(t,Qt::Key_Z,Qt::ControlModifier);QCOMPARE(e.project(),placed);QCOMPARE(target->currentData().toInt(),1);
    }
    void openingProjectResetsAudioDestination(){
        Project p; p.assets=Project::load(".deps/prototype/test-project.json").assets;
        QTemporaryDir dir; QVERIFY(dir.isValid());
        const auto file=dir.filePath("bin.json"); p.save(file);
        Editor e; e.openProject(file); e.show();
        auto* destination=e.findChild<QComboBox*>("audioTarget");
        destination->setCurrentIndex(destination->findData(int(Track::Original)));
        QCOMPARE(destination->currentData().toInt(),int(Track::Original));
        e.openProject(file);
        auto* bin=e.findChild<QListWidget*>("audioAssets");
        QVERIFY(bin->count()>0); bin->setCurrentRow(0);
        e.findChild<QPushButton*>("insertAudio")->click();
        QCOMPARE(e.project().clips.size(),size_t(1));
        QVERIFY(!p.hasTrack(e.project().clips.front().track));
    }
    void reopenClearsTransientTimelineState(){
        const QString path=".deps/prototype/test-project.json";
        Editor e; e.openProject(path); e.show();
        auto* t=e.findChild<Timeline*>();
        t->beginRangeCreation(); QVERIFY(t->creatingRange());
        e.openProject(path);
        QVERIFY(!t->creatingRange());
        QVERIFY(t->selectedMarkers().empty());
        QVERIFY(!e.project().range);
        e.findChild<QToolButton*>("razorTool")->click();
        QCOMPARE(t->tool(),Timeline::Tool::Razor);
        e.openProject(path);
        QCOMPARE(t->tool(),Timeline::Tool::Select);
        QVERIFY(e.findChild<QToolButton*>("selectTool")->isChecked());
    }
    void cancelImportLeavesRelocationRunning(){
        Editor e; e.openProject(".deps/prototype/test-project.json");
        const auto before=e.project();
        const auto id=before.clips.front().asset;
        const auto path=QDir::current().absoluteFilePath(".deps/prototype/s2.mkv");
        QVERIFY(before.asset(id).path!=path);
        e.relocateAsset(id,path);
        e.importFiles({QDir::current().filePath(".deps/prototype/s3.wav")});
        const auto actions=e.findChildren<QAction*>();
        const auto cancel=std::find_if(actions.begin(),actions.end(),[](auto* a){return a->text()=="取消素材导入";});
        QVERIFY(cancel!=actions.end()); (*cancel)->trigger();
        QTRY_VERIFY_WITH_TIMEOUT(e.findChildren<Probe*>().isEmpty(),15000);
        QCOMPARE(e.project().asset(id).path,path);
        QCOMPARE(e.project().assets.size(),before.assets.size());
        QCOMPARE(e.project().clips,before.clips);
    }
    void cancelledImageProbeCompletesAfterWorker(){
        auto* pool=QThreadPool::globalInstance();
        const int original=pool->maxThreadCount();
        auto release=std::make_shared<QSemaphore>();
        auto started=std::make_shared<QSemaphore>();
        const auto restore=qScopeGuard([&]{release->release();pool->setMaxThreadCount(original);});
        pool->setMaxThreadCount(1);
        pool->start([started,release]{started->release();release->tryAcquire(1,15000);});
        QVERIFY(started->tryAcquire(1,5000));
        Probe probe("queued.png");
        QSignalSpy ready(&probe,&Probe::ready),failed(&probe,&Probe::failed);
        probe.start(); probe.cancel(); probe.cancel();
        QVERIFY(probe.running());
        QCOMPARE(failed.size(),0);
        release->release();
        QTRY_COMPARE_WITH_TIMEOUT(failed.size(),1,5000);
        QVERIFY(!probe.running()); QCOMPARE(ready.size(),0);
        QVERIFY(failed.first()[0].toString().contains("取消"));
    }
    void closeWaitsForCancelledImageImport(){
        auto* pool=QThreadPool::globalInstance();
        const int original=pool->maxThreadCount();
        auto release=std::make_shared<QSemaphore>();
        auto started=std::make_shared<QSemaphore>();
        const auto restore=qScopeGuard([&]{release->release();pool->setMaxThreadCount(original);});
        pool->setMaxThreadCount(1);
        pool->start([started,release]{started->release();release->tryAcquire(1,15000);});
        QVERIFY(started->tryAcquire(1,5000));
        Editor e; e.show(); e.importFiles({"pending.png"});
        QVERIFY(e.importing()); e.close();
        QTest::qWait(120);
        QVERIFY(e.isVisible()); QVERIFY(e.findChild<Probe*>());
        release->release();
        QTRY_VERIFY_WITH_TIMEOUT(!e.isVisible(),5000);
        QVERIFY(e.project().assets.empty());
    }
    void oldCaptureCannotNotifyNewProject(){
        QTemporaryDir dir; QVERIFY(dir.isValid());
        Editor e; e.show();
        const QString file=".deps/prototype/test-project.json";
        e.openProject(file);
        auto* surface=e.findChild<VideoSurface*>();
        QTRY_VERIFY_WITH_TIMEOUT(!surface->updating(),15000);
        QSignalSpy completed(&e,&Editor::frameCaptured);
        const auto oldFile=dir.filePath("old.png"),newFile=dir.filePath("new.png");
        e.captureCurrentFrame(oldFile);
        // Let the worker post its signal while keeping the old event queued.
        QElapsedTimer wait; wait.start();
        while(e.capturing()&&wait.elapsed()<15000)QTest::qSleep(5);
        QVERIFY(!e.capturing()); QVERIFY(QFileInfo::exists(oldFile)); QCOMPARE(completed.size(),0);
        e.openProject(file);
        e.captureCurrentFrame(newFile);
        QTRY_VERIFY_WITH_TIMEOUT(!e.capturing()&&QFileInfo::exists(newFile),15000);
        QTRY_VERIFY(!completed.isEmpty());
        QCOMPARE(completed.size(),1);
        QCOMPARE(completed.first()[0].toString(),newFile);
    }
    void hiddenExportStillAccessibleInEmptyProject(){
        Editor e; e.openProject(".deps/prototype/test-project.json"); e.show();
        auto* job=e.findChild<Export*>(); QVERIFY(job);
        auto* dialog=e.findChild<QDialog*>("exportDialog");
        auto* open=e.findChild<QPushButton*>("openExport");
        QTemporaryDir dir; QVERIFY(dir.isValid());
        const auto destination=dir.filePath("from-prior-project.mkv");
        open->click();
        e.findChild<QLineEdit*>("exportPath")->setText(destination);
        QSignalSpy finished(job,&Export::done);
        e.findChild<QPushButton*>("startExport")->click();
        QVERIFY(job->running()); dialog->reject();
        const auto empty=dir.filePath("empty.json"); Project{}.save(empty);
        e.openProject(empty); QVERIFY(e.project().clips.empty());
        open->click();
        QVERIFY(dialog->isVisible());
        auto* cancel=e.findChild<QPushButton*>("cancelExport"); QVERIFY(cancel);
        cancel->click();
        QTRY_COMPARE_WITH_TIMEOUT(finished.size(),1,15000);
        QVERIFY(finished.first()[1].toString().contains("取消"));
        QVERIFY(!QFileInfo::exists(destination));
        QVERIFY(!e.findChild<QPushButton*>("startExport")->isEnabled());
    }
    void audioDragChoiceResetsOnReopen(){
        Project p;p.assets=Project::load(".deps/prototype/test-project.json").assets;
        QTemporaryDir dir;const auto file=dir.filePath("project.json");p.save(file);
        Editor e;e.openProject(file);e.show();e.activateWindow();QVERIFY(QTest::qWaitForWindowActive(&e));
        auto* bin=e.findChild<QListWidget*>("videoAssets");bin->setCurrentRow(0);
        auto* stream=e.findChild<QComboBox*>("sourceAudio");stream->setCurrentIndex(stream->findData(-1));
        e.openProject(file);bin->setCurrentRow(0);QVERIFY(stream->currentData().toInt()>=0);
        auto* t=e.findChild<Timeline*>();e.findChild<QScrollArea*>("workspaceScroll")->ensureWidgetVisible(t,0,0);QCoreApplication::processEvents();
        const QPoint point(t->framePoint(60,0).x(),int(t->trackRect(1).bottom()+20));
        QMimeData mime;mime.setData("application/x-localcut-asset",p.assets.front().id.toString().toUtf8());
        QDragEnterEvent enter(point,Qt::CopyAction,&mime,Qt::LeftButton,Qt::NoModifier);QCoreApplication::sendEvent(t->viewport(),&enter);
        QDragMoveEvent move(point,Qt::CopyAction,&mime,Qt::LeftButton,Qt::NoModifier);QCoreApplication::sendEvent(t->viewport(),&move);
        QVERIFY(move.isAccepted());QVERIFY(t->placementPreview());QCOMPARE(e.project(),p);
        QDropEvent release(point,Qt::CopyAction,&mime,Qt::LeftButton,Qt::NoModifier);QCoreApplication::sendEvent(t->viewport(),&release);
        QVERIFY(release.isAccepted());QCOMPARE(e.project().clips.size(),size_t(1));QCOMPARE(e.project().clips.front().stream,stream->currentData().toInt());
    }
    void audioPlacementOverlapAndFailures(){
        Project p;p.assets=Project::load(".deps/prototype/test-project.json").assets;
        QTemporaryDir dir;const auto file=dir.filePath("project.json");p.save(file);
        Editor e;e.openProject(file);e.show();e.activateWindow();QVERIFY(QTest::qWaitForWindowActive(&e));
        e.findChild<QListWidget*>("videoAssets")->setCurrentRow(0);e.findChild<QPushButton*>("insertVideo")->click();
        QCOMPARE(e.project().trackOrder.size(),size_t(2));const auto pair=e.project().clips;QCOMPARE(pair.size(),size_t(2));QVERIFY(!pair[0].link.isNull());QCOMPARE(pair[0].link,pair[1].link);
        auto* target=e.findChild<QComboBox*>("audioTarget");target->setCurrentIndex(target->findData(1));
        e.findChild<QPushButton*>("insertAudio")->click();QCOMPARE(e.project().clips.size(),size_t(3));QCOMPARE(e.project().clips.back().track,Track::External);QCOMPARE(target->currentData().toInt(),1);
        for(const auto& c:pair)QCOMPARE(e.project().clip(c.id),c);
        auto* t=e.findChild<Timeline*>();e.findChild<QToolButton*>("track1锁")->click();const auto locked=e.project();
        e.findChild<QPushButton*>("insertAudio")->click();QCOMPARE(e.project(),locked);
        target->setCurrentIndex(target->findData(-1));auto* stream=e.findChild<QComboBox*>("sourceAudio");stream->setCurrentIndex(stream->findData(-1));
        e.findChild<QPushButton*>("insertAudio")->click();QCOMPARE(e.project(),locked);QCOMPARE(target->currentData().toInt(),-1);
        QTest::keyClick(t,Qt::Key_Z,Qt::ControlModifier);QVERIFY(!e.project().tracks[1].locked); // Failed insertions added no history entries.
    }
    void batchAudioPlacementAndExistingProject(){
        Editor e;e.show();e.activateWindow();QVERIFY(QTest::qWaitForWindowActive(&e));
        e.importFiles({QDir::current().filePath(".deps/prototype/s1.mkv"),QDir::current().filePath(".deps/prototype/s3.wav")},true);
        QTRY_VERIFY_WITH_TIMEOUT(!e.importing(),15000);QCOMPARE(e.project().clips.size(),size_t(3));QCOMPARE(e.project().trackOrder.size(),size_t(3));
        QCOMPARE(e.project().clips.back().track,Track::External);QCOMPARE(e.project().clips.back().start.value,60);
        const auto arranged=e.project();QTest::keyClick(&e,Qt::Key_Z,Qt::ControlModifier);QVERIFY(e.project().clips.empty());QCOMPARE(e.project().trackOrder.size(),size_t(2));
        QTest::keyClick(&e,Qt::Key_Y,Qt::ControlModifier);QCOMPARE(e.project(),arranged);
        auto saved=arranged;saved.tracks[2].gain=.5;saved.tracks[2].muted=true;saved.addMarker({75},Track::External);
        saved.selectRange({{60},{90}},{RangeScope::Track,Track::External,{},{}});saved.saveRange({RangeScope::Track,Track::External,{},{}});saved.range.reset();
        saved.reorderTrack(Track::External,0);QTemporaryDir dir;const auto file=dir.filePath("existing-v5.json");saved.save(file);e.openProject(file);
        QCOMPARE(e.project(),saved);QTest::keyClick(&e,Qt::Key_S,Qt::ControlModifier);QCOMPARE(Project::load(file),saved);
        e.findChild<QListWidget*>("audioAssets")->setCurrentRow(0);e.findChild<QPushButton*>("sourceMonitor")->click();
        QTRY_VERIFY_WITH_TIMEOUT(!e.findChild<VideoSurface*>()->updating(),15000);QCOMPARE(e.project(),saved);
        QTest::keyClick(&e,Qt::Key_N,Qt::ControlModifier);
        QCOMPARE(e.project().trackOrder,(std::vector<Track>{Track::Video,Track::Original}));QVERIFY(e.project().assets.empty());QVERIFY(e.project().clips.empty());
        QCOMPARE(e.findChild<QComboBox*>("audioTarget")->currentData().toInt(),-1);
        const auto empty=dir.filePath("new-project.json");e.project().save(empty);e.openProject(empty);QCOMPARE(e.project(),Project{});
    }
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
        QCOMPARE(tabs->count(),3);QCOMPARE(video->count(),2);QCOMPARE(audio->count(),1);
        auto* images=editor.findChild<QListWidget*>("imageAssets");QVERIFY(images);QCOMPARE(images->count(),0);QVERIFY(images->dragEnabled());
        QCOMPARE(video->count()+audio->count(),int(p.assets.size()));QVERIFY(video->dragEnabled()&&audio->dragEnabled());
        const auto original=editor.project();tabs->setCurrentIndex(1);tabs->setCurrentIndex(0);QCOMPARE(editor.project(),original);
        QTest::mouseClick(video->viewport(),Qt::LeftButton,Qt::NoModifier,video->visualItemRect(video->item(0)).center());
        const auto videoId=QUuid(video->currentItem()->data(Qt::UserRole).toString());
        auto* target=editor.findChild<QComboBox*>("audioTarget");target->setCurrentIndex(target->findData(int(Track::External)));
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
    void exportQualityChoices(){
        const auto path=QDir::current().filePath(".deps/prototype/test-project.json");
        Editor editor;auto* surface=editor.findChild<VideoSurface*>();QSignalSpy painted(surface,&VideoSurface::presented);
        editor.openProject(path);editor.show();editor.activateWindow();QVERIFY(QTest::qWaitForWindowActive(&editor));
        QTRY_VERIFY_WITH_TIMEOUT(!painted.empty()&&painted.last()[1].toBool(),15000);
        const auto original=editor.project();editor.findChild<QToolButton*>("track0锁")->click();
        const auto edited=editor.project();QVERIFY(edited!=original);const auto title=editor.windowTitle();
        editor.findChild<QPushButton*>("openExport")->click();
        auto* dialog=editor.findChild<QDialog*>("exportDialog");auto* codec=editor.findChild<QComboBox*>("exportCodec");
        auto* quality=editor.findChild<QComboBox*>("exportQuality");auto* label=editor.findChild<QWidget*>("exportQualityLabel");
        QVERIFY(dialog&&codec&&quality&&label);QVERIFY(dialog->isVisible());
        QCOMPARE(codec->currentData().toString(),QString("libx264"));QCOMPARE(quality->currentIndex(),0);
        QVERIFY(quality->isVisible()&&label->isVisible());QVERIFY(quality->toolTip().contains("体积随画面内容变化"));
        const auto builds=editor.graphBuildCount();painted.clear();
        quality->setCurrentIndex(1);codec->setCurrentIndex(codec->findData("h264_nvenc"));QCOMPARE(quality->currentIndex(),0);
        quality->setCurrentIndex(2);codec->setCurrentIndex(codec->findData("av1_nvenc"));
        QVERIFY(!quality->isVisible()&&!label->isVisible());QVERIFY(!quality->isEnabled());
        codec->setCurrentIndex(codec->findData("libx264"));QCOMPARE(quality->currentIndex(),1);QVERIFY(quality->isVisible()&&label->isVisible());
        codec->setCurrentIndex(codec->findData("h264_nvenc"));QCOMPARE(quality->currentIndex(),2);
        QTest::qWait(100);QCOMPARE(editor.project(),edited);QCOMPARE(editor.windowTitle(),title);QCOMPARE(editor.graphBuildCount(),builds);
        for(const auto& row:painted)QVERIFY(row[1].toBool());
        QDir().mkpath(".deps/prototype/quality-ui");QVERIFY(dialog->grab().save(".deps/prototype/quality-ui/dialog.png"));
        dialog->reject();editor.activateWindow();QVERIFY(QTest::qWaitForWindowActive(&editor));
        QTest::keyClick(&editor,Qt::Key_Z,Qt::ControlModifier);QCOMPARE(editor.project(),original);
        QTest::keyClick(&editor,Qt::Key_Y,Qt::ControlModifier);QCOMPARE(editor.project(),edited);
        editor.openProject(path);editor.findChild<QPushButton*>("openExport")->click();
        QCOMPARE(codec->currentData().toString(),QString("h264_nvenc"));QCOMPARE(quality->currentIndex(),2);
        codec->setCurrentIndex(codec->findData("libx264"));QCOMPARE(quality->currentIndex(),1);dialog->reject();
        Editor fresh;auto* freshCodec=fresh.findChild<QComboBox*>("exportCodec");auto* freshQuality=fresh.findChild<QComboBox*>("exportQuality");
        QCOMPARE(freshCodec->currentData().toString(),QString("libx264"));QCOMPARE(freshQuality->currentIndex(),0);
        freshCodec->setCurrentIndex(freshCodec->findData("h264_nvenc"));QCOMPARE(freshQuality->currentIndex(),0);
    }
    void exportFormatChoices(){
        Editor editor;editor.setWindowFlag(Qt::WindowStaysOnTopHint);editor.openProject(".deps/prototype/test-project.json");editor.show();editor.activateWindow();QVERIFY(QTest::qWaitForWindowActive(&editor));
        QTRY_VERIFY_WITH_TIMEOUT(!editor.findChild<VideoSurface*>()->updating(),15000);
        editor.findChild<QPushButton*>("openExport")->click();
        auto* dialog=editor.findChild<QDialog*>("exportDialog");auto* format=editor.findChild<QComboBox*>("exportFormat");
        auto* codec=editor.findChild<QComboBox*>("exportCodec");auto* quality=editor.findChild<QComboBox*>("exportQuality");
        auto* path=editor.findChild<QLineEdit*>("exportPath");auto* start=editor.findChild<QPushButton*>("startExport");
        QVERIFY(dialog&&format&&codec&&quality&&path&&start);dialog->raise();dialog->activateWindow();QVERIFY(QTest::qWaitForWindowActive(dialog));
        QCOMPARE(format->currentData().toString(),QString("mkv"));QCOMPARE(codec->currentData().toString(),QString("libx264"));QCOMPARE(quality->currentIndex(),0);
        QCOMPARE(start->text(),QString("开始导出"));const auto project=editor.project();const auto title=editor.windowTitle();const auto builds=editor.graphBuildCount();
        auto choose=[&](bool mp4){
            const auto center=format->rect().center();auto* hit=QApplication::widgetAt(format->mapToGlobal(center));
            QVERIFY2(hit&&(hit==format||format->isAncestorOf(hit)),"Export format must be reachable on the real desktop");
            QTest::mouseClick(dialog->windowHandle(),Qt::LeftButton,Qt::NoModifier,format->mapTo(dialog,center));
            auto* view=format->view();QTRY_VERIFY(view->isVisible());
            const auto row=format->model()->index(format->findData(mp4?"mp4":"mkv"),0);const auto item=view->visualRect(row).center();
            const auto global=view->viewport()->mapToGlobal(item);auto* popup=view->window();QVERIFY(popup->windowHandle());
            auto* itemHit=QApplication::widgetAt(global);QVERIFY(itemHit&&(itemHit==view->viewport()||view->isAncestorOf(itemHit)));
            // Qt suppresses releases immediately after opening a combo popup.
            QTest::qWait(QApplication::doubleClickInterval()+1);
            QTest::mouseMove(popup->windowHandle(),popup->mapFromGlobal(global));
            QTest::mouseClick(popup->windowHandle(),Qt::LeftButton,Qt::NoModifier,popup->mapFromGlobal(global));QTRY_VERIFY(!view->isVisible());
            QCOMPARE(format->currentData().toString(),mp4?QString("mp4"):QString("mkv"));
        };
        qInfo("format-path-checks");QTemporaryDir dir;QVERIFY(dir.isValid());const auto base=dir.filePath("movie");path->setText(base);quality->setCurrentIndex(1);choose(true);
        QCOMPARE(path->text(),base+".mp4");QCOMPARE(quality->currentIndex(),1);QCOMPARE(codec->currentData().toString(),QString("libx264"));
        auto* codecModel=qobject_cast<QStandardItemModel*>(codec->model());auto* formatModel=qobject_cast<QStandardItemModel*>(format->model());QVERIFY(codecModel&&formatModel);
        QVERIFY(!codecModel->item(codec->findData("av1_nvenc"))->isEnabled());QVERIFY(codec->toolTip().contains("MP4 暂仅支持 H.264"));
        codec->setCurrentIndex(codec->findData("h264_nvenc"));quality->setCurrentIndex(2);choose(false);QCOMPARE(path->text(),base+".mkv");QCOMPARE(quality->currentIndex(),2);
        codec->setCurrentIndex(codec->findData("libx264"));QCOMPARE(quality->currentIndex(),1);path->setText(base+".MKV");choose(true);QCOMPARE(path->text(),base+".mp4");
        path->setText(base+".avi");QMetaObject::invokeMethod(path,"editingFinished");start->click();QVERIFY(!editor.findChild<Export*>()->running());QCOMPARE(path->text(),base+".avi");QVERIFY(!path->toolTip().isEmpty());QVERIFY(!QFileInfo::exists(base+".avi"));
        path->setText(base+".mp4");
        qInfo("format-save-dialog-checks");
        // Exercise the application's save-dialog filter through its actual browse button.
        const bool nativeWasDisabled=QApplication::testAttribute(Qt::AA_DontUseNativeDialogs);QApplication::setAttribute(Qt::AA_DontUseNativeDialogs,true);
        auto restoreNative=qScopeGuard([&]{QApplication::setAttribute(Qt::AA_DontUseNativeDialogs,nativeWasDisabled);});
        for(bool mp4:{true,false}){
            if(!mp4)choose(false);QStringList filters;bool observed=false;QTimer poll;poll.setInterval(30);
            connect(&poll,&QTimer::timeout,dialog,[&]{if(auto* save=qobject_cast<QFileDialog*>(QApplication::activeModalWidget())){filters=save->nameFilters();observed=true;save->reject();}});
            QTimer timeout;timeout.setSingleShot(true);connect(&timeout,&QTimer::timeout,dialog,[&]{if(auto* modal=qobject_cast<QDialog*>(QApplication::activeModalWidget()))modal->reject();});
            poll.start();timeout.start(5000);editor.findChild<QPushButton*>("exportBrowse")->click();poll.stop();timeout.stop();QVERIFY(observed);QCOMPARE(filters,QStringList{mp4?QString("MP4 (*.mp4)"):QString("Matroska (*.mkv)")});
        }
        codec->setCurrentIndex(codec->findData("av1_nvenc"));QVERIFY(!formatModel->item(format->findData("mp4"))->isEnabled());QVERIFY(format->toolTip().contains("MP4 暂仅支持 H.264"));QCOMPARE(format->currentData().toString(),QString("mkv"));
        codec->setCurrentIndex(codec->findData("libx264"));QVERIFY(formatModel->item(format->findData("mp4"))->isEnabled());choose(true);QCOMPARE(quality->currentIndex(),1);
        qInfo("format-screenshot-and-state-checks");QDir().mkpath(".deps/prototype/mp4-ui");QVERIFY(dialog->grab().save(".deps/prototype/mp4-ui/dialog.png"));
        QCOMPARE(editor.project(),project);QCOMPARE(editor.windowTitle(),title);QCOMPARE(editor.graphBuildCount(),builds);
        Editor fresh;QCOMPARE(fresh.findChild<QComboBox*>("exportFormat")->currentData().toString(),QString("mkv"));
        dialog->reject();
    }
    void controlsKeepPicture_data(){QTest::addColumn<QString>("file");QTest::newRow("synthetic")<<"test-project.json";QTest::newRow("real")<<"real-project.json";}
    void controlsKeepPicture(){QFETCH(QString,file);const auto path=QDir::current().filePath(".deps/prototype/"+file);if(!QFileInfo::exists(path))QSKIP("没有真实样本。");
        const auto fixture=Project::load(path);
        for(const auto& asset:fixture.assets)QVERIFY2(QFileInfo(asset.path).isFile(),qPrintable("测试素材不存在："+asset.path));
        Editor editor;auto* surface=editor.findChild<VideoSurface*>();QVERIFY(surface);
        // Subscribe before loading/showing: the exposure wait can present the only paused frame.
        QSignalSpy painted(surface,&VideoSurface::presented);QVERIFY(painted.isValid());
        editor.openProject(path);QCOMPARE(editor.project().clips,fixture.clips);
        editor.show();QVERIFY(QTest::qWaitForWindowExposed(&editor));
        QTRY_VERIFY_WITH_TIMEOUT(!painted.empty()&&painted.last()[1].toBool(),15000);
        auto* timeline=editor.findChild<Timeline*>();auto* play=editor.findChild<QPushButton*>("playPause");QVERIFY(timeline&&play);
        // Select a real audio clip, so the no-change focus-out commits below
        // exercise both enabled gain controls instead of an absent selection.
        QTest::mouseClick(timeline->viewport(),Qt::LeftButton,Qt::NoModifier,timeline->framePoint(100,1));
        for(bool playing:{false,true}){emit timeline->seek(30);QTest::qWait(1000);if(playing){play->click();QTest::qWait(1000);}const auto builds=editor.graphBuildCount();painted.clear();
            editor.findChild<QToolButton*>("track0锁")->click();editor.findChild<QToolButton*>("track0锁")->click();
            emit timeline->rangePicked(30,60);
            timeline->clearSelection();
            auto* tabs=editor.findChild<QTabWidget*>("assetTabs");tabs->setCurrentIndex(1);tabs->setCurrentIndex(0);
            for(auto* spin:editor.findChildren<QDoubleSpinBox*>())if(spin->isEnabled())QMetaObject::invokeMethod(spin,"editingFinished",Qt::DirectConnection);
            auto* codec=editor.findChild<QComboBox*>("exportCodec");auto* quality=editor.findChild<QComboBox*>("exportQuality");QVERIFY(codec&&quality);
            const auto beforeQuality=editor.project();const auto beforeTitle=editor.windowTitle();
            for(const auto& name:{QString("h264_nvenc"),QString("av1_nvenc"),QString("libx264")}) {
                const int row=codec->findData(name);QVERIFY(row>=0);codec->setCurrentIndex(row);
                if(name!="av1_nvenc"){for(int choice:{1,2,0})quality->setCurrentIndex(choice);auto* format=editor.findChild<QComboBox*>("exportFormat");format->setCurrentIndex(1);format->setCurrentIndex(0);}
            }
            QCOMPARE(editor.project(),beforeQuality);QCOMPARE(editor.windowTitle(),beforeTitle);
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
        const auto clips=editor.project().clips;editor.findChild<QPushButton*>("insertAudio")->click();QCOMPARE(editor.project().clips.size(),clips.size()+1);const auto c=editor.project().clips.back();QVERIFY(!p.hasTrack(c.track));QCOMPARE(editor.project().trackOrder.size(),p.trackOrder.size()+1);QCOMPARE(editor.findChild<QComboBox*>("audioTarget")->currentData().toInt(),int(c.track));QCOMPARE(c.start.value,30);QCOMPARE(c.stream,p.assets.front().audioIndex());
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
