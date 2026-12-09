/*
 * Copyright (c) 2026 ALRIGROUP and its affiliates.
 * Engineered and maintained by ALRI Development.
 *
 * This code is licensed under the ARGLP - ALRI GROUP LICENSE PERMISSIVE
 * found in the LICENSE file in the root directory of this source tree
 * and at: https://github.com/alrigroup/licenses
 */
#ifndef _GNU_SOURCE
#define _GNU_SOURCE
#endif
#include <alrios/platform/ar_ipc.h>
#include <alrios/platform/aros_hal.h>
#include <errno.h>
#include <fcntl.h>
#include <stdio.h>
#include <string.h>
#include <sys/socket.h>
#include <sys/stat.h>
#include <sys/un.h>
#include <unistd.h>

int ar_ipc_send_frame(int fd, int type, const void *data, uint32_t len) {
    unsigned char header[5];
    header[0] = (unsigned char)(len >> 24) & 0xFF;
    header[1] = (unsigned char)(len >> 16) & 0xFF;
    header[2] = (unsigned char)(len >> 8) & 0xFF;
    header[3] = (unsigned char)len & 0xFF;
    header[4] = (unsigned char)type;

    uint32_t hwritten = 0;
    while (hwritten < 5) {
        int n = ar_socket_send(fd, header + hwritten, 5 - hwritten);
        if (n <= 0) return -1;
        hwritten += n;
    }

    if (len > 0 && data) {
        uint32_t written = 0;
        int n;
        while (written < len) {
            n = ar_socket_send(fd, (const char*)data + written, len - written);
            if (n <= 0) return -1;
            written += n;
        }
    }
    return 0;
}

int ar_ipc_recv_frame(int fd, int *type, void *buf, uint32_t *len) {
    unsigned char header[5];
    uint32_t n = 0;
    int r;
    while (n < 5) {
        r = ar_socket_recv(fd, header + n, 5 - n);
        if (r <= 0) return -1;
        n += r;
    }

    uint32_t frame_len = ((uint32_t)header[0] << 24) |
                         ((uint32_t)header[1] << 16) |
                         ((uint32_t)header[2] << 8) |
                         ((uint32_t)header[3]);
    *type = header[4];

    if (frame_len > 0) {
        if (frame_len >= *len) return -1;
        n = 0;
        while (n < frame_len) {
            r = ar_socket_recv(fd, (char*)buf + n, frame_len - n);
            if (r <= 0) return -1;
            n += r;
        }
        ((unsigned char*)buf)[frame_len] = '\0';
    }
    *len = frame_len;
    return 0;
}

int ar_ipc_send_raw(int fd, const void *data, uint32_t len) {
    uint32_t written = 0;
    int n;
    while (written < len) {
        n = ar_socket_send(fd, (const char*)data + written, len - written);
        if (n <= 0) return -1;
        written += n;
    }
    return 0;
}

int ar_ipc_recv_raw(int fd, void *buf, uint32_t maxlen) {
    int n = ar_socket_recv(fd, buf, maxlen);
    return n;
}

int ar_ipc_server_start(uint16_t port) {
    int fd = ar_socket_create(1);
    if (fd < 0) return -1;

    if (ar_socket_reuseaddr(fd, 1) != 0 ||
        ar_socket_set_timeouts(fd, 5) != 0) {
        ar_socket_close(fd);
        return -1;
    }

    if (ar_socket_bind(fd, "127.0.0.1", port) < 0) {
        ar_socket_close(fd);
        return -1;
    }

    if (ar_socket_listen(fd, 256) < 0) {
        ar_socket_close(fd);
        return -1;
    }

    return fd;
}

int ar_ipc_server_stop(int server_fd) {
    if (server_fd >= 0)
        ar_socket_close(server_fd);
    return 0;
}

int ar_ipc_client_connect(const char *host, uint16_t port) {
    int fd = ar_socket_create(1);
    if (fd < 0) return -1;

    if (ar_socket_set_timeouts(fd, 5) != 0) {
        ar_socket_close(fd);
        return -1;
    }

    if (ar_socket_connect(fd, host, port) < 0) {
        ar_socket_close(fd);
        return -1;
    }

    return fd;
}

void ar_ipc_acl_init(ar_ipc_acl_registry_t *reg) {
    if (!reg) return;
    memset(reg, 0, sizeof(*reg));
    reg->struct_version = AR_IPC_ACL_ENTRY_VERSION;
    reg->struct_size = (uint32_t)sizeof(*reg);
}

