/*
 * Copyright (c) 2026 ALRIGROUP and its affiliates.
 * Engineered and maintained by ALRI Development.
 *
 * This code is licensed under the ARGLP - ALRI GROUP LICENSE PERMISSIVE
 * found in the LICENSE file in the root directory of this source tree
 * and at: https://github.com/alrigroup/licenses
 */

#include "arapp_sign.h"
#include "alrios/package/arapp_v2.h"
#include "alrios/pki/notary.h"
#include "alrios/pki/issuer.h"
#include "alrios/pki/certificate.h"
#include "alrios/crypto_verify.h"

#include <errno.h>
#include <fcntl.h>
#include <openssl/crypto.h>
#include <openssl/evp.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/stat.h>
#include <time.h>
#ifndef _WIN32
#include <unistd.h>
#endif

#define ARAPP_MAX_FILE_SIZE (64U * 1024U * 1024U)

static int read_file(const char *path, uint8_t **out_data, size_t *out_len) {
    FILE *f;
    long sz;
    uint8_t *buf;
    size_t read_bytes;

    if (!path || !out_data || !out_len) {
        return -1;
    }
    *out_data = NULL;
    *out_len = 0U;

    f = fopen(path, "rb");
    if (!f) {
        return -1;
    }
    if (fseek(f, 0L, SEEK_END) != 0) {
        (void)fclose(f);
        return -1;
    }
    sz = ftell(f);
    if (sz <= 0 || (size_t)sz > ARAPP_MAX_FILE_SIZE) {
        (void)fclose(f);
        return -1;
    }
    if (fseek(f, 0L, SEEK_SET) != 0) {
        (void)fclose(f);
        return -1;
    }
    buf = (uint8_t *)malloc((size_t)sz);
    if (!buf) {
        (void)fclose(f);
        return -1;
    }
    read_bytes = fread(buf, 1U, (size_t)sz, f);
    (void)fclose(f);
    if (read_bytes != (size_t)sz) {
        free(buf);
        return -1;
    }
    *out_data = buf;
    *out_len = (size_t)sz;
    return 0;
}

static int write_file(const char *path, const uint8_t *data, size_t len) {
#ifdef _WIN32
    FILE *f = fopen(path, "wb");
    if (!f) {
        return -1;
    }
    if (fwrite(data, 1U, len, f) != len) {
        (void)fclose(f);
        return -1;
    }
    if (fflush(f) != 0 || fclose(f) != 0) {
        return -1;
    }
    return 0;
#else
    struct stat st;
    int fd = open(path, O_WRONLY | O_CREAT | O_NOFOLLOW | O_CLOEXEC, (mode_t)0644);
    if (fd < 0) {
        return -1;
    }
    if (fstat(fd, &st) != 0 || !S_ISREG(st.st_mode) || st.st_uid != getuid() ||
        ftruncate(fd, 0) != 0) {
        close(fd);
        return -1;
    }
    size_t written = 0U;
    while (written < len) {
        ssize_t n = write(fd, data + written, len - written);
        if (n <= 0) {
            if (n < 0 && errno == EINTR) continue;
            close(fd);
            return -1;
        }
        written += (size_t)n;
    }
    if (close(fd) != 0) {
        return -1;
    }
    return 0;
#endif
}

static int next_is_value(int argc, char **argv, int idx) {
    if (!argv || idx < 0 || idx + 1 >= argc || !argv[idx + 1]) {
        return 0;
    }
    if (argv[idx + 1][0] == '\0' || strncmp(argv[idx + 1], "--", 2U) == 0) {
        return 0;
    }
    return 1;
}

static int bytes_all_zero(const uint8_t *buf, size_t len) {
    uint8_t acc = 0U;
    for (size_t i = 0U; i < len; ++i) {
        acc |= buf[i];
    }
    return acc == 0U;
}

