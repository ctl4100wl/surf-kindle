#include "decoder.h"

#include <libavcodec/avcodec.h>
#include <pthread.h>
#include <stdlib.h>
#include <string.h>
#include <time.h>

#define DEC_QUEUE_CAP 6
#define DEC_MAX_AU_BYTES (1024 * 1024)

typedef struct au_slot {
    uint8_t *data;
    size_t len;
    size_t cap;
    uint32_t generation;
    uint32_t sequence;
    uint32_t source_sequence;
    bool is_idr;
    bool reset_before;
} au_slot_t;

struct surf_decoder {
    AVCodecContext *avctx;
    AVFrame *avframe;
    AVPacket *avpkt;

    surf_media_policy_t policy;
    bool fast_mode;
    surf_keyframe_req_fn on_req_keyframe;
    void *user_data;

    /* Bounded FIFO queue between WS ingress thread and decode thread */
    au_slot_t queue[DEC_QUEUE_CAP];
    int q_head;
    int q_tail;
    int q_count;

    /* Latest decoded Y8 frame */
    uint8_t *latest_y;
    size_t latest_cap;
    int latest_w;
    int latest_h;
    uint32_t latest_gen;
    uint32_t latest_src_seq;
    uint64_t latest_id;

    /* Stats */
    uint64_t decoded_frames;
    uint64_t dropped_packets;
    uint32_t decode_errors;
    double ema_decode_ms;

    pthread_t thread;
    pthread_mutex_t mu;
    pthread_cond_t cv;
    bool running;
    bool pending_flush;
};

static uint8_t g_lut_mpeg[256];
static uint8_t g_lut_jpeg[256];
static bool g_lut_ready = false;

static void init_eink_luts(void) {
    if (g_lut_ready) return;
    for (int i = 0; i < 256; i++) {
        /* Standard H.264 TV/Limited range [16..235] -> Full E-Ink [0..255]
         * with slight white/black snap to eliminate H.264 quantization haze */
        int m = ((i - 16) * 255 + 109) / 219;
        if (m < 4) m = 0;
        else if (m > 248) m = 255;
        g_lut_mpeg[i] = (uint8_t)m;

        /* Full range (JPEG) with gentle white/black snap for e-ink clarity */
        int j = i;
        if (j < 4) j = 0;
        else if (j > 248) j = 255;
        g_lut_jpeg[i] = (uint8_t)j;
    }
    g_lut_ready = true;
}

static double now_ms(void) {
    struct timespec ts;
    clock_gettime(CLOCK_MONOTONIC, &ts);
    return (double)ts.tv_sec * 1000.0 + (double)ts.tv_nsec / 1e6;
}

static bool open_avcodec(surf_decoder_t *dec) {
    const AVCodec *codec = avcodec_find_decoder(AV_CODEC_ID_H264);
    if (!codec) return false;

    dec->avctx = avcodec_alloc_context3(codec);
    if (!dec->avctx) return false;

    /* E-INK ULTRA OPTIMIZATION:
     * AV_CODEC_FLAG_GRAY skips U/V chroma decoding completely (~25-30% faster on A53)
     * and yields the exact 8-bit luminance Y plane needed by Carta 1200! */
    dec->avctx->flags |= AV_CODEC_FLAG_GRAY | AV_CODEC_FLAG_LOW_DELAY;
    dec->avctx->flags2 |= AV_CODEC_FLAG2_FAST;
    dec->avctx->thread_count = 2; /* Dual-core Cortex-A53 */
    dec->avctx->thread_type = FF_THREAD_SLICE;
    dec->avctx->skip_loop_filter = dec->fast_mode ? AVDISCARD_NONREF : AVDISCARD_DEFAULT;

    if (avcodec_open2(dec->avctx, codec, NULL) < 0) {
        avcodec_free_context(&dec->avctx);
        return false;
    }
    return true;
}

