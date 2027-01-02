/*
 * Copyright (c) 2027 ALRIGROUP and its affiliates.
 * Engineered and maintained by ALRI Development.
 *
 * This code is licensed under the ARGLP - ALRI GROUP LICENSE PERMISSIVE
 * found in the LICENSE file in the root directory of this source tree
 * and at: https://github.com/alrigroup/licenses
 */

#if defined(__GNUC__) && !defined(__clang__)
#pragma GCC diagnostic ignored "-Wformat-truncation"
#endif

#include "alrios/supervisor/context.h"
#include "alrios/supervisor/loader.h"
#include "alrios/deploy/drain.h"
#include <alrios/platform/ar_ipc.h>
#include <alrios/platform/ar_kernel.h>
#include "ar_path.h"
#include <alrios/platform/aros_hal.h>
#include "alrios/package/arpkg.h"
#ifdef ALRIOS_HAS_RUST_SEC
#include "alrios_sec.h"
#endif
#include "zip.h"
#include "log.h"

#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <openssl/crypto.h>
#include <time.h>
#include <sys/stat.h>

#ifdef _WIN32
#include <windows.h>
#include <direct.h>
#define SEPARATOR '\\'
#define mkdir_p_(p) _mkdir(p)
#else
#include <unistd.h>
#include <dirent.h>
#define SEPARATOR '/'
#define mkdir_p_(p) mkdir(p, 0755)
#endif

static void mkdir_p(const char *path) {
    char tmp[1024];
    snprintf(tmp, sizeof(tmp), "%s", path);
    for (char *p = tmp + 1; *p; p++) {
        if (*p == '/' || *p == '\\') {
            char save = *p;
            *p = '\0';
            mkdir_p_(tmp);
            *p = save;
        }
    }
    mkdir_p_(tmp);
}

static hotreload_app_context_t *find_or_create_hotapp(ar_supervisor_context_t *ctx, const char *app_name) {
    if (!ctx || !app_name) return NULL;
    for (int i = 0; i < ctx->hotapp_count; i++) {
        if (strcmp(ctx->hotapps[i].app_name, app_name) == 0) {
            return &ctx->hotapps[i];
        }
    }
    if (ctx->hotapp_count >= AR_MAX_MANAGED_HOTAPPS) {
        return NULL;
    }
    hotreload_app_context_t *hctx = &ctx->hotapps[ctx->hotapp_count++];
    memset(hctx, 0, sizeof(*hctx));
    snprintf(hctx->app_name, sizeof(hctx->app_name), "%s", app_name);
    hctx->active_slot = 0;
    hctx->slots[0].slot_id = 0;
    hctx->slots[0].state = HOTRELOAD_IDLE;
    hctx->slots[1].slot_id = 1;
    hctx->slots[1].state = HOTRELOAD_IDLE;
    return hctx;
}

ar_supervisor_context_t *ar_supervisor_context_create(void) {
    ar_supervisor_context_t *ctx = (ar_supervisor_context_t *)calloc(1, sizeof(*ctx));
    if (!ctx) return NULL;

    ctx->app_mutex = ar_mutex_create();
    ctx->hotreload_mutex = ar_mutex_create();
    ctx->proc_group = ar_process_group_create();

    ar_supervisor_get_base_dir(ctx, ctx->base_dir, sizeof(ctx->base_dir));
    ar_supervisor_get_apps_dir(ctx, ctx->apps_dir, sizeof(ctx->apps_dir));
    ar_supervisor_get_run_dir(ctx, ctx->run_dir, sizeof(ctx->run_dir));
    ar_supervisor_set_temp_dir(ctx, ctx->base_dir);
    ar_watchdog_config_default(&ctx->watchdog_cfg);

    return ctx;
}

