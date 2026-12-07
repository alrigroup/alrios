/*
 * Copyright (c) 2026 ALRIGROUP and its affiliates.
 * Engineered and maintained by ALRI Development.
 *
 * This code is licensed under the ARGLP - ALRI GROUP LICENSE PERMISSIVE
 * found in the LICENSE file in the root directory of this source tree
 * and at: https://github.com/alrigroup/licenses
 */

#include "alrios/supervisor/watchdog.h"

#include <errno.h>
#include <fcntl.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <time.h>

#ifdef _WIN32
#include <direct.h>
#include <io.h>
#define mkdir_mode_(p) _mkdir(p)
#else
#include <sys/stat.h>
#include <sys/types.h>
#include <unistd.h>
#define mkdir_mode_(p) mkdir((p), 0750)
#endif

static int is_valid_app_char(unsigned char c) {
    if (c >= 'a' && c <= 'z') return 1;
    if (c >= 'A' && c <= 'Z') return 1;
    if (c >= '0' && c <= '9') return 1;
    if (c == '.' || c == '_' || c == '-') return 1;
    return 0;
}

static int ensure_dir_recursive(const char *path) {
    if (!path || path[0] == '\0') return -1;

    char tmp[1024];
    int n = snprintf(tmp, sizeof(tmp), "%s", path);
    if (n < 0 || (size_t)n >= sizeof(tmp)) return -1;

    for (char *p = tmp + 1; *p != '\0'; ++p) {
        if (*p == '/' || *p == '\\') {
            char saved = *p;
            *p = '\0';
            if (mkdir_mode_(tmp) != 0 && errno != EEXIST) {
                /* Continue: parent may already exist or fail at final mkdir */
            }
            *p = saved;
        }
    }
    if (mkdir_mode_(tmp) != 0 && errno != EEXIST) {
        return -1;
    }
    return 0;
}

#ifndef _WIN32
static int write_all_fd(int fd, const char *buf, size_t len) {
    size_t off = 0;
    while (off < len) {
        ssize_t w = write(fd, buf + off, len - off);
        if (w < 0) {
            if (errno == EINTR) continue;
            return -1;
        }
        off += (size_t)w;
    }
    return 0;
}
#endif

void ar_ringbuf_init(ar_log_ringbuf_t *rb) {
    if (!rb) return;
    memset(rb, 0, sizeof(*rb));
    rb->struct_version = AR_WATCHDOG_STRUCT_VERSION;
    rb->struct_size = (uint32_t)sizeof(*rb);
}

void ar_ringbuf_reset(ar_log_ringbuf_t *rb) {
    if (!rb) return;
    rb->head = 0;
    rb->len = 0;
    memset(rb->buf, 0, sizeof(rb->buf));
}

void ar_ringbuf_append(ar_log_ringbuf_t *rb, const char *data, size_t len) {
    if (!rb || !data || len == 0) return;

    if (len >= AR_RINGBUF_MAX_BYTES) {
        const char *tail = data + (len - AR_RINGBUF_MAX_BYTES);
        memcpy(rb->buf, tail, AR_RINGBUF_MAX_BYTES);
        rb->head = 0;
        rb->len = AR_RINGBUF_MAX_BYTES;
        return;
    }

    for (size_t i = 0; i < len; ++i) {
        size_t write_idx = (rb->head + rb->len) % AR_RINGBUF_MAX_BYTES;
        rb->buf[write_idx] = data[i];
        if (rb->len < AR_RINGBUF_MAX_BYTES) {
            rb->len++;
        } else {
            rb->head = (rb->head + 1U) % AR_RINGBUF_MAX_BYTES;
        }
    }
}

