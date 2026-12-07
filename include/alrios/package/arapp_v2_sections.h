/*
 * Copyright (c) 2026 ALRIGROUP and its affiliates.
 * Engineered and maintained by ALRI Development.
 *
 * This code is licensed under the ARGLP - ALRI GROUP LICENSE PERMISSIVE
 * found in the LICENSE file in the root directory of this source tree
 * and at: https://github.com/alrigroup/licenses
 */

#ifndef ALRIOS_ARAPP_V2_SECTIONS_H
#define ALRIOS_ARAPP_V2_SECTIONS_H

#include <openssl/evp.h>
#include <stddef.h>
#include <stdint.h>

#ifdef __cplusplus
extern "C" {
#endif

#define ARAPP_V2_IMG_MAGIC      "ARV3IMG\0"
#define ARAPP_V2_IMG_VERSION    1U
#define ARAPP_V2_MAX_SECTIONS   8U
#define ARAPP_V2_ED25519_LEN    64U

typedef enum alrios_arapp_section_kind {
    ARAPP_SEC_CODE   = 1,
    ARAPP_SEC_ASSETS = 2,
    ARAPP_SEC_META   = 3
} alrios_arapp_section_kind_t;

typedef struct alrios_arapp_section_desc {
    uint32_t kind;
    uint32_t offset;
    uint32_t size;
    uint8_t  sha256[32];
} alrios_arapp_section_desc_t;

typedef struct alrios_arapp_v2_image_hdr {
    uint8_t  magic[8];
    uint32_t version;
    uint32_t section_count;
    uint32_t total_size;
    uint8_t  sig_ed25519[ARAPP_V2_ED25519_LEN];
} alrios_arapp_v2_image_hdr_t;

/*
 * Packs CODE, optional ASSETS, and optional META into a self-contained immutable
 * arapp_v2 section image with per-section SHA-256 and Ed25519 signature.
 * Caller frees *out_buf with free().
 */
int alrios_arapp_v2_pack_sections(
    const uint8_t *code, size_t code_len,
    const uint8_t *assets, size_t assets_len,
    const uint8_t *meta, size_t meta_len,
    EVP_PKEY *ed25519_privkey,
    uint8_t **out_buf,
    size_t *out_len
);

/*
 * Verifies the image header, Ed25519 signature (if pubkey != NULL), bounds,
 * and SHA-256 of the requested section before returning a pointer into image.
 * Fails closed on any mismatch or corruption.
 */
int alrios_arapp_v2_verify_and_get_section(
    const uint8_t *image,
    size_t image_len,
    alrios_arapp_section_kind_t kind,
    EVP_PKEY *ed25519_pubkey,
    const uint8_t **out_section,
    size_t *out_section_len
);

#ifdef __cplusplus
}
#endif

#endif /* ALRIOS_ARAPP_V2_SECTIONS_H */