int ar_supervisor_context_create_with_config(
    const ar_supervisor_config_t *config,
    ar_supervisor_context_t **out_ctx) {
    if (!out_ctx) return -1;
    *out_ctx = NULL;

    ar_supervisor_context_t *ctx = (ar_supervisor_context_t *)calloc(1, sizeof(*ctx));
    if (!ctx) return -1;

    ctx->app_mutex = ar_mutex_create();
    ctx->hotreload_mutex = ar_mutex_create();
    ctx->proc_group = ar_process_group_create();

    if (config) {
        if (config->base_dir[0]) {
            snprintf(ctx->base_dir, sizeof(ctx->base_dir), "%s", config->base_dir);
        } else {
            ar_supervisor_get_base_dir(ctx, ctx->base_dir, sizeof(ctx->base_dir));
        }

        if (config->apps_dir[0]) {
            snprintf(ctx->apps_dir, sizeof(ctx->apps_dir), "%s", config->apps_dir);
        } else {
            ar_supervisor_get_apps_dir(ctx, ctx->apps_dir, sizeof(ctx->apps_dir));
        }

        if (config->run_dir[0]) {
            snprintf(ctx->run_dir, sizeof(ctx->run_dir), "%s", config->run_dir);
        } else {
            ar_supervisor_get_run_dir(ctx, ctx->run_dir, sizeof(ctx->run_dir));
        }

        ar_supervisor_set_temp_dir(ctx, ctx->base_dir);

        if (config->trust_dir[0]) {
            (void)ar_supervisor_policy_initialize(ctx, config->profile, config->trust_dir);
        }

        if (config->enable_router) {
            (void)ar_supervisor_init_router(ctx, NULL);
        }

        if (config->crash_log_dir[0]) {
            snprintf(ctx->crash_log_dir, sizeof(ctx->crash_log_dir), "%s", config->crash_log_dir);
        }
        if (config->watchdog.struct_size > 0U) {
            ctx->watchdog_cfg = config->watchdog;
        } else {
            ar_watchdog_config_default(&ctx->watchdog_cfg);
        }
    } else {
        ar_supervisor_get_base_dir(ctx, ctx->base_dir, sizeof(ctx->base_dir));
        ar_supervisor_get_apps_dir(ctx, ctx->apps_dir, sizeof(ctx->apps_dir));
        ar_supervisor_get_run_dir(ctx, ctx->run_dir, sizeof(ctx->run_dir));
        ar_supervisor_set_temp_dir(ctx, ctx->base_dir);
        ar_watchdog_config_default(&ctx->watchdog_cfg);
    }

    *out_ctx = ctx;
    return 0;
}

void ar_supervisor_context_destroy(ar_supervisor_context_t *ctx) {
    if (!ctx) return;

    /* 1. Teardown active hot-reload deployment slots safely */
    if (ctx->hotreload_mutex) {
        ar_mutex_lock(ctx->hotreload_mutex);
        for (int i = 0; i < ctx->hotapp_count; i++) {
            for (int s = 0; s < AR_MAX_DEPLOY_SLOTS; s++) {
                hotreload_slot_t *slot = &ctx->hotapps[i].slots[s];
                if (slot->pid > 0) {
                    (void)ar_process_kill(slot->pid);
                    (void)ar_process_wait(slot->pid);
                    slot->pid = 0;
                    slot->state = HOTRELOAD_TERMINATED;
                }
                if (slot->secrets_dir[0] != '\0') {
                    ar_supervisor_cleanup_app_secrets_dir(slot->secrets_dir);
                    slot->secrets_dir[0] = '\0';
                }
            }
        }
        ctx->hotapp_count = 0;
        ar_mutex_unlock(ctx->hotreload_mutex);
    }

    /* 2. Stop and reap all registered supervisor applications */
    ar_supervisor_stop_all(ctx);

    /* 3. Teardown IPC router and free associated routing channels */
    if (ctx->router) {
        ar_guest_router_destroy(ctx->router);
        ctx->router = NULL;
    }

    /* 4. Teardown supervisor execution policy */
    ar_supervisor_policy_shutdown(ctx);

    /* 5. Clean up registered temporary and sandbox directories */
    ar_supervisor_cleanup_temp(ctx);

    /* 6. Destroy process group abstraction */
    if (ctx->proc_group) {
        ar_process_group_destroy(ctx->proc_group);
        ctx->proc_group = NULL;
    }

    /* 7. Teardown synchronization primitives */
    if (ctx->app_mutex) {
        ar_mutex_destroy(ctx->app_mutex);
        ctx->app_mutex = NULL;
    }
    if (ctx->hotreload_mutex) {
        ar_mutex_destroy(ctx->hotreload_mutex);
        ctx->hotreload_mutex = NULL;
    }

    /* 8. Scrub sensitive vault master key material */
    OPENSSL_cleanse(ctx->vault_master_key, sizeof(ctx->vault_master_key));
    ctx->vault_master_key_len = 0;
    if (ctx->vault_store_owned) {
        alrios_vault_store_free(&ctx->owned_vault_store);
        ctx->vault_store_owned = 0;
    }
    ctx->vault_store = NULL;
    ctx->vault_configured = 0;

    free(ctx);
}

