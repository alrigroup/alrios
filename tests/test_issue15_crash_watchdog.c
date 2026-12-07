/*
 * Copyright (c) 2026 ALRIGROUP and its affiliates.
 * Engineered and maintained by ALRI Development.
 *
 * This code is licensed under the ARGLP - ALRI GROUP LICENSE PERMISSIVE
 * found in the LICENSE file in the root directory of this source tree
 * and at: https://github.com/alrigroup/licenses
 */

#include "alrios/supervisor/watchdog.h"
#include "alrios/supervisor/context.h"
#include "alrios/supervisor/loader.h"
#include "alrios/platform/aros_hal.h"
#include "zip.h"

#include <assert.h>
#include <errno.h>
#include <fcntl.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/stat.h>
#include <sys/wait.h>
#include <unistd.h>

static void make_temp_dir(char *out, size_t cap) {
    snprintf(out, cap, "/tmp/alrios_issue15_test_%d", (int)getpid());
    mkdir(out, 0700);
}

static void rm_rf_test(const char *dir) {
    char cmd[512];
    snprintf(cmd, sizeof(cmd), "rm -rf '%s'", dir);
    (void)system(cmd);
}

static int read_entire_file(const char *path, char *buf, size_t cap, size_t *out_len) {
    FILE *f = fopen(path, "rb");
    if (!f) return -1;
    size_t n = fread(buf, 1, cap - 1U, f);
    fclose(f);
    buf[n] = '\0';
    if (out_len) *out_len = n;
    return 0;
}

static void test_ringbuf_limits(void) {
    ar_log_ringbuf_t rb;
    ar_ringbuf_init(&rb);
    assert(rb.struct_version == AR_WATCHDOG_STRUCT_VERSION);
    assert(rb.struct_size == (uint32_t)sizeof(rb));

    for (int i = 0; i < 100; ++i) {
        char line[64];
        int n = snprintf(line, sizeof(line), "line-%02d\n", i);
        assert(n > 0);
        ar_ringbuf_append(&rb, line, (size_t)n);
    }

    char snap[AR_RINGBUF_MAX_BYTES + 1U];
    size_t len = ar_ringbuf_snapshot(&rb, snap, sizeof(snap));
    assert(len > 0);
    assert(strstr(snap, "line-00\n") == NULL);
    assert(strstr(snap, "line-35\n") == NULL);
    assert(strstr(snap, "line-36\n") != NULL);
    assert(strstr(snap, "line-99\n") != NULL);

    /* Overflow > 16 KiB test */
    ar_ringbuf_reset(&rb);
    char big[20000];
    memset(big, 'A', sizeof(big));
    memcpy(big + sizeof(big) - 10, "TAIL_MARK\n", 10);
    ar_ringbuf_append(&rb, big, sizeof(big));
    len = ar_ringbuf_snapshot(&rb, snap, sizeof(snap));
    assert(len <= AR_RINGBUF_MAX_BYTES);
    assert(strstr(snap, "TAIL_MARK") != NULL);
}

static void test_child_stderr_pipe_and_crash_log(const char *tmp_dir) {
    int err_pipe[2] = {-1, -1};
    assert(pipe2(err_pipe, O_CLOEXEC) == 0);
    int fl = fcntl(err_pipe[0], F_GETFL, 0);
    assert(fl >= 0);
    assert(fcntl(err_pipe[0], F_SETFL, fl | O_NONBLOCK) == 0);

    char *argv[] = {
        (char *)"/bin/sh",
        (char *)"-c",
        (char *)"echo 'booting' >&2; echo 'FATAL_ERR_MSG' >&2; exit 1",
        NULL
    };

    int pid = ar_process_spawn_redirect("/bin/sh", argv, NULL, NULL,
                                        AR_PROCESS_FLAG_CLOSE_EXTRA_FDS,
                                        -1, err_pipe[1]);
    close(err_pipe[1]);
    assert(pid > 0);

    ar_log_ringbuf_t rb;
    ar_ringbuf_init(&rb);

    int code = 0;
    for (int i = 0; i < 100; ++i) {
        (void)ar_ringbuf_drain_fd(&rb, err_pipe[0], -1);
        if (ar_process_wait_status(pid, &code) != 0) {
            break;
        }
        ar_sleep_ms(20);
    }
    (void)ar_ringbuf_drain_fd(&rb, err_pipe[0], -1);
    close(err_pipe[0]);

    assert(code == 1);

    setenv("AR_LOG_DIR", tmp_dir, 1);
    char resolved_dir[1024];
    assert(ar_crash_resolve_log_dir(NULL, NULL, resolved_dir, sizeof(resolved_dir)) == 0);
    assert(strcmp(resolved_dir, tmp_dir) == 0);

    assert(ar_crash_write_log(resolved_dir, "test_app", pid, code, 0, &rb) == 0);

    char log_path[1280];
    snprintf(log_path, sizeof(log_path), "%s/test_app.crash.log", resolved_dir);
    char content[8192];
    size_t read_len = 0;
    assert(read_entire_file(log_path, content, sizeof(content), &read_len) == 0);
    assert(strstr(content, "exit_code=1") != NULL);
    assert(strstr(content, "signal=0") != NULL);
    assert(strstr(content, "FATAL_ERR_MSG") != NULL);
}

