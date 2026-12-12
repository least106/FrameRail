#pragma once
#include <stdint.h>
#ifdef __cplusplus
extern "C" {
#endif
struct AVFormatContext;
typedef struct FrameRaiMatroskaBlock {
    int stream;
    int size;
    int64_t pts;
    int64_t position;
    int64_t payload;
} FrameRaiMatroskaBlock;

// Only for a separate, freshly opened header reader. A call advances
// at most one media block. Audio/video decoders must use a different reader.
int av_framerai_matroska_next_header(struct AVFormatContext *s, FrameRaiMatroskaBlock *block);
int64_t av_framerai_matroska_cluster(struct AVFormatContext *s, int64_t position);
#ifdef __cplusplus
}
#endif
