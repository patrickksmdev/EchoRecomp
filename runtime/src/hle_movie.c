// HLE movie::Decoder (subsdk0) powered by FFmpeg libavcodec (VP9).
// Handles CRIWARE Sofdec2 (.usm) VP9 video streams used by Final Fantasy Resonance
// for the opening cutscene (MV_Opening_vp9.usm), title background (MV_Title_vp9.usm),
// and in-game event movies.

#include "hle.h"
#include <libavcodec/avcodec.h>
#include <libavutil/imgutils.h>
#include <libswscale/swscale.h>
#include <pthread.h>
#include <stdlib.h>
#include <string.h>

extern void hle_os_signal_event_addr(uint64_t addr);

#define MOVIE_OK            0x0000
#define MOVIE_ERROR         0x1000
#define MOVIE_EOS           0x2000
#define MOVIE_TRY_AGAIN     0x5003

#define MOVIE_FLAG_EOS      4u

#define NUM_IN_BUFS         8
#define NUM_OUT_BUFS        8
#define INITIAL_IN_CAP      (2u * 1024u * 1024u)

// movie::DecoderOutputFormat (Switch SDK)
// 1 = NV12, 2 = ABGR (RGBA), 3 = RGB, 4 = I420
#define FMT_NV12            1
#define FMT_ABGR            2

typedef struct {
    uint8_t *data;
    size_t cap;
} MovieInBuf;

typedef struct {
    uint8_t *data;
    size_t cap;
    size_t size;
    int64_t pts_us;
    uint32_t flags;
} MovieOutBuf;

typedef struct {
    pthread_mutex_t lock;
    int decoder_type;
    int out_fmt;
    int mode;
    int priority;
    int started;
    int last_err;

    int width;
    int height;
    int stride;
    int slice_height;
    int format_sent;

    uint64_t ev_input;
    uint64_t ev_output;
    uint64_t ev_format;
    uint64_t ev_error;

    AVCodecContext *ctx;
    AVPacket *pkt;
    AVFrame *frame;
    struct SwsContext *sws;
    int sws_w, sws_h, sws_src_fmt, sws_dst_fmt;

    MovieInBuf in_bufs[NUM_IN_BUFS];
    int free_in[NUM_IN_BUFS];
    int free_in_head, free_in_tail, free_in_cnt;

    MovieOutBuf out_bufs[NUM_OUT_BUFS];
    int free_out[NUM_OUT_BUFS];
    int free_out_head, free_out_tail, free_out_cnt;
    int ready_out[NUM_OUT_BUFS];
    int ready_out_head, ready_out_tail, ready_out_cnt;
} MovieDecoder;

static void q_push(int *q, int *tail, int *cnt, int max, int val) {
    if (*cnt >= max) return;
    q[*tail] = val;
    *tail = (*tail + 1) % max;
    (*cnt)++;
}

static int q_pop(int *q, int *head, int *cnt, int max) {
    if (*cnt <= 0) return -1;
    int val = q[*head];
    *head = (*head + 1) % max;
    (*cnt)--;
    return val;
}

static int align16(int v) { return (v + 15) & ~15; }

static void call_media_set_int32(Cpu *caller, uint64_t media_data, const char *key, int32_t val) {
    static uint64_t fn = 0;
    static int looked = 0;
    if (!looked) {
        looked = 1;
        fn = loader_find_symbol("_ZN5movie9MediaData8SetInt32EPKci");
    }
    if (!fn || !media_data) return;
    Cpu sub = *caller;
    sub.x[0] = media_data;
    sub.x[1] = (uint64_t)(uintptr_t)key;
    sub.x[2] = (uint64_t)(uint32_t)val;
    sub.x[30] = 0;
    sub.pc = fn;
    rt_dispatch(&sub);
}

