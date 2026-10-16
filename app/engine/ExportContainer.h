#pragma once
#include <QJsonObject>
#include <QString>

namespace cut {
enum class ExportContainer { Mkv, Mp4 };
QString exportContainerName(ExportContainer container);
ExportContainer exportContainerFromName(const QString& name);
QString exportContainerExtension(ExportContainer container);
QString exportMuxerName(ExportContainer container);
// UI normalization accepts an empty path; the backend validator does not.
QString normalizeExportPath(const QString& path, ExportContainer container);
void validateExportTargetSuffix(const QString& path, ExportContainer container);
// Evidence failures return available=false with a reason; timeout=true preserves staged media.
// The budget may only be reduced (0..2000 ms); zero supports deterministic timeout checks.
QJsonObject exportContainerEvidence(const QString& path, ExportContainer container, int timeoutMs = 2000);
// MP4: locate a real AVC sample through bounded sample-table reads.
// Other input preserves the historical bounded MKV-prefix evidence reader.
QJsonObject boundedH264Evidence(const QString& path, int timeoutMs = 2000);
}