static void *decode_thread_main(void *arg) {
    surf_decoder_t *dec = (surf_decoder_t *)arg;
    uint8_t *local_buf = NULL;
    size_t local_cap = 0;

    for (;;) {
        pthread_mutex_lock(&dec->mu);
        while (dec->running && dec->q_count == 0 && !dec->pending_flush) {
            pthread_cond_wait(&dec->cv, &dec->mu);
        }
        if (!dec->running) {
            pthread_mutex_unlock(&dec->mu);
            break;
        }
        if (dec->pending_flush) {
            dec->pending_flush = false;
            dec->q_head = dec->q_tail = dec->q_count = 0;
            pthread_mutex_unlock(&dec->mu);
            if (dec->avctx) avcodec_flush_buffers(dec->avctx);
            continue;
        }

        au_slot_t *slot = &dec->queue[dec->q_head];
        if (slot->len > local_cap) {
            uint8_t *nb = realloc(local_buf, slot->len + AV_INPUT_BUFFER_PADDING_SIZE);
            if (nb) {
                local_buf = nb;
                local_cap = slot->len;
            }
        }
        size_t pkt_len = (slot->len <= local_cap) ? slot->len : 0;
        if (pkt_len > 0) {
            memcpy(local_buf, slot->data, pkt_len);
            memset(local_buf + pkt_len, 0, AV_INPUT_BUFFER_PADDING_SIZE);
        }
        uint32_t gen = slot->generation;
        uint32_t src_seq = slot->source_sequence;
        bool reset_before = slot->reset_before;

        dec->q_head = (dec->q_head + 1) % DEC_QUEUE_CAP;
        dec->q_count--;
        pthread_mutex_unlock(&dec->mu);

        if (pkt_len == 0 || !dec->avctx) continue;
        if (reset_before) {
            avcodec_flush_buffers(dec->avctx);
        }

        double t0 = now_ms();
        dec->avpkt->data = local_buf;
        dec->avpkt->size = (int)pkt_len;

        int ret = avcodec_send_packet(dec->avctx, dec->avpkt);
        if (ret < 0) {
            pthread_mutex_lock(&dec->mu);
            dec->decode_errors++;
            surf_media_policy_reset(&dec->policy);
            pthread_mutex_unlock(&dec->mu);
            if (dec->on_req_keyframe) dec->on_req_keyframe(dec->user_data);
            continue;
        }

        while (avcodec_receive_frame(dec->avctx, dec->avframe) == 0) {
            int w = dec->avframe->width;
            int h = dec->avframe->height;
            int stride = dec->avframe->linesize[0];
            const uint8_t *y_src = dec->avframe->data[0];
            if (w <= 0 || h <= 0 || !y_src) continue;

            size_t need = (size_t)w * (size_t)h;
            double dt = now_ms() - t0;

            pthread_mutex_lock(&dec->mu);
            if (need > dec->latest_cap) {
                uint8_t *nb = realloc(dec->latest_y, need);
                if (nb) {
                    dec->latest_y = nb;
                    dec->latest_cap = need;
                }
            }
            if (dec->latest_y && need <= dec->latest_cap) {
                const uint8_t *lut = (dec->avframe->color_range == AVCOL_RANGE_JPEG)
                    ? g_lut_jpeg : g_lut_mpeg;
                for (int row = 0; row < h; row++) {
                    const uint8_t *sr = y_src + (size_t)row * (size_t)stride;
                    uint8_t *dr = dec->latest_y + (size_t)row * (size_t)w;
                    for (int col = 0; col < w; col++) {
                        dr[col] = lut[sr[col]];
                    }
                }
                dec->latest_w = w;
                dec->latest_h = h;
                dec->latest_gen = gen;
                dec->latest_src_seq = src_seq;
                dec->latest_id++;
                dec->decoded_frames++;
                dec->ema_decode_ms = (dec->ema_decode_ms == 0.0)
                    ? dt : (dec->ema_decode_ms * 0.85 + dt * 0.15);
            }
            pthread_mutex_unlock(&dec->mu);
        }
    }

    free(local_buf);
    return NULL;
}

surf_decoder_t *surf_decoder_create(bool fast_mode,
                                    surf_keyframe_req_fn on_req_keyframe,
                                    void *user_data) {
    init_eink_luts();
    surf_decoder_t *dec = calloc(1, sizeof(*dec));
    if (!dec) return NULL;

    dec->fast_mode = fast_mode;
    dec->on_req_keyframe = on_req_keyframe;
    dec->user_data = user_data;
    surf_media_policy_init(&dec->policy);

    dec->avframe = av_frame_alloc();
    dec->avpkt = av_packet_alloc();
    if (!dec->avframe || !dec->avpkt || !open_avcodec(dec)) {
        surf_decoder_destroy(dec);
        return NULL;
    }

    pthread_mutex_init(&dec->mu, NULL);
    pthread_cond_init(&dec->cv, NULL);
    dec->running = true;
    if (pthread_create(&dec->thread, NULL, decode_thread_main, dec) != 0) {
        dec->running = false;
        surf_decoder_destroy(dec);
        return NULL;
    }
    return dec;
}

void surf_decoder_destroy(surf_decoder_t *dec) {
    if (!dec) return;
    if (dec->running) {
        pthread_mutex_lock(&dec->mu);
        dec->running = false;
        pthread_cond_signal(&dec->cv);
        pthread_mutex_unlock(&dec->mu);
        pthread_join(dec->thread, NULL);
    }
    for (int i = 0; i < DEC_QUEUE_CAP; i++) free(dec->queue[i].data);
    free(dec->latest_y);
    if (dec->avpkt) av_packet_free(&dec->avpkt);
    if (dec->avframe) av_frame_free(&dec->avframe);
    if (dec->avctx) avcodec_free_context(&dec->avctx);
    pthread_cond_destroy(&dec->cv);
    pthread_mutex_destroy(&dec->mu);
    free(dec);
}

