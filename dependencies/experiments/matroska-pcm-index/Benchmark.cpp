#include "framerai_block.h"
extern "C" {
#include <libavformat/avformat.h>
#include <libavutil/channel_layout.h>
#include <libavutil/mem.h>
#include <libswresample/swresample.h>
}
#include <QtCore/QCoreApplication>
#include <QtCore/QDir>
#include <QtCore/QFile>
#include <QtCore/QFileInfo>
#include <QtCore/QJsonArray>
#include <QtCore/QJsonDocument>
#include <QtCore/QJsonObject>
#include <QtCore/QSaveFile>
#include <QtCore/QScopeGuard>
#include <QtCore/QSysInfo>
#include <windows.h>
#include <algorithm>
#include <atomic>
#include <chrono>
#include <cmath>
#include <condition_variable>
#include <cstdio>
#include <cstring>
#include <limits>
#include <mutex>
#include <stdexcept>
#include <thread>
#include <vector>

namespace {
using Clock = std::chrono::steady_clock;
double elapsed(Clock::time_point t) { return std::chrono::duration<double, std::milli>(Clock::now()-t).count(); }
void check(bool ok, const char* why) { if (!ok) throw std::runtime_error(why); }
enum class Mode { Packets, Exact, Buffered, DefaultBuffer };

struct Cancel {
    std::mutex mutex;
    std::condition_variable condition;
    bool armed = false, inRead = false, done = false;
    std::atomic_bool requested = false;
    qint64 requestedAfter = -1, completed = 0;
    Clock::time_point requestedAt;
    void insideRead() {
        if (!armed || requested.load()) return;
        std::unique_lock lock(mutex);
        inRead = true;
        requestedAfter = completed;
        condition.notify_all();
        check(condition.wait_for(lock, std::chrono::seconds(5), [&]{return requested.load();}),
              "Controller did not cancel");
    }
    void request() {
        std::unique_lock lock(mutex);
        condition.wait(lock, [&]{return inRead || done;});
        if (!inRead) return;
        requestedAt = Clock::now();
        requested.store(true);
        condition.notify_all();
    }
};

struct FileInput {
    QFile file;
    int refillLimit;
    qint64 bytes = 0, reads = 0, seeks = 0;
    bool trace;
    std::vector<std::pair<qint64,qint64>> ranges;
    Cancel* cancel;
    FileInput(const QString& path, Mode mode, bool trace, Cancel* cancel)
        : file(path), refillLimit(mode == Mode::Exact ? 1 : mode == Mode::Buffered ? 64 : INT_MAX),
          trace(trace), cancel(cancel) {
        check(file.open(QIODevice::ReadOnly|QIODevice::Unbuffered), "Cannot open input");
    }
    static int read(void* opaque, uint8_t* data, int size) {
        auto& s = *static_cast<FileInput*>(opaque);
        // The test controller only blocks in diagnostics. Never throw through FFmpeg.
        if (s.cancel) {
            try { s.cancel->insideRead(); } catch (...) { return AVERROR_EXIT; }
        }
        const qint64 at = s.trace ? s.file.pos() : 0;
        const auto n = s.file.read(reinterpret_cast<char*>(data),std::min(size,s.refillLimit));
        if (n <= 0) return n == 0 ? AVERROR_EOF : AVERROR(EIO);
        s.bytes += n;
        ++s.reads;
        if (s.trace) {
            if (!s.ranges.empty() && s.ranges.back().second == at) s.ranges.back().second += n;
            else { try { s.ranges.emplace_back(at, at+n); } catch (const std::bad_alloc&) { return AVERROR(ENOMEM); } }
        }
        return int(n);
    }
    static int64_t seek(void* opaque, int64_t offset, int whence) {
        auto& s = *static_cast<FileInput*>(opaque);
        if (whence & AVSEEK_SIZE) return s.file.size();
        qint64 base = 0;
        switch (whence & ~AVSEEK_FORCE) {
            case SEEK_CUR: base = s.file.pos(); break;
            case SEEK_END: base = s.file.size(); break;
            case SEEK_SET: break;
            default: return AVERROR(EINVAL);
        }
        if ((offset > 0 && base > INT64_MAX-offset) || offset < -base || !s.file.seek(base+offset))
            return AVERROR(EIO);
        ++s.seeks;
        return base+offset;
    }
};

class Reader {
public:
    FileInput input;
    explicit Reader(const QString& path, Mode mode, bool trace, Cancel* cancel)
        : input(path,mode,trace,cancel), mode_(mode), payload_(path) {
        auto cleanup=qScopeGuard([&]{close();});
        auto* buffer=static_cast<unsigned char*>(av_malloc(32768));
        check(buffer != nullptr,"AVIO buffer allocation failed");
        io_=avio_alloc_context(buffer,32768,0,&input,FileInput::read,nullptr,FileInput::seek);
        if (!io_) { av_free(buffer); throw std::runtime_error("AVIO allocation failed"); }
        format_=avformat_alloc_context();
        packet_=av_packet_alloc();
        check(format_ && packet_, "Reader allocation failed");
        format_->pb=io_; format_->flags |= AVFMT_FLAG_CUSTOM_IO;
        check(avformat_open_input(&format_,nullptr,av_find_input_format("matroska"),nullptr)>=0,"Matroska open failed");
        check(format_->nb_streams==2, "Expected the two-stream fixture");
        for (unsigned i=0;i<format_->nb_streams;++i) {
            const auto* st=format_->streams[i];
            if (st->codecpar->codec_type!=AVMEDIA_TYPE_AUDIO) continue;
            check(st->codecpar->codec_id==AV_CODEC_ID_PCM_S16LE && st->codecpar->ch_layout.nb_channels==2
                  && st->codecpar->sample_rate==44100 && st->time_base.num==1 && st->time_base.den==1000,
                  "Expected 44.1 kHz stereo s16le and millisecond time base");
            audio=int(i);
        }
        check(audio>=0,"Missing PCM stream");
        if (mode_!=Mode::Packets)
            check(payload_.open(QIODevice::ReadOnly|QIODevice::Unbuffered),"Cannot open target-window reader");
        cleanup.dismiss();
    }
    Reader(const Reader&)=delete;
    ~Reader(){close();}
    bool next(FrameRaiMatroskaBlock& b) {
        int ret;
        if (mode_==Mode::Packets) {
            av_packet_unref(packet_);
            ret=av_read_frame(format_,packet_);
            if (ret>=0) b={packet_->stream_index,packet_->size,packet_->pts,packet_->pos,-1};
        } else {
            ret=av_framerai_matroska_next_header(format_,&b);
        }
        if (ret==AVERROR_EOF) return false;
        check(ret>=0,"Block traversal failed or unsupported layout");
        return true;
    }
    void copy(const FrameRaiMatroskaBlock& b,int offset,int count,int16_t* dst) {
        if (mode_==Mode::Packets) std::memcpy(dst,packet_->data+offset,count);
        else {
            check(payload_.seek(b.payload+offset) && payload_.read(reinterpret_cast<char*>(dst),count)==count,
                  "Target PCM payload read failed");
            payloadBytes+=count;
        }
    }
    int audio=-1;
    qint64 payloadBytes=0;
    qint64 avioBytes() const {return io_->bytes_read;}
private:
    Mode mode_;
    QFile payload_;
    AVFormatContext* format_=nullptr;
    AVIOContext* io_=nullptr;
    AVPacket* packet_=nullptr;
    void close(){
        av_packet_free(&packet_);
        avformat_close_input(&format_);
        if(io_){av_freep(&io_->buffer);avio_context_free(&io_);}
    }
};

constexpr int nativeRate=44100;
constexpr int seconds=960;
constexpr int stereo=2;
constexpr int blockAlign=4;
constexpr int period=147; // 44100 / gcd(44100,48000)

std::vector<float> convert(const std::vector<int16_t>& input,qint64 start,int frame,int rate) {
    AVChannelLayout layout=AV_CHANNEL_LAYOUT_STEREO;
    SwrContext* swr=nullptr;
    auto free=qScopeGuard([&]{swr_free(&swr);});
    check(swr_alloc_set_opts2(&swr,&layout,AV_SAMPLE_FMT_FLT,rate,&layout,AV_SAMPLE_FMT_S16,nativeRate,0,nullptr)>=0
          && swr_init(swr)>=0,"Cannot initialise resampler");
    int capacity=int(av_rescale_rnd(input.size()/stereo,rate,nativeRate,AV_ROUND_UP))+256;
    std::vector<float> out(stereo*capacity);
    uint8_t* to=reinterpret_cast<uint8_t*>(out.data());
    const uint8_t* from=reinterpret_cast<const uint8_t*>(input.data());
    int n=swr_convert(swr,&to,capacity,&from,int(input.size()/stereo));
    const int offset=int(qint64(frame)*(rate/30)-av_rescale(start,rate,nativeRate));
    const int length=rate/30;
    check(n>=0 && offset>=0 && offset+length<=n,"Resampler did not cover actual target");
    return {out.begin()+stereo*offset,out.begin()+stereo*(offset+length)};
}

QJsonObject compare(const QString& directory,int frame,int rate,const std::vector<float>& actual) {
    const int count=rate/30;
    const qint64 first=qint64(frame)*count;
    const int left=int(std::min<qint64>(96,first));
    const int right=int(std::min<qint64>(96,qint64(seconds)*rate-first-count));
    std::vector<float> reference(stereo*(left+count+right));
    QFile raw(QDir(directory).filePath(QString("reference-%1.f32").arg(rate)));
    const qint64 size=qint64(reference.size()*sizeof(float));
    check(raw.open(QIODevice::ReadOnly) && raw.size()==qint64(seconds)*rate*8
          && raw.seek((first-left)*8) && raw.read(reinterpret_cast<char*>(reference.data()),size)==size,
          "Reference window missing");
    const float* aligned=reference.data()+stereo*left;
    double error=0,peak=0;
    for(size_t i=0;i<actual.size();++i){
        check(std::isfinite(actual[i]) && std::isfinite(aligned[i]),"Non-finite sample");
        error=std::max(error,std::abs(double(actual[i])-aligned[i]));
        peak=std::max(peak,std::abs(double(aligned[i])));
    }
    int best=0;
    if(peak>0){
        double lowest=std::numeric_limits<double>::infinity();
        for(int off=-left;off<=right;++off){
            double sum=0;
            for(int i=0;i<count*stereo;++i){double x=double(actual[i])-aligned[i+off*stereo];sum+=x*x;}
            if(sum<lowest || (sum==lowest && std::abs(off)<std::abs(best))){lowest=sum;best=off;}
        }
    }
    bool identical=std::memcmp(actual.data(),aligned,actual.size()*sizeof(float))==0;
    bool ok=(rate==nativeRate || peak==0) ? identical : (best==0 && error<.0001);
    return {{"rate",rate},{"peak",peak},{"maxError",error},{"lagIdentifiable",peak>0},
            {"bestLag",peak>0 ? QJsonValue(best) : QJsonValue(QJsonValue::Null)},{"identical",identical},{"passed",ok}};
}

void appendRangeFile(const QString& path,const FileInput& input){
    check(!QFileInfo::exists(path),"I/O trace already exists");
    QSaveFile f(path);
    check(f.open(QIODevice::WriteOnly),"Could not open I/O trace");
    for(auto [lo,hi]:input.ranges){
        QByteArray row=QByteArray::number(lo)+' '+QByteArray::number(hi)+'\n';
        check(f.write(row)==row.size(),"I/O trace write failed");
    }
    check(f.commit(),"I/O trace commit failed");
}

struct Anchor {
    qint64 position, pts, sample;
    int bytes;
};

class PcmIndex {
public:
    void remember(const FrameRaiMatroskaBlock& b, qint64 sample) {
        if (b.position < 0 || b.pts == AV_NOPTS_VALUE || b.position == lastPosition) return;
        lastPosition = b.position;
        if (!entries.empty() && sample < entries.back().sample + spacing) return;
        if (entries.size() == 4096) {
            for (size_t i = 1; i < entries.size()/2; ++i) entries[i] = entries[2*i];
            entries.resize(entries.size()/2);
            spacing *= 2;
        }
        entries.push_back({b.position,b.pts,sample,b.size});
    }
    std::vector<Anchor> entries;
private:
    qint64 spacing = nativeRate, lastPosition = -1;
};

QJsonObject runWindow(const QString& path,const QString& refs,Mode mode,int frame,const QString& tracePath,Cancel* cancel){
    const qint64 first=qint64(frame)*(nativeRate/30);
    const qint64 start=std::max<qint64>(0,first-128)/period*period;
    const qint64 end=(first+nativeRate/30+128+period-1)/period*period;
    const qint64 preroll=std::max<qint64>(0,start-nativeRate/4);
    const auto began=Clock::now();
    Reader reader(path,mode,!tracePath.isEmpty(),cancel);
    const qint64 openBytes=reader.avioBytes();
    const double openMs=elapsed(began);
    const auto scanStart=Clock::now();
    std::vector<int16_t> samples(stereo*(end-start),0);
    PcmIndex index;
    index.entries.reserve(4096);
    qint64 next=-1, blocks=0, audio=0, videos=0, indexBytes=-1, selectedPts=-1, selectedSize=0;
    qint64 audioBlockSamples=0, copied=0;
    quint64 hash=14695981039346656037ULL;
    double indexMs=-1;
    FrameRaiMatroskaBlock b{};
    while(reader.next(b)){
        ++blocks;
        if(b.stream!=reader.audio) {
            ++videos;
        } else {
            ++audio;
            check(b.pts!=AV_NOPTS_VALUE && b.size>0 && b.size%blockAlign==0,"Invalid PCM block");
            for(qint64 field:{qint64(b.position),qint64(b.pts),qint64(b.size)})
                hash=(hash^quint64(field))*1099511628211ULL;
            const qint64 stamp=av_rescale(b.pts,nativeRate,1000);
            if(next<0 || std::abs(stamp-next)>45) next=stamp;
            const qint64 blockStart=next;
            next+=b.size/blockAlign;
            audioBlockSamples+=b.size/blockAlign;
            if(indexBytes<0) index.remember(b,blockStart);
            if(indexBytes<0 && next>preroll){
                indexMs=elapsed(scanStart);
                indexBytes=reader.avioBytes()-openBytes;
                selectedPts=b.pts; selectedSize=b.size;
            }
            const auto lo=std::max(blockStart,start), hi=std::min(next,end);
            if(lo<hi){
                reader.copy(b,int((lo-blockStart)*blockAlign),int((hi-lo)*blockAlign),samples.data()+(lo-start)*stereo);
                copied+=hi-lo;
            }
        }
        if(cancel){
            cancel->completed=blocks;
            if(b.stream!=reader.audio && b.pts>=480000) cancel->armed=true;
            if(cancel->requested.load()) {
                return {{"cancelled",true},{"completedAtRequest",cancel->requestedAfter},{"completedAtStop",blocks},
                        {"lastBlockPtsMs",qint64(b.pts)},{"lastBlockStream",b.stream},{"audioStream",reader.audio},
                        {"stopMs",elapsed(cancel->requestedAt)},{"audioBlocks",audio},{"fileBytes",reader.input.bytes}};
            }
        }
        if(next>=end) break;
    }
    check(indexBytes>=0 && next>=end && reader.avioBytes()==reader.input.bytes,"Incomplete index or mismatched I/O accounting");
    const auto native=convert(samples,start,frame,nativeRate), converted=convert(samples,start,frame,48000);
    const double readyMs=elapsed(began);
    auto qa=compare(refs,frame,nativeRate,native), qb=compare(refs,frame,48000,converted);
    if(!tracePath.isEmpty()) appendRangeFile(tracePath,reader.input);
    QJsonArray anchors;
    quint64 anchorHash=14695981039346656037ULL;
    for(const auto& a:index.entries){
        for(qint64 field : {a.position,a.pts,a.sample,qint64(a.bytes)})
            anchorHash=(anchorHash^quint64(field))*1099511628211ULL;
        if(!tracePath.isEmpty()) anchors.append(QJsonArray{a.position,a.pts,a.sample,a.bytes});
    }
    return {{"indexAnchors",qint64(index.entries.size())},{"indexAnchorHash",QString::number(anchorHash,16)},
            {"traceAnchors",anchors},{"frame",frame},{"openMs",openMs},{"openBytes",openBytes},{"indexMs",indexMs},{"indexBytes",indexBytes},
            {"readyMs",readyMs},{"fileBytes",reader.input.bytes+reader.payloadBytes},{"scanFileBytes",reader.input.bytes},
            {"targetPayloadBytes",reader.payloadBytes},{"copiedNativeSamples",copied},{"reads",reader.input.reads},
            {"seeks",reader.input.seeks},{"blocks",blocks},{"audioBlocks",audio},{"videoBlocks",videos},
            {"audioSamplesVisited",audioBlockSamples},{"audioMetadataHash",QString::number(hash,16)},
            {"prerollBlockPtsMs",selectedPts},{"prerollBlockBytes",selectedSize},{"pcm",QJsonArray{qa,qb}},
            {"passed",qa["passed"].toBool() && qb["passed"].toBool()}};
}
void save(const QString& path,const QJsonObject& doc){
    QSaveFile f(path);check(f.open(QIODevice::WriteOnly),"Cannot create JSON");
    auto bytes=QJsonDocument(doc).toJson();check(f.write(bytes)==bytes.size() && f.commit(),"Cannot save JSON");
}
}

