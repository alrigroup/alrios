/*
 * Copyright (c) 2026 ALRIGROUP and its affiliates.
 * Engineered and maintained by ALRI Development.
 *
 * This code is licensed under the ARGLP - ALRI GROUP LICENSE PERMISSIVE
 * found in the LICENSE file in the root directory of this source tree
 * and at: https://github.com/alrigroup/licenses
 */
#include <alrios/platform/aros_hal.h>
#include "hal_private.h"
#include <sys/socket.h>
#include <sys/uio.h>
#include <sys/sendfile.h>
#include <netinet/in.h>
#include <netinet/tcp.h>
#include <arpa/inet.h>
#include <unistd.h>
#include <fcntl.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <errno.h>

int os_socket_reuseaddr(int fd, int enable) {
    int opt = enable ? 1 : 0;
    return setsockopt(fd, SOL_SOCKET, SO_REUSEADDR, &opt, sizeof(opt));
}

int os_socket_create(int type) {
#ifdef SOCK_CLOEXEC
    int fd = socket(AF_INET, type | SOCK_CLOEXEC, 0);
#else
    int fd = socket(AF_INET, type, 0);
#endif
    if (fd == -1) return -errno;
    fcntl(fd, F_SETFD, FD_CLOEXEC);
    int flag = 1;
    setsockopt(fd, IPPROTO_TCP, TCP_NODELAY, (char *)&flag, sizeof(int));
    setsockopt(fd, SOL_SOCKET, SO_REUSEADDR, (char *)&flag, sizeof(int));
    return fd;
}

int os_socket_bind(int fd, const char *addr, uint16_t port) {
    struct sockaddr_in sa;
    memset(&sa, 0, sizeof(sa));
    sa.sin_family = AF_INET;
    sa.sin_port = htons(port);
    if (inet_pton(AF_INET, addr, &sa.sin_addr) <= 0)
        return -EINVAL;

    if (bind(fd, (struct sockaddr *)&sa, sizeof(sa)) == -1)
        return -errno;
    return 0;
}

int os_socket_listen(int fd, int backlog) {
    if (listen(fd, backlog) == -1) return -errno;
    return 0;
}

int os_socket_accept(int fd) {
    struct sockaddr_in sa;
    socklen_t slen = sizeof(sa);
#ifdef SOCK_CLOEXEC
    int client = accept4(fd, (struct sockaddr *)&sa, &slen, SOCK_CLOEXEC);
    if (client == -1) {
        if (errno == ENOSYS) {
            client = accept(fd, (struct sockaddr *)&sa, &slen);
            if (client >= 0) fcntl(client, F_SETFD, FD_CLOEXEC);
        } else {
            return -errno;
        }
    }
#else
    int client = accept(fd, (struct sockaddr *)&sa, &slen);
    if (client == -1) return -errno;
    fcntl(client, F_SETFD, FD_CLOEXEC);
#endif
    return client;
}

int os_socket_connect(int fd, const char *addr, uint16_t port) {
    struct sockaddr_in sa;
    memset(&sa, 0, sizeof(sa));
    sa.sin_family = AF_INET;
    sa.sin_port = htons(port);
    if (inet_pton(AF_INET, addr, &sa.sin_addr) <= 0)
        return -EINVAL;

    if (connect(fd, (struct sockaddr *)&sa, sizeof(sa)) == -1)
        return -errno;
    return 0;
}

int os_socket_send(int fd, const void *data, size_t len) {
#ifndef MSG_NOSIGNAL
#define MSG_NOSIGNAL 0
#endif
    ssize_t sent = send(fd, data, len, MSG_NOSIGNAL);
    if (sent == -1) return -errno;
    return (int)sent;
}

int os_socket_recv(int fd, void *buf, size_t len) {
    ssize_t received = recv(fd, buf, len, 0);
    if (received == -1) return -errno;
    return (int)received;
}

int os_socket_set_nonblock(int fd) {
    int flags = fcntl(fd, F_GETFL, 0);
    if (flags < 0) return -1;
    return fcntl(fd, F_SETFL, flags | O_NONBLOCK);
}

int os_socket_set_recv_timeout(int fd, int timeout_ms) {
    struct timeval tv;
    tv.tv_sec = timeout_ms / 1000;
    tv.tv_usec = (timeout_ms % 1000) * 1000;
    return setsockopt(fd, SOL_SOCKET, SO_RCVTIMEO,
                      (const char *)&tv, sizeof(tv)) == 0 ? 0 : -1;
}

int os_socket_set_timeouts(int fd, int timeout_sec) {
    struct timeval tv;
    tv.tv_sec = timeout_sec;
    tv.tv_usec = 0;
    if (setsockopt(fd, SOL_SOCKET, SO_RCVTIMEO, (const char *)&tv, sizeof(tv)) < 0) {
        return -1;
    }
    if (setsockopt(fd, SOL_SOCKET, SO_SNDTIMEO, (const char *)&tv, sizeof(tv)) < 0) {
        return -1;
    }
    return 0;
}

