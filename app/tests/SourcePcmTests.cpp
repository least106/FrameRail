#include "engine/Graph.h"
#include "engine/Preview.h"
#include "engine/Export.h"
#include "media/Probe.h"
#include <QtTest>
#include <QProcess>
#include <QFile>
#include <QDataStream>
#include <QJsonDocument>
#include <QJsonArray>
#include <cmath>
#include <cstring>
#include <algorithm>
using namespace cut;
namespace {
QByteArray run(const QStringList& args,const QString& executable={}) {
    QProcess p;p.start(executable.isEmpty()?mediaTool("ffmpeg"):executable,QStringList{"-v","error","-nostdin"}+args);
    const bool ok=p.waitForFinished(60000)&&p.exitStatus()==QProcess::NormalExit&&p.exitCode()==0;
    require(ok,"FFmpeg reference failed: "+QString::fromUtf8(p.readAllStandardError()));return p.readAllStandardOutput();
}
Asset probe(const QString& path) {
    QProcess p;p.start(mediaTool("ffprobe"),{"-v","error","-show_streams","-show_format","-of","json",path});
    require(p.waitForFinished(15000)&&p.exitCode()==0,"Cannot probe PCM fixture");return parseProbe(p.readAllStandardOutput(),path);
}
int mp3Priming(const QString &path) {
    QProcess probe;
    probe.start(mediaTool("ffprobe"), {"-v", "error", "-select_streams", "a:0", "-show_packets",
                                       "-read_intervals", "%+#1", "-of", "json", path});
    require(probe.waitForFinished(15000) && probe.exitCode() == 0, "Cannot inspect MP3 priming");
    const auto packets = QJsonDocument::fromJson(probe.readAllStandardOutput()).object()["packets"].toArray();
    require(packets.size() == 1, "Missing first MP3 packet");
    for (const auto &data : packets.first().toObject()["side_data_list"].toArray()) {
        const auto side = data.toObject();
        if (side.contains("skip_samples"))
            return side["skip_samples"].toInt();
    }
    return 0;
}
std::unique_ptr<Graph> graph(const Asset& a,int stream,bool single) {
    if(single)return sourcePreviewGraph(a,stream,true);
    Project p;p.assets.push_back(a);p.insert(a.id,{0},a.videoIndex()<0?Track::Original:Track::Video,stream);return sourceTimelinePreviewGraph(p,true);
}
std::vector<float> audio(Mlt::Frame& frame,int targetRate=48000) {
    auto format=mlt_audio_f32le;int rate=targetRate,channels=2,n=targetRate/30;
    const auto* p=static_cast<float*>(frame.get_audio(format,rate,channels,n));
    require(p&&format==mlt_audio_f32le&&rate==targetRate&&channels==2&&n==targetRate/30,"Unexpected delivered PCM");
    return {p,p+n*channels};
}
std::vector<float> direct(Graph& g,int at,bool imageFirst=false,int rate=48000) {
    g.root->seek(at);auto f=std::unique_ptr<Mlt::Frame>(g.root->get_frame());
    require(f&&f->is_valid()&&f->get_position()==at,"Wrong direct frame");
    if(imageFirst){auto fmt=mlt_image_rgb;int w=960,h=540;require(f->get_image(fmt,w,h)!=nullptr,"Missing image");}
    return audio(*f,rate);
}
PreviewFrame wait(Preview& p,int at) {
    QElapsedTimer timer;timer.start();const auto version=p.requestVersion();
    while(timer.elapsed()<15000){auto f=p.latest();require(f.error.isEmpty(),f.error);
        if(f.version==version&&f.position==at&&!f.image.isNull())return f;
        QCoreApplication::processEvents();QThread::msleep(1);
    }throw std::runtime_error("PCM presentation timeout");
}
void wave(const QString& path,int rate) {
    QFile f(path);require(f.open(QIODevice::WriteOnly),"Cannot write signal");QDataStream d(&f);d.setByteOrder(QDataStream::LittleEndian);
    const quint32 bytes=rate*4*4;d.writeRawData("RIFF",4);d<<quint32(36+bytes);d.writeRawData("WAVEfmt ",8);
    d<<quint32(16)<<quint16(1)<<quint16(2)<<quint32(rate)<<quint32(rate*4)<<quint16(4)<<quint16(16);d.writeRawData("data",4);d<<bytes;
    for(int i=0;i<rate*4;++i)for(int c=0;c<2;++c){
        const double t=double(i)/rate,pi=3.14159265358979323846;
        const double chirp=.13*std::sin(2*pi*((173+91*c)*t+(53+37*c)*t*t))
            +.09*std::sin(2*pi*((619-113*c)*t+11*t*t*t));
        double pulse=0;for(double x:{.143,.571,1.319,2.417,3.713}){const auto v=(t-x-c*.003)/.00035;pulse+=.19*std::exp(-v*v);}
        d<<qint16(std::lround((chirp+pulse)*32767));
    }
}
}
class SourcePcmTests final:public QObject {
    Q_OBJECT
    QString folder_;
    QJsonArray rows_;
    QMap<QString,std::vector<float>> refs_;
    std::vector<float> headReference(const QString &path, int stream, int rate, const QString &name) {
        const auto bytes = run({"-i", path, "-map", QString("0:%1").arg(stream), "-t", "4",
                                "-ar", QString::number(rate), "-ac", "2", "-f", "f32le", "pipe:1"});
        require(bytes.size() == qsizetype(4 * rate * 2 * sizeof(float)), "Incomplete head-seek reference");
        QFile out(folder_ + "/" + name + "-reference.f32");
        require(out.open(QIODevice::WriteOnly) && out.write(bytes) == bytes.size(), "Cannot save head-seek reference");
        std::vector<float> ref(bytes.size() / sizeof(float));
        std::memcpy(ref.data(), bytes.constData(), bytes.size());
        return ref;
    }
    void record(const QString& name,const QString& stage,int at,const std::vector<float>& actual,
                const std::vector<float>& ref,double limit,bool& passed,int rate=48000) {
        const int size=rate/30*2;
        require(actual.size()==size_t(size)&&ref.size()>=size_t((at+1)*size),"Missing PCM reference");
        const int base=at*size;double maximum=0,sum=0;int bestLag=0;double best=1e10;
        for(size_t i=0;i<actual.size();++i){require(std::isfinite(actual[i]),"Non-finite PCM");const double e=actual[i]-ref[base+i];maximum=std::max(maximum,std::abs(e));sum+=e*e;}
        for(int lag=-96;lag<=96;++lag){if(base+lag*2<0||size_t(base+lag*2)+actual.size()>ref.size())continue;
            double error=0;for(size_t i=0;i<actual.size();++i){const double e=actual[i]-ref[base+lag*2+i];error+=e*e;}
            if(error<best||(error==best&&std::abs(lag)<std::abs(bestLag))){best=error;bestLag=lag;}
        }
        const bool ok=maximum<limit&&bestLag==0;passed&=ok;
        rows_.append(QJsonObject{{"case",name},{"stage",stage},{"frame",at},{"rate",rate},{"maxError",maximum},{"rmse",std::sqrt(sum/actual.size())},
            {"bestLagSamples",bestLag},{"bestLagRmse",std::sqrt(best/actual.size())},{"limit",limit},{"passed",ok}});
        QFile raw(folder_+"/"+QString("%1-").arg(rows_.size(),4,10,QChar('0'))+name+"-"+stage+"-"+QString::number(at)+".f32");require(raw.open(QIODevice::WriteOnly),"Cannot save PCM");
        raw.write(reinterpret_cast<const char*>(actual.data()),actual.size()*sizeof(float));
        QFile report(folder_+"/measurements.json");require(report.open(QIODevice::WriteOnly),"Cannot save PCM report");
        report.write(QJsonDocument(rows_).toJson());
        qInfo("%s %s frame %d max %.9f best lag %d",qPrintable(name),qPrintable(stage),at,maximum,bestLag);
    }
private slots:
    void initTestCase() {
        folder_=QDir::current().filePath(".deps/pcm-start/"+qEnvironmentVariable("FRAMERAI_TEST_JOB_ID"));require(QDir().mkpath(folder_),"Cannot make PCM directory");
        wave(folder_+"/pcm48.wav",48000);wave(folder_+"/pcm44.wav",44100);
        const auto mp3Encoder=qEnvironmentVariable("LOCALCUT_MP3_ENCODER");
        require(!mp3Encoder.isEmpty(),"Missing test-only MP3 fixture encoder");
        run({"-i",folder_+"/pcm48.wav","-c:a","libmp3lame","-b:a","192k",folder_+"/mp3.mp3"},mp3Encoder);
        run({"-i",folder_+"/pcm44.wav","-c:a","libmp3lame","-q:a","3",folder_+"/vbr44.mp3"},mp3Encoder);
        // MPEG-2 Layer III uses 576-sample frames. Gapless priming spans packets.
        run({"-i",folder_+"/pcm48.wav","-ar","24000","-c:a","libmp3lame","-q:a","3",folder_+"/mpeg2.mp3"},mp3Encoder);
        run({"-i",folder_+"/pcm48.wav","-c:a","libmp3lame","-b:a","192k","-write_xing","0",
             folder_+"/untagged.mp3"},mp3Encoder);
        QVERIFY(mp3Priming(folder_+"/mp3.mp3") > 0);
        QVERIFY(mp3Priming(folder_+"/vbr44.mp3") > 0);
        QVERIFY(mp3Priming(folder_+"/mpeg2.mp3") > 576);
        QCOMPARE(mp3Priming(folder_+"/untagged.mp3"), 0);
        run({"-f","lavfi","-i","testsrc2=size=320x180:rate=30:duration=4","-i",folder_+"/pcm48.wav","-i",folder_+"/pcm44.wav",
             "-map","0:v","-map","1:a","-map","2:a","-c:v","libx264","-preset","ultrafast","-g","30","-c:a","pcm_s16le",folder_+"/both.mkv"});
        run({"-i",folder_+"/both.mkv","-map","0","-c:v","copy","-c:a","aac","-b:a","320k",folder_+"/aac.mp4"});
        run({"-i",folder_+"/pcm44.wav","-af","atrim=end_sample=48510,asetnsamples=n=997:p=0","-c:a","pcm_s16le",folder_+"/packets-a.mkv"});
        run({"-i",folder_+"/pcm44.wav","-af","atrim=start_sample=48510,asetpts=PTS-STARTPTS,asetnsamples=n=1531:p=0","-c:a","pcm_s16le",folder_+"/packets-b.mkv"});
        QFile list(folder_+"/packets.txt");require(list.open(QIODevice::WriteOnly),"Cannot write packet fixture list");
        list.write("file 'packets-a.mkv'\nfile 'packets-b.mkv'\n");list.close();
        run({"-f","concat","-safe","0","-i",folder_+"/packets.txt","-c","copy",folder_+"/variable-audio.mkv"});
        // Container audio duration is rounded to milliseconds. A four-second
        // video stream keeps the project duration exact while audio packets
        // retain their independently varying sizes and timestamp precision.
        run({"-f","lavfi","-i","testsrc2=size=320x180:rate=30:duration=4","-i",folder_+"/variable-audio.mkv",
             "-map","1:a","-map","0:v","-c:a","copy","-c:v","libx264","-preset","ultrafast",folder_+"/variable.mkv"});
    }
    void mp3ReturnsAudio_data() {
        QTest::addColumn<bool>("single");
        QTest::newRow("original")<<false;QTest::newRow("single")<<true;
    }
    void mp3ReturnsAudio() {
        QFETCH(bool,single);
        const auto asset=probe(folder_+"/mp3.mp3");
        const QString name=single?"audible-single":"audible-original";bool passed=true;
        auto audible=[&](int at,const std::vector<float>& pcm,const QString& stage){
            float peak=0;for(float value:pcm){require(std::isfinite(value),"Non-finite MP3 PCM");peak=std::max(peak,std::abs(value));}
            QFile raw(folder_+"/"+name+"-"+stage+"-"+QString::number(at)+".f32");
            require(raw.open(QIODevice::WriteOnly),"Cannot save MP3 regression PCM");
            raw.write(reinterpret_cast<const char*>(pcm.data()),pcm.size()*sizeof(float));
            qInfo("%s %s frame %d peak %.9f",qPrintable(name),qPrintable(stage),at,double(peak));
            return peak>.01f; // This non-silent fixture must not become a paused/all-zero frame.
        };
        for(int at:{0,1,2,7,8}){
            auto fresh=graph(asset,0,single);passed&=audible(at,direct(*fresh,at),"fresh");
        }
        auto repeated=graph(asset,0,single);
        for(int at:{17,0,1,7,8,30,2})passed&=audible(at,direct(*repeated,at),"seek");
        Preview preview(true);preview.setGraph([=]{return graph(asset,0,single);},17,false);wait(preview,17);
        for(int at:{17,0,1,7,8,30,2}){
            preview.transport(at,true);const auto frame=wait(preview,at);
            preview.transport(at,false);wait(preview,at);
            passed&=audible(at,frame.audio,"sdl");
        }
        preview.shutdown();QTRY_VERIFY_WITH_TIMEOUT(preview.finished(),15000);
        QVERIFY2(passed,"Non-silent MP3 fixture became silent; all seek PCM retained");
    }
    void headSeek_data() {
        QTest::addColumn<QString>("path");QTest::addColumn<int>("stream");QTest::addColumn<bool>("single");
        for (bool single : {false, true}) {
            const QString suffix = single ? "-single" : "-old";
            for (const QString &name : {QStringLiteral("mp3"), QStringLiteral("vbr44"),
                                        QStringLiteral("mpeg2"), QStringLiteral("untagged")})
                QTest::newRow(qPrintable(name + suffix)) << folder_ + "/" + name + ".mp3" << 0 << single;
            QTest::newRow(qPrintable("aac" + suffix)) << folder_ + "/aac.mp4" << 1 << single;
        }
    }
    void headSeek() {
        QFETCH(QString,path);QFETCH(int,stream);QFETCH(bool,single);
        const QString name=QString("head-")+QString::fromLatin1(QTest::currentDataTag());
        const auto ref = headReference(path, stream, 48000, name);
        const auto asset=probe(path);bool passed=true;
        const int nativeRate = asset.stream(stream).sampleRate;
        if (nativeRate != 48000) {
            const auto native = headReference(path, stream, nativeRate, name + "-native");
            auto nativeGraph = graph(asset, stream, single);
            for (int at : {1, 8, 113, 119, 0, 2})
                record(name, "native-seek", at, direct(*nativeGraph, at, false, nativeRate),
                       native, .0001, passed, nativeRate);
        }
        // Fresh near-start requests must work even before any audio cache exists.
        for(int at:{0,1,2,7,8,113}) {
            auto fresh=graph(asset,stream,single);
            record(name,"fresh-head",at,direct(*fresh,at),ref,.0001,passed);
        }
        auto repeated=graph(asset,stream,single);
        for(int at:{17,0,1,7,8,30,2,119,1})
            record(name,"return-head",at,direct(*repeated,at),ref,.0001,passed);
        // Exercise the actual preview callback with the same seek sequence.
        Preview preview(true);preview.setGraph([=]{return graph(asset,stream,single);},17,false);wait(preview,17);
        for(int at:{17,0,1,7,8,30,2,119,1}) {
            preview.transport(at,true);const auto frame=wait(preview,at);
            preview.transport(at,false);wait(preview,at);
            record(name,"sdl-head",at,frame.audio,ref,.001,passed);
        }
        preview.shutdown();QTRY_VERIFY_WITH_TIMEOUT(preview.finished(),15000);
        QVERIFY2(passed,qPrintable("Head-seek PCM/lag mismatch; retained at "+folder_));
    }
    void trimmedProgram_data() {
        QTest::addColumn<QString>("filename");
        QTest::newRow("variable44") << QStringLiteral("variable.mkv");
        QTest::newRow("mp3") << QStringLiteral("mp3.mp3");
    }
    void trimmedProgram() {
        QFETCH(QString,filename);
        const QString name = "trimmed-program-" + QString::fromLatin1(QTest::currentDataTag());
        const auto asset=probe(folder_+"/"+filename);Project project;project.assets.push_back(asset);
        for(const auto [start,source,length]:std::vector<std::tuple<int,int,int>>{{0,17,20},{25,71,15},{40,113,7}}){
            Clip c;c.asset=asset.id;c.track=Track::Original;c.stream=0;c.start={start};c.sourceIn=frameTime({source});c.duration={length};project.clips.push_back(c);
        }
        const auto bytes=run({"-i",asset.path,"-ar","48000","-ac","2","-f","f32le","pipe:1"});
        std::vector<float> source(bytes.size()/sizeof(float));std::memcpy(source.data(),bytes.data(),bytes.size());
        require(source.size() >= 120u * 3200u, "Short reference for the last trimmed clip");
        std::vector<float> expected(47*3200,0);
        for(const auto& c:project.clips)std::copy_n(source.begin()+floorFrame(c.sourceIn).value*3200,c.duration.value*3200,expected.begin()+c.start.value*3200);
        bool passed=true;auto program=projectPreviewGraph(project,true);
        for(int at=0;at<47;++at)record(name,"linear",at,direct(*program,at),expected,.0001,passed);
        for(int at:{40,0,25,19,46,20})record(name,"seek",at,direct(*program,at),expected,.0001,passed);
        // Export through the production render worker and decode independently.
        const auto target=folder_+"/"+name+".mp4";Export task;QString error;bool done=false;
        connect(&task,&Export::done,this,[&](const QString&,const QString& failure){error=failure;done=true;});
        task.start(project,target,{{0},{47}},"libx264",std::nullopt,std::nullopt,std::nullopt,ExportContainer::Mp4);
        QTRY_VERIFY_WITH_TIMEOUT(done,120000);QVERIFY2(error.isEmpty(),qPrintable(error));
        const auto encoded=run({"-i",target,"-map","0:a:0","-ar","48000","-ac","2","-f","f32le","pipe:1"});
        require(encoded.size()>=qsizetype(expected.size()*sizeof(float)),"Short program export");
        std::vector<float> actual(encoded.size()/sizeof(float));std::memcpy(actual.data(),encoded.data(),encoded.size());
        // Lossy AAC has a separate existing 12% normalized RMSE gate; still no
        // sample shifting. Silence checks exclude the codec's boundary support.
        for(int at:{0,1,18,25,26,39,40,45,46}){
            double power=0,errorPower=0,best=1e10;int bestLag=0;
            const int begin=at*3200;
            for(int i=0;i<3200;++i){power+=expected[begin+i]*expected[begin+i];const double e=actual[begin+i]-expected[begin+i];errorPower+=e*e;}
            for(int lag=-96;lag<=96;++lag){if(begin+lag*2<0||begin+lag*2+3200>int(expected.size()))continue;
                double sum=0;for(int i=0;i<3200;++i){const double e=actual[begin+i]-expected[begin+lag*2+i];sum+=e*e;}if(sum<best){best=sum;bestLag=lag;}}
            qInfo("export frame %d normalized %.9f lag %d",at,std::sqrt(errorPower/power),bestLag);
            passed&=std::sqrt(errorPower/power)<.12&&bestLag==0;
        }
        double silence=0;for(int i=22*3200;i<23*3200;++i)silence=std::max(silence,std::abs(double(actual[i])));
        QVERIFY(silence<.00001);QVERIFY(passed);
    }
    void absolutePcm_data() {
        QTest::addColumn<QString>("path");QTest::addColumn<int>("stream");QTest::addColumn<bool>("single");
        QFile cfg(".deps/decode-config.json");require(cfg.open(QIODevice::ReadOnly),"Missing source config");
        const auto real=QJsonDocument::fromJson(cfg.readAll()).object()["source"].toString();
        for(bool single:{false,true})for(const auto& item:std::vector<std::tuple<QString,QString,int>>{
            {"wav48",folder_+"/pcm48.wav",0},{"wav44",folder_+"/pcm44.wav",0},{"mkv48",folder_+"/both.mkv",1},
            {"mkv44",folder_+"/both.mkv",2},{"variable44",folder_+"/variable.mkv",0},{"aac48",folder_+"/aac.mp4",1},{"aac44",folder_+"/aac.mp4",2},{"real",real,1}}){
            const auto& [name,path,stream]=item;
            QTest::newRow(qPrintable(name+(single?"-single":"-old")))<<path<<stream<<single;
        }
    }
    void absolutePcm() {
        QFETCH(QString,path);QFETCH(int,stream);QFETCH(bool,single);
        const QString name=QString::fromLatin1(QTest::currentDataTag()),key=path+":"+QString::number(stream);
        if(!refs_.contains(key)){
            const auto bytes=run({"-i",path,"-map",QString("0:%1").arg(stream),"-t","4","-ar","48000","-ac","2","-f","f32le","pipe:1"});
            require(bytes.size()>=120*3200*qsizetype(sizeof(float)),"Short independent reference");
            std::vector<float> ref(bytes.size()/sizeof(float));std::memcpy(ref.data(),bytes.constData(),bytes.size());refs_[key]=ref;
            QFile out(folder_+"/"+name+"-reference.f32");require(out.open(QIODevice::WriteOnly),"Cannot save reference");out.write(bytes);
        }
        const auto a=probe(path);const auto& ref=refs_[key];bool passed=true;
        auto linear=graph(a,stream,single);std::vector<float> linearPcm;
        for(int at=0;at<120;++at){const auto pcm=direct(*linear,at);linearPcm.insert(linearPcm.end(),pcm.begin(),pcm.end());}
        for(int at=0;at<120;++at)if(a.stream(stream).sampleRate==44100||at==17)
            record(name,"linear",at,std::vector<float>(linearPcm.begin()+at*3200,linearPcm.begin()+(at+1)*3200),ref,.0001,passed);
        {auto fresh=graph(a,stream,single);record(name,"fresh-direct",17,direct(*fresh,17),ref,.0001,passed);}
        {auto fresh=graph(a,stream,single);record(name,"image-first",17,direct(*fresh,17,true),ref,.0001,passed);}
        {
            Preview first(true);first.setGraph([=]{return graph(a,stream,single);},0,false);wait(first,0);
            first.transport(17,true);record(name,"sdl-first-nonzero",17,wait(first,17).audio,ref,.001,passed);
            first.shutdown();QTRY_VERIFY_WITH_TIMEOUT(first.finished(),15000);
        }
        if(a.stream(stream).sampleRate==44100){
            const auto raw=run({"-i",path,"-map",QString("0:%1").arg(stream),"-t","4","-ar","44100","-ac","2","-f","f32le","pipe:1"});
            std::vector<float> native(raw.size()/sizeof(float));std::memcpy(native.data(),raw.constData(),raw.size());
            auto linearNative=graph(a,stream,single);std::vector<float> last;
            for(int i=0;i<=17;++i)last=direct(*linearNative,i,false,44100);
            record(name,"native-linear",17,last,native,.0001,passed,44100);
            for(int at:{0,1,17,58,113,119}){
                auto freshNative=graph(a,stream,single);
                record(name,"native-fresh",at,direct(*freshNative,at,false,44100),native,.0001,passed,44100);
                auto freshOutput=graph(a,stream,single);
                record(name,"fresh-boundary",at,direct(*freshOutput,at),ref,.0001,passed);
            }
            auto cached=graph(a,stream,single);
            for(int at:{17,18,19,19,17,119,118,119,119})
                record(name,"cached-repeat",at,direct(*cached,at),ref,.0001,passed);
            auto switched=graph(a,stream,single);
            for(int at:{17,58,39,71,119,0}){
                const int rate=(at%2)?44100:48000;
                record(name,"rate-switch",at,direct(*switched,at,false,rate),rate==44100?native:ref,.0001,passed,rate);
            }
            if(name.startsWith("mkv44")||name.startsWith("variable44")){
                auto cancelled=graph(a,stream,single);int polls=0;
                cancelled->setAudioCancellation([](void* p)->int{return ++*static_cast<int*>(p)>=5;},&polls);
                direct(*cancelled,113);QVERIFY(polls>=5);
                cancelled->setAudioCancellation(nullptr,nullptr);
                record(name,"retry-cancelled",113,direct(*cancelled,113),ref,.0001,passed);
                record(name,"after-cancelled",17,direct(*cancelled,17),ref,.0001,passed);
            }
        }
        Preview p(true);p.setGraph([=]{return graph(a,stream,single);},0,false);wait(p,0);
        for(int at:{0,17,58,39,7,71,113,0,17}){
            p.transport(at,true);const auto frame=wait(p,at);
            p.transport(at,false);wait(p,at);
            record(name,"sdl",at,frame.audio,ref,.001,passed);
        }
        p.shutdown();QTRY_VERIFY_WITH_TIMEOUT(p.finished(),15000);
        QVERIFY2(passed,qPrintable("Absolute PCM/lag mismatch; retained at "+folder_));
    }
};
int main(int argc,char** argv) {
    QApplication app(argc,argv);
    try {Runtime runtime;if(app.arguments().contains("--render"))return renderProject(app.arguments());SourcePcmTests tests;return QTest::qExec(&tests,argc,argv);}
    catch(const std::exception& e){std::fprintf(stderr,"%s\n",e.what());return 1;}
}
#include "SourcePcmTests.moc"
