/*
 * Copyright (c) 2026 ALRIGROUP and its affiliates.
 * Engineered and maintained by ALRI Development.
 *
 * This code is licensed under the ARGLP - ALRI GROUP LICENSE PERMISSIVE
 * found in the LICENSE file in the root directory of this source tree
 * and at: https://github.com/alrigroup/licenses
 */

#include "alrios/pki/issuer.h"
#include "alrios/pki/notary.h"
#include <errno.h>
#include <fcntl.h>
#include <limits.h>
#include <openssl/bio.h>
#include <openssl/pem.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/stat.h>
#ifdef _WIN32
#include <io.h>
#include <share.h>
#else
#include <unistd.h>
#endif

static void print_usage(void) {
    printf("ALRIOS Sovereign Certificate Authority (alrios-ca)\n");
    printf("Usage:\n");
    printf("  alrios-ca root <subject> <days> <out_cert.bin> <out_key.pem>\n");
    printf("  alrios-ca intermediate|inter <subject> <days> <root_cert.bin> <root_key.pem> <out_cert.bin> <out_key.pem>\n");
    printf("  alrios-ca leaf <subject> <days> <inter_cert.bin> <inter_key.pem> <out_cert.bin> <out_key.pem>\n");
}

static int parse_valid_days(const char *arg, uint64_t *out_days) {
    char *end = NULL;
    unsigned long long val;

    if (!arg || !out_days || arg[0] < '0' || arg[0] > '9') {
        return -1;
    }
    errno = 0;
    val = strtoull(arg, &end, 10);
    if (errno == ERANGE || !end || *end != '\0' || val == 0ULL || val > 365000ULL) {
        return -1;
    }
    *out_days = (uint64_t)val;
    return 0;
}

static int write_private_key_secure(const char *path, EVP_PKEY *pkey) {
#ifdef _WIN32
    int fd = -1;
    FILE *kf = NULL;
    if (_sopen_s(&fd, path, _O_WRONLY | _O_CREAT | _O_TRUNC | _O_BINARY,
                 _SH_DENYRW, _S_IREAD | _S_IWRITE) != 0 || fd < 0) {
        return -1;
    }
    kf = _fdopen(fd, "wb");
    if (!kf) {
        _close(fd);
        return -1;
    }
    (void)setvbuf(kf, NULL, _IONBF, 0);
    if (PEM_write_PrivateKey(kf, pkey, NULL, NULL, 0, NULL, NULL) <= 0 ||
        fflush(kf) != 0) {
        (void)fclose(kf);
        return -1;
    }
    if (fclose(kf) != 0) {
        return -1;
    }
    return 0;
#else
    struct stat st;
    int fd = open(path, O_WRONLY | O_CREAT | O_NOFOLLOW | O_CLOEXEC, (mode_t)0600);
    if (fd < 0) {
        return -1;
    }
    if (fstat(fd, &st) != 0 || !S_ISREG(st.st_mode) || st.st_uid != getuid() ||
        fchmod(fd, (mode_t)0600) != 0 || ftruncate(fd, 0) != 0) {
        close(fd);
        return -1;
    }
    BIO *bio = BIO_new_fd(fd, BIO_NOCLOSE);
    if (!bio) {
        close(fd);
        return -1;
    }
    int ok = (PEM_write_bio_PrivateKey(bio, pkey, NULL, NULL, 0, NULL, NULL) > 0) &&
             (BIO_flush(bio) > 0);
    BIO_free(bio);
    if (close(fd) != 0 || !ok) {
        return -1;
    }
    return 0;
#endif
}

