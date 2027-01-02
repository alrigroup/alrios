/*
 * Copyright (c) 2027 ALRIGROUP and its affiliates.
 * Engineered and maintained by ALRI Development.
 *
 * This code is licensed under the ARGLP - ALRI GROUP LICENSE PERMISSIVE
 * found in the LICENSE file in the root directory of this source tree
 * and at: https://github.com/alrigroup/licenses
 */

#ifndef ALRIOS_SUPERVISOR_LOADER_H
#define ALRIOS_SUPERVISOR_LOADER_H

#include "alrios/supervisor/context.h"

#ifdef __cplusplus
extern "C" {
#endif

/* Directory accessors bound to supervisor context */
void ar_supervisor_get_apps_dir(const ar_supervisor_context_t *ctx, char *buf, int size);
void ar_supervisor_get_run_dir(const ar_supervisor_context_t *ctx, char *buf, int size);
void ar_supervisor_get_base_dir(const ar_supervisor_context_t *ctx, char *buf, int size);
void ar_supervisor_get_autostart_path(const ar_supervisor_context_t *ctx, char *buf, int size);

/* Temp directory management */
void ar_supervisor_set_temp_dir(ar_supervisor_context_t *ctx, const char *base_dir);
void ar_supervisor_cleanup_temp(ar_supervisor_context_t *ctx);
void *ar_supervisor_get_proc_group(const ar_supervisor_context_t *ctx);

/* Storage overlay */
void ar_supervisor_overlay_storage(
    ar_supervisor_context_t *ctx,
    const char *apps_dir,
    const char *app_name,
    const char *tmpdir);

/* App registry queries and lifecycle */
loader_app_t *ar_supervisor_find_app(ar_supervisor_context_t *ctx, const char *name);
loader_app_t *ar_supervisor_register_app(
    ar_supervisor_context_t *ctx,
    const ar_app_manifest_t *m,
    const char *app_dir,
    const char *package_path);
int ar_supervisor_update_app_process(
    ar_supervisor_context_t *ctx,
    const char *name,
    int new_pid,
    const char *new_dir);

int  ar_supervisor_start_app(ar_supervisor_context_t *ctx, const char *name);
int  ar_supervisor_stop_app(ar_supervisor_context_t *ctx, const char *name);
void ar_supervisor_stop_all(ar_supervisor_context_t *ctx);
int  ar_supervisor_restart_app(ar_supervisor_context_t *ctx, const char *name);
int  ar_supervisor_list_apps(ar_supervisor_context_t *ctx, char *out, int size);
int  ar_supervisor_status_app(ar_supervisor_context_t *ctx, const char *name, char *out, int size);
int  ar_supervisor_status_detail_app(ar_supervisor_context_t *ctx, const char *name, char *out, int size);
int  ar_supervisor_get_app_failure(ar_supervisor_context_t *ctx, const char *name,
                                   char *stage, size_t stage_size, int *error_code,
                                   char *detail, size_t detail_size);
int  ar_supervisor_doctor_app(ar_supervisor_context_t *ctx, const char *name,
                              char *out, int size);
int  ar_supervisor_power_reload(ar_supervisor_context_t *ctx);
int  ar_supervisor_refresh(ar_supervisor_context_t *ctx);
void ar_supervisor_reap_apps(ar_supervisor_context_t *ctx);
int  ar_supervisor_verify_entrypoint_sha256(
    const char *app_dir,
    const char *entry,
    const char *package_path);

/* Scanning */
void ar_supervisor_scan(ar_supervisor_context_t *ctx, const char *apps_dir);
void ar_supervisor_scan_phase(ar_supervisor_context_t *ctx, const char *apps_dir, int phase);

/* Autostart */
void ar_supervisor_load_autostart(ar_supervisor_context_t *ctx);
void ar_supervisor_spawn_autostart_priority(ar_supervisor_context_t *ctx);
int  ar_supervisor_autostart_add(ar_supervisor_context_t *ctx, const char *name);
int  ar_supervisor_autostart_del(ar_supervisor_context_t *ctx, const char *name);

/* In-memory Vault envp preparation (Issue #12) */
int  ar_supervisor_prepare_app_envp(
    const ar_supervisor_context_t *ctx,
    const ar_app_manifest_t *m,
    char ***out_envp,
    size_t *out_count);
void ar_supervisor_free_app_envp(char **envp, size_t count);

/*
 * Materialize declared manifest secrets into a restricted 0700 directory
 * containing 0600 files (one per secret), sourced from the supervisor's
 * encrypted vault store or <data_dir>/secrets/<name> (0600).
 * Never touches /proc/<arcore>/environ. Fail-closed if any secret is missing
 * or fails validation.
 */
int ar_supervisor_prepare_app_secrets_dir(
    const ar_supervisor_context_t *ctx,
    const ar_app_manifest_t *m,
    uint32_t target_uid,
    uint32_t target_gid,
    char *out_secrets_dir,
    size_t out_secrets_dir_size);
int ar_supervisor_prepare_app_secrets_dir_named(
    const ar_supervisor_context_t *ctx,
    const ar_app_manifest_t *m,
    const char *dir_leaf_name,
    uint32_t target_uid,
    uint32_t target_gid,
    char *out_secrets_dir,
    size_t out_secrets_dir_size);
void ar_supervisor_cleanup_app_secrets_dir(const char *secrets_dir);

/* Load an encrypted vault store + 0600 key file into the supervisor context. */
int ar_supervisor_load_vault_from_files(
    ar_supervisor_context_t *ctx,
    const char *store_path,
    const char *key_path);

#ifdef __cplusplus
}
#endif

#endif /* ALRIOS_SUPERVISOR_LOADER_H */
