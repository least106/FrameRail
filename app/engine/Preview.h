#pragma once
#include "Graph.h"
#include <QImage>
#include <QObject>
#include <atomic>
#include <condition_variable>
#include <functional>
#include <mutex>
#include <thread>
#include <vector>

namespace cut {
using GraphFactory = std::function<std::unique_ptr<Graph>()>;
struct FrameStamp {
    int position;
    quint64 version, serial;
    qint64 ns;
};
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
// Only the editor needs a short history of completed images. MLT control
// stays on worker_ and media callbacks never capture the GUI or wait for paint.
class Preview : public QObject {
    Q_OBJECT
public:
    enum class Delivery { Latest, Ordered };
    explicit Preview(bool captureAudio = false, Delivery delivery = Delivery::Latest);
    ~Preview() override;
    void setGraph(GraphFactory factory, int position, bool playing);
    void transport(int position, bool playing);
    void updateAudio(const Project& project, GraphFactory factory, int position, bool playing);
    PreviewFrame latest();
    PreviewFrame nextForDisplay(quint64 afterSerial);
    void beginPublicationTrace();
    std::vector<FrameStamp> endPublicationTrace();
    void shutdown();
    bool finished() const { return finished_.load(); }
    quint64 graphBuildCount() const { return graphBuilds_.load(); }
    quint64 requestVersion() const { return wantedVersion_.load(); }
signals:
    // Wake the editor without putting an image or GUI pointer in the event queue.
    void displayReady();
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
    void submitLocked();
    void failLocked(quint64 version, const char* message);
    std::mutex mutex_;
    std::condition_variable wake_;
    Request wanted_;
    std::vector<PreviewFrame> frames_;
    quint64 serial_ = 0;
    bool displayWakePending_ = false;
    std::vector<FrameStamp> publications_;
    bool tracing_ = false;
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
