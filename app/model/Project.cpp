#include "Project.h"
#include "engine/Graph.h"
#include <QDir>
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
void Project::moveMarker(const MarkerId& id, Frame position)
{
    const_cast<Marker&>(marker(id)).position=position;
}
void Project::removeMarker(const MarkerId& id)
{
    marker(id);std::erase_if(markers,[&](const auto& m){return m.id==id;});
}
void Project::markerRange(const std::vector<MarkerId>& ids,int edge,Track target,std::optional<ClipId> selected)
{
    require(index(target)>=0&&index(target)<3,"请选择有效目标轨道。");
    require(!tracks[index(target)].locked,"目标轨道已锁定。");
    require((edge==0&&ids.size()==2&&ids[0]!=ids[1])||((edge==-1||edge==1)&&ids.size()==1),"请选择两个标记，或选择一个标记并指定目标起止边界。");
    Range extent{{maximumFrames},{0}};
    if(selected){const auto& c=clip(*selected);require(c.track==target,"所选片段不属于目标轨道。");extent={c.start,c.end()};}
    else for(const auto& c:clips)if(c.track==target){extent.start=std::min(extent.start,c.start);extent.end=std::max(extent.end,c.end());}
    require(extent.valid(),"目标轨道为空，请选择片段或含内容的轨道。");
    const Frame a=marker(ids[0]).position;
    require(a<=length(),"标记超出当前序列，请先移动标记。");
    Range result;
    if(edge==0){const Frame b=marker(ids[1]).position;require(b<=length(),"标记超出当前序列，请先移动标记。");result={std::min(a,b),std::max(a,b)};}
    else result=edge<0?Range{extent.start,a}:Range{a,extent.end};
    require(result.valid()&&result.end<=length(),"标记与目标边界未形成有效范围。");
    require(result.start<extent.end&&result.end>extent.start,"范围与指定目标没有交集。");
    range=result;
}
bool Project::sameRender(const Project& other,bool ignoreAudioControls) const
{
    if(clips.size()!=other.clips.size())return false;
    for(size_t i=0;i<clips.size();++i){auto a=clips[i],b=other.clips[i];
        a.link={};b.link={};
        if(ignoreAudioControls&&a.track!=Track::Video){a.gain=1;b.gain=1;}
        if(a!=b||asset(a.asset)!=other.asset(b.asset))return false;
    }
    if(!ignoreAudioControls)for(int t=1;t<3;++t){auto a=tracks[t],b=other.tracks[t];a.locked=false;b.locked=false;if(a!=b)return false;}
    return true;
}
void Project::validate() const
{
    require(assets.size() <= 1000 && clips.size() <= 10000, "原型工程大小超出支持范围。");
    std::set<QUuid> ids;
    for (const auto& a : assets) {
        require(!a.id.isNull() && ids.insert(a.id).second && !a.path.isEmpty()
                && a.duration.ticks > 0 && a.duration.ticks <= timebase * 86400, "素材 ID、路径或时长无效。");
        std::set<int> streams;
        for (const auto& s : a.streams) require(s.index >= 0 && streams.insert(s.index).second, "媒体流编号无效或重复。");
        require(!a.streams.empty(), "素材没有音视频流。");
    }
    ids.clear();
    for (const auto& c : clips) {
        require(!c.id.isNull() && ids.insert(c.id).second, "片段 ID 无效或重复。");
        require(index(c.track) >= 0 && index(c.track) < 3 && c.start.value >= 0 && c.start.value <= maximumFrames
                && c.duration.value > 0 && c.duration.value <= maximumFrames - c.start.value, "片段轨道/时间区间无效。");
        const auto& a = asset(c.asset);
        require(a.stream(c.stream).video == (c.track == Track::Video), "片段轨道与媒体流类型不符。");
        require(c.sourceIn.ticks >= 0 && c.sourceIn.ticks % 3000 == 0
                && c.sourceIn.ticks + frameTime(c.duration).ticks <= a.duration.ticks, "修剪超出源素材或项目帧边界。");
        checkGain(c.gain);
        require(c.effects.size() <= 100, "单片段效果数量超过原型上限。");
        for (const auto& e : c.effects) {
            require(e.start.ticks >= 0 && e.start < e.end && e.end <= a.duration
                    && e.start.ticks % 3000 == 0 && e.end.ticks % 3000 == 0, "效果源时间范围无效。");
            require(std::isfinite(e.first) && std::isfinite(e.last), "效果参数不是有限数值。");
            if (e.kind == EffectKind::Volume) { require(c.track != Track::Video, "视频轨不接受音量效果。"); checkGain(e.first); checkGain(e.last); }
            else {
                require(c.track == Track::Video, "音频轨不接受画面效果。");
                if (e.kind == EffectKind::Zoom) require(e.first >= .1 && e.last >= .1 && e.first <= 4 && e.last <= 4, "缩放范围为 10%–400%。");
                else require(e.kind == EffectKind::Crop && e.first >= 0 && e.first < .49 && e.last == e.first, "裁剪比例无效。");
            }
        }
        for (size_t i = 0; i < c.effects.size(); ++i) for (size_t j = i + 1; j < c.effects.size(); ++j) {
            const auto& aEffect = c.effects[i]; const auto& bEffect = c.effects[j];
            require(aEffect.kind != bEffect.kind || !intersects(aEffect.start, aEffect.end, bEffect.start, bEffect.end), "同类效果范围不能重叠。");
        }
    }
    for (int track = 0; track < 3; ++track) {
        checkGain(tracks[track].gain);
        std::vector<const Clip*> ordered;
        for (const auto& c : clips) if (index(c.track) == track) ordered.push_back(&c);
        std::sort(ordered.begin(), ordered.end(), [](auto a, auto b) { return a->start < b->start; });
        for (size_t i = 1; i < ordered.size(); ++i) require(ordered[i - 1]->end() <= ordered[i]->start, "目标区间已有片段，不能重叠。当前仅有 V1/A1/A2，请选择已有空闲轨道或位置；本阶段尚不能新增音轨。");
    }
    for (const auto& c : clips) if (!c.link.isNull()) {
        std::vector<const Clip*> group;
        for (const auto& other : clips) if (other.link == c.link) group.push_back(&other);
        require(group.size() == 2, "音视频链接必须恰有两个片段。");
        const auto& a = *group[0]; const auto& b = *group[1];
        require(a.track != b.track && (a.track == Track::Video || b.track == Track::Video)
                && a.asset == b.asset && a.start == b.start && a.duration == b.duration && a.sourceIn == b.sourceIn, "音视频链接的源或时间不一致。");
    }
    if (range) require(range->valid() && range->end <= length(), "入出点超出当前序列。");
    ids.clear();require(markers.size()<=10000,"标记数量超过上限。");
    for(const auto& m:markers)require(!m.id.isNull()&&ids.insert(m.id).second&&m.position.value>=0&&m.position.value<=maximumFrames&&m.name.size()<=256,"标记 ID、位置或名称无效。");
}
std::vector<ClipId> Project::linked(const ClipId& id) const
{
    const auto& selected = clip(id);
    std::vector<ClipId> result;
    for (const auto& c : clips) if (c.id == id || (!selected.link.isNull() && c.link == selected.link)) {
        require(!tracks[index(c.track)].locked, "关联轨道已锁定；未修改任何片段。"); result.push_back(c.id);
    }
    return result;
}
void Project::insert(const AssetId& id, Frame at, Track target, int audioStream)
{
    const auto& a = asset(id);
    require(index(target)>=0&&index(target)<3,"目标轨道不存在；当前仅支持 V1/A1/A2。");
    require(!tracks[index(target)].locked, "目标轨道已锁定。");
    Clip c; c.asset = id; c.track = target; c.start = at; c.duration = floorFrame(a.duration);
    c.stream = target == Track::Video ? a.videoIndex() : audioStream;
    require(c.stream >= 0, "素材不含选定类型的流。");
    if (target == Track::Video && audioStream >= 0) {
        require(!tracks[1].locked, "原声轨已锁定。");
        c.link = QUuid::createUuid();
        Clip audio = c; audio.id = QUuid::createUuid(); audio.track = Track::Original; audio.stream = audioStream;
        clips.push_back(audio);
    }
    clips.push_back(c);
}
void Project::move(const ClipId& id, Frame at)
{
    const auto delta = at.value - clip(id).start.value;
    for (auto key : linked(id)) clip(key).start.value += delta;
    if (range && range->end > length()) range.reset();
}
void Project::trim(const ClipId& id, Frame start, Frame end)
{
    const auto original = clip(id);
    const int left = start.value - original.start.value, right = end.value - original.end().value;
    for (auto key : linked(id)) {
        auto& c = clip(key); c.start.value += left; c.sourceIn.ticks += qint64(left) * 3000;
        c.duration.value += right - left;
    }
    if (range && range->end > length()) range.reset();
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
        && c.track != selected.track && (c.track == Track::Video || selected.track == Track::Video)) {
        require(!tracks[index(c.track)].locked, "配对轨道已锁定。");
        const auto link = QUuid::createUuid(); c.link = link; clip(id).link = link; return;
    }
    require(false, "没有源素材、位置和修剪范围均相同的可配对片段。");
}
void Project::effect(Track target, std::optional<ClipId> selected, EffectKind kind, double first, double last)
{
    require(range && range->valid(), "请先设置有效入出点。");
    require(!tracks[index(target)].locked, "目标轨道已锁定。");
    int affected = 0;
    for (auto& c : clips) if (c.track == target && (!selected || c.id == *selected)) {
        const auto start = std::max(range->start, c.start), end = std::min(range->end, c.end());
        if (end <= start) continue;
        Effect e{kind, {c.sourceIn.ticks + qint64(start.value - c.start.value) * 3000},
                      {c.sourceIn.ticks + qint64(end.value - c.start.value) * 3000}, first, last};
        // Keyframe values sample the original sequence curve when it crosses cuts.
        Effect sequence{kind, frameTime(range->start), frameTime(range->end), first, last};
        e.first = sequence.value(frameTime(start)); e.last = sequence.value(frameTime({end.value - 1}));
        bool replaced = false;
        for (auto& old : c.effects) if (old.kind == kind && intersects(old.start, old.end, e.start, e.end)) {
            require(old.start == e.start && old.end == e.end, "已有同类效果部分重叠，请撤销旧效果或选择不重叠的范围。");
            old = e; replaced = true; break;
        }
        if (!replaced) c.effects.push_back(e);
        ++affected;
    }
    require(affected > 0, "范围与指定片段/轨道没有交集。");
}
QJsonObject Project::json(const QString& directory) const
{
    QJsonArray aa, cc, tt, mm;
    for (const auto& a : assets) {
        QJsonArray ss;
        for (const auto& s : a.streams) ss.append(QJsonObject{{"index",s.index},{"video",s.video},{"codec",s.codec},
            {"language",s.language},{"name",s.name},{"layout",s.layout},{"pixelFormat",s.pixelFormat},
            {"colorSpace",s.colorSpace},{"transfer",s.transfer},{"primaries",s.primaries},{"width",s.width},{"height",s.height},
            {"channels",s.channels},{"sampleRate",s.sampleRate},{"rate",s.rate},{"averageRate",s.averageRate},{"sourceTimebase",s.sourceTimebase}});
        aa.append(QJsonObject{{"id",a.id.toString()},{"path",QDir(directory).relativeFilePath(a.path)},
                              {"durationTicks",a.duration.ticks},{"streams",ss}});
    }
    for (const auto& c : clips) {
        QJsonArray ee;
        for (const auto& e : c.effects) ee.append(QJsonObject{{"kind",int(e.kind)},{"start",e.start.ticks},{"end",e.end.ticks},{"first",e.first},{"last",e.last}});
        cc.append(QJsonObject{{"id",c.id.toString()},{"asset",c.asset.toString()},{"track",index(c.track)},
            {"stream",c.stream},{"start",c.start.value},{"duration",c.duration.value},{"sourceIn",c.sourceIn.ticks},
            {"link",c.link.toString()},{"gain",c.gain},{"effects",ee}});
    }
    for (const auto& t : tracks) tt.append(QJsonObject{{"muted",t.muted},{"solo",t.solo},{"locked",t.locked},{"gain",t.gain}});
    for(const auto& m:markers)mm.append(QJsonObject{{"id",m.id.toString()},{"position",m.position.value},{"name",m.name}});
    QJsonObject result{{"version",2},{"timebase",timebase},{"fpsNum",30},{"fpsDen",1},{"width",1920},{"height",1080},
                       {"color","SDR-BT709-8"},{"assets",aa},{"clips",cc},{"tracks",tt},{"markers",mm}};
    if (range) result["range"] = QJsonObject{{"start",range->start.value},{"end",range->end.value}};
    return result;
}
Project Project::fromJson(const QJsonObject& object, const QString& directory)
{
    const auto version=integer(object,"version",1,2);
    integer(object,"timebase",timebase,timebase); integer(object,"fpsNum",30,30); integer(object,"fpsDen",1,1);
    integer(object,"width",1920,1920); integer(object,"height",1080,1080);
    require(string(object,"color") == "SDR-BT709-8", "不支持的工程色彩配置。");
    Project p;
    for (const auto& item : array(object,"assets")) {
        const auto a = item.toObject(); Asset asset;
        asset.id = QUuid(string(a,"id")); asset.path = QDir(directory).absoluteFilePath(string(a,"path"));
        asset.duration = {integer(a,"durationTicks",1,timebase*86400)};
        for (const auto& entry : array(a,"streams")) {
            auto s = entry.toObject(); Stream stream;
            stream.index = int(integer(s,"index",0,10000)); stream.video = boolean(s,"video");
            stream.codec=string(s,"codec"); stream.language=string(s,"language"); stream.name=string(s,"name");
            stream.layout=string(s,"layout"); stream.pixelFormat=string(s,"pixelFormat"); stream.colorSpace=string(s,"colorSpace");
            stream.transfer=string(s,"transfer"); stream.primaries=string(s,"primaries");
            stream.width=int(integer(s,"width",0,16384)); stream.height=int(integer(s,"height",0,16384));
            stream.channels=int(integer(s,"channels",0,64)); stream.sampleRate=int(integer(s,"sampleRate",0,384000));
            stream.rate=string(s,"rate"); stream.averageRate=string(s,"averageRate"); stream.sourceTimebase=string(s,"sourceTimebase");
            asset.streams.push_back(stream);
        }
        p.assets.push_back(asset);
    }
    for (const auto& item : array(object,"clips")) {
        auto c = item.toObject(); Clip clip;
        clip.id=QUuid(string(c,"id")); clip.asset=QUuid(string(c,"asset")); clip.link=QUuid(string(c,"link"));
        clip.track=Track(integer(c,"track",0,2)); clip.stream=int(integer(c,"stream",0,10000));
        clip.start={int(integer(c,"start",0,maximumFrames))}; clip.duration={int(integer(c,"duration",1,maximumFrames))};
        clip.sourceIn={integer(c,"sourceIn",0,timebase*86400)}; clip.gain=real(c,"gain");
        for (const auto& itemEffect : array(c,"effects")) {
            auto e=itemEffect.toObject();
            clip.effects.push_back({EffectKind(integer(e,"kind",0,2)),{integer(e,"start",0,timebase*86400)},
                {integer(e,"end",0,timebase*86400)},real(e,"first"),real(e,"last")});
        }
        p.clips.push_back(clip);
    }
    auto tracks = array(object,"tracks"); require(tracks.size()==3,"工程应包含 V1/A1/A2 三条轨道。");
    for (int i=0;i<3;++i) { auto t=tracks[i].toObject(); p.tracks[i]={boolean(t,"muted"),boolean(t,"solo"),boolean(t,"locked"),real(t,"gain")}; }
    if (object.contains("range")) { auto r=object["range"].toObject(); p.range=Range{{int(integer(r,"start",0,maximumFrames))},{int(integer(r,"end",1,maximumFrames))}}; }
    if(version>=2)for(const auto& item:array(object,"markers")){const auto m=item.toObject();p.markers.push_back({QUuid(string(m,"id")),{int(integer(m,"position",0,maximumFrames))},string(m,"name")});}
    p.validate(); return p;
}
void Project::save(const QString& file) const
{
    validate(); QSaveFile output(file); output.setDirectWriteFallback(false);
    require(output.open(QIODevice::WriteOnly), "无法写入工程："+output.errorString());
    const auto bytes=QJsonDocument(json(QFileInfo(file).absolutePath())).toJson();
    require(output.write(bytes)==bytes.size(),"写入工程不完整："+output.errorString());
    require(output.commit(),"原子保存失败："+output.errorString());
}
Project Project::load(const QString& file)
{
    QFile input(file); require(input.open(QIODevice::ReadOnly),"无法打开工程："+input.errorString());
    require(input.size() <= 16*1024*1024,"工程文件超过原型 16 MiB 上限。");
    QJsonParseError error; auto document=QJsonDocument::fromJson(input.readAll(),&error);
    require(error.error==QJsonParseError::NoError && document.isObject(),"工程 JSON 损坏："+error.errorString());
    return fromJson(document.object(),QFileInfo(file).absolutePath());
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
