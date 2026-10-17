#include "Preview.h"
#include <algorithm>

namespace cut {
Preview::Preview(bool captureAudio) : captureAudio_(captureAudio),worker_([this] { work(); }) {}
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
    wantedVersion_.store(++wanted_.version);
    frame_.image = {};
    wake_.notify_one();
}
void Preview::updateAudio(const Project& project,GraphFactory factory,int position,bool playing)
{
    std::lock_guard guard(mutex_);
    wanted_.factory=std::move(factory);wanted_.audio=project;
    wanted_.position=position;wanted_.playing=playing;
    wanted_.time=std::chrono::steady_clock::now();wantedVersion_.store(++wanted_.version);wake_.notify_one();
}
void Preview::transport(int position, bool playing)
{
    std::lock_guard guard(mutex_);
    wanted_.position = position;
    wanted_.playing = playing;
    wanted_.time = std::chrono::steady_clock::now();
    wantedVersion_.store(++wanted_.version);
    wake_.notify_one();
}
PreviewFrame Preview::latest()
{
    std::lock_guard guard(mutex_);
    if (frame_.version != wanted_.version) return {};
    return frame_;
}
void Preview::shutdown()
{
    std::lock_guard guard(mutex_);
    stopping_ = true;
    wantedVersion_.store(++wanted_.version);
    wake_.notify_one();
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
        std::lock_guard guard(self.mutex_);
        if (self.active_.version != self.wanted_.version) return;
        if(timing.request)timing.published=previewClockNs();
        self.frame_ = {std::move(owned), frame.get_position(), self.length_,
                       self.active_.version, self.frame_.serial + 1,
                       std::chrono::duration<double, std::milli>(std::chrono::steady_clock::now()
                           - self.active_.time).count(), {},std::move(pcm),std::move(timing)};
    } catch (const std::exception& error) {
        std::lock_guard guard(self.mutex_);
        self.frame_.error = QString::fromUtf8(error.what());
        self.frame_.version = self.active_.version;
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
            if(previewTimingEnabled())for(const auto& producer:graph->diagnosticVideoProducers)
                producer->set("localcut.preview.version",qint64(request.version));
            if(request.audio)graph->updateAudio(*request.audio);
            graph->root->set("eof", "pause");
            require(graph->root->seek(std::clamp(request.position, 0, std::max(0, length_ - 1))) == 0,
                    "预览定位失败。");
            require(graph->root->set_speed(request.playing ? 1.0 : 0.0) == 0, "设置播放速度失败。");
            if (wantedVersion_.load() != request.version) continue;
            if(request.playing){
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
            frame_.image = {};
            frame_.error = QString::fromUtf8(error.what());
            frame_.version = request.version;
        }
    }
    if (consumer) consumer->stop();
    listener.reset(); consumer.reset(); if(graph)graph->flushDecodeDiagnostic(); graph.reset();
    finished_.store(true);
}
}
