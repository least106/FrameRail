#pragma once
#include "model/Project.h"
#include "ExportContainer.h"
#include <QJsonArray>
#include <optional>
#include <memory>

namespace cut {
// IPC uses the machine's monotonic clock; only offsets from task start go to disk.
qint64 exportClockMs();
void exportStage(const QString& name);
void exportDetail(const QString& key, const QJsonValue& value);
void exportWorkerEnd(const QString& result);
void exportProgress(int percent);
QJsonObject exportProcessContext();
// Reads bounded encoded video data, including MP4 with a large front index.
// Requested settings are never evidence.
QJsonObject exportH264Evidence(const QString& output);
// Validates the codec/experiment combination and resolves the software default without changing hardware encoder settings.
int exportVideoThreads(const QString& codec, std::optional<int> experimentalH264Threads = std::nullopt);
struct NvencSettings {
    int cq = 20;
    QString preset = "p5";
};
NvencSettings exportNvencSettings(const QString& codec, std::optional<NvencSettings> requested = std::nullopt);
enum class H264Quality { Current, Balanced, Smaller };
QString h264QualityName(H264Quality quality);
H264Quality h264QualityFromName(const QString& name);
// Resolve once at task creation. The worker validates this complete snapshot
// against the same finite mapping before it creates any media or engine graph.
struct ResolvedExportSettings {
    QString codec, configurationSource, qualityMode, preset, muxer, muxFlags;
    ExportContainer container = ExportContainer::Mkv;
    int videoEncoderThreads = 0, quality = 0;
    QString audioCodec = "aac";
    int audioBitrate = 320000, sampleRate = 48000, channels = 2;
    std::optional<int> experimentalH264Threads;
    std::optional<NvencSettings> h264NvencSettings;
    std::optional<H264Quality> requestedQuality, qualityLevel;
    QJsonObject json() const;
};
ResolvedExportSettings resolveExportSettings(const QString& codec,
    std::optional<int> experimentalH264Threads = std::nullopt,
    std::optional<NvencSettings> h264NvencSettings = std::nullopt,
    std::optional<H264Quality> quality = std::nullopt,
    ExportContainer container = ExportContainer::Mkv);
ResolvedExportSettings exportSettingsFromJson(const QJsonObject& value);
// Only the disposable H.264 NVENC worker enables this process-wide observer.
// Its lifetime must enclose the consumer lifetime, including exceptional teardown.
class NvencEvidence final {
public:
    NvencEvidence();
    ~NvencEvidence();
    NvencEvidence(const NvencEvidence&) = delete;
    NvencEvidence& operator=(const NvencEvidence&) = delete;
    QJsonObject result() const;
private:
    struct State;
    std::unique_ptr<State> state_;
};
class ExportTrace {
public:
    ExportTrace(const Project& project, const QString& target, const QString& staged, Range range, const QString& codec,
                std::optional<int> experimentalH264Threads = std::nullopt,
                std::optional<NvencSettings> h264NvencSettings = std::nullopt,
                std::optional<H264Quality> quality = std::nullopt,
                ExportContainer container = ExportContainer::Mkv);
    ExportTrace(const Project& project, const QString& target, const QString& staged, Range range,
                const ResolvedExportSettings& settings);
    void phase(const QString& name, qint64 at = -1, const QString& previousResult = "complete");
    void detail(const QString& key, const QJsonValue& value);
    void end(const QString& status, const QString& error, bool retained);
    QString path() const { return path_; }
    QString warning() const { return warning_; }
    QString currentPhase() const { return phase_; }
private:
    void close(qint64 at, const QString& result);
    bool save();
    QJsonObject report_;
    QJsonArray phases_;
    QString path_, phase_ = "prepare", warning_;
    qint64 start_, boundary_ = 0;
};
}