static int call_media_find_int32(Cpu *caller, uint64_t media_data, const char *key, int32_t *out) {
    static uint64_t fn = 0;
    static int looked = 0;
    if (!looked) {
        looked = 1;
        fn = loader_find_symbol("_ZNK5movie9MediaData9FindInt32EPKcPi");
    }
    if (!fn || !media_data || !out) return 0;
    Cpu sub = *caller;
    sub.x[0] = media_data;
    sub.x[1] = (uint64_t)(uintptr_t)key;
    sub.x[2] = (uint64_t)(uintptr_t)out;
    sub.x[30] = 0;
    sub.pc = fn;
    rt_dispatch(&sub);
    return (sub.x[0] & 1u) != 0;
}

static size_t calc_out_frame_size(const MovieDecoder *d) {
    int s = d->stride > 0 ? d->stride : align16(d->width ? d->width : 1920);
    int sh = d->slice_height > 0 ? d->slice_height : align16(d->height ? d->height : 1080);
    if (d->out_fmt == FMT_ABGR) return (size_t)s * (size_t)sh * 4u;
    return (size_t)s * (size_t)sh * 3u / 2u; // NV12 default
}

static void ensure_out_buf_cap(MovieOutBuf *ob, size_t need) {
    if (ob->cap >= need && ob->data) return;
    free(ob->data);
    ob->data = (uint8_t *)calloc(1, need ? need : 1);
    ob->cap = need;
}

static void decoder_close_codec(MovieDecoder *d) {
    if (d->sws) {
        sws_freeContext(d->sws);
        d->sws = NULL;
    }
    if (d->ctx) {
        avcodec_free_context(&d->ctx);
        d->ctx = NULL;
    }
}

static int decoder_open_codec(MovieDecoder *d) {
    decoder_close_codec(d);
    enum AVCodecID cid = AV_CODEC_ID_VP9;
    // Switch movie::DecoderType: 1=H264, 2=VP8, 3=VP9
    if (d->decoder_type == 1) cid = AV_CODEC_ID_H264;
    else if (d->decoder_type == 2) cid = AV_CODEC_ID_VP8;
    const AVCodec *codec = avcodec_find_decoder(cid);
    if (!codec) {
        LOG("[movie] codec id %d not found!\n", (int)cid);
        return -1;
    }
    d->ctx = avcodec_alloc_context3(codec);
    if (!d->ctx) return -1;
    d->ctx->thread_count = 4;
    d->ctx->thread_type = FF_THREAD_FRAME;
    d->ctx->width = d->width;
    d->ctx->height = d->height;
    if (avcodec_open2(d->ctx, codec, NULL) < 0) {
        LOG("[movie] avcodec_open2 failed for codec %d\n", (int)cid);
        avcodec_free_context(&d->ctx);
        return -1;
    }
    LOG("[movie] opened %s decoder (%dx%d, out_fmt=%d)\n", codec->name, d->width, d->height, d->out_fmt);
    return 0;
}

static void decoder_reset_queues(MovieDecoder *d) {
    d->free_in_head = d->free_in_tail = d->free_in_cnt = 0;
    for (int i = 0; i < NUM_IN_BUFS; i++) q_push(d->free_in, &d->free_in_tail, &d->free_in_cnt, NUM_IN_BUFS, i);
    d->free_out_head = d->free_out_tail = d->free_out_cnt = 0;
    for (int i = 0; i < NUM_OUT_BUFS; i++) q_push(d->free_out, &d->free_out_tail, &d->free_out_cnt, NUM_OUT_BUFS, i);
    d->ready_out_head = d->ready_out_tail = d->ready_out_cnt = 0;
}

static MovieDecoder *decoder_create(int type, int out_fmt, int mode, int priority) {
    MovieDecoder *d = (MovieDecoder *)calloc(1, sizeof(MovieDecoder));
    pthread_mutex_init(&d->lock, NULL);
    d->decoder_type = type;
    d->out_fmt = out_fmt;
    d->mode = mode;
    d->priority = priority;
    d->pkt = av_packet_alloc();
    d->frame = av_frame_alloc();
    for (int i = 0; i < NUM_IN_BUFS; i++) {
        d->in_bufs[i].data = (uint8_t *)calloc(1, INITIAL_IN_CAP + AV_INPUT_BUFFER_PADDING_SIZE);
        d->in_bufs[i].cap = INITIAL_IN_CAP;
    }
    decoder_reset_queues(d);
    LOG("[movie] Decoder::Decoder(type=%d, outFmt=%d, mode=%d, prio=%d)\n",
        type, out_fmt, mode, priority);
    return d;
}