static void test_exponential_backoff_and_circuit_breaker(void) {
    ar_watchdog_config_t cfg;
    ar_watchdog_config_default(&cfg);
    assert(cfg.struct_version == AR_WATCHDOG_STRUCT_VERSION);
    assert(cfg.struct_size == (uint32_t)sizeof(cfg));

    /* Verify 1s -> 2s -> 4s -> 8s -> 16s -> 32s */
    assert(ar_watchdog_calc_backoff_ms(0, &cfg) == 1000U);
    assert(ar_watchdog_calc_backoff_ms(1, &cfg) == 2000U);
    assert(ar_watchdog_calc_backoff_ms(2, &cfg) == 4000U);
    assert(ar_watchdog_calc_backoff_ms(3, &cfg) == 8000U);
    assert(ar_watchdog_calc_backoff_ms(4, &cfg) == 16000U);
    assert(ar_watchdog_calc_backoff_ms(5, &cfg) == 32000U);
    assert(ar_watchdog_calc_backoff_ms(6, &cfg) == 32000U);

    cfg.max_restarts = 3U;
    cfg.window_sec = 60U;

    ar_watchdog_state_t wd;
    ar_watchdog_init(&wd, &cfg);
    assert(wd.struct_version == AR_WATCHDOG_STRUCT_VERSION);
    assert(wd.struct_size == (uint32_t)sizeof(wd));

    uint64_t t = 10000ULL;
    /* Crash 1 -> 1s */
    assert(ar_watchdog_record_crash(&wd, &cfg, t) == 0);
    assert(wd.last_backoff_ms == 1000U);
    assert(!wd.circuit_open);
    assert(!ar_watchdog_should_restart(&wd, t + 999ULL));
    assert(ar_watchdog_should_restart(&wd, t + 1000ULL));
    ar_watchdog_mark_restarted(&wd);

    /* Crash 2 -> 2s */
    t += 1000ULL;
    assert(ar_watchdog_record_crash(&wd, &cfg, t) == 0);
    assert(wd.last_backoff_ms == 2000U);
    assert(!wd.circuit_open);
    ar_watchdog_mark_restarted(&wd);

    /* Crash 3 -> 4s */
    t += 2000ULL;
    assert(ar_watchdog_record_crash(&wd, &cfg, t) == 0);
    assert(wd.last_backoff_ms == 4000U);
    assert(!wd.circuit_open);
    ar_watchdog_mark_restarted(&wd);

    /* Crash 4 within window -> exceeds max_restarts=3 -> circuit breaker trips */
    t += 4000ULL;
    assert(ar_watchdog_record_crash(&wd, &cfg, t) == -1);
    assert(wd.circuit_open);
    assert(!wd.restart_pending);
    assert(!ar_watchdog_should_restart(&wd, t + 1000000ULL));

    /* Reset restores normal operation */
    ar_watchdog_reset(&wd);
    assert(!wd.circuit_open);
    assert(ar_watchdog_record_crash(&wd, &cfg, t + 1000000ULL) == 0);
    assert(wd.last_backoff_ms == 1000U);
}

