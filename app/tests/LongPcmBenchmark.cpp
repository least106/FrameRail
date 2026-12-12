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
#include <algorithm>
#include <cmath>
#include <cstdio>
#include <limits>
#include <stdexcept>

using namespace cut;

namespace {
constexpr int seconds = 960;
constexpr int middle = seconds * 15;
constexpr int last = seconds * 30 - 1;
constexpr int nearEnd = last - 29;
constexpr int returnFrame = 30;

double elapsedMs(qint64 start) { return double(previewClockNs() - start) / 1e6; }

struct Report {
    QString path;
    QJsonObject info;
    QJsonArray rows;
    void save() const {
        QJsonObject data = info;
        data["measurements"] = rows;
        QSaveFile file(path);
        const auto bytes = QJsonDocument(data).toJson();
        require(file.open(QIODevice::WriteOnly) && file.write(bytes) == bytes.size() && file.commit(),
                "Cannot save long PCM report: " + path);
    }
};

Asset probe(const QString& path)
{
    QProcess process;
    process.start(mediaTool("ffprobe"), {"-v","error","-show_format","-show_streams","-of","json",path});
    require(process.waitForFinished(30000) && process.exitStatus() == QProcess::NormalExit
            && process.exitCode() == 0, "Cannot probe " + path);
    return parseProbe(process.readAllStandardOutput(), path);
}

std::unique_ptr<Graph> source(const Asset& asset, bool trace)
{
    auto graph = sourcePreviewGraph(asset, asset.audioIndex(), true);
    require(graph->audioReaders.size() == 1, "Expected one selected audio reader");
    if (trace) graph->audioReaders.front()->set("fdebug", "ts");
    return graph;
}

std::vector<float> readFrame(Graph& graph, int at, int rate)
{
    require(graph.root->seek(at) == 0, "Reader seek failed");
    std::unique_ptr<Mlt::Frame> frame(graph.root->get_frame());
    require(frame && frame->is_valid() && frame->get_position() == at, "Unexpected reader position");
    auto format = mlt_audio_f32le;
    int frequency = rate, channels = 2, samples = rate / 30;
    const auto* data = static_cast<float*>(frame->get_audio(format, frequency, channels, samples));
    require(data && format == mlt_audio_f32le && frequency == rate && channels == 2
            && samples == rate / 30, "Invalid delivered PCM format");
    return {data, data + 2 * samples};
}

QString fingerprint(const float* data, qsizetype size)
{
    return QString::fromLatin1(QCryptographicHash::hash(QByteArrayView(
        reinterpret_cast<const char*>(data), size * sizeof(float)), QCryptographicHash::Sha256).toHex());
}

QJsonObject compare(const QDir& fixtures, int frame, int rate, const std::vector<float>& actual, double limit)
{
    // Load just the independent sequential reference window and +/- 96 stereo samples.
    const qint64 first = qint64(frame) * (rate / 30);
    const int count = rate / 30;
    const int pre = int(std::min<qint64>(96, first));
    const int post = int(std::min<qint64>(96, qint64(seconds) * rate - (first + count)));
    require(pre >= 0 && post >= 0 && actual.size() == size_t(2 * count), "PCM window outside reference");
    QFile file(fixtures.filePath(QString("reference-%1.f32").arg(rate)));
    std::vector<float> ref(2 * (pre + count + post));
    const qint64 bytes = qint64(ref.size()) * sizeof(float);
    require(file.open(QIODevice::ReadOnly) && file.size() == qint64(seconds) * rate * 2 * sizeof(float)
            && file.seek((first - pre) * 2 * sizeof(float))
            && file.read(reinterpret_cast<char*>(ref.data()), bytes) == bytes, "Invalid sequential reference");
    const auto* aligned = ref.data() + 2 * pre;
    double maximum = 0, peak = 0;
    for (size_t i = 0; i < actual.size(); ++i) {
        require(std::isfinite(actual[i]) && std::isfinite(aligned[i]), "Nonfinite sample");
        maximum = std::max(maximum, std::abs(double(actual[i]) - aligned[i]));
        peak = std::max(peak, std::abs(double(aligned[i])));
    }
    double best = std::numeric_limits<double>::infinity();
    int lag = 0;
    for (int offset = -pre; offset <= post; ++offset) {
        const float* comparison = aligned + 2 * offset;
        double error = 0;
        for (size_t i = 0; i < actual.size(); ++i) {
            const double delta = double(actual[i]) - comparison[i];
            error += delta * delta;
        }
        if (error < best) { best = error; lag = offset; }
    }
    return {{"maxError",maximum},{"bestLagSamples",lag},{"limit",limit},{"referencePeak",peak},
            {"actualSha256",fingerprint(actual.data(),actual.size())},
            {"referenceSha256",fingerprint(aligned,actual.size())},{"passed",maximum < limit && lag == 0 && peak > .01}};
}

void recordPcm(Report& report, QJsonObject row, const QDir& fixtures, const std::vector<float>& pcm, double limit)
{
    auto check = compare(fixtures, row["frame"].toInt(), row["rate"].toInt(), pcm, limit);
    row["pcm"] = check;
    report.rows.append(row);
    if (!check["passed"].toBool()) {
        report.save();
        throw std::runtime_error(QString("PCM mismatch in %1, %2 at frame %3")
            .arg(row["fixture"].toString(), row["case"].toString()).arg(row["frame"].toInt()).toStdString());
    }
}

QJsonObject measureRead(Graph& graph, const QString& name, int at, int rate, bool trace,
                        int cancelAfter, std::vector<float>& pcm)
{
    PcmPacketSpan span;
    span.stream = graph.audioReaders.front()->get_int("audio_index");
    span.cancelAfter = cancelAfter;
    if (trace) graph.setAudioCancellation(pollPcmPacketTrace, &span);
    auto detach = qScopeGuard([&] {
        if (trace) { graph.setAudioCancellation(nullptr, nullptr); finishPcmPacketTrace(); }
    });
    const auto begin = previewClockNs();
    pcm = readFrame(graph, at, rate);
    QJsonObject row{{"case",name},{"frame",at},{"rate",rate},{"milliseconds",elapsedMs(begin)}};
    if (trace) row["indexRead"] = span.json();
    return row;
}

void readerChecks(Report& report, const QDir& fixtures, const Asset& asset, const QString& label, bool trace)
{
    std::vector<float> pcm;
    auto measure = [&](Graph& graph, const QString& name, int at, int rate = 48000, double buildMs = -1) {
        auto row = measureRead(graph, name, at, rate, trace, 0, pcm);
        row["fixture"] = label;
        if (buildMs >= 0) row["graphMs"] = buildMs;
        recordPcm(report, row, fixtures, pcm, .0001);
        if (trace && name.startsWith("fresh-")) {
            const auto span = row["indexRead"].toObject();
            const auto lastPtsMs = span["lastAudioPtsMs"].toInteger();
            const auto targetMs = qint64(at) * 1000 / 30;
            require(span["firstDecodeObserved"].toBool() && span["audioPackets"].toInt() > 0
                    && lastPtsMs > targetMs - 400 && lastPtsMs <= targetMs,
                    "Missing trace of the PCM scan reaching the preroll window");
        }
    };
    for (int at : {middle, nearEnd}) {
        const auto start = previewClockNs();
        auto graph = source(asset, trace);
        const double buildMs = elapsedMs(start);
        measure(*graph, at == middle ? "fresh-middle" : "fresh-tail", at, 48000, buildMs);
        measure(*graph, "exact-repeat", at);
        measure(*graph, "indexed-nearby", at - 13);
    }
    auto graph = source(asset, trace);
    measure(*graph, "build-to-middle", middle);
    measure(*graph, "extend-to-end", last);
    measure(*graph, "return-to-middle", middle + 3);
    measure(*graph, "native-near-end", nearEnd - 7, 44100);
    if (trace) {
        auto interrupted = source(asset, true);
        auto row = measureRead(*interrupted, "cancel-on-packet", nearEnd, 48000, true, 256, pcm);
        row["fixture"] = label;
        report.rows.append(row);
        report.save();
        const auto span = row["indexRead"].toObject();
        require(span["cancelled"].toBool() && span["audioPackets"].toInt() == 256
                && !span["firstDecodeObserved"].toBool(), "Index walk did not stop at the requested packet");
        measure(*interrupted, "retry-after-cancel", nearEnd);
        measure(*interrupted, "back-after-cancel", returnFrame);
    }
}

// This fixture keeps video throughout, with no PCM between 3.007 and 955.027 s.
// Simulate a request arriving immediately after the last negative cancel poll at
// that boundary, so a slow demux call cannot hide behind thread scheduling.
void sparseCancellation(Report& report, const QDir& fixtures, const QString& path)
{
    const auto asset = probe(path);
    require(asset.videoIndex() >= 0 && asset.audioIndex() >= 0
            && asset.stream(asset.audioIndex()).sourceTimebase == "1/1000",
            "Expected video interleaved with timestamped PCM");
    QProcess packets;
    packets.start(mediaTool("ffprobe"), {"-v","error","-select_streams","a:0","-show_packets",
        "-show_entries","packet=pts","-of","csv=p=0",path});
    require(packets.waitForFinished(30000) && packets.exitStatus() == QProcess::NormalExit
            && packets.exitCode() == 0, "Could not inspect sparse fixture timestamps");
    const auto pts = packets.readAllStandardOutput().trimmed().split('\n');
    require(pts.size() == 278 && pts[133].trimmed() == "3007" && pts[134].trimmed() == "955027",
            "Sparse fixture must have the expected gap between consecutive PCM packets");
    auto graph = source(asset, true);
    struct Probe {
        PcmPacketSpan span;
        qint64 requestedNs = 0, observedNs = 0, requestedPts = -1;
    } state;
    state.span.stream = asset.audioIndex();
    auto poll = [](void* data) -> int {
        auto& state = *static_cast<Probe*>(data);
        pollPcmPacketTrace(&state.span);
        if (state.requestedNs) {
            if (!state.observedNs) state.observedNs = previewClockNs();
            state.span.cancelled = true;
            return 1;
        }
        if (state.span.lastAudioMs == 3007) {
            state.requestedPts = state.span.lastAudioMs;
            state.requestedNs = previewClockNs();
        }
        return 0;
    };
    {
        graph->setAudioCancellation(poll, &state);
        auto detach = qScopeGuard([&] { graph->setAudioCancellation(nullptr, nullptr); finishPcmPacketTrace(); });
        readFrame(*graph, nearEnd, 48000);
    }
    require(state.requestedNs && state.observedNs && state.span.cancelled
            && !state.span.decoding, "Could not cancel inside the sparse PCM index scan");
    report.rows.append(QJsonObject{{"fixture","sparse"},{"case","cancel-in-gap"},
        {"requestedAtAudioPtsMs",state.requestedPts},{"indexRead",state.span.json()},
        {"milliseconds",double(state.observedNs - state.requestedNs) / 1e6}});
    // A retry in the intact prefix must still match the independent reference.
    const auto pcm = readFrame(*graph, returnFrame, 48000);
    recordPcm(report, {{"fixture","sparse"},{"case","retry-in-prefix"},{"frame",returnFrame},{"rate",48000}},
              fixtures, pcm, .0001);
    require(state.span.lastAudioMs == state.requestedPts,
            "Cancellation was polled only after reading through the entire audio gap");
}

template<class Predicate> void waitFor(Predicate ready, const QString& operation)
{
    QElapsedTimer timer;
    timer.start();
    while (!ready()) {
        require(timer.elapsed() < 30000, "Timeout: " + operation);
        QCoreApplication::processEvents(QEventLoop::AllEvents, 2);
        QThread::msleep(1);
    }
}
PreviewFrame awaitFrame(Preview& preview, int at)
{
    PreviewFrame frame;
    const auto version = preview.requestVersion();
    waitFor([&] {
        frame = preview.latest();
        require(frame.error.isEmpty(), frame.error);
        return frame.version == version && frame.position == at && !frame.image.isNull();
    }, QString("SDL frame %1 version %2").arg(at).arg(version));
    return frame;
}
void previewChecks(Report& report, const QDir& fixtures, const Asset& asset, const QString& label, bool trace)
{
    auto factory = [&asset,trace] { return source(asset, trace); };
    auto play = [&](Preview& preview, const QString& name, int at) {
        const auto start = previewClockNs();
        preview.transport(at, true);
        const auto frame = awaitFrame(preview, at);
        QJsonObject row{{"fixture",label},{"case",name},{"frame",at},{"rate",48000},
                        {"milliseconds",elapsedMs(start)},{"publishedMs",frame.requestMs},{"version",qint64(frame.version)}};
        preview.transport(at, false);
        awaitFrame(preview, at);
        recordPcm(report, row, fixtures, frame.audio, .001);
    };
    if (!trace) {
        for (int at : {middle, nearEnd}) {
            Preview preview(true);
            preview.setGraph(factory, 0, false);
            awaitFrame(preview, 0);
            play(preview, at == middle ? "sdl-fresh-middle" : "sdl-fresh-tail", at);
            play(preview, "sdl-indexed", at - 13);
        }
    }
    for (bool closing : {false,true}) {
        Preview preview(true);
        preview.setGraph(factory, 0, false);
        awaitFrame(preview, 0);
        if (trace) armPcmScanGate(asset.audioIndex());
        auto release = qScopeGuard([&] { if (trace) { releasePcmScanGate(); finishPcmScanGate(); } });
        preview.transport(nearEnd, true);
        const auto oldVersion = preview.requestVersion();
        if (trace) require(waitForPcmScanGate(), "Did not enter a distant audio packet scan");
        else QTest::qWait(16);
        // Same request sequence as the scrub ruler: each new position pauses audio.
        if (!closing) for (int offset : {42,31,18,7}) preview.transport(returnFrame + offset, false);
        const auto start = previewClockNs();
        if (closing) preview.shutdown(); else preview.transport(returnFrame, false);
        const auto latest = preview.latest();
        const bool staleVisible = !latest.image.isNull() && latest.version == oldVersion;
        if (trace) releasePcmScanGate();
        if (closing) waitFor([&] { return preview.finished(); }, "cancel and close preview");
        else awaitFrame(preview, returnFrame);
        QJsonObject row{{"fixture", label},{"case",closing ? "cancel-close" : "cancel-to-final"},
                        {"milliseconds",elapsedMs(start)},{"oldVersion",qint64(oldVersion)},
                        {"finalVersion",qint64(preview.requestVersion())},{"oldFrameVisible",staleVisible}};
        if (trace) row["inFlight"] = finishPcmScanGate();
        report.rows.append(row);
        report.save();
        require(!staleVisible, "A superseded preview frame was delivered");
        if (trace) {
            const auto gate = row["inFlight"].toObject();
            require(!gate["gateTimedOut"].toBool() && gate["heldAtAudioPtsMs"].toInteger() >= 3000
                    && gate["furthestAudioPtsMs"].toInteger() < 10000, "Superseded scan kept reading the distant prefix");
        }
        if (!closing) play(preview, "sdl-after-cancel", returnFrame);
    }
}

void timelineDrag(Report& report, const QDir& fixtures, const Asset& asset, bool originalAudio)
{
    Project project;
    project.assets.push_back(asset);
    const QString label = originalAudio ? "muxed" : "video-only-control";
    project.insert(asset.id, {0}, Track::Video, originalAudio ? asset.audioIndex() : -1);
    const auto path = report.path + "." + label + ".project.json";
    require(!QFileInfo::exists(path), "Test project already exists");
    project.save(path);
    Editor editor;
    auto* timeline = editor.findChild<Timeline*>();
    auto* surface = editor.findChild<VideoSurface*>();
    auto* play = editor.findChild<QPushButton*>("playPause");
    require(timeline && surface && play, "Missing timeline transport controls");
    int painted = -1, requested = -1, requests = 0;
    quint64 paintedVersion = 0;
    qint64 paintedNs = 0;
    QObject::connect(surface, &VideoSurface::framePresented, &editor, [&](int frame, quint64 version, quint64) {
        painted = frame; paintedVersion = version; paintedNs = previewClockNs();
    });
    QObject::connect(timeline, &Timeline::seek, &editor, [&](int frame) { requested = frame; ++requests; });
    editor.show();
    require(QTest::qWaitForWindowExposed(&editor,10000), "Editor was not exposed");
    editor.openProject(path);
    waitFor([&] { return painted == 0 && paintedVersion == editor.previewRequestVersion(); }, "program first paint");
    // Start a real distant playback, then interrupt it with ruler mouse events.
    emit timeline->seek(nearEnd);
    waitFor([&] { return painted == nearEnd && paintedVersion == editor.previewRequestVersion(); }, "distant paused paint");
    QTest::mouseClick(play, Qt::LeftButton, Qt::NoModifier, {}, 0);
    QTest::qWait(16);
    auto* scroll = timeline->horizontalScrollBar();
    scroll->setValue(scroll->value() + timeline->framePoint(middle,0).x() - timeline->viewport()->width()/2);
    auto point = [&](int frame) {
        const int x = timeline->framePoint(frame,0).x();
        require(x > 125 && x < timeline->viewport()->width()-22, "Mouse path outside ruler");
        return QPoint(x,8);
    };
    const int before = requests;
    QTest::mousePress(timeline->viewport(),Qt::LeftButton,Qt::NoModifier,point(middle-25),0);
    for (int offset : {-16,-8,0,9,17}) {
        QTest::qWait(16);
        QTest::mouseMove(timeline->viewport(),point(middle+offset),0);
    }
    const auto released = previewClockNs();
    QTest::mouseRelease(timeline->viewport(),Qt::LeftButton,Qt::NoModifier,point(middle+17),0);
    const auto version = editor.previewRequestVersion();
    require(requests-before >= 5 && requested == middle+17, "Ruler did not deliver the drag endpoint");
    waitFor([&] { return painted == requested && paintedVersion == version && paintedNs >= released; }, "drag endpoint paint");
    const auto image = surface->frameImage().convertToFormat(QImage::Format_RGB888);
    const auto pixels = QByteArrayView(reinterpret_cast<const char*>(image.constBits()),image.sizeInBytes());
    report.rows.append(QJsonObject{{"fixture",label},{"case","ruler-release-paint"},{"frame",painted},
                     {"rgbSha256",QString::fromLatin1(QCryptographicHash::hash(pixels,QCryptographicHash::Sha256).toHex())},
                     {"version",qint64(version)},{"requests",requests-before},{"milliseconds",double(paintedNs-released)/1e6}});
    const auto resume = previewClockNs();
    QTest::mouseClick(play,Qt::LeftButton,Qt::NoModifier,{},0);
    const auto playing = editor.previewRequestVersion();
    waitFor([&] { return painted > requested && paintedVersion == playing; }, "program rolling paint");
    const int rollingPosition = painted;
    report.rows.append(QJsonObject{{"fixture",label},{"case","ruler-resume-paint"},{"frame",rollingPosition},
                     {"version",qint64(playing)},{"milliseconds",double(paintedNs-resume)/1e6}});
    QTest::mouseClick(play,Qt::LeftButton,Qt::NoModifier,{},0);
    editor.close();
    if (!originalAudio) return;

    // The ruler is silent while scrubbing. Check the identical program at both
    // the actual release position and the first advancing position seen by Qt.
    Preview program(true);
    program.setGraph([&] { return projectPreviewGraph(project, true); }, requested, false);
    awaitFrame(program, requested);
    for (int at : {requested,rollingPosition}) {
        const auto start = previewClockNs();
        program.transport(at, true);
        const auto frame = awaitFrame(program, at);
        QJsonObject row{{"fixture","muxed"},{"case","program-drag-frame-sdl"},{"frame",at},{"rate",48000},
                        {"milliseconds",elapsedMs(start)},{"publishedMs",frame.requestMs}};
        program.transport(at, false);
        awaitFrame(program, at);
        recordPcm(report,row,fixtures,frame.audio,.001);
    }
}
}