int main(int argc,char** argv){
    QCoreApplication app(argc,argv);
    const auto a=app.arguments();
    if(a.size()!=7){std::fprintf(stderr,"usage: matroska-pcm-index packets|exact|buffer64|buffer32k timing|trace|cancel|edges input.mkv references new-report.json continuous|sparse\n");return 2;}
    if(QFileInfo::exists(a[5])) return 2;
    QJsonObject report;QJsonArray rows;
    try{
        check(a[1]=="packets" || a[1]=="exact" || a[1]=="buffer64" || a[1]=="buffer32k","Unknown scanner");
        const auto mode=a[1]=="packets"?Mode::Packets:a[1]=="exact"?Mode::Exact:a[1]=="buffer64"?Mode::Buffered:Mode::DefaultBuffer;
        DWORD session=0;wchar_t module[32768];
        const auto len=GetModuleFileNameW(GetModuleHandleW(L"avformat-63.dll"),module,32768);
        check(len>0 && len<32768 && ProcessIdToSessionId(GetCurrentProcessId(),&session),"Missing runtime identity");
        report={{"mode",a[1]},{"case",a[2]},{"input",a[3]},{"fixture",a[6]},{"session",int(session)},
                {"avformat",QString::fromWCharArray(module,len)},{"os",QSysInfo::prettyProductName()},{"qt",qVersion()}};
        auto measure=[&](int f,QString trace=QString()){
            auto row=runWindow(a[3],a[4],mode,f,trace,nullptr);rows.append(row);
            check(row["passed"].toBool(),"In-place PCM comparison failed");
        };
        if(a[2]=="timing" || a[2]=="trace"){
            for(int f:{14400,28770}) measure(f,a[2]=="trace"?a[5]+QString(".%1.reads").arg(f):QString());
        }else if(a[2]=="edges"){
            for(int f:{0,30,90,91,28650,28651,28770})measure(f);
        }else if(a[2]=="cancel"){
            Cancel cancel;
            std::thread controller([&]{cancel.request();});
            auto finish=qScopeGuard([&]{{std::lock_guard lock(cancel.mutex);cancel.done=true;}cancel.condition.notify_all();controller.join();});
            auto stop=runWindow(a[3],a[4],mode,28770,{},&cancel);
            rows.append(stop);
            const auto late=stop["completedAtStop"].toInteger()-stop["completedAtRequest"].toInteger();
            check(stop["cancelled"].toBool() && late>=0 && late<=1,"Cancellation crossed a block boundary");
            measure(30);
        }else throw std::runtime_error("Unknown test case");
        report["status"]="passed";
    }catch(const std::exception& e){report["status"]="failed";report["error"]=QString::fromUtf8(e.what());std::fprintf(stderr,"%s\n",e.what());}
    report["measurements"]=rows;
    try{save(a[5],report);}catch(...){return 2;}
    return report["status"]=="passed"?0:1;
}
