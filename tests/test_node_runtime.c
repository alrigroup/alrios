/*
 * Node/runtime spawn regression test.
 *
 * Reproduces the supervisor path that broke opendocs-worker and arsynth:
 * a script runtime must be resolved to an absolute executable, Landlock must
 * include the runtime's real path, and a missing runtime must leave a
 * structured failure instead of the old opaque "start failed".
 */
#include "alrios/supervisor/context.h"
#include "alrios/supervisor/loader.h"
#include "alrios/platform/aros_hal.h"
#include "zip.h"

#include <assert.h>
#include <errno.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/stat.h>
#include <unistd.h>

static void make_temp_dir(char *out, size_t cap) {
    snprintf(out, cap, "/tmp/alrios_node_runtime_test_%d", (int)getpid());
    mkdir(out, 0700);
}

static void mkdir_p(const char *path) {
    char cmd[1400];
    snprintf(cmd, sizeof(cmd), "mkdir -p '%s'", path);
    assert(system(cmd) == 0);
}

static void write_file(const char *path, const char *content) {
    FILE *f = fopen(path, "wb");
    assert(f != NULL);
    assert(fwrite(content, 1, strlen(content), f) == strlen(content));
    fclose(f);
}

static void build_package(const char *app_dir, const char *pkg_path,
                          const char *entry_name) {
    char entry_path[1400];
    snprintf(entry_path, sizeof(entry_path), "%s/%s", app_dir, entry_name);
    FILE *src = fopen(entry_path, "rb");
    assert(src != NULL);
    assert(fseek(src, 0, SEEK_END) == 0);
    long size = ftell(src);
    assert(size > 0);
    assert(fseek(src, 0, SEEK_SET) == 0);
    unsigned char *buf = (unsigned char *)malloc((size_t)size);
    assert(buf != NULL);
    assert(fread(buf, 1, (size_t)size, src) == (size_t)size);
    fclose(src);

    zip_writer_t *zw = zip_open_arapp(pkg_path);
    assert(zw != NULL);
    assert(zip_add_entry(zw, entry_name, ZIP_METHOD_STORED) == 0);
    assert(zip_write(zw, buf, (int)size) == 0);
    assert(zip_close(zw) == 0);
    free(buf);
}

static loader_app_t *register_script_app(ar_supervisor_context_t *ctx,
                                         const char *name, const char *app_dir,
                                         const char *entry,
                                         ar_runtime_t runtime) {
    char pkg_path[1400];
    snprintf(pkg_path, sizeof(pkg_path), "%s/%s.arapp", app_dir, name);
    build_package(app_dir, pkg_path, entry);

    char seal_path[1400];
    snprintf(seal_path, sizeof(seal_path), "%s/.arapp_verified", app_dir);
    write_file(seal_path, "verified\n");

    ar_app_manifest_t m;
    memset(&m, 0, sizeof(m));
    snprintf(m.name, sizeof(m.name), "%s", name);
    snprintf(m.entry, sizeof(m.entry), "%s", entry);
    m.runtime = runtime;
    return ar_supervisor_register_app(ctx, &m, app_dir, pkg_path);
}

