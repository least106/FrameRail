#include "engine/FrameCapture.h"
#include "media/StillImage.h"
#include <QtTest>
#include <QColorSpace>
#include <cmath>
#include <QJsonDocument>
#include <QJsonArray>
using namespace cut;
namespace {
QImage reference(Graph& graph,int at){graph.root->seek(at);auto f=std::unique_ptr<Mlt::Frame>(graph.root->get_frame());auto format=mlt_image_rgb;int w=graph.profile.width(),h=graph.profile.height();const auto* data=f->get_image(format,w,h);require(data&&format==mlt_image_rgb,"参考解码失败。");return QImage(data,w,h,w*3,QImage::Format_RGB888).copy();}
bool samePixels(const QImage& a,const QImage& b){if(a.size()!=b.size())return false;const auto x=a.convertToFormat(QImage::Format_RGB888),y=b.convertToFormat(QImage::Format_RGB888);for(int i=0;i<x.height();++i)if(std::memcmp(x.constScanLine(i),y.constScanLine(i),size_t(x.width()*3)))return false;return true;}
}
class CaptureTests final:public QObject {
    Q_OBJECT
private slots:
    void programAndSource(){
        auto p=Project::load(".deps/prototype/test-project.json");auto graph=projectGraph(p);CaptureRequest request{p,{}, {},"节目 · test"};
        for(int at:{0,89,90,119,120,149,150,239}){request.frame={at};const auto image=captureImage(request);QCOMPARE(image.size(),QSize(1920,1080));QVERIFY(samePixels(image,reference(*graph,at)));QVERIFY(image.colorSpace().isValid());QCOMPARE(image.colorSpace().primaries(),QColorSpace::Primaries::SRgb);}
        auto real=Project::load(".deps/prototype/real-project.json");request={real,real.assets.front(),{30},"源 · R1"};const auto source=captureImage(request);
        QCOMPARE(source.size(),QSize(real.assets.front().stream(0).width,real.assets.front().stream(0).height));QCOMPARE(source.size(),QSize(2560,1440));
        // Validate the embedded transfer: 50% BT.709 RGB maps to ~0.2596 linear.
        QImage mid(1,1,QImage::Format_RGB32);mid.fill(QColor(128,128,128));mid.setColorSpace(source.colorSpace());const auto linear=mid.convertedToColorSpace(QColorSpace::SRgbLinear);QVERIFY(std::abs(linear.pixelColor(0,0).redF()-.2615)<.008);
        request.source=p.assets.back();QVERIFY_EXCEPTION_THROWN(captureImage(request),std::runtime_error);
        request={Project{},{},{0},"空工程"};QVERIFY_EXCEPTION_THROWN(captureImage(request),std::runtime_error);
        auto gap=p;std::erase_if(gap.clips,[](const auto& c){return c.track==Track::Video;});for(auto& c:gap.clips)c.link={};request={gap,{},{30},"节目黑场"};const auto black=captureImage(request);QCOMPARE(black.pixelColor(100,100),QColor(Qt::black));
    }
    void stillSourceAndScreenshotRoundTrip(){
        QTemporaryDir dir;QVERIFY(dir.isValid());QImage input(240,360,QImage::Format_RGBA8888);
        input.fill(QColor(128,128,128));input.setColorSpace(QColorSpace::SRgb);
        for(int y=0;y<40;++y)for(int x=0;x<40;++x)input.setPixelColor(x,y,QColor(255,0,0,0));
        const auto path=dir.filePath("portrait.png");QVERIFY(input.save(path));
        auto asset=probeStillImage(path);CaptureRequest request{Project{},asset,{0},"源 · 图片"};
        auto shot=captureImage(request);QCOMPARE(shot.size(),QSize(240,360));QVERIFY(shot.colorSpace().isValid());
        QCOMPARE(shot.pixelColor(10,10),QColor(Qt::black));
        // Independent sRGB -> linear -> BT.709 transfer, without image-graph self comparison.
        const double encoded=128./255.,linear=std::pow((encoded+.055)/1.055,2.4);
        const int expected=int(std::lround((1.099*std::pow(linear,.45)-.099)*255));
        QVERIFY(std::abs(shot.pixelColor(120,180).red()-expected)<=2);
        const auto saved=dir.filePath("本机截图.png");QVERIFY(shot.save(saved));
        const auto reopened=probeStillImage(saved);QCOMPARE(reopened.image->colorSpace,QString("BT.709"));
        const auto again=captureImage(CaptureRequest{Project{},reopened,{0},"源 · 重开截图"});
        QVERIFY(samePixels(shot,again));QCOMPARE(shot.colorSpace(),again.colorSpace());
        request.frame={1};QVERIFY_EXCEPTION_THROWN(captureImage(request),std::runtime_error);
    }
    void pngTransactionAndCancellation(){
        const auto p=Project::load(".deps/prototype/test-project.json");CaptureRequest request{p,{},{90},"节目 · 安全截图"};
        QTemporaryDir dir(QDir::current().filePath(".deps/prototype/capture-XXXXXX"));QVERIFY(dir.isValid());const auto wanted=dir.filePath("中文 截图.png");QFile original(wanted);QVERIFY(original.open(QIODevice::WriteOnly));original.write("existing file");original.close();
        FrameCapture capture;QSignalSpy done(&capture,&FrameCapture::done);capture.start(request,wanted);QTRY_COMPARE_WITH_TIMEOUT(done.size(),1,15000);QTRY_VERIFY(!capture.running());
        QVERIFY2(done[0][1].toString().isEmpty(),qPrintable(done[0][1].toString()));const auto path=done[0][0].toString();QVERIFY(path.endsWith("中文 截图-1.png"));QVERIFY(original.open(QIODevice::ReadOnly));QCOMPARE(original.readAll(),QByteArray("existing file"));original.close();
        const QImage image(path);const auto expected=captureImage(request);QVERIFY(samePixels(image,expected));QCOMPARE(image.colorSpace(),expected.colorSpace());QVERIFY(image.text("Description").contains("frame 90"));
        done.clear();const auto cancelled=dir.filePath("cancel.png");capture.start(request,cancelled);capture.cancel();QTRY_COMPARE_WITH_TIMEOUT(done.size(),1,15000);QVERIFY(done[0][1].toString().contains("取消"));QVERIFY(!QFileInfo::exists(cancelled));
        QTRY_VERIFY(!capture.running());done.clear();const auto blocker=dir.filePath("blocked");QFile file(blocker);QVERIFY(file.open(QIODevice::WriteOnly));file.write("block");file.close();capture.start(request,blocker+"/output.png");QTRY_COMPARE_WITH_TIMEOUT(done.size(),1,15000);QVERIFY(!done[0][1].toString().isEmpty());QVERIFY(!QFileInfo::exists(blocker+"/output.png"));
        {FrameCapture destroyed;destroyed.start(request,dir.filePath("destroyed.png"));}QVERIFY(!QFileInfo::exists(dir.filePath("destroyed.png")));
        QCOMPARE(QDir(dir.path()).entryList({".localcut-frame-*"},QDir::Files|QDir::Hidden).size(),0);
        QDir().mkpath(".deps/prototype/ranges");QFile report(".deps/prototype/ranges/capture-png.json");QVERIFY(report.open(QIODevice::WriteOnly));report.write(QJsonDocument(QJsonObject{{"size","1920x1080"},{"iccRoundTrip",true},{"identicalRgb",true},{"noOverwrite",true},{"cancelledCleanly",true}}).toJson());
    }
};
int main(int argc,char** argv){QApplication app(argc,argv);try{Runtime runtime;CaptureTests tests;return QTest::qExec(&tests,argc,argv);}catch(const std::exception& e){std::fprintf(stderr,"%s\n",e.what());return 1;}}
#include "CaptureTests.moc"