void os_socket_close(int fd) {
    if (fd >= 0) {
        shutdown(fd, SHUT_RDWR);
        close(fd);
    }
}

int ar_cpu_online_count(void) {
    long n = sysconf(_SC_NPROCESSORS_ONLN);
    return (n > 0) ? (int)n : 1;
}

int ar_socket_reuseport(int fd, int enable) {
    if (fd < 0) return -1;
#ifdef SO_REUSEPORT
    int opt = enable ? 1 : 0;
    return setsockopt(fd, SOL_SOCKET, SO_REUSEPORT, &opt, sizeof(opt)) == 0 ? 0 : -1;
#else
    (void)enable;
    errno = ENOTSUP;
    return -1;
#endif
}

int ar_socket_set_nodelay(int fd, int enable) {
    if (fd < 0) return -1;
    int opt = enable ? 1 : 0;
    return setsockopt(fd, IPPROTO_TCP, TCP_NODELAY, &opt, sizeof(opt)) == 0 ? 0 : -1;
}

int ar_socket_set_cork(int fd, int enable) {
    if (fd < 0) return -1;
#ifdef TCP_CORK
    int opt = enable ? 1 : 0;
    return setsockopt(fd, IPPROTO_TCP, TCP_CORK, &opt, sizeof(opt)) == 0 ? 0 : -1;
#else
    (void)enable;
    errno = ENOTSUP;
    return -1;
#endif
}

#ifndef AR_IOV_MAX
#define AR_IOV_MAX 1024
#endif

ssize_t ar_socket_writev(int fd, const ar_iovec_t *iov, int iovcnt) {
    if (fd < 0 || !iov || iovcnt <= 0 || iovcnt > AR_IOV_MAX) {
        errno = EINVAL;
        return -1;
    }
    struct iovec stack_vec[64];
    struct iovec *vec = stack_vec;
    if (iovcnt > 64) {
        if ((size_t)iovcnt > SIZE_MAX / sizeof(struct iovec)) {
            errno = EOVERFLOW;
            return -1;
        }
        vec = (struct iovec *)malloc((size_t)iovcnt * sizeof(struct iovec));
        if (!vec) {
            errno = ENOMEM;
            return -1;
        }
    }
    for (int i = 0; i < iovcnt; i++) {
        if (!iov[i].iov_base && iov[i].iov_len > 0) {
            if (vec != stack_vec) free(vec);
            errno = EINVAL;
            return -1;
        }
        /* Cast seguro apenas para compatibilidade com struct iovec POSIX */
        vec[i].iov_base = (void *)(uintptr_t)iov[i].iov_base;
        vec[i].iov_len  = iov[i].iov_len;
    }
    struct msghdr msg;
    memset(&msg, 0, sizeof(msg));
    msg.msg_iov = vec;
    msg.msg_iovlen = (size_t)iovcnt;
    ssize_t ret = sendmsg(fd, &msg, MSG_NOSIGNAL);
    if (ret < 0 && errno == ENOTSOCK) {
        ret = writev(fd, vec, iovcnt);
    }
    if (vec != stack_vec) {
        free(vec);
    }
    return ret;
}

ssize_t ar_socket_sendfile(int out_fd, int in_fd, uint64_t *offset, size_t count) {
    if (out_fd < 0 || in_fd < 0) {
        errno = EINVAL;
        return -1;
    }
    if (offset && *offset > (uint64_t)INT64_MAX) {
        errno = EINVAL;
        return -1;
    }
    off_t off = offset ? (off_t)*offset : 0;
    ssize_t ret = sendfile(out_fd, in_fd, offset ? &off : NULL, count);
    if (ret >= 0 && offset) {
        *offset = (uint64_t)off;
    }
    return ret;
}

int ar_socket_get_peer_ip(int fd, char *out_ip, size_t cap) {
    if (!out_ip || cap == 0) {
        errno = EINVAL;
        return -1;
    }
    snprintf(out_ip, cap, "0.0.0.0");
    if (fd < 0) {
        errno = EBADF;
        return -1;
    }
    struct sockaddr_storage ss;
    socklen_t slen = sizeof(ss);
    if (getpeername(fd, (struct sockaddr *)&ss, &slen) != 0) {
        return -1;
    }
    if (ss.ss_family == AF_INET) {
        const struct sockaddr_in *sin = (const struct sockaddr_in *)&ss;
        if (!inet_ntop(AF_INET, &sin->sin_addr, out_ip, (socklen_t)cap)) {
            snprintf(out_ip, cap, "0.0.0.0");
            return -1;
        }
    } else if (ss.ss_family == AF_INET6) {
        const struct sockaddr_in6 *sin6 = (const struct sockaddr_in6 *)&ss;
        if (!inet_ntop(AF_INET6, &sin6->sin6_addr, out_ip, (socklen_t)cap)) {
            snprintf(out_ip, cap, "0.0.0.0");
            return -1;
        }
    }
    return 0;
}