int main(void) {
    char tmp_dir[256];
    make_temp_dir(tmp_dir, sizeof(tmp_dir));

    ar_supervisor_config_t scfg;
    memset(&scfg, 0, sizeof(scfg));
    snprintf(scfg.base_dir, sizeof(scfg.base_dir), "%s/sup", tmp_dir);
    snprintf(scfg.apps_dir, sizeof(scfg.apps_dir), "%s/sup/apps", tmp_dir);
    snprintf(scfg.run_dir, sizeof(scfg.run_dir), "%s/sup/run", tmp_dir);
    snprintf(scfg.trust_dir, sizeof(scfg.trust_dir), "%s/sup/trust", tmp_dir);
    snprintf(scfg.crash_log_dir, sizeof(scfg.crash_log_dir), "%s/sup_crashes", tmp_dir);
    scfg.profile = PROFILE_EDGE_PERF;
    ar_watchdog_config_default(&scfg.watchdog);
    mkdir_p(scfg.trust_dir);
    mkdir_p(scfg.base_dir);
    mkdir_p(scfg.apps_dir);
    mkdir_p(scfg.run_dir);

    ar_supervisor_context_t *ctx = NULL;
    assert(ar_supervisor_context_create_with_config(&scfg, &ctx) == 0);
    assert(ctx != NULL);

    /* 1. A healthy Node app must start inside the supervisor. */
    char node_dir[1400];
    snprintf(node_dir, sizeof(node_dir), "%s/nodetest", scfg.apps_dir);
    mkdir_p(node_dir);
    char node_entry[1500];
    snprintf(node_entry, sizeof(node_entry), "%s/index.js", node_dir);
    write_file(node_entry, "setInterval(() => {}, 1000);\n");
    loader_app_t *node_app = register_script_app(ctx, "nodetest", node_dir,
                                                 "index.js", AR_RUNTIME_NODE);
    assert(node_app != NULL);

    assert(ar_supervisor_start_app(ctx, "nodetest") == 0);
    assert(node_app->state == APP_RUNNING);
    assert(node_app->pid > 0);
    assert(node_app->last_start_stage[0] == '\0');

    char status[2048];
    assert(ar_supervisor_status_detail_app(ctx, "nodetest", status, sizeof(status)) == 0);
    assert(strstr(status, "STATE: RUNNING") != NULL);

    char doctor[8192];
    assert(ar_supervisor_doctor_app(ctx, "nodetest", doctor, sizeof(doctor)) == 0);
    assert(strstr(doctor, "verdict  : READY") != NULL);
    assert(strstr(doctor, "resolve  : [ok] node -> /") != NULL);

    /* 2. A missing runtime must produce a structured failure + failure.json. */
    char ruby_dir[1400];
    snprintf(ruby_dir, sizeof(ruby_dir), "%s/rubytest", scfg.apps_dir);
    mkdir_p(ruby_dir);
    char ruby_entry[1500];
    snprintf(ruby_entry, sizeof(ruby_entry), "%s/index.rb", ruby_dir);
    write_file(ruby_entry, "puts 'never runs'\n");
    loader_app_t *ruby_app = register_script_app(ctx, "rubytest", ruby_dir,
                                                 "index.rb", AR_RUNTIME_RUBY);
    assert(ruby_app != NULL);

    const char *saved_path = getenv("PATH");
    char path_copy[4096];
    snprintf(path_copy, sizeof(path_copy), "%s", saved_path ? saved_path : "");
    assert(setenv("PATH", "/nonexistent-alrios-path", 1) == 0);

    assert(ar_supervisor_start_app(ctx, "rubytest") == -1);
    assert(strcmp(ruby_app->last_start_stage, "RUNTIME_NOT_FOUND") == 0);
    assert(ruby_app->last_start_errno == ENOENT);

    char stage[32];
    char detail[256];
    int error_code = 0;
    assert(ar_supervisor_get_app_failure(ctx, "rubytest", stage, sizeof(stage),
                                         &error_code, detail, sizeof(detail)) == 0);
    assert(strcmp(stage, "RUNTIME_NOT_FOUND") == 0);
    assert(error_code == ENOENT);
    assert(strstr(detail, "not found in PATH") != NULL);

    char failure_json[1500];
    snprintf(failure_json, sizeof(failure_json), "%s/logs/apps/rubytest/failure.json",
             scfg.base_dir);
    FILE *f = fopen(failure_json, "rb");
    assert(f != NULL);
    char json[2048];
    size_t json_len = fread(json, 1, sizeof(json) - 1, f);
    fclose(f);
    json[json_len] = '\0';
    assert(strstr(json, "\"stage\": \"RUNTIME_NOT_FOUND\"") != NULL);
    assert(strstr(json, "\"errno\": 2") != NULL);

    assert(ar_supervisor_doctor_app(ctx, "rubytest", doctor, sizeof(doctor)) == -1);
    assert(strstr(doctor, "not found in PATH") != NULL);
    assert(strstr(doctor, "verdict  : FAILED") != NULL);

    assert(setenv("PATH", path_copy, 1) == 0);

    assert(ar_supervisor_stop_app(ctx, "nodetest") == 0);
    assert(node_app->state == APP_STOPPED);

    ar_supervisor_context_destroy(ctx);
    char cleanup[400];
    snprintf(cleanup, sizeof(cleanup), "rm -rf '%s'", tmp_dir);
    assert(system(cleanup) == 0);

    printf("node runtime spawn + diagnostics: ok\n");
    return 0;
}
