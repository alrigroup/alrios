/*
 * Copyright (c) 2026 ALRIGROUP and its affiliates.
 * Engineered and maintained by ALRI Development.
 *
 * This code is licensed under the ARGLP - ALRI GROUP LICENSE PERMISSIVE
 * found in the LICENSE file in the root directory of this source tree
 * and at: https://github.com/alrigroup/licenses
 */

/* ====================================================================
 * Copyright (c) 2026 ALRI Development. All rights reserved.
 * ==================================================================== */
#ifndef _GNU_SOURCE
#define _GNU_SOURCE
#endif

#include "alrios/fd_pass.h"
#include <sys/socket.h>
#include <sys/uio.h>
#include <string.h>
#include <unistd.h>
#include <errno.h>

int alrios_send_live_fd(int unix_sock, int fd_to_send) {
    if (unix_sock < 0 || fd_to_send < 0) {
        return -1;
    }

    struct msghdr msg;
    memset(&msg, 0, sizeof(msg));

    char iov_base = 'F';
    struct iovec iov = {
        .iov_base = &iov_base,
        .iov_len = sizeof(iov_base)
    };
    msg.msg_iov = &iov;
    msg.msg_iovlen = 1;

    union {
        struct cmsghdr cm;
        char control[CMSG_SPACE(sizeof(int))];
    } control_un;
    memset(&control_un, 0, sizeof(control_un));

    msg.msg_control = control_un.control;
    msg.msg_controllen = sizeof(control_un.control);

    struct cmsghdr *cmptr = CMSG_FIRSTHDR(&msg);
    if (!cmptr) {
        return -1;
    }

    cmptr->cmsg_len = CMSG_LEN(sizeof(int));
    cmptr->cmsg_level = SOL_SOCKET;
    cmptr->cmsg_type = SCM_RIGHTS;
    *((int *)(void *)CMSG_DATA(cmptr)) = fd_to_send;

    ssize_t sent = 0;
    do {
        sent = sendmsg(unix_sock, &msg, MSG_NOSIGNAL);
    } while (sent < 0 && errno == EINTR);

    return (sent < 0) ? -1 : 0;
}

int alrios_recv_live_fd(int unix_sock) {
    if (unix_sock < 0) {
        return -1;
    }

    struct msghdr msg;
    memset(&msg, 0, sizeof(msg));

    char iov_base = 0;
    struct iovec iov = {
        .iov_base = &iov_base,
        .iov_len = sizeof(iov_base)
    };
    msg.msg_iov = &iov;
    msg.msg_iovlen = 1;

    union {
        struct cmsghdr cm;
        char control[CMSG_SPACE(sizeof(int))];
    } control_un;
    memset(&control_un, 0, sizeof(control_un));

    msg.msg_control = control_un.control;
    msg.msg_controllen = sizeof(control_un.control);

    int recv_flags = 0;
#ifdef MSG_CMSG_CLOEXEC
    recv_flags |= MSG_CMSG_CLOEXEC;
#endif
    ssize_t recvd = 0;
    do {
        recvd = recvmsg(unix_sock, &msg, recv_flags);
    } while (recvd < 0 && errno == EINTR);

    if (recvd <= 0) {
        return -1;
    }

    /* Check MSG_CTRUNC or MSG_TRUNC */
    if ((msg.msg_flags & MSG_CTRUNC) || (msg.msg_flags & MSG_TRUNC)) {
        for (struct cmsghdr *c = CMSG_FIRSTHDR(&msg); c != NULL; c = CMSG_NXTHDR(&msg, c)) {
            if (c->cmsg_level == SOL_SOCKET && c->cmsg_type == SCM_RIGHTS) {
                size_t n = (c->cmsg_len >= CMSG_LEN(0)) ? ((c->cmsg_len - CMSG_LEN(0)) / sizeof(int)) : 0;
                const int *fds = (const int *)CMSG_DATA(c);
                for (size_t i = 0; i < n; i++) {
                    if (fds[i] >= 0) close(fds[i]);
                }
            }
        }
        return -2;
    }

    struct cmsghdr *cmptr = CMSG_FIRSTHDR(&msg);
    if (!cmptr ||
        cmptr->cmsg_level != SOL_SOCKET ||
        cmptr->cmsg_type != SCM_RIGHTS ||
        cmptr->cmsg_len != CMSG_LEN(sizeof(int)) ||
        CMSG_NXTHDR(&msg, cmptr) != NULL) {
        for (struct cmsghdr *c = CMSG_FIRSTHDR(&msg); c != NULL; c = CMSG_NXTHDR(&msg, c)) {
            if (c->cmsg_level == SOL_SOCKET && c->cmsg_type == SCM_RIGHTS) {
                size_t n = (c->cmsg_len >= CMSG_LEN(0)) ? ((c->cmsg_len - CMSG_LEN(0)) / sizeof(int)) : 0;
                const int *fds = (const int *)CMSG_DATA(c);
                for (size_t i = 0; i < n; i++) {
                    if (fds[i] >= 0) close(fds[i]);
                }
            }
        }
        return -2;
    }

    int received_fd = -1;
    memcpy(&received_fd, CMSG_DATA(cmptr), sizeof(int));
    if (received_fd < 0) {
        return -2;
    }

#ifndef MSG_CMSG_CLOEXEC
    {
        int fd_flags = fcntl(received_fd, F_GETFD);
        if (fd_flags >= 0) {
            (void)fcntl(received_fd, F_SETFD, fd_flags | FD_CLOEXEC);
        }
    }
#endif

    return received_fd;
}
