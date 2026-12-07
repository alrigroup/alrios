/*
 * Copyright (c) 2026 ALRIGROUP and its affiliates.
 * Engineered and maintained by ALRI Development.
 *
 * This code is licensed under the ARGLP - ALRI GROUP LICENSE PERMISSIVE
 * found in the LICENSE file in the root directory of this source tree
 * and at: https://github.com/alrigroup/licenses
 */

#include "alrios/crypto/pqc_policy.h"
#include "alrios/crypto_verify.h"

#include <openssl/crypto.h>
#include <openssl/evp.h>
#include <string.h>

int alrios_pqc_algorithm_allowed(const char *alg_name) {
    if (!alg_name || alg_name[0] == '\0') {
        return 0;
    }
    static const char *const k_allowed[] = {
        "ML-DSA-65",
        "Ed25519+ML-DSA-65",
        "ML-KEM-768",
        "X25519+ML-KEM-768",
        "AES-256-GCM",
        "SHA-256",
        "SHA-512"
    };
    for (size_t i = 0; i < sizeof(k_allowed) / sizeof(k_allowed[0]); i++) {
        if (strcmp(alg_name, k_allowed[i]) == 0) {
            return 1;
        }
    }
    return 0; /* Fail-closed: RSA, ECDSA, Ed25519-only, etc. denied */
}

int alrios_pqc_runtime_available(void) {
    return alrios_crypto_has_capability(
        ALRIOS_CRYPTO_CAP_ED25519 |
        ALRIOS_CRYPTO_CAP_AES_256_GCM |
        ALRIOS_CRYPTO_CAP_ML_DSA_65 |
        ALRIOS_CRYPTO_CAP_ML_KEM_768
    ) ? 1 : 0;
}

static int evp_sign_oneshot(
    EVP_PKEY *priv,
    const uint8_t *msg,
    size_t msg_len,
    uint8_t *out_sig,
    size_t max_sig_len,
    size_t *out_sig_len
) {
    EVP_MD_CTX *ctx = EVP_MD_CTX_new();
    if (!ctx) return -1;

    size_t sig_len = max_sig_len;
    int ok = (EVP_DigestSignInit(ctx, NULL, NULL, NULL, priv) == 1 &&
              EVP_DigestSign(ctx, out_sig, &sig_len, msg, msg_len) == 1 &&
              sig_len > 0 && sig_len <= max_sig_len);
    EVP_MD_CTX_free(ctx);
    if (!ok) return -1;
    if (out_sig_len) *out_sig_len = sig_len;
    return 0;
}

static int evp_verify_oneshot(
    EVP_PKEY *pub,
    const uint8_t *msg,
    size_t msg_len,
    const uint8_t *sig,
    size_t sig_len
) {
    EVP_MD_CTX *ctx = EVP_MD_CTX_new();
    if (!ctx) return -1;
    int ok = (EVP_DigestVerifyInit(ctx, NULL, NULL, NULL, pub) == 1 &&
              EVP_DigestVerify(ctx, sig, sig_len, msg, msg_len) == 1);
    EVP_MD_CTX_free(ctx);
    return ok ? 0 : -1;
}

int alrios_pqc_hybrid_sign(
    EVP_PKEY *ed25519_priv,
    EVP_PKEY *ml_dsa_65_priv,
    const uint8_t *msg,
    size_t msg_len,
    alrios_pqc_hybrid_sig_t *out_sig
) {
    if (!ed25519_priv || !ml_dsa_65_priv || (!msg && msg_len > 0) || !out_sig) {
        return -1;
    }
    if (EVP_PKEY_is_a(ed25519_priv, "ED25519") != 1 ||
        EVP_PKEY_is_a(ml_dsa_65_priv, "ML-DSA-65") != 1) {
        return -1;
    }
    if (!alrios_pqc_runtime_available()) {
        return -1;
    }

    memset(out_sig, 0, sizeof(*out_sig));
    out_sig->struct_version = ALRIOS_PQC_HYBRID_SIG_VERSION;
    out_sig->struct_size = (uint32_t)sizeof(*out_sig);

    size_t ed_len = 0;
    if (evp_sign_oneshot(ed25519_priv, msg, msg_len,
                         out_sig->ed25519_sig, sizeof(out_sig->ed25519_sig), &ed_len) != 0 ||
        ed_len != ALRIOS_PQC_ED25519_SIG_LEN) {
        OPENSSL_cleanse(out_sig, sizeof(*out_sig));
        return -1;
    }

    size_t pq_len = 0;
    if (evp_sign_oneshot(ml_dsa_65_priv, msg, msg_len,
                         out_sig->ml_dsa_65_sig, sizeof(out_sig->ml_dsa_65_sig), &pq_len) != 0 ||
        pq_len != ALRIOS_PQC_ML_DSA_65_SIG_LEN) {
        OPENSSL_cleanse(out_sig, sizeof(*out_sig));
        return -1;
    }

    out_sig->ml_dsa_65_sig_len = pq_len;
    return 0;
}

