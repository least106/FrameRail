#include "ExportContainer.h"
#include "Graph.h"
#include <QElapsedTimer>
#include <QFile>
#include <QFileInfo>
#include <QRegularExpression>
#include <QtEndian>
#include <algorithm>
#include <limits>
#include <optional>
#include <stdexcept>
#include <vector>

namespace cut {
namespace {
constexpr qint64 prefixLimit = 1024 * 1024;
constexpr qint64 sampleLimit = 8 * 1024 * 1024;
constexpr qint64 readLimit = 16 * 1024 * 1024;
constexpr int boxLimit = 4096, maximumTimeLimitMs = 2000;
const auto x264Uuid = QByteArray::fromHex("dc45e9bde6d948b7962cd820d923eeef");
[[noreturn]] void invalid(const char* message) { throw std::runtime_error(message); }
quint32 be32(const QByteArray& data, qsizetype offset = 0) {
    if(offset < 0 || data.size() - offset < 4) invalid("truncated 32-bit field");
    return qFromBigEndian<quint32>(reinterpret_cast<const uchar*>(data.constData()+offset));
}
quint64 be64(const QByteArray& data, qsizetype offset = 0) {
    if(offset < 0 || data.size() - offset < 8) invalid("truncated 64-bit field");
    return qFromBigEndian<quint64>(reinterpret_cast<const uchar*>(data.constData()+offset));
}
class EvidenceTimeout final : public std::runtime_error {
public: EvidenceTimeout() : std::runtime_error("container evidence time budget exceeded") {}
};
void recordFailure(QJsonObject& evidence, const std::exception& error) {
    evidence["available"]=false;
    evidence["timeout"]=dynamic_cast<const EvidenceTimeout*>(&error)!=nullptr;
    evidence["reason"]=QString::fromUtf8(error.what());
}
class Reader {
public:
    QFile file;
    QElapsedTimer timer;
    qint64 bytesRead = 0;
    int boxesRead = 0;
    int timeoutMs;
    explicit Reader(const QString& path, int budget) : file(path), timeoutMs(budget) {
        if(budget<0 || budget>maximumTimeLimitMs) invalid("invalid container evidence time budget");
        timer.start();
        if(!file.open(QIODevice::ReadOnly)) throw std::runtime_error(file.errorString().toStdString());
        if(!QFileInfo(file).isFile()) invalid("evidence requires a regular file");
    }
    void check() const {
        if(timer.elapsed() >= timeoutMs) throw EvidenceTimeout();
    }
    QByteArray read(qint64 offset, qint64 count) {
        check();
        if(offset < 0 || count < 0 || offset > file.size() || count > file.size()-offset)
            invalid("container field exceeds file bounds");
        if(count > readLimit-bytesRead) invalid("container evidence read budget exceeded");
        if(!file.seek(offset)) invalid("cannot seek evidence file");
        const auto result=file.read(count); bytesRead+=result.size();
        check();
        if(result.size()!=count) invalid("truncated evidence file");
        return result;
    }
};
struct Box {
    qint64 offset=0, size=0, header=0;
    QByteArray type;
    qint64 data() const { return offset+header; }
    qint64 end() const { return offset+size; }
};
std::vector<Box> boxes(Reader& reader,qint64 begin,qint64 end) {
    if(begin<0 || end<begin || end>reader.file.size()) invalid("invalid box region");
    std::vector<Box> result;
    while(begin<end) {
        reader.check();
        if(++reader.boxesRead>boxLimit) invalid("container box budget exceeded");
        if(end-begin<8) invalid("truncated box header");
        const auto head=reader.read(begin,8); quint64 size=be32(head);
        qint64 header=8;
        if(size==1) {
            if(end-begin<16) invalid("truncated extended box header");
            size=be64(reader.read(begin+8,8));header=16;
        } else if(size==0) size=quint64(end-begin);
        if(size<quint64(header) || size>quint64(end-begin)) invalid("invalid or truncated box size");
        result.push_back({begin,qint64(size),header,head.mid(4,4)});
        begin+=qint64(size);
    }
    return result;
}
Box uniqueBox(const std::vector<Box>& items,const QByteArray& type) {
    Box found;int count=0;
    for(const auto& box:items) if(box.type==type) {found=box;++count;}
    if(count!=1) invalid("required MP4 box missing or duplicated");
    return found;
}
bool hasBox(const std::vector<Box>& items,const QByteArray& type) {
    return std::any_of(items.begin(),items.end(),[&](const Box& box){return box.type==type;});
}
struct Layout { Box moov; std::vector<Box> mdats; QString brand; };
Layout mp4Layout(Reader& reader) {
    const auto top=boxes(reader,0,reader.file.size());
    const auto ftyp=uniqueBox(top,"ftyp"); const auto moov=uniqueBox(top,"moov");
    if(ftyp.size-ftyp.header<8 || (ftyp.size-ftyp.header)%4!=0) invalid("invalid MP4 file type box");
    const auto major=reader.read(ftyp.data(),4);
    const bool known=major=="isom"||major=="mp41"||major=="mp42"||major=="avc1"||
        (major.size()==4&&major.startsWith("iso")&&major[3]>='2'&&major[3]<='9');
    if(!known) invalid("file type brand is not a supported ordinary MP4");
    if(hasBox(top,"moof")||hasBox(top,"mfra")||hasBox(top,"styp"))
        invalid("fragmented MP4 is not supported");
    const auto children=boxes(reader,moov.data(),moov.end());
    if(hasBox(children,"mvex")) invalid("fragmented MP4 movie extends box is not supported");
    Layout layout{moov,{},QString::fromLatin1(major)};
    for(const auto& box:top) if(box.type=="mdat") layout.mdats.push_back(box);
    if(layout.mdats.empty()) invalid("MP4 media data box missing");
    if(moov.end()>layout.mdats.front().offset) invalid("MP4 faststart index must precede media data");
    return layout;
}
quint64 vint(const QByteArray& bytes,qsizetype& at,bool id) {
    if(at>=bytes.size()) invalid("truncated EBML field");
    const auto first=quint8(bytes[at]);int length=1;quint8 marker=0x80;
    while(length<=8 && !(first&marker)) {++length;marker>>=1;}
    if(length>8 || (id&&length>4) || length>bytes.size()-at) invalid("invalid EBML field");
    quint64 value=id?first:quint8(first&~marker);
    for(int i=1;i<length;++i) value=(value<<8)|quint8(bytes[at+i]);
    at+=length;return value;
}
QString matroskaType(Reader& reader) {
    const auto bytes=reader.read(0,std::min<qint64>(4096,reader.file.size()));
    qsizetype at=0;
    if(vint(bytes,at,true)!=0x1a45dfa3) invalid("Matroska EBML header missing");
    const auto length=vint(bytes,at,false);
    if(length>quint64(bytes.size()-at)) invalid("EBML header exceeds bounded input");
    const auto end=at+qsizetype(length);bool found=false;
    while(at<end) {
        const auto id=vint(bytes,at,true),size=vint(bytes,at,false);
        if(at>end||size>quint64(end-at)) invalid("invalid EBML header element");
        if(id==0x4282) {
            if(found || bytes.mid(at,qsizetype(size))!="matroska") invalid("EBML document is not Matroska");
            found=true;
        }
        at+=qsizetype(size);
    }
    if(!found) invalid("Matroska document type missing");
    return "matroska";
}
QJsonObject parameters(const QByteArray& payload,QJsonObject evidence) {
    if(!payload.startsWith(x264Uuid+"x264 - core ")) {
        evidence["reason"]="x264 parameter SEI not found";return evidence;
    }
    const auto begin=x264Uuid.size(),end=payload.indexOf('\0',begin);
    if(end<0 || end-begin>8192) {evidence["reason"]="x264 parameter SEI incomplete";return evidence;}
    const auto text=QString::fromLatin1(payload.sliced(begin,end-begin));evidence["parameters"]=text;
    for(const auto& key:{QString("threads"),QString("lookahead_threads"),QString("sliced_threads")}) {
        const auto match=QRegularExpression("(?:^| )"+key+"=(\\d+)(?= |$)").match(text);
        bool ok=false;const auto value=match.captured(1).toInt(&ok);
        if(!ok){evidence["reason"]="x264 parameter SEI missing "+key;return evidence;}
        evidence[key]=value;
    }
    const auto match=QRegularExpression("(?:^| )crf=(\\d+(?:\\.\\d+)?)(?= |$)").match(text);
    bool ok=false;const auto crf=match.captured(1).toDouble(&ok);
    if(!ok||crf<0||crf>51){evidence["reason"]="x264 parameter SEI missing valid crf";return evidence;}
    evidence["crf"]=crf;evidence["available"]=true;return evidence;
}
struct VideoSample {qint64 offset=0,size=0;int lengthBytes=0;};
VideoSample firstVideoSample(Reader& reader,const Layout& layout) {
    const auto movie=boxes(reader,layout.moov.data(),layout.moov.end());
    std::optional<Box> selected;
    for(const auto& track:movie) {
        if(track.type!="trak")continue;
        const auto trackChildren=boxes(reader,track.data(),track.end());
        const auto mdia=uniqueBox(trackChildren,"mdia");
        const auto media=boxes(reader,mdia.data(),mdia.end());
        const auto handler=uniqueBox(media,"hdlr");
        if(handler.end()-handler.data()<12)invalid("truncated MP4 track handler");
        if(reader.read(handler.data()+8,4)!="vide")continue;
        if(selected)invalid("multiple video tracks are not supported for encoder evidence");
        selected=uniqueBox(media,"minf");
    }
    if(!selected)invalid("MP4 video track missing");
    const auto minf=boxes(reader,selected->data(),selected->end());
    const auto stbl=uniqueBox(minf,"stbl");const auto tables=boxes(reader,stbl.data(),stbl.end());
    const auto stsd=uniqueBox(tables,"stsd");
    if(stsd.end()-stsd.data()<8||be32(reader.read(stsd.data()+4,4))!=1)
        invalid("MP4 needs one AVC sample description");
    const auto descriptions=boxes(reader,stsd.data()+8,stsd.end());
    if(descriptions.size()!=1 || (descriptions[0].type!="avc1"&&descriptions[0].type!="avc3"))
        invalid("MP4 video sample is not AVC");
    const auto& avc=descriptions[0];
    if(avc.end()-avc.data()<78) invalid("truncated AVC visual sample description");
    const auto avcConfig=uniqueBox(boxes(reader,avc.data()+78,avc.end()),"avcC");
    if(avcConfig.end()-avcConfig.data()<7) invalid("truncated AVC configuration");
    const auto config=reader.read(avcConfig.data(),7);
    if(quint8(config[0])!=1)invalid("unsupported AVC configuration");
    const int lengthBytes=(quint8(config[4])&3)+1;
    if(lengthBytes==3)invalid("invalid AVC NAL length width");
    const auto stsc=uniqueBox(tables,"stsc");
    if(stsc.end()-stsc.data()<20) invalid("truncated sample-to-chunk table");
    const auto chunks=reader.read(stsc.data(),20);
    const auto mapCount=be32(chunks,4);
    if(mapCount==0 || quint64(mapCount)>quint64(stsc.end()-stsc.data()-8)/12 ||
       be32(chunks,8)!=1 || be32(chunks,12)==0 || be32(chunks,16)!=1)
        invalid("invalid initial sample-to-chunk mapping");
    const bool wide=hasBox(tables,"co64");
    if(wide&&hasBox(tables,"stco"))invalid("duplicate MP4 chunk offset tables");
    const auto offsets=uniqueBox(tables,wide?"co64":"stco");
    const int width=wide?8:4;
    if(offsets.end()-offsets.data()<8+width) invalid("truncated chunk offset table");
    const auto positions=reader.read(offsets.data(),8+width);
    const auto offsetCount=be32(positions,4);
    if(offsetCount==0 || quint64(offsetCount)>quint64(offsets.end()-offsets.data()-8)/quint64(width))
        invalid("invalid chunk offset count");
    const quint64 position=wide?be64(positions,8):be32(positions,8);
    const auto stsz=uniqueBox(tables,"stsz");
    if(stsz.end()-stsz.data()<12) invalid("truncated sample size table");
    const auto sizes=reader.read(stsz.data(),12);
    quint32 size=be32(sizes,4);const auto count=be32(sizes,8);
    if(count==0)invalid("MP4 video samples missing");
    if(size==0) {
        if(quint64(count)>quint64(stsz.end()-stsz.data()-12)/4)invalid("invalid sample size count");
        size=be32(reader.read(stsz.data()+12,4));
    }
    if(size==0 || size>sampleLimit)invalid("initial AVC sample exceeds bounded evidence window");
    bool contained=false;
    for(const auto& mdat:layout.mdats)
        if(position>=quint64(mdat.data())&&position<=quint64(mdat.end())&&quint64(size)<=quint64(mdat.end())-position)
            contained=true;
    if(!contained)invalid("AVC sample offset is outside media data");
    return {qint64(position),size,lengthBytes};
}
QJsonObject sampleEvidence(const QByteArray& sample,int lengthBytes,QJsonObject evidence) {
    qsizetype at=0;int units=0;
    while(at<sample.size()) {
        if(++units>1024 || sample.size()-at<lengthBytes)invalid("invalid AVC NAL packet");
        quint32 length=0;
        for(int i=0;i<lengthBytes;++i)length=(length<<8)|quint8(sample[at++]);
        if(length==0 || quint64(length)>quint64(sample.size()-at))invalid("truncated AVC NAL unit");
        if(quint8(sample[at])&0x80)invalid("invalid AVC forbidden zero bit");
        if((quint8(sample[at])&31)==6) {
            if(length>65536)invalid("SEI NAL exceeds bounded evidence size");
            QByteArray rbsp;rbsp.reserve(int(length));
            int zeros=0;
            for(qsizetype i=at+1;i<at+length;++i) {
                const auto value=quint8(sample[i]);
                if(zeros>=2&&value==3){zeros=0;continue;}
                rbsp.append(char(value));zeros=value==0?zeros+1:0;
            }
            qsizetype offset=0;int messages=0;
            while(offset<rbsp.size()) {
                if(quint8(rbsp[offset])==0x80 && offset==rbsp.size()-1)break;
                if(++messages>256)invalid("SEI message budget exceeded");
                auto field=[&]() {
                    quint64 value=0;
                    while(offset<rbsp.size()) {
                        const auto byte=quint8(rbsp[offset++]);value+=byte;
                        if(value>65536)invalid("SEI field exceeds bounded size");
                        if(byte!=255)return value;
                    }
                    invalid("truncated SEI field");
                };
                const auto type=field(),size=field();
                if(size>quint64(rbsp.size()-offset))invalid("truncated SEI payload");
                if(type==5) {
                    const auto payload=rbsp.sliced(offset,qsizetype(size));
                    if(payload.startsWith(x264Uuid+"x264 - core "))return parameters(payload,evidence);
                }
                offset+=qsizetype(size);
            }
        }
        at+=length;
    }
    evidence["reason"]="x264 parameter SEI not found in first AVC video sample";return evidence;
}
}
QString exportContainerName(ExportContainer container) {
    switch(container){case ExportContainer::Mkv:return "mkv";case ExportContainer::Mp4:return "mp4";}
    require(false,"导出容器无效。");return {};
}
ExportContainer exportContainerFromName(const QString& name) {
    if(name=="mkv")return ExportContainer::Mkv;
    if(name=="mp4")return ExportContainer::Mp4;
    require(false,"导出容器无效："+name);return ExportContainer::Mkv;
}
QString exportContainerExtension(ExportContainer container) {return "."+exportContainerName(container);}
QString exportMuxerName(ExportContainer container) {
    switch(container){case ExportContainer::Mkv:return "matroska";case ExportContainer::Mp4:return "mp4";}
    require(false,"导出容器无效。");return {};
}
QString normalizeExportPath(const QString& path,ExportContainer container) {
    const auto extension=exportContainerExtension(container);
    if(path.isEmpty())return path;
    const auto suffix=QFileInfo(path).suffix();
    if(suffix.isEmpty())return path+extension;
    require(suffix.compare("mkv",Qt::CaseInsensitive)==0||suffix.compare("mp4",Qt::CaseInsensitive)==0,
        "输出路径后缀须为 .mkv 或 .mp4。");
    return path.left(path.size()-suffix.size()-1)+extension;
}
void validateExportTargetSuffix(const QString& path,ExportContainer container) {
    const auto name=exportContainerName(container);
    require(!path.isEmpty()&&!QFileInfo(path).fileName().isEmpty()&&
        QFileInfo(path).suffix().compare(name,Qt::CaseInsensitive)==0,"输出路径后缀与所选格式不一致。");
}
QJsonObject exportContainerEvidence(const QString& path,ExportContainer container,int timeoutMs) {
    QJsonObject evidence{{"available",false},{"container",exportContainerName(container)},
        {"readLimitBytes",readLimit},{"boxLimit",boxLimit},{"timeLimitMs",timeoutMs},{"timeout",false}};
    try {
        Reader reader(path,timeoutMs);
        try {
            if(container==ExportContainer::Mp4) {
                const auto layout=mp4Layout(reader);
                evidence["formatName"]="mp4";evidence["majorBrand"]=layout.brand;
                evidence["faststart"]=true;evidence["fragmented"]=false;
                evidence["moovOffset"]=layout.moov.offset;evidence["mdatOffset"]=layout.mdats.front().offset;
                evidence["moovBytes"]=layout.moov.size;
            } else evidence["formatName"]=matroskaType(reader);
            evidence["available"]=true;
        } catch(const std::exception& error){recordFailure(evidence,error);}
        evidence["bytesRead"]=reader.bytesRead;evidence["boxesRead"]=reader.boxesRead;
    } catch(const std::exception& error){recordFailure(evidence,error);}
    return evidence;
}
QJsonObject boundedH264Evidence(const QString& path,int timeoutMs) {
    QJsonObject evidence{{"available",false},{"source","x264 user_data_unregistered SEI"},
        {"readLimitBytes",readLimit},{"sampleLimitBytes",sampleLimit},{"timeLimitMs",timeoutMs},{"timeout",false}};
    try {
        Reader reader(path,timeoutMs);
        try {
            const auto head=reader.read(0,std::min<qint64>(8,reader.file.size()));
            const auto firstType=head.mid(4,4);
            const bool boxHeader=firstType=="ftyp"||firstType=="free"||firstType=="skip"||
                firstType=="wide"||firstType=="moov"||firstType=="mdat"||firstType=="uuid";
            if((head.size()==8&&boxHeader)||QFileInfo(path).suffix().compare("mp4",Qt::CaseInsensitive)==0) {
                evidence["method"]="MP4 AVC sample table";
                const auto layout=mp4Layout(reader);
                const auto sample=firstVideoSample(reader,layout);
                evidence["offsetBytes"]=sample.offset;evidence["sampleBytes"]=sample.size;
                evidence["nalLengthBytes"]=sample.lengthBytes;
                evidence=sampleEvidence(reader.read(sample.offset,sample.size),sample.lengthBytes,evidence);
                reader.check();
            } else {
                evidence["method"]="bounded Matroska prefix";evidence["prefixLimitBytes"]=prefixLimit;
                const auto prefix=head+reader.read(head.size(),std::min(prefixLimit,reader.file.size())-head.size());
                const auto at=prefix.indexOf(x264Uuid+"x264 - core ");
                if(at<0)evidence["reason"]="x264 parameter SEI not found in bounded prefix";
                else {evidence["offsetBytes"]=at;evidence=parameters(prefix.sliced(at),evidence);}
            }
        } catch(const std::exception& error){recordFailure(evidence,error);}
        evidence["bytesRead"]=reader.bytesRead;
    } catch(const std::exception& error){recordFailure(evidence,error);}
    return evidence;
}
}
