/*
 * Copyright (c) 2026 ALRIGROUP and its affiliates.
 * Engineered and maintained by ALRI Development.
 *
 * This code is licensed under the ARGLP - ALRI GROUP LICENSE PERMISSIVE
 * found in the LICENSE file in the root directory of this source tree
 * and at: https://github.com/alrigroup/licenses
 */

#ifndef ALRIOS_SUPERVISOR_WATCHDOG_H
#define ALRIOS_SUPERVISOR_WATCHDOG_H

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

#ifdef __cplusplus
extern "C" {
#endif

#define AR_WATCHDOG_STRUCT_VERSION       1U
#define AR_RINGBUF_MAX_LINES             64U
#define AR_RINGBUF_MAX_BYTES             (16U * 1024U)
#define AR_WATCHDOG_BASE_BACKOFF_MS      1000U
#define AR_WATCHDOG_MAX_BACKOFF_MS       32000U
#define AR_WATCHDOG_DEFAULT_MAX_RESTARTS 5U
#define AR_WATCHDOG_DEFAULT_WINDOW_SEC   60U

typedef struct ar_log_ringbuf {
    uint32_t struct_version;
    uint32_t struct_size;
    char     buf[AR_RINGBUF_MAX_BYTES];
    size_t   head;
    size_t   len;
} ar_log_ringbuf_t;

typedef struct ar_watchdog_config {
    uint32_t struct_version;
    uint32_t struct_size;
    uint32_t base_backoff_ms;
    uint32_t max_backoff_ms;
    uint32_t max_restarts;
    uint32_t window_sec;
} ar_watchdog_config_t;

typedef struct ar_watchdog_state {
    uint32_t struct_version;
    uint32_t struct_size;
    uint32_t consecutive_crashes;
    uint32_t restarts_in_window;
    uint64_t window_start_ms;
    uint64_t next_restart_ms;
    uint32_t last_backoff_ms;
    bool     circuit_open;
    bool     restart_pending;
} ar_watchdog_state_t;

/* Ring-buffer operations */
void   ar_ringbuf_init(ar_log_ringbuf_t *rb);
void   ar_ringbuf_reset(ar_log_ringbuf_t *rb);
void   ar_ringbuf_append(ar_log_ringbuf_t *rb, const char *data, size_t len);
size_t ar_ringbuf_snapshot(const ar_log_ringbuf_t *rb, char *out, size_t out_cap);
int    ar_ringbuf_drain_fd(ar_log_ringbuf_t *rb, int fd, int mirror_fd);

/* Crash log sanitization, validation and persistence */
int    ar_crash_validate_app_id(const char *app_id);
size_t ar_crash_sanitize_text(const char *in, size_t in_len, char *out, size_t out_cap);
int    ar_crash_resolve_log_dir(const char *override_dir,
                                const char *fallback_base_dir,
                                char *out_dir,
                                size_t out_cap);
int    ar_crash_write_log(const char *log_dir,
                          const char *app_id,
                          int pid,
                          int exit_code,
                          int term_signal,
                          const ar_log_ringbuf_t *rb);

/* Watchdog exponential backoff and circuit breaker */
void     ar_watchdog_config_default(ar_watchdog_config_t *cfg);
void     ar_watchdog_init(ar_watchdog_state_t *wd, const ar_watchdog_config_t *cfg);
void     ar_watchdog_reset(ar_watchdog_state_t *wd);
uint32_t ar_watchdog_calc_backoff_ms(uint32_t attempt, const ar_watchdog_config_t *cfg);
int      ar_watchdog_record_crash(ar_watchdog_state_t *wd,
                                  const ar_watchdog_config_t *cfg,
                                  uint64_t now_ms);
bool     ar_watchdog_should_restart(const ar_watchdog_state_t *wd, uint64_t now_ms);
void     ar_watchdog_mark_restarted(ar_watchdog_state_t *wd);

#ifdef __cplusplus
}
#endif

#endif /* ALRIOS_SUPERVISOR_WATCHDOG_H */