int ar_ipc_acl_register_app(
    ar_ipc_acl_registry_t *reg,
    uint32_t uid,
    const char *app_id,
    const char *const *allowed_services,
    size_t allowed_count
) {
    if (!reg || !app_id || !app_id[0]) return -1;
    if (reg->struct_version != AR_IPC_ACL_ENTRY_VERSION || reg->struct_size != sizeof(*reg)) return -1;
    if (allowed_count > AR_IPC_MAX_SERVICES) return -1;
    if (allowed_count > 0 && !allowed_services) return -1;
    if (strlen(app_id) >= AR_IPC_APP_ID_MAX) return -1;
    for (size_t i = 0; i < allowed_count; i++) {
        if (!allowed_services[i] || !allowed_services[i][0] ||
            strlen(allowed_services[i]) >= AR_IPC_SVC_NAME_MAX) {
            return -1;
        }
    }

    ar_ipc_acl_entry_t *slot = NULL;
    for (size_t i = 0; i < reg->count; i++) {
        if (reg->entries[i].uid == uid) {
            slot = &reg->entries[i];
            break;
        }
    }
    if (!slot) {
        if (reg->count >= AR_IPC_MAX_ACL_ENTRIES) return -1;
        slot = &reg->entries[reg->count++];
    }

    memset(slot, 0, sizeof(*slot));
    slot->struct_version = AR_IPC_ACL_ENTRY_VERSION;
    slot->struct_size = (uint32_t)sizeof(*slot);
    slot->uid = uid;
    int an = snprintf(slot->app_id, sizeof(slot->app_id), "%s", app_id);
    if (an < 0 || (size_t)an >= sizeof(slot->app_id)) return -1;
    for (size_t i = 0; i < allowed_count; i++) {
        int sn = snprintf(slot->allowed_services[i], sizeof(slot->allowed_services[i]), "%s", allowed_services[i]);
        if (sn < 0 || (size_t)sn >= sizeof(slot->allowed_services[i])) return -1;
    }
    slot->allowed_count = allowed_count;
    return 0;
}

int ar_ipc_acl_is_uid_authorized(
    const ar_ipc_acl_registry_t *reg,
    uint32_t uid,
    const char *service_name,
    char *out_app_id,
    size_t out_app_id_sz
) {
    if (!reg || !service_name || !service_name[0]) return 0;
    if (reg->struct_version != AR_IPC_ACL_ENTRY_VERSION || reg->struct_size != sizeof(*reg)) return 0;
    if (reg->count > AR_IPC_MAX_ACL_ENTRIES) return 0;

    for (size_t i = 0; i < reg->count; i++) {
        const ar_ipc_acl_entry_t *e = &reg->entries[i];
        if (e->uid != uid) continue;
        for (size_t j = 0; j < e->allowed_count && j < AR_IPC_MAX_SERVICES; j++) {
            if (strcmp(e->allowed_services[j], service_name) == 0) {
                if (out_app_id && out_app_id_sz > 0) {
                    snprintf(out_app_id, out_app_id_sz, "%s", e->app_id);
                }
                return 1;
            }
        }
        return 0;
    }
    return 0;
}

int ar_ipc_unix_server_start(const char *sock_path) {
    if (!sock_path || !sock_path[0]) return -1;

    struct sockaddr_un addr;
    memset(&addr, 0, sizeof(addr));
    if (strlen(sock_path) >= sizeof(addr.sun_path)) return -1;

    struct stat st;
    if (lstat(sock_path, &st) == 0) {
        if (!S_ISSOCK(st.st_mode)) {
            return -1; /* Fail-closed: never unlink non-socket */
        }
        (void)unlink(sock_path);
    }

    int fd = socket(AF_UNIX, SOCK_STREAM | SOCK_CLOEXEC, 0);
    if (fd < 0) return -1;

    addr.sun_family = AF_UNIX;
    snprintf(addr.sun_path, sizeof(addr.sun_path), "%s", sock_path);

    if (bind(fd, (struct sockaddr *)&addr, sizeof(addr)) != 0) {
        close(fd);
        return -1;
    }
    if (chmod(sock_path, 0600) != 0) {
        int saved = errno;
        close(fd);
        (void)unlink(sock_path);
        errno = saved;
        return -1;
    }

    if (listen(fd, 128) != 0) {
        close(fd);
        (void)unlink(sock_path);
        return -1;
    }
    return fd;
}

int ar_ipc_unix_client_connect(const char *sock_path) {
    if (!sock_path || !sock_path[0]) return -1;

    struct sockaddr_un addr;
    memset(&addr, 0, sizeof(addr));
    if (strlen(sock_path) >= sizeof(addr.sun_path)) return -1;

    int fd = socket(AF_UNIX, SOCK_STREAM | SOCK_CLOEXEC, 0);
    if (fd < 0) return -1;

    addr.sun_family = AF_UNIX;
    snprintf(addr.sun_path, sizeof(addr.sun_path), "%s", sock_path);

    if (connect(fd, (struct sockaddr *)&addr, sizeof(addr)) != 0) {
        close(fd);
        return -1;
    }
    return fd;
}

int ar_ipc_unix_accept_authenticated(
    int server_fd,
    const char *service_name,
    const ar_ipc_acl_registry_t *acl,
    uint32_t *out_peer_uid,
    uint32_t *out_peer_pid
) {
    if (server_fd < 0 || !service_name || !service_name[0] || !acl) {
        return -EINVAL;
    }

    int client_fd = accept4(server_fd, NULL, NULL, SOCK_CLOEXEC);
    if (client_fd < 0) {
        return -errno;
    }

    struct ucred ucred;
    socklen_t len = sizeof(ucred);
    if (getsockopt(client_fd, SOL_SOCKET, SO_PEERCRED, &ucred, &len) != 0 || len != sizeof(ucred)) {
        close(client_fd);
        return -EACCES;
    }

    if (!ar_ipc_acl_is_uid_authorized(acl, (uint32_t)ucred.uid, service_name, NULL, 0)) {
        close(client_fd);
        return -EACCES;
    }

    if (out_peer_uid) *out_peer_uid = (uint32_t)ucred.uid;
    if (out_peer_pid) *out_peer_pid = (uint32_t)ucred.pid;
    return client_fd;
}