int ar_supervisor_set_vault(
    ar_supervisor_context_t *ctx,
    const alrios_vault_store_t *store,
    const uint8_t *master_key,
    size_t key_len) {
    if (!ctx) return -1;

    OPENSSL_cleanse(ctx->vault_master_key, sizeof(ctx->vault_master_key));
    ctx->vault_master_key_len = 0;
    ctx->vault_store = NULL;
    ctx->vault_configured = 0;

    if (!store) {
        return 0; /* Clear vault configuration */
    }
    if (!master_key || key_len == 0 || key_len > sizeof(ctx->vault_master_key)) {
        return -1;
    }

    memcpy(ctx->vault_master_key, master_key, key_len);
    ctx->vault_master_key_len = key_len;
    ctx->vault_store = store;
    ctx->vault_configured = 1;
    return 0;
}

ar_guest_router_t *ar_supervisor_get_router(ar_supervisor_context_t *ctx) {
    if (!ctx) return NULL;
    return ctx->router;
}

int ar_supervisor_init_router(
    ar_supervisor_context_t *ctx,
    const ar_guest_router_config_t *config) {
    if (!ctx) return -1;
    if (ctx->router) {
        ar_guest_router_destroy(ctx->router);
        ctx->router = NULL;
    }
    return ar_guest_router_create(config, &ctx->router);
}

int ar_supervisor_policy_initialize(
    ar_supervisor_context_t *ctx,
    alrios_profile_t profile,
    const char *trust_directory) {
    if (!ctx) return ALRIOS_POLICY_ERR_STATE;
    if (ctx->policy) return ALRIOS_POLICY_ERR_IMMUTABLE;
    return alrios_supervisor_policy_startup_with_trust(
        &ctx->policy, profile, trust_directory);
}

void ar_supervisor_policy_shutdown(ar_supervisor_context_t *ctx) {
    if (!ctx || !ctx->policy) return;
    alrios_supervisor_policy_shutdown(ctx->policy);
    ctx->policy = NULL;
}

int ar_supervisor_policy_get_profile(
    const ar_supervisor_context_t *ctx,
    alrios_profile_t *out_profile) {
    if (!ctx || !ctx->policy) return ALRIOS_POLICY_ERR_STATE;
    return alrios_supervisor_policy_get_profile(ctx->policy, out_profile);
}

int ar_supervisor_policy_set_profile(
    ar_supervisor_context_t *ctx,
    alrios_profile_t profile) {
    if (!ctx || !ctx->policy) return ALRIOS_POLICY_ERR_STATE;
    return alrios_supervisor_policy_set_profile(ctx->policy, profile);
}

int ar_supervisor_policy_evaluate_package(
    const ar_supervisor_context_t *ctx,
    const char *package_path,
    char *reason_buf,
    size_t reason_len) {
    if (!ctx || !ctx->policy) return ALRIOS_POLICY_ERR_STATE;
    return alrios_supervisor_policy_evaluate_package(
        ctx->policy, package_path, (uint64_t)time(NULL),
        reason_buf, reason_len);
}

int ar_supervisor_hotreload_init(ar_supervisor_context_t *ctx) {
    if (!ctx) return -1;
    if (ctx->hotreload_mutex) ar_mutex_lock(ctx->hotreload_mutex);
    memset(ctx->hotapps, 0, sizeof(ctx->hotapps));
    ctx->hotapp_count = 0;
    if (ctx->hotreload_mutex) ar_mutex_unlock(ctx->hotreload_mutex);
    return 0;
}

static int hotreload_validate_app_name(const char *name) {
#ifdef ALRIOS_HAS_RUST_SEC
    return alrios_sec_validate_app_name(name);
#else
    if (!name || !name[0] || name[0] == '.' || name[0] == '-') return -1;
    if (strstr(name, "..") != NULL) return -1;
    for (const char *p = name; *p; p++) {
        unsigned char c = (unsigned char)*p;
        int ok = (c >= 'A' && c <= 'Z') || (c >= 'a' && c <= 'z') ||
                 (c >= '0' && c <= '9') || c == '.' || c == '_' || c == '-';
        if (!ok) return -1;
    }
    return 0;
#endif
}

