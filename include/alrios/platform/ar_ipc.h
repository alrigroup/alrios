/*
 * Copyright (c) 2026 ALRIGROUP and its affiliates.
 * Engineered and maintained by ALRI Development.
 *
 * This code is licensed under the ARGLP - ALRI GROUP LICENSE PERMISSIVE
 * found in the LICENSE file in the root directory of this source tree
 * and at: https://github.com/alrigroup/licenses
 */
#ifndef AR_IPC_H
#define AR_IPC_H

#include <stdint.h>
#include "aros_hal.h"

#define IPC_REGISTER    1
#define IPC_UNREGISTER  2
#define IPC_REQUEST     3
#define IPC_RESPONSE    4
#define IPC_HEARTBEAT   5
#define IPC_ACK         6
#define IPC_ERROR       7
#define IPC_SHUTDOWN    8
#define IPC_QUERY       9
#define IPC_QUERY_RESP  10
#define IPC_RELOAD      11
#define IPC_CACHE_CLEAR 12

/* Core control channel (TCP 127.0.0.1:9600), served by arcore itself */
#define IPC_CTL_PING          13
#define IPC_CTL_START         14
#define IPC_CTL_STOP          15
#define IPC_CTL_RESTART       16
#define IPC_CTL_STATUS        17
#define IPC_CTL_LIST          18
#define IPC_CTL_POWER_OFF     19
#define IPC_CTL_POWER_RELOAD  20
#define IPC_CTL_REFRESH       21
#define IPC_CTL_STATUS_DETAIL 22
#define IPC_CTL_DOCTOR        23

/* Real-Time Zero-Downtime Hot-Reload Opcodes */
#define IPC_DEPLOY_SUBMIT     0x20
#define IPC_DEPLOY_STAGE      0x21
#define IPC_DEPLOY_SPAWN      0x22
#define IPC_DEPLOY_PROBE      0x23
#define IPC_ROUTE_SWAP        0x24
#define IPC_ROUTE_DRAIN       0x25
#define IPC_DEPLOY_ROLLBACK   0x26
#define IPC_FD_HANDOFF        0x27

#define AR_IPC_DEFAULT_PORT 9500
#define AR_CTL_PORT 9600
#define AR_IPC_MAX_CLIENTS 64
#define AR_IPC_BUF_SIZE 65536

int ar_ipc_send_frame(int fd, int type, const void *data, uint32_t len);
int ar_ipc_recv_frame(int fd, int *type, void *buf, uint32_t *len);
int ar_ipc_send_raw(int fd, const void *data, uint32_t len);
int ar_ipc_recv_raw(int fd, void *buf, uint32_t maxlen);

int ar_ipc_server_start(uint16_t port);
int ar_ipc_server_stop(int server_fd);

int ar_ipc_client_connect(const char *host, uint16_t port);

/* Authenticated Unix Domain Socket IPC (Issue #8: SO_PEERCRED + manifest ACL) */
#define AR_IPC_ACL_ENTRY_VERSION 1U
#define AR_IPC_MAX_ACL_ENTRIES   64U
#define AR_IPC_MAX_SERVICES      16U
#define AR_IPC_APP_ID_MAX        64U
#define AR_IPC_SVC_NAME_MAX      64U

typedef struct ar_ipc_acl_entry {
    uint32_t struct_version;
    uint32_t struct_size;
    uint32_t uid;
    char     app_id[AR_IPC_APP_ID_MAX];
    size_t   allowed_count;
    char     allowed_services[AR_IPC_MAX_SERVICES][AR_IPC_SVC_NAME_MAX];
} ar_ipc_acl_entry_t;

typedef struct ar_ipc_acl_registry {
    uint32_t struct_version;
    uint32_t struct_size;
    size_t   count;
    ar_ipc_acl_entry_t entries[AR_IPC_MAX_ACL_ENTRIES];
} ar_ipc_acl_registry_t;

void ar_ipc_acl_init(ar_ipc_acl_registry_t *reg);
int  ar_ipc_acl_register_app(
    ar_ipc_acl_registry_t *reg,
    uint32_t uid,
    const char *app_id,
    const char *const *allowed_services,
    size_t allowed_count
);
int  ar_ipc_acl_is_uid_authorized(
    const ar_ipc_acl_registry_t *reg,
    uint32_t uid,
    const char *service_name,
    char *out_app_id,
    size_t out_app_id_sz
);

int ar_ipc_unix_server_start(const char *sock_path);
int ar_ipc_unix_client_connect(const char *sock_path);
int ar_ipc_unix_accept_authenticated(
    int server_fd,
    const char *service_name,
    const ar_ipc_acl_registry_t *acl,
    uint32_t *out_peer_uid,
    uint32_t *out_peer_pid
);

/* SPEC-02: Protocolo IPC Zero-Copy (memfd) & Upstreams AF_UNIX */
#define IPC_REGISTER_MEMFD  0x28
#define IPC_REGISTER_UNIX   0x29

#define AR_IPC_MEMFD_ABI_VERSION 1U
#define AR_IPC_MEMFD_MAX_SLICES  128U

/* Políticas de cache das fatias servidas diretamente pelo ARWS via sendfile() */
#define AR_MEMFD_CACHE_NO_STORE  0U
#define AR_MEMFD_CACHE_NO_CACHE  1U /* Envia ETag pré-computado + suporta 304 Not Modified */
#define AR_MEMFD_CACHE_IMMUTABLE 2U /* public, max-age=31536000, immutable */

#pragma pack(push, 1)
typedef struct ar_ipc_memfd_slice {
    char     route_path[128];
    char     content_type[64];
    uint64_t offset;
    uint64_t size;
    uint32_t crc32;
    uint8_t  cache_policy;
    uint8_t  is_notfound_fallback;
    uint16_t reserved;
} ar_ipc_memfd_slice_t;

typedef struct ar_ipc_memfd_manifest {
    uint32_t struct_version;
    uint32_t struct_size;
    char     app_name[64];
    char     route_host[128];
    char     route_mode[16];
    char     rate_limit[32];
    uint64_t total_memfd_size;
    uint32_t slice_count;
    uint32_t flags;
    ar_ipc_memfd_slice_t slices[AR_IPC_MEMFD_MAX_SLICES];
} ar_ipc_memfd_manifest_t;

typedef struct ar_ipc_unix_upstream_reg {
    uint32_t struct_version;
    uint32_t struct_size;
    char     app_name[64];
    char     route_prefix[128];
    char     route_host[128];
    char     route_mode[16];
    char     methods[32];       /* Ex: "*" ou "GET,HEAD,POST" */
    char     unix_sock_path[108];
    char     rate_limit[32];
} ar_ipc_unix_upstream_reg_t;
#pragma pack(pop)

_Static_assert(sizeof(ar_ipc_memfd_slice_t) == 216, "ar_ipc_memfd_slice_t ABI drift");
_Static_assert(sizeof(ar_ipc_memfd_manifest_t) == 27912, "ar_ipc_memfd_manifest_t ABI drift");
_Static_assert(sizeof(ar_ipc_unix_upstream_reg_t) == 516, "ar_ipc_unix_upstream_reg_t ABI drift");

#endif