int alrios_pqc_hybrid_verify(
    EVP_PKEY *ed25519_pub,
    EVP_PKEY *ml_dsa_65_pub,
    const uint8_t *msg,
    size_t msg_len,
    const alrios_pqc_hybrid_sig_t *sig
) {
    if (!ed25519_pub || !ml_dsa_65_pub || (!msg && msg_len > 0) || !sig) {
        return -1;
    }
    if (EVP_PKEY_is_a(ed25519_pub, "ED25519") != 1 ||
        EVP_PKEY_is_a(ml_dsa_65_pub, "ML-DSA-65") != 1) {
        return -1;
    }
    if (sig->struct_version != ALRIOS_PQC_HYBRID_SIG_VERSION ||
        sig->struct_size != sizeof(*sig) ||
        sig->ml_dsa_65_sig_len != ALRIOS_PQC_ML_DSA_65_SIG_LEN) {
        return -1;
    }
    if (!alrios_pqc_runtime_available()) {
        return -1;
    }

    int rc_ed = evp_verify_oneshot(ed25519_pub, msg, msg_len,
                                   sig->ed25519_sig, ALRIOS_PQC_ED25519_SIG_LEN);
    int rc_pq = evp_verify_oneshot(ml_dsa_65_pub, msg, msg_len,
                                   sig->ml_dsa_65_sig, sig->ml_dsa_65_sig_len);
    return (rc_ed == 0 && rc_pq == 0) ? 0 : -1;
}

static int derive_hybrid_shared_key(
    const uint8_t x25519_ss[ALRIOS_PQC_X25519_KEY_LEN],
    const uint8_t ml_kem_ss[ML_KEM_768_SHARED_SECRET_LEN],
    uint8_t out_key[ALRIOS_PQC_SHARED_KEY_LEN]
) {
    static const uint8_t domain[] = "ALRIOS-v3-HYBRID-X25519-ML-KEM-768";
    EVP_MD_CTX *md = EVP_MD_CTX_new();
    if (!md) return -1;

    unsigned int hlen = 0;
    int ok = (EVP_DigestInit_ex(md, EVP_sha256(), NULL) == 1 &&
              EVP_DigestUpdate(md, domain, sizeof(domain) - 1U) == 1 &&
              EVP_DigestUpdate(md, x25519_ss, ALRIOS_PQC_X25519_KEY_LEN) == 1 &&
              EVP_DigestUpdate(md, ml_kem_ss, ML_KEM_768_SHARED_SECRET_LEN) == 1 &&
              EVP_DigestFinal_ex(md, out_key, &hlen) == 1 &&
              hlen == ALRIOS_PQC_SHARED_KEY_LEN);
    EVP_MD_CTX_free(md);
    return ok ? 0 : -1;
}

static int x25519_derive(EVP_PKEY *priv, const uint8_t peer_pub[ALRIOS_PQC_X25519_KEY_LEN], uint8_t out_ss[ALRIOS_PQC_X25519_KEY_LEN]) {
    EVP_PKEY *peer = EVP_PKEY_new_raw_public_key(EVP_PKEY_X25519, NULL, peer_pub, ALRIOS_PQC_X25519_KEY_LEN);
    if (!peer) return -1;

    EVP_PKEY_CTX *ctx = EVP_PKEY_CTX_new(priv, NULL);
    if (!ctx) {
        EVP_PKEY_free(peer);
        return -1;
    }

    size_t ss_len = ALRIOS_PQC_X25519_KEY_LEN;
    int ok = (EVP_PKEY_derive_init(ctx) == 1 &&
              EVP_PKEY_derive_set_peer(ctx, peer) == 1 &&
              EVP_PKEY_derive(ctx, out_ss, &ss_len) == 1 &&
              ss_len == ALRIOS_PQC_X25519_KEY_LEN);
    EVP_PKEY_CTX_free(ctx);
    EVP_PKEY_free(peer);
    return ok ? 0 : -1;
}

