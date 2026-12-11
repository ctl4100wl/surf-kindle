#include "config.h"

#include <errno.h>
#include <fcntl.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/stat.h>
#include <unistd.h>

static void ensure_dir(const char *path) {
    struct stat st;
    if (stat(path, &st) == 0) {
        return;
    }
    mkdir(path, 0700);
}

static void trim_newline(char *s) {
    size_t n = strlen(s);
    while (n > 0 && (s[n - 1] == '\n' || s[n - 1] == '\r')) {
        s[--n] = '\0';
    }
}

void surf_config_init_defaults(surf_kindle_config_t *cfg, const char *data_dir) {
    memset(cfg, 0, sizeof(*cfg));
    snprintf(cfg->data_dir, sizeof(cfg->data_dir), "%s",
             (data_dir && data_dir[0]) ? data_dir : SURF_DEFAULT_DATA_DIR);
    snprintf(cfg->host, sizeof(cfg->host), "192.168.1.100");
    cfg->port = 18080;
    snprintf(cfg->device_name, sizeof(cfg->device_name), "Kindle Paperwhite 5");
    cfg->paired = false;
    cfg->display_mode = SURF_DISPLAY_FAST;
    cfg->dither_enabled = true;
    cfg->yt_flash_sec = 10;
    cfg->mobile_sites = true;
    cfg->dark_mode = false;
    cfg->stream_paused = false;
    cfg->full_refresh_every = 18;
}

void surf_config_key_path(const surf_kindle_config_t *cfg, char *out, size_t out_len) {
    snprintf(out, out_len, "%s/device_rsa2048.pem", cfg->data_dir);
}

static void config_file_path(const surf_kindle_config_t *cfg, char *out, size_t out_len) {
    snprintf(out, out_len, "%s/surf_pw5.conf", cfg->data_dir);
}

bool surf_config_load(surf_kindle_config_t *cfg) {
    char path[SURF_MAX_PATH_LEN + 32];
    config_file_path(cfg, path, sizeof(path));

    FILE *f = fopen(path, "r");
    if (!f) {
        return false;
    }

    char line[1024];
    while (fgets(line, sizeof(line), f)) {
        trim_newline(line);
        if (line[0] == '#' || line[0] == '\0') {
            continue;
        }
        char *eq = strchr(line, '=');
        if (!eq) {
            continue;
        }
        *eq = '\0';
        const char *k = line;
        const char *v = eq + 1;

        if (strcmp(k, "host") == 0) {
            snprintf(cfg->host, sizeof(cfg->host), "%s", v);
        } else if (strcmp(k, "port") == 0) {
            long p = strtol(v, NULL, 10);
            if (p > 0 && p <= 65535) cfg->port = (uint16_t)p;
        } else if (strcmp(k, "server_id") == 0) {
            snprintf(cfg->server_id, sizeof(cfg->server_id), "%s", v);
        } else if (strcmp(k, "server_name") == 0) {
            snprintf(cfg->server_name, sizeof(cfg->server_name), "%s", v);
        } else if (strcmp(k, "device_id") == 0) {
            snprintf(cfg->device_id, sizeof(cfg->device_id), "%s", v);
        } else if (strcmp(k, "device_name") == 0) {
            snprintf(cfg->device_name, sizeof(cfg->device_name), "%s", v);
        } else if (strcmp(k, "paired") == 0) {
            cfg->paired = (strcmp(v, "1") == 0 || strcmp(v, "true") == 0);
        } else if (strcmp(k, "display_mode") == 0) {
            if (strcmp(v, "crisp") == 0) cfg->display_mode = SURF_DISPLAY_CRISP;
            else if (strcmp(v, "youtube") == 0) cfg->display_mode = SURF_DISPLAY_YOUTUBE;
            else cfg->display_mode = SURF_DISPLAY_FAST;
        } else if (strcmp(k, "dither_enabled") == 0) {
            cfg->dither_enabled = (strcmp(v, "1") == 0 || strcmp(v, "true") == 0);
        } else if (strcmp(k, "yt_flash_sec") == 0) {
            int s = (int)strtol(v, NULL, 10);
            if (s >= 0 && s <= 120) cfg->yt_flash_sec = s;
        } else if (strcmp(k, "mobile_sites") == 0) {
            cfg->mobile_sites = (strcmp(v, "1") == 0 || strcmp(v, "true") == 0);
        } else if (strcmp(k, "dark_mode") == 0) {
            cfg->dark_mode = (strcmp(v, "1") == 0 || strcmp(v, "true") == 0);
        } else if (strcmp(k, "full_refresh_every") == 0) {
            int n = (int)strtol(v, NULL, 10);
            if (n >= 4 && n <= 100) cfg->full_refresh_every = n;
        }
    }

    fclose(f);
    return true;
}

bool surf_config_save(const surf_kindle_config_t *cfg) {
    ensure_dir(cfg->data_dir);

    char path[SURF_MAX_PATH_LEN + 32];
    char tmp_path[SURF_MAX_PATH_LEN + 48];
    config_file_path(cfg, path, sizeof(path));
    snprintf(tmp_path, sizeof(tmp_path), "%s.tmp", path);

    /* Atomic write with private permissions (0600) per Surf porting guide */
    int fd = open(tmp_path, O_WRONLY | O_CREAT | O_TRUNC, 0600);
    if (fd < 0) {
        return false;
    }

    FILE *f = fdopen(fd, "w");
    if (!f) {
        close(fd);
        return false;
    }

    fprintf(f, "# Surf Kindle Paperwhite 5 Configuration\n");
    fprintf(f, "host=%s\n", cfg->host);
    fprintf(f, "port=%u\n", (unsigned)cfg->port);
    fprintf(f, "server_id=%s\n", cfg->server_id);
    fprintf(f, "server_name=%s\n", cfg->server_name);
    fprintf(f, "device_id=%s\n", cfg->device_id);
    fprintf(f, "device_name=%s\n", cfg->device_name);
    fprintf(f, "paired=%d\n", cfg->paired ? 1 : 0);
    const char *mode_str = "fast";
    if (cfg->display_mode == SURF_DISPLAY_CRISP) mode_str = "crisp";
    else if (cfg->display_mode == SURF_DISPLAY_YOUTUBE) mode_str = "youtube";
    fprintf(f, "display_mode=%s\n", mode_str);
    fprintf(f, "dither_enabled=%d\n", cfg->dither_enabled ? 1 : 0);
    fprintf(f, "yt_flash_sec=%d\n", cfg->yt_flash_sec);
    fprintf(f, "mobile_sites=%d\n", cfg->mobile_sites ? 1 : 0);
    fprintf(f, "dark_mode=%d\n", cfg->dark_mode ? 1 : 0);
    fprintf(f, "full_refresh_every=%d\n", cfg->full_refresh_every);

    fflush(f);
    fsync(fileno(f));
    fclose(f);

    if (rename(tmp_path, path) != 0) {
        unlink(tmp_path);
        return false;
    }
    return true;
}

void surf_config_reset_pairing(surf_kindle_config_t *cfg) {
    char key_path[SURF_MAX_PATH_LEN + 32];
    surf_config_key_path(cfg, key_path, sizeof(key_path));
    unlink(key_path);
    cfg->server_id[0] = '\0';
    cfg->server_name[0] = '\0';
    cfg->device_id[0] = '\0';
    cfg->paired = false;
    surf_config_save(cfg);
}
