#ifndef NOMINMAX
#define NOMINMAX
#endif
#include "PcmPacketTrace.h"
#include "engine/ExportTrace.h"
#include "engine/Preview.h"
#include "media/Probe.h"
#include "ui/Editor.h"
#include <QtTest>
#include <QCryptographicHash>
#include <QDir>
#include <QFile>
#include <QJsonDocument>
#include <QProcess>
#include <QSaveFile>
#include <QScopeGuard>
#include <QScrollBar>
#include <windows.h>
extern "C" {
#include <libavutil/log.h>
#include <libavformat/avformat.h>
}
#include <atomic>
#include <cstring>
#include <algorithm>
#include <array>
#include <cmath>
#include <cstdio>
#include <cstdlib>
#include <limits>
#include <mutex>

using namespace cut;

namespace {
std::atomic_int fallbackEvents{0}, headerEvents{0};
// Active only in a separate editor diagnostic process during a ruler release.
std::atomic_int targetHeaderMs{-1}, nearTargetHeaders{0};
void fallbackLog(void* object, int level, const char* message, va_list args)
{
    if (std::strstr(message,"framerai_header fallback")) ++fallbackEvents;
    if (std::strstr(message,"framerai_header stream=")) {
        ++headerEvents;
        const int target = targetHeaderMs.load(std::memory_order_relaxed);
        if (target >= 0) {
            char line[160];
            va_list copy;
            va_copy(copy,args);
            std::vsnprintf(line,sizeof(line),message,copy);
            va_end(copy);
            if(const char* field = std::strstr(line,", pts=")) {
                const auto pts = std::strtoll(field+6,nullptr,10);
                if(pts>=target-250 && pts<=target+250) ++nearTargetHeaders;
            }
        }
    }
    if (level<=AV_LOG_WARNING) av_log_default_callback(object,level,message,args);
}
constexpr int middle = 14400, tail = 28770, targetSamples = 1600;
struct AudioPull {
    std::mutex mutex;
    bool armed = false;
    qint64 firstNs = 0, firstSample = -1;
    int length = 0;
    bool contiguous = true;
    std::array<int16_t, 2 * targetSamples> pcm{};
} pull;
}

// Called by the instrumented SDL device callback in both plugin sets. Ignore
// initial device underruns: capture only samples actually dequeued from MLT.
extern "C" __declspec(dllexport) void framerai_sdl_pull(int64_t sample, const int16_t *pcm, int count, int channels)
{
    const auto now = previewClockNs();
    std::lock_guard lock(pull.mutex);
    if (!pull.armed || pull.length == targetSamples) return;
    if (pull.length == 0) {
        pull.firstNs = now;
        pull.firstSample = sample;
    }
    if (channels != 2 || sample != pull.firstSample + pull.length) pull.contiguous = false;
    if (channels != 2) { pull.armed = false; return; }
    const int take = std::min(count, targetSamples - pull.length);
    std::copy_n(pcm, take * 2, pull.pcm.begin() + 2 * pull.length);
    pull.length += take;
}

