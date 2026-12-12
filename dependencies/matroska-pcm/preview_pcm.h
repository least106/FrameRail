/* FrameRai preview reader. Included after resample_audio_window().
 * Native s16le payloads have no codec state. Keep only sparse anchors and
 * recent packet boundaries; the target window alone owns decoded samples. */
#include "framerai_block.h"

typedef struct {
    FrameRaiMatroskaBlock block;
    int64_t sample, cluster;
} header_packet;

enum { HEADER_RECENT = 32, HEADER_ANCHORS = 4096 };
typedef struct header_reader {
    AVFormatContext *scan;
    AVIOContext *payload;
    int (*next_block)(AVFormatContext *, FrameRaiMatroskaBlock *);
    int64_t (*cluster)(AVFormatContext *, int64_t);
    header_packet anchors[HEADER_ANCHORS], recent[HEADER_RECENT], resume;
    int anchors_used, recent_start, recent_count, stream, eof, matching, trace;
    int64_t spacing, floor, end;
} header_reader;

static void close_header_reader(struct header_reader **reader)
{
    header_reader *r = *reader;
    if (r) {
        avformat_close_input(&r->scan);
        avio_closep(&r->payload);
        free(r);
        *reader = NULL;
    }
}

static int supports_header_pcm(producer_avformat self, int rate)
{
    AVFormatContext *ctx = self->audio_format;
    const int i = self->audio_index;
    if (self->header_disabled || !self->seekable || !ctx || ctx == self->video_format
        || !mlt_properties_get_int(MLT_PRODUCER_PROPERTIES(self->parent), "localcut.preview.pcm_index")
        || !ctx->pb || !(ctx->pb->seekable & AVIO_SEEKABLE_NORMAL)
        || (rate != 48000 && rate != 44100) || !ctx->url || !ctx->iformat
        || strcmp(ctx->iformat->name, "matroska,webm") || ctx->nb_streams != 2
        || i < 0 || i > 1 || !self->audio_codec[i]
        || ctx->streams[1-i]->codecpar->codec_type != AVMEDIA_TYPE_VIDEO
        || ctx->streams[1-i]->codecpar->codec_id != AV_CODEC_ID_H264
        || (ctx->streams[1-i]->start_time != 0 && ctx->streams[1-i]->start_time != AV_NOPTS_VALUE)
        || (ctx->start_time != AV_NOPTS_VALUE && ctx->start_time != 0))
        return 0;
    const AVStream *s = ctx->streams[i];
    const AVCodecParameters *p = s->codecpar;
    const char *protocol = avio_find_protocol_name(ctx->url);
    return protocol && !strcmp(protocol, "file") && p->codec_id == AV_CODEC_ID_PCM_S16LE
        && p->sample_rate == 44100 && p->ch_layout.nb_channels == 2
        && (p->ch_layout.order == AV_CHANNEL_ORDER_UNSPEC
            || (p->ch_layout.order == AV_CHANNEL_ORDER_NATIVE && p->ch_layout.u.mask == AV_CH_LAYOUT_STEREO))
        && !p->initial_padding && !p->trailing_padding && s->time_base.num == 1
        && s->time_base.den == 1000 && (s->start_time == 0 || s->start_time == AV_NOPTS_VALUE);
}

static int open_header_reader(producer_avformat self)
{
    header_reader *r = calloc(1, sizeof(*r));
    if (!r) return AVERROR(ENOMEM);
    self->header_reader = r;
    HMODULE dll = GetModuleHandleW(L"avformat-63.dll");
    if (dll) {
        r->next_block = (void *)GetProcAddress(dll, "av_framerai_matroska_next_header");
        r->cluster = (void *)GetProcAddress(dll, "av_framerai_matroska_cluster");
    }
    if (!r->next_block || !r->cluster) return AVERROR(ENOSYS);
    AVFormatContext *original = self->audio_format;
    int ret = avformat_open_input(&r->scan, original->url, original->iformat, NULL);
    if (ret < 0) return ret;
    if (!r->scan->pb || r->scan->pb->buffer_size != 32768
        || r->scan->nb_streams != original->nb_streams) return AVERROR(ENOSYS);
    r->stream = self->audio_index;
    const AVStream *track = r->scan->streams[r->stream];
    if (track->id != original->streams[r->stream]->id || track->codecpar->codec_id != AV_CODEC_ID_PCM_S16LE
        || track->codecpar->sample_rate != 44100 || track->codecpar->ch_layout.nb_channels != 2
        || av_cmp_q(track->time_base, (AVRational){1, 1000})) return AVERROR(ENOSYS);
    r->spacing = 44100;
    r->trace = getenv("FRAMERAI_HEADER_TRACE") != NULL;
    return avio_open2(&r->payload, original->url, AVIO_FLAG_READ, NULL, NULL);
}