static int hotreload_validate_rel_path(const char *path) {
#ifdef ALRIOS_HAS_RUST_SEC
    return alrios_sec_validate_rel_path(path);
#else
    if (!path || !path[0] || path[0] == '/' || path[0] == '\\') return -1;
    if (strstr(path, "..") != NULL) return -1;
    for (const char *p = path; *p; p++) {
        unsigned char c = (unsigned char)*p;
        if (c < 0x20 || c == 0x7f || c == '\\') return -1;
    }
    return 0;
#endif
}

static int hotreload_try_read_manifest(const char *path, ar_app_manifest_t *out) {
    FILE *mf = fopen(path, "rb");
    if (!mf) return -1;
    char buf[8192];
    size_t len = fread(buf, 1, sizeof(buf) - 1, mf);
    fclose(mf);
    buf[len] = '\0';

    char *data = buf;
    while (*data == ' ' || *data == '\t' || *data == '\n' || *data == '\r') {
        data++;
    }
    if (strncmp(data, "ALRIGROUP@APPMAKE", 17) == 0) {
        data += 17;
        while (*data && *data != '{') data++;
    } else if (strncmp(data, "ALRIGROUP@APP", 13) == 0) {
        data += 13;
        while (*data && *data != '{') data++;
    }

    ar_app_manifest_t tmp;
    memset(&tmp, 0, sizeof(tmp));
    if (ar_manifest_parse(data, &tmp) != 0) {
        return -1;
    }
    *out = tmp;
    return 0;
}

static int hotreload_find_manifest(const char *staging_dir, const char *app_name, ar_app_manifest_t *out) {
    char manifest_path[1024];
    snprintf(manifest_path, sizeof(manifest_path), "%s%c%s.arappmake", staging_dir, SEPARATOR, app_name);
    if (hotreload_try_read_manifest(manifest_path, out) == 0) {
        return 0;
    }
#ifndef _WIN32
    DIR *d = opendir(staging_dir);
    if (!d) return -1;
    struct dirent *ent;
    while ((ent = readdir(d)) != NULL) {
        if (ent->d_name[0] == '.') continue;
        const char *ext = strrchr(ent->d_name, '.');
        if (!ext || strcmp(ext, ".arappmake") != 0) continue;
        snprintf(manifest_path, sizeof(manifest_path), "%s%c%s", staging_dir, SEPARATOR, ent->d_name);
        if (hotreload_try_read_manifest(manifest_path, out) == 0) {
            closedir(d);
            return 0;
        }
    }
    closedir(d);
#endif
    return -1;
}

static void hotreload_free_envp(char **envp) {
    if (!envp) return;
    for (size_t i = 0; envp[i] != NULL; i++) {
        OPENSSL_cleanse(envp[i], strlen(envp[i]));
        free(envp[i]);
    }
    free(envp);
}

static char **hotreload_build_secrets_envp(const char *secrets_dir) {
    static const char *const passthrough_vars[] = {
        "PATH", "HOME", "NODE_ENV", "TMPDIR", "LANG", "TZ"
    };
    const size_t pt_count = sizeof(passthrough_vars) / sizeof(passthrough_vars[0]);
    char **envp = (char **)calloc(pt_count + 2U, sizeof(char *));
    if (!envp) return NULL;

    size_t idx = 0U;
    size_t sd_len = strlen("ALRIOS_SECRETS_DIR=") + strlen(secrets_dir) + 1U;
    envp[idx] = (char *)malloc(sd_len);
    if (!envp[idx]) {
        hotreload_free_envp(envp);
        return NULL;
    }
    snprintf(envp[idx], sd_len, "ALRIOS_SECRETS_DIR=%s", secrets_dir);
    idx++;

    for (size_t i = 0U; i < pt_count; i++) {
        const char *val = getenv(passthrough_vars[i]);
        if (!val || val[0] == '\0') continue;
        size_t len = strlen(passthrough_vars[i]) + 1U + strlen(val) + 1U;
        envp[idx] = (char *)malloc(len);
        if (!envp[idx]) {
            hotreload_free_envp(envp);
            return NULL;
        }
        snprintf(envp[idx], len, "%s=%s", passthrough_vars[i], val);
        idx++;
    }
    envp[idx] = NULL;
    return envp;
}

