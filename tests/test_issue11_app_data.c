/*
 * Copyright (c) 2026 ALRIGROUP and its affiliates.
 * Issue #11 Tests: Android-style isolated App Data API (ar_app_data_*)
 */

#ifndef _GNU_SOURCE
#define _GNU_SOURCE
#endif

#include "alrios/sdk/app.h"

#include <assert.h>
#include <errno.h>
#include <fcntl.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/stat.h>
#include <unistd.h>

static void make_temp_dir(char *out, size_t out_sz) {
    snprintf(out, out_sz, "/tmp/alrios_test_issue11_XXXXXX");
    char *res = mkdtemp(out);
    assert(res != NULL);
}

static void cleanup_dir(const char *path) {
    char cmd[1024];
    snprintf(cmd, sizeof(cmd), "rm -rf '%s'", path);
    (void)system(cmd);
}

int main(void) {
    char root[512];
    make_temp_dir(root, sizeof(root));

    ar_app_descriptor_t desc = {
        .app_id = "testapp.v3",
        .version = "3.0.0"
    };
    ar_app_context_t *ctx = ar_app_context_create(&desc);
    assert(ctx != NULL);

    /* Without data root configured, operations fail closed */
    assert(ar_app_data_mkdir(ctx, "a", 0) == AR_APP_ERR_STATE);

    assert(ar_app_context_set_data_root(ctx, root) == AR_APP_OK);

    /* 1. Positive: nested mkdir, write, list, read, recursive delete */
    assert(ar_app_data_mkdir(ctx, "x/y", 0) == -ENOENT);
    assert(ar_app_data_mkdir(ctx, "a/b/c", 1) == AR_APP_OK);

    const char payload[] = "SQLite format 3\0test-db-payload";
    assert(ar_app_data_write(ctx, "a/b/c/test.db", payload, sizeof(payload)) == AR_APP_OK);

    ar_app_data_entry_t entries[16];
    size_t count = 0;
    assert(ar_app_data_list(ctx, "a/b/c", entries, 16, &count) == AR_APP_OK);
    assert(count == 1);
    assert(entries[0].struct_version == AR_APP_DATA_ENTRY_VERSION);
    assert(entries[0].struct_size == sizeof(ar_app_data_entry_t));
    assert(strcmp(entries[0].name, "test.db") == 0);
    assert(entries[0].is_dir == 0);
    assert(entries[0].size == sizeof(payload));

    char read_buf[128];
    size_t bytes_read = 0;
    assert(ar_app_data_read(ctx, "a/b/c/test.db", read_buf, sizeof(read_buf), &bytes_read) == AR_APP_OK);
    assert(bytes_read == sizeof(payload));
    assert(memcmp(read_buf, payload, sizeof(payload)) == 0);

    /* Root listing */
    assert(ar_app_data_list(ctx, NULL, entries, 16, &count) == AR_APP_OK);
    assert(count == 1);
    assert(strcmp(entries[0].name, "a") == 0);
    assert(entries[0].is_dir == 1);

    /* Non-recursive delete on non-empty dir must fail */
    assert(ar_app_data_delete(ctx, "a", 0) < 0);

    /* Recursive delete succeeds */
    assert(ar_app_data_delete(ctx, "a", 1) == 0);
    assert(ar_app_data_list(ctx, "", entries, 16, &count) == AR_APP_OK);
    assert(count == 0);

    /* 2. Negative: path traversal, absolute paths, backslashes, dot components */
    assert(ar_app_data_open(ctx, "../../etc/passwd", O_RDONLY, 0) < 0);
    assert(ar_app_data_open(ctx, "/etc/shadow", O_RDONLY, 0) < 0);
    assert(ar_app_data_open(ctx, "foo/../bar", O_RDONLY, 0) < 0);
    assert(ar_app_data_open(ctx, "./foo", O_RDONLY, 0) < 0);
    assert(ar_app_data_open(ctx, "foo\\bar", O_RDONLY, 0) < 0);
    assert(ar_app_data_open(ctx, "", O_RDONLY, 0) < 0);
    assert(ar_app_data_open(ctx, NULL, O_RDONLY, 0) < 0);
    assert(ar_app_data_mkdir(ctx, "../escape", 1) < 0);
    assert(ar_app_data_delete(ctx, "../../etc", 1) < 0);

    /* 3. Negative: symlink escape to /etc inside data root */
    char link_path[600];
    snprintf(link_path, sizeof(link_path), "%s/escape_link", root);
    assert(symlink("/etc", link_path) == 0);

    assert(ar_app_data_open(ctx, "escape_link/passwd", O_RDONLY, 0) < 0);
    assert(ar_app_data_list(ctx, "escape_link", entries, 16, &count) < 0);

    ar_app_context_destroy(ctx);
    cleanup_dir(root);

    printf("test_issue11_app_data: ALL PASSED\n");
    return 0;
}
