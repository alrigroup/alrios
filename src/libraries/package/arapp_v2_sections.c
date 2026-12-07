/*
 * Copyright (c) 2026 ALRIGROUP and its affiliates.
 * Engineered and maintained by ALRI Development.
 *
 * This code is licensed under the ARGLP - ALRI GROUP LICENSE PERMISSIVE
 * found in the LICENSE file in the root directory of this source tree
 * and at: https://github.com/alrigroup/licenses
 */

#include "alrios/package/arapp_v2_sections.h"

#include <openssl/crypto.h>
#include <stdlib.h>
#include <string.h>

static int compute_sha256(const uint8_t *data, size_t len, uint8_t out[32]) {
    EVP_MD_CTX *md = EVP_MD_CTX_new();
    if (!md) return -1;
    if (EVP_DigestInit_ex(md, EVP_sha256(), NULL) != 1) {
        EVP_MD_CTX_free(md);
        return -1;
    }
    if (len > 0 && EVP_DigestUpdate(md, data, len) != 1) {
        EVP_MD_CTX_free(md);
        return -1;
    }
    unsigned int hlen = 0;
    int ok = EVP_DigestFinal_ex(md, out, &hlen);
    EVP_MD_CTX_free(md);
    return (ok == 1 && hlen == 32) ? 0 : -1;
}

static size_t header_and_table_size(uint32_t section_count) {
    return sizeof(alrios_arapp_v2_image_hdr_t) +
           ((size_t)section_count * sizeof(alrios_arapp_section_desc_t));
}

static int sign_table(
    EVP_PKEY *privkey,
    const alrios_arapp_v2_image_hdr_t *hdr,
    const alrios_arapp_section_desc_t *descs,
    uint8_t out_sig[ARAPP_V2_ED25519_LEN]
) {
    /* Sign magic..total_size (excluding sig_ed25519) + section descriptor table */
    size_t hdr_prefix_len = offsetof(alrios_arapp_v2_image_hdr_t, sig_ed25519);
    size_t table_len = (size_t)hdr->section_count * sizeof(alrios_arapp_section_desc_t);
    size_t msg_len = hdr_prefix_len + table_len;
    uint8_t *msg = (uint8_t *)malloc(msg_len);
    if (!msg) return -1;

    memcpy(msg, hdr, hdr_prefix_len);
    memcpy(msg + hdr_prefix_len, descs, table_len);

    EVP_MD_CTX *ctx = EVP_MD_CTX_new();
    if (!ctx) {
        free(msg);
        return -1;
    }
    size_t sig_len = ARAPP_V2_ED25519_LEN;
    int ok = (EVP_DigestSignInit(ctx, NULL, NULL, NULL, privkey) == 1 &&
              EVP_DigestSign(ctx, out_sig, &sig_len, msg, msg_len) == 1 &&
              sig_len == ARAPP_V2_ED25519_LEN);
    EVP_MD_CTX_free(ctx);
    free(msg);
    return ok ? 0 : -1;
}

static int verify_table_sig(
    EVP_PKEY *pubkey,
    const alrios_arapp_v2_image_hdr_t *hdr,
    const alrios_arapp_section_desc_t *descs
) {
    size_t hdr_prefix_len = offsetof(alrios_arapp_v2_image_hdr_t, sig_ed25519);
    size_t table_len = (size_t)hdr->section_count * sizeof(alrios_arapp_section_desc_t);
    size_t msg_len = hdr_prefix_len + table_len;
    uint8_t *msg = (uint8_t *)malloc(msg_len);
    if (!msg) return -1;

    memcpy(msg, hdr, hdr_prefix_len);
    memcpy(msg + hdr_prefix_len, descs, table_len);

    EVP_MD_CTX *ctx = EVP_MD_CTX_new();
    if (!ctx) {
        free(msg);
        return -1;
    }
    int ok = (EVP_DigestVerifyInit(ctx, NULL, NULL, NULL, pubkey) == 1 &&
              EVP_DigestVerify(ctx, hdr->sig_ed25519, ARAPP_V2_ED25519_LEN, msg, msg_len) == 1);
    EVP_MD_CTX_free(ctx);
    free(msg);
    return ok ? 0 : -1;
}

