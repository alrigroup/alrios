/*
 * Runtime resolution regression test.
 *
 * Script apps (node/python/...) must be resolved to an absolute path before
 * entering the supervisor's Landlock/exec path. A bare name is either looked
 * up relative to the app directory (when envp is non-NULL) or denied by
 * Landlock because the real binary was never added to the read/execute roots.
 */
#include "ar_path.h"

#include <assert.h>
#include <stdio.h>
#include <string.h>
#include <unistd.h>
#include <sys/stat.h>

static void test_path_lookup(void) {
    char resolved[1024];

    assert(ar_path_resolve("node", resolved, sizeof(resolved)) == 0);
    assert(resolved[0] == '/');
    assert(access(resolved, X_OK) == 0);

    char by_path[1024];
    assert(ar_path_resolve(resolved, by_path, sizeof(by_path)) == 0);
    assert(strcmp(by_path, resolved) == 0);

    assert(ar_path_resolve("definitely-not-a-real-runtime-xyz", resolved,
                           sizeof(resolved)) == -1);
}

static void test_registered_runtime(void) {
    char resolved[1024];

    assert(ar_path_register("resolver-test", "/bin/sh") == 0);
    assert(ar_path_exists("resolver-test") == 1);
    assert(ar_path_resolve("resolver-test", resolved, sizeof(resolved)) == 0);
    assert(strcmp(resolved, "/bin/sh") == 0);
}

static void test_missing_registered_path(void) {
    char resolved[1024];

    assert(ar_path_register("resolver-missing", "/nonexistent/alrios-runtime") == 0);
    /* Registered but not executable: fall through to PATH (and then fail). */
    assert(ar_path_resolve("resolver-missing", resolved, sizeof(resolved)) == -1);
}

int main(void) {
    test_path_lookup();
    test_registered_runtime();
    test_missing_registered_path();
    printf("runtime resolution: ok\n");
    return 0;
}
