#pragma once
// Part of MixedTimeline's Windows-only test executable. Count FFmpeg's own
// probe messages in a process separate from all response-time measurements.
void startScopeLog()
{
    // The first avformat service initializes FFmpeg's log level.
    Mlt::Profile profile;
    Mlt::Filter filter(profile,"avcolor_space");
    require(filter.is_valid(), "Cannot initialize avformat for the scope test");
    av_log_set_callback(openLog);
    av_log_set_level(AV_LOG_DEBUG);
}

int scopeExportWorker(const QStringList& args, const QString& evidence)
{
    require(args.size() >= 8 && args[7] == "--managed-worker"
            && !qEnvironmentVariableIsEmpty("FRAMERAI_TEST_JOB_ID")
            && !QFileInfo::exists(evidence), "Invalid scope worker");
    startScopeLog();
    beginOpenCounts();
    const int rc = renderProject(args);
    const QJsonObject report{{"fileOpens",finishOpenCounts()}, {"rc",rc},
        {"reader",moduleFile(L"mltavformat.dll")}, {"processContext",exportProcessContext()}};
    writeFile(evidence,QJsonDocument(report).toJson());
    return rc;
}

void checkStreamScope(const QDir& dir, QJsonObject& report)
{
    startScopeLog();
    report["processContext"] = exportProcessContext();
    report["disabled"] = qgetenv("LOCALCUT_PROGRAM_STREAMS") == "0";
    const auto path = dir.filePath("splice-a/project.json");
    const auto project = Project::load(path);
    require(project.length().value == 63 && project.clips.size() == 4, "Expected trim project A");

    auto open = [&](Editor& editor) {
        editor.showMaximized();
        require(QTest::qWaitForWindowExposed(&editor,10000), "Scope editor is not exposed");
        editor.openProject(path);
        auto* surface = editor.findChild<VideoSurface*>();
        require(surface, "Missing preview surface");
        waitForPicture(*surface,0);
        require(frameCode(surface->frameImage()) == 137, "Unexpected first segment");
        return surface;
    };
    auto close = [](Editor& editor) {
        editor.close();
        until([&]{ return !editor.isVisible(); }, "release scope editor");
    };
    auto capture = [&](Editor& editor, QString name, int frame) {
        const auto output = dir.filePath(name+".png");
        QSignalSpy done(&editor,&Editor::frameCaptured);
        beginOpenCounts();
        editor.captureCurrentFrame(output);
        until([&]{ return !done.empty(); }, "scope screenshot");
        const auto counts = finishOpenCounts();
        const auto event = done.takeFirst();
        require(event[1].toString().isEmpty() && QFileInfo(event[0].toString()) == QFileInfo(output)
                && event[3].toInt() == frame, "Incorrect source/program capture target");
        const QImage png(output);
        require(png.size() == QSize(1920,1080) && png.colorSpace() == bt709ImageColorSpace()
                && frameCode(png) == 267, "Wrong full-size capture");
        report[name+"Capture"] = counts;
    };

    for (bool compatibility : {false,true}) {
        if (compatibility) qputenv("LOCALCUT_SOURCE_SINGLE_PRODUCER","0");
        else qunsetenv("LOCALCUT_SOURCE_SINGLE_PRODUCER");
        require(singleSourcePreviewEnabled() != compatibility,"Wrong source mode");
        Editor editor;
        auto* surface = open(editor);
        seek(editor,*surface,24);
        if (!compatibility) capture(editor,"program",24);
        auto* bin = control<QListWidget>(editor,"videoAssets");
        auto* item = bin->item(1);
        require(item && QFileInfo(editor.project().asset(QUuid(item->data(Qt::UserRole).toString())).path)
                .fileName() == "right.mp4", "Wrong selected source");
        bin->setCurrentItem(item);
        const QString key = compatibility ? "compat" : "source";
        beginOpenCounts();
        control<QPushButton>(editor,"sourceMonitor")->click();
        waitForPicture(*surface,0);
        require(frameCode(surface->frameImage()) == 256, "Wrong source monitor image");
        report[key] = finishOpenCounts();
        for (int frame=1; frame<=11; ++frame) {
            control<QPushButton>(editor,"nextFrame")->click();
            waitForPicture(*surface,frame);
        }
        if (!compatibility) capture(editor,"source",11);
        auto* audio = control<QComboBox>(editor,"sourceAudio");
        require(audio->currentData().toInt()==1 && audio->findData(-1)>=0, "Wrong source stream");
        const auto prior = editor.previewRequestVersion();
        QSignalSpy painted(surface,&VideoSurface::framePresented);
        beginOpenCounts();
        audio->setCurrentIndex(audio->findData(-1));
        until([&]{return !painted.empty() && painted.last()[1].toULongLong()==editor.previewRequestVersion()
                        && editor.previewRequestVersion()>prior && !surface->updating();}, "mute source");
        require(frameCode(surface->frameImage()) == 267, "Muted source moved");
        report[key+"Muted"] = finishOpenCounts();
        close(editor);
    }
    qunsetenv("LOCALCUT_SOURCE_SINGLE_PRODUCER");

    // Start each trial with the second segment still unopened. Use the same
    // cross-cut playback window after a fresh build and a level-only edit.
    for (bool gain : {false,true}) {
        Editor editor;
        auto* surface = open(editor);
        if (gain) {
            auto* target = control<QComboBox>(editor,"targetTrack");
            target->setCurrentIndex(target->findData(int(Track::Original)));
            auto* level = control<QDoubleSpinBox>(editor,"trackGain");
            const auto prior = editor.previewRequestVersion();
            level->setValue(-6);
            level->editingFinished();
            require(editor.previewRequestVersion()>prior && editor.project().tracks[1].gain<0.51
                    && editor.project().tracks[1].gain>0.49,"Track gain was not updated");
            waitForPicture(*surface,0);
        }
        const char* key = gain ? "gain" : "program";
        const auto evidence = captureSpliceMonitor(editor,*surface,dir,"splice-a",{key,23,28},0,nullptr,true);
        require(evidence["firstVideoFrame"].toInt()==23 && evidence["firstSample"].toInt()==23*1600
                && evidence["contiguous"].toBool() && evidence["samples"].toInt()==8000
                && evidence["deviceRequests"].toObject()["underflowSamples"].toInt()==0,
                "Bad cross-cut playback after graph update");
        report[key] = evidence["fileOpens"];
        if (gain) {
            // Drop the synthetic edit without a modal save prompt. The
            // export below must still use the original unity-gain project.
            editor.openProject(path);
            waitForPicture(*surface,0);
        }
        close(editor);
    }

    // The export runs in its own copy of this executable. Bind that worker
    // to the same reader as the parent and record the module it actually used.
    const auto evidence = dir.absoluteFilePath("scope-worker.json");
    qputenv("FRAMERAI_SCOPE_EXPORT",evidence.toUtf8());
    auto cleanup = qScopeGuard([]{ qunsetenv("FRAMERAI_SCOPE_EXPORT"); });
    Export exporter;
    QSignalSpy finished(&exporter,&Export::done);
    const auto target = dir.absoluteFilePath("range.mp4");
    exporter.start(project,target,{{20},{32}},"libx264",{},{},{},ExportContainer::Mp4);
    until([&]{return !finished.empty();},"scope interval export",120000);
    require(finished.first()[1].toString().isEmpty() && QFileInfo(target).size()>0
            && QFileInfo(evidence).size()>0, "Scope export failed: "+finished.first()[1].toString());
}
