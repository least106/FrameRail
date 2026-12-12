#include "engine/Graph.h"
#include "engine/Preview.h"
#include "media/Probe.h"
#include "ui/Editor.h"
#include <QtTest>
#include <QProcess>
#include <QFile>
#include <QJsonDocument>
#include <QTemporaryDir>
#include <algorithm>
#include <array>
#include <cmath>
#include <cstdio>
using namespace cut;
namespace {
Asset probe(const QString& path)
{
    QProcess p;p.start(mediaTool("ffprobe"),{"-v","error","-show_streams","-show_format","-of","json",path});
    require(p.waitForFinished(15000)&&p.exitCode()==0,"Probe failed: "+QString::fromUtf8(p.readAllStandardError()));
    return parseProbe(p.readAllStandardOutput(),path);
}
std::unique_ptr<Graph> previous(const Asset& a,int audio,bool half=true)
{
    Project p;p.assets.push_back(a);p.insert(a.id,{0},a.videoIndex()>=0?Track::Video:Track::Original,audio);
    return projectGraph(p,half);
}
struct Sample {QImage image;std::vector<float> pcm;};
Sample sample(Graph& g,int at,bool sound=true)
{
    require(g.root->seek(at)==0,"seek failed");auto f=std::unique_ptr<Mlt::Frame>(g.root->get_frame());
    require(f&&f->is_valid()&&f->get_position()==at,"wrong frame position");Sample result;
    if(sound){
        auto fmt=mlt_audio_f32le;int rate=48000,channels=2,n=1600;
        const auto* data=static_cast<float*>(f->get_audio(fmt,rate,channels,n));
        require(data&&fmt==mlt_audio_f32le&&rate==48000&&channels==2&&n==1600,"wrong PCM format");
        result.pcm.assign(data,data+2*n);
    }
    auto fmt=mlt_image_rgb;int w=g.profile.width(),h=g.profile.height();
    const auto* data=f->get_image(fmt,w,h);require(data&&fmt==mlt_image_rgb&&w==g.profile.width()&&h==g.profile.height(),"wrong RGB");
    result.image=QImage(data,w,h,w*3,QImage::Format_RGB888).copy();return result;
}
double pcmError(const std::vector<float>& a,const std::vector<float>& b)
{
    require(a.size()==b.size()&&!a.empty(),"PCM size differs");double error=0;
    for(size_t i=0;i<a.size();++i){require(std::isfinite(a[i])&&std::isfinite(b[i]),"non-finite PCM");error=std::max(error,std::abs(double(a[i]-b[i])));}
    return error;
}
PreviewFrame waitFrame(Preview& p,int at)
{
    QElapsedTimer timer;timer.start();
    while(timer.elapsed()<15000){const auto f=p.latest();require(f.error.isEmpty(),f.error);
        if(f.position==at&&!f.image.isNull())return f;
        QCoreApplication::processEvents();QThread::msleep(1);
    }
    throw std::runtime_error("preview timeout");
}
QString fixture(const QString& name){return QDir::current().filePath(".deps/prototype/"+name);}
QString realSource()
{
    QFile file(".deps/decode-config.json");require(file.open(QIODevice::ReadOnly),"No real-source configuration");
    return QJsonDocument::fromJson(file.readAll()).object()["source"].toString();
}
}
class SourcePreviewTests final:public QObject {
    Q_OBJECT
private slots:
    void streamsAndSeeks_data(){
        QTest::addColumn<QString>("path");QTest::addColumn<int>("audio");QTest::addColumn<bool>("half");
        QTest::newRow("av")<<fixture("s1.mkv")<<1<<true;
        QTest::newRow("audio-only")<<fixture("s3.wav")<<0<<true;
        QTest::newRow("video-only")<<fixture("silent-video.mkv")<<-1<<true;
        QTest::newRow("disabled-audio")<<fixture("s1.mkv")<<-1<<true;
        QTest::newRow("multi-first")<<fixture("多音流 44k.mkv")<<1<<true;
        QTest::newRow("multi-second-44k")<<fixture("多音流 44k.mkv")<<2<<true;
        QTest::newRow("full-size")<<fixture("s1.mkv")<<1<<false;
        QTest::newRow("real-h264")<<realSource()<<1<<true;
    }
    void streamsAndSeeks(){
        QFETCH(QString,path);QFETCH(int,audio);QFETCH(bool,half);
        const auto a=probe(path);auto old=previous(a,audio,half),current=sourcePreviewGraph(a,audio,half);
        QCOMPARE(current->root->get_playtime(),old->root->get_playtime());
        const int length=current->root->get_playtime();
        constexpr std::array<int,24> points{1,137,29,251,61,419,89,563,151,719,211,887,17,827,97,673,181,521,239,367,307,193,47,1};
        double largest=0;
        // Both planes from the same frame: catches demux seeking interference.
        for(int point:points){
            const int at=point%length;const auto x=sample(*old,at),y=sample(*current,at);
            if(y.image!=x.image){
                const auto folder=QDir::current().filePath(".deps/source-preview-failures/"+qEnvironmentVariable("FRAMERAI_TEST_JOB_ID"));
                QDir().mkpath(folder);const auto tag=QString::fromLatin1(QTest::currentDataTag());
                x.image.save(folder+"/"+tag+"-reference.png");y.image.save(folder+"/"+tag+"-candidate.png");
                qInfo("RGB differs at frame %d: reference %dx%d, candidate %dx%d",at,x.image.width(),x.image.height(),y.image.width(),y.image.height());
            }
            QCOMPARE(y.image,x.image);largest=std::max(largest,pcmError(x.pcm,y.pcm));
        }
        for(int at:{0,length-1}){const auto x=sample(*old,at),y=sample(*current,at);QCOMPARE(y.image,x.image);largest=std::max(largest,pcmError(x.pcm,y.pcm));}
        QVERIFY2(largest<.0001,qPrintable(QString("PCM error %1").arg(largest,0,'g',12)));
        qInfo("Exact RGB at 26 non-monotonic positions; max in-place PCM error %.9f",largest);
        old=previous(a,audio,half);current=sourcePreviewGraph(a,audio,half);
        for(int at=0;at<std::min(60,length);++at){
            const auto x=sample(*old,at),y=sample(*current,at);QCOMPARE(y.image,x.image);QVERIFY(pcmError(x.pcm,y.pcm)<.0001);
        }
    }
    void deliveredAudioAndCancellation(){
        auto a=probe(fixture("多音流 44k.mkv"));Preview preview(true);
        for(int stream:{1,2,-1,2}){
            auto reference=previous(a,stream);std::vector<std::vector<float>> pcm;
            const int length=reference->root->get_playtime();
            for(int i=0;i<std::min(100,length);++i)pcm.push_back(sample(*reference,i).pcm);
            preview.setGraph([a,stream]{return sourcePreviewGraph(a,stream,true);},0,false);waitFrame(preview,0);
            for(int at:{17,std::min(71,length-2),39}){
                preview.transport(at,true);auto f=waitFrame(preview,at);
                preview.transport(at,false);waitFrame(preview,at);
                const auto error=pcmError(f.audio,pcm[at]);
                qInfo("SDL stream %d frame %d max in-place error %.9f",stream,at,error);
                if(error>=.001){
                    Preview original(true);original.setGraph([a,stream]{return previous(a,stream);},0,false);waitFrame(original,0);
                    original.transport(at,true);const auto before=waitFrame(original,at);original.shutdown();
                    qInfo("Same initial seek: original SDL vs linear %.9f; candidate vs original SDL %.9f",
                        pcmError(before.audio,pcm[at]),pcmError(before.audio,f.audio));
                    const auto folder=QDir::current().filePath(".deps/source-preview-failures/"+qEnvironmentVariable("FRAMERAI_TEST_JOB_ID"));
                    QDir().mkpath(folder);
                    const auto write=[&](const QString& name,const std::vector<float>& data){QFile file(folder+"/"+name+".f32");require(file.open(QIODevice::WriteOnly),"Cannot retain PCM");file.write(reinterpret_cast<const char*>(data.data()),qint64(data.size()*sizeof(float)));};
                    write("linear",pcm[at]);write("original-sdl",before.audio);write("candidate-sdl",f.audio);
                }
                QVERIFY(error<.001);
            }
        }
    }
    void cancellationDisabledAudioAndClose(){
        const auto a=probe(fixture("s1.mkv"));Preview preview(true);
        preview.setGraph([a]{return sourcePreviewGraph(a,-1,true);},17,true);
        const auto muted=waitFrame(preview,17);QVERIFY(!muted.audio.empty());
        QVERIFY(std::all_of(muted.audio.begin(),muted.audio.end(),[](float x){return x==0;}));
        const auto b=probe(fixture("s2.mkv"));
        for(int i=0;i<30;++i)preview.setGraph([a]{return sourcePreviewGraph(a,1,true);},i,false);
        preview.setGraph([b]{return sourcePreviewGraph(b,b.audioIndex(),true);},29,false);
        auto ref=previous(b,b.audioIndex());QCOMPARE(waitFrame(preview,29).image,sample(*ref,29).image);
        preview.transport(30,true);const auto played=waitFrame(preview,30);
        QVERIFY(pcmError(played.audio,sample(*ref,30).pcm)<.001);preview.shutdown();
        QTRY_VERIFY_WITH_TIMEOUT(preview.finished(),15000);
    }
    void decoderNamesIdentifyTheSameCodec(){
        // Three solid-red AV1 frames, sufficient to probe and decode without an encoder.
        const auto ivf=QByteArray::fromBase64(
            "REtJRgAAIABBVjAxQABAAB4AAAABAAAAAwAAAAAAAAAnAAAAAAAAAAAAAAASAAoNAAAAAq//m18y"
            "BAQCCDIUEADIAAACgAAACgV58GfED/CA1GAnAAAAAQAAAAAAAAASAAoNAAAAAq//m18yBAQCCDIU"
            "EADIAAACgAAACgV58GfED/CA1GAnAAAAAgAAAAAAAAASAAoNAAAAAq//m18yBAQCCDIUEADIAAAC"
            "gAAACgV58GfED/CA1GA=");
        QTemporaryDir directory;
        QVERIFY(directory.isValid());
        QFile file(directory.filePath("red.ivf"));
        QVERIFY(file.open(QIODevice::WriteOnly));
        QCOMPARE(file.write(ivf),qint64(ivf.size()));
        file.close();

        auto asset=probe(file.fileName());
        QCOMPARE(asset.streams.front().codec,QStringLiteral("av1"));
        std::unique_ptr<Graph> graph;
        QVERIFY_THROWS_NO_EXCEPTION(graph=sourcePreviewGraph(asset,-1,true));
        const auto image=sample(*graph,0,false).image;
        auto reference=previous(asset,-1);
        QCOMPARE(image,sample(*reference,0,false).image);
        QVERIFY(image.pixelColor(image.width()/2,image.height()/2).red()>200);

        asset.streams.front().codec=QStringLiteral("h264");
        QVERIFY_EXCEPTION_THROWN(sourcePreviewGraph(asset,-1,true),std::runtime_error);
    }
    void changedMissingAndCorrupt(){
        QTemporaryDir dir;QVERIFY(dir.isValid());const auto path=dir.filePath("当前素材.mkv");
        QVERIFY(QFile::copy(fixture("s1.mkv"),path));auto a=probe(path);
        {auto g=sourcePreviewGraph(a,1,true);QVERIFY(sample(*g,0).image.pixelColor(30,30).red()>200);}
        QVERIFY(QFile::remove(path));QVERIFY_EXCEPTION_THROWN(sourcePreviewGraph(a,1,true),std::runtime_error);
        {QFile f(path);QVERIFY(f.open(QIODevice::WriteOnly));f.write("corrupt media");}
        QVERIFY_EXCEPTION_THROWN(sourcePreviewGraph(a,1,true),std::runtime_error);
        QVERIFY(QFile::remove(path));QVERIFY(QFile::copy(fixture("s2.mkv"),path));
        // Same path/metadata never identifies cached pixels; every graph opens again.
        const auto replacement=probe(path);
        {auto g=sourcePreviewGraph(replacement,1,true);QVERIFY(sample(*g,0).image.pixelColor(30,30).blue()>200);}
        QVERIFY(QFile::remove(path));QVERIFY(QFile::copy(fixture("silent-video.mkv"),path));
        QVERIFY_EXCEPTION_THROWN(sourcePreviewGraph(a,1,true),std::runtime_error);
        a=probe(path);{auto g=sourcePreviewGraph(a,-1,true);QVERIFY(!sample(*g,0).image.isNull());}
        QVERIFY_EXCEPTION_THROWN(sourcePreviewGraph(a,999,true),std::runtime_error);
    }
    void samePathRelocationInEditor(){
        QTemporaryDir dir;const auto path=dir.filePath("source.mkv");
        QVERIFY(QFile::copy(fixture("s1.mkv"),path));Editor e;e.show();e.importFiles({path});
        auto* surface=e.findChild<VideoSurface*>();QTRY_VERIFY_WITH_TIMEOUT(!e.importing()&&!surface->updating(),15000);
        QCOMPARE(e.project().assets.size(),size_t(1));const auto id=e.project().assets.front().id;
        QVERIFY(surface->frameImage().pixelColor(30,30).red()>200);
        // Switch away to release the old file before replacing it on Windows.
        e.findChild<QPushButton*>("programMonitor")->click();QTest::qWait(100);
        QVERIFY(QFile::remove(path));QVERIFY(QFile::copy(fixture("s2.mkv"),path));
        e.findChild<QPushButton*>("sourceMonitor")->click();
        e.relocateAsset(id,path);QTRY_VERIFY_WITH_TIMEOUT(!surface->updating()&&surface->frameImage().pixelColor(30,30).blue()>200,15000);
        QCOMPARE(e.project().assets.front().path,QFileInfo(path).absoluteFilePath());
        const auto version=e.previewRequestVersion();
        // A superseded relocation must not replace the latest source.
        e.relocateAsset(id,fixture("s1.mkv"));e.relocateAsset(id,fixture("s2.mkv"));
        QTRY_COMPARE_WITH_TIMEOUT(e.project().assets.front().path,fixture("s2.mkv"),15000);
        QTRY_VERIFY_WITH_TIMEOUT(e.previewRequestVersion()>version&&!surface->updating(),15000);
        QVERIFY(surface->frameImage().pixelColor(30,30).blue()>200);
    }
};
int main(int argc,char** argv){
    QApplication app(argc,argv);
    try{Runtime runtime;SourcePreviewTests tests;return QTest::qExec(&tests,argc,argv);}
    catch(const std::exception& e){std::fprintf(stderr,"Source preview test error: %s\n",e.what());return 1;}
}
#include "SourcePreviewTests.moc"
