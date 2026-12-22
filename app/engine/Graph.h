#pragma once
#include <Mlt.h>
#include <QString>
#include <memory>
#include "model/Project.h"
#include "PreviewTiming.h"

namespace cut {
void require(bool ok, const QString& message);
void configureVideoColor(Mlt::Producer& producer, const Stream& stream);
// Factory outlives all graphs; profile outlives its root and consumers.
class Runtime {
public:
    Runtime();
    ~Runtime();
    Runtime(const Runtime&) = delete;
    Runtime& operator=(const Runtime&) = delete;
};
struct Graph {
    Mlt::Profile profile;
    std::unique_ptr<Mlt::Producer> root;
    struct AudioControl { ClipId clip; int track; std::unique_ptr<Mlt::Filter> filter; };
    std::vector<AudioControl> audioControls;
    std::vector<std::unique_ptr<Mlt::Producer>> audioReaders;
    // Only update while readers are stopped; callback and context outlive the graph.
    void setAudioCancellation(int (*callback)(void*), void* context);
    QJsonArray constructionTimings; // Opt-in, at most 128 producer records per graph.
    // Populated only for opt-in decoder diagnostics; no still-image producers.
    std::vector<std::unique_ptr<Mlt::Producer>> diagnosticVideoProducers;
    explicit Graph(bool half = false);
    // Caller must stop/join all consumers before requesting the bounded snapshot.
    void flushDecodeDiagnostic();
    // Only call with the consumer stopped and all frame readers joined.
    void updateAudio(const Project& project);
};
std::unique_ptr<Graph> sourceGraph(const QString& path, bool half = false);
std::unique_ptr<Graph> stillImageGraph(const Asset& asset, int width, int height);
std::unique_ptr<Graph> stillSourceGraph(const Asset& asset, bool half = false);
bool singleSourcePreviewEnabled();
std::unique_ptr<Graph> sourcePreviewGraph(const Asset& asset, int audioStream, bool half = false);
std::unique_ptr<Graph> sourceTimelinePreviewGraph(const Project& source, bool half);
std::unique_ptr<Graph> projectPreviewGraph(const Project& project, bool half = false);
std::unique_ptr<Graph> projectGraph(const Project& project, bool half = false, std::optional<Range> renderRange = {});
}