static void defer_free_out_buf(uint8_t *p) {
    // Keep recently freed output buffers alive briefly so a render thread finishing a row memcpy
    // across a MV_Title -> MV_Opening transition never hits use-after-free.
    if (!p) return;
    static pthread_mutex_t s_lock = PTHREAD_MUTEX_INITIALIZER;
    static uint8_t *s_ring[16];
    static int s_idx = 0;
    pthread_mutex_lock(&s_lock);
    uint8_t *old = s_ring[s_idx];
    s_ring[s_idx] = p;
    s_idx = (s_idx + 1) & 15;
    pthread_mutex_unlock(&s_lock);
    free(old);
}

static void decoder_destroy(MovieDecoder *d) {
    if (!d) return;
    decoder_close_codec(d);
    if (d->pkt) av_packet_free(&d->pkt);
    if (d->frame) av_frame_free(&d->frame);
    for (int i = 0; i < NUM_IN_BUFS; i++) free(d->in_bufs[i].data);
    for (int i = 0; i < NUM_OUT_BUFS; i++) defer_free_out_buf(d->out_bufs[i].data);
    pthread_mutex_destroy(&d->lock);
    free(d);
}

static void convert_and_store_frame(MovieDecoder *d, AVFrame *f, int *fmt_changed_out) {
    int w = f->width;
    int h = f->height;
    int stride = align16(w);
    int slice_h = align16(h);
    if (w != d->width || h != d->height || !d->format_sent) {
        d->width = w;
        d->height = h;
        d->stride = stride;
        d->slice_height = slice_h;
        d->format_sent = 1;
        *fmt_changed_out = 1;
    }
    int oi = q_pop(d->free_out, &d->free_out_head, &d->free_out_cnt, NUM_OUT_BUFS);
    if (oi < 0) {
        // Recycle oldest ready frame so video keeps moving smoothly
        oi = q_pop(d->ready_out, &d->ready_out_head, &d->ready_out_cnt, NUM_OUT_BUFS);
        if (oi < 0) {
            static int s_drop = 0;
            if (s_drop < 10) { s_drop++; LOG("[movie] WARN: dropped frame (all %d out bufs held)\n", NUM_OUT_BUFS); }
            return;
        }
    }
    MovieOutBuf *ob = &d->out_bufs[oi];
    size_t need = calc_out_frame_size(d);
    ensure_out_buf_cap(ob, need);

    enum AVPixelFormat dst_fmt = (d->out_fmt == FMT_ABGR) ? AV_PIX_FMT_RGBA : AV_PIX_FMT_NV12;
    if (!d->sws || d->sws_w != w || d->sws_h != h || d->sws_src_fmt != f->format || d->sws_dst_fmt != dst_fmt) {
        if (d->sws) sws_freeContext(d->sws);
        d->sws = sws_getContext(w, h, (enum AVPixelFormat)f->format,
                                w, h, dst_fmt,
                                SWS_BILINEAR, NULL, NULL, NULL);
        d->sws_w = w;
        d->sws_h = h;
        d->sws_src_fmt = f->format;
        d->sws_dst_fmt = dst_fmt;
    }
    if (d->sws) {
        uint8_t *dst_data[4] = {0};
        int dst_linesize[4] = {0};
        if (dst_fmt == AV_PIX_FMT_RGBA) {
            dst_data[0] = ob->data;
            dst_linesize[0] = stride * 4;
        } else {
            dst_data[0] = ob->data;
            dst_data[1] = ob->data + (size_t)stride * (size_t)slice_h;
            dst_linesize[0] = stride;
            dst_linesize[1] = stride;
        }
        sws_scale(d->sws, (const uint8_t *const *)f->data, f->linesize, 0, h, dst_data, dst_linesize);
    }
    ob->size = need;
    ob->pts_us = f->pts != AV_NOPTS_VALUE ? f->pts : 0;
    ob->flags = 0;
    q_push(d->ready_out, &d->ready_out_tail, &d->ready_out_cnt, NUM_OUT_BUFS, oi);
}

