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
    explicit Graph(bool half = false);
};
std::unique_ptr<Graph> sourceGraph(const QString& path, bool half = false);
std::unique_ptr<Graph> projectGraph(const Project& project, bool half = false);
}