static int load_and_verify_cert_chain(const char *leaf_file,
                                      const char *inter_file,
                                      const char *root_file,
                                      alrios_certificate_t *out_leaf) {
    uint8_t *leaf_bytes = NULL; size_t leaf_len = 0U;
    uint8_t *inter_bytes = NULL; size_t inter_len = 0U;
    uint8_t *root_bytes = NULL; size_t root_len = 0U;
    alrios_certificate_t leaf_cert;
    alrios_certificate_t inter_cert;
    alrios_certificate_t root_cert;
    alrios_trust_store_t store;
    int rc;

    if (!leaf_file || !inter_file || !root_file || !out_leaf) {
        return 1;
    }
    if (read_file(leaf_file, &leaf_bytes, &leaf_len) != 0 ||
        read_file(inter_file, &inter_bytes, &inter_len) != 0 ||
        read_file(root_file, &root_bytes, &root_len) != 0) {
        (void)fprintf(stderr, "[ERROR] Failed to read certificate files\n");
        free(leaf_bytes); free(inter_bytes); free(root_bytes);
        return 1;
    }

    if (alrios_certificate_decode(leaf_bytes, leaf_len, &leaf_cert) != ALRIOS_CERTIFICATE_OK ||
        alrios_certificate_decode(inter_bytes, inter_len, &inter_cert) != ALRIOS_CERTIFICATE_OK ||
        alrios_certificate_decode(root_bytes, root_len, &root_cert) != ALRIOS_CERTIFICATE_OK) {
        (void)fprintf(stderr, "[ERROR] Failed to decode certificate chain\n");
        free(leaf_bytes); free(inter_bytes); free(root_bytes);
        return 1;
    }
    free(leaf_bytes); free(inter_bytes); free(root_bytes);

    alrios_trust_store_init(&store);
    if (alrios_trust_store_add_anchor(&store, &root_cert) != ALRIOS_CERTIFICATE_OK ||
        alrios_trust_store_seal(&store) != ALRIOS_CERTIFICATE_OK) {
        (void)fprintf(stderr, "[ERROR] Failed to initialize trust store anchor\n");
        alrios_trust_store_clear(&store);
        return 1;
    }

    rc = alrios_pki_verify_chain(&store, &leaf_cert, &inter_cert, (uint64_t)time(NULL));
    alrios_trust_store_clear(&store);
    if (rc != ALRIOS_ISSUER_OK) {
        (void)fprintf(stderr, "[ERROR] Certificate chain verification failed (rc=%d)\n", rc);
        return 1;
    }

    *out_leaf = leaf_cert;
    return 0;
}

static int verify_privkey_matches_leaf(EVP_PKEY *privkey, const alrios_certificate_t *leaf_cert) {
    uint8_t raw_pub[ALRIOS_CERTIFICATE_ED25519_KEY_SIZE];
    size_t raw_len = sizeof(raw_pub);

    if (!privkey || !leaf_cert ||
        EVP_PKEY_base_id(privkey) != EVP_PKEY_ED25519 ||
        leaf_cert->public_key_algorithm != ALRIOS_PUBLIC_KEY_ALGORITHM_ED25519 ||
        leaf_cert->public_key_len != sizeof(raw_pub)) {
        return 0;
    }
    if (EVP_PKEY_get_raw_public_key(privkey, raw_pub, &raw_len) != 1 ||
        raw_len != sizeof(raw_pub)) {
        alrios_explicit_zeroize(raw_pub, sizeof(raw_pub));
        return 0;
    }
    int match = (CRYPTO_memcmp(raw_pub, leaf_cert->public_key, sizeof(raw_pub)) == 0);
    alrios_explicit_zeroize(raw_pub, sizeof(raw_pub));
    return match;
}

