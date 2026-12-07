/*
 * Copyright (c) 2026 ALRIGROUP and its affiliates.
 * Issue #17 Tests: Mandatory Post-Quantum Cryptography (ML-DSA-65 / ML-KEM-768)
 */

#include "alrios/crypto/pqc_policy.h"
#include "alrios/profiles.h"

#include <assert.h>
#include <openssl/crypto.h>
#include <openssl/evp.h>
#include <stdio.h>
#include <string.h>

static EVP_PKEY *gen_key_by_name(const char *name) {
    EVP_PKEY_CTX *ctx = EVP_PKEY_CTX_new_from_name(NULL, name, NULL);
    assert(ctx != NULL);
    assert(EVP_PKEY_keygen_init(ctx) == 1);
    EVP_PKEY *pkey = NULL;
    assert(EVP_PKEY_keygen(ctx, &pkey) == 1);
    EVP_PKEY_CTX_free(ctx);
    return pkey;
}

int main(void) {
    /* 1. Algorithm policy gate */
    assert(alrios_pqc_algorithm_allowed("ML-DSA-65") == 1);
    assert(alrios_pqc_algorithm_allowed("Ed25519+ML-DSA-65") == 1);
    assert(alrios_pqc_algorithm_allowed("ML-KEM-768") == 1);
    assert(alrios_pqc_algorithm_allowed("X25519+ML-KEM-768") == 1);
    assert(alrios_pqc_algorithm_allowed("AES-256-GCM") == 1);
    assert(alrios_pqc_algorithm_allowed("SHA-256") == 1);
    assert(alrios_pqc_algorithm_allowed("SHA-512") == 1);

    /* Deprecated conventional algorithms must be rejected */
    assert(alrios_pqc_algorithm_allowed("RSA") == 0);
    assert(alrios_pqc_algorithm_allowed("RSA-2048") == 0);
    assert(alrios_pqc_algorithm_allowed("RSA-4096") == 0);
    assert(alrios_pqc_algorithm_allowed("ECDSA") == 0);
    assert(alrios_pqc_algorithm_allowed("Ed25519") == 0);
    assert(alrios_pqc_algorithm_allowed("SHA-1") == 0);
    assert(alrios_pqc_algorithm_allowed("MD5") == 0);
    assert(alrios_pqc_algorithm_allowed(NULL) == 0);

    /* 2. PQC runtime & profile mandate */
    assert(alrios_pqc_runtime_available() == 1);

    alrios_node_policy_t pol_ent, pol_sov;
    assert(alrios_profile_init(&pol_ent, PROFILE_ENTERPRISE_BAL) == 0);
    assert(pol_ent.require_pqc == 1);
    assert(pol_ent.sig_enforcement == ALRIOS_SIG_HYBRID_PQC);

    assert(alrios_profile_init(&pol_sov, PROFILE_SOVEREIGN_MAX) == 0);
    assert(pol_sov.require_pqc == 1);
    assert(pol_sov.sig_enforcement == ALRIOS_SIG_HYBRID_PQC);

    /* 3. Hybrid Ed25519 + FIPS 204 ML-DSA-65 sign & verify */
    EVP_PKEY *ed_key = gen_key_by_name("ED25519");
    EVP_PKEY *pq_key = gen_key_by_name("ML-DSA-65");

    const uint8_t msg[] = "ALRIOS-v3-PQC-PAYLOAD-VERIFY";
    alrios_pqc_hybrid_sig_t hsig;
    assert(alrios_pqc_hybrid_sign(ed_key, pq_key, msg, sizeof(msg) - 1, &hsig) == 0);
    assert(alrios_pqc_hybrid_verify(ed_key, pq_key, msg, sizeof(msg) - 1, &hsig) == 0);

    /* Negative: NULL PQC key and wrong/swapped key types rejected (anti-confusion) */
    assert(alrios_pqc_hybrid_verify(ed_key, NULL, msg, sizeof(msg) - 1, &hsig) != 0);
    assert(alrios_pqc_hybrid_sign(pq_key, ed_key, msg, sizeof(msg) - 1, &hsig) != 0);
    assert(alrios_pqc_hybrid_verify(pq_key, ed_key, msg, sizeof(msg) - 1, &hsig) != 0);
    assert(alrios_pqc_hybrid_sign(ed_key, ed_key, msg, sizeof(msg) - 1, &hsig) != 0);
    assert(alrios_pqc_hybrid_verify(ed_key, ed_key, msg, sizeof(msg) - 1, &hsig) != 0);

    /* Negative: tamper 1 byte of ML-DSA-65 sig while Ed25519 remains valid -> rejected */
    hsig.ml_dsa_65_sig[0] ^= 0x01U;
    assert(alrios_pqc_hybrid_verify(ed_key, pq_key, msg, sizeof(msg) - 1, &hsig) != 0);
    hsig.ml_dsa_65_sig[0] ^= 0x01U;

    /* Negative: tamper 1 byte of Ed25519 sig while ML-DSA-65 remains valid -> rejected */
    hsig.ed25519_sig[0] ^= 0x01U;
    assert(alrios_pqc_hybrid_verify(ed_key, pq_key, msg, sizeof(msg) - 1, &hsig) != 0);

    EVP_PKEY_free(ed_key);
    EVP_PKEY_free(pq_key);

    /* 4. Hybrid X25519 + FIPS 203 ML-KEM-768 encaps & decaps */
    EVP_PKEY *x_key = gen_key_by_name("X25519");
    uint8_t x_pub[ALRIOS_PQC_X25519_KEY_LEN], x_priv[ALRIOS_PQC_X25519_KEY_LEN];
    size_t xlen = sizeof(x_pub);
    assert(EVP_PKEY_get_raw_public_key(x_key, x_pub, &xlen) == 1 && xlen == sizeof(x_pub));
    xlen = sizeof(x_priv);
    assert(EVP_PKEY_get_raw_private_key(x_key, x_priv, &xlen) == 1 && xlen == sizeof(x_priv));
    EVP_PKEY_free(x_key);

    uint8_t kem_pub[ML_KEM_768_PUBLIC_KEY_LEN];
    uint8_t kem_sec[ML_KEM_768_SECRET_KEY_LEN];
    assert(alrios_ml_kem_768_keypair(kem_pub, kem_sec) == 0);

    alrios_pqc_hybrid_kem_ct_t ct;
    uint8_t ss_enc[ALRIOS_PQC_SHARED_KEY_LEN];
    uint8_t ss_dec[ALRIOS_PQC_SHARED_KEY_LEN];
    assert(alrios_pqc_hybrid_kem_encaps(x_pub, kem_pub, &ct, ss_enc) == 0);
    assert(alrios_pqc_hybrid_kem_decaps(x_priv, kem_sec, &ct, ss_dec) == 0);
    assert(CRYPTO_memcmp(ss_enc, ss_dec, sizeof(ss_enc)) == 0);

    /* Negative: tamper 1 byte of ML-KEM ciphertext -> different derived key (IND-CCA2) */
    ct.ml_kem_768_ct[0] ^= 0x80U;
    uint8_t ss_bad[ALRIOS_PQC_SHARED_KEY_LEN];
    assert(alrios_pqc_hybrid_kem_decaps(x_priv, kem_sec, &ct, ss_bad) == 0);
    assert(CRYPTO_memcmp(ss_enc, ss_bad, sizeof(ss_enc)) != 0);

    OPENSSL_cleanse(x_priv, sizeof(x_priv));
    OPENSSL_cleanse(kem_sec, sizeof(kem_sec));
    OPENSSL_cleanse(ss_enc, sizeof(ss_enc));
    OPENSSL_cleanse(ss_dec, sizeof(ss_dec));
    OPENSSL_cleanse(ss_bad, sizeof(ss_bad));

    printf("test_issue17_pqc: ALL PASSED\n");
    return 0;
}
