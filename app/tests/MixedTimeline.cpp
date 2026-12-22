#ifndef NOMINMAX
#define NOMINMAX
#endif
#include "ui/Editor.h"
#include "PlaybackUiTrace.h"
#include "media/StillImage.h"
#include "engine/ExportTrace.h"
#include <QtTest>
#include <QAction>
#include <QColorSpace>
#include <QCryptographicHash>
#include <QDir>
#include <QFile>
#include <QFileInfo>
#include <QJsonArray>
#include <QJsonDocument>
#include <QSaveFile>
#include <QScopeGuard>
#include <QScreen>
#include <windows.h>
#include <io.h>
extern "C" {
#include <libavformat/avformat.h>
#include <libavutil/log.h>
#include <libswscale/swscale.h>
}
#include <algorithm>
#include <array>
#include <cstdlib>
#include <mutex>
#include <vector>
#include <cstring>

using namespace cut;

namespace {
constexpr int samplesPerFrame = 1600, playbackStart = 12, playbackEnd = 114;
constexpr int wantedSamples = (playbackEnd - playbackStart) * samplesPerFrame;
constexpr std::array sampleFrames{0, 14, 15, 23, 24, 25, 43, 44, 45, 46, 88, 89, 90, 91, 104, 105, 106, 111, 112, 119};
struct DeviceCapture {
    std::mutex lock;
    bool armed = false, continuous = true;
    int samples = 0, limit = wantedSamples, callbacks = 0;
    qint64 first = -1;
    std::array<int16_t, 2 * wantedSamples> pcm{};
} device;
struct QueueEvent {
    const char* event;
    qint64 ns, position, reader, thread;
    QByteArray resource;
};

// SDL may add silence when its media queue cannot satisfy an entire request.
// Keep the device buffer as delivered, separately from the contiguous media pulls.
struct RequestCapture {
    bool armed = false, valid = true;
    int samples = 0, callbacks = 0, underflowSamples = 0;
    int startupSamples = 0, startupCallbacks = 0, afterSamples = 0, afterCallbacks = 0;
    bool aligned = true;
    qint64 first = -1, firstDeliveryNs = 0, lastPull = 0, maxPullGap = 0;
    struct Stage { qint64 ns = 0, position = -1; };
    std::array<Stage, 4> startStages{};
    int stageCount = 0;
    std::vector<QueueEvent> queueEvents;
    std::vector<int16_t> pcm;
    std::vector<std::pair<int,int>> gaps;
} requests;
struct DeliveryStamp {
    qint64 samples = 0, lastNs = 0, lastSample = -1;
} deliveries; // Includes callbacks between recorded windows, guarded by device.lock.

class ClickStamp final : public QObject {
public:
    ClickStamp(QWidget* widget, QEvent::Type type, const VideoSurface* surface = nullptr)
        : type_(type), surface_(surface) { widget->installEventFilter(this); }
    int presentedFrame = -1;
    qint64 ns = 0;
    DeliveryStamp audio;
private:
    QEvent::Type type_;
    const VideoSurface* surface_;
    bool eventFilter(QObject*, QEvent* event) override {
        if (event->type() == type_) {
            std::lock_guard guard(device.lock);
            ns = previewClockNs();
            audio = deliveries;
            if (surface_) presentedFrame = surface_->presentedPosition();
        }
        return false;
    }
};
std::mutex traceLock;
QMap<QString,int> headerReads;
int fallbacks = 0;

// Separate process only. Count FFmpeg's own format messages between playback
// release and the end of the cold-before window, never in a timing run.
struct FileOpens { int opens = 0, probes = 0, completed = 0; };
QMap<QString, FileOpens> openCounts;
bool countOpens = false;
void openLog(void* context, int level, const char* format, va_list args)
{
    if (level <= AV_LOG_WARNING) av_log_default_callback(context, level, format, args);
    if (level != AV_LOG_DEBUG || !context) return;
    const bool opening = std::strcmp(format, "Opening '%s' for %s\n") == 0;
    const bool before = std::strstr(format, "Before avformat_find_stream_info()") != nullptr;
    const bool after = std::strstr(format, "After avformat_find_stream_info()") != nullptr;
    if (!opening && !before && !after) return;
    const auto* av = static_cast<const AVFormatContext*>(context);
    if (av->av_class != avformat_get_class() || !av->url) return;
    std::lock_guard guard(traceLock);
    if (!countOpens) return;
    auto& entry = openCounts[QFileInfo(QString::fromUtf8(av->url)).fileName()];
    entry.opens += opening;
    entry.probes += before;
    entry.completed += after;
}
void beginOpenCounts()
{
    std::lock_guard guard(traceLock);
    openCounts.clear();
    countOpens = true;
}
QJsonObject finishOpenCounts()
{
    std::lock_guard guard(traceLock);
    countOpens = false;
    QJsonObject counts;
    for (auto it = openCounts.cbegin(); it != openCounts.cend(); ++it)
        counts[it.key()] = QJsonObject{{"opens",it->opens},{"probes",it->probes},{"completed",it->completed}};
    return counts;
}
void readerLog(void* context, int level, const char* format, va_list args)
{
    if (std::strstr(format, "framerai_header stream=")) {
        const auto* av = static_cast<const AVFormatContext*>(context);
        std::lock_guard guard(traceLock);
        if (av && av->url) ++headerReads[QDir::fromNativeSeparators(QString::fromUtf8(av->url))];
    } else if (std::strstr(format, "framerai_header fallback")) {
        std::lock_guard guard(traceLock);
        ++fallbacks;
    }
    if (level <= AV_LOG_WARNING) av_log_default_callback(context, level, format, args);
}
}

// Called only by the optional profiling QPA plugin in this test process.
extern "C" __declspec(dllexport) void framerai_qt_span(int kind, unsigned message,
                                                        long long begin, long long end)
{
    if (auto* t = PlaybackTrace::current) t->nativeSpan(kind,message,begin,end);
}

// The instrumented framework and avformat module share this process clock.
// Save raw timestamps only. Decode/filter work can overlap the SDL queue wait.
extern "C" __declspec(dllexport) void framerai_splice_event(const char* event, int64_t position,
                                                            const void* reader, const char* resource)
{
    const auto ns = previewClockNs();
    std::lock_guard guard(device.lock);
    if (!requests.armed || requests.stageCount == int(requests.startStages.size())) return;
    auto& events = requests.queueEvents;
    if (events.empty() && std::strcmp(event, "enqueue") != 0) return;
    if (events.size() >= events.capacity()) {
        requests.valid = false;
        return;
    }
    QByteArray file;
    if (resource) {
        const auto* name = resource;
        for (auto* c = resource; *c; ++c)
            if (*c == '/' || *c == '\\') name = c + 1;
        file = name;
    }
    events.push_back({event, ns, position, qint64(quintptr(reader)), GetCurrentThreadId(), std::move(file)});
}

// Stage numbers follow the two mlt_consumer_rt_frame calls in the observer DLL.
extern "C" __declspec(dllexport) void framerai_sdl_start_frame(int stage, int64_t position)
{
    const auto ns = previewClockNs();
    std::lock_guard guard(device.lock);
    if (!requests.armed) return;
    if (stage != requests.stageCount || stage < 0 || stage >= int(requests.startStages.size())) {
        requests.valid = false;
        return;
    }
    requests.startStages[stage] = {ns, position};
    ++requests.stageCount;
}

extern "C" __declspec(dllexport) void framerai_sdl_pull(int64_t first, const int16_t* samples,
                                                         int count, int channels)
{
    std::lock_guard guard(device.lock);
    if (!device.armed || device.samples == device.limit) return;
    ++device.callbacks;
    if (!device.samples) device.first = first;
    if (channels != 2 || first != device.first + device.samples) device.continuous = false;
    if (channels != 2) return;
    const int take = std::min(count, device.limit - device.samples);
    std::copy_n(samples, 2 * take, device.pcm.data() + 2 * device.samples);
    device.samples += take;
}

extern "C" __declspec(dllexport) void framerai_sdl_request(int64_t first, const int16_t* stream,
                                                            int requested, int available, int channels)
{
    std::lock_guard guard(device.lock);
    if (available > 0) {
        deliveries.lastNs = previewClockNs();
        deliveries.samples += available;
        deliveries.lastSample = first + available - 1;
    }
    if (!requests.armed) return;
    if (!stream || channels != 2 || requested <= 0 || available < 0 || available > requested
        || (available ? first < 0 : first != -1)) {
        requests.valid = false;
        return;
    }
    if (requests.first == -1) {
        if (available == 0) {
            requests.startupSamples += requested;
            ++requests.startupCallbacks;
            return;
        }
        requests.first = first;
        requests.firstDeliveryNs = deliveries.lastNs;
    }
    const auto now = previewClockNs();
    if (requests.lastPull) requests.maxPullGap = std::max(requests.maxPullGap,now-requests.lastPull);
    requests.lastPull = now;
    if (available && requests.samples < int(requests.pcm.size()/2) && first != requests.first + requests.samples)
        requests.aligned = false;
    const int take = std::min(requested, int(requests.pcm.size() / 2) - requests.samples);
    if (take > 0) {
        ++requests.callbacks;
        std::copy_n(stream, 2 * take, requests.pcm.data() + 2 * requests.samples);
        if (available < take) {
            requests.gaps.emplace_back(requests.samples + available, take - available);
            requests.underflowSamples += take - available;
        }
        requests.samples += take;
    }
    if (requested > take) {
        requests.afterSamples += requested - take;
        ++requests.afterCallbacks;
    }
}