int arsign_cmd_sign_arapp(int argc, char **argv) {
    const char *key_file = NULL;
    const char *in_file = NULL;
    const char *out_file = NULL;
    const char *leaf_file = NULL;
    const char *inter_file = NULL;
    const char *root_file = NULL;
    alrios_certificate_t leaf_cert;
    int has_chain = 0;
    int i;
    int rc;

    for (i = 2; i < argc; ++i) {
        if (strcmp(argv[i], "--key") == 0) {
            if (!next_is_value(argc, argv, i) || key_file) return 1;
            key_file = argv[++i];
        } else if (strcmp(argv[i], "--in") == 0) {
            if (!next_is_value(argc, argv, i) || in_file) return 1;
            in_file = argv[++i];
        } else if (strcmp(argv[i], "--out") == 0) {
            if (!next_is_value(argc, argv, i) || out_file) return 1;
            out_file = argv[++i];
        } else if (strcmp(argv[i], "--leaf") == 0) {
            if (!next_is_value(argc, argv, i) || leaf_file) return 1;
            leaf_file = argv[++i];
        } else if (strcmp(argv[i], "--inter") == 0) {
            if (!next_is_value(argc, argv, i) || inter_file) return 1;
            inter_file = argv[++i];
        } else if (strcmp(argv[i], "--root") == 0) {
            if (!next_is_value(argc, argv, i) || root_file) return 1;
            root_file = argv[++i];
        } else {
            (void)fprintf(stderr, "[ERROR] Unknown option for sign-arapp: %s\n", argv[i]);
            return 1;
        }
    }

    if (!key_file || !in_file) {
        (void)fprintf(stderr, "Usage: arsign sign-arapp --key <key_file> --in <arapp_file> [--out <output_file>] [--leaf <leaf.bin> --inter <inter.bin> --root <root.bin>]\n");
        return 1;
    }

    if (!out_file) {
        out_file = in_file;
    }

    /* Certificate chain validation if certificates provided */
    if (leaf_file || inter_file || root_file) {
        if (!leaf_file || !inter_file || !root_file) {
            (void)fprintf(stderr, "[ERROR] Complete chain (--leaf, --inter, --root) must be provided\n");
            return 1;
        }
        if (load_and_verify_cert_chain(leaf_file, inter_file, root_file, &leaf_cert) != 0) {
            return 1;
        }
        has_chain = 1;
    }

    EVP_PKEY *privkey = NULL;
    rc = alrios_notary_load_private_key_file(key_file, &privkey);
    if (rc != ALRIOS_NOTARY_OK || !privkey) {
        (void)fprintf(stderr, "[ERROR] Failed to load private key from %s (rc=%d)\n", key_file, rc);
        return 1;
    }

    if (has_chain && !verify_privkey_matches_leaf(privkey, &leaf_cert)) {
        (void)fprintf(stderr, "[ERROR] Signing key does not match leaf certificate public key\n");
        EVP_PKEY_free(privkey);
        return 1;
    }

    uint8_t *pkg_data = NULL;
    size_t pkg_len = 0U;
    if (read_file(in_file, &pkg_data, &pkg_len) != 0 || !pkg_data) {
        (void)fprintf(stderr, "[ERROR] Failed to read arapp package from %s\n", in_file);
        EVP_PKEY_free(privkey);
        return 1;
    }

    alrios_arapp_v2_view_t view;
    rc = alrios_arapp_v2_validate(pkg_data, pkg_len, (uint64_t)time(NULL),
                                  ALRIOS_ARAPP_V2_MAX_CLOCK_SKEW_SECONDS, &view);
    if (rc != ALRIOS_ARAPP_V2_OK) {
        (void)fprintf(stderr, "[ERROR] Input %s is not a valid arapp v2 envelope (rc=%d)\n", in_file, rc);
        free(pkg_data);
        EVP_PKEY_free(privkey);
        return 1;
    }

    if ((view.flags & (ALRIOS_ARAPP_V2_FLAG_PQC_HYBRID_SIG |
                       ALRIOS_ARAPP_V2_FLAG_PROFILE_SOVEREIGN |
                       ALRIOS_ARAPP_V2_FLAG_RING_SOVEREIGN)) != 0U) {
        (void)fprintf(stderr, "[REJECTED] Package requires Sovereign/PQC hybrid signature (fail-closed until MP-004)\n");
        free(pkg_data);
        EVP_PKEY_free(privkey);
        return 1;
    }

    if (!bytes_all_zero(view.ml_dsa_65_signature, ALRIOS_ARAPP_V2_ML_DSA_65_SIGNATURE_SIZE)) {
        (void)fprintf(stderr, "[REJECTED] Non-zero ML-DSA-65 signature slot in package (tampered or incompatible)\n");
        free(pkg_data);
        EVP_PKEY_free(privkey);
        return 1;
    }

    rc = alrios_arapp_v2_sign_ed25519(pkg_data, pkg_len, privkey);
    EVP_PKEY_free(privkey);

    if (rc != ALRIOS_ARAPP_V2_SIG_OK) {
        (void)fprintf(stderr, "[ERROR] Failed to sign arapp package (rc=%d)\n", rc);
        free(pkg_data);
        return 1;
    }

    if (write_file(out_file, pkg_data, pkg_len) != 0) {
        (void)fprintf(stderr, "[ERROR] Failed to write signed package to %s\n", out_file);
        free(pkg_data);
        return 1;
    }

    free(pkg_data);
    (void)printf("[OK] Package signed successfully: %s\n", out_file);
    return 0;
}

