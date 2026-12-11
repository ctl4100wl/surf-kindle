#ifndef SURF_KINDLE_CONFIG_H
#define SURF_KINDLE_CONFIG_H

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

#define SURF_KINDLE_VERSION "0.1.0-pw5"
#define SURF_KINDLE_COMPAT_VER 1

#define SURF_DEFAULT_DATA_DIR "/mnt/us/extensions/surf/data"
#define SURF_MAX_HOST_LEN 256
#define SURF_MAX_FINGERPRINT_LEN 128
#define SURF_MAX_ID_LEN 128
#define SURF_MAX_PATH_LEN 512

typedef enum surf_display_mode {
    /* 618x760 decoded and 2x integer-upscaled to 1236x1520: lowest CPU & fastest e-ink response */
    SURF_DISPLAY_FAST = 0,
    /* Native 1236x1520 with scale=2.0 HiDPI: razor-sharp 300 PPI flashing GC16 */
    SURF_DISPLAY_CRISP = 1,
    /* YouTube / Video mode: 618x760 zero-throttle WFM_A2 + Bayer dither + periodic flash + static GC16 settle */
    SURF_DISPLAY_YOUTUBE = 2
} surf_display_mode_t;

typedef struct surf_kindle_config {
    char data_dir[SURF_MAX_PATH_LEN];
    char host[SURF_MAX_HOST_LEN];
    uint16_t port;
    char server_id[SURF_MAX_FINGERPRINT_LEN];      /* SHA-256 hex leaf cert fingerprint */
    char server_name[128];
    char device_id[SURF_MAX_ID_LEN];               /* SHA-256 hex of SPKI DER */
    char device_name[128];
    bool paired;
    surf_display_mode_t display_mode;
    bool dither_enabled;                           /* Bayer 4x4 halftone dithering for A2 video/fast mode */
    int yt_flash_sec;                              /* Periodic de-ghost flash interval in YouTube mode (0=off, default 10s) */
    bool mobile_sites;
    bool dark_mode;
    bool stream_paused;
    int full_refresh_every;                        /* De-ghost full flash every N partial commits */
} surf_kindle_config_t;

void surf_config_init_defaults(surf_kindle_config_t *cfg, const char *data_dir);
bool surf_config_load(surf_kindle_config_t *cfg);
bool surf_config_save(const surf_kindle_config_t *cfg);
void surf_config_key_path(const surf_kindle_config_t *cfg, char *out, size_t out_len);
void surf_config_reset_pairing(surf_kindle_config_t *cfg);

#endif
