#ifndef SURF_KINDLE_DECODER_H
#define SURF_KINDLE_DECODER_H

#include "surf/media.h"

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

typedef struct surf_decoder surf_decoder_t;

typedef struct surf_decoded_frame {
    uint8_t *y_plane;          /* Tightly packed width * height 8-bit grayscale */
    int width;
    int height;
    uint32_t encoder_generation;
    uint32_t source_sequence;
    uint64_t frame_id;         /* Monotonic counter incremented per decoded frame */
} surf_decoded_frame_t;

typedef struct surf_decoder_stats {
    uint64_t decoded_frames;
    uint64_t dropped_packets;
    uint32_t decode_errors;
    double avg_decode_ms;
    int queue_depth;
} surf_decoder_stats_t;

typedef void (*surf_keyframe_req_fn)(void *user_data);

surf_decoder_t *surf_decoder_create(bool fast_mode,
                                    surf_keyframe_req_fn on_req_keyframe,
                                    void *user_data);
void surf_decoder_destroy(surf_decoder_t *dec);

/* Reset decoder state (e.g., on reconnect or display mode change). */
void surf_decoder_reset(surf_decoder_t *dec);
void surf_decoder_set_fast_mode(surf_decoder_t *dec, bool fast_mode);

/* Non-blocking push of one validated RBR1 video access unit (H.264 Annex B).
 * Copies payload into bounded internal queue so WS thread never blocks on decode. */
void surf_decoder_push_au(surf_decoder_t *dec,
                          uint32_t encoder_generation,
                          uint32_t sequence,
                          uint32_t source_sequence,
                          bool is_idr,
                          const uint8_t *payload,
                          size_t payload_len);

/* Copies the latest decoded Y8 frame if its frame_id > last_seen_id.
 * Returns true if a newer frame was copied into out_buf. */
bool surf_decoder_acquire_latest(surf_decoder_t *dec,
                                 uint64_t last_seen_id,
                                 uint8_t *out_buf,
                                 size_t out_cap,
                                 surf_decoded_frame_t *out_meta);

void surf_decoder_get_stats(surf_decoder_t *dec, surf_decoder_stats_t *out);

#endif
