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
#include <alrios/platform/aros_hal.h>
#include "hal_private.h"
#include <sys/mman.h>
#include <sys/stat.h>
#include <fcntl.h>
#include <unistd.h>
#include <errno.h>
#include <stdlib.h>

void *os_mem_alloc(size_t size) {
    return malloc(size);
}

void os_mem_free(void *ptr) {
    free(ptr);
}

int ar_memfd_create_sealed(const char *name, const void *data, size_t len) {
    if (len > 0 && !data) {
        errno = EINVAL;
        return -1;
    }

    int fd = memfd_create(name ? name : "ar_memfd", MFD_CLOEXEC | MFD_ALLOW_SEALING);
    if (fd < 0) {
        return -1;
    }

    const uint8_t *ptr = (const uint8_t *)data;
    size_t remaining = len;
    while (remaining > 0) {
        ssize_t n = write(fd, ptr, remaining);
        if (n < 0) {
            if (errno == EINTR) continue;
            close(fd);
            return -1;
        }
        if (n == 0) {
            close(fd);
            errno = EIO;
            return -1;
        }
        ptr += (size_t)n;
        remaining -= (size_t)n;
    }

    if (lseek(fd, 0, SEEK_SET) == (off_t)-1) {
        close(fd);
        return -1;
    }

    unsigned int seals = F_SEAL_SHRINK | F_SEAL_GROW | F_SEAL_WRITE | F_SEAL_SEAL;
    if (fcntl(fd, F_ADD_SEALS, seals) != 0) {
        close(fd);
        return -1;
    }

    return fd;
}

int ar_memfd_verify_immutable(int fd, uint64_t *out_size) {
    if (out_size) {
        *out_size = 0;
    }
    if (fd < 0) {
        errno = EBADF;
        return -1;
    }

    struct stat st;
    if (fstat(fd, &st) != 0 || !S_ISREG(st.st_mode) || st.st_size < 0) {
        return -1;
    }

    int seals = fcntl(fd, F_GET_SEALS);
    if (seals < 0) {
        return -1;
    }

    const int required = F_SEAL_SHRINK | F_SEAL_GROW | F_SEAL_WRITE | F_SEAL_SEAL;
    if ((seals & required) != required) {
        errno = EPERM;
        return -1;
    }

    if (out_size) {
        *out_size = (uint64_t)st.st_size;
    }
    return 0;
}

ssize_t ar_fd_pread(int fd, void *buf, size_t count, uint64_t offset) {
    if (fd < 0 || (count > 0 && !buf) || offset > (uint64_t)INT64_MAX) {
        errno = EINVAL;
        return -EINVAL;
    }
    if (count == 0) {
        return 0;
    }
    ssize_t n;
    do {
        n = pread(fd, buf, count, (off_t)offset);
    } while (n < 0 && errno == EINTR);
    if (n < 0) {
        return -errno;
    }
    return n;
}