static int load_parent_cert_and_key(const char *role_label,
                                    const char *cert_path,
                                    const char *key_path,
                                    alrios_certificate_t *out_cert,
                                    EVP_PKEY **out_pkey) {
    uint8_t wire[ALRIOS_CERTIFICATE_WIRE_MAX];
    FILE *rf = fopen(cert_path, "rb");
    if (!rf) {
        fprintf(stderr, "Error: Failed to open %s cert: %s\n", role_label, cert_path);
        return -1;
    }
    size_t rf_len = fread(wire, 1, sizeof(wire), rf);
    int f_err = ferror(rf);
    int extra_byte = fgetc(rf);
    fclose(rf);
    if (f_err || rf_len == 0 || extra_byte != EOF) {
        fprintf(stderr, "Error: Invalid or oversized %s cert: %s\n", role_label, cert_path);
        return -1;
    }
    if (alrios_certificate_decode(wire, rf_len, out_cert) != ALRIOS_CERTIFICATE_OK) {
        fprintf(stderr, "Error: Failed to decode %s cert %s\n", role_label, cert_path);
        return -1;
    }
    if (alrios_notary_load_private_key_file(key_path, out_pkey) != ALRIOS_NOTARY_OK || !*out_pkey) {
        fprintf(stderr, "Error: Failed to load %s private key: %s\n", role_label, key_path);
        return -1;
    }
    return 0;
}

static int write_issued_cert_and_key(const char *label,
                                     const char *out_cert_path,
                                     const uint8_t *wire,
                                     size_t wire_len,
                                     const char *out_key_path,
                                     EVP_PKEY *pkey) {
#ifdef _WIN32
    FILE *f = fopen(out_cert_path, "wb");
    if (!f || fwrite(wire, 1, wire_len, f) != wire_len || fflush(f) != 0) {
        fprintf(stderr, "Error: Failed to write certificate to %s\n", out_cert_path);
        if (f) fclose(f);
        return 1;
    }
    if (fclose(f) != 0) {
        fprintf(stderr, "Error: Failed to close certificate %s\n", out_cert_path);
        return 1;
    }
#else
    struct stat st;
    int cfd = open(out_cert_path, O_WRONLY | O_CREAT | O_NOFOLLOW | O_CLOEXEC, (mode_t)0644);
    if (cfd < 0) {
        fprintf(stderr, "Error: Failed to open certificate for write: %s\n", out_cert_path);
        return 1;
    }
    if (fstat(cfd, &st) != 0 || !S_ISREG(st.st_mode) || st.st_uid != getuid() ||
        ftruncate(cfd, 0) != 0) {
        close(cfd);
        fprintf(stderr, "Error: Invalid certificate output path: %s\n", out_cert_path);
        return 1;
    }
    size_t written = 0U;
    while (written < wire_len) {
        ssize_t n = write(cfd, wire + written, wire_len - written);
        if (n <= 0) {
            if (n < 0 && errno == EINTR) continue;
            close(cfd);
            fprintf(stderr, "Error: Failed to write certificate to %s\n", out_cert_path);
            return 1;
        }
        written += (size_t)n;
    }
    if (close(cfd) != 0) {
        fprintf(stderr, "Error: Failed to close certificate %s\n", out_cert_path);
        return 1;
    }
#endif

    if (write_private_key_secure(out_key_path, pkey) != 0) {
        fprintf(stderr, "Error: Failed to write private key securely to %s\n", out_key_path);
        return 1;
    }

    printf("[OK] %s issued: %s (%zu bytes)\n", label, out_cert_path, wire_len);
    printf("[OK] %s private key saved: %s\n", label, out_key_path);
    return 0;
}