size_t ar_ringbuf_snapshot(const ar_log_ringbuf_t *rb, char *out, size_t out_cap) {
    if (!out || out_cap == 0) return 0;
    out[0] = '\0';
    if (!rb || rb->len == 0) return 0;

    size_t total = (rb->len <= AR_RINGBUF_MAX_BYTES) ? rb->len : AR_RINGBUF_MAX_BYTES;
    size_t start = 0;
    size_t line_breaks = 0;

    if (total > 1U) {
        size_t scan_end = total - 1U;
        char last_ch = rb->buf[(rb->head + scan_end) % AR_RINGBUF_MAX_BYTES];
        size_t pos = (last_ch == '\n' && scan_end > 0U) ? (scan_end - 1U) : scan_end;

        for (;;) {
            char ch = rb->buf[(rb->head + pos) % AR_RINGBUF_MAX_BYTES];
            if (ch == '\n') {
                line_breaks++;
                if (line_breaks >= AR_RINGBUF_MAX_LINES) {
                    start = pos + 1U;
                    break;
                }
            }
            if (pos == 0U) break;
            pos--;
        }
    }

    size_t avail = total - start;
    if (avail >= out_cap) {
        start += avail - (out_cap - 1U);
        avail = out_cap - 1U;
    }

    for (size_t i = 0; i < avail; ++i) {
        out[i] = rb->buf[(rb->head + start + i) % AR_RINGBUF_MAX_BYTES];
    }
    out[avail] = '\0';
    return avail;
}

int ar_ringbuf_drain_fd(ar_log_ringbuf_t *rb, int fd, int mirror_fd) {
    if (fd < 0) return -1;
#ifdef _WIN32
    (void)rb;
    (void)mirror_fd;
    return 0;
#else
    char chunk[2048];
    for (;;) {
        ssize_t n = read(fd, chunk, sizeof(chunk));
        if (n > 0) {
            if (rb) {
                ar_ringbuf_append(rb, chunk, (size_t)n);
            }
            if (mirror_fd >= 0) {
                (void)write_all_fd(mirror_fd, chunk, (size_t)n);
            }
        } else if (n == 0) {
            return 0; /* EOF */
        } else {
            if (errno == EINTR) continue;
            if (errno == EAGAIN || errno == EWOULDBLOCK) return 1; /* More later */
            return -1;
        }
    }
#endif
}

int ar_crash_validate_app_id(const char *app_id) {
    if (!app_id || app_id[0] == '\0') return -1;
    if (strcmp(app_id, ".") == 0 || strcmp(app_id, "..") == 0) return -1;
    if (strstr(app_id, "..") != NULL) return -1;

    size_t len = 0;
    for (const char *p = app_id; *p != '\0'; ++p) {
        if (!is_valid_app_char((unsigned char)*p)) {
            return -1;
        }
        len++;
        if (len >= 64U) {
            return -1;
        }
    }
    return 0;
}

size_t ar_crash_sanitize_text(const char *in, size_t in_len, char *out, size_t out_cap) {
    if (!out || out_cap == 0) return 0;
    out[0] = '\0';
    if (!in || in_len == 0) return 0;

    size_t j = 0;
    for (size_t i = 0; i < in_len && j + 1U < out_cap; ++i) {
        unsigned char c = (unsigned char)in[i];
        if (c == '\r') {
            continue;
        }
        if (c == '\n' || c == '\t' || (c >= 0x20U && c != 0x7FU)) {
            out[j++] = (char)c;
        } else {
            out[j++] = '?';
        }
    }
    out[j] = '\0';
    return j;
}

