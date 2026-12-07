/*
 * Copyright (c) 2026 ALRIGROUP and its affiliates.
 * Issue #12 Tests: In-memory secret injection from arvault (zero .env on disk)
 */

#include "alrios/supervisor/context.h"
#include "alrios/supervisor/loader.h"
#include "alrios/sdk/app.h"
#include "alrios/vault/store.h"
#include "arapp_parser.h"

#include <assert.h>
#include <stdio.h>
#include <string.h>
#include <unistd.h>

static int envp_contains(char *const *envp, size_t count, const char *prefix) {
    size_t plen = strlen(prefix);
    for (size_t i = 0; i < count; i++) {
        if (envp[i] && strncmp(envp[i], prefix, plen) == 0) {
            return 1;
        }
    }
    return 0;
}

int main(void) {
    /* 1. Manifest parsing for secrets[] */
    const char *manifest_json =
        "{"
        "  \"name\": \"arsynth\","
        "  \"version\": \"3.0.0\","
        "  \"runtime\": \"native\","
        "  \"entry\": \"arsynth\","
        "  \"secrets\": [\"DISCORD_TOKEN\", \"PROXYCHECK_API_KEY\"]"
        "}";

    ar_app_manifest_t m;
    assert(ar_manifest_parse(manifest_json, &m) == 0);
    assert(strcmp(m.name, "arsynth") == 0);
    assert(m.secret_count == 2);
    assert(strcmp(m.secrets[0], "DISCORD_TOKEN") == 0);
    assert(strcmp(m.secrets[1], "PROXYCHECK_API_KEY") == 0);

    /* 2. Encrypt vault store with secrets scoped to different apps */
    const uint8_t master_key[32] = {
        0x11, 0x22, 0x33, 0x44, 0x55, 0x66, 0x77, 0x88,
        0x99, 0xaa, 0xbb, 0xcc, 0xdd, 0xee, 0xff, 0x01,
        0x10, 0x20, 0x30, 0x40, 0x50, 0x60, 0x70, 0x80,
        0x90, 0xa0, 0xb0, 0xc0, 0xd0, 0xe0, 0xf0, 0x02
    };
    const char *vault_json =
        "{"
        "  \"arsynth\": {"
        "    \"DISCORD_TOKEN\": \"tok_live_12345\","
        "    \"PROXYCHECK_API_KEY\": \"pchk_999\","
        "    \"UNDECLARED_ADMIN_KEY\": \"should_not_leak\""
        "  },"
        "  \"arauth\": {"
        "    \"JWT_PRIVATE_SIGNING_KEY\": \"ed25519_secret_other_app\""
        "  }"
        "}";

    alrios_vault_store_t store;
    memset(&store, 0, sizeof(store));
    assert(alrios_vault_encrypt_store(vault_json, master_key, sizeof(master_key), &store) == 0);

    /* 3. Fail-closed when supervisor has no vault configured */
    ar_supervisor_context_t *sup = ar_supervisor_context_create();
    assert(sup != NULL);

    char **envp = NULL;
    size_t envp_count = 0;
    assert(ar_supervisor_prepare_app_envp(sup, &m, &envp, &envp_count) != 0);
    assert(envp == NULL);

    /* 4. Configure vault and verify strict per-app + manifest-declared injection */
    assert(ar_supervisor_set_vault(sup, &store, master_key, sizeof(master_key)) == 0);
    assert(ar_supervisor_prepare_app_envp(sup, &m, &envp, &envp_count) == 0);
    assert(envp != NULL);
    assert(envp_contains(envp, envp_count, "DISCORD_TOKEN=tok_live_12345") == 1);
    assert(envp_contains(envp, envp_count, "PROXYCHECK_API_KEY=pchk_999") == 1);
    assert(envp_contains(envp, envp_count, "UNDECLARED_ADMIN_KEY=") == 0);
    assert(envp_contains(envp, envp_count, "JWT_PRIVATE_SIGNING_KEY=") == 0);

    ar_supervisor_free_app_envp(envp, envp_count);
    envp = NULL;
    envp_count = 0;

    /* 5. Sealed memfd handover to SDK */
    const char *auth_keys[2] = { "DISCORD_TOKEN", "PROXYCHECK_API_KEY" };
    int memfd = -1;
    assert(alrios_vault_inject_memfd_for_app(
        &store, master_key, sizeof(master_key), "arsynth", auth_keys, 2, &memfd) == 0);
    assert(memfd >= 0);

    ar_app_descriptor_t desc = { .app_id = "arsynth", .version = "3.0.0" };
    ar_app_context_t *app_ctx = ar_app_context_create(&desc);
    assert(app_ctx != NULL);
    assert(ar_app_context_set_authorized_keys(app_ctx, auth_keys, 2) == AR_APP_OK);
    assert(ar_app_context_set_vault_memfd(app_ctx, memfd) == AR_APP_OK);

    char val_buf[128];
    assert(ar_app_get_secret(app_ctx, "DISCORD_TOKEN", val_buf, sizeof(val_buf)) == AR_APP_OK);
    assert(strcmp(val_buf, "tok_live_12345") == 0);

    /* Negative: undeclared / cross-app secret access denied */
    assert(ar_app_get_secret(app_ctx, "UNDECLARED_ADMIN_KEY", val_buf, sizeof(val_buf)) != AR_APP_OK);
    assert(ar_app_get_secret(app_ctx, "JWT_PRIVATE_SIGNING_KEY", val_buf, sizeof(val_buf)) != AR_APP_OK);

    ar_app_context_destroy(app_ctx);
    ar_supervisor_context_destroy(sup);
    alrios_vault_store_free(&store);

    printf("test_issue12_vault_injection: ALL PASSED\n");
    return 0;
}