namespace {
struct Report {
    QString path;
    QJsonObject data;
    QJsonArray rows;
    bool correct = true;
    void append(QJsonObject row) {
        if (row.contains("pcm") && !row["pcm"].toObject()["passed"].toBool()) correct = false;
        rows.append(row);
    }
    void save() const {
        QJsonObject doc = data;
        doc["measurements"] = rows;
        QSaveFile f(path);
        const auto bytes = QJsonDocument(doc).toJson();
        require(f.open(QIODevice::WriteOnly) && f.write(bytes) == bytes.size() && f.commit(), "Cannot save " + path);
    }
};

template<class F> void until(F predicate, const QString& purpose)
{
    QElapsedTimer timer;
    timer.start();
    while (!predicate()) {
        require(timer.elapsed() < 30000, "Timeout waiting for " + purpose);
        QCoreApplication::processEvents(QEventLoop::AllEvents, 2);
        QThread::msleep(1);
    }
}

double ms(qint64 begin, qint64 end) { return double(end-begin)/1e6; }

QString modulePath(const wchar_t* name)
{
    const auto module = GetModuleHandleW(name);
    wchar_t path[32768];
    require(module && GetModuleFileNameW(module, path, 32768), "Missing loaded test module");
    return QFileInfo(QString::fromWCharArray(path)).canonicalFilePath();
}

Asset probe(const QString& path)
{
    QProcess p;
    p.start(mediaTool("ffprobe"), {"-v","error","-show_format","-show_streams","-of","json",path});
    require(p.waitForFinished(30000) && p.exitStatus()==QProcess::NormalExit && !p.exitCode(),"Cannot probe " + path);
    auto asset = parseProbe(p.readAllStandardOutput(), path);
    require(asset.videoIndex() >= 0 && asset.audioIndex() >= 0 && asset.stream(asset.audioIndex()).sampleRate==44100,
            "Unexpected preview fixture");
    return asset;
}

struct SampleGap {
    qint64 first, end;
    SampleGap atRate(int rate) const {
        auto ceilSample = [rate](qint64 native) { return (native * rate + 44099) / 44100; };
        return {ceilSample(first), ceilSample(end)};
    }
};

SampleGap referenceGap(const QString& directory)
{
    QFile file(QDir(directory).filePath("reference.json"));
    require(file.open(QIODevice::ReadOnly), "Missing sparse reference manifest");
    const auto manifest = QJsonDocument::fromJson(file.readAll()).object();
    SampleGap gap{manifest["prefixSamples"].toInteger(), manifest["suffixFirstSample"].toInteger()};
    require(manifest["keptTail"].toBool() && gap.first > 0 && gap.end > gap.first
            && gap.end < manifest["decodedPacketEnd"].toInteger(), "Invalid sparse reference bounds");
    return gap;
}

QJsonObject comparePcm(const QString& refs, int frame, int rate, const std::vector<float>& actual, double limit,
                       const SampleGap* nativeGap = nullptr)
{
    const int count = rate / 30;
    const qint64 first = qint64(frame) * count;
    QFile file(QDir(refs).filePath(QString("reference-%1.f32").arg(rate)));
    require(file.open(QIODevice::ReadOnly) && actual.size()==size_t(2*count), "Missing PCM oracle");
    const int pre = int(std::min<qint64>(96,first));
    const int post = int(std::min<qint64>(96,file.size()/8-first-count));
    require(post >= 0 && file.seek((first-pre)*8), "PCM window outside reference");
    std::vector<float> reference(2*(pre+count+post));
    auto bytes = qint64(reference.size()*sizeof(float));
    require(file.read(reinterpret_cast<char*>(reference.data()),bytes)==bytes,"Truncated PCM oracle");
    if (nativeGap) {
        const auto gap = nativeGap->atRate(rate);
        for (int i = 0; i < pre + count + post; ++i) {
            const auto sample = first - pre + i;
            if (sample >= gap.first && sample < gap.end)
                reference[2*i] = reference[2*i+1] = 0;
        }
    }
    const float* ref = reference.data()+2*pre;
    double error=0, peak=0, best=std::numeric_limits<double>::max();
    int lag=0;
    for (int i=0; i<2*count; ++i) {
        require(std::isfinite(actual[i]) && std::isfinite(ref[i]),"Invalid PCM sample");
        error=std::max(error,std::abs(double(actual[i])-ref[i]));
        peak=std::max(peak,std::abs(double(ref[i])));
    }
    if (peak) {
        for (int off=-pre;off<=post;++off) {
            double sum=0;
            for (int i=0;i<2*count;++i) { const double v=double(actual[i])-ref[2*off+i]; sum+=v*v; }
            if (sum<best || (sum==best && std::abs(off)<std::abs(lag))) {best=sum;lag=off;}
        }
    }
    return {{"rate",rate},{"maxError",error},{"peak",peak},{"lag",peak?QJsonValue(lag):QJsonValue(QJsonValue::Null)},
            {"passed",peak ? lag==0 && error<limit : error==0}};
}

std::vector<float> readPcm(Graph& graph, int frame, int rate)
{
    require(graph.root->seek(frame)==0,"MLT audio seek failed");
    std::unique_ptr<Mlt::Frame> f(graph.root->get_frame());
    require(f && f->is_valid() && f->get_position()==frame,"Unexpected MLT frame");
    auto fmt=mlt_audio_f32le;
    int hz=rate, ch=2, n=rate/30;
    auto p=static_cast<const float*>(f->get_audio(fmt,hz,ch,n));
    require(p && hz==rate && ch==2 && n==rate/30 && fmt==mlt_audio_f32le,"Unexpected delivered format");
    return {p,p+2*n};
}

QString rgbFingerprint(const QImage& image)
{
    auto hash=QCryptographicHash(QCryptographicHash::Sha256);
    const auto rgb=image.convertToFormat(QImage::Format_RGB888);
    for (int y=0;y<rgb.height();++y)
        hash.addData(QByteArrayView(reinterpret_cast<const char*>(rgb.constScanLine(y)),rgb.width()*3));
    return QString::fromLatin1(hash.result().toHex());
}

void releaseToPlayback(Report& report,const Asset& asset,const QString& refs,const QString& fixture,int frame,
                       bool traceReader = false, bool sourceMonitor = false)
{
    const int initialFallbacks = fallbackEvents.load();
    Project project;
    project.assets.push_back(asset);
    project.insert(asset.id,{0},Track::Video,asset.audioIndex());
    auto projectPath=report.path+"."+fixture+"-"+QString::number(frame)+".project.json";
    require(!QFileInfo::exists(projectPath),"Existing project output");
    project.save(projectPath);

    Editor editor;
    auto* timeline=editor.findChild<Timeline*>();
    auto* monitor=editor.findChild<VideoSurface*>();
    auto* play=editor.findChild<QPushButton*>("playPause");
    require(timeline && monitor && play,"Missing editor transport");
    int lastPaint=-1, lastSeek=-1, seekCount=0, firstRolling=-1;
    QImage firstRollingImage;
    quint64 paintedVersion=0, playing=0;
    qint64 paintedNs=0, rollingNs=0;
    QObject::connect(timeline,&Timeline::seek,&editor,[&](int at){lastSeek=at;++seekCount;});
    QObject::connect(monitor,&VideoSurface::framePresented,&editor,[&](int at,quint64 version,quint64){
        lastPaint=at;paintedVersion=version;paintedNs=previewClockNs();
        if (playing && playing==version && at>=frame && !rollingNs) {
            rollingNs=paintedNs;firstRolling=at;firstRollingImage=monitor->frameImage();
        }
    });
    editor.show();
    require(QTest::qWaitForWindowExposed(&editor,10000),"RDP preview editor not exposed");
    editor.openProject(projectPath);
    until([&]{return lastPaint==0 && paintedVersion==editor.previewRequestVersion();},"first paint");
    auto* scroll=timeline->horizontalScrollBar();
    scroll->setValue(scroll->value()+timeline->framePoint(frame,0).x()-timeline->viewport()->width()/2);
    auto point=[&](int f){
        const int x=timeline->framePoint(f,0).x();
        require(x>125 && x<timeline->viewport()->width()-20,"Target outside ruler");
        return QPoint(x,8);
    };
    QPushButton* sourceStep=nullptr;
    if (sourceMonitor) {
        auto* list=editor.findChild<QListWidget*>("videoAssets");
        auto* source=editor.findChild<QPushButton*>("sourceMonitor");
        require(list && source && frame==7, "Missing source-monitor transport");
        list->setCurrentRow(0);
        source->click();
        until([&]{return lastPaint==0 && paintedVersion==editor.previewRequestVersion();},"source head");
        sourceStep=editor.findChild<QPushButton*>("nextFrame");
        require(sourceStep,"Missing source frame step");
        for(int i=0;i<frame-1;++i) sourceStep->click();
        until([&]{return lastPaint==frame-1 && paintedVersion==editor.previewRequestVersion();},"previous source frame");
    } else {
        QTest::mousePress(timeline->viewport(),Qt::LeftButton,Qt::NoModifier,point(frame-8),0);
        QTest::mouseMove(timeline->viewport(),point(frame-2),0);
    }
    const int initialHeaders = headerEvents.load();
    if(traceReader) {
        nearTargetHeaders=0;
        targetHeaderMs=frame*1000/30;
    }
    auto stopTrace=qScopeGuard([]{targetHeaderMs=-1;});
    const auto released=previewClockNs();
    if (sourceMonitor) {
        sourceStep->click();
    } else {
        QTest::mouseRelease(timeline->viewport(),Qt::LeftButton,Qt::NoModifier,point(frame),0);
        require(lastSeek==frame && seekCount>=2,"Ruler did not request endpoint");
    }
    const auto paused=editor.previewRequestVersion();
    until([&]{return lastPaint==frame && paintedVersion==paused && paintedNs>=released;},"release target paint");
    const auto pausedPaint=paintedNs;
    const auto pausedImage=monitor->frameImage();
    {
        std::lock_guard lock(pull.mutex);
        pull.armed=true;pull.length=0;pull.firstNs=0;pull.firstSample=-1;pull.contiguous=true;
    }
    auto disarm=qScopeGuard([]{std::lock_guard lock(pull.mutex);pull.armed=false;});
    const auto resumed=previewClockNs();
    QTest::mouseClick(play,Qt::LeftButton,Qt::NoModifier,{},0);
    playing=editor.previewRequestVersion();
    until([&]{std::lock_guard lock(pull.mutex);return rollingNs && pull.length==targetSamples;},"SDL pull and playback paint");
    std::vector<float> actual;
    qint64 audioNs, firstSample;
    {
        std::lock_guard lock(pull.mutex);
        require(pull.contiguous,"Discontinuous device callback");
        audioNs=pull.firstNs;firstSample=pull.firstSample;
        pull.armed=false;
        for (auto n:pull.pcm) actual.push_back(float(n)/32768.f);
    }
    require(firstSample==qint64(frame)*targetSamples && audioNs>=resumed,"SDL played a stale frame");
    QTest::mouseClick(play,Qt::LeftButton,Qt::NoModifier,{},0);
    QJsonObject row{{"case","release"},{"fixture",fixture},{"frame",frame},{"firstSample",firstSample},
        {"monitor",sourceMonitor?"source":"program"},{"pausedVersion",qint64(paused)},{"playingVersion",qint64(playing)},{"rollingFrame",firstRolling},
        {"releasePaintMs",ms(released,pausedPaint)},{"releasePlayMs",ms(released,resumed)},
        {"releaseAudioMs",ms(released,audioNs)},{"playAudioMs",ms(resumed,audioNs)},
        {"releaseRollingPaintMs",ms(released,rollingNs)},{"image",rgbFingerprint(pausedImage)},
        {"rollingImage",rgbFingerprint(firstRollingImage)},
        {"pcm",comparePcm(refs,frame,48000,actual,.001)}};
    if(traceReader) {
        const int headers=headerEvents.load()-initialHeaders, fallbacks=fallbackEvents.load()-initialFallbacks;
        const int targetHits=nearTargetHeaders.load();
        row["headersAfterRelease"]=headers;
        row["headersNearTarget"]=targetHits;
        row["fallbacks"]=fallbacks;
        report.correct &= fallbacks==0 && (report.data["arm"]=="candidate" ? targetHits>0 : headers==0);
    }
    report.append(row);
    report.save();
    editor.close();
}

std::unique_ptr<Graph> sourceGraph(const Asset& asset,bool trace)
{
    auto graph=sourcePreviewGraph(asset,asset.audioIndex(),true);
    require(graph->audioReaders.size()==1,"Expected selected source audio");
    if(trace) graph->audioReaders.front()->set("fdebug","ts");
    return graph;
}

enum class SparseReader { Daily, SimpleBlock, BlockGroup };

// For the unlaced fixture one demuxed packet equals one block. A full native
// sweep must visit at least the last audio packet; the SWR lookahead may reach EOF.
std::pair<int,int> expectedSimpleBlocks(const Asset& asset)
{
    QProcess probe;
    probe.start(mediaTool("ffprobe"), {"-v","error","-show_packets","-show_entries","packet=stream_index",
                                      "-of","csv=p=0",asset.path});
    require(probe.waitForFinished(60000) && probe.exitStatus()==QProcess::NormalExit && probe.exitCode()==0,
            "Cannot count fixture packets");
    int total=0, lastAudio=0;
    for (const auto& line : probe.readAllStandardOutput().split('\n')) {
        const auto stream=line.trimmed();
        if(stream.isEmpty()) continue;
        bool ok=false;
        const int index=stream.toInt(&ok);
        require(ok,"Unexpected packet while counting SimpleBlocks");
        ++total;
        if(index==asset.audioIndex()) lastAudio=total;
    }
    require(lastAudio>0,"No PCM packets in sparse input");
    return {lastAudio,total};
}

// Scan every delivered stereo sample, including the two sub-frame boundaries.
void sweepSparseAudio(Report& report, const Asset& asset, const QString& refs, SparseReader reader)
{
    const auto nativeGap = referenceGap(refs);
    std::pair<int,int> expected{};
    if(reader==SparseReader::SimpleBlock) {
        expected=expectedSimpleBlocks(asset);
        report.data["lastAudioPacket"]=expected.first;
        report.data["totalPackets"]=expected.second;
    }
    for (int rate : {44100, 48000}) {
        auto graph = sourceGraph(asset, false);
        const auto gap = nativeGap.atRate(rate);
        const auto initialFallbacks = fallbackEvents.load(), initialHeaders = headerEvents.load();
        QFile file(QDir(refs).filePath(QString("reference-%1.f32").arg(rate)));
        require(file.open(QIODevice::ReadOnly), "Missing sequential PCM reference");
        const int perFrame = rate / 30;
        const qint64 frames = floorFrame(asset.duration).value;
        require(frames == 28800 && file.size() >= frames * perFrame * 8, "Unexpected full fixture length");
        const auto raw = file.map(0, frames * perFrame * 8);
        require(raw, "Cannot map sequential PCM reference");
        const auto reference = reinterpret_cast<const float*>(raw);
        qint64 silent = 0, leaked = 0, changed = 0, firstMismatch = -1, recovery = -1;
        for (int frame = 0; frame < frames; ++frame) {
            const auto actual = readPcm(*graph, frame, rate);
            for (int i = 0; i < perFrame; ++i) {
                const qint64 sample = qint64(frame) * perFrame + i;
                const float* delivered = actual.data() + 2 * i;
                const bool audible = delivered[0] != 0 || delivered[1] != 0;
                bool mismatch;
                if (sample >= gap.first && sample < gap.end) {
                    ++silent;
                    mismatch = audible;
                    leaked += mismatch;
                } else {
                    if (recovery < 0 && sample >= gap.end && audible) recovery = sample;
                    mismatch = std::memcmp(delivered, reference + 2 * sample, 2 * sizeof(float)) != 0;
                    changed += mismatch;
                }
                if (mismatch && firstMismatch < 0) firstMismatch = sample;
            }
        }
        const auto fallbacks = fallbackEvents.load() - initialFallbacks;
        const auto headers = headerEvents.load() - initialHeaders;
        bool pathCorrect = false;
        switch(reader) {
        case SparseReader::Daily: pathCorrect = fallbacks == 0 && headers == 0; break;
        case SparseReader::BlockGroup: pathCorrect = fallbacks == 1 && headers > 0; break;
        case SparseReader::SimpleBlock:
            pathCorrect = fallbacks == 0 && headers >= expected.first && headers <= expected.second;
            break;
        }
        const bool correct = pathCorrect && silent == gap.end - gap.first && !leaked && !changed
                             && recovery == gap.end;
        report.append({{"case","full-sparse-timeline"},{"frames",frames},{"rate",rate},
                       {"gapFirst",gap.first},{"gapEnd",gap.end},{"samplesInGap",silent},
                       {"nonSilentInGap",leaked},{"changedOutsideGap",changed},{"firstMismatch",firstMismatch},
                       {"firstRecoveredSample",recovery},{"fallbacks",fallbacks},{"headers",headers},{"passed",correct}});
        report.correct &= correct;
        report.save();
    }
}

PreviewFrame awaitTarget(Preview& preview,int target)
{
    PreviewFrame f;
    const auto version=preview.requestVersion();
    until([&]{
        f=preview.latest();
        require(f.error.isEmpty(),f.error);
        return f.version==version && f.position==target && !f.image.isNull();
    },"preview version and target");
    return f;
}

void gapLifecycle(Report& report,const Asset& asset,const QString& refs,bool directHeaders, const SampleGap& gap, bool retryWindow = false)
{
    for (bool close : {false,true}) {
        Preview preview(true);
        preview.setGraph([&]{return sourceGraph(asset,true);},0,false);
        awaitTarget(preview,0);
        {
            std::lock_guard lock(pull.mutex);
            pull.armed=true;pull.length=0;pull.firstNs=0;pull.firstSample=-1;pull.contiguous=true;
        }
        auto stopCapture=qScopeGuard([]{std::lock_guard lock(pull.mutex);pull.armed=false;});
        armPcmScanGate(asset.videoIndex(),480000,481000,directHeaders);
        auto release=qScopeGuard([]{releasePcmScanGate();finishPcmScanGate();});
        preview.transport(tail,true);
        const auto oldVersion=preview.requestVersion();
        require(waitForPcmScanGate(),"No in-flight video block inside the audio gap");
        const auto at=previewClockNs();
        if(close) preview.shutdown(); else preview.transport(30,false);
        require(preview.latest().image.isNull(),"Superseded preview was visible");
        releasePcmScanGate();
        if(close) until([&]{return preview.finished();},"closing old scan");
        else awaitTarget(preview,30);
        const auto stopped=previewClockNs();
        auto gate=finishPcmScanGate();
        release.dismiss();
        require(gate["heldHeader"].toBool()==directHeaders && !gate["gateTimedOut"].toBool() && gate["subsequentBlocks"].toInt()<=1
                && gate["furthestAudioPtsMs"].toInteger()<481100,"Read beyond cancelled block");
        int retiredSamples;
        {
            std::lock_guard lock(pull.mutex);
            retiredSamples=pull.length;
        }
        require(retiredSamples==0,"Retired request handed audio to SDL");
        report.append({{"retiredDeviceSamples",retiredSamples},{"case",close?"gap-close":"gap-retarget"},{"frame",tail},{"oldVersion",qint64(oldVersion)},
                       {"finalVersion",qint64(preview.requestVersion())},{"gate",gate},{"ms",ms(at,stopped)}});
        if(!close){
            preview.transport(30,true);
            awaitTarget(preview,30);
            until([]{std::lock_guard lock(pull.mutex);return pull.length==targetSamples;},"SDL after retarget");
            std::vector<float> samples;
            {
                std::lock_guard lock(pull.mutex);
                require(pull.contiguous && pull.firstSample==30*targetSamples,"Wrong first SDL sample after retarget");
                for(auto n:pull.pcm) samples.push_back(float(n)/32768.f);
            }
            report.append({{"case","sdl-after-retarget"},{"frame",30},{"pcm",comparePcm(refs,30,48000,samples,.001,&gap)}});
        }
    }
    auto graph=sourceGraph(asset,true);
    struct State {PcmPacketSpan span; bool cancelled=false;} state;
    state.span.stream=asset.audioIndex();
    graph->setAudioCancellation([](void* opaque)->int {
        auto& s=*static_cast<State*>(opaque);
        pollPcmPacketTrace(&s.span);
        if(s.span.lastStream!=s.span.stream && s.span.lastBlockMs>=480000) s.cancelled=true;
        return s.cancelled;
    }, &state);
    readPcm(*graph,tail,48000);
    graph->setAudioCancellation(nullptr,nullptr);
    finishPcmPacketTrace();
    require(state.cancelled && state.span.lastBlockMs<481000 && state.span.lastWasHeader==directHeaders,
            "Did not interrupt the intended scan");
    report.append({{"case","cancel-index"},{"frame",tail},{"headers",state.span.headers},{"stopHeader",state.span.lastWasHeader},{"stopPts",state.span.lastBlockMs}});
    for (auto target : {tail,30,middle,28650}) {
        for (int hz : {48000,44100}) {
            auto pcm=readPcm(*graph,target,hz);
            report.append({{"case","retry-same-reader"},{"frame",target},{"pcm",comparePcm(refs,target,hz,pcm,.0001,&gap)}});
        }
    }
    if (retryWindow) {
        for (int rate : {44100,48000}) {
            // The reader has already located PCM beyond the requested silent window.
            readPcm(*graph,middle,rate);
            bool polled = false;
            graph->setAudioCancellation([](void* seen)->int {
                *static_cast<bool*>(seen) = true;
                return 1;
            }, &polled);
            readPcm(*graph,middle+1,rate);
            graph->setAudioCancellation(nullptr,nullptr);
            require(polled, "Pending-packet request did not observe cancellation");
            for (int target : {middle+1,28650,90,91,28651,28799,30}) {
                auto actual = readPcm(*graph,target,rate);
                report.append({{"case","retry-after-pending-packet"},{"frame",target},
                               {"pcm",comparePcm(refs,target,rate,actual,.0001,&gap)}});
            }
        }
    }
}

void verifyWindows(Report& report,const Asset& asset,const QString& fixture,const QString& refs,bool shortClip, const SampleGap* gap = nullptr)
{
    auto graph=sourceGraph(asset,false);
    const std::vector<int> frames=shortClip ? std::vector<int>{7,0,3,7} :
        std::vector<int>{0,90,91,middle,28650,28651,tail,28799,30,tail-1,tail};
    for (int rate : {44100,48000})
        for (int frame : frames) {
            auto pcm=readPcm(*graph,frame,rate);
            report.append({{"fixture",fixture},{"case","reader"},{"frame",frame},{"pcm",comparePcm(refs,frame,rate,pcm,.0001,gap)}});
        }
}

void verifyAdoption(Report& report, const Asset& asset, const QString& refs, bool shortClip,
                    bool eligible, const SampleGap* gap = nullptr)
{
    Project project;
    project.assets.push_back(asset);
    project.insert(asset.id,{0},Track::Video,asset.audioIndex());
    const auto arm=report.data["arm"].toString();
    for(const QString& route : {QString("source"),QString("program"),QString("offline")}) {
        const bool preview=route!="offline";
        auto graph=route=="source" ? sourcePreviewGraph(asset,asset.audioIndex(),true)
                   : preview ? projectPreviewGraph(project,true) : projectGraph(project,false);
        require(graph->audioReaders.size()==1,"Expected one selected PCM stream");
        const bool requested=preview && arm!="baseline";
        require((graph->audioReaders.front()->get_int("localcut.preview.pcm_index")!=0)==requested,
                "Incorrect preview opt-in on "+route);
        const auto firstHeaders=headerEvents.load(), firstFallbacks=fallbackEvents.load();
        const auto targets=shortClip ? std::vector<int>{0,7,30,8} : std::vector<int>{30,middle,tail,30};
        for(int rate : {44100,48000}) {
            for(int frame : targets) {
                auto samples=readPcm(*graph,frame,rate);
                report.append({{"case","routing-pcm"},{"route",route},{"asset",asset.path},{"frame",frame},
                               {"pcm",comparePcm(refs,frame,rate,samples,.0001,gap)}});
            }
        }
        const int headers=headerEvents.load()-firstHeaders, fallbacks=fallbackEvents.load()-firstFallbacks;
        const bool direct=requested && eligible && arm=="candidate";
        const bool missing=requested && eligible && arm=="missing";
        report.append({{"case","routing"},{"route",route},{"asset",asset.path},{"requested",requested},
                       {"headers",headers},{"fallbacks",fallbacks}});
        require((headers>0)==direct && fallbacks==int(missing),"Unexpected actual PCM route for "+route);
    }
    if(shortClip && eligible) {
        project.save(report.path+".project.json");
        for(bool source : {false,true}) {
            const auto firstHeaders=headerEvents.load(), firstFallbacks=fallbackEvents.load();
            CaptureRequest request{project,source?std::optional<Asset>(asset):std::nullopt,{7},"index test"};
            const auto image=captureImage(request);
            require(!image.isNull() && firstHeaders==headerEvents && firstFallbacks==fallbackEvents,
                    "Capture entered the PCM index");
            report.append({{"case","capture"},{"source",source},{"image",rgbFingerprint(image)},
                           {"width",image.width()},{"height",image.height()}});
        }
    }
}

}

