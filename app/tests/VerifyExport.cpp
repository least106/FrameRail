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
#include <QElapsedTimer>
#include <algorithm>
#include <array>
#include <cmath>
#include <cstring>
#include <cstdio>
#include <set>
using namespace cut;
namespace {
QImage image(Graph& graph,int at,Mlt::Filter* exportColor=nullptr)
{
    graph.root->seek(at);auto f=std::unique_ptr<Mlt::Frame>(graph.root->get_frame());require(f&&f->is_valid(),"输出比较读帧失败。");
    int w=graph.profile.width(),h=graph.profile.height();
    if(exportColor){
        // Match the avformat consumer's input before comparing its encoded output in RGB.
        f->set("consumer.rescale","bilinear");
        f->set("consumer.color_range","tv");
        auto intermediate=mlt_image_yuv422;
        require(f->get_image(intermediate,w,h)&&intermediate==mlt_image_yuv422,"读取编码前的 YUV 参考帧失败。");
        // An empty picture track supplies a color frame with no YUV-to-RGB callback.
        exportColor->process(*f);
    }
    auto format=mlt_image_rgb;auto* pixels=f->get_image(format,w,h);
    require(pixels&&format==mlt_image_rgb&&w==1920&&h==1080,"对照帧规格不正确。");return QImage(pixels,w,h,w*3,QImage::Format_RGB888).copy();
}
using Stereo=std::array<std::vector<float>,2>;
Stereo referenceAudio(const Project& project,int begin,int end,int first,int frames)
{
    auto graph=projectGraph(project);auto cut=std::unique_ptr<Mlt::Producer>(graph->root->cut(begin,end-1));
    require(cut&&cut->is_valid(),"音频参考范围图无效。");Stereo result;
    // One second of bounded preroll warms a seeked reference decoder; no samples are shifted in the comparison.
    for(int at=std::max(0,first-30);at<first+frames;++at){
        cut->seek(at);auto f=std::unique_ptr<Mlt::Frame>(cut->get_frame());require(f&&f->is_valid(),"音频参考帧无效。");
        auto format=mlt_audio_f32le;int rate=48000,channels=2,samples=1600;
        const auto* data=static_cast<float*>(f->get_audio(format,rate,channels,samples));
        require(data&&samples==1600&&channels==2&&rate==48000&&format==mlt_audio_f32le,"参考双声道 PCM 规格无效。");
        if(at>=first)for(int i=0;i<samples;++i)for(int ch=0;ch<2;++ch)result[ch].push_back(data[2*i+ch]);
    }
    return result;
}
Stereo outputAudio(const QString& path,int first,int frames,bool entireShort)
{
    QStringList args{"-v","error","-i",path};
    // Output seeking follows decoded presentation time, honoring the demuxer's AAC skip/edit-list metadata.
    if(!entireShort)args<<"-ss"<<QString::number(first/30.,'f',9)<<"-t"<<QString::number(frames/30.,'f',9);
    args<<"-map"<<"0:a:0"<<"-vn"<<"-f"<<"f32le"<<"-acodec"<<"pcm_f32le"<<"-ac"<<"2"<<"-ar"<<"48000"<<"pipe:1";
    ProcessJob job;QProcess decoder;decoder.start(mediaTool("ffmpeg"),args);
    require(decoder.waitForStarted(5000),"启动有界 PCM 解码失败。");job.attach(decoder.processId());
    QElapsedTimer deadline;deadline.start();QByteArray bytes;const qint64 limit=qint64(frames*1600+2048)*8;
    while(decoder.state()!=QProcess::NotRunning){
        decoder.waitForFinished(250);bytes+=decoder.readAllStandardOutput();decoder.readAllStandardError();
        require(bytes.size()<=limit,"PCM 解码长度超出验收窗口或 AAC 尾部预算。");
        require(deadline.elapsed()<60000,"有界 PCM 解码超时。");
    }
    bytes+=decoder.readAllStandardOutput();
    require(decoder.exitStatus()==QProcess::NormalExit&&decoder.exitCode()==0,"有界 PCM 解码失败。");
    require(bytes.size()%8==0&&bytes.size()<=limit,"PCM 解码长度超出验收窗口或 AAC 尾部预算。");
    Stereo result;for(qsizetype at=0;at<bytes.size();at+=8)for(int ch=0;ch<2;++ch){float value;std::memcpy(&value,bytes.constData()+at+4*ch,4);result[ch].push_back(value);}return result;
}
void saveAudioEvidence(const QString& path,const Stereo& sound)
{
    require(sound[0].size()==sound[1].size(),"PCM 证据的双声道长度不同。");
    QByteArray bytes(qsizetype(sound[0].size())*8,Qt::Uninitialized);
    for(size_t i=0;i<sound[0].size();++i)for(int channel=0;channel<2;++channel)
        std::memcpy(bytes.data()+qsizetype(i)*8+channel*4,&sound[channel][i],4);
    QFile file(path);require(file.open(QIODevice::WriteOnly|QIODevice::NewOnly),"无法创建新的 PCM 证据文件。");
    require(file.write(bytes)==bytes.size()&&file.flush(),"写入 PCM 证据失败。");
}
QJsonObject strictAudio(const Project& project,const QString& path,int begin,int end,bool sampled,const QString& evidenceDir)
{
    const int length=end-begin;require(sampled||length<=1800,"整段 PCM 严格对照限定为最多 60 秒；长片请使用采样模式。");
    std::set<std::pair<int,int>> spans;
    if(sampled){const int count=std::min(60,length);spans.insert({0,count});spans.insert({std::max(0,length/2-count/2),count});spans.insert({length-count,count});}
    else spans.insert({0,length});
    QJsonArray slices;bool allPassed=true,anyIdentifiable=false;double overallWorst=0;
    for(const auto& [first,frames]:spans){
        const auto expected=referenceAudio(project,begin,end,first,frames),actual=outputAudio(path,first,frames,!sampled);
        QString referencePath,actualPath;
        if(!evidenceDir.isEmpty()){
            referencePath=QDir(evidenceDir).filePath(QString("slice-%1-reference.f32le").arg(first));
            actualPath=QDir(evidenceDir).filePath(QString("slice-%1-actual.f32le").arg(first));
            saveAudioEvidence(referencePath,expected);saveAudioEvidence(actualPath,actual);
        }
        const int size=int(expected[0].size()),actualSize=int(actual[0].size());require(actualSize>=size,"输出 PCM 有效样本比参考窗口短。");
        double power=0;for(int i=2048;i<size-2048;i+=13)for(int ch=0;ch<2;++ch)power+=double(expected[ch][i])*expected[ch][i];
        const bool identifiable=power>1e-12;anyIdentifiable|=identifiable;int bestLag=0;double best=1e100;
        if(identifiable)for(int lag=-2048;lag<=2048;++lag){double error=0;int count=0;
            for(int i=2048;i<size-2048;i+=13){if(i+lag<0||i+lag>=actualSize)continue;for(int ch=0;ch<2;++ch){const double diff=actual[ch][i+lag]-expected[ch][i];error+=diff*diff;++count;}}
            if(count&&error/count<best){best=error/count;bestLag=lag;}}
        std::set<int> centers{0,size/2,size-1};
        for(const auto& clip:project.clips){
            for(int at:{clip.start.value,clip.end().value}){const int sample=(at-begin-first)*1600;if(sample>0&&sample<size)centers.insert(sample);}
            for(const auto& effect:clip.effects)for(auto time:{effect.start,effect.end}){const int at=clip.start.value+floorFrame(time).value-floorFrame(clip.sourceIn).value;const int sample=(at-begin-first)*1600;if(sample>0&&sample<size)centers.insert(sample);}
        }
        QJsonArray windows;bool passed=!identifiable||bestLag==0;double worst=0;
        for(int center:centers)for(int ch=0;ch<2;++ch){double error=0,energy=0;int count=0;
            for(int i=std::max(0,center-6000);i<std::min(size,center+6000);++i){const double diff=actual[ch][i]-expected[ch][i];error+=diff*diff;energy+=double(expected[ch][i])*expected[ch][i];++count;}
            const double absolute=std::sqrt(error/count),normalized=energy<1e-12?0:std::sqrt(error/energy);
            const bool windowPassed=energy<1e-12?absolute<1e-5:normalized<.12;passed&=windowPassed;worst=std::max(worst,normalized);
            windows.append(QJsonObject{{"channel",ch},{"centerSample",center},{"samples",count},{"referencePower",energy},
                {"zeroOffsetNormalizedRmse",normalized},{"zeroOffsetAbsoluteRmse",absolute},{"passed",windowPassed}});
        }
        allPassed&=passed;overallWorst=std::max(overallWorst,worst);
        slices.append(QJsonObject{{"firstOutputFrame",first},{"firstProjectFrame",begin+first},{"frames",frames},{"referenceSamples",size},{"decodedSamples",actualSize},
            {"extraDecodedSamples",actualSize-size},{"lagIdentifiable",identifiable},{"audioLagSamples",identifiable?QJsonValue(bestLag):QJsonValue(QJsonValue::Null)},
            {"comparisonShiftSamples",0},{"zeroOffsetWorstNormalizedRmse",worst},{"windows",windows},{"passed",passed},
            {"referencePcmPath",referencePath},{"actualPcmPath",actualPath}});
    }
    return {{"audioCompared",true},{"audioMode",sampled?"head-middle-tail-two-second-windows":"entire-short-export"},
        {"audioSlices",slices},{"audioComparisonShiftSamples",0},{"audioLagIdentifiable",anyIdentifiable},{"audioComparisonPassed",allPassed},
        {"zeroOffsetWorstNormalizedRmse",overallWorst},{"audioEvidenceDirectory",evidenceDir},
        {"audioEvidenceFormat","48kHz stereo interleaved IEEE float32 little-endian; samples exactly as compared, without alignment or gain adjustment."},
        {"audioDefinition","Both channels compared at their original sample positions. Lag search is diagnostic only; nonzero identifiable lag fails. No shift, re-timing or resampling offset is applied. Silent windows use absolute RMSE <1e-5. AAC skip/padding belongs to container evidence; a short decode may retain up to 2048 trailing codec samples, which are recorded, not aligned away."}};
}

}
int main(int argc,char** argv)
{
    QApplication app(argc,argv);
    try{
        Runtime runtime;const auto args=app.arguments();
        require(args.size()>=6,"用法：verify-export <工程> <输出> <起点> <终点> <结果.json> [--frames-dir <新目录>] [--sparse-pictures] [--encoder-input-reference] [--strict-audio] [--sample-audio] [--audio-evidence-dir <新目录>]");
        QString framesDir,audioEvidenceDir;bool sparsePictures=false,strict=false,sampledAudio=false,encoderInput=false;QStringList options;
        for(int i=6;i<args.size();++i){
            const auto option=args[i];require(!options.contains(option),"重复的画面对照选项。");options.append(option);
            if(option=="--frames-dir"){require(i+1<args.size(),"缺少截图目录。");framesDir=args[++i];require(!framesDir.isEmpty(),"截图目录为空。");}
            else if(option=="--audio-evidence-dir"){require(i+1<args.size(),"缺少 PCM 证据目录。");audioEvidenceDir=args[++i];require(!audioEvidenceDir.isEmpty(),"PCM 证据目录为空。");}
            else if(option=="--sparse-pictures")sparsePictures=true;
            else if(option=="--encoder-input-reference")encoderInput=true;
            else if(option=="--strict-audio")strict=true;
            else if(option=="--sample-audio"){sampledAudio=true;strict=true;}
            else require(false,"未知的画面对照选项："+option);
        }
        if(!audioEvidenceDir.isEmpty()){
            require(strict,"PCM 证据目录仅适用于严格音频对照。");
            require(!QFileInfo::exists(audioEvidenceDir),"PCM 证据目录已存在，请使用新目录。");
            require(QDir().mkpath(audioEvidenceDir),"无法创建 PCM 证据目录。");
            audioEvidenceDir=QFileInfo(audioEvidenceDir).absoluteFilePath();
        }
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
        const int sampleStep=sparsePictures?1800:30;
        for(int at=begin;at<end;at+=sampleStep)points.insert(at);
        if(sparsePictures){
            // Fixed project coordinates: exact one-second gap boundaries and source motion window after its 30-frame shift.
            for(int at:{0,1,239,240,269,270,9030,9330,9630,9930})if(at>=begin&&at<end)points.insert(at);
            require(points.size()<=128,"稀疏画面对照超过 128 个点，请缩小工程范围。");
        }
        std::set<int> snapshots{begin,begin+(end-begin)/3,begin+2*(end-begin)/3,end-1};
        // Strict MP4 acceptance keeps exact gap and zoom boundaries for manual review as well as numeric comparison.
        if(strict&&!sparsePictures)for(int at:{119,120,239,240,269,270,359,360})if(at>=begin&&at<end)snapshots.insert(at);
        for(int at:snapshots)points.insert(at);
        std::unique_ptr<Mlt::Filter> exportColor;
        if(encoderInput){
            exportColor=std::make_unique<Mlt::Filter>(reference->profile,"avcolor_space");
            require(exportColor->is_valid(),"无法创建参考帧颜色转换器。");
        }
        QJsonArray frames;double worst=0,totalSquared=0;int worstFrame=begin;
        for(int at:points){auto a=image(*reference,at,exportColor.get()),b=image(*output,at-begin);double sum=0;int count=0;
            for(int y=0;y<a.height();y+=4)for(int x=0;x<a.width()*3;x+=4){const auto delta=double(a.constScanLine(y)[x])-b.constScanLine(y)[x];sum+=delta*delta;++count;}
            const double mse=sum/count,rmse=std::sqrt(mse);totalSquared+=mse;
            const bool newWorst=at==begin||rmse>worst;if(newWorst){worst=rmse;worstFrame=at;}
            frames.append(QJsonObject{{"projectFrame",at},{"rgbRmse",rmse},
                {"rgbPsnrDb",mse>0?QJsonValue(10*std::log10(255.*255./mse)):QJsonValue()}});
            if(!framesDir.isEmpty()){
                if(sparsePictures||snapshots.contains(at))require(a.save(QDir(framesDir).filePath(QString("reference-%1.png").arg(at)))
                    &&b.save(QDir(framesDir).filePath(QString("output-%1.png").arg(at))),"无法保存对照帧。");
                if(newWorst)require(a.save(QDir(framesDir).filePath("worst-reference.png"))
                    &&b.save(QDir(framesDir).filePath("worst-output.png")),"无法保存最大误差帧。");
            }
        }
        const double sampledMse=totalSquared/frames.size();
        QJsonObject pictureReport{{"pictureReference",encoderInput?"encoder-input-yuv422":"direct-project-rgb"},{"frames",frames},{"worstRgbRmse",worst},{"worstFrame",worstFrame},
            {"sampledRgbRmse",std::sqrt(sampledMse)},
            {"sampledRgbPsnrDb",sampledMse>0?QJsonValue(10*std::log10(255.*255./sampledMse)):QJsonValue()},
            {"framesDirectory",framesDir},{"audioCompared",false},{"pictureTolerancePassed",worst<8},
            {"imageSampling",sparsePictures?
                "Every 1800 project frames (60 seconds), endpoints, thirds, edit/effect boundaries, project frames 0/1/239/240/269/270 and 9030/9330/9630/9930 (source motion after gap shift); at most 132 points. All sparse picture pairs saved when frames-dir is provided. RGB sampling every fourth row and RGB byte. Audio coverage is specified separately; complete frame count and decode belong to the export diagnostic.":
                "Every 30 project frames plus endpoints, thirds, and edit/effect boundaries; RGB component samples use every fourth row and every fourth RGB byte. PSNR uses averaged sampled MSE; null PSNR means exact equality. This is a reference comparison, not a perceptual equivalence claim."},
            {"comparisonMode",sparsePictures?"distributed-pictures-only":"pictures-and-pcm"}};
        const auto saveReport=[&](const QJsonObject& report){QFile file(args[5]);require(file.open(QIODevice::WriteOnly),"无法写入对照报告。");const auto bytes=QJsonDocument(report).toJson();require(file.write(bytes)==bytes.size(),"写入对照报告失败。");};
        // Preserve measured errors even when the tolerance rejects a candidate.
        saveReport(pictureReport);
        require(worst<8,"有损输出的画面偏差超出 8/255 RMSE（请检查色彩或效果）。");
        if(strict){
            const auto audioReport=strictAudio(p,args[2],begin,end,sampledAudio,audioEvidenceDir);
            for(auto it=audioReport.begin();it!=audioReport.end();++it)pictureReport[it.key()]=it.value();
            pictureReport["comparisonMode"]=sampledAudio?"distributed-pictures-and-sampled-pcm":"pictures-and-strict-pcm";
            saveReport(pictureReport);require(audioReport["audioComparisonPassed"].toBool(),"原位 PCM 对照失败：不可用平移音轨掩盖非零偏移或首尾误差。");
            std::printf("PASS: picture and unshifted stereo PCM comparison%s\n",sampledAudio?" (head/middle/tail only)":"");return 0;
        }
        if(sparsePictures){std::printf("PASS: distributed picture comparison only; RGB RMSE=%.4f; no PCM comparison\n",worst);return 0;}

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
        QJsonObject report=pictureReport;
        report.insert("audioCompared",true);report.insert("audioLagSamples",bestLag);report.insert("audioLagMs",bestLag/48.0);
        report.insert("referenceSamples",refSize);report.insert("decodedSamples",actualSize);report.insert("audioWindows",windows);
        report.insert("tolerances","RGB RMSE <8/255; AAC normalized PCM RMSE <0.12; constant audio lag <=1 project frame. These are prototype test tolerances, not losslessness.");
        saveReport(report);std::printf("PASS: export picture/audio comparison; RGB RMSE=%.4f, audio lag=%d samples\n",worst,bestLag);return 0;
    }catch(const std::exception& e){std::fprintf(stderr,"FAIL: %s\n",e.what());return 1;}
}
