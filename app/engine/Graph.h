#pragma once
#include <Mlt.h>
#include <QString>
#include <memory>
#include "model/Project.h"

namespace cut {
void require(bool ok, const QString& message);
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
    explicit Graph(bool half = false);
    // Only call with the consumer stopped and all frame readers joined.
    void updateAudio(const Project& project);
};
std::unique_ptr<Graph> sourceGraph(const QString& path, bool half = false);
std::unique_ptr<Graph> stillImageGraph(const Asset& asset, int width, int height);
std::unique_ptr<Graph> stillSourceGraph(const Asset& asset, bool half = false);
std::unique_ptr<Graph> projectGraph(const Project& project, bool half = false);
}