int ar_crash_resolve_log_dir(const char *override_dir,
                                const char *fallback_base_dir,
                                char *out_dir,
                                size_t out_cap) {
    if (!out_dir || out_cap == 0) return -1;
    out_dir[0] = '\0';

    if (override_dir && override_dir[0] != '\0') {
        int n = snprintf(out_dir, out_cap, "%s", override_dir);
        if (n < 0 || (size_t)n >= out_cap) return -1;
        return ensure_dir_recursive(out_dir);
    }

    const char *env_dir = getenv("AR_LOG_DIR");
    if (env_dir && env_dir[0] != '\0') {
        int n = snprintf(out_dir, out_cap, "%s", env_dir);
        if (n < 0 || (size_t)n >= out_cap) return -1;
        return ensure_dir_recursive(out_dir);
    }

    if (ensure_dir_recursive("/var/log/alrios") == 0) {
#ifndef _WIN32
        if (access("/var/log/alrios", W_OK) == 0) {
            int n = snprintf(out_dir, out_cap, "/var/log/alrios");
            return (n > 0 && (size_t)n < out_cap) ? 0 : -1;
        }
#endif
    }

    if (fallback_base_dir && fallback_base_dir[0] != '\0') {
        int n = snprintf(out_dir, out_cap, "%s/logs", fallback_base_dir);
        if (n < 0 || (size_t)n >= out_cap) return -1;
        return ensure_dir_recursive(out_dir);
    }

    return -1;
}

int ar_crash_write_log(const char *log_dir,
                       const char *app_id,
                       int pid,
                       int exit_code,
                       int term_signal,
                       const ar_log_ringbuf_t *rb) {
    if (!log_dir || log_dir[0] == '\0') return -1;
    if (ar_crash_validate_app_id(app_id) != 0) return -1;
    if (ensure_dir_recursive(log_dir) != 0) return -1;

    char log_path[1280];
    int path_n = snprintf(log_path, sizeof(log_path), "%s/%s.crash.log", log_dir, app_id);
    if (path_n < 0 || (size_t)path_n >= sizeof(log_path)) return -1;

#ifdef _WIN32
    (void)pid;
    (void)exit_code;
    (void)term_signal;
    (void)rb;
    return -1;
#else
    int fd = open(log_path, O_WRONLY | O_CREAT | O_APPEND | O_NOFOLLOW | O_CLOEXEC, 0640);
    if (fd < 0) return -1;

    time_t now = time(NULL);
    struct tm tm_buf;
    char ts[32];
    if (localtime_r(&now, &tm_buf) != NULL) {
        strftime(ts, sizeof(ts), "%Y-%m-%d %H:%M:%S", &tm_buf);
    } else {
        snprintf(ts, sizeof(ts), "1970-01-01 00:00:00");
    }

    char header[512];
    int hdr_len = snprintf(header, sizeof(header),
                           "[%s] [CRASH] app_id=%s pid=%d exit_code=%d signal=%d\n"
                           "--- stderr/stdout tail ---\n",
                           ts, app_id, pid, exit_code, term_signal);
    if (hdr_len < 0 || (size_t)hdr_len >= sizeof(header)) {
        close(fd);
        return -1;
    }

    if (write_all_fd(fd, header, (size_t)hdr_len) != 0) {
        close(fd);
        return -1;
    }

    if (rb && rb->len > 0) {
        char raw[AR_RINGBUF_MAX_BYTES + 1U];
        char sanitized[AR_RINGBUF_MAX_BYTES + 1U];
        size_t raw_len = ar_ringbuf_snapshot(rb, raw, sizeof(raw));
        size_t san_len = ar_crash_sanitize_text(raw, raw_len, sanitized, sizeof(sanitized));
        if (san_len > 0) {
            if (write_all_fd(fd, sanitized, san_len) != 0) {
                close(fd);
                return -1;
            }
            if (sanitized[san_len - 1U] != '\n') {
                if (write_all_fd(fd, "\n", 1U) != 0) {
                    close(fd);
                    return -1;
                }
            }
        }
    }

    const char *footer = "--- end crash log ---\n";
    if (write_all_fd(fd, footer, strlen(footer)) != 0) {
        close(fd);
        return -1;
    }

    close(fd);
    return 0;
#endif
}

void ar_watchdog_config_default(ar_watchdog_config_t *cfg) {
    if (!cfg) return;
    memset(cfg, 0, sizeof(*cfg));
    cfg->struct_version = AR_WATCHDOG_STRUCT_VERSION;
    cfg->struct_size = (uint32_t)sizeof(*cfg);
    cfg->base_backoff_ms = AR_WATCHDOG_BASE_BACKOFF_MS;
    cfg->max_backoff_ms = AR_WATCHDOG_MAX_BACKOFF_MS;
    cfg->max_restarts = AR_WATCHDOG_DEFAULT_MAX_RESTARTS;
    cfg->window_sec = AR_WATCHDOG_DEFAULT_WINDOW_SEC;
}

