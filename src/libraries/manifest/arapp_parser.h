/*
 * Copyright (c) 2026 ALRIGROUP and its affiliates.
 * Engineered and maintained by ALRI Development.
 *
 * This code is licensed under the ARGLP - ALRI GROUP LICENSE PERMISSIVE
 * found in the LICENSE file in the root directory of this source tree
 * and at: https://github.com/alrigroup/licenses
 */
#ifndef AR_ARAPP_H
#define AR_ARAPP_H

#define AR_APP_NAME_MAX        64
#define AR_APP_VERSION_MAX     16
#define AR_RUNTIME_MAX         32
#define AR_ENTRY_MAX           256
#define AR_SERVICE_NAME_MAX    64
#define AR_APP_MAX_SERVICES    16
#define AR_MAX_FILES           64
#define AR_FILE_PATH_MAX       256
#define AR_MAX_REQUIRES        8
#define AR_REQUIRE_MAX         64
#define AR_MAX_SECRETS         64
#define AR_SECRET_KEY_MAX      64
#define AR_MAX_NET_RULES       32
#define AR_NET_HOST_MAX        256
#define AR_MAX_IPC_CALLS       16
#define AR_IPC_SERVICE_MAX     64
#define AR_PLATFORM_RAW_MAX    1024

/* Build pipeline */
#define AR_BUILD_MAX_STEPS     32
#define AR_BUILD_STEP_CMD_MAX  8192
#define AR_BUILD_STEP_CWD_MAX  1024
#define AR_BUILD_STEP_NAME_MAX 128
#define AR_BUILD_STAGING_MAX   2048
#define AR_BUILD_CLEANUP_MAX   32
#define AR_BUILD_CLEANUP_PATH  1024

/* Platform detection result (max 32 chars) */
void ar_platform_detect(char *out, int max);

typedef enum {
    AR_RUNTIME_NATIVE,
    AR_RUNTIME_PYTHON3,
    AR_RUNTIME_NODE,
    AR_RUNTIME_JAVA,
    AR_RUNTIME_LUA,
    AR_RUNTIME_RUBY,
    AR_RUNTIME_GO,
    AR_RUNTIME_UNKNOWN
} ar_runtime_t;

typedef struct {
    char name[AR_SERVICE_NAME_MAX];
    char entry[AR_ENTRY_MAX];
} ar_service_def_t;

typedef enum {
    AR_NET_RULE_OUTBOUND = 1,
    AR_NET_RULE_LISTEN   = 2
} ar_net_rule_kind_t;

typedef struct {
    ar_net_rule_kind_t kind;
    char               host[AR_NET_HOST_MAX];
    unsigned short     port;
} ar_net_rule_t;

/* Um passo de build: { "name": "spa", "cmd": "node rebuild.mjs", "cwd": "web/" } */
typedef struct {
    char name[AR_BUILD_STEP_NAME_MAX];  /* identificador legível */
    char cmd[AR_BUILD_STEP_CMD_MAX];    /* comando shell a executar */
    char cwd[AR_BUILD_STEP_CWD_MAX];    /* subdir relativo ao app root ("" = root) */
} ar_build_step_t;

/* Bloco "build" completo do manifesto */
typedef struct {
    /* Steps ordenados (substitui o campo legado build_command) */
    ar_build_step_t steps[AR_BUILD_MAX_STEPS];
    int             step_count;

    /* Diretórios/arquivos a deletar da src/ após os steps */
    char cleanup[AR_BUILD_CLEANUP_MAX][AR_BUILD_CLEANUP_PATH];
    int  cleanup_count;

    /* Staging dir template: "$ARCORE/.staging/$APP_NAME" */
    char staging[AR_BUILD_STAGING_MAX];

    /* Legado: "build": { "command": "..." } — usado se step_count == 0 */
    char command[512];
} ar_build_config_t;

typedef struct {
    int  spec_version;
    int  target_spec_version;
    char name[AR_APP_NAME_MAX];
    char version[AR_APP_VERSION_MAX];
    char bin[AR_FILE_PATH_MAX];        /* output filename for packager */
    ar_runtime_t runtime;
    char entry[AR_ENTRY_MAX];
    int  service_count;
    ar_service_def_t services[AR_APP_MAX_SERVICES];
    char files[AR_MAX_FILES][AR_FILE_PATH_MAX];
    int  file_count;
    char files_windows[AR_MAX_FILES][AR_FILE_PATH_MAX];
    int  files_windows_count;
    char files_linux[AR_MAX_FILES][AR_FILE_PATH_MAX];
    int  files_linux_count;
    char assets[AR_MAX_FILES][AR_FILE_PATH_MAX];
    int  asset_count;

    int  is_runtime;                       /* 1 if this is a runtime package */
    int  requires_count;
    char requires[AR_MAX_REQUIRES][AR_REQUIRE_MAX];
    int  secret_count;
    char secrets[AR_MAX_SECRETS][AR_SECRET_KEY_MAX];
    int  net_rule_count;
    ar_net_rule_t net_rules[AR_MAX_NET_RULES];
    int  ipc_call_count;
    char ipc_calls[AR_MAX_IPC_CALLS][AR_IPC_SERVICE_MAX];
    char platforms_raw[AR_PLATFORM_RAW_MAX]; /* raw JSON of platforms object */

    /* Build pipeline (substitui build_command[512]) */
    ar_build_config_t build;
} ar_app_manifest_t;

/* Compat: acesso direto ao legado build_command */
#define AR_MANIFEST_BUILD_CMD(m) ((m)->build.command)

int ar_manifest_parse(const char *json, ar_app_manifest_t *out);

/* Get the platform-specific entry path from platforms_raw.
   Returns 0 on success, -1 if not found. */
int ar_manifest_get_platform_entry(const ar_app_manifest_t *m,
                                        const char *platform,
                                        char *out, int max);

#endif
