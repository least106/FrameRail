#pragma once
#include <QJsonObject>
#include <QString>
#include <QUuid>
#include <algorithm>
#include <functional>
#include <optional>
#include <vector>

namespace cut {
struct Frame { int value = 0; auto operator<=>(const Frame&) const = default; };
struct SourceTime { qint64 ticks = 0; auto operator<=>(const SourceTime&) const = default; };
struct FrameRate { int numerator = 30, denominator = 1; };
constexpr qint64 timebase = 90000;
SourceTime frameTime(Frame frame, FrameRate rate = {});
Frame floorFrame(SourceTime time, FrameRate rate = {});
struct Range {
    Frame start, end;
    bool operator==(const Range&) const = default;
    bool valid() const { return start.value >= 0 && end > start; }
};
// Stable track IDs. Inactive slots may be reused; display order is independent.
enum class Track : int { Video = 0, Original = 1, External = 2 };
enum class EffectKind : int { Zoom, Crop, Volume };
using ClipId = QUuid;
using AssetId = QUuid;
enum class RangeScope { Clip, Track, Sequence };
struct RangeTarget {
    RangeScope scope = RangeScope::Clip;
    Track track = Track::Video;
    ClipId clip;
    // Explicit effect targets; empty means the display track for legacy callers.
    std::vector<Track> tracks;
    std::vector<Track> targets() const { return tracks.empty()?std::vector<Track>{track}:tracks; }
    bool sameTargets(const RangeTarget& other)const {
        auto a=targets(),b=other.targets();std::sort(a.begin(),a.end());std::sort(b.begin(),b.end());
        return scope==other.scope&&(scope!=RangeScope::Clip||clip==other.clip)&&a==b;
    }
    bool operator==(const RangeTarget& other) const { return scope==other.scope&&track==other.track&&clip==other.clip&&targets()==other.targets(); }
};
struct Region {
    Range span;
    bool content = false;
    bool operator==(const Region&) const = default;
};
using SavedRangeId = QUuid;
struct SavedRange {
    SavedRangeId id = QUuid::createUuid();
    QString name;
    Range span;
    RangeTarget target;
    bool operator==(const SavedRange&) const = default;
};
struct Stream {
    bool operator==(const Stream&) const = default;
    int index = -1;
    bool video = false;
    QString codec, language, name, layout, pixelFormat, colorSpace, transfer, primaries;
    int width = 0, height = 0, channels = 0, sampleRate = 0;
    QString rate, averageRate, sourceTimebase;
    // Older projects did not store range. An engaged empty string is a probed, untagged stream.
    std::optional<QString> colorRange;
    bool usesBt601() const {
        return colorSpace == "smpte170m" || colorSpace == "bt470bg";
    }
    bool hasSupportedColorTags() const {
        const bool standard709 = (colorSpace.isEmpty() || colorSpace == "bt709")
            && (primaries.isEmpty() || primaries == "bt709") && (transfer.isEmpty() || transfer == "bt709");
        if (standard709 && colorRange != QStringLiteral("pc")) return true;
        const bool matrixAndTransfer = (colorSpace == "smpte170m" && transfer == "smpte170m")
            || ((colorSpace == "bt709" || colorSpace == "bt470bg") && transfer == "bt709");
        return matrixAndTransfer && (primaries == "bt709" || primaries == "smpte170m" || primaries == "bt470bg");
    }
    bool needsColorConversion() const {
        return usesBt601() || (!primaries.isEmpty() && primaries != "bt709") || colorRange == QStringLiteral("pc");
    }
};
enum class AssetKind { Media, Image };
constexpr qint64 maximumImagePixels = 32000000;
struct ImageInfo {
    bool operator==(const ImageInfo&) const = default;
    // Display dimensions after applying the original EXIF orientation.
    int width = 0, height = 0;
    QString format, colorSpace;
    bool assumedSrgb = false, hasAlpha = false;
    int orientation = 1;
};
struct Asset {
    bool operator==(const Asset&) const = default;
    AssetId id = QUuid::createUuid();
    QString path;
    SourceTime duration;
    std::vector<Stream> streams;
    AssetKind kind = AssetKind::Media;
    std::optional<ImageInfo> image;
    bool isImage() const { return kind == AssetKind::Image; }
    bool hasVideo() const { return isImage() || videoIndex() >= 0; }
    int videoIndex() const;
    int audioIndex() const;
    const Stream& stream(int index) const;
};
struct Effect {
    bool operator==(const Effect&) const = default;
    EffectKind kind = EffectKind::Zoom;
    SourceTime start, end;
    double first = 1, last = 1; // linear amplitude / scale; crop uses first as inset fraction
    double value(SourceTime time) const;
};
struct Clip {
    bool operator==(const Clip&) const = default;
    ClipId id = QUuid::createUuid();
    AssetId asset;
    Track track = Track::Video;
    int stream = -1;
    Frame start, duration;
    SourceTime sourceIn; // Media source time; images use a virtual, frame-aligned effect clock.
    QUuid link;
    double gain = 1;
    std::vector<Effect> effects;
    Frame end() const { return {start.value + duration.value}; }
    // The exclusive timeline end maps to the exclusive source end as well.
    Frame sourceFrameAt(Frame position) const {
        return {floorFrame(sourceIn).value + (position.value - start.value)};
    }
};
struct TrackState { bool muted = false, solo = false, locked = false; double gain = 1; bool video = false; int pairedAudio = -1; bool operator==(const TrackState&) const = default; };
struct Placement { std::vector<TrackState> tracks; std::vector<Clip> clips; std::vector<Track> order; };
using MarkerId = QUuid;
struct Marker {
    MarkerId id = QUuid::createUuid();
    Frame position;
    QString name;
    std::optional<Track> track; // No owner means an explicit sequence marker.
    bool operator==(const Marker&) const = default;
};
struct Project {
    bool operator==(const Project&) const = default;
    std::vector<Asset> assets;
    std::vector<Clip> clips;
    // The first three typed slots remain stable; the external audio slot starts inactive.
    std::vector<TrackState> tracks{{false,false,false,1,true,1},{},{}};
    // Live IDs only; removing a track does not renumber the other slots.
    std::vector<Track> trackOrder{Track::Video,Track::Original};
    std::optional<Range> range;
    std::vector<Marker> markers;
    std::vector<SavedRange> savedRanges;
    QString rangeIssue(Range span, const RangeTarget& target) const;
    void selectRange(Range span, const RangeTarget& target);
    Range markerSpan(const std::vector<MarkerId>& ids, int edge, const RangeTarget& target) const;
    const SavedRange& savedRange(const SavedRangeId& id) const;
    QString savedRangeIssue(const SavedRange& value) const;
    SavedRangeId saveRange(const RangeTarget& target, const QString& name = {});
    void updateRange(const SavedRangeId& id, const RangeTarget& target);
    void renameRange(const SavedRangeId& id, const QString& name);
    void removeRange(const SavedRangeId& id);
    void activateRange(const SavedRangeId& id);
    const Marker& marker(const MarkerId& id) const;
    MarkerId addMarker(Frame position, std::optional<Track> track);
    bool markerApplies(const Marker& marker, Track track) const;
    void moveMarker(const MarkerId& id, Frame position);
    void removeMarker(const MarkerId& id);
    // 0: two markers; -1/+1: one marker to target start/end.
    void markerRange(const std::vector<MarkerId>& ids, int edge, Track target, std::optional<ClipId> selected);
    // Derived display/selection data; gaps remain explicit and never become clips.
    std::vector<Region> regions(const RangeTarget& target) const;
    bool sameRender(const Project& other, bool ignoreAudioControls = false) const;
    Frame length() const;
    const Asset& asset(const AssetId& id) const;
    const Clip& clip(const ClipId& id) const;
    Clip& clip(const ClipId& id);
    void validate() const;
    bool hasTrack(Track id) const;
    bool isVideo(Track id) const;
    Track firstTrack(bool video) const;
    QString emptyTrackIssue(Track id) const;
    void removeEmptyTrack(Track id);
    QString trackName(Track id) const;
    std::vector<Track> trackGroup(Track id) const;
    int trackDropRow(Track id, int beforeRow) const;
    void reorderTrack(Track id, int beforeRow);
    // No target requests a new audio track, allocated only in the placement plan.
    Placement planInsert(const AssetId& id, Frame at, std::optional<Track> target, int audioStream) const;
    Placement planMove(const ClipId& id, Frame at, std::optional<Track> target = {}) const;
    ClipId insert(const AssetId& id, Frame at, std::optional<Track> target, int audioStream);
    void move(const ClipId& id, Frame at, std::optional<Track> target = {});
    void trim(const ClipId& id, Frame newStart, Frame newEnd);
    void split(const ClipId& id, Frame at);
    // Interior clips on explicit targets, including their linked companions.
    std::vector<ClipId> splitTargets(const RangeTarget& target, Frame at) const;
    void splitAt(const RangeTarget& target, Frame at);
    void remove(const ClipId& id);
    void toggleLink(const ClipId& id);
    void effect(Track target, std::optional<ClipId> selected, EffectKind kind, double first, double last);
    void effect(const RangeTarget& target, EffectKind kind, double first, double last);
    void splitRange(const RangeTarget& target);
    void save(const QString& file) const;
    static Project load(const QString& file, int* loadedVersion = nullptr);
    QJsonObject json(const QString& directory) const;
    static Project fromJson(const QJsonObject& json, const QString& directory);
private:
    Placement place(Placement plan) const;
    std::vector<ClipId> linked(const ClipId& id) const;
};
// Commands are transactional snapshots. A failed validation leaves current and history untouched.
class History {
public:
    Project project;
    bool apply(const std::function<void(Project&)>& edit);
    bool undo();
    bool redo();
    void reset(Project value = {});
private:
    std::vector<Project> undo_, redo_;
};
}