static void test_supervisor_crash_loop_circuit_breaker(const char *tmp_dir) {
    ar_supervisor_config_t scfg;
    memset(&scfg, 0, sizeof(scfg));
    snprintf(scfg.base_dir, sizeof(scfg.base_dir), "%s/sup", tmp_dir);
    snprintf(scfg.apps_dir, sizeof(scfg.apps_dir), "%s/sup/apps", tmp_dir);
    snprintf(scfg.run_dir, sizeof(scfg.run_dir), "%s/sup/run", tmp_dir);
    snprintf(scfg.trust_dir, sizeof(scfg.trust_dir), "%s/sup/trust", tmp_dir);
    snprintf(scfg.crash_log_dir, sizeof(scfg.crash_log_dir), "%s/sup_crashes", tmp_dir);
    scfg.profile = PROFILE_EDGE_PERF;
    ar_watchdog_config_default(&scfg.watchdog);
    scfg.watchdog.base_backoff_ms = 20U;
    scfg.watchdog.max_backoff_ms = 80U;
    scfg.watchdog.max_restarts = 2U;
    scfg.watchdog.window_sec = 60U;

    char trust_mkdir[1200];
    snprintf(trust_mkdir, sizeof(trust_mkdir), "mkdir -p '%s'", scfg.trust_dir);
    assert(system(trust_mkdir) == 0);

    ar_supervisor_context_t *ctx = NULL;
    assert(ar_supervisor_context_create_with_config(&scfg, &ctx) == 0);
    assert(ctx != NULL);

    /* Create a tiny crashing shell script app */
    char app_dir[1024];
    snprintf(app_dir, sizeof(app_dir), "%s/sup/apps/crasher", tmp_dir);
    char mkdir_cmd[1200];
    snprintf(mkdir_cmd, sizeof(mkdir_cmd), "mkdir -p '%s'", app_dir);
    assert(system(mkdir_cmd) == 0);

    char script_path[1200];
    snprintf(script_path, sizeof(script_path), "%s/crasher_bin", app_dir);
    FILE *src_bin = fopen(TEST_ISSUE15_CRASHER_PATH, "rb");
    assert(src_bin != NULL);
    assert(fseek(src_bin, 0, SEEK_END) == 0);
    long bin_sz = ftell(src_bin);
    assert(bin_sz > 0);
    assert(fseek(src_bin, 0, SEEK_SET) == 0);
    unsigned char *bin_buf = (unsigned char *)malloc((size_t)bin_sz);
    assert(bin_buf != NULL);
    assert(fread(bin_buf, 1, (size_t)bin_sz, src_bin) == (size_t)bin_sz);
    fclose(src_bin);

    FILE *sf = fopen(script_path, "wb");
    assert(sf != NULL);
    assert(fwrite(bin_buf, 1, (size_t)bin_sz, sf) == (size_t)bin_sz);
    fclose(sf);
    chmod(script_path, 0755);

    char pkg_path[1200];
    snprintf(pkg_path, sizeof(pkg_path), "%s/crasher.arapp", app_dir);
    zip_writer_t *zw = zip_open_arapp(pkg_path);
    assert(zw != NULL);
    assert(zip_add_entry(zw, "crasher_bin", ZIP_METHOD_STORED) == 0);
    assert(zip_write(zw, bin_buf, (int)bin_sz) == 0);
    assert(zip_close(zw) == 0);
    free(bin_buf);

    char seal_path[1200];
    snprintf(seal_path, sizeof(seal_path), "%s/.arapp_verified", app_dir);
    FILE *sealf = fopen(seal_path, "wb");
    assert(sealf != NULL);
    fputs("verified\n", sealf);
    fclose(sealf);

    ar_app_manifest_t m;
    memset(&m, 0, sizeof(m));
    snprintf(m.name, sizeof(m.name), "crasher");
    snprintf(m.entry, sizeof(m.entry), "crasher_bin");
    m.runtime = AR_RUNTIME_NATIVE;

    loader_app_t *app = ar_supervisor_register_app(ctx, &m, app_dir, pkg_path);
    assert(app != NULL);

    /* Initial start dies in spawn_survive_check -> crash #1 */
    (void)ar_supervisor_start_app(ctx, "crasher");
    assert(app->state == APP_CRASHED);
    assert(!app->watchdog.circuit_open);

    /* Pump reap_apps across backoff windows until circuit breaker trips */
    for (int i = 0; i < 15 && !app->watchdog.circuit_open; ++i) {
        ar_sleep_ms(30);
        ar_supervisor_reap_apps(ctx);
    }

    assert(app->watchdog.circuit_open);
    assert(app->state == APP_CRASHED);

    /* Further reap_apps must NOT restart when circuit_open is true */
    ar_sleep_ms(100);
    ar_supervisor_reap_apps(ctx);
    assert(app->state == APP_CRASHED);
    assert(app->pid == 0);

    char crash_log[1280];
    snprintf(crash_log, sizeof(crash_log), "%s/sup_crashes/crasher.crash.log", tmp_dir);
    char content[8192];
    size_t rlen = 0;
    assert(read_entire_file(crash_log, content, sizeof(content), &rlen) == 0);
    assert(strstr(content, "exit_code=2") != NULL);
    assert(strstr(content, "CRASH_LOOP_ERR") != NULL);

    ar_supervisor_context_destroy(ctx);
}