static void write_format_mediadata(Cpu *c, MovieDecoder *d, uint64_t out_md) {
    if (!out_md) return;
    int w = d->width ? d->width : 1920;
    int h = d->height ? d->height : 1080;
    int stride = d->stride ? d->stride : align16(w);
    int slice_h = d->slice_height ? d->slice_height : align16(h);
    // Android Stagefright color format constants: NV12 (YUV420SemiPlanar) = 21, RGBA = 0x7f000002
    int color = (d->out_fmt == FMT_ABGR) ? 0x7f000002 : 21;
    call_media_set_int32(c, out_md, "width", w);
    call_media_set_int32(c, out_md, "height", h);
    call_media_set_int32(c, out_md, "stride", stride);
    call_media_set_int32(c, out_md, "slice-height", slice_h);
    call_media_set_int32(c, out_md, "color-format", color);
    call_media_set_int32(c, out_md, "nv12-y-offset", 0);
    call_media_set_int32(c, out_md, "nv12-y-stride", stride);
    call_media_set_int32(c, out_md, "nv12-uv-offset", stride * slice_h);
    call_media_set_int32(c, out_md, "nv12-uv-stride", stride);
    call_media_set_int32(c, out_md, "crop-left", 0);
    call_media_set_int32(c, out_md, "crop-top", 0);
    call_media_set_int32(c, out_md, "crop-right", w - 1);
    call_media_set_int32(c, out_md, "crop-bottom", h - 1);
}

