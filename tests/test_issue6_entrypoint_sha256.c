/*
 * Copyright (c) 2026 ALRIGROUP and its affiliates.
 * Engineered and maintained by ALRI Development.
 *
 * This code is licensed under the ARGLP - ALRI GROUP LICENSE PERMISSIVE
 * found in the LICENSE file in the root directory of this source tree
 * and at: https://github.com/alrigroup/licenses
 */

#include "alrios/supervisor/loader.h"
#include "alrios/package/arpkg.h"
#include "zip.h"

#include <errno.h>
#include <fcntl.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/stat.h>
#include <unistd.h>

#define ASSERT_TRUE(cond) do { \
    if (!(cond)) { \
        fprintf(stderr, "FAIL at %s:%d: %s\n", __FILE__, __LINE__, #cond); \
        return 1; \
    } \
} while (0)

static int write_bytes_file(const char *path, const void *data, size_t len) {
    FILE *f = fopen(path, "wb");
    if (!f) return -1;
    if (len > 0 && fwrite(data, 1, len, f) != len) {
        fclose(f);
        return -1;
    }
    if (fclose(f) != 0) return -1;
    return 0;
}

static void cleanup_dir(const char *dir) {
    char cmd[1200];
    int n = snprintf(cmd, sizeof(cmd), "rm -rf \"%s\"", dir);
    if (n > 0 && (size_t)n < sizeof(cmd)) {
        (void)system(cmd);
    }
}

static int test_zip_arapp_verification(const char *workdir) {
    char pkg_path[1024];
    char app_dir[1024];
    char entry_path[1024];
    char db_path[1024];
    char symlink_target[1024];
    char symlink_path[1024];
    const char *entry_name = "bin/app.bin";
    const char payload[] = "\x7f" "ELF-fake-entrypoint-binary-payload-v1";
    const char manifest[] = "{\"name\":\"testapp\",\"entry\":\"bin/app.bin\"}";

    ASSERT_TRUE(snprintf(pkg_path, sizeof(pkg_path), "%s/testapp.arapp", workdir) < (int)sizeof(pkg_path));
    ASSERT_TRUE(snprintf(app_dir, sizeof(app_dir), "%s/extracted", workdir) < (int)sizeof(app_dir));
    ASSERT_TRUE(snprintf(entry_path, sizeof(entry_path), "%s/%s", app_dir, entry_name) < (int)sizeof(entry_path));
    ASSERT_TRUE(snprintf(db_path, sizeof(db_path), "%s/state.db", app_dir) < (int)sizeof(db_path));
    ASSERT_TRUE(snprintf(symlink_target, sizeof(symlink_target), "%s/evil.bin", workdir) < (int)sizeof(symlink_target));
    ASSERT_TRUE(snprintf(symlink_path, sizeof(symlink_path), "%s/bin/sym.bin", app_dir) < (int)sizeof(symlink_path));

    /* Build a valid .arapp (ALRIGROUP@APP + ZIP) */
    zip_writer_t *zw = zip_open_arapp(pkg_path);
    ASSERT_TRUE(zw != NULL);
    ASSERT_TRUE(zip_add_entry(zw, "manifest.json", ZIP_METHOD_STORED) == 0);
    ASSERT_TRUE(zip_write(zw, manifest, (int)(sizeof(manifest) - 1U)) == 0);
    ASSERT_TRUE(zip_add_entry(zw, entry_name, ZIP_METHOD_STORED) == 0);
    ASSERT_TRUE(zip_write(zw, payload, (int)(sizeof(payload) - 1U)) == 0);
    ASSERT_TRUE(zip_close(zw) == 0);

    /* Extract package into app_dir */
    ASSERT_TRUE(mkdir(app_dir, 0755) == 0);
    zip_reader_t *zr = zip_reader_open_arapp(pkg_path);
    ASSERT_TRUE(zr != NULL);
    int count = zip_reader_count(zr);
    ASSERT_TRUE(count == 2);
    for (int i = 0; i < count; i++) {
        ASSERT_TRUE(zip_reader_extract(zr, i, app_dir) == 0);
    }
    zip_reader_close(zr);

    /* 1. Positive: valid extracted .arapp passes verification even with modified adjacent .db */
    ASSERT_TRUE(write_bytes_file(db_path, "db-v1", 5) == 0);
    ASSERT_TRUE(ar_supervisor_verify_entrypoint_sha256(app_dir, entry_name, pkg_path) == 0);
    ASSERT_TRUE(write_bytes_file(db_path, "db-v2-mutated-runtime-data", 26) == 0);
    ASSERT_TRUE(ar_supervisor_verify_entrypoint_sha256(app_dir, entry_name, pkg_path) == 0);

    /* 2. Negative: 1-byte tampering while preserving mtime via utimensat() MUST fail */
    struct stat orig_st;
    ASSERT_TRUE(stat(entry_path, &orig_st) == 0);

    FILE *tf = fopen(entry_path, "r+b");
    ASSERT_TRUE(tf != NULL);
    ASSERT_TRUE(fseek(tf, 5, SEEK_SET) == 0);
    int ch = fgetc(tf);
    ASSERT_TRUE(ch != EOF);
    ASSERT_TRUE(fseek(tf, 5, SEEK_SET) == 0);
    ASSERT_TRUE(fputc(ch ^ 0x01, tf) != EOF);
    ASSERT_TRUE(fclose(tf) == 0);

    struct timespec times[2];
    times[0] = orig_st.st_atim;
    times[1] = orig_st.st_mtim;
    ASSERT_TRUE(utimensat(AT_FDCWD, entry_path, times, 0) == 0);

    ASSERT_TRUE(ar_supervisor_verify_entrypoint_sha256(app_dir, entry_name, pkg_path) != 0);

    /* 3. Negative: entrypoint replaced by symlink MUST fail (O_NOFOLLOW) */
    ASSERT_TRUE(write_bytes_file(symlink_target, payload, sizeof(payload) - 1U) == 0);
    ASSERT_TRUE(unlink(entry_path) == 0);
    ASSERT_TRUE(symlink(symlink_target, entry_path) == 0);
    ASSERT_TRUE(ar_supervisor_verify_entrypoint_sha256(app_dir, entry_name, pkg_path) != 0);

    /* 4. Negative: missing entrypoint, missing package entry, and path traversal */
    ASSERT_TRUE(unlink(entry_path) == 0);
    ASSERT_TRUE(ar_supervisor_verify_entrypoint_sha256(app_dir, entry_name, pkg_path) != 0);
    ASSERT_TRUE(ar_supervisor_verify_entrypoint_sha256(app_dir, "bin/nonexistent.bin", pkg_path) != 0);
    ASSERT_TRUE(ar_supervisor_verify_entrypoint_sha256(app_dir, "../evil.bin", pkg_path) != 0);

    return 0;
}