int main(int argc, char** argv)
{
    QApplication app(argc, argv);
    const auto args = app.arguments();
    const bool sparse = args.size() == 5 && args[3] == "gap-trace";
    if (!sparse && (args.size() != 4 || (args[3] != "timing" && args[3] != "trace"))) {
        std::fprintf(stderr,"Usage: long-pcm-benchmark <fixtures> <new-report.json> timing|trace|gap-trace [sparse.mkv]\n");
        return 2;
    }
    const QDir fixtures(args[1]);
    Report report{QFileInfo(args[2]).absoluteFilePath()};
    if (QFileInfo::exists(report.path)) { std::fprintf(stderr,"Report already exists\n"); return 2; }
    const bool trace = sparse || args[3] == "trace";
    try {
        Runtime runtime;
        require(qEnvironmentVariable("SDL_AUDIODRIVER") == "dummy", "Set SDL_AUDIODRIVER=dummy for this benchmark");
        require(QFileInfo::exists(fixtures.filePath("fixtures.json")), "Missing completed fixture manifest");
        if (trace) enablePcmPacketTrace();
        report.info = {{"mode",args[3]},{"status","running"},{"context",exportProcessContext()},
                       {"mltRepository",qEnvironmentVariable("MLT_REPOSITORY")},{"fixtures",fixtures.absolutePath()}};
        report.save();
        if (sparse) {
            sparseCancellation(report, fixtures, args[4]);
        } else {
            for (const QString name : {QStringLiteral("audio"),QStringLiteral("muxed")}) {
                const auto asset = probe(fixtures.filePath(name == "audio" ? "audio.mka" : "video-pcm.mkv"));
                const auto& audio = asset.stream(asset.audioIndex());
                require(audio.sampleRate == 44100 && audio.channels == 2 && audio.sourceTimebase == "1/1000"
                        && floorFrame(asset.duration).value >= last+1, "Unexpected long PCM format");
                readerChecks(report, fixtures, asset, name, trace);
                previewChecks(report, fixtures, asset, name, trace);
                if (!trace && name == "muxed") {
                    timelineDrag(report, fixtures, asset, true);
                    timelineDrag(report, fixtures, asset, false);
                }
                report.save();
            }
        }
        report.info["status"] = "success";
        report.save();
        return 0;
    } catch (const std::exception& error) {
        std::fprintf(stderr,"%s\n",error.what());
        report.info["status"] = "failed"; report.info["error"] = QString::fromUtf8(error.what()); report.save();
        return 1;
    }
}