void surf_decoder_reset(surf_decoder_t *dec) {
    if (!dec) return;
    pthread_mutex_lock(&dec->mu);
    surf_media_policy_reset(&dec->policy);
    dec->pending_flush = true;
    pthread_cond_signal(&dec->cv);
    pthread_mutex_unlock(&dec->mu);
}

void surf_decoder_set_fast_mode(surf_decoder_t *dec, bool fast_mode) {
    if (!dec) return;
    pthread_mutex_lock(&dec->mu);
    dec->fast_mode = fast_mode;
    if (dec->avctx) {
        dec->avctx->skip_loop_filter = fast_mode ? AVDISCARD_NONREF : AVDISCARD_DEFAULT;
    }
    pthread_mutex_unlock(&dec->mu);
}

void surf_decoder_push_au(surf_decoder_t *dec,
                          uint32_t encoder_generation,
                          uint32_t sequence,
                          uint32_t source_sequence,
                          bool is_idr,
                          const uint8_t *payload,
                          size_t payload_len) {
    if (!dec || !payload || payload_len == 0 || payload_len > DEC_MAX_AU_BYTES) return;

    bool need_kf = false;
    pthread_mutex_lock(&dec->mu);

    surf_media_admission_t adm;
    if (surf_media_policy_admit(&dec->policy, encoder_generation, sequence,
                                is_idr ? 1 : 0, &adm) != SURF_MEDIA_OK) {
        pthread_mutex_unlock(&dec->mu);
        return;
    }

    if (adm.action == SURF_MEDIA_ACTION_DROP_REQUEST_KEYFRAME) {
        dec->dropped_packets++;
        need_kf = true;
        pthread_mutex_unlock(&dec->mu);
        if (need_kf && dec->on_req_keyframe) dec->on_req_keyframe(dec->user_data);
        return;
    }

    /* Bounded queue: if full, drop oldest if incoming is IDR, else drop & ask for IDR */
    if (dec->q_count >= DEC_QUEUE_CAP) {
        if (is_idr) {
            dec->dropped_packets += (uint64_t)dec->q_count;
            dec->q_head = dec->q_tail = dec->q_count = 0;
        } else {
            dec->dropped_packets++;
            surf_media_policy_reset(&dec->policy);
            need_kf = true;
            pthread_mutex_unlock(&dec->mu);
            if (dec->on_req_keyframe) dec->on_req_keyframe(dec->user_data);
            return;
        }
    }

    au_slot_t *slot = &dec->queue[dec->q_tail];
    if (payload_len > slot->cap) {
        uint8_t *nb = realloc(slot->data, payload_len);
        if (!nb) {
            pthread_mutex_unlock(&dec->mu);
            return;
        }
        slot->data = nb;
        slot->cap = payload_len;
    }
    memcpy(slot->data, payload, payload_len);
    slot->len = payload_len;
    slot->generation = encoder_generation;
    slot->sequence = sequence;
    slot->source_sequence = source_sequence;
    slot->is_idr = is_idr;
    slot->reset_before = (adm.action == SURF_MEDIA_ACTION_RESET_AND_DECODE);

    dec->q_tail = (dec->q_tail + 1) % DEC_QUEUE_CAP;
    dec->q_count++;
    pthread_cond_signal(&dec->cv);
    pthread_mutex_unlock(&dec->mu);
}

bool surf_decoder_acquire_latest(surf_decoder_t *dec,
                                 uint64_t last_seen_id,
                                 uint8_t *out_buf,
                                 size_t out_cap,
                                 surf_decoded_frame_t *out_meta) {
    if (!dec || !out_buf || !out_meta) return false;
    pthread_mutex_lock(&dec->mu);
    if (!dec->latest_y || dec->latest_id <= last_seen_id) {
        pthread_mutex_unlock(&dec->mu);
        return false;
    }
    size_t sz = (size_t)dec->latest_w * (size_t)dec->latest_h;
    if (sz > out_cap) {
        pthread_mutex_unlock(&dec->mu);
        return false;
    }
    memcpy(out_buf, dec->latest_y, sz);
    out_meta->y_plane = out_buf;
    out_meta->width = dec->latest_w;
    out_meta->height = dec->latest_h;
    out_meta->encoder_generation = dec->latest_gen;
    out_meta->source_sequence = dec->latest_src_seq;
    out_meta->frame_id = dec->latest_id;
    pthread_mutex_unlock(&dec->mu);
    return true;
}

void surf_decoder_get_stats(surf_decoder_t *dec, surf_decoder_stats_t *out) {
    if (!dec || !out) return;
    pthread_mutex_lock(&dec->mu);
    out->decoded_frames = dec->decoded_frames;
    out->dropped_packets = dec->dropped_packets;
    out->decode_errors = dec->decode_errors;
    out->avg_decode_ms = dec->ema_decode_ms;
    out->queue_depth = dec->q_count;
    pthread_mutex_unlock(&dec->mu);
}
