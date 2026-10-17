#include "engine/Graph.h"
#include "engine/FrameCapture.h"
#include "engine/Preview.h"
#include "media/StillImage.h"
#include "media/Probe.h"
#include <QtTest>
#include <QColorSpace>
#include <QImageWriter>
#include <QJsonDocument>
#include <QProcess>
#include <QtEndian>
#include <cmath>
#include <cstring>
#include <array>
using namespace cut;
namespace {
QString directory;
QString file(const QString& name) {return QDir(directory).filePath(name);}
void writeBytes(const QString& name,const QByteArray& bytes) {QFile f(file(name));require(f.open(QIODevice::WriteOnly)&&f.write(bytes)==bytes.size(),"写入图片测试素材失败。");}
QByteArray readBytes(const QString& name) {QFile f(file(name));require(f.open(QIODevice::ReadOnly),"读取图片测试素材失败。");return f.readAll();}
QImage picture(Graph& graph,int at) {require(graph.root->seek(at)==0,"图片测试定位失败。");auto f=std::unique_ptr<Mlt::Frame>(graph.root->get_frame());require(f&&f->is_valid(),"图片测试帧无效。");auto format=mlt_image_rgb;int w=graph.profile.width(),h=graph.profile.height();auto data=f->get_image(format,w,h);require(data&&format==mlt_image_rgb&&w==graph.profile.width()&&h==graph.profile.height(),"图片帧输出格式错误。");return QImage(data,w,h,w*3,QImage::Format_RGB888).copy();}
std::vector<float> pcm(Graph& graph,int at) {graph.root->seek(at);auto f=std::unique_ptr<Mlt::Frame>(graph.root->get_frame());auto format=mlt_audio_f32le;int rate=48000,channels=2,samples=1600;auto data=static_cast<float*>(f->get_audio(format,rate,channels,samples));require(data&&format==mlt_audio_f32le&&rate==48000&&channels==2&&samples==1600,"图片工程 PCM 格式错误。");return{data,data+3200};}
Asset probeMedia(const QString& path) {QProcess p;p.start(mediaTool("ffprobe"),{"-v","error","-show_streams","-show_format","-of","json",path});require(p.waitForFinished(15000)&&p.exitCode()==0,"测试 ffprobe 失败。");return parseProbe(p.readAllStandardOutput(),path);}
Project one(const Asset& asset,int frames=150) {Project p;p.assets.push_back(asset);const auto id=p.insert(asset.id,{0},Track::Video,-1);p.trim(id,{0},{frames});return p;}
quint32 crc32(QByteArray bytes) {quint32 crc=0xffffffff;for(auto c:bytes){crc^=quint8(c);for(int i=0;i<8;++i)crc=(crc>>1)^((crc&1)?0xedb88320:0);}return crc^0xffffffff;}
QByteArray chunk(const QByteArray& type,const QByteArray& data) {QByteArray b(4,0);qToBigEndian<quint32>(quint32(data.size()),reinterpret_cast<uchar*>(b.data()));b+=type;b+=data;auto crc=crc32(type+data);QByteArray tail(4,0);qToBigEndian<quint32>(crc,reinterpret_cast<uchar*>(tail.data()));return b+tail;}
}
class StillImageTests final:public QObject {
    Q_OBJECT
private slots:
    void initTestCase() {
        directory=qEnvironmentVariable("LOCALCUT_STILL_DIR",QDir::current().filePath(".deps/still-images"));QVERIFY(QDir().mkpath(directory));
        QImage landscape(400,200,QImage::Format_RGB888);landscape.fill(QColor(128,128,128));landscape.setColorSpace(QColorSpace::SRgb);QVERIFY(landscape.save(file("landscape.png")));
        QImage blue(400,200,QImage::Format_RGB888);blue.fill(Qt::blue);blue.setColorSpace(QColorSpace::SRgb);QVERIFY(blue.save(file("blue.png")));
        QImage alpha(200,200,QImage::Format_RGBA8888);alpha.fill(QColor(255,0,0,128));for(int y=0;y<200;++y)for(int x=0;x<20;++x)alpha.setPixelColor(x,y,QColor(255,0,0,0));alpha.setColorSpace(QColorSpace::SRgb);QVERIFY(alpha.save(file("alpha.png")));
        QImage plain(80,160,QImage::Format_RGB888);plain.fill(QColor(20,220,20));QVERIFY(plain.save(file("unmarked.png")));
        QImage capture(400,200,QImage::Format_RGB888);capture.fill(QColor(128,128,128));capture.setColorSpace(bt709ImageColorSpace());capture.setText("Description",QString::fromUtf8("节目 · 软件截图; frame 0"));QVERIFY(capture.save(file("bt709.png")));
        QImage jpeg(40,80,QImage::Format_RGB888);jpeg.fill(Qt::blue);for(int y=0;y<40;++y)for(int x=0;x<40;++x)jpeg.setPixelColor(x,y,Qt::red);jpeg.setColorSpace(QColorSpace::SRgb);QVERIFY(jpeg.save(file("normal.jpg"),"JPEG",100));
        auto bytes=readBytes("normal.jpg");auto exif=QByteArray::fromHex("45786966000049492a0008000000010012010300010000000600000000000000");QByteArray segment(4,0);segment[0]=char(0xff);segment[1]=char(0xe1);qToBigEndian<quint16>(quint16(exif.size()+2),reinterpret_cast<uchar*>(segment.data()+2));bytes.insert(2,segment+exif);writeBytes("oriented.jpg",bytes);
    }
    void decodeMetadataAndColor() {
        const auto asset=probeStillImage(file("landscape.png"));QVERIFY(asset.isImage());QVERIFY(asset.streams.empty());QCOMPARE(asset.duration.ticks,0);QCOMPARE(asset.image->width,400);QCOMPARE(asset.image->height,200);QCOMPARE(asset.image->colorSpace,QString("sRGB"));QVERIFY(!asset.image->assumedSrgb);
        const auto image=decodedStillImage(asset.path);const double s=128./255.;const double linear=std::pow((s+.055)/1.055,2.4);const int expected=int(std::lround((1.099*std::pow(linear,.45)-.099)*255));QVERIFY(std::abs(image->pixels.pixelColor(20,20).red()-expected)<=2);
        const auto plain=probeStillImage(file("unmarked.png"));QVERIFY(plain.image->assumedSrgb);QCOMPARE(plain.image->colorSpace,QString("sRGB"));
        const auto captured=probeStillImage(file("bt709.png"));QCOMPARE(captured.image->colorSpace,QString("BT.709"));QVERIFY(!captured.image->assumedSrgb);QCOMPARE(decodedStillImage(captured.path)->pixels.pixelColor(20,20),QColor(128,128,128));
    }
    void compressedPngMetadata() {
        const auto original=probeStillImage(file("landscape.png"));
        auto shot=captureImage(CaptureRequest{Project{},original,{0},QString::fromUtf8("源 · 中文截图说明").repeated(24)});
        const auto path=file("long-description-screenshot.png");QVERIFY(shot.save(path));
        const auto bytes=readBytes("long-description-screenshot.png");bool compressedInternational=false;
        for(qsizetype at=8;at+12<=bytes.size();){const auto length=qFromBigEndian<quint32>(reinterpret_cast<const uchar*>(bytes.constData()+at));const auto type=bytes.mid(at+4,4);const auto data=bytes.mid(at+8,length);if(type=="iTXt"){const auto name=data.indexOf(char(0));compressedInternational=name>=0&&name+1<data.size()&&data[name+1]==1;}at+=12+length;}
        QVERIFY(compressedInternational);const auto reopened=probeStillImage(path);QCOMPARE(reopened.image->colorSpace,QString("BT.709"));
        const auto again=captureImage(CaptureRequest{Project{},reopened,{0},"源 · 重开截图"});QCOMPARE(again.convertToFormat(QImage::Format_RGB888),shot.convertToFormat(QImage::Format_RGB888));
        auto base=readBytes("landscape.png");QByteArray text("Description\0",12);text.append(char(0));text+=qCompress(QByteArray("ordinary compressed annotation"),9).mid(4);auto withText=base;withText.insert(33,chunk("zTXt",text));writeBytes("compressed-text.png",withText);QCOMPARE(probeStillImage(file("compressed-text.png")).image->colorSpace,QString("sRGB"));
        QByteArray international("Description\0",12);international+=QByteArray::fromHex("01000000");international+=qCompress(QByteArray(1024*1024+1,'x'),9).mid(4);auto over=base;over.insert(33,chunk("iTXt",international));writeBytes("metadata-too-large.png",over);QVERIFY_EXCEPTION_THROWN(probeStillImage(file("metadata-too-large.png")),std::runtime_error);
        auto corrupt=base;QByteArray broken("Description\0",12);broken.append(char(0));broken+="bad zlib stream";corrupt.insert(33,chunk("zTXt",broken));writeBytes("metadata-corrupt.png",corrupt);QVERIFY_EXCEPTION_THROWN(probeStillImage(file("metadata-corrupt.png")),std::runtime_error);
        auto aggregate=base;for(int i=0;i<5;++i){QByteArray part="Description"+QByteArray::number(i);part.append(char(0));part.append(char(0));part+=qCompress(QByteArray(900000,'x'),9).mid(4);aggregate.insert(33,chunk("zTXt",part));}writeBytes("metadata-total.png",aggregate);QVERIFY_EXCEPTION_THROWN(probeStillImage(file("metadata-total.png")),std::runtime_error);
    }
    void jpegDirection() {
        const auto asset=probeStillImage(file("oriented.jpg"));QCOMPARE(asset.image->orientation,6);QCOMPARE(asset.image->width,80);QCOMPARE(asset.image->height,40);
        const auto image=decodedStillImage(asset.path)->pixels;QVERIFY(image.pixelColor(10,20).blue()>240);QVERIFY(image.pixelColor(70,20).red()>240);
        auto graph=stillSourceGraph(asset);const auto actual=picture(*graph,0);QVERIFY(actual.pixelColor(400,540).blue()>235);QVERIFY(actual.pixelColor(1500,540).red()>235);
        auto bytes=readBytes("oriented.jpg");QByteArray xmp="http://ns.adobe.com/xap/1.0/";xmp.append(char(0));xmp+="<xmp/>";QByteArray marker(4,0);marker[0]=char(0xff);marker[1]=char(0xe1);qToBigEndian<quint16>(quint16(xmp.size()+2),reinterpret_cast<uchar*>(marker.data()+2));bytes.insert(2,marker+xmp);writeBytes("xmp-oriented.jpg",bytes);
        const auto xmpAsset=probeStillImage(file("xmp-oriented.jpg"));QCOMPARE(xmpAsset.image->orientation,6);QCOMPARE(decodedStillImage(xmpAsset.path)->pixels,image);
    }
    void allJpegDirections() {
        QImage pattern(40,80,QImage::Format_RGB888);const std::array<QColor,4> colors{QColor(Qt::red),QColor(Qt::green),QColor(Qt::blue),QColor(Qt::yellow)};
        for(int y=0;y<80;++y)for(int x=0;x<40;++x)pattern.setPixelColor(x,y,colors[size_t((y>=40?2:0)+(x>=20?1:0))]);pattern.setColorSpace(QColorSpace::SRgb);QVERIFY(pattern.save(file("corners.jpg"),"JPEG",100));
        const std::array<std::array<int,4>,8> expected{{{0,1,2,3},{1,0,3,2},{3,2,1,0},{2,3,0,1},{0,2,1,3},{2,0,3,1},{3,1,2,0},{1,3,0,2}}};
        for(int orientation=1;orientation<=8;++orientation){auto exif=QByteArray::fromHex("45786966000049492a0008000000010012010300010000000600000000000000");exif[24]=char(orientation);auto bytes=readBytes("corners.jpg");QByteArray marker=QByteArray::fromHex("ffe10000");qToBigEndian<quint16>(quint16(exif.size()+2),reinterpret_cast<uchar*>(marker.data()+2));bytes.insert(2,marker+exif);const auto name=QString("direction-%1.jpg").arg(orientation);writeBytes(name,bytes);auto decoded=decodedStillImage(file(name));QCOMPARE(decoded->info.orientation,orientation);QCOMPARE(decoded->pixels.size(),orientation>=5?QSize(80,40):QSize(40,80));
            for(int corner=0;corner<4;++corner){const int x=(corner%2?3:1)*decoded->pixels.width()/4,y=(corner>=2?3:1)*decoded->pixels.height()/4;const auto actual=decoded->pixels.pixelColor(x,y),want=colors[size_t(expected[size_t(orientation-1)][size_t(corner)])];QVERIFY(std::abs(actual.red()-want.red())<8&&std::abs(actual.green()-want.green())<8&&std::abs(actual.blue()-want.blue())<8);}
        }
    }
    void rejectUnsupportedAndDamaged() {
        auto bytes=readBytes("landscape.png");auto animated=bytes;animated.insert(33,chunk("acTL",QByteArray::fromHex("0000000200000000")));writeBytes("animated.png",animated);QVERIFY_EXCEPTION_THROWN(probeStillImage(file("animated.png")),std::runtime_error);
        writeBytes("truncated.png",bytes.left(bytes.size()-20));QVERIFY_EXCEPTION_THROWN(probeStillImage(file("truncated.png")),std::runtime_error);
        auto huge=bytes;auto header=bytes.mid(16,13);qToBigEndian<quint32>(20000,reinterpret_cast<uchar*>(header.data()));huge.replace(8,25,chunk("IHDR",header));writeBytes("huge.png",huge);QVERIFY_EXCEPTION_THROWN(probeStillImage(file("huge.png")),std::runtime_error);
        QImage deep(4,4,QImage::Format_RGBA64);deep.fill(Qt::red);QVERIFY(deep.save(file("deep.png")));QVERIFY_EXCEPTION_THROWN(probeStillImage(file("deep.png")),std::runtime_error);
        QImage gray(8,8,QImage::Format_Grayscale8);gray.fill(128);QVERIFY(gray.save(file("gray.png")));QVERIFY_EXCEPTION_THROWN(probeStillImage(file("gray.png")),std::runtime_error);
        QImage p3(4,4,QImage::Format_RGB888);p3.fill(Qt::red);p3.setColorSpace(QColorSpace::DisplayP3);QVERIFY(p3.save(file("p3.png")));QVERIFY_EXCEPTION_THROWN(probeStillImage(file("p3.png")),std::runtime_error);
        auto jpg=readBytes("normal.jpg");writeBytes("bad.jpg",jpg.left(jpg.size()/2));QVERIFY_EXCEPTION_THROWN(probeStillImage(file("bad.jpg")),std::runtime_error);
        writeBytes("joined.jpg",jpg+jpg);QVERIFY_EXCEPTION_THROWN(probeStillImage(file("joined.jpg")),std::runtime_error);
        writeBytes("recoverable.jpg",jpg.left(jpg.size()-30)+QByteArray::fromHex("ffd9"));QVERIFY_EXCEPTION_THROWN(probeStillImage(file("recoverable.jpg")),std::runtime_error);
        auto damaged=bytes;damaged[damaged.size()/2]^=char(1);writeBytes("damaged.png",damaged);QVERIFY_EXCEPTION_THROWN(probeStillImage(file("damaged.png")),std::runtime_error);
    }
    void exifInteropColors() {
        QImage image(20,20,QImage::Format_RGB888);image.fill(Qt::red);QVERIFY(image.save(file("untagged.jpg"),"JPEG",100));
        // An otherwise valid JPEG carrying only an interoperability color hint
        // must not be mistaken for an image with no color declaration.
        const auto header=QByteArray::fromHex("45786966000049492a0008000000010069870400010000001a00000000000000010005a00400010000002c00000000000000010001000200040000005230330000000000");
        for(const auto index:{QByteArray("R03\0",4),QByteArray("R98\0",4)}){auto exif=header;exif.replace(60,4,index);QByteArray marker=QByteArray::fromHex("ffe10000");qToBigEndian<quint16>(quint16(exif.size()+2),reinterpret_cast<uchar*>(marker.data()+2));auto bytes=readBytes("untagged.jpg");bytes.insert(2,marker+exif);const auto name=QString::fromLatin1(index.left(3))+".jpg";writeBytes(name,bytes);if(index.startsWith("R03"))QVERIFY_EXCEPTION_THROWN(probeStillImage(file(name)),std::runtime_error);else QCOMPARE(probeStillImage(file(name)).image->colorSpace,QString("sRGB"));}
    }
    void fitAlphaAndSourceCapture() {
        const auto landscape=probeStillImage(file("landscape.png"));auto source=stillSourceGraph(landscape);const auto actual=picture(*source,0);QCOMPARE(actual.pixelColor(960,20),QColor(Qt::black));QVERIFY(actual.pixelColor(960,70).red()>100);
        const auto alpha=probeStillImage(file("alpha.png"));QVERIFY(alpha.image->hasAlpha);auto alphaSource=stillSourceGraph(alpha);const auto alphaFrame=picture(*alphaSource,0);QVERIFY(std::abs(alphaFrame.pixelColor(960,540).red()-128)<=2);QVERIFY(alphaFrame.pixelColor(960,540).blue()<3);
        auto lower=probeStillImage(file("blue.png"));Project layers=one(lower);layers.assets.push_back(alpha);const auto upper=layers.insert(alpha.id,{0},Track::Video,-1);auto graph=projectGraph(layers);auto composited=picture(*graph,30);
        const auto middle=composited.pixelColor(960,540);QVERIFY(composited.save(file("alpha-layer-reference.png")));qInfo().noquote()<<QString("alpha over blue: RGB(%1,%2,%3)").arg(middle.red()).arg(middle.green()).arg(middle.blue());QVERIFY2(std::abs(middle.red()-128)<=3,qPrintable(QString("Expected red 128 +/-3, got %1").arg(middle.red())));QVERIFY(std::abs(middle.blue()-127)<=3);QVERIFY(composited.pixelColor(100,540).blue()>250);QVERIFY(composited.pixelColor(450,540).blue()>250);
        layers.trim(upper,{30},{90});auto gapGraph=projectGraph(layers);for(int at:{0,29,90,149})QCOMPARE(picture(*gapGraph,at).pixelColor(960,540),QColor(Qt::blue));
        const auto third=layers.insert(alpha.id,{45},Track::Video,-1);layers.trim(third,{45},{60});auto three=projectGraph(layers);const auto triple=picture(*three,50);QVERIFY(triple.save(file("alpha-three-layers-reference.png")));const auto mixed=triple.pixelColor(960,540);qInfo().noquote()<<QString("two alpha layers over blue: RGB(%1,%2,%3)").arg(mixed.red()).arg(mixed.green()).arg(mixed.blue());QVERIFY(std::abs(mixed.red()-192)<=4&&std::abs(mixed.blue()-63)<=4);
        CaptureRequest request{{},alpha,{0},"源 · 静态图片"};const auto captured=captureImage(request);QCOMPARE(captured.size(),QSize(200,200));QCOMPARE(captured.colorSpace(),bt709ImageColorSpace());QVERIFY(std::abs(captured.pixelColor(100,100).red()-128)<=2);
    }
    void durationEffectsAndCache() {
        const auto a=probeStillImage(file("blue.png"));Project p=one(a);auto id=p.clips.front().id;p.range=Range{{15},{135}};p.effect(Track::Video,id,EffectKind::Zoom,1.,1.5);p.range.reset();auto before=projectGraph(p);
        std::vector<QImage> original;for(int at:{0,14,15,60,90,134,135,149})original.push_back(picture(*before,at));p.split(id,{60});auto after=projectGraph(p);int i=0;for(int at:{0,14,15,60,90,134,135,149})QCOMPARE(picture(*after,at),original[size_t(i++)]);
        auto stats=stillImageCacheStats();for(int at=0;at<150;at+=5)picture(*after,at);auto end=stillImageCacheStats();QCOMPARE(end.decodes,stats.decodes);QVERIFY(end.bytes<=stillImageCacheLimit);
        for(int frames:{1,60,150,240}){auto independent=one(a,frames);auto g=projectGraph(independent);QCOMPARE(g->root->get_playtime(),frames);QCOMPARE(picture(*g,0),picture(*g,frames-1));auto audio=pcm(*g,0);QVERIFY(std::all_of(audio.begin(),audio.end(),[](float x){return x==0;}));}
    }
    void asyncProbeAndCancellation() {
        Probe probe(file("landscape.png"));QSignalSpy ready(&probe,&Probe::ready),failed(&probe,&Probe::failed);probe.start();QVERIFY(ready.empty());QTRY_COMPARE_WITH_TIMEOUT(ready.size(),1,10000);QCOMPARE(failed.size(),0);QVERIFY(!probe.running());
        Probe cancelled(file("normal.jpg"));QSignalSpy cancelReady(&cancelled,&Probe::ready),cancelFailed(&cancelled,&Probe::failed);cancelled.start();cancelled.cancel();QTRY_COMPARE(cancelFailed.size(),1);QTest::qWait(30);QCOMPARE(cancelReady.size(),0);
        for(int n=0;n<8;++n){auto transient=std::make_unique<Probe>(file("oriented.jpg"));transient->start();transient.reset();}QTest::qWait(50);
    }
    void saveFixturesAndAudioPlacement() {
        const auto a=probeStillImage(file("landscape.png")),b=probeStillImage(file("blue.png")),alpha=probeStillImage(file("alpha.png"));
        auto images=one(a,60);images.assets.push_back(b);auto bId=images.insert(b.id,{60},Track::Video,-1);images.trim(bId,{60},{150});images.save(file("image-only.json"));
        auto single=one(a,1);single.save(file("single-frame.json"));
        const auto video=probeMedia(QDir::current().filePath(".deps/prototype/s1.mkv")),audio=probeMedia(QDir::current().filePath(".deps/prototype/s3.wav"));
        Project mixed=one(a,60);mixed.assets.insert(mixed.assets.end(),{video,b,alpha,audio});const auto v=mixed.insert(video.id,{60},Track::Video,-1);mixed.trim(v,{60},{120});const auto tail=mixed.insert(b.id,{120},Track::Video,-1);mixed.trim(tail,{120},{210});
        const auto overlay=mixed.insert(alpha.id,{75},Track::Video,-1);mixed.trim(overlay,{75},{105});const auto sound=mixed.insert(audio.id,{45},std::nullopt,audio.audioIndex());mixed.trim(sound,{45},{165});mixed.clip(sound).gain=.5;
        const auto first=mixed.clips.front().id;mixed.range=Range{{10},{50}};mixed.effect(Track::Video,first,EffectKind::Zoom,1.,1.2);mixed.range=Range{{145},{175}};mixed.effect(Track::Video,tail,EffectKind::Crop,.08,.08);mixed.range.reset();mixed.split(first,{30});mixed.validate();mixed.save(file("mixed.json"));
        auto graph=projectGraph(mixed);const auto zero=pcm(*graph,44);QVERIFY(std::all_of(zero.begin(),zero.end(),[](float x){return x==0;}));
        Project audioOnly;audioOnly.assets.push_back(audio);audioOnly.insert(audio.id,{0},Track::Original,audio.audioIndex());auto audioGraph=projectGraph(audioOnly);const auto actual=pcm(*graph,60),expected=pcm(*audioGraph,15);double peak=0,error=0;for(size_t n=0;n<actual.size();++n){peak=std::max(peak,std::abs(double(actual[n])));error=std::max(error,std::abs(double(actual[n]-.5*expected[n])));}QVERIFY(peak>.01);QVERIFY(error<.0001);
        for(const auto& name:{"image-only.json","single-frame.json","mixed.json"}){auto loaded=Project::load(file(name));loaded.validate();}
        for(int at:{0,29,30,59,60,74,75,104,105,119,120,144,145,174,175,209})QVERIFY(picture(*graph,at).save(file(QString("mixed-reference-%1.png").arg(at))));
    }
};
int main(int argc,char** argv){QApplication app(argc,argv);try{Runtime runtime;StillImageTests tests;return QTest::qExec(&tests,argc,argv);}catch(const std::exception& e){std::fprintf(stderr,"%s\n",e.what());return 1;}}
#include "StillImageTests.moc"