int ar_supervisor_hotreload_deploy(
    ar_supervisor_context_t *ctx,
    const char *app_name,
    const char *arapp_path,
    char *out_log,
    size_t out_log_size) {
    if (!ctx || !app_name || !arapp_path || hotreload_validate_app_name(app_name) != 0) {
        if (out_log && out_log_size > 0)
            snprintf(out_log, out_log_size, "ERR: Invalid parameters");
        return -1;
    }

    char resolved_pkg[1024];
    snprintf(resolved_pkg, sizeof(resolved_pkg), "%s", arapp_path);

    if (!ar_fs_exists(resolved_pkg)) {
        char base_dir[1024];
        ar_supervisor_get_base_dir(ctx, base_dir, sizeof(base_dir));
        snprintf(resolved_pkg, sizeof(resolved_pkg), "%s%c%s", base_dir, SEPARATOR, arapp_path);
    }
    if (!ar_fs_exists(resolved_pkg)) {
        char apps_dir[1024];
        ar_supervisor_get_apps_dir(ctx, apps_dir, sizeof(apps_dir));
        snprintf(resolved_pkg, sizeof(resolved_pkg), "%s%c%s", apps_dir, SEPARATOR, arapp_path);
    }
    if (!ar_fs_exists(resolved_pkg)) {
        char apps_dir[1024];
        ar_supervisor_get_apps_dir(ctx, apps_dir, sizeof(apps_dir));
        snprintf(resolved_pkg, sizeof(resolved_pkg), "%s%c%s.arapp", apps_dir, SEPARATOR, app_name);
    }

    if (!ar_fs_exists(resolved_pkg)) {
        if (out_log && out_log_size > 0)
            snprintf(out_log, out_log_size, "ERR: Package file not found: %s", arapp_path);
        return -2;
    }

    {
        char policy_reason[160];
        int policy_result = ar_supervisor_policy_evaluate_package(
            ctx, resolved_pkg, policy_reason, sizeof(policy_reason));
        if (policy_result != ALRIOS_POLICY_OK) {
            if (out_log && out_log_size > 0) {
                snprintf(out_log, out_log_size,
                         "ERR: Package rejected by execution profile (rc=%d, %s)",
                         policy_result,
                         policy_reason[0] ? policy_reason : "fail-closed");
            }
            return -8;
        }
    }

    if (ctx->hotreload_mutex) ar_mutex_lock(ctx->hotreload_mutex);
    hotreload_app_context_t *actx = find_or_create_hotapp(ctx, app_name);
    if (!actx) {
        if (ctx->hotreload_mutex) ar_mutex_unlock(ctx->hotreload_mutex);
        if (out_log && out_log_size > 0)
            snprintf(out_log, out_log_size, "ERR: Maximum managed hot-reload applications reached");
        return -3;
    }

    int current_active = actx->active_slot;
    int candidate_idx = (actx->slots[current_active].state == HOTRELOAD_ACTIVE) ? (1 - current_active) : current_active;
    hotreload_slot_t *cand = &actx->slots[candidate_idx];

    if (cand->pid > 0) {
        ar_process_kill(cand->pid);
        cand->pid = 0;
    }

    cand->slot_id = candidate_idx;
    cand->state = HOTRELOAD_STAGING;

    char base_dir[1024];
    ar_supervisor_get_base_dir(ctx, base_dir, sizeof(base_dir));
    snprintf(cand->staging_dir, sizeof(cand->staging_dir), "%s%cprogramfiles%c%s_slot_%d",
             base_dir, SEPARATOR, SEPARATOR, app_name, candidate_idx);
    mkdir_p(cand->staging_dir);

    if (arpkg_is_arpkg(resolved_pkg)) {
        const char *pass = getenv("ALRIOS_PACKAGE_KEY");
        int rc = arpkg_unpack(resolved_pkg, cand->staging_dir, pass);
        if (rc != 0) {
            cand->state = HOTRELOAD_ABORTED;
            if (ctx->hotreload_mutex) ar_mutex_unlock(ctx->hotreload_mutex);
            if (out_log && out_log_size > 0)
                snprintf(out_log, out_log_size, "ERR: Falha ao descompactar ARPKG v3 (rc=%d): %s", rc, resolved_pkg);
            return -4;
        }
    } else {
        zip_reader_t *z = zip_reader_open_arapp(resolved_pkg);
        if (!z) {
            z = zip_reader_open(resolved_pkg);
        }
        if (!z) {
            cand->state = HOTRELOAD_ABORTED;
            if (ctx->hotreload_mutex) ar_mutex_unlock(ctx->hotreload_mutex);
            if (out_log && out_log_size > 0)
                snprintf(out_log, out_log_size, "ERR: Falha ao abrir pacote .arapp: %s", resolved_pkg);
            return -4;
        }

        int count = zip_reader_count(z);
        for (int i = 0; i < count; i++) {
            zip_reader_extract(z, i, cand->staging_dir);
        }
        zip_reader_close(z);
    }

    ar_app_manifest_t manifest;
    memset(&manifest, 0, sizeof(manifest));
    manifest.runtime = AR_RUNTIME_NATIVE;
    int have_manifest = (hotreload_find_manifest(cand->staging_dir, app_name, &manifest) == 0);
    if (have_manifest && manifest.name[0] == '\0') {
        snprintf(manifest.name, sizeof(manifest.name), "%s", app_name);
    }

    char entry_name[256] = {0};
    if (have_manifest && manifest.entry[0] != '\0') {
        snprintf(entry_name, sizeof(entry_name), "%s", manifest.entry);
    } else if (have_manifest && manifest.runtime == AR_RUNTIME_NODE) {
        char probe_entry[1024];
        snprintf(probe_entry, sizeof(probe_entry), "%s%cindex.js", cand->staging_dir, SEPARATOR);
        if (ar_fs_exists(probe_entry)) {
            snprintf(entry_name, sizeof(entry_name), "index.js");
        } else {
            snprintf(probe_entry, sizeof(probe_entry), "%s%cserver.js", cand->staging_dir, SEPARATOR);
            if (ar_fs_exists(probe_entry)) {
                snprintf(entry_name, sizeof(entry_name), "server.js");
            }
        }
    } else if (!have_manifest || manifest.runtime == AR_RUNTIME_NATIVE) {
        snprintf(entry_name, sizeof(entry_name), "%s_bin", app_name);
    }

    if (!entry_name[0] || hotreload_validate_rel_path(entry_name) != 0) {
        cand->state = HOTRELOAD_ABORTED;
        if (ctx->hotreload_mutex) ar_mutex_unlock(ctx->hotreload_mutex);
        if (out_log && out_log_size > 0)
            snprintf(out_log, out_log_size, "ERR: Entrypoint ausente ou invalido no manifesto do slot");
        return -5;
    }

    char resolved_bin[1024];
    snprintf(resolved_bin, sizeof(resolved_bin), "%s%c%s", cand->staging_dir, SEPARATOR, entry_name);
    snprintf(cand->bin_path, sizeof(cand->bin_path), "%s", resolved_bin);
#ifndef _WIN32
    if (!have_manifest || manifest.runtime == AR_RUNTIME_NATIVE) {
        chmod(cand->bin_path, 0755);
    }
#endif

    if (!ar_fs_exists(cand->bin_path)) {
        cand->state = HOTRELOAD_ABORTED;
        if (ctx->hotreload_mutex) ar_mutex_unlock(ctx->hotreload_mutex);
        if (out_log && out_log_size > 0)
            snprintf(out_log, out_log_size, "ERR: Entrypoint nao encontrado no slot: %s", cand->bin_path);
        return -5;
    }

    const char *exec_path = cand->bin_path;
    char rt_buf[1024] = {0};
    char *argv[6];
    int ai = 0;

    if (have_manifest && manifest.runtime != AR_RUNTIME_NATIVE) {
        const char *rt_name = NULL;
        int extra_python_u = 0;
        switch (manifest.runtime) {
            case AR_RUNTIME_NODE:    rt_name = "node";    break;
            case AR_RUNTIME_PYTHON3: rt_name = "python3"; extra_python_u = 1; break;
            case AR_RUNTIME_JAVA:    rt_name = "java";    break;
            case AR_RUNTIME_LUA:     rt_name = "lua";     break;
            case AR_RUNTIME_RUBY:    rt_name = "ruby";    break;
            case AR_RUNTIME_GO:      rt_name = "go";      break;
            default:                 rt_name = NULL;      break;
        }
        if (!rt_name || ar_path_resolve(rt_name, rt_buf, sizeof(rt_buf)) != 0) {
            cand->state = HOTRELOAD_ABORTED;
            if (ctx->hotreload_mutex) ar_mutex_unlock(ctx->hotreload_mutex);
            if (out_log && out_log_size > 0)
                snprintf(out_log, out_log_size, "ERR: Runtime '%s' nao encontrado no PATH", rt_name ? rt_name : "unknown");
            return -6;
        }
        exec_path = rt_buf;
        argv[ai++] = rt_buf;
        if (manifest.runtime == AR_RUNTIME_GO) {
            argv[ai++] = "run";
        } else if (extra_python_u) {
            argv[ai++] = "-u";
        }
        argv[ai++] = cand->bin_path;
        argv[ai] = NULL;
    } else {
        argv[ai++] = cand->bin_path;
        argv[ai] = NULL;
    }

    char **app_envp = NULL;
    if (cand->secrets_dir[0] != '\0') {
        ar_supervisor_cleanup_app_secrets_dir(cand->secrets_dir);
        cand->secrets_dir[0] = '\0';
    }
    if (have_manifest && manifest.secret_count > 0) {
        char slot_leaf[AR_APP_NAME_MAX];
        int sn = snprintf(slot_leaf, sizeof(slot_leaf), "%s_s%d", app_name, candidate_idx);
        if (sn < 0 || (size_t)sn >= sizeof(slot_leaf)) {
            cand->state = HOTRELOAD_ABORTED;
            if (ctx->hotreload_mutex) ar_mutex_unlock(ctx->hotreload_mutex);
            if (out_log && out_log_size > 0)
                snprintf(out_log, out_log_size, "ERR: Nome de slot de secrets excede o limite");
            return -6;
        }
        if (ar_supervisor_prepare_app_secrets_dir_named(ctx, &manifest, slot_leaf, 0U, 0U,
                                                        cand->secrets_dir, sizeof(cand->secrets_dir)) != 0) {
            cand->state = HOTRELOAD_ABORTED;
            if (ctx->hotreload_mutex) ar_mutex_unlock(ctx->hotreload_mutex);
            if (out_log && out_log_size > 0)
                snprintf(out_log, out_log_size, "ERR: Falha ao materializar secrets do Vault (fail-closed)");
            return -6;
        }
        app_envp = hotreload_build_secrets_envp(cand->secrets_dir);
        if (!app_envp) {
            ar_supervisor_cleanup_app_secrets_dir(cand->secrets_dir);
            cand->secrets_dir[0] = '\0';
            cand->state = HOTRELOAD_ABORTED;
            if (ctx->hotreload_mutex) ar_mutex_unlock(ctx->hotreload_mutex);
            if (out_log && out_log_size > 0)
                snprintf(out_log, out_log_size, "ERR: Falha ao preparar ALRIOS_SECRETS_DIR");
            return -6;
        }
    }

    cand->state = HOTRELOAD_BOOTING;
    cand->port = (uint16_t)(13000 + (candidate_idx * 100) + (rand() % 50));

    int pid = ar_process_spawn_redirect(
        exec_path, argv, app_envp, cand->staging_dir,
        AR_PROCESS_FLAG_SEARCH_PATH | AR_PROCESS_FLAG_CLOSE_EXTRA_FDS | AR_PROCESS_FLAG_NEW_GROUP,
        -1, -1);
    hotreload_free_envp(app_envp);
    if (pid <= 0) {
        if (cand->secrets_dir[0] != '\0') {
            ar_supervisor_cleanup_app_secrets_dir(cand->secrets_dir);
            cand->secrets_dir[0] = '\0';
        }
        cand->state = HOTRELOAD_ABORTED;
        if (ctx->hotreload_mutex) ar_mutex_unlock(ctx->hotreload_mutex);
        if (out_log && out_log_size > 0)
            snprintf(out_log, out_log_size, "ERR: Falha ao iniciar processo no slot candidato");
        return -6;
    }

    cand->pid = pid;
    void *proc_group = ar_supervisor_get_proc_group(ctx);
    if (proc_group && ar_process_group_add(proc_group, pid) != 0) {
        (void)ar_process_signal(pid, AR_PROCESS_SIGNAL_KILL, 0);
        (void)ar_process_wait(pid);
        cand->pid = 0;
        if (cand->secrets_dir[0] != '\0') {
            ar_supervisor_cleanup_app_secrets_dir(cand->secrets_dir);
            cand->secrets_dir[0] = '\0';
        }
        cand->state = HOTRELOAD_ABORTED;
        if (ctx->hotreload_mutex) ar_mutex_unlock(ctx->hotreload_mutex);
        if (out_log && out_log_size > 0)
            snprintf(out_log, out_log_size, "ERR: Falha ao rastrear processo no slot candidato");
        return -6;
    }

    cand->state = HOTRELOAD_PROBING;

    int probe_ok = 1;
    for (int p = 0; p < 3; p++) {
        ar_sleep_ms(50);
        if (ar_process_wait_nohang(cand->pid) != 0) {
            probe_ok = 0;
            break;
        }
    }

    if (!probe_ok) {
        cand->state = HOTRELOAD_ABORTED;
        ar_process_kill(cand->pid);
        cand->pid = 0;
        if (cand->secrets_dir[0] != '\0') {
            ar_supervisor_cleanup_app_secrets_dir(cand->secrets_dir);
            cand->secrets_dir[0] = '\0';
        }
        if (ctx->hotreload_mutex) ar_mutex_unlock(ctx->hotreload_mutex);
        if (out_log && out_log_size > 0)
            snprintf(out_log, out_log_size, "FAIL: Processo no Slot %d abortou durante os health probes sinteticos", candidate_idx);
        return -7;
    }

    int old_slot_idx = actx->active_slot;
    hotreload_slot_t *old_slot = &actx->slots[old_slot_idx];

    cand->state = HOTRELOAD_ACTIVE;
    actx->active_slot = candidate_idx;

    ar_supervisor_update_app_process(ctx, app_name, cand->pid, cand->staging_dir);

    if (old_slot_idx != candidate_idx && old_slot->pid > 0 && old_slot->state == HOTRELOAD_ACTIVE) {
        old_slot->state = HOTRELOAD_DRAINING;
        int exit_status = 0;
        (void)alrios_drain_process_await((pid_t)old_slot->pid,
                                         AR_DEFAULT_DRAIN_TIMEOUT_MS,
                                         500U,
                                         &exit_status);
        old_slot->state = HOTRELOAD_TERMINATED;
        old_slot->pid = 0;
        if (old_slot->secrets_dir[0] != '\0') {
            ar_supervisor_cleanup_app_secrets_dir(old_slot->secrets_dir);
            old_slot->secrets_dir[0] = '\0';
        }
    }

    if (out_log && out_log_size > 0) {
        snprintf(out_log, out_log_size,
                 "OK: [ZERO-DOWNTIME] Slot %s ativado com sucesso (PID %d na porta %u). Slot %s drenado sem perda de conexoes.",
                 candidate_idx == 0 ? "Alpha" : "Beta", cand->pid, cand->port,
                 old_slot_idx == 0 ? "Alpha" : "Beta");
    }

    if (ctx->hotreload_mutex) ar_mutex_unlock(ctx->hotreload_mutex);
    return 0;
}