static int test_arpkg_verification(const char *workdir) {
    char src_dir[1024];
    char pkg_path[1024];
    char out_dir[1024];
    char entry_src[1024];
    char entry_out[1024];
    const char payload[] = "#!/bin/sh\necho hello\n";

    ASSERT_TRUE(snprintf(src_dir, sizeof(src_dir), "%s/arpkg_src", workdir) < (int)sizeof(src_dir));
    ASSERT_TRUE(snprintf(pkg_path, sizeof(pkg_path), "%s/app.arpkg", workdir) < (int)sizeof(pkg_path));
    ASSERT_TRUE(snprintf(out_dir, sizeof(out_dir), "%s/arpkg_out", workdir) < (int)sizeof(out_dir));
    ASSERT_TRUE(snprintf(entry_src, sizeof(entry_src), "%s/run.sh", src_dir) < (int)sizeof(entry_src));
    ASSERT_TRUE(snprintf(entry_out, sizeof(entry_out), "%s/run.sh", out_dir) < (int)sizeof(entry_out));

    ASSERT_TRUE(mkdir(src_dir, 0755) == 0);
    ASSERT_TRUE(write_bytes_file(entry_src, payload, sizeof(payload) - 1U) == 0);
    ASSERT_TRUE(arpkg_pack_normal(src_dir, pkg_path) == ARPKG_OK);
    ASSERT_TRUE(arpkg_unpack(pkg_path, out_dir, NULL) == ARPKG_OK);

    ASSERT_TRUE(ar_supervisor_verify_entrypoint_sha256(out_dir, "run.sh", pkg_path) == 0);

    /* Tamper 1 byte in extracted arpkg entrypoint */
    FILE *tf = fopen(entry_out, "r+b");
    ASSERT_TRUE(tf != NULL);
    ASSERT_TRUE(fseek(tf, 0, SEEK_SET) == 0);
    ASSERT_TRUE(fputc('X', tf) != EOF);
    ASSERT_TRUE(fclose(tf) == 0);

    ASSERT_TRUE(ar_supervisor_verify_entrypoint_sha256(out_dir, "run.sh", pkg_path) != 0);
    return 0;
}

int main(void) {
    char tmpl[] = "/tmp/alrios_issue6_test_XXXXXX";
    char *workdir = mkdtemp(tmpl);
    ASSERT_TRUE(workdir != NULL);

    int rc = 0;
    if (test_zip_arapp_verification(workdir) != 0) {
        rc = 1;
    }
    if (rc == 0 && test_arpkg_verification(workdir) != 0) {
        rc = 1;
    }

    cleanup_dir(workdir);
    if (rc == 0) {
        printf("PASS: test_issue6_entrypoint_sha256\n");
    }
    return rc;
}