int alrios_pqc_hybrid_kem_encaps(
    const uint8_t peer_x25519_pub[ALRIOS_PQC_X25519_KEY_LEN],
    const uint8_t peer_ml_kem_pub[ML_KEM_768_PUBLIC_KEY_LEN],
    alrios_pqc_hybrid_kem_ct_t *out_ct,
    uint8_t out_shared_key[ALRIOS_PQC_SHARED_KEY_LEN]
) {
    if (!peer_x25519_pub || !peer_ml_kem_pub || !out_ct || !out_shared_key) {
        return -1;
    }
    if (!alrios_pqc_runtime_available()) {
        return -1;
    }

    memset(out_ct, 0, sizeof(*out_ct));
    out_ct->struct_version = ALRIOS_PQC_HYBRID_KEM_VERSION;
    out_ct->struct_size = (uint32_t)sizeof(*out_ct);

    EVP_PKEY_CTX *kctx = EVP_PKEY_CTX_new_id(EVP_PKEY_X25519, NULL);
    if (!kctx) {
        OPENSSL_cleanse(out_ct, sizeof(*out_ct));
        return -1;
    }
    EVP_PKEY *eph = NULL;
    int ok = (EVP_PKEY_keygen_init(kctx) == 1 && EVP_PKEY_keygen(kctx, &eph) == 1);
    EVP_PKEY_CTX_free(kctx);
    if (!ok || !eph) {
        EVP_PKEY_free(eph);
        OPENSSL_cleanse(out_ct, sizeof(*out_ct));
        return -1;
    }

    size_t pub_len = ALRIOS_PQC_X25519_KEY_LEN;
    if (EVP_PKEY_get_raw_public_key(eph, out_ct->x25519_ephemeral_pub, &pub_len) != 1 ||
        pub_len != ALRIOS_PQC_X25519_KEY_LEN) {
        EVP_PKEY_free(eph);
        OPENSSL_cleanse(out_ct, sizeof(*out_ct));
        return -1;
    }

    uint8_t x25519_ss[ALRIOS_PQC_X25519_KEY_LEN];
    uint8_t ml_kem_ss[ML_KEM_768_SHARED_SECRET_LEN];
    int rc = -1;

    if (x25519_derive(eph, peer_x25519_pub, x25519_ss) == 0 &&
        alrios_ml_kem_768_encaps(peer_ml_kem_pub, out_ct->ml_kem_768_ct, ml_kem_ss) == 0 &&
        derive_hybrid_shared_key(x25519_ss, ml_kem_ss, out_shared_key) == 0) {
        rc = 0;
    } else {
        OPENSSL_cleanse(out_shared_key, ALRIOS_PQC_SHARED_KEY_LEN);
        OPENSSL_cleanse(out_ct, sizeof(*out_ct));
    }

    OPENSSL_cleanse(x25519_ss, sizeof(x25519_ss));
    OPENSSL_cleanse(ml_kem_ss, sizeof(ml_kem_ss));
    EVP_PKEY_free(eph);
    return rc;
}

int alrios_pqc_hybrid_kem_decaps(
    const uint8_t local_x25519_priv[ALRIOS_PQC_X25519_KEY_LEN],
    const uint8_t local_ml_kem_sec[ML_KEM_768_SECRET_KEY_LEN],
    const alrios_pqc_hybrid_kem_ct_t *ct,
    uint8_t out_shared_key[ALRIOS_PQC_SHARED_KEY_LEN]
) {
    if (!local_x25519_priv || !local_ml_kem_sec || !ct || !out_shared_key) {
        return -1;
    }
    if (ct->struct_version != ALRIOS_PQC_HYBRID_KEM_VERSION ||
        ct->struct_size != sizeof(*ct)) {
        return -1;
    }
    if (!alrios_pqc_runtime_available()) {
        return -1;
    }

    EVP_PKEY *priv = EVP_PKEY_new_raw_private_key(
        EVP_PKEY_X25519, NULL, local_x25519_priv, ALRIOS_PQC_X25519_KEY_LEN);
    if (!priv) return -1;

    uint8_t x25519_ss[ALRIOS_PQC_X25519_KEY_LEN];
    uint8_t ml_kem_ss[ML_KEM_768_SHARED_SECRET_LEN];
    int rc = -1;

    if (x25519_derive(priv, ct->x25519_ephemeral_pub, x25519_ss) == 0 &&
        alrios_ml_kem_768_decaps(local_ml_kem_sec, ct->ml_kem_768_ct, ml_kem_ss) == 0 &&
        derive_hybrid_shared_key(x25519_ss, ml_kem_ss, out_shared_key) == 0) {
        rc = 0;
    } else {
        OPENSSL_cleanse(out_shared_key, ALRIOS_PQC_SHARED_KEY_LEN);
    }

    OPENSSL_cleanse(x25519_ss, sizeof(x25519_ss));
    OPENSSL_cleanse(ml_kem_ss, sizeof(ml_kem_ss));
    EVP_PKEY_free(priv);
    return rc;
}
