/*
 * Copyright (c) 2026 ALRIGROUP and its affiliates.
 * Issue #10 Tests: *.arappmanifest, *.arappmake, *.arlock and armake Allowlist Gate
 */

#ifndef _GNU_SOURCE
#define _GNU_SOURCE
#endif

#include "alrios/manifest/arapp_standard.h"

#include <assert.h>
#include <openssl/evp.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/stat.h>
#include <unistd.h>

static void sha256_hex_buf(const char *data, size_t len, char out_hex[65]) {
    uint8_t digest[32];
    unsigned int dlen = 0;
    EVP_MD_CTX *md = EVP_MD_CTX_new();
    assert(md != NULL);
    assert(EVP_DigestInit_ex(md, EVP_sha256(), NULL) == 1);
    assert(EVP_DigestUpdate(md, data, len) == 1);
    assert(EVP_DigestFinal_ex(md, digest, &dlen) == 1 && dlen == 32);
    EVP_MD_CTX_free(md);

    for (size_t i = 0; i < 32; i++) {
        snprintf(out_hex + (i * 2), 3, "%02x", digest[i]);
    }
    out_hex[64] = '\0';
}

int main(void) {
    /* 1. Parse spec_version=3 and assets[] */
    const char *manifest_json =
        "{"
        "  \"spec_version\": 3,"
        "  \"name\": \"arsynth\","
        "  \"version\": \"3.0.0\","
        "  \"runtime\": \"native\","
        "  \"entry\": \"arsynth_bin\","
        "  \"assets\": [\"assets/logo.png\", \"assets/robots.txt\"]"
        "}";

    ar_app_manifest_t m;
    assert(ar_manifest_parse(manifest_json, &m) == 0);
    assert(m.spec_version == 3);
    assert(m.asset_count == 2);
    assert(strcmp(m.assets[0], "assets/logo.png") == 0);

    char err[256] = {0};

    /* 2. Positive: compiled entrypoint + declared assets pass allowlist gate */
    const char *good_payload[] = { "arsynth_bin", "assets/logo.png", "assets/robots.txt" };
    assert(alrios_arapp_validate_allowlist(&m, good_payload, 3, err, sizeof(err)) == 0);

    /* 3. Negative: .env, .db, .key, loose .c/.py/.js, or undeclared asset rejected */
    const char *bad_env[] = { "arsynth_bin", ".env" };
    assert(alrios_arapp_validate_allowlist(&m, bad_env, 2, err, sizeof(err)) != 0);

    const char *bad_db[] = { "arsynth_bin", "data/ardcbot.db" };
    assert(alrios_arapp_validate_allowlist(&m, bad_db, 2, err, sizeof(err)) != 0);

    const char *bad_src[] = { "arsynth_bin", "src/main.c" };
    assert(alrios_arapp_validate_allowlist(&m, bad_src, 2, err, sizeof(err)) != 0);

    const char *bad_py[] = { "arsynth_bin", "bot.py" };
    assert(alrios_arapp_validate_allowlist(&m, bad_py, 2, err, sizeof(err)) != 0);

    const char *bad_undeclared[] = { "arsynth_bin", "assets/secret.txt" };
    assert(alrios_arapp_validate_allowlist(&m, bad_undeclared, 2, err, sizeof(err)) != 0);

    /* 4. Layout & .arlock verification */
    char tmpdir[] = "/tmp/alrios_test_issue10_XXXXXX";
    assert(mkdtemp(tmpdir) != NULL);

    /* Missing .arappmanifest/.arappmake and traversal app_name must fail for v3 */
    assert(alrios_arapp_validate_layout(tmpdir, "arsynth", 3, err, sizeof(err)) != 0);
    assert(alrios_arapp_validate_layout(tmpdir, "../escape", 3, err, sizeof(err)) != 0);

    char p_manifest[512], p_make[512], p_dep[512], p_lock[512];
    snprintf(p_manifest, sizeof(p_manifest), "%s/arsynth.arappmanifest", tmpdir);
    snprintf(p_make, sizeof(p_make), "%s/arsynth.arappmake", tmpdir);
    snprintf(p_dep, sizeof(p_dep), "%s/libdep.so", tmpdir);
    snprintf(p_lock, sizeof(p_lock), "%s/arsynth.arlock", tmpdir);

    FILE *f = fopen(p_manifest, "w"); assert(f != NULL); fputs(manifest_json, f); fclose(f);
    f = fopen(p_make, "w"); assert(f != NULL); fputs("{\"name\":\"arsynth\"}", f); fclose(f);
    assert(alrios_arapp_validate_layout(tmpdir, "arsynth", 3, err, sizeof(err)) == 0);

    const char *dep_bytes = "ELF-DEP-V3";
    f = fopen(p_dep, "wb"); assert(f != NULL); fwrite(dep_bytes, 1, strlen(dep_bytes), f); fclose(f);

    char hex[65];
    sha256_hex_buf(dep_bytes, strlen(dep_bytes), hex);
    f = fopen(p_lock, "w"); assert(f != NULL);
    fprintf(f, "sha256:%s  libdep.so\n", hex);
    fclose(f);

    assert(alrios_arlock_verify_file(p_lock, tmpdir, err, sizeof(err)) == 0);

    /* Tamper dependency -> .arlock must fail closed */
    f = fopen(p_dep, "wb"); assert(f != NULL); fwrite("ELF-DEP-X3", 1, 10, f); fclose(f);
    assert(alrios_arlock_verify_file(p_lock, tmpdir, err, sizeof(err)) != 0);

    unlink(p_lock); unlink(p_dep); unlink(p_make); unlink(p_manifest); rmdir(tmpdir);

    printf("test_issue10_arapp_standard: ALL PASSED\n");
    return 0;
}
