/*
 * Copyright (c) 2026 ALRIGROUP and its affiliates.
 * Issue #8 Tests: AOT JS/Python compilation plans + SO_PEERCRED authenticated ar_ipc
 */

#ifndef _GNU_SOURCE
#define _GNU_SOURCE
#endif

#include "alrios/manifest/arapp_aot.h"
#include "alrios/platform/ar_ipc.h"
#include "arapp_parser.h"

#include <assert.h>
#include <errno.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <unistd.h>

int main(void) {
    /* 1. Manifest parsing for ipc:call:<service> */
    const char *manifest_json =
        "{"
        "  \"name\": \"arsynth\","
        "  \"version\": \"3.0.0\","
        "  \"runtime\": \"node\","
        "  \"entry\": \"src/bot.js\","
        "  \"permissions\": [\"ipc:call:ardb\", \"net:outbound:discord.com:443\"]"
        "}";

    ar_app_manifest_t m;
    assert(ar_manifest_parse(manifest_json, &m) == 0);
    assert(m.ipc_call_count == 1);
    assert(strcmp(m.ipc_calls[0], "ardb") == 0);

    /* 2. AOT build plan (Python Nuitka & Node esbuild) */
    alrios_aot_plan_t py_plan;
    assert(alrios_aot_build_plan(AR_RUNTIME_PYTHON3, "src/main.py", "build/aot", &py_plan) == 0);
    assert(strcmp(py_plan.argv[0], "nuitka") == 0);
    assert(strcmp(py_plan.argv[1], "--standalone") == 0);
    assert(strcmp(py_plan.argv[2], "--onefile") == 0);

    alrios_aot_plan_t js_plan;
    assert(alrios_aot_build_plan(AR_RUNTIME_NODE, "src/bot.js", "build/aot", &js_plan) == 0);
    assert(strcmp(js_plan.argv[0], "esbuild") == 0);
    assert(strcmp(js_plan.argv[2], "--bundle") == 0);

    /* Negative AOT: shell metacharacters / traversal / flag injection rejected */
    assert(alrios_aot_build_plan(AR_RUNTIME_NODE, "src/bot.js;rm -rf /", "build", &js_plan) != 0);
    assert(alrios_aot_build_plan(AR_RUNTIME_PYTHON3, "../evil.py", "build", &py_plan) != 0);
    assert(alrios_aot_build_plan(AR_RUNTIME_PYTHON3, "--user-plugin=evil.py", "build", &py_plan) != 0);
    assert(alrios_aot_build_plan(AR_RUNTIME_NODE, "/etc/passwd", "build", &js_plan) != 0);

    /* 3. Authenticated Unix Domain Socket IPC via SO_PEERCRED + manifest ACL */
    ar_ipc_acl_registry_t acl;
    ar_ipc_acl_init(&acl);

    uint32_t my_uid = (uint32_t)getuid();
    const char *allowed_svcs[1] = { m.ipc_calls[0] }; /* only "ardb" */
    assert(ar_ipc_acl_register_app(&acl, my_uid, "arsynth", allowed_svcs, 1) == 0);

    char sock_path[256];
    snprintf(sock_path, sizeof(sock_path), "/tmp/alrios_test_ipc_%d.sock", (int)getpid());

    int srv_fd = ar_ipc_unix_server_start(sock_path);
    assert(srv_fd >= 0);

    /* Positive: client connects to "ardb" (authorized in manifest) */
    int cli_fd = ar_ipc_unix_client_connect(sock_path);
    assert(cli_fd >= 0);

    uint32_t peer_uid = 0, peer_pid = 0;
    int acc_fd = ar_ipc_unix_accept_authenticated(srv_fd, "ardb", &acl, &peer_uid, &peer_pid);
    assert(acc_fd >= 0);
    assert(peer_uid == my_uid);
    assert(peer_pid == (uint32_t)getpid());
    close(acc_fd);
    close(cli_fd);

    /* Negative: same UID tries to call "arauth" without ipc:call:arauth -> -EACCES */
    int cli_denied = ar_ipc_unix_client_connect(sock_path);
    assert(cli_denied >= 0);
    int acc_denied = ar_ipc_unix_accept_authenticated(srv_fd, "arauth", &acl, &peer_uid, &peer_pid);
    assert(acc_denied == -EACCES);
    close(cli_denied);

    close(srv_fd);
    unlink(sock_path);

    printf("test_issue8_aot_ipc: ALL PASSED\n");
    return 0;
}
