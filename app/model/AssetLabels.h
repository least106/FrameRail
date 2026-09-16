#pragma once
#include "Project.h"
#include <QHash>
namespace cut {
struct AssetLabel { QString name, context, instance; };
QHash<AssetId,AssetLabel> assetLabels(const std::vector<Asset>& assets);
}