static int restore_header_anchor(header_reader *r, const header_packet *anchor)
{
    int64_t result = r->cluster(r->scan, anchor->cluster);
    if (result < 0) return (int)result;
    r->recent_start = r->recent_count = r->eof = 0;
    r->floor = r->end = anchor->sample;
    r->resume = *anchor;
    r->matching = 1;
    return 0;
}

static int add_header(header_reader *r, FrameRaiMatroskaBlock block)
{
    if (block.size <= 0 || block.size % 4 || block.pts < 0) return AVERROR_INVALIDDATA;
    // An unprobed stream may not report its start time. Verify its actual origin.
    if (!r->anchors_used && block.pts != 0) return AVERROR(ENOSYS);
    int64_t sample = av_rescale(block.pts, 44100, 1000);
    if (r->matching) {
        if (block.position < r->resume.block.position) return 0;
        if (block.position != r->resume.block.position || block.pts != r->resume.block.pts
            || block.size != r->resume.block.size) return AVERROR_INVALIDDATA;
        sample = r->resume.sample;
        r->matching = 0;
    } else if (r->recent_count) {
        if (llabs(sample - r->end) <= 45) sample = r->end;
        else if (sample < r->end) return AVERROR(ENOSYS);
    }
    header_packet packet = {block, sample, r->cluster(r->scan, -1)};
    if (packet.cluster < 0 || sample > INT64_MAX - block.size / 4) return AVERROR_INVALIDDATA;
    if (!r->anchors_used || sample - r->anchors[r->anchors_used - 1].sample >= r->spacing) {
        if (r->anchors_used == HEADER_ANCHORS) {
            for (int i = 1; i < HEADER_ANCHORS/2; ++i) r->anchors[i] = r->anchors[i * 2];
            r->anchors_used /= 2;
            r->spacing *= 2;
        }
        r->anchors[r->anchors_used++] = packet;
    }
    if (r->recent_count == HEADER_RECENT) {
        const header_packet *old = &r->recent[r->recent_start];
        r->floor = old->sample + old->block.size / 4;
        r->recent_start = (r->recent_start + 1) % HEADER_RECENT;
        --r->recent_count;
    }
    r->recent[(r->recent_start + r->recent_count++) % HEADER_RECENT] = packet;
    r->end = sample + block.size / 4;
    return 0;
}

