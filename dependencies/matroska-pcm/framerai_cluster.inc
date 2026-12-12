/* Used only by the private, dedicated header reader. Restore the EBML
 * parser at a cluster previously observed by that same reader. */
int64_t av_framerai_matroska_cluster(AVFormatContext *s, int64_t position)
{
    if (!s || !s->iformat || strcmp(s->iformat->name, "matroska,webm") || !s->pb)
        return AVERROR(EINVAL);
    MatroskaDemuxContext *m = s->priv_data;
    if (position < 0)
        return m->current_cluster.pos;
    if (!m->header_file_end || position >= m->header_file_end || m->header_probe)
        return AVERROR_INVALIDDATA;
    int ret = matroska_reset_status(m, 0, position);
    if (ret < 0)
        return ret;
    m->done = 0;
    m->current_cluster.timecode = UINT64_MAX;
    return position;
}