int hle_movie_dispatch(uint64_t pc, Cpu *c) {
    if (pc < 0x7100124684ull || pc > 0x71001248b0ull) return 0;

    // Constructor: movie::Decoder(type, outFmt, mode, priority)
    if (pc == 0x7100124684ull) {
        uint64_t vt = LD64(0x7100543000ull + 0xa98ull) + 0x10ull;
        MovieDecoder *d = decoder_create((int)c->x[1], (int)c->x[2], (int)c->x[3], (int)c->x[4]);
        ST64(c->x[0], vt);
        ST64(c->x[0] + 8ull, (uint64_t)(uintptr_t)d);
        return 1;
    }

    MovieDecoder *d = c->x[0] ? (MovieDecoder *)(uintptr_t)LD64(c->x[0] + 8ull) : NULL;

    // ~Decoder()
    if (pc == 0x7100124704ull || pc == 0x710012474cull) {
        if (d) {
            decoder_destroy(d);
            ST64(c->x[0] + 8ull, 0ull);
        }
        return 1;
    }

    if (!d) {
        c->x[0] = MOVIE_ERROR;
        return 1;
    }

    switch (pc) {
    case 0x7100124770ull: { // Configure(MediaData* format)
        uint64_t fmt = c->x[1];
        int32_t w = 0, h = 0;
        call_media_find_int32(c, fmt, "width", &w);
        call_media_find_int32(c, fmt, "height", &h);
        pthread_mutex_lock(&d->lock);
        if (w > 0) d->width = w;
        if (h > 0) d->height = h;
        d->stride = align16(d->width ? d->width : 1920);
        d->slice_height = align16(d->height ? d->height : 1080);
        d->format_sent = 0;
        int rc = decoder_open_codec(d);
        pthread_mutex_unlock(&d->lock);
        c->x[0] = (rc == 0) ? MOVIE_OK : MOVIE_ERROR;
        return 1;
    }
    case 0x7100124784ull: { // RegisterClientEvents(DecoderEvents* events)
        uint64_t ev = c->x[1];
        pthread_mutex_lock(&d->lock);
        if (ev) {
            d->ev_input = LD64(ev + 0);
            d->ev_output = LD64(ev + 8);
            d->ev_format = LD64(ev + 16);
            d->ev_error = LD64(ev + 24);
        }
        pthread_mutex_unlock(&d->lock);
        c->x[0] = MOVIE_OK;
        return 1;
    }
    case 0x7100124810ull: { // vt+0x20: GetOutputFormat(MediaData* out)
        uint64_t out_md = c->x[1];
        pthread_mutex_lock(&d->lock);
        MovieDecoder snap = *d;
        pthread_mutex_unlock(&d->lock);
        write_format_mediadata(c, &snap, out_md);
        c->x[0] = MOVIE_OK;
        return 1;
    }
    case 0x7100124798ull: { // vt+0x28: Start()
        uint64_t ev_in = 0;
        pthread_mutex_lock(&d->lock);
        if (!d->ctx) decoder_open_codec(d);
        d->started = 1;
        decoder_reset_queues(d);
        ev_in = d->ev_input;
        pthread_mutex_unlock(&d->lock);
        if (ev_in) hle_os_signal_event_addr(ev_in);
        c->x[0] = MOVIE_OK;
        return 1;
    }
    case 0x71001247acull: // vt+0x30: Stop()
    case 0x71001247c0ull: { // vt+0x38: Reset()
        pthread_mutex_lock(&d->lock);
        d->started = 0;
        if (d->ctx) avcodec_flush_buffers(d->ctx);
        decoder_reset_queues(d);
        pthread_mutex_unlock(&d->lock);
        c->x[0] = MOVIE_OK;
        return 1;
    }
    case 0x71001247d4ull: { // vt+0x40: Flush()
        uint64_t ev_in = 0;
        pthread_mutex_lock(&d->lock);
        if (d->ctx) avcodec_flush_buffers(d->ctx);
        decoder_reset_queues(d);
        ev_in = d->ev_input;
        pthread_mutex_unlock(&d->lock);
        if (ev_in) hle_os_signal_event_addr(ev_in);
        c->x[0] = MOVIE_OK;
        return 1;
    }
    case 0x7100124860ull: { // vt+0x48: AcquireInputBufferIndex(int* index, int* remaining)
        uint64_t idx_p = c->x[1], rem_p = c->x[2];
        pthread_mutex_lock(&d->lock);
        int idx = q_pop(d->free_in, &d->free_in_head, &d->free_in_cnt, NUM_IN_BUFS);
        int rem = d->free_in_cnt;
        pthread_mutex_unlock(&d->lock);
        if (idx < 0) {
            c->x[0] = MOVIE_TRY_AGAIN;
            return 1;
        }
        if (idx_p) ST32(idx_p, (uint32_t)idx);
        if (rem_p) ST32(rem_p, (uint32_t)rem);
        c->x[0] = MOVIE_OK;
        return 1;
    }
    case 0x7100124874ull: { // vt+0x50: GetInputBuffer(int index, Buffer* out)
        int idx = (int)c->x[1];
        uint64_t out_b = c->x[2];
        if (idx < 0 || idx >= NUM_IN_BUFS || !out_b) {
            c->x[0] = MOVIE_ERROR;
            return 1;
        }
        pthread_mutex_lock(&d->lock);
        uint8_t *base = d->in_bufs[idx].data;
        size_t cap = d->in_bufs[idx].cap;
        pthread_mutex_unlock(&d->lock);
        ST32(out_b + 0x00, 0);
        ST32(out_b + 0x04, (uint32_t)cap);
        ST64(out_b + 0x18, (uint64_t)cap);
        ST64(out_b + 0x28, (uint64_t)(uintptr_t)base);
        c->x[0] = MOVIE_OK;
        return 1;
    }
    case 0x71001247e8ull: { // vt+0x58: SendInputBufferForDecode(idx, off, size, time_us, flags)
        int idx = (int)c->x[1];
        int off = (int)c->x[2];
        int sz = (int)c->x[3];
        int64_t pts = (int64_t)c->x[4];
        uint32_t flags = (uint32_t)c->x[5];
        if (idx < 0 || idx >= NUM_IN_BUFS) {
            c->x[0] = MOVIE_ERROR;
            return 1;
        }
        uint64_t ev_in = 0, ev_out = 0, ev_fmt = 0;
        int got_out = 0, fmt_changed = 0;
        pthread_mutex_lock(&d->lock);
        if (!d->ctx) decoder_open_codec(d);
        if (d->ctx && sz > 0 && off >= 0 && (size_t)(off + sz) <= d->in_bufs[idx].cap) {
            memset(d->in_bufs[idx].data + off + sz, 0, AV_INPUT_BUFFER_PADDING_SIZE);
            av_packet_unref(d->pkt);
            d->pkt->data = d->in_bufs[idx].data + off;
            d->pkt->size = sz;
            d->pkt->pts = pts;
            int sr = avcodec_send_packet(d->ctx, d->pkt);
            if (sr == AVERROR(EAGAIN)) {
                while (avcodec_receive_frame(d->ctx, d->frame) == 0) {
                    convert_and_store_frame(d, d->frame, &fmt_changed);
                    got_out = 1;
                    av_frame_unref(d->frame);
                }
                sr = avcodec_send_packet(d->ctx, d->pkt);
            }
            if (sr == 0) {
                while (avcodec_receive_frame(d->ctx, d->frame) == 0) {
                    convert_and_store_frame(d, d->frame, &fmt_changed);
                    got_out = 1;
                    av_frame_unref(d->frame);
                }
            } else {
                static int s_err = 0;
                if (s_err < 10) { s_err++; LOG("[movie] WARN: avcodec_send_packet err=%d sz=%d\n", sr, sz); }
            }
        } else if (sz > 0 && (off < 0 || (size_t)(off + sz) > d->in_bufs[idx].cap)) {
            static int s_ovf = 0;
            if (s_ovf < 10) { s_ovf++; LOG("[movie] WARN: packet too big off=%d sz=%d cap=%zu\n", off, sz, d->in_bufs[idx].cap); }
        }
        if (flags & MOVIE_FLAG_EOS) {
            if (d->ctx) {
                avcodec_send_packet(d->ctx, NULL);
                while (avcodec_receive_frame(d->ctx, d->frame) == 0) {
                    convert_and_store_frame(d, d->frame, &fmt_changed);
                    got_out = 1;
                    av_frame_unref(d->frame);
                }
            }
            int oi = q_pop(d->free_out, &d->free_out_head, &d->free_out_cnt, NUM_OUT_BUFS);
            if (oi >= 0) {
                d->out_bufs[oi].size = 0;
                d->out_bufs[oi].pts_us = pts;
                d->out_bufs[oi].flags = MOVIE_FLAG_EOS;
                q_push(d->ready_out, &d->ready_out_tail, &d->ready_out_cnt, NUM_OUT_BUFS, oi);
                got_out = 1;
            }
        }
        q_push(d->free_in, &d->free_in_tail, &d->free_in_cnt, NUM_IN_BUFS, idx);
        ev_in = (d->free_in_cnt > 0) ? d->ev_input : 0;
        ev_out = (d->ready_out_cnt > 0 || got_out) ? d->ev_output : 0;
        ev_fmt = fmt_changed ? d->ev_format : 0;
        pthread_mutex_unlock(&d->lock);
        if (ev_fmt) hle_os_signal_event_addr(ev_fmt);
        if (ev_out) hle_os_signal_event_addr(ev_out);
        if (ev_in) hle_os_signal_event_addr(ev_in);
        c->x[0] = MOVIE_OK;
        return 1;
    }
    case 0x7100124824ull: { // vt+0x60: AcquireOutputBufferIndex(idx, time_us, flags, remaining)
        uint64_t idx_p = c->x[1], ts_p = c->x[2], fl_p = c->x[3], rem_p = c->x[4];
        pthread_mutex_lock(&d->lock);
        int oi = q_pop(d->ready_out, &d->ready_out_head, &d->ready_out_cnt, NUM_OUT_BUFS);
        int64_t pts = 0;
        uint32_t fl = 0;
        int rem = d->ready_out_cnt;
        if (oi >= 0) {
            pts = d->out_bufs[oi].pts_us;
            fl = d->out_bufs[oi].flags;
        }
        pthread_mutex_unlock(&d->lock);
        if (oi < 0) {
            c->x[0] = MOVIE_TRY_AGAIN;
            return 1;
        }
        if (idx_p) ST32(idx_p, (uint32_t)oi);
        if (ts_p) ST64(ts_p, (uint64_t)pts);
        if (fl_p) ST32(fl_p, fl);
        if (rem_p) ST32(rem_p, (uint32_t)rem);
        c->x[0] = MOVIE_OK;
        return 1;
    }
    case 0x710012484cull:   // vt+0x68: GetOutputBuffer(index, Buffer* out)
    case 0x710012489cull: { // vt+0x88: GetOutputBuffer(index, Buffer* out, MediaData* format)
        int oi = (int)c->x[1];
        uint64_t out_b = c->x[2];
        uint64_t out_md = (pc == 0x710012489cull) ? c->x[3] : 0;
        if (oi < 0 || oi >= NUM_OUT_BUFS || !out_b) {
            c->x[0] = MOVIE_ERROR;
            return 1;
        }
        pthread_mutex_lock(&d->lock);
        MovieOutBuf *ob = &d->out_bufs[oi];
        uint8_t *base = ob->data;
        size_t sz = ob->size;
        size_t cap = ob->cap;
        int64_t pts = ob->pts_us;
        MovieDecoder snap = *d;
        pthread_mutex_unlock(&d->lock);
        uint64_t game_base = LD64(out_b + 0x28);
        size_t game_cap = (size_t)LD64(out_b + 0x18);
        if (game_base && game_cap) {
            // Copy into the game-supplied buffer instead of overwriting its pointer
            size_t n = sz < game_cap ? sz : game_cap;
            if (base && n) memcpy((void *)(uintptr_t)game_base, base, n);
            ST32(out_b + 0x00, 0);
            ST32(out_b + 0x04, (uint32_t)n);
            ST64(out_b + 0x20, (uint64_t)pts);
        } else {
            ST32(out_b + 0x00, 0);
            ST32(out_b + 0x04, (uint32_t)sz);
            ST64(out_b + 0x18, (uint64_t)cap);
            ST64(out_b + 0x20, (uint64_t)pts);
            ST64(out_b + 0x28, (uint64_t)(uintptr_t)base);
        }
        if (out_md) write_format_mediadata(c, &snap, out_md);
        c->x[0] = MOVIE_OK;
        return 1;
    }
    case 0x7100124838ull: { // vt+0x70: GetOutputBufferSize(int* size, int* count)
        uint64_t sz_p = c->x[1], cnt_p = c->x[2];
        pthread_mutex_lock(&d->lock);
        size_t sz = calc_out_frame_size(d);
        pthread_mutex_unlock(&d->lock);
        if (sz_p) ST32(sz_p, (uint32_t)sz);
        if (cnt_p) ST32(cnt_p, NUM_OUT_BUFS);
        c->x[0] = MOVIE_OK;
        return 1;
    }
    case 0x71001247fcull: { // vt+0x78: ReleaseOutputBufferIndex(int index)
        int oi = (int)c->x[1];
        if (oi >= 0 && oi < NUM_OUT_BUFS) {
            uint64_t ev_out = 0;
            pthread_mutex_lock(&d->lock);
            q_push(d->free_out, &d->free_out_tail, &d->free_out_cnt, NUM_OUT_BUFS, oi);
            if (d->ready_out_cnt > 0) ev_out = d->ev_output;
            pthread_mutex_unlock(&d->lock);
            if (ev_out) hle_os_signal_event_addr(ev_out);
        }
        c->x[0] = MOVIE_OK;
        return 1;
    }
    case 0x7100124888ull: // GetLastError()
        c->x[0] = (uint64_t)(uint32_t)d->last_err;
        return 1;
    case 0x71001248b0ull: { // GetOutputBufferFormat(int index, MediaData* format)
        uint64_t out_md = c->x[2];
        pthread_mutex_lock(&d->lock);
        MovieDecoder snap = *d;
        pthread_mutex_unlock(&d->lock);
        write_format_mediadata(c, &snap, out_md);
        c->x[0] = MOVIE_OK;
        return 1;
    }
    default:
        return 0;
    }
}