namespace {
void writeFile(const QString& name, QByteArrayView bytes)
{
    QSaveFile file(name);
    require(file.open(QIODevice::WriteOnly) && file.write(bytes.data(), bytes.size()) == bytes.size()
            && file.commit(), "Cannot save " + name);
}
template<class Predicate> void until(Predicate ready, const QString& action, int timeout = 20000)
{
    QElapsedTimer timer;
    timer.start();
    auto* trace = PlaybackTrace::current;
    qint64 previous = trace ? previewClockNs() : 0;
    for (;;) {
        const auto before = trace ? previewClockNs() : 0;
        const bool done = ready();
        if (trace) trace->predicate(before, previewClockNs());
        if (done) break;
        require(timer.elapsed() < timeout, "Timeout waiting for " + action);
        const auto begin = trace ? previewClockNs() : 0;
        QCoreApplication::processEvents(QEventLoop::AllEvents, 4);
        const auto end = trace ? previewClockNs() : 0;
        QThread::msleep(1);
        if (trace) {
            trace->sleep(end,previewClockNs());
            trace->outside(previous,begin);
            trace->pump(begin,end);
            previous=end;
        }
    }
}
template<class T> T* control(Editor& editor, const char* name)
{
    auto* item = editor.findChild<T*>(name);
    require(item != nullptr, QString("Missing editor control ") + name);
    return item;
}
QString moduleFile(const wchar_t* name)
{
    wchar_t file[32768];
    const auto module = GetModuleHandleW(name);
    require(module && GetModuleFileNameW(module, file, 32768), "Missing runtime module");
    return QFileInfo(QString::fromWCharArray(file)).canonicalFilePath();
}
QByteArray rgbHash(const QImage& image)
{
    const auto rgb = image.convertToFormat(QImage::Format_RGB888);
    QCryptographicHash hash(QCryptographicHash::Sha256);
    for (int y = 0; y < rgb.height(); ++y)
        hash.addData(QByteArrayView(reinterpret_cast<const char*>(rgb.constScanLine(y)), rgb.width() * 3));
    return hash.result().toHex();
}
// Nine high-contrast cells carry the original video ID and frame number.
int frameCode(const QImage& image)
{
    if (image.isNull()) return -1;
    int code = 0;
    for (int bit = 0; bit < 9; ++bit) {
        const auto color = image.pixelColor((16 + bit * 34) * image.width() / 320, 12 * image.height() / 180);
        const int level = qGray(color.rgb());
        if (level > 192) code |= 1 << bit;
        else if (level >= 64) return -1;
    }
    return code;
}
void buildProject(const QDir& dir)
{
    const QStringList names{"pcm.mkv", "aac.mp4", "bed.mp3"};
    QStringList paths;
    const QString inputFolder = dir.exists("original") ? "original/" : "media/";
    for (const auto& name : names) paths << dir.filePath(inputFolder + name);
    Editor importer;
    importer.importFiles(paths);
    until([&] { return !importer.importing(); }, "three imports");
    Project p = importer.project();
    require(p.assets.size() == 3 && p.clips.empty(), "Unexpected import result");
    auto insert = [&](int index, int at, int sourceIn, int duration, std::optional<Track> track) {
        const auto& asset = p.assets.at(index);
        require(QFileInfo(asset.path).fileName() == names[index], "Wrong import order");
        const auto clip = p.insert(asset.id, {at}, track, asset.audioIndex());
        p.trim(clip, {at + sourceIn}, {at + sourceIn + duration});
        p.move(clip, {at});
    };
    insert(0, 0, 11, 45, Track::Video);
    insert(1, 45, 19, 45, Track::Video);
    insert(0, 90, 67, 30, Track::Video);
    insert(2, 24, 13, 81, std::nullopt);
    const RangeTarget target{RangeScope::Sequence, Track::Video, {}, {}};
    p.selectRange({{15}, {112}}, target);
    p.saveRange(target, "跨切点导出 15–112");
    p.range.reset();
    require(p.length().value == 120 && p.clips.size() == 7, "Wrong mixed timeline");
    p.save(dir.filePath("mixed.json"));
}
void seek(Editor& editor, VideoSurface& surface, int at)
{
    auto* timeline = editor.findChild<Timeline*>();
    require(timeline != nullptr, "Missing timeline");
    const int x = timeline->framePoint(at, 0).x();
    require(x >= 100 && x < timeline->viewport()->width(), "Target outside ruler");
    QTest::mouseClick(timeline->viewport(), Qt::LeftButton, Qt::NoModifier, {x, 8});
    until([&] { return surface.presentedPosition() == at && !surface.updating() && !surface.frameImage().isNull(); },
          QString("program frame %1").arg(at));
}
QJsonObject pausedPictures(Editor& editor, VideoSurface& surface, const QDir& dir, const QString& phase)
{
    QJsonObject rows;
    for (const int frame : sampleFrames) {
        seek(editor, surface, frame);
        const auto image = surface.frameImage();
        rows[QString::number(frame)] = QJsonObject{{"sourceCode", frameCode(image)}, {"rgb", QString::fromLatin1(rgbHash(image))}};
        if (frame == 44 || frame == 45 || frame == 89 || frame == 90)
            require(image.save(dir.filePath(QString("%1-%2.png").arg(phase).arg(frame))), "Cannot save cut picture");
    }
    return rows;
}
QJsonObject play(Editor& editor, VideoSurface& surface, const QDir& dir, const QString& phase)
{
    seek(editor, surface, playbackStart);
    auto* button = control<QPushButton>(editor, "playPause");
    QJsonObject pictures;
    QMap<int,QImage> boundaryImages;
    const quint64 pausedVersion = editor.previewRequestVersion();
    const auto connection = QObject::connect(&surface, &VideoSurface::framePresented, &editor,
        [&](int position, quint64 version, quint64) {
            if (version <= pausedVersion || position < playbackStart || position >= playbackEnd) return;
            const auto image = surface.frameImage();
            pictures[QString::number(position)] = frameCode(image);
            for (int cut : {24,45,90,105})
                if (position == cut - 1 || position == cut) boundaryImages.insert(position,image);
        });
    auto disconnect = qScopeGuard([&] { QObject::disconnect(connection); });
    {
        std::lock_guard guard(device.lock);
        device.limit = wantedSamples; device.samples = 0; device.first = -1; device.continuous = true; device.armed = true;
    }
    auto disarm = qScopeGuard([] { std::lock_guard guard(device.lock); device.armed = false; });
    button->click();
    until([&] {
        std::lock_guard guard(device.lock);
        return device.samples == wantedSamples && surface.presentedPosition() >= playbackEnd - 1;
    }, "continuous program playback", 30000);
    if (surface.presentedPosition() < editor.project().length().value - 1) button->click();
    std::lock_guard guard(device.lock);
    writeFile(dir.filePath(phase + "-device.s16"), QByteArrayView(reinterpret_cast<const char*>(device.pcm.data()), sizeof(device.pcm)));
    QJsonObject hashes;
    for (auto it=boundaryImages.cbegin(); it!=boundaryImages.cend(); ++it)
        hashes[QString::number(it.key())] = QString::fromLatin1(rgbHash(it.value()));
    return {{"firstSample", device.first}, {"samples", device.samples}, {"contiguous", device.continuous},
            {"pictures", pictures}, {"boundaryRgb", hashes}};
}
void startRangeExport(Editor& editor, const QString& path, Range span, SavedRangeId id)
{
    auto* timeline = editor.findChild<Timeline*>();
    timeline->rangeLinePicked(id);
    control<QPushButton>(editor, "openExport")->click();
    auto* range = control<QCheckBox>(editor, "exportRange");
    require(range->isEnabled(), "Saved export range unavailable");
    range->setChecked(true);
    require(control<QLabel>(editor,"exportSummary")->text().contains(QString("[%1, %2)").arg(span.start.value).arg(span.end.value)), "Wrong export range in dialog");
    auto* format = control<QComboBox>(editor, "exportFormat");
    format->setCurrentIndex(format->findData("mp4"));
    control<QLineEdit>(editor,"exportPath")->setText(path);
    control<QPushButton>(editor,"startExport")->click();
}
void exportRange(Editor& editor, const QString& path, Range span = {{15},{112}}, SavedRangeId id = {})
{
    startRangeExport(editor,path,span,id.isNull()?editor.project().savedRanges.front().id:id);
    auto* notice = control<QLabel>(editor,"exportNotice");
    until([&] {return QFileInfo::exists(path) || notice->text().contains("失败");}, "range export", 120000);
    require(QFileInfo(path).size() > 0, "Range export failed: " + notice->text());
    until([&] { return notice->text().contains("导出完成"); }, "validated export", 10000);
    control<QDialog>(editor,"exportDialog")->close();
}
QJsonObject sourceColorProbe(const Project& project)
{
    QJsonObject result;
    for (const auto& asset : project.assets) {
        if (asset.videoIndex() < 0) continue;
        const auto& stream = asset.stream(asset.videoIndex());
        const auto name = QFileInfo(asset.path).fileName();
        const bool mirrored = name == "aac.mp4";
        QJsonObject sizes;
        for (int width : {stream.width,960}) {
            auto graph = sourceGraph(asset.path);
            configureVideoColor(*graph->root,stream);
            graph->root->seek(mirrored ? 19 : 55);
            auto frame = std::unique_ptr<Mlt::Frame>(graph->root->get_frame());
            require(frame && frame->is_valid(), "Missing source color probe frame");
            frame->set("consumer.rescale","bilinear");
            auto format = mlt_image_rgb;
            int w = width, h = width * 9 / 16;
            auto* pixels = frame->get_image(format,w,h);
            require(pixels && format == mlt_image_rgb && w == width && h == width * 9 / 16,
                    "Unexpected source color probe image size");
            // Both coordinates are inside the same uniform red bar on the two mirrored clips.
            const auto* rgb = pixels + ((h * 66 / 90) * w + w * (mirrored ? 148 : 8) / 160) * 3;
            sizes[QString::number(width)] = QJsonArray{rgb[0],rgb[1],rgb[2]};
            sizes[QString("properties%1").arg(width)] = QJsonObject{{"colorspace",frame->get_int("colorspace")},
                {"fullRange",frame->get_int("full_range")},{"profileColorspace",graph->profile.colorspace()}};
        }
        result[name] = sizes;
    }
    return result;
}
void waitForPicture(VideoSurface& surface, int frame)
{
    until([&] { return surface.presentedPosition() == frame && !surface.updating() && !surface.frameImage().isNull(); },
          QString("monitor frame %1").arg(frame));
}
QImage monitorWindow(Editor& editor, VideoSurface& surface, int expectedCode)
{
    const auto image = surface.frameImage();
    // Grab just the displayed video rectangle from the real RDP window after Qt has painted it.
    const QSize display = image.size().scaled(surface.size(),Qt::KeepAspectRatio);
    const QPoint corner = surface.mapTo(&editor,QPoint{(surface.width()-display.width())/2,(surface.height()-display.height())/2});
    QImage screenImage;
    until([&] {
        screenImage=editor.screen()->grabWindow(editor.winId(),corner.x(),corner.y(),display.width(),display.height()).toImage();
        return !screenImage.isNull() && (expectedCode < 0 || frameCode(screenImage)==expectedCode);
    },"RDP window displayed the requested source frame",5000);
    return screenImage;
}
void saveMonitorPixels(Editor& editor, VideoSurface& surface, const QString& stem, int expectedCode, QSize size)
{
    const auto image = surface.frameImage();
    require(image.size() == size && (expectedCode < 0 || frameCode(image) == expectedCode),
            "Wrong monitor image or source frame");
    require(image.save(stem + ".png"), "Could not save painted monitor image");
    require(monitorWindow(editor,surface,expectedCode).save(stem+"-screen.png"),"Could not save the RDP monitor pixels");
}
void saveColorPictures(Editor& editor, VideoSurface& surface, const QDir& out, const QString& monitor,
                       int projectFrame, int monitorFrame, int expectedCode, QSize captureSize)
{
    waitForPicture(surface, monitorFrame);
    const auto stem = out.filePath(QString("%1-%2").arg(monitor).arg(projectFrame));
    saveMonitorPixels(editor,surface,stem,expectedCode,{960,540});
    QSignalSpy captured(&editor, &Editor::frameCaptured);
    const auto path = stem + "-capture.png";
    editor.captureCurrentFrame(path);
    until([&] { return !captured.empty(); }, "full-size PNG capture");
    const auto event = captured.takeFirst();
    require(event[1].toString().isEmpty() && QFileInfo(event[0].toString()) == QFileInfo(path)
            && event[3].toInt() == monitorFrame, "Screenshot failed or used the wrong frame: " + event[1].toString());
    const QImage png(path);
    require(png.size() == captureSize && png.colorSpace() == bt709ImageColorSpace()
            && (expectedCode < 0 || frameCode(png) == expectedCode),
            "Wrong screenshot size, color profile or source frame");
}
QJsonObject rgbScalerControl()
{
    // Feed swscale an already decoded, uniform RGB frame; no codec, MLT graph or Qt scaling participates.
    constexpr int w=320, h=180, scaledW=960, scaledH=540;
    std::vector<uint8_t> input(w*h*3+64), output(scaledW*scaledH*3+64);
    for (int i=0; i<w*h; ++i) input[3*i]=253;
    const uint8_t* src[4]{input.data()};
    uint8_t* dst[4]{output.data()};
    const int srcStride[4]{3*w}, dstStride[4]{3*scaledW};
    QJsonObject colors;
    struct Variant { const char* name; int inputTable; };
    for (const Variant variant : {Variant{"defaultRgbResize",-1}, {"bt709ToBt709",SWS_CS_ITU709},
                                   {"rgbDefaultToBt709",SWS_CS_DEFAULT}}) {
        const int flags=SWS_BILINEAR|SWS_FULL_CHR_H_INP|SWS_FULL_CHR_H_INT|SWS_ACCURATE_RND;
        auto* context=sws_getContext(w,h,AV_PIX_FMT_RGB24,scaledW,scaledH,AV_PIX_FMT_RGB24,flags,nullptr,nullptr,nullptr);
        require(context != nullptr,"Cannot create RGB scaler control");
        auto release=qScopeGuard([&]{sws_freeContext(context);});
        if (variant.inputTable >= 0) {
            const int* in=sws_getCoefficients(variant.inputTable);
            const int* out=sws_getCoefficients(SWS_CS_ITU709);
            require(sws_setColorspaceDetails(context,in,1,out,0,0,1<<16,1<<16)>=0,"Cannot set test matrix");
        }
        require(sws_scale(context,src,srcStride,0,h,dst,dstStride)==scaledH,"Incomplete RGB scaler control");
        const auto* rgb=output.data()+3*((scaledH/2)*scaledW+scaledW/2);
        colors[variant.name]=QJsonArray{rgb[0],rgb[1],rgb[2]};
    }
    return colors;
}
void checkPreviewColor(const QDir& out, const QString& projectFile, QJsonObject& report)
{
    struct CutPoint { int program, source; bool mp4; };
    const std::array<CutPoint,4> points{{{44,55,false}, {45,19,true}, {89,63,true}, {90,67,false}}};
    Editor editor;
    editor.showMaximized();
    editor.raise();
    require(QTest::qWaitForWindowExposed(&editor,10000), "RDP editor is not exposed");
    editor.openProject(projectFile);
    require(editor.project().length().value == 120 && editor.project().savedRanges.size() == 1,
            "Expected the saved 120-frame mixed project");
    auto* monitor = editor.findChild<VideoSurface*>();
    require(monitor != nullptr, "Missing monitor surface");
    auto& surface = *monitor;
    waitForPicture(surface,0);
    for (const auto& point : points) {
        seek(editor,surface,point.program);
        saveColorPictures(editor,surface,out,"program",point.program,point.program,
                          point.source + (point.mp4 ? 256 : 0),{1920,1080});
    }

    auto* bin = control<QListWidget>(editor,"videoAssets");
    for (bool mp4 : {false,true}) {
        const auto name = mp4 ? QStringLiteral("aac.mp4") : QStringLiteral("pcm.mkv");
        QListWidgetItem* item = nullptr;
        QSize nativeSize;
        for (int i=0; i<bin->count(); ++i) {
            const auto* candidate = bin->item(i);
            const auto& asset = editor.project().asset(QUuid(candidate->data(Qt::UserRole).toString()));
            if (QFileInfo(asset.path).fileName() == name) {
                const auto& video = asset.stream(asset.videoIndex());
                nativeSize = QSize(video.width,video.height);
                item = bin->item(i);
                break;
            }
        }
        require(item != nullptr, "Missing source video: " + name);
        bin->setCurrentItem(item);
        control<QPushButton>(editor,"sourceMonitor")->click();
        waitForPicture(surface,0);
        int position = 0;
        for (const auto& point : points) {
            if (point.mp4 != mp4) continue;
            // The source monitor's transport advances independently of the program ruler.
            auto* next = control<QPushButton>(editor,"nextFrame");
            while (position < point.source) { next->click(); ++position; }
            saveColorPictures(editor,surface,out,"source",point.program,point.source,
                              point.source + (mp4 ? 256 : 0),nativeSize);
        }
        control<QPushButton>(editor,"programMonitor")->click();
        waitForPicture(surface,90);
    }
    exportRange(editor,out.filePath("range.mp4"));
    report["sourceRgbAtNativeAndPreviewSize"] = sourceColorProbe(editor.project());
    report["rgbScalerControl"]=rgbScalerControl();
    editor.close();
    until([&] { return !editor.isVisible(); }, "release color-check editor");
}
Asset probeColorFixture(const QString& path)
{
    Probe probe(path);
    std::optional<Asset> asset;
    QString error;
    QObject::connect(&probe,&Probe::ready,[&](Asset value){asset=std::move(value);});
    QObject::connect(&probe,&Probe::failed,[&](QString reason){error=reason;});
    probe.start();
    until([&]{return asset.has_value() || !error.isEmpty();},"probe replacement fixture");
    require(asset.has_value(),"Replacement probe failed: "+error);
    return *asset;
}

template<class Op>
QString requireColorRejection(const QString& name,const QString& text,const QString& action,Op open)
{
    QString reason;
    try { open(); } catch (const std::exception& e) { reason=QString::fromUtf8(e.what()); }
    require(reason.contains(text) && reason.contains(action),name+" unexpected color diagnostic: "+reason);
    return reason;
}

void checkMissingColorMetadata(const QDir& dir,QJsonObject& report)
{
    const auto project=Project::load(dir.filePath("mixed.json"));
    const auto& asset=project.assets.at(0);
    require(asset.videoIndex()>=0,"Missing video for the old module check");
    QJsonObject failures;
    auto check=[&](const QString& name,auto open) {
        failures[name]=requireColorRejection(name,"未提供原始色彩标记","mltavformat",open);
    };
    check("source",[&]{sourcePreviewGraph(asset,asset.audioIndex(),true);});
    check("program",[&]{projectPreviewGraph(project,true);});
    check("nativeCapture",[&]{captureImage({{},asset,{0},"legacy reader"});});
    check("export",[&]{projectGraph(project,false);});
    report["rejections"]=failures;
}

void replaceInPlace(const QString& active, const QString& replacement)
{
    const auto path=QDir::toNativeSeparators(active).toStdWString();
    WIN32_FILE_ATTRIBUTE_DATA before{},after{};
    require(GetFileAttributesExW(path.c_str(),GetFileExInfoStandard,&before),"Cannot read original write time");
    QFile src(replacement), dst(active);
    require(src.open(QIODevice::ReadOnly) && dst.open(QIODevice::ReadWrite),"Cannot open private source for replacement");
    const auto bytes=src.readAll();
    require(!bytes.isEmpty() && dst.size()==bytes.size(),"Test requires equal-size media files");
    require(dst.write(bytes)==bytes.size() && dst.flush(),"Could not overwrite private source");
    const auto handle=reinterpret_cast<HANDLE>(_get_osfhandle(dst.handle()));
    require(SetFileTime(handle,nullptr,nullptr,&before.ftLastWriteTime),"Cannot restore original write time");
    dst.close();
    src.close();
    require(GetFileAttributesExW(path.c_str(),GetFileExInfoStandard,&after)
            && before.nFileSizeHigh==after.nFileSizeHigh && before.nFileSizeLow==after.nFileSizeLow
            && CompareFileTime(&before.ftLastWriteTime,&after.ftLastWriteTime)==0,
            "Replacement changed file size or native 100 ns write time");
}

void checkStaleColor(const QDir& dir, QJsonObject& report)
{
    constexpr int at=55;
    struct Replacement { QString direction, original, replacement; bool live; };
    const std::array<Replacement,6> cases{{
        {"601-to-709","media/pcm.mkv","retag709.mkv",false},
        {"709-to-601","retag709.mkv","media/pcm.mkv",false},
        {"primaries-to-smpte","retag709.mkv","primaries.mkv",true},
        {"primaries-to-709","primaries.mkv","retag709.mkv",true},
        {"range-to-full","retag709.mkv","full.mkv",true},
        {"range-to-limited","full.mkv","retag709.mkv",true}
    }};
    const Range span{{54},{57}};
    for (const auto& check : cases) {
        const QString direction=check.direction;
        require(dir.mkdir(direction),"Replacement test directory already exists");
        QDir scratch(dir.filePath(direction));
        const auto active=scratch.filePath("active.mkv"), saved=scratch.filePath("project.json");
        const auto replacement=dir.filePath(check.replacement);
        const auto original=dir.filePath(check.original);
        require(QFile::copy(original,active),"Cannot copy private source");
        const auto old=probeColorFixture(active);
        auto expected=probeColorFixture(replacement);
        auto native=[&](const Asset& a){return captureImage({{},a,{at},direction});};
        const auto correct=native(expected);
        auto originalReference=old;
        originalReference.path=original;
        require(frameCode(correct)==at && rgbHash(correct)!=rgbHash(native(originalReference)),
                "Retagged fixture does not distinguish native captures");

        Project project;
        project.assets.push_back(old);
        project.insert(old.id,{0},Track::Video,old.audioIndex());
        const RangeTarget target{RangeScope::Sequence, Track::Video, {}, {}};
        project.selectRange(span,target);
        project.saveRange(target,"Check relocated color");
        project.range.reset();
        project.save(saved);

        Editor editor;
        editor.showMaximized();
        editor.raise();
        require(QTest::qWaitForWindowExposed(&editor,10000),"Relocation editor not exposed");
        auto* surface=editor.findChild<VideoSurface*>();
        require(surface,"Missing relocation monitor");
        const bool liveSource = direction == "range-to-full" || direction == "primaries-to-709";
        auto showSourceAt = [&](int first) {
            auto* bin=control<QListWidget>(editor,"videoAssets");
            require(bin->count()==1,"Wrong relocation source bin");
            bin->setCurrentRow(0);
            control<QPushButton>(editor,"sourceMonitor")->click();
            waitForPicture(*surface,first);
            auto* next=control<QPushButton>(editor,"nextFrame");
            for (int i=first;i<at;++i) next->click();
            waitForPicture(*surface,at);
        };
        if (check.live) {
            editor.openProject(saved);
            waitForPicture(*surface,0);
            seek(editor,*surface,at);
            if (liveSource) showSourceAt(0);
            require(frameCode(surface->frameImage())==at,"Wrong frame before replacement");
            // FFmpeg may hold the private copy open without delete sharing on Windows.
            // Write the replacement to the same file while paused, finishing before processing Qt events.
            replaceInPlace(active,replacement);
            auto* notice=control<QLabel>(editor,"operationNotice");
            until([&]{return surface->frameImage().isNull() && notice->text().contains("色彩标记")
                             && notice->text().contains("定位");},"automatic color mismatch on the open monitor");
        } else {
            require(QFile::remove(active) && QFile::copy(replacement,active),"Could not replace private source");
            editor.openProject(saved);
        }
        QJsonObject failures;
        auto mustReject=[&](const QString& name, auto open){
            failures[name]=requireColorRejection(direction+" "+name,"色彩标记","定位",open);
        };
        mustReject("source",[&]{sourcePreviewGraph(old,old.audioIndex(),true);});
        mustReject("program",[&]{projectPreviewGraph(project,true);});
        mustReject("export",[&]{projectGraph(project,false);});
        mustReject("nativeCapture",[&]{native(old);});

        require(editor.project().asset(old.id)==old,"Color mismatch modified the saved asset before relocation");
        expected.id=old.id;
        expected.path=old.path;
        editor.relocateAsset(old.id,active);
        until([&]{return editor.project().asset(old.id)==expected;},"same-path color relocation");
        waitForPicture(*surface,check.live ? at : 0);
        if (liveSource) {
            control<QPushButton>(editor,"programMonitor")->click();
            waitForPicture(*surface,at);
        }
        if (!check.live) seek(editor,*surface,at);
        const auto program=surface->frameImage();
        require(frameCode(program)==at && rgbHash(native(editor.project().asset(old.id)))==rgbHash(correct),
                "Same-path relocation did not recover the fresh source frame");
        int peak=0;
        for (int y : {66,75}) for (int x : {8,40,68,94,118,148}) {
            const auto a=correct.pixelColor(x*correct.width()/160,y*correct.height()/90);
            const auto b=program.pixelColor(x*program.width()/160,y*program.height()/90);
            peak=std::max({peak,std::abs(a.red()-b.red()),std::abs(a.green()-b.green()),std::abs(a.blue()-b.blue())});
        }
        require(peak<=3,direction+" relocated program color differs from fresh source");
        const auto actions=editor.findChildren<QAction*>();
        const auto save=std::find_if(actions.begin(),actions.end(),[](const QAction* a){return a->shortcut()==QKeySequence::Save;});
        require(save!=actions.end(),"Save action missing");
        (*save)->trigger();
        require(Project::load(saved)==editor.project(),"Recovered metadata was not persisted");
        if (check.live) {
            saveColorPictures(editor,*surface,scratch,"program",at,at,at,{1920,1080});
            showSourceAt(liveSource ? at : 0);
            const auto& video=expected.stream(expected.videoIndex());
            saveColorPictures(editor,*surface,scratch,"source",at,at,at,{video.width,video.height});
            control<QPushButton>(editor,"programMonitor")->click();
            waitForPicture(*surface,at);
            exportRange(editor,scratch.filePath("range.mp4"),span);
        }
        editor.close();
        until([&]{return !editor.isVisible();},"release relocated editor");
        report[direction]=QJsonObject{{"rejections",failures},{"sourceFrame",at},{"openMonitorDetected",check.live},
                                     {"preservedSizeAndNativeWriteTime",check.live},
                                     {"monitorDuringReplacement",check.live ? (liveSource ? "source" : "program") : "closed"},
                                     {"programMaxChannelError",peak},
                                     {"freshCaptureSha256",QString::fromLatin1(rgbHash(correct))}};
    }
}

QByteArray fileDigest(const QString& path)
{
    QFile file(path);
    QCryptographicHash hash(QCryptographicHash::Sha256);
    require(file.open(QIODevice::ReadOnly) && hash.addData(&file),"Cannot hash " + path);
    return hash.result().toHex();
}

QJsonObject completedExport(QLabel& notice, const QString& target, const QString& status)
{
    const QString prefix = QStringLiteral("诊断记录：");
    require(notice.toolTip().startsWith(prefix),"Missing final export diagnostic");
    QFile file(notice.toolTip().sliced(prefix.size()));
    require(file.open(QIODevice::ReadOnly),"Cannot open export diagnostic");
    const auto trace = QJsonDocument::fromJson(file.readAll()).object();
    require(trace["status"]==status && QFileInfo(trace["target"].toString())==QFileInfo(target)
            && !trace["retainedStagedFile"].toBool(true)
            && !QFileInfo::exists(QFileInfo(trace["staged"].toString()).absolutePath()),
            "Unexpected export result or retained task directory: " + notice.text());
    return trace;
}

void checkExportSourceChange(const QDir& dir, QJsonObject& report)
{
    const auto active = dir.filePath("active.mkv"), oldPath = dir.filePath("old.mkv");
    const auto newPath = dir.filePath("new.mkv"), saved = dir.filePath("project.json");
    require(QFile::copy(oldPath,active),"Cannot prepare source at the replaceable path");
    const auto old = probeColorFixture(active), idle = probeColorFixture(oldPath);
    auto expected = probeColorFixture(newPath);
    expected.id = old.id;
    expected.path = old.path;
    require(old.stream(old.videoIndex()).primaries != expected.stream(expected.videoIndex()).primaries,
            "Replacement metadata does not distinguish relocation");
    Project project;
    project.assets = {old,idle};
    constexpr int framesPerClip = 3600, repetitions = 8;
    for (int i=0; i<repetitions; ++i)
        project.insert(old.id,{i*framesPerClip},Track::Video,old.audioIndex());
    require(project.length().value == framesPerClip*repetitions
            && project.clips.size()==2*repetitions,"Expected a 16-minute linked A/V sequence");
    const Range previous{{0},{15}}, span{{15},{framesPerClip*repetitions-15}};
    const RangeTarget target{RangeScope::Sequence,Track::Video,{},{}};
    project.selectRange(previous,target);
    project.saveRange(target,"Previous export");
    project.selectRange(span,target);
    const auto selected = project.saveRange(target,"Long export");
    project.range.reset();
    project.save(saved);

    Editor editor;
    editor.showMaximized();
    require(QTest::qWaitForWindowExposed(&editor,10000),"Export editor was not exposed");
    editor.openProject(saved);
    auto* surface = editor.findChild<VideoSurface*>();
    require(surface,"Missing export editor monitor");
    waitForPicture(*surface,0);
    const auto previousFile = dir.filePath("previous.mp4"), output = dir.filePath("protected.mp4");
    const auto retry = dir.filePath("retry.mp4");
    exportRange(editor,previousFile,previous);
    auto* notice = control<QLabel>(editor,"exportNotice");
    completedExport(*notice,previousFile,"success");
    const auto previousHash = fileDigest(previousFile);

    // Keep preview on a different asset. A preview notification alone cannot pass this test.
    auto* bin = control<QListWidget>(editor,"videoAssets");
    QListWidgetItem* idleItem = nullptr;
    for (int i = 0; i < bin->count(); ++i)
        if (QUuid(bin->item(i)->data(Qt::UserRole).toString()) == idle.id) idleItem = bin->item(i);
    require(idleItem,"Missing idle library source");
    bin->setCurrentItem(idleItem);
    control<QPushButton>(editor,"sourceMonitor")->click();
    waitForPicture(*surface,0);
    auto* progress = control<QProgressBar>(editor,"exportProgress");
    startRangeExport(editor,output,span,selected);
    until([&]{return progress->value()>=1 || notice->text().contains("失败");},"active long encoder",30000);
    require(notice->text()=="正在编码" && progress->value()<90,"No live encoder before replacement: " + notice->text());
    QElapsedTimer liveEncode;
    liveEncode.start();
    report["firstObservedPositiveEncoderProgress"] = progress->value();
    const int beforeOtherWrite = progress->value();
    report["progressWhenProtectedFilmAppeared"] = beforeOtherWrite;
    // A valid film appears at the initially free target while the current job owns its staged file.
    require(QFile::copy(previousFile,output),"Could not put an existing film at the target");
    writeFile(dir.filePath("unrelated.txt"),"sibling write");
    until([&]{return progress->value()>beforeOtherWrite || notice->text()!="正在编码";},"continued encoding after unrelated writes");
    require(notice->text()=="正在编码" && progress->value()<90,"Unrelated files interrupted the encoder");
    until([&]{return liveEncode.elapsed()>=60000 || notice->text()!="正在编码";},"one minute of actual encoding",75000);
    require(notice->text()=="正在编码" && progress->value()>beforeOtherWrite && progress->value()<90,
            "Encoder did not sustain the long export up to replacement: "+notice->text());
    report["positiveEncoderProgressToWriteMs"] = liveEncode.elapsed();
    report["progressBeforeReplacement"] = progress->value();
    const auto previousTooltip = notice->toolTip();
    QElapsedTimer stopping;
    stopping.start();
    replaceInPlace(active,newPath);
    report["preservedSizeAndNativeWriteTime"] = true;
    report["writeElapsedMs"] = stopping.elapsed();
    until([&]{return notice->toolTip()!=previousTooltip;},"source change final result: " + output,5000);
    report["replaceToStoppedMs"] = stopping.elapsed();
    require(notice->text().contains("素材") && notice->text().contains("重新定位"),"Unclear source-change diagnostic: " + notice->text());
    const auto trace = completedExport(*notice,output,"source_changed");
    require(trace["terminatedPhase"]=="encode" && QFileInfo(trace["sourceChangedPath"].toString())==QFileInfo(active),
            "Source change trace lacks the referenced path or encoding phase");
    require(previousHash==fileDigest(output) && previousHash==fileDigest(previousFile),"Existing film changed");
    report["previousSha256"] = QString::fromLatin1(previousHash);
    report["cancelledTrace"] = trace["taskId"];
    report["notice"] = notice->text();
    report["idleMonitorFrameCode"] = frameCode(surface->frameImage());
    require(report["idleMonitorFrameCode"].toInt()==0 && editor.project().asset(old.id)==old,
            "The unrelated monitor or project metadata changed during abort");
    control<QDialog>(editor,"exportDialog")->close();

    editor.relocateAsset(old.id,active);
    until([&]{return editor.project().asset(old.id)==expected;},"same-path relocation after stopping");
    control<QPushButton>(editor,"programMonitor")->click();
    waitForPicture(*surface,0);
    seek(editor,*surface,55);
    require(frameCode(surface->frameImage())==256+55,"Wrong relocated program frame");
    const auto actions = editor.findChildren<QAction*>();
    const auto save = std::find_if(actions.begin(),actions.end(),[](const QAction* a){return a->shortcut()==QKeySequence::Save;});
    require(save!=actions.end(),"Missing project Save action");
    (*save)->trigger();
    require(Project::load(saved)==editor.project(),"Relocated project was not saved");

    startRangeExport(editor,retry,span,selected);
    until([&]{return notice->text().contains("导出完成") || notice->text().contains("失败")
                  || notice->text().contains("重新定位");},"long relocated retry",600000);
    require(notice->text().contains("导出完成"),"Relocated retry failed: "+notice->text());
    const auto committed = completedExport(*notice,retry,"success");
    require(previousHash==fileDigest(output),"Relocated retry changed the protected film");
    report["retryTrace"] = committed["taskId"];
    report["retryTotalMs"] = committed["totalMs"];
    report["retryRange"] = committed["range"];
    control<QDialog>(editor,"exportDialog")->close();
    editor.close();
    until([&]{return !editor.isVisible();},"close export-change editor");
}

constexpr Range mixedAssetSpan{{150},{1650}};

Project mixedAssetProject(const QString& platePath, const QString& bedPath, const QString& cardPath)
{
    const auto plate = probeColorFixture(platePath);
    const auto bed = probeColorFixture(bedPath);
    const auto card = probeColorFixture(cardPath);
    require(plate.videoIndex() >= 0 && plate.audioIndex() >= 0 && !bed.hasVideo()
            && bed.audioIndex() >= 0 && card.isImage(), "Wrong mixed asset types");
    Project p;
    p.assets = {plate,bed,card};
    const auto video = p.insert(plate.id,{0},Track::Video,-1);
    p.split(video,{1200});
    p.trim(video,{0},{600});
    p.insert(plate.id,{0},Track::Original,plate.audioIndex());
    const auto image = p.insert(card.id,{600},Track::Video,-1);
    p.trim(image,{600},{1200});
    p.insert(bed.id,{300},std::nullopt,bed.audioIndex());
    require(p.clips.size()==5 && p.length().value==1800,"Unexpected mixed asset timeline");
    const RangeTarget all{RangeScope::Sequence,Track::Video,{},{}};
    p.selectRange(mixedAssetSpan,all);
    p.saveRange(all,"Mixed assets 150–1650");
    p.range.reset();
    return p;
}

// Compare the interior of both solid areas. The source reference was independently
// opened at the immutable fixture path and the monitor uses the active project path.
int cardPatchError(const QImage& program, const QImage& reference)
{
    require(!program.isNull() && !reference.isNull(),"Missing still image for patch comparison");
    int error = 0;
    for (const int x : {1,3}) {
        const auto p = program.pixelColor(program.width()*x/4,program.height()/2);
        const auto r = reference.pixelColor(reference.width()*x/4,reference.height()/2);
        error = std::max({error,std::abs(p.red()-r.red()),std::abs(p.green()-r.green()),std::abs(p.blue()-r.blue())});
    }
    return error;
}

QAction& editAction(Editor& editor, QKeySequence shortcut)
{
    for (auto* action : editor.findChildren<QAction*>())
        if (action->shortcut()==shortcut) return *action;
    throw std::runtime_error("Missing editor shortcut: "+shortcut.toString().toStdString());
}

struct Reprobe {
    std::optional<Asset> asset;
    QString error;
};

Reprobe relocate(Editor& editor,const Asset& original,const QString& path)
{
    const auto previous=editor.findChildren<Probe*>(QString(),Qt::FindDirectChildrenOnly);
    editor.relocateAsset(original.id,path);
    auto probes=editor.findChildren<Probe*>(QString(),Qt::FindDirectChildrenOnly);
    for (auto* earlier : previous) probes.removeAll(earlier);
    require(probes.size()==1,"Expected one new editor relocation probe");
    Reprobe result;
    QObject receiver;
    QObject::connect(probes.front(),&Probe::ready,&receiver,[&](Asset a){a.id=original.id;result.asset=std::move(a);});
    QObject::connect(probes.front(),&Probe::failed,&receiver,[&](const QString& msg){result.error=msg;});
    until([&]{return result.asset.has_value() || !result.error.isEmpty();},"editor relocation result");
    return result;
}

Project persistentProject(const Editor& editor)
{
    auto result=editor.project();
    result.range.reset(); // The active selection is transient; saved ranges are persistent.
    return result;
}

struct PendingEdits {
    Project trimmed, kept, redo;
};

PendingEdits makePendingEdits(Editor& editor,Timeline& timeline)
{
    const auto& clips=editor.project().clips;
    const auto tail=std::find_if(clips.begin(),clips.end(),[](const Clip& clip){
        return clip.track==Track::Video && clip.start.value==1200;
    });
    require(tail!=clips.end(),"Missing final video clip");
    const auto tailId=tail->id;
    timeline.trimmed(tailId,1200,1790); // The edit is deliberately outside the exported range.
    PendingEdits edits;
    edits.trimmed=persistentProject(editor);
    require(edits.trimmed.clip(tailId).end().value==1790,"Unsaved clip trim did not reach project");
    timeline.markerAdded(900,-1);
    edits.kept=persistentProject(editor);
    timeline.markerAdded(1100,-1);
    edits.redo=persistentProject(editor);
    editAction(editor,QKeySequence::Undo).trigger();
    require(edits.kept.markers.size()==1 && edits.redo.markers.size()==2 && persistentProject(editor)==edits.kept
            && editor.windowTitle().startsWith('*'),"Missing unsaved edits or redo entry");
    return edits;
}

QJsonObject rejectAndRecover(Editor& editor,const PendingEdits& edits,const QDir& scratch,
                             const Asset& original,bool audio,const QString& invalid,const QString& replacement,
                             const QByteArray& savedHash,const QString& baseline,const QByteArray& movieHash)
{
    const auto active=original.path, saved=scratch.filePath("project.json"), output=scratch.filePath("protected.mp4");
    const auto before=editor.project();
    require(persistentProject(editor)==edits.kept && before.asset(original.id)==original,
            "Invalid replacement modified the project before relocation");
    const auto invalidHash=fileDigest(active);
    require(invalidHash==fileDigest(invalid),"Wrong invalid contents at active path");
    const auto failed=relocate(editor,original,active);
    const auto notice=control<QLabel>(editor,"operationNotice")->text();
    if(audio){
        require(failed.asset && failed.error.isEmpty() && failed.asset->duration.ticks==10*timebase
                && failed.asset->streams==original.streams,"Short WAV did not probe with the expected streams and duration");
    } else {
        require(!failed.asset && failed.error.contains("PNG") && failed.error.contains("损坏"),
                "Corrupt picture was not rejected by the PNG reader: "+failed.error);
    }
    const auto afterProjectHash=fileDigest(saved), afterFilmHash=fileDigest(output);
    require(editor.project()==before && editor.windowTitle().startsWith('*'),"Rejected relocation altered open edits");
    require(afterProjectHash==savedHash && afterFilmHash==movieHash && fileDigest(baseline)==movieHash,
            "Failed relocation changed a saved file");

    // A failed operation must leave both sides of the history cursor intact.
    auto& undo=editAction(editor,QKeySequence::Undo);
    auto& redo=editAction(editor,QKeySequence::Redo);
    redo.trigger();require(persistentProject(editor)==edits.redo,"Redo after rejection lost the pending marker");
    undo.trigger();require(persistentProject(editor)==edits.kept,"Undo after rejection selected the wrong edit");
    undo.trigger();require(persistentProject(editor)==edits.trimmed,"Rejection added a spurious undo entry");
    redo.trigger();require(persistentProject(editor)==edits.kept,"Could not restore the original unsaved edit");

    const auto badOutput=scratch.filePath("invalid.mp4");
    const auto request=editor.findChild<Export*>();
    require(request && !QFileInfo::exists(badOutput),"Invalid export target must initially be empty");
    startRangeExport(editor,badOutput,mixedAssetSpan,before.savedRanges.front().id);
    until([&]{return !request->running();},"invalid export refusal and cleanup",120000);
    const auto exportError=control<QLabel>(editor,"exportNotice")->text();
    control<QDialog>(editor,"exportDialog")->close();
    const bool refused=!QFileInfo::exists(badOutput) && !exportError.isEmpty() && !exportError.contains("导出完成");
    QJsonObject result{{"uiError",notice},{"probeError",failed.error},{"invalidExportRejected",refused},
        {"invalidExportError",exportError},{"projectFileSha256Before",QString::fromLatin1(savedHash)},
        {"projectFileSha256AfterFailure",QString::fromLatin1(afterProjectHash)},
        {"filmSha256AfterFailure",QString::fromLatin1(afterFilmHash)},{"invalidSha256",QString::fromLatin1(invalidHash)},
        {"memoryEditsPreserved",true},{"historyPreserved",true},{"requiredTicks",original.duration.ticks}};
    if(audio)result["shortSourceTicks"]=failed.asset->duration.ticks;
    writeFile(scratch.filePath("rejected.json"),QJsonDocument(result).toJson());
    require(refused,"Published invalid media after failed relocation: "+exportError);
    require(exportError.contains(audio ? QStringLiteral("时长不足") : QStringLiteral("PNG")),
            "Blocked export for an unrelated reason: "+exportError);
    completedExport(*control<QLabel>(editor,"exportNotice"),badOutput,"failed");
    require(notice.contains(QFileInfo(active).fileName())
            && notice.contains(audio?QStringLiteral("时长"):QStringLiteral("损坏")),
            "Relocation error did not identify the source and cause: "+notice);
    require(fileDigest(saved)==savedHash && fileDigest(output)==movieHash && persistentProject(editor)==edits.kept,
            "Blocked export changed the saved files or the open project");
    replaceInPlace(active,replacement);
    return result;
}

void checkMixedAssetChange(const QDir& dir, QJsonObject& report,bool invalidFirst=false)
{
    const QString baseline = dir.filePath("baseline.mp4");
    const auto sourceCard = [&](const QString& file){
        return captureImage({{},probeColorFixture(dir.filePath(file)),{0},"immutable still"});
    };
    const auto oldCard = sourceCard("card-old.png"), newCard = sourceCard("card-new.png");
    require(cardPatchError(oldCard,newCard)>80,"Picture versions too similar");
    QByteArray baselineHash;
    for (const auto& kind : {QStringLiteral("audio"),QStringLiteral("image")}) {
        const bool audio = kind == QStringLiteral("audio");
        require(dir.mkdir(kind),"Mixed asset case already exists: "+kind);
        QDir scratch(dir.filePath(kind));
        const auto bed = scratch.filePath("bed.wav"), card = scratch.filePath("card.png");
        require(QFile::copy(dir.filePath("bed-old.wav"),bed) && QFile::copy(dir.filePath("card-old.png"),card),
                "Could not prepare isolated copies of old media");
        const auto project = mixedAssetProject(dir.filePath("plate.mkv"),bed,card);
        const auto saved = scratch.filePath("project.json");
        project.save(saved);
        const auto active = audio ? bed : card;
        const auto replacement = dir.filePath(audio ? "bed-new.wav" : "card-new.png");
        const auto& original = project.assets.at(audio ? 1 : 2);
        auto expected = probeColorFixture(replacement);
        expected.path = original.path;
        expected.id = original.id;
        require(original==expected && fileDigest(active)!=fileDigest(replacement),
                "Same-metadata fixtures must have distinct contents");

        Editor editor;
        editor.showMaximized();
        require(QTest::qWaitForWindowExposed(&editor,10000),"Mixed asset window not exposed");
        editor.openProject(saved);
        auto* surface = editor.findChild<VideoSurface*>();
        auto* timeline = editor.findChild<Timeline*>();
        require(surface && timeline,"Missing mixed asset monitor or timeline");
        waitForPicture(*surface,0);
        if (audio) {
            exportRange(editor,baseline,mixedAssetSpan);
            completedExport(*control<QLabel>(editor,"exportNotice"),baseline,"success");
            baselineHash = fileDigest(baseline);
            report["baselineSha256"] = QString::fromLatin1(baselineHash);
        }
        timeline->seek(900);
        waitForPicture(*surface,900);
        const int beforeError = cardPatchError(surface->frameImage(),oldCard);
        require(beforeError<=3,"Old active still did not reach the program monitor");

        const auto output = scratch.filePath("protected.mp4");
        auto* notice = control<QLabel>(editor,"exportNotice");
        auto* progress = control<QProgressBar>(editor,"exportProgress");
        const auto savedHash=fileDigest(saved);
        std::optional<PendingEdits> edits;
        if(invalidFirst){
            edits=makePendingEdits(editor,*timeline);
            waitForPicture(*surface,900);
        }
        startRangeExport(editor,output,mixedAssetSpan,project.savedRanges.front().id);
        until([&]{return progress->value()>=5 || notice->text().contains("失败");},"live mixed encoder",30000);
        require(notice->text()=="正在编码","No live mixed encoder: "+notice->text());
        const int protectedAt = progress->value();
        require(QFile::copy(baseline,output),"Could not put the already validated film at the target");
        // Both the external sound and the still are on screen/in the mix at this position.
        until([&]{return progress->value()>=40 || notice->text()!="正在编码";},"interior of image and audio clips",30000);
        const int replacedAt = progress->value();
        require(notice->text()=="正在编码" && replacedAt>protectedAt && replacedAt<70,
                "Replacement missed the interval in which both clips are used");
        const auto oldTooltip = notice->toolTip();
        QElapsedTimer timer;
        timer.start();
        const auto invalid=dir.filePath(audio ? "bed-short.wav" : "card-corrupt.png");
        replaceInPlace(active,invalidFirst ? invalid : replacement);
        const qint64 writeMs = timer.elapsed();
        until([&]{return notice->toolTip()!=oldTooltip;},"mixed source stop and cleanup",5000);
        const qint64 stoppedMs = timer.elapsed();
        const auto aborted = completedExport(*notice,output,"source_changed");
        require(notice->text().contains("重新定位") && aborted["terminatedPhase"]=="encode"
                && QFileInfo(aborted["sourceChangedPath"].toString())==QFileInfo(active),
                "Wrong changed asset or terminal phase: "+notice->text());
        require(fileDigest(output)==baselineHash && fileDigest(baseline)==baselineHash,
                "Previously exported movie changed during cancellation");
        control<QDialog>(editor,"exportDialog")->close();

        QJsonObject rejection;
        if(edits)rejection=rejectAndRecover(editor,*edits,scratch,original,audio,invalid,replacement,savedHash,baseline,baselineHash);

        const auto version=editor.previewRequestVersion();
        const auto reprobed=relocate(editor,original,active);
        require(reprobed.asset && *reprobed.asset==expected && editor.project().asset(original.id)==expected,
                "Wrong recovered asset or failed probe: "+reprobed.error);
        until([&]{return editor.previewRequestVersion()>version;},"rebuilt graph after relocation");
        waitForPicture(*surface,900);
        const int afterError = cardPatchError(surface->frameImage(),audio ? oldCard : newCard);
        require(afterError<=3,kind+" program still mismatch after relocation, max error "+QString::number(afterError));
        require(surface->frameImage().save(scratch.filePath("relocated-program-900.png")),
                "Could not retain the relocated program picture");

        editAction(editor,QKeySequence::Save).trigger();
        require(control<QLabel>(editor,"operationNotice")->text()=="工程已保存。","Save action did not complete");
        const auto& expectedProject=edits ? edits->kept : project;
        require(Project::load(saved)==expectedProject && persistentProject(editor)==expectedProject,
                "Saved mixed asset project differs from its edit state");
        editor.openProject(saved);
        waitForPicture(*surface,0);
        require(editor.project()==expectedProject,"Reopened mixed asset fixture lost its edits or sources");
        const auto retry = scratch.filePath("retry.mp4");
        exportRange(editor,retry,mixedAssetSpan);
        const auto committed = completedExport(*notice,retry,"success");
        require(fileDigest(output)==baselineHash && fileDigest(active)==fileDigest(replacement),
                "Retry changed the old movie or used a different active path");
        report[kind] = QJsonObject{{"protectedAtPercent",protectedAt},{"replacedAtPercent",replacedAt},
            {"writeMs",writeMs},{"replaceToStoppedMs",stoppedMs},{"preservedSizeAndNativeWriteTime",true},
            {"protectedSha256",QString::fromLatin1(baselineHash)},{"cancelledTrace",aborted["taskId"]},
            {"retryTrace",committed["taskId"]},{"retryTotalMs",committed["totalMs"]},
            {"oldProgramPatchError",beforeError},{"relocatedProgramPatchError",afterError},
            {"relocatedSameMetadata",true},{"reopened",true}};
        if(edits){
            auto metrics=report[kind].toObject();
            metrics["rejection"]=rejection;
            report[kind]=metrics;
        }
        editor.close();
        until([&]{return !editor.isVisible();},"release mixed asset editor");
    }
}


void replaceAudioFixture(const QString& active,const QString& replacement)
{
    QFile source(replacement), target(active);
    require(source.open(QIODevice::ReadOnly),"Cannot read "+replacement);
    const auto bytes=source.readAll();
    require(!bytes.isEmpty() && target.open(QIODevice::WriteOnly|QIODevice::Truncate)
            && target.write(bytes)==bytes.size() && target.flush(),"Cannot replace "+active);
    target.close();
    require(fileDigest(active)==fileDigest(replacement),"Same-path audio replacement did not reach disk");
}

QByteArray readAudioFrame(Mlt::Producer& producer, int at, mlt_audio_format requested)
{
    require(producer.seek(at)==0,"Cannot position audio reader");
    std::unique_ptr<Mlt::Frame> frame(producer.get_frame());
    require(frame && frame->is_valid(),"Missing frame while reading audio evidence");
    auto format=requested; int rate=48000, channels=2, samples=samplesPerFrame;
    const auto* pcm=static_cast<const char*>(frame->get_audio(format,rate,channels,samples));
    require(pcm && format==requested && rate==48000 && channels==2 && samples==samplesPerFrame,
            "Unexpected decoded PCM format");
    const int bytes=mlt_audio_format_size(format,samples,channels);
    require(bytes>0,"Empty decoded PCM frame");
    return QByteArray(pcm,bytes);
}

void pullAudioFrame(Mlt::Producer& producer,int at,const QString& output={})
{
    const auto pcm=readAudioFrame(producer,at,mlt_audio_s16);
    if(!output.isEmpty()) writeFile(output,pcm);
}

// Pull the same range cut as the worker in order, including decoder priming.
// Keep the pre-encoder tail separate from the AAC presentation in the MP4.
void saveLastAudioFrame(const Project& project,Range span,const QString& path)
{
    auto graph=projectGraph(project,false,span);
    std::unique_ptr<Mlt::Producer> cut(graph->root->cut(span.start.value,span.end.value-1));
    require(cut && cut->is_valid(),"Cannot construct bounded audio evidence graph");
    const int count=span.end.value-span.start.value;
    for(int at=0;at<count;++at)pullAudioFrame(*cut,at,at==count-1?path:QString());
}

void checkAacSourceSeeks(const Asset& asset,const QDir& files)
{
    const auto graph=[&]{return sourcePreviewGraph(asset,asset.audioIndex(),true);};
    const auto output=[&](const QString& mode,int at){return files.filePath(QString("source-%1-%2.s16le").arg(mode).arg(at));};
    constexpr std::array positions{0,7,8,12}; // Straddle the reader's 250 ms preroll.
    for(int at:positions){
        auto fresh=graph();
        pullAudioFrame(*fresh->root,at,output("fresh",at));
    }
    auto sequential=graph();
    for(int at=0;at<=positions.back();++at)
        pullAudioFrame(*sequential->root,at,std::binary_search(positions.begin(),positions.end(),at)?output("sequential",at):QString());
    auto reseek=graph();
    for(int at:{12,7,0,8})pullAudioFrame(*reseek->root,at,output("reseek",at));
}

void checkCompressedAudio(const QDir& dir,const QString& codec,const QString& suffix,QJsonObject& evidence)
{
    constexpr Range full{{6},{57}}, prefix{{6},{56}};
    require(dir.mkdir(codec),"Compressed audio output directory already exists");
    QDir files(dir.filePath(codec));
    const QString active=files.filePath("bed."+suffix), saved=files.filePath("project.json");
    const auto fixture=[&](const QString& version){return dir.filePath(codec+"-"+version+"."+suffix);};
    require(QFile::copy(fixture("old"),active),"Could not copy original audio");
    Project project;
    const auto plate=probeColorFixture(dir.filePath("plate.mkv")), original=probeColorFixture(active);
    require(plate.hasVideo() && !original.hasVideo() && original.stream(original.audioIndex()).codec==codec,
            "Unexpected compressed audio fixture streams");
    project.assets={plate,original};
    project.insert(plate.id,{0},Track::Video,-1);
    const auto bed=project.insert(original.id,{0},std::nullopt,original.audioIndex());
    project.trim(bed,{12},{63});
    project.move(bed,full.start);
    require(project.clip(bed).sourceIn==frameTime({12}) && project.clip(bed).end()==full.end,
            "External clip does not reach the expected source out-point");
    const RangeTarget all{RangeScope::Sequence,Track::Video,{},{}};
    project.selectRange(full,all);const auto fullId=project.saveRange(all,"External audio to source frame 63");
    project.selectRange(prefix,all);const auto prefixId=project.saveRange(all,"External audio to source frame 62");
    project.range.reset();
    project.save(saved);

    Editor editor;editor.showMaximized();
    require(QTest::qWaitForWindowExposed(&editor,10000),"Compressed audio window not exposed");
    editor.openProject(saved);
    auto* surface=editor.findChild<VideoSurface*>();
    require(surface,"Missing program monitor");
    waitForPicture(*surface,0);
    auto* notice=control<QLabel>(editor,"operationNotice");
    auto* exportNotice=control<QLabel>(editor,"exportNotice");
    replaceAudioFixture(active,fixture("exact"));
    const auto exact=relocate(editor,original,active);
    evidence["exactRelocation"]=notice->text();
    require(exact.asset.has_value(),"Exact audio did not probe: "+exact.error);
    evidence["exactProbedTicks"]=exact.asset->duration.ticks;
    require(notice->text().contains("已重新定位") && editor.project().asset(original.id)==*exact.asset,
            "Exact source out-point rejected: "+notice->text());
    editAction(editor,QKeySequence::Save).trigger();
    const auto edit=persistentProject(editor);
    require(Project::load(saved)==edit && edit.clip(bed)==project.clip(bed),"Saving exact relocation changed its clip");
    editor.openProject(saved);
    waitForPicture(*surface,0);
    const auto exactOutput=files.filePath("exact.mp4");
    exportRange(editor,exactOutput,full,fullId);
    evidence["exactExportTask"]=completedExport(*exportNotice,exactOutput,"success")["taskId"];
    saveLastAudioFrame(editor.project(),full,files.filePath("exact-last.s16le"));
    if(codec=="aac")checkAacSourceSeeks(*exact.asset,files);

    const auto before=persistentProject(editor);
    const auto oldProject=fileDigest(saved), oldMovie=fileDigest(exactOutput);
    replaceAudioFixture(active,fixture("short"));
    const auto shorter=relocate(editor,original,active);
    require(shorter.asset.has_value(),"Short audio did not probe: "+shorter.error);
    evidence["shortProbedTicks"]=shorter.asset->duration.ticks;
    const auto shortNotice=notice->text();
    evidence["shortRelocation"]=shortNotice;
    const bool rejected=persistentProject(editor)==before && shortNotice.contains("时长")
            && shortNotice.contains(QFileInfo(active).fileName());
    const auto invalidOutput=files.filePath("short.mp4");
    startRangeExport(editor,invalidOutput,full,fullId);
    auto* task=editor.findChild<Export*>();
    require(task,"Missing export task");
    until([&]{return !task->running();},"one-frame-short export",120000);
    evidence["shortExport"]=exportNotice->text();
    const bool blocked=!QFileInfo::exists(invalidOutput) && exportNotice->text().contains("时长不足");
    if(blocked)evidence["shortExportTask"]=completedExport(*exportNotice,invalidOutput,"failed")["taskId"];
    control<QDialog>(editor,"exportDialog")->close();
    require(rejected,"Relocation accepted an audio file one frame short: "+shortNotice);
    require(blocked,"Export accepted a missing audio frame: "+exportNotice->text());
    require(fileDigest(saved)==oldProject && fileDigest(exactOutput)==oldMovie,
            "Rejected edit/export changed the saved project or valid movie");

    const auto prefixOutput=files.filePath("prefix.mp4");
    exportRange(editor,prefixOutput,prefix,prefixId);
    evidence["prefixExportTask"]=completedExport(*exportNotice,prefixOutput,"success")["taskId"];
    saveLastAudioFrame(editor.project(),prefix,files.filePath("prefix-last.s16le"));
    replaceAudioFixture(active,fixture("exact"));
    const auto restored=relocate(editor,original,active);
    require(restored.asset==exact.asset && notice->text().contains("已重新定位")
            && persistentProject(editor)==before && fileDigest(saved)==oldProject && fileDigest(exactOutput)==oldMovie,
            "Could not restore the saved exact source after checking its shorter prefix");
    editor.close();
}

void checkCompressedAudioBoundaries(const QDir& dir,QJsonObject& report)
{
    QStringList errors;
    for(const auto& codec:{QStringLiteral("mp3"),QStringLiteral("aac")}){
        QJsonObject evidence;
        try{checkCompressedAudio(dir,codec,codec=="mp3"?"mp3":"m4a",evidence);}
        catch(const std::exception& e){evidence["error"]=QString::fromUtf8(e.what());errors<<codec+" "+QString::fromUtf8(e.what());}
        report[codec]=evidence;
    }
    require(errors.isEmpty(),errors.join('\n'));
}

void captureSpliceReference(const Project& project, const QDir& files, int at)
{
    const Range span{{0}, {at}};
    // Start a fresh range graph for each requested format so neither capture
    // inherits a quantized buffer or a decoder seek from the other.
    const auto capture = [&](mlt_audio_format format, const QString& filename) {
        auto graph = projectGraph(project, false, span);
        std::unique_ptr<Mlt::Producer> cut(graph->root->cut(0, at - 1));
        require(cut && cut->is_valid(), "Cannot build reimport audio evidence graph");
        QSaveFile file(files.filePath(filename));
        require(file.open(QIODevice::WriteOnly), "Cannot create " + filename);
        for (int frame = 0; frame < at; ++frame) {
            const auto bytes = readAudioFrame(*cut, frame, format);
            require(file.write(bytes) == bytes.size(), "Cannot write " + filename);
        }
        require(file.commit(), "Cannot save " + filename);
    };
    capture(mlt_audio_s16, "program.s16le");
    capture(mlt_audio_f32le, "program.f32le");
}

// Build fresh linked timelines with the daily reader. The independent FFmpeg
// decode subsequently authenticates the audio before these become references.
void prepareMotionProjects(const QDir& dir)
{
    QFile file(dir.filePath("motion-spec.json"));
    require(file.open(QIODevice::ReadOnly), "Missing dynamic splice inputs");
    const auto spec = QJsonDocument::fromJson(file.readAll()).object();
    for (const QString name : {QStringLiteral("splice-a"), QStringLiteral("splice-b")}) {
        const auto segments = spec[name].toArray();
        require(segments.size() == 2 && dir.mkdir(name), "Invalid motion project segments or directory");
        QStringList paths;
        for (const auto& segment : segments)
            paths.append(dir.absoluteFilePath(segment.toObject()["source"].toString()));
        Editor importer;
        importer.importFiles(paths);
        until([&] { return !importer.importing(); }, "dynamic H.264/AAC import");
        Project p = importer.project();
        require(p.assets.size() == 2 && p.clips.empty(), "Expected two motion assets");
        int start = 0;
        for (int i = 0; i < 2; ++i) {
            const auto seg = segments.at(i).toObject();
            const auto& asset = p.assets.at(i);
            const int audio = seg["audio"].toInt();
            require(QFileInfo(asset.path) == QFileInfo(paths.at(i)) && asset.videoIndex() == 0
                    && asset.stream(0).codec == "h264" && asset.stream(audio).codec == "aac",
                    "Unexpected motion asset or stream selection");
            const auto bounds = seg["frames"].toArray();
            const int in = bounds.at(0).toInt(), end = bounds.at(1).toInt();
            const auto id = p.insert(asset.id, {start}, Track::Video, audio);
            p.trim(id, {start + in}, {start + end});
            p.move(id, {start});
            start += end - in;
        }
        const QDir files(dir.filePath(name));
        p.save(files.filePath("project.json"));
        captureSpliceReference(p, files, start);
    }
}

struct ReimportSegment {
    QString input;
    int sourceIn;
    int sourceOut;
};

QJsonObject reimportSplice(const QDir& fixture, const QString& name,
                           const std::array<ReimportSegment, 2>& segments)
{
    require(fixture.mkdir(name), "Cannot create second-generation output " + name);
    const QDir files(fixture.filePath(name));
    const auto saved = files.filePath("project.json");
    Project{}.save(saved);

    Editor editor;
    editor.showMaximized();
    require(QTest::qWaitForWindowExposed(&editor, 10000), "Reimport editor is not exposed");
    editor.openProject(saved);
    QStringList paths;
    for (const auto& segment : segments) paths << fixture.absoluteFilePath(segment.input);
    editor.importFiles(paths);
    until([&] { return !editor.importing(); }, "MP4 reimports");
    require(editor.project().assets.size() == segments.size() && editor.project().clips.empty(),
            "Reimport did not create two independent assets");

    auto* timeline = editor.findChild<Timeline*>();
    require(timeline, "Missing reimport timeline");
    const auto track = editor.project().firstTrack(true);
    QJsonArray edits;
    int at = 0;
    for (size_t i = 0; i < segments.size(); ++i) {
        const auto& segment = segments[i];
        const auto asset = editor.project().assets.at(i);
        require(QFileInfo(asset.path) == QFileInfo(paths.at(i)) && asset.videoIndex() >= 0
                && asset.audioIndex() >= 0 && asset.stream(asset.audioIndex()).codec == "aac"
                && asset.duration == frameTime({segment.sourceOut}), "Wrong reimport streams or duration");
        timeline->assetDropped(asset.id, at, int(track));
        const auto videoId = timeline->selected();
        require(!videoId.isNull() && editor.project().clip(videoId).asset == asset.id
                && editor.project().clip(videoId).track == track, "Could not place a linked MP4 on V1");
        timeline->trimmed(videoId, at + segment.sourceIn, at + segment.sourceOut);
        timeline->moved(videoId, at, int(track));
        const auto link = editor.project().clip(videoId).link;
        require(!link.isNull(), "Trimming or moving detached the audio");
        const int end = at + segment.sourceOut - segment.sourceIn;
        int linkedClips = 0;
        for (const auto& clip : editor.project().clips) {
            if (clip.link != link) continue;
            ++linkedClips;
            require(clip.asset == asset.id && clip.sourceIn == frameTime({segment.sourceIn})
                    && clip.start.value == at && clip.end().value == end
                    && clip.stream == (clip.track == track ? asset.videoIndex() : asset.audioIndex()),
                    "Wrong linked source or timeline interval");
        }
        require(linkedClips == 2, "Expected exactly one video and audio pair");
        edits.append(QJsonObject{{"input", segment.input}, {"sha256", QString::fromLatin1(fileDigest(asset.path))},
                                 {"sourceStart", segment.sourceIn}, {"sourceEnd", segment.sourceOut},
                                 {"timelineStart", at}, {"timelineEnd", end}});
        at = end;
    }

    const Range span{{0}, {at}};
    require(editor.project().clips.size() == 4 && editor.project().length() == span.end,
            "Unexpected splice length or clip count");
    control<QComboBox>(editor, "rangeScope")->setCurrentIndex(int(RangeScope::Sequence));
    timeline->rangeCreated(0, at);
    require(editor.project().savedRanges.size() == 1 && editor.project().savedRanges.front().span == span,
            "Could not select the full splice in the editor");
    editAction(editor, QKeySequence::Save).trigger();
    const auto expected = persistentProject(editor);
    require(Project::load(saved) == expected, "Saved splice differs from the edit");
    editor.openProject(saved);
    require(persistentProject(editor) == expected, "Reopened splice differs from saved project");
    auto* surface = editor.findChild<VideoSurface*>();
    require(surface, "Missing reimport program monitor");
    waitForPicture(*surface, 0);

    captureSpliceReference(editor.project(), files, at);
    const auto output = files.filePath("second.mp4");
    exportRange(editor, output, span, expected.savedRanges.front().id);
    const auto task = completedExport(*control<QLabel>(editor, "exportNotice"), output, "success");
    editor.close();
    return {{"segments", edits}, {"cutFrame", edits.first().toObject()["timelineEnd"]},
            {"frames", at}, {"exportTask", task["taskId"]}, {"timing", task["outputTimingEvidence"]}};
}

QJsonArray frameStamps(const std::vector<FrameStamp>& stamps)
{
    QJsonArray rows;
    for (const auto& s : stamps)
        rows.append(QJsonObject{{"position",s.position},{"version",qint64(s.version)},
                                {"serial",qint64(s.serial)},{"ns",s.ns}});
    return rows;
}

struct MotionPaint {
    int position;
    qint64 version;
    quint64 serial;
    QImage pixels;
};

QJsonArray paintedPixels(const std::vector<MotionPaint>& paints)
{
    QJsonArray images;
    for (const auto& paint : paints) {
        const auto& image = paint.pixels;
        require(image.size() == QSize(960,540), "Unexpected painted preview size");
        const auto thumbnail = image.scaled(16, 9, Qt::IgnoreAspectRatio, Qt::SmoothTransformation)
                               .convertToFormat(QImage::Format_RGB888);
        const QByteArray tile(reinterpret_cast<const char*>(thumbnail.constBits()), 16 * 9 * 3);
        images.append(QJsonObject{{"position",paint.position},{"version",paint.version},
                                  {"serial",qint64(paint.serial)},{"code",frameCode(image)},
                                  {"rgb",QString::fromLatin1(rgbHash(image))},
                                  {"thumbnail",QString::fromLatin1(tile.toHex())}});
    }
    return images;
}

#include "SpliceLoop.h"

struct MonitorWindow {
    const char* name;
    int start;
    int end;
};

QJsonObject captureSpliceMonitor(Editor& editor, VideoSurface& surface, const QDir& dir,
                                const QString& projectName, MonitorWindow window, qint64 previousPlay,
                                 std::vector<MotionPaint>* paints, bool checkOpens)
{
    const int length = (window.end - window.start) * samplesPerFrame;
    require(length > 0 && length <= wantedSamples, "Invalid SDL capture length");
    auto* button = control<QPushButton>(editor, "playPause");
    auto* timeline = editor.findChild<Timeline*>();
    require(timeline, "Missing program ruler");
    ClickStamp seekClick(timeline->viewport(), QEvent::MouseButtonPress, &surface);
    ClickStamp playClick(button, QEvent::MouseButtonRelease);
    qint64 pauseVersion = 0, playVersion = 0, paintedVersion = -1, atPaint = 0;
    qint64 paintNs = 0, firstVideoNs = 0;
    int paintedFrame = -1, firstVideo = -1;
    const bool stall = paints && dir.exists("monitor-stall.txt")
                       && QString::fromLatin1(window.name) == "cross";
    const bool delays = paints && !checkOpens && dir.exists("monitor-ui-delays.txt");
    const bool blockLoop = delays && QString::fromLatin1(window.name) == "cross";
    const bool skipPoll = delays && QString::fromLatin1(window.name) == "return-before";
    const bool checkSettings = delays && QString::fromLatin1(window.name) == "inside-before";
    const bool checkTheme = delays && QString::fromLatin1(window.name) == "inside-after";
    HWND themeWindow = checkTheme ? themeObserver() : nullptr;
    require(!checkTheme || (themeWindow && GetWindowThreadProcessId(themeWindow,nullptr) == GetCurrentThreadId()),
            "Qt theme observer not found on the test GUI thread");
    qint64 settingsBegin = 0, settingsEnd = 0;
    qint64 stallBegin = 0, stallEnd = 0;
    std::vector<FrameStamp> taken, drawn;
    QMetaObject::Connection takeConnection;
    if (paints) {
        paints->reserve(window.end - window.start + 2);
        taken.reserve(64);
        drawn.reserve(64);
        takeConnection = QObject::connect(&editor, &Editor::frameTaken, &editor,
            [&](int frame, quint64 version, quint64 serial) {
                if (playClick.ns) taken.push_back({frame, version, serial, previewClockNs()});
            });
    }
    auto disconnectTake = qScopeGuard([&] { QObject::disconnect(takeConnection); });
    const auto connection = QObject::connect(&surface, &VideoSurface::framePresented, &editor,
        [&](int frame, quint64 version, quint64 serial) {
            // Qt may repaint the same image on expose. Keep its first actual draw.
            if (paints && playClick.ns && (drawn.empty() || drawn.back().serial != serial))
                drawn.push_back({frame, version, serial, previewClockNs()});
            if (paintedVersion != qint64(version)) {
                std::lock_guard guard(device.lock);
                paintNs = previewClockNs();
                atPaint = deliveries.samples;
            }
            paintedVersion = qint64(version);
            paintedFrame = frame;
            if (playClick.ns && qint64(version) > pauseVersion && firstVideo < 0) {
                firstVideo = frame;
                firstVideoNs = paintNs;
            }
            // Keep a shared image only. Do not resize or hash on the paint path.
            if (paints && playClick.ns && qint64(version) > pauseVersion
                && frame >= window.start && frame < window.end
                && (paints->empty() || paints->back().serial != serial
                    || paints->back().version != qint64(version) || paints->back().position != frame))
                paints->push_back({frame, qint64(version), serial, surface.frameImage()});
        });
    auto disconnect = qScopeGuard([&] { QObject::disconnect(connection); });

    require(!previousPlay || previousPlay == qint64(editor.previewRequestVersion()),
            "The preceding playback stopped before the ruler jump");
    seek(editor, surface, window.start); // A ruler click pauses a rolling transport.
    pauseVersion = qint64(editor.previewRequestVersion());
    until([&] { return paintedVersion == pauseVersion && paintedFrame == window.start; },
          "new paused target paint");
    if (paints) paints->push_back({window.start, pauseVersion, 0, surface.frameImage()});
    const qint64 pausedPaintCount = atPaint;
    const qint64 pausedPaintNs = paintNs;
    QTest::qWait(60); // Observe several dummy device periods after the target is painted.
    {
        std::lock_guard guard(device.lock);
        requests = {};
        requests.queueEvents.reserve(2048);
        requests.pcm.resize(qsizetype(length) * 2);
        requests.armed = true;
        device.limit = length;
        device.samples = 0;
        device.callbacks = 0;
        device.first = -1;
        device.continuous = true;
        device.armed = true;
    }
    auto disarm = qScopeGuard([] {
        std::lock_guard guard(device.lock);
        device.armed = false;
        requests.armed = false;
    });
    if (checkOpens) beginOpenCounts();
    PlaybackTrace ui;
    if (paints && !checkOpens) ui.begin();
    if (paints) editor.beginPublicationTrace();
    QTest::mouseClick(button, Qt::LeftButton);
    playVersion = qint64(editor.previewRequestVersion());
    require(playVersion > pauseVersion && pauseVersion > previousPlay, "Missing seek or play request");
    qint64 audioComplete = 0;
    until([&] {
        if ((checkSettings || checkTheme) && !settingsBegin && paintedVersion == playVersion && paintedFrame == window.start+1) {
            // A notification to this test editor only. No broadcast or system setting change.
            settingsBegin = previewClockNs();
            if (checkTheme)
                SendMessageW(themeWindow, WM_THEMECHANGED, 0, 0);
            else
                SendMessageW(reinterpret_cast<HWND>(editor.winId()), WM_SETTINGCHANGE, 0,
                             reinterpret_cast<LPARAM>(L"ImmersiveColorSet"));
            settingsEnd = previewClockNs();
        }
        if ((stall || blockLoop || skipPoll) && !stallBegin && paintedVersion == playVersion
            && paintedFrame == window.start + (stall ? 6 : 2)) {
            // Test only, outside paintEvent and the SDL lock. The long cases
            // start at C-6 so the same 16-frame window also observes recovery.
            stallBegin = previewClockNs();
            if (skipPoll) {
                stallEnd = ui.suppressPollUntil = stallBegin + 350000000;
            } else {
                QThread::msleep(blockLoop ? 350 : 75);
                stallEnd = previewClockNs();
            }
        }
        std::lock_guard guard(device.lock);
        if (!requests.valid) return true;
        if (device.samples != length || requests.samples != length || firstVideo < 0) return false;
        if (!paints || (paintedVersion == playVersion && paintedFrame >= window.end - 1)) return true;
        // Independent audio and display clocks. Allow the last paint to arrive,
        // but retain a missing tail as evidence instead of timing out the job.
        if (!audioComplete) audioComplete = previewClockNs();
        return previewClockNs() - audioComplete > 100000000;
    }, "SDL playback window " + QString::fromLatin1(window.name));

    ui.finish();
    const auto counts = checkOpens ? finishOpenCounts() : QJsonObject{};
    const auto relative = projectName + "/monitor-" + QString::fromLatin1(window.name) + ".s16le";
    QJsonObject result{{"name", window.name}, {"startFrame", window.start}, {"endFrame", window.end},
                       {"previousPlayingVersion", previousPlay}, {"pausedVersion", pauseVersion},
                       {"frameAtSeekPress", seekClick.presentedFrame},
                       {"lastAudioSampleAtSeekPress", previousPlay ? QJsonValue(seekClick.audio.lastSample) : QJsonValue::Null},
                       {"pausedFrame", window.start}, {"playVersion", playVersion}, {"firstVideoFrame", firstVideo},
                       {"pullSamplesWhileSeeking", pausedPaintCount - seekClick.audio.samples},
                       {"pullSamplesAfterPausedPaint", playClick.audio.samples - pausedPaintCount}, {"pcm", relative}};
    QByteArray pcm;
    std::vector<QueueEvent> events;
    {
        std::lock_guard guard(device.lock);
        device.armed = false;
        result["firstSample"] = device.first;
        result["samples"] = device.samples;
        result["contiguous"] = device.continuous;
        result["channels"] = 2;
        result["callbacks"] = device.callbacks;
        requests.armed = false;
        result["clockNs"] = QJsonObject{{"seekPress", seekClick.ns}, {"pausedPaint", pausedPaintNs},
            {"playRelease", playClick.ns}, {"firstVideo", firstVideoNs}, {"firstAudio", requests.firstDeliveryNs},
            {"lastOldAudio", previousPlay ? QJsonValue(playClick.audio.lastNs) : QJsonValue::Null}};
        QJsonArray stages;
        for (int i = 0; i < requests.stageCount; ++i) {
            const auto& stage = requests.startStages[i];
            stages.append(QJsonObject{{"ns", stage.ns}, {"position", stage.position}});
        }
        result["mltFrameReads"] = stages;
        events = std::move(requests.queueEvents);
        QJsonArray gaps;
        for (const auto& [offset, count] : requests.gaps)
            gaps.append(QJsonObject{{"offset", offset}, {"count", count}});
        result["deviceRequests"] = QJsonObject{{"firstSample", requests.first}, {"samples", requests.samples},
            {"callbacks", requests.callbacks}, {"validFormat", requests.valid},
            {"startupEmptySamples", requests.startupSamples}, {"startupEmptyCallbacks", requests.startupCallbacks},
            {"underflowSamples", requests.underflowSamples}, {"underflows", gaps},
            {"afterWindowSamples", requests.afterSamples}, {"afterWindowCallbacks", requests.afterCallbacks}};
        pcm = QByteArray(reinterpret_cast<const char*>(requests.pcm.data()),
                         qsizetype(requests.samples) * 2 * sizeof(int16_t));
    }
    if (checkOpens) result["fileOpens"] = counts;
    if (paints) {
        result["published"] = frameStamps(editor.endPublicationTrace());
        if (!checkOpens) result["ui"] = ui.json();
        result["taken"] = frameStamps(taken);
        result["drawn"] = frameStamps(drawn);
        if (checkTheme) result["themeNs"] = QJsonArray{settingsBegin,settingsEnd};
        if (checkSettings) result["settingsNs"] = QJsonArray{settingsBegin,settingsEnd};
        if (skipPoll) result["skipPollNs"] = QJsonArray{stallBegin, stallEnd};
        if (stall || blockLoop) result["uiStallNs"] = QJsonArray{stallBegin, stallEnd};
    }
    if (!events.empty()) {
        QJsonArray trace;
        // Correlate the two workers without persisting process addresses.
        QMap<qint64, int> readers;
        for (const auto& item : events) {
            if (item.reader && !readers.contains(item.reader))
                readers.insert(item.reader, int(readers.size()) + 1);
            QJsonObject record{{"event", QString::fromLatin1(item.event)}, {"ns", item.ns},
                               {"position", item.position}, {"reader", readers.value(item.reader)}, {"thread", item.thread}};
            if (!item.resource.isEmpty()) record["resource"] = QString::fromUtf8(item.resource);
            trace.append(record);
        }
        result["queueEvents"] = trace;
    }
    writeFile(dir.filePath(relative), pcm);
    return result;
}

QJsonObject checkSpliceMonitor(const QDir& dir, const QString& projectName, int cut, int frames, bool reverseOrder, bool checkOpens)
{
    QJsonArray runs;
    const bool motion = dir.exists("monitor-motion.txt");
    auto session = [&](std::initializer_list<MonitorWindow> windows) {
        Editor editor;
        editor.showMaximized();
        require(QTest::qWaitForWindowExposed(&editor, 10000), "RDP monitor is not exposed");
        editor.openProject(dir.filePath(projectName + "/project.json"));
        require(editor.project().length().value == frames && editor.project().clips.size() == 4,
                "Unexpected archived splice project");
        auto* surface = editor.findChild<VideoSurface*>();
        require(surface, "Missing program monitor");
        waitForPicture(*surface, 0);
        qint64 previousPlay = 0;
        std::vector<std::vector<MotionPaint>> paints(windows.size());
        const auto base = runs.size();
        for (const auto& window : windows) {
            auto captured = captureSpliceMonitor(editor, *surface, dir, projectName, window, previousPlay,
                                                 motion ? &paints[runs.size() - base] : nullptr, checkOpens);
            previousPlay = captured["playVersion"].toInteger();
            runs.append(captured);
        }
        editor.close();
        until([&] { return !editor.isVisible(); }, "close program monitor");
        if (motion) {
            for (auto i = base; i < runs.size(); ++i) {
                auto row = runs.at(i).toObject();
                row["paints"] = paintedPixels(paints[i - base]);
                runs[i] = row;
            }
        }
    };
    auto before = [&] { session({{"cold-before", cut - 1, cut + 4}}); };
    auto insideBefore = [&] { session({{"inside-before", cut - 12, cut - 6}}); };
    auto insideAfter = [&] { session({{"inside-after", cut + 12, cut + 18}}); };
    auto after = [&] {
        session({{"cold-after", cut + 1, cut + 7}, {"cross", cut - 8, cut + 8},
                 {"early", cut - 18, cut - 12}, {"jump-after", cut + 4, cut + 10}, {"return-before", cut - 8, cut + 8},
                 {"return-after", cut + 1, cut + 7}});
    };
    if (checkOpens) {
        before();
    } else if (reverseOrder) {
        after(); insideAfter(); insideBefore(); before();
    } else {
        before(); insideBefore(); insideAfter(); after();
    }
    return {{"cutFrame", cut}, {"frames", frames}, {"runs", runs}};
}

QJsonObject checkQueuedTransport(const QDir& dir, const QString& name, int cut)
{
    Editor editor;
    editor.showMaximized();
    require(QTest::qWaitForWindowExposed(&editor, 10000), "RDP monitor is not exposed");
    editor.openProject(dir.filePath(name + "/project.json"));
    auto* surface = editor.findChild<VideoSurface*>();
    auto* timeline = editor.findChild<Timeline*>();
    require(surface && timeline, "Missing program monitor or timeline");
    auto* button = control<QPushButton>(editor, "playPause");
    waitForPicture(*surface, 0);

    quint64 taken = 0, painted = 0, serial = 0;
    bool stale = false, closing = false;
    const auto take = QObject::connect(&editor, &Editor::frameTaken, &editor,
        [&](int, quint64 version, quint64) {
            stale |= closing || version != editor.previewRequestVersion();
            taken = version;
        });
    const auto paint = QObject::connect(surface, &VideoSurface::framePresented, &editor,
        [&](int, quint64 version, quint64 number) {
            stale |= version < painted || number < serial;
            painted = version;
            serial = number;
        });
    auto disconnect = qScopeGuard([&] { QObject::disconnect(take); QObject::disconnect(paint); });
    auto accumulate = [&] {
        seek(editor, *surface, cut - 2);
        button->click();
        const auto playing = editor.previewRequestVersion();
        until([&] { return painted == playing; }, "first queued-transport frame");
        editor.beginPublicationTrace();
        QThread::msleep(160);
        const auto pending = editor.endPublicationTrace();
        require(pending.size() >= 3 && std::all_of(pending.begin(), pending.end(),
                [&](const auto& p){return p.version == playing && p.serial > serial;}),
                "Insufficient pending frames before transport change");
        return int(pending.size());
    };
    const int seekDepth = accumulate();
    // Dispatch the ruler's signal synchronously, before processing the waiting wakeup.
    timeline->seek(cut + 12);
    const auto target = editor.previewRequestVersion();
    waitForPicture(*surface, cut + 12);
    QTest::qWait(40);
    require(!stale && taken == target && painted == target && surface->presentedPosition() == cut + 12,
            "Stale queued frame after seek");
    const int closeDepth = accumulate();
    closing = true;
    editor.close();
    until([&] { return !editor.isVisible(); }, "close with pending frames");
    require(!stale, "Stale queued frame during shutdown");
    return {{"beforeSeek", seekDepth}, {"beforeClose", closeDepth}};
}

QJsonObject checkSpliceMonitorStop(const QDir& dir, const QString& name, int cut)
{
    Editor editor;
    editor.showMaximized();
    require(QTest::qWaitForWindowExposed(&editor, 10000), "RDP monitor is not exposed");
    editor.openProject(dir.filePath(name + "/project.json"));
    auto* surface = editor.findChild<VideoSurface*>();
    require(surface, "Missing program monitor");
    waitForPicture(*surface, 0);
    auto* button = control<QPushButton>(editor, "playPause");
    const int last = editor.project().length().value - 1;

    // Replace a playback request while the two-clip graph is starting.
    seek(editor, *surface, cut - 1);
    button->click();
    seek(editor, *surface, last - 1);
    QJsonArray ends;
    quint64 lastPaintVersion = 0;
    const auto connection = QObject::connect(surface, &VideoSurface::framePresented, &editor,
        [&](int frame, quint64 version, quint64) {
            if (frame == last) lastPaintVersion = version;
        });
    auto disconnect = qScopeGuard([&] { QObject::disconnect(connection); });
    for (int start : {last - 1, last}) {
        seek(editor, *surface, start);
        button->click();
        const auto playing = editor.previewRequestVersion();
        until([&] { return surface->presentedPosition() == last && lastPaintVersion >= playing
                         && editor.previewRequestVersion() > playing; }, "end-of-program pause");
        ends.append(start);
    }
    seek(editor, *surface, cut - 1);
    button->click();
    editor.close();
    until([&] { return !editor.isVisible(); }, "close during program restart");
    return {{"finishedFromFrames", ends}, {"lastFrame", last}, {"closedDuringRestart", true}};
}

#include "StreamScope.h"

// Check A, B, the draggable wipe and its reset without touching the preview graph.
void checkMonitorModes(Editor& editor, VideoSurface& surface, const QString& stem, int code)
{
    using Mode = VideoSurface::DisplayMode;
    auto* mode = control<QComboBox>(editor,"monitorColorMode");
    require(mode->currentData().toInt()==int(Mode::Original),"Expected original monitor mode");
    const auto original = monitorWindow(editor,surface,code);
    require(original.save(stem+"-screen.png"),"Cannot save original window");
    const auto version = editor.previewRequestVersion(), builds = editor.graphBuildCount();
    const int frame = surface.presentedPosition();
    const auto pixels = surface.frameImage();
    const auto project = editor.project();
    const auto title = editor.windowTitle();
    auto repaint = [&](auto change) {
        QSignalSpy painted(&surface,&VideoSurface::framePresented);
        change();
        until([&]{return !painted.isEmpty();},"paint color comparison");
        require(editor.graphBuildCount()==builds && editor.previewRequestVersion()==version
                && surface.presentedPosition()==frame && !surface.updating()
                && pixels.cacheKey()==surface.frameImage().cacheKey()
                && editor.project()==project && editor.windowTitle()==title,
                "Color comparison changed the frame, graph, project or transport");
        return monitorWindow(editor,surface,code);
    };
    auto choose = [&](Mode next) {
        return repaint([&]{ mode->setCurrentIndex(mode->findData(int(next))); });
    };
    auto shortcut = [&] {
        QTest::keyClick(&editor,Qt::Key_P,Qt::ControlModifier | Qt::ShiftModifier);
    };
    const auto matched = repaint(shortcut);
    require(mode->currentData().toInt()==int(Mode::MatchPng) && matched!=original
            && matched.save(stem+"-match-screen.png"),"PNG comparison was not displayed");
    auto split = [&](const QImage& result,double fraction) {
        require(result.size()==original.size() && matched.size()==original.size(),"Wipe changed geometry");
        const int x = qRound(fraction*result.width());
        const QRect left(0,0,x-5,result.height()), right(x+5,0,result.width()-x-5,result.height());
        if (result.copy(left)!=original.copy(left) || result.copy(right)!=matched.copy(right)) {
            result.save(stem+"-mismatch.png");
            throw std::runtime_error(QString("Wipe did not match A and B at %1").arg(fraction).toStdString());
        }
    };
    const auto center = choose(Mode::Split);
    split(center,.5);
    const auto size = pixels.size().scaled(surface.size(),Qt::KeepAspectRatio);
    const QPoint middle(surface.width()/2,surface.height()/2);
    const QPoint end = middle+QPoint(size.width()/4,0);
    const auto dragged = repaint([&] {
        QTest::mousePress(&surface,Qt::LeftButton,Qt::NoModifier,middle);
        QTest::mouseMove(&surface,end);
        QTest::mouseRelease(&surface,Qt::LeftButton,Qt::NoModifier,end);
    });
    split(dragged,.75);
    require(dragged.save(stem+"-wipe.png"),"Cannot save comparison");
    require(repaint([&]{QTest::mouseDClick(&surface,Qt::LeftButton,Qt::NoModifier,end);})==center,
            "Wipe failed to recenter");
    require(choose(Mode::MatchPng)==matched && repaint(shortcut)==original,
            "Returning to original display changed pixels");
    require(choose(Mode::MatchPng)==matched,"Repeat PNG display changed pixels");
}

// The chart uses the same nine-bit source codes as the mixed timeline.
// The optional unmodified recording is checked independently against its decoded frames.
void checkSdrDisplay(const QDir& dir, QJsonObject& report)
{
    const auto media = probeColorFixture(dir.filePath("input.mp4"));
    const auto& video = media.stream(media.videoIndex());
    constexpr int frame = 17;
    constexpr Range span{{14},{20}};
    const int code = dir.dirName() == "recording" ? -1 : 256 + frame;
    Project project;
    project.assets.push_back(media);
    project.insert(media.id,{0},Track::Video,-1);
    const RangeTarget all{RangeScope::Sequence,Track::Video,{},{}};
    project.selectRange(span,all);
    project.saveRange(all,"Display sample");
    project.range.reset();
    const auto path = dir.filePath("project.json");
    project.save(path);

    Editor editor;
    editor.showMaximized();
    editor.raise();
    require(QTest::qWaitForWindowExposed(&editor,10000),"Display editor not exposed");
    editor.openProject(path);
    auto* surface = editor.findChild<VideoSurface*>();
    require(surface,"Missing video surface");
    waitForPicture(*surface,0);
    auto* quality = control<QComboBox>(editor,"previewQuality");
    using Mode = VideoSurface::DisplayMode;
    auto* mode = control<QComboBox>(editor,"monitorColorMode");
    require(mode->currentData().toInt()==int(Mode::Original),"Expected original display by default");
    // The screenshot notice wraps at small window sizes and temporarily
    // resizes the viewport. Compare both modes with the same settled layout.
    auto settled = [&] {
        auto* notice = control<QLabel>(editor,"operationNotice");
        until([&]{return notice->text().isEmpty() && !surface->updating();},"wait for capture notice",5000);
        QCoreApplication::processEvents();
    };
    auto check = [&](const QString& name, QSize nativeSize) {
        const auto stem = dir.filePath(name+"-"+QString::number(frame));
        saveColorPictures(editor,*surface,dir,name,frame,frame,code,nativeSize);
        const QImage capture(stem+"-capture.png");
        const auto managed = capture.convertedToColorSpace(QColorSpace::SRgb,QImage::Format_RGB888);
        require(managed.save(stem+"-srgb.png"),"Could not render PNG ICC reference");
        settled();
        waitForPicture(*surface,frame);
        checkMonitorModes(editor,*surface,stem,code);
        saveColorPictures(editor,*surface,dir,name+"-match",frame,frame,code,nativeSize);
        settled();
        require(QImage(dir.filePath(name+"-match-17-capture.png"))==capture,
                "Preview-only transform leaked into the PNG");
        const auto before = editor.previewRequestVersion();
        quality->setCurrentIndex(1);
        until([&]{return editor.previewRequestVersion()>before && !surface->updating()
                    && surface->presentedPosition()==frame && surface->frameImage().size()==QSize(1920,1080);},
              "full resolution preview");
        const auto fullMatched = monitorWindow(editor,*surface,code);
        auto original = [&] {
            require(mode->currentData().toInt()==int(Mode::MatchPng),"PNG mode did not follow monitor");
            QSignalSpy painted(surface,&VideoSurface::framePresented);
            mode->setCurrentIndex(mode->findData(int(Mode::Original)));
            until([&]{return !painted.isEmpty();},"restore original display");
        };
        original();
        saveMonitorPixels(editor,*surface,stem+"-full",code,{1920,1080});
        checkMonitorModes(editor,*surface,stem+"-full",code);
        require(monitorWindow(editor,*surface,code)==fullMatched,"Wrong PNG mode after quality change");
        quality->setCurrentIndex(0);
        until([&]{return !surface->updating() && surface->presentedPosition()==frame
                    && surface->frameImage().size()==QSize(960,540);},"restore half preview");
    };
    seek(editor,*surface,frame);
    check("program",{1920,1080});
    exportRange(editor,dir.filePath("range.mp4"),span);
    auto* bin = control<QListWidget>(editor,"videoAssets");
    require(bin->count()==1,"Wrong display project");
    bin->setCurrentRow(0);
    control<QPushButton>(editor,"sourceMonitor")->click();
    waitForPicture(*surface,0);
    for(int i=1;i<=frame;++i) {
        control<QPushButton>(editor,"nextFrame")->click();
        waitForPicture(*surface,i);
    }
    require(mode->currentData().toInt()==int(Mode::MatchPng),"Source did not retain PNG display");
    settled();
    const auto firstSourceMatch = monitorWindow(editor,*surface,code);
    QSignalSpy painted(surface,&VideoSurface::framePresented);
    mode->setCurrentIndex(mode->findData(int(Mode::Original)));
    until([&]{return !painted.isEmpty();},"return to original source");
    check("source",{video.width,video.height});
    require(monitorWindow(editor,*surface,code)==firstSourceMatch,"Source comparison retained stale pixels");
    report["frame"]=frame;
    report["screenScale"]=editor.screen()->devicePixelRatio();
    report["processContext"]=exportProcessContext();
    editor.close();
    until([&]{return !editor.isVisible();},"close display editor");
}

void run(const QDir& dir, const QString& phase, QJsonObject& report)
{
    if (phase == "sdr-display") {
        checkSdrDisplay(dir,report);
        return;
    }
    if (phase == "splice-scope") {
        checkStreamScope(dir,report);
        return;
    }
    if (phase == "splice-motion-prepare") {
        prepareMotionProjects(dir);
        return;
    }
    if (phase == "splice-loop") {
        report["processContext"] = exportProcessContext();
        report["qpa"] = moduleFile(L"qwindows.dll");
        report["qtCore"] = moduleFile(L"Qt6Core.dll");
        const QDir snapshot(QCoreApplication::applicationDirPath()+"/..");
        const auto verifyModule = [&](const QString& key, const QString& test, const QString& stock) {
            const QFileInfo expected(snapshot.filePath(snapshot.exists(test) ? test : stock));
            require(expected.exists() && expected==QFileInfo(report[key].toString()),
                    "Wrong loop module: "+report[key].toString());
        };
        verifyModule("qpa","loop-qt/platforms/qwindows.dll","qt-plugins/platforms/qwindows.dll");
        verifyModule("qtCore","loop-runtime/Qt6Core.dll","runtime/Qt6Core.dll");
        runSpliceLoop(dir,report);
        return;
    }
    if (phase == "splice-monitor-stop") {
        report["processContext"] = exportProcessContext();
        if (dir.exists("monitor-ui-delays.txt")) {
            report["queuedTransport"] = QJsonObject{{"splice-a",checkQueuedTransport(dir, "splice-a", 24)},
                                                     {"splice-b",checkQueuedTransport(dir, "splice-b", 31)}};
        }
        report["splice-a"] = checkSpliceMonitorStop(dir, "splice-a", 24);
        report["splice-b"] = checkSpliceMonitorStop(dir, "splice-b", 31);
        return;
    }
    if (phase == "splice-monitor" || phase == "splice-open-check") {
        const bool checkOpens = phase == "splice-open-check";
        report["processContext"] = exportProcessContext();
        QFile orderFile(dir.filePath("monitor-order.txt"));
        require(orderFile.open(QIODevice::ReadOnly), "Missing splice measurement order");
        const auto order = orderFile.readAll().trimmed();
        require(order == "forward" || order == "reverse", "Invalid splice measurement order");
        const bool reverseOrder = order == "reverse";
        QJsonObject cases;
        cases["splice-a"] = checkSpliceMonitor(dir, "splice-a", 24, 63, reverseOrder, checkOpens);
        cases["splice-b"] = checkSpliceMonitor(dir, "splice-b", 31, 69, reverseOrder, checkOpens);
        report["cases"] = cases;
        return;
    }
    if (phase == "reimport-mp4") {
        report["splice-a"] = reimportSplice(dir, "splice-a", {{{"inputs/mp3/exact.mp4", 27, 51},
                                                               {"inputs/aac/prefix.mp4", 11, 50}}});
        report["splice-b"] = reimportSplice(dir, "splice-b", {{{"inputs/mp3/prefix.mp4", 19, 50},
                                                               {"inputs/aac/exact.mp4", 13, 51}}});
        return;
    }
    if (phase == "compressed-audio-boundary") { checkCompressedAudioBoundaries(dir,report); return; }
    if (phase == "export-change") { checkExportSourceChange(dir,report); return; }
    if (phase == "mixed-assets-change" || phase == "invalid-relocation") {
        checkMixedAssetChange(dir,report,phase == "invalid-relocation");return;
    }
    if (phase == "create") { buildProject(dir); return; }
    if (phase == "stale-color") { checkStaleColor(dir,report); return; }
    if (phase == "missing-color-metadata") { checkMissingColorMetadata(dir,report); return; }
    require(phase == "before" || phase == "relocate" || phase == "after", "Unknown phase");
    Editor editor;
    editor.show();
    require(QTest::qWaitForWindowExposed(&editor, 10000), "RDP editor is not exposed");
    const auto projectFile = dir.filePath("mixed.json");
    editor.openProject(projectFile);
    require(editor.project().clips.size() == 7 && editor.project().savedRanges.size() == 1, "Mixed project was not opened");
    auto* surface = editor.findChild<VideoSurface*>();
    require(surface, "Missing program monitor");
    if (phase == "relocate") {
        const auto original = editor.project();
        for (const auto& old : original.assets) {
            const auto moved = dir.filePath("media/" + QFileInfo(old.path).fileName());
            require(!QFileInfo::exists(old.path) && QFileInfo::exists(moved), "Relocation fixture has not moved");
            editor.relocateAsset(old.id, moved);
            until([&] { return editor.project().asset(old.id).path == moved; }, "editor asset relocation");
        }
        auto save = editor.findChildren<QAction*>();
        const auto action = std::find_if(save.begin(), save.end(), [](const QAction* a) { return a->shortcut() == QKeySequence::Save; });
        require(action != save.end(), "Missing Save action");
        (*action)->trigger();
        require(Project::load(projectFile) == editor.project(), "Saved relocation differs from the open project");
    }
    until([&] { return surface->presentedPosition() == 0 && !surface->updating() && !surface->frameImage().isNull(); }, "first program frame");
    report["paused"] = pausedPictures(editor, *surface, dir, phase);
    if (phase != "relocate") {
        report["playback"] = play(editor, *surface, dir, phase);
        exportRange(editor, dir.filePath(phase + ".mp4"));
    }
    if (phase == "after") report["sourceRgbAtNativeAndPreviewSize"] = sourceColorProbe(editor.project());
    editor.close();
    until([&] { return !editor.isVisible(); }, "release media handles");
}
}
int main(int argc, char** argv)
{
    MonitorApplication app(argc,argv);
    const auto args = app.arguments();
    if (args.contains("--render")) {
        qputenv("MLT_REPOSITORY", qgetenv("FRAMERAI_MIXED_PRODUCTION_MLT"));
        try {
            Runtime runtime;
            const auto evidence = QString::fromUtf8(qgetenv("FRAMERAI_SCOPE_EXPORT"));
            if (!evidence.isEmpty()) return scopeExportWorker(args,evidence);
            return renderProject(args);
        }
        catch (const std::exception& e) { std::fprintf(stderr,"%s\n",e.what()); return 1; }
    }
    const bool color = args.size() == 4 && args[2] == "color";
    if (!color && args.size() != 3) return 2;
    const QDir dir(args[1]);
    const auto phase = args[2];
    QJsonObject report{{"phase",phase}};
    try {
        require(qEnvironmentVariable("SDL_AUDIODRIVER") == "dummy" && !qEnvironmentVariableIsEmpty("FRAMERAI_TEST_JOB_ID"), "Missing isolated test environment");
        Runtime runtime;
        if (phase == "splice-open-check") {
            av_log_set_callback(openLog);
            av_log_set_level(AV_LOG_DEBUG);
            report["logMode"] = "format-counts";
        } else if (phase == "splice-scope") {
            report["logMode"] = "format-counts";
        } else if (phase == "splice-loop" || dir.exists("monitor-clean.txt")) {
            report["logMode"] = "default";
        } else {
            av_log_set_callback(readerLog);
            av_log_set_level(AV_LOG_DEBUG);
        }
        if (color) checkPreviewColor(dir,args[3],report);
        else run(dir,phase,report);
        report["framework"] = moduleFile(L"mlt-7.dll");
        report["ffmpeg"] = moduleFile(L"avformat-63.dll");
        report["reader"] = moduleFile(L"mltavformat.dll");
        report["sdl"] = moduleFile(L"mltsdl2.dll");
        report["status"] = "passed";
    } catch (const std::exception& e) {
        report["status"] = "failed";
        report["error"] = QString::fromUtf8(e.what());
        std::fprintf(stderr,"%s\n",e.what());
    }
    QJsonObject traces;
    { std::lock_guard guard(traceLock); for (auto it=headerReads.cbegin(); it!=headerReads.cend(); ++it) traces[it.key()]=it.value(); report["fallbacks"]=fallbacks; }
    report["headerReads"] = traces;
    writeFile(dir.filePath(phase + ".json"), QJsonDocument(report).toJson());
    return report["status"] == "passed" ? 0 : 1;
}
