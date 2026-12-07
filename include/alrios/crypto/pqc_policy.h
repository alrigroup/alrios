/*
 * Copyright (c) 2026 ALRIGROUP and its affiliates.
 * Engineered and maintained by ALRI Development.
 *
 * This code is licensed under the ARGLP - ALRI GROUP LICENSE PERMISSIVE
 * found in the LICENSE file in the root directory of this source tree
 * and at: https://github.com/alrigroup/licenses
 */

#ifndef ALRIOS_CRYPTO_PQC_POLICY_H
#define ALRIOS_CRYPTO_PQC_POLICY_H

#include "alrios/crypto/kem.h"
#include <openssl/evp.h>
#include <stddef.h>
#include <stdint.h>

#ifdef __cplusplus
extern "C" {
#endif

#define ALRIOS_PQC_HYBRID_SIG_VERSION 1U
#define ALRIOS_PQC_HYBRID_KEM_VERSION 1U

#define ALRIOS_PQC_ED25519_SIG_LEN    64U
#define ALRIOS_PQC_ML_DSA_65_SIG_LEN  3309U
#define ALRIOS_PQC_X25519_KEY_LEN     32U
#define ALRIOS_PQC_SHARED_KEY_LEN     32U

typedef struct alrios_pqc_hybrid_sig {
    uint32_t struct_version;
    uint32_t struct_size;
    uint8_t  ed25519_sig[ALRIOS_PQC_ED25519_SIG_LEN];
    uint8_t  ml_dsa_65_sig[ALRIOS_PQC_ML_DSA_65_SIG_LEN];
    size_t   ml_dsa_65_sig_len;
} alrios_pqc_hybrid_sig_t;

typedef struct alrios_pqc_hybrid_kem_ct {
    uint32_t struct_version;
    uint32_t struct_size;
    uint8_t  x25519_ephemeral_pub[ALRIOS_PQC_X25519_KEY_LEN];
    uint8_t  ml_kem_768_ct[ML_KEM_768_CIPHERTEXT_LEN];
} alrios_pqc_hybrid_kem_ct_t;

/*
 * Algorithm Policy Gate (Issue #17):
 * Returns 1 iff alg_name is an approved NIST PQC / quantum-resistant algorithm
 * (ML-DSA-65, Ed25519+ML-DSA-65, ML-KEM-768, X25519+ML-KEM-768, AES-256-GCM, SHA-256, SHA-512).
 * Rejects RSA, ECDSA, Ed25519-only, DSA, SHA-1, MD5 (returns 0).
 */
int alrios_pqc_algorithm_allowed(const char *alg_name);

/* Returns 1 iff both FIPS 204 ML-DSA-65 and FIPS 203 ML-KEM-768 are available. */
int alrios_pqc_runtime_available(void);

/*
 * Hybrid Signature: produces BOTH Ed25519 and ML-DSA-65 signatures over msg.
 * Fails closed if either key is NULL or PQC provider is unavailable.
 */
int alrios_pqc_hybrid_sign(
    EVP_PKEY *ed25519_priv,
    EVP_PKEY *ml_dsa_65_priv,
    const uint8_t *msg,
    size_t msg_len,
    alrios_pqc_hybrid_sig_t *out_sig
);

/*
 * Hybrid Verification: verifies BOTH Ed25519 AND ML-DSA-65 signatures.
 * Fails closed if either signature or key is invalid/missing.
 */
int alrios_pqc_hybrid_verify(
    EVP_PKEY *ed25519_pub,
    EVP_PKEY *ml_dsa_65_pub,
    const uint8_t *msg,
    size_t msg_len,
    const alrios_pqc_hybrid_sig_t *sig
);

/*
 * Hybrid Key Encapsulation (X25519 + FIPS 203 ML-KEM-768):
 * Derives a 32-byte AES-256-GCM key via domain-separated SHA-256(X25519_ss || ML_KEM_ss).
 */
int alrios_pqc_hybrid_kem_encaps(
    const uint8_t peer_x25519_pub[ALRIOS_PQC_X25519_KEY_LEN],
    const uint8_t peer_ml_kem_pub[ML_KEM_768_PUBLIC_KEY_LEN],
    alrios_pqc_hybrid_kem_ct_t *out_ct,
    uint8_t out_shared_key[ALRIOS_PQC_SHARED_KEY_LEN]
);

int alrios_pqc_hybrid_kem_decaps(
    const uint8_t local_x25519_priv[ALRIOS_PQC_X25519_KEY_LEN],
    const uint8_t local_ml_kem_sec[ML_KEM_768_SECRET_KEY_LEN],
    const alrios_pqc_hybrid_kem_ct_t *ct,
    uint8_t out_shared_key[ALRIOS_PQC_SHARED_KEY_LEN]
);

#ifdef __cplusplus
}
#endif

#endif /* ALRIOS_CRYPTO_PQC_POLICY_H */
