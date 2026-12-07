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
#include "alrios/memloader.h"
#include "alrios/package/arapp_v2_sections.h"
#include <sys/mman.h>
#include <sys/syscall.h>
#include <fcntl.h>
#include <unistd.h>
#include <string.h>
#include <errno.h>

int alrios_memfd_create_sealed(const char *name, const uint8_t *payload, size_t size) {
    if (!name || (!payload && size > 0)) {
        return ALRIOS_MEMLOADER_ERR_INVALID_PARAM;
    }

    int fd = (int)syscall(SYS_memfd_create, name, MFD_CLOEXEC | MFD_ALLOW_SEALING);
    if (fd < 0) {
        return ALRIOS_MEMLOADER_ERR_MEMFD_FAIL;
    }

    if (size > 0) {
        size_t total = 0;
        while (total < size) {
            ssize_t w = write(fd, payload + total, size - total);
            if (w < 0) {
                if (errno == EINTR) {
                    continue;
                }
                close(fd);
                return ALRIOS_MEMLOADER_ERR_IO_FAIL;
            }
            if (w == 0) {
                close(fd);
                return ALRIOS_MEMLOADER_ERR_IO_FAIL;
            }
            total += (size_t)w;
        }
    }

    if (fcntl(fd, F_ADD_SEALS, F_SEAL_SEAL | F_SEAL_SHRINK | F_SEAL_GROW | F_SEAL_WRITE) < 0) {
        close(fd);
        return ALRIOS_MEMLOADER_ERR_SEALING_FAIL;
    }

    return fd;
}

int alrios_memfd_fexecve(int memfd, char *const argv[], char *const envp[]) {
    if (memfd < 0 || !argv || !envp) {
        return ALRIOS_MEMLOADER_ERR_INVALID_PARAM;
    }
    int seals = fcntl(memfd, F_GET_SEALS);
    const int required = F_SEAL_SEAL | F_SEAL_SHRINK | F_SEAL_GROW | F_SEAL_WRITE;
    if (seals < 0 || (seals & required) != required) {
        return ALRIOS_MEMLOADER_ERR_SEALING_FAIL;
    }
    if (lseek(memfd, 0, SEEK_SET) < 0) {
        return ALRIOS_MEMLOADER_ERR_IO_FAIL;
    }
    fexecve(memfd, argv, envp);
    return ALRIOS_MEMLOADER_ERR_EXEC_FAIL;
}

int alrios_memloader_stage_verified_code(
    const uint8_t *image,
    size_t image_len,
    EVP_PKEY *ed25519_pubkey,
    int *out_memfd
) {
    if (!image || image_len == 0 || !ed25519_pubkey || !out_memfd) {
        return ALRIOS_MEMLOADER_ERR_INVALID_PARAM;
    }
    *out_memfd = -1;

    const uint8_t *code = NULL;
    size_t code_len = 0;
    if (alrios_arapp_v2_verify_and_get_section(
            image, image_len, ARAPP_SEC_CODE, ed25519_pubkey, &code, &code_len) != 0 ||
        !code || code_len == 0) {
        return ALRIOS_MEMLOADER_ERR_ELF_HASH_MISMATCH;
    }

    int fd = alrios_memfd_create_sealed("alrios_app", code, code_len);
    if (fd < 0) {
        return fd;
    }
    *out_memfd = fd;
    return ALRIOS_MEMLOADER_OK;
}
