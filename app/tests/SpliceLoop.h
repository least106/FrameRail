#pragma once
// Included inside MixedTimeline's test namespace to share the SDL observers,
// per-frame image checks and program fixtures. Only app.exec() dispatches events.
void runSpliceLoop(const QDir& dir, QJsonObject& report)
{
    QFile plan(dir.filePath("monitor-loops.txt"));
    require(plan.open(QIODevice::ReadOnly), "Missing loop count");
    const int rounds = plan.readAll().trimmed().toInt();
    require(rounds >= 1 && rounds <= 400, "Wrong loop count");
    const bool replay = dir.exists("monitor-theme-replay.txt");
    const bool compareColors = dir.exists("monitor-color-modes.txt");
    const HWND observer = replay ? themeObserver() : nullptr;
    require(!replay || (observer && GetWindowThreadProcessId(observer,nullptr)==GetCurrentThreadId()),
            "No Qt theme observer on test thread");
    QFile results(dir.filePath("loop.jsonl"));
    require(results.open(QIODevice::WriteOnly | QIODevice::NewOnly), "Cannot create loop evidence");

    enum class Phase { Open, Pausing, Ready, Rolling, Closing };
    Phase phase = Phase::Open;
    int project = 0, index = 0, cut = 24;
    const auto name = [&] { return project ? QStringLiteral("splice-b") : QStringLiteral("splice-a"); };
    // Leave room after the checked interval to observe continued sound during a stall.
    constexpr int window = 32;
    constexpr int limit = window * samplesPerFrame;
    const auto start = [&] { return cut-12; };
    Editor editor;
    auto* surface = editor.findChild<VideoSurface*>();
    auto* timeline = editor.findChild<Timeline*>();
    auto* button = control<QPushButton>(editor,"playPause");
    auto* mode = control<QComboBox>(editor,"monitorColorMode");
    using Mode = VideoSurface::DisplayMode;
    constexpr std::array modes{Mode::Original,Mode::MatchPng,Mode::Split};
    require(surface && timeline, "Missing loop controls");
    quint64 pause = 0, play = 0, seenVersion = 0, seenSerial = 0;
    int seen = -1;
    qint64 seenNs = 0, atPause = 0, seekNs = 0, playNs = 0, audioEnd = 0;
    std::unique_ptr<PlaybackTrace> trace;
    std::vector<FrameStamp> taken, drawn, published;
    std::vector<MotionPaint> paints;
    taken.reserve(80); drawn.reserve(80); paints.reserve(80);
    QTimer steps;
    // The connection context dies before any captured data.
    QObject context;
    QObject::connect(&editor,&Editor::frameTaken,&context,[&](int pos,quint64 v,quint64 serial){
        if (trace) taken.push_back({pos,v,serial,previewClockNs()});
    });
    QObject::connect(surface,&VideoSurface::framePresented,&context,[&](int pos,quint64 v,quint64 serial){
        const auto time = previewClockNs();
        if (seenVersion != v) {
            seenNs=time;
            std::lock_guard lock(device.lock);
            atPause=deliveries.samples;
        }
        seenVersion=v; seen=pos; seenSerial=serial;
        // Expose may redraw the identical paused still before the first play image.
        if (trace && drawn.empty() && v==pause && serial==paints.front().serial && pos==start()) return;
        if (trace && (drawn.empty() || drawn.back().serial!=serial)) {
            drawn.push_back({pos,v,serial,time});
            if (pos >= start() && pos < start()+window)
                paints.push_back({pos,qint64(v),serial,surface->frameImage()});
        }
    });
    auto seekBack = [&] {
        seekNs=previewClockNs();
        timeline->seek(start());
        pause=editor.previewRequestVersion();
        phase=Phase::Pausing;
    };
    QJsonObject row;
    QJsonArray notifications;
    qint64 burstStart=0;
    // Reproduce the observed spacing on our own GUI thread. Neither broadcast
    // messages nor modify Windows settings. Keep replay out of timing samples.
    auto replayTheme = [&](qint64 now) {
        if (seenVersion!=play || seen<cut-9) return;
        if (!burstStart) burstStart=now;
        const auto elapsed=(now-burstStart)/1000000;
        const int step=int(notifications.size());
        constexpr std::array spacing{0,108,177,229,270,306};
        UINT msg=0;
        switch (index%3) {
        case 0:
            if (step<int(spacing.size()) && elapsed>=spacing[step])
                msg=step ? WM_SETTINGCHANGE : WM_DWMCOLORIZATIONCOLORCHANGED;
            break;
        case 1:
            if (step<17 && elapsed>=step*40) msg=WM_DWMCOLORIZATIONCOLORCHANGED;
            break;
        case 2:
            if (!step) msg=WM_DWMCOLORIZATIONCOLORCHANGED;
            else if (step==1 && elapsed>=40) msg=project ? WM_SYSCOLORCHANGE : WM_THEMECHANGED;
            break;
        }
        if (msg) {
            const auto begin=previewClockNs();
            SendMessageW(observer,msg,0,msg==WM_SETTINGCHANGE ? reinterpret_cast<LPARAM>(L"ImmersiveColorSet") : 0);
            notifications.append(QJsonArray{int(msg),begin,previewClockNs()});
        }
    };
    auto finishWindow = [&] {
        trace->finish();
        published=editor.endPublicationTrace();
        const auto stopped=previewClockNs();
        RequestCapture audio;
        int pulled = 0;
        {
            std::lock_guard lock(device.lock);
            requests.armed=device.armed=false;
            audio=std::move(requests);
            pulled=device.samples;
            require(device.first==audio.first && device.continuous && pulled>=limit &&
                    audio.samples>=limit && std::equal(device.pcm.begin(),
                    device.pcm.begin()+2*limit,audio.pcm.begin()), "Discontinuous media pull");
        }
        const auto id = QStringLiteral("%1/round-%2.s16le").arg(name()).arg(index);
        QJsonArray reads;
        for (int i=0;i<audio.stageCount;++i)
            reads.append(QJsonArray{audio.startStages[i].ns,audio.startStages[i].position});
        row["reads"]=reads;
        row["audio"]=QJsonObject{{"first",audio.first},{"count",audio.samples},{"pulled",pulled},
            {"valid",audio.valid && audio.aligned},{"firstNs",audio.firstDeliveryNs},{"maxGapNs",audio.maxPullGap},
            {"startup",audio.startupSamples},{"underflow",audio.underflowSamples},
            {"beyondLimit",audio.afterSamples},{"path",id}};
        row["endNs"]=stopped;
        if (replay) row["notifications"]=notifications;
        notifications={};
        burstStart=0;
        row["ui"]=trace->json();
        trace.reset();
        row["published"]=frameStamps(published);
        row["taken"]=frameStamps(taken);
        row["drawn"]=frameStamps(drawn);
        // Freeze capture before initiating the next transport request.
        seekBack();
        writeFile(dir.filePath(id),QByteArrayView(reinterpret_cast<const char*>(audio.pcm.data()),
                                                  qsizetype(audio.samples)*2*sizeof(int16_t)));
    };

    QElapsedTimer deadline;
    deadline.start();
    QString failure;
    QObject::connect(&steps,&QTimer::timeout,&context,[&] {
        try {
            const auto now=previewClockNs();
            require(deadline.elapsed()<15000,"Program loop made no progress");
            switch (phase) {
            case Phase::Open:
                if (editor.windowHandle()->isExposed() && seenVersion==editor.previewRequestVersion() && seen==0)
                    seekBack();
                break;
            case Phase::Pausing:
                if (seenVersion!=pause || seen!=start() || surface->updating()) break;
                if (!row.isEmpty()) {
                    // Hash/archive after pausing, outside both monitored playback clocks.
                    row["paints"]=paintedPixels(paints);
                    row["nextPausedNs"]=seenNs;
                    row["nextPause"]=qint64(pause);
                    row["nextFrame"]=seen;
                    const auto data=QJsonDocument(row).toJson(QJsonDocument::Compact)+'\n';
                    require(results.write(data)==data.size() && results.flush(),"Cannot write loop evidence");
                    row={};
                    paints.clear(); taken.clear(); drawn.clear();
                    ++index;
                }
                if (compareColors && index<rounds) {
                    const auto next = modes[index % modes.size()];
                    mode->setCurrentIndex(mode->findData(int(next)));
                    require(mode->currentData().toInt()==int(next) && editor.previewRequestVersion()==pause,
                            "Wrong display mode or transport changed");
                }
                phase=Phase::Ready;
                break;
            case Phase::Ready: {
                if (now-seenNs<60000000) break;
                {
                    std::lock_guard lock(device.lock);
                    require(atPause==deliveries.samples, "Old sound after pause");
                }
                if (index==rounds) {
                    if (project==1) {
                        phase=Phase::Closing;
                        if (replay) SendMessageW(observer,WM_DWMCOLORIZATIONCOLORCHANGED,0,0);
                        editor.close();
                    } else {
                        project=1; cut=31; index=0;
                        phase=Phase::Open;
                        editor.openProject(dir.filePath(name()+"/project.json"));
                    }
                    break;
                }
                require(editor.previewRequestVersion()==pause && seenVersion==pause && seen==start(),
                        "Unexpected paused version");
                paints.push_back({seen,qint64(pause),seenSerial,surface->frameImage()});
                row={{"project",name()},{"round",index},{"startFrame",start()},{"endFrame",start()+window},
                     {"name","loop"},{"pausedVersion",qint64(pause)},{"seekNs",seekNs},{"pausedNs",seenNs}};
                if (compareColors) row["displayMode"]=mode->currentData().toInt();
                RequestCapture next;
                next.pcm.resize(2*wantedSamples);
                {
                    std::lock_guard lock(device.lock);
                    requests=std::move(next);
                    device.samples=device.callbacks=0;
                    device.first=-1; device.limit=wantedSamples; device.continuous=true;
                    device.armed=requests.armed=true;
                }
                audioEnd=0;
                trace=std::make_unique<PlaybackTrace>();
                trace->begin();
                editor.beginPublicationTrace();
                playNs=previewClockNs();
                button->click();
                play=editor.previewRequestVersion();
                require(play>pause,"Failed to restart");
                row["playVersion"]=qint64(play);
                row["playNs"]=playNs;
                phase=Phase::Rolling;
                break;
            }
            case Phase::Rolling: {
                if (replay) replayTheme(now);
                {
                    std::lock_guard lock(device.lock);
                    require(requests.valid,"Invalid SDL format or sample offset");
                    if (requests.samples<limit || device.samples<limit) break;
                }
                if (!audioEnd) audioEnd=now;
                if (!(seenVersion==play && seen>=start()+window-1) && now-audioEnd<100000000) break;
                finishWindow();
                deadline.restart();
                break;
            }
            case Phase::Closing:
                if (!editor.isVisible()) QCoreApplication::quit();
                break;
            }
        } catch(const std::exception& e) {
            failure=QString::fromUtf8(e.what());
            QCoreApplication::exit(1);
        }
    });
    auto disarm=qScopeGuard([]{
        std::lock_guard lock(device.lock);
        requests.armed=device.armed=false;
    });
    QApplication::setQuitOnLastWindowClosed(false);
    editor.showMaximized();
    editor.openProject(dir.filePath(name()+"/project.json"));
    steps.setTimerType(Qt::PreciseTimer);
    steps.start(8);
    const int rc=QApplication::exec();
    require(!rc && phase==Phase::Closing && !editor.isVisible(),
            failure.isEmpty() ? QStringLiteral("Unexpected main loop exit") : failure);
    report["roundsPerProject"]=rounds;
}
