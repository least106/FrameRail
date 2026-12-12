#include "Preview.h"
#include <algorithm>

namespace cut {
// Completed RGB images only, independent of consumer read-ahead. At 30 fps
// 12 slots cover a 350 ms GUI interruption plus a frame of scheduling slack.
// Overwrite the oldest on sustained overload instead of delaying audio.
static constexpr int displayHistory = 12;
Preview::Preview(bool captureAudio, Delivery delivery)
    : frames_(delivery == Delivery::Ordered ? displayHistory : 1),
      captureAudio_(captureAudio), worker_([this] { work(); }) {}
Preview::~Preview() { shutdown(); worker_.join(); }
void Preview::setGraph(GraphFactory factory, int position, bool playing)
{
    std::lock_guard guard(mutex_);
    wanted_.factory = std::move(factory);
    wanted_.audio.reset();
    ++wanted_.graphVersion;
    wanted_.position = position;
    wanted_.playing = playing;
    wanted_.time = std::chrono::steady_clock::now();
    submitLocked();
}
void Preview::updateAudio(const Project& project,GraphFactory factory,int position,bool playing)
{
    std::lock_guard guard(mutex_);
    wanted_.factory=std::move(factory);wanted_.audio=project;
    wanted_.position=position;wanted_.playing=playing;
    wanted_.time=std::chrono::steady_clock::now();
    submitLocked();
}
void Preview::transport(int position, bool playing)
{
    std::lock_guard guard(mutex_);
    wanted_.position = position;
    wanted_.playing = playing;
    wanted_.time = std::chrono::steady_clock::now();
    submitLocked();
}
void Preview::submitLocked()
{
    wantedVersion_.store(++wanted_.version);
    for (auto& frame : frames_) frame = {};
    displayWakePending_ = false;
    wake_.notify_one();
}
void Preview::failLocked(quint64 version, const char* message)
{
    if (version != wanted_.version) return;
    auto& frame = frames_[serial_ % frames_.size()];
    frame = {};
    frame.version = version;
    frame.error = QString::fromUtf8(message);
}
PreviewFrame Preview::latest()
{
    std::lock_guard guard(mutex_);
    return frames_[serial_ % frames_.size()];
}
PreviewFrame Preview::nextForDisplay(quint64 afterSerial)
{
    std::lock_guard guard(mutex_);
    displayWakePending_ = false;
    const auto& newest = frames_[serial_ % frames_.size()];
    if (!newest.error.isEmpty()) return newest;
    const PreviewFrame* next = nullptr;
    for (auto& frame : frames_) {
        // Release consumed images promptly. Keep latest() non-destructive.
        if (frame.serial && frame.serial <= afterSerial && frame.serial != serial_)
            frame = {};
        if (frame.version == wanted_.version && frame.serial > afterSerial
            && (!next || frame.serial < next->serial))
            next = &frame;
    }
    return next ? *next : PreviewFrame{};
}
void Preview::beginPublicationTrace()
{
    std::lock_guard guard(mutex_);
    publications_.clear();
    publications_.reserve(128);
    tracing_ = true;
}
std::vector<FrameStamp> Preview::endPublicationTrace()
{
    std::lock_guard guard(mutex_);
    tracing_ = false;
    return std::move(publications_);
}
void Preview::shutdown()
{
    std::lock_guard guard(mutex_);
    stopping_ = true;
    submitLocked();
}
void Preview::showFrame(mlt_properties, void* object, mlt_event_data data) noexcept
{
    auto& self = *static_cast<Preview*>(object);
    if (self.active_.version != self.wantedVersion_.load()) return;
    try {
        auto timing=self.activeTiming_;
        if(timing.request)timing.imageBegin=previewClockNs();
        Mlt::Frame frame(mlt_event_data_to_frame(data));
        auto format = mlt_image_rgb;
        int width = self.width_, height = self.height_;
        const auto* pixels = frame.get_image(format, width, height);
        require(pixels && format == mlt_image_rgb && width > 0 && height > 0,
                "预览帧解码失败。");
        if(timing.request)timing.imageEnd=previewClockNs();
        QImage image(pixels, width, height, width * 3, QImage::Format_RGB888);
        // One owned copy before MLT releases the borrowed frame memory.
        auto owned = image.copy();
        if(timing.request)timing.copyEnd=previewClockNs();
        std::vector<float> pcm;
        if(self.captureAudio_&&self.active_.playing){auto audioFormat=mlt_audio_f32le;int rate=48000,channels=2,samples=1600;
            const auto* audio=static_cast<float*>(frame.get_audio(audioFormat,rate,channels,samples));
            require(audio&&audioFormat==mlt_audio_f32le&&rate==48000&&channels==2&&samples==1600,"播放 PCM 格式错误。");pcm.assign(audio,audio+channels*samples);
        }
        std::unique_lock guard(self.mutex_);
        if (self.active_.version != self.wanted_.version) return;
        // Keep a failure visible until the editor replaces this request.
        if (!self.frames_[self.serial_ % self.frames_.size()].error.isEmpty()) return;
        if(timing.request)timing.published=previewClockNs();
        ++self.serial_;
        auto& published = self.frames_[self.serial_ % self.frames_.size()];
        published = {std::move(owned), frame.get_position(), self.length_,
                     self.active_.version, self.serial_,
                     std::chrono::duration<double, std::milli>(std::chrono::steady_clock::now()
                         - self.active_.time).count(), {}, std::move(pcm), std::move(timing)};
        // Bound diagnostic storage and never allocate it in a media callback.
        if (self.tracing_ && self.publications_.size() < self.publications_.capacity())
            self.publications_.push_back({published.position, published.version,
                                          published.serial, previewClockNs()});
        if (self.frames_.size() > 1 && !self.displayWakePending_) {
            self.displayWakePending_ = true;
            guard.unlock();
            emit self.displayReady();
        }
    } catch (const std::exception& error) {
        std::lock_guard guard(self.mutex_);
        self.failLocked(self.active_.version, error.what());
    }
}
void Preview::work()
{
    std::unique_ptr<Graph> graph;
    std::unique_ptr<Mlt::Consumer> consumer;
    std::unique_ptr<Mlt::Event> listener;
    quint64 handled = 0, built = 0;
    for (;;) {
        Request request;
        {
            std::unique_lock lock(mutex_);
            wake_.wait(lock, [&] { return stopping_ || wanted_.version != handled; });
            if (stopping_) break;
            request = wanted_;
            handled = request.version;
        }
        try {
            PreviewTiming timing;
            if(previewTimingEnabled()){
                timing.request=std::chrono::duration_cast<std::chrono::nanoseconds>(request.time.time_since_epoch()).count();
                timing.worker=previewClockNs();
            }
            // Consumer::stop joins read-ahead/audio/video threads. No graph or
            // callback data is mutated while a consumer can still access it.
            if (consumer) require(consumer->stop() == 0, "停止预览 consumer 失败。");
            if (wantedVersion_.load() != request.version) continue;
            // stop() drains/join readers; SDL clears audio_avail on exit. Purge
            // read-ahead before restarting, retaining the prepared media graph.
            if(consumer)consumer->purge();
            if(timing.request)timing.stopped=previewClockNs();
            if (!graph || built != request.graphVersion) {
                listener.reset();
                consumer.reset();
                if(graph)graph->flushDecodeDiagnostic();
                graph.reset();
                if (!request.factory) continue;
                if(timing.request)timing.graphBegin=previewClockNs();
                graph = request.factory();
                if(timing.request){timing.graphEnd=previewClockNs();timing.producers=graph->constructionTimings;}
                ++graphBuilds_;
                length_ = graph->root->get_playtime();
                width_ = graph->profile.width(); height_ = graph->profile.height();
                consumer = std::make_unique<Mlt::Consumer>(graph->profile, "sdl2_audio");
                require(consumer->is_valid(), "MLT sdl2_audio 插件不可用。");
                consumer->set("real_time", 1);
                consumer->set("mlt_image_format", "rgb");
                consumer->set("rescale", "bilinear");
                consumer->set("buffer", 4);
                consumer->set("prefill", 1);
                consumer->set("audio_buffer", 512);
                consumer->set("frequency", 48000);
                consumer->set("channels", 2);
                consumer->set("scrub_audio", 0);
                require(consumer->connect(*graph->root) == 0, "连接预览图失败。");
                listener.reset(consumer->listen("consumer-frame-show", this, &Preview::showFrame));
                require(listener && listener->is_valid(), "注册预览回调失败。");
                built = request.graphVersion;
            }
            if(timing.request)timing.consumerReady=previewClockNs();
            activeTiming_=std::move(timing);
            active_ = request;
            graph->setAudioCancellation([](void* context) -> int {
                const auto* preview=static_cast<Preview*>(context);
                return preview->wantedVersion_.load()!=preview->active_.version;
            },this);
            if(previewTimingEnabled())for(const auto& producer:graph->diagnosticVideoProducers)
                producer->set("localcut.preview.version",qint64(request.version));
            if(request.audio)graph->updateAudio(*request.audio);
            graph->root->set("eof", "pause");
            require(graph->root->seek(std::clamp(request.position, 0, std::max(0, length_ - 1))) == 0,
                    "预览定位失败。");
            require(graph->root->set_speed(request.playing ? 1.0 : 0.0) == 0, "设置播放速度失败。");
            if (wantedVersion_.load() != request.version) continue;
            if(request.playing){
                // Hold the first frame until its successor is ready on multi-clip playback.
                consumer->set("framerai.audio_preroll", graph->audioReaders.size() > 1 &&
                              request.position < length_ - 1);
                require(consumer->start() == 0, "启动声音/预览输出失败。");
                consumer->set("refresh", 1);
            }else{
                if(activeTiming_.request)activeTiming_.frameRequest=previewClockNs();
                auto frame=std::unique_ptr<Mlt::Frame>(graph->root->get_frame());
                if(activeTiming_.request)activeTiming_.frameReady=previewClockNs();
                require(frame&&frame->is_valid(),"暂停定位未得到视频帧。");
                showFrame(nullptr,this,mlt_event_data_from_frame(frame->get_frame()));
            }
        } catch (const std::exception& error) {
            if (consumer) consumer->stop();
            listener.reset(); consumer.reset(); if(graph)graph->flushDecodeDiagnostic(); graph.reset(); built=0;
            std::lock_guard guard(mutex_);
            failLocked(request.version, error.what());
        }
    }
    if (consumer) consumer->stop();
    listener.reset(); consumer.reset(); if(graph)graph->flushDecodeDiagnostic(); graph.reset();
    finished_.store(true);
}
}
