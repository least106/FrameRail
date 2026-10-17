#pragma once
#include "Graph.h"
#include <QImage>
#include <atomic>
#include <condition_variable>
#include <functional>
#include <mutex>
#include <thread>

namespace cut {
using GraphFactory = std::function<std::unique_ptr<Graph>()>;
struct PreviewFrame {
    QImage image;
    int position = 0;
    int length = 0;
    quint64 version = 0;
    quint64 serial = 0;
    double requestMs = 0;
    QString error;
    std::vector<float> audio; // Opt-in diagnostic copy of the delivered frame's PCM.
    PreviewTiming timing;
};
// No QObject is captured by media callbacks. Only one pending request and one
// completed image are retained; all MLT control calls belong to worker_.
class Preview {
public:
    explicit Preview(bool captureAudio = false);
    ~Preview();
    void setGraph(GraphFactory factory, int position, bool playing);
    void transport(int position, bool playing);
    void updateAudio(const Project& project, GraphFactory factory, int position, bool playing);
    PreviewFrame latest();
    void shutdown();
    bool finished() const { return finished_.load(); }
    quint64 graphBuildCount() const { return graphBuilds_.load(); }
    quint64 requestVersion() const { return wantedVersion_.load(); }
private:
    struct Request {
        GraphFactory factory;
        quint64 graphVersion = 0, version = 0;
        int position = 0;
        bool playing = false;
        std::optional<Project> audio;
        std::chrono::steady_clock::time_point time;
    };
    static void showFrame(mlt_properties, void* object, mlt_event_data data) noexcept;
    void work();
    std::mutex mutex_;
    std::condition_variable wake_;
    Request wanted_;
    PreviewFrame frame_;
    bool stopping_ = false;
    std::atomic_bool finished_ = false;
    std::atomic<quint64> graphBuilds_ = 0;
    std::atomic<quint64> wantedVersion_ = 0;
    // Worker changes callback state only after consumer.stop() joins callbacks.
    Request active_;
    PreviewTiming activeTiming_;
    int length_ = 0;
    int width_ = 1920, height_ = 1080;
    const bool captureAudio_;
    std::thread worker_;
};
}