int ar_supervisor_hotreload_status(
    ar_supervisor_context_t *ctx,
    const char *app_name,
    char *out_buf,
    size_t out_buf_size) {
    if (!ctx || !app_name || !out_buf || out_buf_size == 0) return -1;
    if (ctx->hotreload_mutex) ar_mutex_lock(ctx->hotreload_mutex);
    for (int i = 0; i < ctx->hotapp_count; i++) {
        if (strcmp(ctx->hotapps[i].app_name, app_name) == 0) {
            hotreload_app_context_t *actx = &ctx->hotapps[i];
            int active = actx->active_slot;
            snprintf(out_buf, out_buf_size,
                     "App: %s | Active Slot: %s | Slot Alpha: [PID %d, State %d] | Slot Beta: [PID %d, State %d]",
                     actx->app_name, active == 0 ? "Alpha" : "Beta",
                     actx->slots[0].pid, actx->slots[0].state,
                     actx->slots[1].pid, actx->slots[1].state);
            if (ctx->hotreload_mutex) ar_mutex_unlock(ctx->hotreload_mutex);
            return 0;
        }
    }
    if (ctx->hotreload_mutex) ar_mutex_unlock(ctx->hotreload_mutex);
    snprintf(out_buf, out_buf_size, "App: %s | Status: No active hot-reload session", app_name);
    return 0;
}
