#include "StillImage.h"
#include "StrictJpeg.h"
#include "engine/Graph.h"
#include <QDateTime>
#include <QFile>
#include <QFileInfo>
#include <QImageReader>
#include <QPainter>
#include <QTransform>
#include <cstdio>
#include <QtEndian>
#include <algorithm>
#include <cmath>
#include <list>
#include <array>
#include <mutex>
#include <zlib.h>

namespace cut {
namespace {
struct Header { int width=0,height=0,orientation=1; bool alpha=false,tagged=false; QByteArray format; };
struct ImageKey {
    QString path;
    qint64 size, modified;
    QSize canvas;
    bool operator==(const ImageKey&) const = default;
};
struct CacheItem { ImageKey key; std::shared_ptr<const StillImage> value; };
std::mutex cacheMutex;
std::list<CacheItem> cache;
qint64 cacheBytes=0;
quint64 decodeCount=0;
void checkCancel(const std::atomic_bool* cancelled) { require(!cancelled||!cancelled->load(),"图片读取已取消。"); }
quint32 be32(const char* p) { return qFromBigEndian<quint32>(reinterpret_cast<const uchar*>(p)); }
quint16 be16(const char* p) { return qFromBigEndian<quint16>(reinterpret_cast<const uchar*>(p)); }
void dimensions(int width,int height) { require(width>0&&height>0&&width<=16384&&height<=16384&&qint64(width)*height<=stillImagePixelLimit,"图片超过 3200 万像素或 16384 像素边长限制。"); }
QByteArray readExact(QFile& file,qint64 size) { auto bytes=file.read(size);require(bytes.size()==size,"图片结构不完整或文件已损坏。");return bytes; }
quint32 crc32(quint32 crc,const QByteArray& bytes) { static const auto table=[] {std::array<quint32,256> result{};for(size_t n=0;n<result.size();++n){auto v=quint32(n);for(int bit=0;bit<8;++bit)v=(v>>1)^((v&1)?0xedb88320U:0);result.at(n)=v;}return result;}();for(auto c:bytes)crc=table.at(size_t((crc^quint8(c))&0xffU))^(crc>>8);return crc; }
qint64 pngMetadataBytes(const QByteArray& type,const QByteArray& bytes)
{
    const auto keyword=bytes.indexOf(char(0));
    require(keyword>=1&&keyword<=79,"PNG 元数据名称无效。");
    if(type=="tEXt")return bytes.size();
    qsizetype text=keyword+2;bool compressed=true;
    if(type=="iTXt"){
        require(keyword+3<=bytes.size(),"PNG 国际文本首部不完整。");
        const auto flag=quint8(bytes[keyword+1]);require(flag<=1&&bytes[keyword+2]==0,"PNG 国际文本压缩方式无效。");compressed=flag==1;
        const auto language=bytes.indexOf(char(0),keyword+3);require(language>=0,"PNG 国际文本语言字段不完整。");
        const auto translated=bytes.indexOf(char(0),language+1);require(translated>=0,"PNG 国际文本名称不完整。");text=translated+1;
    }else require(keyword+2<=bytes.size()&&bytes[keyword+1]==0,"PNG 元数据压缩方式无效。");
    if(!compressed)return bytes.size();
    require(text<bytes.size(),"PNG 压缩元数据为空。");
    // uncompress2 stops when the fixed output buffer fills. Validate the
    // complete stream before Qt/libpng can expand its metadata internally.
    QByteArray expanded(1024*1024,Qt::Uninitialized);uLongf size=static_cast<uLongf>(expanded.size());uLong input=static_cast<uLong>(bytes.size()-text);
    const auto status=uncompress2(reinterpret_cast<Bytef*>(expanded.data()),&size,reinterpret_cast<const Bytef*>(bytes.constData()+text),&input);
    require(status==Z_OK&&input==static_cast<uLong>(bytes.size()-text),"PNG 压缩元数据损坏或解压后超过 1 MiB 限制。");
    return qint64(size)+text;
}
Header pngHeader(QFile& file,const std::atomic_bool* cancelled)
{
    Header h;h.format="png";require(readExact(file,8)==QByteArray::fromHex("89504e470d0a1a0a"),"PNG 文件签名无效。");
    bool ihdr=false,idat=false,iend=false;qint64 metadataBytes=0;
    while(!file.atEnd()) {
        checkCancel(cancelled);auto block=readExact(file,8);const auto length=be32(block.constData());const auto type=block.mid(4);
        require(file.size()-file.pos()>=4&&length<=quint64(file.size()-file.pos()-4),"PNG 数据块长度无效。");
        require(type!="acTL"&&type!="fcTL"&&type!="fdAT","暂不支持 APNG 动画图片，请使用静态 PNG 或 JPEG。");
        const bool metadata=type=="iTXt"||type=="tEXt"||type=="zTXt"||type=="iCCP";
        if(metadata)require(length<=1024*1024,"PNG 元数据块超过 1 MiB 限制。");
        require(ihdr||type=="IHDR","PNG 缺少首部。");
        if(type=="IHDR")require(!ihdr&&length==13,"PNG 首部无效。");
        if(type=="iCCP")require(length<=1024*1024,"图片颜色配置超过 1 MiB 限制。");
        if(type=="sRGB"||type=="iCCP"||type=="gAMA"||type=="cHRM"||type=="cICP")h.tagged=true;
        require(type!="cICP"&&type!="eXIf","暂不支持 PNG cICP / EXIF 标记。");
        quint32 crc=crc32(0xffffffffU,type);QByteArray prefix;quint32 remaining=length;
        while(remaining){checkCancel(cancelled);auto part=readExact(file,std::min<quint32>(remaining,65536));if(metadata)prefix+=part;else if(prefix.isEmpty())prefix=part.left(32);crc=crc32(crc,part);remaining-=quint32(part.size());}
        require((crc^0xffffffffU)==be32(readExact(file,4).constData()),"PNG 校验失败，图片已损坏。");
        if(type=="IHDR") {h.width=int(be32(prefix.constData()));h.height=int(be32(prefix.constData()+4));dimensions(h.width,h.height);require(quint8(prefix[8])==8&&(quint8(prefix[9])==2||quint8(prefix[9])==6),"仅支持 8-bit RGB / RGBA PNG；灰度、索引色和高位深尚未验证。");h.alpha=quint8(prefix[9])==6;ihdr=true;}
        if(metadata){metadataBytes+=pngMetadataBytes(type,prefix);require(metadataBytes<=4LL*1024*1024,"PNG 文本和颜色元数据解压总量超过 4 MiB 限制。");}
        if(type=="tRNS")h.alpha=true;
        if(type=="IDAT")idat=true;
        if(type=="IEND"){require(length==0,"PNG 结束块无效。");iend=true;break;}
    }
    require(ihdr&&idat&&iend&&file.atEnd(),"PNG 缺少图像或结束块，或含额外数据。");return h;
}
int exifOrientation(const QByteArray& bytes)
{
    if(!bytes.startsWith(QByteArray("Exif\0\0",6)))return 1;
    const auto t=bytes.mid(6);require(t.size()>=8,"JPEG EXIF 数据损坏。");bool little=t.startsWith("II");require(little||t.startsWith("MM"),"JPEG EXIF 字节序无效。");
    auto u16=[&](qsizetype p){require(p>=0&&p+2<=t.size(),"JPEG EXIF 越界。");auto raw=reinterpret_cast<const uchar*>(t.constData()+p);return little?qFromLittleEndian<quint16>(raw):qFromBigEndian<quint16>(raw);};
    auto u32=[&](qsizetype p){require(p>=0&&p+4<=t.size(),"JPEG EXIF 越界。");auto raw=reinterpret_cast<const uchar*>(t.constData()+p);return little?qFromLittleEndian<quint32>(raw):qFromBigEndian<quint32>(raw);};
    require(u16(2)==42,"JPEG EXIF 标识无效。");const auto start=qsizetype(u32(4));const int count=u16(start);require(start+2+12LL*count<=t.size(),"JPEG EXIF 条目越界。");
    int orientation=1;
    for(int n=0;n<count;++n){const auto p=start+2+12*n;if(u16(p)==0x112){require(u16(p+2)==3&&u32(p+4)==1,"JPEG 方向信息无效。");orientation=u16(p+8);require(orientation>=1&&orientation<=8,"JPEG 方向值无效。");}
        if(u16(p)==0x8769){
            require(u16(p+2)==4&&u32(p+4)==1,"JPEG EXIF 子目录无效。");const auto sub=qsizetype(u32(p+8));const int entries=u16(sub);require(sub+2+12LL*entries<=t.size(),"JPEG EXIF 色彩目录越界。");
            for(int k=0;k<entries;++k){
                const auto entry=sub+2+12*k;
                if(u16(entry)==0xa001)require(u16(entry+2)==3&&u32(entry+4)==1&&u16(entry+8)==1,"JPEG EXIF 声明了未验证的非 sRGB 色彩空间。");
                if(u16(entry)==0xa005){
                    require(u16(entry+2)==4&&u32(entry+4)==1,"JPEG EXIF 互操作目录无效。");const auto interop=qsizetype(u32(entry+8));const int tags=u16(interop);require(interop+2+12LL*tags<=t.size(),"JPEG EXIF 互操作目录越界。");
                    for(int tag=0;tag<tags;++tag){const auto item=interop+2+12*tag;if(u16(item)==1){
                        require(u16(item+2)==2&&u32(item+4)==4,"JPEG EXIF 互操作颜色声明无效。");const auto index=t.mid(item+8,4);
                        require(index==QByteArray("R98\0",4)||index==QByteArray("THM\0",4),"JPEG EXIF 声明了未验证的互操作色彩（包括 R03 / Adobe RGB）。");
                    }}
                }
            }
        }
    }
    return orientation;
}
void validateJpegScans(QFile& file,const std::atomic_bool* cancelled)
{
    // Bounded by the 128 MiB file cap. Scan entropy markers as well as the
    // header so MPO / concatenated JPEGs cannot silently become their first frame.
    const auto bytes=file.readAll();qsizetype at=0;bool first=true;
    while(at<bytes.size()) {
        checkCancel(cancelled);
        if(first){require(at+2<=bytes.size(),"JPEG 扫描首部不完整。");const int length=be16(bytes.constData()+at);require(length>=2&&at+length<=bytes.size(),"JPEG 扫描长度无效。");at+=length;first=false;}
        const auto next=bytes.indexOf('\xff',at);require(next>=0,"JPEG 缺少结束标记。");at=next+1;while(at<bytes.size()&&quint8(bytes[at])==0xff)++at;require(at<bytes.size(),"JPEG 标记被截断。");const auto marker=quint8(bytes[at++]);
        if(marker==0|| (marker>=0xd0&&marker<=0xd7))continue;
        if(marker==0xd9){require(at==bytes.size(),"暂不支持多图 JPEG / MPO 或尾随图像数据。");return;}
        require(marker!=0xd8&&marker!=0xc0&&marker!=0xc2,"JPEG 含额外图像首部。");
        require(at+2<=bytes.size(),"JPEG 扫描结构不完整。");const int length=be16(bytes.constData()+at);require(length>=2&&at+length<=bytes.size(),"JPEG 扫描块越界。");
        if(marker==0xe2)require(!bytes.mid(at+2,length-2).startsWith(QByteArray("MPF\0",4)),"暂不支持 MPO 多图 JPEG。");
        at+=length;
    }
    require(false,"JPEG 缺少完整结束标记。");
}
Header jpegHeader(QFile& file,const std::atomic_bool* cancelled)
{
    Header h;h.format="jpeg";require(readExact(file,2)==QByteArray::fromHex("ffd8"),"JPEG 文件签名无效。");bool sof=false,scan=false,exifSeen=false;int iccBytes=0;
    while(!file.atEnd()) {
        checkCancel(cancelled);require(quint8(readExact(file,1)[0])==0xff,"JPEG 标记无效。");quint8 marker=0xff;while(marker==0xff)marker=quint8(readExact(file,1)[0]);
        require(marker!=0xd9,"JPEG 缺少像素数据。");if(marker==0xda){scan=true;break;}
        require(marker!=0x00&&marker!=0xd8&&!(marker>=0xd0&&marker<=0xd7),"JPEG 数据结构无效。");const int length=be16(readExact(file,2).constData());require(length>=2,"JPEG 数据块长度无效。");const auto bytes=readExact(file,length-2);
        if(marker>=0xc0&&marker<=0xcf&&marker!=0xc4&&marker!=0xc8&&marker!=0xcc) {require(!sof&&(marker==0xc0||marker==0xc2)&&bytes.size()>=6,"仅支持普通或渐进式 JPEG。");require(quint8(bytes[0])==8&&quint8(bytes[5])==3,"仅支持 8-bit 三通道 JPEG；灰度、CMYK 和高位深尚未验证。");h.height=be16(bytes.constData()+1);h.width=be16(bytes.constData()+3);dimensions(h.width,h.height);sof=true;}
        if(marker==0xe1&&bytes.startsWith(QByteArray("Exif\0\0",6))){require(!exifSeen,"JPEG 包含重复 EXIF 首部。");h.orientation=exifOrientation(bytes);exifSeen=true;}
        if(marker==0xe2){require(!bytes.startsWith(QByteArray("MPF\0",4)),"暂不支持 MPO 多图 JPEG。");if(bytes.startsWith(QByteArray("ICC_PROFILE\0",12))){h.tagged=true;iccBytes+=int(bytes.size());require(iccBytes<=1024*1024,"JPEG 颜色配置超过 1 MiB 限制。");}}
    }
    require(sof&&scan,"JPEG 缺少有效尺寸或扫描数据。");validateJpegScans(file,cancelled);return h;
}
int jpegCancelled(void* context) {return context&&static_cast<const std::atomic_bool*>(context)->load();}
void validateJpegDecode(QFile& file,const std::atomic_bool* cancelled)
{
    require(file.seek(0),"无法读取 JPEG 数据。");const auto bytes=file.readAll();char message[256]{};
    const bool valid=cut_validate_jpeg(reinterpret_cast<const unsigned char*>(bytes.constData()),static_cast<unsigned long>(bytes.size()),message,sizeof(message),jpegCancelled,const_cast<std::atomic_bool*>(cancelled))!=0;
    checkCancel(cancelled);require(valid,"JPEG 像素已损坏："+QString::fromLatin1(message));
    require(file.seek(0),"无法重置 JPEG 数据。");
}
QImage orientImage(QImage image,int orientation)
{
    if(orientation==2||orientation==7)image.flip(Qt::Horizontal);
    if(orientation==4||orientation==5)image.flip(Qt::Vertical);
    if(orientation==3)image=image.transformed(QTransform().rotate(180));
    if(orientation==5||orientation==6||orientation==7)image=image.transformed(QTransform().rotate(90));
    if(orientation==8)image=image.transformed(QTransform().rotate(270));
    return image;
}
ImageKey keyFor(const QString& path)
{
    const QFileInfo file(path);require(file.exists()&&file.isFile(),"图片丢失，请重定位："+path);require(file.size()>0&&file.size()<=stillImageFileLimit,"图片文件超过 128 MiB 或为空。");
    return {file.absoluteFilePath(),file.size(),file.lastModified().toMSecsSinceEpoch(),{}};
}
std::shared_ptr<const StillImage> find(const ImageKey& key)
{
    auto it=std::find_if(cache.begin(),cache.end(),[&](const auto& item){return item.key==key;});if(it==cache.end())return{};auto result=it->value;cache.splice(cache.begin(),cache,it);return result;
}
void makeRoom(qint64 bytes)
{
    require(bytes<=stillImageCacheLimit,"图片缓冲超过内存预算。");
    for(auto it=cache.end();cacheBytes+bytes>stillImageCacheLimit&&it!=cache.begin();) {--it;if(it->value.use_count()==1){cacheBytes-=it->value->pixels.sizeInBytes();it=cache.erase(it);}}
    require(cacheBytes+bytes<=stillImageCacheLimit,"正在使用的图片超过 256 MiB 缓存预算，请减少同时使用的大图。");
}
std::shared_ptr<const StillImage> decodeLocked(const QString& path,const std::atomic_bool* cancelled)
{
    checkCancel(cancelled);const auto key=keyFor(path);if(auto found=find(key))return found;
    QFile file(path);require(file.open(QIODevice::ReadOnly),"无法读取图片："+path);const auto signature=file.peek(8);
    Header h=signature==QByteArray::fromHex("89504e470d0a1a0a")?pngHeader(file,cancelled):jpegHeader(file,cancelled);
    checkCancel(cancelled);makeRoom(qint64(h.width)*h.height*4);require(file.seek(0),"无法定位图片数据。");
    if(h.format=="jpeg")validateJpegDecode(file,cancelled);
    QImageReader reader(&file,h.format);reader.setAutoTransform(false);require(!reader.supportsAnimation()&&reader.imageCount()<=1,"暂不支持动画图片。");
    QImage image=reader.read();require(!image.isNull(),"图片解码失败："+reader.errorString());checkCancel(cancelled);
    if(h.format=="jpeg")image=orientImage(std::move(image),h.orientation);
    dimensions(image.width(),image.height());require(image.depth()<=32,"仅支持 8-bit 图片。");
    auto color=image.colorSpace();const auto target=bt709ImageColorSpace();const QColorSpace srgb(QColorSpace::SRgb);
    if(!color.isValid()){require(!h.tagged,"图片颜色配置无效或尚未验证。");color=srgb;image.setColorSpace(color);}
    require(color==srgb||color==target,"仅支持 sRGB 或本软件 BT.709 截图；此图片颜色配置尚未验证。");
    ImageInfo info;info.width=image.width();info.height=image.height();info.format=QString::fromLatin1(h.format);info.colorSpace=color==target?"BT.709":"sRGB";info.assumedSrgb=!h.tagged;info.hasAlpha=h.alpha;info.orientation=h.orientation;
    image.convertToColorSpace(target,QImage::Format_RGBA8888);require(!image.isNull(),"图片色彩转换失败。");checkCancel(cancelled);require(key==keyFor(path),"读取时图片文件发生变化，请重新导入。");
    auto value=std::make_shared<StillImage>(StillImage{std::move(image),info});cacheBytes+=value->pixels.sizeInBytes();cache.push_front({key,value});++decodeCount;return value;
}
}
QColorSpace bt709ImageColorSpace()
{
    static const QColorSpace color=[] {QList<quint16> trc;trc.reserve(4096);for(int i=0;i<4096;++i){const double v=i/4095.0;trc.push_back(quint16(std::lround((v<.081?v/4.5:std::pow((v+.099)/1.099,1/.45))*65535)));}return QColorSpace(QColorSpace::Primaries::SRgb,trc);}();return color;
}
bool isStillImagePath(const QString& path) { const auto suffix=QFileInfo(path).suffix().toLower();return suffix=="png"||suffix=="jpg"||suffix=="jpeg"; }
std::shared_ptr<const StillImage> decodedStillImage(const QString& path,const std::atomic_bool* cancelled) {std::lock_guard lock(cacheMutex);return decodeLocked(path,cancelled);}
std::shared_ptr<const StillImage> fittedStillImage(const QString& path,QSize canvas)
{
    dimensions(canvas.width(),canvas.height());
    std::lock_guard lock(cacheMutex);
    auto key=keyFor(path);
    key.canvas=canvas;
    if(auto found=find(key))return found;
    auto source=decodeLocked(path,nullptr);if(source->pixels.size()==canvas)return source;
    makeRoom(qint64(canvas.width())*canvas.height()*4);
    QImage image(canvas,QImage::Format_RGBA8888_Premultiplied);require(!image.isNull(),"图片画布内存不足。");image.fill(Qt::transparent);image.setColorSpace(bt709ImageColorSpace());
    const auto size=source->pixels.size().scaled(canvas,Qt::KeepAspectRatio);{QPainter painter(&image);painter.setRenderHint(QPainter::SmoothPixmapTransform);painter.drawImage(QRect(QPoint((canvas.width()-size.width())/2,(canvas.height()-size.height())/2),size),source->pixels);}
    image.convertTo(QImage::Format_RGBA8888);auto value=std::make_shared<StillImage>(StillImage{std::move(image),source->info});cacheBytes+=value->pixels.sizeInBytes();cache.push_front({key,value});return value;
}
Asset probeStillImage(const QString& path,const std::atomic_bool* cancelled,bool reload)
{
    const auto absolutePath=QFileInfo(path).absoluteFilePath();
    std::lock_guard lock(cacheMutex);
    checkCancel(cancelled);
    if(reload) {
        // Relocation can replace pixels without changing the file size or timestamp.
        // Retire raw and fitted entries together. Live graphs keep their pins and budget.
        cache.remove_if([&](CacheItem& item) {
            if(item.key.path.compare(absolutePath,Qt::CaseInsensitive)!=0)return false;
            item.key.path.clear();
            if(item.value.use_count()>1)return false;
            cacheBytes-=item.value->pixels.sizeInBytes();
            return true;
        });
    }
    auto image=decodeLocked(absolutePath,cancelled);
    Asset asset;asset.kind=AssetKind::Image;asset.path=absolutePath;asset.image=image->info;
    return asset;
}
StillImageCacheStats stillImageCacheStats(){std::lock_guard lock(cacheMutex);return{cacheBytes,decodeCount};}
void clearUnusedStillImages(){std::lock_guard lock(cacheMutex);for(auto it=cache.begin();it!=cache.end();)if(it->value.use_count()==1){cacheBytes-=it->value->pixels.sizeInBytes();it=cache.erase(it);}else ++it;}
}