int alrios_arapp_v2_pack_sections(
    const uint8_t *code, size_t code_len,
    const uint8_t *assets, size_t assets_len,
    const uint8_t *meta, size_t meta_len,
    EVP_PKEY *ed25519_privkey,
    uint8_t **out_buf,
    size_t *out_len
) {
    if (!code || code_len == 0 || !out_buf || !out_len) return -1;
    if ((assets_len > 0 && !assets) || (meta_len > 0 && !meta)) return -1;

    uint32_t sec_count = 1U;
    if (assets_len > 0) sec_count++;
    if (meta_len > 0) sec_count++;

    size_t meta_off = header_and_table_size(sec_count);
    if (code_len > SIZE_MAX - meta_off ||
        assets_len > SIZE_MAX - meta_off - code_len ||
        meta_len > SIZE_MAX - meta_off - code_len - assets_len) {
        return -1;
    }
    size_t total = meta_off + code_len + assets_len + meta_len;
    if (total > UINT32_MAX) return -1;

    uint8_t *buf = (uint8_t *)calloc(1, total);
    if (!buf) return -1;

    alrios_arapp_v2_image_hdr_t *hdr = (alrios_arapp_v2_image_hdr_t *)buf;
    memcpy(hdr->magic, ARAPP_V2_IMG_MAGIC, sizeof(hdr->magic));
    hdr->version = ARAPP_V2_IMG_VERSION;
    hdr->section_count = sec_count;
    hdr->total_size = (uint32_t)total;

    alrios_arapp_section_desc_t *descs =
        (alrios_arapp_section_desc_t *)(buf + sizeof(*hdr));

    size_t cursor = meta_off;
    uint32_t idx = 0;

    descs[idx].kind = ARAPP_SEC_CODE;
    descs[idx].offset = (uint32_t)cursor;
    descs[idx].size = (uint32_t)code_len;
    if (compute_sha256(code, code_len, descs[idx].sha256) != 0) { free(buf); return -1; }
    memcpy(buf + cursor, code, code_len);
    cursor += code_len;
    idx++;

    if (assets_len > 0) {
        descs[idx].kind = ARAPP_SEC_ASSETS;
        descs[idx].offset = (uint32_t)cursor;
        descs[idx].size = (uint32_t)assets_len;
        if (compute_sha256(assets, assets_len, descs[idx].sha256) != 0) { free(buf); return -1; }
        memcpy(buf + cursor, assets, assets_len);
        cursor += assets_len;
        idx++;
    }

    if (meta_len > 0) {
        descs[idx].kind = ARAPP_SEC_META;
        descs[idx].offset = (uint32_t)cursor;
        descs[idx].size = (uint32_t)meta_len;
        if (compute_sha256(meta, meta_len, descs[idx].sha256) != 0) { free(buf); return -1; }
        memcpy(buf + cursor, meta, meta_len);
        cursor += meta_len;
        idx++;
    }

    if (ed25519_privkey) {
        if (sign_table(ed25519_privkey, hdr, descs, hdr->sig_ed25519) != 0) {
            free(buf);
            return -1;
        }
    }

    *out_buf = buf;
    *out_len = total;
    return 0;
}

int alrios_arapp_v2_verify_and_get_section(
    const uint8_t *image,
    size_t image_len,
    alrios_arapp_section_kind_t kind,
    EVP_PKEY *ed25519_pubkey,
    const uint8_t **out_section,
    size_t *out_section_len
) {
    if (!image || image_len < sizeof(alrios_arapp_v2_image_hdr_t) ||
        !ed25519_pubkey || !out_section || !out_section_len) {
        return -1;
    }
    *out_section = NULL;
    *out_section_len = 0;

    const alrios_arapp_v2_image_hdr_t *hdr = (const alrios_arapp_v2_image_hdr_t *)image;
    if (memcmp(hdr->magic, ARAPP_V2_IMG_MAGIC, sizeof(hdr->magic)) != 0) return -1;
    if (hdr->version != ARAPP_V2_IMG_VERSION) return -1;
    if (hdr->section_count == 0 || hdr->section_count > ARAPP_V2_MAX_SECTIONS) return -1;
    if ((size_t)hdr->total_size != image_len) return -1;

    size_t min_hdr = header_and_table_size(hdr->section_count);
    if (image_len < min_hdr) return -1;

    const alrios_arapp_section_desc_t *descs =
        (const alrios_arapp_section_desc_t *)(image + sizeof(*hdr));

    if (verify_table_sig(ed25519_pubkey, hdr, descs) != 0) {
        return -1;
    }

    for (uint32_t i = 0; i < hdr->section_count; i++) {
        const alrios_arapp_section_desc_t *d = &descs[i];
        if ((size_t)d->offset < min_hdr || (size_t)d->offset > image_len) return -1;
        if ((size_t)d->size > image_len - (size_t)d->offset) return -1;

        if (d->kind == (uint32_t)kind) {
            uint8_t actual[32];
            if (compute_sha256(image + d->offset, d->size, actual) != 0) return -1;
            if (CRYPTO_memcmp(actual, d->sha256, 32) != 0) return -1;

            *out_section = image + d->offset;
            *out_section_len = (size_t)d->size;
            return 0;
        }
    }

    return -1;
}
