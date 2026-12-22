#include "Project.h"
#include "engine/Graph.h"
#include <QDir>
#include <QHash>
#include <QFile>
#include <QFileInfo>
#include <QJsonArray>
#include <QJsonDocument>
#include <QSaveFile>
#include <algorithm>
#include <cmath>
#include <set>

namespace cut {
namespace {
constexpr int maximumFrames = 30 * 60 * 60 * 24;
constexpr qint64 maximumProjectBytes = 16 * 1024 * 1024;
constexpr int maximumStreamIndex = 10000;
constexpr int maximumStreamSize = 16384;
constexpr int maximumChannels = 64;
constexpr int maximumSampleRate = 384000;
bool validAssetPath(const QString& path)
{
    return !path.trimmed().isEmpty() && !path.contains(QChar::Null);
}
void checkGain(double value) { require(std::isfinite(value) && value >= 0 && value <= 8, "增益必须在 0–8 之间。"); }
int index(Track track) { return static_cast<int>(track); }
bool intersects(SourceTime a, SourceTime b, SourceTime c, SourceTime d) { return a < d && c < b; }
qint64 integer(const QJsonObject& object, const char* name, qint64 low, qint64 high)
{
    const auto value = object.value(QLatin1String(name));
    const auto number = value.toDouble(std::numeric_limits<double>::quiet_NaN());
    require(value.isDouble() && std::isfinite(number) && std::floor(number) == number
            && number >= double(low) && number <= double(high), QString("工程字段无效：%1").arg(name));
    return static_cast<qint64>(number);
}
double real(const QJsonObject& object, const char* name)
{
    const auto value = object.value(QLatin1String(name));
    require(value.isDouble() && std::isfinite(value.toDouble()), QString("工程数值无效：%1").arg(name));
    return value.toDouble();
}
QString string(const QJsonObject& object, const char* name)
{
    require(object.value(QLatin1String(name)).isString(), QString("工程文本无效：%1").arg(name));
    return object.value(QLatin1String(name)).toString();
}
bool boolean(const QJsonObject& object, const char* name)
{
    require(object.value(QLatin1String(name)).isBool(), QString("工程开关无效：%1").arg(name));
    return object.value(QLatin1String(name)).toBool();
}
QJsonArray array(const QJsonObject& object, const char* name)
{
    require(object.value(QLatin1String(name)).isArray(), QString("工程列表无效：%1").arg(name));
    return object.value(QLatin1String(name)).toArray();
}
void checkTarget(const RangeTarget& target, const Project& project) {
    require(target.scope>=RangeScope::Clip&&target.scope<=RangeScope::Sequence&&project.hasTrack(target.track),"范围目标类型无效。");
    std::set<Track> unique;for(auto track:target.targets())require(project.hasTrack(track)&&unique.insert(track).second,"范围目标轨道无效或重复。");
    require(target.scope!=RangeScope::Clip||(!target.clip.isNull()&&unique.size()==1&&*unique.begin()==target.track),"请选择一个有效片段目标。");
}
Track reserveTrack(Placement& plan,const TrackState& state){
    int slot=int(plan.tracks.size());
    for(int i=state.video?3:2;i<int(plan.tracks.size());++i)if(std::find(plan.order.begin(),plan.order.end(),Track(i))==plan.order.end()){
        if(slot==int(plan.tracks.size()))slot=i;
        if(plan.tracks[i].video==state.video){slot=i;break;}
    }
    require(slot<128,"轨道数量已达上限。");
    if(slot==int(plan.tracks.size()))plan.tracks.push_back(state);else plan.tracks[slot]=state;
    plan.order.push_back(Track(slot));return Track(slot);
}
Track reserveAudio(Placement& plan,Track video){
    int audio=plan.tracks[index(video)].pairedAudio;
    if(audio<0){audio=index(reserveTrack(plan,{}));plan.tracks[index(video)].pairedAudio=audio;
        plan.order.pop_back();const auto at=std::find(plan.order.begin(),plan.order.end(),video);plan.order.insert(at+1,Track(audio));}
    return Track(audio);
}

}
SourceTime frameTime(Frame frame, FrameRate rate)
{
    require(frame.value >= 0 && frame.value <= maximumFrames && rate.numerator > 0
            && rate.numerator <= 240000 && rate.denominator > 0 && rate.denominator <= 1001, "时间换算超出支持范围。");
    return {qint64(frame.value) * timebase * rate.denominator / rate.numerator};
}
Frame floorFrame(SourceTime time, FrameRate rate)
{
    require(time.ticks >= 0 && time.ticks <= timebase * 86400 && rate.numerator > 0
            && rate.numerator <= 240000 && rate.denominator > 0 && rate.denominator <= 1001, "源时间超出支持范围。");
    const auto frames = time.ticks * rate.numerator / (timebase * rate.denominator);
    require(frames <= maximumFrames, "片段帧数超出支持范围。");
    return {static_cast<int>(frames)};
}
int Asset::videoIndex() const { for (const auto& s : streams) if (s.video) return s.index; return -1; }
int Asset::audioIndex() const { for (const auto& s : streams) if (!s.video) return s.index; return -1; }
const Stream& Asset::stream(int value) const
{
    auto found = std::find_if(streams.begin(), streams.end(), [&](const Stream& s) { return s.index == value; });
    require(found != streams.end(), "指定的媒体流不存在。"); return *found;
}
double Effect::value(SourceTime time) const
{
    if (end.ticks - start.ticks <= 3000) return first;
    const double t = std::clamp(double(time.ticks - start.ticks) / double(end.ticks - start.ticks - 3000), 0.0, 1.0);
    return first + (last - first) * t;
}
Frame Project::length() const { Frame end; for (const auto& c : clips) end = std::max(end, c.end()); return end; }
const Asset& Project::asset(const AssetId& id) const
{
    auto it = std::find_if(assets.begin(), assets.end(), [&](const Asset& a) { return a.id == id; });
    require(it != assets.end(), "素材引用不存在。"); return *it;
}
const Clip& Project::clip(const ClipId& id) const
{
    auto it = std::find_if(clips.begin(), clips.end(), [&](const Clip& c) { return c.id == id; });
    require(it != clips.end(), "片段不存在。"); return *it;
}
Clip& Project::clip(const ClipId& id) { return const_cast<Clip&>(std::as_const(*this).clip(id)); }
const Marker& Project::marker(const MarkerId& id) const
{
    auto it=std::find_if(markers.begin(),markers.end(),[&](const auto& m){return m.id==id;});
    require(it!=markers.end(),"标记不存在。");return *it;
}
bool Project::markerApplies(const Marker& m,Track track)const {
    if(!m.track||*m.track==track)return true;
    for(const auto& c:clips)if(c.track==*m.track&&!c.link.isNull()&&c.start<=m.position&&m.position<=c.end())
        for(const auto& other:clips)if(other.link==c.link&&other.track==track)return true;
    return false;
}
MarkerId Project::addMarker(Frame position,std::optional<Track> track){
    require(position.value>=0&&position<=length()&&length().value>0,"标记位置超出节目时间线。");
    if(track)isVideo(*track);
    Marker m{QUuid::createUuid(),position,{},track};
    if(track)for(size_t t=0;t<tracks.size();++t)if(markerApplies(m,Track(t)))require(!tracks[t].locked,"轨道已锁定。");
    markers.push_back(m);return m.id;
}
void Project::moveMarker(const MarkerId& id, Frame position)
{
    auto next=marker(id);next.position=position;
    if(next.track)for(size_t t=0;t<tracks.size();++t)if(markerApplies(marker(id),Track(t))||markerApplies(next,Track(t)))require(!tracks[t].locked,"轨道已锁定。");
    require(position.value>=0&&position.value<=maximumFrames,"标记位置无效。");const_cast<Marker&>(marker(id))=next;
}
void Project::removeMarker(const MarkerId& id)
{
    const auto& m=marker(id);if(m.track)for(size_t t=0;t<tracks.size();++t)if(markerApplies(m,Track(t)))require(!tracks[t].locked,"轨道已锁定。");
    std::erase_if(markers,[&](const auto& m){return m.id==id;});
}
std::vector<Region> Project::regions(const RangeTarget& target) const
{
    if(!hasTrack(target.track))return {};
    std::vector<Range> content;
    for(const auto& c:clips)if(c.track==target.track&&(target.scope!=RangeScope::Clip||c.id==target.clip))content.push_back({c.start,c.end()});
    std::sort(content.begin(),content.end(),[](const auto& a,const auto& b){return a.start<b.start;});
    if(content.empty()&&target.scope!=RangeScope::Sequence)return {};
    const Range extent=target.scope==RangeScope::Sequence?Range{{0},length()}:Range{content.front().start,content.back().end};
    if(!extent.valid())return {};
    std::vector<int> boundaries{extent.start.value,extent.end.value};
    for(const auto& c:content){boundaries.push_back(c.start.value);boundaries.push_back(c.end.value);}
    for(const auto& m:markers)if(markerApplies(m,target.track)&&m.position>extent.start&&m.position<extent.end)boundaries.push_back(m.position.value);
    std::sort(boundaries.begin(),boundaries.end());boundaries.erase(std::unique(boundaries.begin(),boundaries.end()),boundaries.end());
    std::vector<Region> result;size_t at=0;
    for(size_t i=1;i<boundaries.size();++i){
        const Range span{{boundaries[i-1]},{boundaries[i]}};
        while(at<content.size()&&content[at].end<=span.start)++at;
        result.push_back({span,at<content.size()&&content[at].start<span.end&&content[at].end>span.start});
    }
    return result;
}
QString Project::rangeIssue(Range span,const RangeTarget& target) const
{
    try {
        checkTarget(target,*this);require(span.valid()&&span.end<=length(),"范围起止位置超出当前节目时长。");
        if(target.scope==RangeScope::Clip)require(clip(target.clip).track==target.track,"目标片段不属于指定轨道。");
        return {};
    }catch(const std::exception& e){return QString::fromUtf8(e.what());}
}
void Project::selectRange(Range span,const RangeTarget& target){const auto issue=rangeIssue(span,target);require(issue.isEmpty(),issue);range=span;}
Range Project::markerSpan(const std::vector<MarkerId>& ids,int edge,const RangeTarget& target) const
{
    require((edge==0&&ids.size()==2&&ids[0]!=ids[1])||((edge==-1||edge==1)&&ids.size()==1),"请选择两个标记，或选择一个标记并指定目标起止边界。");
    for(const auto& id:ids)for(auto t:target.targets())require(markerApplies(marker(id),t),"标记不属于目标轨道。");
    const Frame a=marker(ids[0]).position;
    Range result;
    if(edge==0){const Frame b=marker(ids[1]).position;result={std::min(a,b),std::max(a,b)};}
    else {const auto parts=regions(target);require(!parts.empty(),"当前目标没有起止边界；空轨道可切换到序列边界。");result=edge<0?Range{parts.front().span.start,a}:Range{a,parts.back().span.end};}
    const auto issue=rangeIssue(result,target);require(issue.isEmpty(),issue);return result;
}
void Project::markerRange(const std::vector<MarkerId>& ids,int edge,Track target,std::optional<ClipId> selected)
{const RangeTarget t{selected?RangeScope::Clip:RangeScope::Track,target,selected.value_or(ClipId{}),{}};selectRange(markerSpan(ids,edge,t),t);}
const SavedRange& Project::savedRange(const SavedRangeId& id)const{
    const auto it=std::find_if(savedRanges.begin(),savedRanges.end(),[&](const auto& r){return r.id==id;});require(it!=savedRanges.end(),"保存范围不存在。");return *it;
}
QString Project::savedRangeIssue(const SavedRange& value)const{
    const auto issue=rangeIssue(value.span,value.target);if(!issue.isEmpty())return issue;
    if(value.target.scope==RangeScope::Clip){const auto& c=clip(value.target.clip);if(c.start>=value.span.end||c.end()<=value.span.start)return "目标片段与保存范围已无交集，请更新范围或目标。";}
    return {};
}
SavedRangeId Project::saveRange(const RangeTarget& target,const QString& name){
    require(range.has_value(),"请先选择活动范围。");SavedRange value{QUuid::createUuid(),name,*range,target};const auto issue=savedRangeIssue(value);require(issue.isEmpty(),issue);savedRanges.push_back(value);return value.id;
}
void Project::updateRange(const SavedRangeId& id,const RangeTarget& target){require(range.has_value(),"请先重新选择有效范围与目标。");auto value=savedRange(id);value.span=*range;value.target=target;const auto issue=savedRangeIssue(value);require(issue.isEmpty(),issue);const_cast<SavedRange&>(savedRange(id))=value;}
void Project::renameRange(const SavedRangeId& id,const QString& name){require(name.size()<=256,"范围名称过长。");const_cast<SavedRange&>(savedRange(id)).name=name;}
void Project::removeRange(const SavedRangeId& id){savedRange(id);std::erase_if(savedRanges,[&](const auto& r){return r.id==id;});}
void Project::activateRange(const SavedRangeId& id){const auto& r=savedRange(id);const auto issue=savedRangeIssue(r);require(issue.isEmpty(),issue);selectRange(r.span,r.target);}
bool Project::sameRender(const Project& other,bool ignoreAudioControls) const
{
    if(clips.size()!=other.clips.size()||tracks.size()!=other.tracks.size())return false;
    for(size_t t=0;t<tracks.size();++t)if(tracks[t].video!=other.tracks[t].video||hasTrack(Track(t))!=other.hasTrack(Track(t)))return false;
    auto videos=[&](const Project& p){std::vector<Track> result;for(auto t:p.trackOrder)if(p.isVideo(t))result.push_back(t);return result;};
    if(videos(*this)!=videos(other))return false;
    for(size_t i=0;i<clips.size();++i){auto a=clips[i],b=other.clips[i];
        a.link={};b.link={};
        if(ignoreAudioControls&&!isVideo(a.track)){a.gain=1;b.gain=1;}
        if(a!=b||asset(a.asset)!=other.asset(b.asset))return false;
    }
    if(!ignoreAudioControls)for(size_t t=0;t<tracks.size();++t){auto a=tracks[t],b=other.tracks[t];a.locked=false;b.locked=false;a.pairedAudio=b.pairedAudio=-1;if(a!=b)return false;}
    return true;
}
void Project::validate() const
{
    require(tracks.size()>=3&&tracks.size()<=128&&tracks[0].video&&!tracks[1].video&&!tracks[2].video,"轨道配置无效。");
    require(trackOrder.size()>=2&&trackOrder.size()<=tracks.size(),"轨道顺序不完整。");std::set<Track> trackIds;
    for(auto t:trackOrder)require(index(t)>=0&&size_t(index(t))<tracks.size()&&trackIds.insert(t).second,"轨道顺序无效或重复。");
    firstTrack(true);firstTrack(false);
    for(size_t i=0;i<tracks.size();++i){const auto& t=tracks[i];
        require(t.pairedAudio==-1||(t.video&&hasTrack(Track(t.pairedAudio))&&!tracks[t.pairedAudio].video),"配对音轨无效。");
        if(!hasTrack(Track(i)))require(!t.muted&&!t.solo&&!t.locked&&t.gain==1&&t.pairedAudio==-1,"已删除轨道不能保留自定义设置或配对。");
    }
    require(assets.size() <= 1000 && clips.size() <= 10000, "原型工程大小超出支持范围。");
    std::set<QUuid> ids;
    for (const auto& a : assets) {
        require(!a.id.isNull() && ids.insert(a.id).second && validAssetPath(a.path), "素材 ID 或路径无效。");
        require(a.kind == AssetKind::Media || a.kind == AssetKind::Image, "素材类型无效。");
        if (a.isImage()) {
            require(a.duration.ticks == 0 && a.streams.empty() && a.image.has_value(), "图片素材不能包含源时长或音视频流。");
            const auto& image = *a.image;
            require(image.width > 0 && image.width <= 16384 && image.height > 0 && image.height <= 16384
                    && qint64(image.width) * image.height <= maximumImagePixels, "图片尺寸超过支持范围（最多 3200 万像素）。");
            require((image.format == "png" || image.format == "jpeg") && (image.colorSpace == "sRGB" || image.colorSpace == "BT.709")
                    && image.orientation >= 1 && image.orientation <= 8 && (!image.assumedSrgb || image.colorSpace == "sRGB")
                    && (image.format != "jpeg" || !image.hasAlpha), "图片格式、颜色或方向信息无效。");
        } else {
            require(!a.image && a.duration.ticks > 0 && a.duration.ticks <= timebase * 86400, "媒体素材时长或类型信息无效。");
            std::set<int> streams;
            for (const auto& s : a.streams) {
                require(s.index >= 0 && s.index <= maximumStreamIndex && streams.insert(s.index).second, "媒体流编号无效或重复。");
                require(s.width >= 0 && s.width <= maximumStreamSize && s.height >= 0 && s.height <= maximumStreamSize,
                        "视频流宽高超出工程支持范围。");
                require(s.channels >= 0 && s.channels <= maximumChannels && s.sampleRate >= 0 && s.sampleRate <= maximumSampleRate,
                        "音频流声道数或采样率超出工程支持范围。");
                require(!s.colorRange || s.colorRange->isEmpty() || *s.colorRange == "tv" || *s.colorRange == "pc",
                        "工程视频色彩范围无效。");
            }
            require(!a.streams.empty(), "素材没有音视频流。");
        }
    }
    ids.clear();
    for (const auto& c : clips) {
        require(!c.id.isNull() && ids.insert(c.id).second, "片段 ID 无效或重复。");
        require(index(c.track) >= 0 && size_t(index(c.track)) < tracks.size() && c.start.value >= 0 && c.start.value <= maximumFrames
                && c.duration.value > 0 && c.duration.value <= maximumFrames - c.start.value, "片段轨道/时间区间无效。");
        const auto& a = asset(c.asset);
        if (a.isImage()) require(isVideo(c.track) && c.stream == -1 && c.link.isNull(), "图片只能作为无链接的视频片段。");
        else require(a.stream(c.stream).video == isVideo(c.track), "片段轨道与媒体流类型不符。");
        const SourceTime extent = a.isImage() ? SourceTime{timebase * 86400} : a.duration;
        require(c.sourceIn.ticks >= 0 && c.sourceIn.ticks <= timebase * 86400 && c.sourceIn.ticks % 3000 == 0,
                "片段的源起点无效。");
        if (c.sourceIn.ticks > extent.ticks - frameTime(c.duration).ticks) {
            require(!a.isImage(), "图片修剪超出项目时间范围。");
            const int required = floorFrame(c.sourceIn).value + c.duration.value;
            require(false, QString("素材时长不足。%1 片段需要源素材至少 %2 帧，当前只有 %3 帧。")
                    .arg(trackName(c.track)).arg(required).arg(floorFrame(extent).value));
        }
        checkGain(c.gain);
        require(c.effects.size() <= 100, "单片段效果数量超过原型上限。");
        for (const auto& e : c.effects) {
            require(e.start.ticks >= 0 && e.start < e.end && e.end <= extent
                    && e.start.ticks % 3000 == 0 && e.end.ticks % 3000 == 0, "效果源时间范围无效。");
            require(std::isfinite(e.first) && std::isfinite(e.last), "效果参数不是有限数值。");
            if (e.kind == EffectKind::Volume) { require(!isVideo(c.track), "视频轨不接受音量效果。"); checkGain(e.first); checkGain(e.last); }
            else {
                require(isVideo(c.track), "音频轨不接受画面效果。");
                if (e.kind == EffectKind::Zoom) require(e.first >= .1 && e.last >= .1 && e.first <= 4 && e.last <= 4, "缩放范围为 10%–400%。");
                else require(e.kind == EffectKind::Crop && e.first >= 0 && e.first < .49 && e.last == e.first, "裁剪比例无效。");
            }
        }
        for (size_t i = 0; i < c.effects.size(); ++i) for (size_t j = i + 1; j < c.effects.size(); ++j) {
            const auto& aEffect = c.effects[i]; const auto& bEffect = c.effects[j];
            require(aEffect.kind != bEffect.kind || !intersects(aEffect.start, aEffect.end, bEffect.start, bEffect.end), "同类效果范围不能重叠。");
        }
    }
    for (int track = 0; track < int(tracks.size()); ++track) {
        checkGain(tracks[track].gain);
        std::vector<const Clip*> ordered;
        for (const auto& c : clips) if (index(c.track) == track) ordered.push_back(&c);
        std::sort(ordered.begin(), ordered.end(), [](auto a, auto b) { return a->start < b->start; });
        for (size_t i = 1; i < ordered.size(); ++i) require(ordered[i - 1]->end() <= ordered[i]->start, "修剪范围与同轨片段重叠。");
    }
    // Keep completed links in the table so a third member cannot start another pair.
    QHash<QUuid,const Clip*> links;
    for (const auto& c : clips) if (!c.link.isNull()) {
        auto first = links.find(c.link);
        if (first == links.end()) {
            links.insert(c.link, &c);
            continue;
        }
        require(*first != nullptr, "音视频链接必须恰有两个片段。");
        const auto& a = **first;
        require(isVideo(a.track) != isVideo(c.track) && a.asset == c.asset && a.start == c.start
                && a.duration == c.duration && a.sourceIn == c.sourceIn, "音视频链接的源或时间不一致。");
        *first = nullptr;
    }
    for (const auto* unpaired : std::as_const(links))
        require(unpaired == nullptr, "音视频链接必须恰有两个片段。");
    if (range) require(range->valid() && range->end <= length(), "入出点超出当前序列。");
    ids.clear();require(markers.size()<=10000,"标记数量超过上限。");
    for(const auto& m:markers)require(!m.id.isNull()&&ids.insert(m.id).second&&m.position.value>=0&&m.position.value<=maximumFrames&&m.name.size()<=256,"标记 ID、位置或名称无效。");
    for(const auto& m:markers)if(m.track)isVideo(*m.track);
    ids.clear();require(savedRanges.size()<=1000,"保存范围数量超过上限。");
    for(const auto& r:savedRanges){require(!r.id.isNull()&&ids.insert(r.id).second&&r.name.size()<=256&&r.span.valid()&&r.span.end.value<=maximumFrames,"保存范围字段无效。");checkTarget(r.target,*this);}
}
std::vector<ClipId> Project::linked(const ClipId& id) const
{
    const auto& selected = clip(id);
    std::vector<ClipId> result;
    for (const auto& c : clips) if (c.id == id || (!selected.link.isNull() && c.link == selected.link)) {
        require(!tracks[index(c.track)].locked, "轨道已锁定。"); result.push_back(c.id);
    }
    return result;
}
bool Project::hasTrack(Track id) const {
    return index(id)>=0&&size_t(index(id))<tracks.size()&&std::find(trackOrder.begin(),trackOrder.end(),id)!=trackOrder.end();
}
QString Project::emptyTrackIssue(Track id) const {
    if(!hasTrack(id))return "目标轨道不存在。";
    if(std::count_if(trackOrder.begin(),trackOrder.end(),[&](auto t){return tracks[index(t)].video==tracks[index(id)].video;})==1)return "至少保留一条同类型轨道。";
    if(std::any_of(clips.begin(),clips.end(),[&](const auto& c){return c.track==id;}))return "轨道仍有片段。";
    if(std::any_of(markers.begin(),markers.end(),[&](const auto& m){return m.track==id;}))return "轨道仍有标记。";
    for(const auto& r:savedRanges){const auto refs=r.target.targets();if(r.target.track==id||std::find(refs.begin(),refs.end(),id)!=refs.end())return "轨道仍被范围引用。";}
    for(auto t:trackOrder)if(tracks[index(t)].pairedAudio==index(id))return "轨道仍被视频轨配对引用，请先清理配对视频轨。";
    const auto& state=tracks[index(id)];
    if(state.locked)return "轨道已锁定。";
    if(state.muted||state.solo||state.gain!=1)return "轨道有自定义声音设置，请先恢复默认。";
    return {};
}
void Project::removeEmptyTrack(Track id){
    const auto issue=emptyTrackIssue(id);require(issue.isEmpty(),issue);
    std::erase(trackOrder,id);tracks[index(id)].pairedAudio=-1;
}
Track Project::firstTrack(bool video) const {
    // Default insertion follows the lowest live ID, independent of display order.
    int found=-1;for(auto t:trackOrder)if(tracks[index(t)].video==video&&(found<0||index(t)<found))found=index(t);
    require(found>=0,"工程须保留视频和音频轨道。");return Track(found);
}
bool Project::isVideo(Track id) const {
    require(hasTrack(id),"目标轨道不存在。");return tracks[index(id)].video;
}
QString Project::trackName(Track id) const {
    const bool video=isVideo(id);int n=0;for(int i=0;i<=index(id);++i)if(tracks[i].video==video)++n;
    return QString(video?"V%1":"A%1").arg(n);
}
std::vector<Track> Project::trackGroup(Track id)const {
    isVideo(id);std::vector<std::vector<Track>> adjacent(tracks.size());QHash<QUuid,Track> links;
    for(const auto& c:clips)if(!c.link.isNull()){
        const auto other=links.constFind(c.link);if(other==links.cend())links.insert(c.link,c.track);
        else{adjacent[index(c.track)].push_back(*other);adjacent[index(*other)].push_back(c.track);}
    }
    std::vector<bool> found(tracks.size());std::vector<Track> pending{id};found[index(id)]=true;
    for(size_t i=0;i<pending.size();++i)for(auto t:adjacent[index(pending[i])])if(!found[index(t)]){found[index(t)]=true;pending.push_back(t);}
    std::vector<Track> result;for(auto t:trackOrder)if(found[index(t)])result.push_back(t);return result;
}
int Project::trackDropRow(Track id,int beforeRow)const {
    require(beforeRow>=0&&size_t(beforeRow)<=trackOrder.size(),"轨道位置无效。");const auto group=trackGroup(id);
    if(size_t(beforeRow)<trackOrder.size()&&std::find(group.begin(),group.end(),trackOrder[beforeRow])==group.end()){
        const auto destination=trackGroup(trackOrder[beforeRow]);
        for(int i=0;i<beforeRow;++i)if(std::find(destination.begin(),destination.end(),trackOrder[i])!=destination.end())return i;
    }
    return beforeRow;
}
void Project::reorderTrack(Track id,int beforeRow){
    beforeRow=trackDropRow(id,beforeRow);const auto group=trackGroup(id);
    for(auto t:group)require(!tracks[index(t)].locked,"轨道已锁定。");
    if(size_t(beforeRow)<trackOrder.size()&&std::find(group.begin(),group.end(),trackOrder[beforeRow])!=group.end())return;
    auto next=trackOrder;int row=beforeRow;
    for(int i=0;i<beforeRow;++i)if(std::find(group.begin(),group.end(),trackOrder[i])!=group.end())--row;
    std::erase_if(next,[&](auto t){return std::find(group.begin(),group.end(),t)!=group.end();});next.insert(next.begin()+row,group.begin(),group.end());trackOrder=std::move(next);
}
Placement Project::place(Placement plan) const {
    bool conflict=false;
    for(const auto& c:plan.clips){
        require(c.start.value>=0&&c.start.value<=maximumFrames-c.duration.value,"片段位置超出时间线。");
        require(!plan.tracks[index(c.track)].locked,"轨道已锁定。");
        for(const auto& old:clips)if(old.track==c.track&&old.start<c.end()&&c.start<old.end()
            &&std::none_of(plan.clips.begin(),plan.clips.end(),[&](const auto& moved){return moved.id==old.id;}))conflict=true;
    }
    if(conflict){
        // A conflict replaces any provisional companion allocation, avoiding empty leftovers.
        const auto destinationTracks=std::move(plan.tracks);plan.tracks=tracks;plan.order=trackOrder;
        int before=int(plan.order.size());for(const auto& c:plan.clips){const auto it=std::find(plan.order.begin(),plan.order.end(),c.track);before=std::min(before,int(it-plan.order.begin()));}
        std::vector<Track> newTracks;
        require(plan.order.size()+plan.clips.size()<=128,"轨道数量已达上限。");
        for(auto& c:plan.clips){auto state=destinationTracks[index(c.track)];state.pairedAudio=-1;c.track=reserveTrack(plan,state);newTracks.push_back(c.track);}
        for(auto t:newTracks)std::erase(plan.order,t);
        if(plan.clips.size()==2){const auto& a=plan.clips[0];const auto& b=plan.clips[1];
            const auto video=plan.tracks[index(a.track)].video?a.track:b.track,audio=plan.tracks[index(a.track)].video?b.track:a.track;
            plan.tracks[index(video)].pairedAudio=index(audio);
        }
        std::stable_sort(newTracks.begin(),newTracks.end(),[&](auto a,auto b){return plan.tracks[index(a)].video&&!plan.tracks[index(b)].video;});
        if(plan.tracks[index(newTracks.front())].video)for(int i=0;i<before;++i)if(plan.tracks[index(plan.order[i])].video){before=i;break;}
        plan.order.insert(plan.order.begin()+before,newTracks.begin(),newTracks.end());
    }
    return plan;
}
Placement Project::planInsert(const AssetId& id,Frame at,std::optional<Track> target,int audioStream)const {
    const auto& a=asset(id);const bool video=target&&isVideo(*target);
    if(target)require(!tracks[index(*target)].locked,"轨道已锁定。");
    Placement plan{tracks,{},trackOrder};Clip c;c.asset=id;c.start=at;
    if (a.isImage()) {
        require(video && audioStream == -1, "图片只能放入视频轨道，且不包含声音。");
        c.duration={150};c.stream=-1;c.track=*target;plan.clips.push_back(c);return place(std::move(plan));
    }
    c.duration=floorFrame(a.duration);c.stream=video?a.videoIndex():audioStream;
    require(c.stream>=0&&a.stream(c.stream).video==video,"素材不含选定类型的流。");
    c.track=target?*target:reserveTrack(plan,{});
    if(video&&audioStream>=0){
        require(!a.stream(audioStream).video,"选定流不是音频。");const int audio=index(reserveAudio(plan,*target));
        require(!plan.tracks[audio].locked,"轨道已锁定。");c.link=QUuid::createUuid();auto sound=c;sound.id=QUuid::createUuid();sound.track=Track(audio);sound.stream=audioStream;plan.clips.push_back(sound);
    }
    plan.clips.push_back(c);return place(std::move(plan));
}
Placement Project::planMove(const ClipId& id,Frame at,std::optional<Track> target)const {
    require(at.value>=0&&at.value<=maximumFrames,"片段位置超出时间线。");
    const auto& selected=clip(id);const auto destination=target.value_or(selected.track);
    require(isVideo(destination)==isVideo(selected.track),"请放到同类型轨道。");
    const auto group=linked(id);Placement plan{tracks,{},trackOrder};
    Track video=destination,audio=destination;
    if(group.size()>1&&destination!=selected.track){
        if(isVideo(destination)){
            audio=reserveAudio(plan,destination);
        }else{
            std::vector<Track> candidates;
            for(auto t:trackOrder)if(tracks[index(t)].video&&tracks[index(t)].pairedAudio==index(destination))candidates.push_back(t);
            require(candidates.size()==1,"目标音轨没有唯一配对视频轨。");video=candidates.front();
        }
    }
    const int delta=at.value-selected.start.value;
    for(auto key:group){auto c=clip(key);c.start.value+=delta;
        if(destination!=selected.track)c.track=group.size()==1?destination:isVideo(c.track)?video:audio;
        plan.clips.push_back(c);
    }
    plan=place(std::move(plan));
    // Only recycle the pair vacated by this linked cross-track move. Never sweep
    // unrelated empty tracks, and retain the whole pair if either has user data.
    if(group.size()==2&&destination!=selected.track){
        const auto a=clip(group[0]).track,b=clip(group[1]).track;
        const auto sourceVideo=isVideo(a)?a:b,sourceAudio=isVideo(a)?b:a;
        const bool existingDestination=std::all_of(plan.clips.begin(),plan.clips.end(),[&](const auto& c){return hasTrack(c.track)&&c.track!=sourceVideo&&c.track!=sourceAudio;});
        if(isVideo(sourceVideo)&&!isVideo(sourceAudio)
            &&tracks[index(sourceVideo)].pairedAudio==index(sourceAudio)&&existingDestination){
            auto cleaned=*this;cleaned.tracks=plan.tracks;cleaned.trackOrder=plan.order;
            for(const auto& c:plan.clips){
                cleaned.clip(c.id)=c;
                for(auto& r:cleaned.savedRanges)if(r.target.scope==RangeScope::Clip&&r.target.clip==c.id){r.target.track=c.track;if(!r.target.tracks.empty())r.target.tracks={c.track};}
            }
            if(cleaned.emptyTrackIssue(sourceVideo).isEmpty()){
                cleaned.removeEmptyTrack(sourceVideo);
                if(cleaned.emptyTrackIssue(sourceAudio).isEmpty()){
                    cleaned.removeEmptyTrack(sourceAudio);
                    plan.tracks=std::move(cleaned.tracks);plan.order=std::move(cleaned.trackOrder);
                }
            }
        }
    }
    return plan;
}
ClipId Project::insert(const AssetId& id,Frame at,std::optional<Track> target,int audioStream) {
    auto plan=planInsert(id,at,target,audioStream);const auto inserted=plan.clips.back().id;
    auto next=*this;next.tracks=std::move(plan.tracks);next.trackOrder=std::move(plan.order);next.clips.insert(next.clips.end(),plan.clips.begin(),plan.clips.end());next.validate();tracks=std::move(next.tracks);trackOrder=std::move(next.trackOrder);clips=std::move(next.clips);
    return inserted;
}
void Project::move(const ClipId& id,Frame at,std::optional<Track> target) {
    auto plan=planMove(id,at,target);auto next=*this;next.tracks=std::move(plan.tracks);next.trackOrder=std::move(plan.order);for(auto& c:plan.clips){
        for(auto& r:next.savedRanges)if(r.target.scope==RangeScope::Clip&&r.target.clip==c.id){r.target.track=c.track;if(!r.target.tracks.empty())r.target.tracks={c.track};}
        next.clip(c.id)=std::move(c);
    }
    if(next.range&&next.range->end>next.length())next.range.reset();next.validate();tracks=std::move(next.tracks);trackOrder=std::move(next.trackOrder);clips=std::move(next.clips);savedRanges=std::move(next.savedRanges);range=next.range;
}
void Project::trim(const ClipId& id, Frame start, Frame end)
{
    require(start.value >= 0 && end.value > start.value && end.value <= maximumFrames, "片段时长必须至少一帧且位于项目时间范围内。");
    const auto original = clip(id);
    const int left = start.value - original.start.value, right = end.value - original.end().value;
    auto next = *this;
    for (auto key : linked(id)) {
        auto& c = next.clip(key); c.start.value += left; c.sourceIn.ticks += qint64(left) * 3000;
        c.duration.value += right - left;
        if (asset(c.asset).isImage() && c.sourceIn.ticks < 0) {
            // Extending an image to the left adds display time. Preserve every
            // existing effect sample at its original timeline position.
            for (auto& effect : c.effects) { effect.start.ticks -= c.sourceIn.ticks; effect.end.ticks -= c.sourceIn.ticks; }
            c.sourceIn.ticks = 0;
        }
    }
    if (next.range && next.range->end > next.length()) next.range.reset();
    next.validate();clips=std::move(next.clips);range=next.range;
}
void Project::split(const ClipId& id, Frame at)
{
    const auto group = linked(id);
    const auto original = clip(id);
    require(at > original.start && at < original.end(), "分割点必须位于片段内部。");
    const auto newLink = group.size() > 1 ? QUuid::createUuid() : QUuid();
    for (auto key : group) {
        auto& c = clip(key); Clip right = c;
        right.id = QUuid::createUuid(); right.link = newLink;
        const int delta = at.value - c.start.value;
        right.start = at; right.sourceIn.ticks += qint64(delta) * 3000; right.duration.value -= delta;
        c.duration.value = delta; clips.push_back(right);
    }
}
std::vector<ClipId> Project::splitTargets(const RangeTarget& target, Frame at) const
{
    const auto tracksToSplit=target.targets();
    const auto selected=[&](const Clip& c){return c.start<at&&at<c.end()
        &&std::find(tracksToSplit.begin(),tracksToSplit.end(),c.track)!=tracksToSplit.end()
        &&(target.scope!=RangeScope::Clip||c.id==target.clip);};
    std::set<QUuid> links;
    for(const auto& c:clips)if(selected(c)&&!c.link.isNull())links.insert(c.link);
    std::vector<ClipId> ids;
    for(const auto& c:clips)if(selected(c)||(!c.link.isNull()&&links.contains(c.link)))ids.push_back(c.id);
    return ids;
}
void Project::splitAt(const RangeTarget& target, Frame at)
{
    checkTarget(target,*this);
    if(target.scope==RangeScope::Clip)require(clip(target.clip).track==target.track,"目标片段不属于指定轨道。");
    for(auto track:target.targets())require(!tracks[index(track)].locked,"轨道已锁定。");
    const auto ids=splitTargets(target,at);
    require(!ids.empty(),"分割点处没有可分割的目标片段（空隙或已有切点）。");
    auto next=*this;
    for(auto id:ids){
        const auto& c=next.clip(id);
        // A prior split may already have handled this clip through its link.
        if(c.start<at&&at<c.end())next.split(id,at);
    }
    next.validate();clips=std::move(next.clips);
}
void Project::remove(const ClipId& id)
{
    auto group = linked(id);
    std::erase_if(clips, [&](const Clip& c) { return std::find(group.begin(), group.end(), c.id) != group.end(); });
    if (range && range->end > length()) range.reset();
}
void Project::toggleLink(const ClipId& id)
{
    const auto group = linked(id);
    if (group.size() > 1) { for (auto key : group) clip(key).link = {}; return; }
    const auto selected = clip(id);
    for (auto& c : clips) if (c.id != id && c.link.isNull() && c.asset == selected.asset
        && c.start == selected.start && c.duration == selected.duration && c.sourceIn == selected.sourceIn
        && c.track != selected.track && (isVideo(c.track) != isVideo(selected.track))) {
        require(!tracks[index(c.track)].locked, "配对轨道已锁定。");
        const auto video=isVideo(selected.track)?selected.track:c.track;
        const auto audio=isVideo(selected.track)?c.track:selected.track;
        // Move the audio's existing group next to the video's group before merging
        // their links, so reorderTrack can preserve groups and check every lock.
        const auto videoGroup=trackGroup(video);
        const int afterVideo=int(std::find(trackOrder.begin(),trackOrder.end(),videoGroup.back())-trackOrder.begin())+1;
        reorderTrack(audio,afterVideo);
        const auto link = QUuid::createUuid(); c.link = link; clip(id).link = link; return;
    }
    require(false, "没有源素材、位置和修剪范围均相同的可配对片段。");
}
void Project::effect(Track track,std::optional<ClipId> selected,EffectKind kind,double first,double last)
{effect({selected?RangeScope::Clip:RangeScope::Track,track,selected.value_or(ClipId{}),{}},kind,first,last);}
void Project::effect(const RangeTarget& target,EffectKind kind,double first,double last)
{
    require(range.has_value(),"请先选择活动范围。");const auto issue=rangeIssue(*range,target);require(issue.isEmpty(),issue);
    const auto targets=target.targets();
    for(auto track:targets){require(!tracks[index(track)].locked,"轨道已锁定。");require((kind==EffectKind::Volume)==(!isVideo(track)),"效果类型与目标轨道不匹配。");}
    auto next=*this;int affected=0;
    for(auto& c:next.clips)if(std::find(targets.begin(),targets.end(),c.track)!=targets.end()&&(target.scope!=RangeScope::Clip||c.id==target.clip)){
        const auto start=std::max(range->start,c.start),end=std::min(range->end,c.end());if(end<=start)continue;
        Effect sequence{kind,frameTime(range->start),frameTime(range->end),first,last};
        Effect e{kind,{c.sourceIn.ticks+qint64(start.value-c.start.value)*3000},{c.sourceIn.ticks+qint64(end.value-c.start.value)*3000},sequence.value(frameTime(start)),sequence.value(frameTime({end.value-1}))};
        std::vector<Effect> updated;
        for(const auto& old:c.effects){
            if(old.kind!=kind||!intersects(old.start,old.end,e.start,e.end)){updated.push_back(old);continue;}
            // Preserve old curve samples outside the replacement interval.
            if(old.start<e.start){auto left=old;left.end=e.start;left.last=old.value({left.end.ticks-3000});updated.push_back(left);}
            if(old.end>e.end){auto right=old;right.start=e.end;right.first=old.value(right.start);updated.push_back(right);}
        }
        updated.push_back(e);std::stable_sort(updated.begin(),updated.end(),[](const auto& a,const auto& b){return a.kind==b.kind?a.start<b.start:a.kind<b.kind;});c.effects=std::move(updated);++affected;
    }
    require(affected>0,"范围内没有匹配的片段。");next.validate();clips=std::move(next.clips);
}
void Project::splitRange(const RangeTarget& target)
{
    require(range.has_value(),"请先选择活动范围。");const auto issue=rangeIssue(*range,target);require(issue.isEmpty(),issue);
    const auto targets=target.targets();for(auto t:targets)require(!tracks[index(t)].locked,"轨道已锁定。");
    auto next=*this;bool changed=false;std::set<ClipId> clipTargets;if(target.scope==RangeScope::Clip)clipTargets.insert(target.clip);
    for(const Frame at:{range->start,range->end}){
        std::vector<ClipId> ids;
        for(const auto& c:next.clips)if(std::find(targets.begin(),targets.end(),c.track)!=targets.end()&&(target.scope!=RangeScope::Clip||clipTargets.contains(c.id))&&c.start<at&&c.end()>at)ids.push_back(c.id);
        for(auto id:ids){const auto c=next.clip(id);if(c.start>=at||c.end()<=at)continue;const auto count=next.clips.size();next.split(id,at);changed=true;
            if(target.scope==RangeScope::Clip)for(size_t i=count;i<next.clips.size();++i)if(next.clips[i].track==target.track)clipTargets.insert(next.clips[i].id);
        }
    }
    require(changed,"范围边界位于空隙或已有切点，没有需要分割的片段。");next.validate();clips=std::move(next.clips);
}
QJsonObject Project::json(const QString& directory) const
{
    QJsonArray aa, cc, tt, mm, rr;
    for (const auto& a : assets) {
        QJsonArray ss;
        for (const auto& s : a.streams) {
            QJsonObject stored{{"index",s.index},{"video",s.video},{"codec",s.codec},
            {"language",s.language},{"name",s.name},{"layout",s.layout},{"pixelFormat",s.pixelFormat},
            {"colorSpace",s.colorSpace},{"transfer",s.transfer},{"primaries",s.primaries},{"width",s.width},{"height",s.height},
            {"channels",s.channels},{"sampleRate",s.sampleRate},{"rate",s.rate},{"averageRate",s.averageRate},{"sourceTimebase",s.sourceTimebase}};
            if (s.colorRange) stored["colorRange"] = *s.colorRange;
            ss.append(stored);
        }
        QJsonObject item{{"id",a.id.toString()},{"path",QDir(directory).relativeFilePath(a.path)},
                         {"kind",a.isImage()?"image":"media"},{"durationTicks",a.duration.ticks},{"streams",ss}};
        if (a.image) {
            const auto& image=*a.image;
            item["image"]=QJsonObject{{"width",image.width},{"height",image.height},{"format",image.format},{"colorSpace",image.colorSpace},
                                      {"assumedSrgb",image.assumedSrgb},{"hasAlpha",image.hasAlpha},{"orientation",image.orientation}};
        }
        aa.append(item);
    }
    for (const auto& c : clips) {
        QJsonArray ee;
        for (const auto& e : c.effects) ee.append(QJsonObject{{"kind",int(e.kind)},{"start",e.start.ticks},{"end",e.end.ticks},{"first",e.first},{"last",e.last}});
        cc.append(QJsonObject{{"id",c.id.toString()},{"asset",c.asset.toString()},{"track",index(c.track)},
            {"stream",c.stream},{"start",c.start.value},{"duration",c.duration.value},{"sourceIn",c.sourceIn.ticks},
            {"link",c.link.toString()},{"gain",c.gain},{"effects",ee}});
    }
    for (const auto& t : tracks) tt.append(QJsonObject{{"muted",t.muted},{"solo",t.solo},{"locked",t.locked},{"gain",t.gain},{"video",t.video},{"pairedAudio",t.pairedAudio}});
    for(const auto& m:markers)mm.append(QJsonObject{{"id",m.id.toString()},{"position",m.position.value},{"name",m.name},{"track",m.track?index(*m.track):-1}});
    for(const auto& r:savedRanges){
        QJsonArray refs;for(auto t:r.target.targets())refs.append(index(t));
        const QJsonObject target{{"kind",r.target.scope==RangeScope::Clip?"clip":"tracks"},{"extent",int(r.target.scope)},{"displayTrack",index(r.target.track)},{"clipId",r.target.clip.toString()},{"trackIds",refs}};
        rr.append(QJsonObject{{"id",r.id.toString()},{"name",r.name},{"start",r.span.start.value},{"end",r.span.end.value},{"target",target}});
    }
    QJsonArray order;for(auto t:trackOrder)order.append(index(t));
    QJsonObject result{{"version",6},{"timebase",timebase},{"fpsNum",30},{"fpsDen",1},{"width",1920},{"height",1080},
                       {"color","SDR-BT709-8"},{"assets",aa},{"clips",cc},{"tracks",tt},{"trackOrder",order},{"markers",mm},{"savedRanges",rr}};
    return result;
}
Project Project::fromJson(const QJsonObject& object, const QString& directory)
{
    require(object["version"].isDouble() && (object["version"].toDouble()==5 || object["version"].toDouble()==6),
            "不支持的工程版本：当前支持 v6，并可读取已有 v5 音视频工程。");
    const int version=object["version"].toInt();
    integer(object,"timebase",timebase,timebase); integer(object,"fpsNum",30,30); integer(object,"fpsDen",1,1);
    integer(object,"width",1920,1920); integer(object,"height",1080,1080);
    require(string(object,"color") == "SDR-BT709-8", "不支持的工程色彩配置。");
    Project p;
    for (const auto& item : array(object,"assets")) {
        const auto a = item.toObject(); Asset asset;
        asset.id = QUuid(string(a,"id"));
        const auto path = string(a,"path");
        require(validAssetPath(path), "素材路径无效。");
        asset.path = QDir::cleanPath(QDir(directory).absoluteFilePath(path));
        if (version==6) {
            const auto kind=string(a,"kind");require(kind=="media" || kind=="image", "素材类型无效。");
            asset.kind=kind=="image"?AssetKind::Image:AssetKind::Media;
            if (asset.isImage()) {
                require(a["image"].isObject(), "图片信息缺失。");const auto image=a["image"].toObject();
                asset.image=ImageInfo{int(integer(image,"width",1,16384)),int(integer(image,"height",1,16384)),string(image,"format"),string(image,"colorSpace"),
                                      boolean(image,"assumedSrgb"),boolean(image,"hasAlpha"),int(integer(image,"orientation",1,8))};
            } else require(!a.contains("image"), "媒体素材不能包含图片信息。");
        } else require(!a.contains("kind") && !a.contains("image"), "v5 仅接受已有音视频素材结构。");
        asset.duration = {integer(a,"durationTicks",asset.isImage()?0:1,asset.isImage()?0:timebase*86400)};
        for (const auto& entry : array(a,"streams")) {
            auto s = entry.toObject(); Stream stream;
            stream.index = int(integer(s,"index",0,maximumStreamIndex)); stream.video = boolean(s,"video");
            stream.codec=string(s,"codec"); stream.language=string(s,"language"); stream.name=string(s,"name");
            stream.layout=string(s,"layout"); stream.pixelFormat=string(s,"pixelFormat"); stream.colorSpace=string(s,"colorSpace");
            stream.transfer=string(s,"transfer"); stream.primaries=string(s,"primaries");
            if (s.contains("colorRange")) stream.colorRange = string(s,"colorRange");
            stream.width=int(integer(s,"width",0,maximumStreamSize)); stream.height=int(integer(s,"height",0,maximumStreamSize));
            stream.channels=int(integer(s,"channels",0,maximumChannels)); stream.sampleRate=int(integer(s,"sampleRate",0,maximumSampleRate));
            stream.rate=string(s,"rate"); stream.averageRate=string(s,"averageRate"); stream.sourceTimebase=string(s,"sourceTimebase");
            asset.streams.push_back(stream);
        }
        p.assets.push_back(asset);
    }
    for (const auto& item : array(object,"clips")) {
        auto c = item.toObject(); Clip clip;
        clip.id=QUuid(string(c,"id")); clip.asset=QUuid(string(c,"asset")); clip.link=QUuid(string(c,"link"));
        clip.track=Track(integer(c,"track",0,127)); clip.stream=int(integer(c,"stream",version==6?-1:0,maximumStreamIndex));
        clip.start={int(integer(c,"start",0,maximumFrames))}; clip.duration={int(integer(c,"duration",1,maximumFrames))};
        clip.sourceIn={integer(c,"sourceIn",0,timebase*86400)}; clip.gain=real(c,"gain");
        for (const auto& itemEffect : array(c,"effects")) {
            auto e=itemEffect.toObject();
            clip.effects.push_back({EffectKind(integer(e,"kind",0,2)),{integer(e,"start",0,timebase*86400)},
                {integer(e,"end",0,timebase*86400)},real(e,"first"),real(e,"last")});
        }
        p.clips.push_back(clip);
    }
    auto tracks = array(object,"tracks");require(tracks.size()>=3&&tracks.size()<=128,"工程轨道数量无效。");p.tracks.clear();
    for(const auto& item:tracks){const auto t=item.toObject();p.tracks.push_back({boolean(t,"muted"),boolean(t,"solo"),boolean(t,"locked"),real(t,"gain"),boolean(t,"video"),int(integer(t,"pairedAudio",-1,127))});}
    p.trackOrder.clear();for(const auto& t:array(object,"trackOrder"))p.trackOrder.push_back(Track(integer(QJsonObject{{"id",t}},"id",0,127)));
    // Transient selection is not persisted; v5 media projects are read without rewriting their source file.
    for(const auto& item:array(object,"markers")){const auto m=item.toObject();const int track=int(integer(m,"track",-1,127));p.markers.push_back({QUuid(string(m,"id")),{int(integer(m,"position",0,maximumFrames))},string(m,"name"),track<0?std::nullopt:std::optional<Track>{Track(track)}});}
    for(const auto& item:array(object,"savedRanges")){
        const auto r=item.toObject(),t=r["target"].toObject();RangeTarget target;
        target.scope=RangeScope(integer(t,"extent",0,2));target.track=Track(integer(t,"displayTrack",0,127));target.clip=QUuid(string(t,"clipId"));
        require(string(t,"kind")== (target.scope==RangeScope::Clip?"clip":"tracks"),"范围目标引用结构不匹配。");
        for(const auto& role:array(t,"trackIds")){target.tracks.push_back(Track(integer(QJsonObject{{"id",role}},"id",0,127)));}
        require(!target.tracks.empty(),"范围必须包含明确目标。");
        if(target.tracks==std::vector<Track>{target.track})target.tracks.clear();
        p.savedRanges.push_back({QUuid(string(r,"id")),string(r,"name"),{{int(integer(r,"start",0,maximumFrames))},{int(integer(r,"end",1,maximumFrames))}},target});
    }
    p.validate(); return p;
}
void Project::save(const QString& file) const
{
    validate();
    const QFileInfo target(file);
    const auto destination = QDir::cleanPath(target.absoluteFilePath());
    for (const auto& a : assets) {
        const auto source = QDir::cleanPath(QFileInfo(a.path).absoluteFilePath());
        require(source.compare(destination, Qt::CaseInsensitive) != 0, "保存工程不能覆盖源素材，请选择其他路径。");
    }
    if (target.exists() || target.isSymLink()) {
        // A Save dialog can also return a media file, unrelated JSON or a damaged project.
        int version = 0;
        try {
            load(file, &version);
        } catch (const std::runtime_error& e) {
            require(false, "无法确认目标是可覆盖的工程，请另存为新文件。"+QString::fromUtf8(e.what()));
        }
        require(version == 6, "为保留原 v5 工程，请另存为新的 v6 工程文件。");
    }
    const auto bytes = QJsonDocument(json(target.absolutePath())).toJson();
    require(bytes.size() <= maximumProjectBytes, "工程超过 16 MiB 上限，未写入文件。请减少工程内容后重试。");
    QSaveFile output(file);
    output.setDirectWriteFallback(false);
    if (!output.open(QIODevice::WriteOnly)) require(false, "无法写入工程："+output.errorString());
    if (output.write(bytes) != bytes.size()) require(false, "写入工程不完整："+output.errorString());
    if (!output.commit()) require(false, "原子保存失败："+output.errorString());
}
Project Project::load(const QString& file, int* loadedVersion)
{
    QFile input(file);
    if (!input.open(QIODevice::ReadOnly)) require(false, "无法打开工程："+input.errorString());
    const auto size = input.size();
    require(size >= 0 && size <= maximumProjectBytes, "工程文件超过原型 16 MiB 上限。");
    const auto bytes = input.read(size+1);
    require(input.error() == QFileDevice::NoError && bytes.size() == size, "工程读取不完整或读取期间文件已改变。");
    QJsonParseError error;
    const auto document = QJsonDocument::fromJson(bytes,&error);
    require(error.error == QJsonParseError::NoError && document.isObject(), "工程 JSON 损坏："+error.errorString());
    auto project = fromJson(document.object(),QFileInfo(file).absolutePath());
    if (loadedVersion) *loadedVersion = document.object()["version"].toInt();
    return project;
}
bool History::apply(const std::function<void(Project&)>& edit)
{
    auto next=project; edit(next); next.validate(); if(next==project)return false;undo_.push_back(project);
    if(undo_.size()>32) undo_.erase(undo_.begin());
    project=std::move(next); redo_.clear();return true;
}
bool History::undo() { if(undo_.empty())return false; redo_.push_back(project); project=std::move(undo_.back()); undo_.pop_back(); return true; }
bool History::redo() { if(redo_.empty())return false; undo_.push_back(project); project=std::move(redo_.back()); redo_.pop_back(); return true; }
void History::reset(Project value) { value.validate(); project=std::move(value); undo_.clear(); redo_.clear(); }
}
