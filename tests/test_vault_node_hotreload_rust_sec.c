/*
 * Copyright (c) 2027 ALRIGROUP and its affiliates.
 *
 * End-to-end verification of:
 *   1. Rust alrios-sec C-ABI FFI (app name, rel path, secret name, Landlock, SHA-256)
 *   2. Native Vault ALRIOS_SECRETS_DIR (0600 files from <data_dir>/secrets & vault store,
 *      never leaked into /proc/self/environ, fail-closed on 0644)
 *   3. Zero-downtime hotreload deploy for runtime: node apps (resolves declared entry,
 *      never fails looking for <app>_bin, delivers ALRIOS_SECRETS_DIR)
 */

#include "alrios/supervisor/context.h"
#include "alrios/supervisor/loader.h"
#include "alrios/vault/store.h"
#include "alrios/platform/aros_hal.h"
#ifdef ALRIOS_HAS_RUST_SEC
#include "alrios_sec.h"
#endif
#include "zip.h"

#include <assert.h>
#include <fcntl.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/stat.h>
#include <unistd.h>

static void mkdir_p(const char *path) {
    char cmd[1400];
    snprintf(cmd, sizeof(cmd), "mkdir -p '%s'", path);
    assert(system(cmd) == 0);
}

static void write_file_mode(const char *path, const char *content, mode_t mode) {
    int fd = open(path, O_WRONLY | O_CREAT | O_TRUNC, mode);
    assert(fd >= 0);
    size_t len = strlen(content);
    assert(write(fd, content, len) == (ssize_t)len);
    assert(fchmod(fd, mode) == 0);
    close(fd);
}

static int proc_self_environ_contains(const char *needle) {
    FILE *f = fopen("/proc/self/environ", "rb");
    if (!f) return 0;
    char buf[65536];
    size_t n = fread(buf, 1, sizeof(buf) - 1, f);
    fclose(f);
    size_t nlen = strlen(needle);
    for (size_t i = 0; i + nlen <= n; i++) {
        if (memcmp(buf + i, needle, nlen) == 0) {
            return 1;
        }
    }
    return 0;
}

static void test_rust_sec_ffi(const char *tmp_dir) {
#ifdef ALRIOS_HAS_RUST_SEC
    assert(alrios_sec_validate_app_name("arsynth") == ALRIOS_SEC_OK);
    assert(alrios_sec_validate_app_name("opendocs-worker_2.0") == ALRIOS_SEC_OK);
    assert(alrios_sec_validate_app_name("..") != ALRIOS_SEC_OK);
    assert(alrios_sec_validate_app_name("../escape") != ALRIOS_SEC_OK);
    assert(alrios_sec_validate_app_name("-dash") != ALRIOS_SEC_OK);
    assert(alrios_sec_validate_app_name(NULL) == ALRIOS_SEC_ERR_NULL);

    assert(alrios_sec_validate_rel_path("index.js") == ALRIOS_SEC_OK);
    assert(alrios_sec_validate_rel_path("dist/server.mjs") == ALRIOS_SEC_OK);
    assert(alrios_sec_validate_rel_path("../secret") != ALRIOS_SEC_OK);
    assert(alrios_sec_validate_rel_path("/etc/passwd") != ALRIOS_SEC_OK);
    assert(alrios_sec_validate_rel_path("dist\\server.js") != ALRIOS_SEC_OK);
    assert(alrios_sec_validate_rel_path("a\nb") != ALRIOS_SEC_OK);

    assert(alrios_sec_validate_secret_name("DISCORD_TOKEN") == ALRIOS_SEC_OK);
    assert(alrios_sec_validate_secret_name("db.pass-v1") == ALRIOS_SEC_OK);
    assert(alrios_sec_validate_secret_name("..") != ALRIOS_SEC_OK);
    assert(alrios_sec_validate_secret_name("a/b") != ALRIOS_SEC_OK);
    assert(alrios_sec_validate_secret_name("KEY=VAL") != ALRIOS_SEC_OK);

    char sanitized[256];
    assert(alrios_sec_sanitize_landlock_path("/usr//bin/node/", sanitized, sizeof(sanitized)) == ALRIOS_SEC_OK);
    assert(strcmp(sanitized, "/usr/bin/node") == 0);
    assert(alrios_sec_sanitize_landlock_path("/usr/../etc", sanitized, sizeof(sanitized)) != ALRIOS_SEC_OK);
    assert(alrios_sec_sanitize_landlock_path("relative/path", sanitized, sizeof(sanitized)) != ALRIOS_SEC_OK);

    char hash_file[512];
    snprintf(hash_file, sizeof(hash_file), "%s/sha_sample.bin", tmp_dir);
    write_file_mode(hash_file, "abc", 0600);
    assert(alrios_sec_sha256_verify_file(
               hash_file,
               "ba7816bf8f01cfea414140de5dae2223b00361a396177a9cb410ff61f20015ad") == ALRIOS_SEC_OK);
    assert(alrios_sec_sha256_verify_file(
               hash_file,
               "007816bf8f01cfea414140de5dae2223b00361a396177a9cb410ff61f20015ad") == ALRIOS_SEC_ERR_MISMATCH);
    printf("  [OK] Rust alrios-sec C-ABI FFI verified\n");
#else
    (void)tmp_dir;
    printf("  [SKIP] ALRIOS_HAS_RUST_SEC not enabled\n");
#endif
}

