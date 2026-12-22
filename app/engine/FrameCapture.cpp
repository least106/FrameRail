#include "FrameCapture.h"
#include "media/StillImage.h"
#include <QColorSpace>
#include <QDir>
#include <QElapsedTimer>
#include <QFileInfo>
#include <QImageReader>
#include <QImageWriter>
#include <QTemporaryFile>
#include <cmath>

namespace cut {
QImage captureImage(const CaptureRequest& request)
{
    std::unique_ptr<Graph> graph;
    if(request.source){
        const auto& a=*request.source;
        if(a.isImage()){
            require(a.image.has_value()&&request.frame.value==0,"静态图片截图只能使用唯一源帧。");
            graph=stillImageGraph(a,a.image->width,a.image->height);
        }else{
        require(a.videoIndex()>=0,"纯音频源没有可截图的视频。");const auto& stream=a.stream(a.videoIndex());
        require(stream.width>0&&stream.height>0,"源视频尺寸无效。");require(QFileInfo::exists(a.path),"截图源素材丢失："+a.path);
        require(request.frame.value>=0&&request.frame<floorFrame(a.duration),"源截图位置越界。");
        graph=std::make_unique<Graph>();graph->profile.set_width(stream.width);graph->profile.set_height(stream.height);graph->profile.set_display_aspect(stream.width,stream.height);
        graph->root=std::make_unique<Mlt::Producer>(graph->profile,"loader",a.path.toUtf8().constData());require(graph->root->is_valid(),"截图源视频打开失败。");
        graph->root->set("video_index",stream.index);graph->root->set("audio_index",-1);graph->root->Mlt::Properties::clear("vstream");graph->root->Mlt::Properties::clear("astream");graph->root->set("set.test_audio",1);graph->root->set("threads",2);
        configureVideoColor(*graph->root, stream);
        }
    }else{
        require(request.project.length().value>0&&request.frame.value>=0&&request.frame<request.project.length(),"节目截图位置越界或序列为空。");graph=projectGraph(request.project,false);
    }
    require(graph->root->seek(request.frame.value)==0&&graph->root->set_speed(0)==0,"截图定位失败。");
    auto frame=std::unique_ptr<Mlt::Frame>(graph->root->get_frame());require(frame&&frame->is_valid(),"截图未得到目标帧。");
    auto format=mlt_image_rgb;int width=graph->profile.width(),height=graph->profile.height();const auto* pixels=frame->get_image(format,width,height);
    require(pixels&&format==mlt_image_rgb&&width==graph->profile.width()&&height==graph->profile.height(),"截图像素或全尺寸不正确。");
    auto image=QImage(pixels,width,height,width*3,QImage::Format_RGB888).copy();require(!image.isNull(),"截图内存不足。");
    // MLT converts limited-range BT.709 YUV to full-range RGB, retaining its
    // transfer curve. Embed an exact sampled BT.709 RGB ICC profile, not HDR
    // desktop pixels or a misleading sRGB tag. Qt's TRC table maps to linear.
    const auto color=bt709ImageColorSpace();require(color.isValid(),"截图 BT.709 颜色配置创建失败。");image.setColorSpace(color);
    image.setText("Description",request.source&&request.source->isImage()?QString("%1; static picture; full-range RGB, BT.709 primaries/transfer").arg(request.label):QString("%1; frame %2; 30 fps timeline; full-range RGB, BT.709 primaries/transfer").arg(request.label).arg(request.frame.value));
    return image;
}
FrameCapture::~FrameCapture(){cancel();if(worker_.joinable())worker_.join();}
void FrameCapture::cancel(){std::lock_guard lock(commitMutex_);cancelled_.store(true);}
void FrameCapture::start(CaptureRequest request,const QString& requestedFile)
{
    require(!running(),"已有截图任务，请等待完成或取消。");if(worker_.joinable())worker_.join();cancelled_.store(false);running_.store(true);
    try{worker_=std::thread([this,request=std::move(request),requestedFile]{
        QElapsedTimer clock;clock.start();QString path,error;
        try{
            require(!cancelled_.load(),"截图已取消。");auto image=captureImage(request);require(!cancelled_.load(),"截图已取消。");
            const QFileInfo wanted(requestedFile.endsWith(".png",Qt::CaseInsensitive)?requestedFile:requestedFile+".png");const auto directory=wanted.absolutePath();
            require(QDir().mkpath(directory),"无法创建截图目录。");QTemporaryFile temporary(QDir(directory).filePath(".localcut-frame-XXXXXX.png"));require(temporary.open(),"无法创建截图临时文件："+temporary.errorString());
            {QImageWriter writer(&temporary,"png");require(writer.write(image),"PNG 写入失败："+writer.errorString());}require(temporary.flush(),"PNG 刷新失败。");temporary.close();
            {QImageReader reader(temporary.fileName(),"png");const auto verified=reader.read();require(!verified.isNull()&&verified.size()==image.size()&&verified.colorSpace()==image.colorSpace(),"PNG 重新解码或颜色标记核验失败。");}
            std::lock_guard lock(commitMutex_);require(!cancelled_.load(),"截图已取消。");
            for(int suffix=0;suffix<100000;++suffix){
                const auto candidate=QDir(directory).filePath(wanted.completeBaseName()+(suffix?QString("-%1").arg(suffix):QString())+".png");
                if(QFileInfo::exists(candidate))continue;
                // Qt 6.11 QTemporaryFile::rename closes its retained native
                // handle and only performs an atomic, non-overwriting rename.
                require(temporary.rename(candidate),"无法原子提交截图（权限、重名竞争或磁盘错误）："+temporary.errorString());
                temporary.setAutoRemove(false);path=candidate;break;
            }
            require(!path.isEmpty(),"截图同名文件过多，未覆盖任何文件。");
        }catch(const std::exception& e){error=QString::fromUtf8(e.what());}
        const double ms=clock.nsecsElapsed()/1.0e6;
        // The queued receiver owns UI lifetime; the worker is joined before
        // this QObject is destroyed. A request stays busy until completion.
        emit done(path,error,request.label,request.frame.value,ms,request.projectEpoch);running_.store(false);
    });}catch(...){running_.store(false);throw;}
}
}
