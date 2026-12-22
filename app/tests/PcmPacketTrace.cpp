#include "PcmPacketTrace.h"
#include <Mlt.h>
extern "C" {
#include <libavformat/avformat.h>
#include <libavutil/log.h>
}
#include <algorithm>
#include <atomic>
#include <thread>
#include <chrono>
#include <condition_variable>
#include <cstdio>
#include <cstring>
#include <mutex>

namespace {
thread_local PcmPacketSpan* current = nullptr;
std::atomic_int fallbacks{0};

// A trace-only rendezvous proves the previous request is inside the demuxer
// before a real Preview transport change or shutdown. Timed runs never install it.
struct ScanGate {
    std::mutex mutex;
    std::condition_variable condition;
    std::atomic_bool armed = false;
    int stream = -1;
    qint64 minimum = 3000, maximum = 6000;
    bool headersOnly = false, heldHeader = false;
    int laterBlocks = 0;
    std::thread::id owner;
    qint64 heldAtMs = -1, furthestMs = -1;
    bool released = false, timedOut = false;
} gate;

void ffmpegLog(void* object, int level, const char* format, va_list args)
{
    if (std::strstr(format, "framerai_header fallback")) ++fallbacks;
    if (level <= AV_LOG_WARNING) {
        av_log_default_callback(object, level, format, args);
        return;
    }
    // MLT reopens its context after probing seekability. For an audio-only
    // file that context becomes the reader and has lost the producer's fdebug
    // setting. Enable the same public FFmpeg trace flag on that opened reader.
    if (object && std::strstr(format, "After avformat_find_stream_info()")) {
        auto* context = static_cast<AVFormatContext*>(object);
        if (context->nb_streams == 1 && context->streams[0]->codecpar->codec_type == AVMEDIA_TYPE_AUDIO)
            context->debug |= AV_FDEBUG_TS;
        return;
    }
    if ((!current || current->decoding) && !gate.armed.load(std::memory_order_relaxed)) return;
    const bool header = std::strstr(format, "framerai_header stream=") != nullptr;
    if (!header && !std::strstr(format, "read_frame_internal stream=")) return;
    char line[256];
    std::vsnprintf(line, sizeof(line), format, args);
    int stream, size;
    long long pts;
    const char* fields = header ? "framerai_header stream=%d, pts=%lld, size=%d"
                                : "read_frame_internal stream=%d, pts=%lld, dts=%*[^,], size=%d";
#ifdef _MSC_VER
    const int parsed = ::sscanf_s(line, fields, &stream, &pts, &size);
#else
    const int parsed = std::sscanf(line, fields, &stream, &pts, &size);
#endif
    if (parsed != 3 || size <= 0) return;
    if (current && !current->decoding) {
        auto* context = static_cast<AVFormatContext*>(object);
        if (current->packets == 0 && context && context->pb) {
            current->ioContext = context;
            current->firstIoBytes = context->pb->bytes_read;
        }
        if (context && context->pb && context == current->ioContext)
            current->lastIoBytes = context->pb->bytes_read;
        else
            current->singleIoContext = false;
        ++current->packets;
        if (header) ++current->headers;
        current->lastWasHeader = header;
        current->lastBlockMs = pts;
        current->lastStream = stream;
        current->payloadBytes += size;
        if (stream == current->stream) {
            if (!current->audioPackets++) current->firstAudioMs = pts;
            current->lastAudioMs = pts;
        }
    }
    if (!gate.armed.load(std::memory_order_relaxed)) return;
    std::unique_lock lock(gate.mutex);
    if (!gate.armed || stream != gate.stream || (gate.headersOnly && !header)) return;
    if (gate.heldAtMs >= 0) {
        if (std::this_thread::get_id() == gate.owner && pts >= gate.heldAtMs) {
            gate.furthestMs = std::max(gate.furthestMs, qint64(pts));
            ++gate.laterBlocks;
        }
        return;
    }
    if (pts < gate.minimum || pts > gate.maximum) return;
    gate.owner = std::this_thread::get_id();
    gate.heldHeader = header;
    gate.heldAtMs = gate.furthestMs = pts;
    gate.condition.notify_all();
    if (!gate.condition.wait_for(lock, std::chrono::seconds(10), [] { return gate.released; }))
        gate.timedOut = true;
}

void mltLog(void*, int level, const char* format, va_list args)
{
    // seek_pcm queues its last packet. The first decoder call separates the
    // index walk from the subsequent quarter-second of audio preroll.
    if (current && std::strstr(format, "decoded audio packet with size"))
        current->decoding = true;
    if (level <= MLT_LOG_WARNING) std::vfprintf(stderr, format, args);
}
}

int pcmTraceFallbackCount() { return fallbacks.load(); }

void enablePcmPacketTrace()
{
    av_log_set_callback(ffmpegLog);
    av_log_set_level(AV_LOG_DEBUG);
    mlt_log_set_callback(mltLog);
    mlt_log_set_level(MLT_LOG_DEBUG);
}
int pollPcmPacketTrace(void* opaque)
{
    current = static_cast<PcmPacketSpan*>(opaque);
    if (current->cancelAfter && current->audioPackets >= current->cancelAfter)
        current->cancelled = true;
    return current->cancelled;
}
void finishPcmPacketTrace() { current = nullptr; }
QJsonObject PcmPacketSpan::json() const
{
    QJsonObject result{{"packets", packets}, {"audioPackets", audioPackets}, {"payloadBytes", payloadBytes},
                       {"firstAudioPtsMs", firstAudioMs}, {"lastAudioPtsMs", lastAudioMs},
                       {"firstDecodeObserved", decoding}, {"cancelled", cancelled}};
    if (singleIoContext && firstIoBytes >= 0 && lastIoBytes >= firstIoBytes)
        result["avioBytesBetweenFirstAndLastPacket"] = lastIoBytes - firstIoBytes;
    return result;
}
void armPcmScanGate(int stream, qint64 minimum, qint64 maximum, bool headersOnly)
{
    std::lock_guard lock(gate.mutex);
    gate.stream = stream;
    gate.minimum = minimum; gate.maximum = maximum;
    gate.headersOnly = headersOnly; gate.laterBlocks = 0;
    gate.heldHeader = false;
    gate.heldAtMs = gate.furthestMs = -1;
    gate.released = gate.timedOut = false;
    gate.armed = true;
}
bool waitForPcmScanGate()
{
    std::unique_lock lock(gate.mutex);
    return gate.condition.wait_for(lock, std::chrono::seconds(10), [] { return gate.heldAtMs >= 0; });
}
void releasePcmScanGate()
{
    std::lock_guard lock(gate.mutex);
    gate.released = true;
    gate.condition.notify_all();
}
QJsonObject finishPcmScanGate()
{
    std::lock_guard lock(gate.mutex);
    gate.armed = false;
    return {{"heldAtAudioPtsMs", gate.heldAtMs}, {"furthestAudioPtsMs", gate.furthestMs},
            {"heldHeader", gate.heldHeader}, {"gateTimedOut", gate.timedOut}, {"subsequentBlocks", gate.laterBlocks}};
}