static void test_vault_secrets_dir(ar_supervisor_context_t *ctx, const char *base_dir) {
    char disk_secrets_dir[512];
    snprintf(disk_secrets_dir, sizeof(disk_secrets_dir), "%s/data/vaultapp/secrets", base_dir);
    mkdir_p(disk_secrets_dir);

    char secret_file[600];
    snprintf(secret_file, sizeof(secret_file), "%s/API_KEY", disk_secrets_dir);
    const char *secret_val = "alrios_disk_secret_never_in_environ_9876";
    write_file_mode(secret_file, secret_val, 0600);

    ar_app_manifest_t m;
    memset(&m, 0, sizeof(m));
    snprintf(m.name, sizeof(m.name), "vaultapp");
    m.secret_count = 1;
    snprintf(m.secrets[0], sizeof(m.secrets[0]), "API_KEY");

    /* 1. Succeeds when 0600 secret exists on disk */
    char out_dir[1024];
    assert(ar_supervisor_prepare_app_secrets_dir(ctx, &m, 0U, 0U, out_dir, sizeof(out_dir)) == 0);
    assert(out_dir[0] != '\0');

    /* Verify secrets_root is 0711 (traverse-only for UID-isolated apps) and app dir is 0700 */
    char secrets_root[1200];
    snprintf(secrets_root, sizeof(secrets_root), "%s/secrets", ctx->run_dir);
    struct stat st_root;
    assert(stat(secrets_root, &st_root) == 0);
    assert((st_root.st_mode & 0777) == 0711);
    struct stat st_app;
    assert(stat(out_dir, &st_app) == 0);
    assert((st_app.st_mode & 0777) == 0700);

    char materialized[1200];
    snprintf(materialized, sizeof(materialized), "%s/API_KEY", out_dir);
    struct stat st;
    assert(stat(materialized, &st) == 0);
    assert((st.st_mode & 0777) == 0600);

    FILE *f = fopen(materialized, "rb");
    assert(f != NULL);
    char buf[128] = {0};
    size_t n = fread(buf, 1, sizeof(buf) - 1, f);
    fclose(f);
    assert(n == strlen(secret_val));
    assert(strcmp(buf, secret_val) == 0);

    /* Secret MUST NEVER be in supervisor /proc/self/environ */
    assert(proc_self_environ_contains(secret_val) == 0);

    ar_supervisor_cleanup_app_secrets_dir(out_dir);
    assert(access(materialized, F_OK) != 0);

    /* 2. Fail-closed if disk secret has group/world readable mode (0644) */
    assert(chmod(secret_file, 0644) == 0);
    assert(ar_supervisor_prepare_app_secrets_dir(ctx, &m, 0U, 0U, out_dir, sizeof(out_dir)) != 0);

    /* 3. Fail-closed on traversal secret name */
    snprintf(m.secrets[0], sizeof(m.secrets[0]), "../etc/passwd");
    assert(ar_supervisor_prepare_app_secrets_dir(ctx, &m, 0U, 0U, out_dir, sizeof(out_dir)) != 0);

    printf("  [OK] Native Vault ALRIOS_SECRETS_DIR (0600 + fail-closed) verified\n");
}