static int header_window(producer_avformat self, int64_t start, int count, uint8_t *native,
                         int *available, pcm_window *silence)
{
    header_reader *r = self->header_reader;
    const int64_t end = start + count;
    if (r->anchors_used && (start < r->floor || start > r->end + r->spacing)) {
        int i = r->anchors_used - 1;
        while (i > 0 && r->anchors[i].sample > start) --i;
        if (start < r->floor || r->anchors[i].sample > r->end) {
            int ret = restore_header_anchor(r, &r->anchors[i]);
            if (ret < 0) return ret;
        }
    }
    while ((r->matching || r->end < end) && !r->eof) {
        if (audio_seek_cancelled(self)) return AVERROR_EXIT;
        FrameRaiMatroskaBlock block;
        int ret = r->next_block(r->scan, &block);
        if (ret == AVERROR_EOF && !r->matching) { r->eof = 1; break; }
        if (ret < 0) return ret;
        if (r->trace)
            av_log(r->scan, AV_LOG_DEBUG, "framerai_header stream=%d, pts=%" PRId64 ", size=%d\n",
                   block.stream, block.pts, block.size);
        if (block.stream == r->stream && (ret = add_header(r, block)) < 0) return ret;
    }
    if (audio_seek_cancelled(self)) return AVERROR_EXIT;
    *available = r->eof ? (int)av_clip64(r->end - start, 0, count) : count;
    if (start < r->floor && (r->anchors[0].sample == 0 || start >= r->anchors[0].sample))
        return AVERROR_INVALIDDATA;
    int64_t covered = start;
    for (int i = 0; i < r->recent_count; ++i) {
        const header_packet *p = &r->recent[(r->recent_start + i) % HEADER_RECENT];
        int64_t lo = FFMAX(start, p->sample), hi = FFMIN(end, p->sample + p->block.size / 4);
        if (hi <= lo) continue;
        if (silence && covered < lo)
            silence->gaps[silence->count++] = (pcm_gap){covered, lo};
        covered = hi;
        int size = (int)(hi - lo) * 4;
        int64_t offset = p->block.payload + (lo - p->sample) * 4;
        if (avio_seek(r->payload, offset, SEEK_SET) != offset
            || avio_read(r->payload, native + (lo - start) * 4, size) != size) return AVERROR(EIO);
    }
    if (silence && covered < end)
        silence->gaps[silence->count++] = (pcm_gap){covered, end};
    return 0;
}

static int get_header_audio(producer_avformat self, mlt_frame frame, int position, double fps,
                            int rate, void **out, mlt_audio_format *format, int *channels, int *samples)
{
    if (!self->header_reader) {
        int ret = open_header_reader(self);
        if (ret < 0) return ret;
    }
    int64_t first = mlt_audio_calculate_samples_to_position(fps, 44100, position);
    int64_t last = mlt_audio_calculate_samples_to_position(fps, 44100, position + 1);
    int period = 44100 / av_gcd(44100, rate);
    int64_t start = rate == 44100 ? first : FFMAX(0, first - 64) / period * period;
    int64_t end = rate == 44100 ? last : (last + 64 + period - 1) / period * period;
    if (first < 0 || end <= start || end-start > 44100) return AVERROR(ENOSYS);
    int count = (int)(end-start), available = 0;
    uint8_t *native = mlt_pool_alloc(count * 4);
    if (!native) return AVERROR(ENOMEM);
    memset(native, 0, count * 4);
    // N disjoint packet spans leave at most N+1 gaps, including the two ends.
    // Gap boundaries come from timestamps, so legitimate silent PCM retains
    // the same filter response as sequential resampling.
    pcm_gap gaps[HEADER_RECENT + 1];
    pcm_window silence = {.gaps = gaps};
    int ret = header_window(self, start, count, native, &available, rate == 44100 ? NULL : &silence);
    if (ret < 0) { mlt_pool_release(native); return ret; }
    int output = mlt_audio_calculate_frame_samples(fps, rate, position);
    mlt_audio_format delivery = mlt_audio_s16;
    void *pcm = native;
    if (rate != 44100) {
        delivery = mlt_audio_f32le;
        pcm = mlt_pool_alloc(output * 2 * sizeof(float));
        const int64_t output_first = mlt_audio_calculate_samples_to_position(fps, rate, position);
        const int offset = output_first - av_rescale(start, rate, 44100);
        if (!pcm || resample_audio_window(self->audio_codec[self->audio_index], native,
                  available, count, rate, offset, pcm, output, 2)) ret = AVERROR(EIO);
        else if (silence.count)
            silence_resampled_gaps(&silence, pcm, output_first, output, 2, 44100, rate);
        mlt_pool_release(native);
    }
    if (ret < 0 || audio_seek_cancelled(self)) {
        if (pcm) mlt_pool_release(pcm);
        return ret < 0 ? ret : AVERROR_EXIT;
    }
    *format = delivery; *samples = output; *channels = 2; *out = pcm;
    mlt_frame_set_audio(frame, pcm, delivery, mlt_audio_format_size(delivery, output, 2), mlt_pool_release);
    mlt_properties_set(MLT_FRAME_PROPERTIES(frame), "channel_layout", "stereo");
    return 0;
}