static void test_negative_security_cases(const char *tmp_dir) {
    ar_log_ringbuf_t rb;
    ar_ringbuf_init(&rb);
    ar_ringbuf_append(&rb, "safe", 4);

    /* 1. Path traversal & invalid app_id rejected (fail-closed) */
    assert(ar_crash_validate_app_id(NULL) == -1);
    assert(ar_crash_validate_app_id("") == -1);
    assert(ar_crash_validate_app_id(".") == -1);
    assert(ar_crash_validate_app_id("..") == -1);
    assert(ar_crash_validate_app_id("../evil") == -1);
    assert(ar_crash_validate_app_id("foo/bar") == -1);
    assert(ar_crash_validate_app_id("foo\\bar") == -1);
    assert(ar_crash_validate_app_id("foo..bar") == -1);
    assert(ar_crash_validate_app_id("foo bar") == -1);
    assert(ar_crash_write_log(tmp_dir, "../evil", 123, 1, 0, &rb) == -1);

    /* 2. Symlink O_NOFOLLOW rejected */
    char target_path[1280], link_path[1280];
    snprintf(target_path, sizeof(target_path), "%s/real_target.txt", tmp_dir);
    snprintf(link_path, sizeof(link_path), "%s/symapp.crash.log", tmp_dir);
    FILE *tf = fopen(target_path, "wb");
    assert(tf != NULL);
    fputs("untouched", tf);
    fclose(tf);
    assert(symlink(target_path, link_path) == 0);
    assert(ar_crash_write_log(tmp_dir, "symapp", 456, 1, 0, &rb) == -1);

    /* 3. Control characters & NUL sanitized */
    ar_ringbuf_reset(&rb);
    const char dirty[] = "hello\x00world\x1b[31m\x07\r\nnext";
    ar_ringbuf_append(&rb, dirty, sizeof(dirty) - 1U);
    assert(ar_crash_write_log(tmp_dir, "sanapp", 789, 1, 0, &rb) == 0);

    char san_log[1280];
    snprintf(san_log, sizeof(san_log), "%s/sanapp.crash.log", tmp_dir);
    char content[4096];
    size_t len = 0;
    assert(read_entire_file(san_log, content, sizeof(content), &len) == 0);
    assert(strlen(content) == len); /* No embedded NULs */
    assert(strchr(content, '\x1b') == NULL);
    assert(strchr(content, '\x07') == NULL);
    assert(strchr(content, '\r') == NULL);
    assert(strstr(content, "hello?world?[31m?\nnext") != NULL);
}

int main(void) {
    char tmp_dir[256];
    make_temp_dir(tmp_dir, sizeof(tmp_dir));

    test_ringbuf_limits();
    test_child_stderr_pipe_and_crash_log(tmp_dir);
    test_exponential_backoff_and_circuit_breaker();
    test_supervisor_crash_loop_circuit_breaker(tmp_dir);
    test_negative_security_cases(tmp_dir);

    rm_rf_test(tmp_dir);
    printf("All Issue #15 crash & watchdog tests passed!\n");
    return 0;
}
