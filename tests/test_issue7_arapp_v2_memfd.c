/*
 * Copyright (c) 2026 ALRIGROUP and its affiliates.
 * Issue #7 Tests: Immutable arapp_v2 sections + memfd_create + fexecve
 */

#ifndef _GNU_SOURCE
#define _GNU_SOURCE
#endif

#include "alrios/memloader.h"
#include "alrios/package/arapp_v2_sections.h"

#include <assert.h>
#include <fcntl.h>
#include <openssl/evp.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/stat.h>
#include <sys/wait.h>
#include <unistd.h>

static int read_file_bytes(const char *path, uint8_t **out_buf, size_t *out_len) {
    int fd = open(path, O_RDONLY | O_CLOEXEC);
    if (fd < 0) return -1;
    struct stat st;
    if (fstat(fd, &st) != 0 || st.st_size <= 0) {
        close(fd);
        return -1;
    }
    uint8_t *buf = (uint8_t *)malloc((size_t)st.st_size);
    if (!buf) {
        close(fd);
        return -1;
    }
    size_t total = 0;
    while (total < (size_t)st.st_size) {
        ssize_t n = read(fd, buf + total, (size_t)st.st_size - total);
        if (n <= 0) {
            free(buf);
            close(fd);
            return -1;
        }
        total += (size_t)n;
    }
    close(fd);
    *out_buf = buf;
    *out_len = total;
    return 0;
}

int main(void) {
    /* Generate Ed25519 keypair in memory */
    EVP_PKEY_CTX *kctx = EVP_PKEY_CTX_new_id(EVP_PKEY_ED25519, NULL);
    assert(kctx != NULL);
    assert(EVP_PKEY_keygen_init(kctx) == 1);
    EVP_PKEY *keypair = NULL;
    assert(EVP_PKEY_keygen(kctx, &keypair) == 1);
    EVP_PKEY_CTX_free(kctx);

    /* Load /bin/true ELF into memory as CODE section (fallback /usr/bin/true) */
    uint8_t *elf_code = NULL;
    size_t elf_len = 0;
    if (read_file_bytes("/bin/true", &elf_code, &elf_len) != 0) {
        assert(read_file_bytes("/usr/bin/true", &elf_code, &elf_len) == 0);
    }

    const uint8_t assets_data[] = "assets/robots.txt:User-agent: *\n";
    const uint8_t meta_data[] = "{\"name\":\"arapp_v2_test\",\"spec_version\":3}";

    uint8_t *image = NULL;
    size_t image_len = 0;
    assert(alrios_arapp_v2_pack_sections(
        elf_code, elf_len,
        assets_data, sizeof(assets_data) - 1,
        meta_data, sizeof(meta_data) - 1,
        keypair,
        &image, &image_len) == 0);
    free(elf_code);

    /* 1. Positive: verify section, stage sealed memfd, execute via fexecve */
    const uint8_t *sec_assets = NULL;
    size_t sec_assets_len = 0;
    assert(alrios_arapp_v2_verify_and_get_section(
        image, image_len, ARAPP_SEC_ASSETS, keypair, &sec_assets, &sec_assets_len) == 0);
    assert(sec_assets_len == sizeof(assets_data) - 1);

    int memfd = -1;
    assert(alrios_memloader_stage_verified_code(image, image_len, keypair, &memfd) == ALRIOS_MEMLOADER_OK);
    assert(memfd >= 0);

    int seals = fcntl(memfd, F_GET_SEALS);
    assert(seals >= 0);
    assert((seals & (F_SEAL_SEAL | F_SEAL_SHRINK | F_SEAL_GROW | F_SEAL_WRITE)) ==
           (F_SEAL_SEAL | F_SEAL_SHRINK | F_SEAL_GROW | F_SEAL_WRITE));

    pid_t pid = fork();
    assert(pid >= 0);
    if (pid == 0) {
        char *const argv[] = { "alrios_app", NULL };
        char *const envp[] = { NULL };
        (void)alrios_memfd_fexecve(memfd, argv, envp);
        _exit(127);
    }
    int status = 0;
    assert(waitpid(pid, &status, 0) == pid);
    assert(WIFEXITED(status) && WEXITSTATUS(status) == 0);
    close(memfd);

    /* 2. Negative: NULL pubkey must fail closed */
    int null_key_memfd = -1;
    assert(alrios_memloader_stage_verified_code(image, image_len, NULL, &null_key_memfd) != ALRIOS_MEMLOADER_OK);
    assert(null_key_memfd == -1);

    /* 3. Negative: corrupt 1 byte of CODE section -> must fail BEFORE creating memfd */
    const alrios_arapp_v2_image_hdr_t *hdr = (const alrios_arapp_v2_image_hdr_t *)image;
    const alrios_arapp_section_desc_t *descs =
        (const alrios_arapp_section_desc_t *)(image + sizeof(*hdr));
    image[descs[0].offset] ^= 0xFFU;

    int bad_memfd = -1;
    assert(alrios_memloader_stage_verified_code(image, image_len, keypair, &bad_memfd) != ALRIOS_MEMLOADER_OK);
    assert(bad_memfd == -1);

    free(image);
    EVP_PKEY_free(keypair);

    printf("test_issue7_arapp_v2_memfd: ALL PASSED\n");
    return 0;
}