int main(int argc,char** argv)
{
    QApplication app(argc,argv);
    auto a=app.arguments();
    if(a.size()!=9){std::fprintf(stderr,"usage: matroska-preview-benchmark timing|near-timing|path|source-monitor|adoption|unsupported|offline-export|gap|windows|fallback|sparse-sweep|sparse-retry baseline|candidate|direct|missing continuous.mkv sparse.mkv continuous-refs sparse-refs short-blockgroup.mkv new.json\n");return 2;}
    Report report{QFileInfo(a[8]).absoluteFilePath()};
    if(QFileInfo::exists(report.path)) return 2;
    try {
        require(qEnvironmentVariable("SDL_AUDIODRIVER")=="dummy","Set SDL_AUDIODRIVER=dummy");
        Runtime runtime;
        report.data={{"mode",a[1]},{"arm",a[2]},{"context",exportProcessContext()},{"status","running"},
                     {"avformat",modulePath(L"avformat-63.dll")},{"avformatVersion",int(avformat_version())},{"qt",qVersion()}};
        if (a[1]=="near-timing") {
            const auto shortAsset=probe(a[7]);
            releaseToPlayback(report,shortAsset,a[5],"short-source",7,false,true);
            releaseToPlayback(report,shortAsset,a[5],"short-program",30);
            releaseToPlayback(report,probe(a[3]),a[5],"long-program-near",30);
        } else if (a[1]=="offline-export") {
            const auto asset=probe(a[7]);
            Project project;
            project.assets.push_back(asset);
            project.insert(asset.id,{0},Track::Video,asset.audioIndex());
            const auto snapshot=report.path+".project.json", output=report.path+".mkv";
            project.save(snapshot);
            av_log_set_callback(fallbackLog);
            av_log_set_level(AV_LOG_DEBUG);
            const int code=renderProject({a[0],"--render",snapshot,output,"0","24","libx264","--worker"});
            report.append({{"case","render"},{"code",code},{"headers",headerEvents.load()},
                           {"fallbacks",fallbackEvents.load()},{"file",output}});
            require(code==0 && headerEvents==0 && fallbackEvents==0, "Offline render entered the index or failed");
        } else if (a[1]=="adoption" || a[1]=="unsupported" || a[1]=="source-monitor") {
            require(a[2]=="candidate" || a[2]=="baseline" || a[2]=="missing","Unknown production route");
            const auto dll=GetModuleHandleW(L"avformat-63.dll");
            const bool hasApi=GetProcAddress(dll,"av_framerai_matroska_next_header") &&
                              GetProcAddress(dll,"av_framerai_matroska_cluster");
            report.data["headerApi"]=hasApi;
            require(hasApi==(a[2]!="missing"),"Unexpected deployed FFmpeg API");
            av_log_set_callback(fallbackLog);
            av_log_set_level(AV_LOG_DEBUG);
            if(a[1]=="source-monitor") {
                releaseToPlayback(report,probe(a[7]),a[5],"short",7,true,true);
            } else if(a[1]=="unsupported") {
                const auto other=probe(a[7]);
                require(other.stream(other.videoIndex()).codec!="h264","Expected a different video codec");
                verifyAdoption(report,other,a[5],true,false);
            } else {
                verifyAdoption(report,probe(a[7]),a[5],true,true);
                const auto gap=referenceGap(a[6]);
                verifyAdoption(report,probe(a[4]),a[6],false,true,&gap);
                verifyAdoption(report,probe(a[3]),a[5],false,true);
            }
        } else if(a[1]=="sparse-sweep" || a[1]=="sparse-retry"){
            require(a[2]=="baseline" || a[2]=="candidate" || a[2]=="direct","Unknown sparse reader");
            const auto reader = a[2]=="baseline" ? SparseReader::Daily
                                : a[2]=="direct" ? SparseReader::SimpleBlock : SparseReader::BlockGroup;
            const bool fallback = reader==SparseReader::BlockGroup;
            report.data["reader"] = fallback ? "BlockGroup fallback"
                                     : reader==SparseReader::SimpleBlock ? "SimpleBlock" : "daily";
            const bool hasHeaders = GetProcAddress(GetModuleHandleW(L"avformat-63.dll"),
                                                    "av_framerai_matroska_next_header") != nullptr;
            if (reader!=SparseReader::Daily) require(hasHeaders,"Missing Matroska API for the indexed reader");
            else require(!hasHeaders || qgetenv("LOCALCUT_PREVIEW_PCM_INDEX")=="0",
                         "Disable the preview index for the regular-reader control");
            const auto asset = probe(fallback ? a[7] : a[4]);
            if(a[1]=="sparse-sweep"){
                av_log_set_callback(fallbackLog);
                av_log_set_level(AV_LOG_DEBUG);
                sweepSparseAudio(report,asset,a[6],reader);
            }else{
                enablePcmPacketTrace();
                const auto gap = referenceGap(a[6]);
                gapLifecycle(report,asset,a[6],reader==SparseReader::SimpleBlock,gap,true);
                report.data["fallbackCount"]=pcmTraceFallbackCount();
                require(fallback ? pcmTraceFallbackCount()>=3 : pcmTraceFallbackCount()==0,
                        "Unexpected reader during cancellation and retry");
            }
        }else if(a[1]=="gap"){
            enablePcmPacketTrace();
            gapLifecycle(report,probe(a[4]),a[6],a[2]=="candidate",referenceGap(a[6]));
        }else if(a[1]=="fallback"){
            av_log_set_callback(fallbackLog);
            av_log_set_level(AV_LOG_DEBUG);
            verifyWindows(report,probe(a[7]),"blockgroup",a[5],true);
            report.data["fallbackCount"]=fallbackEvents.load();
            report.data["headersBeforeFallback"]=headerEvents.load();
            if(a[2]=="candidate") require(fallbackEvents==1 && headerEvents>0,
                                        "Did not exercise fallback after partial indexing");
        }else{
            const bool traceReader = a[1]=="path";
            require(a[1]=="timing" || a[1]=="windows" || traceReader,"Unknown measurement");
            if(traceReader) {
                av_log_set_callback(fallbackLog);
                av_log_set_level(AV_LOG_DEBUG);
            }
            for(int i=0;i<2;++i){
                const auto asset=probe(a[3+i]);
                const QString label=i?"sparse":"continuous";
                if(a[1]=="windows") {
                    if(i) {
                        const auto gap = referenceGap(a[6]);
                        verifyWindows(report,asset,label,a[6],false,&gap);
                    } else verifyWindows(report,asset,label,a[5],false);
                } else {
                    for(int f : {middle,tail}) releaseToPlayback(report,asset,a[5+i],label,f,traceReader);
                }
            }
        }
        report.data["avPlugin"]=modulePath(L"mltavformat.dll");
        report.data["sdlPlugin"]=modulePath(L"mltsdl2.dll");
        report.data["status"]=report.correct?"passed":"pcm-mismatch";
        report.save();
        return report.correct?0:3;
    }catch(const std::exception& e){
        report.data["status"]="failed";report.data["error"]=QString::fromUtf8(e.what());report.save();
        std::fprintf(stderr,"%s\n",e.what());return 1;
    }
}