static void test_node_hotreload_deploy(ar_supervisor_context_t *ctx, const char *tmp_dir, const char *base_dir) {
    /* Prepare a 0600 secret for the hot-reloaded Node app */
    char sec_dir[512];
    snprintf(sec_dir, sizeof(sec_dir), "%s/data/nodehot/secrets", base_dir);
    mkdir_p(sec_dir);
    char sec_file[600];
    snprintf(sec_file, sizeof(sec_file), "%s/HOT_TOKEN", sec_dir);
    write_file_mode(sec_file, "hot_secret_value_42", 0600);

    char proof_file[512];
    snprintf(proof_file, sizeof(proof_file), "%s/nodehot_proof.txt", tmp_dir);

    /* Build .arapp package with runtime: node and nested entry dist/server.js (NO nodehot_bin!) */
    const char *manifest_json =
        "ALRIGROUP@APPMAKE\n"
        "{\n"
        "  \"name\": \"nodehot\",\n"
        "  \"version\": \"1.0.0\",\n"
        "  \"runtime\": \"node\",\n"
        "  \"entry\": \"dist/server.js\",\n"
        "  \"secrets\": [\"HOT_TOKEN\"]\n"
        "}\n";

    char js_code[1024];
    snprintf(js_code, sizeof(js_code),
             "const fs = require('fs');\n"
             "const path = require('path');\n"
             "const dir = process.env.ALRIOS_SECRETS_DIR;\n"
             "const val = fs.readFileSync(path.join(dir, 'HOT_TOKEN'), 'utf8');\n"
             "const leaked = (process.env.HOT_TOKEN !== undefined);\n"
             "fs.writeFileSync('%s', val + ':' + (leaked ? 'LEAK' : 'SAFE'));\n"
             "setInterval(() => {}, 1000);\n",
             proof_file);

    char pkg_path[512];
    snprintf(pkg_path, sizeof(pkg_path), "%s/nodehot.arapp", tmp_dir);
    zip_writer_t *zw = zip_open_arapp(pkg_path);
    assert(zw != NULL);
    assert(zip_add_entry(zw, "nodehot.arappmake", ZIP_METHOD_STORED) == 0);
    assert(zip_write(zw, manifest_json, (int)strlen(manifest_json)) == 0);
    assert(zip_add_entry(zw, "dist/server.js", ZIP_METHOD_STORED) == 0);
    assert(zip_write(zw, js_code, (int)strlen(js_code)) == 0);
    assert(zip_close(zw) == 0);

    char log_buf[512] = {0};
    int rc = ar_supervisor_hotreload_deploy(ctx, "nodehot", pkg_path, log_buf, sizeof(log_buf));
    if (rc != 0) {
        fprintf(stderr, "hotreload failed (rc=%d): %s\n", rc, log_buf);
    }
    assert(rc == 0);
    assert(strstr(log_buf, "OK:") != NULL);

    /* Wait briefly for Node to write proof_file */
    int found = 0;
    for (int i = 0; i < 30; i++) {
        if (access(proof_file, F_OK) == 0) {
            found = 1;
            break;
        }
        ar_sleep_ms(50);
    }
    assert(found == 1);

    FILE *pf = fopen(proof_file, "rb");
    assert(pf != NULL);
    char proof[128] = {0};
    size_t pn = fread(proof, 1, sizeof(proof) - 1, pf);
    fclose(pf);
    assert(pn > 0);
    assert(strcmp(proof, "hot_secret_value_42:SAFE") == 0);

    printf("  [OK] Node hotreload deploy (entry dist/server.js + ALRIOS_SECRETS_DIR) verified\n");
}

int main(void) {
    char tmp_dir[256];
    snprintf(tmp_dir, sizeof(tmp_dir), "/tmp/alrios_vault_hotreload_sec_%d", (int)getpid());
    mkdir_p(tmp_dir);

    ar_supervisor_config_t scfg;
    memset(&scfg, 0, sizeof(scfg));
    snprintf(scfg.base_dir, sizeof(scfg.base_dir), "%s/sup", tmp_dir);
    snprintf(scfg.apps_dir, sizeof(scfg.apps_dir), "%s/sup/apps", tmp_dir);
    snprintf(scfg.run_dir, sizeof(scfg.run_dir), "%s/sup/run", tmp_dir);
    snprintf(scfg.trust_dir, sizeof(scfg.trust_dir), "%s/sup/trust", tmp_dir);
    snprintf(scfg.crash_log_dir, sizeof(scfg.crash_log_dir), "%s/sup_crashes", tmp_dir);
    scfg.profile = PROFILE_EDGE_PERF;
    ar_watchdog_config_default(&scfg.watchdog);
    mkdir_p(scfg.base_dir);
    mkdir_p(scfg.apps_dir);
    mkdir_p(scfg.run_dir);
    mkdir_p(scfg.trust_dir);

    ar_supervisor_context_t *ctx = NULL;
    assert(ar_supervisor_context_create_with_config(&scfg, &ctx) == 0);
    assert(ctx != NULL);

    test_rust_sec_ffi(tmp_dir);
    test_vault_secrets_dir(ctx, scfg.base_dir);
    test_node_hotreload_deploy(ctx, tmp_dir, scfg.base_dir);

    ar_supervisor_context_destroy(ctx);

    /* Verify hotreload slot secrets directory was scrubbed on supervisor destroy */
    char hot_sec_dir[1200];
    snprintf(hot_sec_dir, sizeof(hot_sec_dir), "%s/secrets/nodehot_s0/HOT_TOKEN", scfg.run_dir);
    assert(access(hot_sec_dir, F_OK) != 0);

    char cleanup[400];
    snprintf(cleanup, sizeof(cleanup), "rm -rf '%s'", tmp_dir);
    assert(system(cleanup) == 0);

    printf("test_vault_node_hotreload_rust_sec: ALL PASSED\n");
    return 0;
}