int arsign_cmd_verify_arapp_chain(int argc, char **argv) {
    const char *leaf_file = NULL;
    const char *inter_file = NULL;
    const char *root_file = NULL;
    const char *in_file = NULL;
    alrios_certificate_t leaf_cert;
    uint8_t *pkg_data = NULL;
    size_t pkg_len = 0U;
    alrios_arapp_v2_view_t view;
    EVP_PKEY *leaf_pub = NULL;
    int rc;

    for (int i = 2; i < argc; ++i) {
        if (strcmp(argv[i], "--leaf") == 0) {
            if (!next_is_value(argc, argv, i) || leaf_file) return 1;
            leaf_file = argv[++i];
        } else if (strcmp(argv[i], "--inter") == 0) {
            if (!next_is_value(argc, argv, i) || inter_file) return 1;
            inter_file = argv[++i];
        } else if (strcmp(argv[i], "--root") == 0) {
            if (!next_is_value(argc, argv, i) || root_file) return 1;
            root_file = argv[++i];
        } else if (strcmp(argv[i], "--in") == 0) {
            if (!next_is_value(argc, argv, i) || in_file) return 1;
            in_file = argv[++i];
        } else {
            (void)fprintf(stderr, "[ERROR] Unknown option for arapp chain verification: %s\n", argv[i]);
            return 1;
        }
    }

    if (!leaf_file || !inter_file || !root_file || !in_file) {
        (void)fprintf(stderr, "Usage: arsign verify-arapp --leaf <leaf.bin> --inter <inter.bin> --root <root.bin> --in <arapp_file>\n");
        return 1;
    }

    if (load_and_verify_cert_chain(leaf_file, inter_file, root_file, &leaf_cert) != 0) {
        return 1;
    }

    if (leaf_cert.public_key_algorithm != ALRIOS_PUBLIC_KEY_ALGORITHM_ED25519 ||
        leaf_cert.public_key_len != ALRIOS_CERTIFICATE_ED25519_KEY_SIZE) {
        (void)fprintf(stderr, "[REJECTED] Unsupported leaf certificate algorithm\n");
        return 1;
    }

    if (read_file(in_file, &pkg_data, &pkg_len) != 0 || !pkg_data) {
        (void)fprintf(stderr, "[ERROR] Failed to read arapp package from %s\n", in_file);
        return 1;
    }

    rc = alrios_arapp_v2_validate(pkg_data, pkg_len, (uint64_t)time(NULL),
                                  ALRIOS_ARAPP_V2_MAX_CLOCK_SKEW_SECONDS, &view);
    if (rc != ALRIOS_ARAPP_V2_OK) {
        (void)fprintf(stderr, "[REJECTED] Invalid or tampered arapp v2 envelope (rc=%d)\n", rc);
        free(pkg_data);
        return 1;
    }

    if (bytes_all_zero(view.ed25519_signature, ALRIOS_ARAPP_V2_ED25519_SIGNATURE_SIZE)) {
        (void)fprintf(stderr, "[REJECTED] Unsigned arapp v2 package\n");
        free(pkg_data);
        return 1;
    }

    if ((view.flags & ALRIOS_ARAPP_V2_FLAG_PQC_HYBRID_SIG) != 0U) {
        (void)fprintf(stderr, "[REJECTED] Package requires PQC hybrid key verification\n");
        free(pkg_data);
        return 1;
    }

    if (!bytes_all_zero(view.ml_dsa_65_signature, ALRIOS_ARAPP_V2_ML_DSA_65_SIGNATURE_SIZE)) {
        (void)fprintf(stderr, "[REJECTED] Unexpected non-zero ML-DSA-65 signature slot (tampered)\n");
        free(pkg_data);
        return 1;
    }

    leaf_pub = EVP_PKEY_new_raw_public_key(EVP_PKEY_ED25519, NULL,
                                           leaf_cert.public_key, leaf_cert.public_key_len);
    if (!leaf_pub) {
        (void)fprintf(stderr, "[ERROR] Failed to instantiate leaf public key\n");
        free(pkg_data);
        return 1;
    }

    rc = alrios_arapp_v2_verify_ed25519(pkg_data, pkg_len, leaf_pub);
    EVP_PKEY_free(leaf_pub);
    free(pkg_data);

    if (rc != ALRIOS_ARAPP_V2_SIG_OK) {
        (void)fprintf(stderr, "[REJECTED] Embedded arapp v2 signature verification failed (tampered or invalid key, rc=%d)\n", rc);
        return 1;
    }

    (void)printf("[OK] Signed .arapp v2 package and certificate chain verified successfully: %s\n", in_file);
    return 0;
}
