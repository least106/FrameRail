#include "Validation.h"
#include "Graph.h"
#include <QFileInfo>
#include <QProcess>
#include <limits>
#include <map>
#include <memory>
extern "C" {
#include <libavcodec/avcodec.h>
#include <libavformat/avformat.h>
#include <libavutil/common.h>
}

namespace cut {
namespace {
// A longer audio stream (or stale duration metadata) can hide video EOF. Seek
// to the preceding keyframe and check decoded presentation times, not packet
// counts or the last image repeated by MLT. Only the export worker does this.
void checkVideoEnd(const QString& path, int index, Frame required)
{
    const auto unreadable=QString("无法核对视频流 %1 的源区间，请重新定位素材：%2").arg(index).arg(path);
    AVFormatContext* input=nullptr;
    require(avformat_open_input(&input,path.toUtf8().constData(),nullptr,nullptr)>=0,unreadable);
    const std::unique_ptr<AVFormatContext,decltype([](AVFormatContext* p){avformat_close_input(&p);})> file(input);
    require(avformat_find_stream_info(input,nullptr)>=0 && index>=0 && unsigned(index)<input->nb_streams,unreadable);
    auto* stream=input->streams[index];
    const auto tb=stream->time_base;
    require(stream->codecpar->codec_type==AVMEDIA_TYPE_VIDEO && tb.num>0 && tb.den>0,unreadable);
    const auto* codec=avcodec_find_decoder(stream->codecpar->codec_id);
    require(codec!=nullptr,unreadable);
    const std::unique_ptr<AVCodecContext,decltype([](AVCodecContext* p){avcodec_free_context(&p);})>
        decoder(avcodec_alloc_context3(codec));
    require(decoder && avcodec_parameters_to_context(decoder.get(),stream->codecpar)>=0,unreadable);
    decoder->pkt_timebase=tb;
    decoder->thread_count=2;
    require(avcodec_open2(decoder.get(),codec,nullptr)>=0,unreadable);

    constexpr AVRational projectTick{1,30};
    const auto origin=stream->start_time==AV_NOPTS_VALUE ? int64_t{0} : stream->start_time;
    const auto target=av_rescale_q_rnd(required.value-1,projectTick,tb,AV_ROUND_DOWN);
    if(target>0 && input->pb && (input->pb->seekable & AVIO_SEEKABLE_NORMAL)) {
        if(av_seek_frame(input,index,av_sat_add64(origin,target),AVSEEK_FLAG_BACKWARD)<0)
            require(av_seek_frame(input,index,origin,AVSEEK_FLAG_BACKWARD)>=0,unreadable);
    }
    const std::unique_ptr<AVPacket,decltype([](AVPacket* p){av_packet_free(&p);})> packet(av_packet_alloc());
    const std::unique_ptr<AVFrame,decltype([](AVFrame* p){av_frame_free(&p);})> frame(av_frame_alloc());
    require(packet && frame,unreadable);
    const auto rate=av_guess_frame_rate(input,stream,nullptr);
    const auto nominal=rate.num>0 && rate.den>0 ? av_rescale_q(1,av_inv_q(rate),tb) : 0;
    for(;;) {
        const int read=av_read_frame(input,packet.get());
        const bool eof=read==AVERROR_EOF;
        require(read>=0 || eof,unreadable);
        if(!eof && packet->stream_index!=index) {
            av_packet_unref(packet.get());
            continue;
        }
        // Flush delayed B-frames before declaring the requested tail missing.
        const int sent=avcodec_send_packet(decoder.get(),eof?nullptr:packet.get());
        av_packet_unref(packet.get());
        require(sent>=0,unreadable);
        for(;;) {
            const int received=avcodec_receive_frame(decoder.get(),frame.get());
            if(received==AVERROR(EAGAIN) || received==AVERROR_EOF)break;
            require(received>=0 && !(frame->flags & AV_FRAME_FLAG_CORRUPT),unreadable);
            const auto pts=frame->best_effort_timestamp;
            if(pts==AV_NOPTS_VALUE)continue;
            const auto duration=frame->duration>0 ? frame->duration : nominal;
            const auto end=av_sat_add64(av_sat_sub64(pts,origin),duration);
            // Match the project grid even for millisecond MKV timestamps and
            // sources whose native frame rate differs from the project rate.
            if(av_rescale_q(end,tb,projectTick)>=required.value)return;
        }
        if(eof)break;
    }
    require(false,QString("视频时长不足，无法读取源出点前的第 %1 帧。请重新定位素材：%2")
            .arg(required.value-1).arg(path));
}
}

void validateExportVideoEnds(const Project& project, Range range)
{
    // Every earlier source out-point on the same stream is covered by its
    // furthest required end. Ignore edits wholly outside this export.
    std::map<std::pair<QString,int>,Frame> ends;
    for(const auto& clip:project.clips) {
        if(!project.isVideo(clip.track) || clip.start>=range.end || clip.end()<=range.start)continue;
        const auto& asset=project.asset(clip.asset);
        if(asset.isImage())continue;
        auto& required=ends[{asset.path,clip.stream}];
        required=std::max(required,clip.sourceFrameAt(std::min(clip.end(),range.end)));
    }
    for(const auto& [key,end]:ends)checkVideoEnd(key.first,key.second,end);
}

int validationTimeoutMs(Frame exportedFrames)
{
    require(exportedFrames.value > 0, "验证范围不能为空。");
    // Allow four times the exported duration plus five minutes of startup/I/O
    // slack for each full scan. Use project time, never source nominal fps.
    const qint64 durationMs = (frameTime(exportedFrames).ticks + 89) / 90;
    const qint64 budget = 300000 + 4 * durationMs;
    require(budget <= std::numeric_limits<int>::max(), "导出验证时间预算超出支持范围。");
    return static_cast<int>(budget);
}

QByteArray runValidationProcess(const QString& tool, const QStringList& arguments, int timeoutMs)
{
    require(timeoutMs > 0, "导出验证时间预算无效。");
    QProcess process;
    process.start(tool, arguments);
    require(process.waitForStarted(5000), "导出检查进程无法启动：" + process.errorString());
    if (process.state() != QProcess::NotRunning && !process.waitForFinished(timeoutMs)) {
        const bool timedOut = process.error() == QProcess::Timedout;
        const auto reason = process.errorString();
        process.kill();
        if (process.state() != QProcess::NotRunning)
            require(process.waitForFinished(-1), "停止导出检查进程失败：" + process.errorString());
        if (timedOut) {
            throw ValidationTimeout(QString("%1 验证超过片长对应的 %2 毫秒预算，输出尚未验证。")
                .arg(QFileInfo(tool).fileName()).arg(timeoutMs).toUtf8().constData());
        }
        require(false, "等待导出检查进程失败：" + reason);
    }
    require(process.exitStatus() == QProcess::NormalExit && process.exitCode() == 0,
            "导出检查失败：" + QString::fromUtf8(process.readAllStandardError()));
    return process.readAllStandardOutput();
}
}
