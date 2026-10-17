#include "Graph.h"
#include "media/StillImage.h"
#include <cstring>
#include <cstdlib>
#include <stdexcept>
#include <algorithm>
#include <QFileInfo>
#include <QStringList>
#include <cmath>

namespace cut {
void require(bool ok, const QString& message)
{
    if (!ok) throw std::runtime_error(message.toUtf8().constData());
}
Runtime::Runtime()
{
    const auto path = qgetenv("MLT_REPOSITORY");
    require(!path.isEmpty(), "请通过 scripts/Run-Prototype.ps1 启动：缺少 MLT_REPOSITORY。");
    require(Mlt::Factory::init(path.constData()) != nullptr, "MLT 初始化失败。");
}
Runtime::~Runtime() { Mlt::Factory::close(); }
Graph::Graph(bool half)
{
    profile.set_width(half ? 960 : 1920);
    profile.set_height(half ? 540 : 1080);
    profile.set_frame_rate(30, 1);
    profile.set_sample_aspect(1, 1);
    profile.set_display_aspect(16, 9);
    profile.set_progressive(1);
    profile.set_colorspace(709);
    profile.set_explicit(1);
}
void Graph::flushDecodeDiagnostic()
{
    for(const auto& producer:diagnosticVideoProducers)
        producer->set("localcut.decode.flush",producer->get_int("localcut.decode.flush")+1);
}
std::unique_ptr<Graph> sourceGraph(const QString& path, bool half)
{
    auto graph = std::make_unique<Graph>(half);
    graph->root = std::make_unique<Mlt::Producer>(graph->profile, "loader", path.toUtf8().constData());
    require(graph->root->is_valid(), "无法打开媒体：" + path);
    graph->root->set("eof", "pause");
    if(qEnvironmentVariable("LOCALCUT_DECODE_DIAGNOSTIC")=="1")
        graph->diagnosticVideoProducers.push_back(std::make_unique<Mlt::Producer>(*graph->root));
    return graph;
}
namespace {
using ImagePin = std::shared_ptr<const StillImage>;
void deleteImagePin(void* object) { delete static_cast<ImagePin*>(object); }
void closeStillProducer(void* object)
{
    auto producer=static_cast<mlt_producer>(object);producer->close=nullptr;
    mlt_producer_close(producer);std::free(producer);
}
int stillGetImage(mlt_frame frame,uint8_t** pixels,mlt_image_format* format,int* width,int* height,int) noexcept
{
    try {
        const auto pin=static_cast<ImagePin*>(mlt_properties_get_data(MLT_FRAME_PROPERTIES(frame),"localcut.still",nullptr));
        if(!pin||!*pin)return 1;const auto& image=(*pin)->pixels;
        const int bytes=image.width()*image.height()*4;
        auto buffer=static_cast<uint8_t*>(mlt_pool_alloc(bytes));if(!buffer)return 1;
        std::memcpy(buffer,image.constBits(),size_t(bytes));
        mlt_frame_set_image(frame,buffer,bytes,mlt_pool_release);*pixels=buffer;*width=image.width();*height=image.height();*format=mlt_image_rgba;
        auto properties=MLT_FRAME_PROPERTIES(frame);mlt_properties_set_int(properties,"width",*width);mlt_properties_set_int(properties,"height",*height);mlt_properties_set_int(properties,"format",*format);
        return 0;
    } catch(...) {return 1;}
}
int stillGetFrame(mlt_producer producer,mlt_frame_ptr frame,int) noexcept
{
    *frame=nullptr;
    try {
        auto pin=static_cast<ImagePin*>(mlt_properties_get_data(MLT_PRODUCER_PROPERTIES(producer),"localcut.still",nullptr));if(!pin||!*pin)return 1;
        auto owned=std::make_unique<ImagePin>(*pin);*frame=mlt_frame_init(MLT_PRODUCER_SERVICE(producer));if(!*frame)return 1;
        auto properties=MLT_FRAME_PROPERTIES(*frame);mlt_properties_set_data(properties,"localcut.still",owned.release(),0,deleteImagePin,nullptr);
        mlt_frame_set_position(*frame,mlt_producer_position(producer));mlt_frame_set_aspect_ratio(*frame,1);
        mlt_properties_set_int(properties,"progressive",1);mlt_properties_set_int(properties,"format",mlt_image_rgba);
        mlt_properties_set_int(properties,"meta.media.width",(*pin)->pixels.width());mlt_properties_set_int(properties,"meta.media.height",(*pin)->pixels.height());
        mlt_properties_set_int(properties,"colorspace",709);mlt_properties_set_int(properties,"color_trc",1);mlt_properties_set_int(properties,"test_audio",1);
        mlt_frame_push_get_image(*frame,stillGetImage);mlt_producer_prepare_next(producer);return 0;
    } catch(...) {if(*frame){mlt_frame_close(*frame);*frame=nullptr;}return 1;}
}
void attach(Mlt::Producer& producer, Mlt::Filter& filter)
{
    require(filter.is_valid() && producer.attach(filter)==0,"MLT 效果插件创建或连接失败。");
}
std::unique_ptr<Mlt::Producer> stillProducer(Mlt::Profile& profile,const Asset& asset,int length)
{
    auto pin=fittedStillImage(asset.path,QSize(profile.width(),profile.height()));
    require(asset.image&&pin->info==*asset.image,"图片内容或规格已变化，请重新定位素材："+asset.path);
    auto raw=mlt_producer_new(profile.get_profile());if(!raw)throw std::runtime_error("Unable to allocate the still image producer.");
    raw->get_frame=stillGetFrame;raw->close=closeStillProducer;raw->close_object=raw;
    std::unique_ptr<Mlt::Producer> producer;
    try {producer=std::make_unique<Mlt::Producer>(raw);}catch(...){mlt_producer_close(raw);throw;}
    mlt_producer_close(raw);
    auto owned=std::make_unique<ImagePin>(std::move(pin));producer->set("localcut.still",owned.release(),0,deleteImagePin);
    producer->set("mlt_service","localcut_still");producer->set("resource",asset.path.toUtf8().constData());
    producer->set("length",length);producer->set_in_and_out(0,length-1);producer->set("eof","pause");producer->set("seekable",1);producer->set("set.test_audio",1);
    Mlt::Filter imageConvert(profile,"avcolor_space"),audioConvert(profile,"audioconvert");attach(*producer,imageConvert);attach(*producer,audioConvert);
    return producer;
}
std::unique_ptr<Mlt::Filter> gain(Mlt::Profile& profile, Mlt::Producer& producer, double value)
{
    Mlt::Filter f(profile,"volume");
    require(f.is_valid(),"音量插件不可用。");
    f.set("max_gain","0");
    // The installed volume plugin's gain/end are linear amplitude; 'level'
    // animates dB. Keep the model's linear semantics, including exact silence.
    f.set("gain",QString::number(value,'g',16).toUtf8().constData());
    attach(producer,f);
    return std::make_unique<Mlt::Filter>(f);
}
void effects(Mlt::Profile& profile, Mlt::Producer& producer,const Clip& clip)
{
    auto ordered=clip.effects;std::stable_sort(ordered.begin(),ordered.end(),[](const auto& a,const auto& b){return a.kind==b.kind?a.start<b.start:a.kind<b.kind;});
    for(const auto& e:ordered) {
        const int first=floorFrame(e.start).value, last=floorFrame(e.end).value-1;
        if(e.end<=clip.sourceIn || e.start.ticks>=clip.sourceIn.ticks+frameTime(clip.duration).ticks)continue;
        Mlt::Filter f(profile,e.kind==EffectKind::Zoom?"affine":e.kind==EffectKind::Crop?"qtcrop":"volume");
        require(f.is_valid(),"范围效果插件不可用。");
        f.set_in_and_out(first,last);
        if(e.kind==EffectKind::Zoom) {
            f.set("transition.distort",1); f.set("transition.fill",1);
            f.set("transition.halign","center"); f.set("transition.valign","middle");
            f.set("transition.b_scaled",1);
            const auto rectangle=[&](double scale){return mlt_rect{profile.width()*(1-scale)/2,
                profile.height()*(1-scale)/2,profile.width()*scale,profile.height()*scale,1};};
            // affine passes transition properties as strings. MLT's rect
            // serializer uses %g (six digits), which rounds a sampled endpoint
            // after a range split and changes pixels outside the replacement.
            const auto text=[&](double scale){const auto r=rectangle(scale);QStringList fields;for(double v:{r.x,r.y,r.w,r.h,r.o})fields<<QString::number(v,'g',17);return fields.join(' ');};
            auto animation="0="+text(e.first);if(last>first)animation+=QString(";%1=").arg(last-first)+text(e.last);
            f.set("transition.rect",animation.toUtf8().constData());
        } else if(e.kind==EffectKind::Crop) {
            f.set("rect",mlt_rect{profile.width()*e.first,profile.height()*e.first,
                profile.width()*(1-2*e.first),profile.height()*(1-2*e.first),1});
            f.set("color","#ff000000");
        } else {
            f.set("max_gain","0");
            f.set("gain",QString::number(e.first,'g',16).toUtf8().constData());
            if(last>first)f.set("end",QString::number(e.last,'g',16).toUtf8().constData());
        }
        attach(producer,f);
    }
}
}
std::unique_ptr<Graph> stillImageGraph(const Asset& asset,int width,int height)
{
    require(asset.isImage()&&asset.image.has_value(),"源素材不是有效静态图片。");
    auto g=std::make_unique<Graph>();g->profile.set_width(width);g->profile.set_height(height);g->profile.set_display_aspect(width,height);
    auto tractor=std::make_unique<Mlt::Tractor>(g->profile);Mlt::Producer black(g->profile,"color","black");
    require(tractor->is_valid()&&black.is_valid(),"无法创建图片源图。");
    Mlt::Filter imageConvert(g->profile,"avcolor_space"),audioConvert(g->profile,"audioconvert");attach(black,imageConvert);attach(black,audioConvert);
    black.set("length",1);black.set_in_and_out(0,0);auto image=stillProducer(g->profile,asset,1);
    require(tractor->set_track(black,0)==0&&tractor->set_track(*image,1)==0,"连接图片源图失败。");
    Mlt::Transition blend(g->profile,"qtblend");require(blend.is_valid(),"图片透明合成插件不可用。");blend.set("always_active",1);blend.set_in_and_out(0,0);tractor->plant_transition(blend,0,1);
    tractor->refresh();tractor->set_in_and_out(0,0);tractor->set("eof","pause");g->root=std::move(tractor);return g;
}
std::unique_ptr<Graph> stillSourceGraph(const Asset& asset,bool half) {return stillImageGraph(asset,half?960:1920,half?540:1080);}
std::unique_ptr<Graph> projectGraph(const Project& project,bool half)
{
    project.validate();
    auto g=std::make_unique<Graph>(half);
    const int length=std::max(1,project.length().value);
    auto tractor=std::make_unique<Mlt::Tractor>(g->profile);
    require(tractor->is_valid(),"无法创建时间线合成图。");
    Mlt::Producer background(g->profile,"color","black");
    require(background.is_valid(),"MLT 黑帧背景不可用。");
    // A tractor takes conversion callbacks from the rendered video frame.
    // Unlike loader, color does not install audioconvert. Without it, a gap
    // drops the callback between read-ahead s16 PCM and AAC's float request.
    Mlt::Filter backgroundAudio(g->profile,"audioconvert");attach(background,backgroundAudio);
    const bool hasImages=std::any_of(project.clips.begin(),project.clips.end(),[&](const auto& c){return project.asset(c.asset).isImage();});
    if(hasImages){Mlt::Filter imageConvert(g->profile,"avcolor_space");attach(background,imageConvert);}
    background.set("length",length); background.set_in_and_out(0,length-1);
    require(tractor->set_track(background,0)==0,"添加背景轨失败。");
    const bool anySolo=std::any_of(project.tracks.begin(),project.tracks.end(),[](const auto& t){return !t.video&&t.solo;});
    // The bottom video remains the composition base with loader's conversion
    // callbacks. MLT slots follow video stacking, while audio controls use IDs.
    std::vector<Track> renderOrder;for(auto it=project.trackOrder.rbegin();it!=project.trackOrder.rend();++it)if(project.isVideo(*it))renderOrder.push_back(*it);
    for(int t=0;t<int(project.tracks.size());++t)if(project.hasTrack(Track(t))&&!project.tracks[t].video)renderOrder.push_back(Track(t));
    int slot=0;for(auto track:renderOrder) {
        const int t=int(track);++slot;
        const bool video=project.tracks[t].video;
        Mlt::Playlist playlist(g->profile); require(playlist.is_valid(),"创建轨道失败。");
        playlist.set("hide",video?2:1);
        std::vector<Clip> renderClips;
        for(const auto& c:project.clips)if(int(c.track)==t){
            // MLT out=0 means unbounded, not a one-frame interval. Isolate a
            // source-frame-zero effect in a derived one-frame producer cut.
            const bool isolate=c.sourceIn.ticks==0&&c.duration.value>1&&std::any_of(c.effects.begin(),c.effects.end(),[](const auto& e){return e.start.ticks==0&&e.end.ticks==3000;});
            if(isolate){auto first=c;first.duration={1};renderClips.push_back(first);auto rest=c;rest.start.value++;rest.duration.value--;rest.sourceIn.ticks+=3000;renderClips.push_back(rest);}
            else renderClips.push_back(c);
        }
        std::vector<const Clip*> ordered;
        for(const auto& c:renderClips)ordered.push_back(&c);
        std::sort(ordered.begin(),ordered.end(),[](auto a,auto b){return a->start<b->start;});
        int cursor=0;
        for(const auto* c:ordered) {
            if(c->start.value>cursor)require(playlist.blank(c->start.value-cursor-1)==0,"插入时间线空隙失败。");
            const auto& asset=project.asset(c->asset);
            require(QFileInfo::exists(asset.path),"素材丢失，请重定位："+asset.path);
            auto imageProducer=asset.isImage()?stillProducer(g->profile,asset,floorFrame(c->sourceIn).value+c->duration.value):nullptr;
            const auto producerBegin=previewTimingEnabled()?previewClockNs():0;
            Mlt::Producer producer=imageProducer?Mlt::Producer(*imageProducer):Mlt::Producer(g->profile,"loader",asset.path.toUtf8().constData());
            const auto producerEnd=producerBegin?previewClockNs():0;
            if(producerBegin&&g->constructionTimings.size()<128)
                g->constructionTimings.append(QJsonObject{{"beginNs",producerBegin},{"endNs",producerEnd},
                    {"producer",QString::number(quintptr(producer.get_producer()),16)},
                    {"track",t},{"video",video},{"image",asset.isImage()},{"clip",c->id.toString()}});
            require(producer.is_valid(),"MLT 无法读取素材："+asset.path);
            producer.set("audio_index",video?-1:c->stream);
            producer.set("video_index",video?c->stream:-1);
            producer.Mlt::Properties::clear("astream");
            producer.Mlt::Properties::clear("vstream");
            producer.set("set.test_audio",video?1:0);
            producer.set("set.test_image",video?0:1);
            producer.set("threads",2);
            effects(g->profile,producer,*c);
            if(video&&!asset.isImage()&&qEnvironmentVariable("LOCALCUT_DECODE_DIAGNOSTIC")=="1")
                g->diagnosticVideoProducers.push_back(std::make_unique<Mlt::Producer>(producer));
            if(!video)g->audioControls.push_back({c->id,t,gain(g->profile,producer,c->gain)});
            const int in=floorFrame(c->sourceIn).value;
            require(playlist.append(producer,in,in+c->duration.value-1)==0,"拼接片段失败。");
            cursor=c->end().value;
        }
        if(cursor<length)require(playlist.blank(length-cursor-1)==0,"补齐轨道失败。");
        if(!video) {
            const auto& state=project.tracks[t];
            const bool audible=!state.muted && (!anySolo||state.solo);
            g->audioControls.push_back({{},t,gain(g->profile,playlist,audible?state.gain:0)});
        }
        require(tractor->set_track(playlist,slot)==0,"连接时间线轨道失败。");
        if(!video) {
            Mlt::Transition mix(g->profile,"mix"); require(mix.is_valid(),"MLT 混音插件不可用。");
            mix.set("always_active",1); mix.set("sum",1); mix.set("start",1.0);
            mix.set("accepts_blanks",1); mix.set_in_and_out(0,length-1);
            tractor->plant_transition(mix,0,slot);
        }
        if(video&&(slot>1||hasImages)){
            Mlt::Transition blend(g->profile,"qtblend");require(blend.is_valid(),"MLT 画面合成插件不可用。");
            blend.set("always_active",1);blend.set_in_and_out(0,length-1);// Once the lowest image is blended onto black, track 0 owns the
            // accumulated picture and track 1 is hidden by MLT. All upper
            // layers must keep using that same composition base.
            tractor->plant_transition(blend,hasImages?0:1,slot);
        }
    }
    tractor->refresh(); tractor->set_in_and_out(0,length-1); tractor->set("eof","pause");
    g->root=std::move(tractor); return g;
}
void Graph::updateAudio(const Project& project)
{
    const bool solo=std::any_of(project.tracks.begin(),project.tracks.end(),[](const auto& t){return !t.video&&t.solo;});
    for(auto& control:audioControls){
        const auto& state=project.tracks[control.track];
        const double value=control.clip.isNull()?((!state.muted&&(!solo||state.solo))?state.gain:0):project.clip(control.clip).gain;
        control.filter->set("gain",QString::number(value,'g',16).toUtf8().constData());
    }
}
}