int main(int argc, char **argv) {
    if (argc < 2) {
        print_usage();
        return 1;
    }

    const char *cmd = argv[1];

    if (strcmp(cmd, "--help") == 0 || strcmp(cmd, "-h") == 0 || strcmp(cmd, "help") == 0) {
        print_usage();
        return 0;
    }

    if (strcmp(cmd, "root") == 0) {
        if (argc != 6) { print_usage(); return 1; }
        const char *subject = argv[2];
        uint64_t days = 0;
        if (parse_valid_days(argv[3], &days) != 0) {
            fprintf(stderr, "Error: Invalid validity days '%s' (expected 1..365000)\n", argv[3]);
            return 1;
        }
        const char *out_cert_path = argv[4];
        const char *out_key_path = argv[5];

        EVP_PKEY *pkey = NULL;
        alrios_certificate_t cert;
        uint8_t wire[ALRIOS_CERTIFICATE_WIRE_MAX];
        size_t wire_len = 0;

        int rc = alrios_pki_issue_root(subject, days, &pkey, &cert, wire, sizeof(wire), &wire_len);
        if (rc != ALRIOS_ISSUER_OK) {
            fprintf(stderr, "Error: Failed to issue Root CA (%d)\n", rc);
            return 1;
        }

        int wrc = write_issued_cert_and_key("Root CA", out_cert_path, wire, wire_len, out_key_path, pkey);
        EVP_PKEY_free(pkey);
        return wrc;
    }

    if (strcmp(cmd, "intermediate") == 0 || strcmp(cmd, "inter") == 0) {
        if (argc != 8) { print_usage(); return 1; }
        const char *subject = argv[2];
        uint64_t days = 0;
        if (parse_valid_days(argv[3], &days) != 0) {
            fprintf(stderr, "Error: Invalid validity days '%s' (expected 1..365000)\n", argv[3]);
            return 1;
        }
        const char *root_cert_path = argv[4];
        const char *root_key_path = argv[5];
        const char *out_cert_path = argv[6];
        const char *out_key_path = argv[7];

        alrios_certificate_t root_cert;
        EVP_PKEY *root_pkey = NULL;
        if (load_parent_cert_and_key("root", root_cert_path, root_key_path, &root_cert, &root_pkey) != 0) {
            return 1;
        }

        EVP_PKEY *inter_pkey = NULL;
        alrios_certificate_t inter_cert;
        uint8_t wire[ALRIOS_CERTIFICATE_WIRE_MAX];
        size_t wire_len = 0;

        int rc = alrios_pki_issue_intermediate(subject, days, &root_cert, root_pkey,
                                               &inter_pkey, &inter_cert, wire, sizeof(wire), &wire_len);
        EVP_PKEY_free(root_pkey);
        if (rc != ALRIOS_ISSUER_OK) {
            fprintf(stderr, "Error: Failed to issue Intermediate CA (%d)\n", rc);
            return 1;
        }

        int wrc = write_issued_cert_and_key("Intermediate CA", out_cert_path, wire, wire_len, out_key_path, inter_pkey);
        EVP_PKEY_free(inter_pkey);
        return wrc;
    }

    if (strcmp(cmd, "leaf") == 0) {
        if (argc != 8) { print_usage(); return 1; }
        const char *subject = argv[2];
        uint64_t days = 0;
        if (parse_valid_days(argv[3], &days) != 0) {
            fprintf(stderr, "Error: Invalid validity days '%s' (expected 1..365000)\n", argv[3]);
            return 1;
        }
        const char *inter_cert_path = argv[4];
        const char *inter_key_path = argv[5];
        const char *out_cert_path = argv[6];
        const char *out_key_path = argv[7];

        alrios_certificate_t inter_cert;
        EVP_PKEY *inter_pkey = NULL;
        if (load_parent_cert_and_key("intermediate", inter_cert_path, inter_key_path, &inter_cert, &inter_pkey) != 0) {
            return 1;
        }

        EVP_PKEY *leaf_pkey = NULL;
        alrios_certificate_t leaf_cert;
        uint8_t wire[ALRIOS_CERTIFICATE_WIRE_MAX];
        size_t wire_len = 0;

        int rc = alrios_pki_issue_leaf(subject, days, &inter_cert, inter_pkey,
                                       &leaf_pkey, &leaf_cert, wire, sizeof(wire), &wire_len);
        EVP_PKEY_free(inter_pkey);
        if (rc != ALRIOS_ISSUER_OK) {
            fprintf(stderr, "Error: Failed to issue Leaf certificate (%d)\n", rc);
            return 1;
        }

        int wrc = write_issued_cert_and_key("Leaf certificate", out_cert_path, wire, wire_len, out_key_path, leaf_pkey);
        EVP_PKEY_free(leaf_pkey);
        return wrc;
    }

    print_usage();
    return 1;
}