void ar_watchdog_init(ar_watchdog_state_t *wd, const ar_watchdog_config_t *cfg) {
    (void)cfg;
    if (!wd) return;
    memset(wd, 0, sizeof(*wd));
    wd->struct_version = AR_WATCHDOG_STRUCT_VERSION;
    wd->struct_size = (uint32_t)sizeof(*wd);
}

void ar_watchdog_reset(ar_watchdog_state_t *wd) {
    if (!wd) return;
    wd->consecutive_crashes = 0;
    wd->restarts_in_window = 0;
    wd->window_start_ms = 0;
    wd->next_restart_ms = 0;
    wd->last_backoff_ms = 0;
    wd->circuit_open = false;
    wd->restart_pending = false;
}

uint32_t ar_watchdog_calc_backoff_ms(uint32_t attempt, const ar_watchdog_config_t *cfg) {
    uint32_t base = (cfg && cfg->base_backoff_ms > 0U) ? cfg->base_backoff_ms : AR_WATCHDOG_BASE_BACKOFF_MS;
    uint32_t max_b = (cfg && cfg->max_backoff_ms > 0U) ? cfg->max_backoff_ms : AR_WATCHDOG_MAX_BACKOFF_MS;
    if (max_b < base) max_b = base;

    uint32_t delay = base;
    for (uint32_t i = 0; i < attempt; ++i) {
        if (delay >= max_b || delay > (UINT32_MAX / 2U)) {
            delay = max_b;
            break;
        }
        delay *= 2U;
        if (delay >= max_b) {
            delay = max_b;
            break;
        }
    }
    return delay;
}

int ar_watchdog_record_crash(ar_watchdog_state_t *wd,
                             const ar_watchdog_config_t *cfg,
                             uint64_t now_ms) {
    if (!wd) return -1;
    if (wd->circuit_open) return -1;

    ar_watchdog_config_t eff;
    if (cfg && cfg->struct_size > 0U) {
        eff = *cfg;
        if (eff.base_backoff_ms == 0U) eff.base_backoff_ms = AR_WATCHDOG_BASE_BACKOFF_MS;
        if (eff.max_backoff_ms == 0U) eff.max_backoff_ms = AR_WATCHDOG_MAX_BACKOFF_MS;
        if (eff.window_sec == 0U) eff.window_sec = AR_WATCHDOG_DEFAULT_WINDOW_SEC;
    } else {
        ar_watchdog_config_default(&eff);
    }

    uint64_t window_ms = (uint64_t)eff.window_sec * 1000ULL;
    if (wd->window_start_ms == 0ULL || (now_ms >= wd->window_start_ms && (now_ms - wd->window_start_ms) >= window_ms)) {
        wd->window_start_ms = now_ms;
        wd->restarts_in_window = 0;
    }

    if (wd->restarts_in_window >= eff.max_restarts) {
        wd->circuit_open = true;
        wd->restart_pending = false;
        return -1;
    }

    uint32_t backoff = ar_watchdog_calc_backoff_ms(wd->consecutive_crashes, &eff);
    wd->last_backoff_ms = backoff;
    wd->next_restart_ms = now_ms + (uint64_t)backoff;
    wd->consecutive_crashes++;
    wd->restarts_in_window++;
    wd->restart_pending = true;
    return 0;
}

bool ar_watchdog_should_restart(const ar_watchdog_state_t *wd, uint64_t now_ms) {
    if (!wd) return false;
    if (wd->circuit_open || !wd->restart_pending) return false;
    return now_ms >= wd->next_restart_ms;
}

void ar_watchdog_mark_restarted(ar_watchdog_state_t *wd) {
    if (!wd) return;
    wd->restart_pending = false;
}
