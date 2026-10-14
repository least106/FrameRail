#include "engine/Graph.h"
#include "engine/ProcessJob.h"
#include "media/Probe.h"
#include <QApplication>
#include <QFile>
#include <QDir>
#include <QFileInfo>
#include <QJsonDocument>
#include <QJsonArray>
#include <QProcess>
#include <algorithm>
#include <cmath>
#include <cstring>
#include <cstdio>
#include <set>
using namespace cut;
namespace {
QImage image(Graph& graph,int at)
{
    graph.root->seek(at);auto f=std::unique_ptr<Mlt::Frame>(graph.root->get_frame());require(f&&f->is_valid(),"输出比较读帧失败。");
    auto format=mlt_image_rgb;int w=1920,h=1080;auto* pixels=f->get_image(format,w,h);
    require(pixels&&format==mlt_image_rgb&&w==1920&&h==1080,"对照帧规格不正确。");return QImage(pixels,w,h,w*3,QImage::Format_RGB888).copy();
}
}
int main(int argc,char** argv)
{
    QApplication app(argc,argv);
    try{
        Runtime runtime;const auto args=app.arguments();
        require(args.size()==6||(args.size()==8&&args[6]=="--frames-dir"),"用法：verify-export <工程> <输出> <起点> <终点> <结果.json> [--frames-dir <新目录>]");
        const auto framesDir=args.size()==8?args[7]:QString();
        if(!framesDir.isEmpty()){
            require(!QFileInfo::exists(framesDir),"对照截图目录已存在，请使用新目录。");
            require(QDir().mkpath(framesDir),"无法创建对照截图目录。");
        }
        auto p=Project::load(args[1]);const int begin=args[3].toInt(),end=args[4].toInt();require(begin>=0&&end>begin&&end<=p.length().value,"对照范围错误。");
        auto reference=projectGraph(p);auto output=sourceGraph(args[2]);std::set<int> points{begin,end-1};
        for(const auto& c:p.clips){for(int at:{c.start.value-1,c.start.value,c.end().value-1,c.end().value})if(at>=begin&&at<end)points.insert(at);
            for(const auto& e:c.effects){const int start=c.start.value+floorFrame(e.start).value-floorFrame(c.sourceIn).value,stop=c.start.value+floorFrame(e.end).value-floorFrame(c.sourceIn).value;
                for(int at:{start-1,start,stop-1,stop})if(at>=begin&&at<end)points.insert(at);}}
        // Periodic samples cover content within clips as well as exact edit boundaries.
        constexpr int sampleStep=30;
        for(int at=begin;at<end;at+=sampleStep)points.insert(at);
        const std::set<int> snapshots{begin,begin+(end-begin)/3,begin+2*(end-begin)/3,end-1};
        for(int at:snapshots)points.insert(at);
        QJsonArray frames;double worst=0,totalSquared=0;int worstFrame=begin;
        for(int at:points){auto a=image(*reference,at),b=image(*output,at-begin);double sum=0;int count=0;
            for(int y=0;y<a.height();y+=4)for(int x=0;x<a.width()*3;x+=4){const auto delta=double(a.constScanLine(y)[x])-b.constScanLine(y)[x];sum+=delta*delta;++count;}
            const double mse=sum/count,rmse=std::sqrt(mse);totalSquared+=mse;
            const bool newWorst=at==begin||rmse>worst;if(newWorst){worst=rmse;worstFrame=at;}
            frames.append(QJsonObject{{"projectFrame",at},{"rgbRmse",rmse},
                {"rgbPsnrDb",mse>0?QJsonValue(10*std::log10(255.*255./mse)):QJsonValue()}});
            if(!framesDir.isEmpty()){
                if(snapshots.contains(at))require(a.save(QDir(framesDir).filePath(QString("reference-%1.png").arg(at)))
                    &&b.save(QDir(framesDir).filePath(QString("output-%1.png").arg(at))),"无法保存对照帧。");
                if(newWorst)require(a.save(QDir(framesDir).filePath("worst-reference.png"))
                    &&b.save(QDir(framesDir).filePath("worst-output.png")),"无法保存最大误差帧。");
            }
        }
        require(worst<8,"有损输出的画面偏差超出 8/255 RMSE（请检查色彩或效果）。");
        std::vector<float> expected;
        // Read sequentially, from the same fresh decoder state as the export.
        auto sound=projectGraph(p);
        for(int at=begin;at<end;++at){sound->root->seek(at);auto f=std::unique_ptr<Mlt::Frame>(sound->root->get_frame());auto format=mlt_audio_f32le;int rate=48000,channels=2,samples=1600;const auto* samplesData=static_cast<float*>(f->get_audio(format,rate,channels,samples));require(samplesData&&samples==1600&&channels==2&&format==mlt_audio_f32le,"参考 PCM 不正确。");for(int i=0;i<samples;++i)expected.push_back(samplesData[i*2]);}
        // Closing the verifier process also terminates an in-flight PCM decoder.
        ProcessJob decoderJob;QProcess decoder;decoder.start(mediaTool("ffmpeg"),{"-v","error","-i",args[2],"-map","0:a:0","-f","f32le","-acodec","pcm_f32le","-ac","2","-ar","48000","pipe:1"});
        require(decoder.waitForStarted(5000),"启动输出 PCM 解码失败。");decoderJob.attach(decoder.processId());
        require(decoder.waitForFinished(60000)&&decoder.exitCode()==0,"解码输出 PCM 失败。");const auto bytes=decoder.readAllStandardOutput();require(bytes.size()%8==0,"PCM 字节数无效。");
        std::vector<float> actual;for(qsizetype at=0;at<bytes.size();at+=8){float sample;std::memcpy(&sample,bytes.constData()+at,4);actual.push_back(sample);}
        require(actual.size()>=expected.size(),"输出有效音频比序列短。");
        int bestLag=0;double best=1e100;
        const int refSize=int(expected.size()),actualSize=int(actual.size());
        for(int lag=-2048;lag<=2048;++lag){double error=0;int count=0;for(int i=2048;i<refSize-2048;i+=13){if(i+lag<0||i+lag>=actualSize)continue;const double diff=actual[i+lag]-expected[i];error+=diff*diff;++count;}if(count&&error/count<best){best=error/count;bestLag=lag;}}
        QJsonArray windows;double worstNormalized=0;
        std::set<int> centers{std::min(24000,refSize/4),refSize/2,std::max(0,refSize-24000)};
        for(const auto& clip:p.clips)for(int at:{clip.start.value,clip.end().value})if(at>begin&&at<end)centers.insert((at-begin)*1600);
        for(int center:centers){double error=0,power=0;int count=0;
            for(int i=std::max(0,center-6000);i<std::min(refSize,center+6000);++i){if(i+bestLag<0||i+bestLag>=actualSize)continue;const double diff=actual[i+bestLag]-expected[i];error+=diff*diff;power+=expected[i]*expected[i];++count;}
            require(count>0,"音频对照窗口为空。");
            if(power<1e-12)require(std::sqrt(error/count)<1e-5,"预期静音区出现非静音音频。");
            const double normalized=power<1e-12?0:std::sqrt(error/power);worstNormalized=std::max(worstNormalized,normalized);windows.append(QJsonObject{{"centerSample",center},{"normalizedRmse",normalized},{"samples",count}});}
        require(worstNormalized<.12,"AAC 对照音频误差超过参考 RMS 的 12%，可能存在时间漂移或混音错误。");
        require(std::abs(bestLag)<=1600,"音频恒定偏移超过一个 30 fps 项目帧。");
        const double sampledMse=totalSquared/frames.size();
        QJsonObject report{{"frames",frames},{"worstRgbRmse",worst},{"worstFrame",worstFrame},
            {"sampledRgbRmse",std::sqrt(sampledMse)},
            {"sampledRgbPsnrDb",sampledMse>0?QJsonValue(10*std::log10(255.*255./sampledMse)):QJsonValue()},
            {"imageSampling","Every 30 project frames plus endpoints, thirds, and edit/effect boundaries; RGB component samples use every fourth row and every fourth RGB byte. PSNR uses averaged sampled MSE; null PSNR means exact equality. This is a reference comparison, not a perceptual equivalence claim."},
            {"framesDirectory",framesDir},{"audioLagSamples",bestLag},{"audioLagMs",bestLag/48.0},
            {"referenceSamples",refSize},{"decodedSamples",actualSize},{"audioWindows",windows},
            {"tolerances","RGB RMSE <8/255; AAC normalized PCM RMSE <0.12; constant audio lag <=1 project frame. These are prototype test tolerances, not losslessness."}};
        QFile file(args[5]);require(file.open(QIODevice::WriteOnly),"无法写入对照报告。");file.write(QJsonDocument(report).toJson());std::printf("PASS: export picture/audio comparison; RGB RMSE=%.4f, audio lag=%d samples\n",worst,bestLag);return 0;
    }catch(const std::exception& e){std::fprintf(stderr,"FAIL: %s\n",e.what());return 1;}
}
